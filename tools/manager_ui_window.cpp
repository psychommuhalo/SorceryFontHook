#include "manager_ui_layout.h"

#include "launcher_manager_resource_ids.h"
#include "sfh/install_manifest.h"
#include "sfh/install_transaction.h"
#include <commctrl.h>
#include <dwmapi.h>
#include <ole2.h>
#include <shobjidl.h>
#include <windowsx.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <exception>
#include <format>
#include <utility>

namespace sfh::launcher {

bool PickImportFileDialog(HWND owner, std::wstring& selected_path) {
    ComPtr<IFileOpenDialog> dlg;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg)))) {
        return false;
    }
    constexpr COMDLG_FILTERSPEC filters[] = {
        {L"汉化包或译文 (*.zip; *.json)", L"*.zip;*.json"},
        {L"ZIP 汉化包 (*.zip)", L"*.zip"},
        {L"ParaTranz 译文 (*.json)", L"*.json"},
    };
    dlg->SetFileTypes(static_cast<UINT>(std::size(filters)), filters);
    dlg->SetFileTypeIndex(1);
    dlg->SetTitle(L"选择汉化包（也可直接拖入压缩包或文件夹）");
    DWORD opts{};
    if (SUCCEEDED(dlg->GetOptions(&opts))) {
        dlg->SetOptions(opts | FOS_FILEMUSTEXIST | FOS_PATHMUSTEXIST);
    }
    if (FAILED(dlg->Show(owner))) return false;

    ComPtr<IShellItem> item;
    if (FAILED(dlg->GetResult(&item))) return false;
    PWSTR raw = nullptr;
    if (FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &raw)) || !raw) return false;
    selected_path.assign(raw);
    CoTaskMemFree(raw);
    return !selected_path.empty();
}

AppMode SpellbookApp::ReadInstallMode() const {
    sfh::installer::InstallPaths tpaths{
        paths.directory, paths.launcher_path, paths.directory + L"\\SorceryFontHook",
        {}
    };
    const auto manifest = sfh::installer::load_install_manifest(tpaths.resource_root);
    if (manifest.ok) {
        const auto insp = sfh::installer::inspect_installation_fast(tpaths, manifest.manifest);
        if (insp.status == sfh::installer::InstallStatus::installed) return AppMode::installed;
        if (insp.status == sfh::installer::InstallStatus::vanilla) return AppMode::uninstalled;
    }
    const bool has_state = GetFileAttributesW((tpaths.resource_root + L"\\install.state").c_str()) != INVALID_FILE_ATTRIBUTES;
    const bool has_orig = GetFileAttributesW(paths.original_game_path.c_str()) != INVALID_FILE_ATTRIBUTES;
    return (has_state || has_orig) ? AppMode::repair : AppMode::uninstalled;
}

void SpellbookApp::ApplyInstallMode(AppMode inspected) {
    mode = inspected;
    glyph_check_due = true;
    if (mode == AppMode::uninstalled) {
        spread = 0;
        curl.active = false;
        uninstall_confirm = false;
    }
    if (entry_role == EntryRole::uninstall && (mode == AppMode::installed || mode == AppMode::repair)) {
        uninstall_confirm = true;
    }
    MarkPagesDirty();
}

void SpellbookApp::StageCallback(void* ctx, const wchar_t* text) {
    auto* app = static_cast<SpellbookApp*>(ctx);
    if (!app || app->shutting_down.load() || !app->hwnd) return;
    {
        std::lock_guard<std::mutex> lock(app->worker_mu);
        app->pending_stage_msg = text ? text : L"";
    }
    PostMessageW(app->hwnd, kMsgStage, 0, 0);
}

void SpellbookApp::StartInstallOrUninstall(EntryRole op_role, bool from_import) {
    if (IsBusy() || op_worker.joinable()) return;
    HideAllEdits();
    locale_offer.reset();
    pre_busy_mode = mode;
    mode = AppMode::busy;
    spread = 0;
    curl.active = false;
    uninstall_confirm = false;
    busy_stage_text = (op_role == EntryRole::uninstall) ? L"正在准备卸载…" : L"正在准备…";
    busy_progress = locale_update_version.empty() ? 0.14f : 0.75f;
    error_title.clear();
    error_detail.clear();
    MarkPagesDirty();
    RequestRepaint();

    op_worker = std::thread([this, op_role, from_import] {
        std::wstring err;
        bool ok = false;
        try {
            ok = operation(paths, op_role, StageCallback, this, err);
        } catch (const std::exception& ex) {
            const std::string s = ex.what();
            err = Utf8ToWide(s);
            ok = false;
        }
        {
            std::lock_guard<std::mutex> lock(worker_mu);
            pending_op_ok = ok;
            pending_op_role = op_role;
            pending_op_from_import = from_import;
            pending_op_error = std::move(err);
        }
        if (!shutting_down.load() && hwnd) PostMessageW(hwnd, kMsgOpDone, 0, 0);
    });
}

void SpellbookApp::StartPackImport(const std::wstring& source_path) {
    if (IsBusy() || import_worker.joinable() || source_path.empty()) return;
    HideAllEdits();
    locale_offer.reset();
    pre_busy_mode = mode;
    mode = AppMode::busy;
    spread = 0;
    curl.active = false;
    busy_stage_text = L"正在校验并导入汉化包…";
    busy_progress = locale_update_version.empty() ? 0.35f : 0.75f;
    error_title.clear();
    error_detail.clear();
    MarkPagesDirty();
    RequestRepaint();

    const fs::path root(paths.directory);
    const fs::path src(source_path);
    import_worker = std::thread([this, root, src] {
        auto res = ImportLocalizationPack(root, src);
        {
            std::lock_guard<std::mutex> lock(worker_mu);
            pending_import_result = std::move(res);
        }
        if (!shutting_down.load() && hwnd) PostMessageW(hwnd, kMsgImportDone, 0, 0);
    });
}

void SpellbookApp::StopLocaleWorker() {
    cancel_locale_update.store(true);
    if (locale_worker.joinable()) locale_worker.join();
}

void SpellbookApp::RemoveLocaleUpdateZip() {
    if (!locale_update_zip.empty()) {
        DeleteFileW(locale_update_zip.c_str());
        locale_update_zip.clear();
    }
}

void SpellbookApp::StartLocaleUpdate() {
    if (IsBusy() || locale_worker.joinable()) return;
    const bool downloading = locale_offer.has_value();
    if (downloading && GameMayBeRunning()) {
        ShowToast(L"请先退出正在运行的游戏");
        return;
    }

    const fs::path root(paths.directory);
    const auto mirror_url = draft.update_mirror_url;
    if (downloading) {
        locale_update_zip = root / (L".sfh-locale-" + std::to_wstring(GetCurrentProcessId()) + L"-" +
                                   std::to_wstring(GetTickCount64()) + L".zip");
    }
    HideAllEdits();
    pre_busy_mode = mode;
    mode = AppMode::busy;
    uninstall_confirm = false;
    busy_stage_text = downloading ? L"正在下载并校验译文…" : L"正在检查译文更新…";
    busy_progress = 0.0f;
    cancel_locale_update.store(false);
    locale_download_progress.store(0.0f);
    RequestRepaint();

    auto offer = std::exchange(locale_offer, std::nullopt);
    locale_worker = std::thread([this, root, mirror_url, offer = std::move(offer), zip = locale_update_zip]() mutable {
        LocaleUpdateInfo result;
        try {
            if (offer) {
                result = std::move(*offer);
                const auto progress = [this](double fraction) {
                    locale_download_progress.store(0.75f * static_cast<float>(fraction));
                };
                if (!DownloadLocaleUpdate(result, zip, progress, &cancel_locale_update, result.error)) {
                    result.status = LocaleUpdateStatus::error;
                }
            } else {
                result = CheckLocaleUpdate(root, mirror_url, &cancel_locale_update);
            }
        } catch (const std::exception& ex) {
            result.status = LocaleUpdateStatus::error;
            result.error = Utf8ToWide(ex.what());
        }
        pending_locale_update = std::move(result);
        if (!shutting_down.load()) PostMessageW(hwnd, kMsgLocaleUpdateDone, 0, 0);
    });
}

void SpellbookApp::EnsureEditControlsCreated() {
    if (edit_glyph && edit_ini) return;
    const HINSTANCE inst = GetModuleHandleW(nullptr);
    edit_glyph = CreateWindowExW(
        0, L"EDIT", glyph_input_text.c_str(),
        WS_CHILD | ES_MULTILINE | ES_WANTRETURN | ES_AUTOVSCROLL,
        0, 0, 10, 10, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kEditGlyphId)), inst, nullptr);
    edit_ini = CreateWindowExW(
        0, L"EDIT", ini_text.c_str(),
        WS_CHILD | ES_MULTILINE | ES_WANTRETURN | ES_AUTOVSCROLL,
        0, 0, 10, 10, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kEditIniId)), inst, nullptr);
    SendMessageW(edit_glyph, EM_SETLIMITTEXT, 65536, 0);
    SendMessageW(edit_ini, EM_SETLIMITTEXT, 8192, 0);

    SetWindowLongPtrW(edit_glyph, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
    SetWindowLongPtrW(edit_ini, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
    orig_glyph_edit_proc = reinterpret_cast<WNDPROC>(
        SetWindowLongPtrW(edit_glyph, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(EditSubclassProc)));
    orig_ini_edit_proc = reinterpret_cast<WNDPROC>(
        SetWindowLongPtrW(edit_ini, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(EditSubclassProc)));
}

EditSurface& SpellbookApp::SurfaceFor(HWND ed) noexcept {
    if (ed == edit_font_search) return font_search_surface;
    return ed == edit_glyph ? glyph_surface : ini_surface;
}

void SpellbookApp::ShowGlyphEdit() {
    EnsureEditControlsCreated();
    HideIniEdit();
    if (!edit_glyph || IsWindowVisible(edit_glyph)) return;
    PrepareEditSurface(edit_glyph, kGlyphBox, 19.5f, true);
    ShowWindow(edit_glyph, SW_SHOW);
    SetFocus(edit_glyph);
    dirty_p1_right = true;
    RequestRepaint();
}

void SpellbookApp::ShowIniEdit() {
    EnsureEditControlsCreated();
    HideGlyphEdit();
    if (!edit_ini || IsWindowVisible(edit_ini)) return;
    PrepareEditSurface(edit_ini, kIniBox, 16.5f, true);
    ShowWindow(edit_ini, SW_SHOW);
    SetFocus(edit_ini);
    dirty_p1_right = true;
    RequestRepaint();
}

void SpellbookApp::PullGlyphEditBox(bool trigger_scan) {
    if (!edit_glyph) return;
    const int len = GetWindowTextLengthW(edit_glyph);
    std::wstring txt(static_cast<std::size_t>(std::max(0, len)) + 1, L'\0');
    const int got = GetWindowTextW(edit_glyph, txt.data(), len + 1);
    txt.resize(static_cast<std::size_t>(std::max(0, got)));
    if (txt != glyph_input_text) {
        glyph_edit_changed = true;
        glyph_surface.snapshot.Reset();
    }
    glyph_input_text = std::move(txt);
    dirty_p1_right = true;
    if (trigger_scan && std::exchange(glyph_edit_changed, false)) {
        if (glyph_worker.joinable()) refresh_glyph_after_scan = true;
        else StartGlyphCheck(false);
    }
}

void SpellbookApp::PullIniEditBox(bool sync_controls) {
    if (!edit_ini) return;
    const int len = GetWindowTextLengthW(edit_ini);
    std::wstring txt(static_cast<std::size_t>(std::max(0, len)) + 1, L'\0');
    const int got = GetWindowTextW(edit_ini, txt.data(), len + 1);
    txt.resize(static_cast<std::size_t>(std::max(0, got)));
    if (txt != ini_text) ini_surface.snapshot.Reset();
    ini_text = std::move(txt);
    if (sync_controls) {
        ManagerSettings candidate = draft;
        std::wstring err;
        if (parse_manager_settings_snippet(WideToUtf8(ini_text), candidate, err)) {
            draft = candidate;
            dirty_p0_right = true;
            dirty_p1_left = true;
        }
    }
    dirty_p1_right = true;
}

void SpellbookApp::HideGlyphEdit() {
    if (edit_glyph && IsWindowVisible(edit_glyph)) {
        PullGlyphEditBox(true);
        ShowWindow(edit_glyph, SW_HIDE);
        dirty_p1_right = true;
        RequestRepaint();
    }
}

void SpellbookApp::HideIniEdit() {
    if (edit_ini && IsWindowVisible(edit_ini)) {
        PullIniEditBox(true);
        ShowWindow(edit_ini, SW_HIDE);
        dirty_p1_right = true;
        RequestRepaint();
    }
}

void SpellbookApp::HideAllEdits() {
    HideGlyphEdit();
    HideIniEdit();
}

void SpellbookApp::EnsureFontSearchCreated() {
    if (edit_font_search) return;
    edit_font_search = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | ES_AUTOHSCROLL,
        0, 0, 1, 1, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kEditFontSearchId)),
        GetModuleHandleW(nullptr), nullptr);
    if (!edit_font_search) return;
    SendMessageW(edit_font_search, EM_SETLIMITTEXT, 255, 0);
    SendMessageW(edit_font_search, EM_SETCUEBANNER, TRUE, reinterpret_cast<LPARAM>(L"搜索字体名或拼音…"));
    SetWindowLongPtrW(edit_font_search, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
    orig_font_search_proc = reinterpret_cast<WNDPROC>(SetWindowLongPtrW(
        edit_font_search, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(EditSubclassProc)));
}

void SpellbookApp::ShowFontSearch(bool focus) {
    if (!edit_font_search || !FontPickerOpen() || !font_faces.empty()) return;
    PrepareEditSurface(edit_font_search, kFontSearch, 21.0f, true);
    ShowWindow(edit_font_search, SW_SHOWNA);
    if (focus) SetFocus(edit_font_search);
}

LRESULT CALLBACK SpellbookApp::EditSubclassProc(HWND ed, UINT msg, WPARAM wp, LPARAM lp) {
    auto* app = reinterpret_cast<SpellbookApp*>(GetWindowLongPtrW(ed, GWLP_USERDATA));
    const bool font_search = app && ed == app->edit_font_search;
    const WNDPROC orig = !app ? DefWindowProcW : font_search ? app->orig_font_search_proc
        : ed == app->edit_glyph ? app->orig_glyph_edit_proc : app->orig_ini_edit_proc;
    if (font_search && msg == WM_KEYDOWN && app->FontPickerOpen()) {
        if (app->HandleFontPickerKey(wp, true)) return 0;
        if (wp == 'A' && (GetKeyState(VK_CONTROL) & 0x8000)) {
            SendMessageW(ed, EM_SETSEL, 0, -1);
            return 0;
        }
    }
    if (font_search && msg == WM_CHAR && (wp == VK_ESCAPE || wp == VK_RETURN || wp == VK_TAB || wp == 1 || wp == 6)) return 0;
    if (!font_search && msg == WM_KEYDOWN && wp == VK_ESCAPE && app) {
        app->HideAllEdits();
        SetFocus(app->hwnd);
        return 0;
    }
    if (msg == WM_ERASEBKGND && app) {
        RECT area{};
        GetClientRect(ed, &area);
        const auto dc = reinterpret_cast<HDC>(wp);
        SetBrushOrgEx(dc, 0, 0, nullptr);
        if (const auto paper = app->SurfaceFor(ed).paper) FillRect(dc, &area, paper);
        return 1;
    }
    if (msg == WM_MOUSEWHEEL) {
        if (font_search) app->HandleFontPickerWheel(GET_WHEEL_DELTA_WPARAM(wp));
        else SendMessageW(ed, EM_LINESCROLL, 0, -3 * GET_WHEEL_DELTA_WPARAM(wp) / WHEEL_DELTA);
        return 0;
    }
    const auto result = CallWindowProcW(orig, ed, msg, wp, lp);
    if (msg == WM_CHAR || msg == WM_KEYDOWN || msg == WM_VSCROLL || msg == EM_LINESCROLL ||
        msg == WM_PASTE || msg == WM_CUT || msg == WM_UNDO || (msg == WM_MOUSEMOVE && (wp & MK_LBUTTON))) {
        InvalidateRect(ed, nullptr, TRUE);
    }
    return result;
}

LRESULT CALLBACK SpellbookApp::WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    auto* app = reinterpret_cast<SpellbookApp*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
        app = static_cast<SpellbookApp*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(app));
        app->hwnd = hwnd;
        return TRUE;
    }
    if (!app) return DefWindowProcW(hwnd, msg, wp, lp);

    switch (msg) {
    case WM_CREATE: {
        // DWM drop shadow on borderless spellbook window
        const DWMNCRENDERINGPOLICY policy = DWMNCRP_ENABLED;
        DwmSetWindowAttribute(hwnd, DWMWA_NCRENDERING_POLICY, &policy, sizeof(policy));
        const MARGINS margins{1, 1, 1, 1};
        DwmExtendFrameIntoClientArea(hwnd, &margins);

        app->reduced_motion = IsReducedMotionEnabled();
        app->drop_target = new BookDropTarget(app);
        RegisterDragDrop(hwnd, app->drop_target);
        SetTimer(hwnd, kTimerTick, 33, nullptr);
        return 0;
    }
    case WM_DESTROY:
        app->shutting_down.store(true);
        app->StopLocaleWorker();
        KillTimer(hwnd, kTimerTick);
        if (app->drop_target) {
            RevokeDragDrop(hwnd);
            app->drop_target->Release();
            app->drop_target = nullptr;
        }
        PostQuitMessage(app->exit_code);
        return 0;
    case WM_CLOSE:
        if (app->CanClose()) DestroyWindow(hwnd);
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_DPICHANGED: {
        const auto& r = *reinterpret_cast<const RECT*>(lp);
        const int width = std::min<int>(r.right - r.left, std::lround((r.bottom - r.top) * kBookW / kBookH));
        app->RefreshTextRenderingParams();
        for (auto* surface : {&app->glyph_surface, &app->ini_surface, &app->font_search_surface}) {
            surface->font_height = 0;
            surface->snapshot.Reset();
            if (surface->paper) DeleteObject(surface->paper);
            surface->paper = nullptr;
        }
        SetWindowPos(hwnd, nullptr, r.left, r.top, width, std::lround(width * kBookH / kBookW),
                     SWP_NOZORDER | SWP_NOACTIVATE);
        app->ShowFontSearch(false);
        app->MarkPagesDirty();
        app->RequestRepaint();
        return 0;
    }
    case WM_SIZE:
        if (app->rt && wp != SIZE_MINIMIZED) {
            const auto size = ClientRaster(hwnd).pixels;
            const auto old = app->rt->GetPixelSize();
            if (old.width != size.width || old.height != size.height) {
                if (SUCCEEDED(app->rt->Resize(size))) app->ReleaseFrameTargets();
                else app->ReleaseDeviceResources();
            }
        }
        app->dirty_p1_right = true;
        if (wp != SIZE_MINIMIZED) app->ShowFontSearch(false);
        app->RequestRepaint();
        return 0;
    case WM_PAINT: {
        PAINTSTRUCT ps{};
        BeginPaint(hwnd, &ps);
        if (!app->curl.NeedsContinuousAnimation()) app->PaintFrame();
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_PRINT:
    case WM_PRINTCLIENT:
        if (wp) app->PaintFrame(reinterpret_cast<HDC>(wp));
        return 0;
    case WM_TIMER:
        if (wp == kTimerTick) {
            const std::uint64_t now = GetTickCount64();
            bool need_paint = app->paint_retry && !IsIconic(hwnd);
            if (app->font_picker_transition_until_ms) {
                if (now >= app->font_picker_transition_until_ms) app->font_picker_transition_until_ms = 0;
                app->dirty_p3_right = true;
                need_paint = true;
            }
            if (app->mode == AppMode::busy) {
                if (app->locale_worker.joinable()) {
                    app->busy_progress = app->locale_download_progress.load();
                } else if (app->locale_update_version.empty()) {
                    app->busy_progress = std::min(0.92f, app->busy_progress + 0.0025f);
                }
                need_paint = true;
            }
            if (!app->toast_text.empty() && now >= app->toast_until_ms) {
                app->toast_text.clear();
                need_paint = true;
            }
            if (need_paint) app->RequestRepaint();
        }
        return 0;
    case WM_MOUSEMOVE: {
        TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, hwnd, 0};
        TrackMouseEvent(&tme);
        app->HandleMouseMove(GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
        return 0;
    }
    case WM_MOUSELEAVE:
        app->font_hover_row = -1;
        if (app->curl.hover_peel && !app->curl.dragging && !app->curl.animating) {
            app->curl.hover_peel = false;
            app->curl.target_ax = kLeafX1;
            app->curl.target_ay = kLeafY1;
        }
        if (app->hover_hit != HitId::none) {
            app->hover_hit = HitId::none;
            app->MarkPagesDirty();
        }
        app->RequestRepaint();
        return 0;
    case WM_SETCURSOR:
        if (LOWORD(lp) == HTCLIENT) {
            LPCWSTR cur = MAKEINTRESOURCEW(32512);  // IDC_ARROW
            if (app->hover_hit == HitId::p1_glyph_box || app->hover_hit == HitId::p1_ini_box ||
                app->hover_hit == HitId::font_search) {
                cur = MAKEINTRESOURCEW(32513);      // IDC_IBEAM
            } else if (app->hover_hit != HitId::none && app->hover_hit != HitId::p1_emphasis_preview) {
                cur = MAKEINTRESOURCEW(32649);      // IDC_HAND
            }
            SetCursor(LoadCursorW(nullptr, cur));
            return TRUE;
        }
        break;
    case WM_LBUTTONDOWN:
        app->HandleLButtonDown(GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
        return 0;
    case WM_LBUTTONDBLCLK:
        app->HandleLButtonDblClk(GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
        return 0;
    case WM_LBUTTONUP:
        app->HandleLButtonUp();
        return 0;
    case WM_CAPTURECHANGED:
        if (app->font_scroll_grab) {
            app->font_scroll_grab.reset();
            app->RepaintFontPicker();
        }
        if (app->active_slider_body || app->active_slider_map) {
            app->SyncIniTextFromDraft();
            app->MarkPagesDirty();
            app->RequestRepaint();
        }
        app->active_slider_body = false;
        app->active_slider_map = false;
        if (app->curl.dragging) {
            app->curl.dragging = false;
            const bool passed_mid = (app->curl.ax < kSpineX + kLeafW * 0.10f);
            app->curl.StartFlipFine(app->spread, passed_mid ? (app->curl.pair + 1) : app->curl.pair, MonotonicNowMs());
            app->RequestRepaint();
        }
        return 0;
    case WM_MOUSEWHEEL:
        app->HandleMouseWheel(GET_WHEEL_DELTA_WPARAM(wp));
        return 0;
    case WM_KEYDOWN:
        if (app->FontPickerOpen()) {
            if (app->HandleFontPickerKey(wp, false)) return 0;
            break;
        }
        if (app->curl.riffle_active) return 0;
        if (app->spread == 3) {
            if (wp == VK_LEFT || wp == VK_ESCAPE) app->FlipFontSpread(false);
            if (wp == VK_LEFT || wp == VK_RIGHT || wp == VK_ESCAPE) return 0;
        }
        if (wp == VK_LEFT && app->CanFlip() && app->spread > 0) {
            app->HideAllEdits();
            app->curl.StartFlipFine(app->spread, app->spread - 1, MonotonicNowMs());
            app->RequestRepaint();
            return 0;
        }
        if (wp == VK_RIGHT && app->CanFlip() && app->spread < 2) {
            app->HideAllEdits();
            app->curl.StartFlipFine(app->spread, app->spread + 1, MonotonicNowMs());
            app->RequestRepaint();
            return 0;
        }
        if (wp == VK_ESCAPE && app->CanClose()) {
            if (app->uninstall_confirm) {
                app->uninstall_confirm = false;
                app->RequestRepaint();
            } else {
                SendMessageW(hwnd, WM_CLOSE, 0, 0);
            }
            return 0;
        }
        break;
    case WM_CTLCOLOREDIT: {
        HDC hdc = reinterpret_cast<HDC>(wp);
        SetTextColor(hdc, RGB(0x24, 0x1D, 0x15));
        SetBkMode(hdc, TRANSPARENT);
        SetBrushOrgEx(hdc, 0, 0, nullptr);
        return reinterpret_cast<LRESULT>(app->SurfaceFor(reinterpret_cast<HWND>(lp)).paper);
    }
    case WM_COMMAND: {
        if (app->syncing_edit) return 0;
        const int id = LOWORD(wp);
        const int code = HIWORD(wp);
        if (id == kEditGlyphId) {
            if (code == EN_CHANGE) app->PullGlyphEditBox(false);
            else if (code == EN_UPDATE) InvalidateRect(app->edit_glyph, nullptr, TRUE);
            else if (code == EN_KILLFOCUS) app->HideGlyphEdit();
        } else if (id == kEditIniId) {
            if (code == EN_CHANGE) {
                app->PullIniEditBox(true);
                app->RequestRepaint();
            } else if (code == EN_UPDATE) {
                InvalidateRect(app->edit_ini, nullptr, TRUE);
            } else if (code == EN_KILLFOCUS) {
                app->HideIniEdit();
            }
        } else if (id == kEditFontSearchId && app->FontPickerOpen() && app->font_faces.empty()) {
            if (code == EN_CHANGE) app->FilterFontPicker();
            if (code == EN_UPDATE) InvalidateRect(app->edit_font_search, nullptr, TRUE);
            if (code == EN_SETFOCUS || code == EN_KILLFOCUS) app->RepaintFontPicker();
        }
        return 0;
    }
    case kMsgAssetsReady: {
        app->ApplyPageAssets(static_cast<AssetPage>(wp));
        return 0;
    }
    case kMsgMonsterReady:
        if (wp < app->monster_prefetch.size()) app->CompleteMonsterPrefetch(static_cast<int>(wp));
        return 0;
    case kMsgStage: {
        std::lock_guard<std::mutex> lock(app->worker_mu);
        app->busy_stage_text = app->pending_stage_msg;
        app->busy_progress = app->locale_update_version.empty()
            ? std::min(0.88f, app->busy_progress + 0.14f)
            : std::min(0.98f, app->busy_progress + 0.04f);
        app->RequestRepaint();
        return 0;
    }
    case kMsgOpDone: {
        if (app->op_worker.joinable()) app->op_worker.join();
        bool ok = false;
        EntryRole op_role = EntryRole::install;
        bool from_import = false;
        std::wstring err;
        {
            std::lock_guard<std::mutex> lock(app->worker_mu);
            ok = app->pending_op_ok;
            op_role = app->pending_op_role;
            from_import = app->pending_op_from_import;
            err = std::move(app->pending_op_error);
        }
        auto locale_version = std::exchange(app->locale_update_version, {});
        app->exit_code = ok ? 0 : (op_role == EntryRole::uninstall ? 8 : 7);
        if (!ok) {
            app->mode = AppMode::error;
            if (err.find(L"is running") != std::wstring::npos) {
                app->error_title = L"游戏正在运行，请退出后重试";
            } else {
                app->error_title = (op_role == EntryRole::uninstall) ? L"卸载失败" : L"安装或修复失败";
            }
            app->error_detail = app->busy_stage_text + L"\r\n" + err;
        } else {
            app->ApplyInstallMode(op_role == EntryRole::uninstall ? AppMode::uninstalled : AppMode::installed);
            if (op_role != EntryRole::uninstall) app->LoadSettingsFromDisk();
            if (op_role == EntryRole::uninstall) {
                app->ShowToast(L"已卸载汉化");
            } else if (!locale_version.empty()) {
                app->busy_progress = 1.0f;
                app->ShowToast(std::format(L"已更新译文（{}）", locale_version));
            } else if (from_import) {
                app->ShowToast(L"汉化包已导入并生效");
            } else {
                app->ShowToast(app->pre_busy_mode == AppMode::uninstalled ? L"汉化安装完成" : L"汉化修复完成");
            }
        }
        app->MarkPagesDirty();
        app->RequestRepaint();
        return 0;
    }
    case kMsgGlyphDone: {
        if (app->glyph_worker.joinable()) app->glyph_worker.join();
        {
            std::lock_guard<std::mutex> lock(app->worker_mu);
            app->glyph_full_report = std::move(app->pending_glyph_report);
        }
        app->glyph_summary = FormatConciseGlyphSummary(app->glyph_full_report);
        if (std::exchange(app->refresh_glyph_after_scan, false)) app->glyph_check_due = true;
        app->dirty_p1_right = true;
        app->RequestRepaint();
        return 0;
    }
    case kMsgImportDone: {
        if (app->import_worker.joinable()) app->import_worker.join();
        app->RemoveLocaleUpdateZip();
        PackImportResult res;
        {
            std::lock_guard<std::mutex> lock(app->worker_mu);
            res = std::move(app->pending_import_result);
        }
        if (!res.ok) {
            app->locale_update_version.clear();
            app->mode = AppMode::error;
            app->error_title = L"导入失败";
            app->error_detail = res.error;
            app->RequestRepaint();
            return 0;
        }
        // Restore state before optionally applying OBB refresh
        app->mode = app->pre_busy_mode;
        if (!app->locale_update_version.empty()) {
            app->StartInstallOrUninstall(EntryRole::install, true);
            return 0;
        }
        if (app->mode == AppMode::installed || app->mode == AppMode::repair) {
            if (GameMayBeRunning()) {
                app->ShowToast(std::format(L"已导入 {} 个文件，退出游戏后点修复生效", res.files_imported), 3600);
            } else {
                app->StartInstallOrUninstall(EntryRole::install, true);
                return 0;
            }
        } else {
            app->ShowToast(std::format(L"已导入 {} 个译文文件", res.files_imported));
        }
        app->MarkPagesDirty();
        app->RequestRepaint();
        return 0;
    }
    case kMsgLocaleUpdateDone: {
        if (app->locale_worker.joinable()) app->locale_worker.join();
        auto result = std::move(app->pending_locale_update);
        const bool downloaded = !app->locale_update_zip.empty();
        app->mode = app->pre_busy_mode;
        if (result.status == LocaleUpdateStatus::error) {
            app->RemoveLocaleUpdateZip();
            const auto* title = downloaded ? L"下载译文失败" : L"检查译文更新失败";
            app->ShowToast(std::format(L"{}：{}", title, result.error), 5000);
        } else if (downloaded) {
            if (GameMayBeRunning()) {
                app->RemoveLocaleUpdateZip();
                app->locale_offer = std::move(result);
                app->ShowToast(L"请先退出正在运行的游戏");
            } else {
                app->locale_update_version = std::move(result.version);
                app->StartPackImport(app->locale_update_zip.wstring());
            }
        } else if (result.status == LocaleUpdateStatus::up_to_date) {
            app->ShowToast(app->mode == AppMode::repair
                ? std::format(L"已下载译文（{}），请先修复汉化", result.version)
                : std::format(L"当前译文已是最新（{}）", result.version));
        } else {
            app->locale_offer = std::move(result);
        }
        app->RequestRepaint();
        return 0;
    }
    default:
        break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

bool IsReducedMotionEnabled() noexcept {
    BOOL anim = TRUE;
    if (SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &anim, 0)) {
        return anim == FALSE;
    }
    return false;
}

void EnablePerMonitorDpiAwareness() noexcept {
    using SetDpiCtxFn = BOOL(WINAPI*)(DPI_AWARENESS_CONTEXT);
    if (HMODULE u32 = GetModuleHandleW(L"user32.dll")) {
        if (auto fn = reinterpret_cast<SetDpiCtxFn>(GetProcAddress(u32, "SetProcessDpiAwarenessContext"))) {
            if (fn(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2)) return;
        }
    }
    SetProcessDPIAware();
}

UINT QueryMonitorDpi(HWND hwnd) noexcept {
    using GetDpiForWindowFn = UINT(WINAPI*)(HWND);
    if (HMODULE u32 = GetModuleHandleW(L"user32.dll")) {
        if (auto fn = reinterpret_cast<GetDpiForWindowFn>(GetProcAddress(u32, "GetDpiForWindow"))) {
            if (hwnd) {
                const UINT d = fn(hwnd);
                if (d >= 72) return d;
            }
        }
    }
    HDC hdc = GetDC(hwnd);
    const int dpi = hdc ? GetDeviceCaps(hdc, LOGPIXELSX) : 96;
    if (hdc) ReleaseDC(hwnd, hdc);
    return dpi > 0 ? static_cast<UINT>(dpi) : 96u;
}

int RunManager(const EntryPaths& paths, EntryRole role, ManagerOperation operation) {
    EnablePerMonitorDpiAwareness();
    const HRESULT ole_hr = OleInitialize(nullptr);
    if (FAILED(ole_hr)) {
        return ReportLauncherError(2, L"无法初始化窗口运行环境。", std::to_wstring(static_cast<unsigned long>(ole_hr)));
    }

    int exit_code = 0;
    {
        SpellbookApp app(paths, role, operation);
        if (!app.InitFactories()) {
            OleUninitialize();
            return ReportLauncherError(2, L"无法加载汉化管理器图形资源。", L"Direct2D / DirectWrite 资源初始化失败。");
        }
        app.PrepareHomeAssets();

        const HINSTANCE inst = GetModuleHandleW(nullptr);
        WNDCLASSEXW wc{sizeof(wc)};
        wc.style = CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS;
        wc.lpfnWndProc = SpellbookApp::WndProc;
        wc.hInstance = inst;
        wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(IDI_SFH_APP_ICON));
        wc.hIconSm = static_cast<HICON>(LoadImageW(inst, MAKEINTRESOURCEW(IDI_SFH_APP_ICON), IMAGE_ICON,
                                                   GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), 0));
        wc.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));  // IDC_ARROW
        wc.lpszClassName = kWindowClass;
        RegisterClassExW(&wc);

        POINT cursor{};
        GetCursorPos(&cursor);
        HMONITOR mon = MonitorFromPoint(cursor, MONITOR_DEFAULTTOPRIMARY);
        MONITORINFO mi{sizeof(mi)};
        GetMonitorInfoW(mon, &mi);
        const auto centered_bounds = [](const RECT& work, UINT dpi) {
            const LONG work_w = work.right - work.left, work_h = work.bottom - work.top;
            const LONG w = std::max(1L, std::min({std::lround(1060.0 * dpi / 96.0), work_w - 48,
                                                  std::lround((work_h - 48) * kBookW / kBookH)}));
            const LONG h = std::lround(w * kBookH / kBookW);
            const LONG x = work.left + (work_w - w) / 2, y = work.top + (work_h - h) / 2;
            return RECT{x, y, x + w, y + h};
        };
        const UINT dpi = QueryMonitorDpi(nullptr);
        const RECT bounds = centered_bounds(mi.rcWork, dpi);

        HWND hwnd = CreateWindowExW(
            WS_EX_APPWINDOW,
            kWindowClass,
            kWindowTitle,
            WS_POPUP | WS_MINIMIZEBOX | WS_CLIPCHILDREN,
            bounds.left, bounds.top, bounds.right - bounds.left, bounds.bottom - bounds.top,
            nullptr, nullptr, inst, &app);
        if (!hwnd) {
            const DWORD err = GetLastError();
            UnregisterClassW(kWindowClass, inst);
            OleUninitialize();
            return ReportLauncherError(2, L"无法创建汉化管理器窗口。", std::to_wstring(err));
        }

        const UINT window_dpi = QueryMonitorDpi(hwnd);
        if (dpi != window_dpi && GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &mi)) {
            const auto rect = centered_bounds(mi.rcWork, window_dpi);
            SetWindowPos(hwnd, nullptr, rect.left, rect.top, rect.right - rect.left, rect.bottom - rect.top,
                         SWP_NOZORDER | SWP_NOACTIVATE);
        }
        app.EnsureDeviceResources();
        ShowWindow(hwnd, SW_SHOW);
        UpdateWindow(hwnd);

        MSG msg{};
        while (msg.message != WM_QUIT) {
            if (!app.curl.NeedsContinuousAnimation() || IsIconic(hwnd)) {
                if (GetMessageW(&msg, nullptr, 0, 0) <= 0) break;
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
                continue;
            }
            while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
                if (msg.message == WM_QUIT) break;
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
            if (msg.message == WM_QUIT || IsIconic(hwnd)) continue;
            if (!app.curl.NeedsContinuousAnimation()) {
                app.RequestRepaint();
                continue;
            }
            app.curl.TickFine(MonotonicNowMs(), app.reduced_motion, app.spread);
            ValidateRect(hwnd, nullptr);
            app.PaintFrame();
        }
        exit_code = app.exit_code;
        UnregisterClassW(kWindowClass, inst);
    }

    OleUninitialize();
    return exit_code;
}

int ReportLauncherError(int code, const std::wstring& message, const std::wstring& detail, bool show_dialog) {
    const auto text = detail.empty() ? message : message + L"\n\n详情：\n" + detail;
    std::fwprintf(stderr, L"%ls\n", text.c_str());
    if (show_dialog) MessageBoxW(nullptr, text.c_str(), kWindowTitle, MB_OK | MB_ICONERROR);
    return code;
}

}  // namespace sfh::launcher

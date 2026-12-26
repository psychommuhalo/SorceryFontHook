#include "manager_ui_layout.h"

#include "launcher_manager_resource_ids.h"
#include "manager_overlay_ops.h"
#include <commctrl.h>
#include <dwmapi.h>
#include <ole2.h>
#include <shobjidl.h>
#include <windowsx.h>
#include <algorithm>
#include <cmath>
#include <exception>
#include <format>
#include <utility>

namespace sfh::launcher {

namespace {
constexpr float kDownloadProgressEnd = 0.75f;
constexpr float kPackReadProgressEnd = 0.6f;
}

bool PickImportFileDialog(HWND owner, std::wstring& selected_path) {
    ComPtr<IFileOpenDialog> dlg;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg)))) {
        return false;
    }
    constexpr COMDLG_FILTERSPEC filter{L"ZIP 汉化包 (*.zip)", L"*.zip"};
    dlg->SetFileTypes(1, &filter);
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
    if (IsOverlayEnabled(game_root)) return AppMode::installed;
    const auto hook = fs::path(game_root) / L"SorceryFontHook";
    if (GetFileAttributesW((hook / L"version.dll.disabled").c_str()) == INVALID_FILE_ATTRIBUTES &&
        GetFileAttributesW((hook / L"defaults/version.dll").c_str()) != INVALID_FILE_ATTRIBUTES)
        return AppMode::repair;
    return AppMode::uninstalled;
}

void SpellbookApp::ApplyInstallMode(AppMode inspected) {
    mode = inspected;
    glyph_check_due = true;
    if (mode == AppMode::uninstalled) {
        spread = 0;
        curl.active = false;
        uninstall_confirm = false;
    }
    MarkPagesDirty();
}

void SpellbookApp::StartOverlayChange(bool enable) {
    if (IsBusy()) return;
    if (GameMayBeRunning()) {
        ShowToast(L"请先退出正在运行的游戏");
        return;
    }
    HideAllEdits();
    locale_offer.reset();
    pre_busy_mode = mode;
    mode = AppMode::busy;
    spread = 0;
    curl.active = false;
    uninstall_confirm = false;
    busy_stage_text = enable ? L"正在启用汉化…" : L"正在停用汉化…";
    busy_progress = 0.14f;
    error_title.clear();
    error_detail.clear();
    MarkPagesDirty();
    RequestRepaint();

    tasks.Submit(hwnd, [this, enable] {
        std::wstring err;
        const bool ok = enable ? EnableOverlay(game_root, err) : DisableOverlay(game_root, err);
        return [this, ok, err = std::move(err)]() mutable {
            exit_code = ok ? 0 : 7;
            if (ok) {
                ApplyInstallMode(ReadInstallMode());
                LoadSettingsFromDisk();
                ShowToast(mode == AppMode::installed ? L"已启用汉化" : L"已停用汉化");
            } else {
                mode = AppMode::error;
                error_title = L"切换汉化失败";
                error_detail = std::move(err);
            }
            MarkPagesDirty();
            RequestRepaint();
        };
    });
}

bool SpellbookApp::StartPackImport(const std::wstring& source_path) {
    if (IsBusy() || source_path.empty()) return false;
    if (GameMayBeRunning()) {
        ShowToast(L"请先退出正在运行的游戏");
        return false;
    }
    HideAllEdits();
    locale_offer.reset();
    pre_busy_mode = mode;
    mode = AppMode::busy;
    spread = 0;
    curl.active = false;
    uninstall_confirm = false;
    busy_stage_text = L"正在读取汉化包…";
    import_progress.store({});
    import_progress_base = locale_update_zip.empty() ? 0.0f : kDownloadProgressEnd;
    busy_progress = import_progress_base;
    error_title.clear();
    error_detail.clear();
    MarkPagesDirty();
    RequestRepaint();

    const fs::path root(game_root);
    const fs::path src(source_path);
    import_pending = true;
    tasks.Submit(hwnd, [this, root, src] {
        auto res = ImportLocalizationPack(root, src, {}, [this](PackImportStage stage, double fraction) noexcept {
            import_progress.store({stage, static_cast<float>(fraction)});
        });
        return [this, res = std::move(res)]() mutable { FinishPackImport(std::move(res)); };
    });
    return true;
}

bool SpellbookApp::CanCancelLocaleDownload() const noexcept {
    return IsBusy() && locale_pending && !locale_update_zip.empty() && !cancel_locale_update.load();
}

void SpellbookApp::FinishPackImport(PackImportResult res) {
    import_pending = false;
    RemoveLocaleUpdateZip();
    if (!res.ok) {
        locale_update_version.clear();
        mode = AppMode::error;
        error_title = L"导入失败";
        error_detail = res.error;
        RequestRepaint();
        return;
    }
    mode = pre_busy_mode;
    const auto version = std::exchange(locale_update_version, {});
    ShowToast(version.empty() ? std::format(L"已导入 {} 个译文文件", res.files_imported)
                                   : std::format(L"已更新译文（{}）", version));
    refresh_glyph_after_scan = false;
    if (glyph_pending) scan_pack_after_glyph_check = true;
    else StartGlyphCheck(true);
    MarkPagesDirty();
    RequestRepaint();
}

void SpellbookApp::RemoveLocaleUpdateZip() {
    if (!locale_update_zip.empty()) {
        DeleteFileW(locale_update_zip.c_str());
        locale_update_zip.clear();
    }
}

void SpellbookApp::StartLocaleUpdate() {
    if (IsBusy()) return;
    const bool downloading = locale_offer.has_value();
    if (downloading && GameMayBeRunning()) {
        ShowToast(L"请先退出正在运行的游戏");
        return;
    }

    const fs::path root(game_root);
    const auto mirror_url = saved_settings.update_mirror_url;
    if (downloading) {
        locale_update_zip = root / (L".sfh-locale-" + std::to_wstring(GetCurrentProcessId()) + L"-" +
                                   std::to_wstring(GetTickCount64()) + L".zip");
    }
    HideAllEdits();
    pre_busy_mode = mode;
    mode = AppMode::busy;
    uninstall_confirm = false;
    busy_stage_text = downloading ? L"正在下载译文…" : L"正在检查译文更新…";
    busy_progress = 0.0f;
    cancel_locale_update.store(false);
    locale_download_progress.store(0.0f);
    RequestRepaint();

    auto offer = std::exchange(locale_offer, std::nullopt);
    locale_pending = true;
    tasks.Submit(hwnd, [this, root, mirror_url, offer = std::move(offer), zip = locale_update_zip]() mutable {
        LocaleUpdateInfo result;
        try {
            if (offer) {
                result = std::move(*offer);
                const auto progress = [this](double fraction) {
                    locale_download_progress.store(kDownloadProgressEnd * static_cast<float>(fraction));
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
        return [this, result = std::move(result)]() mutable { FinishLocaleUpdate(std::move(result)); };
    });
}

void SpellbookApp::FinishLocaleUpdate(LocaleUpdateInfo result) {
    locale_pending = false;
    const bool downloaded = !locale_update_zip.empty();
    const bool cancelled = cancel_locale_update.exchange(false);
    mode = pre_busy_mode;
    if (downloaded && cancelled) {
        RemoveLocaleUpdateZip();
        result.status = LocaleUpdateStatus::available;
        result.error.clear();
        locale_offer = std::move(result);
        ShowToast(L"已取消下载");
    } else if (result.status == LocaleUpdateStatus::error) {
        RemoveLocaleUpdateZip();
        const auto* title = downloaded ? L"下载译文失败" : L"检查译文更新失败";
        ShowToast(result.error.empty() ? std::wstring(title) : std::format(L"{}：{}", title, result.error), 5000);
    } else if (downloaded) {
        locale_update_version = result.version;
        if (!StartPackImport(locale_update_zip.wstring())) {
            locale_update_version.clear();
            RemoveLocaleUpdateZip();
            locale_offer = std::move(result);
        }
    } else if (result.status == LocaleUpdateStatus::up_to_date) {
        const auto summary = FormatLocaleProgress(result, draft.show_reviewed_progress.value_or(false));
        if (summary.empty())
            ShowToast(std::format(L"当前译文已是最新（{}）", result.version));
        else
            ShowToast(std::format(L"当前译文已是最新 · {}", summary), 4000);
    } else {
        locale_offer = std::move(result);
    }
    RequestRepaint();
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
        if (glyph_pending) refresh_glyph_after_scan = true;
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
        ini_parse_failed = !parse_manager_settings_snippet(WideToUtf8(ini_text), candidate, err);
        if (!ini_parse_failed) draft = std::move(candidate);
        dirty_p0_right = true;
        dirty_p1_left = true;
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

namespace {
LONG BookHeight(LONG width) noexcept {
    return std::lround(width * kBookH / kBookW);
}

SIZE FramePadding(HWND hwnd) noexcept {
    RECT outer{}, client{};
    GetWindowRect(hwnd, &outer);
    GetClientRect(hwnd, &client);
    return {outer.right - outer.left - client.right, outer.bottom - outer.top - client.bottom};
}

SIZE MinimumBook(UINT dpi) noexcept {
    const LONG width = std::lround(720.0 * dpi / 96.0);
    return {width, BookHeight(width)};
}

void WaitForCompositor(HWND hwnd, double start) noexcept {
    const auto painted = MonotonicNowMs();
    if (painted - start >= 2.0) return;
    if (SUCCEEDED(DwmFlush()) && MonotonicNowMs() - painted >= 2.0) return;
    MONITORINFOEXW info{};
    info.cbSize = sizeof(info);
    DEVMODEW display{};
    display.dmSize = sizeof(display);
    if (GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &info))
        EnumDisplaySettingsW(info.szDevice, ENUM_CURRENT_SETTINGS, &display);
    const auto hz = display.dmDisplayFrequency > 1 ? display.dmDisplayFrequency : 60;
    const auto remaining = 1000.0 / hz - (MonotonicNowMs() - start);
    if (remaining > 0) MsgWaitForMultipleObjectsEx(0, nullptr, static_cast<DWORD>(std::ceil(remaining)),
                                                  QS_ALLINPUT, MWMO_INPUTAVAILABLE);
}
}

void ConstrainBookWindowRect(RECT& rect, WPARAM edge, const RECT& work, SIZE pad, SIZE minimum) noexcept {
    const bool left = edge == WMSZ_LEFT || edge == WMSZ_TOPLEFT || edge == WMSZ_BOTTOMLEFT;
    const bool top = edge == WMSZ_TOP || edge == WMSZ_TOPLEFT || edge == WMSZ_TOPRIGHT;
    const LONG width = rect.right - rect.left - pad.cx;
    const LONG height = rect.bottom - rect.top - pad.cy;
    const LONG availableWidth = left ? rect.right - work.left : work.right - rect.left;
    const LONG availableHeight = top ? rect.bottom - work.top : work.bottom - rect.top;
    const LONG maxWidth = std::max(1L, std::min(availableWidth - pad.cx,
        std::lround((availableHeight - pad.cy) * kBookW / kBookH)));
    const LONG minWidth = std::min(maxWidth, std::max(minimum.cx, std::lround(minimum.cy * kBookW / kBookH)));
    const LONG byHeight = std::lround(height * kBookW / kBookH);
    const bool vertical = edge == WMSZ_TOP || edge == WMSZ_BOTTOM;
    const bool horizontal = edge == WMSZ_LEFT || edge == WMSZ_RIGHT;
    const double diagSq = static_cast<double>(kBookW) * kBookW + static_cast<double>(kBookH) * kBookH;
    const LONG projected = std::lround(
        (static_cast<double>(width) * kBookW + static_cast<double>(height) * kBookH) * kBookW / diagSq);
    const LONG wanted = vertical ? byHeight : horizontal ? width : projected;
    const LONG w = std::clamp(wanted, minWidth, maxWidth);
    const LONG h = BookHeight(w);
    if (left) rect.left = rect.right - w - pad.cx;
    else rect.right = rect.left + w + pad.cx;
    if (top) rect.top = rect.bottom - h - pad.cy;
    else rect.bottom = rect.top + h + pad.cy;
}

bool SpellbookApp::NeedsContinuousRender() const noexcept {
    return curl.NeedsContinuousAnimation() || font_picker_transition_until_ms != 0;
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
        app->cancel_locale_update.store(true);
        app->tasks.Stop();
        KillTimer(hwnd, kTimerTick);
        if (app->drop_target) {
            RevokeDragDrop(hwnd);
            app->drop_target->Release();
            app->drop_target = nullptr;
        }
        PostQuitMessage(app->exit_code);
        return 0;
    case WM_CLOSE:
        if (app->CanClose() && app->ConfirmFontPageExit()) DestroyWindow(hwnd);
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_ENTERSIZEMOVE:
        app->live_resizing = true;
        app->resized_during_modal = false;
        app->CancelToggleKeyCapture();
        app->HideAllEdits();
        if (app->edit_font_search && IsWindowVisible(app->edit_font_search)) {
            ShowWindow(app->edit_font_search, SW_HIDE);
        }
        return 0;
    case WM_EXITSIZEMOVE:
        app->live_resizing = false;
        if (app->resized_during_modal) {
            app->resized_during_modal = false;
            app->ReleaseFrameTargets();
            app->ShowFontSearch(false);
            if (!app->NeedsContinuousRender()) {
                app->PaintFrame();
                ValidateRect(hwnd, nullptr);
            } else {
                app->RequestRepaint();
            }
        } else if (app->FontPickerOpen() && app->font_faces.empty()) {
            app->ShowFontSearch(false);
        }
        return 0;
    case WM_GETMINMAXINFO:
    case WM_SIZING: {
        MONITORINFO info{sizeof(info)};
        if (!GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &info)) break;
        const auto pad = FramePadding(hwnd);
        const auto minimum = MinimumBook(QueryMonitorDpi(hwnd));
        if (msg == WM_SIZING) {
            auto& rect = *reinterpret_cast<RECT*>(lp);
            ConstrainBookWindowRect(rect, wp, info.rcWork, pad, minimum);
            return TRUE;
        }
        auto& limits = *reinterpret_cast<MINMAXINFO*>(lp);
        RECT minRect{info.rcWork.left, info.rcWork.top, info.rcWork.left, info.rcWork.top}, maxRect = info.rcWork;
        ConstrainBookWindowRect(minRect, WMSZ_RIGHT, info.rcWork, pad, minimum);
        ConstrainBookWindowRect(maxRect, WMSZ_RIGHT, info.rcWork, pad, minimum);
        limits.ptMinTrackSize = {minRect.right - minRect.left, minRect.bottom - minRect.top};
        limits.ptMaxTrackSize = {maxRect.right - maxRect.left, maxRect.bottom - maxRect.top};
        return 0;
    }
    case WM_DPICHANGED: {
        auto r = *reinterpret_cast<const RECT*>(lp);
        MONITORINFO monitor{sizeof(monitor)};
        if (GetMonitorInfoW(MonitorFromRect(&r, MONITOR_DEFAULTTONEAREST), &monitor))
            ConstrainBookWindowRect(r, WMSZ_RIGHT, monitor.rcWork, FramePadding(hwnd), MinimumBook(LOWORD(wp)));
        app->RefreshTextRenderingParams();
        for (auto* surface : {&app->glyph_surface, &app->ini_surface, &app->font_search_surface}) {
            surface->font_height = 0;
            surface->snapshot.Reset();
            if (surface->paper) DeleteObject(surface->paper);
            surface->paper = nullptr;
        }
        SetWindowPos(hwnd, nullptr, r.left, r.top, r.right - r.left, r.bottom - r.top,
                     SWP_NOZORDER | SWP_NOACTIVATE);
        app->ShowFontSearch(false);
        app->MarkPagesDirty();
        app->RequestRepaint();
        return 0;
    }
    case WM_SIZE:
        if (app->rt && wp != SIZE_MINIMIZED) {
            const auto size = ClientRaster(hwnd).client;
            const auto old = app->rt->GetPixelSize();
            if (old.width != size.width || old.height != size.height) {
                if (SUCCEEDED(app->rt->Resize(size))) {
                    if (app->live_resizing && app->frame_rt) {
                        app->resized_during_modal = true;
                    } else {
                        app->ReleaseFrameTargets();
                    }
                } else {
                    app->ReleaseDeviceResources();
                }
                app->dirty_p1_right = true;
                if (!app->live_resizing) app->ShowFontSearch(false);
                if (!app->NeedsContinuousRender()) {
                    app->PaintFrame();
                    ValidateRect(hwnd, nullptr);
                } else {
                    app->RequestRepaint();
                }
                return 0;
            }
        }
        app->dirty_p1_right = true;
        if (wp != SIZE_MINIMIZED && !app->live_resizing) app->ShowFontSearch(false);
        app->RequestRepaint();
        return 0;
    case WM_PAINT: {
        PAINTSTRUCT ps{};
        BeginPaint(hwnd, &ps);
        if (!app->NeedsContinuousRender()) app->PaintFrame();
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
            if (app->mode == AppMode::busy) {
                if (app->locale_pending) {
                    app->busy_progress = app->locale_download_progress.load();
                } else if (app->import_pending) {
                    const auto progress = app->import_progress.load();
                    const auto fraction = std::clamp(progress.fraction, 0.0f, 1.0f);
                    float import_fraction = kPackReadProgressEnd * fraction;
                    switch (progress.stage) {
                    case PackImportStage::read:
                        app->busy_stage_text = L"正在读取汉化包…";
                        break;
                    case PackImportStage::extract:
                        app->busy_stage_text = L"正在解压汉化包…";
                        break;
                    case PackImportStage::write:
                        app->busy_stage_text = L"正在写入译文…";
                        import_fraction = kPackReadProgressEnd + (1.0f - kPackReadProgressEnd) * fraction;
                        break;
                    }
                    app->busy_progress = app->import_progress_base + (1.0f - app->import_progress_base) * import_fraction;
                    // The progress strip rounds to the nearest percent.
                    if (import_fraction < 1.0f) app->busy_progress = std::min(app->busy_progress, 0.99f);
                } else {
                    app->busy_progress = std::min(0.92f, app->busy_progress + 0.0025f);
                }
                need_paint = true;
            }
            if (!app->toast_text.empty() && now >= app->toast_until_ms) {
                app->toast_text.clear();
                app->toast_layout.Reset();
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
        app->font_hover_slot = -1;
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
    case WM_KILLFOCUS:
        app->CancelToggleKeyCapture();
        return 0;
    case WM_SYSKEYDOWN:
        if (app->capturing_toggle_key && app->HandleToggleKeyCapture(wp)) return 0;
        break;
    case WM_KEYDOWN:
        if (app->capturing_toggle_key && app->HandleToggleKeyCapture(wp)) return 0;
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
    case UiTaskQueue::message:
        app->tasks.Dispatch();
        return 0;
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

int RunManager(const std::wstring& game_root) {
    const auto report_error = [](const wchar_t* title, const std::wstring& detail) {
        const auto text = title + std::wstring(L"\n\n") + detail;
        MessageBoxW(nullptr, text.c_str(), L"SorceryFontHook Settings", MB_OK | MB_ICONERROR);
        return 2;
    };
    EnablePerMonitorDpiAwareness();
    const HRESULT ole_hr = OleInitialize(nullptr);
    if (FAILED(ole_hr)) {
        return report_error(L"无法初始化窗口运行环境。", std::to_wstring(static_cast<unsigned long>(ole_hr)));
    }

    int exit_code = 0;
    {
        SpellbookApp app(game_root);
        if (!app.InitFactories()) {
            OleUninitialize();
            return report_error(L"无法加载汉化管理器图形资源。", L"Direct2D / DirectWrite 资源初始化失败。");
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
            L"SorceryFontHook Settings",
            WS_POPUP | WS_THICKFRAME | WS_SYSMENU | WS_MINIMIZEBOX | WS_CLIPCHILDREN,
            bounds.left, bounds.top, bounds.right - bounds.left, bounds.bottom - bounds.top,
            nullptr, nullptr, inst, &app);
        if (!hwnd) {
            const DWORD err = GetLastError();
            UnregisterClassW(kWindowClass, inst);
            OleUninitialize();
            return report_error(L"无法创建汉化管理器窗口。", std::to_wstring(err));
        }

        const UINT window_dpi = QueryMonitorDpi(hwnd);
        if (GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &mi)) {
            auto rect = centered_bounds(mi.rcWork, window_dpi);
            ConstrainBookWindowRect(rect, WMSZ_RIGHT, mi.rcWork, FramePadding(hwnd), MinimumBook(window_dpi));
            SetWindowPos(hwnd, nullptr, rect.left, rect.top, rect.right - rect.left, rect.bottom - rect.top,
                         SWP_NOZORDER | SWP_NOACTIVATE);
        }
        app.EnsureDeviceResources();
        ShowWindow(hwnd, SW_SHOW);
        UpdateWindow(hwnd);
        app.QueuePageAssets();

        MSG msg{};
        while (msg.message != WM_QUIT) {
            if (!app.NeedsContinuousRender() || IsIconic(hwnd)) {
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
            if (!app.NeedsContinuousRender()) {
                app.RequestRepaint();
                continue;
            }
            if (app.font_picker_transition_until_ms) {
                if (GetTickCount64() >= app.font_picker_transition_until_ms) app.font_picker_transition_until_ms = 0;
                app.dirty_p3_right = true;
            }
            if (app.curl.NeedsContinuousAnimation())
                app.curl.TickFine(MonotonicNowMs(), app.reduced_motion, app.spread);
            ValidateRect(hwnd, nullptr);
            const auto start = MonotonicNowMs();
            app.PaintFrame();
            WaitForCompositor(hwnd, start);
        }
        exit_code = app.exit_code;
        UnregisterClassW(kWindowClass, inst);
    }

    OleUninitialize();
    return exit_code;
}

}  // namespace sfh::launcher

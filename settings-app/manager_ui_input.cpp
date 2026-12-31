#include "manager_ui_layout.h"
#include "ui_layout_rects.h"
#include "sfh/locale.h"

#include <shellapi.h>
#include <tlhelp32.h>
#include <windowsx.h>
#include <algorithm>
#include <cmath>
#include <format>
#include <fstream>
#include <utility>

namespace sfh::launcher {

using namespace ui_layout;

bool GameMayBeRunning() {
    const HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return true;
    PROCESSENTRY32W proc{sizeof(proc)};
    bool found = !Process32FirstW(snap, &proc);
    while (!found) {
        found = CompareStringOrdinal(proc.szExeFile, -1, kGameFilename, -1, TRUE) == CSTR_EQUAL;
        if (!found && !Process32NextW(snap, &proc)) {
            found = GetLastError() != ERROR_NO_MORE_FILES;
            break;
        }
    }
    CloseHandle(snap);
    return found;
}

BookDropTarget::BookDropTarget(SpellbookApp* app) noexcept : app_(app) {}

HRESULT STDMETHODCALLTYPE BookDropTarget::QueryInterface(REFIID riid, void** ppv) {
    if (!ppv) return E_POINTER;
    if (riid == IID_IUnknown || riid == IID_IDropTarget) {
        *ppv = static_cast<IDropTarget*>(this);
        AddRef();
        return S_OK;
    }
    *ppv = nullptr;
    return E_NOINTERFACE;
}

ULONG STDMETHODCALLTYPE BookDropTarget::AddRef() { return static_cast<ULONG>(++ref_); }

ULONG STDMETHODCALLTYPE BookDropTarget::Release() {
    const auto r = static_cast<ULONG>(--ref_);
    if (r == 0) delete this;
    return r;
}

void SpellbookApp::LoadSettingsFromDisk() {
    capturing_toggle_key = false;
    book_text_preview = {};
    ManagerSettings loaded;
    std::wstring err;
    if (load_manager_settings(game_root, loaded, err)) {
        if (!loaded.show_selector.has_value()) loaded.show_selector = false;
        if (!loaded.punctuation_cleanup.has_value()) loaded.punctuation_cleanup = true;
        if (!loaded.high_dpi.has_value()) loaded.high_dpi = true;
        if (!loaded.show_reviewed_progress.has_value()) loaded.show_reviewed_progress = false;
        saved_settings = loaded;
        draft = loaded;
        settings_loaded = true;
    } else {
        load_default_manager_settings(game_root, loaded, err);
        saved_settings = loaded;
        draft = loaded;
        settings_loaded = false;
    }
    SyncIniTextFromDraft();
    MarkPagesDirty();
}

void SpellbookApp::SyncIniTextFromDraft() {
    ini_parse_failed = false;
    ini_text = Utf8ToWide(format_manager_settings_snippet(draft));
    if (edit_ini) {
        syncing_edit = true;
        SetWindowTextW(edit_ini, ini_text.c_str());
        syncing_edit = false;
        ini_surface.snapshot.Reset();
    }
}

bool SpellbookApp::HasUnsavedSettings() const noexcept {
    return ini_parse_failed || IsDirty() || draft.update_mirror_url != saved_settings.update_mirror_url ||
           draft.toggle_key != saved_settings.toggle_key || draft.toggle_enabled != saved_settings.toggle_enabled;
}

bool SpellbookApp::SaveDraftSettings(bool show_toast) {
    if (IsBusy()) return false;
    capturing_toggle_key = false;
    if (edit_ini && IsWindowVisible(edit_ini)) {
        PullIniEditBox(true);
    }
    ManagerSettings parsed = draft;
    std::wstring err;
    if (!parse_manager_settings_snippet(WideToUtf8(ini_text), parsed, err)) {
        ShowToast(err.empty() ? L"配置格式无效" : err);
        return false;
    }
    draft = parsed;
    if (!save_manager_settings(game_root, draft, err)) {
        ShowToast(err.empty() ? L"保存设置失败" : err, 3500);
        exit_code = 7;
        return false;
    }
    if (draft.update_mirror_url != saved_settings.update_mirror_url) locale_offer.reset();
    saved_settings = draft;
    settings_loaded = true;
    exit_code = 0;
    SyncIniTextFromDraft();
    MarkPagesDirty();
    if (show_toast) ShowToast(L"已保存设置");
    RequestRepaint();
    return true;
}

void SpellbookApp::RevertDraftSettings() {
    capturing_toggle_key = false;
    draft = saved_settings;
    SyncIniTextFromDraft();
    MarkPagesDirty();
    ShowToast(L"已撤销修改");
    RequestRepaint();
}

void SpellbookApp::ResetDraftToDefaults() {
    std::wstring err;
    load_default_manager_settings(game_root, draft, err);
    SyncIniTextFromDraft();
    MarkPagesDirty();
    ShowToast(L"已恢复默认配置");
    RequestRepaint();
}

bool SpellbookApp::ConfirmFontPageExit() {
    if (spread != 3 || font_bindings == draft.vector_font_bindings) return true;
    const auto result = MessageBoxW(hwnd, L"字体尚未保存。保存字体?", L"自定义字体",
                                    MB_YESNOCANCEL | MB_DEFBUTTON3 | MB_ICONQUESTION);
    if (result == IDYES) {
        ApplyFontBindings();
        return !font_save_failed;
    }
    if (result != IDNO) return false;
    font_bindings = draft.vector_font_bindings;
    RefreshFontPreview();
    return true;
}

void SpellbookApp::FlipFontSpread(bool open) {
    if (!CanFlip() || curl.animating || FontPickerOpen() || spread != (open ? 1 : 3)) return;
    if (!open && !ConfirmFontPageExit()) return;
    HideAllEdits();
    if (open) {
        font_preview_defaults = LoadVectorFontPreviewDefaults(fs::path(game_root));
        font_bindings = draft.vector_font_bindings;
        font_status.clear();
        font_save_failed = false;
        RefreshFontPreview();
        if (!PrepareFontSpread()) return;
    }
    hover_hit = HitId::none;
    font_hover_slot = -1;
    curl.StartRiffleFine(spread, open ? 3 : 1, 5, open, MonotonicNowMs());
    RequestRepaint();
}

void SpellbookApp::ApplyFontBindings() {
    std::wstring error;
    const bool changed = font_bindings != saved_settings.vector_font_bindings;
    if (!changed && font_bindings == draft.vector_font_bindings) return;
    font_save_failed = changed && !save_font_bindings(game_root, font_bindings, saved_settings.vector_font_bindings, error);
    if (!font_save_failed) {
        saved_settings.vector_font_bindings = draft.vector_font_bindings = font_bindings;
        SyncIniTextFromDraft();
        MarkPagesDirty();
    }
    font_status = font_save_failed ? std::move(error) : L"字体已保存，下次启动游戏生效";
    dirty_p3_left = dirty_p3_right = true;
    RequestRepaint();
}

void SpellbookApp::LaunchGame() {
    if (IsBusy()) return;
    if (mode != AppMode::installed) {
        ShowToast(L"请先点击修复汉化");
        return;
    }
    if (HasUnsavedSettings()) {
        if (!SaveDraftSettings(false)) return;
    }
    if (GameMayBeRunning()) {
        ShowToast(L"请先退出正在运行的游戏");
        return;
    }
    STARTUPINFOW si{sizeof(si)};
    PROCESS_INFORMATION pi{};
    const auto executable = fs::path(game_root) / kGameFilename;
    if (!CreateProcessW(executable.c_str(), nullptr, nullptr, nullptr, FALSE, 0, nullptr,
                        game_root.c_str(), &si, &pi)) {
        const DWORD code = GetLastError();
        error_title = L"游戏启动失败";
        error_detail = executable.wstring() + L"\nWindows 错误码 " + std::to_wstring(code);
        mode = AppMode::error;
        exit_code = 7;
        RequestRepaint();
        return;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    exit_code = 0;
    DestroyWindow(hwnd);
}

void SpellbookApp::CopyDiagnostics() {
    const wchar_t* st_str = L"未安装";
    if (mode == AppMode::installed) st_str = L"已安装";
    else if (mode == AppMode::repair) st_str = L"需修复";
    else if (mode == AppMode::busy) st_str = L"处理中";
    else if (mode == AppMode::error) st_str = L"异常";

    std::wstring diag = L"Sorcery! 汉化管理器诊断\r\n";
    diag += L"状态：" + std::wstring(st_str) + L"\r\n";
    diag += L"目录：" + game_root + L"\r\n";
    auto diagnostics_settings = draft;
    diagnostics_settings.update_mirror_url.clear();
    if (spread == 3) diagnostics_settings.vector_font_bindings = font_bindings;
    diag += L"配置：\r\n" + Utf8ToWide(format_manager_settings_snippet(diagnostics_settings)) + L"\r\n";
    if (!error_title.empty() || !error_detail.empty()) {
        diag += L"异常：" + error_title + L"\r\n" + error_detail + L"\r\n";
    }
    if (spread == 3 && !font_status.empty()) diag += L"\r\n字体配置：" + font_status + L"\r\n";
    if (!glyph_full_report.empty()) diag += L"\r\n--- 缺字详情 ---\r\n" + glyph_full_report + L"\r\n";
    const fs::path log_path = fs::path(game_root) / L"SorceryFontHook\\SorceryFontHook.log";
    std::error_code ec;
    if (fs::is_regular_file(log_path, ec)) {
        std::ifstream in(log_path, std::ios::binary);
        std::string raw((std::istreambuf_iterator<char>(in)), {});
        if (raw.size() > 4000) {
            const auto line_end = raw.find('\n', raw.size() - 4000);
            raw = line_end == raw.npos ? std::string{} : raw.substr(line_end + 1);
        }
        diag += L"\r\n--- 日志末尾 ---\r\n" + Utf8ToWide(raw);
    }
    for (std::size_t scheme = diag.find(L"://"); scheme != diag.npos; scheme = diag.find(L"://", scheme)) {
        const auto begin = scheme == 0 ? diag.npos : diag.find_last_of(L" \t\r\n\"'（(=：", scheme - 1);
        const auto start = begin == diag.npos ? 0 : begin + 1;
        const auto end = diag.find_first_of(L" \t\r\n", scheme + 3);
        diag.replace(start, end == diag.npos ? diag.npos : end - start, L"[URL]");
        scheme = start + 5;
    }
    ShowToast(CopyTextToClipboard(hwnd, diag) ? L"已复制诊断信息" : L"复制失败");
}

Vec2 SpellbookApp::ClientToBook(int mx, int my) const noexcept {
    return ui_layout::ClientToBook(ClientRaster(hwnd), mx, my);
}

Vec2 ui_layout::ClientToBook(const BookRaster& raster, int mx, int my) noexcept {
    mx -= raster.origin.x;
    my -= raster.origin.y;
    const float spine = static_cast<float>(raster.Spine());
    const float x = mx < spine ? mx * kSpineX / spine
        : kSpineX + (mx - spine) * (kBookW - kSpineX) / raster.PagePixels(true).width;
    return {x, my * kBookH / raster.pixels.height};
}

bool SpellbookApp::HasCustomFontBindings() const noexcept {
    const auto assigned = [](const auto& value) { return !value.empty(); };
    return std::ranges::any_of(font_bindings, assigned);
}

HitId SpellbookApp::HitTest(float bx, float by) const noexcept {
    if (bx < 0.0f || by < 0.0f || bx > kBookW || by > kBookH) return HitId::none;
    if (std::hypot(bx - kWindowCloseCenter.x, by - kWindowCloseCenter.y) <= kWindowButtonRadius) return HitId::win_close;
    if (std::hypot(bx - kWindowMinCenter.x, by - kWindowMinCenter.y) <= kWindowButtonRadius) return HitId::win_min;
    if (IsBusy()) {
        if (CanCancelLocaleDownload() && kDownloadCancel.contains(bx, by)) return HitId::inst_update_cancel;
        return HitId::none;
    }
    if (curl.riffle_active) return HitId::none;

    if (spread == 3) {
        const float rx = bx - kSpineX;
        if (FontPickerOpen()) {
            if (font_faces.empty() && kFontSearch.contains(rx, by)) return HitId::font_search;
            if (font_faces.empty() && kFontChinese.contains(rx, by)) return HitId::font_filter;
            if (MaxFontScroll() && kFontScroll.contains(rx, by)) return HitId::font_scroll;
            if (const int row = FontCandidateAt(by); row >= 0) {
                const auto bounds = FontCandidateBounds(row - font_scroll);
                if (bounds.contains(rx, by) && rx < bounds.r) return HitId::font_candidate;
            }
            if (FontFaceActionAvailable() && kFontFaces.contains(rx, by)) return HitId::font_faces;
            if (kFontBrowse.contains(rx, by)) return HitId::font_browse;
            if (kFontCancel.contains(rx, by)) return HitId::font_cancel;
            if (font_selected >= 0 && kFontConfirm.contains(rx, by)) return HitId::font_confirm;
            return HitId::none;
        }
        if (kFontBack.contains(bx, by) || kBookLeftEdge.contains(bx, by)) return HitId::font_back;
        for (const auto& preset : kFontPresetControls) {
            if (preset.bounds.contains(bx, by)) return preset.id;
        }
        if (HasCustomFontBindings() && kFontClearAll.contains(bx, by)) return HitId::font_clear_all;
        if (bx >= kFontLeft && bx <= kFontRight) {
            if (const auto row = FontRowAt(by)) {
                const auto i = *row;
                const auto bounds = FontRowBounds(i);
                if (FontClearBounds(bounds).contains(bx, by))
                    return font_bindings[i].empty() ? HitId::font_row : HitId::font_clear;
                if (FontPickBounds(bounds).contains(bx, by)) return HitId::font_pick;
                return HitId::font_row;
            }
        }
        if ((font_bindings != saved_settings.vector_font_bindings || font_bindings != draft.vector_font_bindings) &&
            kFontApply.contains(rx, by)) {
            return HitId::font_apply;
        }
        if (kFontCopyDiagnostics.contains(rx, by)) return HitId::p1_copy_diag;
        return HitId::none;
    }

    if (CanFlip() && !curl.dragging && !curl.animating) {
        if (spread < 2 && kBookRightEdge.contains(bx, by)) {
            return HitId::edge_right;
        }
        if (spread > 0 && kBookLeftEdge.contains(bx, by)) {
            return HitId::edge_left;
        }
    }
    if (curl.active && (curl.dragging || curl.animating)) return HitId::none;

    // Spread 0
    if (spread == 0) {
        if (mode == AppMode::uninstalled) {
            for (const auto& action : kUninstalledMenu) {
                if (action.bounds.contains(bx, by)) return action.id;
            }
            const auto monster = bmp_mon_uninst ? kMonsterRight : kHomeMonsterLink;
            if (monster.contains(bx - kSpineX, by)) return HitId::p0_monster;
            return HitId::none;
        }

        // Installed / Repair / Error Left Menu
        if (HomeRow(0).contains(bx, by)) return HitId::inst_primary;
        if (HomeRow(1).contains(bx, by)) return HitId::inst_repair;
        if (HomeRow(2, locale_offer ? 1 : 0).contains(bx, by)) return HitId::inst_update;
        if (locale_offer && HomeRow(2, 2).contains(bx, by)) return HitId::inst_update_cancel;
        if (HomeRow(3).contains(bx, by)) return HitId::inst_import;
        if (HomeRow(4, uninstall_confirm ? 1 : 0).contains(bx, by)) {
            return uninstall_confirm ? HitId::inst_confirm_yes : HitId::inst_uninstall;
        }
        if (uninstall_confirm && HomeRow(4, 2).contains(bx, by)) return HitId::inst_confirm_no;
        if (mode == AppMode::error) {
            if (!error_detail.empty() && kErrorDetails.contains(bx, by)) return HitId::error_details;
            if (kErrorCopy.contains(bx, by)) return HitId::error_copy;
        }

        // Spread 0 Right Page interactive targets
        const float rx = bx - kSpineX;
        if (rx >= 0.0f) {
            if (kHomeChoice.contains(rx, by)) return HitId::p0_choice;
            if (bmp_flag_right) {
                const auto r = MapFlagBounds(false, obb.flag_right);
                auto inverse = RightFlagRotation(r);
                inverse.Invert();
                const auto local = inverse.TransformPoint(D2D1::Point2F(rx, by));
                if (r.contains(local.x, local.y)) return HitId::p0_flag_long;
            }
            if (bmp_flag_left && MapFlagBounds(true, obb.flag_left).contains(rx, by)) return HitId::p0_flag_short;

            if (kBodySlider.HitBounds().contains(rx, by)) return HitId::p0_slider_body;
            if (kMapSlider.HitBounds().contains(rx, by)) return HitId::p0_slider_map;

            if (HasUnsavedSettings()) {
                if (kHomeRevert.contains(rx, by)) return HitId::p0_revert;
                if (kHomeSave.contains(rx, by)) return HitId::p0_save;
            }
        }
        return HitId::none;
    }

    // Spread 1 (Settings & Tools)
    if (spread == 1) {
        if (bx < kSpineX) {
            for (const auto& row : kPage1SettingRows) {
                for (std::size_t i = 0; i < row.segments.size(); ++i) {
                    if (row.SegmentBounds(i).contains(bx, by)) return row.segments[i].id;
                }
            }

            for (const auto& control : kSettingsSwitches) {
                if (control.row.contains(bx, by)) return control.id;
            }

            for (const auto& link : kPage1Links) {
                if (link.bounds.contains(bx, by)) return link.id;
            }

            if (HasUnsavedSettings()) {
                if (kSettingsRevert.contains(bx, by)) return HitId::p1_revert;
                if (kSettingsSave.contains(bx, by)) return HitId::p1_save;
            }
        } else {
            const float rx = bx - kSpineX;
            if (kEmphasisBox.contains(rx, by)) return HitId::p1_emphasis_preview;
            if (kGlyphScan.contains(rx, by)) return HitId::p1_glyph_scan;
            if (kGlyphBox.contains(rx, by)) return HitId::p1_glyph_box;
            if (!glyph_pending && !glyph_full_report.empty() && kGlyphSummary.contains(rx, by)) return HitId::p1_glyph_summary;
            if (kIniReset.contains(rx, by)) return HitId::p1_ini_reset;
            if (kIniBox.contains(rx, by)) return HitId::p1_ini_box;
            if (HasUnsavedSettings()) {
                if (kToolsRevert.contains(rx, by)) return HitId::p1_r_revert;
                if (kToolsSave.contains(rx, by)) return HitId::p1_r_save;
            }
        }
        return HitId::none;
    }

    // Spread 2 (Dual Monster Bestiary Gallery)
    return spread == 2 ? HitGallery(bx, by) : HitId::none;
}

void SpellbookApp::UpdateSliderFromBookX(float bx) {
    const auto& slider = active_slider_body ? kBodySlider : kMapSlider;
    auto& value = active_slider_body ? draft.font_scale : draft.map_label_scale;
    const float rx = bx - kSpineX;
    const float ratio = std::clamp((rx - slider.track.l) / (slider.track.r - slider.track.l), 0.0f, 1.0f);
    const float snapped = std::round(std::lerp(slider.min, slider.max, ratio) * 20.0f) / 20.0f;
    if (std::fabs(value - snapped) > 0.001f) {
        value = snapped;
        dirty_p0_right = dirty_p1_right = true;
        RequestRepaint();
    }
}

void SpellbookApp::HandleMouseMove(int mx, int my) {
    const Vec2 b = ClientToBook(mx, my);
    if (font_scroll_grab) {
        const auto thumb = FontScrollThumb();
        const float travel = kFontScroll.b - kFontScroll.t - (thumb.b - thumb.t);
        if (travel > 0.0f) ScrollFontPicker(static_cast<int>(std::lround(
            (b.y - *font_scroll_grab - kFontScroll.t) * MaxFontScroll() / travel)));
        return;
    }
    if (active_slider_body || active_slider_map) {
        UpdateSliderFromBookX(b.x);
        return;
    }
    if (curl.dragging) {
        curl.drag_moved = true;
        const Vec2 pt = ConstrainCurlToSpine(b.x, std::max(b.y, kBookH * 0.42f));
        curl.target_ax = pt.x;
        curl.target_ay = pt.y;
        RequestRepaint();
        return;
    }

    const HitId hit = HitTest(b.x, b.y);
    if (FontPickerOpen()) {
        const int row = hit == HitId::font_candidate ? FontCandidateAt(b.y) : -1;
        if (hit != hover_hit || row != font_hover_row) {
            hover_hit = hit;
            font_hover_row = row;
            RepaintFontPicker();
        }
        return;
    }
    const auto hovered_slot = hit == HitId::font_row || hit == HitId::font_pick || hit == HitId::font_clear
        ? FontRowAt(b.y) : std::nullopt;
    const int slot = hovered_slot ? static_cast<int>(*hovered_slot) : -1;
    if (hit != hover_hit || slot != font_hover_slot) {
        const HitId prev = hover_hit;
        hover_hit = hit;
        font_hover_slot = slot;
        if (spread == 3) dirty_p3_left = dirty_p3_right = true;
        if (prev == HitId::p0_choice || hit == HitId::p0_choice ||
            prev == HitId::p0_monster || hit == HitId::p0_monster ||
            prev == HitId::p0_flag_short || hit == HitId::p0_flag_short ||
            prev == HitId::p0_flag_long || hit == HitId::p0_flag_long ||
            prev == HitId::p0_revert || hit == HitId::p0_revert ||
            prev == HitId::p0_save || hit == HitId::p0_save) {
            dirty_p0_right = true;
        }
        if ((prev >= HitId::p1_body_bold && prev <= HitId::p1_save) ||
            (hit >= HitId::p1_body_bold && hit <= HitId::p1_save)) {
            dirty_p1_left = true;
        }
        if (prev == HitId::p1_emphasis_preview || hit == HitId::p1_emphasis_preview ||
            prev == HitId::p1_glyph_scan || hit == HitId::p1_glyph_scan ||
            prev == HitId::p1_glyph_summary || hit == HitId::p1_glyph_summary ||
            prev == HitId::p1_ini_reset || hit == HitId::p1_ini_reset ||
            prev == HitId::p1_r_revert || hit == HitId::p1_r_revert ||
            prev == HitId::p1_r_save || hit == HitId::p1_r_save) {
            dirty_p1_right = true;
        }

        // Right-edge hover corner dog-ear curl ONLY (ZERO left-edge hover curl!)
        if (hit == HitId::edge_right && CanFlip() && !curl.animating && spread < 2) {
            HideAllEdits();
            curl.pair = spread;
            curl.hover_peel = true;
            if (!curl.active) {
                curl.ax = kLeafX1;
                curl.ay = kLeafY1;
                curl.active = true;
            }
            const Vec2 pt = ConstrainCurlToSpine(kLeafX1 - 68.0f, kLeafY1 - 52.0f);
            curl.target_ax = pt.x;
            curl.target_ay = pt.y;
        } else if (curl.hover_peel && hit != HitId::edge_right && !curl.dragging && !curl.animating) {
            curl.hover_peel = false;
            curl.target_ax = kLeafX1;
            curl.target_ay = kLeafY1;
        }
        RequestRepaint();
    }
}

void SpellbookApp::CancelToggleKeyCapture() {
    if (!capturing_toggle_key) return;
    capturing_toggle_key = false;
    dirty_p1_left = true;
    RequestRepaint();
}

bool SpellbookApp::HandleToggleKeyCapture(WPARAM vk) {
    if (!capturing_toggle_key) return false;
    if (vk == VK_ESCAPE) {
        CancelToggleKeyCapture();
        return true;
    }
    const auto formatted = FormatToggleKeyIniValue(static_cast<unsigned>(vk));
    if (formatted.empty()) return true;
    capturing_toggle_key = false;
    draft.toggle_enabled = true;
    draft.toggle_key = formatted;
    SyncIniTextFromDraft();
    MarkPagesDirty();
    RequestRepaint();
    return true;
}

void SpellbookApp::SelectSettingSegment(HitId hit) {
    if (hit == HitId::p1_toggle_off) {
        const bool was_capturing = std::exchange(capturing_toggle_key, false);
        if (!draft.toggle_enabled) {
            if (was_capturing) {
                dirty_p1_left = true;
                RequestRepaint();
            }
            return;
        }
        draft.toggle_enabled = false;
        SyncIniTextFromDraft();
        MarkPagesDirty();
        RequestRepaint();
        return;
    }
    if (hit == HitId::p1_toggle_key) {
        if (capturing_toggle_key) {
            CancelToggleKeyCapture();
            return;
        }
        if (!draft.toggle_enabled) {
            draft.toggle_enabled = true;
            if (parse_toggle_key(draft.toggle_key) == 0) draft.toggle_key = "Q";
            SyncIniTextFromDraft();
            MarkPagesDirty();
            RequestRepaint();
            return;
        }
        HideAllEdits();
        capturing_toggle_key = true;
        if (hwnd) SetFocus(hwnd);
        dirty_p1_left = true;
        RequestRepaint();
        return;
    }
    CancelToggleKeyCapture();
    if (hit == HitId::p1_mirror_official) {
        if (draft.update_mirror_url.empty()) return;
        draft.update_mirror_url.clear();
        SyncIniTextFromDraft();
        MarkPagesDirty();
        RequestRepaint();
        return;
    }
    if (hit == HitId::p1_mirror_preset) {
        const auto current = MirrorPresetIndex(draft.update_mirror_url);
        const std::size_t next = current ? (*current + 1) % std::size(kMirrorPresets) : 0;
        draft.update_mirror_url = kMirrorPresets[next].url;
        SyncIniTextFromDraft();
        MarkPagesDirty();
        RequestRepaint();
        return;
    }
    for (const auto& row : kPage1SettingRows) {
        for (const auto& segment : row.segments) {
            if (segment.id != hit) continue;
            if (row.IsSelected(draft, segment)) return;
            auto& value = draft.*row.value;
            if (row.value == &ManagerSettings::typography_mode &&
                draft.cjk_latin_spacing == (value != L"off")) {
                draft.cjk_latin_spacing = std::wstring_view(segment.value) != L"off";
            }
            value = segment.value;
            SyncIniTextFromDraft();
            MarkPagesDirty();
            RequestRepaint();
            return;
        }
    }
}

void SpellbookApp::HandleLButtonDown(int mx, int my) {
    const Vec2 b = ClientToBook(mx, my);
    const HitId hit = HitTest(b.x, b.y);
    if (capturing_toggle_key && hit != HitId::p1_toggle_key) {
        CancelToggleKeyCapture();
    }
    if (FontPickerOpen() && hit != HitId::win_close && hit != HitId::win_min) {
        if (hit == HitId::font_candidate) {
            font_key_focus = HitId::font_candidate;
            SetFocus(hwnd);
            SelectFontCandidate(FontCandidateAt(b.y));
        } else if (hit == HitId::font_scroll) {
            const auto thumb = FontScrollThumb();
            if (b.y >= thumb.t && b.y <= thumb.b) {
                font_scroll_grab = b.y - thumb.t;
                SetCapture(hwnd);
                RepaintFontPicker();
            } else {
                ScrollFontPicker(font_scroll + (b.y < thumb.t ? -kFontVisibleRows : kFontVisibleRows));
            }
        } else {
            ActivateFontPickerControl(hit);
        }
        return;
    }
    if (hit != HitId::p1_glyph_box && hit != HitId::p1_ini_box) {
        HideAllEdits();
    }

    if (hit == HitId::p1_emphasis_preview) return;
    if (hit == HitId::none) {
        if (curl.riffle_active) return;
        // Drag borderless book window cleanly from any empty cover/margin area
        ReleaseCapture();
        SendMessageW(hwnd, WM_NCLBUTTONDOWN, HTCAPTION, 0);
        return;
    }
    if (hit == HitId::win_min) {
        ShowWindow(hwnd, SW_MINIMIZE);
        return;
    }
    if (hit == HitId::win_close) {
        SendMessageW(hwnd, WM_CLOSE, 0, 0);
        return;
    }
    if (hit == HitId::edge_right || hit == HitId::edge_left) {
        if (!CanFlip()) return;
        const bool is_right = (hit == HitId::edge_right);
        const int pair = is_right ? spread : (spread - 1);
        if (pair < 0 || pair > 1) return;
        HideAllEdits();
        curl.animating = false;
        curl.hover_peel = false;
        curl.dragging = true;
        curl.drag_moved = false;
        curl.drag_from_right = is_right;
        if (!curl.active || curl.pair != pair) {
            curl.pair = pair;
            curl.ax = is_right ? (kLeafX1 - 8.0f) : (kSpineX - kLeafW + 8.0f);
            curl.ay = kLeafY1 - 6.0f;
            curl.active = true;
        }
        const Vec2 pt = ConstrainCurlToSpine(b.x, std::max(b.y, kBookH * 0.56f));
        curl.target_ax = pt.x;
        curl.target_ay = pt.y;
        SetCapture(hwnd);
        RequestRepaint();
        return;
    }
    if (hit == HitId::p0_slider_body) {
        active_slider_body = true;
        SetCapture(hwnd);
        UpdateSliderFromBookX(b.x);
        return;
    }
    if (hit == HitId::p0_slider_map) {
        active_slider_map = true;
        SetCapture(hwnd);
        UpdateSliderFromBookX(b.x);
        return;
    }
    if (hit >= HitId::p1_body_bold && hit <= HitId::p1_mirror_preset) {
        SelectSettingSegment(hit);
        return;
    }

    for (const auto& control : kSettingsSwitches) {
        if (hit != control.id) continue;
        auto& value = draft.*control.value;
        value = !value.value_or(control.initial);
        SyncIniTextFromDraft();
        MarkPagesDirty();
        RequestRepaint();
        return;
    }

    switch (hit) {
    case HitId::uninst_install:
        StartOverlayChange(true);
        break;
    case HitId::uninst_import:
    case HitId::inst_import: {
        if (GameMayBeRunning()) {
            ShowToast(L"请先退出正在运行的游戏");
            break;
        }
        std::wstring picked;
        if (PickImportFileDialog(hwnd, picked)) StartPackImport(picked);
        break;
    }
    case HitId::inst_primary:
        if (mode == AppMode::repair) {
            ShowToast(L"请先点击修复汉化");
        } else {
            LaunchGame();
        }
        break;
    case HitId::inst_repair:
        StartOverlayChange(true);
        break;
    case HitId::inst_update:
        StartLocaleUpdate();
        break;
    case HitId::inst_update_cancel:
        if (CanCancelLocaleDownload()) {
            cancel_locale_update.store(true);
            busy_stage_text = L"正在取消下载…";
            hover_hit = HitId::none;
        } else {
            locale_offer.reset();
        }
        RequestRepaint();
        break;
    case HitId::inst_uninstall:
        uninstall_confirm = true;
        RequestRepaint();
        break;
    case HitId::inst_confirm_yes:
        StartOverlayChange(false);
        break;
    case HitId::inst_confirm_no:
        uninstall_confirm = false;
        RequestRepaint();
        break;
    case HitId::error_details:
        MessageBoxW(hwnd, error_detail.c_str(), error_title.c_str(), MB_OK | MB_ICONERROR);
        break;
    case HitId::error_copy:
        CopyDiagnostics();
        break;
    case HitId::p0_monster:
        ShuffleMonster(0);
        break;
    case HitId::p0_choice:
        ++choice_idx;
        dirty_p0_right = true;
        RequestRepaint();
        break;
    case HitId::p0_flag_short:
        ++short_flag_idx;
        dirty_p0_right = true;
        RequestRepaint();
        break;
    case HitId::p0_flag_long:
        ++long_flag_idx;
        dirty_p0_right = true;
        RequestRepaint();
        break;
    case HitId::p0_revert:
    case HitId::p1_revert:
    case HitId::p1_r_revert:
        RevertDraftSettings();
        break;
    case HitId::p0_save:
    case HitId::p1_save:
    case HitId::p1_r_save:
        SaveDraftSettings(true);
        break;
    case HitId::p1_font_builder:
        FlipFontSpread(true);
        break;
    case HitId::font_back:
        FlipFontSpread(false);
        break;
    case HitId::font_preset_body:
    case HitId::font_preset_ui:
    case HitId::font_preset_choices:
    case HitId::font_preset_all:
        OpenFontPicker(hit, hit == HitId::font_preset_ui ? 4 : hit == HitId::font_preset_choices ? 3 : 0);
        break;
    case HitId::font_clear_all:
        font_bindings = {};
        font_status.clear();
        RefreshFontPreview();
        break;
    case HitId::font_row:
    case HitId::font_pick:
    case HitId::font_clear: {
        const auto row = FontRowAt(b.y);
        if (!row) break;
        if (hit == HitId::font_pick) {
            OpenFontPicker(hit, *row);
            break;
        }
        font_focus = *row;
        if (hit == HitId::font_clear) {
            font_bindings[font_focus].clear();
            font_status.clear();
        }
        RefreshFontPreview();
        break;
    }
    case HitId::font_apply:
        ApplyFontBindings();
        break;
    case HitId::p1_open_log: {
        const fs::path log_p = fs::path(game_root) / L"SorceryFontHook\\SorceryFontHook.log";
        std::error_code ec;
        if (fs::is_regular_file(log_p, ec)) {
            ShellExecuteW(hwnd, L"open", log_p.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        } else {
            ShowToast(L"尚未生成日志文件");
        }
        break;
    }
    case HitId::p1_open_dir:
        ShellExecuteW(hwnd, L"open", game_root.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        break;
    case HitId::p1_copy_diag:
        CopyDiagnostics();
        break;
    case HitId::p1_glyph_scan:
        if (glyph_pending) scan_pack_after_glyph_check = true;
        else StartGlyphCheck(true);
        break;
    case HitId::p1_glyph_box:
        ShowGlyphEdit();
        break;
    case HitId::p1_glyph_summary:
        if (glyph_summary.ends_with(L"详细信息")) {
            MessageBoxW(hwnd, glyph_full_report.c_str(), L"缺字检测", MB_OK | MB_ICONINFORMATION);
        } else if (!glyph_full_report.empty()) {
            CopyTextToClipboard(hwnd, glyph_full_report);
            ShowToast(L"已复制缺字详情");
        }
        break;
    case HitId::p1_ini_reset:
        ResetDraftToDefaults();
        break;
    case HitId::p1_ini_box:
        ShowIniEdit();
        break;
    case HitId::p2_monster_left:
        ShuffleMonster(1);
        break;
    case HitId::p2_monster_right:
        ShuffleMonster(2);
        break;
    default:
        break;
    }
}

void SpellbookApp::HandleLButtonDblClk(int mx, int my) {
    const Vec2 b = ClientToBook(mx, my);
    const HitId hit = HitTest(b.x, b.y);
    if (FontPickerOpen()) {
        if (hit == HitId::font_candidate) {
            SelectFontCandidate(FontCandidateAt(b.y));
            ConfirmFontPicker(FontPickerBinding());
        }
        return;
    }
    if (hit == HitId::p0_slider_body || hit == HitId::p0_slider_map) {
        ManagerSettings defs;
        std::wstring err;
        load_default_manager_settings(game_root, defs, err);
        if (hit == HitId::p0_slider_body) draft.font_scale = defs.font_scale;
        else draft.map_label_scale = defs.map_label_scale;
        SyncIniTextFromDraft();
        MarkPagesDirty();
        RequestRepaint();
    }
}

void SpellbookApp::HandleLButtonUp() {
    if (font_scroll_grab) {
        font_scroll_grab.reset();
        ReleaseCapture();
        RepaintFontPicker();
        return;
    }
    if (active_slider_body || active_slider_map) {
        active_slider_body = false;
        active_slider_map = false;
        SyncIniTextFromDraft();
        MarkPagesDirty();
        ReleaseCapture();
        RequestRepaint();
        return;
    }
    if (curl.dragging) {
        curl.dragging = false;
        ReleaseCapture();
        const double now = MonotonicNowMs();
        if (!curl.drag_moved) {
            curl.StartFlipFine(spread, curl.drag_from_right ? (curl.pair + 1) : curl.pair, now);
        } else {
            const bool passed_mid = (curl.ax < kSpineX + kLeafW * 0.10f);
            curl.StartFlipFine(spread, passed_mid ? (curl.pair + 1) : curl.pair, now);
        }
        RequestRepaint();
    }
}

void SpellbookApp::HandleMouseWheel(short delta) {
    if (FontPickerOpen()) {
        HandleFontPickerWheel(delta);
        return;
    }
    if (!CanFlip() || curl.animating) return;
    if (spread == 3) {
        if (delta > 0) FlipFontSpread(false);
        return;
    }
    const double now = MonotonicNowMs();
    if (now < wheel_lock_until_ms) return;
    CancelToggleKeyCapture();
    HideAllEdits();
    if (delta < 0 && spread < 2) {
        wheel_lock_until_ms = now + 400;
        curl.StartFlipFine(spread, spread + 1, now);
        RequestRepaint();
    } else if (delta > 0 && spread > 0) {
        wheel_lock_until_ms = now + 400;
        curl.StartFlipFine(spread, spread - 1, now);
        RequestRepaint();
    }
}

std::optional<size_t> FontRowAt(float y) noexcept {
    for (size_t i = 0; i < std::size(kFontRowY); ++i) {
        const auto row = FontRowBounds(i);
        if (y >= row.t && y < row.b) return i;
    }
    return std::nullopt;
}

bool ExtractSingleDropPath(IDataObject* data, std::wstring& out) {
    if (!data) return false;
    FORMATETC fmt{CF_HDROP, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
    STGMEDIUM stg{};
    if (FAILED(data->GetData(&fmt, &stg))) return false;
    bool ok = false;
    if (HDROP hdrop = static_cast<HDROP>(GlobalLock(stg.hGlobal))) {
        const UINT count = DragQueryFileW(hdrop, 0xFFFFFFFFu, nullptr, 0);
        if (count >= 1) {
            const UINT len = DragQueryFileW(hdrop, 0, nullptr, 0);
            if (len > 0) {
                out.assign(len, L'\0');
                DragQueryFileW(hdrop, 0, out.data(), len + 1);
                ok = true;
            }
        }
        GlobalUnlock(stg.hGlobal);
    }
    ReleaseStgMedium(&stg);
    return ok;
}

HRESULT STDMETHODCALLTYPE BookDropTarget::DragEnter(IDataObject* data, DWORD, POINTL, DWORD* effect) {
    std::wstring dummy;
    accepts_ = (app_ && app_->CanDropImport() && ExtractSingleDropPath(data, dummy));
    *effect = accepts_ ? DROPEFFECT_COPY : DROPEFFECT_NONE;
    if (accepts_ && app_) {
        app_->drop_hover = true;
        app_->RequestRepaint();
    }
    return S_OK;
}

HRESULT STDMETHODCALLTYPE BookDropTarget::DragOver(DWORD, POINTL, DWORD* effect) {
    *effect = (accepts_ && app_ && app_->CanDropImport()) ? DROPEFFECT_COPY : DROPEFFECT_NONE;
    return S_OK;
}

HRESULT STDMETHODCALLTYPE BookDropTarget::DragLeave() {
    accepts_ = false;
    if (app_ && app_->drop_hover) {
        app_->drop_hover = false;
        app_->RequestRepaint();
    }
    return S_OK;
}

HRESULT STDMETHODCALLTYPE BookDropTarget::Drop(IDataObject* data, DWORD, POINTL, DWORD* effect) {
    if (app_ && app_->drop_hover) {
        app_->drop_hover = false;
        app_->RequestRepaint();
    }
    std::wstring path;
    if (app_ && app_->CanDropImport() && ExtractSingleDropPath(data, path)) {
        *effect = app_->StartPackImport(path) ? DROPEFFECT_COPY : DROPEFFECT_NONE;
    } else {
        *effect = DROPEFFECT_NONE;
    }
    accepts_ = false;
    return S_OK;
}

}  // namespace sfh::launcher

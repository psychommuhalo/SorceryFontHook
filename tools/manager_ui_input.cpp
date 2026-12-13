#include "manager_ui_layout.h"

#include <shellapi.h>
#include <tlhelp32.h>
#include <windowsx.h>
#include <algorithm>
#include <cmath>
#include <format>
#include <fstream>
#include <utility>

namespace sfh::launcher {

bool GameMayBeRunning() {
    const HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return true;
    PROCESSENTRY32W proc{sizeof(proc)};
    bool found = !Process32FirstW(snap, &proc);
    while (!found) {
        found = EqualsIgnoreCase(proc.szExeFile, kGameFilename) ||
                EqualsIgnoreCase(proc.szExeFile, kOriginalGameFilename);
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
    ManagerSettings loaded;
    std::wstring err;
    if (load_manager_settings(paths.directory, loaded, err)) {
        if (!loaded.show_selector.has_value()) loaded.show_selector = false;
        if (!loaded.punctuation_cleanup.has_value()) loaded.punctuation_cleanup = true;
        if (!loaded.dynamic_sentence_layout.has_value()) loaded.dynamic_sentence_layout = true;
        saved_settings = loaded;
        draft = loaded;
        settings_loaded = true;
    } else {
        load_default_manager_settings(paths.directory, loaded, err);
        saved_settings = loaded;
        draft = loaded;
        settings_loaded = false;
    }
    SyncIniTextFromDraft();
    MarkPagesDirty();
}

void SpellbookApp::SyncIniTextFromDraft() {
    ini_text = Utf8ToWide(format_manager_settings_snippet(draft));
    if (edit_ini) {
        syncing_edit = true;
        SetWindowTextW(edit_ini, ini_text.c_str());
        syncing_edit = false;
        ini_surface.snapshot.Reset();
    }
}

bool SpellbookApp::SaveDraftSettings(bool show_toast) {
    if (IsBusy()) return false;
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
    const auto save = mode == AppMode::installed || mode == AppMode::repair
        ? materialize_and_save_manager_settings : save_manager_settings;
    if (!save(paths.directory, draft, err)) {
        ShowToast(err.empty() ? L"保存设置失败" : err, 3500);
        exit_code = 7;
        return false;
    }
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
    draft = saved_settings;
    SyncIniTextFromDraft();
    MarkPagesDirty();
    ShowToast(L"已撤销修改");
    RequestRepaint();
}

void SpellbookApp::ResetDraftToDefaults() {
    std::wstring err;
    load_default_manager_settings(paths.directory, draft, err);
    SyncIniTextFromDraft();
    MarkPagesDirty();
    ShowToast(L"已恢复默认配置");
    RequestRepaint();
}

void SpellbookApp::FlipFontSpread(bool open) {
    if (!CanFlip() || curl.animating || spread != (open ? 1 : 3)) return;
    HideAllEdits();
    if (open) {
        font_preview_defaults = LoadVectorFontPreviewDefaults(fs::path(paths.directory));
        font_bindings = draft.vector_font_bindings;
        font_status.clear();
        RefreshFontPreview();
    }
    hover_hit = HitId::none;
    curl.StartRiffleFine(spread, open ? 3 : 1, 5, open, MonotonicNowMs());
    RequestRepaint();
}

void SpellbookApp::ApplyFontBindings() {
    if (font_bindings == saved_settings.vector_font_bindings) return;
    std::wstring error;
    font_save_failed = !save_font_bindings(paths.directory, font_bindings, saved_settings.vector_font_bindings, error);
    if (!font_save_failed) {
        saved_settings.vector_font_bindings = draft.vector_font_bindings = font_bindings;
        SyncIniTextFromDraft();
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
    if (IsDirty()) {
        if (!SaveDraftSettings(false)) return;
    }
    if (GameMayBeRunning()) {
        ShowToast(L"请先退出正在运行的游戏");
        return;
    }
    STARTUPINFOW si{sizeof(si)};
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(paths.game_path.c_str(), nullptr, nullptr, nullptr, FALSE, 0, nullptr,
                        paths.directory.c_str(), &si, &pi)) {
        const DWORD code = GetLastError();
        error_title = L"游戏启动失败";
        error_detail = paths.game_path + L"\nWindows 错误码 " + std::to_wstring(code);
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
    diag += L"目录：" + paths.directory + L"\r\n";
    diag += L"配置：\r\n" + ini_text + L"\r\n";
    if (!error_title.empty() || !error_detail.empty()) {
        diag += L"异常：" + error_title + L"\r\n" + error_detail + L"\r\n";
    }
    const fs::path log_path = fs::path(paths.directory) / L"SorceryFontHook\\SorceryFontHook.log";
    std::error_code ec;
    if (fs::is_regular_file(log_path, ec)) {
        std::ifstream in(log_path, std::ios::binary);
        std::string raw((std::istreambuf_iterator<char>(in)), {});
        if (raw.size() > 4000) raw = raw.substr(raw.size() - 4000);
        diag += L"\r\n--- 日志末尾 ---\r\n" + Utf8ToWide(raw);
    }
    CopyTextToClipboard(hwnd, diag);
    ShowToast(L"已复制诊断信息");
}

Vec2 SpellbookApp::ClientToBook(int mx, int my) const noexcept {
    const auto raster = ClientRaster(hwnd);
    const float spine = static_cast<float>(raster.Spine());
    const float x = mx < spine ? mx * kSpineX / spine
        : kSpineX + (mx - spine) * (kBookW - kSpineX) / raster.PagePixels(true).width;
    return {x, my * kBookH / raster.pixels.height};
}

bool SpellbookApp::HasCustomFontBindings() const noexcept {
    const auto assigned = [](const auto& value) { return !value.empty(); };
    return std::ranges::any_of(font_bindings, assigned) ||
           std::ranges::any_of(saved_settings.vector_font_bindings, assigned);
}

HitId SpellbookApp::HitTest(float bx, float by) const noexcept {
    if (std::hypot(bx - (kBookW - 40.0f), by - 36.0f) <= 20.0f) return HitId::win_close;
    if (std::hypot(bx - (kBookW - 82.0f), by - 36.0f) <= 20.0f) return HitId::win_min;
    if (IsBusy()) return HitId::none;
    if (curl.riffle_active) return HitId::none;

    if (spread == 3) {
        const float rx = bx - kSpineX;
        if (FontPickerOpen()) {
            if (font_faces.empty() && kFontSearch.contains(rx, by)) return HitId::font_search;
            if (font_faces.empty() && kFontChinese.contains(rx, by)) return HitId::font_filter;
            if (MaxFontScroll() && kFontScroll.contains(rx, by)) return HitId::font_scroll;
            if (kFontList.contains(rx, by) && by < kFontList.b && rx < kFontScroll.l && FontCandidateAt(by) >= 0) {
                return HitId::font_candidate;
            }
            if (FontFaceActionAvailable() && kFontFaces.contains(rx, by)) return HitId::font_faces;
            if (kFontBrowse.contains(rx, by)) return HitId::font_browse;
            if (kFontCancel.contains(rx, by)) return HitId::font_cancel;
            if (font_selected >= 0 && kFontConfirm.contains(rx, by)) return HitId::font_confirm;
            return HitId::none;
        }
        if (kFontBack.contains(bx, by) || (bx <= kBookW * 0.09f && by >= kBookH * 0.12f && by <= kBookH * 0.92f)) {
            return HitId::font_back;
        }
        if (kFontPresets[0].contains(bx, by)) return HitId::font_preset_body;
        if (kFontPresets[1].contains(bx, by)) return HitId::font_preset_ui;
        if (kFontPresets[2].contains(bx, by)) return HitId::font_preset_choices;
        if (kFontPresets[3].contains(bx, by)) return HitId::font_preset_all;
        if (HasCustomFontBindings() && kFontClearAll.contains(bx, by)) return HitId::font_clear_all;
        if (bx >= kFontLeft && bx <= kFontRight) {
            if (const auto row = FontRowAt(by)) {
                const auto i = *row;
                if (bx >= kFontClearX) return font_bindings[i].empty() ? HitId::font_row : HitId::font_clear;
                if (bx >= kFontChooseX) return HitId::font_pick;
                return HitId::font_row;
            }
        }
        if (font_bindings != saved_settings.vector_font_bindings && kFontApply.contains(rx, by)) {
            return HitId::font_apply;
        }
        return HitId::none;
    }

    if (CanFlip() && !curl.dragging && !curl.animating) {
        if (spread < 2 && bx >= kBookW * 0.91f && by >= kBookH * 0.12f && by <= kBookH * 0.92f) {
            return HitId::edge_right;
        }
        if (spread > 0 && bx <= kBookW * 0.09f && by >= kBookH * 0.12f && by <= kBookH * 0.92f) {
            return HitId::edge_left;
        }
    }
    if (curl.active && (curl.dragging || curl.animating)) return HitId::none;

    // Spread 0
    if (spread == 0) {
        const float ix0 = kPageW * 0.164f;
        const float ix1 = kPageW * (1.0f - 0.112f);
        const float iy0 = kPageH * 0.094f;
        const float iy1 = kPageH * (1.0f - 0.092f);
        const float iw = ix1 - ix0;
        const float ih = iy1 - iy0;

        if (mode == AppMode::uninstalled) {
            const float y1 = iy0 + ih * 0.470f;
            const float y2 = iy0 + ih * 0.590f;
            if (RectF{ix0 + 30.0f, y1 - 28.0f, ix1 - 30.0f, y1 + 28.0f}.contains(bx, by)) return HitId::uninst_install;
            if (RectF{ix0 + 30.0f, y2 - 28.0f, ix1 - 30.0f, y2 + 28.0f}.contains(bx, by)) return HitId::uninst_import;
            if (RectF{kSpineX + kPageW * 0.14f, kPageH * 0.13f, kSpineX + kPageW * 0.80f, kPageH * 0.86f}.contains(bx, by)) {
                return HitId::p0_monster;
            }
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
            const RectF er{ix1 - iw * 0.03f - 114.0f, iy1 - ih * 0.195f, ix1 - iw * 0.03f, iy1 - ih * 0.085f};
            if (er.contains(bx, by)) return HitId::error_copy;
        }

        // Spread 0 Right Page interactive targets
        const float rx = bx - kSpineX;
        if (rx >= 0.0f) {
            if (RectF{kPageW * 0.145f, kPageH * 0.354f, kPageW * 0.800f, kPageH * 0.400f}.contains(rx, by)) return HitId::p0_choice;
            if (bmp_flag_right) {
                const auto r = MapFlagBounds(false, obb.flag_right);
                auto inverse = RightFlagRotation(r);
                inverse.Invert();
                const auto local = inverse.TransformPoint(D2D1::Point2F(rx, by));
                if (r.contains(local.x, local.y)) return HitId::p0_flag_long;
            }
            if (bmp_flag_left && MapFlagBounds(true, obb.flag_left).contains(rx, by)) return HitId::p0_flag_short;

            const float ty = kPageH * 0.774f + 32.0f;
            if (RectF{kPageW * 0.143f - 12.0f, ty - 20.0f, kPageW * 0.143f + 216.0f, ty + 24.0f}.contains(rx, by)) return HitId::p0_slider_body;
            if (RectF{kPageW * 0.498f - 12.0f, ty - 20.0f, kPageW * 0.498f + 216.0f, ty + 24.0f}.contains(rx, by)) return HitId::p0_slider_map;

            if (IsDirty()) {
                if (RectF{kPageW * 0.135f, kPageH * 0.848f, kPageW * 0.228f, kPageH * 0.896f}.contains(rx, by)) return HitId::p0_revert;
                if (RectF{kPageW * 0.236f, kPageH * 0.848f, kPageW * 0.338f, kPageH * 0.896f}.contains(rx, by)) return HitId::p0_save;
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

            if (RectF{kPageW * 0.195f, kPageH * kPage1SelectorY - 22.0f, kPageW * 0.860f, kPageH * kPage1SelectorY + 22.0f}.contains(bx, by)) return HitId::p1_sw_selector;
            if (RectF{kPageW * 0.195f, kPageH * kPage1PunctuationY - 22.0f, kPageW * 0.860f, kPageH * kPage1PunctuationY + 22.0f}.contains(bx, by)) return HitId::p1_sw_punct;
            if (RectF{kPageW * 0.195f, kPageH * kPage1DynamicY - 22.0f, kPageW * 0.860f, kPageH * kPage1DynamicY + 22.0f}.contains(bx, by)) return HitId::p1_sw_dynamic;

            for (const auto& link : kPage1Links) {
                if (link.bounds.contains(bx, by)) return link.id;
            }

            if (IsDirty()) {
                if (RectF{kPageW * 0.64f, kPageH * 0.848f, kPageW * 0.750f, kPageH * 0.896f}.contains(bx, by)) return HitId::p1_revert;
                if (RectF{kPageW * 0.755f, kPageH * 0.848f, kPageW * 0.860f, kPageH * 0.896f}.contains(bx, by)) return HitId::p1_save;
            }
        } else {
            const float rx = bx - kSpineX;
            if (kEmphasisBox.contains(rx, by)) return HitId::p1_emphasis_preview;
            if (rx >= kToolsRight - 140.0f && kGlyphTitle.contains(rx, by)) return HitId::p1_glyph_scan;
            if (kGlyphBox.contains(rx, by)) return HitId::p1_glyph_box;
            if (kGlyphSummary.contains(rx, by)) return HitId::p1_glyph_summary;
            if (rx >= kToolsRight - 120.0f && kIniTitle.contains(rx, by)) return HitId::p1_ini_reset;
            if (kIniBox.contains(rx, by)) return HitId::p1_ini_box;
            if (IsDirty()) {
                if (kToolsRevert.contains(rx, by)) return HitId::p1_r_revert;
                if (kToolsSave.contains(rx, by)) return HitId::p1_r_save;
            }
        }
        return HitId::none;
    }

    // Spread 2 (Dual Monster Bestiary Gallery)
    if (spread == 2) {
        if (RectF{kPageW * 0.18f, kPageH * 0.13f, kPageW * 0.86f, kPageH * 0.86f}.contains(bx, by)) return HitId::p2_monster_left;
        if (RectF{kSpineX + kPageW * 0.14f, kPageH * 0.13f, kSpineX + kPageW * 0.80f, kPageH * 0.86f}.contains(bx, by)) return HitId::p2_monster_right;
    }
    return HitId::none;
}

void SpellbookApp::UpdateSliderFromBookX(float bx) {
    const float rx = bx - kSpineX;
    if (active_slider_body) {
        const float x0 = kPageW * 0.143f;
        const float ratio = std::clamp((rx - x0) / 204.0f, 0.0f, 1.0f);
        const float snapped = std::round((0.50f + ratio * 1.50f) * 20.0f) / 20.0f;
        if (std::fabs(draft.font_scale - snapped) > 0.001f) {
            draft.font_scale = snapped;
            dirty_p0_right = true;
            RequestRepaint();
        }
    } else if (active_slider_map) {
        const float x0 = kPageW * 0.498f;
        const float ratio = std::clamp((rx - x0) / 204.0f, 0.0f, 1.0f);
        const float snapped = std::round((0.50f + ratio * 2.50f) * 20.0f) / 20.0f;
        if (std::fabs(draft.map_label_scale - snapped) > 0.001f) {
            draft.map_label_scale = snapped;
            dirty_p0_right = true;
            RequestRepaint();
        }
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
    if (hit != hover_hit) {
        const HitId prev = hover_hit;
        hover_hit = hit;
        if (spread == 3) dirty_p3_left = dirty_p3_right = true;
        if (prev == HitId::p0_choice || hit == HitId::p0_choice ||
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

void SpellbookApp::HandleLButtonDown(int mx, int my) {
    const Vec2 b = ClientToBook(mx, my);
    const HitId hit = HitTest(b.x, b.y);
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

    if (hit == HitId::none || hit == HitId::p1_emphasis_preview) {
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
    if (hit >= HitId::p1_body_bold && hit <= HitId::p1_lang_en) {
        for (const auto& row : kPage1SettingRows) {
            for (const auto& segment : row.segments) {
                if (segment.id != hit) continue;
                auto& value = draft.*row.value;
                if (value == segment.value) return;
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

    switch (hit) {
    case HitId::uninst_install:
        StartInstallOrUninstall(EntryRole::install);
        break;
    case HitId::uninst_import:
    case HitId::inst_import: {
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
        StartInstallOrUninstall(EntryRole::install);
        break;
    case HitId::inst_update:
        StartLocaleUpdate();
        break;
    case HitId::inst_update_cancel:
        locale_offer.reset();
        RequestRepaint();
        break;
    case HitId::inst_uninstall:
        uninstall_confirm = true;
        RequestRepaint();
        break;
    case HitId::inst_confirm_yes:
        StartInstallOrUninstall(EntryRole::uninstall);
        break;
    case HitId::inst_confirm_no:
        uninstall_confirm = false;
        RequestRepaint();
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
    case HitId::p1_sw_selector:
        draft.show_selector = !draft.show_selector.value_or(false);
        SyncIniTextFromDraft();
        MarkPagesDirty();
        RequestRepaint();
        break;
    case HitId::p1_sw_punct:
        draft.punctuation_cleanup = !draft.punctuation_cleanup.value_or(true);
        SyncIniTextFromDraft();
        MarkPagesDirty();
        RequestRepaint();
        break;
    case HitId::p1_sw_dynamic:
        draft.dynamic_sentence_layout = !draft.dynamic_sentence_layout.value_or(true);
        SyncIniTextFromDraft();
        MarkPagesDirty();
        RequestRepaint();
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
        ApplyFontBindings();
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
        const fs::path log_p = fs::path(paths.directory) / L"SorceryFontHook\\SorceryFontHook.log";
        std::error_code ec;
        if (fs::is_regular_file(log_p, ec)) {
            ShellExecuteW(hwnd, L"open", log_p.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        } else {
            ShowToast(L"尚未生成日志文件");
        }
        break;
    }
    case HitId::p1_open_dir:
        ShellExecuteW(hwnd, L"open", paths.directory.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        break;
    case HitId::p1_copy_diag:
        CopyDiagnostics();
        break;
    case HitId::p1_glyph_scan:
        StartGlyphCheck(true);
        break;
    case HitId::p1_glyph_box:
        ShowGlyphEdit();
        break;
    case HitId::p1_glyph_summary:
        if (!glyph_full_report.empty()) {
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
        load_default_manager_settings(paths.directory, defs, err);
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
        if (y >= kFontRowY[i] && y < kFontRowY[i] + kFontRowHeight) return i;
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
        *effect = DROPEFFECT_COPY;
        app_->StartPackImport(path);
    } else {
        *effect = DROPEFFECT_NONE;
    }
    accepts_ = false;
    return S_OK;
}

}  // namespace sfh::launcher

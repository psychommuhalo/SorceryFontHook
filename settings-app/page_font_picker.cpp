#include "manager_ui_layout.h"
#include "ui_layout_rects.h"

#include <algorithm>

namespace sfh::launcher {

using namespace ui_layout;

void SpellbookApp::DrawPage3LeftContent(ID2D1RenderTarget* left) {
    D2D1_MATRIX_3X2_F base_xf{};
    left->GetTransform(&base_xf);
    const bool assigned = HasCustomFontBindings();
    const auto focused_slot = FontPickerOpen() ? font_picker_slot : font_focus;
    auto centered_heading = MakeFormat(false, 25.0f, true, false, DWRITE_TEXT_ALIGNMENT_CENTER);
    auto group_fmt = MakeFormat(false, 19.5f, true, false);
    auto variant_fmt = MakeFormat(false, 17.5f, true, false);
    auto ellipsis = FontFilenameFormat();
    left->SetTransform(D2D1::Matrix3x2F::Scale(-1.0f, 1.0f) * D2D1::Matrix3x2F::Translation(kPageW, 0.0f) * base_xf);
    if (bmp_leaf_right) left->DrawBitmap(bmp_leaf_right.Get(), D2D1::RectF(0, 0, kPageW, kPageH));
    left->SetTransform(base_xf);

    DrawFontLink(left, kFontBack, L"← 返回设置", HitId::font_back, true);
    DrawTextLine(left, L"自定义字体", centered_heading.Get(), D2D1::RectF(kFontLeft, 113.0f, kFontRight, 156.0f), kColCrimson);

    auto draw_preset = [&](RectF box, const wchar_t* text, HitId id, bool enabled, bool red = false) {
        if (enabled && hover_hit == id) {
            ComPtr<ID2D1SolidColorBrush> pill;
            if (SUCCEEDED(left->CreateSolidColorBrush(D2D1::ColorF(0xFFF4DC, 0.42f), &pill))) {
                left->FillRoundedRectangle(D2D1::RoundedRect(box.d2d(), 5.0f, 5.0f), pill.Get());
            }
        }
        DrawFontLink(left, box, text, id, enabled, red);
    };
    constexpr const wchar_t* labels[]{L"正文", L"界面", L"选项", L"全部"};
    for (std::size_t i = 0; i < std::size(kFontPresetControls); ++i) {
        const auto& control = kFontPresetControls[i];
        draw_preset(control.bounds, labels[i], control.id, true);
    }
    DrawFontLink(left, kFontClearAll, L"清空", HitId::font_clear_all, assigned, true);
    DrawSectionDivider(left, kFontLeft, 216.0f, kFontRight - kFontLeft);

    ComPtr<ID2D1SolidColorBrush> accent;
    left->CreateSolidColorBrush(D2D1::ColorF(0xB89352, 0.55f), &accent);
    for (const auto& group : kFontGroups) {
        const auto first_row = FontRowBounds(group.first);
        const auto last_row = FontRowBounds(group.first + group.count - 1);
        const bool group_focused = focused_slot >= group.first && focused_slot < group.first + group.count;
        DrawTextLine(left, group.title, group_fmt.Get(),
                     D2D1::RectF(kFontLeft + 2.0f, first_row.t, kFontLeft + kFontGroupRailW, last_row.b),
                     group_focused ? kColCrimson : kColInk);
        if (accent) {
            accent->SetColor(group_focused ? D2D1::ColorF(0x8B201E, 0.55f) : D2D1::ColorF(0xB89352, group.count > 1 ? 0.55f : 0.35f));
            const float inset = group.count > 1 ? 10.0f : 14.0f;
            left->DrawLine(D2D1::Point2F(kFontRailLineX, first_row.t + inset),
                           D2D1::Point2F(kFontRailLineX, last_row.b - inset), accent.Get(), 1.5f);
        }
        for (size_t offset = 0; offset < group.count; ++offset) {
            const size_t i = group.first + offset;
            const auto row = FontRowBounds(i);
            const auto& binding = font_bindings[i];
            const bool focused = i == focused_slot;
            const D2D1_RECT_F track = D2D1::RectF(kFontRowTrackX, row.t + 2.0f, kFontRight, row.b - 2.0f);
            const bool hovered = font_hover_slot == static_cast<int>(i);
            if (focused || hovered) {
                if (bmp_canvas_highlight) left->DrawBitmap(bmp_canvas_highlight.Get(), track, focused ? 0.22f : 0.14f);
                else if (auto* tint = SolidBrush(left, D2D1::ColorF(0xFFF4DC, focused ? 0.35f : 0.22f))) {
                    left->FillRoundedRectangle(D2D1::RoundedRect(track, 4.0f, 4.0f), tint);
                }
            }
            if (kFontVariantLabels[i][0] != L'\0') {
                DrawTextLine(left, kFontVariantLabels[i], variant_fmt.Get(),
                             D2D1::RectF(kFontRowTrackX + 10.0f, row.t, kFontFileX - 6.0f, row.b),
                             focused ? kColMenuBlue : kColInk2);
            }
            DrawTextLine(left, FontBindingLabel(binding), ellipsis.Get(),
                         D2D1::RectF(kFontFileX, row.t, kFontChooseX - 6.0f, row.b),
                         binding.empty() ? kColSubtle : kColMenuBlue);
            const auto pick_id = hovered ? HitId::font_pick : HitId::none;
            const auto clear_id = hovered ? HitId::font_clear : HitId::none;
            DrawFontLink(left, FontPickBounds(row), L"选择", pick_id, true);
            if (!binding.empty()) DrawFontLink(left, FontClearBounds(row), L"×", clear_id, true, true);
            if (offset + 1 < group.count) {
                DrawSeparator(left, kFontRowTrackX + 8.0f, row.b, kFontRight - kFontRowTrackX - 8.0f, 1.2f);
            }
        }
    }
    for (const float dy : kFontGroupDividerY) {
        DrawSeparator(left, kFontLeft, dy, kFontRight - kFontLeft, 1.8f);
    }
}

void SpellbookApp::DrawFontLink(ID2D1RenderTarget* t, RectF r, const wchar_t* text, HitId id, bool enabled, bool red) {
    const bool hovered = enabled && id != HitId::none && hover_hit == id;
    auto color = red ? (hovered ? kColCrimsonHi : kColCrimson) : (hovered ? kColMenuBlueHi : kColMenuBlue);
    if (!enabled) color.a *= 0.45f;
    auto fmt = MakeFormat(false, 18.0f, true, false, DWRITE_TEXT_ALIGNMENT_CENTER);
    DrawTextLine(t, text, fmt.Get(), r.d2d(), color);
}

ComPtr<IDWriteTextFormat> SpellbookApp::FontFilenameFormat() const {
    auto fmt = MakeFormat(false, 16.0f, false, false, DWRITE_TEXT_ALIGNMENT_LEADING,
                          DWRITE_PARAGRAPH_ALIGNMENT_CENTER, DWRITE_WORD_WRAPPING_NO_WRAP, false);
    ComPtr<IDWriteInlineObject> mark;
    if (fmt && SUCCEEDED(dw_factory->CreateEllipsisTrimmingSign(fmt.Get(), &mark))) {
        const DWRITE_TRIMMING trimming{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
        fmt->SetTrimming(&trimming, mark.Get());
    }
    return fmt;
}

void SpellbookApp::DrawFontPreview(ID2D1RenderTarget* right, RectF preview, bool compact) {
    DrawBookFrame(right, preview);
    const auto ellipsis = FontFilenameFormat();
    const auto status = MakeFormat(false, 18.5f, true, false, DWRITE_TEXT_ALIGNMENT_CENTER);
    if (font_preview_format) {
        const auto* sample = compact ? L"视野无限广，窗外有蓝天。\nAa Bb Cc 0123456789"
                                     : L"视野无限广，窗外有蓝天。\nSphinx of black quartz, judge my vow.\nAa Bb Cc 0123456789";
        const auto sample_rect = D2D1::RectF(preview.l + 16.0f, preview.t + 16.0f,
                                             preview.r - 16.0f, preview.b - 66.0f);
        if (font_preview_draw_faces.simulated) {
            if (auto* ink = SolidBrush(right, kColInk)) {
                DrawVectorFontPreviewSample(dw_factory.Get(), right, sample, font_preview_format.Get(),
                                            sample_rect, ink, font_preview_draw_faces);
            }
        } else {
            DrawTextLine(right, sample, font_preview_format.Get(), sample_rect, kColInk);
        }
        DrawTextLine(right, font_preview_style, ellipsis.Get(),
                     D2D1::RectF(preview.l + 16.0f, preview.b - 63.0f, preview.r - 16.0f, preview.b - 36.0f), kColInk2);
    } else {
        DrawTextLine(right, font_preview_source.empty() ? L"未找到字体来源" : L"无法预览该字体",
                     status.Get(), preview.d2d(), kColSubtle);
    }
    DrawTextLine(right, font_preview_source, ellipsis.Get(),
                 D2D1::RectF(preview.l + 16.0f, preview.b - 37.0f, preview.r - 16.0f, preview.b - 8.0f), kColSubtle);
}

void SpellbookApp::DrawFontPicker(ID2D1RenderTarget* t) {
    const bool system = font_faces.empty();
    const bool has_selection = font_selected >= 0;
    const bool keyboard = GetFocus() == hwnd;
    const auto heading = MakeFormat(false, 25.0f, true, false, DWRITE_TEXT_ALIGNMENT_CENTER);
    const auto label = MakeFormat(false, 18.0f, true, false);
    const auto ellipsis = FontFilenameFormat();
    DrawTextLine(t, system ? L"选择字体" : L"选择合集字面", heading.Get(),
                 D2D1::RectF(kToolsX, 96.0f, kToolsRight, 135.0f), kColCrimson);
    DrawTextLine(t, std::wstring(L"应用到：") + FontPickerTargetLabel(), label.Get(),
                 D2D1::RectF(kToolsX + 3.0f, 137.0f, kToolsRight, 165.0f), kColInk2);
    DrawFontPreview(t, kFontPickerPreview, true);

    const auto button = [&](RectF r, const wchar_t* text, HitId id, bool enabled = true, bool red = false) {
        if (enabled && (hover_hit == id || (keyboard && font_key_focus == id))) DrawBookFrame(t, r, true);
        DrawFontLink(t, r, text, id, enabled, red);
    };
    if (system) {
        DrawBookFrame(t, kFontSearch, true);
        const auto filter = MakeFormat(false, 18.0f, true, false, DWRITE_TEXT_ALIGNMENT_CENTER);
        DrawSegment(t, kFontChinese, L"仅中文", filter.Get(), font_chinese_only,
                    hover_hit == HitId::font_filter || (keyboard && font_key_focus == HitId::font_filter));
    } else {
        DrawTextLine(t, font_faces.front().file.filename().wstring(), ellipsis.Get(),
                     D2D1::RectF(kToolsX + 4.0f, kFontSearch.t, kToolsRight - 4.0f, kFontSearch.b), kColInk);
    }

    DrawBookFrame(t, kFontList, keyboard && font_key_focus == HitId::font_candidate);
    const int end = std::min(font_scroll + kFontVisibleRows, static_cast<int>(font_matches.size()));
    for (int row = font_scroll; row < end; ++row) {
        const auto index = font_matches[row];
        const auto& name = system ? (*system_fonts)[index].label : font_faces[index].label;
        const auto row_bounds = FontCandidateBounds(row - font_scroll);
        const auto box = D2D1::RectF(row_bounds.l + 4.0f, row_bounds.t + 2.0f, row_bounds.r - 3.0f, row_bounds.b - 2.0f);
        if (row == font_selected || row == font_hover_row) {
            if (auto* fill = SolidBrush(t, row == font_selected ? D2D1::ColorF(0x344D7A, 0.20f)
                                                               : D2D1::ColorF(0xFFF5DC, 0.55f))) {
                t->FillRoundedRectangle(D2D1::RoundedRect(box, 4.0f, 4.0f), fill);
            }
        }
        DrawTextLine(t, name, ellipsis.Get(), D2D1::RectF(box.left + 10.0f, box.top, box.right - 6.0f, box.bottom),
                     row == font_selected ? kColMenuBlue : kColInk);
    }
    if (MaxFontScroll()) {
        if (auto* ink = SolidBrush(t, D2D1::ColorF(0x6E5036, 0.22f))) {
            t->FillRoundedRectangle(D2D1::RoundedRect(kFontScroll.d2d(), 6.0f, 6.0f), ink);
            ink->SetColor(D2D1::ColorF(0x765333, font_scroll_grab || hover_hit == HitId::font_scroll ? 0.80f : 0.62f));
            t->FillRoundedRectangle(D2D1::RoundedRect(FontScrollThumb().d2d(), 6.0f, 6.0f), ink);
        }
    }
    if (font_matches.empty()) {
        const auto empty = MakeFormat(false, 19.0f, true, false, DWRITE_TEXT_ALIGNMENT_CENTER);
        DrawTextLine(t, L"没有匹配的字体", empty.Get(), kFontList.d2d(), kColSubtle);
    }
    if (!font_picker_error.empty()) {
        DrawTextLine(t, font_picker_error, label.Get(),
                     D2D1::RectF(kToolsX + 3.0f, kFontList.b + 4.0f, kToolsRight, 820.0f), kColAlert);
    }
    DrawSectionDivider(t, kToolsX, 827.0f, kToolsW);
    button(kFontBrowse, L"浏览文件…", HitId::font_browse);
    if (FontFaceActionAvailable()) button(kFontFaces, system ? L"选择字面" : L"← 返回列表", HitId::font_faces);
    button(kFontCancel, L"取消", HitId::font_cancel);
    button(kFontConfirm, L"确定", HitId::font_confirm, has_selection, true);

    const auto now = GetTickCount64();
    if (now < font_picker_transition_until_ms) {
        const float opacity = 0.78f * static_cast<float>(font_picker_transition_until_ms - now) /
                              static_cast<float>(kFontPickerTransitionMs);
        for (const auto region : {kFontPickerPreview, kFontList}) {
            if (bmp_leaf_right) {
                t->PushAxisAlignedClip(region.d2d(), D2D1_ANTIALIAS_MODE_ALIASED);
                t->DrawBitmap(bmp_leaf_right.Get(), D2D1::RectF(0, 0, kPageW, kPageH), opacity);
                t->PopAxisAlignedClip();
            } else if (auto* paper = SolidBrush(t, D2D1::ColorF(0xE7D5B3, opacity))) {
                t->FillRectangle(region.d2d(), paper);
            }
        }
    }
}

void SpellbookApp::DrawPage3RightContent(ID2D1RenderTarget* right) {
    if (bmp_leaf_right) right->DrawBitmap(bmp_leaf_right.Get(), D2D1::RectF(0, 0, kPageW, kPageH));
    if (FontPickerOpen()) {
        DrawFontPicker(right);
        return;
    }
    const auto catalog = FontProfileCatalog();
    auto centered_heading = MakeFormat(false, 25.0f, true, false, DWRITE_TEXT_ALIGNMENT_CENTER);
    auto label = MakeFormat(false, 20.0f, true, false);
    auto action = MakeFormat(false, 18.5f, true, false, DWRITE_TEXT_ALIGNMENT_CENTER);
    DrawTextLine(right, L"字体预览", centered_heading.Get(), D2D1::RectF(kToolsX, 113.0f, kToolsRight, 156.0f), kColCrimson);
    const auto& focus = catalog[font_focus];
    DrawTextLine(right, focus.display_name, label.Get(),
                 D2D1::RectF(kToolsX, 178.0f, kToolsRight, 214.0f), kColInk);
    DrawFontPreview(right, {kToolsX, 220.0f, kToolsRight, 496.0f});
    DrawSectionDivider(right, kToolsX, 524.0f, kToolsW);
    DrawFontLink(right, kFontApply, L"应用字体", HitId::font_apply,
                 font_bindings != saved_settings.vector_font_bindings || font_bindings != draft.vector_font_bindings, true);
    DrawFontLink(right, kFontCopyDiagnostics, L"复制完整诊断", HitId::p1_copy_diag, true);
    if (!font_status.empty()) {
        DrawTextLine(right, font_status, action.Get(), D2D1::RectF(kToolsX, 628.0f, kToolsRight, 722.0f),
                     font_save_failed ? kColAlert : kColGreen);
    }
}

fs::path FontBindingPath(const VectorFontBinding& binding) {
    if (binding.source == VectorFontSource::system) return {};
    const fs::path path(Utf8ToWide(binding.value));
    if (binding.source == VectorFontSource::file || path.has_parent_path()) return path;
    auto ext = path.extension().wstring();
    if (!ext.empty()) CharLowerBuffW(ext.data(), static_cast<DWORD>(ext.size()));
    return ext == L".ttf" || ext == L".otf" || ext == L".ttc" || ext == L".otc" ? path : fs::path{};
}

std::wstring FontBindingLabel(const std::wstring& text) {
    if (text.empty()) return L"默认字体";
    const auto binding = parse_vector_font_binding(WideToUtf8(text));
    if (!binding) return text;
    const auto file = FontBindingPath(*binding);
    if (file.empty()) return Utf8ToWide(binding->value);
    const auto index = binding->face_index;
    return file.filename().wstring() + (index ? L" #" + std::to_wstring(index) : L"");
}

}  // namespace sfh::launcher

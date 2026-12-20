#include "manager_ui_layout.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <set>
#include <utility>

namespace sfh::launcher {

namespace {

constexpr RectF Page1LinkBounds(float y, bool right) noexcept {
    return {kPageW * (right ? 0.535f : 0.20f), kPageH * y - 22.0f,
            kPageW * (right ? 0.85f : 0.515f), kPageH * y + 22.0f};
}

}  // namespace

const Page1Link kPage1Links[] = {
    {L"自定义字体", Page1LinkBounds(0.681f, false), HitId::p1_font_builder},
    {L"打开日志", Page1LinkBounds(0.681f, true), HitId::p1_open_log},
    {L"打开目录", Page1LinkBounds(0.746f, false), HitId::p1_open_dir},
    {L"复制诊断", Page1LinkBounds(0.746f, true), HitId::p1_copy_diag},
};

RectF Page1SettingRow::SegmentBounds(std::size_t index) const noexcept {
    float x = kPageW * 0.852f;
    for (std::size_t i = index; i < segments.size(); ++i) x -= segments[i].width;
    return {x, y - 18.0f, x + segments[index].width, y + 18.0f};
}

void SpellbookApp::ApplyBodyEmphasis(IDWriteTextLayout* layout, DWRITE_TEXT_RANGE range, bool zh) const {
    const bool italic = draft.body_italic_style == L"italic";
    layout->SetFontWeight(italic ? DWRITE_FONT_WEIGHT_REGULAR : DWRITE_FONT_WEIGHT_BOLD, range);
    if (italic && zh) {
        layout->SetFontFamilyName(font_italic_family.c_str(), range);
    }
    if (italic || draft.body_italic_style == L"bold_italic") {
        layout->SetFontStyle(zh ? DWRITE_FONT_STYLE_OBLIQUE : DWRITE_FONT_STYLE_ITALIC, range);
    }
}

void SpellbookApp::DrawBodySample(ID2D1RenderTarget* t, const D2D1_RECT_F& r, float px, bool zh) const {
    const std::wstring_view lead = zh ? L"你随军士长缓步走向训练场，" : L"You walk toward the yard, ";
    const std::wstring_view emphasis = zh ? L"路上他用皮革将长棍底端细心包裹起来。"
                                         : L"wrapping leather around his staff.";
    std::wstring text(lead);
    text += emphasis;
    auto fmt = MakeFormat(false, px, false, false, DWRITE_TEXT_ALIGNMENT_LEADING,
                          DWRITE_PARAGRAPH_ALIGNMENT_NEAR, DWRITE_WORD_WRAPPING_WRAP);
    ComPtr<IDWriteTextLayout> layout;
    if (!fmt || FAILED(dw_factory->CreateTextLayout(text.c_str(), static_cast<UINT32>(text.size()), fmt.Get(),
                                                    r.right - r.left, r.bottom - r.top, &layout))) return;
    layout->SetLineSpacing(DWRITE_LINE_SPACING_METHOD_UNIFORM, px * 1.38f, px * 1.08f);
    ApplyBodyEmphasis(layout.Get(), {static_cast<UINT32>(lead.size()), static_cast<UINT32>(emphasis.size())}, zh);
    if (auto* ink = SolidBrush(t, kColBody))
        t->DrawTextLayout(D2D1::Point2F(r.left, r.top), layout.Get(), ink, D2D1_DRAW_TEXT_OPTIONS_CLIP);
}

void SpellbookApp::DrawTextLine(ID2D1RenderTarget* target, const std::wstring& text, IDWriteTextFormat* fmt,
                  const D2D1_RECT_F& rect, D2D1_COLOR_F color, bool emboss_light) const {
    if (&text == &toast_text && toast_format) fmt = toast_format.Get();
    if (!target || !fmt || text.empty()) return;
    auto* br = SolidBrush(target, color);
    if (!br) return;
    if (emboss_light) {
        br->SetColor(kColParchHighlight);
        auto r2 = rect;
        r2.top += 1.4f;
        r2.bottom += 1.4f;
        target->DrawText(text.c_str(), static_cast<UINT32>(text.size()), fmt, r2, br,
                         D2D1_DRAW_TEXT_OPTIONS_CLIP);
    }
    br->SetColor(color);
    target->DrawText(text.c_str(), static_cast<UINT32>(text.size()), fmt, rect, br,
                     D2D1_DRAW_TEXT_OPTIONS_CLIP);
}

void SpellbookApp::DrawSeparator(ID2D1RenderTarget* target, float x, float y, float w, float h) const {
    if (bmp_separator) {
        target->DrawBitmap(bmp_separator.Get(), D2D1::RectF(x, y, x + w, y + h), 0.42f);
    } else {
        ComPtr<ID2D1SolidColorBrush> br;
        target->CreateSolidColorBrush(D2D1::ColorF(0x483824, 0.24f), &br);
        if (br) target->FillRectangle(D2D1::RectF(x, y, x + w, y + 1.5f), br.Get());
    }
}

void SpellbookApp::DrawSectionDivider(ID2D1RenderTarget* t, float x, float y, float w) const {
    if (bmp_stitches) {
        t->DrawBitmap(bmp_stitches.Get(), D2D1::RectF(x, y - 3.0f, x + w, y + 3.0f), 0.55f);
    } else {
        DrawSeparator(t, x, y, w);
    }
}

void SpellbookApp::DrawSegment(ID2D1RenderTarget* t, RectF box, const wchar_t* text, IDWriteTextFormat* fmt,
                 bool selected, bool hovered) const {
    ComPtr<ID2D1SolidColorBrush> ink;
    t->CreateSolidColorBrush(D2D1::ColorF(0x65472C, 0.38f), &ink);
    if (selected && bmp_canvas_highlight) t->DrawBitmap(bmp_canvas_highlight.Get(), box.d2d());
    if (ink) {
        if (selected) {
            if (!bmp_canvas_highlight) {
                ink->SetColor(D2D1::ColorF(0xA2A4AC, 0.82f));
                t->FillRectangle(box.d2d(), ink.Get());
            }
            ink->SetColor(D2D1::ColorF(0x283C64, 0.40f));
            t->FillRectangle(box.d2d(), ink.Get());
            ink->SetColor(D2D1::ColorF(0xB89352, 0.72f));
            t->DrawLine(D2D1::Point2F(box.l, box.b - 0.75f), D2D1::Point2F(box.r, box.b - 0.75f), ink.Get(), 1.5f);
        } else {
            if (hovered) {
                ink->SetColor(D2D1::ColorF(0xFFF2D3, 0.32f));
                t->FillRectangle(box.d2d(), ink.Get());
            }
            ink->SetColor(D2D1::ColorF(0x65472C, hovered ? 0.48f : 0.34f));
            t->DrawRectangle(box.d2d(), ink.Get(), 0.75f);
            ink->SetColor(D2D1::ColorF(0xB89352, hovered ? 0.54f : 0.28f));
            t->DrawRectangle(D2D1::RectF(box.l + 2.0f, box.t + 2.0f, box.r - 2.0f, box.b - 2.0f), ink.Get(), 0.75f);
        }
    }
    DrawTextLine(t, text, fmt, box.d2d(), selected ? D2D1::ColorF(0xFFF6DB) : hovered ? kColMenuBlueHi : kColInk2);
}

void SpellbookApp::DrawBookFrame(ID2D1RenderTarget* t, RectF box, bool focused) const {
    ComPtr<ID2D1SolidColorBrush> ink;
    if (FAILED(t->CreateSolidColorBrush(focused ? D2D1::ColorF(0xFFF8E6, 0.22f)
                                               : D2D1::ColorF(0xDCD0B8, 0.04f), &ink))) return;
    t->FillRectangle(box.d2d(), ink.Get());
    ink->SetColor(focused ? D2D1::ColorF(0x273F75, 0.72f) : D2D1::ColorF(0x60442A, 0.62f));
    t->DrawRectangle(box.d2d(), ink.Get(), focused ? 1.25f : 1.1f);
    ink->SetColor(D2D1::ColorF(0xC6A264, 0.35f));
    t->DrawRectangle(D2D1::RectF(box.l + 3.0f, box.t + 3.0f, box.r - 3.0f, box.b - 3.0f), ink.Get(), 1.0f);
    ink->SetColor(D2D1::ColorF(0x534434, 0.84f));
    for (const float dx : {-1.0f, 1.0f}) {
        for (const float dy : {-1.0f, 1.0f}) {
            const float x = dx > 0 ? box.l : box.r;
            const float y = dy > 0 ? box.t : box.b;
            const auto corner = D2D1::Point2F(x, y);
            t->DrawLine(corner, D2D1::Point2F(x + dx * 4.0f, y), ink.Get(), 1.25f);
            t->DrawLine(corner, D2D1::Point2F(x, y + dy * 4.0f), ink.Get(), 1.25f);
        }
    }
}

void SpellbookApp::DrawIdleEditor(ID2D1RenderTarget* t, const EditSurface& surface, RectF box, UINT spine) const {
    DrawBookFrame(t, box, surface.highlighted);
    if (!surface.highlighted && surface.snapshot) {
        D2D1_MATRIX_3X2_F saved{};
        t->GetTransform(&saved);
        t->SetTransform(D2D1::Matrix3x2F::Identity());
        const auto& r = surface.pixels;
        t->DrawBitmap(surface.snapshot.Get(), D2D1::RectF(
            static_cast<float>(r.left) - spine, static_cast<float>(r.top),
            static_cast<float>(r.right) - spine, static_cast<float>(r.bottom)),
            1.0f, D2D1_BITMAP_INTERPOLATION_MODE_NEAREST_NEIGHBOR);
        t->SetTransform(saved);
    }
}

void SpellbookApp::DrawTornPaperScrap(ID2D1RenderTarget* target, const D2D1_RECT_F& r) const {
    if (bmp_linen_scrap) {
        const float px = (r.right - r.left) * obb.linen_scrap_pad_x_ratio;
        const float py = (r.bottom - r.top) * obb.linen_scrap_pad_y_ratio;
        target->DrawBitmap(bmp_linen_scrap.Get(), D2D1::RectF(r.left - px, r.top - py, r.right + px, r.bottom + py));
    } else {
        DrawSoftDiffusedShadow(target, r, 4.0f, 0.14f);
        ComPtr<ID2D1SolidColorBrush> brush;
        if (SUCCEEDED(target->CreateSolidColorBrush(D2D1::ColorF(0xF6F0E0, 0.98f), &brush))) {
            target->FillRoundedRectangle(D2D1::RoundedRect(r, 4.0f, 4.0f), brush.Get());
        }
    }
}

void SpellbookApp::DrawPage0RightContent(ID2D1RenderTarget* t) {
    D2D1_MATRIX_3X2_F base_xf{};
    t->GetTransform(&base_xf);
    const float W = kPageW;
    const float H = kPageH;

    if (mode == AppMode::uninstalled || (mode == AppMode::busy && pre_busy_mode == AppMode::uninstalled)) {
        if (bmp_mon_uninst) {
            t->DrawBitmap(bmp_mon_uninst.Get(), D2D1::RectF(0, 0, W, H));
        } else if (bmp_leaf_right) {
            t->DrawBitmap(bmp_leaf_right.Get(), D2D1::RectF(0, 0, W, H));
        }
        return;
    }

    if (bmp_leaf_right) t->DrawBitmap(bmp_leaf_right.Get(), D2D1::RectF(0, 0, W, H));
    if (bmp_preview_right) t->DrawBitmap(bmp_preview_right.Get(), D2D1::RectF(0, 0, W, H));

    const bool zh = (draft.language != L"original");
    const float b_vis = draft.font_scale;

    // 1. Strip Header: 文本预览
    auto fmt_hdr = MakeFormat(false, 21.0f, true, false, DWRITE_TEXT_ALIGNMENT_CENTER);
    DrawTextLine(t, L"文本预览", fmt_hdr.Get(),
                 D2D1::RectF(W * 0.145f, H * 0.107f, W * 0.800f, H * 0.155f), kColHeader);

    // Body and centered callout share the left and right text margins.
    DrawBodySample(t, D2D1::RectF(146.0f, H * 0.178f, 496.0f, H * 0.313f),
                   (zh ? 18.6f : 21.8f) * b_vis, zh);
    {
        auto fmt_alert = MakeFormat(false, 18.6f * b_vis, true, true, DWRITE_TEXT_ALIGNMENT_CENTER,
                                    DWRITE_PARAGRAPH_ALIGNMENT_CENTER, DWRITE_WORD_WRAPPING_WRAP);
        const std::wstring alert_txt = zh
            ? L"左右拖动角色即可调节攻击力度。"
            : L"Drag left or right to set strike power.";
        DrawTextLine(t, alert_txt, fmt_alert.Get(),
                     D2D1::RectF(146.0f, H * 0.305f, 496.0f, H * 0.353f), kColAlert);
    }

    // 3. Bottom Strip: Slate-Blue Italic Choice (click cycles)
    t->PushAxisAlignedClip(D2D1::RectF(W * 0.145f, H * 0.356f, W * 0.800f, H * 0.397f),
                           D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    {
        static constexpr const wchar_t* kChoicesZh[3] = {L"拔剑出鞘", L"试着施放一道法术", L"悄悄绕开巡逻队"};
        static constexpr const wchar_t* kChoicesEn[3] = {L"Draw your sword", L"Cast a protective spell", L"Slip past the patrol"};
        const std::wstring ch = zh ? kChoicesZh[choice_idx % 3] : kChoicesEn[choice_idx % 3];
        auto fmt_ch = MakeFormat(zh, 19.2f * b_vis, true, true, DWRITE_TEXT_ALIGNMENT_CENTER);
        const D2D1_COLOR_F col = (hover_hit == HitId::p0_choice) ? kColMenuBlueHi : kColChoice;
        DrawTextLine(t, ch, fmt_ch.Get(),
                     D2D1::RectF(W * 0.145f, H * 0.354f, W * 0.800f, H * 0.399f), col);
    }
    t->PopAxisAlignedClip();

    // 4. Torn Parchment Zone: Soft Gaussian-Blurred Inked S1_map + TWO Stationary Real Blue Flags
    if (bmp_feathered_map) {
        const float ms = 304.0f;
        const float mx = W * 0.475f - ms * 0.5f;
        const float my = H * 0.562f - ms * 0.5f;
        t->DrawBitmap(bmp_feathered_map.Get(), D2D1::RectF(mx, my, mx + ms, my + ms));
    }

    if (bmp_flag_left || bmp_flag_right) {
        static constexpr const wchar_t* kShortZh[4] = {L"靠近大门", L"穿越原野", L"走进大门", L"离开村庄"};
        static constexpr const wchar_t* kShortEn[4] = {L"Approach", L"Cross field", L"Enter gate", L"Leave town"};
        static constexpr const wchar_t* kLongZh[4] = {
            L"把自己从水里拖上来", L"沿着林间小径前行", L"克里斯塔坦提外围", L"再次尝试右侧岔路"
        };
        static constexpr const wchar_t* kLongEn[4] = {
            L"Haul yourself out of water", L"Follow the wooded trail",
            L"Khare northern outskirts", L"Try the right-hand fork"
        };

        auto draw_flag = [&](bool left, ID2D1Bitmap* bmp, const DecodedImage& image, const wchar_t* text) {
            if (!bmp) return;
            const auto r = MapFlagBounds(left, image);
            const float w = r.r - r.l, h = r.b - r.t;
            const auto flag_rot = left ? D2D1::Matrix3x2F::Identity() : RightFlagRotation(r);
            t->SetTransform(flag_rot * base_xf);
            t->DrawBitmap(bmp, r.d2d());
            const auto box = D2D1::RectF(r.l + w * (left ? 0.22f : 0.44f), r.t + h * (left ? 0.18f : 0.10f),
                                         r.r - w * (left ? 0.20f : 0.05f), r.b - h * (left ? 0.57f : 0.42f));
            const float px = (zh ? 0.062f : 0.054f) * h * draft.map_label_scale * draft.font_scale;
            auto fmt = MakeFormat(false, px, true, false, DWRITE_TEXT_ALIGNMENT_CENTER,
                                  DWRITE_PARAGRAPH_ALIGNMENT_CENTER, DWRITE_WORD_WRAPPING_WRAP, false);
            if (fmt) fmt->SetLineSpacing(DWRITE_LINE_SPACING_METHOD_UNIFORM, px * 1.18f, px * 0.93f);
            const auto rotation = D2D1::Matrix3x2F::Rotation(left ? -6.0f : 10.0f,
                D2D1::Point2F((box.left + box.right) * 0.5f, (box.top + box.bottom) * 0.5f));
            t->SetTransform(rotation * D2D1::Matrix3x2F::Translation(0.0f, 1.0f) * flag_rot * base_xf);
            DrawTextLine(t, text, fmt.Get(), box, kColFlagShadow);
            t->SetTransform(rotation * flag_rot * base_xf);
            DrawTextLine(t, text, fmt.Get(), box, kColFlagText);
            t->SetTransform(base_xf);
        };
        draw_flag(true, bmp_flag_left.Get(), obb.flag_left, (zh ? kShortZh : kShortEn)[short_flag_idx % 4]);
        draw_flag(false, bmp_flag_right.Get(), obb.flag_right, (zh ? kLongZh : kLongEn)[long_flag_idx % 4]);
    }

    // 5. Crisp Sliders (正文字号 & 地图旗帜)
    auto draw_slider = [&](float x, const wchar_t* label, float val, float vmin, float vmax, float default_value) {
        const float sw = 204.0f;
        const float y = H * 0.774f;
        auto fmt_l = MakeFormat(false, 20.5f, true, false, DWRITE_TEXT_ALIGNMENT_LEADING);
        auto fmt_r = MakeFormat(false, 20.5f, true, false, DWRITE_TEXT_ALIGNMENT_TRAILING);
        DrawTextLine(t, label, fmt_l.Get(), D2D1::RectF(x, y - 16.0f, x + sw, y + 16.0f), kColInk);
        DrawTextLine(t, std::format(L"{:.2f}×", val), fmt_r.Get(),
                     D2D1::RectF(x, y - 16.0f, x + sw, y + 16.0f), kColMenuBlue);

        const float ty = y + 32.0f;
        const float ratio = std::clamp((val - vmin) / (vmax - vmin), 0.0f, 1.0f);
        DrawSeparator(t, x, ty, sw, 4.0f);
        const float kx = x + sw * ratio;
        const float ky = ty + 2.0f;
        if (kx > x + 1.0f) {
            ComPtr<ID2D1SolidColorBrush> fill_ink;
            if (SUCCEEDED(t->CreateSolidColorBrush(kColMenuBlue, &fill_ink))) {
                t->FillRectangle(D2D1::RectF(x, ty + 0.75f, kx, ty + 3.25f), fill_ink.Get());
            }
        }
        const float dx = x + sw * ((default_value - vmin) / (vmax - vmin));
        const auto ring = D2D1::RectF(kx - 11.0f, ky - 11.0f, kx + 11.0f, ky + 11.0f);
        DrawSoftDiffusedShadow(t, ring, 11.0f, 0.14f);
        ComPtr<ID2D1SolidColorBrush> brass;
        if (SUCCEEDED(t->CreateSolidColorBrush(D2D1::ColorF(0x896036), &brass))) {
            t->DrawLine(D2D1::Point2F(dx, ky - 7.0f), D2D1::Point2F(dx, ky + 7.0f), brass.Get(), 1.5f);
            if (!bmp_brass_ring) t->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(kx, ky), 10.0f, 10.0f), brass.Get(), 2.0f);
            if (!bmp_gold_medallion) t->FillEllipse(D2D1::Ellipse(D2D1::Point2F(kx, ky), 7.0f, 7.0f), brass.Get());
        }
        if (bmp_brass_ring) t->DrawBitmap(bmp_brass_ring.Get(), ring);
        if (bmp_gold_medallion) t->DrawBitmap(bmp_gold_medallion.Get(), D2D1::RectF(kx - 8.0f, ky - 8.0f, kx + 8.0f, ky + 8.0f));
    };
    draw_slider(W * 0.143f, L"正文字号", draft.font_scale, 0.50f, 2.00f, 1.15f);
    draw_slider(W * 0.498f, L"地图旗帜", draft.map_label_scale, 0.50f, 3.00f, 1.50f);

    // 6. Conditional Dirty Revert / Save (aligned cleanly with Page 2!)
    if (IsDirty()) {
        auto fmt_act = MakeFormat(false, 19.5f, true, false, DWRITE_TEXT_ALIGNMENT_LEADING);
        DrawTextLine(t, L"撤销", fmt_act.Get(),
                     D2D1::RectF(W * 0.143f, H * 0.850f, W * 0.230f, H * 0.892f),
                     hover_hit == HitId::p0_revert ? kColInk2Hi : kColInk2);
        DrawTextLine(t, L"保存", fmt_act.Get(),
                     D2D1::RectF(W * 0.244f, H * 0.850f, W * 0.340f, H * 0.892f),
                     hover_hit == HitId::p0_save ? kColCrimsonHi : kColCrimson);
    }
}

void SpellbookApp::DrawPage1LeftContent(ID2D1RenderTarget* t) {
    D2D1_MATRIX_3X2_F base_xf{};
    t->GetTransform(&base_xf);
    const float W = kPageW;
    const float H = kPageH;

    if (bmp_leaf_right) {
        t->SetTransform(D2D1::Matrix3x2F::Scale(-1.0f, 1.0f) * D2D1::Matrix3x2F::Translation(W, 0.0f) * base_xf);
        t->DrawBitmap(bmp_leaf_right.Get(), D2D1::RectF(0, 0, W, H));
        t->SetTransform(base_xf);
    }

    // Heading
    auto fmt_h = MakeFormat(false, 25.0f, true, false, DWRITE_TEXT_ALIGNMENT_CENTER);
    DrawTextLine(t, L"设置", fmt_h.Get(),
                 D2D1::RectF(W * 0.195f, H * 0.115f, W * 0.855f, H * 0.165f), kColCrimson);
    DrawSectionDivider(t, W * 0.20f, H * 0.172f, W * 0.65f);

    auto fmt_lbl = MakeFormat(false, 21.5f, true, false, DWRITE_TEXT_ALIGNMENT_LEADING);
    auto fmt_opt = MakeFormat(false, 18.5f, true, false, DWRITE_TEXT_ALIGNMENT_CENTER);

    for (const auto& row : kPage1SettingRows) {
        const auto first = row.SegmentBounds(0);
        DrawTextLine(t, row.label, fmt_lbl.Get(),
                     D2D1::RectF(W * 0.195f, first.t, first.l - 12.0f, first.b), kColInk);
        for (std::size_t i = 0; i < row.segments.size(); ++i) {
            const auto& segment = row.segments[i];
            DrawSegment(t, row.SegmentBounds(i), segment.text, fmt_opt.Get(),
                        draft.*row.value == segment.value, hover_hit == segment.id);
        }
    }
    DrawSectionDivider(t, W * 0.20f, H * 0.425f, W * 0.65f);

    auto draw_switch = [&](const wchar_t* label, bool on, float ry) {
        const float y = H * ry;
        DrawTextLine(t, label, fmt_lbl.Get(), D2D1::RectF(W * 0.195f, y - 18.0f, W * 0.72f, y + 18.0f), kColInk);
        const float sw = 54.0f, sh = 28.0f, r = 14.0f;
        const float x0 = W * 0.852f - sw;
        const float y0 = y - sh * 0.5f;
        const auto track = D2D1::RectF(x0, y0, x0 + sw, y0 + sh);
        const float track_opacity = on ? 0.80f : 0.50f;
        ComPtr<ID2D1SolidColorBrush> brass;
        t->CreateSolidColorBrush(D2D1::ColorF(0x8F663F), &brass);
        if (bmp_toggle_track) {
            t->DrawBitmap(bmp_toggle_track.Get(), track, track_opacity);
        } else if (brass) {
            brass->SetOpacity(track_opacity);
            t->FillRoundedRectangle(D2D1::RoundedRect(track, 5.0f, 5.0f), brass.Get());
            brass->SetOpacity(1.0f);
        }
        const float kx = on ? (x0 + sw - r) : (x0 + r);
        auto* gem = on ? bmp_gem_blue.Get() : bmp_gem_off.Get();
        if (gem) {
            t->DrawBitmap(gem, D2D1::RectF(kx - 11.0f, y - 11.0f, kx + 11.0f, y + 11.0f));
        } else if (brass) {
            if (auto diamond = BuildPolyGeometry({{kx, y - 9.0f}, {kx + 9.0f, y}, {kx, y + 9.0f}, {kx - 9.0f, y}})) {
                if (!on) brass->SetOpacity(0.62f);
                t->FillGeometry(diamond.Get(), brass.Get());
            }
        }
    };

    draw_switch(L"语言选择器", draft.show_selector.value_or(false), kPage1SelectorY);
    draw_switch(L"标点修正", draft.punctuation_cleanup.value_or(true), kPage1PunctuationY);
    draw_switch(L"已审核进度", draft.show_reviewed_progress.value_or(false), kPage1ReviewedY);
    DrawSectionDivider(t, W * 0.20f, H * 0.623f, W * 0.65f);

    auto fmt_link = MakeFormat(false, 24.5f, true, false, DWRITE_TEXT_ALIGNMENT_CENTER);
    for (const auto& link : kPage1Links) {
        DrawTextLine(t, link.text, fmt_link.Get(), link.bounds.d2d(),
                     hover_hit == link.id ? kColMenuBlueHi : kColMenuBlue, true);
    }

    if (IsDirty()) {
        auto fmt_act = MakeFormat(false, 19.5f, true, false, DWRITE_TEXT_ALIGNMENT_TRAILING);
        DrawTextLine(t, L"撤销", fmt_act.Get(),
                     D2D1::RectF(W * 0.60f, H * 0.850f, W * 0.742f, H * 0.892f),
                     hover_hit == HitId::p1_revert ? kColInk2Hi : kColInk2);
        DrawTextLine(t, L"保存", fmt_act.Get(),
                     D2D1::RectF(W * 0.750f, H * 0.850f, W * 0.848f, H * 0.892f),
                     hover_hit == HitId::p1_save ? kColCrimsonHi : kColCrimson);
    }
}

void SpellbookApp::DrawPage1RightContent(ID2D1RenderTarget* t, UINT spine) {
    if (bmp_leaf_right) t->DrawBitmap(bmp_leaf_right.Get(), D2D1::RectF(0, 0, kPageW, kPageH));

    auto fmt_sec = MakeFormat(false, 23.5f, true, false, DWRITE_TEXT_ALIGNMENT_LEADING);
    auto fmt_rbtn = MakeFormat(false, 19.5f, true, false, DWRITE_TEXT_ALIGNMENT_TRAILING);

    DrawTextLine(t, L"正文强调预览", fmt_sec.Get(), D2D1::RectF(kToolsX, 118.0f, kToolsRight, 158.0f), kColCrimson);
    DrawBookFrame(t, kEmphasisBox, hover_hit == HitId::p1_emphasis_preview);
    DrawBodySample(t, D2D1::RectF(kToolsX + 12.0f, kEmphasisBox.t + 10.0f, kToolsRight - 12.0f,
                                 kEmphasisBox.b - 10.0f), 22.0f, draft.language != L"original");
    DrawSectionDivider(t, kToolsX, 262.0f, kToolsW);

    DrawTextLine(t, L"缺字检测", fmt_sec.Get(), kGlyphTitle.d2d(), kColCrimson);
    DrawTextLine(t, L"扫描汉化包", fmt_rbtn.Get(), kGlyphTitle.d2d(),
                 hover_hit == HitId::p1_glyph_scan ? kColMenuBlueHi : kColMenuBlue);
    DrawIdleEditor(t, glyph_surface, kGlyphBox, spine);
    auto fmt_sum = MakeFormat(false, 19.5f, true, false, DWRITE_TEXT_ALIGNMENT_LEADING);
    DrawTextLine(t, glyph_summary, fmt_sum.Get(), kGlyphSummary.d2d(), kColInk);
    DrawSectionDivider(t, kToolsX, 490.0f, kToolsW);

    DrawTextLine(t, L"配置编辑", fmt_sec.Get(), kIniTitle.d2d(), kColCrimson);
    DrawTextLine(t, L"恢复默认", fmt_rbtn.Get(), kIniTitle.d2d(),
                 hover_hit == HitId::p1_ini_reset ? kColInk2Hi : kColInk2);
    DrawIdleEditor(t, ini_surface, kIniBox, spine);
    DrawSectionDivider(t, kToolsX, 816.0f, kToolsW);

    if (IsDirty()) {
        auto fmt_act = MakeFormat(false, 19.5f, true, false, DWRITE_TEXT_ALIGNMENT_LEADING);
        DrawTextLine(t, L"撤销", fmt_act.Get(),
                     kToolsRevert.d2d(),
                     hover_hit == HitId::p1_r_revert ? kColInk2Hi : kColInk2);
        DrawTextLine(t, L"保存", fmt_act.Get(),
                     kToolsSave.d2d(),
                     hover_hit == HitId::p1_r_save ? kColCrimsonHi : kColCrimson);
    }
}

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
    draw_preset(kFontPresets[0], L"正文", HitId::font_preset_body, true);
    draw_preset(kFontPresets[1], L"界面", HitId::font_preset_ui, true);
    draw_preset(kFontPresets[2], L"选项", HitId::font_preset_choices, true);
    draw_preset(kFontPresets[3], L"全部", HitId::font_preset_all, true);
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
            if (focused && bmp_canvas_highlight) {
                left->DrawBitmap(bmp_canvas_highlight.Get(), track, 0.22f);
            }
            if (kFontVariantLabels[i][0] != L'\0') {
                DrawTextLine(left, kFontVariantLabels[i], variant_fmt.Get(),
                             D2D1::RectF(kFontRowTrackX + 10.0f, row.t, kFontFileX - 6.0f, row.b),
                             focused ? kColMenuBlue : kColInk2);
            }
            DrawTextLine(left, FontBindingLabel(binding), ellipsis.Get(),
                         D2D1::RectF(kFontFileX, row.t, kFontChooseX - 6.0f, row.b),
                         binding.empty() ? kColSubtle : kColMenuBlue);
            const auto pick_id = focused ? HitId::font_pick : HitId::none;
            const auto clear_id = focused ? HitId::font_clear : HitId::none;
            DrawFontLink(left, {kFontChooseX, row.t, kFontClearX, row.b}, L"选择", pick_id, true);
            if (!binding.empty()) DrawFontLink(left, {kFontClearX, row.t, row.r, row.b}, L"×", clear_id, true, true);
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
    const bool hovered = id != HitId::none && hover_hit == id;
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
        const auto* sample = compact ? L"你合上书，朝训练场走去。\nAa Bb Cc 0123456789"
                                     : L"你合上书，朝训练场走去。\nThe spellbook opens.\nAa Bb Cc 0123456789";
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
        const float y = kFontList.t + (row - font_scroll) * kFontCandidateHeight;
        const auto box = D2D1::RectF(kFontList.l + 4.0f, y + 2.0f, kFontScroll.l - 3.0f, y + kFontCandidateHeight - 2.0f);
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
    DrawFontPreview(right, {kToolsX, 220.0f, kToolsRight, 452.0f});
    DrawSectionDivider(right, kToolsX, 482.0f, kToolsW);
    DrawFontLink(right, kFontApply, L"应用字体", HitId::font_apply,
                 font_bindings != saved_settings.vector_font_bindings, true);
    if (!font_status.empty()) {
        DrawTextLine(right, font_status, action.Get(), D2D1::RectF(kToolsX, 604.0f, kToolsRight, 698.0f),
                     font_save_failed ? kColAlert : kColGreen);
    }
}

void SpellbookApp::DrawPage0LeftContent(ID2D1RenderTarget* t) const {
    // Inner carved frame on Page 0 Left (matches .sb-inner-left in v8)
    const float ix0 = kHomeLeft;
    const float ix1 = kHomeRight;
    const float iy0 = kHomeTop;
    const float iy1 = kHomeTop + kHomeHeight;
    const float iw = ix1 - ix0;
    const float ih = iy1 - iy0;
    const float cx = (ix0 + ix1) * 0.5f;

    auto fmt_menu = MakeFormat(false, 31.0f, true, false, DWRITE_TEXT_ALIGNMENT_CENTER);
    const float disabled_a = IsBusy() ? 0.40f : 1.0f;

    if (mode == AppMode::uninstalled || (mode == AppMode::busy && pre_busy_mode == AppMode::uninstalled)) {
        const float y1 = iy0 + ih * 0.470f;
        const float y2 = iy0 + ih * 0.590f;
        D2D1_COLOR_F c1 = (hover_hit == HitId::uninst_install && !IsBusy()) ? kColCrimsonHi : kColCrimson;
        c1.a *= disabled_a;
        D2D1_COLOR_F c2 = (hover_hit == HitId::uninst_import && !IsBusy()) ? kColMenuBlueHi : kColMenuBlue;
        c2.a *= disabled_a;
        DrawTextLine(t, L"安装汉化", fmt_menu.Get(), D2D1::RectF(ix0, y1 - 26.0f, ix1, y1 + 26.0f), c1, true);
        DrawSeparator(t, cx - iw * 0.30f, (y1 + y2) * 0.5f, iw * 0.60f, 3.0f);
        DrawTextLine(t, L"导入汉化包", fmt_menu.Get(), D2D1::RectF(ix0, y2 - 26.0f, ix1, y2 + 26.0f), c2, true);
    } else {
        const auto menu_mode = IsBusy() ? pre_busy_mode : mode;
        const bool need_repair = menu_mode == AppMode::repair || menu_mode == AppMode::error;
        auto fmt_row = MakeFormat(false, 28.0f, true, false, DWRITE_TEXT_ALIGNMENT_CENTER);
        auto fmt_last = MakeFormat(false, 25.5f, true, false, DWRITE_TEXT_ALIGNMENT_CENTER);
        auto action = [&](int row, int part, const wchar_t* text, HitId id,
                          D2D1_COLOR_F color, D2D1_COLOR_F highlight) {
            const auto r = HomeRow(row, part);
            if (hover_hit == id && !IsBusy()) color = highlight;
            color.a *= disabled_a;
            DrawTextLine(t, text, row == 4 ? fmt_last.Get() : fmt_row.Get(),
                         D2D1::RectF(r.l, r.t, r.r, r.b), color, true);
        };
        action(0, 0, L"启动游戏", HitId::inst_primary, kColMenuBlue, kColMenuBlueHi);
        action(1, 0, L"修复汉化", HitId::inst_repair,
               need_repair ? kColCrimson : kColMenuBlue, need_repair ? kColCrimsonHi : kColMenuBlueHi);
        action(2, locale_offer ? 1 : 0, locale_offer ? L"立即更新" : L"在线更新",
               HitId::inst_update, kColMenuBlue, kColMenuBlueHi);
        if (locale_offer) {
            D2D1_COLOR_F dot_col = kColSubtle;
            dot_col.a *= disabled_a;
            DrawTextLine(t, L"·", fmt_row.Get(),
                         D2D1::RectF(cx - 14.0f, HomeRowY(2) - 24.0f, cx + 14.0f, HomeRowY(2) + 24.0f), dot_col);
            action(2, 2, L"取消", HitId::inst_update_cancel, kColInk2, kColInk2Hi);
        }
        action(3, 0, L"本地导入", HitId::inst_import, kColMenuBlue, kColMenuBlueHi);
        action(4, uninstall_confirm ? 1 : 0, uninstall_confirm ? L"确认卸载" : L"卸载汉化",
               uninstall_confirm ? HitId::inst_confirm_yes : HitId::inst_uninstall,
               uninstall_confirm ? kColCrimson : kColSubtle, kColCrimsonHi);
        if (uninstall_confirm) {
            D2D1_COLOR_F dot_col = kColSubtle;
            dot_col.a *= disabled_a;
            DrawTextLine(t, L"·", fmt_last.Get(),
                         D2D1::RectF(cx - 14.0f, HomeRowY(4) - 24.0f, cx + 14.0f, HomeRowY(4) + 24.0f), dot_col);
            action(4, 2, L"取消", HitId::inst_confirm_no, kColInk2, kColInk2Hi);
        }
        for (int row = 0; row < 4; ++row) {
            DrawSeparator(t, cx - iw * 0.30f, (HomeRowY(row) + HomeRowY(row + 1)) * 0.5f, iw * 0.60f);
        }
    }

    // Torn-Linen Inline Progress Strip (Busy) or Error Card (Error)
    const auto notice_rect = D2D1::RectF(ix0 + iw * 0.03f, iy1 - ih * 0.195f, ix1 - iw * 0.03f, iy1 - ih * 0.085f);
    if (mode == AppMode::busy) {
        DrawTornPaperScrap(t, notice_rect);
        auto fmt_st = MakeFormat(false, 19.0f, true, false, DWRITE_TEXT_ALIGNMENT_LEADING);
        auto fmt_pct = MakeFormat(false, 18.0f, true, false, DWRITE_TEXT_ALIGNMENT_TRAILING);
        DrawTextLine(t, busy_stage_text.empty() ? L"正在处理…" : busy_stage_text, fmt_st.Get(),
                     D2D1::RectF(notice_rect.left + 20.0f, notice_rect.top + 14.0f,
                                 notice_rect.right - 74.0f, notice_rect.top + 48.0f), kColInk);
        const int pct = static_cast<int>(std::lround(std::clamp(busy_progress, 0.0f, 1.0f) * 100.0f));
        DrawTextLine(t, std::to_wstring(pct) + L"%", fmt_pct.Get(),
                     D2D1::RectF(notice_rect.right - 78.0f, notice_rect.top + 14.0f,
                                 notice_rect.right - 20.0f, notice_rect.top + 48.0f), kColCrimson);
        const float bar_y = notice_rect.bottom - 24.0f;
        const float bar_l = notice_rect.left + 20.0f;
        const float bar_r = notice_rect.right - 20.0f;
        ComPtr<ID2D1SolidColorBrush> tr, fl;
        t->CreateSolidColorBrush(D2D1::ColorF(0x443422, 0.22f), &tr);
        t->CreateSolidColorBrush(kColCrimson, &fl);
        if (tr) t->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(bar_l, bar_y, bar_r, bar_y + 5.0f), 2.5f, 2.5f), tr.Get());
        if (fl && busy_progress > 0.0f) t->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(bar_l, bar_y, bar_l + (bar_r - bar_l) * std::clamp(busy_progress, 0.0f, 1.0f), bar_y + 5.0f), 2.5f, 2.5f), fl.Get());
    } else if (locale_offer) {
        DrawTornPaperScrap(t, notice_rect);
        auto fmt_notice = MakeFormat(false, 19.0f, true, false, DWRITE_TEXT_ALIGNMENT_CENTER);
        DrawTextLine(t, std::format(L"发现新译文 {}", locale_offer->version), fmt_notice.Get(),
                     D2D1::RectF(notice_rect.left + 20.0f, notice_rect.top + 10.0f,
                                 notice_rect.right - 20.0f, notice_rect.top + 43.0f), kColInk);
        const auto summary = FormatLocaleProgress(*locale_offer, draft.show_reviewed_progress.value_or(false));
        if (!summary.empty()) {
            auto fmt_progress = MakeFormat(false, 17.5f, true, false, DWRITE_TEXT_ALIGNMENT_CENTER);
            DrawTextLine(t, summary, fmt_progress.Get(),
                         D2D1::RectF(notice_rect.left + 20.0f, notice_rect.top + 43.0f,
                                     notice_rect.right - 20.0f, notice_rect.bottom - 10.0f), kColSubtle);
        }
    } else if (mode == AppMode::error && !error_title.empty()) {
        DrawTornPaperScrap(t, notice_rect);
        auto fmt_et = MakeFormat(false, 19.0f, true, false, DWRITE_TEXT_ALIGNMENT_LEADING);
        auto fmt_eb = MakeFormat(false, 18.0f, true, false, DWRITE_TEXT_ALIGNMENT_TRAILING);
        DrawTextLine(t, error_title, fmt_et.Get(),
                     D2D1::RectF(notice_rect.left + 20.0f, notice_rect.top + 12.0f,
                                 notice_rect.right - 108.0f, notice_rect.bottom - 12.0f), kColCrimson);
        DrawTextLine(t, L"复制诊断", fmt_eb.Get(),
                     D2D1::RectF(notice_rect.right - 110.0f, notice_rect.top + 12.0f,
                                 notice_rect.right - 20.0f, notice_rect.bottom - 12.0f),
                     hover_hit == HitId::error_copy ? kColMenuBlueHi : kColMenuBlue);
    }

    // Single-Word Compass Arch Status Inscription directly beneath round seal
    const wchar_t* arch_txt = L"未安装";
    D2D1_COLOR_F arch_col = kColInk2;
    if (mode == AppMode::installed) { arch_txt = L"已安装"; arch_col = kColGreen; }
    else if (mode == AppMode::repair) { arch_txt = L"需修复"; arch_col = kColCrimson; }
    else if (mode == AppMode::busy) { arch_txt = L"处理中"; arch_col = kColCrimson; }
    else if (mode == AppMode::error) { arch_txt = L"异常"; arch_col = kColCrimson; }

    auto fmt_arch = MakeFormat(false, 20.0f, true, false, DWRITE_TEXT_ALIGNMENT_CENTER);
    DrawTextLine(t, arch_txt, fmt_arch.Get(),
                 D2D1::RectF(ix0, iy1 - ih * 0.060f, ix1, iy1 - ih * 0.004f), arch_col, true);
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

std::wstring FormatConciseGlyphSummary(const std::wstring& full_report) {
    if (full_report.empty()) return L"无缺字";
    if (full_report.starts_with(L"字体覆盖未知")) return L"字体资源未就绪";
    if (full_report.starts_with(L"没有找到")) return L"未找到译文目录";
    if (full_report.starts_with(L"检查未完成")) return L"字体资源未就绪";

    std::vector<std::wstring> unique_chars;
    std::set<std::wstring> seen;
    std::size_t pos = 0;
    while (pos < full_report.size()) {
        const std::size_t eol = full_report.find('\n', pos);
        const std::size_t end = (eol == std::wstring::npos) ? full_report.size() : eol;
        std::wstring_view line(full_report.data() + pos, end - pos);
        if (!line.empty() && line.back() == L'\r') line.remove_suffix(1);
        pos = (eol == std::wstring::npos) ? full_report.size() : eol + 1;

        const auto marker = line.find(L"  U+");
        if (marker != std::wstring_view::npos && marker > 0 && marker <= 4) {
            std::wstring ch(line.substr(0, marker));
            if (seen.insert(ch).second) unique_chars.push_back(std::move(ch));
        }
    }

    if (unique_chars.empty()) return L"无缺字";
    std::wstring out = L"缺 " + std::to_wstring(unique_chars.size()) + L"：";
    const std::size_t cap = std::min<std::size_t>(unique_chars.size(), 10);
    for (std::size_t i = 0; i < cap; ++i) {
        if (i) out += L' ';
        out += unique_chars[i];
    }
    if (unique_chars.size() > cap) out += L" …";
    return out;
}

}  // namespace sfh::launcher

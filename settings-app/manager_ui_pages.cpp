#include "manager_ui_layout.h"
#include "ui_layout_rects.h"

#include <cmath>

namespace sfh::launcher {

namespace {

void ApplyPreviewFace(IDWriteTextLayout& layout, DWRITE_TEXT_RANGE range, const VectorFontPreview& face) {
    layout.SetFontCollection(face.collection.Get(), range);
    layout.SetFontFamilyName(face.family.c_str(), range);
    layout.SetFontWeight(face.weight, range);
    layout.SetFontStyle(face.style, range);
    layout.SetFontStretch(face.stretch, range);
}

ComPtr<IDWriteTextFormat> PreviewFormat(const SpellbookApp& app, bool zh, float px, bool bold, bool italic,
                                      DWRITE_TEXT_ALIGNMENT alignment, DWRITE_PARAGRAPH_ALIGNMENT valign,
                                      DWRITE_WORD_WRAPPING wrapping) {
    if (zh) return app.MakeFormat(italic, px, bold, italic, alignment, valign, wrapping);
    ComPtr<IDWriteTextFormat> format;
    if (SUCCEEDED(app.dw_factory->CreateTextFormat(L"Georgia", nullptr,
            bold ? DWRITE_FONT_WEIGHT_BOLD : DWRITE_FONT_WEIGHT_NORMAL,
            italic ? DWRITE_FONT_STYLE_ITALIC : DWRITE_FONT_STYLE_NORMAL,
            DWRITE_FONT_STRETCH_NORMAL, px, L"en-US", &format))) {
        format->SetTextAlignment(alignment);
        format->SetParagraphAlignment(valign);
        format->SetWordWrapping(wrapping);
    }
    return format;
}

}  // namespace

void SpellbookApp::ApplyBodyEmphasis(IDWriteTextLayout* layout, DWRITE_TEXT_RANGE range, bool zh) const {
    const bool italic = !zh || draft.body_italic_style == L"italic";
    layout->SetFontWeight(italic ? DWRITE_FONT_WEIGHT_REGULAR : DWRITE_FONT_WEIGHT_BOLD, range);
    if (italic && zh) {
        layout->SetFontFamilyName(font_italic_family.c_str(), range);
    }
    if (italic || draft.body_italic_style == L"bold_italic") {
        layout->SetFontStyle(zh ? DWRITE_FONT_STYLE_OBLIQUE : DWRITE_FONT_STYLE_ITALIC, range);
    }
}

void SpellbookApp::DrawBodySample(ID2D1RenderTarget* t, const D2D1_RECT_F& r, float px, bool zh) const {
    const std::wstring_view lead = zh ? L"你随军士长快步赶往训练场，" : L"You walk toward the yard, ";
    std::wstring text(lead);
    text += zh ? L"路上他用皮革把长棍底端包裹起来。" : L"wrapping leather around his staff.";
    const bool typeset = zh && draft.typography_mode != L"off";
    auto fmt = PreviewFormat(*this, zh, px, false, false, DWRITE_TEXT_ALIGNMENT_LEADING,
                             DWRITE_PARAGRAPH_ALIGNMENT_NEAR,
                             zh && draft.kinsoku_mode == L"loose" ? DWRITE_WORD_WRAPPING_CHARACTER
                                                                 : DWRITE_WORD_WRAPPING_WRAP);
    ComPtr<IDWriteTextLayout> layout;
    if (!fmt || FAILED(dw_factory->CreateTextLayout(text.c_str(), static_cast<UINT32>(text.size()), fmt.Get(),
                                                    r.right - r.left, r.bottom - r.top, &layout))) return;
    layout->SetLineSpacing(DWRITE_LINE_SPACING_METHOD_UNIFORM, px * 1.38f, px * 1.08f);
    if (typeset && draft.typography_mode == L"strict") layout->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_JUSTIFIED);

    const DWRITE_TEXT_RANGE emphasis_range{static_cast<UINT32>(lead.size()),
                                           static_cast<UINT32>(text.size() - lead.size())};
    PreviewGlyphRunFace runs[]{
        {{0, emphasis_range.startPosition}, {}}, {emphasis_range, {}}
    };
    ApplyBodyEmphasis(layout.Get(), emphasis_range, zh);
    if (zh) {
        const fs::path root(game_root);
        const std::size_t slots[]{0, BookPreviewEmphasisSlot(draft.body_italic_style, zh)};
        for (std::size_t i = 0; i < std::size(runs); ++i) {
            auto& run = runs[i];
            if (run.range.length == 0) continue;
            const auto& face = book_text_preview.Face(dw_factory5.Get(), root, slots[i], draft.vector_font_bindings[slots[i]]);
            if (face.family.empty()) continue;
            ApplyPreviewFace(*layout.Get(), run.range, face);
            run.faces = face.draw_faces;
        }
    }
    if (auto* ink = SolidBrush(t, kColBody))
        DrawVectorFontPreviewLayout(t, layout.Get(), r, ink, runs);
}

ui_layout::BookPreviewStyle ui_layout::BookPreviewLineStyle(std::size_t slot) noexcept {
    const bool bold_italic = slot == vector_font_profile_index("Baskerville-BoldItalic");
    return {bold_italic || slot == vector_font_profile_index("Baskerville-Bold") ||
                slot == vector_font_profile_index("Helvetica-Bold"),
            bold_italic || slot == vector_font_profile_index("Baskerville-Italic") ||
                slot == vector_font_profile_index("Helvetica-Oblique")};
}

void DrawBookPreviewLine(const SpellbookApp& app, ID2D1RenderTarget* target, std::wstring_view text,
                         const D2D1_RECT_F& rect, float px, std::size_t slot, D2D1_COLOR_F color, bool wrap) {
    const bool zh = app.draft.language != L"original";
    const auto wrapping = !wrap ? DWRITE_WORD_WRAPPING_NO_WRAP : DWRITE_WORD_WRAPPING_WRAP;
    const auto [bold, italic] = ui_layout::BookPreviewLineStyle(slot);
    auto fmt = PreviewFormat(app, zh, px, bold, italic, DWRITE_TEXT_ALIGNMENT_CENTER,
                             DWRITE_PARAGRAPH_ALIGNMENT_CENTER, wrapping);
    if (!fmt) return;
    ComPtr<IDWriteTextLayout> layout;
    if (FAILED(app.dw_factory->CreateTextLayout(text.data(), static_cast<UINT32>(text.size()), fmt.Get(),
                                               rect.right - rect.left, rect.bottom - rect.top, &layout))) return;
    if (wrap) layout->SetLineSpacing(DWRITE_LINE_SPACING_METHOD_UNIFORM, px * 1.18f, px * 0.93f);
    PreviewGlyphRunFace run{{0, static_cast<UINT32>(text.size())}, {}};
    if (zh) {
        const auto& face = app.book_text_preview.Face(app.dw_factory5.Get(), fs::path(app.game_root), slot,
                                                      app.draft.vector_font_bindings[slot]);
        if (!face.family.empty()) {
            ApplyPreviewFace(*layout.Get(), run.range, face);
            run.faces = face.draw_faces;
        }
    }
    if (auto* ink = app.SolidBrush(target, color))
        DrawVectorFontPreviewLayout(target, layout.Get(), rect, ink, {&run, 1});
}

void SpellbookApp::DrawTextLine(ID2D1RenderTarget* target, const std::wstring& text, IDWriteTextFormat* fmt,
                  const D2D1_RECT_F& rect, D2D1_COLOR_F color, bool emboss_light) const {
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

}  // namespace sfh::launcher

#include "manager_ui_layout.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace sfh::launcher {

bool RectF::contains(float x, float y) const noexcept {
    return x >= l && x <= r && y >= t && y <= b;
}

D2D1_RECT_F RectF::d2d() const noexcept { return D2D1::RectF(l, t, r, b); }

BookRaster BookRaster::Fit(UINT width, UINT height) noexcept {
    if (width >= 2 && height && std::lround(width * kBookH / kBookW) == static_cast<LONG>(height)) {
        const auto size = D2D1::SizeU(width, height);
        return {size, {0, 0}, size};
    }
    const auto scale = std::min(width / kBookW, height / kBookH);
    const auto w = std::max(2L, std::lround(scale * kBookW));
    const auto h = std::max(1L, std::lround(scale * kBookH));
    return {D2D1::SizeU(w, h), {(static_cast<LONG>(width) - w) / 2, (static_cast<LONG>(height) - h) / 2},
            D2D1::SizeU(width, height)};
}

UINT BookRaster::Spine() const noexcept { return pixels.width / 2; }

D2D1_SIZE_U BookRaster::PagePixels(bool right) const noexcept {
    return D2D1::SizeU(right ? pixels.width - Spine() : Spine(), pixels.height);
}

D2D1_RECT_F BookRaster::PageBounds(bool right) const noexcept {
    return D2D1::RectF(right ? static_cast<float>(Spine()) : 0.0f, 0.0f,
        static_cast<float>(right ? pixels.width : Spine()), static_cast<float>(pixels.height));
}

D2D1::Matrix3x2F BookRaster::PageTransform(bool right) const noexcept {
    const auto size = PagePixels(right);
    return D2D1::Matrix3x2F::Scale(size.width / kPageW, size.height / kPageH) *
           D2D1::Matrix3x2F::Translation(right ? static_cast<float>(Spine()) : 0.0f, 0.0f);
}

D2D1::Matrix3x2F BookRaster::CurlTransform() const noexcept {
    return D2D1::Matrix3x2F::Translation(-kSpineX, 0.0f) *
           D2D1::Matrix3x2F::Scale(PagePixels(true).width / (kBookW - kSpineX), pixels.height / kBookH) *
           D2D1::Matrix3x2F::Translation(static_cast<float>(Spine()), 0.0f);
}

void SpellbookApp::DrawSoftDiffusedShadow(ID2D1RenderTarget* target, const D2D1_RECT_F& r, float radius, float peak_alpha) const {
    ComPtr<ID2D1SolidColorBrush> shadow;
    if (FAILED(target->CreateSolidColorBrush(D2D1::ColorF(0x160E06), &shadow))) return;
    constexpr int layers = 5;
    for (int step = layers; step >= 1; --step) {
        const float d = static_cast<float>(step);
        const float weight = (layers + 1.0f - d) / layers;
        const float outer_weight = (layers - d) / layers;
        const float outer_alpha = peak_alpha * outer_weight * outer_weight;
        shadow->SetOpacity((peak_alpha * weight * weight - outer_alpha) / (1.0f - outer_alpha));
        target->FillRoundedRectangle(D2D1::RoundedRect(
            D2D1::RectF(r.left - d, r.top + 2.0f - d, r.right + d, r.bottom + 2.0f + d),
            radius + d, radius + d), shadow.Get());
    }
}

ComPtr<ID2D1PathGeometry> SpellbookApp::BuildPolyGeometry(const std::vector<Vec2>& pts) const {
    if (pts.size() < 3) return nullptr;
    ComPtr<ID2D1PathGeometry> geo;
    if (FAILED(d2d_factory->CreatePathGeometry(&geo))) return nullptr;
    ComPtr<ID2D1GeometrySink> sink;
    if (FAILED(geo->Open(&sink))) return nullptr;
    sink->BeginFigure(D2D1::Point2F(pts[0].x, pts[0].y), D2D1_FIGURE_BEGIN_FILLED);
    for (std::size_t i = 1; i < pts.size(); ++i) {
        sink->AddLine(D2D1::Point2F(pts[i].x, pts[i].y));
    }
    sink->EndFigure(D2D1_FIGURE_END_CLOSED);
    if (FAILED(sink->Close())) return nullptr;
    return geo;
}

void SpellbookApp::DrawConicalCurlOverlay(ID2D1RenderTarget* t, D2D1_SIZE_U right_pixels, ID2D1Bitmap* revealed_bmp,
                            ID2D1Bitmap* back_bmp, bool back_is_right_leaf) const {
    const CurlGeometry g = ComputeCurlGeometry(curl.ax, curl.ay);
    if (g.flat_front) return;

    const auto make_page_brush = [&](ID2D1Bitmap* bitmap, const D2D1::Matrix3x2F& transform,
                                     D2D1_BITMAP_INTERPOLATION_MODE interpolation) {
        ComPtr<ID2D1BitmapBrush> brush;
        if (bitmap && SUCCEEDED(t->CreateBitmapBrush(bitmap, &brush))) {
            const auto size = bitmap->GetPixelSize();  // All page bitmaps have 96 DPI metadata.
            brush->SetTransform(D2D1::Matrix3x2F::Scale((kBookW - kSpineX) / size.width,
                                                        kBookH / size.height) * transform);
            brush->SetInterpolationMode(interpolation);
        }
        return brush;
    };
    const auto fill = [&](auto& brush, const auto& stops, float dx, float dy, float opacity = 1.0f) {
        if (!brush) {
            ComPtr<ID2D1GradientStopCollection> collection;
            if (FAILED(t->CreateGradientStopCollection(stops, std::size(stops), &collection)) ||
                FAILED(t->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties({}, {}),
                                                     collection.Get(), &brush))) return false;
        }
        brush->SetStartPoint(D2D1::Point2F(g.mx, g.my));
        brush->SetEndPoint(D2D1::Point2F(g.mx + dx, g.my + dy));
        brush->SetOpacity(opacity);
        return true;
    };

    // The current right page is already in place. Expose the next page only inside the peel.
    if (auto peel_geo = BuildPolyGeometry(g.peeled_poly)) {
        const auto size = revealed_bmp ? revealed_bmp->GetPixelSize() : D2D1::SizeU();
        const auto sampling = size.width == right_pixels.width && size.height == right_pixels.height
            ? D2D1_BITMAP_INTERPOLATION_MODE_NEAREST_NEIGHBOR : D2D1_BITMAP_INTERPOLATION_MODE_LINEAR;
        if (auto revealed = make_page_brush(revealed_bmp, D2D1::Matrix3x2F::Translation(kSpineX, 0.0f),
                                           sampling)) {
            if (revealed_bmp->GetPixelFormat().alphaMode != D2D1_ALPHA_MODE_IGNORE) {
                if (auto* paper = SolidBrush(t, D2D1::ColorF(0xDCD0B8))) t->FillGeometry(peel_geo.Get(), paper);
            }
            t->FillGeometry(peel_geo.Get(), revealed.Get());
        }
        const float shadow_w = 34.0f + g.arch_lift * 62.0f;
        const D2D1_GRADIENT_STOP stops[3] = {
            {0.00f, D2D1::ColorF(0x140E07, 0.28f)},
            {0.28f, D2D1::ColorF(0x140E07, 0.14f)},
            {1.00f, D2D1::ColorF(0x140E07, 0.0f)},
        };
        if (fill(curl_cast_shadow, stops, g.nx * shadow_w, g.ny * shadow_w,
                 (0.20f + g.arch_lift * 0.08f) / 0.28f)) {
            t->FillGeometry(peel_geo.Get(), curl_cast_shadow.Get());
        }
    }

    // Soft crease on the part of the front sheet that stays flat.
    if (auto front_geo = BuildPolyGeometry(g.front_poly)) {
        const float crease_w = 16.0f + g.arch_lift * 18.0f;
        const D2D1_GRADIENT_STOP stops[3] = {
            {0.00f, D2D1::ColorF(0x20160A, 0.20f)},
            {0.45f, D2D1::ColorF(0x20160A, 0.05f)},
            {1.00f, D2D1::ColorF(0x20160A, 0.0f)},
        };
        if (fill(curl_crease_shadow, stops, -g.nx * crease_w, -g.ny * crease_w)) {
            t->FillGeometry(front_geo.Get(), curl_crease_shadow.Get());
        }
    }

    // 3. Curled-over back face (soft layered drop shadow + Householder-reflected back sheet + cylindrical highlight)
    if (auto back_geo = BuildPolyGeometry(g.back_poly)) {
        D2D1_MATRIX_3X2_F saved_xf{};
        t->GetTransform(&saved_xf);

        // Multi-step feathered shadow cast by lifted sheet
        if (auto* sh = SolidBrush(t, D2D1::ColorF(0x120C06))) {
            for (int step = 6; step >= 1; --step) {
                const float dist = (1.8f + g.arch_lift * 2.3f) * static_cast<float>(step);
                const float weight = (7.0f - static_cast<float>(step)) / 6.0f;
                sh->SetColor(D2D1::ColorF(0x120C06, (0.066f + g.arch_lift * 0.026f) * weight * weight));
                t->SetTransform(D2D1::Matrix3x2F::Translation(-g.nx * dist, -g.ny * dist) * saved_xf);
                t->FillGeometry(back_geo.Get(), sh);
            }
        }
        t->SetTransform(saved_xf);

        // Mirror the next left page into the right half, then reflect it across the fold.
        const float mdn = g.mx * g.nx + g.my * g.ny;
        const auto reflect = D2D1::Matrix3x2F(
            1.0f - 2.0f * g.nx * g.nx, -2.0f * g.nx * g.ny,
            -2.0f * g.nx * g.ny, 1.0f - 2.0f * g.ny * g.ny,
            2.0f * mdn * g.nx, 2.0f * mdn * g.ny);
        const auto flip = back_is_right_leaf ? D2D1::Matrix3x2F::Translation(kSpineX, 0.0f)
            : D2D1::Matrix3x2F::Scale(-1.0f, 1.0f) * D2D1::Matrix3x2F::Translation(kBookW, 0.0f);
        if (!back_bmp || back_bmp->GetPixelFormat().alphaMode != D2D1_ALPHA_MODE_IGNORE) {
            if (auto* paper = SolidBrush(t, D2D1::ColorF(0xDCD0B8))) t->FillGeometry(back_geo.Get(), paper);
        }
        if (auto ink = make_page_brush(back_bmp, flip * reflect, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR)) {
            t->FillGeometry(back_geo.Get(), ink.Get());
        }

        const float curl_band = 38.0f + g.arch_lift * 54.0f;
        const D2D1_GRADIENT_STOP stops[5] = {
            {0.00f, D2D1::ColorF(0x261A0C, 0.24f)},
            {0.14f, D2D1::ColorF(0xFFFAEC, 0.42f)},
            {0.38f, D2D1::ColorF(0xFFF8E6, 0.16f)},
            {0.74f, D2D1::ColorF(0x24180C, 0.06f)},
            {1.00f, D2D1::ColorF(0x24180C, 0.0f)},
        };
        if (fill(curl_highlight, stops, -g.nx * curl_band, -g.ny * curl_band)) {
            t->FillGeometry(back_geo.Get(), curl_highlight.Get());
        }
    }
}

void SpellbookApp::PaintFrame(HDC copy_to_dc) {
    if (painting_frame) return;
    painting_frame = true;
    struct FrameGuard {
        bool& active;
        ~FrameGuard() { active = false; }
    } frame_guard{painting_frame};
    if (!copy_to_dc) paint_retry = true;
    if (!EnsureDeviceResources()) return;
    if (live_resizing && !copy_to_dc && frame_rt) {
        ComPtr<ID2D1Bitmap> cached_frame;
        HRESULT hr = frame_rt->GetBitmap(&cached_frame);
        if (SUCCEEDED(hr) && cached_frame) {
            const auto raster = ClientRaster(hwnd);
            const float x = static_cast<float>(raster.origin.x);
            const float y = static_cast<float>(raster.origin.y);
            const auto bounds = D2D1::RectF(x, y, x + raster.pixels.width, y + raster.pixels.height);
            rt->BeginDraw();
            rt->SetTransform(D2D1::Matrix3x2F::Identity());
            rt->Clear(D2D1::ColorF(0x18130E));
            rt->DrawBitmap(cached_frame.Get(), bounds, 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
            hr = rt->EndDraw();
            if (SUCCEEDED(hr)) {
                paint_retry = false;
                return;
            }
            if (hr == D2DERR_RECREATE_TARGET) ReleaseDeviceResources();
            else ReleaseFrameTargets();
        }
    }
    UploadVisiblePageBitmaps();
    const auto raster = ClientRaster(hwnd);
    const bool turning = curl.active && (curl.dragging || curl.animating || curl.riffle_active);
    int current = turning ? curl.pair : spread;
    int next = turning ? curl.pair + 1 : -1;
    if (curl.riffle_active) {
        const int spreads[] = {curl.riffle_forward ? curl.riffle_from : curl.riffle_to,
            4, 5, 2, 6, curl.riffle_forward ? curl.riffle_to : curl.riffle_from};
        const int step = std::clamp(curl.riffle_step, 0, curl.riffle_total - 1);
        const int k = curl.riffle_forward ? step : curl.riffle_total - 1 - step;
        current = spreads[k * 5 / curl.riffle_total];
        next = spreads[(k + 1) * 5 / curl.riffle_total];
    }
    if (spread == 1 && !curl.active && glyph_check_due) {
        StartGlyphCheck(true);
    }
    if (current == 1 || next == 1) {
        EnsureEditControlsCreated();
        PrepareIdleEditor(edit_glyph, kGlyphBox, 19.5f);
        PrepareIdleEditor(edit_ini, kIniBox, 16.5f);
    }
    ComPtr<ID2D1Bitmap> p0_r_bmp, p1_l_bmp, p1_r_bmp, p3_l_bmp, p3_r_bmp;
    HRESULT hr = S_OK;
    const auto prepare = [&](int index, bool right, auto& target, bool& dirty, auto& bitmap, auto draw) {
        if (SUCCEEDED(hr) && (index == current || index == next)) {
            hr = PreparePageBitmap(raster, right, target, dirty, bitmap, draw);
        }
    };
    prepare(0, true, page_p0_right_rt, dirty_p0_right, p0_r_bmp, [&](auto* t) { DrawPage0RightContent(t); });
    prepare(1, false, page_p1_left_rt, dirty_p1_left, p1_l_bmp, [&](auto* t) { DrawPage1LeftContent(t); });
    prepare(1, true, page_p1_right_rt, dirty_p1_right, p1_r_bmp,
            [&](auto* t) { DrawPage1RightContent(t, raster.Spine()); });
    prepare(3, false, page_p3_left_rt, dirty_p3_left, p3_l_bmp, [&](auto* t) { DrawPage3LeftContent(t); });
    prepare(3, true, page_p3_right_rt, dirty_p3_right, p3_r_bmp, [&](auto* t) { DrawPage3RightContent(t); });
    if (SUCCEEDED(hr)) hr = EnsureFrameTarget(raster.pixels);
    if (FAILED(hr)) {
        if (hr == D2DERR_RECREATE_TARGET) ReleaseDeviceResources();
        return;
    }

    auto left_page = [&](int index) -> ID2D1Bitmap* {
        if (index == 1) return p1_l_bmp.Get();
        if (index == 2) return GalleryPageBitmap(*this, false);
        if (index == 3) return p3_l_bmp.Get();
        if (index >= 4) {
            auto* page = bmp_spell_pages[(index - 4) * 2].Get();
            return page ? page : bmp_mon_gal_l.Get();
        }
        return nullptr;
    };
    auto right_page = [&](int index) -> ID2D1Bitmap* {
        if (index == 0) return p0_r_bmp.Get();
        if (index == 1) return p1_r_bmp.Get();
        if (index == 2) return GalleryPageBitmap(*this, true);
        if (index == 3) return p3_r_bmp.Get();
        if (index >= 4) {
            auto* page = bmp_spell_pages[(index - 4) * 2 + 1].Get();
            if (page || bmp_mon_gal_r) return page ? page : bmp_mon_gal_r.Get();
        }
        return bmp_leaf_right.Get();
    };

    auto* target = frame_rt.Get();
    const auto identity = D2D1::Matrix3x2F::Identity();
    const auto curl_transform = raster.CurlTransform();
    target->BeginDraw();
    target->SetTransform(identity);
    target->Clear(D2D1::ColorF(0x18130E));
    const auto draw_flat_page = [&](bool right, ID2D1Bitmap* sheet, ID2D1Bitmap* cover) {
        const auto bounds = raster.PageBounds(right);
        if (!sheet || sheet->GetPixelFormat().alphaMode != D2D1_ALPHA_MODE_IGNORE) {
            if (auto* paper = SolidBrush(target, D2D1::ColorF(right ? 0xDCCDB3 : 0xC1A782))) {
                target->FillRectangle(bounds, paper);
            }
            if (cover) target->DrawBitmap(cover, bounds);
        }
        if (sheet) {
            const auto source = sheet->GetPixelSize();
            const auto dest = raster.PagePixels(right);
            const auto sampling = source.width == dest.width && source.height == dest.height
                ? D2D1_BITMAP_INTERPOLATION_MODE_NEAREST_NEIGHBOR : D2D1_BITMAP_INTERPOLATION_MODE_LINEAR;
            target->DrawBitmap(sheet, bounds, 1.0f, sampling);
        }
    };

    auto* left = left_page(current);
    draw_flat_page(false, left, current == 0 ? bmp_sp1_left.Get() : bmp_sp2_left.Get());
    if (current == 0) {
        target->PushAxisAlignedClip(raster.PageBounds(false), D2D1_ANTIALIAS_MODE_ALIASED);
        target->SetTransform(raster.PageTransform(false));
        DrawPage0LeftContent(target);
        target->SetTransform(identity);
        target->PopAxisAlignedClip();
    } else if (!left && bmp_leaf_right) {
        target->SetTransform(D2D1::Matrix3x2F::Scale(-1.0f, 1.0f) *
            D2D1::Matrix3x2F::Translation(kPageW, 0.0f) * raster.PageTransform(false));
        target->DrawBitmap(bmp_leaf_right.Get(), D2D1::RectF(0.0f, 0.0f, kPageW, kPageH));
        target->SetTransform(identity);
    }
    draw_flat_page(true, right_page(current), bmp_sp2_right.Get());

    // Hover bends the corner of the current sheet. Only a real turn uses the next spread.
    target->SetTransform(curl_transform);
    if (curl.active) {
        auto* back = turning ? left_page(next) : nullptr;
        DrawConicalCurlOverlay(target, raster.PagePixels(true), turning ? right_page(next) : bmp_leaf_right.Get(),
                               back ? back : bmp_leaf_right.Get(), !back);
    }

    auto draw_win_btn = [&](Vec2 center, bool is_close, bool hovered, bool disabled) {
        const auto [cx, cy] = center;
        const float r = 17.5f;
        const float opacity = disabled ? 0.35f : 1.0f;
        const bool wax = is_close && hovered && !disabled;
        const auto rct = D2D1::RectF(cx - r, cy - r, cx + r, cy + r);
        auto* seal = bmp_red_seal_hi ? bmp_red_seal_hi.Get() : bmp_red_seal.Get();
        const D2D1_COLOR_F disc_col = wax
            ? D2D1::ColorF(0xA8251F, opacity)
            : (hovered && !disabled ? D2D1::ColorF(0x4A3824, 0.86f * opacity)
                                    : D2D1::ColorF(0x302416, 0.72f * opacity));
        const auto disc = D2D1::Ellipse(D2D1::Point2F(cx, cy), r - 1.0f, r - 1.0f);
        if (wax && seal) {
            target->DrawBitmap(seal, rct);
        } else {
            auto* bg = SolidBrush(target, disc_col);
            if (bg) target->FillEllipse(disc, bg);
            if (!wax && bmp_brass_ring) {
                target->DrawBitmap(bmp_brass_ring.Get(), rct, opacity);
            } else if (!wax && bg) {
                bg->SetColor(D2D1::ColorF(0xA78150, opacity));
                target->DrawEllipse(disc, bg, 1.5f);
            }
        }
        if (auto* fg = SolidBrush(target, D2D1::ColorF(0xFAF3E2, opacity))) {
            if (is_close) {
                target->DrawLine(D2D1::Point2F(cx - 5.5f, cy - 5.5f), D2D1::Point2F(cx + 5.5f, cy + 5.5f), fg, 2.2f);
                target->DrawLine(D2D1::Point2F(cx + 5.5f, cy - 5.5f), D2D1::Point2F(cx - 5.5f, cy + 5.5f), fg, 2.2f);
            } else {
                target->DrawLine(D2D1::Point2F(cx - 6.0f, cy), D2D1::Point2F(cx + 6.0f, cy), fg, 2.2f);
            }
        }
    };
    draw_win_btn(ui_layout::kWindowMinCenter, false, hover_hit == HitId::win_min, false);
    draw_win_btn(ui_layout::kWindowCloseCenter, true, hover_hit == HitId::win_close, !CanClose());

    // 6. Torn-Linen Floating Toast
    const std::uint64_t now = GetTickCount64();
    if (!toast_text.empty() && now < toast_until_ms) {
        constexpr float layout_width = kBookW - 200.0f;
        constexpr float bottom_margin = kBookH * 0.055f;
        constexpr float max_height = kBookH - bottom_margin - 90.0f;
        if (!toast_format) {
            toast_layout.Reset();
            for (float size = 21.0f; size >= 1.0f; size *= 0.8f) {
                auto format = MakeFormat(false, size, true, false, DWRITE_TEXT_ALIGNMENT_CENTER,
                                         DWRITE_PARAGRAPH_ALIGNMENT_NEAR, DWRITE_WORD_WRAPPING_CHARACTER);
                ComPtr<IDWriteTextLayout> layout;
                if (!format || FAILED(dw_factory->CreateTextLayout(toast_text.data(),
                        static_cast<UINT32>(toast_text.size()), format.Get(), layout_width, max_height, &layout))) break;
                DWRITE_TEXT_METRICS metrics{};
                if (FAILED(layout->GetMetrics(&metrics))) break;
                if (metrics.height > max_height) continue;
                toast_layout_width = metrics.widthIncludingTrailingWhitespace;
                toast_layout_height = metrics.height;
                toast_layout = std::move(layout);
                toast_format = std::move(format);
                break;
            }
        }
        if (toast_layout) {
            const float width = std::max(220.0f, toast_layout_width + 86.0f);
            const float height = std::max(56.0f, toast_layout_height + 24.0f);
            const float bottom = kBookH - bottom_margin;
            DrawTornPaperScrap(target, D2D1::RectF((kBookW - width) * 0.5f, bottom - height,
                                                   (kBookW + width) * 0.5f, bottom));
            if (auto* ink = SolidBrush(target, kColInk)) {
                target->DrawTextLayout(D2D1::Point2F((kBookW - layout_width) * 0.5f,
                    bottom - (height + toast_layout_height) * 0.5f), toast_layout.Get(), ink);
            }
        }
    }

    // 7. Drag-and-Drop Torn-Linen Overlay
    if (drop_hover) {
        ComPtr<ID2D1SolidColorBrush> scrim;
        target->CreateSolidColorBrush(D2D1::ColorF(0x18120C, 0.38f), &scrim);
        if (scrim) target->FillRectangle(D2D1::RectF(0, 0, kBookW, kBookH), scrim.Get());
        const auto card = D2D1::RectF(kBookW * 0.5f - 230.0f, kBookH * 0.5f - 68.0f,
                                      kBookW * 0.5f + 230.0f, kBookH * 0.5f + 68.0f);
        DrawTornPaperScrap(target, card);
        auto fmt_d = MakeFormat(false, 31.0f, true, false, DWRITE_TEXT_ALIGNMENT_CENTER);
        DrawTextLine(target, L"松开导入汉化包", fmt_d.Get(), card, kColCrimson);
    }

    hr = target->EndDraw();
    if (FAILED(hr)) {
        if (hr == D2DERR_RECREATE_TARGET) ReleaseDeviceResources();
        else ReleaseFrameTargets();
        return;
    }

    if (copy_to_dc) {
        ComPtr<ID2D1GdiInteropRenderTarget> gdi;
        if (FAILED(frame_rt.As(&gdi))) return;
        target->BeginDraw();
        target->SetTransform(identity);
        HDC source = nullptr;
        if (SUCCEEDED(gdi->GetDC(D2D1_DC_INITIALIZE_MODE_COPY, &source))) {
            BitBlt(copy_to_dc, raster.origin.x, raster.origin.y, static_cast<int>(raster.pixels.width),
                   static_cast<int>(raster.pixels.height), source, 0, 0, SRCCOPY);
            const RECT unchanged{};
            gdi->ReleaseDC(&unchanged);
        }
        hr = target->EndDraw();
        if (hr == D2DERR_RECREATE_TARGET) ReleaseDeviceResources();
        else if (FAILED(hr)) ReleaseFrameTargets();
        if (FAILED(hr)) RequestRepaint();
        return;
    }

    ComPtr<ID2D1Bitmap> completed_frame;
    hr = frame_rt->GetBitmap(&completed_frame);
    if (SUCCEEDED(hr)) {
        const float x = static_cast<float>(raster.origin.x);
        const float y = static_cast<float>(raster.origin.y);
        const auto bounds = D2D1::RectF(x, y, x + raster.pixels.width, y + raster.pixels.height);
        rt->BeginDraw();
        rt->SetTransform(identity);
        rt->Clear(D2D1::ColorF(0x18130E));
        rt->DrawBitmap(completed_frame.Get(), bounds, 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_NEAREST_NEIGHBOR);
        hr = rt->EndDraw();
    }
    if (FAILED(hr)) {
        if (hr == D2DERR_RECREATE_TARGET) ReleaseDeviceResources();
        else ReleaseFrameTargets();
        return;
    }
    paint_retry = false;
    if (IsWindowVisible(hwnd)) QueuePageAssets();
}

float HomeRowY(int row) noexcept {
    return kHomeTop + kHomeHeight * (0.342f + 0.095f * row);
}

RectF HomeRow(int row, int part) noexcept {
    const float y = HomeRowY(row);
    return {part == 2 ? kHomeCenter + 10.0f : kHomeLeft + 30.0f, y - 26.0f,
            part == 1 ? kHomeCenter - 10.0f : kHomeRight - 30.0f, y + 26.0f};
}

RectF MapFlagBounds(bool left, const DecodedImage& image) noexcept {
    const float w = kPageW * (left ? 0.305f : 0.355f);
    const float ratio = image.display_width && image.display_height
        ? static_cast<float>(image.display_height) / image.display_width
        : (left ? 276.0f / 399.0f : 274.0f / 468.0f);
    const float h = w * ratio;
    const float x = left ? kPageW * 0.187f : kPageW * 0.742f - w;
    const float y = left ? kPageH * 0.445f : kPageH * 0.658f - h;
    return {x, y, x + w, y + h};
}

D2D1::Matrix3x2F RightFlagRotation(RectF r) noexcept {
    return D2D1::Matrix3x2F::Rotation(-5.5f, D2D1::Point2F(
        r.l + (r.r - r.l) * 0.372f, r.t + (r.b - r.t) * 0.86f));
}

RectF FontRowBounds(size_t slot) noexcept {
    const float y = kFontRowY[slot];
    return {kFontLeft, y, kFontRight, y + kFontRowHeight};
}

double MonotonicNowMs() noexcept {
    static const double ms_per_count = [] {
        LARGE_INTEGER frequency{};
        QueryPerformanceFrequency(&frequency);
        return 1000.0 / static_cast<double>(frequency.QuadPart);
    }();
    LARGE_INTEGER count{};
    QueryPerformanceCounter(&count);
    return static_cast<double>(count.QuadPart) * ms_per_count;
}

}  // namespace sfh::launcher

#include "manager_ui_layout.h"
#include "ui_layout_rects.h"

#include <algorithm>
#include <cmath>
#include <format>

namespace sfh::launcher {

using namespace ui_layout;

void SpellbookApp::DrawPage0RightContent(ID2D1RenderTarget* t) {
    D2D1_MATRIX_3X2_F base_xf{};
    t->GetTransform(&base_xf);
    const float W = kPageW;
    const float H = kPageH;

    const bool uninstalled = mode == AppMode::uninstalled || (IsBusy() && pre_busy_mode == AppMode::uninstalled);
    if (uninstalled && bmp_mon_uninst) {
        t->DrawBitmap(bmp_mon_uninst.Get(), D2D1::RectF(0, 0, W, H));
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
    DrawBodySample(t, kHomeBodyPreview.d2d(), (zh ? 18.6f : 21.8f) * b_vis, zh);
    {
        const auto zh_alert = draft.punctuation_cleanup.value_or(true) ? L"左右拖动角色，即可调节攻击力度。"
                                                                      : L"左右拖动角色 , 即可调节攻击力度 .";
        const std::wstring_view alert_txt = zh ? zh_alert : L"Drag left or right to set strike power.";
        DrawBookPreviewLine(*this, t, alert_txt, D2D1::RectF(146.0f, H * 0.305f, 496.0f, H * 0.353f),
                            18.6f * b_vis, kBattleHintPreviewSlot, kColAlert, true);
    }
    if (uninstalled) {
        auto link = MakeFormat(false, 22.0f, true, false, DWRITE_TEXT_ALIGNMENT_CENTER);
        DrawTextLine(t, L"游戏图片", link.Get(), kHomeMonsterLink.d2d(),
                     hover_hit == HitId::p0_monster ? kColMenuBlueHi : kColMenuBlue, true);
        return;
    }

    {
        static constexpr const wchar_t* kChoicesZh[3] = {L"拔剑出鞘", L"试着施放一道法术", L"悄悄绕开巡逻队"};
        static constexpr const wchar_t* kChoicesEn[3] = {L"Draw your sword", L"Cast a protective spell", L"Slip past the patrol"};
        const std::wstring ch = zh ? kChoicesZh[choice_idx % 3] : kChoicesEn[choice_idx % 3];
        const D2D1_COLOR_F col = (hover_hit == HitId::p0_choice) ? kColMenuBlueHi : kColChoice;
        DrawBookPreviewLine(*this, t, ch, kHomeChoice.d2d(), 19.2f * b_vis,
                            vector_font_profile_index("Baskerville-Italic"), col);
    }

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
            const auto rotation = D2D1::Matrix3x2F::Rotation(left ? -6.0f : 10.0f,
                D2D1::Point2F((box.left + box.right) * 0.5f, (box.top + box.bottom) * 0.5f));
            t->SetTransform(rotation * D2D1::Matrix3x2F::Translation(0.0f, 1.0f) * flag_rot * base_xf);
            DrawBookPreviewLine(*this, t, text, box, px, kMapFlagPreviewSlot, kColFlagShadow, true);
            t->SetTransform(rotation * flag_rot * base_xf);
            const auto hit = left ? HitId::p0_flag_short : HitId::p0_flag_long;
            DrawBookPreviewLine(*this, t, text, box, px, kMapFlagPreviewSlot,
                                hover_hit == hit ? kColParchHighlight : kColFlagText, true);
            t->SetTransform(base_xf);
        };
        draw_flag(true, bmp_flag_left.Get(), obb.flag_left, (zh ? kShortZh : kShortEn)[short_flag_idx % 4]);
        draw_flag(false, bmp_flag_right.Get(), obb.flag_right, (zh ? kLongZh : kLongEn)[long_flag_idx % 4]);
    }

    // 5. Crisp Sliders (正文字号 & 地图旗帜)
    auto draw_slider = [&](const Slider& slider, const wchar_t* label, float val) {
        const float x = slider.track.l;
        const float sw = slider.track.r - x;
        const float y = slider.track.t - 32.0f;
        auto fmt_l = MakeFormat(false, 20.5f, true, false, DWRITE_TEXT_ALIGNMENT_LEADING);
        auto fmt_r = MakeFormat(false, 20.5f, true, false, DWRITE_TEXT_ALIGNMENT_TRAILING);
        DrawTextLine(t, label, fmt_l.Get(), D2D1::RectF(x, y - 16.0f, x + sw, y + 16.0f), kColInk);
        DrawTextLine(t, std::format(L"{:.2f}×", val), fmt_r.Get(),
                     D2D1::RectF(x, y - 16.0f, x + sw, y + 16.0f), kColMenuBlue);

        const float ty = slider.track.t;
        const float ratio = std::clamp((val - slider.min) / (slider.max - slider.min), 0.0f, 1.0f);
        DrawSeparator(t, x, ty, sw, slider.track.b - ty);
        const float kx = x + sw * ratio;
        const float ky = ty + 2.0f;
        if (kx > x + 1.0f) {
            ComPtr<ID2D1SolidColorBrush> fill_ink;
            if (SUCCEEDED(t->CreateSolidColorBrush(kColMenuBlue, &fill_ink))) {
                t->FillRectangle(D2D1::RectF(x, ty + 0.75f, kx, ty + 3.25f), fill_ink.Get());
            }
        }
        const float dx = x + sw * ((slider.initial - slider.min) / (slider.max - slider.min));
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
    draw_slider(kBodySlider, L"正文字号", draft.font_scale);
    draw_slider(kMapSlider, L"地图旗帜", draft.map_label_scale);

    // 6. Conditional Dirty Revert / Save (aligned cleanly with Page 2!)
    if (HasUnsavedSettings()) {
        auto fmt_act = MakeFormat(false, 19.5f, true, false, DWRITE_TEXT_ALIGNMENT_LEADING);
        DrawTextLine(t, L"撤销", fmt_act.Get(),
                     kHomeRevert.d2d(),
                     hover_hit == HitId::p0_revert ? kColInk2Hi : kColInk2);
        DrawTextLine(t, L"保存", fmt_act.Get(),
                     kHomeSave.d2d(),
                     hover_hit == HitId::p0_save ? kColCrimsonHi : kColCrimson);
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
        const auto& install = kUninstalledMenu[0].bounds;
        const auto& import = kUninstalledMenu[1].bounds;
        D2D1_COLOR_F c1 = (hover_hit == HitId::uninst_install && !IsBusy()) ? kColCrimsonHi : kColCrimson;
        c1.a *= disabled_a;
        D2D1_COLOR_F c2 = (hover_hit == HitId::uninst_import && !IsBusy()) ? kColMenuBlueHi : kColMenuBlue;
        c2.a *= disabled_a;
        DrawTextLine(t, L"安装汉化", fmt_menu.Get(), install.d2d(), c1, true);
        DrawSeparator(t, cx - iw * 0.30f, (install.b + import.t) * 0.5f, iw * 0.60f, 3.0f);
        DrawTextLine(t, L"导入汉化包", fmt_menu.Get(), import.d2d(), c2, true);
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
    const auto notice_rect = kHomeNotice.d2d();
    if (mode == AppMode::busy) {
        DrawTornPaperScrap(t, notice_rect);
        auto fmt_st = MakeFormat(false, 19.0f, true, false, DWRITE_TEXT_ALIGNMENT_LEADING);
        auto fmt_pct = MakeFormat(false, 18.0f, true, false, DWRITE_TEXT_ALIGNMENT_TRAILING);
        const bool can_cancel = CanCancelLocaleDownload();
        DrawTextLine(t, busy_stage_text.empty() ? L"正在处理…" : busy_stage_text, fmt_st.Get(),
                     D2D1::RectF(notice_rect.left + 20.0f, notice_rect.top + 14.0f,
                                 can_cancel ? kDownloadCancel.l - 5.0f : notice_rect.right - 74.0f,
                                 notice_rect.top + 48.0f), kColInk);
        if (can_cancel) {
            auto fmt_cancel = MakeFormat(false, 19.0f, true, false, DWRITE_TEXT_ALIGNMENT_CENTER);
            DrawSegment(t, kDownloadCancel, L"取消", fmt_cancel.Get(), false, hover_hit == HitId::inst_update_cancel);
        }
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
                                 error_detail.empty() ? kErrorCopy.l : kErrorDetails.l,
                                 notice_rect.bottom - 12.0f), kColCrimson);
        if (!error_detail.empty()) {
            DrawTextLine(t, L"详细信息", fmt_eb.Get(), kErrorDetails.d2d(),
                         hover_hit == HitId::error_details ? kColMenuBlueHi : kColMenuBlue);
        }
        DrawTextLine(t, L"复制诊断", fmt_eb.Get(), kErrorCopy.d2d(),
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

}  // namespace sfh::launcher

#include "manager_ui_layout.h"
#include "ui_layout_rects.h"
#include "sfh/locale.h"

#include <set>

namespace sfh::launcher {

using namespace ui_layout;

namespace {

constexpr RectF Page1LinkBounds(float y, bool right) noexcept {
    return {kPageW * (right ? 0.535f : 0.20f), y - 22.0f,
            kPageW * (right ? 0.85f : 0.515f), y + 22.0f};
}

}  // namespace

const Page1Link kPage1Links[] = {
    {L"自定义字体", Page1LinkBounds(kPage1FirstLinkY, false), HitId::p1_font_builder},
    {L"打开日志", Page1LinkBounds(kPage1FirstLinkY, true), HitId::p1_open_log},
    {L"打开目录", Page1LinkBounds(kPage1FirstLinkY + kPage1LinkStep, false), HitId::p1_open_dir},
    {L"复制诊断", Page1LinkBounds(kPage1FirstLinkY + kPage1LinkStep, true), HitId::p1_copy_diag},
};

RectF Page1SettingRow::SegmentBounds(std::size_t index) const noexcept {
    float x = kPageW * 0.852f;
    for (std::size_t i = index; i < segments.size(); ++i) x -= segments[i].width;
    return {x, y - 18.0f, x + segments[index].width, y + 18.0f};
}

std::optional<std::size_t> ui_layout::MirrorPresetIndex(std::wstring_view url) noexcept {
    if (url.empty()) return std::nullopt;
    while (url.ends_with(L'/')) url.remove_suffix(1);
    for (std::size_t i = 0; i < std::size(kMirrorPresets); ++i) {
        std::wstring_view preset = kMirrorPresets[i].url;
        while (preset.ends_with(L'/')) preset.remove_suffix(1);
        if (url == preset) return i;
    }
    return std::nullopt;
}

std::wstring ui_layout::MirrorSegmentLabel(std::wstring_view url) {
    if (url.empty()) return kMirrorPresets[0].label;
    if (const auto index = MirrorPresetIndex(url)) return kMirrorPresets[*index].label;
    return L"自定义";
}

std::wstring ui_layout::ToggleKeySegmentLabel(std::string_view key, bool capturing) {
    if (capturing) return L"请按键…";
    const auto vk = parse_toggle_key(key);
    if (!vk) return L"Q";
    if (vk >= 'A' && vk <= 'Z') return std::wstring(1, static_cast<wchar_t>(vk));
    if (vk >= '0' && vk <= '9') return std::wstring(1, static_cast<wchar_t>(vk));
    if (vk >= VK_F1 && vk <= VK_F24) return L"F" + std::to_wstring(vk - VK_F1 + 1);
    switch (vk) {
    case VK_TAB: return L"Tab";
    case VK_SPACE: return L"Space";
    case VK_OEM_3: return L"~";
    case VK_PAUSE: return L"Pause";
    case VK_INSERT: return L"Ins";
    case VK_DELETE: return L"Del";
    case VK_HOME: return L"Home";
    case VK_END: return L"End";
    case VK_PRIOR: return L"PgUp";
    case VK_NEXT: return L"PgDn";
    default: break;
    }
    const UINT scan = MapVirtualKeyW(vk, MAPVK_VK_TO_VSC);
    if (scan) {
        wchar_t name[32]{};
        if (GetKeyNameTextW(static_cast<LONG>(scan << 16), name, static_cast<int>(std::size(name))) > 0) {
            return name;
        }
    }
    return L"#" + std::to_wstring(vk);
}

std::string ui_layout::FormatToggleKeyIniValue(unsigned vk) {
    if (vk == 0 || vk > 254) return {};
    if ((vk >= VK_LBUTTON && vk <= VK_XBUTTON2) ||
        vk == VK_ESCAPE || vk == VK_RETURN ||
        vk == VK_SHIFT || vk == VK_CONTROL || vk == VK_MENU ||
        (vk >= VK_LSHIFT && vk <= VK_RMENU) ||
        vk == VK_LWIN || vk == VK_RWIN || vk == VK_APPS ||
        vk == VK_PACKET || vk == VK_PROCESSKEY) {
        return {};
    }
    if (vk >= 'A' && vk <= 'Z') return std::string(1, static_cast<char>(vk));
    if (vk >= VK_F1 && vk <= VK_F24) return "F" + std::to_string(vk - VK_F1 + 1);
    return std::to_string(vk);
}

bool Page1SettingRow::IsSelected(const ManagerSettings& draft, const Page1Segment& segment) const noexcept {
    if (segment.id == HitId::p1_toggle_off) return !draft.toggle_enabled;
    if (segment.id == HitId::p1_toggle_key) return draft.toggle_enabled;
    if (segment.id == HitId::p1_mirror_official) return draft.update_mirror_url.empty();
    if (segment.id == HitId::p1_mirror_preset) return !draft.update_mirror_url.empty();
    return draft.*value == segment.value;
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
            std::wstring dynamic_label;
            const wchar_t* text = segment.text;
            if (segment.id == HitId::p1_toggle_key) {
                dynamic_label = ToggleKeySegmentLabel(draft.toggle_key, capturing_toggle_key);
                text = dynamic_label.c_str();
            } else if (segment.id == HitId::p1_mirror_preset) {
                dynamic_label = MirrorSegmentLabel(draft.update_mirror_url);
                text = dynamic_label.c_str();
            }
            const bool selected = (segment.id == HitId::p1_toggle_key && capturing_toggle_key) ||
                                  row.IsSelected(draft, segment);
            DrawSegment(t, row.SegmentBounds(i), text, fmt_opt.Get(), selected, hover_hit == segment.id);
        }
    }
    DrawSectionDivider(t, W * 0.20f, kPage1Divider2Y, W * 0.65f);

    for (const auto& control : kSettingsSwitches) {
        const bool on = (draft.*control.value).value_or(control.initial);
        const bool hovered = hover_hit == control.id;
        const auto track = control.track.d2d();
        const float y = (track.top + track.bottom) * 0.5f;
        const float r = (track.bottom - track.top) * 0.5f;
        DrawTextLine(t, control.label, fmt_lbl.Get(),
                     D2D1::RectF(control.row.l, control.row.t, track.left - 12.0f, control.row.b),
                     hovered ? kColMenuBlueHi : kColInk);
        const float track_opacity = hovered ? 1.0f : on ? 0.80f : 0.50f;
        ComPtr<ID2D1SolidColorBrush> brass;
        t->CreateSolidColorBrush(D2D1::ColorF(0x8F663F), &brass);
        if (bmp_toggle_track) {
            t->DrawBitmap(bmp_toggle_track.Get(), track, track_opacity);
        } else if (brass) {
            brass->SetOpacity(track_opacity);
            t->FillRoundedRectangle(D2D1::RoundedRect(track, 5.0f, 5.0f), brass.Get());
            brass->SetOpacity(1.0f);
        }
        const float kx = on ? track.right - r : track.left + r;
        auto* gem = on ? bmp_gem_blue.Get() : bmp_gem_off.Get();
        if (gem) {
            t->DrawBitmap(gem, D2D1::RectF(kx - 11.0f, y - 11.0f, kx + 11.0f, y + 11.0f));
        } else if (brass) {
            if (auto diamond = BuildPolyGeometry({{kx, y - 9.0f}, {kx + 9.0f, y}, {kx, y + 9.0f}, {kx - 9.0f, y}})) {
                if (!on) brass->SetOpacity(0.62f);
                t->FillGeometry(diamond.Get(), brass.Get());
            }
        }
    }
    DrawSectionDivider(t, W * 0.20f, kPage1Divider3Y, W * 0.65f);

    auto fmt_link = MakeFormat(false, 24.5f, true, false, DWRITE_TEXT_ALIGNMENT_CENTER);
    for (const auto& link : kPage1Links) {
        DrawTextLine(t, link.text, fmt_link.Get(), link.bounds.d2d(),
                     hover_hit == link.id ? kColMenuBlueHi : kColMenuBlue, true);
    }

    if (HasUnsavedSettings()) {
        auto fmt_act = MakeFormat(false, 19.5f, true, false, DWRITE_TEXT_ALIGNMENT_TRAILING);
        DrawTextLine(t, L"撤销", fmt_act.Get(),
                     kSettingsRevert.d2d(),
                     hover_hit == HitId::p1_revert ? kColInk2Hi : kColInk2);
        DrawTextLine(t, L"保存", fmt_act.Get(),
                     kSettingsSave.d2d(),
                     hover_hit == HitId::p1_save ? kColCrimsonHi : kColCrimson);
    }
}

void SpellbookApp::DrawPage1RightContent(ID2D1RenderTarget* t, UINT spine) {
    if (bmp_leaf_right) t->DrawBitmap(bmp_leaf_right.Get(), D2D1::RectF(0, 0, kPageW, kPageH));

    auto fmt_sec = MakeFormat(false, 23.5f, true, false, DWRITE_TEXT_ALIGNMENT_LEADING);
    auto fmt_rbtn = MakeFormat(false, 19.5f, true, false, DWRITE_TEXT_ALIGNMENT_TRAILING);

    DrawTextLine(t, L"正文强调预览", fmt_sec.Get(), D2D1::RectF(kToolsX, 118.0f, kToolsRight, 158.0f), kColCrimson);
    DrawBookFrame(t, kEmphasisBox, hover_hit == HitId::p1_emphasis_preview);
    const bool zh = draft.language != L"original";
    DrawBodySample(t, kEmphasisSample.d2d(), (zh ? 18.6f : 21.8f) * draft.font_scale, zh);
    DrawSectionDivider(t, kToolsX, 262.0f, kToolsW);

    DrawTextLine(t, L"缺字检测", fmt_sec.Get(), kGlyphTitle.d2d(), kColCrimson);
    DrawTextLine(t, L"扫描汉化包", fmt_rbtn.Get(), kGlyphScan.d2d(),
                 hover_hit == HitId::p1_glyph_scan ? kColMenuBlueHi : kColMenuBlue);
    DrawIdleEditor(t, glyph_surface, kGlyphBox, spine);
    auto fmt_sum = MakeFormat(false, 19.5f, true, false, DWRITE_TEXT_ALIGNMENT_LEADING);
    DrawTextLine(t, glyph_summary, fmt_sum.Get(), kGlyphSummary.d2d(),
                 hover_hit == HitId::p1_glyph_summary ? kColMenuBlueHi : kColInk);
    DrawSectionDivider(t, kToolsX, 490.0f, kToolsW);

    DrawTextLine(t, L"配置编辑", fmt_sec.Get(), kIniTitle.d2d(), kColCrimson);
    DrawTextLine(t, L"恢复默认", fmt_rbtn.Get(), kIniReset.d2d(),
                 hover_hit == HitId::p1_ini_reset ? kColInk2Hi : kColInk2);
    DrawIdleEditor(t, ini_surface, kIniBox, spine);
    DrawSectionDivider(t, kToolsX, 816.0f, kToolsW);

    if (HasUnsavedSettings()) {
        auto fmt_act = MakeFormat(false, 19.5f, true, false, DWRITE_TEXT_ALIGNMENT_LEADING);
        DrawTextLine(t, L"撤销", fmt_act.Get(),
                     kToolsRevert.d2d(),
                     hover_hit == HitId::p1_r_revert ? kColInk2Hi : kColInk2);
        DrawTextLine(t, L"保存", fmt_act.Get(),
                     kToolsSave.d2d(),
                     hover_hit == HitId::p1_r_save ? kColCrimsonHi : kColCrimson);
    }
}

std::wstring FormatConciseGlyphSummary(const std::wstring& full_report) {
    if (full_report.empty()) return L"等待检测";
    if (full_report.starts_with(L"字体覆盖未知")) return L"字体资源未就绪 · 详细信息";
    if (full_report.starts_with(L"没有找到") || full_report.starts_with(L"检查未完成"))
        return L"检查未完成 · 详细信息";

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
        if (marker != std::wstring_view::npos && marker > 0 && marker <= 4 &&
            line.find(L"　待确认　", marker) == std::wstring_view::npos) {
            std::wstring ch(line.substr(0, marker));
            if (seen.insert(ch).second) unique_chars.push_back(std::move(ch));
        }
    }

    if (unique_chars.empty()) {
        if (full_report.find(L"部分字体资源缺失") != full_report.npos) return L"字体资源未就绪 · 详细信息";
        return L"无缺字";
    }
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

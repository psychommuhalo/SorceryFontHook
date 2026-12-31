#pragma once

#include "manager_page_curl.h"
#include "sfh/manager_settings.h"

#include <d2d1.h>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

namespace sfh::launcher {

struct DecodedImage;
struct BookRaster;

enum class HitId {
    none,
    win_min,
    win_close,
    // Page 0 Left
    uninst_install,
    uninst_import,
    inst_primary,
    inst_repair,
    inst_import,
    inst_update,
    inst_update_cancel,
    inst_uninstall,
    inst_confirm_yes,
    inst_confirm_no,
    error_details,
    error_copy,
    // Page 0 Right
    p0_monster,
    p0_choice,
    p0_flag_short,
    p0_flag_long,
    p0_slider_body,
    p0_slider_map,
    p0_revert,
    p0_save,
    // Page 1 Left
    p1_body_bold,
    p1_body_bold_italic,
    p1_body_italic,
    p1_subpixel_off,
    p1_subpixel_rgb,
    p1_subpixel_bgr,
    p1_kinsoku_loose,
    p1_kinsoku_strict,
    p1_typography_off,
    p1_typography_standard,
    p1_typography_strict,
    p1_lang_zh,
    p1_lang_en,
    p1_toggle_off,
    p1_toggle_key,
    p1_mirror_official,
    p1_mirror_preset,
    p1_sw_high_dpi,
    p1_sw_reviewed,
    p1_font_builder,
    p1_open_log,
    p1_open_dir,
    p1_copy_diag,
    p1_revert,
    p1_save,
    // Page 1 Right
    p1_emphasis_preview,
    p1_glyph_scan,
    p1_glyph_box,
    p1_glyph_summary,
    p1_ini_reset,
    p1_ini_box,
    p1_r_revert,
    p1_r_save,
    // Page 2 Left & Right
    p2_monster_left,
    p2_monster_right,
    // Spread 3
    font_back,
    font_preset_body,
    font_preset_ui,
    font_preset_choices,
    font_preset_all,
    font_clear_all,
    font_row,
    font_pick,
    font_clear,
    font_apply,
    font_search,
    font_filter,
    font_candidate,
    font_scroll,
    font_faces,
    font_browse,
    font_confirm,
    font_cancel,
    // Edge curl zones
    edge_right,
    edge_left,
};

struct RectF {
    float l{}, t{}, r{}, b{};
    [[nodiscard]] bool contains(float x, float y) const noexcept;
    [[nodiscard]] D2D1_RECT_F d2d() const noexcept;
};

inline constexpr float kPage1RowStep = 55.0f;
inline constexpr float kPage1FirstRowY = 208.0f;
inline constexpr float kPage1Divider2Y = 580.0f;
inline constexpr float kPage1SwitchStep = 56.0f;
inline constexpr float kPage1SelectorY = 614.0f;
inline constexpr float kPage1Divider3Y = 720.0f;
inline constexpr float kPage1LinkStep = 54.0f;
inline constexpr float kPage1FirstLinkY = 758.0f;

struct Page1Segment {
    const wchar_t* text;
    const wchar_t* value;
    float width;
    HitId id;
    const char* toggle_key = nullptr;
};

struct MirrorPreset {
    const wchar_t* label;
    const wchar_t* url;
};

inline constexpr MirrorPreset kMirrorPresets[] = {
    {L"镜像1", L"https://ghfast.top/"},
    {L"镜像2", L"https://gh-proxy.com/"},
    {L"镜像3", L"https://ghproxy.net/"},
};

inline constexpr Page1Segment kBodyStyleSegments[] = {
    {L"粗体", L"bold", 66.0f, HitId::p1_body_bold},
    {L"粗斜", L"bold_italic", 66.0f, HitId::p1_body_bold_italic},
    {L"斜体", L"italic", 66.0f, HitId::p1_body_italic},
};
inline constexpr Page1Segment kSubpixelSegments[] = {
    {L"灰度", L"off", 66.0f, HitId::p1_subpixel_off},
    {L"RGB", L"rgb", 66.0f, HitId::p1_subpixel_rgb},
    {L"BGR", L"bgr", 66.0f, HitId::p1_subpixel_bgr},
};
inline constexpr Page1Segment kKinsokuSegments[] = {
    {L"宽松", L"loose", 86.0f, HitId::p1_kinsoku_loose},
    {L"严格", L"strict", 86.0f, HitId::p1_kinsoku_strict},
};
inline constexpr Page1Segment kTypographySegments[] = {
    {L"关闭", L"off", 66.0f, HitId::p1_typography_off},
    {L"标准", L"standard", 66.0f, HitId::p1_typography_standard},
    {L"严格", L"strict", 66.0f, HitId::p1_typography_strict},
};
inline constexpr Page1Segment kLanguageSegments[] = {
    {L"中文", L"zh-CN", 86.0f, HitId::p1_lang_zh},
    {L"English", L"original", 86.0f, HitId::p1_lang_en},
};
inline constexpr Page1Segment kToggleSegments[] = {
    {L"关闭", nullptr, 86.0f, HitId::p1_toggle_off, ""},
    {L"Q", nullptr, 86.0f, HitId::p1_toggle_key, "Q"},
};
inline constexpr Page1Segment kMirrorSegments[] = {
    {L"官方", L"", 86.0f, HitId::p1_mirror_official},
    {L"镜像1", L"https://ghfast.top/", 86.0f, HitId::p1_mirror_preset},
};

struct Page1SettingRow {
    const wchar_t* label;
    float y;
    std::wstring ManagerSettings::*value;
    std::span<const Page1Segment> segments;

    [[nodiscard]] RectF SegmentBounds(std::size_t index) const noexcept;
    [[nodiscard]] bool IsSelected(const ManagerSettings& draft, const Page1Segment& segment) const noexcept;
};

inline constexpr Page1SettingRow kPage1SettingRows[] = {
    {L"正文强调", kPage1FirstRowY, &ManagerSettings::body_italic_style, kBodyStyleSegments},
    {L"字体抗锯齿", kPage1FirstRowY + kPage1RowStep, &ManagerSettings::font_subpixel, kSubpixelSegments},
    {L"避头尾", kPage1FirstRowY + 2 * kPage1RowStep, &ManagerSettings::kinsoku_mode, kKinsokuSegments},
    {L"行排版与挤压", kPage1FirstRowY + 3 * kPage1RowStep, &ManagerSettings::typography_mode, kTypographySegments},
    {L"游戏语言", kPage1FirstRowY + 4 * kPage1RowStep, &ManagerSettings::language, kLanguageSegments},
    {L"切换语言", kPage1FirstRowY + 5 * kPage1RowStep, nullptr, kToggleSegments},
    {L"更新镜像", kPage1FirstRowY + 6 * kPage1RowStep, &ManagerSettings::update_mirror_url, kMirrorSegments},
};

struct Page1Link {
    const wchar_t* text;
    RectF bounds;
    HitId id;
};

extern const Page1Link kPage1Links[4];

inline constexpr float kHomeLeft = kPageW * 0.164f;
inline constexpr float kHomeRight = kPageW * 0.888f;
inline constexpr float kHomeTop = kPageH * 0.094f;
inline constexpr float kHomeHeight = kPageH * 0.814f;
inline constexpr float kHomeCenter = (kHomeLeft + kHomeRight) * 0.5f;
inline constexpr float kHomeWidth = kHomeRight - kHomeLeft;
inline constexpr RectF kHomeNotice{kHomeLeft + kHomeWidth * 0.03f, kHomeTop + kHomeHeight * 0.805f,
                                   kHomeRight - kHomeWidth * 0.03f, kHomeTop + kHomeHeight * 0.915f};
inline constexpr RectF kDownloadCancel{kHomeNotice.r - 143.0f, kHomeNotice.t + 14.0f,
                                       kHomeNotice.r - 82.0f, kHomeNotice.t + 48.0f};
inline constexpr RectF kErrorDetails{kHomeNotice.r - 215.0f, kHomeNotice.t + 12.0f,
                                     kHomeNotice.r - 118.0f, kHomeNotice.b - 12.0f};
inline constexpr RectF kErrorCopy{kHomeNotice.r - 117.0f, kHomeNotice.t + 12.0f,
                                  kHomeNotice.r - 20.0f, kHomeNotice.b - 12.0f};

float HomeRowY(int row) noexcept;

RectF HomeRow(int row, int part = 0) noexcept;

RectF MapFlagBounds(bool left, const DecodedImage& image) noexcept;

D2D1::Matrix3x2F RightFlagRotation(RectF r) noexcept;

inline constexpr float kToolsX = kPageW * 0.143f;
inline constexpr float kToolsW = kPageW * 0.654f;
inline constexpr float kToolsRight = kToolsX + kToolsW;
inline constexpr RectF kEmphasisBox{kToolsX, 164.0f, kToolsRight, 246.0f};
inline constexpr RectF kGlyphTitle{kToolsX, 278.0f, kToolsRight, 318.0f};
inline constexpr RectF kGlyphBox{kToolsX, 323.0f, kToolsRight, 425.0f};
inline constexpr RectF kGlyphSummary{kToolsX, 432.0f, kToolsRight, 474.0f};
inline constexpr RectF kIniTitle{kToolsX, 512.0f, kToolsRight, 552.0f};
inline constexpr RectF kIniBox{kToolsX, 557.0f, kToolsRight, 773.0f};
inline constexpr RectF kToolsRevert{kToolsX, kPageH * 0.850f, kToolsX + 64.0f, kPageH * 0.892f};
inline constexpr RectF kToolsSave{kToolsX + 69.0f, kPageH * 0.850f, kToolsX + 137.0f, kPageH * 0.892f};

inline constexpr float kFontLeft = kPageW * 0.195f;
inline constexpr float kFontRight = kPageW * 0.852f;
inline constexpr float kFontPresetLeft = (kFontLeft + kFontRight - 320.0f) / 2.0f;
inline constexpr RectF kFontBack{kFontLeft, kPageH * 0.850f, kFontLeft + 113.0f, kPageH * 0.892f};
inline constexpr RectF kFontPresets[]{
    {kFontPresetLeft, 166.0f, kFontPresetLeft + 74.0f, 204.0f},
    {kFontPresetLeft + 82.0f, 166.0f, kFontPresetLeft + 156.0f, 204.0f},
    {kFontPresetLeft + 164.0f, 166.0f, kFontPresetLeft + 238.0f, 204.0f},
    {kFontPresetLeft + 246.0f, 166.0f, kFontPresetLeft + 320.0f, 204.0f},
};
inline constexpr RectF kFontClearAll{kFontRight - 66.0f, kFontBack.t, kFontRight, kFontBack.b};
inline constexpr float kFontRowHeight = 52.0f;
inline constexpr float kFontRowY[9]{
    230.0f, 282.0f, 334.0f,
    406.0f,
    478.0f, 530.0f, 582.0f,
    654.0f,
    726.0f,
};
inline constexpr float kFontGroupDividerY[4]{396.0f, 468.0f, 644.0f, 716.0f};
inline constexpr float kFontGroupRailW = 84.0f;
inline constexpr float kFontRailLineX = kFontLeft + 92.0f;
inline constexpr float kFontRowTrackX = kFontLeft + 100.0f;
inline constexpr float kFontFileX = kFontRowTrackX + 78.0f;
inline constexpr float kFontChooseX = kFontRight - 84.0f;
inline constexpr float kFontClearX = kFontRight - 30.0f;
inline constexpr RectF kFontApply{kToolsX + kToolsW / 2 - 90.0f, 560.0f, kToolsX + kToolsW / 2 + 90.0f, 610.0f};
inline constexpr RectF kFontPickerPreview{kToolsX, 172.0f, kToolsRight, 336.0f};
inline constexpr RectF kFontChinese{kToolsRight - 102.0f, 350.0f, kToolsRight, 400.0f};
inline constexpr RectF kFontSearch{kToolsX, kFontChinese.t, kFontChinese.l - 12.0f, kFontChinese.b};
inline constexpr std::uint64_t kFontPickerTransitionMs = 132;
inline constexpr int kFontVisibleRows = 10;
inline constexpr float kFontCandidateHeight = 36.0f;
inline constexpr RectF kFontList{kToolsX, 412.0f, kToolsRight, 412.0f + kFontVisibleRows * kFontCandidateHeight};
inline constexpr RectF kFontScroll{kToolsRight - 18.0f, kFontList.t + 4.0f, kToolsRight - 4.0f, kFontList.b - 4.0f};
inline constexpr RectF kFontBrowse{kToolsX, 838.0f, kToolsX + 109.0f, 883.0f};
inline constexpr RectF kFontFaces{kFontBrowse.r + 6.0f, kFontBrowse.t, kToolsX + 247.0f, kFontBrowse.b};
inline constexpr RectF kFontCancel{kToolsRight - 153.0f, kFontBrowse.t, kToolsRight - 81.0f, kFontBrowse.b};
inline constexpr RectF kFontConfirm{kToolsRight - 73.0f, kFontBrowse.t, kToolsRight, kFontBrowse.b};

struct FontGroupLayout {
    const wchar_t* title;
    size_t first;
    size_t count;
};

inline constexpr FontGroupLayout kFontGroups[]{
    {L"正文", 0, 3},
    {L"选项", 3, 1},
    {L"界面", 4, 3},
    {L"笔记", 7, 1},
    {L"装饰标题", 8, 1},
};

inline constexpr const wchar_t* kFontVariantLabels[9]{
    L"标准", L"粗体", L"粗斜体",
    L"斜体",
    L"标准", L"粗体", L"斜体",
    L"",
    L"",
};

RectF FontRowBounds(size_t slot) noexcept;

std::optional<size_t> FontRowAt(float y) noexcept;

namespace ui_layout {

inline constexpr auto kMapFlagPreviewSlot = vector_font_profile_index("Baskerville-Bold");
inline constexpr auto kBattleHintPreviewSlot = vector_font_profile_index("Baskerville-BoldItalic");

struct BookPreviewStyle {
    bool bold;
    bool italic;
};

BookPreviewStyle BookPreviewLineStyle(std::size_t slot) noexcept;

struct Control {
    HitId id;
    RectF bounds;
};

inline constexpr Vec2 kWindowCloseCenter{kBookW - 40.0f, 36.0f};
inline constexpr Vec2 kWindowMinCenter{kBookW - 82.0f, 36.0f};
inline constexpr float kWindowButtonRadius = 20.0f;

inline constexpr RectF kBookLeftEdge{0, kBookH * 0.12f, kBookW * 0.09f, kBookH * 0.92f};
inline constexpr RectF kBookRightEdge{kBookW * 0.91f, kBookLeftEdge.t, kBookW, kBookLeftEdge.b};
inline constexpr Control kUninstalledMenu[]{
    {HitId::uninst_install, {kHomeLeft + 30.0f, kHomeTop + kHomeHeight * 0.470f - 28.0f,
                            kHomeRight - 30.0f, kHomeTop + kHomeHeight * 0.470f + 28.0f}},
    {HitId::uninst_import, {kHomeLeft + 30.0f, kHomeTop + kHomeHeight * 0.590f - 28.0f,
                           kHomeRight - 30.0f, kHomeTop + kHomeHeight * 0.590f + 28.0f}},
};
inline constexpr RectF kMonsterRight{kPageW * 0.14f, kPageH * 0.13f, kPageW * 0.80f, kPageH * 0.86f};
inline constexpr RectF kMonsterLeft{kPageW * 0.18f, kMonsterRight.t, kPageW * 0.86f, kMonsterRight.b};
inline constexpr RectF kHomeMonsterLink{kMonsterRight.l, kPageH * 0.54f, kMonsterRight.r, kPageH * 0.60f};
inline constexpr RectF kHomeChoice{kPageW * 0.145f, kPageH * 0.354f, kPageW * 0.800f, kPageH * 0.399f};
inline constexpr RectF kHomeBodyPreview{146.0f, kPageH * 0.178f, 496.0f, kPageH * 0.305f};
inline constexpr RectF kHomeRevert{kPageW * 0.143f, kPageH * 0.850f, kPageW * 0.230f, kPageH * 0.892f};
inline constexpr RectF kHomeSave{kPageW * 0.244f, kHomeRevert.t, kPageW * 0.340f, kHomeRevert.b};

struct Slider {
    RectF track;
    float min;
    float max;
    float initial;

    constexpr RectF HitBounds() const noexcept {
        return {track.l - 12.0f, track.t - 20.0f, track.r + 12.0f, track.b + 20.0f};
    }
};

inline constexpr float kHomeSliderY = kPageH * 0.774f + 32.0f;
inline constexpr Slider kBodySlider{{kPageW * 0.143f, kHomeSliderY, kPageW * 0.143f + 204.0f, kHomeSliderY + 4.0f},
                                    0.50f, 2.00f, 1.15f};
inline constexpr Slider kMapSlider{{kPageW * 0.498f, kHomeSliderY, kPageW * 0.498f + 204.0f, kHomeSliderY + 4.0f},
                                   0.50f, 3.00f, 1.50f};

struct SettingSwitch {
    const wchar_t* label;
    HitId id;
    std::optional<bool> ManagerSettings::*value;
    bool initial;
    RectF row;
    RectF track;
};

constexpr SettingSwitch SwitchRow(const wchar_t* label, HitId id, std::optional<bool> ManagerSettings::*value,
                                  bool initial, float y) noexcept {
    const float right = kPageW * 0.852f;
    return {label, id, value, initial, {kPageW * 0.195f, y - 22.0f, right, y + 22.0f},
            {right - 54.0f, y - 14.0f, right, y + 14.0f}};
}

inline constexpr SettingSwitch kSettingsSwitches[]{
    SwitchRow(L"高 DPI 感知", HitId::p1_sw_high_dpi, &ManagerSettings::high_dpi, true, kPage1SelectorY),
    SwitchRow(L"已审核进度", HitId::p1_sw_reviewed, &ManagerSettings::show_reviewed_progress, false, kPage1SelectorY + kPage1SwitchStep),
};
inline constexpr RectF kSettingsRevert{kPageW * 0.60f, kHomeRevert.t, kPageW * 0.742f, kHomeRevert.b};
inline constexpr RectF kSettingsSave{kPageW * 0.750f, kHomeRevert.t, kPageW * 0.848f, kHomeRevert.b};
inline constexpr RectF kGlyphScan{kToolsRight - 140.0f, kGlyphTitle.t, kToolsRight, kGlyphTitle.b};
inline constexpr RectF kIniReset{kToolsRight - 120.0f, kIniTitle.t, kToolsRight, kIniTitle.b};
inline constexpr RectF kEmphasisSample{kEmphasisBox.l + 12.0f, kEmphasisBox.t + 10.0f,
                                        kEmphasisBox.r - 12.0f, kEmphasisBox.b - 10.0f};

inline constexpr Control kFontPresetControls[]{
    {HitId::font_preset_body, kFontPresets[0]}, {HitId::font_preset_ui, kFontPresets[1]},
    {HitId::font_preset_choices, kFontPresets[2]}, {HitId::font_preset_all, kFontPresets[3]},
};
inline constexpr RectF kFontCopyDiagnostics{kToolsRight - 126.0f, kToolsRevert.t, kToolsRight, kToolsSave.b};

constexpr RectF FontPickBounds(RectF row) noexcept { return {kFontChooseX, row.t, kFontClearX, row.b}; }
constexpr RectF FontClearBounds(RectF row) noexcept { return {kFontClearX, row.t, row.r, row.b}; }

constexpr RectF FontCandidateBounds(int visible_row) noexcept {
    const float y = kFontList.t + visible_row * kFontCandidateHeight;
    return {kFontList.l, y, kFontScroll.l, y + kFontCandidateHeight};
}

std::optional<std::size_t> MirrorPresetIndex(std::wstring_view url) noexcept;
std::wstring MirrorSegmentLabel(std::wstring_view url);
std::wstring ToggleKeySegmentLabel(std::string_view key, bool capturing);
std::string FormatToggleKeyIniValue(unsigned vk);

HitId HitGallery(float bx, float by) noexcept;
Vec2 ClientToBook(const BookRaster& raster, int mx, int my) noexcept;

}  // namespace ui_layout

struct SpellbookApp;
ID2D1Bitmap* GalleryPageBitmap(const SpellbookApp& app, bool right) noexcept;

}  // namespace sfh::launcher

#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "launcher_manager_ui.h"
#include "manager_font_builder_ui.h"
#include "manager_locale_updater.h"
#include "manager_obb_assets.h"
#include "manager_pack_import.h"
#include "manager_page_curl.h"
#include "sfh/manager_settings.h"
#include "ui_layout_rects.h"
#include "ui_task_queue.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <random>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

namespace sfh::launcher {

using Microsoft::WRL::ComPtr;
namespace fs = std::filesystem;

// Canonical book dimensions are shared with the existing curl geometry.
inline constexpr wchar_t kWindowClass[] = L"SFHSpellbookManagerWindow";
inline constexpr wchar_t kWindowTitle[] = L"Sorcery! 汉化管理";

inline constexpr UINT_PTR kTimerTick = 1;

inline constexpr int kEditGlyphId = 2001;
inline constexpr int kEditIniId = 2002;
inline constexpr int kEditFontSearchId = 2003;

// Palette strictly matching finalized Prototype v8
inline const D2D1_COLOR_F kColInk = D2D1::ColorF(0x241D15, 1.0f);
inline const D2D1_COLOR_F kColInk2 = D2D1::ColorF(0x534434, 1.0f);
inline const D2D1_COLOR_F kColInk2Hi = D2D1::ColorF(0x7E674F, 1.0f);
inline const D2D1_COLOR_F kColSubtle = D2D1::ColorF(0x675847, 1.0f);
inline const D2D1_COLOR_F kColMenuBlue = D2D1::ColorF(0x344D7A, 1.0f);
inline const D2D1_COLOR_F kColMenuBlueHi = D2D1::ColorF(0x527BC4, 1.0f);
inline const D2D1_COLOR_F kColCrimson = D2D1::ColorF(0x8D1E19, 1.0f);
inline const D2D1_COLOR_F kColCrimsonHi = D2D1::ColorF(0xC8362E, 1.0f);
inline const D2D1_COLOR_F kColGreen = D2D1::ColorF(0x2B5B39, 1.0f);
inline const D2D1_COLOR_F kColAlert = D2D1::ColorF(0x6D0000, 1.0f);
inline const D2D1_COLOR_F kColChoice = D2D1::ColorF(0x39507E, 1.0f);
inline const D2D1_COLOR_F kColHeader = D2D1::ColorF(0x3D3327, 1.0f);
inline const D2D1_COLOR_F kColBody = D2D1::ColorF(0x26201A, 1.0f);
inline const D2D1_COLOR_F kColFlagText = D2D1::ColorF(0xF9FBFF, 1.0f);
inline const D2D1_COLOR_F kColFlagShadow = D2D1::ColorF(0x071136, 0.72f);
inline const D2D1_COLOR_F kColParchHighlight = D2D1::ColorF(0xFFFAEC, 0.72f);

enum class AppMode { uninstalled, installed, repair, busy, error };

struct BookRaster {
    D2D1_SIZE_U pixels;
    POINT origin{};
    D2D1_SIZE_U client{};

    static BookRaster Fit(UINT width, UINT height) noexcept;

    [[nodiscard]] UINT Spine() const noexcept;

    [[nodiscard]] D2D1_SIZE_U PagePixels(bool right) const noexcept;

    [[nodiscard]] D2D1_RECT_F PageBounds(bool right) const noexcept;

    [[nodiscard]] D2D1::Matrix3x2F PageTransform(bool right) const noexcept;

    [[nodiscard]] D2D1::Matrix3x2F CurlTransform() const noexcept;
};

BookRaster ClientRaster(HWND hwnd) noexcept;
void ConstrainBookWindowRect(RECT& rect, WPARAM edge, const RECT& work, SIZE nc_pad, SIZE min_client) noexcept;

struct EditSurface {
    HFONT font{};
    HBRUSH paper{};
    ComPtr<ID2D1Bitmap> snapshot;
    RECT pixels{};
    POINT origin{};
    int font_height{};
    bool highlighted{};

    ~EditSurface();
};

std::string WideToUtf8(std::wstring_view w);

std::wstring Utf8ToWide(std::string_view s);

fs::path FontBindingPath(const VectorFontBinding& binding);

std::wstring FontBindingLabel(const std::wstring& text);

bool CopyTextToClipboard(HWND hwnd, const std::wstring& text);

bool GameMayBeRunning();

bool IsReducedMotionEnabled() noexcept;

void EnablePerMonitorDpiAwareness() noexcept;

double MonotonicNowMs() noexcept;

UINT QueryMonitorDpi(HWND hwnd) noexcept;

std::wstring FormatConciseGlyphSummary(const std::wstring& full_report);

bool SettingsEqual(const ManagerSettings& a, const ManagerSettings& b) noexcept;

bool PickImportFileDialog(HWND owner, std::wstring& selected_path);

// =============================================================================
// Direct2D / DirectWrite / Embedded Resource & OBB Asset Container
// =============================================================================
struct SpellbookApp;

class BookDropTarget final : public IDropTarget {
public:
    explicit BookDropTarget(SpellbookApp* app) noexcept;

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override;
    ULONG STDMETHODCALLTYPE AddRef() override;
    ULONG STDMETHODCALLTYPE Release() override;

    HRESULT STDMETHODCALLTYPE DragEnter(IDataObject* data, DWORD, POINTL, DWORD* effect) override;
    HRESULT STDMETHODCALLTYPE DragOver(DWORD, POINTL, DWORD* effect) override;
    HRESULT STDMETHODCALLTYPE DragLeave() override;
    HRESULT STDMETHODCALLTYPE Drop(IDataObject* data, DWORD, POINTL, DWORD* effect) override;

private:
    std::atomic<long> ref_{1};
    SpellbookApp* app_{};
    bool accepts_{};
};

struct SpellbookApp {
    std::wstring game_root;

    HWND hwnd{};
    HWND edit_glyph{};
    HWND edit_ini{};
    HWND edit_font_search{};
    EditSurface glyph_surface;
    EditSurface ini_surface;
    EditSurface font_search_surface;
    bool syncing_edit{};
    bool glyph_edit_changed{};
    bool refresh_glyph_after_scan{};
    bool scan_pack_after_glyph_check{};
    bool ini_parse_failed{};
    BookDropTarget* drop_target{};
    WNDPROC orig_glyph_edit_proc{};
    WNDPROC orig_ini_edit_proc{};
    WNDPROC orig_font_search_proc{};

    int exit_code{};
    AppMode mode{AppMode::uninstalled};
    AppMode pre_busy_mode{AppMode::uninstalled};
    int spread{0};  // 0 = Home, 1 = Settings & Tools, 2 = Bestiary Gallery
    bool uninstall_confirm{};
    bool drop_hover{};
    bool reduced_motion{};
    bool settings_loaded{};
    bool glyph_check_due{true};
    bool active_slider_body{};
    bool active_slider_map{};
    bool capturing_toggle_key{};
    bool live_resizing{};
    bool resized_during_modal{};
    bool painting_frame{};
    bool paint_retry{};
    double wheel_lock_until_ms{};

    HitId hover_hit{HitId::none};
    int choice_idx{0};
    int short_flag_idx{0};
    int long_flag_idx{0};

    ManagerSettings saved_settings;
    ManagerSettings draft;
    std::wstring ini_text;
    std::wstring glyph_input_text{L"你随军士长缓步走向训练场，路上他用皮革将长棍底端细心包裹起来。"};
    std::wstring glyph_summary{L"等待检测"};
    std::wstring glyph_full_report;
    std::wstring busy_stage_text;
    float busy_progress{0.18f};
    std::wstring error_title;
    std::wstring error_detail;
    std::wstring toast_text;
    ComPtr<IDWriteTextFormat> toast_format;
    ComPtr<IDWriteTextLayout> toast_layout;
    float toast_layout_width{};
    float toast_layout_height{};
    std::uint64_t toast_until_ms{};

    // Monster gallery indices
    std::size_t mon_uninst_idx{0};
    std::size_t mon_gal_left_idx{0};
    std::size_t mon_gal_right_idx{1};
    std::mt19937 rng{std::random_device{}()};

    CurlController curl;

    enum class AssetPage { settings, gallery, home_monster, spellbook, count };
    std::array<bool, static_cast<size_t>(AssetPage::count)> assets_loaded{};
    struct PageAssets {
        DecodedImage cover_left;
        ObbAssetBundle obb;
        std::array<DecodedImage, 3> monster_pages;
        std::array<std::size_t, 3> monster_indices{};
    };
    bool assets_pending{};
    bool home_monster_requested{};

    DecodedImage img_sp1_left;
    DecodedImage img_sp2_left;
    DecodedImage img_sp2_right;
    DecodedImage img_leaf_right_premul;
    DecodedImage img_leaf_right_straight;
    DecodedImage img_preview_right;

    ObbAssetBundle obb;
    DecodedImage page_mon_uninst;
    DecodedImage page_mon_gal_l;
    DecodedImage page_mon_gal_r;

    // Direct2D / DirectWrite resources
    ComPtr<ID2D1Factory> d2d_factory;
    ComPtr<ID2D1HwndRenderTarget> rt;
    ComPtr<ID2D1BitmapRenderTarget> frame_rt;
    mutable ComPtr<ID2D1LinearGradientBrush> curl_cast_shadow, curl_crease_shadow, curl_highlight;
    std::array<ComPtr<ID2D1Bitmap>, 6> bmp_spell_pages;
    ComPtr<IDWriteFactory> dw_factory;
    ComPtr<IDWriteRenderingParams> text_params_cleartype;
    ComPtr<IDWriteFactory5> dw_factory5;
    ComPtr<IDWriteFontFallback> dw_system_fallback;
    ComPtr<IDWriteInMemoryFontFileLoader> dw_mem_loader;
    ComPtr<IDWriteFontCollection1> dw_font_collection;
    using FormatKey = std::tuple<bool, float, bool, DWRITE_FONT_STYLE, DWRITE_TEXT_ALIGNMENT,
                                 DWRITE_PARAGRAPH_ALIGNMENT, DWRITE_WORD_WRAPPING>;
    struct CachedFormat {
        FormatKey key;
        ComPtr<IDWriteTextFormat> format;
        std::uint64_t last_use{};
    };
    mutable std::array<std::array<CachedFormat, 4>, 24> text_formats;
    mutable std::uint64_t format_clock{};
    mutable std::vector<std::pair<ID2D1RenderTarget*, ComPtr<ID2D1SolidColorBrush>>> text_brushes;
    std::wstring font_body_family{L"SimSun"};
    std::wstring font_italic_family{L"SimSun"};
    decltype(ManagerSettings::vector_font_bindings) font_bindings;
    size_t font_focus{};
    VectorFontPreviewDefaults font_preview_defaults;
    mutable BookTextPreviewCache book_text_preview;
    ComPtr<IDWriteTextFormat> font_preview_format;
    VectorFontPreviewDrawFaces font_preview_draw_faces;
    std::wstring font_preview_source;
    std::wstring font_preview_style;
    std::wstring font_status;
    bool font_save_failed{};
    HitId font_picker_target{HitId::none};
    size_t font_picker_slot{};
    std::optional<std::vector<SystemVectorFont>> system_fonts;
    std::vector<std::optional<std::vector<VectorFontCollectionFace>>> system_font_faces;
    std::vector<VectorFontCollectionFace> font_faces;
    std::vector<size_t> font_matches;
    int font_selected{-1};
    std::wstring font_system_binding;
    int font_system_scroll{};
    int font_scroll{};
    int font_wheel_delta{};
    std::optional<float> font_scroll_grab;
    HitId font_key_focus{HitId::font_candidate};
    int font_hover_row{-1};
    int font_hover_slot{-1};
    bool font_chinese_only{};
    std::wstring font_picker_error;
    std::uint64_t font_picker_transition_until_ms{};

    ComPtr<ID2D1Bitmap> bmp_sp1_left;
    ComPtr<ID2D1Bitmap> bmp_sp2_left;
    ComPtr<ID2D1Bitmap> bmp_sp2_right;
    ComPtr<ID2D1Bitmap> bmp_leaf_right;
    ComPtr<ID2D1Bitmap> bmp_preview_right;
    ComPtr<ID2D1Bitmap> bmp_flag_left;
    ComPtr<ID2D1Bitmap> bmp_flag_right;
    ComPtr<ID2D1Bitmap> bmp_linen_scrap;
    ComPtr<ID2D1Bitmap> bmp_canvas_highlight;
    ComPtr<ID2D1Bitmap> bmp_stitches;
    ComPtr<ID2D1Bitmap> bmp_toggle_track;
    ComPtr<ID2D1Bitmap> bmp_gem_blue;
    ComPtr<ID2D1Bitmap> bmp_gem_off;
    ComPtr<ID2D1Bitmap> bmp_brass_ring;
    ComPtr<ID2D1Bitmap> bmp_gold_medallion;
    ComPtr<ID2D1Bitmap> bmp_red_seal;
    ComPtr<ID2D1Bitmap> bmp_red_seal_hi;
    ComPtr<ID2D1Bitmap> bmp_separator;
    ComPtr<ID2D1Bitmap> bmp_feathered_map;
    ComPtr<ID2D1Bitmap> bmp_mon_uninst;
    ComPtr<ID2D1Bitmap> bmp_mon_gal_l;
    ComPtr<ID2D1Bitmap> bmp_mon_gal_r;

    // Offscreen page textures for the curl.
    ComPtr<ID2D1BitmapRenderTarget> page_p0_right_rt;
    ComPtr<ID2D1BitmapRenderTarget> page_p1_left_rt;
    ComPtr<ID2D1BitmapRenderTarget> page_p1_right_rt;
    ComPtr<ID2D1BitmapRenderTarget> page_p3_left_rt;
    ComPtr<ID2D1BitmapRenderTarget> page_p3_right_rt;
    bool dirty_p0_right{true};
    bool dirty_p1_left{true};
    bool dirty_p1_right{true};
    bool dirty_p3_left{true};
    bool dirty_p3_right{true};

    UiTaskQueue tasks;
    bool glyph_pending{};
    bool locale_pending{};
    bool import_pending{};
    std::array<bool, 3> monster_pending{};
    std::optional<LocaleUpdateInfo> locale_offer;
    fs::path locale_update_zip;
    std::wstring locale_update_version;
    std::atomic_bool cancel_locale_update{false};
    std::atomic<float> locale_download_progress{0.0f};
    struct ImportProgress {
        PackImportStage stage{PackImportStage::read};
        float fraction{};
    };
    std::atomic<ImportProgress> import_progress{};
    float import_progress_base{};

    explicit SpellbookApp(const std::wstring& root);

    ~SpellbookApp();

    [[nodiscard]] bool IsBusy() const noexcept;
    [[nodiscard]] bool CanClose() const noexcept;
    [[nodiscard]] bool CanDropImport() const noexcept;
    [[nodiscard]] bool CanFlip() const noexcept;
    [[nodiscard]] bool IsDirty() const noexcept;
    [[nodiscard]] bool HasUnsavedSettings() const noexcept;
    [[nodiscard]] bool CanCancelLocaleDownload() const noexcept;

    void MarkPagesDirty() noexcept;

    void ShowToast(std::wstring msg, std::uint64_t duration_ms = 2600);

    void RequestRepaint() const noexcept;

    // -------------------------------------------------------------------------
    // Embedded Resource Loading & Private Fonts
    // -------------------------------------------------------------------------
    bool InitFactories();

    void LoadEmbeddedFonts();

    void LoadEmbeddedHomeAssets();

    ComPtr<IDWriteTextFormat> MakeFormat(bool italic_face, float px, bool bold, bool italic_style,
                                         DWRITE_TEXT_ALIGNMENT align = DWRITE_TEXT_ALIGNMENT_LEADING,
                                         DWRITE_PARAGRAPH_ALIGNMENT valign = DWRITE_PARAGRAPH_ALIGNMENT_CENTER,
                                         DWRITE_WORD_WRAPPING wrap = DWRITE_WORD_WRAPPING_NO_WRAP,
                                         bool cache = true) const;

    void ApplyBodyEmphasis(IDWriteTextLayout* layout, DWRITE_TEXT_RANGE range, bool zh) const;

    void DrawBodySample(ID2D1RenderTarget* t, const D2D1_RECT_F& r, float px, bool zh) const;

    ComPtr<ID2D1Bitmap> UploadBitmap(const DecodedImage& img);

    void UploadAndRelease(DecodedImage& img, ComPtr<ID2D1Bitmap>& bitmap);

    void ReleaseFrameTargets();

    void ReleaseDeviceResources();

    void RefreshTextRenderingParams();

    bool EnsureDeviceResources();

    HRESULT CreatePixelTarget(D2D1_SIZE_U pixels, D2D1_COMPATIBLE_RENDER_TARGET_OPTIONS options,
                              ID2D1BitmapRenderTarget** target);

    HRESULT EnsureFrameTarget(D2D1_SIZE_U pixels);

    HRESULT PreparePageBitmap(const BookRaster& layout, bool right,
                              ComPtr<ID2D1BitmapRenderTarget>& target, bool& dirty,
                              ComPtr<ID2D1Bitmap>& bitmap, const std::function<void(ID2D1RenderTarget*)>& draw);

    void UploadHomeBitmaps();

    void UploadVisiblePageBitmaps();

    // -------------------------------------------------------------------------
    // Install Inspection, Settings Load/Save, & Async Tasks
    // -------------------------------------------------------------------------
    AppMode ReadInstallMode() const;

    void ApplyInstallMode(AppMode inspected);

    void PrepareHomeAssets();

    void LoadSettingsFromDisk();

    void SyncIniTextFromDraft();

    bool SaveDraftSettings(bool show_toast);

    void RevertDraftSettings();

    void ResetDraftToDefaults();

    bool StartPageAssets(AssetPage page);

    bool PageAssetsAffectFrame(AssetPage page) const noexcept;

    void QueuePageAssets();

    void ApplyPageAssets(AssetPage page, PageAssets loaded);
    void ShuffleMonster(int slot);

    void StartGlyphCheck(bool scan_all_pack);

    void SetFontPreview(size_t slot, const std::wstring& text);

    void RefreshFontPreview();

    [[nodiscard]] bool ConfirmFontPageExit();
    bool PrepareFontSpread();
    bool font_spread_pending{};
    void FlipFontSpread(bool open);

    void ApplyFontBindings();

    [[nodiscard]] bool FontPickerOpen() const noexcept;

    [[nodiscard]] const wchar_t* FontPickerTargetLabel() const noexcept;

    [[nodiscard]] bool FontFaceActionAvailable() const noexcept;

    [[nodiscard]] int MaxFontScroll() const noexcept;

    [[nodiscard]] RectF FontScrollThumb() const noexcept;

    [[nodiscard]] std::wstring FontPickerBinding() const;

    void RepaintFontPicker();

    void StartFontPickerTransition();

    void SelectFontCandidate(int row);

    void FilterFontPicker(std::wstring preferred = {});

    void OpenFontPicker(HitId target, size_t slot);

    void CloseFontPicker();

    void ConfirmFontPicker(std::wstring binding);

    void ChangeFontPickerSource(bool browse);

    [[nodiscard]] int FontCandidateAt(float y) const noexcept;

    void ScrollFontPicker(int row);

    void HandleFontPickerWheel(short delta);

    void ActivateFontPickerControl(HitId hit);

    void FocusNextFontPickerControl(bool in_search);

    bool HandleFontPickerKey(WPARAM key, bool in_search);


    void StartOverlayChange(bool enable);

    bool StartPackImport(const std::wstring& source_path);

    void FinishLocaleUpdate(LocaleUpdateInfo result);
    void FinishPackImport(PackImportResult result);

    void RemoveLocaleUpdateZip();

    void StartLocaleUpdate();

    void LaunchGame();

    void CopyDiagnostics();

    // -------------------------------------------------------------------------
    // Native editors and their matching offscreen views on the settings page.
    // -------------------------------------------------------------------------
    void EnsureEditControlsCreated();

    EditSurface& SurfaceFor(HWND ed) noexcept;

    static BITMAPINFO EditBitmapInfo(int w, int h) noexcept;

    void PrepareEditSurface(HWND ed, RectF box, float px, bool highlight);

    void ShowGlyphEdit();

    void ShowIniEdit();

    void PullGlyphEditBox(bool trigger_scan);

    void PullIniEditBox(bool sync_controls);

    void HideGlyphEdit();

    void HideIniEdit();

    void HideAllEdits();

    void EnsureFontSearchCreated();

    void ShowFontSearch(bool focus);

    static LRESULT CALLBACK EditSubclassProc(HWND ed, UINT msg, WPARAM wp, LPARAM lp);

    // -------------------------------------------------------------------------
    // Direct2D Drawing Helpers
    // -------------------------------------------------------------------------
    ID2D1SolidColorBrush* SolidBrush(ID2D1RenderTarget* target, D2D1_COLOR_F color) const;

    void DrawTextLine(ID2D1RenderTarget* target, const std::wstring& text, IDWriteTextFormat* fmt,
                      const D2D1_RECT_F& rect, D2D1_COLOR_F color, bool emboss_light = false) const;

    void DrawSeparator(ID2D1RenderTarget* target, float x, float y, float w, float h = 3.0f) const;

    void DrawSectionDivider(ID2D1RenderTarget* t, float x, float y, float w) const;

    void DrawSegment(ID2D1RenderTarget* t, RectF box, const wchar_t* text, IDWriteTextFormat* fmt,
                     bool selected, bool hovered = false) const;

    void DrawBookFrame(ID2D1RenderTarget* t, RectF box, bool focused = false) const;

    void PrepareIdleEditor(HWND ed, RectF box, float px);

    void DrawIdleEditor(ID2D1RenderTarget* t, const EditSurface& surface, RectF box, UINT spine) const;

    void DrawSoftDiffusedShadow(ID2D1RenderTarget* target, const D2D1_RECT_F& r, float radius, float peak_alpha) const;

    void DrawTornPaperScrap(ID2D1RenderTarget* target, const D2D1_RECT_F& r) const;

    // -------------------------------------------------------------------------
    // Page 0 Right (Unified 683x1024 Target — Preview + Sliders OR Monster)
    // -------------------------------------------------------------------------
    void DrawPage0RightContent(ID2D1RenderTarget* t);

    // -------------------------------------------------------------------------
    // Page 1 Left (Unified 683x1024 Target — Settings & Quick Actions)
    // -------------------------------------------------------------------------
    void DrawPage1LeftContent(ID2D1RenderTarget* t);

    // -------------------------------------------------------------------------
    // Page 1 Right (Unified 683x1024 Target — 缺字检测 & 配置编辑)
    // -------------------------------------------------------------------------
    void DrawPage1RightContent(ID2D1RenderTarget* t, UINT spine);

    void DrawPage3LeftContent(ID2D1RenderTarget* left);

    void DrawFontLink(ID2D1RenderTarget* t, RectF r, const wchar_t* text, HitId id, bool enabled, bool red = false);

    ComPtr<IDWriteTextFormat> FontFilenameFormat() const;

    void DrawFontPreview(ID2D1RenderTarget* right, RectF preview, bool compact = false);

    void DrawFontPicker(ID2D1RenderTarget* t);

    void DrawPage3RightContent(ID2D1RenderTarget* right);

    // -------------------------------------------------------------------------
    // Page 0 Left (Menu, Inline Uninstall Confirm, Torn-Linen Notice, Arch Status)
    // -------------------------------------------------------------------------
    void DrawPage0LeftContent(ID2D1RenderTarget* t) const;

    // -------------------------------------------------------------------------
    // Conical Soft-Paper Page Curl Rendering (Direct2D Path Geometry)
    // -------------------------------------------------------------------------
    ComPtr<ID2D1PathGeometry> BuildPolyGeometry(const std::vector<Vec2>& pts) const;

    void DrawConicalCurlOverlay(ID2D1RenderTarget* t, D2D1_SIZE_U right_pixels, ID2D1Bitmap* revealed_bmp,
                                ID2D1Bitmap* back_bmp, bool back_is_right_leaf) const;

    // -------------------------------------------------------------------------
    // Full Frame Composite
    // -------------------------------------------------------------------------
    bool NeedsContinuousRender() const noexcept;
    void PaintFrame(HDC copy_to_dc = nullptr);

    // -------------------------------------------------------------------------
    // Precision Hit-Testing in Book Coordinates (1365 x 1024)
    // -------------------------------------------------------------------------
    Vec2 ClientToBook(int mx, int my) const noexcept;

    bool HasCustomFontBindings() const noexcept;

    HitId HitTest(float bx, float by) const noexcept;

    void UpdateSliderFromBookX(float bx);

    // -------------------------------------------------------------------------
    // Mouse, Wheel, Keyboard & Timer Handlers
    // -------------------------------------------------------------------------
    void HandleMouseMove(int mx, int my);

    void SelectSettingSegment(HitId hit);
    void CancelToggleKeyCapture();
    bool HandleToggleKeyCapture(WPARAM vk);
    void HandleLButtonDown(int mx, int my);

    void HandleLButtonDblClk(int mx, int my);

    void HandleLButtonUp();

    void HandleMouseWheel(short delta);

    // -------------------------------------------------------------------------
    // Window Procedure
    // -------------------------------------------------------------------------
    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
};

}  // namespace sfh::launcher

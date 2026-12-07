#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include "launcher_manager_ui.h"

#include "launcher_manager_resource_ids.h"
#include "manager_font_builder_ui.h"
#include "manager_glyphs.h"
#include "manager_locale_updater.h"
#include "manager_obb_assets.h"
#include <wincodec.h>
#include "manager_pack_import.h"
#include "manager_page_curl.h"
#include "sfh/install_manifest.h"
#include "sfh/install_transaction.h"
#include "sfh/manager_settings.h"

#include <windows.h>
#include <windowsx.h>
#ifdef DrawText
#undef DrawText
#endif
#include <d2d1.h>
#include <dwrite_3.h>
#include <dwmapi.h>
#include <ole2.h>
#include <shellapi.h>
#include <shobjidl.h>
#include <tlhelp32.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <exception>
#include <filesystem>
#include <format>
#include <fstream>
#include <mutex>
#include <optional>
#include <random>
#include <set>
#include <string>
#include <string_view>
#include <tuple>
#include <thread>
#include <utility>
#include <vector>

namespace sfh::launcher {
namespace {

using Microsoft::WRL::ComPtr;
namespace fs = std::filesystem;

constexpr wchar_t kWindowClass[] = L"SFHSpellbookManagerWindow";
constexpr wchar_t kWindowTitle[] = L"Sorcery! 汉化管理";

constexpr UINT kMsgStage = WM_APP + 1;
constexpr UINT kMsgOpDone = WM_APP + 2;
constexpr UINT kMsgAssetsReady = WM_APP + 3;
constexpr UINT kMsgGlyphDone = WM_APP + 4;
constexpr UINT kMsgImportDone = WM_APP + 5;
constexpr UINT kMsgLocaleUpdateDone = WM_APP + 6;
constexpr UINT kMsgFontProgress = WM_APP + 7;
constexpr UINT kMsgFontDone = WM_APP + 8;
constexpr UINT kMsgInspectionDone = WM_APP + 9;
constexpr UINT kMsgMonsterReady = WM_APP + 10;
constexpr UINT kMsgFontPreviewReady = WM_APP + 11;
constexpr UINT_PTR kTimerTick = 1;

constexpr int kEditGlyphId = 2001;
constexpr int kEditIniId = 2002;

// Palette strictly matching finalized Prototype v8
const D2D1_COLOR_F kColInk = D2D1::ColorF(0x241D15, 1.0f);
const D2D1_COLOR_F kColInk2 = D2D1::ColorF(0x534434, 1.0f);
const D2D1_COLOR_F kColInk2Hi = D2D1::ColorF(0x7E674F, 1.0f);
const D2D1_COLOR_F kColSubtle = D2D1::ColorF(0x675847, 1.0f);
const D2D1_COLOR_F kColMenuBlue = D2D1::ColorF(0x344D7A, 1.0f);
const D2D1_COLOR_F kColMenuBlueHi = D2D1::ColorF(0x527BC4, 1.0f);
const D2D1_COLOR_F kColCrimson = D2D1::ColorF(0x8D1E19, 1.0f);
const D2D1_COLOR_F kColCrimsonHi = D2D1::ColorF(0xC8362E, 1.0f);
const D2D1_COLOR_F kColGreen = D2D1::ColorF(0x2B5B39, 1.0f);
const D2D1_COLOR_F kColAlert = D2D1::ColorF(0x6D0000, 1.0f);
const D2D1_COLOR_F kColChoice = D2D1::ColorF(0x39507E, 1.0f);
const D2D1_COLOR_F kColHeader = D2D1::ColorF(0x3D3327, 1.0f);
const D2D1_COLOR_F kColBody = D2D1::ColorF(0x26201A, 1.0f);
const D2D1_COLOR_F kColFlagText = D2D1::ColorF(0xF9FBFF, 1.0f);
const D2D1_COLOR_F kColFlagShadow = D2D1::ColorF(0x071136, 0.72f);
const D2D1_COLOR_F kColParchHighlight = D2D1::ColorF(0xFFFAEC, 0.72f);

enum class AppMode { uninstalled, installed, repair, busy, error };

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
    p1_render_sdf,
    p1_render_bitmap,
    p1_body_bold,
    p1_body_bold_italic,
    p1_body_italic,
    p1_lang_zh,
    p1_lang_en,
    p1_sw_selector,
    p1_sw_punct,
    p1_sw_dynamic,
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
    font_sdf,
    font_bitmap,
    font_start,
    font_cancel,
    font_copy_error,
    // Edge curl zones
    edge_right,
    edge_left,
};

constexpr float kPage1RenderingY = 0.215f;
constexpr float kPage1BodyStyleY = 0.276f;
constexpr float kPage1LanguageY = 0.337f;
constexpr float kPage1SelectorY = 0.418f;
constexpr float kPage1PunctuationY = 0.472f;
constexpr float kPage1DynamicY = 0.526f;

struct Page1Link {
    const wchar_t* text;
    float y;
    HitId id;
};

constexpr Page1Link kPage1Links[] = {
    {L"自定义字体", 0.618f, HitId::p1_font_builder},
    {L"打开日志", 0.674f, HitId::p1_open_log},
    {L"打开目录", 0.730f, HitId::p1_open_dir},
    {L"复制诊断", 0.786f, HitId::p1_copy_diag},
};

struct RectF {
    float l{}, t{}, r{}, b{};
    [[nodiscard]] bool contains(float x, float y) const noexcept {
        return x >= l && x <= r && y >= t && y <= b;
    }
    [[nodiscard]] D2D1_RECT_F d2d() const noexcept { return D2D1::RectF(l, t, r, b); }
};

constexpr float kHomeLeft = kPageW * 0.164f;
constexpr float kHomeRight = kPageW * 0.888f;
constexpr float kHomeTop = kPageH * 0.094f;
constexpr float kHomeHeight = kPageH * 0.814f;
constexpr float kHomeCenter = (kHomeLeft + kHomeRight) * 0.5f;

constexpr float HomeRowY(int row) noexcept {
    return kHomeTop + kHomeHeight * (0.342f + 0.095f * row);
}

constexpr RectF HomeRow(int row, int part = 0) noexcept {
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

constexpr float kToolsX = kPageW * 0.143f;
constexpr float kToolsW = kPageW * 0.654f;
constexpr float kToolsRight = kToolsX + kToolsW;
constexpr RectF kEmphasisBox{kToolsX, 164.0f, kToolsRight, 246.0f};
constexpr RectF kGlyphTitle{kToolsX, 278.0f, kToolsRight, 318.0f};
constexpr RectF kGlyphBox{kToolsX, 323.0f, kToolsRight, 425.0f};
constexpr RectF kGlyphSummary{kToolsX, 432.0f, kToolsRight, 474.0f};
constexpr RectF kIniTitle{kToolsX, 512.0f, kToolsRight, 552.0f};
constexpr RectF kIniBox{kToolsX, 557.0f, kToolsRight, 773.0f};
constexpr RectF kToolsRevert{kToolsX, kPageH * 0.850f, kToolsX + 64.0f, kPageH * 0.892f};
constexpr RectF kToolsSave{kToolsX + 69.0f, kPageH * 0.850f, kToolsX + 137.0f, kPageH * 0.892f};

constexpr float kFontLeft = kPageW * 0.195f;
constexpr float kFontRight = kPageW * 0.852f;
constexpr RectF kFontBack{kFontLeft, 113.0f, kFontLeft + 113.0f, 156.0f};
constexpr RectF kFontPresets[]{
    {kFontLeft, 166.0f, kFontLeft + 74.0f, 204.0f},
    {kFontLeft + 82.0f, 166.0f, kFontLeft + 156.0f, 204.0f},
    {kFontLeft + 164.0f, 166.0f, kFontLeft + 238.0f, 204.0f},
    {kFontLeft + 246.0f, 166.0f, kFontLeft + 320.0f, 204.0f},
    {kFontRight - 66.0f, 166.0f, kFontRight, 204.0f},
};
constexpr float kFontRowHeight = 52.0f;
constexpr float kFontRowY[9]{
    230.0f, 282.0f, 334.0f,
    406.0f,
    478.0f, 530.0f, 582.0f,
    654.0f,
    726.0f,
};
constexpr float kFontGroupDividerY[4]{396.0f, 468.0f, 644.0f, 716.0f};
constexpr float kFontGroupRailW = 84.0f;
constexpr float kFontRailLineX = kFontLeft + 92.0f;
constexpr float kFontRowTrackX = kFontLeft + 100.0f;
constexpr float kFontFileX = kFontRowTrackX + 78.0f;
constexpr float kFontChooseX = kFontRight - 84.0f;
constexpr float kFontClearX = kFontRight - 30.0f;
constexpr RectF kFontSdf{kToolsRight - 176.0f, 508.0f, kToolsRight - 88.0f, 546.0f};
constexpr RectF kFontBitmap{kToolsRight - 88.0f, 508.0f, kToolsRight, 546.0f};
constexpr RectF kFontBuild{kToolsX + kToolsW / 2 - 90.0f, 600.0f, kToolsX + kToolsW / 2 + 90.0f, 646.0f};
constexpr RectF kFontStatus{kToolsX, 682.0f, kToolsRight, 782.0f};
constexpr RectF kFontStatusAction{kToolsRight - 120.0f, 696.0f, kToolsRight - 14.0f, 736.0f};

struct FontGroupLayout {
    const wchar_t* title;
    size_t first;
    size_t count;
};

constexpr FontGroupLayout kFontGroups[]{
    {L"正文", 0, 3},
    {L"选项", 3, 1},
    {L"界面", 4, 3},
    {L"笔记", 7, 1},
    {L"装饰标题", 8, 1},
};

constexpr const wchar_t* kFontVariantLabels[9]{
    L"标准", L"粗体", L"粗斜体",
    L"斜体",
    L"标准", L"粗体", L"斜体",
    L"",
    L"",
};

constexpr RectF FontRowBounds(size_t slot) noexcept {
    const float y = kFontRowY[slot];
    return {kFontLeft, y, kFontRight, y + kFontRowHeight};
}

std::optional<size_t> FontRowAt(float y) noexcept {
    for (size_t i = 0; i < std::size(kFontRowY); ++i) {
        if (y >= kFontRowY[i] && y < kFontRowY[i] + kFontRowHeight) return i;
    }
    return std::nullopt;
}

struct EditSurface {
    HFONT font{};
    HBRUSH paper{};
    ComPtr<ID2D1Bitmap> snapshot;
    RECT pixels{};
    int font_height{};
    bool highlighted{};

    ~EditSurface() {
        if (font) DeleteObject(font);
        if (paper) DeleteObject(paper);
    }
};

std::string WideToUtf8(std::wstring_view w) {
    if (w.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return {};
    std::string out(static_cast<std::size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), out.data(), n, nullptr, nullptr);
    return out;
}

std::wstring Utf8ToWide(std::string_view s) {
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) return {};
    std::wstring out(static_cast<std::size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), n);
    return out;
}

bool CopyTextToClipboard(HWND hwnd, const std::wstring& text) {
    if (!OpenClipboard(hwnd)) return false;
    EmptyClipboard();
    const std::size_t bytes = (text.size() + 1) * sizeof(wchar_t);
    HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (mem) {
        if (void* ptr = GlobalLock(mem)) {
            std::memcpy(ptr, text.c_str(), bytes);
            GlobalUnlock(mem);
            SetClipboardData(CF_UNICODETEXT, mem);
        } else {
            GlobalFree(mem);
        }
    }
    CloseClipboard();
    return mem != nullptr;
}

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

bool IsReducedMotionEnabled() noexcept {
    BOOL anim = TRUE;
    if (SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &anim, 0)) {
        return anim == FALSE;
    }
    return false;
}

void EnablePerMonitorDpiAwareness() noexcept {
    using SetDpiCtxFn = BOOL(WINAPI*)(DPI_AWARENESS_CONTEXT);
    if (HMODULE u32 = GetModuleHandleW(L"user32.dll")) {
        if (auto fn = reinterpret_cast<SetDpiCtxFn>(GetProcAddress(u32, "SetProcessDpiAwarenessContext"))) {
            if (fn(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2)) return;
        }
    }
    SetProcessDPIAware();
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

UINT QueryMonitorDpi(HWND hwnd) noexcept {
    using GetDpiForWindowFn = UINT(WINAPI*)(HWND);
    if (HMODULE u32 = GetModuleHandleW(L"user32.dll")) {
        if (auto fn = reinterpret_cast<GetDpiForWindowFn>(GetProcAddress(u32, "GetDpiForWindow"))) {
            if (hwnd) {
                const UINT d = fn(hwnd);
                if (d >= 72) return d;
            }
        }
    }
    HDC hdc = GetDC(hwnd);
    const int dpi = hdc ? GetDeviceCaps(hdc, LOGPIXELSX) : 96;
    if (hdc) ReleaseDC(hwnd, hdc);
    return dpi > 0 ? static_cast<UINT>(dpi) : 96u;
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

bool SettingsEqual(const ManagerSettings& a, const ManagerSettings& b) noexcept {
    return std::fabs(a.font_scale - b.font_scale) < 0.004f &&
           std::fabs(a.map_label_scale - b.map_label_scale) < 0.004f &&
           a.font_rendering == b.font_rendering &&
           a.body_italic_style == b.body_italic_style &&
           a.language == b.language &&
           a.show_selector.value_or(false) == b.show_selector.value_or(false) &&
           a.punctuation_cleanup.value_or(true) == b.punctuation_cleanup.value_or(true) &&
           a.dynamic_sentence_layout.value_or(true) == b.dynamic_sentence_layout.value_or(true);
}

bool PickImportFileDialog(HWND owner, std::wstring& selected_path) {
    ComPtr<IFileOpenDialog> dlg;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg)))) {
        return false;
    }
    constexpr COMDLG_FILTERSPEC filters[] = {
        {L"汉化包或译文 (*.zip; *.json)", L"*.zip;*.json"},
        {L"ZIP 汉化包 (*.zip)", L"*.zip"},
        {L"ParaTranz 译文 (*.json)", L"*.json"},
    };
    dlg->SetFileTypes(static_cast<UINT>(std::size(filters)), filters);
    dlg->SetFileTypeIndex(1);
    dlg->SetTitle(L"选择汉化包（也可直接拖入压缩包或文件夹）");
    DWORD opts{};
    if (SUCCEEDED(dlg->GetOptions(&opts))) {
        dlg->SetOptions(opts | FOS_FILEMUSTEXIST | FOS_PATHMUSTEXIST);
    }
    if (FAILED(dlg->Show(owner))) return false;

    ComPtr<IShellItem> item;
    if (FAILED(dlg->GetResult(&item))) return false;
    PWSTR raw = nullptr;
    if (FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &raw)) || !raw) return false;
    selected_path.assign(raw);
    CoTaskMemFree(raw);
    return !selected_path.empty();
}

// =============================================================================
// Direct2D / DirectWrite / Embedded Resource & OBB Asset Container
// =============================================================================
struct SpellbookApp;

class BookDropTarget final : public IDropTarget {
public:
    explicit BookDropTarget(SpellbookApp* app) noexcept : app_(app) {}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IDropTarget) {
            *ppv = static_cast<IDropTarget*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return static_cast<ULONG>(++ref_); }
    ULONG STDMETHODCALLTYPE Release() override {
        const auto r = static_cast<ULONG>(--ref_);
        if (r == 0) delete this;
        return r;
    }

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
    const EntryPaths& paths;
    EntryRole entry_role;
    ManagerOperation operation;

    HWND hwnd{};
    HWND edit_glyph{};
    HWND edit_ini{};
    EditSurface glyph_surface;
    EditSurface ini_surface;
    bool syncing_edit{};
    bool glyph_edit_changed{};
    bool refresh_glyph_after_scan{};
    HANDLE gdi_font_body_handle{};
    HANDLE gdi_font_italic_handle{};
    BookDropTarget* drop_target{};
    WNDPROC orig_glyph_edit_proc{};
    WNDPROC orig_ini_edit_proc{};

    int exit_code{};
    AppMode mode{AppMode::uninstalled};
    AppMode pre_busy_mode{AppMode::uninstalled};
    int spread{0};  // 0 = Home, 1 = Settings & Tools, 2 = Bestiary Gallery
    bool uninstall_confirm{};
    bool drop_hover{};
    bool reduced_motion{};
    bool settings_loaded{};
    bool obb_assets_ready{};
    bool active_slider_body{};
    bool active_slider_map{};
    double wheel_lock_until_ms{};

    HitId hover_hit{HitId::none};
    int choice_idx{0};
    int short_flag_idx{0};
    int long_flag_idx{0};

    ManagerSettings saved_settings;
    ManagerSettings draft;
    std::wstring ini_text;
    std::wstring glyph_input_text{L"你随军士长缓步走向训练场，路上他用皮革将长棍底端细心包裹起来。"};
    std::wstring glyph_summary{L"无缺字"};
    std::wstring glyph_full_report;
    std::wstring busy_stage_text;
    float busy_progress{0.18f};
    std::wstring error_title;
    std::wstring error_detail;
    std::wstring toast_text;
    std::uint64_t toast_until_ms{};

    // Monster gallery indices
    std::size_t mon_uninst_idx{0};
    std::size_t mon_gal_left_idx{0};
    std::size_t mon_gal_right_idx{1};
    std::mt19937 rng{std::random_device{}()};

    CurlController curl;

    // Embedded CPU images (kept in RAM to re-upload on D2D device loss & Linear-Burn compose)
    DecodedImage img_sp1_left;
    DecodedImage img_sp2_left;
    DecodedImage img_sp2_right;
    DecodedImage img_leaf_right_premul;
    DecodedImage img_leaf_right_straight;
    DecodedImage img_preview_right;

    // Runtime OBB assets + composed monster pages (CPU copies)
    ObbAssetBundle obb;
    DecodedImage page_mon_uninst;
    DecodedImage page_mon_gal_l;
    DecodedImage page_mon_gal_r;

    // Direct2D / DirectWrite resources
    ComPtr<ID2D1Factory> d2d_factory;
    ComPtr<ID2D1HwndRenderTarget> rt;
    ComPtr<ID2D1Layer> curl_layer_front, curl_layer_back;
    mutable ComPtr<ID2D1LinearGradientBrush> curl_cast_shadow, curl_crease_shadow, curl_highlight;
    std::array<ComPtr<ID2D1Bitmap>, 6> bmp_spell_pages;
    ComPtr<IDWriteFactory> dw_factory;
    ComPtr<IDWriteRenderingParams> text_params_cleartype, text_params_grayscale;
    ComPtr<IDWriteFactory5> dw_factory5;
    ComPtr<IDWriteInMemoryFontFileLoader> dw_mem_loader;
    ComPtr<IDWriteFontCollection1> dw_font_collection;
    using FormatKey = std::tuple<bool, float, bool, DWRITE_FONT_STYLE, DWRITE_TEXT_ALIGNMENT,
                                 DWRITE_PARAGRAPH_ALIGNMENT, DWRITE_WORD_WRAPPING>;
    mutable std::vector<std::pair<FormatKey, ComPtr<IDWriteTextFormat>>> text_formats;
    mutable std::vector<std::pair<ID2D1RenderTarget*, ComPtr<ID2D1SolidColorBrush>>> text_brushes;
    std::wstring font_body_family{L"SimSun"};
    std::wstring font_italic_family{L"SimSun"};
    CustomFontViewState custom_fonts;
    bool font_view_initialized{};
    fs::path font_preview_path;
    ComPtr<IDWriteFontCollection1> font_preview_collection;
    std::wstring font_preview_family;
    std::wstring font_build_status;
    std::wstring font_build_error;
    int font_build_progress{};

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

    // Unified offscreen 683x1024 page targets (100% identical at rest & during curl -> 0px jump!)
    ComPtr<ID2D1BitmapRenderTarget> page_p0_left_rt, page_p0_right_rt;
    ComPtr<ID2D1BitmapRenderTarget> page_p1_left_rt;
    ComPtr<ID2D1BitmapRenderTarget> page_p1_right_rt;
    ComPtr<ID2D1BitmapRenderTarget> page_p3_left_rt;
    ComPtr<ID2D1BitmapRenderTarget> page_p3_right_rt;
    mutable bool dirty_p0_left{true};
    bool dirty_p0_right{true};
    bool dirty_p1_left{true};
    bool dirty_p1_right{true};
    bool dirty_p3{true};

    // Background workers
    std::mutex worker_mu;
    std::thread asset_worker;
    std::thread inspection_worker;
    struct MonsterPrefetch {
        std::thread worker;
        DecodedImage page;
        std::size_t index{};
        bool requested{};
    };
    std::array<MonsterPrefetch, 3> monster_prefetch;
    std::thread font_preview_worker;
    struct FontPreview {
        fs::path path;
        ComPtr<IDWriteFontCollection1> collection;
        std::wstring family;
    };
    std::vector<FontPreview> font_previews;
    FontPreview pending_font_preview;
    std::thread op_worker;
    std::thread glyph_worker;
    std::thread import_worker;
    std::thread locale_worker;
    std::thread font_worker;
    std::atomic_bool cancel_font_build{false};
    int pending_font_progress{};
    std::wstring pending_font_status;
    bool pending_font_ok{};
    int pending_font_deployed{};
    std::wstring pending_font_error;
    std::exception_ptr pending_font_exception;
    ObbAssetBundle pending_obb;
    DecodedImage pending_mon_uninst;
    DecodedImage pending_mon_gal_l;
    DecodedImage pending_mon_gal_r;
    std::size_t pending_mon_uninst_idx{};
    std::size_t pending_mon_gal_l_idx{};
    std::size_t pending_mon_gal_r_idx{};

    bool pending_op_ok{};
    EntryRole pending_op_role{EntryRole::install};
    bool pending_op_from_import{};
    std::wstring pending_op_error;
    std::wstring pending_stage_msg;
    std::wstring pending_glyph_report;
    PackImportResult pending_import_result;
    LocaleUpdateInfo pending_locale_update;
    std::optional<LocaleUpdateInfo> locale_offer;
    fs::path locale_update_zip;
    std::wstring locale_update_version;
    std::atomic_bool cancel_locale_update{false};
    std::atomic<float> locale_download_progress{0.0f};
    std::atomic<bool> shutting_down{false};

    SpellbookApp(const EntryPaths& p, EntryRole r, ManagerOperation op)
        : paths(p), entry_role(r), operation(op) {}

    ~SpellbookApp() {
        shutting_down.store(true);
        StopFontWorker();
        StopLocaleWorker();
        if (inspection_worker.joinable()) inspection_worker.join();
        for (auto& prefetch : monster_prefetch)
            if (prefetch.worker.joinable()) prefetch.worker.join();
        if (font_preview_worker.joinable()) font_preview_worker.join();
        if (asset_worker.joinable()) asset_worker.join();
        if (op_worker.joinable()) op_worker.join();
        if (glyph_worker.joinable()) glyph_worker.join();
        if (import_worker.joinable()) import_worker.join();
        RemoveLocaleUpdateZip();
        ReleaseDeviceResources();
        font_preview_collection.Reset();
        if (dw_factory5 && dw_mem_loader) {
            dw_factory5->UnregisterFontFileLoader(dw_mem_loader.Get());
        }
        if (gdi_font_body_handle) RemoveFontMemResourceEx(gdi_font_body_handle);
        if (gdi_font_italic_handle) RemoveFontMemResourceEx(gdi_font_italic_handle);
    }

    [[nodiscard]] bool IsBusy() const noexcept { return mode == AppMode::busy; }
    [[nodiscard]] bool IsBuildingFonts() const noexcept { return font_worker.joinable(); }
    [[nodiscard]] bool CanClose() const noexcept { return !IsBusy() || locale_worker.joinable(); }
    [[nodiscard]] bool CanDropImport() const noexcept {
        return !inspection_worker.joinable() && !IsBusy() && spread != 3 && !curl.riffle_active;
    }
    [[nodiscard]] bool CanFlip() const noexcept {
        return mode != AppMode::uninstalled && mode != AppMode::busy && !IsBuildingFonts();
    }
    [[nodiscard]] bool IsDirty() const noexcept {
        return !SettingsEqual(draft, saved_settings);
    }

    void MarkPagesDirty() noexcept {
        dirty_p0_left = true;
        dirty_p0_right = true;
        dirty_p1_left = true;
        dirty_p1_right = true;
        dirty_p3 = true;
    }

    void ShowToast(std::wstring msg, std::uint64_t duration_ms = 2600) {
        dirty_p0_left = true;
        toast_text = std::move(msg);
        toast_until_ms = GetTickCount64() + duration_ms;
        if (hwnd) InvalidateRect(hwnd, nullptr, FALSE);
    }

    void RequestRepaint() const noexcept {
        dirty_p0_left = true;
        if (hwnd) InvalidateRect(hwnd, nullptr, FALSE);
    }

    // -------------------------------------------------------------------------
    // Embedded Resource Loading & Private Fonts
    // -------------------------------------------------------------------------
    bool InitStaticAssetsAndFactories() {
        if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, d2d_factory.GetAddressOf()))) {
            return false;
        }
        if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                       reinterpret_cast<IUnknown**>(dw_factory.GetAddressOf())))) {
            return false;
        }

        ComPtr<IWICImagingFactory> wic;
        if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                    IID_PPV_ARGS(&wic)))) return false;
        auto load_rc_img = [&](unsigned int id, bool premul, DecodedImage& dst) {
            std::span<const std::uint8_t> bytes;
            if (LoadModuleRcData(id, bytes)) DecodeWicImage(bytes, premul, dst, wic.Get());
        };
        load_rc_img(IDR_SFH_SP1_LEFT, true, img_sp1_left);
        load_rc_img(IDR_SFH_SP2_LEFT, true, img_sp2_left);
        load_rc_img(IDR_SFH_SP2_RIGHT, true, img_sp2_right);
        load_rc_img(IDR_SFH_LEAF_RIGHT, false, img_leaf_right_straight);
        img_leaf_right_premul = img_leaf_right_straight;
        PremultiplyBgraInPlace(img_leaf_right_premul);
        load_rc_img(IDR_SFH_PREVIEW_RIGHT, true, img_preview_right);

        // Register embedded KingHwaOldSong-GB & CorpSrcWinSong in DirectWrite & GDI
        std::span<const std::uint8_t> font_body_bytes;
        std::span<const std::uint8_t> font_italic_bytes;
        const bool has_body = LoadModuleRcData(IDR_SFH_FONT_BODY, font_body_bytes);
        const bool has_italic = LoadModuleRcData(IDR_SFH_FONT_ITALIC, font_italic_bytes);

        if (has_body) {
            DWORD cnt = 0;
            gdi_font_body_handle = AddFontMemResourceEx(
                const_cast<std::uint8_t*>(font_body_bytes.data()),
                static_cast<DWORD>(font_body_bytes.size()), nullptr, &cnt);
        }
        if (has_italic) {
            DWORD cnt = 0;
            gdi_font_italic_handle = AddFontMemResourceEx(
                const_cast<std::uint8_t*>(font_italic_bytes.data()),
                static_cast<DWORD>(font_italic_bytes.size()), nullptr, &cnt);
        }

        if (SUCCEEDED(dw_factory.As(&dw_factory5)) && has_body && has_italic) {
            if (SUCCEEDED(dw_factory5->CreateInMemoryFontFileLoader(&dw_mem_loader)) &&
                SUCCEEDED(dw_factory5->RegisterFontFileLoader(dw_mem_loader.Get()))) {
                ComPtr<IDWriteFontFile> f_body, f_italic;
                ComPtr<IDWriteFontSetBuilder1> builder;
                if (SUCCEEDED(dw_mem_loader->CreateInMemoryFontFileReference(
                        dw_factory5.Get(), font_body_bytes.data(),
                        static_cast<UINT32>(font_body_bytes.size()), nullptr, &f_body)) &&
                    SUCCEEDED(dw_mem_loader->CreateInMemoryFontFileReference(
                        dw_factory5.Get(), font_italic_bytes.data(),
                        static_cast<UINT32>(font_italic_bytes.size()), nullptr, &f_italic)) &&
                    SUCCEEDED(dw_factory5->CreateFontSetBuilder(&builder))) {
                    builder->AddFontFile(f_body.Get());
                    builder->AddFontFile(f_italic.Get());
                    ComPtr<IDWriteFontSet> fset;
                    if (SUCCEEDED(builder->CreateFontSet(&fset)) &&
                        SUCCEEDED(dw_factory5->CreateFontCollectionFromFontSet(fset.Get(), &dw_font_collection))) {
                        font_body_family = L"KingHwaOldSong-GB";
                        font_italic_family = L"CorpSrcWinSong";
                    }
                }
            }
        }
        return img_sp1_left.valid() && img_sp2_right.valid() && img_leaf_right_premul.valid();
    }

    ComPtr<IDWriteTextFormat> MakeFormat(bool italic_face, float px, bool bold, bool italic_style,
                                         DWRITE_TEXT_ALIGNMENT align = DWRITE_TEXT_ALIGNMENT_LEADING,
                                         DWRITE_PARAGRAPH_ALIGNMENT valign = DWRITE_PARAGRAPH_ALIGNMENT_CENTER,
                                         DWRITE_WORD_WRAPPING wrap = DWRITE_WORD_WRAPPING_NO_WRAP,
                                         bool cache = true) const {
        const auto style = !italic_style ? DWRITE_FONT_STYLE_NORMAL :
            dw_font_collection && (italic_face || draft.language != L"original")
                ? DWRITE_FONT_STYLE_OBLIQUE : DWRITE_FONT_STYLE_ITALIC;
        const FormatKey key{italic_face, px, bold, style, align, valign, wrap};
        if (cache) {
            const auto found = std::ranges::find(text_formats, key, &decltype(text_formats)::value_type::first);
            if (found != text_formats.end()) return found->second;
        }
        ComPtr<IDWriteTextFormat> fmt;
        const wchar_t* family = italic_face ? font_italic_family.c_str() : font_body_family.c_str();
        dw_factory->CreateTextFormat(
            family,
            dw_font_collection.Get(),
            bold ? DWRITE_FONT_WEIGHT_BOLD : DWRITE_FONT_WEIGHT_REGULAR,
            style,
            DWRITE_FONT_STRETCH_NORMAL,
            px,
            L"zh-CN",
            &fmt);
        if (fmt) {
            fmt->SetTextAlignment(align);
            fmt->SetParagraphAlignment(valign);
            fmt->SetWordWrapping(wrap);
            if (cache) {
                if (text_formats.size() == 96) text_formats.clear();
                text_formats.emplace_back(key, fmt);
            }
        }
        return fmt;
    }

    void ApplyBodyEmphasis(IDWriteTextLayout* layout, DWRITE_TEXT_RANGE range, bool zh) const {
        const bool italic = draft.body_italic_style == L"italic";
        layout->SetFontWeight(italic ? DWRITE_FONT_WEIGHT_REGULAR : DWRITE_FONT_WEIGHT_BOLD, range);
        if (italic && zh) {
            layout->SetFontFamilyName(font_italic_family.c_str(), range);
        }
        if (italic || draft.body_italic_style == L"bold_italic") {
            layout->SetFontStyle(zh ? DWRITE_FONT_STYLE_OBLIQUE : DWRITE_FONT_STYLE_ITALIC, range);
        }
    }

    void DrawBodySample(ID2D1RenderTarget* t, const D2D1_RECT_F& r, float px, bool zh) const {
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
        ComPtr<ID2D1SolidColorBrush> ink;
        t->CreateSolidColorBrush(kColBody, &ink);
        if (ink) t->DrawTextLayout(D2D1::Point2F(r.left, r.top), layout.Get(), ink.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
    }

    ComPtr<ID2D1Bitmap> UploadBitmap(const DecodedImage& img) {
        if (!rt || !img.valid()) return nullptr;
        const D2D1_BITMAP_PROPERTIES props = D2D1::BitmapProperties(
            D2D1::PixelFormat(
                DXGI_FORMAT_B8G8R8A8_UNORM,
                img.premultiplied ? D2D1_ALPHA_MODE_PREMULTIPLIED : D2D1_ALPHA_MODE_IGNORE));
        ComPtr<ID2D1Bitmap> bmp;
        rt->CreateBitmap(D2D1::SizeU(img.width, img.height), img.pixels.data(), img.width * 4, props, &bmp);
        return bmp;
    }

    void ReleaseDeviceResources() {
        text_brushes.clear();
        curl_cast_shadow.Reset();
        curl_crease_shadow.Reset();
        curl_highlight.Reset();
        for (auto& page : bmp_spell_pages) page.Reset();
        curl_layer_front.Reset();
        curl_layer_back.Reset();
        glyph_surface.snapshot.Reset();
        ini_surface.snapshot.Reset();
        page_p0_left_rt.Reset();
        page_p0_right_rt.Reset();
        page_p1_left_rt.Reset();
        page_p1_right_rt.Reset();
        page_p3_left_rt.Reset();
        page_p3_right_rt.Reset();
        bmp_sp1_left.Reset();
        bmp_sp2_left.Reset();
        bmp_sp2_right.Reset();
        bmp_leaf_right.Reset();
        bmp_preview_right.Reset();
        bmp_flag_left.Reset();
        bmp_flag_right.Reset();
        bmp_linen_scrap.Reset();
        bmp_canvas_highlight.Reset();
        bmp_stitches.Reset();
        bmp_toggle_track.Reset();
        bmp_gem_blue.Reset();
        bmp_gem_off.Reset();
        bmp_brass_ring.Reset();
        bmp_gold_medallion.Reset();
        bmp_red_seal.Reset();
        bmp_red_seal_hi.Reset();
        bmp_separator.Reset();
        bmp_feathered_map.Reset();
        bmp_mon_uninst.Reset();
        bmp_mon_gal_l.Reset();
        bmp_mon_gal_r.Reset();
        rt.Reset();
    }

    void RefreshTextRenderingParams() {
        ComPtr<IDWriteRenderingParams> base;
        if (FAILED(dw_factory->CreateMonitorRenderingParams(
                MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &base))) return;
        const float contrast = std::max(base->GetEnhancedContrast(), 0.75f);
        dw_factory->CreateCustomRenderingParams(base->GetGamma(), contrast,
            std::max(base->GetClearTypeLevel(), 0.85f), base->GetPixelGeometry(),
            DWRITE_RENDERING_MODE_CLEARTYPE_NATURAL_SYMMETRIC, text_params_cleartype.ReleaseAndGetAddressOf());
        dw_factory->CreateCustomRenderingParams(base->GetGamma(), contrast, 0.0f, base->GetPixelGeometry(),
            DWRITE_RENDERING_MODE_NATURAL_SYMMETRIC, text_params_grayscale.ReleaseAndGetAddressOf());
        if (rt) rt->SetTextRenderingParams(text_params_cleartype.Get());
    }

    bool EnsureDeviceResources() {
        if (rt) return true;
        RECT rc{};
        GetClientRect(hwnd, &rc);
        const UINT w = static_cast<UINT>(std::max<LONG>(1, rc.right - rc.left));
        const UINT h = static_cast<UINT>(std::max<LONG>(1, rc.bottom - rc.top));

        auto props = D2D1::RenderTargetProperties(
            D2D1_RENDER_TARGET_TYPE_DEFAULT,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE),
            96.0f, 96.0f,
            D2D1_RENDER_TARGET_USAGE_GDI_COMPATIBLE);
        auto hwnd_props = D2D1::HwndRenderTargetProperties(hwnd, D2D1::SizeU(w, h), D2D1_PRESENT_OPTIONS_IMMEDIATELY);
        HRESULT hr = d2d_factory->CreateHwndRenderTarget(props, hwnd_props, &rt);
        if (FAILED(hr)) {
            props.usage = D2D1_RENDER_TARGET_USAGE_NONE;
            hr = d2d_factory->CreateHwndRenderTarget(props, hwnd_props, &rt);
        }
        if (FAILED(hr)) {
            props.type = D2D1_RENDER_TARGET_TYPE_SOFTWARE;
            props.usage = D2D1_RENDER_TARGET_USAGE_GDI_COMPATIBLE;
            hr = d2d_factory->CreateHwndRenderTarget(props, hwnd_props, &rt);
        }
        if (FAILED(hr)) return false;
        rt->CreateLayer(&curl_layer_front);
        rt->CreateLayer(&curl_layer_back);
        RefreshTextRenderingParams();
        rt->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_CLEARTYPE);
        rt->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);

        bmp_sp1_left = UploadBitmap(img_sp1_left);
        bmp_sp2_left = UploadBitmap(img_sp2_left);
        bmp_sp2_right = UploadBitmap(img_sp2_right);
        bmp_leaf_right = UploadBitmap(img_leaf_right_premul);
        bmp_preview_right = UploadBitmap(img_preview_right);

        UploadObbBitmaps();

        RecreatePageTargets(w, h);
        return true;
    }

    void RecreatePageTargets(UINT cw, UINT ch) {
        text_brushes.clear();
        const auto page_px = D2D1::SizeU(std::max<UINT32>(1, std::lround(static_cast<double>(cw) * kPageW / kBookW)),
                                         std::max<UINT32>(1, ch));
        const auto page_dip = D2D1::SizeF(kPageW, kPageH);
        const auto page_fmt = D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED);
        for (auto* target : {std::addressof(page_p0_left_rt), std::addressof(page_p0_right_rt), std::addressof(page_p1_left_rt),
                             std::addressof(page_p1_right_rt), std::addressof(page_p3_left_rt),
                             std::addressof(page_p3_right_rt)}) {
            if (SUCCEEDED(rt->CreateCompatibleRenderTarget(&page_dip, &page_px, &page_fmt,
                    D2D1_COMPATIBLE_RENDER_TARGET_OPTIONS_NONE, target->ReleaseAndGetAddressOf()))) {
                (*target)->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
                (*target)->SetTextRenderingParams(text_params_grayscale.Get());
            }
        }
        glyph_surface.snapshot.Reset();
        ini_surface.snapshot.Reset();
        MarkPagesDirty();
    }

    void UploadObbBitmaps() {
        if (!rt) return;
        for (size_t i = 0; i < bmp_spell_pages.size(); ++i)
            bmp_spell_pages[i] = UploadBitmap(obb.spellbook_pages[i]);
        bmp_flag_left = UploadBitmap(obb.flag_left);
        bmp_flag_right = UploadBitmap(obb.flag_right);
        bmp_linen_scrap = UploadBitmap(obb.linen_scrap);
        bmp_canvas_highlight = UploadBitmap(obb.canvas_highlight);
        bmp_stitches = UploadBitmap(obb.stitches);
        bmp_toggle_track = UploadBitmap(obb.toggle_track);
        bmp_gem_blue = UploadBitmap(obb.gem_blue);
        bmp_gem_off = UploadBitmap(obb.gem_off);
        bmp_brass_ring = UploadBitmap(obb.brass_ring);
        bmp_gold_medallion = UploadBitmap(obb.gold_medallion);
        bmp_red_seal = UploadBitmap(obb.red_seal);
        bmp_red_seal_hi = UploadBitmap(obb.red_seal_hi);
        bmp_separator = UploadBitmap(obb.separator);
        bmp_feathered_map = UploadBitmap(obb.feathered_map);
        bmp_mon_uninst = UploadBitmap(page_mon_uninst);
        bmp_mon_gal_l = UploadBitmap(page_mon_gal_l);
        bmp_mon_gal_r = UploadBitmap(page_mon_gal_r);
    }

    // -------------------------------------------------------------------------
    // Install Inspection, Settings Load/Save, & Async Tasks
    // -------------------------------------------------------------------------
    AppMode ReadInstallMode() const {
        sfh::installer::InstallPaths tpaths{
            paths.directory, paths.launcher_path, paths.directory + L"\\SorceryFontHook",
            paths.directory + L"\\backup"
        };
        const auto manifest = sfh::installer::load_install_manifest(tpaths.resource_root);
        if (!manifest.ok) {
            const bool has_orig = GetFileAttributesW(paths.original_game_path.c_str()) != INVALID_FILE_ATTRIBUTES;
            const auto st = sfh::installer::load_install_state(tpaths.backup_root);
            if (has_orig && st.ok && st.state.phase == "committed") {
                return AppMode::installed;
            }
            return AppMode::uninstalled;
        }
        const auto insp = sfh::installer::inspect_installation_fast(tpaths, manifest.manifest);
        if (insp.status == sfh::installer::InstallStatus::installed) return AppMode::installed;
        if (insp.status == sfh::installer::InstallStatus::vanilla) return AppMode::uninstalled;
        const bool has_backup = GetFileAttributesW(tpaths.backup_root.c_str()) != INVALID_FILE_ATTRIBUTES;
        const bool has_orig = GetFileAttributesW(paths.original_game_path.c_str()) != INVALID_FILE_ATTRIBUTES;
        return (has_backup || has_orig) ? AppMode::repair : AppMode::uninstalled;
    }

    void ApplyInstallMode(AppMode inspected) {
        mode = inspected;
        if (mode == AppMode::uninstalled) {
            spread = 0;
            curl.active = false;
            uninstall_confirm = false;
        }
        if (entry_role == EntryRole::uninstall && (mode == AppMode::installed || mode == AppMode::repair)) {
            uninstall_confirm = true;
        }
        MarkPagesDirty();
    }

    void StartInstallInspection() {
        const HWND window = hwnd;
        inspection_worker = std::thread([this, window] {
            AppMode inspected = AppMode::error;
            try {
                inspected = ReadInstallMode();
            } catch (...) {
            }
            if (!shutting_down.load()) PostMessageW(window, kMsgInspectionDone, static_cast<WPARAM>(inspected), 0);
        });
    }

    void LoadSettingsFromDisk() {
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

    void SyncIniTextFromDraft() {
        ini_text = Utf8ToWide(format_manager_settings_snippet(draft));
        if (edit_ini) {
            syncing_edit = true;
            SetWindowTextW(edit_ini, ini_text.c_str());
            syncing_edit = false;
            ini_surface.snapshot.Reset();
        }
    }

    bool SaveDraftSettings(bool show_toast) {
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

    void RevertDraftSettings() {
        draft = saved_settings;
        SyncIniTextFromDraft();
        MarkPagesDirty();
        ShowToast(L"已撤销修改");
        RequestRepaint();
    }

    void ResetDraftToDefaults() {
        std::wstring err;
        load_default_manager_settings(paths.directory, draft, err);
        SyncIniTextFromDraft();
        MarkPagesDirty();
        ShowToast(L"已恢复默认配置");
        RequestRepaint();
    }

    void StartAsyncAssetLoad() {
        if (asset_worker.joinable()) asset_worker.join();
        const std::wstring root = paths.directory;
        const DecodedImage leaf_copy = img_leaf_right_straight;
        const std::uint32_t seed = static_cast<std::uint32_t>(GetTickCount64());
        asset_worker = std::thread([this, root, leaf_copy, seed] {
            ObbAssetBundle loaded;
            const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
            LoadObbAssetBundle(root, loaded);
            for (size_t i = 0; i < loaded.spellbook_pages.size(); ++i) {
                DecodedImage composed;
                ComposeSpellbookLeafPage(leaf_copy, loaded.spellbook_pages[i], i % 2 == 0, composed);
                loaded.spellbook_pages[i] = std::move(composed);
            }

            DecodedImage mon_u, mon_l, mon_r;
            std::size_t idx_u = 0, idx_l = 0, idx_r = 0;
            if (!loaded.monsters.empty()) {
                std::mt19937 local_rng(seed);
                const std::size_t n = loaded.monsters.size();
                idx_u = local_rng() % n;
                idx_l = local_rng() % n;
                idx_r = (n > 1) ? ((idx_l + 1 + (local_rng() % (n - 1))) % n) : 0;

                DecodedImage raw;
                if (LoadMonsterImage(loaded.monsters[idx_u], root, raw)) {
                    ComposeLinearBurnMonsterPage(leaf_copy, raw, false, mon_u);
                }
                if (LoadMonsterImage(loaded.monsters[idx_l], root, raw)) {
                    ComposeLinearBurnMonsterPage(leaf_copy, raw, true, mon_l);
                }
                if (LoadMonsterImage(loaded.monsters[idx_r], root, raw)) {
                    ComposeLinearBurnMonsterPage(leaf_copy, raw, false, mon_r);
                }
            }
            if (SUCCEEDED(com)) CoUninitialize();

            {
                std::lock_guard<std::mutex> lock(worker_mu);
                pending_obb = std::move(loaded);
                pending_mon_uninst = std::move(mon_u);
                pending_mon_gal_l = std::move(mon_l);
                pending_mon_gal_r = std::move(mon_r);
                pending_mon_uninst_idx = idx_u;
                pending_mon_gal_l_idx = idx_l;
                pending_mon_gal_r_idx = idx_r;
            }
            if (!shutting_down.load() && hwnd) PostMessageW(hwnd, kMsgAssetsReady, 0, 0);
        });
    }

    void PrefetchMonster(int slot) {
        auto& prefetch = monster_prefetch[slot];
        if (obb.monsters.empty() || prefetch.worker.joinable()) return;
        const std::size_t n = obb.monsters.size();
        std::size_t next = rng() % n;
        if (slot == 0 && n > 1 && next == mon_uninst_idx) next = (next + 1) % n;
        if (slot != 0 && n > 1 && (next == mon_gal_left_idx || next == mon_gal_right_idx)) {
            const auto current = slot == 1 ? mon_gal_left_idx : mon_gal_right_idx;
            const auto other = slot == 1 ? mon_gal_right_idx : mon_gal_left_idx;
            next = (current + 1) % n;
            if (next == other && n > 2) next = (next + 1) % n;
        }
        const HWND window = hwnd;
        prefetch.index = next;
        prefetch.worker = std::thread([this, window, slot, ref = obb.monsters[next]] {
            SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
            DecodedImage raw, page;
            const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
            try {
                if (LoadMonsterImage(ref, paths.directory, raw))
                    ComposeLinearBurnMonsterPage(img_leaf_right_straight, raw, slot == 1, page);
            } catch (...) {
            }
            if (SUCCEEDED(com)) CoUninitialize();
            monster_prefetch[slot].page = std::move(page);
            if (!shutting_down.load()) PostMessageW(window, kMsgMonsterReady, static_cast<WPARAM>(slot), 0);
        });
    }

    void ShuffleMonster(int slot) {
        if (obb.monsters.empty()) return;
        auto& prefetch = monster_prefetch[slot];
        prefetch.requested = true;
        if (prefetch.worker.joinable()) return;
        if (prefetch.page.valid()) ShowPrefetchedMonster(slot);
        else PrefetchMonster(slot);
    }

    void CompleteMonsterPrefetch(int slot) {
        auto& prefetch = monster_prefetch[slot];
        if (!prefetch.worker.joinable()) return;
        prefetch.worker.join();
        if (prefetch.requested) ShowPrefetchedMonster(slot);
    }

    void ShowPrefetchedMonster(int slot) {
        auto& prefetch = monster_prefetch[slot];
        prefetch.requested = false;
        if (!prefetch.page.valid()) return;
        const auto other = slot == 1 ? mon_gal_right_idx : mon_gal_left_idx;
        if (slot != 0 && obb.monsters.size() > 2 && prefetch.index == other) {
            prefetch.page = {};
            ShuffleMonster(slot);
            return;
        }
        if (slot == 0) {
            mon_uninst_idx = prefetch.index;
            page_mon_uninst = std::exchange(prefetch.page, {});
            bmp_mon_uninst = UploadBitmap(page_mon_uninst);
            dirty_p0_right = true;
        } else if (slot == 1) {
            mon_gal_left_idx = prefetch.index;
            page_mon_gal_l = std::exchange(prefetch.page, {});
            bmp_mon_gal_l = UploadBitmap(page_mon_gal_l);
        } else {
            mon_gal_right_idx = prefetch.index;
            page_mon_gal_r = std::exchange(prefetch.page, {});
            bmp_mon_gal_r = UploadBitmap(page_mon_gal_r);
        }
        RequestRepaint();
        PrefetchMonster(slot);
    }

    void StartGlyphCheck(bool scan_all_pack) {
        if (glyph_worker.joinable()) return;
        glyph_summary = L"正在检测…";
        dirty_p1_right = true;
        RequestRepaint();

        std::optional<std::wstring> input;
        if (!scan_all_pack) input = glyph_input_text;
        const fs::path root(paths.directory);
        glyph_worker = std::thread([this, root, input = std::move(input)] {
            std::wstring report = DiagnoseGlyphs(root, input);
            {
                std::lock_guard<std::mutex> lock(worker_mu);
                pending_glyph_report = std::move(report);
            }
            if (!shutting_down.load() && hwnd) PostMessageW(hwnd, kMsgGlyphDone, 0, 0);
        });
    }

    void RefreshFontPreview() {
        const auto& file = custom_fonts.sources[custom_fonts.focus];
        if (font_preview_path != file) {
            font_preview_path = file;
            font_preview_collection.Reset();
            font_preview_family.clear();
        }
        const auto cached = std::ranges::find(font_previews, file, &FontPreview::path);
        if (cached != font_previews.end()) {
            font_preview_collection = cached->collection;
            font_preview_family = cached->family;
        } else if (!file.empty() && !font_preview_worker.joinable()) {
            const HWND window = hwnd;
            font_preview_worker = std::thread([this, window, file] {
                FontPreview preview{file, {}, {}};
                try {
                    LoadCustomFontPreview(dw_factory5.Get(), dw_mem_loader.Get(), file,
                                          preview.collection, preview.family);
                } catch (...) {
                }
                {
                    std::lock_guard lock(worker_mu);
                    pending_font_preview = std::move(preview);
                }
                if (!shutting_down.load()) PostMessageW(window, kMsgFontPreviewReady, 0, 0);
            });
        }
        dirty_p3 = true;
        RequestRepaint();
    }

    void FlipFontSpread(bool open) {
        if (!CanFlip() || curl.animating || spread != (open ? 1 : 3)) return;
        HideAllEdits();
        if (open && !font_view_initialized) {
            custom_fonts.bitmap = draft.font_rendering == L"bitmap";
            font_view_initialized = true;
        }
        hover_hit = HitId::none;
        curl.StartRiffleFine(spread, open ? 3 : 1, 5, open, MonotonicNowMs());
        RefreshFontPreview();
    }

    void SetFontBuildFailure(std::wstring status, std::wstring error, std::exception_ptr exception = {}) {
        font_build_status = std::move(status);
        font_build_error = std::move(error);
        if (exception) {
            try {
                std::rethrow_exception(exception);
            } catch (const std::exception& e) {
                font_build_error = Utf8ToWide(e.what());
            } catch (...) {
                font_build_error = L"构建过程中发生未知异常";
            }
        }
        if (font_build_error.empty()) font_build_error = font_build_status;
    }

    void StartFontBuild() {
        if (IsBuildingFonts()) return;
        if (GameMayBeRunning()) {
            ShowToast(L"请先退出正在运行的游戏");
            return;
        }
        try {
            auto assignments = custom_fonts.Assignments();
            if (assignments.empty()) return;
            const fs::path root(paths.directory);
            const auto mirror_url = draft.update_mirror_url;
            const bool bitmap = custom_fonts.bitmap;
            cancel_font_build.store(false);
            font_build_progress = pending_font_progress = 0;
            font_build_status = pending_font_status = L"正在准备构建…";
            font_build_error.clear();
            pending_font_ok = false;
            pending_font_error.clear();
            pending_font_exception = nullptr;
            font_worker = std::thread([this, root, mirror_url, bitmap, assignments = std::move(assignments)]() noexcept {
                try {
                    const auto progress = [this](int pct, const std::wstring& status) {
                        {
                            std::lock_guard lock(worker_mu);
                            if (pending_font_progress == pct && pending_font_status == status) return;
                            pending_font_progress = pct;
                            pending_font_status = status;
                        }
                        if (!shutting_down.load()) PostMessageW(hwnd, kMsgFontProgress, 0, 0);
                    };
                    pending_font_ok = RunFontBuilderBatch(root, mirror_url, assignments, bitmap, cancel_font_build,
                                                          progress, pending_font_error);
                    pending_font_deployed = static_cast<int>(assignments.size());
                } catch (...) {
                    pending_font_exception = std::current_exception();
                }
                if (!shutting_down.load()) PostMessageW(hwnd, kMsgFontDone, 0, 0);
            });
        } catch (...) {
            SetFontBuildFailure(L"无法启动字体构建", {}, std::current_exception());
        }
        dirty_p3 = true;
        RequestRepaint();
    }

    void StopFontWorker() {
        cancel_font_build.store(true);
        if (font_worker.joinable()) font_worker.join();
    }

    static void StageCallback(void* ctx, const wchar_t* text) {
        auto* app = static_cast<SpellbookApp*>(ctx);
        if (!app || app->shutting_down.load() || !app->hwnd) return;
        {
            std::lock_guard<std::mutex> lock(app->worker_mu);
            app->pending_stage_msg = text ? text : L"";
        }
        PostMessageW(app->hwnd, kMsgStage, 0, 0);
    }

    void StartInstallOrUninstall(EntryRole op_role, bool from_import = false) {
        if (inspection_worker.joinable() || IsBusy() || op_worker.joinable()) return;
        HideAllEdits();
        locale_offer.reset();
        pre_busy_mode = mode;
        mode = AppMode::busy;
        spread = 0;
        curl.active = false;
        uninstall_confirm = false;
        busy_stage_text = (op_role == EntryRole::uninstall) ? L"正在准备卸载…" : L"正在准备…";
        busy_progress = locale_update_version.empty() ? 0.14f : 0.75f;
        error_title.clear();
        error_detail.clear();
        MarkPagesDirty();
        RequestRepaint();

        op_worker = std::thread([this, op_role, from_import] {
            std::wstring err;
            bool ok = false;
            try {
                ok = operation(paths, op_role, StageCallback, this, err);
            } catch (const std::exception& ex) {
                const std::string s = ex.what();
                err = Utf8ToWide(s);
                ok = false;
            }
            {
                std::lock_guard<std::mutex> lock(worker_mu);
                pending_op_ok = ok;
                pending_op_role = op_role;
                pending_op_from_import = from_import;
                pending_op_error = std::move(err);
            }
            if (!shutting_down.load() && hwnd) PostMessageW(hwnd, kMsgOpDone, 0, 0);
        });
    }

    void StartPackImport(const std::wstring& source_path) {
        if (inspection_worker.joinable() || IsBusy() || import_worker.joinable() || source_path.empty()) return;
        HideAllEdits();
        locale_offer.reset();
        pre_busy_mode = mode;
        mode = AppMode::busy;
        spread = 0;
        curl.active = false;
        busy_stage_text = L"正在校验并导入汉化包…";
        busy_progress = locale_update_version.empty() ? 0.35f : 0.75f;
        error_title.clear();
        error_detail.clear();
        MarkPagesDirty();
        RequestRepaint();

        const fs::path root(paths.directory);
        const fs::path src(source_path);
        import_worker = std::thread([this, root, src] {
            auto res = ImportLocalizationPack(root, src);
            {
                std::lock_guard<std::mutex> lock(worker_mu);
                pending_import_result = std::move(res);
            }
            if (!shutting_down.load() && hwnd) PostMessageW(hwnd, kMsgImportDone, 0, 0);
        });
    }

    void StopLocaleWorker() {
        cancel_locale_update.store(true);
        if (locale_worker.joinable()) locale_worker.join();
    }

    void RemoveLocaleUpdateZip() {
        if (!locale_update_zip.empty()) {
            DeleteFileW(locale_update_zip.c_str());
            locale_update_zip.clear();
        }
    }

    void StartLocaleUpdate() {
        if (IsBusy() || locale_worker.joinable()) return;
        const bool downloading = locale_offer.has_value();
        if (downloading && GameMayBeRunning()) {
            ShowToast(L"请先退出正在运行的游戏");
            return;
        }

        const fs::path root(paths.directory);
        const auto mirror_url = draft.update_mirror_url;
        if (downloading) {
            locale_update_zip = root / (L".sfh-locale-" + std::to_wstring(GetCurrentProcessId()) + L"-" +
                                       std::to_wstring(GetTickCount64()) + L".zip");
        }
        HideAllEdits();
        pre_busy_mode = mode;
        mode = AppMode::busy;
        uninstall_confirm = false;
        busy_stage_text = downloading ? L"正在下载并校验译文…" : L"正在检查译文更新…";
        busy_progress = 0.0f;
        cancel_locale_update.store(false);
        locale_download_progress.store(0.0f);
        RequestRepaint();

        auto offer = std::exchange(locale_offer, std::nullopt);
        locale_worker = std::thread([this, root, mirror_url, offer = std::move(offer), zip = locale_update_zip]() mutable {
            LocaleUpdateInfo result;
            try {
                if (offer) {
                    result = std::move(*offer);
                    const auto progress = [this](double fraction) {
                        locale_download_progress.store(0.75f * static_cast<float>(fraction));
                    };
                    if (!DownloadLocaleUpdate(result, zip, progress, &cancel_locale_update, result.error)) {
                        result.status = LocaleUpdateStatus::error;
                    }
                } else {
                    result = CheckLocaleUpdate(root, mirror_url, &cancel_locale_update);
                }
            } catch (const std::exception& ex) {
                result.status = LocaleUpdateStatus::error;
                result.error = Utf8ToWide(ex.what());
            }
            pending_locale_update = std::move(result);
            if (!shutting_down.load()) PostMessageW(hwnd, kMsgLocaleUpdateDone, 0, 0);
        });
    }

    void LaunchGame() {
        if (IsBusy() || IsBuildingFonts()) return;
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

    void CopyDiagnostics() {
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

    // -------------------------------------------------------------------------
    // Native editors and their matching offscreen views on the settings page.
    // -------------------------------------------------------------------------
    void EnsureEditControlsCreated() {
        if (edit_glyph && edit_ini) return;
        const HINSTANCE inst = GetModuleHandleW(nullptr);
        edit_glyph = CreateWindowExW(
            0, L"EDIT", glyph_input_text.c_str(),
            WS_CHILD | ES_MULTILINE | ES_WANTRETURN | ES_AUTOVSCROLL,
            0, 0, 10, 10, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kEditGlyphId)), inst, nullptr);
        edit_ini = CreateWindowExW(
            0, L"EDIT", ini_text.c_str(),
            WS_CHILD | ES_MULTILINE | ES_WANTRETURN | ES_AUTOVSCROLL,
            0, 0, 10, 10, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kEditIniId)), inst, nullptr);
        SendMessageW(edit_glyph, EM_SETLIMITTEXT, 65536, 0);
        SendMessageW(edit_ini, EM_SETLIMITTEXT, 8192, 0);

        SetWindowLongPtrW(edit_glyph, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
        SetWindowLongPtrW(edit_ini, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
        orig_glyph_edit_proc = reinterpret_cast<WNDPROC>(
            SetWindowLongPtrW(edit_glyph, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(EditSubclassProc)));
        orig_ini_edit_proc = reinterpret_cast<WNDPROC>(
            SetWindowLongPtrW(edit_ini, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(EditSubclassProc)));
    }

    EditSurface& SurfaceFor(HWND ed) noexcept {
        return ed == edit_glyph ? glyph_surface : ini_surface;
    }

    static BITMAPINFO EditBitmapInfo(int w, int h) noexcept {
        BITMAPINFO info{};
        info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        info.bmiHeader.biWidth = w;
        info.bmiHeader.biHeight = -h;
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        info.bmiHeader.biCompression = BI_RGB;
        return info;
    }

    void PrepareEditSurface(HWND ed, RectF box, float px, bool highlight) {
        if (!ed) return;
        RECT rc{};
        GetClientRect(hwnd, &rc);
        const float sx = static_cast<float>(std::max(1L, rc.right)) / kBookW;
        const float sy = static_cast<float>(std::max(1L, rc.bottom)) / kBookH;
        const int font_h = -std::max(1, static_cast<int>(std::lround(px * sy)));
        auto& surface = SurfaceFor(ed);
        if (font_h != surface.font_height) {
            const auto font = CreateFontW(font_h, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                                          DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                          CLEARTYPE_NATURAL_QUALITY, DEFAULT_PITCH | FF_ROMAN, font_body_family.c_str());
            if (font) {
                SendMessageW(ed, WM_SETFONT, reinterpret_cast<WPARAM>(font), FALSE);
                if (surface.font) DeleteObject(surface.font);
                surface.font = font;
                surface.font_height = font_h;
            }
        }

        const RECT bounds{std::lround((kSpineX + box.l + 12.0f) * sx), std::lround((box.t + 10.0f) * sy),
                          std::lround((kSpineX + box.r - 12.0f) * sx), std::lround((box.b - 10.0f) * sy)};
        const bool moved = !EqualRect(&bounds, &surface.pixels);
        if (!moved && surface.paper && surface.highlighted == highlight) return;
        surface.snapshot.Reset();
        surface.pixels = bounds;
        surface.highlighted = highlight;
        const int w = std::max(1L, bounds.right - bounds.left);
        const int h = std::max(1L, bounds.bottom - bounds.top);
        if (surface.paper) DeleteObject(surface.paper);
        surface.paper = nullptr;
        const auto info = EditBitmapInfo(w, h);
        void* bits = nullptr;
        if (const auto crop = CreateDIBSection(nullptr, &info, DIB_RGB_COLORS, &bits, nullptr, 0)) {
            auto* output = static_cast<std::uint8_t*>(bits);
            const auto& leaf = img_leaf_right_straight;
            const bool has_leaf = leaf.valid();
            for (int y = 0; y < h; ++y) {
                const float v = (bounds.top + y + 0.5f) / (sy * kPageH);
                const auto row = std::min(static_cast<UINT>(std::max(0.0f, v) * leaf.height),
                                          has_leaf ? leaf.height - 1 : 0);
                for (int x = 0; x < w; ++x, output += 4) {
                    const float u = ((bounds.left + x + 0.5f) / sx - kSpineX) / kPageW;
                    const auto col = std::min(static_cast<UINT>(std::max(0.0f, u) * leaf.width),
                                              has_leaf ? leaf.width - 1 : 0);
                    const auto* src = has_leaf ? &leaf.pixels[(static_cast<size_t>(row) * leaf.width + col) * 4]
                                               : nullptr;
                    constexpr std::uint8_t parchment[]{0xB8, 0xD0, 0xDC};
                    constexpr std::uint8_t cream[]{0xE6, 0xF8, 0xFF};
                    for (int c = 0; c < 3; ++c) {
                        const float base = src ? src[c] : parchment[c];
                        output[c] = static_cast<std::uint8_t>(highlight ? base + (cream[c] - base) * 0.22f
                                                                         : base * 0.96f + parchment[c] * 0.04f);
                    }
                    output[3] = 255;
                }
            }
            surface.paper = CreatePatternBrush(crop);
            DeleteObject(crop);
        }
        if (!surface.paper) surface.paper = CreateSolidBrush(RGB(0xDC, 0xD0, 0xB8));
        if (moved) MoveWindow(ed, bounds.left, bounds.top, w, h, FALSE);
        SendMessageW(ed, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, 0);
        InvalidateRect(ed, nullptr, TRUE);
    }

    void ShowGlyphEdit() {
        EnsureEditControlsCreated();
        HideIniEdit();
        if (!edit_glyph || IsWindowVisible(edit_glyph)) return;
        PrepareEditSurface(edit_glyph, kGlyphBox, 19.5f, true);
        ShowWindow(edit_glyph, SW_SHOW);
        SetFocus(edit_glyph);
        dirty_p1_right = true;
        RequestRepaint();
    }

    void ShowIniEdit() {
        EnsureEditControlsCreated();
        HideGlyphEdit();
        if (!edit_ini || IsWindowVisible(edit_ini)) return;
        PrepareEditSurface(edit_ini, kIniBox, 16.5f, true);
        ShowWindow(edit_ini, SW_SHOW);
        SetFocus(edit_ini);
        dirty_p1_right = true;
        RequestRepaint();
    }

    void PullGlyphEditBox(bool trigger_scan) {
        if (!edit_glyph) return;
        const int len = GetWindowTextLengthW(edit_glyph);
        std::wstring txt(static_cast<std::size_t>(std::max(0, len)) + 1, L'\0');
        const int got = GetWindowTextW(edit_glyph, txt.data(), len + 1);
        txt.resize(static_cast<std::size_t>(std::max(0, got)));
        if (txt != glyph_input_text) {
            glyph_edit_changed = true;
            glyph_surface.snapshot.Reset();
        }
        glyph_input_text = std::move(txt);
        dirty_p1_right = true;
        if (trigger_scan && std::exchange(glyph_edit_changed, false)) {
            if (glyph_worker.joinable()) refresh_glyph_after_scan = true;
            else StartGlyphCheck(false);
        }
    }

    void PullIniEditBox(bool sync_controls) {
        if (!edit_ini) return;
        const int len = GetWindowTextLengthW(edit_ini);
        std::wstring txt(static_cast<std::size_t>(std::max(0, len)) + 1, L'\0');
        const int got = GetWindowTextW(edit_ini, txt.data(), len + 1);
        txt.resize(static_cast<std::size_t>(std::max(0, got)));
        if (txt != ini_text) ini_surface.snapshot.Reset();
        ini_text = std::move(txt);
        if (sync_controls) {
            ManagerSettings candidate = draft;
            std::wstring err;
            if (parse_manager_settings_snippet(WideToUtf8(ini_text), candidate, err)) {
                draft = candidate;
                dirty_p0_right = true;
                dirty_p1_left = true;
            }
        }
        dirty_p1_right = true;
    }

    void HideGlyphEdit() {
        if (edit_glyph && IsWindowVisible(edit_glyph)) {
            PullGlyphEditBox(true);
            ShowWindow(edit_glyph, SW_HIDE);
            dirty_p1_right = true;
            RequestRepaint();
        }
    }

    void HideIniEdit() {
        if (edit_ini && IsWindowVisible(edit_ini)) {
            PullIniEditBox(true);
            ShowWindow(edit_ini, SW_HIDE);
            dirty_p1_right = true;
            RequestRepaint();
        }
    }

    void HideAllEdits() {
        HideGlyphEdit();
        HideIniEdit();
    }

    static LRESULT CALLBACK EditSubclassProc(HWND ed, UINT msg, WPARAM wp, LPARAM lp) {
        auto* app = reinterpret_cast<SpellbookApp*>(GetWindowLongPtrW(ed, GWLP_USERDATA));
        const WNDPROC orig = (app && ed == app->edit_glyph) ? app->orig_glyph_edit_proc
                                                            : (app ? app->orig_ini_edit_proc : DefWindowProcW);
        if (msg == WM_KEYDOWN && wp == VK_ESCAPE && app) {
            app->HideAllEdits();
            SetFocus(app->hwnd);
            return 0;
        }
        if (msg == WM_ERASEBKGND && app) {
            RECT area{};
            GetClientRect(ed, &area);
            const auto dc = reinterpret_cast<HDC>(wp);
            SetBrushOrgEx(dc, 0, 0, nullptr);
            if (const auto paper = app->SurfaceFor(ed).paper) FillRect(dc, &area, paper);
            return 1;
        }
        if (msg == WM_MOUSEWHEEL) {
            SendMessageW(ed, EM_LINESCROLL, 0, -3 * GET_WHEEL_DELTA_WPARAM(wp) / WHEEL_DELTA);
            return 0;
        }
        const auto result = CallWindowProcW(orig, ed, msg, wp, lp);
        if (msg == WM_CHAR || msg == WM_KEYDOWN || msg == WM_VSCROLL || msg == EM_LINESCROLL ||
            msg == WM_PASTE || msg == WM_CUT || msg == WM_UNDO || (msg == WM_MOUSEMOVE && (wp & MK_LBUTTON))) {
            InvalidateRect(ed, nullptr, TRUE);
        }
        return result;
    }

    // -------------------------------------------------------------------------
    // Direct2D Drawing Helpers
    // -------------------------------------------------------------------------
#ifdef DrawText
#undef DrawText
#endif

    ID2D1SolidColorBrush* SolidBrush(ID2D1RenderTarget* target, D2D1_COLOR_F color) const {
        auto found = std::ranges::find(text_brushes, target, &decltype(text_brushes)::value_type::first);
        if (found == text_brushes.end()) {
            ComPtr<ID2D1SolidColorBrush> brush;
            if (FAILED(target->CreateSolidColorBrush(color, &brush))) return nullptr;
            text_brushes.emplace_back(target, std::move(brush));
            found = std::prev(text_brushes.end());
        }
        auto* brush = found->second.Get();
        brush->SetColor(color);
        return brush;
    }

    void DrawTextLine(ID2D1RenderTarget* target, const std::wstring& text, IDWriteTextFormat* fmt,
                      const D2D1_RECT_F& rect, D2D1_COLOR_F color, bool emboss_light = false) const {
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

    void DrawSeparator(ID2D1RenderTarget* target, float x, float y, float w, float h = 3.0f) const {
        if (bmp_separator) {
            target->DrawBitmap(bmp_separator.Get(), D2D1::RectF(x, y, x + w, y + h), 0.42f);
        } else {
            ComPtr<ID2D1SolidColorBrush> br;
            target->CreateSolidColorBrush(D2D1::ColorF(0x483824, 0.24f), &br);
            if (br) target->FillRectangle(D2D1::RectF(x, y, x + w, y + 1.5f), br.Get());
        }
    }

    void DrawSectionDivider(ID2D1RenderTarget* t, float x, float y, float w) const {
        if (bmp_stitches) {
            t->DrawBitmap(bmp_stitches.Get(), D2D1::RectF(x, y - 3.0f, x + w, y + 3.0f), 0.55f);
        } else {
            DrawSeparator(t, x, y, w);
        }
    }

    void DrawSegment(ID2D1RenderTarget* t, RectF box, const wchar_t* text, IDWriteTextFormat* fmt,
                     bool selected, bool hovered = false) const {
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

    void DrawBookFrame(ID2D1RenderTarget* t, RectF box, bool focused = false) const {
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

    void DrawIdleEditor(ID2D1RenderTarget* t, HWND ed, RectF box, float px, bool draw_snapshot) {
        if (!ed) return;
        const bool focused = IsWindowVisible(ed);
        PrepareEditSurface(ed, box, px, focused);
        DrawBookFrame(t, box, focused);
        auto& surface = SurfaceFor(ed);
        if (focused) return;

        if (!surface.snapshot) {
            const auto& bounds = surface.pixels;
            const int w = std::max(1L, bounds.right - bounds.left);
            const int h = std::max(1L, bounds.bottom - bounds.top);
            const HDC dc = CreateCompatibleDC(nullptr);
            if (!dc) return;
            const auto info = EditBitmapInfo(w, h);
            void* bits = nullptr;
            if (const auto dib = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &bits, nullptr, 0)) {
                const auto old = SelectObject(dc, dib);
                const RECT area{0, 0, w, h};
                if (surface.paper) FillRect(dc, &area, surface.paper);
                SendMessageW(ed, WM_PRINTCLIENT, reinterpret_cast<WPARAM>(dc), PRF_CLIENT);
                GdiFlush();
                const auto props = D2D1::BitmapProperties(
                    D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE), 96.0f, 96.0f);
                rt->CreateBitmap(D2D1::SizeU(w, h), bits, w * 4, props, &surface.snapshot);
                SelectObject(dc, old);
                DeleteObject(dib);
            }
            DeleteDC(dc);
        }
        if (draw_snapshot && surface.snapshot) {
            t->DrawBitmap(surface.snapshot.Get(), D2D1::RectF(box.l + 12.0f, box.t + 10.0f, box.r - 12.0f, box.b - 10.0f));
        }
    }

    void DrawSoftDiffusedShadow(ID2D1RenderTarget* target, const D2D1_RECT_F& r, float radius, float peak_alpha) const {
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

    void DrawTornPaperScrap(ID2D1RenderTarget* target, const D2D1_RECT_F& r) const {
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

    // -------------------------------------------------------------------------
    // Page 0 Right (Unified 683x1024 Target — Preview + Sliders OR Monster)
    // -------------------------------------------------------------------------
    void RenderPage0RightIfNeeded() {
        if (!dirty_p0_right || !page_p0_right_rt) return;
        dirty_p0_right = false;
        auto* t = page_p0_right_rt.Get();
        t->BeginDraw();
        t->SetTransform(D2D1::Matrix3x2F::Identity());
        t->Clear(D2D1::ColorF(0, 0, 0, 0));
        DrawPage0RightContent(t);
        t->EndDraw();
    }

    void DrawPage0RightContent(ID2D1RenderTarget* t) {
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

    // -------------------------------------------------------------------------
    // Page 1 Left (Unified 683x1024 Target — Settings & Quick Actions)
    // -------------------------------------------------------------------------
    void RenderPage1LeftIfNeeded() {
        if (!dirty_p1_left || !page_p1_left_rt) return;
        dirty_p1_left = false;
        auto* t = page_p1_left_rt.Get();
        t->BeginDraw();
        t->SetTransform(D2D1::Matrix3x2F::Identity());
        t->Clear(D2D1::ColorF(0, 0, 0, 0));
        DrawPage1LeftContent(t);
        t->EndDraw();
    }

    void DrawPage1LeftContent(ID2D1RenderTarget* t) {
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

        struct Segment { const wchar_t* text; float width; HitId id; };
        auto draw_seg = [&](const wchar_t* label, std::initializer_list<Segment> segments, std::size_t active, float ry) {
            const float y = H * ry;
            DrawTextLine(t, label, fmt_lbl.Get(), D2D1::RectF(W * 0.195f, y - 18.0f, W * 0.60f, y + 18.0f), kColInk);
            const float bh = 36.0f;
            float total_w = 0.0f;
            for (const auto& segment : segments) total_w += segment.width;
            const float x0 = W * 0.852f - total_w;
            const float y0 = y - bh * 0.5f;

            std::size_t index = 0;
            float x = x0;
            for (const auto& segment : segments) {
                DrawSegment(t, {x, y0, x + segment.width, y0 + bh}, segment.text, fmt_opt.Get(),
                            index++ == active, hover_hit == segment.id);
                x += segment.width;
            }
        };

        draw_seg(L"字体渲染", {{L"SDF", 78.0f, HitId::p1_render_sdf}, {L"位图", 78.0f, HitId::p1_render_bitmap}},
                 draft.font_rendering == L"bitmap", kPage1RenderingY);
        const std::size_t body_style = draft.body_italic_style == L"italic" ? 2 : draft.body_italic_style == L"bold_italic" ? 1 : 0;
        draw_seg(L"正文强调", {{L"粗体", 66.0f, HitId::p1_body_bold}, {L"粗斜", 66.0f, HitId::p1_body_bold_italic},
                               {L"斜体", 66.0f, HitId::p1_body_italic}}, body_style, kPage1BodyStyleY);
        draw_seg(L"游戏语言", {{L"中文", 80.0f, HitId::p1_lang_zh}, {L"English", 92.0f, HitId::p1_lang_en}},
                 draft.language == L"original", kPage1LanguageY);
        DrawSectionDivider(t, W * 0.20f, H * 0.375f, W * 0.65f);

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
        draw_switch(L"动态模板句", draft.dynamic_sentence_layout.value_or(true), kPage1DynamicY);
        DrawSectionDivider(t, W * 0.20f, H * 0.576f, W * 0.65f);

        // Diagnostic & Folder Menu Links (pure text-brightness hover highlight!)
        auto fmt_link = MakeFormat(false, 24.5f, true, false, DWRITE_TEXT_ALIGNMENT_CENTER);
        for (const auto& lk : kPage1Links) {
            const float y = H * lk.y;
            DrawTextLine(t, lk.text, fmt_link.Get(),
                         D2D1::RectF(W * 0.20f, y - 22.0f, W * 0.85f, y + 22.0f),
                         hover_hit == lk.id ? kColMenuBlueHi : kColMenuBlue, true);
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

    // -------------------------------------------------------------------------
    // Page 1 Right (Unified 683x1024 Target — 缺字检测 & 配置编辑)
    // -------------------------------------------------------------------------
    void RenderPage1RightIfNeeded() {
        if (!dirty_p1_right || !page_p1_right_rt) return;
        dirty_p1_right = false;
        auto* t = page_p1_right_rt.Get();
        t->BeginDraw();
        t->SetTransform(D2D1::Matrix3x2F::Identity());
        t->Clear(D2D1::ColorF(0, 0, 0, 0));
        DrawPage1RightContent(t, true);
        t->EndDraw();
    }

    void DrawPage1RightContent(ID2D1RenderTarget* t, bool draw_edit_snapshots_in_book_space) {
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
        EnsureEditControlsCreated();
        DrawIdleEditor(t, edit_glyph, kGlyphBox, 19.5f, draw_edit_snapshots_in_book_space);
        auto fmt_sum = MakeFormat(false, 19.5f, true, false, DWRITE_TEXT_ALIGNMENT_LEADING);
        DrawTextLine(t, glyph_summary, fmt_sum.Get(), kGlyphSummary.d2d(), kColInk);
        DrawSectionDivider(t, kToolsX, 490.0f, kToolsW);

        DrawTextLine(t, L"配置编辑", fmt_sec.Get(), kIniTitle.d2d(), kColCrimson);
        DrawTextLine(t, L"恢复默认", fmt_rbtn.Get(), kIniTitle.d2d(),
                     hover_hit == HitId::p1_ini_reset ? kColInk2Hi : kColInk2);
        DrawIdleEditor(t, edit_ini, kIniBox, 16.5f, draw_edit_snapshots_in_book_space);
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

    void RenderFontSpreadIfNeeded() {
        if (!dirty_p3 || !page_p3_left_rt || !page_p3_right_rt) return;
        dirty_p3 = false;
        page_p3_left_rt->BeginDraw();
        page_p3_left_rt->SetTransform(D2D1::Matrix3x2F::Identity());
        page_p3_left_rt->Clear(D2D1::ColorF(0, 0, 0, 0));
        DrawPage3LeftContent(page_p3_left_rt.Get());
        page_p3_left_rt->EndDraw();
        page_p3_right_rt->BeginDraw();
        page_p3_right_rt->SetTransform(D2D1::Matrix3x2F::Identity());
        page_p3_right_rt->Clear(D2D1::ColorF(0, 0, 0, 0));
        DrawPage3RightContent(page_p3_right_rt.Get());
        page_p3_right_rt->EndDraw();
    }

    void DrawPage3LeftContent(ID2D1RenderTarget* left) {
        D2D1_MATRIX_3X2_F base_xf{};
        left->GetTransform(&base_xf);
        const bool building = IsBuildingFonts();
        const auto placed = std::count_if(custom_fonts.sources.begin(), custom_fonts.sources.end(),
                                          [](const auto& file) { return !file.empty(); });
        auto centered_heading = MakeFormat(false, 25.0f, true, false, DWRITE_TEXT_ALIGNMENT_CENTER);
        auto group_fmt = MakeFormat(false, 19.5f, true, false);
        auto variant_fmt = MakeFormat(false, 17.5f, true, false);
        auto ellipsis = FontFilenameFormat();
        left->SetTransform(D2D1::Matrix3x2F::Scale(-1.0f, 1.0f) * D2D1::Matrix3x2F::Translation(kPageW, 0.0f) * base_xf);
        if (bmp_leaf_right) left->DrawBitmap(bmp_leaf_right.Get(), D2D1::RectF(0, 0, kPageW, kPageH));
        left->SetTransform(base_xf);

        DrawFontLink(left, kFontBack, L"← 返回设置", HitId::font_back, !building);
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
        draw_preset(kFontPresets[0], L"正文", HitId::font_preset_body, !building);
        draw_preset(kFontPresets[1], L"界面", HitId::font_preset_ui, !building);
        draw_preset(kFontPresets[2], L"选项", HitId::font_preset_choices, !building);
        draw_preset(kFontPresets[3], L"全部", HitId::font_preset_all, !building);
        draw_preset(kFontPresets[4], L"清空", HitId::font_clear_all, !building && placed != 0, true);
        DrawSectionDivider(left, kFontLeft, 216.0f, kFontRight - kFontLeft);

        ComPtr<ID2D1SolidColorBrush> accent;
        left->CreateSolidColorBrush(D2D1::ColorF(0xB89352, 0.55f), &accent);
        for (const auto& group : kFontGroups) {
            const auto first_row = FontRowBounds(group.first);
            const auto last_row = FontRowBounds(group.first + group.count - 1);
            const bool group_focused = custom_fonts.focus >= group.first &&
                                       custom_fonts.focus < group.first + group.count;
            DrawTextLine(left, group.title, group_fmt.Get(),
                         D2D1::RectF(kFontLeft + 2.0f, first_row.t, kFontLeft + kFontGroupRailW, first_row.b),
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
                const auto& file = custom_fonts.sources[i];
                const bool focused = i == custom_fonts.focus;
                const D2D1_RECT_F track = D2D1::RectF(kFontRowTrackX, row.t + 2.0f, kFontRight, row.b - 2.0f);
                if (focused) {
                    if (bmp_canvas_highlight) left->DrawBitmap(bmp_canvas_highlight.Get(), track, 0.22f);
                    if (accent) {
                        accent->SetColor(kColMenuBlue);
                        left->FillRectangle(D2D1::RectF(kFontRowTrackX, row.t + 10.0f, kFontRowTrackX + 2.5f, row.b - 10.0f), accent.Get());
                    }
                }
                if (kFontVariantLabels[i][0] != L'\0') {
                    DrawTextLine(left, kFontVariantLabels[i], variant_fmt.Get(),
                                 D2D1::RectF(kFontRowTrackX + 10.0f, row.t, kFontFileX - 6.0f, row.b),
                                 focused ? kColMenuBlue : kColInk2);
                }
                DrawTextLine(left, file.empty() ? L"保持原状" : file.filename().wstring(), ellipsis.Get(),
                             D2D1::RectF(kFontFileX, row.t, kFontChooseX - 6.0f, row.b),
                             file.empty() ? kColSubtle : kColMenuBlue);
                const auto pick_id = focused ? HitId::font_pick : HitId::none;
                const auto clear_id = focused ? HitId::font_clear : HitId::none;
                DrawFontLink(left, {kFontChooseX, row.t, kFontClearX, row.b}, L"选择", pick_id, !building);
                if (!file.empty()) DrawFontLink(left, {kFontClearX, row.t, row.r, row.b}, L"×", clear_id, !building, true);
                if (offset + 1 < group.count) {
                    DrawSeparator(left, kFontRowTrackX + 8.0f, row.b, kFontRight - kFontRowTrackX - 8.0f, 1.2f);
                }
            }
        }
        for (const float dy : kFontGroupDividerY) {
            DrawSeparator(left, kFontLeft, dy, kFontRight - kFontLeft, 1.8f);
        }
    }

    void DrawFontLink(ID2D1RenderTarget* t, RectF r, const wchar_t* text, HitId id, bool enabled, bool red = false) {
        const bool hovered = id != HitId::none && hover_hit == id;
        auto color = red ? (hovered ? kColCrimsonHi : kColCrimson) : (hovered ? kColMenuBlueHi : kColMenuBlue);
        if (!enabled) color.a *= 0.45f;
        auto fmt = MakeFormat(false, 18.0f, true, false, DWRITE_TEXT_ALIGNMENT_CENTER);
        DrawTextLine(t, text, fmt.Get(), r.d2d(), color);
    }

    ComPtr<IDWriteTextFormat> FontFilenameFormat() const {
        auto fmt = MakeFormat(false, 16.0f, false, false, DWRITE_TEXT_ALIGNMENT_LEADING,
                              DWRITE_PARAGRAPH_ALIGNMENT_CENTER, DWRITE_WORD_WRAPPING_NO_WRAP, false);
        ComPtr<IDWriteInlineObject> mark;
        if (fmt && SUCCEEDED(dw_factory->CreateEllipsisTrimmingSign(fmt.Get(), &mark))) {
            const DWRITE_TRIMMING trimming{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
            fmt->SetTrimming(&trimming, mark.Get());
        }
        return fmt;
    }

    void DrawPage3RightContent(ID2D1RenderTarget* right) {
        const bool building = IsBuildingFonts();
        const auto catalog = FontProfileCatalog();
        const auto placed = std::count_if(custom_fonts.sources.begin(), custom_fonts.sources.end(),
                                          [](const auto& file) { return !file.empty(); });
        auto centered_heading = MakeFormat(false, 25.0f, true, false, DWRITE_TEXT_ALIGNMENT_CENTER);
        auto label = MakeFormat(false, 20.0f, true, false);
        auto action = MakeFormat(false, 18.5f, true, false, DWRITE_TEXT_ALIGNMENT_CENTER);
        auto build_fmt = MakeFormat(false, 22.5f, true, false, DWRITE_TEXT_ALIGNMENT_CENTER);
        auto ellipsis = FontFilenameFormat();
        if (bmp_leaf_right) right->DrawBitmap(bmp_leaf_right.Get(), D2D1::RectF(0, 0, kPageW, kPageH));
        DrawTextLine(right, L"预览与构建", centered_heading.Get(), D2D1::RectF(kToolsX, 113.0f, kToolsRight, 156.0f), kColCrimson);
        auto trailing = MakeFormat(false, 17.5f, true, false, DWRITE_TEXT_ALIGNMENT_TRAILING);
        const auto& focus = catalog[custom_fonts.focus];
        DrawTextLine(right, focus.display_name, label.Get(),
                     D2D1::RectF(kToolsX, 178.0f, kToolsRight - 120.0f, 214.0f), kColInk);
        DrawTextLine(right, std::format(L"已指定 {} / 9", placed), trailing.Get(),
                     D2D1::RectF(kToolsRight - 130.0f, 178.0f, kToolsRight, 214.0f), kColSubtle);
        const RectF preview{kToolsX, 220.0f, kToolsRight, 452.0f};
        DrawBookFrame(right, preview);
        ComPtr<IDWriteTextFormat> sample;
        if (font_preview_collection && SUCCEEDED(dw_factory->CreateTextFormat(
                font_preview_family.c_str(), font_preview_collection.Get(), DWRITE_FONT_WEIGHT_NORMAL,
                DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 26.0f, L"zh-CN", &sample))) {
            sample->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
            sample->SetLineSpacing(DWRITE_LINE_SPACING_METHOD_UNIFORM, 39.0f, 30.0f);
            DrawTextLine(right, L"你合上书，朝训练场走去。\nThe spellbook opens.\nAa Bb Cc 0123456789", sample.Get(),
                         D2D1::RectF(preview.l + 16.0f, preview.t + 22.0f, preview.r - 16.0f, preview.b - 44.0f), kColInk);
            DrawTextLine(right, font_preview_path.filename().wstring(), ellipsis.Get(),
                         D2D1::RectF(preview.l + 16.0f, preview.b - 38.0f, preview.r - 16.0f, preview.b - 9.0f), kColSubtle);
        } else {
            DrawTextLine(right, font_preview_path.empty() ? L"为这一套选择字体后即可预览" : L"无法预览所选字体",
                         action.Get(), preview.d2d(), kColSubtle);
        }
        DrawSectionDivider(right, kToolsX, 482.0f, kToolsW);
        DrawTextLine(right, L"输出格式", label.Get(), D2D1::RectF(kToolsX, 508.0f, kFontSdf.l - 12.0f, 546.0f), kColInk);
        DrawSegment(right, kFontSdf, L"SDF", action.Get(), !custom_fonts.bitmap, hover_hit == HitId::font_sdf);
        DrawSegment(right, kFontBitmap, L"位图", action.Get(), custom_fonts.bitmap, hover_hit == HitId::font_bitmap);
        DrawSectionDivider(right, kToolsX, 576.0f, kToolsW);
        if (!building) {
            auto build_col = hover_hit == HitId::font_start && placed != 0 ? kColCrimsonHi : kColCrimson;
            if (placed == 0) build_col.a *= 0.45f;
            DrawTextLine(right, L"开始构建", build_fmt.Get(), kFontBuild.d2d(), build_col, true);
        }

        if (building || !font_build_status.empty()) {
            DrawTornPaperScrap(right, kFontStatus.d2d());
            const float status_right = building || !font_build_error.empty() ? kFontStatusAction.l - 4.0f : kToolsRight - 18.0f;
            const auto status = building && cancel_font_build.load() ? L"正在取消…" : font_build_status;
            DrawTextLine(right, status, ellipsis.Get(), D2D1::RectF(kToolsX + 18.0f, 694.0f, status_right, 737.0f), kColInk);
            if (building) {
                DrawFontLink(right, kFontStatusAction, L"取消", HitId::font_cancel, !cancel_font_build.load(), true);
                const float x = kToolsX + 18.0f, width = kToolsW - 96.0f;
                DrawSeparator(right, x, 751.0f, width, 4.0f);
                DrawTextLine(right, std::format(L"{}%", font_build_progress), trailing.Get(),
                             D2D1::RectF(x + width, 736.0f, kToolsRight - 18.0f, 768.0f), kColCrimson);
                ComPtr<ID2D1SolidColorBrush> ink;
                if (SUCCEEDED(right->CreateSolidColorBrush(kColCrimson, &ink))) {
                    right->FillRectangle(D2D1::RectF(x, 751.0f, x + width * font_build_progress / 100.0f, 755.0f), ink.Get());
                }
            } else if (!font_build_error.empty()) {
                DrawFontLink(right, kFontStatusAction, L"复制详情", HitId::font_copy_error, true);
                DrawTextLine(right, font_build_error, ellipsis.Get(),
                             D2D1::RectF(kToolsX + 18.0f, 735.0f, kToolsRight - 18.0f, 768.0f), kColInk2);
            }
        }
    }

    // -------------------------------------------------------------------------
    // Page 0 Left (Menu, Inline Uninstall Confirm, Torn-Linen Notice, Arch Status)
    // -------------------------------------------------------------------------
    void DrawPage0LeftContent(ID2D1RenderTarget* t) const {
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
            DrawTextLine(t, std::format(L"已译 {:.1f}%", locale_offer->translated_percent), fmt_notice.Get(),
                         D2D1::RectF(notice_rect.left + 20.0f, notice_rect.top + 43.0f,
                                     notice_rect.right - 20.0f, notice_rect.bottom - 10.0f), kColSubtle);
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

    // -------------------------------------------------------------------------
    // Conical Soft-Paper Page Curl Rendering (Direct2D Path Geometry)
    // -------------------------------------------------------------------------
    ComPtr<ID2D1PathGeometry> BuildPolyGeometry(const std::vector<Vec2>& pts) const {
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
        sink->Close();
        return geo;
    }

    void DrawConicalCurlOverlay(ID2D1RenderTarget* t, ID2D1Bitmap* front_bmp, ID2D1Bitmap* back_bmp,
                                bool back_is_right_leaf = false) const {
        if (!front_bmp) return;
        const CurlGeometry g = ComputeCurlGeometry(curl.ax, curl.ay);
        if (g.flat_front) {
            t->DrawBitmap(front_bmp, D2D1::RectF(kSpineX, 0.0f, kSpineX + kPageW, kPageH));
            return;
        }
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

        // 1. Soft cast shadow onto revealed right page underneath
        if (auto peel_geo = BuildPolyGeometry(g.peeled_poly)) {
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

        // 2. Remaining flat front sheet + soft crease shadow
        if (auto front_geo = BuildPolyGeometry(g.front_poly)) {
            if (curl_layer_front) {
                t->PushLayer(D2D1::LayerParameters(D2D1::InfiniteRect(), front_geo.Get()), curl_layer_front.Get());
                t->DrawBitmap(front_bmp, D2D1::RectF(kSpineX, 0.0f, kSpineX + kPageW, kPageH));
                const float crease_w = 16.0f + g.arch_lift * 18.0f;
                const D2D1_GRADIENT_STOP stops[3] = {
                    {0.00f, D2D1::ColorF(0x20160A, 0.20f)},
                    {0.45f, D2D1::ColorF(0x20160A, 0.05f)},
                    {1.00f, D2D1::ColorF(0x20160A, 0.0f)},
                };
                if (fill(curl_crease_shadow, stops, -g.nx * crease_w, -g.ny * crease_w)) {
                    t->FillRectangle(D2D1::RectF(kLeafX0, kLeafY0, kLeafX1, kLeafY1), curl_crease_shadow.Get());
                }
                t->PopLayer();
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

            // Warm paper base + reflected back page clipped to back_geo
            if (curl_layer_back) {
                t->PushLayer(D2D1::LayerParameters(D2D1::InfiniteRect(), back_geo.Get()), curl_layer_back.Get());

                if (auto* paper = SolidBrush(t, D2D1::ColorF(0xDCD0B8, 0.96f)))
                    t->FillGeometry(back_geo.Get(), paper);

                if (back_bmp) {
                    // Direct2D uses row-vector convention p' = p * M:
                    // First mirror X: [0..683] -> [kSpineX+683 .. kSpineX], then reflect across fold line!
                    const float mdn = g.mx * g.nx + g.my * g.ny;
                    const D2D1_MATRIX_3X2_F m_reflect = D2D1::Matrix3x2F(
                        1.0f - 2.0f * g.nx * g.nx, -2.0f * g.nx * g.ny,
                        -2.0f * g.nx * g.ny,       1.0f - 2.0f * g.ny * g.ny,
                        2.0f * mdn * g.nx,         2.0f * mdn * g.ny);
                    const auto m_flip = back_is_right_leaf ? D2D1::Matrix3x2F::Translation(kSpineX, 0.0f)
                        : D2D1::Matrix3x2F::Scale(-1.0f, 1.0f) *
                          D2D1::Matrix3x2F::Translation(kSpineX + kPageW, 0.0f);
                    t->SetTransform(m_flip * m_reflect * saved_xf);
                    t->DrawBitmap(back_bmp, D2D1::RectF(0.0f, 0.0f, kPageW, kPageH));
                    t->SetTransform(saved_xf);
                }

                // Cylindrical creamy parchment highlight crest
                const float curl_band = 38.0f + g.arch_lift * 54.0f;
                const D2D1_GRADIENT_STOP stops[5] = {
                    {0.00f, D2D1::ColorF(0x261A0C, 0.24f)},
                    {0.14f, D2D1::ColorF(0xFFFAEC, 0.42f)},
                    {0.38f, D2D1::ColorF(0xFFF8E6, 0.16f)},
                    {0.74f, D2D1::ColorF(0x24180C, 0.06f)},
                    {1.00f, D2D1::ColorF(0x24180C, 0.0f)},
                };
                if (fill(curl_highlight, stops, -g.nx * curl_band, -g.ny * curl_band)) {
                    t->FillRectangle(D2D1::RectF(0.0f, 0.0f, kBookW, kBookH), curl_highlight.Get());
                }
                t->PopLayer();
            }
        }
    }

    // -------------------------------------------------------------------------
    // Full Frame Composite (Atomic BeginDraw..EndDraw -> Zero Flicker!)
    // -------------------------------------------------------------------------
    void PaintFrame(HDC copy_to_dc = nullptr) {
        if (!EnsureDeviceResources()) return;
        ComPtr<ID2D1Bitmap> p0_l_bmp, p0_r_bmp, p1_l_bmp, p1_r_bmp, p3_l_bmp, p3_r_bmp;
        if (curl.active) {
            if (!curl.riffle_active && curl.pair == 0) {
                RenderPage0RightIfNeeded();
                if (page_p0_left_rt) {
                    if (dirty_p0_left) {
                        auto* target = page_p0_left_rt.Get();
                        target->BeginDraw();
                        target->Clear(D2D1::ColorF(0, 0, 0, 0));
                        DrawPage0LeftContent(target);
                        dirty_p0_left = FAILED(target->EndDraw());
                    }
                    if (!dirty_p0_left) page_p0_left_rt->GetBitmap(&p0_l_bmp);
                }
            }
            RenderPage1LeftIfNeeded();
            RenderPage1RightIfNeeded();
            if (curl.riffle_active) RenderFontSpreadIfNeeded();
            if (page_p0_right_rt) page_p0_right_rt->GetBitmap(&p0_r_bmp);
            if (page_p1_left_rt) page_p1_left_rt->GetBitmap(&p1_l_bmp);
            if (page_p1_right_rt) page_p1_right_rt->GetBitmap(&p1_r_bmp);
            if (page_p3_left_rt) page_p3_left_rt->GetBitmap(&p3_l_bmp);
            if (page_p3_right_rt) page_p3_right_rt->GetBitmap(&p3_r_bmp);
        }

        RECT rc{};
        GetClientRect(hwnd, &rc);
        const float cw = static_cast<float>(std::max<LONG>(1, rc.right - rc.left));
        const float ch = static_cast<float>(std::max<LONG>(1, rc.bottom - rc.top));

        rt->BeginDraw();
        const auto book_scale = D2D1::Matrix3x2F::Scale(cw / kBookW, ch / kBookH);
        rt->SetTransform(book_scale);
        rt->Clear(D2D1::ColorF(0x18130E, 1.0f));

        int show_left = curl.active ? curl.pair : spread;
        int show_right = curl.active ? (curl.pair + 1) : spread;
        if (curl.riffle_active) {
            const int spreads[] = {curl.riffle_forward ? curl.riffle_from : curl.riffle_to,
                4, 5, 2, 6, curl.riffle_forward ? curl.riffle_to : curl.riffle_from};
            const int step = std::clamp(curl.riffle_step, 0, curl.riffle_total - 1);
            const int k = curl.riffle_forward ? step : curl.riffle_total - 1 - step;
            show_left = spreads[k * 5 / curl.riffle_total];
            show_right = spreads[(k + 1) * 5 / curl.riffle_total];
        }

        auto left_page = [&](int index) -> ID2D1Bitmap* {
            if (index == 1) return p1_l_bmp.Get();
            if (index == 2) return bmp_mon_gal_l || !curl.riffle_active ? bmp_mon_gal_l.Get() : bmp_spell_pages[0].Get();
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
            if (index == 2 && bmp_mon_gal_r) return bmp_mon_gal_r.Get();
            if (index == 2 && curl.riffle_active && bmp_spell_pages[1]) return bmp_spell_pages[1].Get();
            if (index == 3) return p3_r_bmp.Get();
            if (index >= 4) {
                auto* page = bmp_spell_pages[(index - 4) * 2 + 1].Get();
                if (page || bmp_mon_gal_r) return page ? page : bmp_mon_gal_r.Get();
            }
            return bmp_leaf_right.Get();
        };

        // 1. Base Outer Covers
        if (auto* left_cov = (show_left == 0 ? bmp_sp1_left.Get() : bmp_sp2_left.Get())) {
            rt->DrawBitmap(left_cov, D2D1::RectF(0.0f, 0.0f, kPageW, kPageH));
        }
        if (bmp_sp2_right) {
            rt->DrawBitmap(bmp_sp2_right.Get(), D2D1::RectF(kSpineX, 0.0f, kBookW, kPageH));
        }

        // 2. Base Left Page Content
        if (show_left == 0) {
            if (p0_l_bmp) rt->DrawBitmap(p0_l_bmp.Get(), D2D1::RectF(0.0f, 0.0f, kPageW, kPageH));
            else DrawPage0LeftContent(rt.Get());
        } else if (!curl.active && spread == 1) {
            DrawPage1LeftContent(rt.Get());
        } else if (!curl.active && spread == 3) {
            DrawPage3LeftContent(rt.Get());
        } else if (auto* sheet = left_page(show_left)) {
            rt->DrawBitmap(sheet, D2D1::RectF(0.0f, 0.0f, kPageW, kPageH));
        } else if (bmp_leaf_right) {
            rt->SetTransform(D2D1::Matrix3x2F::Scale(-1.0f, 1.0f) * D2D1::Matrix3x2F::Translation(kPageW, 0.0f) * book_scale);
            rt->DrawBitmap(bmp_leaf_right.Get(), D2D1::RectF(0.0f, 0.0f, kPageW, kPageH));
            rt->SetTransform(book_scale);
        }

        // 3. Base Right Page Content
        if (!curl.active && spread != 2) {
            rt->SetTransform(D2D1::Matrix3x2F::Translation(kSpineX, 0.0f) * book_scale);
            if (spread == 0) DrawPage0RightContent(rt.Get());
            if (spread == 1) DrawPage1RightContent(rt.Get(), false);
            if (spread == 3) DrawPage3RightContent(rt.Get());
            rt->SetTransform(book_scale);
        } else if (auto* sheet = right_page(show_right)) {
            rt->DrawBitmap(sheet, D2D1::RectF(kSpineX, 0.0f, kSpineX + kPageW, kPageH));
        }
        if (spread == 1 && !curl.active) {
            // Draw the GDI snapshot at the child window's exact physical coordinates.
            rt->SetTransform(D2D1::Matrix3x2F::Identity());
            for (const auto* surface : {&glyph_surface, &ini_surface}) {
                const auto& r = surface->pixels;
                if (surface->snapshot) rt->DrawBitmap(surface->snapshot.Get(), D2D1::RectF(
                    static_cast<float>(r.left), static_cast<float>(r.top), static_cast<float>(r.right), static_cast<float>(r.bottom)));
            }
            rt->SetTransform(book_scale);
        }

        // 4. Conical Soft-Paper Curl Layer (if active)
        if (curl.active) {
            const int front = curl.riffle_active ? show_left : curl.pair;
            const int back = curl.riffle_active ? show_right : curl.pair + 1;
            auto* front_bmp = right_page(front);
            auto* back_bmp = left_page(back);
            DrawConicalCurlOverlay(rt.Get(), front_bmp ? front_bmp : bmp_leaf_right.Get(),
                                   back_bmp ? back_bmp : bmp_leaf_right.Get(), !back_bmp);
        }

        // 5. Discreet Top-Right Window Buttons (top: 2.0%, right: 2.2% — zero content overlap)
        auto draw_win_btn = [&](float cx, float cy, bool is_close, bool hovered, bool disabled) {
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
                rt->DrawBitmap(seal, rct);
            } else {
                auto* bg = SolidBrush(rt.Get(), disc_col);
                if (bg) rt->FillEllipse(disc, bg);
                if (!wax && bmp_brass_ring) {
                    rt->DrawBitmap(bmp_brass_ring.Get(), rct, opacity);
                } else if (!wax && bg) {
                    bg->SetColor(D2D1::ColorF(0xA78150, opacity));
                    rt->DrawEllipse(disc, bg, 1.5f);
                }
            }
            if (auto* fg = SolidBrush(rt.Get(), D2D1::ColorF(0xFAF3E2, opacity))) {
                if (is_close) {
                    rt->DrawLine(D2D1::Point2F(cx - 5.5f, cy - 5.5f), D2D1::Point2F(cx + 5.5f, cy + 5.5f), fg, 2.2f);
                    rt->DrawLine(D2D1::Point2F(cx + 5.5f, cy - 5.5f), D2D1::Point2F(cx - 5.5f, cy + 5.5f), fg, 2.2f);
                } else {
                    rt->DrawLine(D2D1::Point2F(cx - 6.0f, cy), D2D1::Point2F(cx + 6.0f, cy), fg, 2.2f);
                }
            }
        };
        draw_win_btn(kBookW - 82.0f, 36.0f, false, hover_hit == HitId::win_min, false);
        draw_win_btn(kBookW - 40.0f, 36.0f, true, hover_hit == HitId::win_close, !CanClose());

        // 6. Torn-Linen Floating Toast
        const std::uint64_t now = GetTickCount64();
        if (!toast_text.empty() && now < toast_until_ms) {
            const float tw = std::clamp(static_cast<float>(toast_text.size()) * 22.0f + 86.0f, 220.0f, 560.0f);
            const float th = 56.0f;
            const auto tr = D2D1::RectF((kBookW - tw) * 0.5f, kBookH * 0.915f - th * 0.5f,
                                        (kBookW + tw) * 0.5f, kBookH * 0.915f + th * 0.5f);
            DrawTornPaperScrap(rt.Get(), tr);
            auto fmt_t = MakeFormat(false, 21.0f, true, false, DWRITE_TEXT_ALIGNMENT_CENTER);
            DrawTextLine(rt.Get(), toast_text, fmt_t.Get(), tr, kColInk);
        }

        // 7. Drag-and-Drop Torn-Linen Overlay
        if (drop_hover) {
            ComPtr<ID2D1SolidColorBrush> scrim;
            rt->CreateSolidColorBrush(D2D1::ColorF(0x18120C, 0.38f), &scrim);
            if (scrim) rt->FillRectangle(D2D1::RectF(0, 0, kBookW, kBookH), scrim.Get());
            const auto card = D2D1::RectF(kBookW * 0.5f - 230.0f, kBookH * 0.5f - 68.0f,
                                          kBookW * 0.5f + 230.0f, kBookH * 0.5f + 68.0f);
            DrawTornPaperScrap(rt.Get(), card);
            auto fmt_d = MakeFormat(false, 31.0f, true, false, DWRITE_TEXT_ALIGNMENT_CENTER);
            DrawTextLine(rt.Get(), L"松开导入汉化包", fmt_d.Get(), card, kColCrimson);
        }

        if (copy_to_dc) {
            ComPtr<ID2D1GdiInteropRenderTarget> gdi;
            if (SUCCEEDED(rt.As(&gdi))) {
                HDC src_dc = nullptr;
                if (SUCCEEDED(gdi->GetDC(D2D1_DC_INITIALIZE_MODE_COPY, &src_dc))) {
                    BitBlt(copy_to_dc, 0, 0, static_cast<int>(cw), static_cast<int>(ch), src_dc, 0, 0, SRCCOPY);
                    gdi->ReleaseDC(nullptr);
                }
            }
        }

        if (rt->EndDraw() == D2DERR_RECREATE_TARGET) {
            ReleaseDeviceResources();
        }
    }

    // -------------------------------------------------------------------------
    // Precision Hit-Testing in Book Coordinates (1365 x 1024)
    // -------------------------------------------------------------------------
    Vec2 ClientToBook(int mx, int my) const noexcept {
        RECT rc{};
        GetClientRect(hwnd, &rc);
        const float cw = static_cast<float>(std::max<LONG>(1, rc.right - rc.left));
        const float ch = static_cast<float>(std::max<LONG>(1, rc.bottom - rc.top));
        return {static_cast<float>(mx) * kBookW / cw, static_cast<float>(my) * kBookH / ch};
    }

    HitId HitTest(float bx, float by) const noexcept {
        if (std::hypot(bx - (kBookW - 40.0f), by - 36.0f) <= 20.0f) return HitId::win_close;
        if (std::hypot(bx - (kBookW - 82.0f), by - 36.0f) <= 20.0f) return HitId::win_min;
        if (IsBusy()) return HitId::none;
        if (curl.riffle_active) return HitId::none;

        if (spread == 3) {
            const float rx = bx - kSpineX;
            if (IsBuildingFonts()) {
                return !cancel_font_build.load() && kFontStatusAction.contains(rx, by) ? HitId::font_cancel : HitId::none;
            }
            if (kFontBack.contains(bx, by) || (bx <= kBookW * 0.09f && by >= kBookH * 0.12f && by <= kBookH * 0.92f)) {
                return HitId::font_back;
            }
            const bool assigned = std::any_of(custom_fonts.sources.begin(), custom_fonts.sources.end(),
                                              [](const auto& file) { return !file.empty(); });
            if (kFontPresets[0].contains(bx, by)) return HitId::font_preset_body;
            if (kFontPresets[1].contains(bx, by)) return HitId::font_preset_ui;
            if (kFontPresets[2].contains(bx, by)) return HitId::font_preset_choices;
            if (kFontPresets[3].contains(bx, by)) return HitId::font_preset_all;
            if (assigned && kFontPresets[4].contains(bx, by)) return HitId::font_clear_all;
            if (bx >= kFontLeft && bx <= kFontRight) {
                if (const auto row = FontRowAt(by)) {
                    const auto i = *row;
                    if (bx >= kFontClearX) return custom_fonts.sources[i].empty() ? HitId::font_row : HitId::font_clear;
                    if (bx >= kFontChooseX) return HitId::font_pick;
                    return HitId::font_row;
                }
            }
            if (kFontSdf.contains(rx, by)) return HitId::font_sdf;
            if (kFontBitmap.contains(rx, by)) return HitId::font_bitmap;
            if (assigned && kFontBuild.contains(rx, by)) return HitId::font_start;
            if (!font_build_error.empty() && kFontStatusAction.contains(rx, by)) return HitId::font_copy_error;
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
                const float seg1_x = kPageW * 0.852f - 156.0f;
                if (RectF{seg1_x, kPageH * kPage1RenderingY - 20.0f, seg1_x + 78.0f, kPageH * kPage1RenderingY + 20.0f}.contains(bx, by)) return HitId::p1_render_sdf;
                if (RectF{seg1_x + 78.0f, kPageH * kPage1RenderingY - 20.0f, seg1_x + 156.0f, kPageH * kPage1RenderingY + 20.0f}.contains(bx, by)) return HitId::p1_render_bitmap;

                const float style_x = kPageW * 0.852f - 198.0f;
                const float style_y = kPageH * kPage1BodyStyleY;
                if (RectF{style_x, style_y - 20.0f, style_x + 66.0f, style_y + 20.0f}.contains(bx, by)) return HitId::p1_body_bold;
                if (RectF{style_x + 66.0f, style_y - 20.0f, style_x + 132.0f, style_y + 20.0f}.contains(bx, by)) return HitId::p1_body_bold_italic;
                if (RectF{style_x + 132.0f, style_y - 20.0f, style_x + 198.0f, style_y + 20.0f}.contains(bx, by)) return HitId::p1_body_italic;

                const float seg2_x = kPageW * 0.852f - 172.0f;
                if (RectF{seg2_x, kPageH * kPage1LanguageY - 20.0f, seg2_x + 80.0f, kPageH * kPage1LanguageY + 20.0f}.contains(bx, by)) return HitId::p1_lang_zh;
                if (RectF{seg2_x + 80.0f, kPageH * kPage1LanguageY - 20.0f, seg2_x + 172.0f, kPageH * kPage1LanguageY + 20.0f}.contains(bx, by)) return HitId::p1_lang_en;

                if (RectF{kPageW * 0.195f, kPageH * kPage1SelectorY - 22.0f, kPageW * 0.860f, kPageH * kPage1SelectorY + 22.0f}.contains(bx, by)) return HitId::p1_sw_selector;
                if (RectF{kPageW * 0.195f, kPageH * kPage1PunctuationY - 22.0f, kPageW * 0.860f, kPageH * kPage1PunctuationY + 22.0f}.contains(bx, by)) return HitId::p1_sw_punct;
                if (RectF{kPageW * 0.195f, kPageH * kPage1DynamicY - 22.0f, kPageW * 0.860f, kPageH * kPage1DynamicY + 22.0f}.contains(bx, by)) return HitId::p1_sw_dynamic;

                for (const auto& link : kPage1Links) {
                    const float y = kPageH * link.y;
                    if (RectF{kPageW * 0.32f, y - 22.0f, kPageW * 0.74f, y + 22.0f}.contains(bx, by)) return link.id;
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

    void UpdateSliderFromBookX(float bx) {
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

    // -------------------------------------------------------------------------
    // Mouse, Wheel, Keyboard & Timer Handlers
    // -------------------------------------------------------------------------
    void HandleMouseMove(int mx, int my) {
        const Vec2 b = ClientToBook(mx, my);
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
        if (hit == HitId::font_row || hit == HitId::font_pick || hit == HitId::font_clear) {
            if (const auto row = FontRowAt(b.y); row && *row != custom_fonts.focus) {
                custom_fonts.focus = *row;
                RefreshFontPreview();
            }
        }
        if (hit != hover_hit) {
            const HitId prev = hover_hit;
            hover_hit = hit;
            if (spread == 3) dirty_p3 = true;
            if (prev == HitId::p0_choice || hit == HitId::p0_choice ||
                prev == HitId::p0_revert || hit == HitId::p0_revert ||
                prev == HitId::p0_save || hit == HitId::p0_save) {
                dirty_p0_right = true;
            }
            if ((prev >= HitId::p1_render_sdf && prev <= HitId::p1_save) ||
                (hit >= HitId::p1_render_sdf && hit <= HitId::p1_save)) {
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

    void HandleLButtonDown(int mx, int my) {
        const Vec2 b = ClientToBook(mx, my);
        const HitId hit = HitTest(b.x, b.y);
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
        case HitId::p1_render_sdf:
            draft.font_rendering = L"auto";
            SyncIniTextFromDraft();
            MarkPagesDirty();
            RequestRepaint();
            break;
        case HitId::p1_render_bitmap:
            draft.font_rendering = L"bitmap";
            SyncIniTextFromDraft();
            MarkPagesDirty();
            RequestRepaint();
            break;
        case HitId::p1_body_bold:
        case HitId::p1_body_bold_italic:
        case HitId::p1_body_italic:
            draft.body_italic_style = hit == HitId::p1_body_italic ? L"italic" :
                                      hit == HitId::p1_body_bold_italic ? L"bold_italic" : L"bold";
            SyncIniTextFromDraft();
            MarkPagesDirty();
            RequestRepaint();
            break;
        case HitId::p1_lang_zh:
            draft.language = L"zh-CN";
            SyncIniTextFromDraft();
            MarkPagesDirty();
            RequestRepaint();
            break;
        case HitId::p1_lang_en:
            draft.language = L"original";
            SyncIniTextFromDraft();
            MarkPagesDirty();
            RequestRepaint();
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
        case HitId::font_preset_all: {
            fs::path file;
            if (PickCustomFontFile(hwnd, file)) {
                const int preset = hit == HitId::font_preset_body ? 0
                                 : hit == HitId::font_preset_ui ? 1
                                 : hit == HitId::font_preset_choices ? 2 : 3;
                custom_fonts.FillPreset(preset, file);
                custom_fonts.focus = preset == 1 ? 4 : preset == 2 ? 3 : 0;
                RefreshFontPreview();
            }
            break;
        }
        case HitId::font_clear_all:
            custom_fonts.sources = {};
            RefreshFontPreview();
            break;
        case HitId::font_row:
        case HitId::font_pick:
        case HitId::font_clear: {
            const auto row = FontRowAt(b.y);
            if (!row) break;
            custom_fonts.focus = *row;
            auto& file = custom_fonts.sources[custom_fonts.focus];
            if (hit == HitId::font_pick) PickCustomFontFile(hwnd, file);
            if (hit == HitId::font_clear) file.clear();
            RefreshFontPreview();
            break;
        }
        case HitId::font_sdf:
        case HitId::font_bitmap:
            custom_fonts.bitmap = hit == HitId::font_bitmap;
            dirty_p3 = true;
            RequestRepaint();
            break;
        case HitId::font_start:
            StartFontBuild();
            break;
        case HitId::font_cancel:
            cancel_font_build.store(true);
            dirty_p3 = true;
            RequestRepaint();
            break;
        case HitId::font_copy_error:
            CopyTextToClipboard(hwnd, font_build_error);
            ShowToast(L"已复制构建详情");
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

    void HandleLButtonDblClk(int mx, int my) {
        const Vec2 b = ClientToBook(mx, my);
        const HitId hit = HitTest(b.x, b.y);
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

    void HandleLButtonUp() {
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

    void HandleMouseWheel(short delta) {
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

    // -------------------------------------------------------------------------
    // Window Procedure
    // -------------------------------------------------------------------------
    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
        auto* app = reinterpret_cast<SpellbookApp*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (msg == WM_NCCREATE) {
            auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
            app = static_cast<SpellbookApp*>(cs->lpCreateParams);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(app));
            app->hwnd = hwnd;
            return TRUE;
        }
        if (!app) return DefWindowProcW(hwnd, msg, wp, lp);

        switch (msg) {
        case WM_CREATE: {
            // DWM drop shadow on borderless spellbook window
            const DWMNCRENDERINGPOLICY policy = DWMNCRP_ENABLED;
            DwmSetWindowAttribute(hwnd, DWMWA_NCRENDERING_POLICY, &policy, sizeof(policy));
            const MARGINS margins{1, 1, 1, 1};
            DwmExtendFrameIntoClientArea(hwnd, &margins);

            app->reduced_motion = IsReducedMotionEnabled();
            app->drop_target = new BookDropTarget(app);
            RegisterDragDrop(hwnd, app->drop_target);
            SetTimer(hwnd, kTimerTick, 33, nullptr);
            return 0;
        }
        case WM_DESTROY:
            app->shutting_down.store(true);
            app->StopFontWorker();
            app->StopLocaleWorker();
            KillTimer(hwnd, kTimerTick);
            if (app->drop_target) {
                RevokeDragDrop(hwnd);
                app->drop_target->Release();
                app->drop_target = nullptr;
            }
            PostQuitMessage(app->exit_code);
            return 0;
        case WM_CLOSE:
            if (app->CanClose()) DestroyWindow(hwnd);
            return 0;
        case WM_ERASEBKGND:
            return 1;
        case WM_DPICHANGED: {
            const auto& r = *reinterpret_cast<const RECT*>(lp);
            const int width = std::min<int>(r.right - r.left, std::lround((r.bottom - r.top) * kBookW / kBookH));
            app->RefreshTextRenderingParams();
            for (auto* surface : {&app->glyph_surface, &app->ini_surface}) {
                surface->font_height = 0;
                surface->snapshot.Reset();
                if (surface->paper) DeleteObject(surface->paper);
                surface->paper = nullptr;
            }
            if (app->rt) {
                for (auto* page : {app->page_p0_left_rt.Get(), app->page_p0_right_rt.Get(), app->page_p1_left_rt.Get(), app->page_p1_right_rt.Get(),
                                   app->page_p3_left_rt.Get(), app->page_p3_right_rt.Get()})
                    if (page) page->SetTextRenderingParams(app->text_params_grayscale.Get());
            }
            SetWindowPos(hwnd, nullptr, r.left, r.top, width, std::lround(width * kBookH / kBookW),
                         SWP_NOZORDER | SWP_NOACTIVATE);
            app->MarkPagesDirty();
            app->RequestRepaint();
            return 0;
        }
        case WM_SIZE:
            if (app->rt && wp != SIZE_MINIMIZED) {
                const UINT w = std::max<UINT>(1, LOWORD(lp));
                const UINT h = std::max<UINT>(1, HIWORD(lp));
                const auto old = app->rt->GetPixelSize();
                if (old.width != w || old.height != h) {
                    if (SUCCEEDED(app->rt->Resize(D2D1::SizeU(w, h)))) app->RecreatePageTargets(w, h);
                    else app->ReleaseDeviceResources();
                }
            }
            app->dirty_p1_right = true;
            app->RequestRepaint();
            return 0;
        case WM_PAINT: {
            PAINTSTRUCT ps{};
            BeginPaint(hwnd, &ps);
            if (!app->curl.NeedsContinuousAnimation()) app->PaintFrame();
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_PRINT:
        case WM_PRINTCLIENT:
            app->PaintFrame(reinterpret_cast<HDC>(wp));
            return 0;
        case WM_TIMER:
            if (wp == kTimerTick) {
                const std::uint64_t now = GetTickCount64();
                bool need_paint = false;
                if (app->mode == AppMode::busy) {
                    if (app->locale_worker.joinable()) {
                        app->busy_progress = app->locale_download_progress.load();
                    } else if (app->locale_update_version.empty()) {
                        app->busy_progress = std::min(0.92f, app->busy_progress + 0.0025f);
                    }
                    need_paint = true;
                }
                if (!app->toast_text.empty() && now >= app->toast_until_ms) {
                    app->toast_text.clear();
                    need_paint = true;
                }
                if (need_paint) app->RequestRepaint();
            }
            return 0;
        case WM_MOUSEMOVE: {
            TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, hwnd, 0};
            TrackMouseEvent(&tme);
            app->HandleMouseMove(GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
            return 0;
        }
        case WM_MOUSELEAVE:
            if (app->curl.hover_peel && !app->curl.dragging && !app->curl.animating) {
                app->curl.hover_peel = false;
                app->curl.target_ax = kLeafX1;
                app->curl.target_ay = kLeafY1;
            }
            if (app->hover_hit != HitId::none) {
                app->hover_hit = HitId::none;
                app->MarkPagesDirty();
            }
            app->RequestRepaint();
            return 0;
        case WM_SETCURSOR:
            if (LOWORD(lp) == HTCLIENT) {
                LPCWSTR cur = MAKEINTRESOURCEW(32512);  // IDC_ARROW
                if (app->hover_hit == HitId::p1_glyph_box || app->hover_hit == HitId::p1_ini_box) {
                    cur = MAKEINTRESOURCEW(32513);      // IDC_IBEAM
                } else if (app->hover_hit != HitId::none && app->hover_hit != HitId::p1_emphasis_preview) {
                    cur = MAKEINTRESOURCEW(32649);      // IDC_HAND
                }
                SetCursor(LoadCursorW(nullptr, cur));
                return TRUE;
            }
            break;
        case WM_LBUTTONDOWN:
            app->HandleLButtonDown(GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
            return 0;
        case WM_LBUTTONDBLCLK:
            app->HandleLButtonDblClk(GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
            return 0;
        case WM_LBUTTONUP:
            app->HandleLButtonUp();
            return 0;
        case WM_CAPTURECHANGED:
            if (app->active_slider_body || app->active_slider_map) {
                app->SyncIniTextFromDraft();
                app->MarkPagesDirty();
                app->RequestRepaint();
            }
            app->active_slider_body = false;
            app->active_slider_map = false;
            if (app->curl.dragging) {
                app->curl.dragging = false;
                const bool passed_mid = (app->curl.ax < kSpineX + kLeafW * 0.10f);
                app->curl.StartFlipFine(app->spread, passed_mid ? (app->curl.pair + 1) : app->curl.pair, MonotonicNowMs());
                app->RequestRepaint();
            }
            return 0;
        case WM_MOUSEWHEEL:
            app->HandleMouseWheel(GET_WHEEL_DELTA_WPARAM(wp));
            return 0;
        case WM_KEYDOWN:
            if (app->curl.riffle_active) return 0;
            if (app->spread == 3) {
                if (wp == VK_LEFT || wp == VK_ESCAPE) app->FlipFontSpread(false);
                if (wp == VK_LEFT || wp == VK_RIGHT || wp == VK_ESCAPE) return 0;
            }
            if (wp == VK_LEFT && app->CanFlip() && app->spread > 0) {
                app->HideAllEdits();
                app->curl.StartFlipFine(app->spread, app->spread - 1, MonotonicNowMs());
                app->RequestRepaint();
                return 0;
            }
            if (wp == VK_RIGHT && app->CanFlip() && app->spread < 2) {
                app->HideAllEdits();
                app->curl.StartFlipFine(app->spread, app->spread + 1, MonotonicNowMs());
                app->RequestRepaint();
                return 0;
            }
            if (wp == VK_ESCAPE && app->CanClose()) {
                if (app->uninstall_confirm) {
                    app->uninstall_confirm = false;
                    app->RequestRepaint();
                } else {
                    SendMessageW(hwnd, WM_CLOSE, 0, 0);
                }
                return 0;
            }
            break;
        case WM_CTLCOLOREDIT: {
            HDC hdc = reinterpret_cast<HDC>(wp);
            SetTextColor(hdc, RGB(0x24, 0x1D, 0x15));
            SetBkMode(hdc, TRANSPARENT);
            SetBrushOrgEx(hdc, 0, 0, nullptr);
            return reinterpret_cast<LRESULT>(app->SurfaceFor(reinterpret_cast<HWND>(lp)).paper);
        }
        case WM_COMMAND: {
            if (app->syncing_edit) return 0;
            const int id = LOWORD(wp);
            const int code = HIWORD(wp);
            if (id == kEditGlyphId) {
                if (code == EN_CHANGE) app->PullGlyphEditBox(false);
                else if (code == EN_UPDATE) InvalidateRect(app->edit_glyph, nullptr, TRUE);
                else if (code == EN_KILLFOCUS) app->HideGlyphEdit();
            } else if (id == kEditIniId) {
                if (code == EN_CHANGE) {
                    app->PullIniEditBox(true);
                    app->RequestRepaint();
                } else if (code == EN_UPDATE) {
                    InvalidateRect(app->edit_ini, nullptr, TRUE);
                } else if (code == EN_KILLFOCUS) {
                    app->HideIniEdit();
                }
            }
            return 0;
        }
        case kMsgAssetsReady: {
            if (app->asset_worker.joinable()) app->asset_worker.join();
            {
                std::lock_guard<std::mutex> lock(app->worker_mu);
                app->obb = std::move(app->pending_obb);
                app->page_mon_uninst = std::move(app->pending_mon_uninst);
                app->page_mon_gal_l = std::move(app->pending_mon_gal_l);
                app->page_mon_gal_r = std::move(app->pending_mon_gal_r);
                app->mon_uninst_idx = app->pending_mon_uninst_idx;
                app->mon_gal_left_idx = app->pending_mon_gal_l_idx;
                app->mon_gal_right_idx = app->pending_mon_gal_r_idx;
            }
            app->obb_assets_ready = true;
            app->UploadObbBitmaps();
            if (app->mode != AppMode::installed) app->PrefetchMonster(0);
            app->PrefetchMonster(1);
            app->PrefetchMonster(2);
            app->MarkPagesDirty();
            app->RequestRepaint();
            return 0;
        }
        case kMsgMonsterReady:
            if (wp < app->monster_prefetch.size()) app->CompleteMonsterPrefetch(static_cast<int>(wp));
            return 0;
        case kMsgFontPreviewReady:
            if (app->font_preview_worker.joinable()) app->font_preview_worker.join();
            {
                std::lock_guard lock(app->worker_mu);
                if (app->font_previews.size() == 9) app->font_previews.erase(app->font_previews.begin());
                app->font_previews.push_back(std::move(app->pending_font_preview));
            }
            app->RefreshFontPreview();
            return 0;
        case kMsgStage: {
            std::lock_guard<std::mutex> lock(app->worker_mu);
            app->busy_stage_text = app->pending_stage_msg;
            app->busy_progress = app->locale_update_version.empty()
                ? std::min(0.88f, app->busy_progress + 0.14f)
                : std::min(0.98f, app->busy_progress + 0.04f);
            app->RequestRepaint();
            return 0;
        }
        case kMsgInspectionDone:
            if (app->inspection_worker.joinable()) app->inspection_worker.join();
            app->ApplyInstallMode(static_cast<AppMode>(wp));
            if (app->mode != AppMode::uninstalled && app->mode != AppMode::error) app->StartGlyphCheck(false);
            app->RequestRepaint();
            return 0;
        case kMsgOpDone: {
            if (app->op_worker.joinable()) app->op_worker.join();
            bool ok = false;
            EntryRole op_role = EntryRole::install;
            bool from_import = false;
            std::wstring err;
            {
                std::lock_guard<std::mutex> lock(app->worker_mu);
                ok = app->pending_op_ok;
                op_role = app->pending_op_role;
                from_import = app->pending_op_from_import;
                err = std::move(app->pending_op_error);
            }
            auto locale_version = std::exchange(app->locale_update_version, {});
            app->exit_code = ok ? 0 : (op_role == EntryRole::uninstall ? 8 : 7);
            if (!ok) {
                app->mode = AppMode::error;
                if (err.find(L"is running") != std::wstring::npos) {
                    app->error_title = L"游戏正在运行，请退出后重试";
                } else {
                    app->error_title = (op_role == EntryRole::uninstall) ? L"卸载失败" : L"安装或修复失败";
                }
                app->error_detail = app->busy_stage_text + L"\r\n" + err;
            } else {
                app->ApplyInstallMode(op_role == EntryRole::uninstall ? AppMode::uninstalled : AppMode::installed);
                if (op_role != EntryRole::uninstall) app->LoadSettingsFromDisk();
                if (op_role == EntryRole::uninstall) {
                    app->ShowToast(L"已卸载汉化");
                } else if (!locale_version.empty()) {
                    app->busy_progress = 1.0f;
                    app->ShowToast(std::format(L"已更新译文（{}）", locale_version));
                } else if (from_import) {
                    app->ShowToast(L"汉化包已导入并生效");
                } else {
                    app->ShowToast(app->pre_busy_mode == AppMode::uninstalled ? L"汉化安装完成" : L"汉化修复完成");
                }
            }
            app->MarkPagesDirty();
            app->RequestRepaint();
            return 0;
        }
        case kMsgGlyphDone: {
            if (app->glyph_worker.joinable()) app->glyph_worker.join();
            {
                std::lock_guard<std::mutex> lock(app->worker_mu);
                app->glyph_full_report = std::move(app->pending_glyph_report);
            }
            app->glyph_summary = FormatConciseGlyphSummary(app->glyph_full_report);
            if (std::exchange(app->refresh_glyph_after_scan, false)) app->StartGlyphCheck(false);
            app->dirty_p1_right = true;
            app->RequestRepaint();
            return 0;
        }
        case kMsgFontProgress: {
            if (!app->IsBuildingFonts()) return 0;
            std::lock_guard lock(app->worker_mu);
            app->font_build_progress = std::clamp(app->pending_font_progress, 0, 100);
            app->font_build_status = app->pending_font_status;
            app->dirty_p3 = true;
            app->RequestRepaint();
            return 0;
        }
        case kMsgFontDone:
            if (app->font_worker.joinable()) app->font_worker.join();
            if (app->pending_font_ok) {
                app->font_build_status = std::format(L"已部署 {} 套字体，下次启动游戏生效", app->pending_font_deployed);
                if (app->glyph_worker.joinable()) app->refresh_glyph_after_scan = true;
                else app->StartGlyphCheck(false);
            } else if (!app->pending_font_exception && app->pending_font_error == L"操作已取消") {
                app->font_build_status = L"已取消构建";
            } else {
                app->SetFontBuildFailure(L"字体构建失败", std::move(app->pending_font_error),
                                         std::exchange(app->pending_font_exception, {}));
            }
            app->dirty_p3 = true;
            app->RequestRepaint();
            return 0;
        case kMsgImportDone: {
            if (app->import_worker.joinable()) app->import_worker.join();
            app->RemoveLocaleUpdateZip();
            PackImportResult res;
            {
                std::lock_guard<std::mutex> lock(app->worker_mu);
                res = std::move(app->pending_import_result);
            }
            if (!res.ok) {
                app->locale_update_version.clear();
                app->mode = AppMode::error;
                app->error_title = L"导入失败";
                app->error_detail = res.error;
                app->RequestRepaint();
                return 0;
            }
            // Restore state before optionally applying OBB refresh
            app->mode = app->pre_busy_mode;
            if (!app->locale_update_version.empty()) {
                app->StartInstallOrUninstall(EntryRole::install, true);
                return 0;
            }
            if (app->mode == AppMode::installed || app->mode == AppMode::repair) {
                if (GameMayBeRunning()) {
                    app->ShowToast(std::format(L"已导入 {} 个文件，退出游戏后点修复生效", res.files_imported), 3600);
                } else {
                    app->StartInstallOrUninstall(EntryRole::install, true);
                    return 0;
                }
            } else {
                app->ShowToast(std::format(L"已导入 {} 个译文文件", res.files_imported));
            }
            app->MarkPagesDirty();
            app->RequestRepaint();
            return 0;
        }
        case kMsgLocaleUpdateDone: {
            if (app->locale_worker.joinable()) app->locale_worker.join();
            auto result = std::move(app->pending_locale_update);
            const bool downloaded = !app->locale_update_zip.empty();
            app->mode = app->pre_busy_mode;
            if (result.status == LocaleUpdateStatus::error) {
                app->RemoveLocaleUpdateZip();
                const auto* title = downloaded ? L"下载译文失败" : L"检查译文更新失败";
                app->ShowToast(std::format(L"{}：{}", title, result.error), 5000);
            } else if (downloaded) {
                if (GameMayBeRunning()) {
                    app->RemoveLocaleUpdateZip();
                    app->locale_offer = std::move(result);
                    app->ShowToast(L"请先退出正在运行的游戏");
                } else {
                    app->locale_update_version = std::move(result.version);
                    app->StartPackImport(app->locale_update_zip.wstring());
                }
            } else if (result.status == LocaleUpdateStatus::up_to_date) {
                app->ShowToast(app->mode == AppMode::repair
                    ? std::format(L"已下载译文（{}），请先修复汉化", result.version)
                    : std::format(L"当前译文已是最新（{}）", result.version));
            } else {
                app->locale_offer = std::move(result);
            }
            app->RequestRepaint();
            return 0;
        }
        default:
            break;
        }
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
};

// =============================================================================
// IDropTarget Implementation for Live Torn-Linen Drop Overlay
// =============================================================================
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

}  // namespace

// =============================================================================
// Public Entry Points
// =============================================================================
int RunManager(const EntryPaths& paths, EntryRole role, ManagerOperation operation) {
    EnablePerMonitorDpiAwareness();
    const HRESULT ole_hr = OleInitialize(nullptr);
    if (FAILED(ole_hr)) {
        return ReportLauncherError(2, L"无法初始化窗口运行环境。", std::to_wstring(static_cast<unsigned long>(ole_hr)));
    }

    int exit_code = 0;
    {
        SpellbookApp app(paths, role, operation);
        if (!app.InitStaticAssetsAndFactories()) {
            OleUninitialize();
            return ReportLauncherError(2, L"无法加载汉化管理器图形资源。", L"Direct2D / WIC 资源初始化失败。");
        }
        app.LoadSettingsFromDisk();

        const HINSTANCE inst = GetModuleHandleW(nullptr);
        WNDCLASSEXW wc{sizeof(wc)};
        wc.style = CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS;
        wc.lpfnWndProc = SpellbookApp::WndProc;
        wc.hInstance = inst;
        wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(IDI_SFH_APP_ICON));
        wc.hIconSm = static_cast<HICON>(LoadImageW(inst, MAKEINTRESOURCEW(IDI_SFH_APP_ICON), IMAGE_ICON,
                                                   GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), 0));
        wc.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));  // IDC_ARROW
        wc.lpszClassName = kWindowClass;
        RegisterClassExW(&wc);

        POINT cursor{};
        GetCursorPos(&cursor);
        HMONITOR mon = MonitorFromPoint(cursor, MONITOR_DEFAULTTOPRIMARY);
        MONITORINFO mi{sizeof(mi)};
        GetMonitorInfoW(mon, &mi);
        const auto centered_bounds = [](const RECT& work, UINT dpi) {
            const LONG work_w = work.right - work.left, work_h = work.bottom - work.top;
            const LONG w = std::max(1L, std::min({std::lround(1060.0 * dpi / 96.0), work_w - 48,
                                                  std::lround((work_h - 48) * kBookW / kBookH)}));
            const LONG h = std::lround(w * kBookH / kBookW);
            const LONG x = work.left + (work_w - w) / 2, y = work.top + (work_h - h) / 2;
            return RECT{x, y, x + w, y + h};
        };
        const UINT dpi = QueryMonitorDpi(nullptr);
        const RECT bounds = centered_bounds(mi.rcWork, dpi);

        HWND hwnd = CreateWindowExW(
            WS_EX_APPWINDOW,
            kWindowClass,
            kWindowTitle,
            WS_POPUP | WS_MINIMIZEBOX | WS_CLIPCHILDREN,
            bounds.left, bounds.top, bounds.right - bounds.left, bounds.bottom - bounds.top,
            nullptr, nullptr, inst, &app);
        if (!hwnd) {
            const DWORD err = GetLastError();
            UnregisterClassW(kWindowClass, inst);
            OleUninitialize();
            return ReportLauncherError(2, L"无法创建汉化管理器窗口。", std::to_wstring(err));
        }

        const UINT window_dpi = QueryMonitorDpi(hwnd);
        if (dpi != window_dpi && GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &mi)) {
            const auto rect = centered_bounds(mi.rcWork, window_dpi);
            SetWindowPos(hwnd, nullptr, rect.left, rect.top, rect.right - rect.left, rect.bottom - rect.top,
                         SWP_NOZORDER | SWP_NOACTIVATE);
        }
        ShowWindow(hwnd, SW_SHOW);
        UpdateWindow(hwnd);
        app.StartInstallInspection();
        app.StartAsyncAssetLoad();

        MSG msg{};
        while (msg.message != WM_QUIT) {
            if (!app.curl.NeedsContinuousAnimation() || IsIconic(hwnd)) {
                if (GetMessageW(&msg, nullptr, 0, 0) <= 0) break;
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
                continue;
            }
            while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
                if (msg.message == WM_QUIT) break;
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
            if (msg.message == WM_QUIT || !app.curl.NeedsContinuousAnimation()) continue;
            app.curl.TickFine(MonotonicNowMs(), app.reduced_motion, app.spread);
            app.PaintFrame();
            ValidateRect(hwnd, nullptr);
            if (FAILED(DwmFlush())) Sleep(1);
        }
        exit_code = app.exit_code;
        UnregisterClassW(kWindowClass, inst);
    }

    OleUninitialize();
    return exit_code;
}

int ReportLauncherError(int code, const std::wstring& message, const std::wstring& detail, bool show_dialog) {
    const auto text = detail.empty() ? message : message + L"\n\n详情：\n" + detail;
    std::fwprintf(stderr, L"%ls\n", text.c_str());
    if (show_dialog) MessageBoxW(nullptr, text.c_str(), kWindowTitle, MB_OK | MB_ICONERROR);
    return code;
}

}  // namespace sfh::launcher

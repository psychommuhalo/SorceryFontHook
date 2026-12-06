#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include "launcher_manager_ui.h"

#include "launcher_manager_resource_ids.h"
#include "manager_font_builder_ui.h"
#include "manager_glyphs.h"
#include "manager_locale_updater.h"
#include "manager_obb_assets.h"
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
#include <filesystem>
#include <format>
#include <fstream>
#include <mutex>
#include <optional>
#include <random>
#include <set>
#include <string>
#include <string_view>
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
const D2D1_COLOR_F kColItalic = D2D1::ColorF(0x3A2D20, 1.0f);
const D2D1_COLOR_F kColFlagText = D2D1::ColorF(0xF9FBFF, 1.0f);
const D2D1_COLOR_F kColFlagShadow = D2D1::ColorF(0x071136, 0.90f);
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
    {L"自定义构字", 0.618f, HitId::p1_font_builder},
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
    HFONT gdi_edit_font{};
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
    std::uint64_t wheel_lock_until_ms{};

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
    ComPtr<IDWriteFactory> dw_factory;
    ComPtr<IDWriteFactory5> dw_factory5;
    ComPtr<IDWriteInMemoryFontFileLoader> dw_mem_loader;
    ComPtr<IDWriteFontCollection1> dw_font_collection;
    std::wstring font_body_family{L"SimSun"};
    std::wstring font_italic_family{L"SimSun"};

    ComPtr<ID2D1Bitmap> bmp_sp1_left;
    ComPtr<ID2D1Bitmap> bmp_sp2_left;
    ComPtr<ID2D1Bitmap> bmp_sp2_right;
    ComPtr<ID2D1Bitmap> bmp_leaf_right;
    ComPtr<ID2D1Bitmap> bmp_preview_right;
    ComPtr<ID2D1Bitmap> bmp_flag_left;
    ComPtr<ID2D1Bitmap> bmp_flag_right;
    ComPtr<ID2D1Bitmap> bmp_linen_scrap;
    ComPtr<ID2D1Bitmap> bmp_separator;
    ComPtr<ID2D1Bitmap> bmp_feathered_map;
    ComPtr<ID2D1Bitmap> bmp_mon_uninst;
    ComPtr<ID2D1Bitmap> bmp_mon_gal_l;
    ComPtr<ID2D1Bitmap> bmp_mon_gal_r;

    // Unified offscreen 683x1024 page targets (100% identical at rest & during curl -> 0px jump!)
    ComPtr<ID2D1BitmapRenderTarget> page_p0_right_rt;
    ComPtr<ID2D1BitmapRenderTarget> page_p1_left_rt;
    ComPtr<ID2D1BitmapRenderTarget> page_p1_right_rt;
    bool dirty_p0_right{true};
    bool dirty_p1_left{true};
    bool dirty_p1_right{true};

    // Background workers
    std::mutex worker_mu;
    std::thread asset_worker;
    std::thread op_worker;
    std::thread glyph_worker;
    std::thread import_worker;
    std::thread locale_worker;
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
        StopLocaleWorker();
        if (asset_worker.joinable()) asset_worker.join();
        if (op_worker.joinable()) op_worker.join();
        if (glyph_worker.joinable()) glyph_worker.join();
        if (import_worker.joinable()) import_worker.join();
        RemoveLocaleUpdateZip();
        ReleaseDeviceResources();
        if (dw_factory5 && dw_mem_loader) {
            dw_factory5->UnregisterFontFileLoader(dw_mem_loader.Get());
        }
        if (gdi_edit_font) DeleteObject(gdi_edit_font);
        if (gdi_font_body_handle) RemoveFontMemResourceEx(gdi_font_body_handle);
        if (gdi_font_italic_handle) RemoveFontMemResourceEx(gdi_font_italic_handle);
    }

    [[nodiscard]] bool IsBusy() const noexcept { return mode == AppMode::busy; }
    [[nodiscard]] bool CanClose() const noexcept { return !IsBusy() || locale_worker.joinable(); }
    [[nodiscard]] bool CanFlip() const noexcept {
        return mode != AppMode::uninstalled && mode != AppMode::busy;
    }
    [[nodiscard]] bool IsDirty() const noexcept {
        return !SettingsEqual(draft, saved_settings);
    }

    void MarkPagesDirty() noexcept {
        dirty_p0_right = true;
        dirty_p1_left = true;
        dirty_p1_right = true;
    }

    void ShowToast(std::wstring msg, std::uint64_t duration_ms = 2600) {
        toast_text = std::move(msg);
        toast_until_ms = GetTickCount64() + duration_ms;
        if (hwnd) InvalidateRect(hwnd, nullptr, FALSE);
    }

    void RequestRepaint() const noexcept {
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

        auto load_rc_img = [](unsigned int id, bool premul, DecodedImage& dst) {
            std::span<const std::uint8_t> bytes;
            if (LoadModuleRcData(id, bytes)) DecodeWicImage(bytes, premul, dst);
        };
        load_rc_img(IDR_SFH_SP1_LEFT, true, img_sp1_left);
        load_rc_img(IDR_SFH_SP2_LEFT, true, img_sp2_left);
        load_rc_img(IDR_SFH_SP2_RIGHT, true, img_sp2_right);
        load_rc_img(IDR_SFH_LEAF_RIGHT, true, img_leaf_right_premul);
        load_rc_img(IDR_SFH_LEAF_RIGHT, false, img_leaf_right_straight);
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
                                         DWRITE_WORD_WRAPPING wrap = DWRITE_WORD_WRAPPING_NO_WRAP) const {
        ComPtr<IDWriteTextFormat> fmt;
        const wchar_t* family = italic_face ? font_italic_family.c_str() : font_body_family.c_str();
        dw_factory->CreateTextFormat(
            family,
            dw_font_collection.Get(),
            bold ? DWRITE_FONT_WEIGHT_BOLD : DWRITE_FONT_WEIGHT_REGULAR,
            italic_style ? DWRITE_FONT_STYLE_ITALIC : DWRITE_FONT_STYLE_NORMAL,
            DWRITE_FONT_STRETCH_NORMAL,
            px,
            L"zh-CN",
            &fmt);
        if (fmt) {
            fmt->SetTextAlignment(align);
            fmt->SetParagraphAlignment(valign);
            fmt->SetWordWrapping(wrap);
        }
        return fmt;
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
        page_p0_right_rt.Reset();
        page_p1_left_rt.Reset();
        page_p1_right_rt.Reset();
        bmp_sp1_left.Reset();
        bmp_sp2_left.Reset();
        bmp_sp2_right.Reset();
        bmp_leaf_right.Reset();
        bmp_preview_right.Reset();
        bmp_flag_left.Reset();
        bmp_flag_right.Reset();
        bmp_linen_scrap.Reset();
        bmp_separator.Reset();
        bmp_feathered_map.Reset();
        bmp_mon_uninst.Reset();
        bmp_mon_gal_l.Reset();
        bmp_mon_gal_r.Reset();
        rt.Reset();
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
        auto hwnd_props = D2D1::HwndRenderTargetProperties(hwnd, D2D1::SizeU(w, h), D2D1_PRESENT_OPTIONS_NONE);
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
        rt->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
        rt->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);

        bmp_sp1_left = UploadBitmap(img_sp1_left);
        bmp_sp2_left = UploadBitmap(img_sp2_left);
        bmp_sp2_right = UploadBitmap(img_sp2_right);
        bmp_leaf_right = UploadBitmap(img_leaf_right_premul);
        bmp_preview_right = UploadBitmap(img_preview_right);

        UploadObbBitmaps();

        const auto page_px = D2D1::SizeU(static_cast<UINT32>(kPageW), static_cast<UINT32>(kPageH));
        const auto page_dip = D2D1::SizeF(kPageW, kPageH);
        const auto page_fmt = D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED);
        rt->CreateCompatibleRenderTarget(&page_dip, &page_px, &page_fmt, D2D1_COMPATIBLE_RENDER_TARGET_OPTIONS_NONE, &page_p0_right_rt);
        rt->CreateCompatibleRenderTarget(&page_dip, &page_px, &page_fmt, D2D1_COMPATIBLE_RENDER_TARGET_OPTIONS_NONE, &page_p1_left_rt);
        rt->CreateCompatibleRenderTarget(&page_dip, &page_px, &page_fmt, D2D1_COMPATIBLE_RENDER_TARGET_OPTIONS_NONE, &page_p1_right_rt);
        for (auto* target : {page_p0_right_rt.Get(), page_p1_left_rt.Get(), page_p1_right_rt.Get()}) {
            if (target) {
                target->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
                target->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
            }
        }
        MarkPagesDirty();
        return true;
    }

    void UploadObbBitmaps() {
        if (!rt) return;
        bmp_flag_left = UploadBitmap(obb.flag_left);
        bmp_flag_right = UploadBitmap(obb.flag_right);
        bmp_linen_scrap = UploadBitmap(obb.linen_scrap);
        bmp_separator = UploadBitmap(obb.separator);
        bmp_feathered_map = UploadBitmap(obb.feathered_map);
        bmp_mon_uninst = UploadBitmap(page_mon_uninst);
        bmp_mon_gal_l = UploadBitmap(page_mon_gal_l);
        bmp_mon_gal_r = UploadBitmap(page_mon_gal_r);
    }

    // -------------------------------------------------------------------------
    // Install Inspection, Settings Load/Save, & Async Tasks
    // -------------------------------------------------------------------------
    void InspectInstallState() {
        sfh::installer::InstallPaths tpaths{
            paths.directory, paths.launcher_path, paths.directory + L"\\SorceryFontHook",
            paths.directory + L"\\backup"
        };
        const auto manifest = sfh::installer::load_install_manifest(tpaths.resource_root);
        if (!manifest.ok) {
            const bool has_orig = GetFileAttributesW(paths.original_game_path.c_str()) != INVALID_FILE_ATTRIBUTES;
            const auto st = sfh::installer::load_install_state(tpaths.backup_root);
            if (has_orig && st.ok && st.state.phase == "committed") {
                mode = AppMode::installed;
            } else {
                mode = AppMode::uninstalled;
            }
        } else {
            const auto insp = sfh::installer::inspect_installation(tpaths, manifest.manifest);
            if (insp.status == sfh::installer::InstallStatus::installed) {
                mode = AppMode::installed;
            } else if (insp.status == sfh::installer::InstallStatus::vanilla) {
                mode = AppMode::uninstalled;
            } else {
                const bool has_backup = GetFileAttributesW(tpaths.backup_root.c_str()) != INVALID_FILE_ATTRIBUTES;
                const bool has_orig = GetFileAttributesW(paths.original_game_path.c_str()) != INVALID_FILE_ATTRIBUTES;
                mode = (has_backup || has_orig) ? AppMode::repair : AppMode::uninstalled;
            }
        }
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
        if (edit_ini && IsWindowVisible(edit_ini)) {
            SetWindowTextW(edit_ini, ini_text.c_str());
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
        if (!save_manager_settings(paths.directory, draft, err)) {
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
            LoadObbAssetBundle(root, loaded);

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

    void ShuffleMonster(int slot) {
        if (obb.monsters.empty()) return;
        const std::size_t n = obb.monsters.size();
        std::size_t next = rng() % n;
        if (slot == 0) {
            if (n > 1 && next == mon_uninst_idx) next = (next + 1) % n;
            mon_uninst_idx = next;
            DecodedImage raw;
            if (LoadMonsterImage(obb.monsters[next], paths.directory, raw)) {
                ComposeLinearBurnMonsterPage(img_leaf_right_straight, raw, false, page_mon_uninst);
                bmp_mon_uninst = UploadBitmap(page_mon_uninst);
            }
            dirty_p0_right = true;
        } else if (slot == 1) {
            if (n > 1 && (next == mon_gal_left_idx || next == mon_gal_right_idx)) {
                next = (mon_gal_left_idx + 1) % n;
                if (next == mon_gal_right_idx && n > 2) next = (next + 1) % n;
            }
            mon_gal_left_idx = next;
            DecodedImage raw;
            if (LoadMonsterImage(obb.monsters[next], paths.directory, raw)) {
                ComposeLinearBurnMonsterPage(img_leaf_right_straight, raw, true, page_mon_gal_l);
                bmp_mon_gal_l = UploadBitmap(page_mon_gal_l);
            }
        } else if (slot == 2) {
            if (n > 1 && (next == mon_gal_right_idx || next == mon_gal_left_idx)) {
                next = (mon_gal_right_idx + 1) % n;
                if (next == mon_gal_left_idx && n > 2) next = (next + 1) % n;
            }
            mon_gal_right_idx = next;
            DecodedImage raw;
            if (LoadMonsterImage(obb.monsters[next], paths.directory, raw)) {
                ComposeLinearBurnMonsterPage(img_leaf_right_straight, raw, false, page_mon_gal_r);
                bmp_mon_gal_r = UploadBitmap(page_mon_gal_r);
            }
        }
        RequestRepaint();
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
        if (IsBusy() || op_worker.joinable()) return;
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
        if (IsBusy() || import_worker.joinable() || source_path.empty()) return;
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
        if (IsDirty()) {
            if (!SaveDraftSettings(false)) return;
        }
        if (GameMayBeRunning()) {
            ShowToast(L"请先退出正在运行的游戏");
            return;
        }
        if (mode != AppMode::installed) {
            ShowToast(L"请先安装或修复汉化");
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
        ShowToast(L"正在启动游戏…");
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
    // Native Edit Controls for Page 2 Right (1:1 Aligned with Canvas Box)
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

    void UpdateEditFontForWindowSize() {
        RECT rc{};
        GetClientRect(hwnd, &rc);
        const float sy = static_cast<float>(std::max<LONG>(1, rc.bottom - rc.top)) / kBookH;
        const int font_h = -std::max(11, static_cast<int>(std::lround(19.0f * sy)));
        if (gdi_edit_font) DeleteObject(gdi_edit_font);
        gdi_edit_font = CreateFontW(font_h, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                                    DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                    CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_ROMAN,
                                    font_body_family.c_str());
        if (edit_glyph) SendMessageW(edit_glyph, WM_SETFONT, reinterpret_cast<WPARAM>(gdi_edit_font), TRUE);
        if (edit_ini) SendMessageW(edit_ini, WM_SETFONT, reinterpret_cast<WPARAM>(gdi_edit_font), TRUE);
    }

    void PositionEditControl(HWND ed, RectF book_rect) const {
        if (!ed || !hwnd) return;
        RECT rc{};
        GetClientRect(hwnd, &rc);
        const float sx = static_cast<float>(rc.right - rc.left) / kBookW;
        const float sy = static_cast<float>(rc.bottom - rc.top) / kBookH;
        const int x = static_cast<int>(std::lround(book_rect.l * sx));
        const int y = static_cast<int>(std::lround(book_rect.t * sy));
        const int w = std::max(10, static_cast<int>(std::lround((book_rect.r - book_rect.l) * sx)));
        const int h = std::max(10, static_cast<int>(std::lround((book_rect.b - book_rect.t) * sy)));
        MoveWindow(ed, x, y, w, h, TRUE);
    }

    void ShowGlyphEdit() {
        EnsureEditControlsCreated();
        UpdateEditFontForWindowSize();
        HideIniEdit();
        const float rx0 = kSpineX + kPageW * 0.143f;
        const float bw = kPageW * 0.654f;
        PositionEditControl(edit_glyph, {rx0 + 6.0f, kPageH * 0.180f + 6.0f, rx0 + bw - 6.0f, kPageH * 0.180f + 102.0f});
        SetWindowTextW(edit_glyph, glyph_input_text.c_str());
        ShowWindow(edit_glyph, SW_SHOW);
        SetFocus(edit_glyph);
        SendMessageW(edit_glyph, EM_SETSEL, glyph_input_text.size(), glyph_input_text.size());
        dirty_p1_right = true;
        RequestRepaint();
    }

    void ShowIniEdit() {
        EnsureEditControlsCreated();
        UpdateEditFontForWindowSize();
        HideGlyphEdit();
        const float rx0 = kSpineX + kPageW * 0.143f;
        const float bw = kPageW * 0.654f;
        PositionEditControl(edit_ini, {rx0 + 6.0f, kPageH * 0.470f + 6.0f, rx0 + bw - 6.0f, kPageH * 0.470f + 226.0f});
        SetWindowTextW(edit_ini, ini_text.c_str());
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
        const bool changed = (txt != glyph_input_text);
        glyph_input_text = std::move(txt);
        dirty_p1_right = true;
        if (trigger_scan && changed) StartGlyphCheck(false);
    }

    void PullIniEditBox(bool sync_controls) {
        if (!edit_ini) return;
        const int len = GetWindowTextLengthW(edit_ini);
        std::wstring txt(static_cast<std::size_t>(std::max(0, len)) + 1, L'\0');
        const int got = GetWindowTextW(edit_ini, txt.data(), len + 1);
        txt.resize(static_cast<std::size_t>(std::max(0, got)));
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
        if (msg == WM_MOUSEWHEEL && app) {
            app->HideAllEdits();
            SendMessageW(app->hwnd, WM_MOUSEWHEEL, wp, lp);
            return 0;
        }
        return CallWindowProcW(orig, ed, msg, wp, lp);
    }

    // -------------------------------------------------------------------------
    // Direct2D Drawing Helpers
    // -------------------------------------------------------------------------
#ifdef DrawText
#undef DrawText
#endif

    void DrawTextLine(ID2D1RenderTarget* target, const std::wstring& text, IDWriteTextFormat* fmt,
                      const D2D1_RECT_F& rect, D2D1_COLOR_F color, bool emboss_light = false) const {
        if (!target || !fmt || text.empty()) return;
        ComPtr<ID2D1SolidColorBrush> br;
        if (emboss_light) {
            target->CreateSolidColorBrush(kColParchHighlight, &br);
            if (br) {
                auto r2 = rect;
                r2.top += 1.4f;
                r2.bottom += 1.4f;
                target->DrawText(text.c_str(), static_cast<UINT32>(text.size()), fmt, r2, br.Get(),
                                 D2D1_DRAW_TEXT_OPTIONS_CLIP);
            }
            br.Reset();
        }
        target->CreateSolidColorBrush(color, &br);
        if (br) {
            target->DrawText(text.c_str(), static_cast<UINT32>(text.size()), fmt, rect, br.Get(),
                             D2D1_DRAW_TEXT_OPTIONS_CLIP);
        }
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

    void DrawTornPaperScrap(ID2D1RenderTarget* target, const D2D1_RECT_F& r) const {
        // Subtle soft shadow behind torn linen scrap
        ComPtr<ID2D1SolidColorBrush> sh;
        target->CreateSolidColorBrush(D2D1::ColorF(0x160E06, 0.24f), &sh);
        if (sh) {
            target->FillRoundedRectangle(
                D2D1::RoundedRect(D2D1::RectF(r.left + 3.0f, r.top + 5.0f, r.right + 3.0f, r.bottom + 5.0f), 4.0f, 4.0f),
                sh.Get());
        }
        if (bmp_linen_scrap) {
            target->DrawBitmap(bmp_linen_scrap.Get(), r, 1.0f);
        } else {
            ComPtr<ID2D1SolidColorBrush> fill, edge;
            target->CreateSolidColorBrush(D2D1::ColorF(0xF6F0E0, 0.96f), &fill);
            target->CreateSolidColorBrush(D2D1::ColorF(0x5A4834, 0.45f), &edge);
            if (fill) target->FillRectangle(r, fill.Get());
            if (edge) target->DrawRectangle(r, edge.Get(), 1.5f);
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

        const float W = kPageW;
        const float H = kPageH;

        if (mode == AppMode::uninstalled || (mode == AppMode::busy && pre_busy_mode == AppMode::uninstalled)) {
            if (bmp_mon_uninst) {
                t->DrawBitmap(bmp_mon_uninst.Get(), D2D1::RectF(0, 0, W, H));
            } else if (bmp_leaf_right) {
                t->DrawBitmap(bmp_leaf_right.Get(), D2D1::RectF(0, 0, W, H));
            }
            t->EndDraw();
            return;
        }

        if (bmp_leaf_right) t->DrawBitmap(bmp_leaf_right.Get(), D2D1::RectF(0, 0, W, H));
        if (bmp_preview_right) t->DrawBitmap(bmp_preview_right.Get(), D2D1::RectF(0, 0, W, H));

        const bool zh = (draft.language != L"original");
        const float b_vis = std::clamp(draft.font_scale, 0.72f, 1.50f);
        const float m_vis = std::clamp(draft.map_label_scale, 0.72f, 1.60f);

        // 1. Strip Header: 文本预览
        auto fmt_hdr = MakeFormat(false, 21.0f, true, false, DWRITE_TEXT_ALIGNMENT_CENTER);
        DrawTextLine(t, L"文本预览", fmt_hdr.Get(),
                     D2D1::RectF(W * 0.145f, H * 0.107f, W * 0.800f, H * 0.155f), kColHeader);

        // 2. Body + Inline Italic (CorpSrcWinSong) + Centered Crimson Bold-Italic
        t->PushAxisAlignedClip(D2D1::RectF(W * 0.145f, H * 0.158f, W * 0.800f, H * 0.352f),
                               D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
        {
            const float bpx = 18.2f * b_vis;
            const std::wstring body_txt = zh
                ? L"你随军士长缓步走向训练场，路上他用皮革将长棍底端细心包裹起来。"
                : L"You walk toward the yard, wrapping leather around his staff.";
            auto fmt_body = MakeFormat(false, bpx, false, false,
                                       DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_NEAR,
                                       DWRITE_WORD_WRAPPING_WRAP);
            ComPtr<IDWriteTextLayout> layout;
            if (fmt_body && SUCCEEDED(dw_factory->CreateTextLayout(
                    body_txt.c_str(), static_cast<UINT32>(body_txt.size()), fmt_body.Get(),
                    W * 0.610f, H * 0.115f, &layout))) {
                layout->SetLineSpacing(DWRITE_LINE_SPACING_METHOD_UNIFORM, bpx * 1.46f, bpx * 1.15f);
                const DWRITE_TEXT_RANGE ital_range = zh ? DWRITE_TEXT_RANGE{13, 18} : DWRITE_TEXT_RANGE{26, 33};
                layout->SetFontFamilyName(font_italic_family.c_str(), ital_range);
                layout->SetFontStyle(DWRITE_FONT_STYLE_ITALIC, ital_range);
                ComPtr<ID2D1SolidColorBrush> br_body, br_ital;
                t->CreateSolidColorBrush(kColBody, &br_body);
                t->CreateSolidColorBrush(kColItalic, &br_ital);
                if (br_ital) layout->SetDrawingEffect(br_ital.Get(), ital_range);
                if (br_body) {
                    t->DrawTextLayout(D2D1::Point2F(W * 0.165f, H * 0.184f), layout.Get(), br_body.Get());
                }
            }

            const float apx = 17.2f * b_vis;
            auto fmt_alert = MakeFormat(false, apx, true, true, DWRITE_TEXT_ALIGNMENT_CENTER);
            const std::wstring alert_txt = zh
                ? L"左右拖动角色即可调节攻击力度。"
                : L"Drag left or right to set strike power.";
            DrawTextLine(t, alert_txt, fmt_alert.Get(),
                         D2D1::RectF(W * 0.150f, H * 0.282f, W * 0.794f, H * 0.340f), kColAlert);
        }
        t->PopAxisAlignedClip();

        // 3. Bottom Strip: Slate-Blue Italic Choice (click cycles)
        t->PushAxisAlignedClip(D2D1::RectF(W * 0.145f, H * 0.356f, W * 0.800f, H * 0.397f),
                               D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
        {
            static constexpr const wchar_t* kChoicesZh[3] = {L"拔剑出鞘", L"试着施放一道法术", L"悄悄绕开巡逻队"};
            static constexpr const wchar_t* kChoicesEn[3] = {L"Draw your sword", L"Cast a protective spell", L"Slip past the patrol"};
            const std::wstring ch = zh ? kChoicesZh[choice_idx % 3] : kChoicesEn[choice_idx % 3];
            auto fmt_ch = MakeFormat(true, 19.0f * b_vis, true, true, DWRITE_TEXT_ALIGNMENT_CENTER);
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

        if (bmp_flag_left && bmp_flag_right) {
            static constexpr const wchar_t* kShortZh[4] = {L"靠近大门", L"穿越原野", L"走进大门", L"离开村庄"};
            static constexpr const wchar_t* kShortEn[4] = {L"Approach", L"Cross field", L"Enter gate", L"Leave town"};
            static constexpr const wchar_t* kLongZh[4] = {
                L"把自己从水里拖上来", L"沿着林间小径前行", L"克里斯塔坦提外围", L"再次尝试右侧岔路"
            };
            static constexpr const wchar_t* kLongEn[4] = {
                L"Haul yourself out of water", L"Follow the wooded trail",
                L"Khare northern outskirts", L"Try the right-hand fork"
            };

            // Upper-left 4-char flag (NO hover zoom!)
            const float fw1 = W * 0.64f * 0.48f;
            const float fh1 = fw1 * 0.5f;
            const float fx1 = W * 0.155f + W * 0.64f * 0.05f;
            const float fy1 = H * 0.412f + H * 0.298f * 0.11f;
            t->DrawBitmap(bmp_flag_left.Get(), D2D1::RectF(fx1, fy1, fx1 + fw1, fy1 + fh1));

            const float px1 = (zh ? 16.4f : 12.6f) * m_vis;
            auto fmt_f1 = MakeFormat(false, px1, true, false, DWRITE_TEXT_ALIGNMENT_CENTER);
            const std::wstring s1 = zh ? kShortZh[short_flag_idx % 4] : kShortEn[short_flag_idx % 4];
            t->SetTransform(D2D1::Matrix3x2F::Rotation(-1.8f, D2D1::Point2F(0, 0)) *
                            D2D1::Matrix3x2F::Translation(fx1 + fw1 * 0.48f, fy1 + fh1 * 0.31f));
            DrawTextLine(t, s1, fmt_f1.Get(), D2D1::RectF(-fw1 * 0.36f, -32.0f + 1.5f, fw1 * 0.36f, 32.0f + 1.5f), kColFlagShadow);
            DrawTextLine(t, s1, fmt_f1.Get(), D2D1::RectF(-fw1 * 0.36f, -32.0f, fw1 * 0.36f, 32.0f), kColFlagText);
            t->SetTransform(D2D1::Matrix3x2F::Identity());

            // Lower-right longest 9-char flag (2-line wrap, NO hover zoom!)
            const float fw2 = W * 0.64f * 0.54f;
            const float fh2 = fw2 * 0.5f;
            const float fx2 = W * 0.155f + W * 0.64f * 0.96f - fw2;
            const float fy2 = H * 0.412f + H * 0.298f * 0.89f - fh2;
            t->DrawBitmap(bmp_flag_right.Get(), D2D1::RectF(fx2, fy2, fx2 + fw2, fy2 + fh2));

            const float px2 = (zh ? 14.4f : 11.0f) * m_vis;
            auto fmt_f2 = MakeFormat(false, px2, true, false,
                                     DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER,
                                     DWRITE_WORD_WRAPPING_WRAP);
            const std::wstring s2 = zh ? kLongZh[long_flag_idx % 4] : kLongEn[long_flag_idx % 4];
            t->SetTransform(D2D1::Matrix3x2F::Rotation(2.2f, D2D1::Point2F(0, 0)) *
                            D2D1::Matrix3x2F::Translation(fx2 + fw2 * 0.715f, fy2 + fh2 * 0.34f));
            const float box_hw = fw2 * 0.24f;
            const float box_hh = fh2 * 0.30f;
            DrawTextLine(t, s2, fmt_f2.Get(), D2D1::RectF(-box_hw, -box_hh + 1.5f, box_hw, box_hh + 1.5f), kColFlagShadow);
            DrawTextLine(t, s2, fmt_f2.Get(), D2D1::RectF(-box_hw, -box_hh, box_hw, box_hh), kColFlagText);
            t->SetTransform(D2D1::Matrix3x2F::Identity());
        }

        // 5. Crisp Sliders (正文字号 & 地图旗帜)
        auto draw_slider = [&](float x, const wchar_t* label, float val, float vmin, float vmax) {
            const float sw = 204.0f;
            const float y = H * 0.774f;
            auto fmt_l = MakeFormat(false, 20.5f, true, false, DWRITE_TEXT_ALIGNMENT_LEADING);
            auto fmt_r = MakeFormat(false, 20.5f, true, false, DWRITE_TEXT_ALIGNMENT_TRAILING);
            DrawTextLine(t, label, fmt_l.Get(), D2D1::RectF(x, y - 16.0f, x + sw, y + 16.0f), kColInk);
            DrawTextLine(t, std::format(L"{:.2f}×", val), fmt_r.Get(),
                         D2D1::RectF(x, y - 16.0f, x + sw, y + 16.0f), kColMenuBlue);

            const float ty = y + 32.0f;
            const float ratio = std::clamp((val - vmin) / (vmax - vmin), 0.0f, 1.0f);
            ComPtr<ID2D1SolidColorBrush> br_tr, br_fill, br_stroke;
            t->CreateSolidColorBrush(D2D1::ColorF(0x483824, 0.24f), &br_tr);
            t->CreateSolidColorBrush(kColMenuBlue, &br_fill);
            t->CreateSolidColorBrush(D2D1::ColorF(0x4A3822, 1.0f), &br_stroke);
            if (br_tr) t->FillRectangle(D2D1::RectF(x, ty, x + sw, ty + 4.0f), br_tr.Get());
            if (br_fill) t->FillRectangle(D2D1::RectF(x, ty, x + sw * ratio, ty + 4.0f), br_fill.Get());

            const float kx = x + sw * ratio;
            const float ky = ty + 2.0f;
            const D2D1_GRADIENT_STOP stops[3] = {
                {0.0f, D2D1::ColorF(0xFAF3E2, 1.0f)},
                {0.7f, D2D1::ColorF(0xDFC99E, 1.0f)},
                {1.0f, D2D1::ColorF(0x9E7C48, 1.0f)},
            };
            ComPtr<ID2D1GradientStopCollection> gsc;
            ComPtr<ID2D1RadialGradientBrush> knob_br;
            if (SUCCEEDED(t->CreateGradientStopCollection(stops, 3, &gsc)) &&
                SUCCEEDED(t->CreateRadialGradientBrush(
                    D2D1::RadialGradientBrushProperties(D2D1::Point2F(kx, ky), D2D1::Point2F(-2.5f, -3.0f), 9.5f, 9.5f),
                    gsc.Get(), &knob_br))) {
                const auto ell = D2D1::Ellipse(D2D1::Point2F(kx, ky), 9.5f, 9.5f);
                t->FillEllipse(ell, knob_br.Get());
                if (br_stroke) t->DrawEllipse(ell, br_stroke.Get(), 2.0f);
            }
        };
        draw_slider(W * 0.143f, L"正文字号", draft.font_scale, 0.50f, 2.00f);
        draw_slider(W * 0.498f, L"地图旗帜", draft.map_label_scale, 0.50f, 3.00f);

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
        t->EndDraw();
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

        const float W = kPageW;
        const float H = kPageH;

        if (bmp_leaf_right) {
            t->SetTransform(D2D1::Matrix3x2F::Scale(-1.0f, 1.0f) * D2D1::Matrix3x2F::Translation(W, 0.0f));
            t->DrawBitmap(bmp_leaf_right.Get(), D2D1::RectF(0, 0, W, H));
            t->SetTransform(D2D1::Matrix3x2F::Identity());
        }

        // Heading
        auto fmt_h = MakeFormat(false, 25.0f, true, false, DWRITE_TEXT_ALIGNMENT_CENTER);
        DrawTextLine(t, L"设置", fmt_h.Get(),
                     D2D1::RectF(W * 0.195f, H * 0.115f, W * 0.855f, H * 0.165f), kColCrimson);
        DrawSeparator(t, W * 0.20f, H * 0.172f, W * 0.65f);

        auto fmt_lbl = MakeFormat(false, 21.5f, true, false, DWRITE_TEXT_ALIGNMENT_LEADING);
        auto fmt_opt = MakeFormat(false, 18.5f, true, false, DWRITE_TEXT_ALIGNMENT_CENTER);

        struct Segment { const wchar_t* text; float width; };
        auto draw_seg = [&](const wchar_t* label, std::initializer_list<Segment> segments, std::size_t active, float ry) {
            const float y = H * ry;
            DrawTextLine(t, label, fmt_lbl.Get(), D2D1::RectF(W * 0.195f, y - 18.0f, W * 0.60f, y + 18.0f), kColInk);
            const float bh = 36.0f;
            float total_w = 0.0f;
            for (const auto& segment : segments) total_w += segment.width;
            const float x0 = W * 0.852f - total_w;
            const float y0 = y - bh * 0.5f;

            ComPtr<ID2D1SolidColorBrush> bg, stroke, act;
            t->CreateSolidColorBrush(D2D1::ColorF(0xFFFAEC, 0.34f), &bg);
            t->CreateSolidColorBrush(D2D1::ColorF(0x483824, 0.38f), &stroke);
            t->CreateSolidColorBrush(kColMenuBlue, &act);
            if (bg) t->FillRectangle(D2D1::RectF(x0, y0, x0 + total_w, y0 + bh), bg.Get());
            const D2D1_COLOR_F cream = D2D1::ColorF(0xFBF7EC, 1.0f);
            std::size_t index = 0;
            float x = x0;
            for (const auto& segment : segments) {
                const auto rect = D2D1::RectF(x, y0, x + segment.width, y0 + bh);
                const bool selected = index++ == active;
                if (selected && act) t->FillRectangle(rect, act.Get());
                DrawTextLine(t, segment.text, fmt_opt.Get(), rect, selected ? cream : kColInk2);
                x += segment.width;
            }
            if (stroke) t->DrawRectangle(D2D1::RectF(x0, y0, x0 + total_w, y0 + bh), stroke.Get(), 1.5f);
        };

        draw_seg(L"字体渲染", {{L"SDF", 78.0f}, {L"位图", 78.0f}}, draft.font_rendering == L"bitmap", kPage1RenderingY);
        const std::size_t body_style = draft.body_italic_style == L"italic" ? 2 : draft.body_italic_style == L"bold_italic" ? 1 : 0;
        draw_seg(L"正文强调", {{L"粗体", 66.0f}, {L"粗斜", 66.0f}, {L"斜体", 66.0f}}, body_style, kPage1BodyStyleY);
        draw_seg(L"游戏语言", {{L"中文", 80.0f}, {L"English", 92.0f}}, draft.language == L"original", kPage1LanguageY);
        DrawSeparator(t, W * 0.20f, H * 0.375f, W * 0.65f);

        auto draw_switch = [&](const wchar_t* label, bool on, float ry) {
            const float y = H * ry;
            DrawTextLine(t, label, fmt_lbl.Get(), D2D1::RectF(W * 0.195f, y - 18.0f, W * 0.72f, y + 18.0f), kColInk);
            const float sw = 54.0f, sh = 28.0f, r = 14.0f;
            const float x0 = W * 0.852f - sw;
            const float y0 = y - sh * 0.5f;
            const auto rr = D2D1::RoundedRect(D2D1::RectF(x0, y0, x0 + sw, y0 + sh), r, r);

            ComPtr<ID2D1SolidColorBrush> fill, edge, knob;
            t->CreateSolidColorBrush(on ? kColMenuBlue : D2D1::ColorF(0x483824, 0.16f), &fill);
            t->CreateSolidColorBrush(on ? D2D1::ColorF(0x1B325E, 1.0f) : D2D1::ColorF(0x483824, 0.44f), &edge);
            t->CreateSolidColorBrush(D2D1::ColorF(0xFBF6E8, 1.0f), &knob);
            if (fill) t->FillRoundedRectangle(rr, fill.Get());
            if (edge) t->DrawRoundedRectangle(rr, edge.Get(), 1.5f);
            const float kx = on ? (x0 + sw - r) : (x0 + r);
            if (knob) t->FillEllipse(D2D1::Ellipse(D2D1::Point2F(kx, y), 10.5f, 10.5f), knob.Get());
        };

        draw_switch(L"语言选择器", draft.show_selector.value_or(false), kPage1SelectorY);
        draw_switch(L"标点修正", draft.punctuation_cleanup.value_or(true), kPage1PunctuationY);
        draw_switch(L"动态模板句", draft.dynamic_sentence_layout.value_or(true), kPage1DynamicY);
        DrawSeparator(t, W * 0.20f, H * 0.576f, W * 0.65f);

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
        t->EndDraw();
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

        const float W = kPageW;
        const float H = kPageH;
        const float x0 = W * 0.143f;
        const float bw = W * 0.654f;

        if (bmp_leaf_right) t->DrawBitmap(bmp_leaf_right.Get(), D2D1::RectF(0, 0, W, H));

        auto fmt_sec = MakeFormat(false, 23.5f, true, false, DWRITE_TEXT_ALIGNMENT_LEADING);
        auto fmt_rbtn = MakeFormat(false, 19.5f, true, false, DWRITE_TEXT_ALIGNMENT_TRAILING);

        // Top: 缺字检测
        DrawTextLine(t, L"缺字检测", fmt_sec.Get(),
                     D2D1::RectF(x0, H * 0.125f, x0 + bw * 0.5f, H * 0.165f), kColCrimson);
        DrawTextLine(t, L"扫描汉化包", fmt_rbtn.Get(),
                     D2D1::RectF(x0 + bw * 0.45f, H * 0.125f, x0 + bw, H * 0.165f),
                     hover_hit == HitId::p1_glyph_scan ? kColMenuBlueHi : kColMenuBlue);

        const auto gbox = D2D1::RectF(x0, H * 0.180f, x0 + bw, H * 0.180f + 108.0f);
        const bool g_editing = (edit_glyph && IsWindowVisible(edit_glyph));
        {
            ComPtr<ID2D1SolidColorBrush> fill, edge;
            t->CreateSolidColorBrush(g_editing ? D2D1::ColorF(0xF7F1E2, 0.94f) : D2D1::ColorF(0x443420, 0.065f), &fill);
            t->CreateSolidColorBrush(g_editing ? kColMenuBlue : D2D1::ColorF(0x483824, 0.26f), &edge);
            if (fill) t->FillRectangle(gbox, fill.Get());
            if (edge) t->DrawRectangle(gbox, edge.Get(), 1.5f);
        }
        if (!g_editing) {
            auto fmt_gtxt = MakeFormat(false, 19.5f, false, false,
                                       DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_NEAR,
                                       DWRITE_WORD_WRAPPING_WRAP);
            DrawTextLine(t, glyph_input_text, fmt_gtxt.Get(),
                         D2D1::RectF(gbox.left + 12.0f, gbox.top + 10.0f, gbox.right - 12.0f, gbox.bottom - 8.0f),
                         kColInk);
        }

        // Missing-glyph summary strictly in ink black (#241D15)
        auto fmt_sum = MakeFormat(false, 19.5f, true, false, DWRITE_TEXT_ALIGNMENT_LEADING);
        DrawTextLine(t, glyph_summary, fmt_sum.Get(),
                     D2D1::RectF(x0, H * 0.294f, x0 + bw, H * 0.334f), kColInk);

        DrawSeparator(t, W * 0.15f, H * 0.365f, W * 0.65f);

        // Bottom: 配置编辑
        auto fmt_reset = MakeFormat(false, 18.5f, true, false, DWRITE_TEXT_ALIGNMENT_TRAILING);
        DrawTextLine(t, L"配置编辑", fmt_sec.Get(),
                     D2D1::RectF(x0, H * 0.415f, x0 + bw * 0.5f, H * 0.455f), kColCrimson);
        DrawTextLine(t, L"恢复默认", fmt_reset.Get(),
                     D2D1::RectF(x0 + bw * 0.45f, H * 0.415f, x0 + bw, H * 0.455f),
                     hover_hit == HitId::p1_ini_reset ? kColInk2Hi : kColInk2);

        const auto ibox = D2D1::RectF(x0, H * 0.470f, x0 + bw, H * 0.470f + 232.0f);
        const bool i_editing = (edit_ini && IsWindowVisible(edit_ini));
        {
            ComPtr<ID2D1SolidColorBrush> fill, edge;
            t->CreateSolidColorBrush(i_editing ? D2D1::ColorF(0xF7F1E2, 0.94f) : D2D1::ColorF(0x443420, 0.065f), &fill);
            t->CreateSolidColorBrush(i_editing ? kColMenuBlue : D2D1::ColorF(0x483824, 0.26f), &edge);
            if (fill) t->FillRectangle(ibox, fill.Get());
            if (edge) t->DrawRectangle(ibox, edge.Get(), 1.5f);
        }
        if (!i_editing) {
            auto fmt_ini = MakeFormat(false, 16.5f, false, false,
                                      DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_NEAR,
                                      DWRITE_WORD_WRAPPING_NO_WRAP);
            ComPtr<IDWriteTextLayout> layout;
            if (fmt_ini && SUCCEEDED(dw_factory->CreateTextLayout(
                    ini_text.c_str(), static_cast<UINT32>(ini_text.size()), fmt_ini.Get(),
                    bw - 24.0f, 218.0f, &layout))) {
                layout->SetLineSpacing(DWRITE_LINE_SPACING_METHOD_UNIFORM, 23.5f, 18.5f);
                ComPtr<ID2D1SolidColorBrush> br;
                t->CreateSolidColorBrush(kColInk, &br);
                if (br) {
                    t->PushAxisAlignedClip(ibox, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
                    t->DrawTextLayout(D2D1::Point2F(ibox.left + 12.0f, ibox.top + 10.0f), layout.Get(), br.Get());
                    t->PopAxisAlignedClip();
                }
            }
        }

        DrawTextLine(t, L"正文强调预览", fmt_sec.Get(),
                     D2D1::RectF(x0, H * 0.726f, x0 + bw, H * 0.766f), kColCrimson);
        const bool italic = draft.body_italic_style == L"italic";
        const bool slanted = italic || draft.body_italic_style == L"bold_italic";
        auto fmt_emphasis = MakeFormat(italic, 23.0f, !italic, slanted);
        DrawTextLine(t, L"你随军士长缓步走向训练场。", fmt_emphasis.Get(),
                     D2D1::RectF(x0, H * 0.773f, x0 + bw, H * 0.823f), kColBody);

        if (IsDirty()) {
            auto fmt_act = MakeFormat(false, 19.5f, true, false, DWRITE_TEXT_ALIGNMENT_LEADING);
            DrawTextLine(t, L"撤销", fmt_act.Get(),
                         D2D1::RectF(x0, H * 0.850f, W * 0.230f, H * 0.892f),
                         hover_hit == HitId::p1_r_revert ? kColInk2Hi : kColInk2);
            DrawTextLine(t, L"保存", fmt_act.Get(),
                         D2D1::RectF(W * 0.244f, H * 0.850f, W * 0.340f, H * 0.892f),
                         hover_hit == HitId::p1_r_save ? kColCrimsonHi : kColCrimson);
        }
        t->EndDraw();
    }

    // -------------------------------------------------------------------------
    // Page 0 Left (Menu, Inline Uninstall Confirm, Torn-Linen Notice, Arch Status)
    // -------------------------------------------------------------------------
    void DrawPage0LeftContent(ID2D1RenderTarget* t) const {
        // Inner carved frame on Page 0 Left (matches .sb-inner-left in v8)
        const float ix0 = kPageW * 0.164f;
        const float ix1 = kPageW * (1.0f - 0.112f);
        const float iy0 = kPageH * 0.094f;
        const float iy1 = kPageH * (1.0f - 0.092f);
        const float iw = ix1 - ix0;
        const float ih = iy1 - iy0;
        const float cx = (ix0 + ix1) * 0.5f;

        auto fmt_menu = MakeFormat(false, 31.0f, true, false, DWRITE_TEXT_ALIGNMENT_CENTER);
        auto fmt_sub = MakeFormat(false, 26.5f, true, false, DWRITE_TEXT_ALIGNMENT_CENTER);
        auto fmt_link = MakeFormat(false, 23.0f, true, false, DWRITE_TEXT_ALIGNMENT_CENTER);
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
            const float ys[4] = {
                iy0 + ih * 0.370f,
                iy0 + ih * 0.482f,
                iy0 + ih * 0.594f,
                iy0 + ih * 0.706f,
            };
            const bool need_repair = (mode == AppMode::repair || mode == AppMode::error);
            const wchar_t* primary_txt = need_repair ? L"修复汉化" : L"启动游戏";
            D2D1_COLOR_F c0 = need_repair
                ? ((hover_hit == HitId::inst_primary && !IsBusy()) ? kColCrimsonHi : kColCrimson)
                : ((hover_hit == HitId::inst_primary && !IsBusy()) ? kColMenuBlueHi : kColMenuBlue);
            c0.a *= disabled_a;
            D2D1_COLOR_F c1 = (hover_hit == HitId::inst_repair && !IsBusy()) ? kColMenuBlueHi : kColMenuBlue;
            c1.a *= disabled_a;
            D2D1_COLOR_F c2 = (hover_hit == HitId::inst_import && !IsBusy()) ? kColMenuBlueHi : kColMenuBlue;
            c2.a *= disabled_a;

            DrawTextLine(t, primary_txt, fmt_menu.Get(), D2D1::RectF(ix0, ys[0] - 26.0f, ix1, ys[0] + 26.0f), c0, true);
            DrawSeparator(t, cx - iw * 0.30f, (ys[0] + ys[1]) * 0.5f, iw * 0.60f, 3.0f);
            DrawTextLine(t, L"修复", fmt_menu.Get(), D2D1::RectF(ix0, ys[1] - 26.0f, ix1, ys[1] + 26.0f), c1, true);
            DrawSeparator(t, cx - iw * 0.30f, (ys[1] + ys[2]) * 0.5f, iw * 0.60f, 3.0f);
            const auto menu_mode = IsBusy() ? pre_busy_mode : mode;
            if (menu_mode == AppMode::installed || menu_mode == AppMode::repair) {
                D2D1_COLOR_F cu = (hover_hit == HitId::inst_update && !IsBusy()) ? kColMenuBlueHi : kColMenuBlue;
                D2D1_COLOR_F cr = locale_offer
                    ? ((hover_hit == HitId::inst_update_cancel) ? kColInk2Hi : kColInk2) : c2;
                cu.a *= disabled_a;
                DrawTextLine(t, locale_offer ? L"立即更新" : L"在线更新", fmt_link.Get(),
                             D2D1::RectF(ix0 + iw * 0.10f, ys[2] - 24.0f, cx - 10.0f, ys[2] + 24.0f), cu, true);
                DrawTextLine(t, L"·", fmt_link.Get(),
                             D2D1::RectF(cx - 14.0f, ys[2] - 24.0f, cx + 14.0f, ys[2] + 24.0f), kColSubtle);
                DrawTextLine(t, locale_offer ? L"取消" : L"导入", fmt_link.Get(),
                             D2D1::RectF(cx + 10.0f, ys[2] - 24.0f, ix1 - iw * 0.10f, ys[2] + 24.0f), cr, true);
            } else {
                DrawTextLine(t, L"导入", fmt_menu.Get(), D2D1::RectF(ix0, ys[2] - 26.0f, ix1, ys[2] + 26.0f), c2, true);
            }
            DrawSeparator(t, cx - iw * 0.30f, (ys[2] + ys[3]) * 0.5f, iw * 0.60f, 3.0f);

            if (!uninstall_confirm) {
                D2D1_COLOR_F c3 = (hover_hit == HitId::inst_uninstall && !IsBusy()) ? kColCrimsonHi : kColSubtle;
                c3.a *= disabled_a;
                DrawTextLine(t, L"卸载", fmt_sub.Get(), D2D1::RectF(ix0, ys[3] - 24.0f, ix1, ys[3] + 24.0f), c3, true);
            } else {
                D2D1_COLOR_F cy = (hover_hit == HitId::inst_confirm_yes && !IsBusy()) ? kColCrimsonHi : kColCrimson;
                D2D1_COLOR_F cn = (hover_hit == HitId::inst_confirm_no && !IsBusy()) ? kColInk2Hi : kColInk2;
                cy.a *= disabled_a;
                cn.a *= disabled_a;
                DrawTextLine(t, L"确认卸载", fmt_link.Get(),
                             D2D1::RectF(ix0 + iw * 0.10f, ys[3] - 24.0f, cx - 10.0f, ys[3] + 24.0f), cy, true);
                DrawTextLine(t, L"·", fmt_link.Get(),
                             D2D1::RectF(cx - 14.0f, ys[3] - 24.0f, cx + 14.0f, ys[3] + 24.0f), kColSubtle);
                DrawTextLine(t, L"取消", fmt_link.Get(),
                             D2D1::RectF(cx + 10.0f, ys[3] - 24.0f, ix1 - iw * 0.10f, ys[3] + 24.0f), cn, true);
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

    void DrawConicalCurlOverlay(ID2D1RenderTarget* t, ID2D1Bitmap* front_bmp, ID2D1Bitmap* back_bmp) const {
        if (!front_bmp) return;
        const CurlGeometry g = ComputeCurlGeometry(curl.ax, curl.ay);
        if (g.flat_front) {
            t->DrawBitmap(front_bmp, D2D1::RectF(kSpineX, 0.0f, kSpineX + kPageW, kPageH));
            return;
        }

        // 1. Soft cast shadow onto revealed right page underneath
        if (auto peel_geo = BuildPolyGeometry(g.peeled_poly)) {
            const float shadow_w = 34.0f + g.arch_lift * 62.0f;
            const D2D1_GRADIENT_STOP stops[3] = {
                {0.00f, D2D1::ColorF(0x140E07, 0.36f + g.arch_lift * 0.16f)},
                {0.28f, D2D1::ColorF(0x140E07, 0.16f + g.arch_lift * 0.08f)},
                {1.00f, D2D1::ColorF(0x140E07, 0.0f)},
            };
            ComPtr<ID2D1GradientStopCollection> gsc;
            ComPtr<ID2D1LinearGradientBrush> sg;
            if (SUCCEEDED(t->CreateGradientStopCollection(stops, 3, &gsc)) &&
                SUCCEEDED(t->CreateLinearGradientBrush(
                    D2D1::LinearGradientBrushProperties(
                        D2D1::Point2F(g.mx, g.my),
                        D2D1::Point2F(g.mx + g.nx * shadow_w, g.my + g.ny * shadow_w)),
                    gsc.Get(), &sg))) {
                t->FillGeometry(peel_geo.Get(), sg.Get());
            }
        }

        // 2. Remaining flat front sheet + soft crease shadow
        if (auto front_geo = BuildPolyGeometry(g.front_poly)) {
            ComPtr<ID2D1Layer> layer;
            if (SUCCEEDED(t->CreateLayer(&layer))) {
                t->PushLayer(D2D1::LayerParameters(D2D1::InfiniteRect(), front_geo.Get()), layer.Get());
                t->DrawBitmap(front_bmp, D2D1::RectF(kSpineX, 0.0f, kSpineX + kPageW, kPageH));
                const float crease_w = 16.0f + g.arch_lift * 18.0f;
                const D2D1_GRADIENT_STOP stops[3] = {
                    {0.00f, D2D1::ColorF(0x20160A, 0.20f)},
                    {0.45f, D2D1::ColorF(0x20160A, 0.05f)},
                    {1.00f, D2D1::ColorF(0x20160A, 0.0f)},
                };
                ComPtr<ID2D1GradientStopCollection> gsc;
                ComPtr<ID2D1LinearGradientBrush> fg;
                if (SUCCEEDED(t->CreateGradientStopCollection(stops, 3, &gsc)) &&
                    SUCCEEDED(t->CreateLinearGradientBrush(
                        D2D1::LinearGradientBrushProperties(
                            D2D1::Point2F(g.mx, g.my),
                            D2D1::Point2F(g.mx - g.nx * crease_w, g.my - g.ny * crease_w)),
                        gsc.Get(), &fg))) {
                    t->FillRectangle(D2D1::RectF(kLeafX0, kLeafY0, kLeafX1, kLeafY1), fg.Get());
                }
                t->PopLayer();
            }
        }

        // 3. Curled-over back face (soft layered drop shadow + Householder-reflected back sheet + cylindrical highlight)
        if (auto back_geo = BuildPolyGeometry(g.back_poly)) {
            D2D1_MATRIX_3X2_F saved_xf{};
            t->GetTransform(&saved_xf);

            // Multi-step feathered shadow cast by lifted sheet
            for (int step = 3; step >= 1; --step) {
                const float dist = (4.0f + g.arch_lift * 7.0f) * static_cast<float>(step);
                const float alpha = (0.14f + g.arch_lift * 0.06f) / static_cast<float>(step);
                ComPtr<ID2D1SolidColorBrush> sh;
                t->CreateSolidColorBrush(D2D1::ColorF(0x120C06, alpha), &sh);
                if (sh) {
                    t->SetTransform(D2D1::Matrix3x2F::Translation(-g.nx * dist, -g.ny * dist) * saved_xf);
                    t->FillGeometry(back_geo.Get(), sh.Get());
                }
            }
            t->SetTransform(saved_xf);

            // Warm paper base + reflected back page clipped to back_geo
            ComPtr<ID2D1Layer> layer;
            if (SUCCEEDED(t->CreateLayer(&layer))) {
                t->PushLayer(D2D1::LayerParameters(D2D1::InfiniteRect(), back_geo.Get()), layer.Get());

                ComPtr<ID2D1SolidColorBrush> paper;
                t->CreateSolidColorBrush(D2D1::ColorF(0xDCD0B8, 0.96f), &paper);
                if (paper) t->FillGeometry(back_geo.Get(), paper.Get());

                if (back_bmp) {
                    // Direct2D uses row-vector convention p' = p * M:
                    // First mirror X: [0..683] -> [kSpineX+683 .. kSpineX], then reflect across fold line!
                    const float mdn = g.mx * g.nx + g.my * g.ny;
                    const D2D1_MATRIX_3X2_F m_reflect = D2D1::Matrix3x2F(
                        1.0f - 2.0f * g.nx * g.nx, -2.0f * g.nx * g.ny,
                        -2.0f * g.nx * g.ny,       1.0f - 2.0f * g.ny * g.ny,
                        2.0f * mdn * g.nx,         2.0f * mdn * g.ny);
                    const D2D1_MATRIX_3X2_F m_flip =
                        D2D1::Matrix3x2F::Scale(-1.0f, 1.0f) *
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
                ComPtr<ID2D1GradientStopCollection> gsc;
                ComPtr<ID2D1LinearGradientBrush> cg;
                if (SUCCEEDED(t->CreateGradientStopCollection(stops, 5, &gsc)) &&
                    SUCCEEDED(t->CreateLinearGradientBrush(
                        D2D1::LinearGradientBrushProperties(
                            D2D1::Point2F(g.mx, g.my),
                            D2D1::Point2F(g.mx - g.nx * curl_band, g.my - g.ny * curl_band)),
                        gsc.Get(), &cg))) {
                    t->FillRectangle(D2D1::RectF(0.0f, 0.0f, kBookW, kBookH), cg.Get());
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
        RenderPage0RightIfNeeded();
        RenderPage1LeftIfNeeded();
        RenderPage1RightIfNeeded();

        ComPtr<ID2D1Bitmap> p0_r_bmp, p1_l_bmp, p1_r_bmp;
        if (page_p0_right_rt) page_p0_right_rt->GetBitmap(&p0_r_bmp);
        if (page_p1_left_rt) page_p1_left_rt->GetBitmap(&p1_l_bmp);
        if (page_p1_right_rt) page_p1_right_rt->GetBitmap(&p1_r_bmp);

        RECT rc{};
        GetClientRect(hwnd, &rc);
        const float cw = static_cast<float>(std::max<LONG>(1, rc.right - rc.left));
        const float ch = static_cast<float>(std::max<LONG>(1, rc.bottom - rc.top));

        rt->BeginDraw();
        rt->SetTransform(D2D1::Matrix3x2F::Scale(cw / kBookW, ch / kBookH));
        rt->Clear(D2D1::ColorF(0x18130E, 1.0f));

        const int show_left = curl.active ? curl.pair : spread;
        const int show_right = curl.active ? (curl.pair + 1) : spread;

        // 1. Base Outer Covers
        if (auto* left_cov = (show_left == 0 ? bmp_sp1_left.Get() : bmp_sp2_left.Get())) {
            rt->DrawBitmap(left_cov, D2D1::RectF(0.0f, 0.0f, kPageW, kPageH));
        }
        if (bmp_sp2_right) {
            rt->DrawBitmap(bmp_sp2_right.Get(), D2D1::RectF(kSpineX, 0.0f, kBookW, kPageH));
        }

        // 2. Base Left Page Content
        if (show_left == 0) {
            DrawPage0LeftContent(rt.Get());
        } else if (show_left == 1 && p1_l_bmp) {
            rt->DrawBitmap(p1_l_bmp.Get(), D2D1::RectF(0.0f, 0.0f, kPageW, kPageH));
        } else if (show_left == 2 && bmp_mon_gal_l) {
            rt->DrawBitmap(bmp_mon_gal_l.Get(), D2D1::RectF(0.0f, 0.0f, kPageW, kPageH));
        }

        // 3. Base Right Page Content
        if (show_right == 0 && p0_r_bmp) {
            rt->DrawBitmap(p0_r_bmp.Get(), D2D1::RectF(kSpineX, 0.0f, kSpineX + kPageW, kPageH));
        } else if (show_right == 1 && p1_r_bmp) {
            rt->DrawBitmap(p1_r_bmp.Get(), D2D1::RectF(kSpineX, 0.0f, kSpineX + kPageW, kPageH));
        } else if (show_right == 2 && bmp_mon_gal_r) {
            rt->DrawBitmap(bmp_mon_gal_r.Get(), D2D1::RectF(kSpineX, 0.0f, kSpineX + kPageW, kPageH));
        }

        // 4. Conical Soft-Paper Curl Layer (if active)
        if (curl.active) {
            ID2D1Bitmap* front_bmp = (curl.pair == 0) ? p0_r_bmp.Get() : p1_r_bmp.Get();
            ID2D1Bitmap* back_bmp = (curl.pair == 0)
                ? p1_l_bmp.Get()
                : (bmp_mon_gal_l ? bmp_mon_gal_l.Get() : bmp_leaf_right.Get());
            DrawConicalCurlOverlay(rt.Get(), front_bmp, back_bmp);
        }

        // 5. Discreet Top-Right Window Buttons (top: 2.0%, right: 2.2% — zero content overlap)
        auto draw_win_btn = [&](float cx, float cy, bool is_close, bool hovered, bool disabled) {
            const float r = 17.5f;
            D2D1_COLOR_F bg_col = D2D1::ColorF(0x261C10, 0.34f);
            D2D1_COLOR_F fg_col = D2D1::ColorF(0xFAF3E2, 0.88f);
            if (disabled) {
                bg_col.a *= 0.35f;
                fg_col.a *= 0.35f;
            } else if (hovered) {
                bg_col = is_close ? D2D1::ColorF(0xA8251F, 0.84f) : D2D1::ColorF(0x261C10, 0.56f);
                fg_col = D2D1::ColorF(0xFFFBF0, 1.0f);
            }
            ComPtr<ID2D1SolidColorBrush> bg, fg;
            rt->CreateSolidColorBrush(bg_col, &bg);
            rt->CreateSolidColorBrush(fg_col, &fg);
            if (bg) rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), r, r), bg.Get());
            if (fg) {
                if (is_close) {
                    rt->DrawLine(D2D1::Point2F(cx - 5.5f, cy - 5.5f), D2D1::Point2F(cx + 5.5f, cy + 5.5f), fg.Get(), 2.2f);
                    rt->DrawLine(D2D1::Point2F(cx + 5.5f, cy - 5.5f), D2D1::Point2F(cx - 5.5f, cy + 5.5f), fg.Get(), 2.2f);
                } else {
                    rt->DrawLine(D2D1::Point2F(cx - 6.0f, cy), D2D1::Point2F(cx + 6.0f, cy), fg.Get(), 2.2f);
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
            const float cx = (ix0 + ix1) * 0.5f;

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
            const float ys[4] = {
                iy0 + ih * 0.370f, iy0 + ih * 0.482f, iy0 + ih * 0.594f, iy0 + ih * 0.706f
            };
            if (!IsBusy()) {
                if (RectF{ix0 + 30.0f, ys[0] - 28.0f, ix1 - 30.0f, ys[0] + 28.0f}.contains(bx, by)) return HitId::inst_primary;
                if (RectF{ix0 + 30.0f, ys[1] - 28.0f, ix1 - 30.0f, ys[1] + 28.0f}.contains(bx, by)) return HitId::inst_repair;
                if (mode == AppMode::installed || mode == AppMode::repair) {
                    if (RectF{ix0 + iw * 0.10f, ys[2] - 26.0f, cx - 8.0f, ys[2] + 26.0f}.contains(bx, by)) return HitId::inst_update;
                    if (RectF{cx + 8.0f, ys[2] - 26.0f, ix1 - iw * 0.10f, ys[2] + 26.0f}.contains(bx, by)) {
                        return locale_offer ? HitId::inst_update_cancel : HitId::inst_import;
                    }
                } else if (RectF{ix0 + 30.0f, ys[2] - 28.0f, ix1 - 30.0f, ys[2] + 28.0f}.contains(bx, by)) {
                    return HitId::inst_import;
                }
                if (!uninstall_confirm) {
                    if (RectF{ix0 + 50.0f, ys[3] - 26.0f, ix1 - 50.0f, ys[3] + 26.0f}.contains(bx, by)) return HitId::inst_uninstall;
                } else {
                    if (RectF{ix0 + iw * 0.10f, ys[3] - 26.0f, cx - 8.0f, ys[3] + 26.0f}.contains(bx, by)) return HitId::inst_confirm_yes;
                    if (RectF{cx + 8.0f, ys[3] - 26.0f, ix1 - iw * 0.10f, ys[3] + 26.0f}.contains(bx, by)) return HitId::inst_confirm_no;
                }
            }
            if (mode == AppMode::error) {
                const RectF er{ix1 - iw * 0.03f - 114.0f, iy1 - ih * 0.195f, ix1 - iw * 0.03f, iy1 - ih * 0.085f};
                if (er.contains(bx, by)) return HitId::error_copy;
            }

            // Spread 0 Right Page interactive targets
            const float rx = bx - kSpineX;
            if (rx >= 0.0f) {
                if (RectF{kPageW * 0.145f, kPageH * 0.354f, kPageW * 0.800f, kPageH * 0.400f}.contains(rx, by)) return HitId::p0_choice;
                const float fw1 = kPageW * 0.64f * 0.48f, fh1 = fw1 * 0.5f;
                const float fx1 = kPageW * 0.155f + kPageW * 0.64f * 0.05f;
                const float fy1 = kPageH * 0.412f + kPageH * 0.298f * 0.11f;
                if (RectF{fx1, fy1, fx1 + fw1, fy1 + fh1}.contains(rx, by)) return HitId::p0_flag_short;

                const float fw2 = kPageW * 0.64f * 0.54f, fh2 = fw2 * 0.5f;
                const float fx2 = kPageW * 0.155f + kPageW * 0.64f * 0.96f - fw2;
                const float fy2 = kPageH * 0.412f + kPageH * 0.298f * 0.89f - fh2;
                if (RectF{fx2, fy2, fx2 + fw2, fy2 + fh2}.contains(rx, by)) return HitId::p0_flag_long;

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
                const float x0 = kPageW * 0.143f;
                const float bw = kPageW * 0.654f;
                if (RectF{x0 + bw - 140.0f, kPageH * 0.120f, x0 + bw + 8.0f, kPageH * 0.168f}.contains(rx, by)) return HitId::p1_glyph_scan;
                if (RectF{x0, kPageH * 0.180f, x0 + bw, kPageH * 0.180f + 108.0f}.contains(rx, by)) return HitId::p1_glyph_box;
                if (RectF{x0, kPageH * 0.292f, x0 + bw, kPageH * 0.338f}.contains(rx, by)) return HitId::p1_glyph_summary;
                if (RectF{x0 + bw - 120.0f, kPageH * 0.410f, x0 + bw + 8.0f, kPageH * 0.458f}.contains(rx, by)) return HitId::p1_ini_reset;
                if (RectF{x0, kPageH * 0.470f, x0 + bw, kPageH * 0.470f + 232.0f}.contains(rx, by)) return HitId::p1_ini_box;
                if (IsDirty()) {
                    if (RectF{x0 - 6.0f, kPageH * 0.848f, kPageW * 0.228f, kPageH * 0.896f}.contains(rx, by)) return HitId::p1_r_revert;
                    if (RectF{kPageW * 0.236f, kPageH * 0.848f, kPageW * 0.338f, kPageH * 0.896f}.contains(rx, by)) return HitId::p1_r_save;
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
                SyncIniTextFromDraft();
                MarkPagesDirty();
                RequestRepaint();
            }
        } else if (active_slider_map) {
            const float x0 = kPageW * 0.498f;
            const float ratio = std::clamp((rx - x0) / 204.0f, 0.0f, 1.0f);
            const float snapped = std::round((0.50f + ratio * 2.50f) * 20.0f) / 20.0f;
            if (std::fabs(draft.map_label_scale - snapped) > 0.001f) {
                draft.map_label_scale = snapped;
                SyncIniTextFromDraft();
                MarkPagesDirty();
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
        if (hit != hover_hit) {
            const HitId prev = hover_hit;
            hover_hit = hit;
            if (prev == HitId::p0_choice || hit == HitId::p0_choice ||
                prev == HitId::p0_revert || hit == HitId::p0_revert ||
                prev == HitId::p0_save || hit == HitId::p0_save) {
                dirty_p0_right = true;
            }
            if (prev == HitId::p1_font_builder || hit == HitId::p1_font_builder ||
                prev == HitId::p1_open_log || hit == HitId::p1_open_log ||
                prev == HitId::p1_open_dir || hit == HitId::p1_open_dir ||
                prev == HitId::p1_copy_diag || hit == HitId::p1_copy_diag ||
                prev == HitId::p1_revert || hit == HitId::p1_revert ||
                prev == HitId::p1_save || hit == HitId::p1_save) {
                dirty_p1_left = true;
            }
            if (prev == HitId::p1_glyph_scan || hit == HitId::p1_glyph_scan ||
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

        if (hit == HitId::none) {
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
            if (mode == AppMode::repair || mode == AppMode::error) {
                StartInstallOrUninstall(EntryRole::install);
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
            ShowFontBuilderDialog(hwnd, fs::path(paths.directory), draft.update_mirror_url);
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
            ReleaseCapture();
            return;
        }
        if (curl.dragging) {
            curl.dragging = false;
            ReleaseCapture();
            const std::uint64_t now = GetTickCount64();
            if (!curl.drag_moved) {
                curl.StartFlip(spread, curl.drag_from_right ? (curl.pair + 1) : curl.pair, now);
            } else {
                const bool passed_mid = (curl.ax < kSpineX + kLeafW * 0.10f);
                curl.StartFlip(spread, passed_mid ? (curl.pair + 1) : curl.pair, now);
            }
            RequestRepaint();
        }
    }

    void HandleMouseWheel(short delta) {
        if (!CanFlip() || curl.animating) return;
        const std::uint64_t now = GetTickCount64();
        if (now < wheel_lock_until_ms) return;
        HideAllEdits();
        if (delta < 0 && spread < 2) {
            wheel_lock_until_ms = now + 400;
            curl.StartFlip(spread, spread + 1, now);
            RequestRepaint();
        } else if (delta > 0 && spread > 0) {
            wheel_lock_until_ms = now + 400;
            curl.StartFlip(spread, spread - 1, now);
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
            SetTimer(hwnd, kTimerTick, 16, nullptr);
            return 0;
        }
        case WM_DESTROY:
            app->shutting_down.store(true);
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
        case WM_SIZE:
            if (app->rt) {
                const UINT w = std::max<UINT>(1, LOWORD(lp));
                const UINT h = std::max<UINT>(1, HIWORD(lp));
                app->rt->Resize(D2D1::SizeU(w, h));
            }
            app->HideAllEdits();
            app->RequestRepaint();
            return 0;
        case WM_PAINT: {
            PAINTSTRUCT ps{};
            BeginPaint(hwnd, &ps);
            app->PaintFrame();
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
                if (app->curl.active) {
                    app->curl.Tick(now, app->reduced_motion, app->spread);
                    need_paint = true;
                }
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
                } else if (app->hover_hit != HitId::none) {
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
            app->active_slider_body = false;
            app->active_slider_map = false;
            if (app->curl.dragging) {
                app->curl.dragging = false;
                const bool passed_mid = (app->curl.ax < kSpineX + kLeafW * 0.10f);
                app->curl.StartFlip(app->spread, passed_mid ? (app->curl.pair + 1) : app->curl.pair, GetTickCount64());
                app->RequestRepaint();
            }
            return 0;
        case WM_MOUSEWHEEL:
            app->HandleMouseWheel(GET_WHEEL_DELTA_WPARAM(wp));
            return 0;
        case WM_KEYDOWN:
            if (wp == VK_LEFT && app->CanFlip() && app->spread > 0) {
                app->HideAllEdits();
                app->curl.StartFlip(app->spread, app->spread - 1, GetTickCount64());
                app->RequestRepaint();
                return 0;
            }
            if (wp == VK_RIGHT && app->CanFlip() && app->spread < 2) {
                app->HideAllEdits();
                app->curl.StartFlip(app->spread, app->spread + 1, GetTickCount64());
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
            SetBkColor(hdc, RGB(0xF7, 0xF1, 0xE2));
            static HBRUSH edit_bg = CreateSolidBrush(RGB(0xF7, 0xF1, 0xE2));
            return reinterpret_cast<LRESULT>(edit_bg);
        }
        case WM_COMMAND: {
            const int id = LOWORD(wp);
            const int code = HIWORD(wp);
            if (id == kEditGlyphId) {
                if (code == EN_CHANGE) app->PullGlyphEditBox(false);
                else if (code == EN_KILLFOCUS) app->HideGlyphEdit();
            } else if (id == kEditIniId) {
                if (code == EN_CHANGE) {
                    app->PullIniEditBox(true);
                    app->RequestRepaint();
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
            app->MarkPagesDirty();
            app->RequestRepaint();
            return 0;
        }
        case kMsgStage: {
            std::lock_guard<std::mutex> lock(app->worker_mu);
            app->busy_stage_text = app->pending_stage_msg;
            app->busy_progress = app->locale_update_version.empty()
                ? std::min(0.88f, app->busy_progress + 0.14f)
                : std::min(0.98f, app->busy_progress + 0.04f);
            app->RequestRepaint();
            return 0;
        }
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
                app->InspectInstallState();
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
            app->dirty_p1_right = true;
            app->RequestRepaint();
            return 0;
        }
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
    accepts_ = (app_ && !app_->IsBusy() && ExtractSingleDropPath(data, dummy));
    *effect = accepts_ ? DROPEFFECT_COPY : DROPEFFECT_NONE;
    if (accepts_ && app_) {
        app_->drop_hover = true;
        app_->RequestRepaint();
    }
    return S_OK;
}

HRESULT STDMETHODCALLTYPE BookDropTarget::DragOver(DWORD, POINTL, DWORD* effect) {
    *effect = (accepts_ && app_ && !app_->IsBusy()) ? DROPEFFECT_COPY : DROPEFFECT_NONE;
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
    if (app_ && !app_->IsBusy() && ExtractSingleDropPath(data, path)) {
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
        app.InspectInstallState();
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

        // Size at 920x690 DIPs scaled by DPI, clamped cleanly inside monitor work area at exact 1365:1024 ratio.
        POINT cursor{};
        GetCursorPos(&cursor);
        HMONITOR mon = MonitorFromPoint(cursor, MONITOR_DEFAULTTOPRIMARY);
        MONITORINFO mi{sizeof(mi)};
        GetMonitorInfoW(mon, &mi);
        const int work_w = mi.rcWork.right - mi.rcWork.left;
        const int work_h = mi.rcWork.bottom - mi.rcWork.top;
        const UINT dpi = QueryMonitorDpi(nullptr);
        const float scale = static_cast<float>(dpi) / 96.0f;

        int win_w = static_cast<int>(std::lround(920.0f * scale));
        int win_h = static_cast<int>(std::lround(static_cast<float>(win_w) * kBookH / kBookW));
        const int max_w = std::max(640, work_w - 48);
        const int max_h = std::max(480, work_h - 48);
        if (win_w > max_w) {
            win_w = max_w;
            win_h = static_cast<int>(std::lround(static_cast<float>(win_w) * kBookH / kBookW));
        }
        if (win_h > max_h) {
            win_h = max_h;
            win_w = static_cast<int>(std::lround(static_cast<float>(win_h) * kBookW / kBookH));
        }
        const int win_x = mi.rcWork.left + (work_w - win_w) / 2;
        const int win_y = mi.rcWork.top + (work_h - win_h) / 2;

        HWND hwnd = CreateWindowExW(
            WS_EX_APPWINDOW,
            kWindowClass,
            kWindowTitle,
            WS_POPUP | WS_MINIMIZEBOX | WS_CLIPCHILDREN,
            win_x, win_y, win_w, win_h,
            nullptr, nullptr, inst, &app);
        if (!hwnd) {
            const DWORD err = GetLastError();
            UnregisterClassW(kWindowClass, inst);
            OleUninitialize();
            return ReportLauncherError(2, L"无法创建汉化管理器窗口。", std::to_wstring(err));
        }

        ShowWindow(hwnd, SW_SHOW);
        UpdateWindow(hwnd);
        app.StartAsyncAssetLoad();
        if (app.mode != AppMode::uninstalled) {
            app.StartGlyphCheck(false);
        }

        MSG msg{};
        while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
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

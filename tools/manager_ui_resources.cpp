#include "manager_ui_layout.h"

#include "launcher_manager_resource_ids.h"
#include "manager_glyphs.h"
#include <commctrl.h>
#include <shobjidl.h>
#include <wincodec.h>
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <utility>

namespace sfh::launcher {

void LoadObbHomeAssets(const std::wstring&, ObbAssetBundle&);
void LoadObbSettingsAssets(const std::wstring&, ObbAssetBundle&);
void LoadObbMonsterCatalog(const std::wstring&, ObbAssetBundle&);
void LoadObbSpellbookAssets(const std::wstring&, ObbAssetBundle&);

EditSurface::~EditSurface() {
    if (font) DeleteObject(font);
    if (paper) DeleteObject(paper);
}

SpellbookApp::SpellbookApp(const EntryPaths& p, EntryRole r, ManagerOperation op)
    : paths(p), entry_role(r), operation(op) {}

SpellbookApp::~SpellbookApp() {
    shutting_down.store(true);
    StopLocaleWorker();
    for (auto& prefetch : monster_prefetch)
        if (prefetch.worker.joinable()) prefetch.worker.join();
    if (asset_worker.joinable()) asset_worker.join();
    if (op_worker.joinable()) op_worker.join();
    if (glyph_worker.joinable()) glyph_worker.join();
    if (import_worker.joinable()) import_worker.join();
    RemoveLocaleUpdateZip();
    ReleaseDeviceResources();
    font_preview_format.Reset();
    if (dw_factory5 && dw_mem_loader) {
        dw_factory5->UnregisterFontFileLoader(dw_mem_loader.Get());
    }
}

bool SpellbookApp::IsBusy() const noexcept { return mode == AppMode::busy; }

bool SpellbookApp::CanClose() const noexcept { return !IsBusy() || locale_worker.joinable(); }

bool SpellbookApp::CanDropImport() const noexcept {
    return !IsBusy() && spread != 3 && !curl.riffle_active;
}

bool SpellbookApp::CanFlip() const noexcept {
    return mode != AppMode::uninstalled && mode != AppMode::busy;
}

bool SpellbookApp::IsDirty() const noexcept {
    return !SettingsEqual(draft, saved_settings);
}

void SpellbookApp::MarkPagesDirty() noexcept {
    dirty_p0_right = true;
    dirty_p1_left = true;
    dirty_p1_right = true;
    dirty_p3_left = dirty_p3_right = true;
}

void SpellbookApp::ShowToast(std::wstring msg, std::uint64_t duration_ms) {
    toast_text = std::move(msg);
    toast_until_ms = GetTickCount64() + duration_ms;
    if (hwnd) InvalidateRect(hwnd, nullptr, FALSE);
}

void SpellbookApp::RequestRepaint() const noexcept {
    if (hwnd) InvalidateRect(hwnd, nullptr, FALSE);
}

bool SpellbookApp::InitFactories() {
    if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, d2d_factory.GetAddressOf()))) {
        return false;
    }
    if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                   reinterpret_cast<IUnknown**>(dw_factory.GetAddressOf())))) {
        return false;
    }

    dw_factory.As(&dw_factory5);
    return true;
}

void SpellbookApp::LoadEmbeddedFonts() {
    if (!dw_factory5) return;
    dw_factory5->GetSystemFontFallback(&dw_system_fallback);
    std::span<const std::uint8_t> body, italic;
    if (!LoadModuleRcData(IDR_SFH_FONT_BODY, body) ||
        !LoadModuleRcData(IDR_SFH_FONT_ITALIC, italic)) return;

    ComPtr<IDWriteInMemoryFontFileLoader> loader;
    if (FAILED(dw_factory5->CreateInMemoryFontFileLoader(&loader)) ||
        FAILED(dw_factory5->RegisterFontFileLoader(loader.Get()))) return;
    dw_mem_loader = std::move(loader);

    ComPtr<IDWriteFontFile> body_file, italic_file;
    ComPtr<IDWriteFontSetBuilder1> builder;
    const auto create_file = [&](std::span<const std::uint8_t> bytes, IDWriteFontFile** file) {
        return dw_mem_loader->CreateInMemoryFontFileReference(
            dw_factory5.Get(), bytes.data(), static_cast<UINT32>(bytes.size()), nullptr, file);
    };
    if (SUCCEEDED(create_file(body, &body_file)) && SUCCEEDED(create_file(italic, &italic_file)) &&
        SUCCEEDED(dw_factory5->CreateFontSetBuilder(&builder)) &&
        SUCCEEDED(builder->AddFontFile(body_file.Get())) && SUCCEEDED(builder->AddFontFile(italic_file.Get()))) {
        ComPtr<IDWriteFontSet> fonts;
        if (SUCCEEDED(builder->CreateFontSet(&fonts)) &&
            SUCCEEDED(dw_factory5->CreateFontCollectionFromFontSet(fonts.Get(), &dw_font_collection))) {
            font_body_family = L"KingHwaOldSong-GB";
            font_italic_family = L"CorpSrcWinSong";
        }
    }
}

void SpellbookApp::LoadEmbeddedHomeAssets() {
    LoadEmbeddedFonts();
    ComPtr<IWICImagingFactory> wic;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(&wic)))) return;
    const auto load = [&](unsigned int id, bool premultiply, DecodedImage& image) {
        std::span<const std::uint8_t> bytes;
        if (LoadModuleRcData(id, bytes)) DecodeWicImage(bytes, premultiply, image, wic.Get());
    };
    load(IDR_SFH_SP1_LEFT, true, img_sp1_left);
    load(IDR_SFH_SP2_RIGHT, true, img_sp2_right);
    load(IDR_SFH_LEAF_RIGHT, false, img_leaf_right_straight);
    load(IDR_SFH_PREVIEW_RIGHT, true, img_preview_right);
    img_leaf_right_premul = img_leaf_right_straight;
    PremultiplyBgraInPlace(img_leaf_right_premul);
}

ComPtr<IDWriteTextFormat> SpellbookApp::MakeFormat(bool italic_face, float px, bool bold, bool italic_style,
                                     DWRITE_TEXT_ALIGNMENT align,
                                     DWRITE_PARAGRAPH_ALIGNMENT valign,
                                     DWRITE_WORD_WRAPPING wrap,
                                     bool cache) const {
    const auto style = !italic_style ? DWRITE_FONT_STYLE_NORMAL :
        dw_font_collection && (italic_face || draft.language != L"original")
            ? DWRITE_FONT_STYLE_OBLIQUE : DWRITE_FONT_STYLE_ITALIC;
    const FormatKey key{italic_face, px, bold, style, align, valign, wrap};
    CachedFormat* oldest = nullptr;
    if (cache) {
        const auto bits = std::bit_cast<std::uint32_t>(px);
        const auto flags = static_cast<unsigned>(italic_face) |
                           (static_cast<unsigned>(bold) << 1) |
                           (static_cast<unsigned>(style) << 2) |
                           (static_cast<unsigned>(align) << 4) |
                           (static_cast<unsigned>(valign) << 6) |
                           (static_cast<unsigned>(wrap) << 8);
        const auto bucket = ((bits >> 16) ^ (bits >> 8) ^ bits ^ (flags * 31u)) % text_formats.size();
        for (auto& entry : text_formats[bucket]) {
            if (entry.format && entry.key == key) {
                entry.last_use = ++format_clock;
                return entry.format;
            }
            if (!oldest || entry.last_use < oldest->last_use) oldest = &entry;
        }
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
        ComPtr<IDWriteTextFormat1> fallback_format;
        if (dw_system_fallback && SUCCEEDED(fmt.As(&fallback_format))) {
            fallback_format->SetFontFallback(dw_system_fallback.Get());
        }
        if (oldest) *oldest = {key, fmt, ++format_clock};
    }
    return fmt;
}

ComPtr<ID2D1Bitmap> SpellbookApp::UploadBitmap(const DecodedImage& img) {
    if (!rt || !img.valid()) return nullptr;
    const D2D1_BITMAP_PROPERTIES props = D2D1::BitmapProperties(
        D2D1::PixelFormat(
            DXGI_FORMAT_B8G8R8A8_UNORM,
            img.premultiplied ? D2D1_ALPHA_MODE_PREMULTIPLIED : D2D1_ALPHA_MODE_IGNORE), 96.0f, 96.0f);
    ComPtr<ID2D1Bitmap> bmp;
    rt->CreateBitmap(D2D1::SizeU(img.width, img.height), img.pixels.data(), img.width * 4, props, &bmp);
    return bmp;
}

void SpellbookApp::UploadAndRelease(DecodedImage& img, ComPtr<ID2D1Bitmap>& bitmap) {
    if (!bitmap && img.valid()) {
        bitmap = UploadBitmap(img);
        if (bitmap) std::vector<std::uint8_t>().swap(img.pixels);
    }
}

void SpellbookApp::ReleaseFrameTargets() {
    text_brushes.clear();
    curl_cast_shadow.Reset();
    curl_crease_shadow.Reset();
    curl_highlight.Reset();
    frame_rt.Reset();
    page_p0_right_rt.Reset();
    page_p1_left_rt.Reset();
    page_p1_right_rt.Reset();
    page_p3_left_rt.Reset();
    page_p3_right_rt.Reset();
    glyph_surface.snapshot.Reset();
    ini_surface.snapshot.Reset();
    MarkPagesDirty();
}

void SpellbookApp::ReleaseDeviceResources() {
    ReleaseFrameTargets();
    for (auto& page : bmp_spell_pages) page.Reset();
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
    for (auto page : {AssetPage::settings, AssetPage::gallery, AssetPage::spellbook}) {
        assets_loaded[static_cast<size_t>(page)] = false;
    }
    rt.Reset();
}

void SpellbookApp::RefreshTextRenderingParams() {
    ComPtr<IDWriteRenderingParams> base;
    if (FAILED(dw_factory->CreateMonitorRenderingParams(
            MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &base))) return;
    const float contrast = std::max(base->GetEnhancedContrast(), 0.75f);
    dw_factory->CreateCustomRenderingParams(base->GetGamma(), contrast,
        std::max(base->GetClearTypeLevel(), 0.85f), base->GetPixelGeometry(),
        DWRITE_RENDERING_MODE_CLEARTYPE_NATURAL_SYMMETRIC, text_params_cleartype.ReleaseAndGetAddressOf());
    if (frame_rt) frame_rt->SetTextRenderingParams(text_params_cleartype.Get());
    for (auto* page : {page_p0_right_rt.Get(), page_p1_left_rt.Get(), page_p1_right_rt.Get(),
                       page_p3_left_rt.Get(), page_p3_right_rt.Get()}) {
        if (page) page->SetTextRenderingParams(text_params_cleartype.Get());
    }
}

bool SpellbookApp::EnsureDeviceResources() {
    if (rt) return true;
    auto props = D2D1::RenderTargetProperties(
        D2D1_RENDER_TARGET_TYPE_DEFAULT,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE),
        96.0f, 96.0f, D2D1_RENDER_TARGET_USAGE_GDI_COMPATIBLE);
    auto hwnd_props = D2D1::HwndRenderTargetProperties(hwnd, ClientRaster(hwnd).pixels, D2D1_PRESENT_OPTIONS_NONE);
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
    RefreshTextRenderingParams();

    UploadHomeBitmaps();
    return true;
}

HRESULT SpellbookApp::CreatePixelTarget(D2D1_SIZE_U pixels, D2D1_COMPATIBLE_RENDER_TARGET_OPTIONS options,
                          ID2D1BitmapRenderTarget** target) {
    // Render-target DIPs are physical pixels. Apply book scaling only in the draw transform.
    const auto size = D2D1::SizeF(static_cast<float>(pixels.width), static_cast<float>(pixels.height));
    const auto format = D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE);
    return rt->CreateCompatibleRenderTarget(size, pixels, format, options, target);
}

HRESULT SpellbookApp::EnsureFrameTarget(D2D1_SIZE_U pixels) {
    if (frame_rt) return S_OK;
    HRESULT hr = CreatePixelTarget(pixels, D2D1_COMPATIBLE_RENDER_TARGET_OPTIONS_GDI_COMPATIBLE, &frame_rt);
    if (FAILED(hr) && hr != D2DERR_RECREATE_TARGET) {
        hr = CreatePixelTarget(pixels, D2D1_COMPATIBLE_RENDER_TARGET_OPTIONS_NONE,
                               frame_rt.ReleaseAndGetAddressOf());
    }
    if (SUCCEEDED(hr)) {
        frame_rt->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_CLEARTYPE);
        frame_rt->SetTextRenderingParams(text_params_cleartype.Get());
    }
    return hr;
}

HRESULT SpellbookApp::PreparePageBitmap(const BookRaster& layout, bool right,
                                      ComPtr<ID2D1BitmapRenderTarget>& target, bool& dirty,
                                      ComPtr<ID2D1Bitmap>& bitmap,
                                      const std::function<void(ID2D1RenderTarget*)>& draw) {
    const auto pixels = layout.PagePixels(right);
    if (!target) {
        const HRESULT hr = CreatePixelTarget(pixels, D2D1_COMPATIBLE_RENDER_TARGET_OPTIONS_NONE, &target);
        if (FAILED(hr)) return hr;
        target->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_CLEARTYPE);
        target->SetTextRenderingParams(text_params_cleartype.Get());
        dirty = true;
    }
    auto* t = target.Get();
    HRESULT hr = S_OK;
    if (dirty) {
        t->BeginDraw();
        t->SetTransform(D2D1::Matrix3x2F::Identity());
        t->Clear(D2D1::ColorF(right ? 0xDCCDB3 : 0xC1A782));
        t->SetTransform(D2D1::Matrix3x2F::Scale(pixels.width / kPageW, pixels.height / kPageH));
        // Bake the cover behind the transparent paper edges so text can use ClearType.
        if (auto* cover = right ? bmp_sp2_right.Get() : bmp_sp2_left.Get()) {
            t->DrawBitmap(cover, D2D1::RectF(0.0f, 0.0f, kPageW, kPageH));
        }
        draw(t);
        hr = t->EndDraw();
    }
    if (SUCCEEDED(hr)) hr = t->GetBitmap(&bitmap);
    dirty = FAILED(hr);
    if (dirty) {
        bitmap.Reset();
        std::erase_if(text_brushes, [t](const auto& brush) { return brush.first == t; });
        target.Reset();
    }
    return hr;
}

void SpellbookApp::UploadHomeBitmaps() {
    // Keep the decoded home images for the first frame after device loss.
    bmp_sp1_left = UploadBitmap(img_sp1_left);
    bmp_sp2_right = UploadBitmap(img_sp2_right);
    bmp_leaf_right = UploadBitmap(img_leaf_right_premul);
    bmp_preview_right = UploadBitmap(img_preview_right);
    bmp_flag_left = UploadBitmap(obb.flag_left);
    bmp_flag_right = UploadBitmap(obb.flag_right);
    bmp_linen_scrap = UploadBitmap(obb.linen_scrap);
    bmp_brass_ring = UploadBitmap(obb.brass_ring);
    bmp_gold_medallion = UploadBitmap(obb.gold_medallion);
    bmp_red_seal = UploadBitmap(obb.red_seal);
    bmp_red_seal_hi = UploadBitmap(obb.red_seal_hi);
    bmp_separator = UploadBitmap(obb.separator);
    bmp_feathered_map = UploadBitmap(obb.feathered_map);
}

void SpellbookApp::UploadVisiblePageBitmaps() {
    if (PageAssetsAffectFrame(AssetPage::settings)) {
        UploadAndRelease(img_sp2_left, bmp_sp2_left);
        UploadAndRelease(obb.canvas_highlight, bmp_canvas_highlight);
        UploadAndRelease(obb.stitches, bmp_stitches);
        UploadAndRelease(obb.toggle_track, bmp_toggle_track);
        UploadAndRelease(obb.gem_blue, bmp_gem_blue);
        UploadAndRelease(obb.gem_off, bmp_gem_off);
    }
    if (PageAssetsAffectFrame(AssetPage::gallery)) {
        UploadAndRelease(page_mon_gal_l, bmp_mon_gal_l);
        UploadAndRelease(page_mon_gal_r, bmp_mon_gal_r);
    }
    if (PageAssetsAffectFrame(AssetPage::home_monster) && !bmp_mon_uninst) {
        bmp_mon_uninst = UploadBitmap(page_mon_uninst);
    }
    if (PageAssetsAffectFrame(AssetPage::spellbook)) {
        for (size_t i = 0; i < bmp_spell_pages.size(); ++i) {
            UploadAndRelease(obb.spellbook_pages[i], bmp_spell_pages[i]);
        }
    }
}

void SpellbookApp::PrepareHomeAssets() {
    struct HomeAssetWorkers {
        std::thread embedded;
        std::thread obb;
        ~HomeAssetWorkers() {
            if (embedded.joinable()) embedded.join();
            if (obb.joinable()) obb.join();
        }
    } workers;
    workers.embedded = std::thread([this] {
        const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        try {
            LoadEmbeddedHomeAssets();
        } catch (...) {
        }
        if (SUCCEEDED(com)) CoUninitialize();
    });
    workers.obb = std::thread([this] {
        const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        try {
            LoadObbHomeAssets(paths.directory, obb);
        } catch (...) {
        }
        if (SUCCEEDED(com)) CoUninitialize();
    });
    AppMode inspected = AppMode::error;
    try {
        inspected = ReadInstallMode();
    } catch (...) {
    }
    ApplyInstallMode(inspected);
    LoadSettingsFromDisk();
}

bool SpellbookApp::StartPageAssets(AssetPage page) {
    if (assets_loaded[static_cast<size_t>(page)] || asset_worker.joinable()) return false;
    const HWND window = hwnd;
    const auto seed = rng();
    asset_worker = std::thread([this, window, page, seed] {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
        PageAssets loaded;
        const auto& root = paths.directory;
        const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        try {
            switch (page) {
            case AssetPage::settings: {
                std::span<const std::uint8_t> bytes;
                if (LoadModuleRcData(IDR_SFH_SP2_LEFT, bytes)) DecodeWicImage(bytes, true, loaded.cover_left);
                LoadObbSettingsAssets(root, loaded.obb);
                break;
            }
            case AssetPage::home_monster:
            case AssetPage::gallery: {
                const auto* monsters = &obb.monsters;
                if (monsters->empty()) {
                    LoadObbMonsterCatalog(root, loaded.obb);
                    monsters = &loaded.obb.monsters;
                }
                if (monsters->empty()) break;
                std::mt19937 random(static_cast<std::uint32_t>(seed));
                const auto count = monsters->size();
                const auto draw = [&](size_t slot, size_t index) {
                    loaded.monster_indices[slot] = index;
                    DecodedImage raw;
                    if (LoadMonsterImage((*monsters)[index], root, raw)) {
                        ComposeLinearBurnMonsterPage(img_leaf_right_straight, raw, slot == 1,
                                                     loaded.monster_pages[slot]);
                    }
                };
                const auto first = random() % count;
                if (page == AssetPage::home_monster) draw(0, first);
                else {
                    draw(1, first);
                    draw(2, count > 1 ? (first + 1 + random() % (count - 1)) % count : first);
                }
                break;
            }
            case AssetPage::spellbook:
                LoadObbSpellbookAssets(root, loaded.obb);
                for (size_t i = 0; i < loaded.obb.spellbook_pages.size(); ++i) {
                    auto& page_image = loaded.obb.spellbook_pages[i];
                    DecodedImage composed;
                    if (ComposeSpellbookLeafPage(img_leaf_right_straight, page_image, i % 2 == 0, composed))
                        page_image = std::move(composed);
                }
                break;
            case AssetPage::count:
                break;
            }
        } catch (...) {
            // The page can still draw with its built-in paper and text.
        }
        if (SUCCEEDED(com)) CoUninitialize();
        pending_assets = std::move(loaded);
        if (!shutting_down.load()) PostMessageW(window, kMsgAssetsReady, static_cast<WPARAM>(page), 0);
    });
    return true;
}

bool SpellbookApp::PageAssetsAffectFrame(AssetPage page) const noexcept {
    const bool turning = curl.active && (curl.dragging || curl.animating);
    switch (page) {
    case AssetPage::settings:
        return spread != 0 || turning || curl.riffle_active;
    case AssetPage::gallery:
        return spread == 2 || curl.riffle_active || (turning && curl.pair == 1);
    case AssetPage::home_monster:
        return (spread == 0 || (turning && !curl.riffle_active && curl.pair == 0)) &&
               (IsBusy() ? pre_busy_mode : mode) == AppMode::uninstalled;
    case AssetPage::spellbook:
        return curl.riffle_active;
    case AssetPage::count:
        return false;
    }
    return false;
}

void SpellbookApp::QueuePageAssets() {
    if (asset_worker.joinable()) return;
    constexpr std::array pages{AssetPage::settings, AssetPage::gallery, AssetPage::home_monster, AssetPage::spellbook};
    for (auto page : pages) {
        if (PageAssetsAffectFrame(page) && StartPageAssets(page)) return;
    }
    for (auto page : pages) {
        if (StartPageAssets(page)) return;
    }
}

void SpellbookApp::ApplyPageAssets(AssetPage page) {
    if (!asset_worker.joinable()) return;
    asset_worker.join();
    auto loaded = std::exchange(pending_assets, {});
    assets_loaded[static_cast<size_t>(page)] = true;
    switch (page) {
    case AssetPage::settings:
        img_sp2_left = std::move(loaded.cover_left);
        obb.canvas_highlight = std::move(loaded.obb.canvas_highlight);
        obb.stitches = std::move(loaded.obb.stitches);
        obb.toggle_track = std::move(loaded.obb.toggle_track);
        obb.gem_blue = std::move(loaded.obb.gem_blue);
        obb.gem_off = std::move(loaded.obb.gem_off);
        dirty_p1_left = dirty_p1_right = true;
        dirty_p3_left = dirty_p3_right = true;
        break;
    case AssetPage::gallery:
        if (!loaded.obb.monsters.empty()) obb.monsters = std::move(loaded.obb.monsters);
        mon_gal_left_idx = loaded.monster_indices[1];
        mon_gal_right_idx = loaded.monster_indices[2];
        page_mon_gal_l = std::move(loaded.monster_pages[1]);
        page_mon_gal_r = std::move(loaded.monster_pages[2]);
        bmp_mon_gal_l.Reset();
        bmp_mon_gal_r.Reset();
        break;
    case AssetPage::home_monster:
        if (!loaded.obb.monsters.empty()) obb.monsters = std::move(loaded.obb.monsters);
        mon_uninst_idx = loaded.monster_indices[0];
        page_mon_uninst = std::move(loaded.monster_pages[0]);
        bmp_mon_uninst.Reset();
        dirty_p0_right = true;
        break;
    case AssetPage::spellbook:
        obb.spellbook_pages = std::move(loaded.obb.spellbook_pages);
        break;
    case AssetPage::count:
        break;
    }
    if (PageAssetsAffectFrame(page) && !IsIconic(hwnd)) RequestRepaint();
    QueuePageAssets();
}

void SpellbookApp::PrefetchMonster(int slot) {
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

void SpellbookApp::ShuffleMonster(int slot) {
    if (obb.monsters.empty()) return;
    auto& prefetch = monster_prefetch[slot];
    prefetch.requested = true;
    if (prefetch.worker.joinable()) return;
    if (prefetch.page.valid()) ShowPrefetchedMonster(slot);
    else PrefetchMonster(slot);
}

void SpellbookApp::CompleteMonsterPrefetch(int slot) {
    auto& prefetch = monster_prefetch[slot];
    if (!prefetch.worker.joinable()) return;
    prefetch.worker.join();
    if (prefetch.requested) ShowPrefetchedMonster(slot);
}

void SpellbookApp::ShowPrefetchedMonster(int slot) {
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
        bmp_mon_uninst.Reset();
        dirty_p0_right = true;
    } else if (slot == 1) {
        mon_gal_left_idx = prefetch.index;
        page_mon_gal_l = std::exchange(prefetch.page, {});
        bmp_mon_gal_l.Reset();
    } else {
        mon_gal_right_idx = prefetch.index;
        page_mon_gal_r = std::exchange(prefetch.page, {});
        bmp_mon_gal_r.Reset();
    }
    if (PageAssetsAffectFrame(slot == 0 ? AssetPage::home_monster : AssetPage::gallery)) RequestRepaint();
    PrefetchMonster(slot);
}

void SpellbookApp::StartGlyphCheck(bool scan_all_pack) {
    if (glyph_worker.joinable()) return;
    glyph_check_due = false;
    glyph_summary = L"正在检测…";
    dirty_p1_right = true;
    RequestRepaint();

    std::optional<std::wstring> input;
    if (!scan_all_pack) input = glyph_input_text;
    const fs::path root(paths.directory);
    const HWND window = hwnd;
    glyph_worker = std::thread([this, window, root, input = std::move(input)] {
        std::wstring report = DiagnoseGlyphs(root, input);
        {
            std::lock_guard<std::mutex> lock(worker_mu);
            pending_glyph_report = std::move(report);
        }
        if (!shutting_down.load()) PostMessageW(window, kMsgGlyphDone, 0, 0);
    });
}

void SpellbookApp::SetFontPreview(size_t slot, const std::wstring& text) {
    font_preview_format.Reset();
    font_preview_draw_faces = {};
    font_preview_style.clear();
    font_preview_source.clear();
    const auto binding = parse_vector_font_binding(WideToUtf8(text));
    if (!text.empty() && !binding) return;
    const auto source = ResolveVectorFontPreviewSource(font_preview_defaults, slot, fs::path(paths.directory),
                                                       binding ? &*binding : nullptr);
    font_preview_source = !source.file.empty()
        ? source.file.filename().wstring() + L" #" + std::to_wstring(source.face_index)
        : source.system_family;
    if (text.empty() && !font_preview_source.empty()) font_preview_source.insert(0, L"默认 · ");
    if (!source.system_family.empty() && !text.empty()) font_preview_source.insert(0, L"系统 · ");
    VectorFontPreview preview;
    if (!LoadVectorFontPreview(dw_factory5.Get(), source, preview)) return;
    if (!source.file.empty()) font_preview_source += L" · " + preview.family;
    font_preview_style = preview.weight == DWRITE_FONT_WEIGHT_NORMAL ? L"标准" :
        preview.weight == DWRITE_FONT_WEIGHT_MEDIUM ? L"中等" :
        preview.weight < DWRITE_FONT_WEIGHT_NORMAL ? L"细体" : L"粗体";
    if (preview.style != DWRITE_FONT_STYLE_NORMAL) {
        font_preview_style += preview.style == DWRITE_FONT_STYLE_OBLIQUE ? L" · 倾斜" : L" · 斜体";
    }
    if (preview.stretch != DWRITE_FONT_STRETCH_NORMAL) {
        font_preview_style += preview.stretch < DWRITE_FONT_STRETCH_NORMAL ? L" · 窄体" : L" · 宽体";
    }
    if (FAILED(dw_factory->CreateTextFormat(preview.family.c_str(), preview.collection.Get(), preview.weight,
                                           preview.style, preview.stretch, 26.0f, L"zh-CN", &font_preview_format))) return;
    font_preview_draw_faces = std::move(preview.draw_faces);
    font_preview_format->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
    font_preview_format->SetLineSpacing(DWRITE_LINE_SPACING_METHOD_UNIFORM, 39.0f, 30.0f);
    ComPtr<IDWriteTextFormat1> format;
    if (dw_system_fallback && SUCCEEDED(font_preview_format.As(&format))) {
        format->SetFontFallback(dw_system_fallback.Get());
    }
}

void SpellbookApp::RefreshFontPreview() {
    SetFontPreview(font_focus, font_bindings[font_focus]);
    dirty_p3_left = dirty_p3_right = true;
    RequestRepaint();
}

BITMAPINFO SpellbookApp::EditBitmapInfo(int w, int h) noexcept {
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = w;
    info.bmiHeader.biHeight = -h;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    return info;
}

void SpellbookApp::PrepareEditSurface(HWND ed, RectF box, float px, bool highlight) {
    if (!ed) return;
    const auto raster = ClientRaster(hwnd);
    const auto page = raster.PagePixels(true);
    const float sx = page.width / kPageW;
    const float sy = page.height / kPageH;
    const int font_h = -std::max(1, static_cast<int>(std::lround(px * sy)));
    auto& surface = SurfaceFor(ed);
    if (font_h != surface.font_height) {
        const auto font = CreateFontW(font_h, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                                      DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                      CLEARTYPE_NATURAL_QUALITY, DEFAULT_PITCH | FF_ROMAN, L"SimSun");
        if (font) {
            SendMessageW(ed, WM_SETFONT, reinterpret_cast<WPARAM>(font), FALSE);
            if (surface.font) DeleteObject(surface.font);
            surface.font = font;
            surface.font_height = font_h;
        }
    }

    const LONG spine = static_cast<LONG>(raster.Spine());
    const RECT bounds{spine + std::lround((box.l + 12.0f) * sx), std::lround((box.t + 10.0f) * sy),
                      spine + std::lround((box.r - 12.0f) * sx), std::lround((box.b - 10.0f) * sy)};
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
                const float u = (bounds.left - spine + x + 0.5f) / page.width;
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

ID2D1SolidColorBrush* SpellbookApp::SolidBrush(ID2D1RenderTarget* target, D2D1_COLOR_F color) const {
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

void SpellbookApp::PrepareIdleEditor(HWND ed, RectF box, float px) {
    if (!ed) return;
    const bool focused = IsWindowVisible(ed);
    PrepareEditSurface(ed, box, px, focused);
    auto& surface = SurfaceFor(ed);
    if (focused || surface.snapshot) return;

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
        if (SUCCEEDED(rt->CreateBitmap(D2D1::SizeU(w, h), bits, w * 4, props, &surface.snapshot))) {
            dirty_p1_right = true;
        }
        SelectObject(dc, old);
        DeleteObject(dib);
    }
    DeleteDC(dc);
}

BookRaster ClientRaster(HWND hwnd) noexcept {
    RECT rc{};
    GetClientRect(hwnd, &rc);
    return {D2D1::SizeU(static_cast<UINT>(std::max(2L, rc.right)),
                        static_cast<UINT>(std::max(1L, rc.bottom)))};
}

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

bool SettingsEqual(const ManagerSettings& a, const ManagerSettings& b) noexcept {
    return std::fabs(a.font_scale - b.font_scale) < 0.004f &&
           std::fabs(a.map_label_scale - b.map_label_scale) < 0.004f &&
           a.kinsoku_mode == b.kinsoku_mode &&
           a.typography_mode == b.typography_mode &&
           a.cjk_latin_spacing == b.cjk_latin_spacing &&
           a.body_italic_style == b.body_italic_style &&
           a.language == b.language &&
           a.show_selector.value_or(false) == b.show_selector.value_or(false) &&
           a.punctuation_cleanup.value_or(true) == b.punctuation_cleanup.value_or(true) &&
           a.dynamic_sentence_layout.value_or(true) == b.dynamic_sentence_layout.value_or(true) &&
           a.vector_font_bindings == b.vector_font_bindings;
}

}  // namespace sfh::launcher

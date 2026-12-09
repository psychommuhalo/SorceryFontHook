#include "sfh/dynamic_font_atlas.h"
#include "sfh/sdf_edt.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <dwrite_3.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cmath>
#include <mutex>
#include <utility>

namespace sfh {
namespace {

using Microsoft::WRL::ComPtr;
constexpr int side = DynamicFontAtlas::page_size;
// The game extends its quads by four texels. Keep a fifth for bilinear sampling.
constexpr int border = 5;
constexpr int raster_em = DynamicFontAtlas::raster_em;
constexpr float distance_range = DynamicFontAtlas::distance_range;
constexpr size_t page_bytes = size_t(side) * side;

template<class T>
T procedure(HMODULE module, const char* name) noexcept {
    return std::bit_cast<T>(GetProcAddress(module, name));
}

ComPtr<IDWriteFactory> dwrite_factory() noexcept {
    static const auto create = [] {
        const auto module = LoadLibraryW(L"dwrite.dll");
        return module ? procedure<decltype(&DWriteCreateFactory)>(module, "DWriteCreateFactory") : nullptr;
    }();
    ComPtr<IDWriteFactory> factory;
    if (create) create(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                       reinterpret_cast<IUnknown**>(factory.GetAddressOf()));
    return factory;
}

struct Face {
    ComPtr<IDWriteFontFace> font;
    DWRITE_FONT_METRICS metrics{};
    DynamicFontCalibration calibration{};
    bool faux_bold{};
    bool faux_italic{};
};

bool design_metrics(const Face& face, uint32_t cp, UINT16& index,
                    DWRITE_GLYPH_METRICS& metrics) noexcept {
    return SUCCEEDED(face.font->GetGlyphIndices(&cp, 1, &index)) && index != 0 &&
        SUCCEEDED(face.font->GetDesignGlyphMetrics(&index, 1, &metrics, FALSE));
}

ComPtr<IDWriteFontFace> file_face(IDWriteFactory& factory, const DynamicFontFace& source) noexcept {
    ComPtr<IDWriteFontFile> file;
    BOOL supported{};
    DWRITE_FONT_FILE_TYPE file_type{};
    DWRITE_FONT_FACE_TYPE face_type{};
    UINT32 count{};
    ComPtr<IDWriteFontFace> face;
    if (SUCCEEDED(factory.CreateFontFileReference(source.file.c_str(), nullptr, &file)) &&
        SUCCEEDED(file->Analyze(&supported, &file_type, &face_type, &count)) &&
        supported && source.face_index < count) {
        auto* files = file.Get();
        factory.CreateFontFace(face_type, 1, &files, source.face_index,
                               DWRITE_FONT_SIMULATIONS_NONE, &face);
    }
    return face;
}

ComPtr<IDWriteFont> family_font(IDWriteFontCollection* collection, const wchar_t* name,
                               bool bold, bool italic) noexcept {
    ComPtr<IDWriteFont> font;
    ComPtr<IDWriteFontFamily> family;
    UINT32 index{};
    BOOL found{};
    if (collection && SUCCEEDED(collection->FindFamilyName(name, &index, &found)) && found &&
        SUCCEEDED(collection->GetFontFamily(index, &family))) {
        family->GetFirstMatchingFont(bold ? DWRITE_FONT_WEIGHT_BOLD : DWRITE_FONT_WEIGHT_NORMAL,
            DWRITE_FONT_STRETCH_NORMAL, italic ? DWRITE_FONT_STYLE_ITALIC : DWRITE_FONT_STYLE_NORMAL,
            &font);
    }
    return font;
}

bool finish_face(Face& result, IDWriteFactory& factory, bool bold, bool italic,
                 IDWriteFont* font = nullptr) noexcept {
    if (font && FAILED(font->CreateFontFace(&result.font))) return false;
    if (!result.font) return false;

    const auto simulated = result.font->GetSimulations();
    const auto type = result.font->GetType();
    bool is_bold = font && font->GetWeight() >= DWRITE_FONT_WEIGHT_DEMI_BOLD;
    bool is_italic = font && font->GetStyle() != DWRITE_FONT_STYLE_NORMAL;
    if (!font) {
        ComPtr<IDWriteFontFace3> styled;
        if (SUCCEEDED(result.font.As(&styled))) {
            is_bold = styled->GetWeight() >= DWRITE_FONT_WEIGHT_DEMI_BOLD;
            is_italic = styled->GetStyle() != DWRITE_FONT_STYLE_NORMAL;
        } else {
            const void* data{};
            UINT32 size{};
            void* context{};
            BOOL exists{};
            if (SUCCEEDED(result.font->TryGetFontTable(DWRITE_MAKE_OPENTYPE_TAG('h', 'e', 'a', 'd'),
                &data, &size, &context, &exists)) && exists) {
                if (size >= 46) {
                    const auto style = static_cast<const uint8_t*>(data)[45]; // head.macStyle low byte
                    is_bold = (style & 1) != 0;
                    is_italic = (style & 2) != 0;
                }
                result.font->ReleaseFontTable(context);
            }
        }
    }
    result.faux_bold = bold && (!is_bold || (simulated & DWRITE_FONT_SIMULATIONS_BOLD));
    result.faux_italic = italic && (!is_italic || (simulated & DWRITE_FONT_SIMULATIONS_OBLIQUE));
    if (simulated != DWRITE_FONT_SIMULATIONS_NONE) {
        UINT32 count = 1;
        ComPtr<IDWriteFontFile> file;
        if (FAILED(result.font->GetFiles(&count, &file)) || count != 1) return false;
        auto* files = file.Get();
        ComPtr<IDWriteFontFace> regular;
        if (FAILED(factory.CreateFontFace(type, 1, &files, result.font->GetIndex(),
                                         DWRITE_FONT_SIMULATIONS_NONE, &regular))) return false;
        result.font = std::move(regular);
    }
    result.font->GetMetrics(&result.metrics);
    return result.metrics.designUnitsPerEm != 0;
}

class CodepointSource final : public IDWriteTextAnalysisSource {
public:
    explicit CodepointSource(uint32_t cp) noexcept {
        if (cp <= 0xffff) {
            text_[0] = static_cast<wchar_t>(cp);
        } else {
            cp -= 0x10000;
            text_[0] = static_cast<wchar_t>(0xd800 + (cp >> 10));
            text_[1] = static_cast<wchar_t>(0xdc00 + (cp & 0x3ff));
            length_ = 2;
        }
    }

    UINT32 length() const noexcept { return length_; }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** out) noexcept override {
        *out = nullptr;
        if (id != __uuidof(IUnknown) && id != __uuidof(IDWriteTextAnalysisSource))
            return E_NOINTERFACE;
        *out = static_cast<IDWriteTextAnalysisSource*>(this);
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() noexcept override { return ++references_; }
    ULONG STDMETHODCALLTYPE Release() noexcept override { return --references_; }
    HRESULT STDMETHODCALLTYPE GetTextAtPosition(UINT32 pos, WCHAR const** text,
                                                UINT32* length) noexcept override {
        *text = pos < length_ ? text_.data() + pos : nullptr;
        *length = pos < length_ ? length_ - pos : 0;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetTextBeforePosition(UINT32 pos, WCHAR const** text,
                                                    UINT32* length) noexcept override {
        *text = pos && pos <= length_ ? text_.data() : nullptr;
        *length = *text ? pos : 0;
        return S_OK;
    }
    DWRITE_READING_DIRECTION STDMETHODCALLTYPE GetParagraphReadingDirection() noexcept override {
        return DWRITE_READING_DIRECTION_LEFT_TO_RIGHT;
    }
    HRESULT STDMETHODCALLTYPE GetLocaleName(UINT32 pos, UINT32* length,
                                            WCHAR const** locale) noexcept override {
        *length = pos < length_ ? length_ - pos : 0;
        *locale = L"zh-CN";
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetNumberSubstitution(UINT32 pos, UINT32* length,
        IDWriteNumberSubstitution** substitution) noexcept override {
        *length = pos < length_ ? length_ - pos : 0;
        *substitution = nullptr;
        return S_OK;
    }
private:
    std::array<wchar_t, 2> text_{};
    UINT32 length_{1};
    std::atomic<ULONG> references_{1};
};

struct Mask {
    RECT bounds{};
    std::vector<uint8_t> coverage;
};

std::optional<Mask> rasterize(IDWriteFactory& factory, IDWriteFactory2* modern,
                              const Face& face, UINT16 index) {
    const DWRITE_GLYPH_RUN run{face.font.Get(), 2.0f * raster_em, 1, &index, nullptr, nullptr,
                              FALSE, 0};
    const DWRITE_MATRIX shear{1.0f, 0.0f, -0.20f, 1.0f, 0.0f, 0.0f};
    const auto transform = face.faux_italic ? &shear : nullptr;
    ComPtr<IDWriteGlyphRunAnalysis> analysis;
    if (modern) modern->CreateGlyphRunAnalysis(&run, transform,
        DWRITE_RENDERING_MODE_NATURAL_SYMMETRIC, DWRITE_MEASURING_MODE_NATURAL,
        DWRITE_GRID_FIT_MODE_DISABLED, DWRITE_TEXT_ANTIALIAS_MODE_GRAYSCALE, 0, 0, &analysis);
    if (!analysis && FAILED(factory.CreateGlyphRunAnalysis(&run, 1.0f, transform,
        DWRITE_RENDERING_MODE_NATURAL_SYMMETRIC, DWRITE_MEASURING_MODE_NATURAL, 0, 0, &analysis)))
        return std::nullopt;

    Mask mask;
    auto format = DWRITE_TEXTURE_CLEARTYPE_3x1;
    if (FAILED(analysis->GetAlphaTextureBounds(format, &mask.bounds))) return std::nullopt;
    if (mask.bounds.right <= mask.bounds.left || mask.bounds.bottom <= mask.bounds.top) {
        format = DWRITE_TEXTURE_ALIASED_1x1;
        if (FAILED(analysis->GetAlphaTextureBounds(format, &mask.bounds))) return std::nullopt;
    }
    const long width = mask.bounds.right - mask.bounds.left;
    const long height = mask.bounds.bottom - mask.bounds.top;
    if (width <= 0 || height <= 0) return mask;
    if (width > side || height > side) return std::nullopt;
    const auto pixels = size_t(width) * height;
    const unsigned channels = format == DWRITE_TEXTURE_CLEARTYPE_3x1 ? 3u : 1u;
    mask.coverage.resize(pixels * channels);
    if (FAILED(analysis->CreateAlphaTexture(format, &mask.bounds, mask.coverage.data(),
                                            static_cast<UINT32>(mask.coverage.size()))))
        return std::nullopt;
    if (channels == 3) {
        for (size_t i = 0; i < pixels; ++i) {
            const auto* sample = mask.coverage.data() + 3 * i;
            mask.coverage[i] = static_cast<uint8_t>((sample[0] + sample[1] + sample[2] + 1) / 3);
        }
        mask.coverage.resize(pixels);
    }
    return mask;
}

template<size_t N>
float median(std::array<float, N>& values, size_t count) noexcept {
    std::sort(values.begin(), values.begin() + count);
    return (values[count / 2] + values[(count - 1) / 2]) * 0.5f;
}

struct CalibrationTarget {
    float line{};
    float height{};
    float center{};
    bool has_capitals{};
};

CalibrationTarget calibration_target(const MasterFont& western) noexcept {
    const auto& header = western.header();
    std::array<float, 26> heights{}, centers{};
    size_t count{};
    for (uint32_t cp = 'A'; cp <= 'Z'; ++cp) {
        const auto index = western.index_for(cp);
        if (!index) continue;
        const auto& glyph = western.glyphs()[*index];
        if (glyph.box_bottom <= glyph.offset_y) continue;
        heights[count] = (glyph.box_bottom - glyph.offset_y) * header.uv_scale;
        centers[count++] = (glyph.box_bottom + glyph.offset_y) * header.uv_scale * 0.5f;
    }
    const float line = (std::max)(1.0f, header.line_height * header.uv_scale);
    const float height = count ? median(heights, count) : 0.7f * line;
    const float center = count ? median(centers, count) : -0.5f * height;
    return {line, height, center, count != 0};
}

DynamicFontCalibration calibrate(IDWriteFactory& factory, IDWriteFactory2* modern,
                                CalibrationTarget target, const Face& face) {
    const auto& metrics = face.metrics;
    const float em = static_cast<float>(metrics.designUnitsPerEm);
    const float span = (std::max)(1.0f, static_cast<float>(metrics.ascent + metrics.descent));
    const float cap = metrics.capHeight > 0 ? static_cast<float>(metrics.capHeight) : 0.7f * em;

    constexpr std::array<uint32_t, 6> samples{0x56fd, 0x6c38, 0x4e2d, 0x7530, 0x8bed, 0x6d77};
    std::array<float, samples.size()> ink_height{}, ink_center{};
    size_t count{};
    for (const auto cp : samples) {
        UINT16 index{};
        DWRITE_GLYPH_METRICS glyph{};
        if (!design_metrics(face, cp, index, glyph)) continue;
        const auto mask = rasterize(factory, modern, face, index);
        if (!mask || mask->coverage.empty()) continue;
        const auto width = static_cast<size_t>(mask->bounds.right - mask->bounds.left);
        const auto visible = [](uint8_t value) { return value >= 128; };
        const auto top = std::find_if(mask->coverage.begin(), mask->coverage.end(), visible);
        if (top == mask->coverage.end()) continue;
        const auto bottom = std::find_if(mask->coverage.rbegin(), mask->coverage.rend(), visible);
        const auto first = mask->bounds.top + static_cast<long>((top - mask->coverage.begin()) / width);
        const auto last = mask->bounds.bottom - static_cast<long>((bottom - mask->coverage.rbegin()) / width);
        ink_height[count] = static_cast<float>(last - first) * 0.5f;
        ink_center[count++] = static_cast<float>(last + first) * 0.25f;
    }
    if (count) {
        const float source_height = median(ink_height, count);
        const float scale = 1.05f * target.height / source_height;
        return {raster_em * scale, target.center - median(ink_center, count) * scale};
    }
    const float pixels = target.has_capitals ? target.height * em / cap : target.line * em / span;
    return {pixels, target.center + 0.5f * cap * pixels / em};
}

struct Rect { int x{}, y{}, w{}, h{}; };
struct Shelf { int x{}, y{}, height{}; };

std::optional<Rect> place(std::vector<Shelf>& shelves, int w, int h) {
    if (w > side || h > side) return std::nullopt;
    Shelf* best{};
    for (auto& shelf : shelves) {
        if (shelf.x + w <= side && h <= shelf.height &&
            (!best || shelf.height < best->height)) best = &shelf;
    }
    if (!best) {
        const auto y = shelves.empty() ? 0 : shelves.back().y + shelves.back().height;
        if (y + h > side) return std::nullopt;
        shelves.push_back({0, y, h});
        best = &shelves.back();
    }
    const Rect result{best->x, best->y, w, h};
    best->x += w;
    return result;
}

struct Tile {
    Glyph glyph{};
    Rect rect{};
    size_t face{};
    UINT16 index{};
    std::vector<uint8_t> pixels;
};

struct WesternStrip {
    Rect rect;
    std::vector<uint8_t> pixels;
};

void copy_block(std::span<uint8_t> page, const Rect& rect, const uint8_t* pixels) {
    for (int row = 0; row < rect.h; ++row)
        std::copy_n(pixels + size_t(row) * rect.w, rect.w,
                    page.data() + size_t(rect.y + row) * side + rect.x);
}

struct GlApi {
    bool desktop;
    void* (WINAPI* context)();
    void (WINAPI* bind)(unsigned, unsigned);
    void (WINAPI* generate)(int, unsigned*);
    void (WINAPI* remove)(int, const unsigned*);
    void (WINAPI* get_integer)(unsigned, int*);
    unsigned (WINAPI* error)();
    void (WINAPI* store)(unsigned, int);
    void (WINAPI* parameter)(unsigned, unsigned, int);
    void (WINAPI* image)(unsigned, int, int, int, int, int, unsigned, unsigned, const void*);
    void (WINAPI* sub_image)(unsigned, int, int, int, int, int, unsigned, unsigned, const void*);
};

template<bool Desktop>
const GlApi* backend_api() noexcept {
    static std::atomic<const GlApi*> loaded{};
    if (const auto* api = loaded.load(std::memory_order_acquire)) return api;
    const auto graphics = GetModuleHandleW(Desktop ? L"opengl32.dll" : L"libGLESv2.dll");
    const auto platform = Desktop ? graphics : GetModuleHandleW(L"libEGL.dll");
    if (!graphics || !platform) return nullptr;
    static const GlApi api{
        Desktop, procedure<decltype(GlApi::context)>(platform, Desktop ? "wglGetCurrentContext" : "eglGetCurrentContext"),
        procedure<decltype(GlApi::bind)>(graphics, "glBindTexture"),
        procedure<decltype(GlApi::generate)>(graphics, "glGenTextures"),
        procedure<decltype(GlApi::remove)>(graphics, "glDeleteTextures"),
        procedure<decltype(GlApi::get_integer)>(graphics, "glGetIntegerv"),
        procedure<decltype(GlApi::error)>(graphics, "glGetError"),
        procedure<decltype(GlApi::store)>(graphics, "glPixelStorei"),
        procedure<decltype(GlApi::parameter)>(graphics, "glTexParameteri"),
        procedure<decltype(GlApi::image)>(graphics, "glTexImage2D"),
        procedure<decltype(GlApi::sub_image)>(graphics, "glTexSubImage2D"),
    };
    if (!api.context || !api.bind || !api.generate || !api.remove || !api.get_integer ||
        !api.error || !api.store || !api.parameter || !api.image || !api.sub_image) return nullptr;
    loaded.store(&api, std::memory_order_release);
    return &api;
}

constexpr unsigned texture_2d = 0x0de1;
const GlApi* gl_api() noexcept {
    if (const auto* desktop = backend_api<true>(); desktop && desktop->context()) return desktop;
    const auto* angle = backend_api<false>();
    return angle && angle->context() ? angle : nullptr;
}

void clear_gl_errors(const GlApi& gl) noexcept {
    for (int i = 0; i < 8 && gl.error(); ++i) {}
}

constexpr unsigned red = 0x1903;
constexpr unsigned r8 = 0x8229;
constexpr unsigned unpack_alignment = 0x0cf5;
constexpr unsigned luminance = 0x1909;
constexpr unsigned unsigned_byte = 0x1401;

struct GlBinding {
    const GlApi& gl;
    int texture{};
    int alignment{};
    static constexpr unsigned unpack_fields[] = {0x0cf2, 0x0cf3, 0x0cf4};
    int unpack_values[3]{};

    GlBinding(const GlApi& api, unsigned name) noexcept : gl(api) {
        gl.get_integer(0x8069, &texture); // GL_TEXTURE_BINDING_2D
        gl.get_integer(unpack_alignment, &alignment);
        gl.bind(texture_2d, name);
        gl.store(unpack_alignment, 1);
        if (gl.desktop) for (size_t i = 0; i < 3; ++i) {
            gl.get_integer(unpack_fields[i], &unpack_values[i]);
            gl.store(unpack_fields[i], 0);
        }
    }
    ~GlBinding() {
        if (gl.desktop) for (size_t i = 0; i < 3; ++i) gl.store(unpack_fields[i], unpack_values[i]);
        gl.store(unpack_alignment, alignment);
        gl.bind(texture_2d, static_cast<unsigned>(texture));
    }
};

struct Page {
    std::vector<Shelf> shelves;
    std::unordered_map<uint32_t, Tile> tiles;
    // Map nodes stay at the same address when later runs add tiles.
    std::vector<Tile*> upload_order;
    size_t western_uploaded{}, glyphs_uploaded{};
    std::atomic<size_t> dirty_count{};
    std::atomic<size_t> dirty_bytes{};
    std::atomic<uint32_t> texture{};
    std::atomic<void*> context{};
    bool texture_owned{};
    unsigned pixel_format{};
};

int16_t glyph_unit(float pixels, float uv) noexcept {
    const auto units = std::round(pixels / uv);
    return static_cast<int16_t>(std::clamp(units, -32768.0f, 32767.0f));
}

bool valid_codepoint(uint32_t cp) noexcept {
    return cp <= 0x10ffff && (cp < 0xd800 || cp > 0xdfff);
}

}

struct DynamicFontAtlas::State {
    Header header{};
    uint16_t tail{};
    std::mutex lock;
    std::vector<std::unique_ptr<Page>> pages;
    std::atomic<size_t> page_count{};
    std::unordered_map<uint32_t, Glyph> western;
    std::vector<Shelf> western_shelves;
    std::vector<WesternStrip> western_strips;
    size_t western_shelf_area{};
    ComPtr<IDWriteFactory> factory;
    ComPtr<IDWriteFactory2> modern;
    ComPtr<IDWriteFontCollection> system;
    ComPtr<IDWriteFontFallback> fallback;
    CalibrationTarget calibration{};
    std::vector<Face> faces;
    size_t official_face_count{};
    std::vector<std::wstring> system_names;
    std::unordered_map<std::wstring, size_t> system_faces;
    bool bold{}, italic{};
    float scale{1.0f}, shift{};

    Page* page_at(uint16_t index) const noexcept {
        return index < page_count.load(std::memory_order_acquire) ? pages[index].get() : nullptr;
    }

    bool copy_western(DynamicWesternFont source);
    void load_face(const DynamicFontFace& source, const std::optional<DynamicFontCalibration>& fixed);
    bool add_system_face(const wchar_t* family, IDWriteFont* font = nullptr);
    std::optional<Tile> raster(uint32_t cp);
    bool raster_pixels(Tile& tile);
    const uint8_t* tile_pixels(const Tile& tile, Tile& rebuilt);
    void update_dirty(Page& page) const noexcept {
        page.dirty_count.store((page.western_uploaded < western_strips.size() ? 1 : 0) +
            page.upload_order.size() - page.glyphs_uploaded, std::memory_order_release);
    }
};

bool DynamicFontAtlas::State::copy_western(DynamicWesternFont source) {
    const auto original_side = source.font.header().atlas_size;
    if (source.font.distance_field() || !original_side ||
        source.coverage.size() != size_t(original_side) * original_side) return false;
    auto page = std::make_unique<Page>();
    const auto uv = header.uv_scale;
    if (!(uv > 0.0f && uv <= 1.0f)) return false;
    std::vector<Tile> tiles;
    for (const auto& glyph : source.font.glyphs()) {
        const auto width = static_cast<int>(std::ceil((glyph.box_right - glyph.offset_x) * uv - 1e-5));
        const auto height = static_cast<int>(std::ceil((glyph.box_bottom - glyph.offset_y) * uv - 1e-5));
        if (width > original_side - glyph.texture_x || height > original_side - glyph.texture_y)
            return false;
        if (width && height) tiles.push_back({glyph, {glyph.texture_x, glyph.texture_y, width, height}});
        else western.emplace(glyph.codepoint, glyph);
    }
    std::sort(tiles.begin(), tiles.end(), [](const Tile& a, const Tile& b) {
        return a.rect.h > b.rect.h;
    });
    std::vector<Rect> destinations;
    destinations.reserve(tiles.size());
    for (const auto& tile : tiles) {
        const auto to = place(western_shelves, tile.rect.w + 2 * border, tile.rect.h + 2 * border);
        if (!to) return false;
        destinations.push_back(*to);
    }
    for (const auto& shelf : western_shelves) {
        const auto bytes = size_t(shelf.x) * shelf.height;
        western_shelf_area += bytes;
        western_strips.push_back({{0, shelf.y, shelf.x, shelf.height}, std::vector<uint8_t>(bytes)});
    }
    for (size_t i = 0; i < tiles.size(); ++i) {
        auto& tile = tiles[i];
        const auto& from = tile.rect;
        const auto& to = destinations[i];
        const auto strip = std::find_if(western_strips.begin(), western_strips.end(),
            [&](const WesternStrip& item) { return item.rect.y == to.y; });
        for (int y = 0; y < to.h; ++y) {
            const auto sy = std::clamp(from.y + y - border, 0, original_side - 1);
            for (int x = 0; x < to.w; ++x) {
                const auto sx = std::clamp(from.x + x - border, 0, original_side - 1);
                strip->pixels[size_t(y) * strip->rect.w + to.x + x] =
                    source.coverage[size_t(sy) * original_side + sx];
            }
        }
        tile.glyph.texture_x = static_cast<uint16_t>(to.x + border);
        tile.glyph.texture_y = static_cast<uint16_t>(to.y + border);
        western.emplace(tile.glyph.codepoint, tile.glyph);
    }
    page->shelves = western_shelves;
    update_dirty(*page);
    pages[0] = std::move(page);
    page_count.store(1, std::memory_order_release);
    return true;
}

void DynamicFontAtlas::State::load_face(const DynamicFontFace& source,
                                       const std::optional<DynamicFontCalibration>& fixed) {
    if (source.file.empty() && source.family.empty()) return;
    Face face;
    if (!source.file.empty()) face.font = file_face(*factory.Get(), source);
    const auto font = source.file.empty() ? family_font(system.Get(), source.family.c_str(), bold, italic)
                                          : ComPtr<IDWriteFont>{};
    if (!finish_face(face, *factory.Get(), bold, italic, font.Get())) return;
    face.calibration = fixed ? *fixed : calibrate(*factory.Get(), modern.Get(), calibration, face);
    faces.push_back(std::move(face));
}

bool DynamicFontAtlas::State::add_system_face(const wchar_t* family, IDWriteFont* chosen) {
    if (system_faces.contains(family)) return true;
    const auto font = chosen ? ComPtr<IDWriteFont>{chosen} : family_font(system.Get(), family, bold, italic);
    Face face;
    if (!font || !finish_face(face, *factory.Get(), bold, italic, font.Get())) return false;
    face.calibration = calibrate(*factory.Get(), modern.Get(), calibration, face);
    const auto index = faces.size();
    faces.push_back(std::move(face));
    system_faces.emplace(family, index);
    return true;
}

std::optional<Tile> DynamicFontAtlas::State::raster(uint32_t cp) {
    if (!valid_codepoint(cp)) return std::nullopt;
    UINT16 index{};
    DWRITE_GLYPH_METRICS metrics{};
    const auto official_end = faces.begin() + official_face_count;
    auto selected = std::find_if(faces.begin(), official_end, [&](const Face& candidate) {
        return design_metrics(candidate, cp, index, metrics);
    });
    const Face* found = selected != official_end ? &*selected : nullptr;
    if (!found && fallback) {
        CodepointSource source(cp);
        UINT32 length{};
        ComPtr<IDWriteFont> mapped;
        float map_scale{};
        if (SUCCEEDED(fallback->MapCharacters(&source, 0, source.length(), system.Get(), nullptr,
            bold ? DWRITE_FONT_WEIGHT_BOLD : DWRITE_FONT_WEIGHT_NORMAL,
            italic ? DWRITE_FONT_STYLE_ITALIC : DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
            &length, &mapped, &map_scale)) && mapped && length == source.length()) {
            ComPtr<IDWriteFontFamily> family;
            ComPtr<IDWriteLocalizedStrings> names;
            UINT32 size{};
            if (SUCCEEDED(mapped->GetFontFamily(&family)) && SUCCEEDED(family->GetFamilyNames(&names)) &&
                SUCCEEDED(names->GetStringLength(0, &size))) {
                std::wstring name(size + 1, L'\0');
                if (SUCCEEDED(names->GetString(0, name.data(), size + 1))) {
                    name.resize(size);
                    if (add_system_face(name.c_str(), mapped.Get())) {
                        const auto& candidate = faces[system_faces.at(name)];
                        if (design_metrics(candidate, cp, index, metrics)) found = &candidate;
                    }
                }
            }
        }
    }
    if (!found) {
        for (const auto& name : system_names) {
            if (!add_system_face(name.c_str())) continue;
            const auto& candidate = faces[system_faces.at(name)];
            if (design_metrics(candidate, cp, index, metrics)) {
                found = &candidate;
                break;
            }
        }
    }
    if (!found) return std::nullopt;

    Tile result;
    result.face = static_cast<size_t>(found - faces.data());
    result.index = index;
    result.glyph.codepoint = cp;
    const float calibrated_em = found->calibration.pixel_size * scale;
    result.glyph.x_advance = glyph_unit(static_cast<float>(metrics.advanceWidth) * calibrated_em /
        found->metrics.designUnitsPerEm, header.uv_scale);
    result.glyph.tail = tail;
    if (!raster_pixels(result)) return std::nullopt;
    return result;
}

bool DynamicFontAtlas::State::raster_pixels(Tile& result) {
    const auto& face = faces[result.face];
    const float calibrated_em = face.calibration.pixel_size * scale;
    const float calibrated_baseline = face.calibration.baseline_shift_px + shift;
    const float texels_per_layout_unit = header.uv_scale;
    const float atlas_per_raster = calibrated_em / raster_em;
    auto& glyph = result.glyph;
    const auto mask = rasterize(*factory.Get(), modern.Get(), face, result.index);
    if (!mask) return false;
    if (mask->coverage.empty()) return true;

    const auto& box = mask->bounds;
    const int ink_width = box.right - box.left;
    const int ink_height = box.bottom - box.top;
    constexpr int halo = static_cast<int>(distance_range) + 2;
    const int width_2x = (ink_width + 2 * halo + 1) & ~1;
    const int height_2x = (ink_height + 2 * halo + 1) & ~1;
    std::vector<uint8_t> padded(size_t(width_2x) * height_2x);
    for (int row = 0; row < ink_height; ++row)
        std::copy_n(mask->coverage.data() + size_t(row) * ink_width, ink_width,
                    padded.data() + size_t(row + halo) * width_2x + halo);
    const auto sdf = make_sdf_edt(padded, width_2x, height_2x, distance_range);
    if (sdf.empty()) return false;

    const int width = static_cast<int>(std::ceil(ink_width * atlas_per_raster * 0.5f));
    const int height = static_cast<int>(std::ceil(ink_height * atlas_per_raster * 0.5f));
    const Rect rect{0, 0, width + 2 * border, height + 2 * border};
    if (rect.w > side || rect.h > side) return false;
    result.rect = rect;
    result.pixels.resize(size_t(rect.w) * rect.h);
    const int sw = width_2x / 2;
    const int sh = height_2x / 2;
    if (atlas_per_raster == 1.0f) {
        constexpr int gap = border - halo / 2;
        for (int row = 0; row < sh; ++row)
            std::copy_n(sdf.data() + size_t(row) * sw, sw,
                        result.pixels.data() + size_t(row + gap) * rect.w + gap);
    } else {
        const float step = 1.0f / atlas_per_raster;
        const float start = (0.5f - border) * step + halo * 0.5f - 0.5f;
        const float bias = 128.0f - 127.5f * atlas_per_raster;
        struct Column { int index; float fraction; };
        std::vector<Column> columns;
        columns.reserve(rect.w);
        int left{};
        while (left < rect.w && start + left * step < 0.0f) ++left;
        for (int x = left; x < rect.w; ++x) {
            const float sx = start + x * step;
            if (sx >= sw - 1) break;
            const int ix = static_cast<int>(sx);
            columns.push_back({ix, sx - ix});
        }
        for (int y = 0; y < rect.h; ++y) {
            const float sy = start + y * step;
            if (sy < 0.0f || sy >= sh - 1) continue;
            const int iy = static_cast<int>(sy);
            const float dy = sy - iy;
            const auto* upper = sdf.data() + size_t(iy) * sw;
            const auto* lower = upper + sw;
            auto* pixel = result.pixels.data() + size_t(y) * rect.w + left;
            for (const auto [ix, dx] : columns) {
                const float top = upper[ix] + dx * (upper[ix + 1] - upper[ix]);
                const float bottom = lower[ix] + dx * (lower[ix + 1] - lower[ix]);
                const float value = bias + atlas_per_raster * (top + dy * (bottom - top));
                *pixel++ = static_cast<uint8_t>(std::clamp(value, 0.0f, 255.0f));
            }
        }
    }
    // AP_Font_Run uses this same scale to derive both axes of UV from the layout box.
    const float atlas_left = box.left * atlas_per_raster * 0.5f;
    const float atlas_top = box.top * atlas_per_raster * 0.5f + calibrated_baseline;
    glyph.offset_x = glyph_unit(atlas_left, texels_per_layout_unit);
    glyph.offset_y = glyph_unit(atlas_top, texels_per_layout_unit);
    glyph.box_right = glyph_unit(atlas_left + width, texels_per_layout_unit);
    glyph.box_bottom = glyph_unit(atlas_top + height, texels_per_layout_unit);
    glyph.texture_x = 4 * side;
    glyph.texture_y = face.faux_bold ? side : 0;
    return true;
}

const uint8_t* DynamicFontAtlas::State::tile_pixels(const Tile& tile, Tile& rebuilt) {
    if (!tile.pixels.empty()) return tile.pixels.data();
    rebuilt.face = tile.face;
    rebuilt.index = tile.index;
    if (!raster_pixels(rebuilt) || rebuilt.rect.w != tile.rect.w || rebuilt.rect.h != tile.rect.h)
        return nullptr;
    return rebuilt.pixels.data();
}

std::vector<DynamicSystemFont> enumerate_dynamic_system_fonts() noexcept {
    try {
        const auto factory = dwrite_factory();
        ComPtr<IDWriteFontCollection> collection;
        if (!factory || FAILED(factory->GetSystemFontCollection(&collection, FALSE))) return {};
        std::vector<DynamicSystemFont> result;
        for (UINT32 index = 0; index < collection->GetFontFamilyCount(); ++index) {
            ComPtr<IDWriteFontFamily> family;
            ComPtr<IDWriteLocalizedStrings> names;
            UINT32 length{};
            if (FAILED(collection->GetFontFamily(index, &family)) ||
                FAILED(family->GetFamilyNames(&names)) || FAILED(names->GetStringLength(0, &length)))
                continue;
            std::wstring name(length + 1, L'\0');
            if (FAILED(names->GetString(0, name.data(), length + 1))) continue;
            name.resize(length);
            ComPtr<IDWriteFont> font;
            BOOL cjk{};
            if (SUCCEEDED(family->GetFirstMatchingFont(DWRITE_FONT_WEIGHT_NORMAL,
                DWRITE_FONT_STRETCH_NORMAL, DWRITE_FONT_STYLE_NORMAL, &font))) font->HasCharacter(0x4e2d, &cjk);
            result.push_back({std::move(name), cjk != FALSE});
        }
        return result;
    } catch (...) {
        return {};
    }
}

DynamicFontAtlas::DynamicFontAtlas(std::unique_ptr<State> state) noexcept : state_(std::move(state)) {}
DynamicFontAtlas::~DynamicFontAtlas() { release_textures(); }

std::unique_ptr<DynamicFontAtlas> DynamicFontAtlas::create(const DynamicFontAtlasOptions& options,
                                                           DynamicWesternFont source) noexcept {
    try {
        if (!options.max_pages || !std::isfinite(options.scale) || options.scale <= 0.0f ||
            options.scale > 8.0f || !std::isfinite(options.baseline_shift_px)) return {};
        if (options.calibration && (!std::isfinite(options.calibration->pixel_size) ||
            options.calibration->pixel_size <= 0.0f || options.calibration->pixel_size > 128.0f ||
            !std::isfinite(options.calibration->baseline_shift_px))) return {};
        auto state = std::make_unique<State>();
        state->factory = dwrite_factory();
        if (!state->factory) return {};
        state->factory.As(&state->modern);
        state->factory->GetSystemFontCollection(&state->system, FALSE);
        if (state->modern) state->modern->GetSystemFontFallback(&state->fallback);
        state->header = source.font.header();
        state->header.atlas_size = side;
        if (const auto* regular = source.font.glyph_for('A')) state->tail = regular->tail;
        state->pages.resize(options.max_pages);
        if (!state->copy_western(source)) return {};
        state->bold = options.bold;
        state->italic = options.italic;
        state->scale = options.scale;
        state->shift = options.baseline_shift_px;
        state->calibration = calibration_target(source.font);
        state->load_face(options.primary, options.calibration);
        state->load_face(options.official_fallback, {});
        for (const auto& fallback : options.additional_fallbacks) state->load_face(fallback, {});
        state->official_face_count = state->faces.size();
        state->system_names = {L"Microsoft YaHei", L"SimSun", L"Microsoft JhengHei", L"Yu Gothic",
                               L"Malgun Gothic", L"Segoe UI Symbol", L"Segoe UI"};
        if (state->faces.empty() && !state->system) return {};
        return std::unique_ptr<DynamicFontAtlas>(new DynamicFontAtlas(std::move(state)));
    } catch (...) {
        return {};
    }
}

const Header& DynamicFontAtlas::header() const noexcept { return state_->header; }
size_t DynamicFontAtlas::page_count() const noexcept {
    return state_->page_count.load(std::memory_order_acquire);
}
uint16_t DynamicFontAtlas::page_limit() const noexcept {
    return static_cast<uint16_t>(state_->pages.size());
}

std::optional<DynamicAtlasGlyph> DynamicFontAtlas::resolve(uint32_t codepoint) noexcept {
    DynamicAtlasGlyph glyph;
    if (resolve_run(std::span(&codepoint, 1), std::span(&glyph, 1))) return glyph;
    return std::nullopt;
}

std::optional<uint16_t> DynamicFontAtlas::resolve_run(std::span<const uint32_t> codepoints,
                                                     std::span<DynamicAtlasGlyph> glyphs) noexcept {
    if (codepoints.size() != glyphs.size()) return std::nullopt;
    try {
        auto& state = *state_;
        const std::lock_guard guard(state.lock);
        auto fill = [&](uint16_t i) {
            const auto& page = *state.pages[i];
            for (size_t j = 0; j < codepoints.size(); ++j) {
                const auto western = state.western.find(codepoints[j]);
                glyphs[j] = {i, western != state.western.end() ? western->second :
                               page.tiles.at(codepoints[j]).glyph};
            }
        };
        const auto count = static_cast<uint16_t>(page_count());
        for (uint16_t i = 0; i < count; ++i) {
            const auto& page = *state.pages[i];
            if (std::all_of(codepoints.begin(), codepoints.end(), [&](uint32_t cp) {
                return state.western.contains(cp) || page.tiles.contains(cp);
            })) {
                fill(i);
                return i;
            }
        }

        struct Pending {
            Tile tile;
            const Tile* source{};
        };
        std::vector<Pending> pending;
        std::unordered_map<uint32_t, size_t> unique;
        size_t total_area{};
        for (const auto cp : codepoints) {
            if (state.western.contains(cp) || !unique.try_emplace(cp, pending.size()).second) continue;
            const auto from = std::find_if(state.pages.begin(), state.pages.begin() + count,
                [cp](const auto& page) { return page->tiles.contains(cp); });
            if (from != state.pages.begin() + count) {
                const auto& tile = (*from)->tiles.at(cp);
                pending.push_back({{tile.glyph, tile.rect, tile.face, tile.index, {}}, &tile});
            } else {
                auto raster = state.raster(cp);
                if (!raster) return std::nullopt;
                pending.push_back({std::move(*raster), nullptr});
            }
            const auto& rect = pending.back().tile.rect;
            total_area += size_t(rect.w) * rect.h;
            if (total_area > page_bytes - state.western_shelf_area) return std::nullopt;
        }
        std::sort(pending.begin(), pending.end(), [](const Pending& a, const Pending& b) {
            return a.tile.rect.h > b.tile.rect.h;
        });
        std::vector<Rect> locations(pending.size());
        for (uint16_t i = 0; i <= count && i < state.pages.size(); ++i) {
            auto* existing = state.pages[i].get();
            std::vector<Shelf> shelves;
            shelves = existing ? existing->shelves : state.western_shelves;
            bool fits = true;
            for (size_t j = 0; j < pending.size(); ++j) {
                locations[j] = {};
                const auto& tile = pending[j].tile;
                if (!tile.rect.w || (existing && existing->tiles.contains(tile.glyph.codepoint))) continue;
                const auto rect = place(shelves, tile.rect.w, tile.rect.h);
                if (!rect) {
                    fits = false;
                    break;
                }
                locations[j] = *rect;
            }
            if (!fits) continue;
            std::unique_ptr<Page> fresh;
            if (!existing) {
                fresh = std::make_unique<Page>();
                existing = fresh.get();
            }
            // Resolve all source blocks before changing the visible page.
            std::unordered_map<uint32_t, Tile> additions;
            additions.reserve(pending.size());
            size_t bytes{};
            for (size_t j = 0; j < pending.size(); ++j) {
                auto& item = pending[j];
                const auto& to = locations[j];
                const auto cp = item.tile.glyph.codepoint;
                if (existing->tiles.contains(cp)) continue;
                auto tile = std::move(item.tile);
                tile.rect = to;
                if (to.w) {
                    if (item.source) {
                        Tile rebuilt;
                        const auto* pixels = state.tile_pixels(*item.source, rebuilt);
                        if (!pixels) return std::nullopt;
                        tile.pixels.assign(pixels, pixels + size_t(to.w) * to.h);
                    }
                    tile.glyph.texture_x = static_cast<uint16_t>(4 * side + to.x + border);
                    tile.glyph.texture_y = static_cast<uint16_t>(tile.glyph.texture_y / side * side +
                                                                to.y + border);
                    bytes += tile.pixels.size();
                }
                additions.emplace(cp, std::move(tile));
            }
            existing->tiles.reserve(existing->tiles.size() + additions.size());
            const auto required = existing->upload_order.size() + additions.size();
            if (required > existing->upload_order.capacity())
                existing->upload_order.reserve(std::max(required, 2 * existing->upload_order.capacity()));
            for (auto& item : additions)
                if (item.second.rect.w) existing->upload_order.push_back(&item.second);
            existing->tiles.merge(additions);
            existing->shelves = std::move(shelves);
            existing->dirty_bytes.fetch_add(bytes, std::memory_order_relaxed);
            state.update_dirty(*existing);
            if (fresh) {
                state.pages[i] = std::move(fresh);
                state.page_count.store(size_t(i) + 1, std::memory_order_release);
            }
            fill(i);
            return i;
        }
    } catch (...) {
        return std::nullopt;
    }
    return std::nullopt;
}

size_t DynamicFontAtlas::pending_uploads(uint16_t index) const noexcept {
    const auto page = state_->page_at(index);
    return page ? page->dirty_count.load(std::memory_order_relaxed) : 0;
}

size_t DynamicFontAtlas::pending_pixel_bytes(uint16_t index) const noexcept {
    const auto page = state_->page_at(index);
    return page ? page->dirty_bytes.load(std::memory_order_relaxed) : 0;
}

size_t DynamicFontAtlas::western_template_bytes() const noexcept {
    return state_->western_shelf_area;
}

std::optional<std::vector<uint8_t>> DynamicFontAtlas::copy_page_coverage(uint16_t index) const noexcept {
    try {
        const std::lock_guard guard(state_->lock);
        const auto page = state_->page_at(index);
        if (!page) return std::nullopt;
        std::vector<uint8_t> coverage(page_bytes);
        for (const auto& strip : state_->western_strips)
            copy_block(coverage, strip.rect, strip.pixels.data());
        for (const auto* tile : page->upload_order) {
            Tile rebuilt;
            const auto* pixels = state_->tile_pixels(*tile, rebuilt);
            if (!pixels) return std::nullopt;
            copy_block(coverage, tile->rect, pixels);
        }
        return coverage;
    } catch (...) {}
    return std::nullopt;
}

void* DynamicFontAtlas::current_context() noexcept {
    const auto* gl = gl_api();
    return gl ? gl->context() : nullptr;
}

bool DynamicFontAtlas::has_current_context() noexcept {
    return gl_api() != nullptr;
}

uint32_t DynamicFontAtlas::bound_texture_2d() noexcept {
    int texture{};
    if (const auto* gl = gl_api()) gl->get_integer(0x8069, &texture);
    return static_cast<uint32_t>(texture);
}

void DynamicFontAtlas::bind_texture_2d(uint32_t texture) noexcept {
    if (const auto* gl = gl_api()) gl->bind(texture_2d, texture);
}

uint32_t DynamicFontAtlas::upload_page(uint16_t index, uint32_t existing_texture) noexcept {
    auto& state = *state_;
    auto* page = state.page_at(index);
    if (!page) return 0;
    const auto* gl = gl_api();
    auto* context = gl ? gl->context() : nullptr;
    if (!context) return 0;
    const auto ready = page->texture.load(std::memory_order_relaxed);
    if (ready && context == page->context.load(std::memory_order_relaxed) &&
        (!existing_texture || ready == existing_texture) &&
        !page->dirty_count.load(std::memory_order_acquire)) return ready;
    try {
        const std::lock_guard guard(state.lock);
        const auto previous = page->texture.load(std::memory_order_relaxed);
        if (page->context && page->context != context) return 0;
        clear_gl_errors(*gl);
        auto texture = existing_texture ? existing_texture : previous;
        const bool create = !texture || texture != previous;
        if (!texture) gl->generate(1, &texture);
        if (!texture) return 0;
        if (create) {
            bool allocated{};
            {
                const GlBinding binding(*gl, texture);
                if (!gl->error()) {
                    gl->parameter(texture_2d, 0x2801, 0x2601); // GL_TEXTURE_MIN_FILTER, GL_LINEAR
                    gl->parameter(texture_2d, 0x2800, 0x2601); // GL_TEXTURE_MAG_FILTER, GL_LINEAR
                    gl->parameter(texture_2d, 0x2802, 0x812f); // GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE
                    gl->parameter(texture_2d, 0x2803, 0x812f); // GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE
                    if (gl->desktop) {
                        gl->image(texture_2d, 0, r8, side, side, 0, red, unsigned_byte, nullptr);
                        allocated = !gl->error();
                        if (allocated) page->pixel_format = red;
                        else clear_gl_errors(*gl);
                    }
                    if (!allocated) {
                        gl->image(texture_2d, 0, luminance, side, side, 0, luminance, unsigned_byte, nullptr);
                        allocated = !gl->error();
                        if (allocated) page->pixel_format = luminance;
                    }
                }
            }
            if (!allocated) {
                if (!existing_texture) gl->remove(1, &texture);
                return 0;
            }
            if (previous && page->texture_owned) gl->remove(1, &previous);
            page->western_uploaded = page->glyphs_uploaded = 0;
            state.update_dirty(*page);
            page->texture_owned = !existing_texture;
            page->context = context;
            page->texture.store(texture, std::memory_order_relaxed);
        }

        if (page->dirty_count.load(std::memory_order_relaxed)) {
            const GlBinding binding(*gl, texture);
            if (gl->error()) return 0;
            const auto upload = [&](const Rect& rect, const uint8_t* pixels) {
                gl->sub_image(texture_2d, 0, rect.x, rect.y, rect.w, rect.h, page->pixel_format,
                              unsigned_byte, pixels);
                return !gl->error();
            };
            while (page->western_uploaded < state.western_strips.size()) {
                const auto& strip = state.western_strips[page->western_uploaded];
                if (!upload(strip.rect, strip.pixels.data())) return 0;
                ++page->western_uploaded;
            }
            state.update_dirty(*page);
            while (page->glyphs_uploaded < page->upload_order.size()) {
                auto& tile = *page->upload_order[page->glyphs_uploaded];
                Tile rebuilt;
                const auto* pixels = state.tile_pixels(tile, rebuilt);
                if (!pixels || !upload(tile.rect, pixels)) return 0;
                page->dirty_bytes.fetch_sub(tile.pixels.size(), std::memory_order_relaxed);
                std::vector<uint8_t>().swap(tile.pixels);
                ++page->glyphs_uploaded;
                state.update_dirty(*page);
            }
        }
        return texture;
    } catch (...) {
        return 0;
    }
}

void DynamicFontAtlas::release_textures() noexcept {
    const auto* gl = gl_api();
    auto* context = gl ? gl->context() : nullptr;
    if (!context) return;
    const std::lock_guard guard(state_->lock);
    for (size_t i = 0; i < page_count(); ++i) {
        auto& page = *state_->pages[i];
        if (page.context != context) continue;
        const auto texture = page.texture.exchange(0, std::memory_order_relaxed);
        if (texture && page.texture_owned) gl->remove(1, &texture);
        page.context = nullptr;
        page.texture_owned = false;
        page.western_uploaded = page.glyphs_uploaded = 0;
        state_->update_dirty(page);
    }
}

}

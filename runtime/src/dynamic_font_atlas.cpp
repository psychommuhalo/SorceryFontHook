#include "sfh/dynamic_font_atlas.h"
#include "sfh/msdf_generator.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <dwrite_3.h>
#include <wrl/client.h>

// FreeType 2.13.3, https://freetype.org/ (FreeType License, third_party/freetype/FTL.TXT).
#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_LCD_FILTER_H
#include FT_MODULE_H
#include FT_OUTLINE_H
#include "outline_bold.h"
#include "sfh/log.h"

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
// AP_Font_Run adds four texels on each side before linear filtering.
constexpr int border = 6;
constexpr size_t page_area = size_t(side) * side;
constexpr size_t rgba_channels = 4;

template<class T>
T procedure(HMODULE module, const char* name) noexcept {
    return std::bit_cast<T>(GetProcAddress(module, name));
}

ComPtr<IDWriteFactory> dwrite_factory(Logger* logger = nullptr) noexcept {
    static const auto create = [] {
        const auto module = LoadLibraryExW(L"dwrite.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        return module ? procedure<decltype(&DWriteCreateFactory)>(module, "DWriteCreateFactory") : nullptr;
    }();
    ComPtr<IDWriteFactory> factory;
    const auto result = create ? create(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
        reinterpret_cast<IUnknown**>(factory.GetAddressOf())) : HRESULT_FROM_WIN32(ERROR_PROC_NOT_FOUND);
    if (FAILED(result) && logger)
        logger->write(LogSeverity::warning, "font dwrite factory unavailable hresult=0x%08lx", result);
    return factory;
}

// The stream pins a read-only fragment until every worker has released its FT_Face.
struct FontFragment {
    ComPtr<IDWriteFontFileStream> stream;
    const void* data{};
    void* context{};
    FT_Long length{}, index{};

    ~FontFragment() { if (data) stream->ReleaseFileFragment(context); }

    explicit FontFragment(IDWriteFontFace& font) noexcept {
        UINT32 count = 1, key_size{};
        UINT64 size{};
        ComPtr<IDWriteFontFile> file;
        ComPtr<IDWriteFontFileLoader> loader;
        const void* key{};
        if (FAILED(font.GetFiles(&count, &file)) || count != 1 || !file ||
            FAILED(file->GetLoader(&loader)) || FAILED(file->GetReferenceKey(&key, &key_size)) ||
            FAILED(loader->CreateStreamFromKey(key, key_size, &stream)) ||
            FAILED(stream->GetFileSize(&size)) || !size || size > LONG_MAX) return;
        length = static_cast<FT_Long>(size);
        index = static_cast<FT_Long>(font.GetIndex());
        if (FAILED(stream->ReadFileFragment(&data, 0, size, &context))) data = nullptr;
    }
};

struct RasterSlot {
    FT_Library library{};
    std::vector<FT_Face> fonts;
    bool initialized{};

    ~RasterSlot() {
        for (auto font : fonts) if (font) FT_Done_Face(font);
        if (library) FT_Done_FreeType(library);
    }

    FT_Face get(size_t index, const FontFragment& file) {
        if (!initialized) {
            initialized = true;
            if (FT_Init_FreeType(&library)) return nullptr;
            // Keep light hinting and add horizontal-stroke support to the hinted outline below.
            constexpr FT_Bool no_darkening = true;
            // Each color phase contributes 85 or 86 / 256 to a gray edge.
            FT_Byte weights[]{0x08, 0x4d, 0x56, 0x4d, 0x08};
            if (FT_Property_Set(library, "autofitter", "no-stem-darkening", &no_darkening) ||
                FT_Library_SetLcdFilter(library, FT_LCD_FILTER_DEFAULT) ||
                FT_Library_SetLcdFilterWeights(library, weights)) {
                FT_Done_FreeType(library);
                library = nullptr;
            }
        }
        if (!library) return nullptr;
        if (fonts.size() <= index) fonts.resize(index + 1);
        auto& font = fonts[index];
        if (!font && FT_New_Memory_Face(library, static_cast<const FT_Byte*>(file.data),
                file.length, file.index, &font)) return nullptr;
        return font;
    }
};

struct Face {
    ComPtr<IDWriteFontFace> font;
    DWRITE_FONT_METRICS metrics{};
    DynamicFontCalibration calibration{};
    bool faux_bold{};
    bool faux_italic{};
    float bold_ratio{};
    std::unique_ptr<FontFragment> fragment;
};

ComPtr<IDWriteFontFace> simulated_face(IDWriteFactory& factory, IDWriteFontFace& face,
                                     DWRITE_FONT_SIMULATIONS simulations) noexcept {
    UINT32 count = 1;
    ComPtr<IDWriteFontFile> file;
    ComPtr<IDWriteFontFace> result;
    if (SUCCEEDED(face.GetFiles(&count, &file)) && count == 1) {
        auto* files = file.Get();
        factory.CreateFontFace(face.GetType(), 1, &files, face.GetIndex(), simulations, &result);
    }
    return result;
}

bool design_metrics(const Face& face, uint32_t cp, UINT16& index,
                    DWRITE_GLYPH_METRICS& metrics) noexcept {
    return SUCCEEDED(face.font->GetGlyphIndices(&cp, 1, &index)) && index != 0 &&
        SUCCEEDED(face.font->GetDesignGlyphMetrics(&index, 1, &metrics, FALSE));
}

ComPtr<IDWriteFontFace> file_face(IDWriteFactory& factory, const DynamicFontFace& source, Logger* logger) noexcept {
    ComPtr<IDWriteFontFile> file;
    BOOL supported{};
    DWRITE_FONT_FILE_TYPE file_type{};
    DWRITE_FONT_FACE_TYPE face_type{};
    UINT32 count{};
    ComPtr<IDWriteFontFace> face;
    HRESULT result = factory.CreateFontFileReference(source.file.c_str(), nullptr, &file);
    if (SUCCEEDED(result)) result = file->Analyze(&supported, &file_type, &face_type, &count);
    if (SUCCEEDED(result)) {
        if (!supported || source.face_index >= count) result = DWRITE_E_FILEFORMAT;
        else {
            auto* files = file.Get();
            result = factory.CreateFontFace(face_type, 1, &files, source.face_index,
                                            DWRITE_FONT_SIMULATIONS_NONE, &face);
        }
    }
    if (FAILED(result) && logger)
        logger->write(LogSeverity::warning, "font %ls unavailable hresult=0x%08lx", source.file.c_str(), result);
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
    if (simulated != DWRITE_FONT_SIMULATIONS_NONE) {
        auto regular = simulated_face(factory, *result.font.Get(), DWRITE_FONT_SIMULATIONS_NONE);
        if (!regular) return false;
        result.font = std::move(regular);
    }

    bool is_bold = font && simulated == DWRITE_FONT_SIMULATIONS_NONE &&
        font->GetWeight() >= DWRITE_FONT_WEIGHT_DEMI_BOLD;
    bool is_italic = font && !(simulated & DWRITE_FONT_SIMULATIONS_OBLIQUE) &&
        font->GetStyle() != DWRITE_FONT_STYLE_NORMAL;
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
        if (SUCCEEDED(result.font->TryGetFontTable(DWRITE_MAKE_OPENTYPE_TAG('O', 'S', '/', '2'),
            &data, &size, &context, &exists)) && exists) {
            if (size >= 6) {
                const auto* bytes = static_cast<const uint8_t*>(data);
                is_bold = (unsigned(bytes[4]) * 256 + bytes[5]) >= DWRITE_FONT_WEIGHT_DEMI_BOLD;
            }
            result.font->ReleaseFontTable(context);
        }
    }
    result.faux_bold = bold && !is_bold;
    result.faux_italic = italic && !is_italic;
    result.font->GetMetrics(&result.metrics);
    if (result.faux_bold) result.bold_ratio = measure_stem_ratio(*result.font.Get());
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

DynamicFontCalibration calibrate(CalibrationTarget target, const Face& face) {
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
        const float top = static_cast<float>(glyph.topSideBearing - glyph.verticalOriginY);
        const float height = static_cast<float>(glyph.advanceHeight) - glyph.topSideBearing - glyph.bottomSideBearing;
        if (height <= 0.0f) continue;
        ink_height[count] = height;
        ink_center[count++] = top + 0.5f * height;
    }
    if (count) {
        const float source_height = median(ink_height, count);
        const float scale = 1.05f * target.height / source_height;
        return {em * scale, target.center - median(ink_center, count) * scale};
    }
    const float pixels = target.has_capitals ? target.height * em / cap : target.line * em / span;
    return {pixels, target.center + 0.5f * cap * pixels / em};
}

struct Rect { int x{}, y{}, w{}, h{}; };
struct Shelf { int x{}, y{}, height{}; };

std::optional<Rect> place(std::vector<Shelf>& shelves, int w, int h) {
    // Zero-ink quads can sample the last few columns of the preceding plane.
    constexpr int right_guard = side - border;
    if (w >= right_guard || h >= side) return std::nullopt;
    Shelf* best{};
    for (auto& shelf : shelves) {
        if (shelf.x + w < right_guard && h <= shelf.height &&
            (!best || shelf.height < best->height)) best = &shelf;
    }
    if (!best) {
        const auto y = shelves.empty() ? 0 : shelves.back().y + shelves.back().height;
        if (y + h >= side) return std::nullopt;
        shelves.push_back({0, y, h});
        best = &shelves.back();
    }
    const Rect result{best->x, best->y, w, h};
    best->x += w;
    return result;
}

struct CachedGlyph {
    Glyph glyph{};
    GlyphMetricsCache metrics{};
};

struct Tile : CachedGlyph {
    Rect rect{};
    size_t face{};
    UINT16 index{};
    std::vector<uint8_t> pixels;
};

struct WesternStrip {
    Rect rect;
    std::vector<uint8_t> pixels;
};

struct AtlasSource {
    DynamicFontAtlasOptions options;
    std::vector<uint8_t> western;
};

void copy_block(std::span<uint8_t> page, const Rect& rect, const uint8_t* pixels, size_t channels) {
    for (int row = 0; row < rect.h; ++row)
        std::copy_n(pixels + size_t(row) * rect.w * channels, rect.w * channels,
                    page.data() + (size_t(rect.y + row) * side + rect.x) * channels);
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

constexpr unsigned rgba = 0x1908;
constexpr unsigned rgba8 = 0x8058;
constexpr unsigned red = 0x1903;
constexpr unsigned r8 = 0x8229;
constexpr unsigned luminance = 0x1909;
constexpr unsigned unpack_alignment = 0x0cf5;
constexpr unsigned unsigned_byte = 0x1401;

struct GlBinding {
    const GlApi& gl;
    int texture{};
    int alignment{};
    static constexpr unsigned unpack_fields[] = {0x0cf2, 0x0cf3, 0x0cf4};
    int unpack_values[3]{};

    GlBinding(const GlApi& api, unsigned name, int atlas_alignment) noexcept : gl(api) {
        gl.get_integer(0x8069, &texture); // GL_TEXTURE_BINDING_2D
        gl.get_integer(unpack_alignment, &alignment);
        gl.bind(texture_2d, name);
        gl.store(unpack_alignment, atlas_alignment);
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
    unsigned texture_format{};
    bool texture_owned{};
};

int16_t glyph_unit(float pixels, float uv) noexcept {
    const auto units = std::round(pixels / uv);
    return static_cast<int16_t>(std::clamp(units, -32768.0f, 32767.0f));
}

bool valid_codepoint(uint32_t cp) noexcept {
    return cp <= 0x10ffff && (cp < 0xd800 || cp > 0xdfff);
}

bool uses_cjk_punctuation(uint32_t cp) noexcept {
    switch (cp) {
    case 0x00b7: case 0x2014: case 0x2018: case 0x2019:
    case 0x201c: case 0x201d: case 0x2026:
        return true;
    default:
        return false;
    }
}

bool snaps_cjk_advance(uint32_t cp, JisClass type) noexcept {
    if (type == JisClass::han || type == JisClass::kana || type == JisClass::small_kana ||
        type == JisClass::iteration || type == JisClass::prolonged || uses_cjk_punctuation(cp)) return true;
    return (cp >= 0x1100 && cp <= 0x11ff) || (cp >= 0x3001 && cp <= 0x303f) ||
        (cp >= 0x3130 && cp <= 0x318f) || (cp >= 0xa960 && cp <= 0xa97f) ||
        (cp >= 0xac00 && cp <= 0xd7ff) || (cp >= 0xfe10 && cp <= 0xfe1f) ||
        (cp >= 0xfe30 && cp <= 0xfe6b) || (cp >= 0xff01 && cp <= 0xff65 && type != JisClass::latin);
}

float faux_bold_offset(const Face& face, float em) noexcept {
    if (!face.faux_bold) return 0.0f;
    if (em < 14.f) return std::clamp(em / 14.f, .55f, 1.f);
    return 1.f + std::clamp((em - 48.f) * .055f, 0.f, .85f);
}

}

struct DynamicFontAtlas::State {
    ~State() {
        if (raster_work) CloseThreadpoolWork(raster_work);
    }

    Header header{};
    uint16_t tail{};
    std::mutex lock;
    std::vector<std::unique_ptr<Page>> pages;
    std::atomic<size_t> page_count{};
    std::shared_ptr<const AtlasSource> original;
    std::unordered_map<uint32_t, CachedGlyph> western;
    std::vector<Shelf> western_shelves;
    std::vector<WesternStrip> western_strips;
    size_t western_shelf_area{};
    ComPtr<IDWriteFactory> factory;
    ComPtr<IDWriteFactory2> modern;
    ComPtr<IDWriteFontCollection> system;
    ComPtr<IDWriteFontFallback> fallback;
    CalibrationTarget calibration{};
    std::vector<Face> faces;
    std::array<RasterSlot, 8> raster_slots;
    FontSubpixel subpixel{};
    size_t official_face_count{};
    std::vector<std::wstring> system_names;
    std::unordered_map<std::wstring, size_t> system_faces;
    bool bold{}, italic{}, pixel_coverage{};
    float scale{1.0f}, shift{}, atlas_scale{}, native_uv{};
    struct RasterBatch {
        std::span<Tile*> tiles;
        std::atomic<size_t> next{};
        std::atomic<bool> failed{};
        std::atomic<size_t> slot{};
    };
    PTP_WORK raster_work{};
    RasterBatch* raster_job{};

    size_t channels() const noexcept { return pixel_coverage && subpixel == FontSubpixel::off ? 1 : rgba_channels; }

    Page* page_at(uint16_t index) const noexcept {
        return index < page_count.load(std::memory_order_acquire) ? pages[index].get() : nullptr;
    }

    bool copy_western(DynamicWesternFont source);
    void load_face(const DynamicFontFace& source, const std::optional<DynamicFontCalibration>& fixed, Logger* logger);
    bool add_system_face(const wchar_t* family, IDWriteFont* font = nullptr);
    std::optional<Tile> prepare_glyph(uint32_t cp);
    bool raster_coverage(Tile& tile, const Face& face, float em, float baseline) const;
    bool set_glyph_bounds(Tile& tile, int left, float top, int width, int height) const noexcept;
    bool raster_freetype(Tile& tile, const Face& face, float em, float baseline, RasterSlot& slot) const;
    bool raster_pixels(Tile& tile, size_t slot = 0);
    bool raster_batch(std::span<Tile*> tiles);
    static void CALLBACK raster_worker(PTP_CALLBACK_INSTANCE, void* context, PTP_WORK) noexcept;
    const uint8_t* tile_pixels(const Tile& tile, Tile& rebuilt);
    void update_dirty(Page& page) const noexcept {
        page.dirty_count.store((page.western_uploaded < western_strips.size() ? 1 : 0) +
            page.upload_order.size() - page.glyphs_uploaded, std::memory_order_release);
    }
};

bool DynamicFontAtlas::State::copy_western(DynamicWesternFont source) {
    const auto original_side = source.font.header().atlas_size;
    if (!original_side ||
        source.coverage.size() != size_t(original_side) * original_side) return false;
    auto page = std::make_unique<Page>();
    const auto uv = header.uv_scale;
    if (!std::isfinite(uv) || uv <= 0.0f) return false;
    std::vector<Tile> tiles;
    const float western_em_units = source.font.header().units_per_em;
    const int multiplier = header.units_per_em / source.font.header().units_per_em;
    for (const auto& glyph : source.font.glyphs()) {
        if (uses_cjk_punctuation(glyph.codepoint)) continue;
        const auto width = static_cast<int>(std::ceil((glyph.box_right - glyph.offset_x) * native_uv));
        const auto height = static_cast<int>(std::ceil((glyph.box_bottom - glyph.offset_y) * native_uv));
        CachedGlyph cached{glyph, {
            glyph.offset_x / western_em_units,
            (glyph.x_advance - glyph.box_right) / western_em_units,
            glyph.x_advance / western_em_units,
            static_cast<float>(header.units_per_em),
            jis_class(glyph.codepoint),
        }};
        if (multiplier > 1) {
            auto& g = cached.glyph;
            for (auto* value : {&g.x_advance, &g.offset_x, &g.offset_y, &g.box_right, &g.box_bottom}) {
                const int scaled = *value * multiplier;
                if (scaled < INT16_MIN || scaled > INT16_MAX) return false;
                *value = static_cast<int16_t>(scaled);
            }
        }
        if (width <= 0 || height <= 0) {
            cached.glyph.texture_x = blank_texture_x;
            cached.glyph.texture_y = 0;
            western.emplace(glyph.codepoint, cached);
            continue;
        }
        if (width > original_side - glyph.texture_x || height > original_side - glyph.texture_y)
            return false;
        tiles.push_back({cached, {glyph.texture_x, glyph.texture_y, width, height}});
    }
    std::sort(tiles.begin(), tiles.end(), [](const Tile& a, const Tile& b) {
        return a.rect.h > b.rect.h;
    });
    std::vector<Rect> destinations;
    destinations.reserve(tiles.size());
    for (const auto& tile : tiles) {
        const auto& g = tile.glyph;
        const float width = std::ceil((g.box_right - g.offset_x) * uv);
        const float height = std::ceil((g.box_bottom - g.offset_y) * uv);
        if (width >= side - 3 * border || height >= side - 2 * border) return false;
        const auto to = place(western_shelves, static_cast<int>(width) + 2 * border,
                              static_cast<int>(height) + 2 * border);
        if (!to) return false;
        destinations.push_back(*to);
    }
    for (const auto& shelf : western_shelves) {
        const auto area = size_t(shelf.x) * shelf.height;
        western_shelf_area += area;
        western_strips.push_back({{0, shelf.y, shelf.x, shelf.height}, std::vector<uint8_t>(area * channels())});
    }
    for (size_t i = 0; i < tiles.size(); ++i) {
        auto& tile = tiles[i];
        const auto& from = tile.rect;
        const auto& to = destinations[i];
        const auto strip = std::find_if(western_strips.begin(), western_strips.end(),
            [&](const WesternStrip& item) { return item.rect.y == to.y; });
        // Integrate each destination footprint over just this glyph. The guard stays transparent.
        const int width = to.w - 2 * border;
        const int height = to.h - 2 * border;
        const float dx = static_cast<float>(from.w) / width;
        const float dy = static_cast<float>(from.h) / height;
        for (int y = 0; y < height; ++y) {
            const float top = y * dy, bottom = (y + 1) * dy;
            for (int x = 0; x < width; ++x) {
                const float left = x * dx, right = (x + 1) * dx;
                float sum = 0;
                for (int sy = static_cast<int>(top); sy < bottom && sy < from.h; ++sy) {
                    const float weight = std::min(bottom, sy + 1.0f) - std::max(top, float(sy));
                    const auto row = size_t(from.y + sy) * original_side + from.x;
                    for (int sx = static_cast<int>(left); sx < right && sx < from.w; ++sx) {
                        const float overlap = std::min(right, sx + 1.0f) - std::max(left, float(sx));
                        sum += source.coverage[row + sx] * overlap * weight;
                    }
                }
                const auto offset = size_t(y + border) * strip->rect.w + to.x + border + x;
                const auto value = static_cast<uint8_t>(std::min(255.0f, sum / (dx * dy) + 0.5f));
                std::fill_n(strip->pixels.data() + offset * channels(), pixel_coverage ? channels() : 1, value);
            }
        }
        tile.glyph.texture_x = static_cast<uint16_t>((pixel_coverage ? side : 0) + to.x + border);
        tile.glyph.texture_y = static_cast<uint16_t>(to.y + border);
        western.emplace(tile.glyph.codepoint, tile);
    }
    page->shelves = western_shelves;
    update_dirty(*page);
    pages[0] = std::move(page);
    page_count.store(1, std::memory_order_release);
    return true;
}

void DynamicFontAtlas::State::load_face(const DynamicFontFace& source,
                                       const std::optional<DynamicFontCalibration>& fixed, Logger* logger) {
    if (source.file.empty() && source.family.empty()) return;
    Face face;
    if (!source.file.empty()) face.font = file_face(*factory.Get(), source, logger);
    const auto font = source.file.empty() ? family_font(system.Get(), source.family.c_str(), bold, italic)
                                          : ComPtr<IDWriteFont>{};
    if (!finish_face(face, *factory.Get(), bold, italic, font.Get())) return;
    face.calibration = fixed ? *fixed : calibrate(calibration, face);
    faces.push_back(std::move(face));
}

bool DynamicFontAtlas::State::add_system_face(const wchar_t* family, IDWriteFont* chosen) {
    if (system_faces.contains(family)) return true;
    const auto font = chosen ? ComPtr<IDWriteFont>{chosen} : family_font(system.Get(), family, bold, italic);
    Face face;
    if (!font || !finish_face(face, *factory.Get(), bold, italic, font.Get())) return false;
    face.calibration = calibrate(calibration, face);
    const auto index = faces.size();
    faces.push_back(std::move(face));
    system_faces.emplace(family, index);
    return true;
}

std::optional<Tile> DynamicFontAtlas::State::prepare_glyph(uint32_t cp) {
    if (!valid_codepoint(cp)) return std::nullopt;
    if (cp == 0x200b || cp == '\r' || cp == '\n') {
        Tile blank;
        blank.glyph.codepoint = cp;
        blank.glyph.tail = tail;
        blank.glyph.texture_x = blank_texture_x;
        blank.metrics.jis_class = jis_class(cp);
        return blank;
    }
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
    if (pixel_coverage && !found->fragment)
        faces[result.face].fragment = std::make_unique<FontFragment>(*found->font.Get());
    result.index = index;
    result.glyph.codepoint = cp;
    const float calibrated_em = found->calibration.pixel_size * scale;
    const float design_em = found->metrics.designUnitsPerEm;
    // Keep unrounded face metrics in em and use native UV for the layout conversion.
    result.metrics = {
        metrics.leftSideBearing / design_em,
        metrics.rightSideBearing / design_em,
        metrics.advanceWidth / design_em,
        pixel_coverage ? calibrated_em * atlas_scale / header.uv_scale : calibrated_em / native_uv,
        jis_class(cp),
    };
    if (pixel_coverage) {
        const float em = calibrated_em * atlas_scale;
        if (!(em > 0.0f && std::isfinite(em))) return std::nullopt;
        const float advance = result.metrics.advance_em * em;
        const float bold_x = metrics.advanceWidth && result.metrics.jis_class != JisClass::space
            ? faux_bold_offset(*found, em) : 0.0f;
        const float advance_px = snaps_cjk_advance(cp, result.metrics.jis_class)
            ? std::round(advance) + std::round(bold_x) : advance + bold_x;
        result.glyph.x_advance = glyph_unit(advance_px, header.uv_scale);
        const float advance_em = result.glyph.x_advance / result.metrics.em_units;
        result.metrics.rsb_em += advance_em - result.metrics.advance_em;
        result.metrics.advance_em = advance_em;
    } else {
        result.glyph.x_advance = glyph_unit(static_cast<float>(metrics.advanceWidth) * calibrated_em /
            design_em, native_uv);
    }
    result.glyph.tail = tail;
    return result;
}

bool DynamicFontAtlas::State::set_glyph_bounds(Tile& result, int left, float top, int width, int height) const noexcept {
    if (width <= 0 || height <= 0 || width >= side - 2 * border || height >= side - 2 * border) return false;
    const float uv = header.uv_scale;
    auto& glyph = result.glyph;
    glyph.offset_x = glyph_unit(static_cast<float>(left), uv);
    glyph.offset_y = glyph_unit(top, uv);
    // AP_Font_Run takes ceil(span * uv). Choose the nearest span within the bitmap.
    const auto extent = [uv](int pixels) {
        const auto units = static_cast<int>(std::min(65535.0, std::round(pixels / double(uv))));
        return units * uv > pixels ? units - 1 : units;
    };
    const int w = extent(width);
    const int h = extent(height);
    const int right = glyph.offset_x + w;
    const int bottom = glyph.offset_y + h;
    if (right > INT16_MAX || bottom > INT16_MAX) return false;
    if (pixel_coverage && (std::abs(glyph.offset_x * uv - left) >= .05f ||
        std::abs(glyph.offset_y * uv - top) >= .05f || std::abs(w * uv - width) >= .05f ||
        std::abs(h * uv - height) >= .05f)) return false;
    glyph.box_right = static_cast<int16_t>(right);
    glyph.box_bottom = static_cast<int16_t>(bottom);
    result.rect = {0, 0, width + 2 * border, height + 2 * border};
    return true;
}

bool DynamicFontAtlas::State::raster_coverage(Tile& result, const Face& face, float em, float baseline) const {
    const float bold_x = faux_bold_offset(face, em);
    // At small sizes a thin stem can straddle two pixels. Let DirectWrite combine
    // both integer origins before it quantizes the grayscale coverage.
    const bool paired = bold_x == 1.f && em < 20.f;
    const UINT16 indices[]{result.index, result.index};
    const float advances[]{1.f, 0.f};
    const DWRITE_GLYPH_RUN run{
        face.font.Get(), em, paired ? 2u : 1u, indices,
        paired ? advances : nullptr, nullptr, FALSE, 0,
    };
    const DWRITE_MATRIX shear{1.0f, 0.0f, -0.20f, 1.0f, 0.0f, 0.0f};
    constexpr auto texture = DWRITE_TEXTURE_ALIASED_1x1;
    const std::array offsets{0.0f, bold_x, 0.5f * bold_x};
    const size_t count = paired || bold_x == 0.f ? 1 : bold_x > 1.05f ? 3 : 2;
    struct Stamp {
        ComPtr<IDWriteGlyphRunAnalysis> analysis;
        RECT bounds{};
    };
    std::array<Stamp, 3> stamps;
    RECT bounds{};
    for (size_t i = 0; i < count; ++i) {
        auto& stamp = stamps[i];
        if (FAILED(modern->CreateGlyphRunAnalysis(&run, face.faux_italic ? &shear : nullptr,
            DWRITE_RENDERING_MODE_NATURAL_SYMMETRIC, DWRITE_MEASURING_MODE_NATURAL,
            DWRITE_GRID_FIT_MODE_ENABLED, DWRITE_TEXT_ANTIALIAS_MODE_GRAYSCALE, offsets[i], 0.0f,
            &stamp.analysis)) || FAILED(stamp.analysis->GetAlphaTextureBounds(texture, &stamp.bounds)))
            return false;
        const auto& rect = stamp.bounds;
        if (rect.right <= rect.left || rect.bottom <= rect.top) continue;
        if (bounds.right <= bounds.left) bounds = rect;
        else {
            bounds.left = std::min(bounds.left, rect.left);
            bounds.top = std::min(bounds.top, rect.top);
            bounds.right = std::max(bounds.right, rect.right);
            bounds.bottom = std::max(bounds.bottom, rect.bottom);
        }
    }
    if (bounds.right <= bounds.left) return true;
    const auto width = int64_t{bounds.right} - bounds.left;
    const auto height = int64_t{bounds.bottom} - bounds.top;
    if (width >= side || height >= side || !set_glyph_bounds(result, static_cast<int>(bounds.left),
        static_cast<float>(bounds.top) + std::round(baseline), static_cast<int>(width), static_cast<int>(height)))
        return false;

    result.pixels.resize(size_t(result.rect.w) * result.rect.h);
    std::vector<uint8_t> alpha;
    LONG ink_left = bounds.right;
    LONG ink_right = bounds.left;
    for (size_t i = 0; i < count; ++i) {
        const auto& stamp = stamps[i];
        const auto& rect = stamp.bounds;
        const auto stamp_width = rect.right - rect.left;
        const auto stamp_height = rect.bottom - rect.top;
        if (stamp_width <= 0 || stamp_height <= 0) continue;
        alpha.resize(size_t(stamp_width) * stamp_height);
        if (FAILED(stamp.analysis->CreateAlphaTexture(texture, &rect, alpha.data(),
            static_cast<UINT32>(alpha.size())))) return false;
        const auto x_offset = rect.left - bounds.left + border;
        const auto y_offset = rect.top - bounds.top + border;
        for (LONG y = 0; y < stamp_height; ++y) {
            auto* out = result.pixels.data() + size_t(y + y_offset) * result.rect.w + x_offset;
            const auto* in = alpha.data() + size_t(y) * stamp_width;
            for (LONG x = 0; x < stamp_width; ++x) {
                if (!in[x]) continue;
                out[x] = std::max(out[x], in[x]);
                ink_left = std::min(ink_left, rect.left + x);
                ink_right = std::max(ink_right, rect.left + x + 1);
            }
        }
    }
    if (ink_left >= ink_right) {
        result.rect = {};
        result.pixels.clear();
        result.glyph.offset_x = result.glyph.offset_y = result.glyph.box_right = result.glyph.box_bottom = 0;
        return true;
    }
    result.metrics.lsb_em = static_cast<float>(ink_left) / em;
    result.metrics.rsb_em = result.metrics.advance_em - static_cast<float>(ink_right) / em;
    result.glyph.texture_x = side;
    return true;
}

bool DynamicFontAtlas::State::raster_freetype(Tile& result, const Face& face, float em, float baseline,
                                             RasterSlot& slot) const {
    if (!face.fragment || !face.fragment->data) return false;
    const auto font = slot.get(result.face, *face.fragment);
    if (!font || FT_Set_Char_Size(font, 0, std::lround(em * 64.f), 72, 72)) return false;
    if (FT_Load_Glyph(font, result.index, FT_LOAD_NO_BITMAP | FT_LOAD_TARGET_LIGHT) ||
        font->glyph->format != FT_GLYPH_FORMAT_OUTLINE) return false;
    auto& outline = font->glyph->outline;
    if (!outline.n_points) return true;
    // Add at most 10/64 px in Y, centered on the hinted stroke. Taper from 16
    // to 40 ppem before rounding to FreeType units. Keep the original X coordinates.
    const float t = std::clamp((em - 16.f) / 24.f, 0.f, 1.f);
    const FT_Pos half_strength = std::lround(5.f * (1.f - t * t * (3.f - 2.f * t)));
    if (half_strength && !FT_Outline_EmboldenXY(&outline, 0, 2 * half_strength))
        FT_Outline_Translate(&outline, 0, -half_strength);
    if (face.faux_bold) embolden_outline(outline, em, face.bold_ratio, faux_bold_offset(face, em));
    if (face.faux_italic) {
        // FreeType uses an upward Y axis, the game uses a downward Y axis.
        const FT_Matrix shear{65536, 13107, 0, 65536};
        FT_Outline_Transform(&outline, &shear);
    }
    outline.flags &= ~FT_OUTLINE_EVEN_ODD_FILL;
    if (FT_Render_Glyph(font->glyph, FT_RENDER_MODE_LCD)) return false;
    const auto& bitmap = font->glyph->bitmap;
    if (!bitmap.width || !bitmap.rows) return true;
    if (bitmap.pixel_mode != FT_PIXEL_MODE_LCD || bitmap.width % 3 || bitmap.width >= 3 * side ||
        bitmap.rows >= side || !bitmap.buffer) return false;
    const int width = static_cast<int>(bitmap.width / 3);
    const int height = static_cast<int>(bitmap.rows);
    const int left = font->glyph->bitmap_left;
    const float top = std::round(baseline) - font->glyph->bitmap_top;
    if (!set_glyph_bounds(result, left, top, width, height)) return false;
    const auto stride = channels();
    result.pixels.resize(size_t(result.rect.w) * result.rect.h * stride);
    int first = width, last = 0;
    for (int y = 0; y < height; ++y) {
        const auto* in = bitmap.buffer + y * bitmap.pitch;
        auto* out = result.pixels.data() + (size_t(y + border) * result.rect.w + border) * stride;
        for (int x = 0; x < width; ++x, in += 3, out += stride) {
            const auto grey = static_cast<uint8_t>((in[0] + in[1] + in[2] + 1) / 3);
            if (stride == 1) *out = grey;
            else {
                out[0] = in[subpixel == FontSubpixel::rgb ? 0 : 2];
                out[1] = in[1];
                out[2] = in[subpixel == FontSubpixel::rgb ? 2 : 0];
                out[3] = grey;
            }
            if (grey) {
                first = std::min(first, x);
                last = std::max(last, x + 1);
            }
        }
    }
    if (last > first) {
        result.metrics.lsb_em = (left + first) / em;
        result.metrics.rsb_em = result.metrics.advance_em - (left + last) / em;
    }
    result.glyph.texture_x = side;
    return true;
}

bool DynamicFontAtlas::State::raster_pixels(Tile& result, size_t slot) {
    if (result.glyph.texture_x == blank_texture_x) return true;
    const auto& face = faces[result.face];
    const float em = !pixel_coverage && result.face == 0 ? static_cast<float>(raster_em)
        : face.calibration.pixel_size * scale * atlas_scale;
    const float baseline = (face.calibration.baseline_shift_px + shift) * atlas_scale;
    result.glyph.texture_x = blank_texture_x;
    if (pixel_coverage) {
        if (raster_freetype(result, face, em, baseline, raster_slots[slot])) return true;
        if (!raster_coverage(result, face, em, baseline)) return false;
        if (channels() == 4) {
            const auto count = result.pixels.size();
            result.pixels.resize(count * 4);
            for (size_t i = count; i-- > 0;) {
                const auto grey = result.pixels[i];
                std::fill_n(result.pixels.data() + 4 * i, 4, grey);
            }
        }
        return true;
    }
    // Use the same scan conversion for initial uploads and later page reconstruction.
    auto image = generate_msdf(*face.font.Get(), result.index, em, face.faux_italic, border, distance_range,
                               false, face.bold_ratio, faux_bold_offset(face, em));
    if (!image) return false;
    if (!image->width || !image->height) return true;
    if (face.faux_italic || face.faux_bold) {
        // The bitmap bounds already include the same shear used to draw the ink.
        result.metrics.lsb_em = image->left / em;
        result.metrics.rsb_em = result.metrics.advance_em - (image->left + image->width) / em;
    }
    if (!set_glyph_bounds(result, image->left, static_cast<float>(image->top) + baseline,
        image->width, image->height)) return false;
    result.pixels = std::move(image->rgba);
    result.glyph.texture_x = 4 * side;
    result.glyph.texture_y = 0;
    return true;
}

void CALLBACK DynamicFontAtlas::State::raster_worker(PTP_CALLBACK_INSTANCE, void* context, PTP_WORK) noexcept {
    auto& atlas = *static_cast<State*>(context);
    auto& job = *atlas.raster_job;
    const auto slot = job.slot.fetch_add(1, std::memory_order_relaxed);
    try {
        while (!job.failed.load(std::memory_order_relaxed)) {
            const auto i = job.next.fetch_add(1, std::memory_order_relaxed);
            if (i >= job.tiles.size()) return;
            if (!atlas.raster_pixels(*job.tiles[i], slot)) job.failed = true;
        }
    } catch (...) {
        job.failed = true;
    }
}

bool DynamicFontAtlas::State::raster_batch(std::span<Tile*> tiles) {
    // Face discovery has finished under the atlas lock. Workers write disjoint tiles.
    if (tiles.size() < 8) {
        return std::all_of(tiles.begin(), tiles.end(), [this](Tile* tile) { return raster_pixels(*tile); });
    }
    static const auto processors = (std::max)(1ul, GetActiveProcessorCount(ALL_PROCESSOR_GROUPS));
    const auto workers = std::min<size_t>({pixel_coverage ? 7u : 15u, tiles.size() / 4, processors - 1});
    RasterBatch job{tiles};
    raster_job = &job;
    if (workers && !raster_work) raster_work = CreateThreadpoolWork(raster_worker, this, nullptr);
    if (raster_work) {
        for (size_t i = 0; i < workers; ++i) SubmitThreadpoolWork(raster_work);
    }
    raster_worker(nullptr, this, nullptr);
    if (raster_work) WaitForThreadpoolWorkCallbacks(raster_work, TRUE);
    raster_job = nullptr;
    return !job.failed;
}

const uint8_t* DynamicFontAtlas::State::tile_pixels(const Tile& tile, Tile& rebuilt) {
    if (!tile.pixels.empty()) return tile.pixels.data();
    rebuilt.face = tile.face;
    rebuilt.index = tile.index;
    rebuilt.metrics = tile.metrics;
    if (!raster_pixels(rebuilt) || rebuilt.rect.w != tile.rect.w || rebuilt.rect.h != tile.rect.h)
        return nullptr;
    return rebuilt.pixels.data();
}

DynamicFontAtlas::DynamicFontAtlas(std::unique_ptr<State> state) noexcept : state_(std::move(state)) {}
DynamicFontAtlas::~DynamicFontAtlas() { release_textures(); }

std::unique_ptr<DynamicFontAtlas> DynamicFontAtlas::create(const DynamicFontAtlasOptions& options,
        DynamicWesternFont source, std::optional<float> pixel_uv, Logger* logger) noexcept {
    auto atlas = create_atlas(options, source, pixel_uv, logger);
    if (!atlas) return {};
    try {
        atlas->state_->original = std::make_shared<AtlasSource>(AtlasSource{
            options, {source.coverage.begin(), source.coverage.end()},
        });
    } catch (...) {
        return {};
    }
    return atlas;
}

std::unique_ptr<DynamicFontAtlas> DynamicFontAtlas::create_pixel_atlas(const MasterFont& western,
                                                                     float physical_uv_scale) const noexcept {
    return create_variant_atlas(western, physical_uv_scale);
}

std::unique_ptr<DynamicFontAtlas> DynamicFontAtlas::create_variant_atlas(const MasterFont& western,
        std::optional<float> pixel_uv, Logger* logger) const noexcept {
    const auto& source = state_->original;
    auto atlas = create_atlas(source->options, {western, source->western}, pixel_uv, logger);
    if (atlas) atlas->state_->original = source;
    return atlas;
}

std::unique_ptr<DynamicFontAtlas> DynamicFontAtlas::create_atlas(const DynamicFontAtlasOptions& options,
         DynamicWesternFont source, std::optional<float> pixel_uv, Logger* logger) noexcept {
    try {
        if (!options.max_pages || !std::isfinite(options.scale) || options.scale <= 0.0f ||
            options.scale > 8.0f || !std::isfinite(options.baseline_shift_px)) return {};
        if (options.calibration && (!std::isfinite(options.calibration->pixel_size) ||
            options.calibration->pixel_size <= 0.0f || options.calibration->pixel_size > max_pixel_em ||
            !std::isfinite(options.calibration->baseline_shift_px))) return {};
        auto state = std::make_unique<State>();
        if (pixel_uv) {
            const float em = *pixel_uv * source.font.header().units_per_em;
            if (!(em >= .5f && em <= max_pixel_em)) return {};
        }
        state->pixel_coverage = pixel_uv.has_value();
        if (state->pixel_coverage) state->subpixel = options.subpixel;
        state->factory = dwrite_factory(logger);
        if (!state->factory) return {};
        const auto modern = state->factory.As(&state->modern);
        if (state->pixel_coverage && !state->modern) {
            if (logger) logger->write(LogSeverity::debug,
                "font dwrite native coverage unavailable hresult=0x%08lx", modern);
            return {};
        }
        const auto collection = state->factory->GetSystemFontCollection(&state->system, FALSE);
        if (FAILED(collection) && logger)
            logger->write(LogSeverity::warning, "font dwrite system collection unavailable hresult=0x%08lx", collection);
        if (state->modern) {
            const auto fallback = state->modern->GetSystemFontFallback(&state->fallback);
            if (FAILED(fallback) && logger)
                logger->write(LogSeverity::debug, "font dwrite font fallback unavailable hresult=0x%08lx", fallback);
        }
        state->header = source.font.header();
        state->header.atlas_size = side;
        if (const auto* regular = source.font.glyph_for('A')) state->tail = regular->tail;
        state->pages.resize(options.max_pages);
        state->bold = options.bold;
        state->italic = options.italic;
        state->scale = options.scale;
        state->shift = options.baseline_shift_px;
        state->calibration = calibration_target(source.font);
        state->load_face(options.primary, options.calibration, logger);
        if (state->faces.empty() && logger && !options.primary.family.empty())
            logger->write(LogSeverity::warning, "font family %ls unavailable", options.primary.family.c_str());
        state->load_face(options.official_fallback, {}, logger);
        for (const auto& fallback : options.additional_fallbacks) state->load_face(fallback, {}, logger);
        state->official_face_count = state->faces.size();
        state->system_names = {L"Microsoft YaHei", L"SimSun", L"Microsoft JhengHei", L"Yu Gothic",
            L"Malgun Gothic", L"Noto Sans CJK SC", L"Noto Sans SC", L"Noto Sans CJK TC",
            L"Noto Sans CJK JP", L"Noto Sans CJK KR", L"WenQuanYi Zen Hei", L"Droid Sans Fallback",
            L"Segoe UI Symbol", L"Segoe UI", L"DejaVu Sans", L"Liberation Sans"};
        if (state->faces.empty() && !state->system) return {};
        if (state->faces.empty()) {
            for (const auto& family : state->system_names)
                if (state->add_system_face(family.c_str())) break;
            if (state->faces.empty()) {
                if (logger) logger->write(LogSeverity::warning, "font dwrite no usable configured or system face");
                return {};
            }
        }
        state->native_uv = state->header.uv_scale;
        if (!(state->native_uv > 0.0f && state->native_uv <= 1.0f)) return {};
        if (pixel_uv) {
            // Scale layout units and UV reciprocally so coarse fonts can express sub-0.05 px bounds.
            auto& header = state->header;
            header.uv_scale = *pixel_uv;
            while (header.uv_scale >= .05f && std::round(1.0 / header.uv_scale) * header.uv_scale != 1.0) {
                if (header.units_per_em > UINT16_MAX / 2 || header.padding > UINT16_MAX / 2 ||
                    header.line_height > INT16_MAX / 2 || header.line_height < INT16_MIN / 2 ||
                    header.baseline > INT16_MAX / 2 || header.baseline < INT16_MIN / 2) return {};
                header.uv_scale *= .5f;
                header.units_per_em *= 2;
                header.line_height *= 2;
                header.baseline *= 2;
                header.padding *= 2;
            }
            state->atlas_scale = *pixel_uv / state->native_uv;
        } else {
            state->atlas_scale = static_cast<float>(raster_em) /
                (state->faces.front().calibration.pixel_size * state->scale);
            state->header.uv_scale *= state->atlas_scale;
        }
        if (!state->copy_western(source)) return {};
        return std::unique_ptr<DynamicFontAtlas>(new DynamicFontAtlas(std::move(state)));
    } catch (...) {
        return {};
    }
}

const Header& DynamicFontAtlas::header() const noexcept { return state_->header; }
bool DynamicFontAtlas::uses_pixel_coverage() const noexcept { return state_->pixel_coverage; }
FontSubpixel DynamicFontAtlas::subpixel() const noexcept { return state_->subpixel; }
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
                const auto& cached = western != state.western.end() ? western->second :
                    static_cast<const CachedGlyph&>(page.tiles.at(codepoints[j]));
                glyphs[j] = {i, cached.glyph, cached.metrics};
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
        for (const auto cp : codepoints) {
            if (state.western.contains(cp) || !unique.try_emplace(cp, pending.size()).second) continue;
            const auto from = std::find_if(state.pages.begin(), state.pages.begin() + count,
                [cp](const auto& page) { return page->tiles.contains(cp); });
            if (from != state.pages.begin() + count) {
                const auto& tile = (*from)->tiles.at(cp);
                pending.push_back({{tile, tile.rect, tile.face, tile.index, {}}, &tile});
            } else {
                auto tile = state.prepare_glyph(cp);
                if (!tile) return std::nullopt;
                pending.push_back({std::move(*tile), nullptr});
            }
        }
        size_t total_area = state.western_shelf_area;
        std::array<Tile*, 128> cold;
        for (auto rest = std::span(pending); !rest.empty();) {
            const auto batch = rest.first(std::min(cold.size(), rest.size()));
            size_t n{};
            for (auto& item : batch)
                if (!item.source) cold[n++] = &item.tile;
            if (!state.raster_batch(std::span(cold).first(n))) return std::nullopt;
            for (const auto& item : batch) {
                total_area += size_t(item.tile.rect.w) * item.tile.rect.h;
                if (total_area > page_area) return std::nullopt;
            }
            rest = rest.subspan(batch.size());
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
                        tile.pixels.assign(pixels, pixels + size_t(to.w) * to.h * state.channels());
                    }
                    tile.glyph.texture_x = static_cast<uint16_t>(tile.glyph.texture_x / side * side + to.x + border);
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
    return state_->western_shelf_area * state_->channels();
}

std::optional<std::vector<uint8_t>> DynamicFontAtlas::copy_page_coverage(uint16_t index) const noexcept {
    try {
        const std::lock_guard guard(state_->lock);
        const auto page = state_->page_at(index);
        if (!page) return std::nullopt;
        const auto channels = state_->channels();
        std::vector<uint8_t> coverage(page_area * channels);
        for (const auto& strip : state_->western_strips)
            copy_block(coverage, strip.rect, strip.pixels.data(), channels);
        for (const auto* tile : page->upload_order) {
            Tile rebuilt;
            const auto* pixels = state_->tile_pixels(*tile, rebuilt);
            if (!pixels) return std::nullopt;
            copy_block(coverage, tile->rect, pixels, channels);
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

namespace {
struct SdlWindowApi {
    HMODULE module{};
    void* (*current_window)(){};
    void (*drawable_size)(void*, int*, int*){};
    void (*window_size)(void*, int*, int*){};
};

const SdlWindowApi& sdl_window_api() noexcept {
    thread_local SdlWindowApi api;
    const auto module = GetModuleHandleW(L"SDL2.dll");
    if (module != api.module) {
        api = {};
        api.module = module;
        if (module) {
            api.current_window = procedure<decltype(api.current_window)>(module, "SDL_GL_GetCurrentWindow");
            api.drawable_size = procedure<decltype(api.drawable_size)>(module, "SDL_GL_GetDrawableSize");
            api.window_size = procedure<decltype(api.window_size)>(module, "SDL_GetWindowSize");
        }
    }
    return api;
}
}

float DynamicFontAtlas::display_scale() noexcept {
    const auto& sdl = sdl_window_api();
    const auto window = sdl.current_window ? sdl.current_window() : nullptr;
    if (!window || !sdl.drawable_size || !sdl.window_size) return 0.f;
    int draw_width{}, draw_height{}, window_width{}, window_height{};
    sdl.drawable_size(window, &draw_width, &draw_height);
    sdl.window_size(window, &window_width, &window_height);
    return draw_height > 0 && window_height > 0 ? static_cast<float>(draw_height) / window_height : 0.f;
}

DynamicFontAtlas::ViewportInfo DynamicFontAtlas::viewport_info() noexcept {
    struct Cache {
        const GlApi* backend{};
        void* context{};
        void* window{};
        int width{}, height{};
        int framebuffer{};
        ViewportInfo info{};
        unsigned calls{};
    };
    thread_local Cache cached;
    const auto* gl = gl_api();
    if (!gl) {
        cached = {};
        return {};
    }
    const auto& sdl = sdl_window_api();
    const auto context = gl->context();
    auto window = sdl.current_window ? sdl.current_window() : nullptr;
    int width{}, height{};
    if (window && sdl.drawable_size) {
        sdl.drawable_size(window, &width, &height);
    } else if (gl->desktop) {
        static const auto current_dc = procedure<HDC (WINAPI*)()>(GetModuleHandleW(L"opengl32.dll"),
                                                                 "wglGetCurrentDC");
        const auto hwnd = current_dc ? WindowFromDC(current_dc()) : nullptr;
        RECT rect{};
        if (hwnd && GetClientRect(hwnd, &rect)) {
            window = hwnd;
            width = rect.right;
            height = rect.bottom;
        }
    }

    // Framebuffer binding is queried on every call, including when an offscreen pass uses the drawable size.
    int framebuffer = -1;
    gl->get_integer(0x8ca6, &framebuffer); // GL_FRAMEBUFFER_BINDING
    if (++cached.calls == 64 || !cached.info.main_framebuffer || width <= 0 || height <= 0 ||
        cached.backend != gl || cached.context != context || cached.window != window ||
        cached.width != width || cached.height != height || cached.framebuffer != framebuffer ||
        cached.info.width != width || cached.info.height != height) {
        int viewport[4]{};
        gl->get_integer(0x0ba2, viewport); // GL_VIEWPORT
        const bool main = framebuffer == 0 && viewport[2] > 0 && viewport[3] > 0 &&
            (!window || (viewport[2] == width && viewport[3] == height));
        cached = {gl, context, window, width, height, framebuffer, {viewport[2], viewport[3], main}};
    }
    return cached.info;
}

int DynamicFontAtlas::viewport_height() noexcept {
    return viewport_info().height;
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
            auto format = state.channels() == 1 ? (gl->desktop ? red : luminance) : rgba;
            {
                const GlBinding binding(*gl, texture, state.pixel_coverage ? 1 : 4);
                if (!gl->error()) {
                    gl->parameter(texture_2d, 0x2801, 0x2601); // GL_TEXTURE_MIN_FILTER, GL_LINEAR
                    gl->parameter(texture_2d, 0x2800, 0x2601); // GL_TEXTURE_MAG_FILTER, GL_LINEAR
                    gl->parameter(texture_2d, 0x2802, 0x812f); // GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE
                    gl->parameter(texture_2d, 0x2803, 0x812f); // GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE
                    const auto allocate = [&] {
                        const auto internal = format == red ? r8 : (format == rgba && gl->desktop ? rgba8 : format);
                        static constexpr std::array<uint8_t, size_t(side) * border * rgba_channels> clear{};
                        gl->image(texture_2d, 0, internal, side, side, 0, format, unsigned_byte, nullptr);
                        if (gl->error()) return false;
                        // The engine's 4-texel quad extrusion crosses from the
                        // empty plane back into the coverage plane at its left edge.
                        gl->sub_image(texture_2d, 0, side - border, 0, border, side,
                                      format, unsigned_byte, clear.data());
                        return !gl->error();
                    };
                    allocated = allocate();
                    if (!allocated && format != rgba) {
                        format = rgba;
                        allocated = allocate();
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
            page->texture_format = format;
            page->context = context;
            page->texture.store(texture, std::memory_order_relaxed);
        }

        if (page->dirty_count.load(std::memory_order_relaxed)) {
            const GlBinding binding(*gl, texture, state.pixel_coverage ? 1 : 4);
            if (gl->error()) return 0;
            std::vector<uint8_t> expanded;
            const auto upload = [&](const Rect& rect, const uint8_t* pixels) {
                if (state.channels() == 1 && page->texture_format == rgba) {
                    const auto count = size_t(rect.w) * rect.h;
                    expanded.assign(count * rgba_channels, 0);
                    for (size_t i = 0; i < count; ++i) expanded[i * rgba_channels] = pixels[i];
                    pixels = expanded.data();
                }
                gl->sub_image(texture_2d, 0, rect.x, rect.y, rect.w, rect.h, page->texture_format,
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

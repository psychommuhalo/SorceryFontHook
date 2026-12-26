#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include "manager_ui_layout.h"
#include "ui_layout_rects.h"
#include "sfh/utf8.h"

#include <shobjidl.h>
#include <wrl/implements.h>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cwchar>
#include <cwctype>
#include <fstream>
#include <ranges>
#include <utility>

namespace sfh::launcher {

namespace fs = std::filesystem;
using Microsoft::WRL::ComPtr;

void CustomFontViewState::FillPreset(int preset, const fs::path& file) {
    if (preset < 0 || preset > 3) return;
    const auto catalog = FontProfileCatalog();
    for (std::size_t i = 0; i < catalog.size(); ++i) {
        const bool match = preset == 3 ||
            (preset == 0 && catalog[i].in_body_preset) ||
            (preset == 1 && catalog[i].in_ui_preset) ||
            (preset == 2 && catalog[i].in_choice_preset);
        if (match) sources[i] = file;
    }
}

std::vector<FontProfileAssignment> CustomFontViewState::Assignments() const {
    std::vector<FontProfileAssignment> assignments;
    const auto catalog = FontProfileCatalog();
    for (std::size_t i = 0; i < catalog.size(); ++i) {
        if (!sources[i].empty()) assignments.push_back({catalog[i].profile_name, sources[i]});
    }
    return assignments;
}

bool PickCustomFontFile(HWND owner, fs::path& selected) {
    ComPtr<IFileOpenDialog> dialog;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog)))) {
        return false;
    }
    constexpr COMDLG_FILTERSPEC filter{L"字体文件 (*.ttf; *.otf; *.ttc; *.otc)", L"*.ttf;*.otf;*.ttc;*.otc"};
    dialog->SetFileTypes(1, &filter);
    dialog->SetTitle(L"选择源字体");
    DWORD options{};
    if (SUCCEEDED(dialog->GetOptions(&options))) {
        dialog->SetOptions(options | FOS_FORCEFILESYSTEM | FOS_FILEMUSTEXIST | FOS_PATHMUSTEXIST);
    }
    if (FAILED(dialog->Show(owner))) return false;
    ComPtr<IShellItem> item;
    PWSTR path{};
    if (FAILED(dialog->GetResult(&item)) || FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)) || !path) {
        return false;
    }
    const fs::path candidate(path);
    CoTaskMemFree(path);
    auto extension = candidate.extension().wstring();
    std::transform(extension.begin(), extension.end(), extension.begin(),
                   [](wchar_t ch) { return static_cast<wchar_t>(std::towlower(ch)); });
    if (extension != L".ttf" && extension != L".otf" && extension != L".ttc" && extension != L".otc") {
        return false;
    }
    selected = candidate;
    return true;
}

namespace {

std::wstring Lower(std::wstring text) {
    if (!text.empty()) CharLowerBuffW(text.data(), static_cast<DWORD>(text.size()));
    return text;
}

std::wstring NameAt(IDWriteLocalizedStrings* names, UINT32 index) {
    UINT32 length{};
    if (!names || FAILED(names->GetStringLength(index, &length))) return {};
    std::wstring name(length + 1, L'\0');
    if (FAILED(names->GetString(index, name.data(), length + 1))) return {};
    name.resize(length);
    return name;
}

std::wstring LocalizedName(IDWriteLocalizedStrings* names, const wchar_t* locale) {
    UINT32 index{};
    BOOL exists{};
    if (names && SUCCEEDED(names->FindLocaleName(locale, &index, &exists)) && exists) {
        return NameAt(names, index);
    }
    return NameAt(names, 0);
}

// Windows ICU supplies Han-Latin transliteration, including tone removal for typed searches.
struct Pinyin {
    using Open = void* (__cdecl*)(const wchar_t*, int, int, const wchar_t*, int, void*, int*);
    using Convert = void (__cdecl*)(const void*, wchar_t*, int*, int, int, int*, int*);
    using Close = void (__cdecl*)(void*);
    HMODULE module = LoadLibraryExW(L"icu.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    void* transliterator{};
    Convert convert{};
    Close close{};

    Pinyin() {
        if (!module) return;
        const auto open = reinterpret_cast<Open>(GetProcAddress(module, "utrans_openU"));
        convert = reinterpret_cast<Convert>(GetProcAddress(module, "utrans_transUChars"));
        close = reinterpret_cast<Close>(GetProcAddress(module, "utrans_close"));
        int status{};
        if (open && convert && close) {
            transliterator = open(L"Han-Latin; NFD; [:Nonspacing Mark:] Remove; NFC; Lower",
                                  -1, 0, nullptr, 0, nullptr, &status);
        }
    }

    ~Pinyin() {
        if (transliterator) close(transliterator);
        if (module) FreeLibrary(module);
    }

    void AddSearchTerms(const std::wstring& name, std::wstring& search) const {
        if (!transliterator || !std::ranges::any_of(name, [](wchar_t ch) {
                return ch >= L'\u3400' && ch <= L'\u9FFF';
            })) return;
        std::wstring text = name;
        text.resize(name.size() * 12 + 1);
        int length = static_cast<int>(name.size()), limit = length, status{};
        convert(transliterator, text.data(), &length, static_cast<int>(text.size()), 0, &limit, &status);
        if (status > 0) return;
        text.resize(length);
        search += L'\n' + text + L'\n';
        std::wstring initials;
        bool start = true;
        for (const wchar_t ch : text) {
            if (iswspace(ch) || iswpunct(ch)) {
                start = true;
            } else {
                if (start) initials += ch;
                search += ch;
                start = false;
            }
        }
        search += L'\n' + initials;
    }
};

std::vector<VectorFontCollectionFace> InspectFaces(IDWriteFactory5* factory, const fs::path& path,
                                                 IDWriteFontFile* file) {
    BOOL supported{};
    DWRITE_FONT_FILE_TYPE type{};
    UINT32 count{};
    if (FAILED(file->Analyze(&supported, &type, nullptr, &count)) || !supported) return {};
    std::vector<VectorFontCollectionFace> faces;
    faces.reserve(count);
    for (UINT32 i = 0; i < count; ++i) {
        ComPtr<IDWriteFontFaceReference> ref;
        ComPtr<IDWriteFontFace3> face;
        ComPtr<IDWriteLocalizedStrings> family, style;
        if (FAILED(factory->CreateFontFaceReference(file, i, DWRITE_FONT_SIMULATIONS_NONE, &ref)) ||
            FAILED(ref->CreateFontFace(&face))) continue;
        face->GetFamilyNames(&family);
        face->GetFaceNames(&style);
        auto label = L"#" + std::to_wstring(i);
        for (auto* names : {family.Get(), style.Get()}) {
            const auto name = LocalizedName(names, L"zh-CN");
            if (!name.empty()) label += L"  " + name;
        }
        faces.push_back({std::move(label), path, i});
    }
    return faces;
}

ComPtr<IDWriteFont> RegularFont(IDWriteFontFamily* family) {
    ComPtr<IDWriteFont> font;
    family->GetFirstMatchingFont(DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                 DWRITE_FONT_STYLE_NORMAL, &font);
    return font;
}

}  // namespace

std::vector<SystemVectorFont> EnumerateSystemVectorFonts(IDWriteFactory5* factory) {
    ComPtr<IDWriteFontCollection1> system;
    if (!factory || FAILED(factory->GetSystemFontCollection(FALSE, &system))) return {};

    std::vector<SystemVectorFont> fonts;
    const auto count = system->GetFontFamilyCount();
    fonts.reserve(count);
    const Pinyin pinyin;
    for (UINT32 i = 0; i < count; ++i) {
        ComPtr<IDWriteFontFamily1> family;
        ComPtr<IDWriteLocalizedStrings> names;
        if (FAILED(system->GetFontFamily(i, &family)) || FAILED(family->GetFamilyNames(&names))) continue;
        const auto english = LocalizedName(names.Get(), L"en-US");
        const auto localized = LocalizedName(names.Get(), L"zh-CN");
        if (english.empty()) continue;
        SystemVectorFont entry{localized == english ? english : localized + L"  ·  " + english, english};
        entry.search = Lower(entry.label);
        if (const auto font = RegularFont(family.Get())) {
            BOOL han{}, text{}, book{};
            font->HasCharacter(L'中', &han);
            font->HasCharacter(L'文', &text);
            font->HasCharacter(L'書', &book);
            entry.chinese = han && (text || book);
        }
        for (UINT32 j = 0; j < names->GetCount(); ++j) {
            const auto name = NameAt(names.Get(), j);
            entry.search += L'\n' + Lower(name);
            pinyin.AddSearchTerms(name, entry.search);
        }
        fonts.push_back(std::move(entry));
    }
    std::ranges::sort(fonts, [](const auto& lhs, const auto& rhs) {
        if (lhs.chinese != rhs.chinese) return lhs.chinese;
        return CompareStringEx(L"zh-CN", NORM_IGNORECASE, lhs.label.c_str(), -1,
                               rhs.label.c_str(), -1, nullptr, nullptr, 0) == CSTR_LESS_THAN;
    });
    return fonts;
}

std::vector<VectorFontCollectionFace> InspectFontCollectionFaces(IDWriteFactory5* factory, const fs::path& path) {
    ComPtr<IDWriteFontFile> file;
    if (!factory || path.empty() || FAILED(factory->CreateFontFileReference(path.c_str(), nullptr, &file))) return {};
    return InspectFaces(factory, path, file.Get());
}

std::vector<VectorFontCollectionFace> InspectFontCollectionFaces(IDWriteFactory5* factory, const SystemVectorFont& font) {
    ComPtr<IDWriteFontCollection1> system;
    ComPtr<IDWriteFontFamily1> family;
    UINT32 index{};
    BOOL found{};
    if (!factory || FAILED(factory->GetSystemFontCollection(FALSE, &system)) ||
        FAILED(system->FindFamilyName(font.family.c_str(), &index, &found)) || !found ||
        FAILED(system->GetFontFamily(index, &family))) return {};

    const auto regular = RegularFont(family.Get());
    ComPtr<IDWriteFontFace> face;
    ComPtr<IDWriteFontFile> file;
    ComPtr<IDWriteFontFileLoader> loader;
    ComPtr<IDWriteLocalFontFileLoader> local;
    UINT32 count{}, key_size{}, length{};
    const void* key{};
    if (!regular || FAILED(regular->CreateFontFace(&face)) || FAILED(face->GetFiles(&count, nullptr)) || count != 1 ||
        FAILED(face->GetFiles(&count, file.GetAddressOf())) || FAILED(file->GetReferenceKey(&key, &key_size)) ||
        FAILED(file->GetLoader(&loader)) || FAILED(loader.As(&local)) ||
        FAILED(local->GetFilePathLengthFromKey(key, key_size, &length))) return {};
    std::wstring path(length + 1, L'\0');
    if (FAILED(local->GetFilePathFromKey(key, key_size, path.data(), length + 1))) return {};
    path.resize(length);
    return InspectFaces(factory, path, file.Get());
}

namespace {

VectorFontPreviewSource PreviewSource(const VectorFontBinding& binding, const fs::path& relative_to) {
    if (!valid_utf8(binding.value)) return {};
    const fs::path path{std::u8string(binding.value.begin(), binding.value.end())};
    const auto extension = Lower(path.extension().wstring());
    const bool file = binding.source == VectorFontSource::file ||
        (binding.source == VectorFontSource::bare && (path.has_parent_path() || extension == L".ttf" ||
            extension == L".otf" || extension == L".ttc" || extension == L".otc"));
    VectorFontPreviewSource source;
    if (file) source.file = relative_to / path;
    else source.system_family = path.native();
    source.face_index = binding.face_index;
    return source;
}

class PreviewFileEnumerator final : public Microsoft::WRL::RuntimeClass<
        Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::ClassicCom>, IDWriteFontFileEnumerator> {
public:
    explicit PreviewFileEnumerator(IDWriteFontFile* file) : file_(file) {}

    HRESULT STDMETHODCALLTYPE MoveNext(BOOL* has_file) override {
        *has_file = !visited_;
        visited_ = true;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetCurrentFontFile(IDWriteFontFile** file) override { return file_.CopyTo(file); }

private:
    ComPtr<IDWriteFontFile> file_;
    bool visited_{};
};

class PreviewCollectionLoader final : public Microsoft::WRL::RuntimeClass<
        Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::ClassicCom>, IDWriteFontCollectionLoader> {
public:
    explicit PreviewCollectionLoader(IDWriteFontFile* file) : file_(file) {}

    HRESULT STDMETHODCALLTYPE CreateEnumeratorFromKey(IDWriteFactory*, const void*, UINT32,
                                                       IDWriteFontFileEnumerator** enumerator) override {
        *enumerator = nullptr;
        const auto files = Microsoft::WRL::Make<PreviewFileEnumerator>(file_.Get());
        return files ? files.CopyTo(enumerator) : E_OUTOFMEMORY;
    }

private:
    ComPtr<IDWriteFontFile> file_;
};

bool LoadSimulatedPreviewCollection(IDWriteFactory5* factory, IDWriteFontFile* file, UINT32 face_index,
                                    DWRITE_FONT_SIMULATIONS simulations, VectorFontPreview& preview) {
    // The font-set reference keeps the flags, but the font family it produces strips them.
    // A file-enumerated collection generates simulated styles during family matching.
    const auto loader = Microsoft::WRL::Make<PreviewCollectionLoader>(file);
    if (!loader || FAILED(factory->RegisterFontCollectionLoader(loader.Get()))) return false;
    constexpr BYTE key = 0;
    ComPtr<IDWriteFontCollection> collection;
    const auto created = factory->CreateCustomFontCollection(loader.Get(), &key, sizeof(key), &collection);
    factory->UnregisterFontCollectionLoader(loader.Get());
    if (FAILED(created)) return false;

    UINT32 index{};
    BOOL found{};
    ComPtr<IDWriteFontFamily> family;
    ComPtr<IDWriteFont> match;
    ComPtr<IDWriteFontFace> matched_face;
    return SUCCEEDED(collection->FindFamilyName(preview.family.c_str(), &index, &found)) && found &&
        SUCCEEDED(collection->GetFontFamily(index, &family)) &&
        SUCCEEDED(family->GetFirstMatchingFont(preview.weight, preview.stretch, preview.style, &match)) &&
        SUCCEEDED(match->CreateFontFace(&matched_face)) && matched_face->GetIndex() == face_index &&
        matched_face->GetSimulations() == simulations && SUCCEEDED(collection.As(&preview.collection));
}

class PreviewTextRenderer final : public Microsoft::WRL::RuntimeClass<
        Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::ClassicCom>,
        Microsoft::WRL::ChainInterfaces<IDWriteTextRenderer, IDWritePixelSnapping>> {
public:
    PreviewTextRenderer(ID2D1RenderTarget* target, ID2D1Brush* brush, std::span<const PreviewGlyphRunFace> faces)
        : target_(target), brush_(brush), faces_(faces) {}

    HRESULT STDMETHODCALLTYPE IsPixelSnappingDisabled(void*, BOOL* disabled) override {
        *disabled = FALSE;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetCurrentTransform(void*, DWRITE_MATRIX* transform) override {
        D2D1_MATRIX_3X2_F matrix{};
        target_->GetTransform(&matrix);
        *transform = {matrix._11, matrix._12, matrix._21, matrix._22, matrix._31, matrix._32};
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetPixelsPerDip(void*, FLOAT* pixels_per_dip) override {
        FLOAT dpi_x{}, dpi_y{};
        target_->GetDpi(&dpi_x, &dpi_y);
        *pixels_per_dip = dpi_x / 96.0f;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE DrawGlyphRun(void*, FLOAT x, FLOAT y, DWRITE_MEASURING_MODE mode,
                                          const DWRITE_GLYPH_RUN* run, const DWRITE_GLYPH_RUN_DESCRIPTION* description,
                                          IUnknown*) override {
        DWRITE_GLYPH_RUN glyphs = *run;
        ComPtr<IDWriteFontFace3> face;
        ComPtr<IDWriteFontFaceReference> reference;
        if (description && SUCCEEDED(run->fontFace->QueryInterface(IID_PPV_ARGS(&face))) &&
            SUCCEEDED(face->GetFontFaceReference(&reference))) {
            for (const auto& candidate : faces_) {
                const auto pos = description->textPosition;
                if (pos >= candidate.range.startPosition && pos - candidate.range.startPosition < candidate.range.length &&
                    candidate.faces.source && candidate.faces.simulated && candidate.faces.source->Equals(reference.Get())) {
                    glyphs.fontFace = candidate.faces.simulated.Get();
                    break;
                }
            }
        }
        target_->DrawGlyphRun({x, y}, &glyphs, brush_, mode);
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE DrawUnderline(void*, FLOAT, FLOAT, const DWRITE_UNDERLINE*, IUnknown*) override {
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE DrawStrikethrough(void*, FLOAT, FLOAT, const DWRITE_STRIKETHROUGH*, IUnknown*) override {
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE DrawInlineObject(void*, FLOAT, FLOAT, IDWriteInlineObject*, BOOL, BOOL, IUnknown*) override {
        return S_OK;
    }

private:
    ID2D1RenderTarget* target_;
    ID2D1Brush* brush_;
    std::span<const PreviewGlyphRunFace> faces_;
};

}  // namespace

bool ReadVectorFontProfiles(const fs::path& vector_root, VectorFontPreviewDefaults& defaults,
                            std::vector<VectorFontPreviewSource>* fallbacks) {
    std::ifstream input(vector_root / L"font-profiles.tsv", std::ios::binary | std::ios::ate);
    const auto size = input.tellg();
    if (size <= 0 || size > 1024 * 1024 || !input.seekg(0)) return false;
    const auto valid_decimal = [](std::string_view text, bool positive) {
        float value{};
        const auto end = text.data() + text.size();
        const auto parsed = std::from_chars(text.data(), end, value);
        return parsed.ec == std::errc{} && parsed.ptr == end && std::isfinite(value) && (!positive || value > 0);
    };
    for (std::string row; std::getline(input, row);) {
        if (row.ends_with('\r')) row.pop_back();
        if (row.empty()) continue;
        if (!valid_utf8(row)) return false;
        std::array<std::string_view, 6> fields{};
        std::size_t count = 0;
        for (const auto field : std::string_view(row) | std::views::split('\t')) {
            if (count == fields.size()) return false;
            fields[count++] = std::string_view(field.begin(), field.end());
        }
        const auto binding = parse_vector_font_binding(fields[1]);
        if (!binding || binding->source != VectorFontSource::file) return false;
        if (count == 2 && fields[0] == "fallback") {
            if (fallbacks) fallbacks->push_back(PreviewSource(*binding, vector_root));
            continue;
        }
        const auto slot = vector_font_profile_index(fields[0]);
        if (count != fields.size() || slot == defaults.size() || !defaults[slot].file.empty() ||
            (fields[2] != "0" && fields[2] != "1") || (fields[3] != "0" && fields[3] != "1") ||
            !valid_decimal(fields[4], true) || !valid_decimal(fields[5], false)) return false;
        defaults[slot] = PreviewSource(*binding, vector_root);
        defaults[slot].bold = fields[2] == "1";
        defaults[slot].italic = fields[3] == "1";
    }
    return input.eof() && !input.bad();
}

VectorFontPreviewDefaults LoadVectorFontPreviewDefaults(const fs::path& game_root) {
    VectorFontPreviewDefaults defaults{};
    const auto vector_root = game_root / L"SorceryFontHook/mods/fonts/vector";
    if (!ReadVectorFontProfiles(vector_root, defaults, nullptr)) return {};
    return defaults;
}

VectorFontPreviewSource ResolveVectorFontPreviewSource(const VectorFontPreviewDefaults& defaults,
                                                     std::size_t slot, const fs::path& game_root,
                                                     const VectorFontBinding* binding) {
    if (slot >= defaults.size()) return {};
    if (!binding) return defaults[slot];
    const auto profile = vector_font_profiles[slot];
    auto source = PreviewSource(*binding, game_root);
    source.bold = defaults[slot].bold || profile.find("-Bold") != profile.npos;
    source.italic = defaults[slot].italic || profile.ends_with("Italic") || profile.ends_with("Oblique");
    return source;
}

bool LoadVectorFontPreview(IDWriteFactory5* factory, const VectorFontPreviewSource& source,
                           VectorFontPreview& preview) {
    preview = {};
    if (!factory) return false;
    if (source.file.empty()) {
        if (source.system_family.empty()) return false;
        ComPtr<IDWriteFontCollection1> system;
        ComPtr<IDWriteFontFamily1> family;
        UINT32 index{};
        BOOL found{};
        if (FAILED(factory->GetSystemFontCollection(FALSE, &system)) ||
            FAILED(system->FindFamilyName(source.system_family.c_str(), &index, &found)) || !found ||
            FAILED(system->GetFontFamily(index, &family))) return false;
        const auto weight = source.bold ? DWRITE_FONT_WEIGHT_BOLD : DWRITE_FONT_WEIGHT_NORMAL;
        auto style = DWRITE_FONT_STYLE_NORMAL;
        if (source.italic) {
            ComPtr<IDWriteFont> match;
            if (FAILED(family->GetFirstMatchingFont(weight, DWRITE_FONT_STRETCH_NORMAL,
                                                    DWRITE_FONT_STYLE_ITALIC, &match))) return false;
            style = match->GetStyle() == DWRITE_FONT_STYLE_ITALIC &&
                !(match->GetSimulations() & DWRITE_FONT_SIMULATIONS_OBLIQUE)
                ? DWRITE_FONT_STYLE_ITALIC : DWRITE_FONT_STYLE_OBLIQUE;
        }
        preview.collection = std::move(system);
        preview.family = source.system_family;
        preview.weight = weight;
        preview.style = style;
        return true;
    }

    ComPtr<IDWriteFontFile> file;
    ComPtr<IDWriteFontFaceReference> ref;
    ComPtr<IDWriteFontFace3> face;
    if (FAILED(factory->CreateFontFileReference(source.file.c_str(), nullptr, &file)) ||
        FAILED(factory->CreateFontFaceReference(file.Get(), source.face_index, DWRITE_FONT_SIMULATIONS_NONE, &ref)) ||
        FAILED(ref->CreateFontFace(&face))) return false;
    auto simulations = DWRITE_FONT_SIMULATIONS_NONE;
    if (source.bold && face->GetWeight() < DWRITE_FONT_WEIGHT_DEMI_BOLD) simulations |= DWRITE_FONT_SIMULATIONS_BOLD;
    if (source.italic && face->GetStyle() == DWRITE_FONT_STYLE_NORMAL) simulations |= DWRITE_FONT_SIMULATIONS_OBLIQUE;
    VectorFontPreview result;
    result.weight = (simulations & DWRITE_FONT_SIMULATIONS_BOLD) ? DWRITE_FONT_WEIGHT_BOLD : face->GetWeight();
    result.style = (simulations & DWRITE_FONT_SIMULATIONS_OBLIQUE) ? DWRITE_FONT_STYLE_OBLIQUE : face->GetStyle();
    result.stretch = face->GetStretch();
    ComPtr<IDWriteLocalizedStrings> names;
    if (simulations != DWRITE_FONT_SIMULATIONS_NONE) {
        if (SUCCEEDED(face->GetFamilyNames(&names))) result.family = LocalizedName(names.Get(), L"zh-CN");
        if (result.family.empty() ||
            !LoadSimulatedPreviewCollection(factory, file.Get(), source.face_index, simulations, result)) {
            // Keep the layout pinned to this face and substitute its simulated version at draw time.
            ComPtr<IDWriteFontFaceReference> simulated;
            ComPtr<IDWriteFontFace3> simulated_face;
            if (FAILED(factory->CreateFontFaceReference(file.Get(), source.face_index, simulations, &simulated)) ||
                FAILED(simulated->CreateFontFace(&simulated_face))) return false;
            result.draw_faces = {ref, std::move(simulated_face)};
        }
    }
    if (!result.collection) {
        ComPtr<IDWriteFontSetBuilder> builder;
        ComPtr<IDWriteFontSet> set;
        ComPtr<IDWriteFontFamily1> family;
        if (FAILED(factory->CreateFontSetBuilder(&builder)) || FAILED(builder->AddFontFaceReference(ref.Get())) ||
            FAILED(builder->CreateFontSet(&set)) || FAILED(factory->CreateFontCollectionFromFontSet(set.Get(), &result.collection)) ||
            FAILED(result.collection->GetFontFamily(0, &family)) ||
            FAILED(family->GetFamilyNames(names.ReleaseAndGetAddressOf()))) return false;
        result.family = LocalizedName(names.Get(), L"zh-CN");
        if (result.family.empty()) return false;
    }
    preview = std::move(result);
    return true;
}

const VectorFontPreview& BookTextPreviewCache::Face(IDWriteFactory5* factory, const fs::path& game_root,
                                                   std::size_t slot, const std::wstring& binding) {
    auto& entry = faces[slot];
    if (factory && (!entry.resolved || entry.binding != binding)) {
        if (!defaults) defaults = LoadVectorFontPreviewDefaults(game_root);
        entry.binding = binding;
        entry.resolved = true;
        const auto parsed = parse_vector_font_binding(WideToUtf8(binding));
        const auto source = ResolveVectorFontPreviewSource(*defaults, slot, game_root, parsed ? &*parsed : nullptr);
        if (!LoadVectorFontPreview(factory, source, entry.face) && parsed) {
            LoadVectorFontPreview(factory, (*defaults)[slot], entry.face);
        }
    }
    return entry.face;
}

std::size_t BookPreviewEmphasisSlot(std::wstring_view style, bool chinese) noexcept {
    if (!chinese || style == L"italic") return vector_font_profile_index("Baskerville-Italic");
    if (style == L"bold_italic") return vector_font_profile_index("Baskerville-BoldItalic");
    return vector_font_profile_index("Baskerville-Bold");
}

HRESULT DrawVectorFontPreviewLayout(ID2D1RenderTarget* target, IDWriteTextLayout* layout,
                                   const D2D1_RECT_F& rect, ID2D1Brush* brush,
                                   std::span<const PreviewGlyphRunFace> faces) {
    if (std::ranges::none_of(faces, [](const auto& face) { return face.faces.simulated.Get() != nullptr; })) {
        target->DrawTextLayout({rect.left, rect.top}, layout, brush, D2D1_DRAW_TEXT_OPTIONS_CLIP);
        return S_OK;
    }
    const auto renderer = Microsoft::WRL::Make<PreviewTextRenderer>(target, brush, faces);
    if (!renderer) return E_OUTOFMEMORY;
    target->PushAxisAlignedClip(rect, D2D1_ANTIALIAS_MODE_ALIASED);
    const auto drawn = layout->Draw(nullptr, renderer.Get(), rect.left, rect.top);
    target->PopAxisAlignedClip();
    return drawn;
}

HRESULT DrawVectorFontPreviewSample(IDWriteFactory* factory, ID2D1RenderTarget* target,
                                   std::wstring_view text, IDWriteTextFormat* format,
                                   const D2D1_RECT_F& rect, ID2D1Brush* brush,
                                   const VectorFontPreviewDrawFaces& faces) {
    if (!factory || !target || !format || !brush || !faces.source || !faces.simulated) return E_INVALIDARG;
    ComPtr<IDWriteTextLayout> layout;
    const auto created = factory->CreateTextLayout(text.data(), static_cast<UINT32>(text.size()), format,
                                                  rect.right - rect.left, rect.bottom - rect.top, &layout);
    if (FAILED(created)) return created;
    const PreviewGlyphRunFace run{{0, static_cast<UINT32>(text.size())}, faces};
    return DrawVectorFontPreviewLayout(target, layout.Get(), rect, brush, {&run, 1});
}

bool LoadVectorFontPreview(IDWriteFactory5* factory, const std::wstring& system_family,
                           const fs::path& file, UINT32 face_index,
                           ComPtr<IDWriteFontCollection1>& collection, std::wstring& family) {
    VectorFontPreview preview;
    const bool loaded = LoadVectorFontPreview(factory, {file, system_family, face_index}, preview);
    collection = std::move(preview.collection);
    family = std::move(preview.family);
    return loaded;
}

bool LoadCustomFontPreview(IDWriteFactory5* factory, IDWriteInMemoryFontFileLoader*,
                           const fs::path& file, ComPtr<IDWriteFontCollection1>& collection, std::wstring& family) {
    return LoadVectorFontPreview(factory, {}, file, 0, collection, family);
}


bool SpellbookApp::FontPickerOpen() const noexcept { return font_picker_target != HitId::none; }

const wchar_t* SpellbookApp::FontPickerTargetLabel() const noexcept {
    switch (font_picker_target) {
    case HitId::font_preset_body: return L"正文预设";
    case HitId::font_preset_ui: return L"界面预设";
    case HitId::font_preset_choices: return L"选项预设";
    case HitId::font_preset_all: return L"全部字体";
    default: return FontProfileCatalog()[font_picker_slot].display_name;
    }
}

bool SpellbookApp::FontFaceActionAvailable() const noexcept {
    if (!font_faces.empty()) return true;
    if (font_selected < 0) return false;
    const auto& faces = system_font_faces[font_matches[font_selected]];
    return faces && faces->size() > 1;
}

int SpellbookApp::MaxFontScroll() const noexcept {
    return std::max(0, static_cast<int>(font_matches.size()) - kFontVisibleRows);
}

RectF SpellbookApp::FontScrollThumb() const noexcept {
    const float track = kFontScroll.b - kFontScroll.t;
    const auto rows = std::max(kFontVisibleRows, static_cast<int>(font_matches.size()));
    const float height = std::max(30.0f, track * kFontVisibleRows / rows);
    const float top = kFontScroll.t + (MaxFontScroll() ? (track - height) * font_scroll / MaxFontScroll() : 0.0f);
    return {kFontScroll.l, top, kFontScroll.r, top + height};
}

std::wstring SpellbookApp::FontPickerBinding() const {
    if (font_selected < 0) return {};
    const auto index = font_matches[font_selected];
    if (font_faces.empty()) return L"system:" + (*system_fonts)[index].family;
    const auto& face = font_faces[index];
    return L"file:" + face.file.wstring() + L"#" + std::to_wstring(face.face_index);
}

void SpellbookApp::RepaintFontPicker() {
    dirty_p3_right = true;
    RequestRepaint();
}

void SpellbookApp::StartFontPickerTransition() {
    font_picker_transition_until_ms = reduced_motion ? 0 : GetTickCount64() + kFontPickerTransitionMs;
    RepaintFontPicker();
}

void SpellbookApp::SelectFontCandidate(int row) {
    font_selected = font_matches.empty() ? -1 : std::clamp(row, 0, static_cast<int>(font_matches.size()) - 1);
    if (font_selected >= 0) {
        font_scroll = std::clamp(font_scroll, std::max(0, font_selected - kFontVisibleRows + 1),
                                std::min(font_selected, MaxFontScroll()));
        if (font_faces.empty()) {
            const auto index = font_matches[font_selected];
            auto& faces = system_font_faces[index];
            if (!faces) faces = InspectFontCollectionFaces(dw_factory5.Get(), (*system_fonts)[index]);
        }
    }
    const auto value = FontPickerBinding();
    SetFontPreview(font_picker_slot, value.empty() ? font_bindings[font_picker_slot] : value);
    RepaintFontPicker();
}

void SpellbookApp::FilterFontPicker(std::wstring preferred) {
    if (preferred.empty()) preferred = FontPickerBinding();
    wchar_t text[256]{};
    if (edit_font_search && font_faces.empty()) GetWindowTextW(edit_font_search, text, static_cast<int>(std::size(text)));
    CharLowerBuffW(text, static_cast<DWORD>(std::wcslen(text)));
    std::wstring_view query(text);
    while (!query.empty() && std::iswspace(query.front())) query.remove_prefix(1);
    while (!query.empty() && std::iswspace(query.back())) query.remove_suffix(1);

    font_matches.clear();
    font_picker_error.clear();
    font_hover_row = -1;
    int row = 0;
    if (font_faces.empty()) {
        for (size_t i = 0; i < system_fonts->size(); ++i) {
            const auto& font = (*system_fonts)[i];
            if ((font_chinese_only && !font.chinese) || font.search.find(query) == std::wstring::npos) continue;
            if (preferred.starts_with(L"system:") && std::wstring_view(preferred).substr(7) == font.family) {
                row = static_cast<int>(font_matches.size());
            }
            font_matches.push_back(i);
        }
    } else {
        for (size_t i = 0; i < font_faces.size(); ++i) font_matches.push_back(i);
    }
    font_scroll = std::min(font_scroll, MaxFontScroll());
    SelectFontCandidate(row);
}

void SpellbookApp::OpenFontPicker(HitId target, size_t slot) {
    if (!system_fonts) {
        system_fonts = EnumerateSystemVectorFonts(dw_factory5.Get());
        system_font_faces.resize(system_fonts->size());
    }
    EnsureFontSearchCreated();
    if (edit_font_search) SetWindowTextW(edit_font_search, L"");
    font_picker_target = target;
    font_picker_slot = slot;
    font_selected = -1;
    font_system_binding.clear();
    font_system_scroll = 0;
    font_hover_row = -1;
    font_key_focus = HitId::font_candidate;
    font_scroll = font_wheel_delta = 0;
    hover_hit = HitId::none;
    font_hover_slot = -1;
    dirty_p3_left = true;
    FilterFontPicker(font_bindings[slot]);
    StartFontPickerTransition();
    ShowFontSearch(true);
}

void SpellbookApp::CloseFontPicker() {
    font_picker_target = HitId::none;
    font_picker_transition_until_ms = 0;
    font_faces.clear();
    font_matches.clear();
    font_selected = -1;
    font_scroll_grab.reset();
    if (GetCapture() == hwnd) ReleaseCapture();
    if (edit_font_search) ShowWindow(edit_font_search, SW_HIDE);
    SetFocus(hwnd);
    hover_hit = HitId::none;
    font_hover_slot = -1;
    font_hover_row = -1;
    RefreshFontPreview();
}

void SpellbookApp::ConfirmFontPicker(std::wstring binding) {
    if (binding.empty()) return;
    if (font_picker_target == HitId::font_pick) {
        font_bindings[font_picker_slot] = std::move(binding);
    } else {
        const auto catalog = FontProfileCatalog();
        for (size_t i = 0; i < catalog.size(); ++i) {
            const auto& profile = catalog[i];
            if (font_picker_target == HitId::font_preset_all ||
                (font_picker_target == HitId::font_preset_body && profile.in_body_preset) ||
                (font_picker_target == HitId::font_preset_ui && profile.in_ui_preset) ||
                (font_picker_target == HitId::font_preset_choices && profile.in_choice_preset)) font_bindings[i] = binding;
        }
    }
    font_focus = font_picker_slot;
    font_status.clear();
    CloseFontPicker();
}

void SpellbookApp::ChangeFontPickerSource(bool browse) {
    if (!browse && !font_faces.empty()) {
        font_faces.clear();
        font_selected = -1;
        font_scroll = font_system_scroll;
        FilterFontPicker(font_system_binding);
        StartFontPickerTransition();
        ShowFontSearch(true);
        return;
    }
    std::vector<VectorFontCollectionFace> faces;
    if (browse) {
        fs::path file;
        if (!PickCustomFontFile(hwnd, file)) return;
        faces = InspectFontCollectionFaces(dw_factory5.Get(), file);
    } else if (FontFaceActionAvailable()) {
        faces = *system_font_faces[font_matches[font_selected]];
    } else {
        return;
    }
    if (faces.empty()) {
        font_picker_error = L"无法读取字体字面";
        RepaintFontPicker();
        return;
    }
    if (font_faces.empty()) {
        font_system_binding = FontPickerBinding();
        font_system_scroll = font_scroll;
    }
    font_faces = std::move(faces);
    font_selected = -1;
    font_scroll = 0;
    FilterFontPicker();
    if (browse && font_faces.size() == 1) {
        ConfirmFontPicker(FontPickerBinding());
    } else {
        StartFontPickerTransition();
        if (edit_font_search) ShowWindow(edit_font_search, SW_HIDE);
        font_key_focus = HitId::font_candidate;
        SetFocus(hwnd);
    }
}

int SpellbookApp::FontCandidateAt(float y) const noexcept {
    if (y < kFontList.t || y >= kFontList.b) return -1;
    const int row = font_scroll + static_cast<int>((y - kFontList.t) / kFontCandidateHeight);
    return row < static_cast<int>(font_matches.size()) ? row : -1;
}

void SpellbookApp::ScrollFontPicker(int row) {
    const int offset = std::clamp(row, 0, MaxFontScroll());
    if (offset == font_scroll) return;
    font_scroll = offset;
    font_hover_row = -1;
    RepaintFontPicker();
}

void SpellbookApp::HandleFontPickerWheel(short delta) {
    font_wheel_delta += delta;
    const int notches = font_wheel_delta / WHEEL_DELTA;
    font_wheel_delta %= WHEEL_DELTA;
    if (notches) ScrollFontPicker(font_scroll - 3 * notches);
}

void SpellbookApp::ActivateFontPickerControl(HitId hit) {
    switch (hit) {
    case HitId::font_search: ShowFontSearch(true); break;
    case HitId::font_filter:
        font_chinese_only = !font_chinese_only;
        FilterFontPicker();
        break;
    case HitId::font_faces: ChangeFontPickerSource(false); break;
    case HitId::font_browse: ChangeFontPickerSource(true); break;
    case HitId::font_cancel: CloseFontPicker(); break;
    case HitId::font_candidate:
    case HitId::font_confirm: ConfirmFontPicker(FontPickerBinding()); break;
    default: break;
    }
}

void SpellbookApp::FocusNextFontPickerControl(bool in_search) {
    const bool system = font_faces.empty();
    const HitId controls[]{HitId::font_search, HitId::font_filter, HitId::font_candidate,
        HitId::font_browse, HitId::font_faces, HitId::font_cancel, HitId::font_confirm};
    const auto current = in_search ? HitId::font_search : font_key_focus;
    int i = static_cast<int>(std::ranges::find(controls, current) - std::begin(controls));
    const int count = static_cast<int>(std::size(controls));
    const int direction = (GetKeyState(VK_SHIFT) & 0x8000) ? -1 : 1;
    do {
        i = (i + direction + count) % count;
        font_key_focus = controls[i];
    } while (((font_key_focus == HitId::font_search || font_key_focus == HitId::font_filter) && !system) ||
             (font_key_focus == HitId::font_search && !edit_font_search) ||
             (font_key_focus == HitId::font_faces && !FontFaceActionAvailable()) ||
             (font_key_focus == HitId::font_confirm && font_selected < 0));
    if (font_key_focus == HitId::font_search) ShowFontSearch(true);
    else SetFocus(hwnd);
    RepaintFontPicker();
}

bool SpellbookApp::HandleFontPickerKey(WPARAM key, bool in_search) {
    switch (key) {
    case VK_ESCAPE: CloseFontPicker(); return true;
    case VK_RETURN:
        ActivateFontPickerControl(in_search ? HitId::font_confirm : font_key_focus);
        return true;
    case VK_SPACE:
        if (in_search || font_key_focus == HitId::font_candidate) return false;
        ActivateFontPickerControl(font_key_focus);
        return true;
    case VK_UP:
    case VK_DOWN:
    case VK_PRIOR:
    case VK_NEXT: {
        font_key_focus = HitId::font_candidate;
        const int step = key == VK_PRIOR || key == VK_NEXT ? kFontVisibleRows : 1;
        SelectFontCandidate(font_selected + (key == VK_UP || key == VK_PRIOR ? -step : step));
        return true;
    }
    case VK_HOME:
    case VK_END:
        if (in_search) return false;
        font_key_focus = HitId::font_candidate;
        SelectFontCandidate(key == VK_HOME ? 0 : static_cast<int>(font_matches.size()) - 1);
        return true;
    case VK_TAB:
        FocusNextFontPickerControl(in_search);
        return true;
    case 'F':
        if ((GetKeyState(VK_CONTROL) & 0x8000) == 0) return false;
        ShowFontSearch(true);
        return true;
    default: return false;
    }
}

}  // namespace sfh::launcher

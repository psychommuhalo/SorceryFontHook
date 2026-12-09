#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include "manager_font_builder_ui.h"
#include "sfh/native_json.h"

#include <shobjidl.h>
#include <wrl/implements.h>

#include <algorithm>
#include <cwctype>
#include <fstream>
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
    if (!utf8::valid_utf8(binding.value)) return {};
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
    PreviewTextRenderer(ID2D1RenderTarget* target, ID2D1Brush* brush, const VectorFontPreviewDrawFaces& faces)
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
                                          const DWRITE_GLYPH_RUN* run, const DWRITE_GLYPH_RUN_DESCRIPTION*,
                                          IUnknown*) override {
        DWRITE_GLYPH_RUN glyphs = *run;
        ComPtr<IDWriteFontFace3> face;
        ComPtr<IDWriteFontFaceReference> reference;
        if (SUCCEEDED(run->fontFace->QueryInterface(IID_PPV_ARGS(&face))) &&
            SUCCEEDED(face->GetFontFaceReference(&reference)) && faces_.source->Equals(reference.Get())) {
            glyphs.fontFace = faces_.simulated.Get();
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
    const VectorFontPreviewDrawFaces& faces_;
};

}  // namespace

VectorFontPreviewDefaults LoadVectorFontPreviewDefaults(const fs::path& game_root) {
    VectorFontPreviewDefaults defaults{};
    const auto vector_root = game_root / L"SorceryFontHook/mods/fonts/vector";
    std::ifstream input(vector_root / L"font-profiles.json", std::ios::binary | std::ios::ate);
    if (!input) return defaults;
    const auto size = input.tellg();
    if (size <= 0 || size > 1024 * 1024) return defaults;
    std::string contents(static_cast<std::size_t>(size), '\0');
    input.seekg(0);
    if (!input.read(contents.data(), size)) return defaults;

    std::wstring error;
    const auto manifest = native_json::parse_json(contents, error);
    const auto* profiles = manifest ? manifest->member("profiles") : nullptr;
    if (!profiles) return defaults;
    for (std::size_t slot = 0; slot < defaults.size(); ++slot) {
        const auto* profile = profiles->member(vector_font_profiles[slot]);
        std::string value;
        bool bold{}, italic{};
        if (!profile || !native_json::string_member(*profile, "source", value, error) ||
            !native_json::bool_member(*profile, "bold", bold, error, false) ||
            !native_json::bool_member(*profile, "italic", italic, error, false)) continue;
        const auto binding = parse_vector_font_binding(value);
        if (!binding) continue;
        auto source = PreviewSource(*binding, vector_root);
        source.bold = bold;
        source.italic = italic;
        defaults[slot] = std::move(source);
    }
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

HRESULT DrawVectorFontPreviewSample(IDWriteFactory* factory, ID2D1RenderTarget* target,
                                   std::wstring_view text, IDWriteTextFormat* format,
                                   const D2D1_RECT_F& rect, ID2D1Brush* brush,
                                   const VectorFontPreviewDrawFaces& faces) {
    if (!factory || !target || !format || !brush || !faces.source || !faces.simulated) return E_INVALIDARG;
    ComPtr<IDWriteTextLayout> layout;
    const auto created = factory->CreateTextLayout(text.data(), static_cast<UINT32>(text.size()), format,
                                                  rect.right - rect.left, rect.bottom - rect.top, &layout);
    if (FAILED(created)) return created;
    const auto renderer = Microsoft::WRL::Make<PreviewTextRenderer>(target, brush, faces);
    if (!renderer) return E_OUTOFMEMORY;
    target->PushAxisAlignedClip(rect, D2D1_ANTIALIAS_MODE_ALIASED);
    const auto drawn = layout->Draw(nullptr, renderer.Get(), rect.left, rect.top);
    target->PopAxisAlignedClip();
    return drawn;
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

}  // namespace sfh::launcher

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include "manager_glyphs.h"
#include "manager_font_builder_ui.h"
#include "sfh/manager_settings.h"
#include "sfh/native_json.h"
#include "sfh/vector_font_binding.h"

#include <windows.h>
#include <algorithm>
#include <atomic>
#include <fstream>
#include <format>
#include <future>
#include <tuple>
#include <unordered_map>

namespace sfh::launcher {
namespace {
namespace fs = std::filesystem;
using Microsoft::WRL::ComPtr;
using native_json::JsonValue;

std::wstring Wide(std::string_view text) {
    if (text.empty()) return {};
    const int bytes = static_cast<int>(text.size());
    const int count = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), bytes, nullptr, 0);
    if (!count) throw std::wstring(L"文字编码无效，请检查 UTF-8 文件。");
    std::wstring result(count, L'\0');
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), bytes, result.data(), count);
    return result;
}

std::string Read(const fs::path& path, std::streamoff limit = 128 * 1024 * 1024) {
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    const auto size = input.tellg();
    if (size < 0 || size > limit) throw L"无法读取资源文件　" + path.wstring();
    std::string data(static_cast<size_t>(size), '\0');
    input.seekg(0);
    if (!input.read(data.data(), size)) throw L"资源文件读取不完整　" + path.wstring();
    return data;
}

ComPtr<IDWriteFontFace3> ReadFace(IDWriteFactory3& factory, const VectorFontPreviewSource& source) {
    ComPtr<IDWriteFontFace3> face;
    if (!source.file.empty()) {
        ComPtr<IDWriteFontFile> file;
        ComPtr<IDWriteFontFaceReference> reference;
        if (SUCCEEDED(factory.CreateFontFileReference(source.file.c_str(), nullptr, &file)) &&
            SUCCEEDED(factory.CreateFontFaceReference(file.Get(), source.face_index,
                                                      DWRITE_FONT_SIMULATIONS_NONE, &reference))) {
            (void)reference->CreateFontFace(&face);
        }
    } else if (!source.system_family.empty()) {
        ComPtr<IDWriteFontCollection> collection;
        ComPtr<IDWriteFontFamily> family;
        ComPtr<IDWriteFont> font;
        ComPtr<IDWriteFontFace> base;
        UINT32 index{};
        BOOL found{};
        if (SUCCEEDED(static_cast<IDWriteFactory&>(factory).GetSystemFontCollection(&collection, FALSE)) &&
            SUCCEEDED(collection->FindFamilyName(source.system_family.c_str(), &index, &found)) && found &&
            SUCCEEDED(collection->GetFontFamily(index, &family)) &&
            SUCCEEDED(family->GetFirstMatchingFont(
                source.bold ? DWRITE_FONT_WEIGHT_BOLD : DWRITE_FONT_WEIGHT_NORMAL,
                DWRITE_FONT_STRETCH_NORMAL, source.italic ? DWRITE_FONT_STYLE_ITALIC : DWRITE_FONT_STYLE_NORMAL,
                &font)) && SUCCEEDED(font->CreateFontFace(&base))) {
            (void)base.As(&face);
        }
    }
    return face;
}

struct Coverage {
    struct Profile {
        ComPtr<IDWriteFontFace3> face;
        bool custom;
    };
    std::vector<Profile> profiles;
    std::vector<ComPtr<IDWriteFontFace3>> bundled_fallbacks;
    std::wstring unavailable;
};

Coverage ReadFonts(const fs::path& game) {
    ManagerSettings settings;
    std::wstring error;
    if (!load_manager_settings(game.wstring(), settings, error)) throw error;

    ComPtr<IDWriteFactory3> factory;
    if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory3),
                                  reinterpret_cast<IUnknown**>(factory.GetAddressOf())))) {
        throw std::wstring(L"无法启动 DirectWrite 字体检查。");
    }

    const auto vector_root = game / L"SorceryFontHook/mods/fonts/vector";
    const auto manifest_path = vector_root / L"font-profiles.json";
    const auto manifest = native_json::parse_json(Read(manifest_path, 1024 * 1024), error);
    const auto* fallbacks = manifest ? manifest->member("fallbacks") : nullptr;
    if (!fallbacks || fallbacks->kind != JsonValue::Kind::array) {
        throw L"矢量字体清单格式无效　" + manifest_path.wstring();
    }

    Coverage coverage;
    const auto defaults = LoadVectorFontPreviewDefaults(game);
    for (size_t slot = 0; slot < vector_font_profiles.size(); ++slot) {
        const auto& configured = settings.vector_font_bindings[slot];
        const auto utf8 = fs::path(configured).u8string();
        const auto binding = parse_vector_font_binding({reinterpret_cast<const char*>(utf8.data()), utf8.size()});
        auto face = configured.empty() || binding
            ? ReadFace(*factory.Get(), ResolveVectorFontPreviewSource(defaults, slot, game, binding ? &*binding : nullptr))
            : nullptr;
        if (face) coverage.profiles.push_back({std::move(face), binding.has_value()});
        else {
            coverage.unavailable += L"\r\n无法读取字体　" + Wide(vector_font_profiles[slot]);
            if (!configured.empty()) coverage.unavailable += L"　" + configured;
        }
    }
    for (const auto& fallback : fallbacks->array_value) {
        const auto binding = parse_vector_font_binding(fallback.string_value);
        if (!binding) throw L"矢量字体清单格式无效　" + manifest_path.wstring();
        // Bundled fallbacks are published as file bindings, relative to the manifest.
        if (binding->source != VectorFontSource::file) throw L"矢量字体清单格式无效　" + manifest_path.wstring();
        const auto path = vector_root / Wide(binding->value);
        auto face = ReadFace(*factory.Get(), {path, {}, binding->face_index});
        if (face) coverage.bundled_fallbacks.push_back(std::move(face));
        else coverage.unavailable += L"\r\n无法读取随包备用字体　" + path.wstring();
    }
    return coverage;
}

using Identity = std::tuple<std::wstring, std::string, std::string>;
struct Row { std::string text; int64_t stage; };
struct IdentityHash {
    size_t operator()(const Identity& id) const noexcept {
        auto h = std::hash<std::wstring>{}(std::get<0>(id));
        for (const auto* part : {&std::get<1>(id), &std::get<2>(id)})
            h ^= std::hash<std::string>{}(*part) + 0x9e3779b9u + (h << 6) + (h >> 2);
        return h;
    }
};
using Rows = std::unordered_map<Identity, Row, IdentityHash>;

Rows ReadRows(const fs::path& root) {
    if (!fs::is_directory(root)) throw L"找不到译文目录　" + root.wstring();
    std::vector<fs::path> paths;
    for (const auto& entry : fs::recursive_directory_iterator(root)) {
        if (entry.is_regular_file() && entry.path().extension() == L".json") paths.push_back(entry.path());
    }
    std::sort(paths.begin(), paths.end());
    const auto parse_file = [&](const fs::path& path, Rows& rows) {
        auto route = path.lexically_relative(root).generic_wstring();
        const auto marker = route.rfind(L".__ptpart-");
        if (marker != std::wstring::npos) route.replace(marker, std::wstring::npos, L".json");
        std::wstring error;
        const auto data = Read(path);
        std::string_view json(data);
        if (json.starts_with("\xef\xbb\xbf")) json.remove_prefix(3);
        auto parsed = native_json::parse_json(json, error);
        if (!parsed || parsed->kind != JsonValue::Kind::array) throw L"译文文件格式无效　" + path.wstring();
        for (const auto& item : parsed->array_value) {
            std::string key, original, translation;
            int64_t stage{};
            if (!native_json::string_member(item, "key", key, error) ||
                !native_json::string_member(item, "original", original, error) ||
                !native_json::string_member(item, "translation", translation, error) ||
                !native_json::integer_member(item, "stage", stage, error)) throw L"译文行缺少有效字段　" + route;
            if (!rows.emplace(Identity{route, std::move(key), std::move(original)}, Row{std::move(translation), stage}).second)
                throw L"译文行身份重复，请检查分片　" + route;
        }
    };
    std::atomic<size_t> next{};
    std::vector<std::future<Rows>> workers;
    for (size_t i = 0; i < std::min<size_t>(4, paths.size()); ++i) {
        workers.push_back(std::async(std::launch::async, [&] {
            Rows part;
            for (auto index = next.fetch_add(1); index < paths.size(); index = next.fetch_add(1))
                parse_file(paths[index], part);
            return part;
        }));
    }
    Rows rows;
    for (auto& worker : workers) {
        auto part = worker.get();
        rows.merge(part);
        if (!part.empty()) throw L"译文行身份重复，请检查分片　" + std::get<0>(part.begin()->first);
    }
    return rows;
}

bool Usable(const Identity& id, const Row& row) {
    return row.stage > 0 || (row.stage == 0 && (row.text == " " || (!row.text.empty() && row.text != std::get<2>(id))));
}

struct Findings {
    const Coverage& fonts;
    size_t missing{}, partial{}, uncertain{}, scanned{}, shown{};
    std::wstring details;
    std::unordered_map<uint32_t, size_t> counts;

    size_t CoveredProfiles(uint32_t point) {
        const auto [it, inserted] = counts.try_emplace(point);
        if (inserted) {
            const bool bundled_fallback = std::any_of(fonts.bundled_fallbacks.begin(), fonts.bundled_fallbacks.end(),
                [point](const auto& face) { return face->HasCharacter(point) != FALSE; });
            it->second = static_cast<size_t>(std::count_if(fonts.profiles.begin(), fonts.profiles.end(),
                [&](const auto& profile) {
                    // Report gaps in a custom face even when the game can fall back to a bundled font.
                    return (!profile.custom && bundled_fallback) || profile.face->HasCharacter(point);
                }));
        }
        return it->second;
    }

    void Check(std::wstring_view text, const std::wstring& location, bool template_row) {
        size_t line = 1, column = 1;
        for (size_t offset = 0; offset < text.size(); ++column) {
            const auto begin = offset;
            uint32_t point = text[offset++];
            if (point == '\r' || point == '\n') {
                if (point == '\r' && offset < text.size() && text[offset] == L'\n') ++offset;
                ++line; column = 0; continue;
            }
            if (template_row && point == L'⟦') {
                const auto end = text.find(L'⟧', offset);
                const auto colon = text.find(L':', offset);
                if (end != text.npos && colon < end && end - colon == 3 &&
                    text[colon+1] >= L'0' && text[colon+1] <= L'9' && text[colon+2] >= L'0' && text[colon+2] <= L'9') {
                    column += end - begin; offset = end + 1; continue;
                }
            }
            if (point >= 0xd800 && point <= 0xdbff && offset < text.size() && text[offset] >= 0xdc00 && text[offset] <= 0xdfff)
                point = 0x10000 + ((point - 0xd800) << 10) + text[offset++] - 0xdc00;
            if (point >= 0xd800 && point <= 0xdfff) throw L"发现不完整的 Unicode 字符　" + location;
            if (point < 32 || point == 127) continue;
            ++scanned;
            const size_t count = CoveredProfiles(point);
            if (count == fonts.profiles.size()) continue;
            const bool unknown = count == 0 && !fonts.unavailable.empty();
            if (unknown) ++uncertain; else if (count) ++partial; else ++missing;
            if (shown < 500) {
                ++shown;
                details += std::format(L"{}  U+{:04X}　{}　{}第 {} 行，第 {} 列\r\n", text.substr(begin, offset-begin), point,
                    unknown ? L"待确认" : count ? L"部分字体缺字" : L"缺字", location, line, column);
            }
        }
    }
};
}

std::wstring DiagnoseGlyphs(const std::filesystem::path& game, const std::optional<std::wstring>& pasted) {
    try {
        const bool has_pasted = pasted && !pasted->empty();
        const auto localization = game / L"Localization";
        if (!has_pasted && !fs::exists(localization)) {
            return L"当前精简包不含明文 JSON，请直接在上方粘贴文本排查缺字";
        }
        const auto fonts = ReadFonts(game);
        if (fonts.profiles.empty()) return L"字体覆盖未知，请检查以下资源。" + fonts.unavailable;
        Findings findings{fonts};
        size_t rows = 0;
        if (has_pasted) findings.Check(*pasted, L"", false);
        else {
            const auto templates = localization / L"模版句";
            const auto current = ReadRows(fs::is_directory(templates) ? templates : localization);
            if (current.empty()) return L"没有找到可供检查的译文行。\r\n" + localization.wstring();
            std::vector<const Rows::value_type*> ordered;
            ordered.reserve(current.size());
            for (const auto& item : current)
                if (Usable(item.first, item.second) && !item.second.text.empty()) ordered.push_back(&item);
            std::sort(ordered.begin(), ordered.end(), [](const auto* a, const auto* b) { return a->first < b->first; });
            for (const auto* item : ordered) {
                const auto& [id, row] = *item;
                ++rows;
                const auto& [path, key, original] = id;
                findings.Check(Wide(row.text), path + L"　" + Wide(key) + L"　", key.ends_with("template__"));
            }
        }
        std::wstring summary = std::format(L"已读取 {} 款字体，检查 {} 个字符。", fonts.profiles.size(), findings.scanned);
        if (!has_pasted) summary += std::format(L"共 {} 条有效译文。", rows);
        summary += std::format(L"\r\n缺字 {} 处，部分字体缺字 {} 处，待确认 {} 处。\r\n", findings.missing, findings.partial, findings.uncertain);
        if (findings.missing+findings.partial+findings.uncertain > findings.shown) summary += L"显示前 500 处。\r\n";
        if (!fonts.unavailable.empty()) summary += L"部分字体资源缺失，覆盖结果仅含已读取的字体。" + fonts.unavailable + L"\r\n";
        if (!has_pasted && !rows) summary += L"当前译文中没有可供检查的非空译文。\r\n";
        return summary + findings.details;
    } catch (const std::wstring& message) {
        return L"检查未完成。\r\n" + message;
    } catch (const fs::filesystem_error& error) {
        return L"检查未完成。请确认资源可读取。\r\n" + error.path1().wstring();
    } catch (const std::exception&) {
        return L"检查未完成。请确认资源可读取，或缩小检查范围。";
    }
}
}

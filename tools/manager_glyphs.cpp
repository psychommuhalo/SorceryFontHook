#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include "manager_glyphs.h"
#include "sfh/atlas_image.h"
#include "sfh/config.h"
#include "sfh/native_json.h"

#include <windows.h>
#include <algorithm>
#include <fstream>
#include <format>
#include <map>
#include <set>
#include <tuple>

namespace sfh::launcher {
namespace {
namespace fs = std::filesystem;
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

std::string Read(const fs::path& path) {
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    const auto size = input.tellg();
    if (size < 0 || size > 128 * 1024 * 1024) throw L"无法读取资源文件　" + path.wstring();
    std::string data(static_cast<size_t>(size), '\0');
    input.seekg(0);
    if (!input.read(data.data(), size)) throw L"资源文件读取不完整　" + path.wstring();
    return data;
}

struct Coverage {
    std::vector<std::wstring> names;
    std::map<uint32_t, size_t> counts;
    std::wstring unavailable;
};

Coverage ReadFonts(const fs::path& game) {
    const auto pack = game / L"SorceryFontHook";
    const auto config = load_config(pack);
    if (!config.config || config.config->mappings().empty())
        throw L"无法读取字体映射，请检查配置目录　" + pack.wstring();
    Coverage coverage;
    for (const auto& mapping : config.config->mappings()) {
        try {
            const auto font = Read(mapping.font_path);
            const auto atlas = Read(mapping.atlas_path);
            auto parsed = parse_font_with_atlas(std::as_bytes(std::span(font)), std::as_bytes(std::span(atlas)));
            if (!parsed.ok()) throw L"字体与图集无法配对　" + mapping.font_path.wstring();
            coverage.names.push_back(Wide(mapping.original_name));
            for (const auto& glyph : parsed.font->glyphs()) ++coverage.counts[glyph.codepoint];
        } catch (const std::wstring& reason) {
            coverage.unavailable += L"\r\n" + reason;
        }
    }
    return coverage;
}

using Identity = std::tuple<std::wstring, std::string, std::string>;
struct Row { std::string text; int64_t stage; };
using Rows = std::map<Identity, Row>;

Rows ReadRows(const fs::path& root) {
    if (!fs::is_directory(root)) throw L"找不到译文目录　" + root.wstring();
    Rows rows;
    for (const auto& entry : fs::recursive_directory_iterator(root)) {
        if (!entry.is_regular_file() || entry.path().extension() != L".json") continue;
        auto route = entry.path().lexically_relative(root).generic_wstring();
        const auto marker = route.rfind(L".__ptpart-");
        if (marker != std::wstring::npos) route.replace(marker, std::wstring::npos, L".json");
        std::wstring error;
        const auto data = Read(entry.path());
        std::string_view json(data);
        if (json.starts_with("\xef\xbb\xbf")) json.remove_prefix(3);
        auto parsed = native_json::parse_json(json, error);
        if (!parsed || parsed->kind != JsonValue::Kind::array) throw L"译文文件格式无效　" + entry.path().wstring();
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
    }
    return rows;
}

bool Usable(const Identity& id, const Row& row) {
    return row.stage > 0 || (row.stage == 0 && (row.text == " " || (!row.text.empty() && row.text != std::get<2>(id))));
}

Rows CurrentRows(const fs::path& root) {
    if (!fs::is_directory(root / L"模版句")) return ReadRows(root);
    auto rows = ReadRows(root / L"模版句");
    std::set<std::wstring> routes;
    for (const auto& [id, row] : rows) routes.insert(std::get<0>(id));
    auto fallback = ReadRows(root / L"完整句");
    while (!fallback.empty()) {
        auto node = fallback.extract(fallback.begin());
        auto& route = std::get<0>(node.key());
        if (!routes.contains(route) && routes.contains(route + L".json")) route += L".json";
        auto prior = rows.find(node.key());
        if (prior == rows.end()) rows.insert(std::move(node));
        else if (!Usable(prior->first, prior->second) && Usable(node.key(), node.mapped())) prior->second = std::move(node.mapped());
    }
    return rows;
}

struct Findings {
    const Coverage& fonts;
    size_t missing{}, partial{}, uncertain{}, scanned{}, shown{};
    std::wstring details;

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
            const auto found = fonts.counts.find(point);
            const size_t count = found == fonts.counts.end() ? 0 : found->second;
            if (count == fonts.names.size()) continue;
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
        if (fonts.names.empty()) return L"字体覆盖未知，请检查以下资源。" + fonts.unavailable;
        Findings findings{fonts};
        size_t rows = 0;
        if (has_pasted) findings.Check(*pasted, L"", false);
        else {
            const auto current = CurrentRows(localization);
            if (current.empty()) return L"没有找到可供检查的译文行。\r\n" + localization.wstring();
            for (const auto& [id, row] : current) {
                if (!Usable(id, row) || row.text.empty()) continue;
                ++rows;
                const auto& [path, key, original] = id;
                findings.Check(Wide(row.text), path + L"　" + Wide(key) + L"　", key.ends_with("template__"));
            }
        }
        std::wstring summary = std::format(L"已读取 {} 款字体，检查 {} 个字符。", fonts.names.size(), findings.scanned);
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

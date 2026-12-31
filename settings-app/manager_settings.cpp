#define WIN32_LEAN_AND_MEAN
#include "sfh/manager_settings.h"
#include "sfh/locale.h"
#include "launcher_manager_ui.h"
#include "sfh/utf8.h"
#include "sfh/win32_handle.h"

#include <charconv>
#include <cmath>
#include <cstdio>
#include <deque>
#include <filesystem>

namespace sfh::launcher {
namespace {
namespace fs = std::filesystem;
constexpr wchar_t main_ini[] = L"mods\\SorceryFontHook.ini";
constexpr DWORD main_limit = 65536;
constexpr std::string_view bom = "\xEF\xBB\xBF";

bool fail(std::wstring& error, std::wstring message) {
    error = std::move(message);
    return false;
}

bool decode_legacy(std::string& text, UINT page) {
    const auto size = static_cast<int>(text.size());
    const int count = MultiByteToWideChar(page, MB_ERR_INVALID_CHARS, text.data(), size, nullptr, 0);
    if (!count) return false;
    std::wstring wide(count, L'\0');
    if (!MultiByteToWideChar(page, MB_ERR_INVALID_CHARS, text.data(), size, wide.data(), count)) return false;
    text = WideToUtf8(wide);
    if (text.empty()) return false;
    return true;
}

bool recover_ini_encoding(std::string& text, UINT page) {
    std::string result;
    if (text.starts_with(bom)) result = bom;
    for (size_t start = result.size(); start < text.size();) {
        const auto newline = text.find('\n', start);
        const auto end = newline == text.npos ? text.size() : newline + 1;
        std::string line = text.substr(start, end - start);
        if (!valid_utf8(line) && !decode_legacy(line, page)) return false;
        result += line;
        start = end;
    }
    text = std::move(result);
    return true;
}

struct IniFile {
    UniqueHandle handle;
    std::deque<UniqueHandle> directories;
    std::string text;
    bool recoded{};
};

bool missing(DWORD code) {
    return code == ERROR_FILE_NOT_FOUND || code == ERROR_PATH_NOT_FOUND;
}

bool read_ini(const fs::path& path, DWORD limit, IniFile& ini, std::wstring& error, bool for_save = false) {
    fs::path parent = path.root_path();
    for (const auto& component : path.parent_path().relative_path()) {
        parent /= component;
        const auto handle = CreateFileW(parent.c_str(), FILE_READ_ATTRIBUTES,
            FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
            FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr);
        if (handle == INVALID_HANDLE_VALUE) return missing(GetLastError()) || fail(error, L"无法打开配置目录：" + parent.wstring());
        auto& directory = ini.directories.emplace_back(handle);
        BY_HANDLE_FILE_INFORMATION info{};
        if (!GetFileInformationByHandle(directory.get(), &info) || !(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ||
            (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT))
            return fail(error, L"配置目录必须是普通目录：" + parent.wstring());
    }
    ini.handle.reset(CreateFileW(path.c_str(), for_save ? GENERIC_READ | DELETE : GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                                 FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    if (!ini.handle) return missing(GetLastError()) || fail(error, L"无法打开配置文件：" + path.wstring());
    BY_HANDLE_FILE_INFORMATION info{};
    if (!GetFileInformationByHandle(ini.handle.get(), &info) || (info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) ||
        info.nFileSizeHigh || info.nFileSizeLow > limit)
        return fail(error, L"配置文件类型或大小无效：" + path.wstring());
    ini.text.resize(info.nFileSizeLow);
    DWORD read{};
    if (!ReadFile(ini.handle.get(), ini.text.data(), info.nFileSizeLow, &read, nullptr) || read != info.nFileSizeLow)
        return fail(error, L"读取配置文件失败：" + path.wstring());
    if (ini.text.find('\0') == ini.text.npos && !ini.text.starts_with("\xFF\xFE") && !ini.text.starts_with("\xFE\xFF")) {
        if (valid_utf8(ini.text)) return true;
        if (recover_ini_encoding(ini.text, 936) ||
            (GetACP() != 936 && GetACP() != CP_UTF8 && recover_ini_encoding(ini.text, GetACP()))) {
            ini.recoded = true;
            return true;
        }
    }
    return fail(error, L"无法识别配置文件编码：" + path.wstring());
}

std::string_view trim(std::string_view line) {
    const auto first = line.find_first_not_of(" \t\r");
    return first == line.npos ? line.substr(line.size()) : line.substr(first, line.find_last_not_of(" \t\r") - first + 1);
}

struct Section { size_t start, body, end; };

size_t next_line(std::string_view text, size_t start) {
    const auto newline = text.find('\n', start);
    return newline == text.npos ? text.size() : newline + 1;
}

Section section(std::string_view text, std::string_view header, size_t start = 0) {
    Section found{text.npos, text.size(), text.size()};
    if (start == 0 && text.starts_with(bom)) start = bom.size();
    for (; start < text.size();) {
        const auto end = next_line(text, start);
        const auto line = trim(text.substr(start, text.find('\n', start) - start));
        if (line.starts_with('[') && line.ends_with(']')) {
            if (found.start != text.npos) { found.end = start; break; }
            if (line == header) found = {start, end, text.size()};
        }
        start = end;
    }
    return found;
}

struct Entry { size_t start, end, value_start, value_end; };

std::vector<Entry> entries(std::string_view text, Section block, std::string_view key) {
    std::vector<Entry> found;
    for (size_t start = block.body; start < block.end;) {
        const auto end = next_line(text, start);
        const auto line = text.substr(start, text.find('\n', start) - start);
        const auto equals = line.find('=');
        if (equals != line.npos && trim(line.substr(0, equals)) == key) {
            auto rhs = line.substr(equals + 1);
            if (rhs.ends_with('\r')) rhs.remove_suffix(1);
            const auto value = trim(rhs);
            const auto offset = static_cast<size_t>(value.data() - text.data());
            found.push_back({start, end, offset, offset + value.size()});
        }
        start = end;
    }
    return found;
}

std::string_view get(std::string_view text, Section block, std::string_view key) {
    const auto found = entries(text, block, key);
    if (found.empty()) return {};
    return text.substr(found.front().value_start, found.front().value_end - found.front().value_start);
}

std::string_view newline(std::string_view text) {
    const auto first = text.find('\n');
    return first != text.npos && first && text[first - 1] == '\r' ? "\r\n" : "\n";
}

void insert_lines(std::string& text, size_t at, std::string lines) {
    const auto eol = newline(text);
    if (at && text[at - 1] != '\n' && std::string_view(text).substr(0, at) != bom) lines.insert(0, eol);
    if (!lines.ends_with('\n')) lines += eol;
    text.insert(at, lines);
}

void set(std::string& text, std::string_view header, std::string_view key, std::string_view value) {
    const auto block = section(text, header);
    const auto found = entries(text, block, key);
    if (found.empty()) {
        std::string line;
        if (block.start == text.npos) { line = header; line += newline(text); }
        line += key;
        line += '=';
        line += value;
        insert_lines(text, block.end, std::move(line));
        return;
    }
    for (size_t count = found.size(); count > 1; --count) {
        const auto& duplicate = found[count - 1];
        text.erase(duplicate.start, duplicate.end - duplicate.start);
    }
    const auto& first = found.front();
    text.replace(first.value_start, first.value_end - first.value_start, value);
}

bool load_ini(const fs::path& root, IniFile& source, bool saving, std::wstring& error, bool& player_ini) {
    if (!root.is_absolute() || root.lexically_normal() != root || root.native().find(L'\0') != root.native().npos)
        return fail(error, L"请选择游戏的完整目录。");
    const auto hook = root / L"SorceryFontHook";
    if (!read_ini(hook / main_ini, main_limit, source, error, saving)) return false;
    player_ini = static_cast<bool>(source.handle);
    return player_ini || read_ini(hook / L"defaults" / main_ini, main_limit, source, error);
}

bool valid_scale(float value, float upper) {
    return std::isfinite(value) && value >= 0.5f && value <= upper;
}

float parse_scale(std::string_view text, float upper) {
    if (text.empty()) return 1.0f;
    float value{};
    const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
    return parsed.ec == std::errc{} && parsed.ptr == text.data() + text.size() && valid_scale(value, upper) ? value : 1.0f;
}

std::string format_scale(float value) {
    char buffer[32];
    const auto result = std::to_chars(buffer, buffer + sizeof(buffer), value);
    return {buffer, result.ptr};
}

void set_scale(std::string& text, std::string_view key, float value) {
    const auto old = get(text, section(text, "[general]"), key);
    float parsed{};
    if (!old.empty()) {
        const auto result = std::from_chars(old.data(), old.data() + old.size(), parsed);
        if (result.ec == std::errc{} && result.ptr == old.data() + old.size() && parsed == value) {
            const std::string spelling(old);
            set(text, "[general]", key, spelling);
            return;
        }
    }
    set(text, "[general]", key, format_scale(value));
}

bool equals_ascii_ci(std::string_view a, std::string_view b) noexcept {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        const unsigned char ca = static_cast<unsigned char>(a[i]);
        const unsigned char cb = static_cast<unsigned char>(b[i]);
        const unsigned char la = (ca >= 'A' && ca <= 'Z') ? static_cast<unsigned char>(ca + 32) : ca;
        const unsigned char lb = (cb >= 'A' && cb <= 'Z') ? static_cast<unsigned char>(cb + 32) : cb;
        if (la != lb) return false;
    }
    return true;
}

std::wstring_view parse_body_italic_style(std::string_view value) noexcept {
    if (equals_ascii_ci(value, "bold")) return L"bold";
    if (equals_ascii_ci(value, "bold_italic")) return L"bold_italic";
    if (equals_ascii_ci(value, "italic")) return L"italic";
    return {};
}

std::string_view format_body_italic_style(std::wstring_view value) noexcept {
    if (value == L"bold") return "bold";
    if (value == L"bold_italic") return "bold_italic";
    if (value == L"italic") return "italic";
    return {};
}

std::wstring_view parse_kinsoku_mode(std::string_view value) noexcept {
    if (equals_ascii_ci(value, "loose")) return L"loose";
    if (equals_ascii_ci(value, "strict")) return L"strict";
    return {};
}

std::wstring_view parse_typography_mode(std::string_view value) noexcept {
    if (equals_ascii_ci(value, "off")) return L"off";
    if (equals_ascii_ci(value, "standard")) return L"standard";
    if (equals_ascii_ci(value, "strict")) return L"strict";
    return {};
}

std::string_view format_typography_mode(std::wstring_view value) noexcept {
    if (value == L"off") return "off";
    if (value == L"strict") return "strict";
    return "standard";
}

std::optional<bool> parse_cjk_latin_spacing(std::string_view value) noexcept {
    if (equals_ascii_ci(value, "on")) return true;
    if (equals_ascii_ci(value, "off")) return false;
    return std::nullopt;
}

std::optional<bool> parse_bool_opt(std::string_view value) noexcept {
    if (equals_ascii_ci(value, "on") || equals_ascii_ci(value, "true") || value == "1") return true;
    if (equals_ascii_ci(value, "off") || equals_ascii_ci(value, "false") || value == "0") return false;
    return std::nullopt;
}

std::optional<bool> parse_on_off(std::string_view value) noexcept {
    if (equals_ascii_ci(value, "on")) return true;
    if (equals_ascii_ci(value, "off")) return false;
    return std::nullopt;
}

std::wstring_view parse_font_subpixel(std::string_view value) noexcept {
    if (equals_ascii_ci(value, "off")) return L"off";
    if (equals_ascii_ci(value, "rgb")) return L"rgb";
    if (equals_ascii_ci(value, "bgr")) return L"bgr";
    return {};
}

std::string_view format_font_subpixel(std::wstring_view value) noexcept {
    if (value == L"rgb") return "rgb";
    if (value == L"bgr") return "bgr";
    return "off";
}

void set_bool_preserving(std::string& text, std::string_view header, std::string_view key, bool value) {
    const auto old = get(text, section(text, header), key);
    if (const auto parsed = parse_bool_opt(old); parsed && *parsed == value) {
        const std::string spelling(old);
        set(text, header, key, spelling);
        return;
    }
    set(text, header, key, value ? "on" : "off");
}

std::optional<std::string> encode_vector_font_binding(std::wstring_view value) {
    if (value.size() > main_limit || value.find_first_of(L"\r\n\0", 0, 3) != value.npos) return std::nullopt;
    const auto encoded = WideToUtf8(value);
    if (!value.empty() && encoded.empty()) return std::nullopt;
    return std::string(trim(encoded));
}

void populate_settings(std::string_view general_text, ManagerSettings& result) {
    const auto general = section(general_text, "[general]");
    result.font_scale = parse_scale(get(general_text, general, "font_scale"), 2.0f);
    result.map_label_scale = parse_scale(get(general_text, general, "map_label_scale"), 3.0f);
    if (const auto mode = parse_kinsoku_mode(get(general_text, general, "kinsoku_mode")); !mode.empty())
        result.kinsoku_mode = mode;
    if (const auto mode = parse_typography_mode(get(general_text, general, "typography_mode")); !mode.empty())
        result.typography_mode = mode;
    result.cjk_latin_spacing = parse_cjk_latin_spacing(get(general_text, general, "cjk_latin_spacing"))
        .value_or(result.typography_mode != L"off");
    const auto body_style = parse_body_italic_style(get(general_text, general, "body_italic_style"));
    result.body_italic_style = body_style.empty() ? L"bold" : body_style;
    if (const auto value = parse_on_off(get(general_text, general, "high_dpi"))) result.high_dpi = *value;
    if (const auto value = parse_font_subpixel(get(general_text, general, "font_subpixel")); !value.empty())
        result.font_subpixel = value;
    const auto vector_fonts = section(general_text, vector_font_section);
    for (size_t index = 0; index < vector_font_profiles.size(); ++index) {
        result.vector_font_bindings[index] = Utf8ToWide(
            get(general_text, vector_fonts, vector_font_profiles[index]));
    }

    const auto lang_sec = section(general_text, "[language]");
    const auto key = get(general_text, lang_sec, "toggle_key");
    if (parse_toggle_key(key)) result.toggle_key = key;
    result.toggle_enabled = get(general_text, lang_sec, "toggle_enabled") != "off";
    if (get(general_text, lang_sec, "profile") == "original") result.language = L"original";
    else result.language = L"zh-CN";

    if (const auto v = parse_bool_opt(get(general_text, lang_sec, "show_selector"))) {
        result.show_selector = *v;
    }
    if (const auto v = parse_bool_opt(get(general_text, general, "combat_zh_punctuation_cleanup"))) {
        result.punctuation_cleanup = *v;
    } else if (const auto punct_sec = section(general_text, "[punctuation]"); punct_sec.start != general_text.npos) {
        if (const auto pv = parse_bool_opt(get(general_text, punct_sec, "enabled"))) {
            result.punctuation_cleanup = *pv;
        }
    }
    const auto update = section(general_text, "[update]");
    result.update_mirror_url = Utf8ToWide(get(general_text, update, "mirror_url"));
    result.show_reviewed_progress = parse_bool_opt(get(general_text, update, "show_reviewed_progress"));
}

using FontBindings = decltype(ManagerSettings::vector_font_bindings);

bool update_bindings(std::string& text, const FontBindings& bindings, const FontBindings* previous,
                     std::wstring& error) {
    for (size_t index = 0; index < bindings.size(); ++index) {
        if (previous && bindings[index] == (*previous)[index]) continue;
        const auto profile = vector_font_profiles[index];
        const auto encoded = encode_vector_font_binding(bindings[index]);
        if (!encoded || (!encoded->empty() && !parse_vector_font_binding(*encoded))) {
            return fail(error, L"矢量字体绑定格式无效：" + std::wstring(profile.begin(), profile.end()));
        }
        if (!encoded->empty() || !entries(text, section(text, vector_font_section), profile).empty()) {
            set(text, vector_font_section, profile, *encoded);
        }
    }
    return true;
}

bool replace_ini(const fs::path& path, IniFile& original, const std::string& text,
                 bool player_ini, std::wstring& error) {
    if (text.size() > main_limit) return fail(error, L"保存后的主 INI 超过 64 KiB。");
    if (player_ini && !original.recoded && original.text == text) return true;
    if (!player_ini) {
        std::error_code ec;
        fs::create_directories(path.parent_path(), ec);
        if (ec) return fail(error, L"无法创建设置目录：" + path.parent_path().wstring());
    }
    UniqueHandle file;
    fs::path temp;
    for (unsigned attempt = 0; attempt < 64; ++attempt) {
        temp = path.wstring() + L"." + std::to_wstring(GetCurrentProcessId()) + L"." + std::to_wstring(attempt) + L".tmp";
        file.reset(CreateFileW(temp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr));
        if (file || GetLastError() != ERROR_FILE_EXISTS) break;
    }
    if (!file) return fail(error, L"无法创建设置临时文件：" + temp.wstring());
    DWORD written{};
    const bool flushed = WriteFile(file.get(), text.data(), static_cast<DWORD>(text.size()), &written, nullptr) &&
        written == text.size() && FlushFileBuffers(file.get());
    file.reset();
    original.handle.reset();
    if (flushed && (player_ini ? ReplaceFileW(path.c_str(), temp.c_str(), nullptr, 0, nullptr, nullptr)
                               : MoveFileExW(temp.c_str(), path.c_str(), MOVEFILE_WRITE_THROUGH))) return true;
    const auto code = GetLastError();
    DeleteFileW(temp.c_str());
    return fail(error, L"保存设置失败（Windows 错误 " + std::to_wstring(code) + L"）：" + path.wstring());
}
}

bool load_manager_settings(const std::wstring& game_root, ManagerSettings& settings, std::wstring& error) {
    error.clear();
    IniFile source;
    bool player_ini{};
    if (!load_ini(game_root, source, false, error, player_ini)) return false;
    ManagerSettings result;
    populate_settings(source.text, result);
    settings = std::move(result);
    return true;
}

bool save_manager_settings(const std::wstring& game_root, const ManagerSettings& settings, std::wstring& error) {
    error.clear();
    const auto body_style = format_body_italic_style(settings.body_italic_style);
    if (body_style.empty()) return fail(error, L"body_italic_style 仅支持 bold、bold_italic 或 italic。");
    if (settings.kinsoku_mode != L"loose" && settings.kinsoku_mode != L"strict")
        return fail(error, L"kinsoku_mode 仅支持 strict 或 loose。");
    if (settings.typography_mode != L"off" && settings.typography_mode != L"standard" &&
        settings.typography_mode != L"strict")
        return fail(error, L"typography_mode 仅支持 off、standard 或 strict。");
    if (settings.font_subpixel != L"off" && settings.font_subpixel != L"rgb" && settings.font_subpixel != L"bgr")
        return fail(error, L"font_subpixel 仅支持 off、rgb 或 bgr。");
    if (!valid_scale(settings.font_scale, 2.0f) || !valid_scale(settings.map_label_scale, 3.0f) ||
        (settings.language != L"zh-CN" && settings.language != L"original"))
        return fail(error, L"请检查字号倍率和语言的取值。");
    IniFile source;
    bool player_ini{};
    if (!load_ini(game_root, source, true, error, player_ini)) return false;
    auto text = source.text;
    if (section(text, "[general]").start == text.npos) return fail(error, L"设置文件缺少 [general] 节。");
    set_scale(text, "font_scale", settings.font_scale);
    set_scale(text, "map_label_scale", settings.map_label_scale);
    for (auto block = section(text, "[general]"); block.start != text.npos;
         block = section(text, "[general]", block.end)) {
        for (const auto key : {"font_rendering", "dynamic_sentence_layout", "branch_flush_record", "spellbook_root"}) {
            const auto retired = entries(text, block, key);
            for (auto entry = retired.rbegin(); entry != retired.rend(); ++entry) {
                const auto length = entry->end - entry->start;
                text.erase(entry->start, length);
                block.end -= length;
            }
        }
    }
    set(text, "[general]", "kinsoku_mode", settings.kinsoku_mode == L"loose" ? "loose" : "strict");
    set(text, "[general]", "typography_mode", format_typography_mode(settings.typography_mode));
    if (!entries(text, section(text, "[general]"), "cjk_latin_spacing").empty() ||
        settings.cjk_latin_spacing != (settings.typography_mode != L"off")) {
        set(text, "[general]", "cjk_latin_spacing", settings.cjk_latin_spacing ? "on" : "off");
    }
    const auto old_body_style = get(text, section(text, "[general]"), "body_italic_style");
    if ((!old_body_style.empty() || body_style != "bold") && !equals_ascii_ci(old_body_style, body_style)) {
        set(text, "[general]", "body_italic_style", body_style);
    }
    if (!update_bindings(text, settings.vector_font_bindings, nullptr, error)) return false;
    set(text, "[language]", "profile", settings.language == L"zh-CN" ? "zh-CN" : "original");
    if (!parse_toggle_key(settings.toggle_key)) return fail(error, L"toggle_key 格式无效。");
    const auto language = section(text, "[language]");
    const bool write_enabled = !settings.toggle_enabled || !entries(text, language, "toggle_enabled").empty();
    if (settings.toggle_key != "Q" || !entries(text, language, "toggle_key").empty())
        set(text, "[language]", "toggle_key", settings.toggle_key);
    if (write_enabled) set(text, "[language]", "toggle_enabled", settings.toggle_enabled ? "on" : "off");
    if (settings.show_selector.has_value()) {
        set_bool_preserving(text, "[language]", "show_selector", *settings.show_selector);
    }
    if (settings.punctuation_cleanup.has_value()) {
        set_bool_preserving(text, "[general]", "combat_zh_punctuation_cleanup", *settings.punctuation_cleanup);
        if (section(text, "[punctuation]").start != text.npos) {
            set_bool_preserving(text, "[punctuation]", "enabled", *settings.punctuation_cleanup);
        }
    }
    if (settings.high_dpi.has_value()) {
        const auto general = section(text, "[general]");
        const auto old_entries = entries(text, general, "high_dpi");
        const auto old_value = get(text, general, "high_dpi");
        const auto old = parse_on_off(old_value);
        if (old_entries.size() != 1 || !old || *old != *settings.high_dpi)
            set(text, "[general]", "high_dpi", *settings.high_dpi ? "on" : "off");
    }
    {
        const auto general = section(text, "[general]");
        const auto old_entries = entries(text, general, "font_subpixel");
        const auto old_value = get(text, general, "font_subpixel");
        const auto subpixel = format_font_subpixel(settings.font_subpixel);
        if (old_entries.size() > 1 ||
            ((!old_value.empty() || subpixel != "off") && !equals_ascii_ci(old_value, subpixel)))
            set(text, "[general]", "font_subpixel", subpixel);
    }
    const auto& mirror = settings.update_mirror_url;
    if (mirror.size() > main_limit || mirror.find_first_of(L"\r\n\0", 0, 3) != mirror.npos)
        return fail(error, L"镜像地址格式无效。");
    const auto mirror_utf8 = WideToUtf8(mirror);
    if (!mirror.empty() && mirror_utf8.empty()) return fail(error, L"镜像地址编码无效。");
    if (get(text, section(text, "[update]"), "mirror_url") != mirror_utf8)
        set(text, "[update]", "mirror_url", mirror_utf8);
    if (settings.show_reviewed_progress.has_value())
        set_bool_preserving(text, "[update]", "show_reviewed_progress", *settings.show_reviewed_progress);
    return replace_ini(fs::path(game_root) / L"SorceryFontHook" / main_ini, source, text, player_ini, error);
}

bool save_font_bindings(const std::wstring& game_root, const FontBindings& bindings,
                        const FontBindings& previous, std::wstring& error) {
    error.clear();
    IniFile source;
    bool player_ini{};
    if (!load_ini(game_root, source, true, error, player_ini)) return false;
    if (!source.handle) return fail(error, L"缺少默认设置文件。");
    auto text = source.text;
    if (!update_bindings(text, bindings, &previous, error)) return false;
    return replace_ini(fs::path(game_root) / L"SorceryFontHook" / main_ini, source, text, player_ini, error);
}

bool load_default_manager_settings(const std::wstring& game_root, ManagerSettings& settings, std::wstring& error) {
    error.clear();
    const fs::path root(game_root);
    ManagerSettings result;
    result.font_scale = 1.15f;
    result.map_label_scale = 1.5f;
    result.language = L"zh-CN";
    result.show_selector = false;
    result.punctuation_cleanup = true;
    result.high_dpi = true;
    result.font_subpixel = L"off";
    result.show_reviewed_progress = false;

    if (root.is_absolute() && root.lexically_normal() == root) {
        IniFile packaged;
        std::wstring read_err;
        if (read_ini(root / L"SorceryFontHook" / L"defaults" / main_ini, main_limit, packaged, read_err) &&
            packaged.handle) {
            populate_settings(packaged.text, result);
            if (!result.show_selector.has_value()) result.show_selector = false;
            if (!result.punctuation_cleanup.has_value()) result.punctuation_cleanup = true;
            if (!result.high_dpi.has_value()) result.high_dpi = true;
            if (!result.show_reviewed_progress.has_value()) result.show_reviewed_progress = false;
        }
    }
    result.update_mirror_url = std::move(settings.update_mirror_url);
    settings = std::move(result);
    return true;
}

std::string format_manager_settings_snippet(const ManagerSettings& settings) {
    char fs_buf[24]{};
    char ms_buf[24]{};
    std::snprintf(fs_buf, sizeof(fs_buf), "%.2f", settings.font_scale);
    std::snprintf(ms_buf, sizeof(ms_buf), "%.2f", settings.map_label_scale);
    const char* lang = (settings.language == L"original") ? "original" : "zh-CN";
    const char* sel = settings.show_selector.value_or(false) ? "on" : "off";
    const char* punct = settings.punctuation_cleanup.value_or(true) ? "on" : "off";
    const auto body_style = format_body_italic_style(settings.body_italic_style);

    std::string out;
    out.reserve(240);
    out += "[general]\r\n";
    out += "high_dpi="; out += settings.high_dpi.value_or(true) ? "on" : "off"; out += "\r\n";
    out += "font_subpixel="; out += format_font_subpixel(settings.font_subpixel); out += "\r\n";
    out += "kinsoku_mode="; out += settings.kinsoku_mode == L"loose" ? "loose" : "strict"; out += "\r\n";
    out += "typography_mode="; out += format_typography_mode(settings.typography_mode); out += "\r\n";
    out += "cjk_latin_spacing="; out += settings.cjk_latin_spacing ? "on" : "off"; out += "\r\n";
    out += "font_scale="; out += fs_buf; out += "\r\n";
    out += "map_label_scale="; out += ms_buf; out += "\r\n";
    out += "combat_zh_punctuation_cleanup="; out += punct; out += "\r\n";
    out += "body_italic_style="; out += body_style.empty() ? "bold" : body_style; out += "\r\n";
    out += "[language]\r\n";
    out += "profile="; out += lang; out += "\r\n";
    out += "show_selector="; out += sel;
    out += "\r\n";
    out += "toggle_key=" + settings.toggle_key + "\r\n";
    out += settings.toggle_enabled ? "toggle_enabled=on\r\n" : "toggle_enabled=off\r\n";
    out += "[update]\r\nmirror_url=" + WideToUtf8(settings.update_mirror_url) + "\r\nshow_reviewed_progress=";
    out += settings.show_reviewed_progress.value_or(false) ? "on\r\n" : "off\r\n";
    out += vector_font_section;
    for (size_t index = 0; index < vector_font_profiles.size(); ++index) {
        const auto encoded = encode_vector_font_binding(settings.vector_font_bindings[index]);
        if (!encoded) continue;
        out += "\r\n";
        out += vector_font_profiles[index];
        out += '=';
        out += *encoded;
    }
    return out;
}

bool parse_manager_settings_snippet(std::string_view snippet_utf8, ManagerSettings& settings, std::wstring& error) {
    error.clear();
    if (!valid_utf8(snippet_utf8)) return fail(error, L"配置文本不是有效的 UTF-8 编码。");
    if (snippet_utf8.starts_with(bom)) snippet_utf8.remove_prefix(bom.size());

    ManagerSettings parsed = settings;
    std::string_view current_section;
    bool saw_typography_mode = false;
    std::optional<bool> cjk_latin_spacing;
    std::array<bool, vector_font_profiles.size()> seen_vector_fonts{};
    for (size_t pos = 0; pos < snippet_utf8.size();) {
        const size_t eol = snippet_utf8.find('\n', pos);
        const size_t next = (eol == snippet_utf8.npos) ? snippet_utf8.size() : eol + 1;
        std::string_view raw = snippet_utf8.substr(pos, (eol == snippet_utf8.npos ? snippet_utf8.size() : eol) - pos);
        pos = next;

        const std::string_view line = trim(raw);
        if (line.empty() || line.starts_with(';') || line.starts_with('#') || line.starts_with("//")) continue;
        if (line.starts_with('[') && line.ends_with(']')) {
            current_section = line;
            continue;
        }
        const size_t eq = line.find('=');
        if (eq == line.npos) return fail(error, L"配置行缺少等号。");
        const std::string_view key = trim(line.substr(0, eq));
        const std::string_view val = trim(line.substr(eq + 1));

        const bool language = equals_ascii_ci(key, "profile") || equals_ascii_ci(key, "show_selector") ||
                              equals_ascii_ci(key, "toggle_key") || equals_ascii_ci(key, "toggle_enabled");
        const bool update = equals_ascii_ci(key, "mirror_url") || equals_ascii_ci(key, "show_reviewed_progress");
        const bool general_only = equals_ascii_ci(key, "high_dpi") || equals_ascii_ci(key, "font_subpixel");
        if (language && !equals_ascii_ci(current_section, "[language]")) return fail(error, L"请检查 [language] 设置。");
        if (update && !equals_ascii_ci(current_section, "[update]")) return fail(error, L"请检查 [update] 设置。");
        if (general_only && !equals_ascii_ci(current_section, "[general]")) return fail(error, L"请检查 [general] 设置。");
        if (equals_ascii_ci(current_section, vector_font_section)) {
            const auto index = vector_font_profile_index(key);
            if (index == vector_font_profiles.size() || seen_vector_fonts[index] ||
                (!val.empty() && !parse_vector_font_binding(val))) {
                return fail(error, L"请检查 [vector_fonts] 中的字体绑定。每个字体只能填写一次。");
            }
            seen_vector_fonts[index] = true;
            parsed.vector_font_bindings[index] = Utf8ToWide(val);
        } else if (equals_ascii_ci(key, "mirror_url")) {
            if (val.find_first_of("\r\0", 0, 2) != val.npos) return fail(error, L"镜像地址格式无效。");
            parsed.update_mirror_url = Utf8ToWide(val);
        } else if (equals_ascii_ci(key, "toggle_key")) {
            if (!parse_toggle_key(val)) return fail(error, L"toggle_key 格式无效。");
            parsed.toggle_key = val;
        } else if (equals_ascii_ci(key, "toggle_enabled")) {
            if (val != "on" && val != "off") return fail(error, L"toggle_enabled 仅支持 on 或 off。");
            parsed.toggle_enabled = val == "on";
        } else if (equals_ascii_ci(key, "high_dpi")) {
            const auto value = parse_on_off(val);
            if (!value) return fail(error, L"high_dpi 仅支持 on 或 off。");
            parsed.high_dpi = *value;
        } else if (equals_ascii_ci(key, "font_subpixel")) {
            const auto value = parse_font_subpixel(val);
            if (value.empty()) return fail(error, L"font_subpixel 仅支持 off、rgb 或 bgr。");
            parsed.font_subpixel = value;
        } else if (!language && !update && !equals_ascii_ci(current_section, "[general]") &&
                   !(equals_ascii_ci(current_section, "[punctuation]") && equals_ascii_ci(key, "enabled"))) {
            return fail(error, L"请检查配置行与设置。");
        } else if (equals_ascii_ci(key, "font_scale")) {
            float v{};
            const auto r = std::from_chars(val.data(), val.data() + val.size(), v);
            if (r.ec != std::errc{} || r.ptr != val.data() + val.size() || !valid_scale(v, 2.0f)) {
                return fail(error, L"font_scale 取值应在 0.50 到 2.00 之间。");
            }
            parsed.font_scale = v;
        } else if (equals_ascii_ci(key, "map_label_scale")) {
            float v{};
            const auto r = std::from_chars(val.data(), val.data() + val.size(), v);
            if (r.ec != std::errc{} || r.ptr != val.data() + val.size() || !valid_scale(v, 3.0f)) {
                return fail(error, L"map_label_scale 取值应在 0.50 到 3.00 之间。");
            }
            parsed.map_label_scale = v;
        } else if (equals_ascii_ci(key, "kinsoku_mode")) {
            const auto mode = parse_kinsoku_mode(val);
            if (mode.empty()) return fail(error, L"kinsoku_mode 仅支持 strict 或 loose。");
            parsed.kinsoku_mode = mode;
        } else if (equals_ascii_ci(key, "typography_mode")) {
            const auto mode = parse_typography_mode(val);
            if (mode.empty()) return fail(error, L"typography_mode 仅支持 off、standard 或 strict。");
            parsed.typography_mode = mode;
            saw_typography_mode = true;
        } else if (equals_ascii_ci(key, "cjk_latin_spacing")) {
            cjk_latin_spacing = parse_cjk_latin_spacing(val);
            if (!cjk_latin_spacing) return fail(error, L"cjk_latin_spacing 仅支持 on 或 off。");
        } else if (equals_ascii_ci(key, "body_italic_style")) {
            const auto body_style = parse_body_italic_style(val);
            if (body_style.empty()) return fail(error, L"body_italic_style 仅支持 bold、bold_italic 或 italic。");
            parsed.body_italic_style = body_style;
        } else if (equals_ascii_ci(key, "profile")) {
            if (equals_ascii_ci(val, "zh-CN") || equals_ascii_ci(val, "zh")) parsed.language = L"zh-CN";
            else if (equals_ascii_ci(val, "original") || equals_ascii_ci(val, "en")) parsed.language = L"original";
            else return fail(error, L"profile 仅支持 zh-CN 或 original。");
        } else if (equals_ascii_ci(key, "show_selector")) {
            const auto b = parse_bool_opt(val);
            if (!b) return fail(error, L"show_selector 仅支持 on 或 off。");
            parsed.show_selector = *b;
        } else if (equals_ascii_ci(key, "show_reviewed_progress")) {
            const auto b = parse_bool_opt(val);
            if (!b) return fail(error, L"show_reviewed_progress 仅支持 on 或 off。");
            parsed.show_reviewed_progress = *b;
        } else if (equals_ascii_ci(key, "combat_zh_punctuation_cleanup") ||
                   (equals_ascii_ci(current_section, "[punctuation]") && equals_ascii_ci(key, "enabled"))) {
            const auto b = parse_bool_opt(val);
            if (!b) return fail(error, L"标点修正开关仅支持 on 或 off。");
            parsed.punctuation_cleanup = *b;
        }
    }
    if (cjk_latin_spacing || saw_typography_mode)
        parsed.cjk_latin_spacing = cjk_latin_spacing.value_or(parsed.typography_mode != L"off");
    settings = std::move(parsed);
    return true;
}

}

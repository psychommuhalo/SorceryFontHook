#include "sfh/config.h"
#include "sfh/native_json.h"
#include <Windows.h>
#include <array>
#include <charconv>
#include <cmath>
#include <cstring>
#include <fstream>
#include <sstream>
#include <system_error>
#include <utility>

namespace {
#ifndef SFH_DEVELOPER_RULES
#define SFH_DEVELOPER_RULES 0
#endif

constexpr std::uint64_t minimum_resource_bytes = 1024;
constexpr std::uint64_t maximum_resource_bytes = 268435456;
constexpr std::uint32_t maximum_diagnostic_run_length = 16383;

std::string_view trim(std::string_view value) noexcept {
    const auto first = value.find_first_not_of(" \t");
    if (first == std::string_view::npos) {
        return {};
    }
    const auto last = value.find_last_not_of(" \t");
    return value.substr(first, last - first + 1);
}

bool is_resource_name(std::string_view value) noexcept {
    if (value.empty()) {
        return false;
    }
    for (const char character : value) {
        const bool valid = (character >= 'A' && character <= 'Z') ||
            (character >= 'a' && character <= 'z') ||
            (character >= '0' && character <= '9') || character == '_' || character == '-';
        if (!valid) {
            return false;
        }
    }
    return true;
}

bool is_contained(const std::filesystem::path& root, const std::filesystem::path& candidate) noexcept {
    auto root_part = root.begin();
    auto candidate_part = candidate.begin();
    while (root_part != root.end()) {
        if (candidate_part == candidate.end() || *root_part != *candidate_part) {
            return false;
        }
        ++root_part;
        ++candidate_part;
    }
    return true;
}

bool is_safe_relative_path(const std::filesystem::path& path) noexcept {
    if (path.empty() || path.has_root_path()) {
        return false;
    }
    for (const auto& component : path) {
        if (component == L"..") {
            return false;
        }
    }
    return true;
}

bool parse_size(std::string_view value, std::uint64_t& result) noexcept {
    if (value.empty()) {
        return false;
    }
    const auto parsed = std::from_chars(value.data(), value.data() + value.size(), result, 10);
    return parsed.ec == std::errc{} && parsed.ptr == value.data() + value.size() &&
        result >= minimum_resource_bytes && result <= maximum_resource_bytes;
}

bool parse_bmp_codepoint(std::string_view hexadecimal, std::uint16_t& result) noexcept {
    if (hexadecimal.empty() || hexadecimal.size() > 6) {
        return false;
    }
    std::uint32_t codepoint{};
    const auto parsed = std::from_chars(hexadecimal.data(), hexadecimal.data() + hexadecimal.size(),
                                        codepoint, 16);
    if (parsed.ec != std::errc{} || parsed.ptr != hexadecimal.data() + hexadecimal.size() ||
        codepoint == 0 || codepoint > 0xFFFF || (codepoint >= 0xD800 && codepoint <= 0xDFFF)) {
        return false;
    }
    result = static_cast<std::uint16_t>(codepoint);
    return true;
}

bool parse_diagnostic_codepoint(std::string_view original_name, std::string_view hexadecimal,
                                sfh::DiagnosticReplacement& result) noexcept {
    if (!is_resource_name(original_name) ||
        !parse_bmp_codepoint(hexadecimal, result.codepoint)) {
        return false;
    }
    result.original_name = original_name;
    return true;
}

bool parse_positive_decimal(std::string_view value, std::uint32_t& result) noexcept {
    if (value.empty()) return false;
    const auto parsed = std::from_chars(value.data(), value.data() + value.size(), result, 10);
    return parsed.ec == std::errc{} && parsed.ptr == value.data() + value.size() && result != 0;
}

bool contains_ini_section(std::string_view raw, std::string_view name) {
    std::istringstream lines{std::string(raw)};
    std::string line;
    while (std::getline(lines, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (trim(line) == name) return true;
    }
    return false;
}

#if SFH_DEVELOPER_RULES
constexpr std::size_t maximum_punctuation_rules = 96;
constexpr std::size_t maximum_punctuation_codepoints = 8;

bool parse_on_off(std::string_view value, bool& result) noexcept {
    if (value == "on") {
        result = true;
        return true;
    }
    if (value == "off") {
        result = false;
        return true;
    }
    return false;
}

bool parse_punctuation_string(std::string_view value, std::u16string& result) {
    result.clear();
    std::vector<std::uint32_t> codepoints;
    std::wstring error;
    if (!sfh::utf8::decode_utf8(value, codepoints, true, error)) return false;
    for (const auto codepoint : codepoints) {
        if (codepoint == 0 || result.size() == maximum_punctuation_codepoints) return false;
        result.push_back(static_cast<char16_t>(codepoint));
    }
    return !result.empty();
}

bool load_developer_punctuation_rules(const std::filesystem::path& dll_directory,
                                      std::string_view main_config, bool user_main_config,
                                      sfh::PunctuationRules& rules) noexcept {
    try {
        const auto has_rules = [](std::string_view text) {
            return contains_ini_section(text, "[punctuation]") ||
                contains_ini_section(text, "[punctuation_replace]");
        };
        bool unified = has_rules(main_config);
        std::string raw(main_config);
        const auto read_rules = [&](const std::filesystem::path& raw_path,
                                    std::uint64_t limit, bool& missing) {
            std::error_code error;
            const auto entry = std::filesystem::symlink_status(raw_path, error);
            missing = entry.type() == std::filesystem::file_type::not_found;
            if (missing) return true;
            if (error || entry.type() != std::filesystem::file_type::regular) return false;
            const auto attributes = GetFileAttributesW(raw_path.c_str());
            if (attributes == INVALID_FILE_ATTRIBUTES ||
                (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) return false;
            const auto canonical_path = std::filesystem::weakly_canonical(raw_path, error);
            if (error || !is_contained(dll_directory, canonical_path)) return false;
            const auto size = std::filesystem::file_size(canonical_path, error);
            if (error || size == 0 || size > limit) return false;
            std::ifstream input(canonical_path, std::ios::binary);
            raw.assign(static_cast<std::size_t>(size), '\0');
            if (!input || !input.read(raw.data(), static_cast<std::streamsize>(raw.size()))) return false;
            if (raw.starts_with("\xEF\xBB\xBF")) raw.erase(0, 3);
            return sfh::utf8::valid_utf8(raw);
        };
        if (!unified || !user_main_config) {
            bool missing{};
            if (!read_rules(dll_directory / L"dev" / L"punctuation-rules.ini", 4096, missing))
                return false;
            if (!missing) {
                unified = false;
            } else if (unified) {
                raw = main_config;
            } else {
                if (!read_rules(dll_directory / L"defaults" / L"mods" / L"SorceryFontHook.ini",
                                65536, missing)) return false;
                unified = !missing && has_rules(raw);
                if (!unified) {
                    if (!read_rules(dll_directory / L"defaults" / L"dev" / L"punctuation-rules.ini",
                                    4096, missing)) return false;
                    if (missing) return true;
                }
            }
        }

        enum class Section { none, settings, replace };
        Section section = Section::none;
        bool saw_settings{};
        bool saw_replace{};
        bool saw_enabled{};
        bool saw_max_passes{};
        bool saw_cjk_only{};
        bool saw_ignore_spaces_between{};
        bool saw_repeat_until_stable{};
        bool saw_remove_cjk_interword_spaces{};
        sfh::PunctuationRules candidate;
        std::string line;
        std::istringstream lines(raw);
        while (std::getline(lines, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            const auto content = trim(line);
            if (content.empty() || content.front() == ';' || content.front() == '#' ||
                content.starts_with("//")) continue;
            if (content == (unified ? "[punctuation]" : "[settings]")) {
                if (saw_settings) return false;
                saw_settings = true;
                section = Section::settings;
                continue;
            }
            if (content == (unified ? "[punctuation_replace]" : "[replace]")) {
                if (saw_replace) return false;
                saw_replace = true;
                section = Section::replace;
                continue;
            }
            if (unified && content.front() == '[' && content.back() == ']') {
                section = Section::none;
                continue;
            }
            if (unified && section == Section::none) continue;
            if (section == Section::none || content.front() == '[' || content.back() == ']') return false;
            const auto equals = content.find('=');
            if (equals == std::string_view::npos) return false;
            const auto key = trim(content.substr(0, equals));
            const auto value = trim(content.substr(equals + 1));
            if (key.empty() || value.empty()) return false;
            if (section == Section::settings) {
                if (key == "enabled") {
                    if (saw_enabled || !parse_on_off(value, candidate.enabled)) return false;
                    saw_enabled = true;
                } else if (key == "max_passes") {
                    if (saw_max_passes || !parse_positive_decimal(value, candidate.max_passes) ||
                        candidate.max_passes > 64) return false;
                    saw_max_passes = true;
                } else if (key == "cjk_only") {
                    if (saw_cjk_only || !parse_on_off(value, candidate.cjk_only)) return false;
                    saw_cjk_only = true;
                } else if (key == "ignore_spaces_between") {
                    if (saw_ignore_spaces_between ||
                        !parse_on_off(value, candidate.ignore_spaces_between)) return false;
                    saw_ignore_spaces_between = true;
                } else if (key == "repeat_until_stable") {
                    if (saw_repeat_until_stable ||
                        !parse_on_off(value, candidate.repeat_until_stable)) return false;
                    saw_repeat_until_stable = true;
                } else if (key == "remove_cjk_interword_spaces") {
                    if (saw_remove_cjk_interword_spaces ||
                        !parse_on_off(value, candidate.remove_cjk_interword_spaces)) return false;
                    saw_remove_cjk_interword_spaces = true;
                } else {
                    return false;
                }
                continue;
            }

            sfh::PunctuationReplacement replacement;
            const auto source = key.starts_with("\\;") ? key.substr(1) : key;
            if (!parse_punctuation_string(source, replacement.from) ||
                !parse_punctuation_string(value, replacement.to) ||
                replacement.from.size() < 2 ||
                replacement.from == replacement.to ||
                replacement.to.size() > replacement.from.size() ||
                candidate.replacements.size() == maximum_punctuation_rules) {
                return false;
            }
            for (const auto& existing : candidate.replacements) {
                if (existing.from == replacement.from) return false;
            }
            candidate.replacements.push_back(std::move(replacement));
        }
        if (!saw_settings || !saw_replace || !saw_enabled || !saw_max_passes || !saw_cjk_only ||
            !saw_ignore_spaces_between || !saw_repeat_until_stable ||
            candidate.replacements.empty()) return false;
        rules = std::move(candidate);
        return true;
    } catch (...) {
        return false;
    }
}
#endif

bool parse_diagnostic_replacement(std::string_view value,
                                  sfh::DiagnosticReplacement& result) noexcept {
    const auto colon = value.find(':');
    if (colon == std::string_view::npos || value.find(':', colon + 1) != std::string_view::npos) {
        return false;
    }
    return parse_diagnostic_codepoint(value.substr(0, colon), value.substr(colon + 1), result);
}

bool parse_diagnostic_range(std::string_view value,
                            sfh::DiagnosticReplacement& result) noexcept {
    const auto first = value.find(':');
    const auto second = first == std::string_view::npos
        ? std::string_view::npos : value.find(':', first + 1);
    const auto third = second == std::string_view::npos
        ? std::string_view::npos : value.find(':', second + 1);
    if (first == std::string_view::npos || second == std::string_view::npos ||
        third == std::string_view::npos || value.find(':', third + 1) != std::string_view::npos ||
        !parse_diagnostic_codepoint(value.substr(0, first),
                                    value.substr(first + 1, second - first - 1), result) ||
        !parse_positive_decimal(value.substr(second + 1, third - second - 1),
                                result.distinct_count) ||
        !parse_positive_decimal(value.substr(third + 1), result.repetitions)) {
        return false;
    }
    if (result.distinct_count > maximum_diagnostic_run_length / result.repetitions) return false;
    const auto end = static_cast<std::uint32_t>(result.codepoint) + result.distinct_count - 1;
    return end <= 0xFFFF && !(result.codepoint <= 0xDFFF && end >= 0xD800);
}

bool parse_diagnostic_phrase(std::string_view value,
                             sfh::DiagnosticReplacement& result) {
    const auto colon = value.find(':');
    if (colon == std::string_view::npos || value.find(':', colon + 1) != std::string_view::npos ||
        !is_resource_name(value.substr(0, colon))) {
        return false;
    }
    result.original_name = value.substr(0, colon);
    auto remaining = value.substr(colon + 1);
    if (remaining.empty()) return false;
    while (true) {
        const auto comma = remaining.find(',');
        const auto hexadecimal = remaining.substr(0, comma);
        std::uint16_t codepoint{};
        if (!parse_bmp_codepoint(hexadecimal, codepoint)) return false;
        result.phrase.push_back(codepoint);
        if (comma == std::string_view::npos) return true;
        remaining.remove_prefix(comma + 1);
        if (remaining.empty()) return false;
    }
}
}

namespace sfh {
std::size_t vector_font_profile_index(std::string_view profile) noexcept {
    for (std::size_t index = 0; index < vector_font_profiles.size(); ++index) {
        if (vector_font_profiles[index] == profile) return index;
    }
    return vector_font_profiles.size();
}

std::optional<VectorFontBinding> parse_vector_font_binding(std::string_view text) {
    if (text.find_first_of("\r\n\0", 0, 3) != text.npos) return std::nullopt;
    text = trim(text);
    VectorFontBinding binding;
    if (text.starts_with("system:")) {
        binding.source = VectorFontSource::system;
        text.remove_prefix(7);
    } else if (text.starts_with("file:")) {
        binding.source = VectorFontSource::file;
        text.remove_prefix(5);
    }
    if (const auto hash = text.rfind('#'); hash != text.npos) {
        const auto index = text.substr(hash + 1);
        if (index.empty()) return std::nullopt;
        const auto parsed = std::from_chars(index.data(), index.data() + index.size(), binding.face_index);
        if (parsed.ec != std::errc{} || parsed.ptr != index.data() + index.size()) return std::nullopt;
        text = text.substr(0, hash);
    }
    text = trim(text);
    if (text.empty()) return std::nullopt;
    binding.value = text;
    return binding;
}

const FontMapping* Config::mapping_for(std::string_view original_name) const noexcept {
    for (const auto& mapping : mappings_) {
        if (mapping.original_name == original_name) {
            return &mapping;
        }
    }
    return nullptr;
}

std::span<const FontMapping> Config::mappings() const noexcept {
    return mappings_;
}

const VectorFontBinding* Config::vector_font_binding_for(std::string_view profile) const noexcept {
    const auto index = vector_font_profile_index(profile);
    if (index == vector_font_bindings_.size() || !vector_font_bindings_[index]) return nullptr;
    return &*vector_font_bindings_[index];
}

const std::optional<DiagnosticReplacement>& Config::diagnostic_replacement() const noexcept {
    return diagnostic_replacement_;
}

bool parse_locale_mode(std::string_view value, LocaleMode& result) noexcept {
    if (value == "zh") {
        result = LocaleMode::zh;
        return true;
    }
    if (value == "en") {
        result = LocaleMode::en;
        return true;
    }
    return false;
}

bool parse_locale_virtual_key(std::string_view value, std::uint8_t& result) noexcept {
    if (value.size() == 1) {
        const char character = value.front();
        if ((character >= 'A' && character <= 'Z') ||
            (character >= 'a' && character <= 'z') ||
            (character >= '0' && character <= '9')) {
            result = static_cast<std::uint8_t>(character >= 'a' && character <= 'z'
                ? character - 'a' + 'A' : character);
            return true;
        }
        return false;
    }
    if (value.size() < 2 || value.front() != 'F') return false;
    std::uint32_t number{};
    const auto parsed = std::from_chars(value.data() + 1, value.data() + value.size(), number, 10);
    if (parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size() ||
        number < 1 || number > 12) {
        return false;
    }
    result = static_cast<std::uint8_t>(VK_F1 + number - 1);
    return true;
}

bool is_spirit_identifier(std::string_view value) noexcept {
    if (value.empty() || !((value.front() >= 'A' && value.front() <= 'Z') ||
                           (value.front() >= 'a' && value.front() <= 'z')) ||
        !((value.back() >= 'A' && value.back() <= 'Z') ||
          (value.back() >= 'a' && value.back() <= 'z'))) {
        return false;
    }
    for (const char character : value) {
        const bool letter = (character >= 'A' && character <= 'Z') ||
            (character >= 'a' && character <= 'z');
        if (!letter && character != ' ' && character != '\'' && character != '-') return false;
    }
    return true;
}

bool is_strict_safe_relative_path(const std::filesystem::path& path) noexcept {
    if (!is_safe_relative_path(path)) return false;
    for (const auto& component : path) {
        if (component == L".") return false;
    }
    return true;
}

bool is_non_reparse_directory_path(const std::filesystem::path& root,
                                   const std::filesystem::path& relative) noexcept {
    auto current = root;
    for (const auto& component : relative) {
        current /= component;
        const DWORD attributes = GetFileAttributesW(current.c_str());
        if (attributes == INVALID_FILE_ATTRIBUTES) {
            const DWORD error = GetLastError();
            return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND;
        }
        if ((attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0 ||
            (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0) {
            return false;
        }
    }
    return true;
}

bool is_utf8_chinese_name(std::string_view value) {
    if (value.empty()) return false;
    std::vector<std::uint32_t> codepoints;
    std::wstring error;
    if (!sfh::utf8::decode_utf8(value, codepoints, false, error)) return false;
    bool saw_han{};
    for (const auto codepoint : codepoints) {
        saw_han |= (codepoint >= 0x3400 && codepoint <= 0x4DBF) ||
            (codepoint >= 0x4E00 && codepoint <= 0x9FFF) ||
            (codepoint >= 0xF900 && codepoint <= 0xFAFF) ||
            (codepoint >= 0x20000 && codepoint <= 0x323AF);
    }
    return saw_han;
}

const DiagnosticReplacement* Config::diagnostic_replacement_for(
    std::string_view original_name) const noexcept {
    for (const auto& diagnostic : diagnostic_replacements_) {
        if (diagnostic.original_name == original_name) {
            return &diagnostic;
        }
    }
    return nullptr;
}

const std::string* Config::spirit_name_for(std::string_view original_name) const noexcept {
    for (const auto& mapping : spirit_names_) {
        if (mapping.original_name == original_name) return &mapping.display_name;
    }
    return nullptr;
}

std::span<const SpiritNameMapping> Config::spirit_names() const noexcept {
    return spirit_names_;
}

const std::optional<std::filesystem::path>& Config::locale_root() const noexcept {
    return locale_root_;
}

const std::optional<std::filesystem::path>& Config::ui_textures_root() const noexcept {
    return ui_textures_root_;
}

const std::optional<LocaleConfig>& Config::locale() const noexcept {
    return locale_;
}

bool Config::combat_zh_punctuation_cleanup_enabled() const noexcept {
    return combat_zh_punctuation_cleanup_enabled_;
}

bool Config::dynamic_sentence_layout_enabled() const noexcept {
    return dynamic_sentence_layout_enabled_;
}

bool Config::branch_flush_record_enabled() const noexcept {
    return branch_flush_record_enabled_;
}

bool Config::ui_text_localization_enabled() const noexcept {
    return ui_text_localization_enabled_;
}

bool Config::ui_text_capture_enabled() const noexcept {
    return ui_text_capture_enabled_;
}

BodyItalicStyle Config::body_italic_style() const noexcept {
    return body_italic_style_;
}

float Config::font_scale() const noexcept {
    return font_scale_;
}

float Config::map_label_scale() const noexcept {
    return map_label_scale_;
}

const PunctuationRules& Config::developer_punctuation_rules() const noexcept {
    return developer_punctuation_rules_;
}

ConfigLoadResult load_config(const std::filesystem::path& dll_directory) noexcept {
    try {
        std::error_code error;
        const auto canonical_dll_directory = std::filesystem::weakly_canonical(dll_directory, error);
        if (error) {
            return {ConfigLoadStatus::invalid, std::nullopt};
        }
        const auto dll_status = std::filesystem::status(canonical_dll_directory, error);
        if (error || !std::filesystem::is_directory(dll_status)) {
            return {ConfigLoadStatus::invalid, std::nullopt};
        }
        const auto raw_config_directory = canonical_dll_directory / L"mods";
        const auto config_directory_entry = std::filesystem::symlink_status(raw_config_directory, error);
        if (config_directory_entry.type() == std::filesystem::file_type::not_found) {
            return {ConfigLoadStatus::missing, std::nullopt};
        }
        if (error) {
            return {ConfigLoadStatus::invalid, std::nullopt};
        }
        const auto config_directory_status = std::filesystem::status(raw_config_directory, error);
        if (error || !std::filesystem::is_directory(config_directory_status)) {
            return {ConfigLoadStatus::invalid, std::nullopt};
        }
        const auto canonical_config_directory = std::filesystem::weakly_canonical(raw_config_directory, error);
        if (error || !is_contained(canonical_dll_directory, canonical_config_directory)) {
            return {ConfigLoadStatus::invalid, std::nullopt};
        }

        bool user_main_config = true;
        auto raw_config_path = raw_config_directory / L"SorceryFontHook.ini";
        auto config_entry_status = std::filesystem::symlink_status(raw_config_path, error);
        if (config_entry_status.type() == std::filesystem::file_type::not_found) {
            error.clear();
            user_main_config = false;
            raw_config_path = canonical_dll_directory / L"defaults" / L"mods" / L"SorceryFontHook.ini";
            config_entry_status = std::filesystem::symlink_status(raw_config_path, error);
            if (config_entry_status.type() == std::filesystem::file_type::not_found) {
                return {ConfigLoadStatus::missing, std::nullopt};
            }
        }
        if (error || config_entry_status.type() != std::filesystem::file_type::regular) {
            return {ConfigLoadStatus::invalid, std::nullopt};
        }

        const auto config_path = std::filesystem::weakly_canonical(raw_config_path, error);
        if (error || !is_contained(canonical_dll_directory, config_path)) {
            return {ConfigLoadStatus::invalid, std::nullopt};
        }

        const auto config_size = std::filesystem::file_size(config_path, error);
        if (error || config_size == 0 || config_size > 65536) {
            return {ConfigLoadStatus::invalid, std::nullopt};
        }
        std::ifstream file(config_path, std::ios::binary);
        std::string raw_config(static_cast<std::size_t>(config_size), '\0');
        if (!file || !file.read(raw_config.data(), static_cast<std::streamsize>(raw_config.size())))
            return {ConfigLoadStatus::invalid, std::nullopt};
        if (raw_config.starts_with("\xEF\xBB\xBF")) raw_config.erase(0, 3);
        if (!sfh::utf8::valid_utf8(raw_config)) return {ConfigLoadStatus::invalid, std::nullopt};
        std::istringstream input(raw_config);

        enum class Section { none, general, fonts, vector_fonts, diagnostics, spirit_names, other_consumer };
        Section section = Section::none;
        bool saw_general = false;
        bool saw_fonts = false;
        bool saw_vector_fonts = false;
        std::array<bool, vector_font_profiles.size()> saw_vector_font_binding{};
        bool saw_diagnostics = false;
        bool saw_spirit_names = false;
        bool saw_font_root = false;
        bool saw_spellbook_root = false;
        bool saw_locale_root = false;
        bool saw_locale_initial = false;
        bool saw_locale_toggle = false;
        bool saw_combat_zh_punctuation_cleanup = false;
        bool saw_dynamic_sentence_layout = false;
        bool saw_branch_flush_record = false;
        bool saw_ui_text_localization = false;
        bool saw_ui_text_capture = false;
        bool saw_font_scale = false;
        bool saw_body_italic_style = false;
        bool saw_map_label_scale = false;
        bool saw_font_rendering = false;
        bool prefer_distance_fonts = true;
        bool saw_max_resource_bytes = false;
        bool saw_diagnostic_entry = false;
        std::filesystem::path relative_font_root;
        std::filesystem::path relative_spellbook_root;
        std::filesystem::path relative_ui_textures_root;
        std::filesystem::path relative_locale_root;
        LocaleConfig locale_config;
        Config config;
        std::string line;
        while (std::getline(input, line)) {
            if (!line.empty() && line.back() == '\r') {
                line.pop_back();
            }
            const auto content = trim(line);
            if (content.empty() || content.front() == ';' || content.front() == '#' ||
                content.starts_with("//")) {
                continue;
            }
            if (content == "[general]") {
                section = Section::general;
                saw_general = true;
                continue;
            }
            if (content == "[fonts]") {
                section = Section::fonts;
                saw_fonts = true;
                continue;
            }
            if (content == vector_font_section) {
                if (saw_vector_fonts) return {ConfigLoadStatus::invalid, std::nullopt};
                section = Section::vector_fonts;
                saw_vector_fonts = true;
                continue;
            }
            if (content == "[diagnostics]") {
                if (saw_diagnostics) return {ConfigLoadStatus::invalid, std::nullopt};
                section = Section::diagnostics;
                saw_diagnostics = true;
                continue;
            }
            if (content == "[spirit_names]") {
                if (saw_spirit_names) return {ConfigLoadStatus::invalid, std::nullopt};
                section = Section::spirit_names;
                saw_spirit_names = true;
                continue;
            }
            if (content == "[language]" || content == "[update]" ||
                content == "[punctuation]" || content == "[punctuation_replace]") {
                section = Section::other_consumer;
                continue;
            }
            if (content.front() == '[' || (section != Section::vector_fonts && content.back() == ']')) {
                return {ConfigLoadStatus::invalid, std::nullopt};
            }
            if (section == Section::other_consumer) continue;

            const auto equals = content.find('=');
            if (equals == std::string_view::npos || (section != Section::vector_fonts &&
                content.find('=', equals + 1) != std::string_view::npos)) {
                return {ConfigLoadStatus::invalid, std::nullopt};
            }
            const auto key = trim(content.substr(0, equals));
            const auto value = trim(content.substr(equals + 1));
            if (key.empty() || (value.empty() && section != Section::vector_fonts &&
                !(section == Section::general && key == "body_italic_style"))) {
                return {ConfigLoadStatus::invalid, std::nullopt};
            }

            if (section == Section::general) {
                if (key == "font_root" && !saw_font_root) {
                    relative_font_root = std::filesystem::path(value);
                    if (!is_safe_relative_path(relative_font_root)) {
                        return {ConfigLoadStatus::invalid, std::nullopt};
                    }
                    saw_font_root = true;
                } else if (key == "spellbook_root" && !saw_spellbook_root) {
                    relative_spellbook_root = std::filesystem::path(value);
                    if (!is_strict_safe_relative_path(relative_spellbook_root)) {
                        return {ConfigLoadStatus::invalid, std::nullopt};
                    }
                    saw_spellbook_root = true;
                } else if (key == "ui_textures_root" && relative_ui_textures_root.empty()) {
                    relative_ui_textures_root = std::filesystem::path(value);
                    if (!is_strict_safe_relative_path(relative_ui_textures_root) ||
                        value.find(':') != std::string_view::npos) {
                        return {ConfigLoadStatus::invalid, std::nullopt};
                    }
                } else if (key == "locale_root" && !saw_locale_root) {
                    relative_locale_root = std::filesystem::path(value);
                    if (!is_strict_safe_relative_path(relative_locale_root)) {
                        return {ConfigLoadStatus::invalid, std::nullopt};
                    }
                    saw_locale_root = true;
                } else if (key == "locale_initial" && !saw_locale_initial) {
                    if (!parse_locale_mode(value, locale_config.initial_mode)) {
                        return {ConfigLoadStatus::invalid, std::nullopt};
                    }
                    saw_locale_initial = true;
                } else if ((key == "toggle_key" || key == "locale_toggle") && !saw_locale_toggle) {
                    if (!parse_locale_virtual_key(value, locale_config.toggle_virtual_key)) {
                        locale_config.toggle_virtual_key = 'Q';
                    }
                    saw_locale_toggle = true;
                } else if (key == "combat_zh_punctuation_cleanup" &&
                           !saw_combat_zh_punctuation_cleanup) {
                    if (value == "on") {
                        config.combat_zh_punctuation_cleanup_enabled_ = true;
                    } else if (value == "off") {
                        config.combat_zh_punctuation_cleanup_enabled_ = false;
                    } else {
                        return {ConfigLoadStatus::invalid, std::nullopt};
                    }
                    saw_combat_zh_punctuation_cleanup = true;
                } else if (key == "dynamic_sentence_layout" &&
                           !saw_dynamic_sentence_layout) {
                    if (value == "on") {
                        config.dynamic_sentence_layout_enabled_ = true;
                    } else if (value == "off") {
                        config.dynamic_sentence_layout_enabled_ = false;
                    } else {
                        return {ConfigLoadStatus::invalid, std::nullopt};
                    }
                    saw_dynamic_sentence_layout = true;
                } else if (key == "branch_flush_record" && !saw_branch_flush_record) {
                    if (value != "on" && value != "off")
                        return {ConfigLoadStatus::invalid, std::nullopt};
                    config.branch_flush_record_enabled_ = value == "on";
                    saw_branch_flush_record = true;
                } else if (key == "ui_text_localization" && !saw_ui_text_localization) {
                    if (value != "on" && value != "off")
                        return {ConfigLoadStatus::invalid, std::nullopt};
                    config.ui_text_localization_enabled_ = value == "on";
                    saw_ui_text_localization = true;
                } else if (key == "ui_text_capture" && !saw_ui_text_capture) {
                    if (value != "on" && value != "off")
                        return {ConfigLoadStatus::invalid, std::nullopt};
                    config.ui_text_capture_enabled_ = value == "on";
                    saw_ui_text_capture = true;
                } else if (key == "font_rendering" && !saw_font_rendering) {
                    if (value != "auto" && value != "bitmap")
                        return {ConfigLoadStatus::invalid, std::nullopt};
                    prefer_distance_fonts = value == "auto";
                    saw_font_rendering = true;
                } else if (key == "body_italic_style" && !saw_body_italic_style) {
                    if (value.size() == sizeof("bold_italic") - 1 &&
                        _strnicmp(value.data(), "bold_italic", value.size()) == 0) {
                        config.body_italic_style_ = BodyItalicStyle::bold_italic;
                    } else if (value.size() == sizeof("italic") - 1 &&
                               _strnicmp(value.data(), "italic", value.size()) == 0) {
                        config.body_italic_style_ = BodyItalicStyle::italic;
                    }
                    saw_body_italic_style = true;
                } else if (key == "font_scale" && !saw_font_scale) {
                    float scale{};
                    const auto parsed = std::from_chars(value.data(), value.data() + value.size(), scale);
                    if (parsed.ec == std::errc{} && parsed.ptr == value.data() + value.size() &&
                        std::isfinite(scale) && scale >= 0.5f && scale <= 2.0f) {
                        config.font_scale_ = scale;
                    }
                    saw_font_scale = true;
                } else if (key == "map_label_scale" && !saw_map_label_scale) {
                    float scale{};
                    const auto parsed = std::from_chars(value.data(), value.data() + value.size(), scale);
                    if (parsed.ec == std::errc{} && parsed.ptr == value.data() + value.size() &&
                        std::isfinite(scale) && scale >= 0.5f && scale <= 3.0f) {
                        config.map_label_scale_ = scale;
                    }
                    saw_map_label_scale = true;
                } else if (key == "max_resource_bytes" && !saw_max_resource_bytes) {
                    if (!parse_size(value, config.max_resource_bytes_)) {
                        return {ConfigLoadStatus::invalid, std::nullopt};
                    }
                    saw_max_resource_bytes = true;
                } else {
                    return {ConfigLoadStatus::invalid, std::nullopt};
                }
            } else if (section == Section::fonts) {
                if (!is_resource_name(key) || !is_resource_name(value)) {
                    return {ConfigLoadStatus::invalid, std::nullopt};
                }
                for (const auto& existing : config.mappings_) {
                    if (existing.original_name == key || existing.replacement_name == value) {
                        return {ConfigLoadStatus::invalid, std::nullopt};
                    }
                }
                FontMapping mapping;
                mapping.original_name = key;
                mapping.replacement_name = value;
                config.mappings_.push_back(std::move(mapping));
            } else if (section == Section::vector_fonts) {
                const auto index = vector_font_profile_index(key);
                if (index == vector_font_profiles.size() || saw_vector_font_binding[index]) {
                    return {ConfigLoadStatus::invalid, std::nullopt};
                }
                saw_vector_font_binding[index] = true;
                if (!value.empty()) {
                    auto binding = parse_vector_font_binding(value);
                    if (!binding) return {ConfigLoadStatus::invalid, std::nullopt};
                    config.vector_font_bindings_[index] = std::move(binding);
                }
            } else if (section == Section::diagnostics) {
                DiagnosticReplacement diagnostic;
                const bool persistent = key == "replace_matching_runs";
                const bool valid = key == "replace_next_run"
                    ? parse_diagnostic_replacement(value, diagnostic)
                    : key == "replace_next_range"
                        ? parse_diagnostic_range(value, diagnostic)
                        : persistent &&
                            parse_diagnostic_phrase(value, diagnostic);
                if (!valid || (!persistent && saw_diagnostic_entry)) {
                    return {ConfigLoadStatus::invalid, std::nullopt};
                }
                if (persistent) {
                    for (const auto& existing : config.diagnostic_replacements_) {
                        if (existing.phrase.empty() ||
                            existing.original_name == diagnostic.original_name) {
                            return {ConfigLoadStatus::invalid, std::nullopt};
                        }
                    }
                } else if (!config.diagnostic_replacements_.empty()) {
                    return {ConfigLoadStatus::invalid, std::nullopt};
                }
                if (!saw_diagnostic_entry) {
                    config.diagnostic_replacement_ = diagnostic;
                }
                config.diagnostic_replacements_.push_back(std::move(diagnostic));
                saw_diagnostic_entry = true;
            } else if (section == Section::spirit_names) {
                if (!is_spirit_identifier(key) || !is_utf8_chinese_name(value)) {
                    return {ConfigLoadStatus::invalid, std::nullopt};
                }
                for (const auto& existing : config.spirit_names_) {
                    if (existing.original_name == key) {
                        return {ConfigLoadStatus::invalid, std::nullopt};
                    }
                }
                config.spirit_names_.push_back({std::string(key), std::string(value)});
            } else {
                return {ConfigLoadStatus::invalid, std::nullopt};
            }
        }
        if (!input.eof() || !saw_general || !saw_fonts || !saw_font_root || !saw_max_resource_bytes) {
            return {ConfigLoadStatus::invalid, std::nullopt};
        }
        if (saw_diagnostics != saw_diagnostic_entry) {
            return {ConfigLoadStatus::invalid, std::nullopt};
        }
        if (saw_spirit_names && config.spirit_names_.empty()) {
            return {ConfigLoadStatus::invalid, std::nullopt};
        }
        for (const auto& diagnostic : config.diagnostic_replacements_) {
            if (!config.mapping_for(diagnostic.original_name)) {
                return {ConfigLoadStatus::invalid, std::nullopt};
            }
        }

        config.font_root_ = std::filesystem::weakly_canonical(canonical_dll_directory / relative_font_root, error);
        if (error || !is_contained(canonical_dll_directory, config.font_root_)) {
            return {ConfigLoadStatus::invalid, std::nullopt};
        }
        if (saw_spellbook_root) {
            if (!is_non_reparse_directory_path(canonical_dll_directory,
                                               relative_spellbook_root)) {
                return {ConfigLoadStatus::invalid, std::nullopt};
            }
            const auto spellbook_root = std::filesystem::weakly_canonical(
                canonical_dll_directory / relative_spellbook_root, error);
            if (error || !is_contained(canonical_dll_directory, spellbook_root)) {
                return {ConfigLoadStatus::invalid, std::nullopt};
            }
            config.spellbook_root_ = spellbook_root;
        }
        if (!relative_ui_textures_root.empty()) {
            if (!is_non_reparse_directory_path(canonical_dll_directory,
                                               relative_ui_textures_root)) {
                return {ConfigLoadStatus::invalid, std::nullopt};
            }
            const auto ui_textures_root = std::filesystem::weakly_canonical(
                canonical_dll_directory / relative_ui_textures_root, error);
            if (error || !is_contained(canonical_dll_directory, ui_textures_root)) {
                return {ConfigLoadStatus::invalid, std::nullopt};
            }
            config.ui_textures_root_ = ui_textures_root;
        }
        if (saw_locale_root) {
            const auto locale_root = std::filesystem::weakly_canonical(
                canonical_dll_directory / relative_locale_root, error);
            if (error || !is_contained(canonical_dll_directory, locale_root)) {
                return {ConfigLoadStatus::invalid, std::nullopt};
            }
            config.locale_root_ = locale_root;
            config.locale_ = locale_config;
        } else if (saw_locale_initial || saw_locale_toggle) {
            return {ConfigLoadStatus::invalid, std::nullopt};
        }
        const auto distance_root = config.font_root_ / "distance";
        std::filesystem::path canonical_distance_root;
        for (auto& mapping : config.mappings_) {
            const auto* selected_root = &config.font_root_;
            const auto font_name = mapping.replacement_name + ".font";
            const auto atlas_name = mapping.replacement_name + ".ktx";
            if (prefer_distance_fonts) {
                const bool has_font = std::filesystem::is_regular_file(
                    distance_root / font_name, error);
                error.clear();
                const bool has_atlas = std::filesystem::is_regular_file(
                    distance_root / atlas_name, error);
                error.clear();
                if (has_font && has_atlas) {
                    if (canonical_distance_root.empty()) {
                        canonical_distance_root = std::filesystem::weakly_canonical(distance_root, error);
                        if (error) return {ConfigLoadStatus::invalid, std::nullopt};
                    }
                    selected_root = &canonical_distance_root;
                }
            }
            mapping.font_path = std::filesystem::weakly_canonical(*selected_root / font_name, error);
            if (error || !is_contained(config.font_root_, mapping.font_path)) {
                return {ConfigLoadStatus::invalid, std::nullopt};
            }
            mapping.atlas_path = std::filesystem::weakly_canonical(*selected_root / atlas_name, error);
            if (error || !is_contained(config.font_root_, mapping.atlas_path)) {
                return {ConfigLoadStatus::invalid, std::nullopt};
            }
        }
#if SFH_DEVELOPER_RULES
        PunctuationRules developer_rules = compiled_punctuation_rules();
        (void)load_developer_punctuation_rules(canonical_dll_directory, raw_config, user_main_config, developer_rules);
        config.developer_punctuation_rules_ = std::move(developer_rules);
#endif
        return {ConfigLoadStatus::loaded, std::move(config)};
    } catch (...) {
        return {ConfigLoadStatus::invalid, std::nullopt};
    }
}
}

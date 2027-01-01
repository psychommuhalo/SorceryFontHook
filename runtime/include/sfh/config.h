#pragma once
#include <Windows.h>

namespace sfh::detail {
inline constexpr DWORD main_ini_limit = 65536;

// Both DLL entry points run before bootstrap. The version proxy links without a CRT.
inline bool is_high_dpi_enabled(const wchar_t* hook_path) noexcept {
    // Process attach is serialized. Keep large buffers off the loader stack.
    constexpr DWORD path_capacity = 32768;
    static wchar_t path[path_capacity];
    static char bytes[main_ini_limit];
    DWORD directory = 0;
    for (DWORD i = 0; hook_path[i]; ++i) {
        if (i >= path_capacity) return true;
        path[i] = hook_path[i];
        if (path[i] == L'\\' || path[i] == L'/') directory = i + 1;
    }
    if (!directory) return true;

    constexpr const wchar_t* files[] = {LR"(mods\SorceryFontHook.ini)", LR"(defaults\mods\SorceryFontHook.ini)"};
    DWORD count = 0;
    for (const auto* file : files) {
        DWORD length = directory;
        while (*file && length < path_capacity) path[length++] = *file++;
        if (length == path_capacity) return true;
        path[length] = 0;
        const auto handle = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (handle == INVALID_HANDLE_VALUE) {
            const auto error = GetLastError();
            if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) continue;
            return true;
        }
        LARGE_INTEGER size;
        const bool read = GetFileSizeEx(handle, &size) && size.QuadPart <= main_ini_limit &&
                          ReadFile(handle, bytes, main_ini_limit, &count, nullptr);
        CloseHandle(handle);
        if (!read) return true;
        break;
    }

    const char* cursor = bytes;
    const char* const end = bytes + count;
    if (count >= 3 && bytes[0] == '\xEF' && bytes[1] == '\xBB' && bytes[2] == '\xBF') cursor += 3;
    bool general = false;
    bool disabled = false;
    while (cursor < end) {
        const char* line = cursor;
        while (cursor < end && *cursor != '\n' && *cursor != '\r') ++cursor;
        const char* const last = cursor;
        if (cursor < end) ++cursor;

        const auto skip_space = [&] {
            while (line < last && (*line == ' ' || *line == '\t')) ++line;
        };
        const auto take = [&](const char* token) {
            const char* next = line;
            while (*token) {
                if (next == last) return false;
                const char c = *next++;
                if ((c >= 'A' && c <= 'Z' ? c + ('a' - 'A') : c) != *token++) return false;
            }
            line = next;
            skip_space();
            return true;
        };
        skip_space();
        if (line < last && *line == '[') {
            general = take("[") && take("general") && take("]") && line == last;
        } else if (general && take("high_dpi") && take("=")) {
            if (disabled || !(take("off") || take("false") || take("0")) || line != last) return true;
            disabled = true;
        }
    }
    return !disabled;
}
}
#ifndef SFH_DPI_CONFIG_ONLY
#include "sfh/dynamic_font_atlas.h"
#include "sfh/locale.h"
#include "sfh/log.h"
#include "sfh/typography_engine.h"
#include "sfh/vector_font_binding.h"
#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace sfh {
enum class ConfigLoadStatus {
    loaded,
    missing,
    invalid,
};

struct ConfigLoadResult;

enum class BodyItalicStyle { bold, bold_italic, italic };

struct FontMapping {
    std::string original_name;
    std::string replacement_name;
};

struct SpiritNameMapping {
    std::string original_name;
    std::string display_name;
};

struct PunctuationReplacement {
    std::u16string from;
    std::u16string to;
};

struct PunctuationRules {
    bool enabled{true};
    std::uint32_t max_passes{64};
    bool cjk_only{true};
    bool ignore_spaces_between{true};
    bool repeat_until_stable{true};
    bool remove_cjk_interword_spaces{true};
    std::vector<PunctuationReplacement> replacements;
    std::string_view combat_pronouns_tsv{};
};

PunctuationRules compiled_punctuation_rules();

class Config {
public:
    const FontMapping* mapping_for(std::string_view original_name) const noexcept;
    std::span<const FontMapping> mappings() const noexcept;
    const VectorFontBinding* vector_font_binding_for(std::string_view profile) const noexcept;
    const std::string* spirit_name_for(std::string_view original_name) const noexcept;
    std::span<const SpiritNameMapping> spirit_names() const noexcept;
    const std::optional<std::filesystem::path>& locale_root() const noexcept;
    void use_packed_locale() noexcept { locale_root_.reset(); }
    LogSeverity log_level() const noexcept { return log_level_; }
    const std::optional<std::filesystem::path>& ui_textures_root() const noexcept;
    const std::optional<LocaleConfig>& locale() const noexcept;
    bool combat_zh_punctuation_cleanup_enabled() const noexcept;
    bool ui_text_localization_enabled() const noexcept;
    bool ui_text_capture_enabled() const noexcept;
    bool high_dpi() const noexcept { return high_dpi_; }
    FontSubpixel font_subpixel() const noexcept { return font_subpixel_; }
    BodyItalicStyle body_italic_style() const noexcept;
    float font_scale() const noexcept;
    float map_label_scale() const noexcept;
    KinsokuMode kinsoku_mode() const noexcept;
    TypographyMode typography_mode() const noexcept;
    bool cjk_latin_spacing() const noexcept;
    const PunctuationRules& developer_punctuation_rules() const noexcept;

private:
    LogSeverity log_level_{LogSeverity::warning};
    std::optional<std::filesystem::path> ui_textures_root_;
    std::optional<std::filesystem::path> locale_root_;
    std::optional<LocaleConfig> locale_;
    bool combat_zh_punctuation_cleanup_enabled_{true};
    bool ui_text_localization_enabled_{true};
    bool ui_text_capture_enabled_{};
    bool high_dpi_{true};
    FontSubpixel font_subpixel_{};
    BodyItalicStyle body_italic_style_{BodyItalicStyle::bold};
    float font_scale_{1.0f};
    float map_label_scale_{1.0f};
    KinsokuMode kinsoku_mode_{KinsokuMode::strict};
    TypographyMode typography_mode_{TypographyMode::standard};
    bool cjk_latin_spacing_{true};
    PunctuationRules developer_punctuation_rules_{};
    std::uint64_t max_resource_bytes_{};
    std::vector<FontMapping> mappings_;
    std::array<std::optional<VectorFontBinding>, vector_font_profiles.size()> vector_font_bindings_;
    std::vector<SpiritNameMapping> spirit_names_;

    friend ConfigLoadResult load_config(const std::filesystem::path& dll_directory) noexcept;
    friend class ExternalResourceStore;
};

struct ConfigLoadResult {
    ConfigLoadStatus status{ConfigLoadStatus::invalid};
    std::optional<Config> config;
};

ConfigLoadResult load_config(const std::filesystem::path& dll_directory) noexcept;
}
#endif

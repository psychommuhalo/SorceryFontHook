#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include "sfh/locale.h"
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

inline constexpr std::string_view vector_font_section = "[vector_fonts]";
inline constexpr std::array<std::string_view, 9> vector_font_profiles = {
    "Baskerville", "Baskerville-Bold", "Baskerville-BoldItalic", "Baskerville-Italic",
    "Helvetica", "Helvetica-Bold", "Helvetica-Oblique", "Journal", "ShangriLaNF",
};

enum class VectorFontSource { bare, system, file };

struct VectorFontBinding {
    VectorFontSource source{VectorFontSource::bare};
    std::string value;
    std::uint32_t face_index{};
};

std::size_t vector_font_profile_index(std::string_view profile) noexcept;
std::optional<VectorFontBinding> parse_vector_font_binding(std::string_view text);

struct FontMapping {
    std::string original_name;
    std::string replacement_name;
    std::filesystem::path font_path;
    std::filesystem::path atlas_path;
};

struct DiagnosticReplacement {
    std::string original_name;
    std::uint16_t codepoint{};
    std::uint32_t distinct_count{1};
    std::uint32_t repetitions{1};
    std::vector<std::uint16_t> phrase;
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
};

PunctuationRules compiled_punctuation_rules();

class Config {
public:
    const FontMapping* mapping_for(std::string_view original_name) const noexcept;
    std::span<const FontMapping> mappings() const noexcept;
    const VectorFontBinding* vector_font_binding_for(std::string_view profile) const noexcept;
    const std::optional<DiagnosticReplacement>& diagnostic_replacement() const noexcept;
    const DiagnosticReplacement* diagnostic_replacement_for(
        std::string_view original_name) const noexcept;
    const std::string* spirit_name_for(std::string_view original_name) const noexcept;
    std::span<const SpiritNameMapping> spirit_names() const noexcept;
    const std::optional<std::filesystem::path>& locale_root() const noexcept;
    const std::optional<std::filesystem::path>& ui_textures_root() const noexcept;
    const std::optional<LocaleConfig>& locale() const noexcept;
    bool combat_zh_punctuation_cleanup_enabled() const noexcept;
    bool dynamic_sentence_layout_enabled() const noexcept;
    bool branch_flush_record_enabled() const noexcept;
    bool ui_text_localization_enabled() const noexcept;
    bool ui_text_capture_enabled() const noexcept;
    BodyItalicStyle body_italic_style() const noexcept;
    float font_scale() const noexcept;
    float map_label_scale() const noexcept;
    const PunctuationRules& developer_punctuation_rules() const noexcept;

private:
    std::filesystem::path font_root_;
    std::optional<std::filesystem::path> spellbook_root_;
    std::optional<std::filesystem::path> ui_textures_root_;
    std::optional<std::filesystem::path> locale_root_;
    std::optional<LocaleConfig> locale_;
    bool combat_zh_punctuation_cleanup_enabled_{};
    bool dynamic_sentence_layout_enabled_{};
    bool branch_flush_record_enabled_{};
    bool ui_text_localization_enabled_{true};
    bool ui_text_capture_enabled_{};
    BodyItalicStyle body_italic_style_{BodyItalicStyle::bold};
    float font_scale_{1.0f};
    float map_label_scale_{1.0f};
    PunctuationRules developer_punctuation_rules_{};
    std::uint64_t max_resource_bytes_{};
    std::vector<FontMapping> mappings_;
    std::array<std::optional<VectorFontBinding>, vector_font_profiles.size()> vector_font_bindings_;
    std::optional<DiagnosticReplacement> diagnostic_replacement_;
    std::vector<DiagnosticReplacement> diagnostic_replacements_;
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

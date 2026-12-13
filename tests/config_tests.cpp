#include "sfh/config.h"
#include "sfh/external_resource_store.h"
#include "sfh/manager_settings.h"
#include "sfh/punctuation_hook.h"
#include "test_framework.h"
#include <Windows.h>
#include <array>
#include <chrono>
#include <cstddef>
#include <condition_variable>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace {
class TempDirectory {
public:
    TempDirectory() {
        std::array<wchar_t, MAX_PATH> temp_path{};
        std::array<wchar_t, MAX_PATH> temp_name{};
        SFH_REQUIRE(GetTempPathW(static_cast<DWORD>(temp_path.size()), temp_path.data()) != 0);
        SFH_REQUIRE(GetTempFileNameW(temp_path.data(), L"sfh", 0, temp_name.data()) != 0);
        std::error_code error;
        SFH_REQUIRE(std::filesystem::remove(temp_name.data(), error));
        SFH_REQUIRE(!error);
        SFH_REQUIRE(std::filesystem::create_directory(temp_name.data(), error));
        SFH_REQUIRE(!error);
        path_ = temp_name.data();
    }

    ~TempDirectory() {
        std::error_code error;
        std::filesystem::remove_all(path_, error);
    }

    const std::filesystem::path& path() const noexcept { return path_; }

private:
    std::filesystem::path path_;
};

constexpr std::string_view valid_ini =
    "[general]\n"
    "font_root=mods/fonts\n"
    "max_resource_bytes=67108864\n"
    "\n"
    "[fonts]\n"
    "Baskerville=zh_Baskerville\n"
    "Journal=zh_Journal\n";

void write_file(const std::filesystem::path& path, std::string_view contents) {
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    SFH_REQUIRE(output.good());
    output.write(contents.data(), static_cast<std::streamsize>(contents.size()));
    SFH_REQUIRE(output.good());
}

std::filesystem::path prepare_root(TempDirectory& temp) {
    std::error_code error;
    SFH_REQUIRE(std::filesystem::create_directories(temp.path() / L"mods" / L"fonts", error));
    SFH_REQUIRE(!error);
    return temp.path();
}

void write_config(const std::filesystem::path& root, std::string_view contents) {
    write_file(root / L"mods" / L"SorceryFontHook.ini", contents);
}

std::string with_diagnostics(std::string_view diagnostics) {
    return std::string(valid_ini) + "\n[diagnostics]\n" + std::string(diagnostics);
}

std::string with_spirit_names(std::string_view spirit_names) {
    return std::string(valid_ini) + "\n[spirit_names]\n" + std::string(spirit_names);
}

std::string with_combat_punctuation_cleanup(std::string_view value) {
    return "[general]\nfont_root=mods/fonts\ncombat_zh_punctuation_cleanup=" +
        std::string(value) + "\nmax_resource_bytes=67108864\n\n[fonts]\n"
        "Baskerville=zh_Baskerville\nJournal=zh_Journal\n";
}

std::string with_dynamic_sentence_layout(std::string_view value) {
    return "[general]\nfont_root=mods/fonts\ndynamic_sentence_layout=" +
        std::string(value) + "\nmax_resource_bytes=67108864\n\n[fonts]\n"
        "Baskerville=zh_Baskerville\nJournal=zh_Journal\n";
}

std::string with_release_chinese_features() {
    return "[general]\nfont_root=mods/fonts\n"
           "locale_root=Localization\n"
           "combat_zh_punctuation_cleanup=on\n"
           "dynamic_sentence_layout=on\n"
           "max_resource_bytes=67108864\n\n[fonts]\n"
           "Baskerville=zh_Baskerville\n"
           "Journal=zh_Journal\n";
}
}

SFH_TEST(config_load_outcomes_are_distinct) {
    TempDirectory temp;
    const auto root = prepare_root(temp);

    const auto missing = sfh::load_config(root);
    SFH_REQUIRE(missing.status == sfh::ConfigLoadStatus::missing);
    SFH_REQUIRE(!missing.config.has_value());

    const auto invalid_path = sfh::load_config(root / L"missing-directory");
    SFH_REQUIRE(invalid_path.status == sfh::ConfigLoadStatus::invalid);
    SFH_REQUIRE(!invalid_path.config.has_value());

    write_config(root, valid_ini);
    const auto loaded = sfh::load_config(root);
    SFH_REQUIRE(loaded.status == sfh::ConfigLoadStatus::loaded);
    SFH_REQUIRE(loaded.config.has_value());

    write_config(root, "invalid syntax");
    const auto invalid = sfh::load_config(root);
    SFH_REQUIRE(invalid.status == sfh::ConfigLoadStatus::invalid);
    SFH_REQUIRE(!invalid.config.has_value());

    write_config(root, valid_ini);
    const auto config_path = root / L"mods" / L"SorceryFontHook.ini";
    const HANDLE locked_file = CreateFileW(
        config_path.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    SFH_REQUIRE(locked_file != INVALID_HANDLE_VALUE);
    const auto unreadable = sfh::load_config(root);
    SFH_REQUIRE(unreadable.status == sfh::ConfigLoadStatus::invalid);
    SFH_REQUIRE(!unreadable.config.has_value());
    SFH_REQUIRE(CloseHandle(locked_file) != 0);
}

SFH_TEST(config_vector_font_bindings_round_trip_through_manager) {
    namespace fs = std::filesystem;
    using namespace sfh::launcher;
    TempDirectory temp;
    const auto hook = temp.path() / L"SorceryFontHook";
    SFH_REQUIRE(fs::create_directories(hook / L"mods" / L"fonts"));
    const auto player = hook / L"mods" / L"SorceryFontHook.ini";
    const auto read_player = [&] {
        std::ifstream file(player, std::ios::binary);
        SFH_REQUIRE(file.good());
        return std::string(std::istreambuf_iterator<char>(file), {});
    };
    constexpr std::string_view original_font_settings =
        "; 保留已有字体配置\n[fonts]\nBaskerville=zh_Baskerville\nJournal=zh_Journal\n";
    const std::string ini = "\xEF\xBB\xBF"
        "[general]\nfont_root=mods/fonts\nmax_resource_bytes=67108864\n"
        "font_scale=1.15\nmap_label_scale=1.5\nkinsoku_mode=strict\ntypography_mode=standard\n"
        "[language]\nshow_selector=off\nprofile=zh-CN\nselector_default=zh-CN\n" +
        std::string(original_font_settings);
    write_config(hook, ini);

    const auto game_root = temp.path().wstring();
    ManagerSettings settings;
    std::wstring error;
    SFH_REQUIRE(load_manager_settings(game_root, settings, error));
    auto loaded = sfh::load_config(hook);
    SFH_REQUIRE(loaded.config.has_value());
    for (std::size_t index = 0; index < sfh::vector_font_profiles.size(); ++index) {
        SFH_REQUIRE(settings.vector_font_bindings[index].empty());
        SFH_REQUIRE(!loaded.config->vector_font_binding_for(sfh::vector_font_profiles[index]));
    }
    SFH_REQUIRE(save_manager_settings(game_root, settings, error));
    SFH_REQUIRE(read_player() == ini);

    settings.vector_font_bindings = {
        L"system:思源宋体", L"file:C:\\字体\\书=楷.ttc#2", L"Bare Font#3", L"file:fonts/Book.otf",
        L"system:Helvetica#1", L"Helvetica Bold", L"system:Helvetica Oblique",
        L"C:\\Fonts\\Journal.ttc#0", L"Shangri La",
    };
    SFH_REQUIRE(save_manager_settings(game_root, settings, error));
    const auto saved = read_player();
    SFH_REQUIRE(saved.starts_with(ini));
    SFH_REQUIRE(saved.find("[vector_fonts]\nBaskerville=system:思源宋体\n"
                          "Baskerville-Bold=file:C:\\字体\\书=楷.ttc#2\n") != saved.npos);
    ManagerSettings reloaded;
    SFH_REQUIRE(load_manager_settings(game_root, reloaded, error));
    SFH_REQUIRE(reloaded.vector_font_bindings == settings.vector_font_bindings);
    SFH_REQUIRE(reloaded.map_label_scale == 1.5f);

    auto snippet = format_manager_settings_snippet(settings);
    ManagerSettings parsed;
    SFH_REQUIRE(parse_manager_settings_snippet(snippet, parsed, error));
    SFH_REQUIRE(parsed.vector_font_bindings == settings.vector_font_bindings);
    SFH_REQUIRE(!parse_manager_settings_snippet(
        "[vector_fonts]\nBaskerville=\nJournal=file:fonts/bad.ttc#-1\n", parsed, error));
    SFH_REQUIRE(parsed.vector_font_bindings == settings.vector_font_bindings);

    loaded = sfh::load_config(hook);
    SFH_REQUIRE(loaded.config.has_value());
    struct ExpectedBinding { sfh::VectorFontSource source; std::string_view value; std::uint32_t index; };
    using Source = sfh::VectorFontSource;
    const std::array<ExpectedBinding, sfh::vector_font_profiles.size()> expected = {{
        {Source::system, "思源宋体", 0}, {Source::file, "C:\\字体\\书=楷.ttc", 2}, {Source::bare, "Bare Font", 3},
        {Source::file, "fonts/Book.otf", 0}, {Source::system, "Helvetica", 1}, {Source::bare, "Helvetica Bold", 0},
        {Source::system, "Helvetica Oblique", 0}, {Source::bare, "C:\\Fonts\\Journal.ttc", 0},
        {Source::bare, "Shangri La", 0},
    }};
    for (std::size_t index = 0; index < expected.size(); ++index) {
        const auto* binding = loaded.config->vector_font_binding_for(sfh::vector_font_profiles[index]);
        SFH_REQUIRE(binding && binding->source == expected[index].source);
        SFH_REQUIRE(binding->value == expected[index].value && binding->face_index == expected[index].index);
    }
    SFH_REQUIRE(!loaded.config->vector_font_binding_for("Unknown"));

    reloaded.font_scale = 1.25f;
    reloaded.vector_font_bindings[0] = L"file:bad.ttc#4294967296";
    SFH_REQUIRE(!save_manager_settings(game_root, reloaded, error));
    SFH_REQUIRE(!error.empty() && read_player() == saved);

    reloaded.vector_font_bindings[0].clear();
    SFH_REQUIRE(save_manager_settings(game_root, reloaded, error));
    SFH_REQUIRE(read_player().find("Baskerville=\nBaskerville-Bold=") != saved.npos);
    loaded = sfh::load_config(hook);
    SFH_REQUIRE(loaded.config && loaded.config->font_scale() == 1.25f);
    SFH_REQUIRE(!loaded.config->vector_font_binding_for("Baskerville"));
    SFH_REQUIRE(loaded.config->vector_font_binding_for("Baskerville-Bold"));
}

SFH_TEST(config_vector_font_bindings_reject_invalid_entries) {
    TempDirectory temp;
    const auto root = prepare_root(temp);
    for (const auto entry : {"Baskerville=file:#2\n", "Baskerville=system:Book#\n",
                             "Baskerville=Book#-1\n", "Baskerville=Book#4294967296\n",
                             "NotAProfile=Book\n", "Journal=\nJournal=Book\n",
                             "Journal=Book\n[vector_fonts]\nBaskerville=Book\n"}) {
        write_config(root, std::string(valid_ini) + "[vector_fonts]\n" + entry);
        SFH_REQUIRE(sfh::load_config(root).status == sfh::ConfigLoadStatus::invalid);
    }
}

SFH_TEST(config_absent_mods_directory_is_missing) {
    TempDirectory temp;
    const auto loaded = sfh::load_config(temp.path());
    SFH_REQUIRE(loaded.status == sfh::ConfigLoadStatus::missing);
    SFH_REQUIRE(!loaded.config.has_value());
}

SFH_TEST(config_player_font_scale_does_not_disable_font_loading) {
    TempDirectory temp;
    const auto root = prepare_root(temp);
    for (const auto value : {"1.25", "0.5", "2.0", "nan", "0", "-1", "3", "oops"}) {
        auto ini = std::string(valid_ini);
        ini.insert(ini.find("font_root="), std::string("font_scale=") + value + "\n");
        write_config(root, ini);
        const auto loaded = sfh::load_config(root);
        SFH_REQUIRE(loaded.status == sfh::ConfigLoadStatus::loaded);
        SFH_REQUIRE(loaded.config->mapping_for("Baskerville") != nullptr);
        const auto expected = std::string_view(value) == "1.25" ? 1.25f :
            std::string_view(value) == "0.5" ? 0.5f :
            std::string_view(value) == "2.0" ? 2.0f : 1.0f;
        SFH_REQUIRE(loaded.config->font_scale() == expected);
    }
    write_config(root, valid_ini);
    SFH_REQUIRE(sfh::load_config(root).config->font_scale() == 1.0f);
}

SFH_TEST(config_packaged_defaults_are_fallbacks_and_user_files_win) {
    TempDirectory temp;
    const auto& root = temp.path();
    std::error_code error;
    SFH_REQUIRE(std::filesystem::create_directories(root / L"defaults" / L"mods", error));
    SFH_REQUIRE(!error);
    write_file(root / L"defaults" / L"mods" / L"SorceryFontHook.ini",
               with_dynamic_sentence_layout("on") +
               "\n[punctuation]\nenabled=on\nmax_passes=9\ncjk_only=on\n"
               "ignore_spaces_between=on\nrepeat_until_stable=on\n\n"
               "[punctuation_replace]\n.,=\xEF\xBC\x8C\n");

    auto loaded = sfh::load_config(root);
    SFH_REQUIRE(loaded.status == sfh::ConfigLoadStatus::loaded);
    SFH_REQUIRE(loaded.config.has_value());
    SFH_REQUIRE(loaded.config->dynamic_sentence_layout_enabled());
    SFH_REQUIRE(loaded.config->developer_punctuation_rules().max_passes == 9);

    SFH_REQUIRE(std::filesystem::create_directory(root / L"mods"));
    write_config(root, valid_ini);
    loaded = sfh::load_config(root);
    SFH_REQUIRE(loaded.status == sfh::ConfigLoadStatus::loaded);
    SFH_REQUIRE(loaded.config.has_value());
    SFH_REQUIRE(!loaded.config->dynamic_sentence_layout_enabled());
    SFH_REQUIRE(loaded.config->developer_punctuation_rules().max_passes == 64);

    write_config(root, "[invalid]");
    SFH_REQUIRE(sfh::load_config(root).status == sfh::ConfigLoadStatus::invalid);
}

SFH_TEST(config_existing_dangling_ini_is_invalid) {
    TempDirectory temp;
    const auto root = prepare_root(temp);
    const auto config_path = root / L"mods" / L"SorceryFontHook.ini";

    std::error_code error;
    std::filesystem::create_symlink(root / L"mods" / L"missing.ini", config_path, error);
    SFH_REQUIRE(!error);
    SFH_REQUIRE(std::filesystem::is_symlink(std::filesystem::symlink_status(config_path, error)));
    SFH_REQUIRE(!error);
    SFH_REQUIRE(!std::filesystem::exists(config_path, error));
    SFH_REQUIRE(!error);

    const auto loaded = sfh::load_config(root);
    SFH_REQUIRE(loaded.status == sfh::ConfigLoadStatus::invalid);
    SFH_REQUIRE(!loaded.config.has_value());
}

SFH_TEST(config_non_directory_mods_path_is_invalid) {
    TempDirectory temp;
    write_file(temp.path() / L"mods", "not a directory");

    const auto loaded = sfh::load_config(temp.path());
    SFH_REQUIRE(loaded.status == sfh::ConfigLoadStatus::invalid);
    SFH_REQUIRE(!loaded.config.has_value());
}

SFH_TEST(config_loads_strict_dll_relative_font_mappings) {
    TempDirectory temp;
    const auto root = prepare_root(temp);
    write_config(root, "  # comment\r\n; comment\r\n\r\n" + std::string(valid_ini));

    const auto loaded = sfh::load_config(root);
    SFH_REQUIRE(loaded.status == sfh::ConfigLoadStatus::loaded);
    SFH_REQUIRE(loaded.config.has_value());
    const auto* mapping = loaded.config->mapping_for("Baskerville");
    SFH_REQUIRE(mapping != nullptr);
    SFH_REQUIRE(mapping->replacement_name == "zh_Baskerville");

    std::error_code error;
    const auto canonical_root = std::filesystem::weakly_canonical(root / L"mods" / L"fonts", error);
    SFH_REQUIRE(!error);
    SFH_REQUIRE(mapping->font_path == canonical_root / L"zh_Baskerville.font");
    SFH_REQUIRE(mapping->atlas_path == canonical_root / L"zh_Baskerville.ktx");
    SFH_REQUIRE(loaded.config->mapping_for("baskerville") == nullptr);
    SFH_REQUIRE(loaded.config->mappings().size() == 2);
    SFH_REQUIRE(loaded.config->mappings()[0].original_name == "Baskerville");
}

SFH_TEST(config_body_italic_style_defaults_to_bold_and_accepts_mixed_case) {
    using sfh::BodyItalicStyle;
    TempDirectory temp;
    const auto root = prepare_root(temp);

    write_config(root, valid_ini);
    const auto defaults = sfh::load_config(root);
    SFH_REQUIRE(defaults.config.has_value());
    SFH_REQUIRE(defaults.config->body_italic_style() == BodyItalicStyle::bold);

    for (const auto [value, expected] : std::array{
             std::pair{"BOLD", BodyItalicStyle::bold},
             std::pair{"BoLd_ItAlIc", BodyItalicStyle::bold_italic},
             std::pair{"ITALIC", BodyItalicStyle::italic},
             std::pair{"italics", BodyItalicStyle::bold},
             std::pair{"", BodyItalicStyle::bold},
         }) {
        write_config(root, std::string("[general]\nbody_italic_style=") + value +
            "\nfont_root=mods/fonts\nmax_resource_bytes=67108864\n[fonts]\n"
            "Baskerville=zh_Baskerville\n");
        const auto loaded = sfh::load_config(root);
        SFH_REQUIRE(loaded.status == sfh::ConfigLoadStatus::loaded);
        SFH_REQUIRE(loaded.config.has_value());
        SFH_REQUIRE(loaded.config->body_italic_style() == expected);
    }
}

SFH_TEST(config_combat_zh_punctuation_cleanup_is_strict_and_default_off) {
    TempDirectory temp;
    const auto root = prepare_root(temp);

    write_config(root, valid_ini);
    auto loaded = sfh::load_config(root);
    SFH_REQUIRE(loaded.status == sfh::ConfigLoadStatus::loaded);
    SFH_REQUIRE(loaded.config.has_value());
    SFH_REQUIRE(!loaded.config->combat_zh_punctuation_cleanup_enabled());

    for (const auto [value, expected] : std::array{
             std::pair{"on", true},
             std::pair{"off", false},
         }) {
        write_config(root, with_combat_punctuation_cleanup(value));
        loaded = sfh::load_config(root);
        SFH_REQUIRE(loaded.status == sfh::ConfigLoadStatus::loaded);
        SFH_REQUIRE(loaded.config.has_value());
        SFH_REQUIRE(loaded.config->combat_zh_punctuation_cleanup_enabled() == expected);
    }

    for (const auto value : {"ON", "On", "true", "1", "enabled"}) {
        write_config(root, with_combat_punctuation_cleanup(value));
        loaded = sfh::load_config(root);
        SFH_REQUIRE(loaded.status == sfh::ConfigLoadStatus::invalid);
        SFH_REQUIRE(!loaded.config.has_value());
    }

    write_config(root,
        "[general]\nfont_root=mods/fonts\ncombat_zh_punctuation_cleanup=on\n"
        "combat_zh_punctuation_cleanup=off\nmax_resource_bytes=67108864\n"
        "[fonts]\nBaskerville=zh_Baskerville\n");
    loaded = sfh::load_config(root);
    SFH_REQUIRE(loaded.status == sfh::ConfigLoadStatus::invalid);
    SFH_REQUIRE(!loaded.config.has_value());
}

SFH_TEST(config_dynamic_sentence_layout_is_strict_and_default_off) {
    TempDirectory temp;
    const auto root = prepare_root(temp);

    write_config(root, valid_ini);
    auto loaded = sfh::load_config(root);
    SFH_REQUIRE(loaded.status == sfh::ConfigLoadStatus::loaded);
    SFH_REQUIRE(loaded.config.has_value());
    SFH_REQUIRE(!loaded.config->dynamic_sentence_layout_enabled());

    for (const auto [value, expected] : std::array{
             std::pair{"on", true},
             std::pair{"off", false},
         }) {
        write_config(root, with_dynamic_sentence_layout(value));
        loaded = sfh::load_config(root);
        SFH_REQUIRE(loaded.status == sfh::ConfigLoadStatus::loaded);
        SFH_REQUIRE(loaded.config.has_value());
        SFH_REQUIRE(loaded.config->dynamic_sentence_layout_enabled() == expected);
    }

    for (const auto value : {"ON", "true", "1", "enabled"}) {
        write_config(root, with_dynamic_sentence_layout(value));
        loaded = sfh::load_config(root);
        SFH_REQUIRE(loaded.status == sfh::ConfigLoadStatus::invalid);
        SFH_REQUIRE(!loaded.config.has_value());
    }

    write_config(root,
        "[general]\nfont_root=mods/fonts\ndynamic_sentence_layout=on\n"
        "dynamic_sentence_layout=off\nmax_resource_bytes=67108864\n"
        "[fonts]\nBaskerville=zh_Baskerville\n");
    loaded = sfh::load_config(root);
    SFH_REQUIRE(loaded.status == sfh::ConfigLoadStatus::invalid);
    SFH_REQUIRE(!loaded.config.has_value());
}

SFH_TEST(config_release_chinese_features_coexist_with_explicit_font_mappings) {
    TempDirectory temp;
    const auto root = prepare_root(temp);
    std::error_code error;
    SFH_REQUIRE(std::filesystem::create_directory(root / L"Localization", error));
    SFH_REQUIRE(!error);
    write_config(root, with_release_chinese_features());

    const auto loaded = sfh::load_config(root);
    SFH_REQUIRE(loaded.status == sfh::ConfigLoadStatus::loaded);
    SFH_REQUIRE(loaded.config.has_value());
    SFH_REQUIRE(loaded.config->combat_zh_punctuation_cleanup_enabled());
    SFH_REQUIRE(loaded.config->dynamic_sentence_layout_enabled());
    SFH_REQUIRE(loaded.config->mapping_for("Baskerville") != nullptr);
    SFH_REQUIRE(loaded.config->mapping_for("Baskerville")->replacement_name == "zh_Baskerville");
    SFH_REQUIRE(loaded.config->mapping_for("Journal") != nullptr);
    SFH_REQUIRE(loaded.config->mapping_for("Journal")->replacement_name == "zh_Journal");
    SFH_REQUIRE(loaded.config->locale_root().has_value());
    SFH_REQUIRE(loaded.config->locale().has_value());
    const auto expected_locale_root = std::filesystem::weakly_canonical(
        root / L"Localization", error);
    SFH_REQUIRE(!error);
    SFH_REQUIRE(*loaded.config->locale_root() == expected_locale_root);
}

SFH_TEST(config_developer_punctuation_ini_is_strict_and_defaults_on_failure) {
    TempDirectory temp;
    const auto root = prepare_root(temp);
    write_config(root, valid_ini);
    auto loaded = sfh::load_config(root);
    SFH_REQUIRE(loaded.status == sfh::ConfigLoadStatus::loaded);
    SFH_REQUIRE(loaded.config.has_value());
    SFH_REQUIRE(!loaded.config->developer_punctuation_rules().replacements.empty());
    SFH_REQUIRE(loaded.config->developer_punctuation_rules().max_passes == 64);

    const auto write_rules = [&](std::string_view rules) {
        write_config(root, "\xEF\xBB\xBF" + std::string(valid_ini) + '\n' + std::string(rules));
    };
    write_rules(
        "# \xE4\xB8\xAD\xE6\x96\x87\xE6\xB3\xA8\xE9\x87\x8A\n"
        "[punctuation]\n"
        "// \xE4\xB8\xAD\xE6\x96\x87\xE6\xB3\xA8\xE9\x87\x8A\n"
        "enabled=on\n"
        "max_passes=7\n"
        "cjk_only=on\n"
        "ignore_spaces_between=on\n"
        "repeat_until_stable=on\n"
        "\n"
        "[punctuation_replace]\n"
        "; \xE4\xB8\xAD\xE6\x96\x87\xE7\xA4\xBA\xE4\xBE\x8B\xEF\xBC\x9A.,=\xEF\xBC\x8C\n"
        ".,=\xEF\xBC\x8C\n"
        "\xEF\xBC\x8C\xE3\x80\x82=\xE3\x80\x82\n"
        "\xE2\x80\xA6\xE2\x80\x94=\xE2\x80\xA6\n"
        "\\;;=;\n");
    loaded = sfh::load_config(root);
    SFH_REQUIRE(loaded.status == sfh::ConfigLoadStatus::loaded);
    SFH_REQUIRE(loaded.config.has_value());
    const auto& rules = loaded.config->developer_punctuation_rules();
    SFH_REQUIRE(rules.enabled);
    SFH_REQUIRE(rules.max_passes == 7);
    SFH_REQUIRE(rules.cjk_only);
    SFH_REQUIRE(rules.ignore_spaces_between);
    SFH_REQUIRE(rules.repeat_until_stable);
    SFH_REQUIRE(rules.replacements.size() == 4);
    SFH_REQUIRE(rules.replacements[0].from == u".,");
    SFH_REQUIRE(rules.replacements[0].to == u"\uff0c");
    SFH_REQUIRE(rules.replacements[1].from == u"\uff0c\u3002");
    SFH_REQUIRE(rules.replacements[1].to == u"\u3002");
    SFH_REQUIRE(rules.replacements[2].from == u"\u2026\u2014");
    SFH_REQUIRE(rules.replacements[2].to == u"\u2026");
    SFH_REQUIRE(rules.replacements[3].from == u";;");
    SFH_REQUIRE(rules.replacements[3].to == u";");

    write_rules("[punctuation]\nenabled=on\nmax_passes=7\ncjk_only=on\n"
               "ignore_spaces_between=on\nrepeat_until_stable=on\n\n[punctuation_replace]\n"
               ".,=\xEF\xBC\x8C\n.,=\xEF\xBC\x8C\n");
    loaded = sfh::load_config(root);
    SFH_REQUIRE(loaded.status == sfh::ConfigLoadStatus::loaded);
    SFH_REQUIRE(loaded.config.has_value());
    const auto& defaults = loaded.config->developer_punctuation_rules();
    SFH_REQUIRE(defaults.enabled);
    SFH_REQUIRE(defaults.max_passes == 64);
    SFH_REQUIRE(!defaults.replacements.empty());

    write_rules("[punctuation]\nenabled=on\nmax_passes=7\ncjk_only=off\n"
        "ignore_spaces_between=off\nrepeat_until_stable=off\n\n[punctuation_replace]\n.,=\xEF\xBC\x8C\n");
    loaded = sfh::load_config(root);
    SFH_REQUIRE(loaded.status == sfh::ConfigLoadStatus::loaded);
    SFH_REQUIRE(loaded.config.has_value());
    const auto& configured = loaded.config->developer_punctuation_rules();
    SFH_REQUIRE(!configured.cjk_only);
    SFH_REQUIRE(!configured.ignore_spaces_between);
    SFH_REQUIRE(!configured.repeat_until_stable);

    write_rules("[punctuation]\nenabled=on\nmax_passes=7\ncjk_only=on\n"
        "ignore_spaces_between=on\nrepeat_until_stable=on\n\n[punctuation_replace]\n,=,,,,,,,,\n");
    loaded = sfh::load_config(root);
    SFH_REQUIRE(loaded.status == sfh::ConfigLoadStatus::loaded);
    SFH_REQUIRE(loaded.config.has_value());
    SFH_REQUIRE(loaded.config->developer_punctuation_rules().max_passes == 64);

    write_rules("[punctuation]\nenabled=on\nmax_passes=7\ncjk_only=on\n"
        "ignore_spaces_between=on\nrepeat_until_stable=on\n\n[punctuation_replace]\n,=.\n");
    loaded = sfh::load_config(root);
    SFH_REQUIRE(loaded.status == sfh::ConfigLoadStatus::loaded);
    SFH_REQUIRE(loaded.config.has_value());
    SFH_REQUIRE(loaded.config->developer_punctuation_rules().max_passes == 64);
}

SFH_TEST(config_main_ini_allows_language_and_punctuation_sections) {
    TempDirectory temp;
    const auto root = prepare_root(temp);
    const auto main = std::string("\xEF\xBB\xBF") + std::string(valid_ini) +
        "\n[language]\nshow_selector=off\nprofile=zh-CN\nselector_default=zh-CN\n"
        "[punctuation]\nenabled=off\nmax_passes=3\ncjk_only=on\n"
        "ignore_spaces_between=on\nrepeat_until_stable=on\n"
        "[punctuation_replace]\n,,=,\n";
    write_config(root, main);
    const auto loaded = sfh::load_config(root);
    SFH_REQUIRE(loaded.config.has_value());
    const auto& rules = loaded.config->developer_punctuation_rules();
    SFH_REQUIRE(!rules.enabled);
    SFH_REQUIRE(rules.max_passes == 3);
    SFH_REQUIRE(rules.replacements.size() == 1);
    write_config(root, main + ",,=,\n");
    const auto invalid_rules = sfh::load_config(root);
    SFH_REQUIRE(invalid_rules.config.has_value());
    SFH_REQUIRE(invalid_rules.config->developer_punctuation_rules().max_passes == 64);
}

SFH_TEST(config_release_punctuation_rules_match_compiled_order_and_share_cache) {
    const auto release_path = std::filesystem::path(__FILEW__).parent_path().parent_path() /
        L"config" / L"SorceryFontHook.release.ini";
    std::ifstream release_file(release_path, std::ios::binary);
    SFH_REQUIRE(release_file.good());
    const std::string installed_bytes((std::istreambuf_iterator<char>(release_file)), {});
    const auto section = installed_bytes.find("[punctuation]");
    SFH_REQUIRE(section != std::string::npos);
    auto tail = installed_bytes.substr(section);
    const auto pass_limit = tail.find("max_passes=64");
    SFH_REQUIRE(pass_limit != std::string::npos);
    tail.replace(pass_limit, sizeof("max_passes=64") - 1, "max_passes=63");

    TempDirectory temp;
    const auto root = prepare_root(temp);
    write_config(root, std::string(valid_ini) + '\n' + tail);
    auto altered = sfh::load_config(root);
    SFH_REQUIRE(altered.config);
    const auto& loaded = altered.config->developer_punctuation_rules();
    SFH_REQUIRE(loaded.max_passes == 63);
    const auto expected = sfh::compiled_punctuation_rules();
    SFH_REQUIRE(loaded.replacements.size() == expected.replacements.size());
    for (std::size_t i = 0; i < expected.replacements.size(); ++i) {
        SFH_REQUIRE(loaded.replacements[i].from == expected.replacements[i].from);
        SFH_REQUIRE(loaded.replacements[i].to == expected.replacements[i].to);
    }

    write_config(root, std::string(valid_ini) + '\n' + installed_bytes.substr(section));
    const auto genuine = sfh::load_config(root);
    SFH_REQUIRE(genuine.config);
    const sfh::CompiledPunctuationRules installed(genuine.config->developer_punctuation_rules());
    const sfh::CompiledPunctuationRules compiled(expected);
    SFH_REQUIRE(&installed.rules() == &compiled.rules());
}

SFH_TEST(config_punctuation_rule_limit_accepts_192_and_warns_on_fallback) {
    TempDirectory temp;
    const auto root = prepare_root(temp);
    std::string ini = std::string(valid_ini) + "\n[punctuation]\nenabled=on\nmax_passes=7\n"
        "cjk_only=on\nignore_spaces_between=on\nrepeat_until_stable=on\n[punctuation_replace]\n";
    for (int i = 100; i < 292; ++i) ini += std::to_string(i) + "=。\n";
    write_config(root, ini);
    auto loaded = sfh::load_config(root);
    SFH_REQUIRE(loaded.config && loaded.config->developer_punctuation_rules().replacements.size() == 192);
    write_config(root, ini + "292=。\n");
    loaded = sfh::load_config(root);
    SFH_REQUIRE(loaded.config && loaded.config->developer_punctuation_rules().max_passes == 64);
    std::ifstream log(root / L"SorceryFontHook.log");
    const std::string bytes((std::istreambuf_iterator<char>(log)), {});
    SFH_REQUIRE(bytes.find("punctuation rules limit=192 exceeded") != std::string::npos);
}

SFH_TEST(config_map_label_scale_is_bounded_and_independent_of_body_scale) {
    TempDirectory temp;
    const auto root = prepare_root(temp);
    for (const auto& [text, expected] : std::array{
        std::pair{"1.5", 1.5f}, std::pair{"0.5", 0.5f}, std::pair{"3.0", 3.0f},
        std::pair{"0.49", 1.0f}, std::pair{"3.01", 1.0f}, std::pair{"nan", 1.0f},
        std::pair{"inf", 1.0f}, std::pair{"invalid", 1.0f}}) {
        auto ini = std::string(valid_ini);
        ini.insert(ini.find('\n') + 1, std::string("map_label_scale=") + text + "\nfont_scale=1.2\n");
        write_config(root, ini);
        const auto loaded = sfh::load_config(root);
        SFH_REQUIRE(loaded.config.has_value());
        SFH_REQUIRE(loaded.config->map_label_scale() == expected);
        SFH_REQUIRE(loaded.config->font_scale() == 1.2f);
    }
}

SFH_TEST(config_parses_strict_optional_diagnostics) {
    TempDirectory temp;
    const auto root = prepare_root(temp);
    struct Case {
        std::string input;
        sfh::ConfigLoadStatus status;
        std::uint16_t codepoint;
        std::uint32_t distinct_count;
        std::uint32_t repetitions;
    };
    const std::array cases{
        Case{std::string(valid_ini), sfh::ConfigLoadStatus::loaded, 0, 0, 0},
        Case{with_diagnostics("replace_next_run=Baskerville:4E39\n"),
             sfh::ConfigLoadStatus::loaded, 0x4E39, 1, 1},
        Case{with_diagnostics("replace_next_range=Baskerville:4E00:300:2\n"),
             sfh::ConfigLoadStatus::loaded, 0x4E00, 300, 2},
        Case{with_diagnostics(""), sfh::ConfigLoadStatus::invalid, 0, 0, 0},
        Case{with_diagnostics("unknown=Baskerville:4E39\n"),
             sfh::ConfigLoadStatus::invalid, 0, 0, 0},
        Case{with_diagnostics("replace_next_run=Baskerville:4E39\n"
                              "replace_next_run=Baskerville:4E39\n"),
             sfh::ConfigLoadStatus::invalid, 0, 0, 0},
        Case{with_diagnostics("replace_next_run=Baskerville:4E39\n"
                              "replace_next_range=Baskerville:4E00:300:2\n"),
             sfh::ConfigLoadStatus::invalid, 0, 0, 0},
        Case{with_diagnostics("replace_next_range=Baskerville:4E00:300\n"),
             sfh::ConfigLoadStatus::invalid, 0, 0, 0},
        Case{with_diagnostics("replace_next_range=Baskerville:0:1:1\n"),
             sfh::ConfigLoadStatus::invalid, 0, 0, 0},
        Case{with_diagnostics("replace_next_range=Baskerville:FFFF:2:1\n"),
             sfh::ConfigLoadStatus::invalid, 0, 0, 0},
        Case{with_diagnostics("replace_next_range=Baskerville:D7FF:2:1\n"),
             sfh::ConfigLoadStatus::invalid, 0, 0, 0},
        Case{with_diagnostics("replace_next_range=Baskerville:4E00:8192:2\n"),
             sfh::ConfigLoadStatus::invalid, 0, 0, 0},
        Case{with_diagnostics("replace_next_range=Baskerville:4E00:0:1\n"),
             sfh::ConfigLoadStatus::invalid, 0, 0, 0},
        Case{with_diagnostics("replace_next_range=Baskerville:4E00:42949672960:1\n"),
             sfh::ConfigLoadStatus::invalid, 0, 0, 0},
        Case{with_diagnostics("replace_next_range=Helvetica:4E00:300:2\n"),
             sfh::ConfigLoadStatus::invalid, 0, 0, 0},
    };

    for (const auto& test : cases) {
        write_config(root, test.input);
        const auto loaded = sfh::load_config(root);
        SFH_REQUIRE(loaded.status == test.status);
        SFH_REQUIRE(loaded.config.has_value() == (test.status == sfh::ConfigLoadStatus::loaded));
        if (test.status != sfh::ConfigLoadStatus::loaded) continue;
        const auto& diagnostic = loaded.config->diagnostic_replacement();
        SFH_REQUIRE(diagnostic.has_value() == (test.codepoint != 0));
        if (!diagnostic) continue;
        SFH_REQUIRE(diagnostic->original_name == "Baskerville");
        SFH_REQUIRE(diagnostic->codepoint == test.codepoint);
        SFH_REQUIRE(diagnostic->distinct_count == test.distinct_count);
        SFH_REQUIRE(diagnostic->repetitions == test.repetitions);
    }
}

SFH_TEST(config_parses_persistent_phrase_diagnostic_exactly) {
    TempDirectory temp;
    const auto root = prepare_root(temp);
    write_config(root, with_diagnostics(
        "replace_matching_runs=Baskerville:6211,80FD,541E,4E0B,73BB,7483,800C,4E0D,4F24,8EAB,4F53\n"));

    const auto loaded = sfh::load_config(root);
    SFH_REQUIRE(loaded.status == sfh::ConfigLoadStatus::loaded);
    SFH_REQUIRE(loaded.config.has_value());
    const auto& diagnostic = loaded.config->diagnostic_replacement();
    SFH_REQUIRE(diagnostic.has_value());
    SFH_REQUIRE(diagnostic->original_name == "Baskerville");
    SFH_REQUIRE(diagnostic->phrase == std::vector<std::uint16_t>({
        0x6211u, 0x80FDu, 0x541Eu, 0x4E0Bu, 0x73BBu, 0x7483u,
        0x800Cu, 0x4E0Du, 0x4F24u, 0x8EABu, 0x4F53u,
    }));
}

SFH_TEST(config_parses_optional_utf8_chinese_spirit_names_with_exact_lookup) {
    TempDirectory temp;
    const auto root = prepare_root(temp);

    write_config(root, valid_ini);
    auto loaded = sfh::load_config(root);
    SFH_REQUIRE(loaded.status == sfh::ConfigLoadStatus::loaded);
    SFH_REQUIRE(loaded.config->spirit_name_for("Panther") == nullptr);
    SFH_REQUIRE(loaded.config->spirit_names().empty());

    write_config(root, with_spirit_names(
        "Panther=\xE9\xBB\x91\xE8\xB1\xB9\n"
        "Yb'ran=\xE4\xBC\x8A\xE5\xB8\x83\xE5\x85\xB0\n"
        "Sea Lion=\xE6\xB5\xB7\xE7\x8B\xAE\n"
        "Long-horn=\xE9\x95\xBF\xE8\xA7\x92\xE5\x85\xBD\n"));
    loaded = sfh::load_config(root);
    SFH_REQUIRE(loaded.status == sfh::ConfigLoadStatus::loaded);
    SFH_REQUIRE(loaded.config.has_value());
    SFH_REQUIRE(loaded.config->spirit_names().size() == 4);
    SFH_REQUIRE(*loaded.config->spirit_name_for("Panther") ==
                "\xE9\xBB\x91\xE8\xB1\xB9");
    SFH_REQUIRE(*loaded.config->spirit_name_for("Yb'ran") ==
                "\xE4\xBC\x8A\xE5\xB8\x83\xE5\x85\xB0");
    SFH_REQUIRE(*loaded.config->spirit_name_for("Sea Lion") ==
                "\xE6\xB5\xB7\xE7\x8B\xAE");
    SFH_REQUIRE(*loaded.config->spirit_name_for("Long-horn") ==
                "\xE9\x95\xBF\xE8\xA7\x92\xE5\x85\xBD");
    SFH_REQUIRE(loaded.config->spirit_name_for("panther") == nullptr);
}

SFH_TEST(config_rejects_invalid_spirit_name_sections_keys_and_values) {
    TempDirectory temp;
    const auto root = prepare_root(temp);
    const std::array invalid_entries{
        "",
        "Panther=\n",
        "=\xE9\xBB\x91\xE8\xB1\xB9\n",
        "Panther_One=\xE9\xBB\x91\xE8\xB1\xB9\n",
        "Panther1=\xE9\xBB\x91\xE8\xB1\xB9\n",
        "-Panther=\xE9\xBB\x91\xE8\xB1\xB9\n",
        "Panther-=\xE9\xBB\x91\xE8\xB1\xB9\n",
        "Panther=Panther\n",
        "Panther=\xFF\n",
        "Panther=\xE9\xBB\x91\xE8\xB1\xB9\nPanther=\xE8\xB1\xB9\n",
    };
    for (const auto entry : invalid_entries) {
        write_config(root, with_spirit_names(entry));
        const auto loaded = sfh::load_config(root);
        SFH_REQUIRE(loaded.status == sfh::ConfigLoadStatus::invalid);
        SFH_REQUIRE(!loaded.config.has_value());
    }

    write_config(root, with_spirit_names("Panther=\xE9\xBB\x91\xE8\xB1\xB9\n") +
        "[spirit_names]\nFox=\xE7\x8B\x90\xE7\x8B\xB8\n");
    const auto duplicate_section = sfh::load_config(root);
    SFH_REQUIRE(duplicate_section.status == sfh::ConfigLoadStatus::invalid);
}

std::string png_file(std::uint32_t width, std::uint32_t height,
                     std::uint8_t bit_depth, std::uint8_t color_type) {
    std::string bytes;
    const std::array<std::uint8_t, 8> signature{0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a};
    for (const auto value : signature) {
        bytes.push_back(static_cast<char>(value));
    }
    const auto append_u32 = [](std::string& target, std::uint32_t value) {
        target.push_back(static_cast<char>((value >> 24) & 0xff));
        target.push_back(static_cast<char>((value >> 16) & 0xff));
        target.push_back(static_cast<char>((value >> 8) & 0xff));
        target.push_back(static_cast<char>(value & 0xff));
    };
    const auto crc32 = [](std::string_view value) {
        std::uint32_t crc = 0xffffffffu;
        for (const unsigned char byte : value) {
            crc ^= byte;
            for (int bit = 0; bit < 8; ++bit) {
                crc = (crc >> 1) ^ (0xedb88320u & (0u - (crc & 1u)));
            }
        }
        return crc ^ 0xffffffffu;
    };
    const auto append_chunk = [&bytes, &append_u32, &crc32](
                                  std::string_view type, std::string_view data) {
        append_u32(bytes, static_cast<std::uint32_t>(data.size()));
        const auto crc_start = bytes.size();
        bytes.append(type);
        bytes.append(data);
        append_u32(bytes, crc32(std::string_view(bytes).substr(crc_start)));
    };

    std::string ihdr;
    append_u32(ihdr, width);
    append_u32(ihdr, height);
    ihdr.push_back(static_cast<char>(bit_depth));
    ihdr.push_back(static_cast<char>(color_type));
    ihdr.append(3, '\0');
    append_chunk("IHDR", ihdr);
    append_chunk("IDAT", std::string_view{"\0\x12\x34\x56\x78\x9a\xbc\xde\xff", 9});
    append_chunk("IEND", {});
    return bytes;
}

SFH_TEST(config_parses_multiple_persistent_phrase_diagnostics_by_font) {
    TempDirectory temp;
    const auto root = prepare_root(temp);
    write_config(root, std::string(valid_ini) +
        "Baskerville-BoldItalic=zh_BaskervilleBoldItalic\n"
        "Helvetica-Bold=zh_HelveticaBold\n"
        "\n[diagnostics]\n"
        "replace_matching_runs=Baskerville:6211,80FD\n"
        "replace_matching_runs=Baskerville-BoldItalic:541E,4E0B\n"
        "replace_matching_runs=Helvetica-Bold:73BB,7483\n");

    const auto loaded = sfh::load_config(root);
    SFH_REQUIRE(loaded.status == sfh::ConfigLoadStatus::loaded);
    SFH_REQUIRE(loaded.config.has_value());
    const auto& legacy = loaded.config->diagnostic_replacement();
    SFH_REQUIRE(legacy.has_value());
    SFH_REQUIRE(legacy->original_name == "Baskerville");

    const auto* baskerville = loaded.config->diagnostic_replacement_for("Baskerville");
    const auto* italic = loaded.config->diagnostic_replacement_for("Baskerville-BoldItalic");
    const auto* helvetica = loaded.config->diagnostic_replacement_for("Helvetica-Bold");
    SFH_REQUIRE(baskerville != nullptr);
    SFH_REQUIRE(italic != nullptr);
    SFH_REQUIRE(helvetica != nullptr);
    SFH_REQUIRE(baskerville->phrase == std::vector<std::uint16_t>({0x6211u, 0x80FDu}));
    SFH_REQUIRE(italic->phrase == std::vector<std::uint16_t>({0x541Eu, 0x4E0Bu}));
    SFH_REQUIRE(helvetica->phrase == std::vector<std::uint16_t>({0x73BBu, 0x7483u}));
    SFH_REQUIRE(loaded.config->diagnostic_replacement_for("Journal") == nullptr);
}

SFH_TEST(config_rejects_invalid_persistent_phrase_diagnostics) {
    TempDirectory temp;
    const auto root = prepare_root(temp);
    const std::array invalid_entries{
        "replace_matching_runs=Baskerville:\n",
        "replace_matching_runs=Baskerville:6211,nope\n",
        "replace_matching_runs=Baskerville:6211,0\n",
        "replace_matching_runs=Baskerville:6211,D800\n",
        "replace_matching_runs=Baskerville:6211,80FD,\n",
        "replace_matching_runs=Helvetica:6211\n",
        "replace_matching_runs=Baskerville:6211\nreplace_matching_runs=Baskerville:6211\n",
        "replace_next_run=Baskerville:4E39\nreplace_matching_runs=Baskerville:6211\n",
    };

    for (const auto entry : invalid_entries) {
        write_config(root, with_diagnostics(entry));
        const auto loaded = sfh::load_config(root);
        SFH_REQUIRE(loaded.status == sfh::ConfigLoadStatus::invalid);
        SFH_REQUIRE(!loaded.config.has_value());
    }
}

SFH_TEST(config_rejects_invalid_ini_values) {
    TempDirectory temp;
    const auto root = prepare_root(temp);
    const std::array invalid_inputs{
        std::string("[general]\nfont_root=mods/fonts\nmax_resource_bytes=67108864\n[fonts]\nBaskerville=zh_Baskerville\nBaskerville=zh_Journal\n"),
        std::string("[general]\nfont_root=mods/fonts\nmax_resource_bytes=67108864\n[fonts]\nBaskerville=zh_Common\nJournal=zh_Common\n"),
        std::string("[general]\nfont_root=mods/../fonts\nmax_resource_bytes=67108864\n[fonts]\nBaskerville=zh_Baskerville\n"),
        std::string("[general]\nfont_root=C:\\fonts\nmax_resource_bytes=67108864\n[fonts]\nBaskerville=zh_Baskerville\n"),
        std::string("[general]\nfont_root=\nmax_resource_bytes=67108864\n[fonts]\nBaskerville=zh_Baskerville\n"),
        std::string("[general]\nfont_root=mods/fonts\nmax_resource_bytes=67108864\n[unknown]\nvalue=test\n"),
        std::string("[general]\nfont_root=mods/fonts\nmax_resource_bytes=64MiB\n[fonts]\nBaskerville=zh_Baskerville\n"),
        std::string("[general]\nfont_root=mods/fonts\nmax_resource_bytes=1023\n[fonts]\nBaskerville=zh_Baskerville\n"),
        std::string("[general]\nfont_root=mods/fonts\nmax_resource_bytes=268435457\n[fonts]\nBaskerville=zh_Baskerville\n"),
    };

    for (const auto& input : invalid_inputs) {
        write_config(root, input);
        const auto loaded = sfh::load_config(root);
        SFH_REQUIRE(loaded.status == sfh::ConfigLoadStatus::invalid);
        SFH_REQUIRE(!loaded.config.has_value());
    }
}

SFH_TEST(resource_store_reads_only_exact_bounded_atlas) {
    TempDirectory temp;
    const auto root = prepare_root(temp);
    write_config(root, valid_ini);
    const auto atlas_path = root / L"mods" / L"fonts" / L"zh_Baskerville.ktx";
    std::vector<std::byte> expected(64);
    for (std::size_t index = 0; index < expected.size(); ++index) {
        expected[index] = static_cast<std::byte>(index);
    }
    {
        std::ofstream output(atlas_path, std::ios::binary);
        SFH_REQUIRE(output.good());
        output.write(reinterpret_cast<const char*>(expected.data()), static_cast<std::streamsize>(expected.size()));
        SFH_REQUIRE(output.good());
    }

    const auto config_load = sfh::load_config(root);
    SFH_REQUIRE(config_load.status == sfh::ConfigLoadStatus::loaded);
    SFH_REQUIRE(config_load.config.has_value());
    const sfh::ExternalResourceStore store(*config_load.config);
    const auto loaded = store.load_atlas("zh_Baskerville", "ktx");
    SFH_REQUIRE(loaded.bytes != nullptr);
    SFH_REQUIRE(*loaded.bytes == expected);
    SFH_REQUIRE(store.load_atlas("Baskerville", "ktx").bytes == nullptr);
    SFH_REQUIRE(store.load_atlas("zh_Baskerville.ktx", "ktx").bytes == nullptr);
    SFH_REQUIRE(store.load_atlas("zh_Baskerville", "").bytes == nullptr);
    SFH_REQUIRE(store.load_atlas("zh_Baskerville", "KTX").bytes == nullptr);
    SFH_REQUIRE(store.load_atlas("../zh_Baskerville", "ktx").bytes == nullptr);
    SFH_REQUIRE(store.load_atlas("missing", "ktx").bytes == nullptr);

    write_file(atlas_path, "");
    SFH_REQUIRE(store.load_atlas("zh_Baskerville", "ktx").bytes == nullptr);

    std::string oversized(67108865, 'x');
    write_file(atlas_path, oversized);
    SFH_REQUIRE(store.load_atlas("zh_Baskerville", "ktx").bytes == nullptr);
}

SFH_TEST(resource_store_reads_exact_bounded_font_through_shared_path) {
    TempDirectory temp;
    const auto root = prepare_root(temp);
    write_config(root, valid_ini);
    const auto font_path = root / L"mods" / L"fonts" / L"zh_Baskerville.font";
    write_file(font_path, "fontex02-font-bytes");

    const auto loaded = sfh::load_config(root);
    SFH_REQUIRE(loaded.status == sfh::ConfigLoadStatus::loaded);
    const sfh::ExternalResourceStore store(*loaded.config);
    const auto font = store.load_font("zh_Baskerville");
    SFH_REQUIRE(font.bytes != nullptr);
    SFH_REQUIRE(font.bytes->size() == 19);
    SFH_REQUIRE(store.load_font("Baskerville").bytes == nullptr);
}

SFH_TEST(resource_store_atlas_header_checks_actual_file_length) {
    TempDirectory temp;
    const auto root = prepare_root(temp);
    write_config(root, valid_ini);
    const auto loaded = sfh::load_config(root);
    SFH_REQUIRE(loaded.config.has_value());
    const sfh::ExternalResourceStore store(*loaded.config);
    const auto path = root / L"mods/fonts/zh_Baskerville.ktx";

    std::string ktx{"\xABKTX 11\xBB\r\n\x1A\n"};
    for (const std::uint32_t field : {
             0x04030201u, 0x1401u, 1u, 0x1907u, 0x8051u, 0x1907u,
             2u, 3u, 0u, 0u, 1u, 1u, 0u, 24u}) {
        for (unsigned shift = 0; shift < 32; shift += 8) {
            ktx.push_back(static_cast<char>((field >> shift) & 0xffu));
        }
    }
    write_file(path, ktx);
    SFH_REQUIRE(!store.read_atlas_header("zh_Baskerville"));
    ktx.append(24, '\0');
    write_file(path, ktx);
    const auto distance = store.read_atlas_header("zh_Baskerville");
    SFH_REQUIRE(distance && distance->distance_field);
    SFH_REQUIRE(distance->size.width == 2 && distance->size.height == 3);

    write_file(path, png_file(4, 5, 8, 0));
    const auto bitmap = store.read_atlas_header("zh_Baskerville");
    SFH_REQUIRE(bitmap && !bitmap->distance_field);
    SFH_REQUIRE(bitmap->size.width == 4 && bitmap->size.height == 5);
    SFH_REQUIRE(!store.read_atlas_header("Baskerville"));
}

SFH_TEST(resource_store_atlas_prewarm_limits_slots_and_hands_off_prepared_data) {
    TempDirectory temp;
    const auto root = prepare_root(temp);
    write_config(root, std::string(valid_ini) +
        "Helvetica=zh_Helvetica\nBaskerville-Italic=zh_BaskervilleItalic\n"
        "ShangriLaNF=zh_ShangriLaNF\nBaskerville-Bold=zh_BaskervilleBold\n");
    const auto fonts = root / L"mods/fonts";
    write_file(fonts / L"zh_Baskerville.ktx", "a");
    write_file(fonts / L"zh_BaskervilleItalic.ktx", "b");
    write_file(fonts / L"zh_Helvetica.ktx", "c");
    write_file(fonts / L"zh_ShangriLaNF.ktx", "d");
    write_file(fonts / L"zh_BaskervilleBold.ktx", "e");
    write_file(fonts / L"zh_Journal.ktx", "f");
    const auto loaded = sfh::load_config(root);
    SFH_REQUIRE(loaded.config.has_value());

    struct Preparation {
        std::mutex mutex;
        std::condition_variable changed;
        std::shared_ptr<int> object{std::make_shared<int>(1)};
        std::array<std::byte, 6> seen{};
        std::size_t count{};
        DWORD worker_id{};
    } preparation;
    sfh::ExternalResourceStore store(*loaded.config);
    store.start_atlas_prewarm(&preparation, [](void* context,
            const std::vector<std::byte>& bytes) noexcept -> std::shared_ptr<void> {
        auto& state = *static_cast<Preparation*>(context);
        std::lock_guard lock(state.mutex);
        state.seen[state.count++] = bytes.front();
        state.worker_id = GetCurrentThreadId();
        state.changed.notify_all();
        return bytes.front() == std::byte{'b'} ? std::shared_ptr<void>{} : state.object;
    });

    {
        std::unique_lock lock(preparation.mutex);
        SFH_REQUIRE(preparation.changed.wait_for(lock, std::chrono::seconds(5),
            [&] { return preparation.count >= 4; }));
        SFH_REQUIRE(preparation.count == 4);
        SFH_REQUIRE(preparation.worker_id != GetCurrentThreadId());
        for (const auto expected : {std::byte{'a'}, std::byte{'b'}, std::byte{'c'}, std::byte{'d'}}) {
            SFH_REQUIRE(std::find(preparation.seen.begin(), preparation.seen.begin() + 4, expected) !=
                        preparation.seen.begin() + 4);
        }
    }
    const auto prepared = store.load_atlas("zh_Baskerville", "ktx");
    SFH_REQUIRE(prepared.prepared_data == preparation.object && !prepared.bytes);
    {
        std::unique_lock lock(preparation.mutex);
        SFH_REQUIRE(preparation.changed.wait_for(lock, std::chrono::seconds(5),
            [&] { return preparation.count >= 5; }));
        SFH_REQUIRE(preparation.seen[4] == std::byte{'e'});
    }
    store.stop_atlas_prewarm();
    SFH_REQUIRE(preparation.count == 5);
    SFH_REQUIRE(preparation.object.use_count() == 2);
    const auto fallback = store.load_atlas("zh_BaskervilleItalic", "ktx");
    SFH_REQUIRE(fallback.bytes && fallback.bytes->front() == std::byte{'b'});
    SFH_REQUIRE(!fallback.prepared_data);
}

SFH_TEST(resource_store_rejects_canonical_sibling_of_font_root) {
    TempDirectory temp;
    const auto root = prepare_root(temp);
    write_config(root, valid_ini);
    const auto loaded = sfh::load_config(root);
    SFH_REQUIRE(loaded.status == sfh::ConfigLoadStatus::loaded);
    SFH_REQUIRE(loaded.config.has_value());

    std::error_code error;
    const auto sibling_root = root / L"mods" / L"fonts2";
    SFH_REQUIRE(std::filesystem::create_directory(sibling_root, error));
    SFH_REQUIRE(!error);
    const auto sibling_atlas = sibling_root / L"zh_Baskerville.ktx";
    write_file(sibling_atlas, "outside-root-atlas");
    std::filesystem::create_symlink(
        sibling_atlas, root / L"mods" / L"fonts" / L"zh_Baskerville.ktx", error);
    SFH_REQUIRE(!error);

    const sfh::ExternalResourceStore store(*loaded.config);
    SFH_REQUIRE(store.load_atlas("zh_Baskerville", "ktx").bytes == nullptr);
}

SFH_TEST(config_spellbook_root_is_optional_and_dll_relative) {
    TempDirectory temp;
    const auto root = prepare_root(temp);
    write_config(root, valid_ini);
    auto loaded = sfh::load_config(root);
    SFH_REQUIRE(loaded.status == sfh::ConfigLoadStatus::loaded);
    SFH_REQUIRE(loaded.config.has_value());
    sfh::ExternalResourceStore disabled_store(*loaded.config);
    SFH_REQUIRE(disabled_store.load_spellbook_page("spellbook-01-left").bytes == nullptr);

    std::error_code error;
    SFH_REQUIRE(std::filesystem::create_directories(root / L"mods" / L"spellbook-pages", error));
    SFH_REQUIRE(!error);
    write_config(root,
        "[general]\nfont_root=mods/fonts\nspellbook_root=mods/spellbook-pages\n"
        "max_resource_bytes=67108864\n[fonts]\nBaskerville=zh_Baskerville\n");
    const auto page_path = root / L"mods" / L"spellbook-pages" / L"spellbook-01-left.ktx";
    const auto expected = png_file(1024, 2048, 8, 2);
    write_file(page_path, expected);

    loaded = sfh::load_config(root);
    SFH_REQUIRE(loaded.status == sfh::ConfigLoadStatus::loaded);
    SFH_REQUIRE(loaded.config.has_value());
    const sfh::ExternalResourceStore enabled_store(*loaded.config);
    const auto page = enabled_store.load_spellbook_page("spellbook-01-left");
    SFH_REQUIRE(page.bytes != nullptr);
    SFH_REQUIRE(std::string(reinterpret_cast<const char*>(page.bytes->data()), page.bytes->size()) == expected);
}

SFH_TEST(config_branch_flush_record_defaults_off_and_accepts_explicit_on) {
    TempDirectory temp;
    const auto root = prepare_root(temp);
    write_config(root, valid_ini);
    auto loaded = sfh::load_config(root);
    SFH_REQUIRE(loaded.config.has_value());
    SFH_REQUIRE(!loaded.config->branch_flush_record_enabled());

    for (const std::string_view value : {"on", "off", "invalid"}) {
        auto ini = std::string(valid_ini);
        ini.insert(ini.find("[general]") + sizeof("[general]") - 1,
                   "\nbranch_flush_record=" + std::string(value));
        write_config(root, ini);
        loaded = sfh::load_config(root);
        if (value == "invalid") {
            SFH_REQUIRE(loaded.status == sfh::ConfigLoadStatus::invalid);
        } else {
            SFH_REQUIRE(loaded.config.has_value());
            SFH_REQUIRE(loaded.config->branch_flush_record_enabled() == (value == "on"));
        }
    }
}

SFH_TEST(config_ui_textures_root_is_optional_and_rejects_unsafe_paths) {
    TempDirectory temp;
    const auto root = prepare_root(temp);
    write_config(root, valid_ini);
    auto loaded = sfh::load_config(root);
    SFH_REQUIRE(loaded.config.has_value());
    SFH_REQUIRE(!loaded.config->ui_textures_root());

    const auto config_with_root = [](std::string_view value) {
        return std::string("[general]\nui_textures_root=") + std::string(value) +
            "\nfont_root=mods/fonts\nmax_resource_bytes=67108864\n"
            "[fonts]\nBaskerville=zh_Baskerville\n";
    };
    write_config(root, config_with_root("mods/textures/zh"));
    loaded = sfh::load_config(root);
    SFH_REQUIRE(loaded.config.has_value());
    SFH_REQUIRE(loaded.config->ui_textures_root() ==
                std::filesystem::weakly_canonical(root / L"mods/textures/zh"));
    const sfh::ExternalResourceStore store(*loaded.config);
    SFH_REQUIRE(!store.load_ui_texture("title", "ktx", sfh::LocaleMode::zh).bytes);

    for (const auto* unsafe : {"../textures", "mods/../textures", "C:/textures",
                               "C:textures", "mods/textures:stream"}) {
        write_config(root, config_with_root(unsafe));
        SFH_REQUIRE(sfh::load_config(root).status == sfh::ConfigLoadStatus::invalid);
    }
}

SFH_TEST(config_rejects_unsafe_or_reparse_spellbook_roots) {
    TempDirectory temp;
    const auto root = prepare_root(temp);
    const std::array unsafe_roots{
        "../spellbook-pages",
        "mods/../spellbook-pages",
        "C:\\spellbook-pages",
    };
    for (const auto* spellbook_root : unsafe_roots) {
        write_config(root,
            std::string("[general]\nfont_root=mods/fonts\nspellbook_root=") + spellbook_root +
            "\nmax_resource_bytes=67108864\n[fonts]\nBaskerville=zh_Baskerville\n");
        const auto loaded = sfh::load_config(root);
        SFH_REQUIRE(loaded.status == sfh::ConfigLoadStatus::invalid);
        SFH_REQUIRE(!loaded.config.has_value());
    }

    write_config(root,
        "[general]\nfont_root=mods/fonts\nspellbook_root=mods/pages\n"
        "spellbook_root=mods/pages\nmax_resource_bytes=67108864\n"
        "[fonts]\nBaskerville=zh_Baskerville\n");
    auto loaded = sfh::load_config(root);
    SFH_REQUIRE(loaded.status == sfh::ConfigLoadStatus::invalid);

    std::error_code error;
    const auto actual_pages = root / L"mods" / L"actual-pages";
    SFH_REQUIRE(std::filesystem::create_directory(actual_pages, error));
    SFH_REQUIRE(!error);
    std::filesystem::create_directory_symlink(actual_pages, root / L"mods" / L"pages", error);
    SFH_REQUIRE(!error);
    write_config(root,
        "[general]\nfont_root=mods/fonts\nspellbook_root=mods/pages\n"
        "max_resource_bytes=67108864\n[fonts]\nBaskerville=zh_Baskerville\n");
    loaded = sfh::load_config(root);
    SFH_REQUIRE(loaded.status == sfh::ConfigLoadStatus::invalid);
    SFH_REQUIRE(!loaded.config.has_value());
}

SFH_TEST(resource_store_spellbook_pages_are_exact_bounded_rgb_or_rgba_png) {
    TempDirectory temp;
    const auto root = prepare_root(temp);
    std::error_code error;
    const auto pages_root = root / L"mods" / L"spellbook-pages";
    SFH_REQUIRE(std::filesystem::create_directory(pages_root, error));
    SFH_REQUIRE(!error);
    write_config(root,
        "[general]\nfont_root=mods/fonts\nspellbook_root=mods/spellbook-pages\n"
        "max_resource_bytes=1024\n[fonts]\nBaskerville=zh_Baskerville\n");
    const auto loaded = sfh::load_config(root);
    SFH_REQUIRE(loaded.status == sfh::ConfigLoadStatus::loaded);
    SFH_REQUIRE(loaded.config.has_value());
    const auto page_path = pages_root / L"spellbook-01-left.ktx";

    constexpr std::array names{"spellbook-01-left", "spellbook-01-right-unavailable",
        "spellbook-99-left-counter", "spellbook-42-right-unavailable-counter", "spellbook-02-left"};
    for (const auto name : names) {
        const auto path = pages_root / (std::string(name) + ".ktx");
        write_file(path, png_file(1024, 2048, 8, name == std::string_view{"spellbook-01-left"} ? 2 : 6));
    }
    const sfh::ExternalResourceStore store(*loaded.config);
    SFH_REQUIRE(!store.load_spellbook_page("spellbook-03-left").bytes);
    const auto first = store.load_spellbook_page(names.front());
    SFH_REQUIRE(first.bytes);
    for (const auto name : std::span(names).subspan(1, 3)) {
        SFH_REQUIRE(store.load_spellbook_page(name).bytes != nullptr);
    }
    SFH_REQUIRE(store.load_spellbook_page(names.front()).bytes == first.bytes);
    const auto second_path = pages_root / (std::string(names[1]) + ".ktx");
    write_file(second_path, "broken");
    SFH_REQUIRE(store.load_spellbook_page(names[1]).bytes);
    SFH_REQUIRE(store.load_spellbook_page(names[2]).bytes);
    SFH_REQUIRE(store.load_spellbook_page(names[3]).bytes);
    SFH_REQUIRE(store.load_spellbook_page(names[0]).bytes);
    SFH_REQUIRE(store.load_spellbook_page(names[4]).bytes);
    SFH_REQUIRE(!store.load_spellbook_page(names[1]).bytes);
    const sfh::ExternalResourceStore before_delete(*loaded.config);
    SFH_REQUIRE(std::filesystem::remove(second_path, error));
    SFH_REQUIRE(!error);
    SFH_REQUIRE(!before_delete.load_spellbook_page(names[1]).bytes);

    for (const auto invalid : {"spellbook-1-left", "spellbook-001-left", "Spellbook-01-left",
                               "spellbook-01-Left", "spellbook-01-middle", "spellbook-01-left-extra",
                               "spellbook-01-left.ktx", "../spellbook-01-left", "spellbook-01-left/other"}) {
        SFH_REQUIRE(store.load_spellbook_page(invalid).bytes == nullptr);
    }

    const auto rejects_page = [&](std::string_view data) {
        write_file(page_path, data);
        const sfh::ExternalResourceStore fresh(*loaded.config);
        return !fresh.load_spellbook_page("spellbook-01-left").bytes;
    };
    for (const auto& invalid_png : {
             png_file(1023, 2048, 8, 2), png_file(1024, 2047, 8, 2),
             png_file(1024, 2048, 16, 2), png_file(1024, 2048, 8, 0),
             png_file(1024, 2048, 8, 4)}) {
        SFH_REQUIRE(rejects_page(invalid_png));
    }
    auto invalid_signature = png_file(1024, 2048, 8, 2);
    invalid_signature[0] = '\0';
    SFH_REQUIRE(rejects_page(invalid_signature));

    auto truncated = png_file(1024, 2048, 8, 2);
    truncated.pop_back();
    SFH_REQUIRE(rejects_page(truncated));

    auto invalid_crc = png_file(1024, 2048, 8, 2);
    invalid_crc.back() ^= 1;
    SFH_REQUIRE(rejects_page(invalid_crc));

    auto corrupted_idat = png_file(1024, 2048, 8, 2);
    const auto idat = corrupted_idat.find("IDAT");
    SFH_REQUIRE(idat != std::string::npos);
    corrupted_idat[idat + 4] ^= 1;
    SFH_REQUIRE(rejects_page(corrupted_idat));

    auto trailing_data = png_file(1024, 2048, 8, 2);
    trailing_data.push_back('\0');
    SFH_REQUIRE(rejects_page(trailing_data));
    SFH_REQUIRE(rejects_page(std::string(1025, 'x')));

    const auto target = pages_root / L"valid-target.ktx";
    write_file(target, png_file(1024, 2048, 8, 2));
    write_file(page_path, png_file(1024, 2048, 8, 2));
    const sfh::ExternalResourceStore indexed(*loaded.config);
    SFH_REQUIRE(std::filesystem::remove(page_path, error));
    SFH_REQUIRE(!error);
    std::filesystem::create_symlink(target, page_path, error);
    SFH_REQUIRE(!error);
    SFH_REQUIRE(!indexed.load_spellbook_page("spellbook-01-left").bytes);
    const sfh::ExternalResourceStore fresh(*loaded.config);
    SFH_REQUIRE(!fresh.load_spellbook_page("spellbook-01-left").bytes);
}

SFH_TEST(config_ignores_obsolete_font_rendering_and_distance_files) {
    TempDirectory temp;
    const auto root = prepare_root(temp);
    const auto font_root = root / "mods" / "fonts";
    const auto distance = font_root / "distance";
    std::filesystem::create_directory(distance);
    write_file(distance / "zh_Baskerville.font", "distance-font");
    write_file(distance / "zh_Baskerville.ktx", "distance-atlas");
    for (const auto settings : {"", "font_rendering=auto\n", "font_rendering=bitmap\n",
            "font_rendering=sdf\nfont_rendering=\nfont_rendering=unknown=[mode]\n"}) {
        auto ini = std::string(valid_ini);
        ini.insert(ini.find("font_root="), settings);
        write_config(root, ini);
        const auto loaded = sfh::load_config(root);
        SFH_REQUIRE(loaded.status == sfh::ConfigLoadStatus::loaded && loaded.config);
        const auto* mapping = loaded.config->mapping_for("Baskerville");
        SFH_REQUIRE(mapping->font_path.parent_path() == font_root);
        SFH_REQUIRE(mapping->atlas_path.parent_path() == font_root);
    }
}

SFH_TEST(config_typography_defaults_and_independent_spacing_override) {
    using sfh::KinsokuMode;
    using sfh::TypographyMode;
    TempDirectory temp;
    const auto root = prepare_root(temp);
    struct Case {
        std::string_view settings;
        KinsokuMode kinsoku;
        TypographyMode typography;
        bool spacing;
    };
    for (const auto& entry : std::array{
            Case{"", KinsokuMode::strict, TypographyMode::standard, true},
            Case{"kinsoku_mode=loose\ntypography_mode=off\n", KinsokuMode::loose, TypographyMode::off, false},
            Case{"cjk_latin_spacing=ON\ntypography_mode=OFF\n", KinsokuMode::strict, TypographyMode::off, true},
            Case{"typography_mode=off\ncjk_latin_spacing=on\n", KinsokuMode::strict, TypographyMode::off, true},
            Case{"typography_mode=Strict\ncjk_latin_spacing=off\n", KinsokuMode::strict, TypographyMode::strict_mode, false},
            Case{"typography_mode=strict\n", KinsokuMode::strict, TypographyMode::strict_mode, true},
            Case{"kinsoku_mode=\ntypography_mode=unknown\ncjk_latin_spacing=\n",
                KinsokuMode::strict, TypographyMode::standard, true},
            Case{"typography_mode=off\ncjk_latin_spacing=invalid\n", KinsokuMode::strict, TypographyMode::off, false},
        }) {
        auto ini = std::string(valid_ini);
        ini.insert(ini.find("font_root="), entry.settings);
        write_config(root, ini);
        const auto loaded = sfh::load_config(root);
        SFH_REQUIRE(loaded.status == sfh::ConfigLoadStatus::loaded && loaded.config);
        SFH_REQUIRE(loaded.config->kinsoku_mode() == entry.kinsoku);
        SFH_REQUIRE(loaded.config->typography_mode() == entry.typography);
        SFH_REQUIRE(loaded.config->cjk_latin_spacing() == entry.spacing);
    }
}

SFH_TEST(config_accepts_update_section_and_shipped_ini_templates) {
    TempDirectory temp;
    const auto root = prepare_root(temp);
    const auto font_root = root / L"mods" / L"fonts";

    const std::string with_update = std::string(valid_ini) +
        "\n[update]\n; mirror\nmirror_url=\n";
    write_config(root, with_update);
    auto loaded = sfh::load_config(root);
    SFH_REQUIRE(loaded.status == sfh::ConfigLoadStatus::loaded);
    SFH_REQUIRE(loaded.config.has_value());
    SFH_REQUIRE(loaded.config->mapping_for("Baskerville")->font_path.parent_path() == font_root);

    const std::string with_mirror = std::string(valid_ini) +
        "\n[update]\nmirror_url=https://mirror.example/locale-update.json\n";
    write_config(root, with_mirror);
    loaded = sfh::load_config(root);
    SFH_REQUIRE(loaded.status == sfh::ConfigLoadStatus::loaded);
    SFH_REQUIRE(loaded.config.has_value());

    const auto repo_config = std::filesystem::path(__FILE__).parent_path().parent_path() / L"config";
    std::ifstream input(repo_config / L"SorceryFontHook.release.ini", std::ios::binary);
    SFH_REQUIRE(input.good());
    const std::string contents((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
    SFH_REQUIRE(!contents.empty());
    write_config(root, contents);
    loaded = sfh::load_config(root);
    SFH_REQUIRE(loaded.status == sfh::ConfigLoadStatus::loaded);
    SFH_REQUIRE(loaded.config.has_value());
    const auto* baskerville = loaded.config->mapping_for("Baskerville");
    SFH_REQUIRE(baskerville != nullptr);
    SFH_REQUIRE(baskerville->font_path.parent_path() == font_root);
    SFH_REQUIRE(baskerville->atlas_path.parent_path() == font_root);
    SFH_REQUIRE(loaded.config->kinsoku_mode() == sfh::KinsokuMode::strict);
    SFH_REQUIRE(loaded.config->typography_mode() == sfh::TypographyMode::standard);
    SFH_REQUIRE(loaded.config->cjk_latin_spacing());
}

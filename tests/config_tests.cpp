#include "sfh/config.h"
#include "sfh/external_resource_store.h"
#include "sfh/manager_settings.h"
#include "sfh/punctuation_hook.h"
#include "test_framework.h"
#include <Windows.h>
#include <array>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>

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

std::string with_spirit_names(std::string_view spirit_names) {
    return std::string(valid_ini) + "\n[spirit_names]\n" + std::string(spirit_names);
}

std::string with_combat_punctuation_cleanup(std::string_view value) {
    return "[general]\nfont_root=mods/fonts\ncombat_zh_punctuation_cleanup=" +
        std::string(value) + "\nmax_resource_bytes=67108864\n\n[fonts]\n"
        "Baskerville=zh_Baskerville\nJournal=zh_Journal\n";
}

std::string with_release_chinese_features() {
    return "[general]\nfont_root=mods/fonts\n"
           "locale_root=Localization\n"
           "combat_zh_punctuation_cleanup=on\n"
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

SFH_TEST(config_accepts_log_level_without_font_root) {
    TempDirectory temp;
    const auto root = prepare_root(temp);
    const auto ini = std::string(valid_ini.substr(valid_ini.find("max_resource_bytes")));
    write_config(root, "[general]\nlog_level=info\n" + ini);
    const auto loaded = sfh::load_config(root);
    SFH_REQUIRE(loaded.status == sfh::ConfigLoadStatus::loaded);
    SFH_REQUIRE(loaded.config->log_level() == sfh::LogSeverity::info);
    write_config(root, "[general]\nlog_level=unknown\n" + ini);
    SFH_REQUIRE(sfh::load_config(root).status == sfh::ConfigLoadStatus::invalid);
}

SFH_TEST(config_language_hotkey_accepts_virtual_keys_without_loose_locale_root) {
    TempDirectory temp;
    const auto root = prepare_root(temp);
    SFH_REQUIRE(sfh::parse_toggle_key("F1") == VK_F1);
    SFH_REQUIRE(sfh::parse_toggle_key("f24") == VK_F24);
    SFH_REQUIRE(sfh::parse_toggle_key("121") == VK_F10);
    SFH_REQUIRE(sfh::parse_toggle_key("9") == VK_TAB);
    SFH_REQUIRE(sfh::parse_toggle_key("q") == 'Q');
    for (const std::string_view key : {"", "0", "255", "F0", "F25", "121junk", "-1"}) {
        SFH_REQUIRE(sfh::parse_toggle_key(key) == 0);
    }

    write_config(root, std::string(valid_ini) +
        "\n[language]\nprofile=original\ntoggle_key=121\ntoggle_enabled=off\n");
    auto loaded = sfh::load_config(root);
    SFH_REQUIRE(loaded.config && loaded.config->locale());
    SFH_REQUIRE(!loaded.config->locale_root());
    sfh::LocaleState disabled(*loaded.config->locale());
    SFH_REQUIRE(disabled.mode() == sfh::LocaleMode::en);
    SFH_REQUIRE(disabled.toggle_virtual_key() == VK_F10);
    SFH_REQUIRE(!disabled.toggle_enabled());
    sfh::LocaleTogglePoller poller;
    SFH_REQUIRE(!poller.start(disabled, GetCurrentProcessId()));
    SFH_REQUIRE(!poller.running());

    write_config(root, std::string(valid_ini) + "\n[language]\ntoggle_key=F25\ntoggle_enabled=on\n");
    loaded = sfh::load_config(root);
    SFH_REQUIRE(loaded.config && loaded.config->locale());
    SFH_REQUIRE(loaded.config->locale()->toggle_virtual_key == 'Q');
    SFH_REQUIRE(loaded.config->locale()->toggle_enabled);
}

SFH_TEST(config_language_hotkey_overrides_legacy_settings) {
    TempDirectory temp;
    const auto root = prepare_root(temp);
    auto ini = with_release_chinese_features();
    ini.insert(ini.find("locale_root="), "locale_toggle=3\n");
    write_config(root, ini);
    auto loaded = sfh::load_config(root);
    SFH_REQUIRE(loaded.config && loaded.config->locale());
    SFH_REQUIRE(loaded.config->locale()->toggle_virtual_key == '3');

    write_config(root, ini + "\n[language]\ntoggle_key=F24\n");
    loaded = sfh::load_config(root);
    SFH_REQUIRE(loaded.config && loaded.config->locale());
    SFH_REQUIRE(loaded.config->locale()->toggle_virtual_key == VK_F24);
    SFH_REQUIRE(loaded.config->locale()->toggle_enabled);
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
               std::string(valid_ini) +
               "\n[punctuation]\nenabled=on\nmax_passes=9\ncjk_only=on\n"
               "ignore_spaces_between=on\nrepeat_until_stable=on\n\n"
               "[punctuation_replace]\n.,=\xEF\xBC\x8C\n");

    auto loaded = sfh::load_config(root);
    SFH_REQUIRE(loaded.status == sfh::ConfigLoadStatus::loaded);
    SFH_REQUIRE(loaded.config.has_value());
    SFH_REQUIRE(loaded.config->developer_punctuation_rules().max_passes == 9);

    SFH_REQUIRE(std::filesystem::create_directory(root / L"mods"));
    write_config(root, valid_ini);
    loaded = sfh::load_config(root);
    SFH_REQUIRE(loaded.status == sfh::ConfigLoadStatus::loaded);
    SFH_REQUIRE(loaded.config.has_value());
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

SFH_TEST(config_high_dpi_defaults_on_and_rejects_invalid_or_duplicate_values) {
    TempDirectory temp;
    const auto root = prepare_root(temp);
    const auto load = [&](std::string_view settings) {
        write_config(root, std::string(settings) + std::string(valid_ini));
        return sfh::load_config(root);
    };
    for (const auto* settings : {"", "[general]\nhigh_dpi=on\n", "[general]\nhigh_dpi=true\n",
                                 "[update]\nhigh_dpi=off\n"}) {
        const auto loaded = load(settings);
        SFH_REQUIRE(loaded.config && loaded.config->high_dpi());
    }
    for (const auto* settings : {"[general]\nhigh_dpi=off\n", "[general]\nhigh_dpi=0\n",
                                 "[ General ]\r\n HIGH_DPI = Off \r\n"}) {
        const auto loaded = load(settings);
        SFH_REQUIRE(loaded.config && !loaded.config->high_dpi());
    }
    for (const auto* entry : {"", "offsite", "on\nhigh_dpi=off", "off\nHIGH_DPI=off"}) {
        const auto loaded = load(std::string("[general]\nhigh_dpi=") + entry + "\n");
        SFH_REQUIRE(loaded.status == sfh::ConfigLoadStatus::invalid && !loaded.config);
    }
}

SFH_TEST(config_font_subpixel_accepts_only_coverage_orders) {
    TempDirectory temp;
    const auto root = prepare_root(temp);
    for (const auto& [entry, expected] : {
            std::pair{"", sfh::FontSubpixel::off}, {"font_subpixel=off", sfh::FontSubpixel::off},
            {"font_subpixel=rgb", sfh::FontSubpixel::rgb}, {"font_subpixel=BGR", sfh::FontSubpixel::bgr}}) {
        write_config(root, std::string("[general]\n") + entry + "\n" + std::string(valid_ini));
        const auto loaded = sfh::load_config(root);
        SFH_REQUIRE(loaded.config && loaded.config->font_subpixel() == expected);
    }
    for (auto invalid : {"", "on", "grb", "rgb\nfont_subpixel=off"}) {
        write_config(root, std::string("[general]\nfont_subpixel=") + invalid + "\n" + std::string(valid_ini));
        SFH_REQUIRE(sfh::load_config(root).status == sfh::ConfigLoadStatus::invalid);
    }
}

SFH_TEST(config_combat_zh_punctuation_cleanup_accepts_booleans_and_defaults_on) {
    TempDirectory temp;
    const auto root = prepare_root(temp);

    write_config(root, valid_ini);
    auto loaded = sfh::load_config(root);
    SFH_REQUIRE(loaded.status == sfh::ConfigLoadStatus::loaded);
    SFH_REQUIRE(loaded.config.has_value());
    SFH_REQUIRE(loaded.config->combat_zh_punctuation_cleanup_enabled());

    for (const auto [value, expected] : std::array{
             std::pair{"on", true}, std::pair{"ON", true}, std::pair{"On", true},
             std::pair{"true", true}, std::pair{"1", true}, std::pair{"off", false},
         }) {
        write_config(root, with_combat_punctuation_cleanup(value));
        loaded = sfh::load_config(root);
        SFH_REQUIRE(loaded.status == sfh::ConfigLoadStatus::loaded);
        SFH_REQUIRE(loaded.config.has_value());
        SFH_REQUIRE(loaded.config->combat_zh_punctuation_cleanup_enabled() == expected);
    }

    write_config(root, with_combat_punctuation_cleanup("enabled"));
    loaded = sfh::load_config(root);
    SFH_REQUIRE(loaded.status == sfh::ConfigLoadStatus::invalid);
    SFH_REQUIRE(!loaded.config.has_value());

    write_config(root,
        "[general]\nfont_root=mods/fonts\ncombat_zh_punctuation_cleanup=on\n"
        "combat_zh_punctuation_cleanup=off\nmax_resource_bytes=67108864\n"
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
    const auto next_section = installed_bytes.find("\n[", section + 1);
    const auto punctuation_block = installed_bytes.substr(
        section, next_section == std::string::npos ? std::string::npos : next_section - section);
    auto tail = punctuation_block;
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

    write_config(root, std::string(valid_ini) + '\n' + punctuation_block);
    const auto genuine = sfh::load_config(root);
    SFH_REQUIRE(genuine.config);
    const sfh::CompiledPunctuationRules installed(genuine.config->developer_punctuation_rules());
    const sfh::CompiledPunctuationRules compiled(expected);
    SFH_REQUIRE(&installed.rules() == &compiled.rules());
}

SFH_TEST(config_punctuation_rule_limit_keeps_first_192_replacements) {
    TempDirectory temp;
    const auto root = prepare_root(temp);
    std::string ini = std::string(valid_ini) + "\n[punctuation]\nenabled=on\nmax_passes=7\n"
        "cjk_only=on\nignore_spaces_between=on\nrepeat_until_stable=on\n[punctuation_replace]\n";
    for (int i = 100; i < 292; ++i) ini += std::to_string(i) + "=。\n";
    write_config(root, ini);
    const auto loaded = sfh::load_config(root);
    SFH_REQUIRE(loaded.config && loaded.config->developer_punctuation_rules().replacements.size() == 192);
    write_config(root, ini + "292=。\n");
    const auto truncated = sfh::load_config(root);
    SFH_REQUIRE(truncated.config);
    const auto& expected = loaded.config->developer_punctuation_rules().replacements;
    const auto& actual = truncated.config->developer_punctuation_rules().replacements;
    SFH_REQUIRE(actual.size() == expected.size());
    for (size_t i = 0; i < expected.size(); ++i) {
        SFH_REQUIRE(actual[i].from == expected[i].from && actual[i].to == expected[i].to);
    }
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

SFH_TEST(config_rejects_invalid_ini_values) {
    TempDirectory temp;
    const auto root = prepare_root(temp);
    const std::array invalid_inputs{
        std::string("[general]\nfont_root=mods/fonts\nmax_resource_bytes=67108864\n[fonts]\nBaskerville=zh_Baskerville\nBaskerville=zh_Journal\n"),
        std::string("[general]\nfont_root=mods/fonts\nmax_resource_bytes=67108864\n[fonts]\nBaskerville=zh_Common\nJournal=zh_Common\n"),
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

SFH_TEST(config_loads_legacy_ini_with_retired_settings) {
    TempDirectory temp;
    const auto root = prepare_root(temp);
    auto ini = std::string(valid_ini);
    ini.insert(ini.find("font_root="),
        "font_rendering=sdf\nfont_rendering=\nfont_scale=1.25\n"
        "dynamic_sentence_layout=on\nbranch_flush_record=off\nspellbook_root=mods/spellbook\n"
        "[diagnostics]\nreplace_next_range=Baskerville:4E00:2:3\n[general]\n");
    write_config(root, ini);

    const auto loaded = sfh::load_config(root);
    SFH_REQUIRE(loaded.status == sfh::ConfigLoadStatus::loaded && loaded.config);
    SFH_REQUIRE(loaded.config->font_scale() == 1.25f);
    SFH_REQUIRE(loaded.config->mapping_for("Baskerville") != nullptr);
}

SFH_TEST(config_accepts_update_section_and_shipped_ini_templates) {
    TempDirectory temp;
    const auto root = prepare_root(temp);
    const std::string with_update = std::string(valid_ini) +
        "\n[update]\n; mirror\nmirror_url=\n";
    write_config(root, with_update);
    auto loaded = sfh::load_config(root);
    SFH_REQUIRE(loaded.status == sfh::ConfigLoadStatus::loaded);
    SFH_REQUIRE(loaded.config.has_value());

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
    SFH_REQUIRE(loaded.config->high_dpi());
    SFH_REQUIRE(loaded.config->kinsoku_mode() == sfh::KinsokuMode::strict);
    SFH_REQUIRE(loaded.config->typography_mode() == sfh::TypographyMode::standard);
    SFH_REQUIRE(loaded.config->cjk_latin_spacing());
}

SFH_TEST(config_accepts_player_booleans_and_optional_fonts) {
    TempDirectory temp;
    const auto root = prepare_root(temp);
    for (const auto& [value, expected] : std::array{
             std::pair{"true", true}, std::pair{"1", true}, std::pair{"ON", true},
             std::pair{"False", false}, std::pair{"0", false}, std::pair{"OFF", false}}) {
        write_config(root, with_combat_punctuation_cleanup(value));
        const auto loaded = sfh::load_config(root);
        SFH_REQUIRE(loaded.config && loaded.config->combat_zh_punctuation_cleanup_enabled() == expected);
    }
    write_config(root, "\xEF\xBB\xBF[GENERAL]\nMAX_RESOURCE_BYTES=67108864\nFONT_ROOT=../fonts\n"
        "show_selector=off\nselector_default=original\nUI_TEXT_LOCALIZATION=0\nUI_TEXT_CAPTURE=1\n"
        "[Language]\nToggle_Key=Q\nToggle_Enabled=TRUE\n");
    const auto loaded = sfh::load_config(root);
    SFH_REQUIRE(loaded.config && loaded.config->combat_zh_punctuation_cleanup_enabled());
    SFH_REQUIRE(!loaded.config->ui_text_localization_enabled() && loaded.config->ui_text_capture_enabled());
    SFH_REQUIRE(loaded.config->locale() && loaded.config->locale()->toggle_enabled);
    SFH_REQUIRE(loaded.config->locale()->toggle_virtual_key == 'Q');
}

SFH_TEST(config_high_dpi_early_and_main_read_through_64_kib) {
    TempDirectory temp;
    const auto root = prepare_root(temp);
    const auto hook = root / L"SorceryFontHook.dll";
    for (const auto* value : {"off", "FaLsE", "0"}) {
        const auto tail = std::string("\n[general]\nmax_resource_bytes=67108864\nHIGH_DPI=") + value;
        write_config(root, ";" + std::string(65536 - tail.size() - 1, ' ') + tail);
        SFH_REQUIRE(!sfh::detail::is_high_dpi_enabled(hook.c_str()));
        const auto loaded = sfh::load_config(root);
        SFH_REQUIRE(loaded.config && !loaded.config->high_dpi());
    }
    write_config(root, "[general]\nmax_resource_bytes=67108864\nhigh_dpi=off\nHIGH_DPI=0\n");
    SFH_REQUIRE(sfh::detail::is_high_dpi_enabled(hook.c_str()));
    SFH_REQUIRE(sfh::load_config(root).status == sfh::ConfigLoadStatus::invalid);
}

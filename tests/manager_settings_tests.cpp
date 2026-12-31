#define WIN32_LEAN_AND_MEAN
#include "sfh/config.h"
#include "sfh/manager_settings.h"
#include "test_framework.h"

#include <windows.h>

#include <filesystem>
#include <fstream>
#include <limits>

namespace sfh::launcher {
namespace {
namespace fs = std::filesystem;

struct SettingsGame {
    fs::path root = fs::temp_directory_path() / (L"sfh-settings-" + std::to_wstring(GetCurrentProcessId()) +
        L"-" + std::to_wstring(GetTickCount64()));
    fs::path hook = root / L"SorceryFontHook";
    fs::path player = hook / L"mods/SorceryFontHook.ini";
    fs::path packaged = hook / L"defaults/mods/SorceryFontHook.ini";
    fs::path legacy = hook / L"startup-language.ini";
    ManagerSettings settings;
    std::wstring error;

    SettingsGame() { SFH_REQUIRE(fs::create_directory(root)); }
    ~SettingsGame() { fs::remove_all(root); }
    bool load() { return load_manager_settings(root.wstring(), settings, error); }
    bool save() { return save_manager_settings(root.wstring(), settings, error); }
};

void put(const fs::path& path, const std::string& text) {
    fs::create_directories(path.parent_path());
    std::ofstream output(path, std::ios::binary);
    SFH_REQUIRE(output.write(text.data(), text.size()).flush());
}

std::string contents(const fs::path& path) {
    std::ifstream input(path, std::ios::binary);
    SFH_REQUIRE(input);
    return {std::istreambuf_iterator<char>(input), {}};
}

const std::string original = "[language]\r\nshow_selector=on\r\n; 默认按钮\r\nselector_default=original\r\nprofile=original";
}

SFH_TEST(manager_settings_package_then_player) {
    SettingsGame game;
    const auto release = fs::path(__FILEW__).parent_path().parent_path() / L"config/SorceryFontHook.release.ini";
    const auto defaults = contents(release);
    put(game.packaged, defaults);
    SFH_REQUIRE(game.load() && game.error.empty());
    SFH_REQUIRE(game.settings.font_scale == 1.15f && game.settings.map_label_scale == 1.5f &&
                game.settings.language == L"zh-CN" && game.settings.show_reviewed_progress == false &&
                game.settings.high_dpi == true && game.settings.font_subpixel == L"off");
    SFH_REQUIRE(game.settings.kinsoku_mode == L"strict" && game.settings.typography_mode == L"standard" &&
                game.settings.cjk_latin_spacing);
    put(game.legacy, original);
    SFH_REQUIRE(game.load() && game.settings.language == L"zh-CN");
    SFH_REQUIRE(!fs::exists(game.player) && game.save() && game.error.empty());
    SFH_REQUIRE(contents(game.player) == defaults && game.load() && game.settings.language == L"zh-CN");
    SFH_REQUIRE(game.save() && contents(game.player) == defaults);
    game.settings = {.font_scale = 0.5f, .map_label_scale = 3.0f, .kinsoku_mode = L"loose",
        .typography_mode = L"off", .cjk_latin_spacing = false, .language = L"original"};
    SFH_REQUIRE(game.save() && game.load());
    SFH_REQUIRE(game.settings.font_scale == 0.5f && game.settings.map_label_scale == 3 &&
                game.settings.language == L"original");
    SFH_REQUIRE(game.settings.kinsoku_mode == L"loose" && game.settings.typography_mode == L"off" &&
                !game.settings.cjk_latin_spacing);
    auto expected = defaults;
    for (const auto& [before, after] : std::initializer_list<std::pair<std::string, std::string>>{
        {"font_scale=1.15", "font_scale=0.5"}, {"map_label_scale=1.5", "map_label_scale=3"},
        {"kinsoku_mode=strict", "kinsoku_mode=loose"}, {"typography_mode=standard", "typography_mode=off"},
        {"\nprofile=zh-CN", "\nprofile=original"}})
        expected.replace(expected.find(before), before.size(), after);
    SFH_REQUIRE(contents(game.player) == expected && contents(game.packaged) == defaults && contents(game.legacy) == original);
}

SFH_TEST(manager_settings_save_creates_missing_player_ini) {
    SettingsGame game;
    const std::string defaults = "[general]\r\nfont_scale=1.15\r\nmap_label_scale=1.5\r\n"
        "[language]\r\nprofile=zh-CN\r\nselector_default=zh-CN\r\n"
        "[punctuation]\r\nenabled=on\r\n";
    put(game.packaged, defaults);
    put(game.legacy, original);
    const ManagerSettings requested{
        .font_scale = 1.25f,
        .map_label_scale = 2.5f,
        .kinsoku_mode = L"loose",
        .typography_mode = L"off",
        .cjk_latin_spacing = true,
        .language = L"zh-CN",
        .show_selector = false,
        .punctuation_cleanup = false,
        .high_dpi = false,
        .font_subpixel = L"bgr",
        .update_mirror_url = L"https://mirror.example/译文/locale-update.json",
        .body_italic_style = L"bold_italic",
    };

    SFH_REQUIRE(!fs::exists(game.player));
    SFH_REQUIRE(save_manager_settings(game.root.wstring(), requested, game.error));
    SFH_REQUIRE(game.error.empty() && game.load());
    SFH_REQUIRE(game.settings.font_scale == requested.font_scale);
    SFH_REQUIRE(game.settings.map_label_scale == requested.map_label_scale);
    SFH_REQUIRE(game.settings.kinsoku_mode == requested.kinsoku_mode);
    SFH_REQUIRE(game.settings.typography_mode == requested.typography_mode);
    SFH_REQUIRE(game.settings.cjk_latin_spacing == requested.cjk_latin_spacing);
    SFH_REQUIRE(game.settings.language == requested.language);
    SFH_REQUIRE(game.settings.show_selector == requested.show_selector);
    SFH_REQUIRE(game.settings.punctuation_cleanup == requested.punctuation_cleanup);
    SFH_REQUIRE(game.settings.high_dpi == requested.high_dpi && game.settings.font_subpixel == requested.font_subpixel);
    SFH_REQUIRE(game.settings.update_mirror_url == requested.update_mirror_url);
    SFH_REQUIRE(game.settings.body_italic_style == requested.body_italic_style);
    const auto saved = contents(game.player);
    SFH_REQUIRE(saved.find("typography_mode=off\r\ncjk_latin_spacing=on\r\n") != saved.npos);
    SFH_REQUIRE(saved.find("selector_default=zh-CN") != saved.npos);
    SFH_REQUIRE(saved.find("[punctuation]\r\nenabled=off") != saved.npos);
    SFH_REQUIRE(saved.find("high_dpi=off") != saved.npos && saved.find("font_subpixel=bgr") != saved.npos);
    SFH_REQUIRE(contents(game.packaged) == defaults && contents(game.legacy) == original);
    SFH_REQUIRE(save_manager_settings(game.root.wstring(), requested, game.error));
    SFH_REQUIRE(contents(game.player) == saved);
}

SFH_TEST(manager_settings_save_requires_normalized_game_root) {
    SettingsGame game;
    SFH_REQUIRE(!game.save());
    SFH_REQUIRE(!game.error.empty() && !fs::exists(game.player));
    put(game.packaged, "[general]\nfont_scale=1.15\n");

    struct RestoreCurrentPath {
        fs::path previous = fs::current_path();
        ~RestoreCurrentPath() {
            std::error_code ec;
            fs::current_path(previous, ec);
        }
    } restore;
    fs::current_path(game.root.parent_path());
    game.settings.font_scale = 1.25f;
    const auto relative = fs::path(L".") / game.root.filename();
    SFH_REQUIRE(!save_manager_settings(relative.wstring(), game.settings, game.error));
    const auto dotted = game.root / L".";
    SFH_REQUIRE(!save_manager_settings(dotted.wstring(), game.settings, game.error));
    SFH_REQUIRE(!fs::exists(game.player));
    SFH_REQUIRE(game.save() && game.load() && game.settings.font_scale == 1.25f);
}

SFH_TEST(manager_settings_repair_gbk_and_invalid_owned_values) {
    SettingsGame game;
    const std::string tail = "[general]\r\n  font_scale \t=NaN  \r\nmap_label_scale=3.01\r\nfont_rendering=blur\r\n"
        "font_rendering=\r\nkinsoku_mode=unknown\r\ntypography_mode=\r\ncjk_latin_spacing=invalid\r\n"
        "dynamic_sentence_layout=on\r\nbranch_flush_record=off\r\nspellbook_root=mods/spellbook\r\n"
        "[diagnostics]\r\nreplace_next_range=Baskerville:4E00:2:3\r\nfont_rendering=keep\r\n"
        "[general]\r\n  dynamic_sentence_layout \t=on\r\n"
        "[language]\r\nprofile=zh\r\nprofile=original\r\nshow_selector=on\r\nselector_default=original";
    const std::string gbk = "; \xD6\xD0\xCE\xC4\r\n" + tail;
    put(game.player, gbk);
    put(game.legacy, original);
    SFH_REQUIRE(game.load() && contents(game.player) == gbk);
    SFH_REQUIRE(game.settings.font_scale == 1 && game.settings.map_label_scale == 1 &&
                game.settings.language == L"zh-CN");
    SFH_REQUIRE(game.settings.kinsoku_mode == L"strict" && game.settings.typography_mode == L"standard" &&
                game.settings.cjk_latin_spacing);
    SFH_REQUIRE(game.save());
    const auto saved = contents(game.player);
    SFH_REQUIRE(saved == "; 中文\r\n[general]\r\n  font_scale \t=1  \r\nmap_label_scale=1\r\n"
                         "kinsoku_mode=strict\r\ntypography_mode=standard\r\ncjk_latin_spacing=on\r\n"
                         "[diagnostics]\r\nreplace_next_range=Baskerville:4E00:2:3\r\nfont_rendering=keep\r\n"
                         "[general]\r\n"
                         "[language]\r\nprofile=zh-CN\r\nshow_selector=on\r\nselector_default=original");
    SFH_REQUIRE(contents(game.legacy) == original);
}

SFH_TEST(manager_settings_preserves_and_updates_mirror_url) {
    SettingsGame game;
    const std::string original_url = "https://mirror.example/译文/locale-update.json?project=14173";
    const std::string replacement_url = "https://other.example/github/";
    const std::string settings = "\xEF\xBB\xBF[general]\r\nfont_scale=1.15\r\nmap_label_scale=1.5\r\n"
        "kinsoku_mode=strict\r\ntypography_mode=standard\r\n"
        "[language]\r\nprofile=zh-CN\r\nshow_selector=off\r\nselector_default=zh-CN\r\n"
        "[update]\r\n; 保留镜像注释\r\n  mirror_url \t= " + original_url + "  \r\nother=value\r\n";
    put(game.player, settings);
    SFH_REQUIRE(game.load() && game.settings.update_mirror_url ==
        L"https://mirror.example/译文/locale-update.json?project=14173");
    SFH_REQUIRE(game.save() && contents(game.player) == settings);

    game.settings.update_mirror_url = L"https://other.example/github/";
    SFH_REQUIRE(game.save() && game.load() && game.settings.update_mirror_url == L"https://other.example/github/");
    auto expected = settings;
    const auto offset = expected.find(original_url);
    expected.replace(offset, original_url.size(), replacement_url);
    SFH_REQUIRE(contents(game.player) == expected);

    game.settings.update_mirror_url.clear();
    SFH_REQUIRE(game.save() && game.load() && game.settings.update_mirror_url.empty());
    expected.erase(offset, replacement_url.size());
    SFH_REQUIRE(contents(game.player) == expected);
}

SFH_TEST(manager_settings_reviewed_progress_defaults_and_legacy_ini) {
    SettingsGame game;
    const std::string ini = "[general]\r\nfont_scale=1\r\nmap_label_scale=1\r\n"
        "kinsoku_mode=strict\r\ntypography_mode=standard\r\n[language]\r\nprofile=zh-CN\r\n";
    ManagerSettings defaults;
    SFH_REQUIRE(load_default_manager_settings(game.root.wstring(), defaults, game.error));
    SFH_REQUIRE(defaults.show_reviewed_progress == false);
    put(game.packaged, ini);
    SFH_REQUIRE(load_default_manager_settings(game.root.wstring(), defaults, game.error));
    SFH_REQUIRE(defaults.show_reviewed_progress == false);
    SFH_REQUIRE(game.load() && !game.settings.show_reviewed_progress.has_value());
    SFH_REQUIRE(game.save() && contents(game.player) == ini);
}

SFH_TEST(manager_settings_reviewed_progress_round_trip_and_snippet) {
    SettingsGame game;
    const std::string prefix = "\xEF\xBB\xBF[general]\r\nfont_scale=1\r\nmap_label_scale=1\r\n"
        "kinsoku_mode=strict\r\ntypography_mode=standard\r\n[language]\r\nprofile=zh-CN\r\n"
        "[update]\r\n; 保留注释\r\n  show_reviewed_progress \t= ";
    put(game.player, prefix + "ON  \r\n");
    SFH_REQUIRE(game.load() && game.settings.show_reviewed_progress == true);
    SFH_REQUIRE(game.save() && contents(game.player) == prefix + "ON  \r\n");
    const auto snippet = format_manager_settings_snippet(game.settings);
    SFH_REQUIRE(snippet.find("[general]\r\nhigh_dpi=on\r\nfont_subpixel=off\r\nkinsoku_mode=") != snippet.npos);
    SFH_REQUIRE(snippet.find("[update]\r\nmirror_url=\r\nshow_reviewed_progress=on\r\n[vector_fonts]") != snippet.npos);
    ManagerSettings parsed;
    SFH_REQUIRE(parse_manager_settings_snippet(snippet, parsed, game.error) && parsed.show_reviewed_progress == true);
    SFH_REQUIRE(!parse_manager_settings_snippet("[update]\nshow_reviewed_progress=invalid\n", parsed, game.error));
    SFH_REQUIRE(game.error == L"show_reviewed_progress 仅支持 on 或 off。" && parsed.show_reviewed_progress == true);
    game.settings.show_reviewed_progress = false;
    SFH_REQUIRE(game.save() && game.load() && game.settings.show_reviewed_progress == false);
    SFH_REQUIRE(contents(game.player) == prefix + "off  \r\n");
}

SFH_TEST(manager_settings_high_dpi_and_subpixel_validation_and_duplicates) {
    SettingsGame game;
    const std::string ini = "[general]\r\nhigh_dpi=ON\r\nhigh_dpi=off\r\nfont_subpixel=OFF\r\nfont_subpixel=rgb\r\n";
    put(game.player, ini);
    SFH_REQUIRE(game.load() && game.settings.high_dpi == true && game.settings.font_subpixel == L"off");
    game.settings.high_dpi = true;
    game.settings.font_subpixel = L"off";
    SFH_REQUIRE(game.save() && game.load());
    const auto saved = contents(game.player);
    SFH_REQUIRE(saved.find("high_dpi=on\r\n") != saved.npos);
    SFH_REQUIRE(saved.find("high_dpi=off") == saved.npos);
    SFH_REQUIRE(saved.find("font_subpixel=off\r\n") != saved.npos);
    SFH_REQUIRE(saved.find("font_subpixel=rgb") == saved.npos);

    ManagerSettings parsed;
    SFH_REQUIRE(parse_manager_settings_snippet("[general]\nhigh_dpi=OFF\nfont_subpixel=RGB\n", parsed, game.error));
    SFH_REQUIRE(parsed.high_dpi == false && parsed.font_subpixel == L"rgb");
    SFH_REQUIRE(!parse_manager_settings_snippet("[general]\nhigh_dpi=true\n", parsed, game.error));
    SFH_REQUIRE(game.error == L"high_dpi 仅支持 on 或 off。");
    SFH_REQUIRE(!parse_manager_settings_snippet("[general]\nfont_subpixel=gray\n", parsed, game.error));
    SFH_REQUIRE(game.error == L"font_subpixel 仅支持 off、rgb 或 bgr。");
    SFH_REQUIRE(!parse_manager_settings_snippet("[language]\nhigh_dpi=on\n", parsed, game.error));
    SFH_REQUIRE(!parse_manager_settings_snippet("[update]\nfont_subpixel=rgb\n", parsed, game.error));
    for (const auto value : {"false", "1", "0"})
        SFH_REQUIRE(!parse_manager_settings_snippet(std::string("[general]\nhigh_dpi=") + value, parsed, game.error));
}

SFH_TEST(manager_settings_display_options_repair_and_load_in_runtime) {
    SettingsGame game;
    const auto release = fs::path(__FILEW__).parent_path().parent_path() / L"config/SorceryFontHook.release.ini";
    auto ini = contents(release);
    ini.replace(ini.find("high_dpi=on"), 11, "high_dpi=true");
    ini.replace(ini.find("font_subpixel=off"), 17, "font_subpixel=gray");
    put(game.player, ini);
    SFH_REQUIRE(game.load() && !game.settings.high_dpi && game.settings.font_subpixel == L"off");
    game.settings.font_subpixel = L"gray";
    SFH_REQUIRE(!game.save() && contents(game.player) == ini);
    game.settings.font_subpixel = L"off";
    game.settings.high_dpi = true;
    SFH_REQUIRE(game.save());
    const auto repaired = sfh::load_config(game.hook);
    SFH_REQUIRE(repaired.config && repaired.config->high_dpi() && repaired.config->font_subpixel() == FontSubpixel::off);
    game.settings.high_dpi = false;
    game.settings.font_subpixel = L"bgr";
    SFH_REQUIRE(game.save());
    const auto changed = sfh::load_config(game.hook);
    SFH_REQUIRE(changed.config && !changed.config->high_dpi() && changed.config->font_subpixel() == FontSubpixel::bgr);
}

SFH_TEST(manager_settings_snippet_contains_all_controls_and_vector_bindings) {
    ManagerSettings settings;
    settings.font_scale = 1.25f;
    settings.map_label_scale = 1.75f;
    settings.kinsoku_mode = L"loose";
    settings.typography_mode = L"strict";
    settings.cjk_latin_spacing = false;
    settings.language = L"original";
    settings.show_selector = true;
    settings.punctuation_cleanup = false;
    settings.high_dpi = false;
    settings.font_subpixel = L"bgr";
    settings.update_mirror_url = L"https://mirror.example/";
    settings.body_italic_style = L"bold_italic";
    settings.show_reviewed_progress = true;
    settings.toggle_key = "F8";
    settings.toggle_enabled = false;
    settings.vector_font_bindings.fill(L"system:测试字体");

    const auto snippet = format_manager_settings_snippet(settings);
    for (const auto key : {
             "font_scale=1.25", "map_label_scale=1.75", "kinsoku_mode=loose",
             "typography_mode=strict", "cjk_latin_spacing=off", "high_dpi=off",
             "font_subpixel=bgr", "combat_zh_punctuation_cleanup=off",
             "body_italic_style=bold_italic", "profile=original", "show_selector=on",
             "toggle_key=F8", "toggle_enabled=off", "mirror_url=https://mirror.example/",
             "show_reviewed_progress=on"})
        SFH_REQUIRE(snippet.find(key) != snippet.npos);
    for (const auto profile : vector_font_profiles) {
        const auto key = std::string(profile) + "=system:测试字体";
        SFH_REQUIRE(snippet.find(key) != snippet.npos);
    }

    ManagerSettings parsed;
    std::wstring error;
    SFH_REQUIRE(parse_manager_settings_snippet(snippet, parsed, error));
    SFH_REQUIRE(parsed.font_scale == settings.font_scale && parsed.map_label_scale == settings.map_label_scale);
    SFH_REQUIRE(parsed.kinsoku_mode == settings.kinsoku_mode && parsed.typography_mode == settings.typography_mode);
    SFH_REQUIRE(parsed.cjk_latin_spacing == settings.cjk_latin_spacing && parsed.language == settings.language);
    SFH_REQUIRE(parsed.show_selector == settings.show_selector &&
                parsed.punctuation_cleanup == settings.punctuation_cleanup);
    SFH_REQUIRE(parsed.high_dpi == settings.high_dpi && parsed.font_subpixel == settings.font_subpixel);
    SFH_REQUIRE(parsed.update_mirror_url == settings.update_mirror_url &&
                parsed.body_italic_style == settings.body_italic_style);
    SFH_REQUIRE(parsed.show_reviewed_progress == settings.show_reviewed_progress &&
                parsed.toggle_key == settings.toggle_key && !parsed.toggle_enabled);
    SFH_REQUIRE(parsed.vector_font_bindings == settings.vector_font_bindings);
}

SFH_TEST(manager_settings_language_hotkey_and_mirror_require_their_sections) {
    SettingsGame game;
    put(game.player, "[general]\n[language]\nprofile=zh-CN\n");
    SFH_REQUIRE(game.load());
    auto& settings = game.settings;
    SFH_REQUIRE(settings.toggle_enabled && settings.toggle_key == "Q");
    SFH_REQUIRE(parse_manager_settings_snippet("[language]\ntoggle_key=F8\ntoggle_enabled=off\n"
        "[update]\nmirror_url=https://mirror.example/\n", settings, game.error));
    SFH_REQUIRE(game.save() && game.load());
    ManagerSettings parsed;
    SFH_REQUIRE(parse_manager_settings_snippet(format_manager_settings_snippet(settings), parsed, game.error));
    SFH_REQUIRE(parsed.toggle_key == "F8" && !parsed.toggle_enabled && parsed.update_mirror_url == L"https://mirror.example/");
    for (const auto invalid : {"[update]\ntoggle_key=Q", "[language]\nmirror_url=", "[update]\nfont_scale=1",
                               "[language]\ntoggle_key=F25", "[language]\ntoggle_enabled=bad"})
        SFH_REQUIRE(!parse_manager_settings_snippet(invalid, parsed, game.error));
}

SFH_TEST(manager_settings_unrelated_changes_preserve_custom_hotkey_and_mirror) {
    SettingsGame game;
    put(game.player, "[general]\r\nfont_scale=1\r\n[language]\r\ntoggle_key=121\r\ntoggle_enabled=on\r\n"
                     "[update]\r\nmirror_url=https://example.test/a?track=beta\r\n");
    SFH_REQUIRE(game.load());
    ManagerSettings draft = game.settings;
    SFH_REQUIRE(parse_manager_settings_snippet("[general]\nfont_scale=1.25\n", draft, game.error));
    SFH_REQUIRE(draft.font_scale == 1.25f && draft.toggle_key == "121" && draft.toggle_enabled);
    game.settings = draft;
    SFH_REQUIRE(game.save() && game.load());
    SFH_REQUIRE(game.settings.toggle_key == "121" && game.settings.toggle_enabled);
    SFH_REQUIRE(game.settings.update_mirror_url == L"https://example.test/a?track=beta");
}

SFH_TEST(manager_settings_body_italic_style_round_trip_and_snippet) {
    SettingsGame game;
    const std::string ini = "[general]\r\nfont_scale=1.15\r\nmap_label_scale=1.5\r\n"
        "body_italic_style=bold_italic\r\n[language]\r\nprofile=zh-CN\r\n"
        "[update]\r\n; 保留镜像注释\r\nmirror_url=https://mirror.example/locale-update.json\r\n";
    put(game.player, ini);
    SFH_REQUIRE(game.load() && game.settings.body_italic_style == L"bold_italic" &&
                game.settings.update_mirror_url == L"https://mirror.example/locale-update.json");

    const auto snippet = format_manager_settings_snippet(game.settings);
    ManagerSettings parsed = game.settings;
    SFH_REQUIRE(parse_manager_settings_snippet(snippet, parsed, game.error));
    SFH_REQUIRE(parsed.body_italic_style == L"bold_italic" &&
                parsed.update_mirror_url == game.settings.update_mirror_url);

    parsed.body_italic_style = L"italic";
    SFH_REQUIRE(save_manager_settings(game.root.wstring(), parsed, game.error) && game.load());
    SFH_REQUIRE(game.settings.body_italic_style == L"italic" &&
                game.settings.update_mirror_url == L"https://mirror.example/locale-update.json");
    const auto saved = contents(game.player);
    SFH_REQUIRE(saved.find("body_italic_style=italic") != saved.npos &&
                saved.find("mirror_url=https://mirror.example/locale-update.json") != saved.npos);

    parsed.body_italic_style = L"invalid";
    SFH_REQUIRE(!save_manager_settings(game.root.wstring(), parsed, game.error) && !game.error.empty());
}

SFH_TEST(manager_settings_existing_player_file_takes_precedence_as_a_whole) {
    SettingsGame game;
    put(game.packaged, "[general]\r\nfont_scale=1.15\r\nmap_label_scale=1.5\r\n");
    put(game.player, "[general]\r\nfont_scale=0.9\r\n");
    SFH_REQUIRE(game.load() && game.settings.map_label_scale == 1.0f && game.settings.font_scale == 0.9f);
    SFH_REQUIRE(contents(game.player) == "[general]\r\nfont_scale=0.9\r\n");
}

SFH_TEST(manager_settings_typography_presets_keep_legacy_compatibility_and_spacing_override) {
    ManagerSettings settings;
    settings.kinsoku_mode = L"loose";
    settings.typography_mode = L"strict";
    settings.cjk_latin_spacing = false;
    std::wstring error;
    SFH_REQUIRE(parse_manager_settings_snippet(
        "[general]\nfont_rendering=sdf\nfont_rendering=legacy-unknown\nfont_scale=1.25\n"
        "[language]\nprofile=original\n", settings, error));
    SFH_REQUIRE(settings.font_scale == 1.25f && settings.language == L"original");
    SFH_REQUIRE(settings.kinsoku_mode == L"loose" && settings.typography_mode == L"strict" &&
                !settings.cjk_latin_spacing);

    SFH_REQUIRE(parse_manager_settings_snippet("[general]\ntypography_mode=off\n", settings, error));
    SFH_REQUIRE(settings.typography_mode == L"off" && !settings.cjk_latin_spacing);
    SFH_REQUIRE(parse_manager_settings_snippet(
        "[general]\ncjk_latin_spacing=on\nkinsoku_mode=STRICT\ntypography_mode=OFF\n", settings, error));
    SFH_REQUIRE(settings.kinsoku_mode == L"strict" && settings.typography_mode == L"off" &&
                settings.cjk_latin_spacing);
    const auto snippet = format_manager_settings_snippet(settings);
    SFH_REQUIRE(snippet.find("font_rendering=") == snippet.npos);
    ManagerSettings reloaded;
    SFH_REQUIRE(parse_manager_settings_snippet(snippet, reloaded, error));
    SFH_REQUIRE(reloaded.kinsoku_mode == L"strict" && reloaded.typography_mode == L"off" &&
                reloaded.cjk_latin_spacing);

    for (const auto invalid : {"kinsoku_mode=wide\n", "typography_mode=unknown\n", "cjk_latin_spacing=true\n"}) {
        SFH_REQUIRE(!parse_manager_settings_snippet(std::string("[general]\nfont_scale=1.5\n") + invalid,
            reloaded, error));
        SFH_REQUIRE(reloaded.font_scale == 1.25f && reloaded.typography_mode == L"off" && reloaded.cjk_latin_spacing);
    }
}

SFH_TEST(manager_settings_font_picker_updates_only_changed_bindings) {
    SettingsGame game;
    const std::string defaults = "[general]\r\nfont_scale=1.234\r\n[vector_fonts]\r\n"
        "Baskerville=\r\nHelvetica=system:Arial\r\n; 注释\r\n[update]\r\nmirror_url=custom\r\n";
    put(game.packaged, defaults);
    const auto previous = game.settings.vector_font_bindings;
    auto bindings = previous;
    bindings[0] = L"file:字体.ttc#1";
    SFH_REQUIRE(save_font_bindings(game.root.wstring(), bindings, previous, game.error));
    auto expected = defaults;
    expected.insert(expected.find("Baskerville=") + 12, "file:字体.ttc#1");
    SFH_REQUIRE(contents(game.player) == expected && contents(game.packaged) == defaults);
    bindings[0] = L"file:字体.ttc#x";
    SFH_REQUIRE(!save_font_bindings(game.root.wstring(), bindings, previous, game.error));
    SFH_REQUIRE(contents(game.player) == expected);
}

SFH_TEST(manager_settings_ignores_standalone_language_and_keeps_bom) {
    SettingsGame game;
    put(game.hook / L"defaults/startup-language.ini", original);
    SFH_REQUIRE(game.load() && game.settings.language == L"zh-CN");
    const std::string packaged = "[general]\nfont_scale=1.8\n[language]\nprofile=zh-CN\n";
    put(game.packaged, packaged);
    SFH_REQUIRE(game.load() && game.settings.language == L"zh-CN" && game.settings.font_scale == 1.8f);
    const std::string player = "\xEF\xBB\xBF[general]\r\nfont_scale=1.50\r\n[fonts]\r\nfont_scale=alias\r\n# 注释";
    put(game.player, player);
    put(game.legacy, original);
    SFH_REQUIRE(game.load() && game.settings.language == L"zh-CN" && game.settings.font_scale == 1.5f);
    game.settings.language = L"zh-CN";
    SFH_REQUIRE(game.save());
    const auto saved = contents(game.player);
    SFH_REQUIRE(saved.starts_with("\xEF\xBB\xBF[general]\r\nfont_scale=1.50\r\n"));
    SFH_REQUIRE(saved.find("[fonts]\r\nfont_scale=alias\r\n# 注释\r\n[language]\r\nprofile=zh-CN") != saved.npos);
    SFH_REQUIRE(contents(game.legacy) == original && contents(game.packaged) == packaged);
    SFH_REQUIRE(game.load() && game.settings.language == L"zh-CN");
}

SFH_TEST(manager_settings_rejected_inputs_and_locked_target_preserve_files) {
    SettingsGame game;
    const std::string before = "[general]\nfont_scale=1\n";
    put(game.player, before);
    for (const auto& bad : {ManagerSettings{0.49f}, ManagerSettings{2.01f}, ManagerSettings{1, 3.01f},
            ManagerSettings{1, std::numeric_limits<float>::infinity()}, ManagerSettings{std::numeric_limits<float>::quiet_NaN()},
            ManagerSettings{.kinsoku_mode = L"invalid"}, ManagerSettings{.typography_mode = L"invalid"},
            ManagerSettings{.language = L"zh"}}) {
        game.settings = bad;
        SFH_REQUIRE(!game.save() && !game.error.empty() && contents(game.player) == before);
    }
    game.settings = {2.0f, 0.5f};
    const HANDLE locked = CreateFileW(game.player.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    SFH_REQUIRE(locked != INVALID_HANDLE_VALUE);
    SFH_REQUIRE(!game.save() && !game.error.empty());
    CloseHandle(locked);
    SFH_REQUIRE(contents(game.player) == before && std::distance(fs::directory_iterator(game.player.parent_path()), {}) == 1);
    SFH_REQUIRE(game.save() && game.error.empty() && game.load() && game.settings.font_scale == 2 && game.settings.map_label_scale == 0.5f);
    for (const auto& damaged : {std::string("\xff\xfe[\0", 4), std::string(65537, ';')}) {
        put(game.player, damaged);
        SFH_REQUIRE(!game.load() && !game.save() && contents(game.player) == damaged);
    }
}
}

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include "sfh/manager_settings.h"
#include "../settings-app/launcher_manager_resource_ids.h"
#include "../settings-app/manager_obb_assets.h"
#include "../settings-app/manager_overlay_ops.h"
#include "../settings-app/manager_font_builder_ui.h"
#include "../settings-app/manager_ui_layout.h"
#include "../settings-app/ui_layout_rects.h"
#include "../settings-app/manager_glyphs.h"
#include "../settings-app/manager_pack_import.h"
#include "../settings-app/manager_page_curl.h"
#include "test_framework.h"
#include "native_test_paths.h"

#include <windows.h>
#include <objbase.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace sfh::launcher {
namespace {
namespace fs = std::filesystem;

struct TempDir {
    fs::path path;
    explicit TempDir(const wchar_t* prefix) {
        static std::uint64_t seq = 0;
        path = fs::temp_directory_path() /
               (std::wstring(prefix) + L"-" + std::to_wstring(GetCurrentProcessId()) + L"-" +
                std::to_wstring(GetTickCount64()) + L"-" + std::to_wstring(++seq));
        SFH_REQUIRE(fs::create_directories(path));
    }
    ~TempDir() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
};

void WriteBytes(const fs::path& p, std::string_view data) {
    fs::create_directories(p.parent_path());
    std::ofstream out(p, std::ios::binary);
    SFH_REQUIRE(out.write(data.data(), static_cast<std::streamsize>(data.size())).flush());
}

std::string ReadBytes(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    SFH_REQUIRE(in);
    return {std::istreambuf_iterator<char>(in), {}};
}

}  // namespace
}  // namespace sfh::launcher

namespace sfh::test {
namespace {

void AppendLe16(std::string& buf, std::uint16_t v) {
    buf.push_back(static_cast<char>(v & 0xFFu));
    buf.push_back(static_cast<char>((v >> 8) & 0xFFu));
}

void AppendLe32(std::string& buf, std::uint32_t v) {
    buf.push_back(static_cast<char>(v & 0xFFu));
    buf.push_back(static_cast<char>((v >> 8) & 0xFFu));
    buf.push_back(static_cast<char>((v >> 16) & 0xFFu));
    buf.push_back(static_cast<char>((v >> 24) & 0xFFu));
}

std::string MakeSingleEntryLocalePak(std::string_view key, std::string_view payload) {
    constexpr std::uint32_t key_offset = 16 + 24;
    const auto data_start = (key_offset + static_cast<std::uint32_t>(key.size()) + 15u) & ~15u;
    const auto size = static_cast<std::uint32_t>(payload.size());
    std::string pak = "SFHPAK01";
    AppendLe32(pak, 1);
    AppendLe32(pak, data_start);
    AppendLe32(pak, key_offset);
    AppendLe32(pak, static_cast<std::uint32_t>(key.size()));
    AppendLe32(pak, data_start);
    AppendLe32(pak, size);
    AppendLe32(pak, size);
    AppendLe32(pak, 0);  // RAW payload.
    pak += key;
    pak.resize(data_start);
    pak += payload;
    return pak;
}

std::uint32_t FixtureZipCrc32(std::string_view content) {
    std::uint32_t crc = 0xffffffffu;
    for (const unsigned char byte : content) {
        crc ^= byte;
        for (int bit = 0; bit < 8; ++bit) {
            crc = (crc & 1u) ? (crc >> 1) ^ 0xedb88320u : crc >> 1;
        }
    }
    return ~crc;
}

}  // namespace

std::string make_locale_update_zip(const std::vector<std::pair<std::string, std::string>>& files, bool deflate) {
    std::string body;
    std::string cd;
    for (const auto& [name, content] : files) {
        const auto crc = FixtureZipCrc32(content);
        std::string packed;
        if (deflate) {
            SFH_REQUIRE(content.size() <= 0xffff);
            const auto size = static_cast<std::uint16_t>(content.size());
            packed += '\x01';  // Final uncompressed block in a raw Deflate stream.
            AppendLe16(packed, size);
            AppendLe16(packed, static_cast<std::uint16_t>(~size));
        }
        packed += content;
        const auto lfh_off = static_cast<std::uint32_t>(body.size());
        AppendLe32(body, 0x04034b50u);
        AppendLe16(body, 20);
        AppendLe16(body, 0x0800u);  // UTF-8 filename flag
        AppendLe16(body, deflate ? 8 : 0);
        AppendLe16(body, 0);
        AppendLe16(body, 0);
        AppendLe32(body, crc);
        AppendLe32(body, static_cast<std::uint32_t>(packed.size()));
        AppendLe32(body, static_cast<std::uint32_t>(content.size()));
        AppendLe16(body, static_cast<std::uint16_t>(name.size()));
        AppendLe16(body, 0);
        body += name;
        body += packed;

        AppendLe32(cd, 0x02014b50u);
        AppendLe16(cd, 20);
        AppendLe16(cd, 20);
        AppendLe16(cd, 0x0800u);
        AppendLe16(cd, deflate ? 8 : 0);
        AppendLe16(cd, 0);
        AppendLe16(cd, 0);
        AppendLe32(cd, crc);
        AppendLe32(cd, static_cast<std::uint32_t>(packed.size()));
        AppendLe32(cd, static_cast<std::uint32_t>(content.size()));
        AppendLe16(cd, static_cast<std::uint16_t>(name.size()));
        AppendLe16(cd, 0);
        AppendLe16(cd, 0);
        AppendLe16(cd, 0);
        AppendLe16(cd, 0);
        AppendLe32(cd, 0);
        AppendLe32(cd, lfh_off);
        cd += name;
    }
    const auto cd_off = static_cast<std::uint32_t>(body.size());
    const auto cd_sz = static_cast<std::uint32_t>(cd.size());
    body += cd;
    AppendLe32(body, 0x06054b50u);
    AppendLe16(body, 0);
    AppendLe16(body, 0);
    AppendLe16(body, static_cast<std::uint16_t>(files.size()));
    AppendLe16(body, static_cast<std::uint16_t>(files.size()));
    AppendLe32(body, cd_sz);
    AppendLe32(body, cd_off);
    AppendLe16(body, 0);
    return body;
}

}  // namespace sfh::test

namespace sfh::launcher {

SFH_TEST(manager_overlay_restores_the_packaged_proxy) {
    TempDir dir(L"sfh-overlay");
    const auto hook = dir.path / L"SorceryFontHook";
    const auto proxy = dir.path / L"version.dll";
    const auto disabled = hook / L"version.dll.disabled";
    std::wstring error;
    wchar_t executable[MAX_PATH];
    SFH_REQUIRE(GetModuleFileNameW(nullptr, executable, MAX_PATH));
    const auto binaries = fs::path(executable).parent_path();
    const auto current = ReadBytes(binaries / L"version.dll");
    const auto vector = hook / L"mods/fonts/vector";
    std::string manifest;
    for (const auto profile : vector_font_profiles)
        manifest += std::string(profile) + "\tfile:body.ttf\t0\t0\t24\t0\n";
    WriteBytes(vector / L"font-profiles.tsv", manifest);
    const auto config = fs::path(__FILEW__).parent_path().parent_path() / L"config";
    fs::copy_file(config / L"font-shared/SorceryFallbackSymbols.ttf", vector / L"body.ttf");
    WriteBytes(hook / L"localization/locale.sfhpak", test::MakeSingleEntryLocalePak("ui-strings.tsv", "exact\tx\ty\n"));
    fs::copy_file(binaries / L"SorceryFontHook.dll", hook / L"SorceryFontHook.dll");
    WriteBytes(proxy, current);
    WriteBytes(disabled, "previous");
    const auto defaults = ReadBytes(config / L"SorceryFontHook.release.ini");
    WriteBytes(hook / L"defaults/mods/SorceryFontHook.ini", defaults);
    SFH_REQUIRE(EnableOverlay(dir.path, error));
    SFH_REQUIRE(DisableOverlay(dir.path, error));
    SFH_REQUIRE(DisableOverlay(dir.path, error));
    SFH_REQUIRE(!IsOverlayEnabled(dir.path) && ReadBytes(disabled) == current);
    SFH_REQUIRE(EnableOverlay(dir.path, error));
    SFH_REQUIRE(!fs::exists(disabled) && ReadBytes(proxy) == current);
    const auto ini = hook / L"mods/SorceryFontHook.ini";
    SFH_REQUIRE(ReadBytes(ini) == defaults);
    WriteBytes(ini, "player");
    WriteBytes(hook / L"defaults/version.dll", current);
    SpellbookApp app(dir.path.wstring());
    SFH_REQUIRE(DisableOverlay(dir.path, error) && app.ReadInstallMode() == AppMode::uninstalled);
    SFH_REQUIRE(EnableOverlay(dir.path, error));
    SFH_REQUIRE(ReadBytes(proxy) == current && ReadBytes(ini) == "player");
    fs::remove(proxy);
    SFH_REQUIRE(app.ReadInstallMode() == AppMode::repair);
    SFH_REQUIRE(EnableOverlay(dir.path, error) && ReadBytes(proxy) == current);
    SFH_REQUIRE(app.ReadInstallMode() == AppMode::installed);
    WriteBytes(proxy, "broken");
    SFH_REQUIRE(EnableOverlay(dir.path, error) && ReadBytes(proxy) == current);
    WriteBytes(vector / L"body.ttf", "OTTO");
    SFH_REQUIRE(!EnableOverlay(dir.path, error) && error.find(L"body.ttf") != error.npos);
    fs::remove(vector / L"body.ttf");
    WriteBytes(hook / L"localization/locale.sfhpak", "broken");
    SFH_REQUIRE(!EnableOverlay(dir.path, error));
    SFH_REQUIRE(error.find(L"body.ttf") != error.npos && error.find(L"locale.sfhpak") != error.npos);
}

SFH_TEST(manager_glyphs_checks_bundled_vector_and_custom_faces) {
    TempDir dir(L"sfh-vector-glyphs");
    const auto config = fs::path(__FILEW__).parent_path().parent_path() / L"config";
    const auto hook = dir.path / L"SorceryFontHook";
    const auto vector = hook / L"mods/fonts/vector";
    fs::create_directories(vector);
    auto journal = config / L"font-profiles/Journal/LikeJianJianTi-Regular-ntgt.ttf";
    if (!fs::is_regular_file(journal)) {
        wchar_t fonts[MAX_PATH]{};
        const auto length = GetEnvironmentVariableW(L"SFH_H4_FONT_DIR", fonts, std::size(fonts));
        SFH_REQUIRE(length && length < std::size(fonts));
        journal = fs::path(fonts) / journal.filename();
    }
    SFH_REQUIRE(fs::is_regular_file(journal) && fs::copy_file(journal, vector / L"bundled.ttf"));
    SFH_REQUIRE(fs::copy_file(config / L"font-shared/FrexSansGB-Bold.ttf", vector / L"fallback.ttf"));
    SFH_REQUIRE(fs::copy_file(config / L"font-shared/SorceryFallbackSymbols.ttf", dir.path / L"custom.ttf"));

    std::string manifest = "fallback\tfile:fallback.ttf#0\r\n";
    for (const auto profile : vector_font_profiles) {
        manifest += profile;
        manifest += profile == "Baskerville-BoldItalic" ? "\tfile:bundled.ttf#0\t1\t1\t24.5\t-0.5\n"
                                                         : "\tfile:bundled.ttf\t0\t0\t24\t0\n";
    }
    WriteBytes(vector / L"font-profiles.tsv", manifest);
    const auto defaults = LoadVectorFontPreviewDefaults(dir.path);
    const auto& bold_italic = defaults[vector_font_profile_index("Baskerville-BoldItalic")];
    SFH_REQUIRE(bold_italic.file == vector / L"bundled.ttf" && bold_italic.bold && bold_italic.italic);

    const auto default_ini = ReadBytes(config / L"SorceryFontHook.release.ini");
    WriteBytes(hook / L"defaults/mods/SorceryFontHook.ini", default_ini);
    const auto bundled = DiagnoseGlyphs(dir.path, std::wstring(L"中★\n\U0001F600"));
    SFH_REQUIRE(bundled.find(L"已读取 9 款字体，检查 3 个字符。") != bundled.npos);
    SFH_REQUIRE(bundled.find(L"缺字 1 处，部分字体缺字 0 处，待确认 0 处。") != bundled.npos);
    SFH_REQUIRE(bundled.find(L"U+1F600　缺字　第 2 行，第 1 列") != bundled.npos);

    const auto pack = hook / L"localization/locale.sfhpak";
    WriteBytes(pack, test::MakeSingleEntryLocalePak("font-coverage.txt", "中★\U0001F600\n"));
    const auto coverage = DiagnoseGlyphs(dir.path, std::nullopt);
    SFH_REQUIRE(coverage.find(L"缺字 1 处") != coverage.npos && coverage.find(L"U+1F600") != coverage.npos);
    WriteBytes(pack, "bad");
    SFH_REQUIRE(DiagnoseGlyphs(dir.path, std::nullopt).starts_with(L"检查未完成"));
    WriteBytes(dir.path / L"Localization/模版句/story.json",
               R"([{"key":"intro","original":"China","translation":"中","stage":1}])");
    WriteBytes(dir.path / L"Localization/完整句/story.json",
               R"([{"key":"retired","original":"Old","translation":"旧","stage":1}])");
    const auto scan = DiagnoseGlyphs(dir.path, std::nullopt);
    SFH_REQUIRE(scan.find(L"检查 1 个字符。共 1 条有效译文。") != scan.npos);

    auto player_ini = default_ini;
    const auto binding = player_ini.find("Baskerville=", player_ini.find("[vector_fonts]"));
    SFH_REQUIRE(binding != player_ini.npos);
    player_ini.insert(binding + std::string_view("Baskerville=").size(), "file:custom.ttf#0");
    WriteBytes(hook / L"mods/SorceryFontHook.ini", player_ini);
    const auto custom = DiagnoseGlyphs(dir.path, std::wstring(L"中"));
    SFH_REQUIRE(custom.find(L"缺字 0 处，部分字体缺字 1 处，待确认 0 处。") != custom.npos);
    SFH_REQUIRE(custom.find(L"U+4E2D　部分字体缺字") != custom.npos);
}

SFH_TEST(manager_settings_extended_toggles_and_snippet_sync) {
    TempDir dir(L"sfh-ext-settings");
    const fs::path release_ini = fs::path(__FILEW__).parent_path().parent_path() / L"config\\SorceryFontHook.release.ini";
    const std::string defaults = ReadBytes(release_ini);
    WriteBytes(dir.path / L"SorceryFontHook\\defaults\\mods\\SorceryFontHook.ini", defaults);
    WriteBytes(dir.path / L"SorceryFontHook\\mods\\SorceryFontHook.ini", defaults);

    ManagerSettings s;
    std::wstring err;
    SFH_REQUIRE(load_manager_settings(dir.path.wstring(), s, err));
    SFH_REQUIRE(s.show_selector.has_value() && !*s.show_selector);
    SFH_REQUIRE(s.punctuation_cleanup.has_value() && *s.punctuation_cleanup);
    SFH_REQUIRE(s.high_dpi == true && s.font_subpixel == L"off");
    SFH_REQUIRE(s.kinsoku_mode == L"strict" && s.typography_mode == L"standard" && s.cjk_latin_spacing);

    // Toggle switches & verify both [general] and [punctuation] update cleanly while preserving other sections
    s.show_selector = true;
    s.punctuation_cleanup = false;
    s.font_scale = 1.25f;
    s.map_label_scale = 1.75f;
    s.kinsoku_mode = L"loose";
    s.typography_mode = L"strict";
    s.cjk_latin_spacing = false;
    s.body_italic_style = L"bold_italic";
    s.high_dpi = false;
    s.font_subpixel = L"rgb";
    s.language = L"original";
    SFH_REQUIRE(save_manager_settings(dir.path.wstring(), s, err));

    const std::string saved_ini = ReadBytes(dir.path / L"SorceryFontHook\\mods\\SorceryFontHook.ini");
    SFH_REQUIRE(saved_ini.find("show_selector=on") != std::string::npos);
    SFH_REQUIRE(saved_ini.find("combat_zh_punctuation_cleanup=off") != std::string::npos);
    SFH_REQUIRE(saved_ini.find("[punctuation]\r\nenabled=off") != std::string::npos);
    SFH_REQUIRE(saved_ini.find("[spirit_names]") != std::string::npos);
    SFH_REQUIRE(saved_ini.find("high_dpi=off") != std::string::npos &&
                saved_ini.find("font_subpixel=rgb") != std::string::npos);
    ManagerSettings reloaded;
    SFH_REQUIRE(load_manager_settings(dir.path.wstring(), reloaded, err));
    SFH_REQUIRE(reloaded.kinsoku_mode == L"loose" && reloaded.typography_mode == L"strict");
    SFH_REQUIRE(!reloaded.cjk_latin_spacing);
    SFH_REQUIRE(reloaded.body_italic_style == L"bold_italic" && reloaded.language == L"original");

    // 2-way INI snippet round-trip
    const std::string snippet = format_manager_settings_snippet(s);
    for (const auto key : {"high_dpi=off", "font_subpixel=rgb", "kinsoku_mode=loose",
                          "typography_mode=strict", "cjk_latin_spacing=off", "font_scale=1.25",
                          "map_label_scale=1.75", "combat_zh_punctuation_cleanup=off",
                          "body_italic_style=bold_italic", "profile=original", "show_selector=on",
                          "toggle_key=Q", "toggle_enabled=on", "mirror_url=",
                          "show_reviewed_progress=off", "[vector_fonts]"})
        SFH_REQUIRE(snippet.find(key) != snippet.npos);
    ManagerSettings parsed;
    SFH_REQUIRE(parse_manager_settings_snippet(snippet, parsed, err));
    SFH_REQUIRE(std::fabs(parsed.font_scale - 1.25f) < 0.001f);
    SFH_REQUIRE(std::fabs(parsed.map_label_scale - 1.75f) < 0.001f);
    SFH_REQUIRE(parsed.show_selector == true);
    SFH_REQUIRE(parsed.punctuation_cleanup == false);
    SFH_REQUIRE(parsed.kinsoku_mode == L"loose" && parsed.typography_mode == L"strict");
    SFH_REQUIRE(!parsed.cjk_latin_spacing);
    SFH_REQUIRE(parsed.body_italic_style == L"bold_italic" && parsed.language == L"original");
    SFH_REQUIRE(parsed.high_dpi == false && parsed.font_subpixel == L"rgb");
    SFH_REQUIRE(parse_manager_settings_snippet("[general]\ntypography_mode=off\n", parsed, err));
    SFH_REQUIRE(parsed.typography_mode == L"off" && !parsed.cjk_latin_spacing);
    SFH_REQUIRE(parse_manager_settings_snippet("[general]\ntypography_mode=off\ncjk_latin_spacing=on\n", parsed, err));
    SFH_REQUIRE(parsed.typography_mode == L"off" && parsed.cjk_latin_spacing);

    // Invalid snippet rejected cleanly
    SFH_REQUIRE(!parse_manager_settings_snippet("[general]\nfont_scale=9.99\n", parsed, err));
    SFH_REQUIRE(!err.empty());

    // Packaged defaults loader returns release defaults
    ManagerSettings def_s;
    SFH_REQUIRE(load_default_manager_settings(dir.path.wstring(), def_s, err));
    SFH_REQUIRE(std::fabs(def_s.font_scale - 1.15f) < 0.001f);
    SFH_REQUIRE(std::fabs(def_s.map_label_scale - 1.50f) < 0.001f);
    SFH_REQUIRE(def_s.show_selector == false);
    SFH_REQUIRE(def_s.kinsoku_mode == L"strict" && def_s.typography_mode == L"standard" && def_s.cjk_latin_spacing);
}

SFH_TEST(manager_pack_import_rejects_loose_files_and_unsafe_paths) {
    TempDir dir(L"sfh-pack-import");
    const auto resource = dir.path / L"SorceryFontHook";
    const auto old_json = dir.path / L"Localization/story.json";
    const auto pak = resource / L"localization/locale.sfhpak";
    WriteBytes(pak, "installed");
    WriteBytes(old_json, "old source");
    const auto zip_path = dir.path / L"SorceryFontHook-LocaleUpdate.zip";
    WriteBytes(zip_path, test::make_locale_update_zip({
        {"update.manifest.json", R"({"version":"invalid"})"},
        {"localization/payload/common/Story.json.raw", "data"},
    }, true));
    SFH_REQUIRE(!ImportLocalizationPack(dir.path, zip_path, test::game_directory() / L"zlib1.dll").ok);
    const auto source = dir.path / L"update-folder";
    WriteBytes(source / L"localization/payload/common/Story.json.raw", "data");
    SFH_REQUIRE(!ImportLocalizationPack(dir.path, source).ok);
    SFH_REQUIRE(ReadBytes(pak) == "installed" && ReadBytes(old_json) == "old source");
    const auto legacy = ImportLocalizationPack(dir.path, old_json);
    SFH_REQUIRE(!legacy.ok && legacy.error == L"请导入作者发布的权威译文更新包（LocaleUpdate.zip）");
    const fs::path bad_zip = dir.path / L"evil.zip";
    WriteBytes(bad_zip, test::make_locale_update_zip({{"localization/payload/../../escape", "blocked"}}, false));
    SFH_REQUIRE(!ImportLocalizationPack(dir.path, bad_zip).ok);
    SFH_REQUIRE(!fs::exists(dir.path / L"escape"));
}

SFH_TEST(manager_pack_import_requires_packed_ui_strings) {
    TempDir dir(L"sfh-pack-ui-strings");
    const auto resource = dir.path / L"SorceryFontHook";
    const auto pak = resource / L"localization/locale.sfhpak";
    const auto receipt = resource / L"localization/update.manifest.json";
    const auto texture = resource / L"mods/textures/zh/test.png";
    const auto installed_pak = test::MakeSingleEntryLocalePak("ui-strings.tsv", "exact\tCancel\t取消\n");
    WriteBytes(pak, installed_pak);
    WriteBytes(receipt, R"({"version":"installed"})");
    WriteBytes(texture, "installed texture");

    const auto zip = dir.path / L"LocaleUpdate.zip";
    const auto import_pak = [&](const std::string& package) {
        WriteBytes(zip, test::make_locale_update_zip({
            {"update.manifest.json", R"({"version":"update"})"},
            {"localization/locale.sfhpak", package},
            {"localization/textures/test.png", "updated texture"},
        }, false));
        return ImportLocalizationPack(dir.path, zip);
    };

    const auto old_pak = test::MakeSingleEntryLocalePak("common/Story.json", R"({"name":"ui-strings.tsv"})");
    const auto old = import_pak(old_pak);
    SFH_REQUIRE(!old.ok && old.error == L"该译文更新包为旧版格式，与当前程序不兼容，已保留现有译文。");
    SFH_REQUIRE(ReadBytes(pak) == installed_pak);
    SFH_REQUIRE(ReadBytes(receipt) == R"({"version":"installed"})");
    SFH_REQUIRE(ReadBytes(texture) == "installed texture");

    const auto new_pak = test::MakeSingleEntryLocalePak("ui-strings.tsv", "exact\tSave\t保存\n");
    const auto updated = import_pak(new_pak);
    SFH_REQUIRE(updated.ok && updated.files_imported == 2);
    SFH_REQUIRE(ReadBytes(pak) == new_pak);
    SFH_REQUIRE(ReadBytes(receipt) == R"({"version":"update"})");
    SFH_REQUIRE(ReadBytes(texture) == "updated texture");
    const auto original = ReadBytes(zip);
    for (const auto marker : {"update\"}", "Save", "updated texture"}) {
        auto corrupt = original;
        corrupt.at(corrupt.find(marker)) ^= 1;
        WriteBytes(zip, corrupt);
        SFH_REQUIRE(!ImportLocalizationPack(dir.path, zip).ok);
        SFH_REQUIRE(ReadBytes(pak) == new_pak && ReadBytes(texture) == "updated texture");
    }
}

SFH_TEST(manager_pack_import_reports_progress_for_zip_and_directory) {
    TempDir dir(L"sfh-pack-progress");
    const auto zlib = test::game_directory() / L"zlib1.dll";
    const auto content = test::MakeSingleEntryLocalePak("ui-strings.tsv", "exact\tSave\tSave\n");
    const std::vector<std::pair<std::string, std::string>> files{
        {"update.manifest.json", R"({"version":"update"})"},
        {"localization/locale.sfhpak", content},
        {"localization/textures/test.png", "texture"},
    };
    const auto zip = dir.path / L"LocaleUpdate.zip";
    const auto folder = dir.path / L"folder";
    WriteBytes(zip, test::make_locale_update_zip(files, true));
    for (const auto& [name, bytes] : files) WriteBytes(folder / name, bytes);

    for (const auto& [source, first_stage] : {std::pair{zip, PackImportStage::extract},
                                             std::pair{folder, PackImportStage::read}}) {
        const auto game = dir.path / source.stem();
        fs::create_directories(game);
        const auto pak = game / L"SorceryFontHook/localization/locale.sfhpak";
        const auto receipt = pak.parent_path() / L"update.manifest.json";
        std::vector<std::pair<PackImportStage, double>> updates;
        updates.reserve(16);
        bool receipt_published_at_completion = false;
        const auto imported = ImportLocalizationPack(game, source, zlib, [&](PackImportStage stage, double fraction) {
            updates.emplace_back(stage, fraction);
            if (stage == PackImportStage::write && fraction == 1.0) {
                std::error_code ec;
                receipt_published_at_completion = fs::is_regular_file(receipt, ec);
            }
        });
        SFH_REQUIRE(imported.ok && imported.files_imported == 2);
        SFH_REQUIRE(receipt_published_at_completion && ReadBytes(pak) == content);
        SFH_REQUIRE(updates.size() > 4);
        SFH_REQUIRE(updates.front().first == first_stage && updates.front().second == 0.0);
        SFH_REQUIRE(updates.back().first == PackImportStage::write && updates.back().second == 1.0);
        SFH_REQUIRE(std::ranges::is_sorted(updates));
        const auto write_start = std::ranges::find_if(updates, [](const auto& update) {
            return update.first == PackImportStage::write;
        });
        SFH_REQUIRE(write_start - updates.begin() >= 3);
        SFH_REQUIRE((write_start - 1)->second == 1.0 && write_start->second == 0.0);
        SFH_REQUIRE((write_start + 1)->second > 0.0 && (write_start + 1)->second < 1.0);
    }

    const auto blocked = dir.path / L"blocked";
    fs::create_directories(blocked / L"SorceryFontHook/localization/update.manifest.json");
    double last_write = -1.0;
    const auto failed = ImportLocalizationPack(blocked, zip, zlib, [&](PackImportStage stage, double fraction) noexcept {
        if (stage == PackImportStage::write) last_write = fraction;
    });
    SFH_REQUIRE(!failed.ok && last_write > 0.0 && last_write < 1.0);
    SFH_REQUIRE(!fs::exists(blocked / L"SorceryFontHook/localization/locale.sfhpak"));
}

SFH_TEST(manager_pack_import_real_zip_timing) {
    wchar_t zip[32768];
    wchar_t copy[32768];
    const auto zip_length = GetEnvironmentVariableW(L"SFH_IMPORT_BENCHMARK_ZIP", zip, std::size(zip));
    const auto copy_length = GetEnvironmentVariableW(L"SFH_IMPORT_BENCHMARK_GAME", copy, std::size(copy));
    if (!zip_length && !copy_length) return;
    SFH_REQUIRE(zip_length && zip_length < std::size(zip) && copy_length && copy_length < std::size(copy));
    const auto root = fs::canonical(copy);
    const auto temp = fs::canonical(fs::temp_directory_path());
    // The benchmark imports into a caller-supplied disposable copy.
    SFH_REQUIRE(root.parent_path() == temp);
    const auto archive = fs::canonical(zip);
    SFH_REQUIRE(fs::is_regular_file(archive) && archive.extension() == L".zip");
    const auto started = std::chrono::steady_clock::now();
    const auto imported = ImportLocalizationPack(root, archive);
    const auto elapsed = std::chrono::duration<double, std::milli>(
        std::chrono::steady_clock::now() - started).count();
    if (!imported.ok) std::fwprintf(stderr, L"%ls\n", imported.error.c_str());
    SFH_REQUIRE(imported.ok);
    std::printf("IMPORT_BENCHMARK ms=%.2f files=%zu\n", elapsed, imported.files_imported);
}

SFH_TEST(manager_ui_split_layout_preserves_page_hits) {
    using namespace ui_layout;
    SFH_REQUIRE(kBookW == 1365.0f && kBookH == 1024.0f);
    SpellbookApp app(L"");
    app.mode = AppMode::installed;
    app.spread = 1;
    static_assert(std::size(kPage1SettingRows) == 7 && std::size(kSettingsSwitches) == 2);
    static_assert(kSettingsSwitches[0].id == HitId::p1_sw_high_dpi && kSettingsSwitches[1].id == HitId::p1_sw_reviewed);
    float previous_bottom = kPageH * 0.172f;
    for (const auto& row : kPage1SettingRows) {
        const auto first = row.SegmentBounds(0);
        SFH_REQUIRE(first.t > previous_bottom && first.l > kPageW * 0.195f + 100.0f);
        float previous_right = first.l;
        for (size_t i = 0; i < row.segments.size(); ++i) {
            const auto box = row.SegmentBounds(i);
            SFH_REQUIRE(box.l >= previous_right - 0.001f && box.r <= kPageW * 0.852f + 0.001f);
            SFH_REQUIRE(app.HitTest((box.l + box.r) * 0.5f, row.y) == row.segments[i].id);
            previous_right = box.r;
        }
        previous_bottom = first.b;
    }
    const auto hit_center = [&](RectF box) {
        return app.HitTest((box.l + box.r) * 0.5f, (box.t + box.b) * 0.5f);
    };
    for (const auto& control : kSettingsSwitches) {
        SFH_REQUIRE(control.row.t > previous_bottom && hit_center(control.row) == control.id);
        previous_bottom = control.row.b;
    }
    for (const auto& link : kPage1Links) SFH_REQUIRE(hit_center(link.bounds) == link.id);
    for (size_t i : {0u, 2u}) {
        const auto left = kPage1Links[i].bounds;
        const auto right = kPage1Links[i + 1].bounds;
        SFH_REQUIRE(left.t > previous_bottom && left.t == right.t && left.b == right.b && left.r < right.l);
        previous_bottom = left.b;
    }
    SFH_REQUIRE(previous_bottom < kSettingsRevert.t && previous_bottom < kSettingsSave.t);
    SFH_REQUIRE(app.HitTest(kSpineX + kGlyphBox.l + 10.0f, kGlyphBox.t + 10.0f) == HitId::p1_glyph_box);
    app.mode = AppMode::busy;
    SFH_REQUIRE(app.HitTest(kSpineX + kGlyphBox.l + 10.0f, kGlyphBox.t + 10.0f) == HitId::none);
    SFH_REQUIRE(app.HitTest(ui_layout::kWindowCloseCenter.x, ui_layout::kWindowCloseCenter.y) == HitId::win_close);
}

SFH_TEST(manager_ui_hotkey_and_mirror_segments_sync_ini_and_dirty_pages) {
    SpellbookApp app(L"");
    app.hwnd = CreateWindowExW(0, L"STATIC", L"", WS_POPUP, 0, 0, 1365, 1024,
                               nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    SFH_REQUIRE(app.hwnd != nullptr);
    app.mode = AppMode::installed;
    app.spread = 1;
    const auto& toggle = kPage1SettingRows[5];
    const auto& mirror = kPage1SettingRows[6];
    const auto click = [&](RectF box) {
        const auto raster = ClientRaster(app.hwnd);
        const auto p = raster.PageTransform(false).TransformPoint({(box.l + box.r) * 0.5f, (box.t + box.b) * 0.5f});
        app.HandleLButtonDown(static_cast<int>(raster.origin.x + std::lround(p.x)),
                              static_cast<int>(raster.origin.y + std::lround(p.y)));
    };
    const auto start = [&](std::string_view snippet) {
        std::wstring error;
        SFH_REQUIRE(parse_manager_settings_snippet(snippet, app.draft, error));
        app.saved_settings = app.draft;
        app.SyncIniTextFromDraft();
        app.dirty_p1_left = app.dirty_p1_right = false;
        SFH_REQUIRE(!app.HasUnsavedSettings());
    };
    start("[language]\ntoggle_key=F10\ntoggle_enabled=on\n[update]\nmirror_url=https://example.test/github/\n");
    const auto& subpixel = kPage1SettingRows[1];
    click(subpixel.SegmentBounds(1));
    SFH_REQUIRE(app.draft.font_subpixel == L"rgb" &&
                app.ini_text.find(L"font_subpixel=rgb") != app.ini_text.npos && app.HasUnsavedSettings());
    click(subpixel.SegmentBounds(2));
    SFH_REQUIRE(app.draft.font_subpixel == L"bgr" && app.ini_text.find(L"font_subpixel=bgr") != app.ini_text.npos);
    click(subpixel.SegmentBounds(0));
    SFH_REQUIRE(app.draft.font_subpixel == L"off" && !app.HasUnsavedSettings());
    click(ui_layout::kSettingsSwitches[0].row);
    SFH_REQUIRE(app.draft.high_dpi == false && app.ini_text.find(L"high_dpi=off") != app.ini_text.npos &&
                app.HasUnsavedSettings());
    click(subpixel.SegmentBounds(2));
    click(ui_layout::kSettingsRevert);
    SFH_REQUIRE(!app.HasUnsavedSettings() && app.ini_text.find(L"high_dpi=on\r\nfont_subpixel=off") != app.ini_text.npos);
    SFH_REQUIRE(toggle.segments.size() == 2 && mirror.segments.size() == 2);
    SFH_REQUIRE(toggle.IsSelected(app.draft, toggle.segments[1]) && !toggle.IsSelected(app.draft, toggle.segments[0]));
    SFH_REQUIRE(ui_layout::ToggleKeySegmentLabel(app.draft.toggle_key, false) == L"F10");
    SFH_REQUIRE(mirror.IsSelected(app.draft, mirror.segments[1]) && !mirror.IsSelected(app.draft, mirror.segments[0]));
    SFH_REQUIRE(ui_layout::MirrorSegmentLabel(app.draft.update_mirror_url) == L"自定义");
    click(kPage1SettingRows[3].SegmentBounds(1));
    SFH_REQUIRE(app.draft.toggle_key == "F10" && app.draft.update_mirror_url == L"https://example.test/github/");
    SFH_REQUIRE(app.ini_text.find(L"toggle_key=F10") != app.ini_text.npos);
    SFH_REQUIRE(app.ini_text.find(L"mirror_url=https://example.test/github/") != app.ini_text.npos);
    click(toggle.SegmentBounds(0));
    SFH_REQUIRE(!app.draft.toggle_enabled && app.draft.toggle_key == "F10" && !app.capturing_toggle_key);
    SFH_REQUIRE(app.ini_text.find(L"toggle_enabled=off") != app.ini_text.npos);
    click(toggle.SegmentBounds(1));
    SFH_REQUIRE(app.draft.toggle_enabled && app.draft.toggle_key == "F10" && !app.capturing_toggle_key);
    click(toggle.SegmentBounds(1));
    SFH_REQUIRE(app.capturing_toggle_key);
    SFH_REQUIRE(ui_layout::ToggleKeySegmentLabel(app.draft.toggle_key, app.capturing_toggle_key) == L"请按键…");
    SFH_REQUIRE(app.HandleToggleKeyCapture(VK_SHIFT) && app.capturing_toggle_key);
    SFH_REQUIRE(app.HandleToggleKeyCapture(VK_ESCAPE) && !app.capturing_toggle_key && app.draft.toggle_key == "F10");
    click(toggle.SegmentBounds(1));
    SFH_REQUIRE(app.capturing_toggle_key && app.HandleToggleKeyCapture(VK_F8) && !app.capturing_toggle_key);
    SFH_REQUIRE(app.draft.toggle_enabled && app.draft.toggle_key == "F8");
    SFH_REQUIRE(app.ini_text.find(L"toggle_key=F8") != app.ini_text.npos);
    SFH_REQUIRE(app.dirty_p1_left && app.dirty_p1_right && app.HasUnsavedSettings());

    start("[language]\ntoggle_key=f8\ntoggle_enabled=on\n[update]\nmirror_url=https://ghfast.top\n");
    SFH_REQUIRE(ui_layout::ToggleKeySegmentLabel(app.draft.toggle_key, false) == L"F8");
    SFH_REQUIRE(ui_layout::MirrorSegmentLabel(app.draft.update_mirror_url) == L"镜像1");
    click(mirror.SegmentBounds(1));
    SFH_REQUIRE(app.draft.update_mirror_url == kMirrorPresets[1].url);
    SFH_REQUIRE(ui_layout::MirrorSegmentLabel(app.draft.update_mirror_url) == L"镜像2");
    click(mirror.SegmentBounds(1));
    SFH_REQUIRE(app.draft.update_mirror_url == kMirrorPresets[2].url);
    SFH_REQUIRE(ui_layout::MirrorSegmentLabel(app.draft.update_mirror_url) == L"镜像3");
    click(mirror.SegmentBounds(1));
    SFH_REQUIRE(app.draft.update_mirror_url == kMirrorPresets[0].url);
    SFH_REQUIRE(ui_layout::MirrorSegmentLabel(app.draft.update_mirror_url) == L"镜像1");
    click(mirror.SegmentBounds(0));
    SFH_REQUIRE(app.draft.update_mirror_url.empty() && mirror.IsSelected(app.draft, mirror.segments[0]));
    SFH_REQUIRE(ui_layout::MirrorSegmentLabel(app.draft.update_mirror_url) == L"镜像1");
    click(mirror.SegmentBounds(1));
    SFH_REQUIRE(app.draft.update_mirror_url == kMirrorPresets[0].url && mirror.IsSelected(app.draft, mirror.segments[1]));
    SFH_REQUIRE(app.dirty_p1_left && app.dirty_p1_right && app.HasUnsavedSettings());
    app.RevertDraftSettings();
    SFH_REQUIRE(app.draft.toggle_key == "f8" && app.draft.update_mirror_url == L"https://ghfast.top");
    SFH_REQUIRE(!app.HasUnsavedSettings());
    DestroyWindow(app.hwnd);
    app.hwnd = nullptr;
}

SFH_TEST(manager_ui_book_preview_slots_and_styles) {
    using namespace ui_layout;
    SFH_REQUIRE(vector_font_profiles[kMapFlagPreviewSlot] == "Baskerville-Bold");
    SFH_REQUIRE(vector_font_profiles[kBattleHintPreviewSlot] == "Baskerville-BoldItalic");
    for (const auto profile : vector_font_profiles) {
        const auto [bold, italic] = BookPreviewLineStyle(vector_font_profile_index(profile));
        SFH_REQUIRE(bold == (profile == "Baskerville-Bold" || profile == "Baskerville-BoldItalic" ||
                            profile == "Helvetica-Bold"));
        SFH_REQUIRE(italic == (profile == "Baskerville-Italic" || profile == "Baskerville-BoldItalic" ||
                              profile == "Helvetica-Oblique"));
    }
}

SFH_TEST(manager_ui_book_window_rect_preserves_aspect_in_all_sizing_directions) {
    constexpr RECT work{-1600, 100, 0, 1000};
    constexpr SIZE pad{16, 38};
    constexpr SIZE minimum{720, 540};
    struct Direction { WPARAM edge; bool left; bool top; };
    constexpr Direction directions[]{
        {WMSZ_LEFT, true, false}, {WMSZ_RIGHT, false, false}, {WMSZ_TOP, false, true}, {WMSZ_BOTTOM, false, false},
        {WMSZ_TOPLEFT, true, true}, {WMSZ_TOPRIGHT, false, true}, {WMSZ_BOTTOMLEFT, true, false}, {WMSZ_BOTTOMRIGHT, false, false},
    };
    for (const auto [edge, left, top] : directions) {
        const auto check = [&](RECT rect) {
            const RECT input = rect;
            ConstrainBookWindowRect(rect, edge, work, pad, minimum);
            const LONG width = rect.right - rect.left - pad.cx;
            const LONG height = rect.bottom - rect.top - pad.cy;
            const double aspect = static_cast<double>(kBookW) / kBookH;
            SFH_REQUIRE(std::abs(height - width / aspect) <= 1.0);
            SFH_REQUIRE(std::abs(width - height * aspect) <= 1.0);
            const auto raster = BookRaster::Fit(width, height);
            SFH_REQUIRE(!raster.origin.x && !raster.origin.y);
            SFH_REQUIRE(raster.pixels.width == raster.client.width && raster.pixels.height == raster.client.height);
            SFH_REQUIRE(width >= minimum.cx && height >= minimum.cy);
            SFH_REQUIRE(rect.left >= work.left && rect.top >= work.top && rect.right <= work.right && rect.bottom <= work.bottom);
            SFH_REQUIRE(left ? rect.right == input.right : rect.left == input.left);
            SFH_REQUIRE(top ? rect.bottom == input.bottom : rect.top == input.top);
            return SIZE{width, height};
        };
        check({-1300, 200, -300, 840});
        const LONG x = left ? -120 : -1480;
        const LONG y = top ? 900 : 200;
        const auto minRect = check({left ? x - 60 : x, top ? y - 20 : y, left ? x : x + 60, top ? y : y + 20});
        SFH_REQUIRE(minRect.cx == minimum.cx && minRect.cy == minimum.cy);
        const auto maxRect = check({left ? x - 2100 : x, top ? y - 1600 : y, left ? x : x + 2100, top ? y : y + 1600});
        SFH_REQUIRE(maxRect.cx > minimum.cx && maxRect.cy > minimum.cy);
    }
    // Corner drags stay strictly monotonic without oscillating back toward the start size.
    LONG prev_grow = 0;
    for (LONG step = 0; step <= 80; step += 8) {
        const auto sized = [&](RECT r) {
            ConstrainBookWindowRect(r, WMSZ_BOTTOMRIGHT, work, pad, minimum);
            return r.right - r.left;
        }({-1500, 150, -500 + step, 900 + step / 4});
        SFH_REQUIRE(sized >= prev_grow);
        prev_grow = sized;
    }
    LONG prev_shrink = 10000;
    for (LONG step = 0; step <= 160; step += 16) {
        const auto sized = [&](RECT r) {
            ConstrainBookWindowRect(r, WMSZ_BOTTOMRIGHT, work, pad, minimum);
            return r.right - r.left;
        }({-1500, 150, -500 - step, 900});
        SFH_REQUIRE(sized <= prev_shrink);
        prev_shrink = sized;
    }
    SFH_REQUIRE(prev_shrink < 1000);
}

SFH_TEST(manager_obb_embedded_book_pages_decode_at_native_jpeg_size) {
    const HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    constexpr unsigned ids[]{
        IDR_SFH_SP1_LEFT, IDR_SFH_SP2_LEFT, IDR_SFH_SP2_RIGHT,
        IDR_SFH_SPELLBOOK_04_LEFT, IDR_SFH_SPELLBOOK_05_RIGHT, IDR_SFH_SPELLBOOK_06_LEFT,
        IDR_SFH_SPELLBOOK_07_RIGHT, IDR_SFH_SPELLBOOK_11_LEFT, IDR_SFH_SPELLBOOK_13_RIGHT,
    };
    for (const unsigned id : ids) {
        std::span<const std::uint8_t> bytes;
        SFH_REQUIRE(LoadModuleRcData(id, bytes) && bytes.size() > 2 && bytes[0] == 0xff && bytes[1] == 0xd8);
        DecodedImage image;
        SFH_REQUIRE(DecodeWicImage(bytes, true, image));
        SFH_REQUIRE(image.valid() && image.premultiplied && image.width == 683 && image.height == 1024);
    }
    if (SUCCEEDED(hr)) CoUninitialize();
}

SFH_TEST(manager_ui_fit_preserves_scaled_hits_and_rejects_letterbox) {
    using namespace ui_layout;
    SpellbookApp app(L"");
    app.mode = AppMode::installed;
    app.spread = 1;
    for (const auto size : {D2D1::SizeU(1280, 800), D2D1::SizeU(1920, 1200), D2D1::SizeU(1280, 1200)}) {
        const auto raster = BookRaster::Fit(size.width, size.height);
        SFH_REQUIRE(raster.client.width == size.width && raster.client.height == size.height);
        SFH_REQUIRE(raster.origin.x == static_cast<LONG>((size.width - raster.pixels.width) / 2));
        SFH_REQUIRE(raster.origin.y == static_cast<LONG>((size.height - raster.pixels.height) / 2));
        SFH_REQUIRE(raster.origin.x > 0 || raster.origin.y > 0);
        if (size.width == 1280 && size.height == 800) {
            SFH_REQUIRE(raster.pixels.width == 1066 && raster.pixels.height == 800);
            SFH_REQUIRE(raster.origin.x == 107 && raster.origin.y == 0);
        }
        const auto hit = [&](Vec2 pixel) {
            const auto p = ClientToBook(raster, static_cast<int>(std::lround(pixel.x)),
                                        static_cast<int>(std::lround(pixel.y)));
            return app.HitTest(p.x, p.y);
        };
        const auto hit_page = [&](bool right, RectF bounds) {
            const auto p = raster.PageTransform(right).TransformPoint({(bounds.l + bounds.r) * 0.5f,
                                                                      (bounds.t + bounds.b) * 0.5f});
            return hit({p.x + raster.origin.x, p.y + raster.origin.y});
        };
        SFH_REQUIRE(hit_page(false, kSettingsSwitches[0].row) == HitId::p1_sw_high_dpi);
        SFH_REQUIRE(hit_page(true, kGlyphBox) == HitId::p1_glyph_box);
        SFH_REQUIRE(hit_page(true, kIniBox) == HitId::p1_ini_box);
        SFH_REQUIRE(hit({raster.origin.x + kWindowMinCenter.x * raster.pixels.width / kBookW,
                         raster.origin.y + kWindowMinCenter.y * raster.pixels.height / kBookH}) == HitId::win_min);
        SFH_REQUIRE(app.HitTest(-1.0f, kBookH * 0.5f) == HitId::none);
        SFH_REQUIRE(app.HitTest(kBookW + 1.0f, kBookH * 0.5f) == HitId::none);
        SFH_REQUIRE(hit({static_cast<float>(raster.origin.x) - 1.0f, size.height * 0.5f}) == HitId::none);
        SFH_REQUIRE(hit({size.width * 0.5f, static_cast<float>(raster.origin.y) - 1.0f}) == HitId::none);
    }
}

SFH_TEST(manager_ui_split_raster_preserves_spine_and_page_bounds) {
    for (const UINT width : {1365u, 1060u, 2049u}) {
        const BookRaster raster{D2D1::SizeU(width, 1024)};
        SFH_REQUIRE(raster.PagePixels(false).width + raster.PagePixels(true).width == width);
        SFH_REQUIRE(raster.PageBounds(false).right == raster.PageBounds(true).left);
        const auto left_edge = raster.PageTransform(false).TransformPoint(D2D1::Point2F(kPageW, 0));
        const auto right_edge = raster.PageTransform(true).TransformPoint(D2D1::Point2F(0, 0));
        SFH_REQUIRE(std::fabs(left_edge.x - right_edge.x) < 0.001f);
        const auto curl_edge = raster.CurlTransform().TransformPoint(D2D1::Point2F(kSpineX, 0));
        SFH_REQUIRE(std::fabs(curl_edge.x - right_edge.x) < 0.001f);
    }
}

SFH_TEST(manager_ui_split_font_picker_preserves_scroll_and_binding) {
    SpellbookApp app(L"");
    app.mode = AppMode::installed;
    app.spread = 3;
    SFH_REQUIRE(!app.FontPickerOpen());
    app.font_picker_target = HitId::font_pick;
    for (size_t i = 0; i < 15; ++i) {
        app.font_matches.push_back(i);
        app.font_faces.push_back({L"字面", fs::path(L"collection.ttc"), static_cast<UINT32>(i)});
    }
    SFH_REQUIRE(app.FontPickerOpen() && app.MaxFontScroll() == 5);
    SFH_REQUIRE(app.FontPickerBinding().empty());
    app.font_selected = 12;
    SFH_REQUIRE(app.FontPickerBinding() == L"file:collection.ttc#12");
    app.HandleFontPickerWheel(-WHEEL_DELTA / 2);
    SFH_REQUIRE(app.font_scroll == 0);
    app.HandleFontPickerWheel(-WHEEL_DELTA / 2);
    SFH_REQUIRE(app.font_scroll == 3 && app.font_wheel_delta == 0);
    app.ScrollFontPicker(100);
    SFH_REQUIRE(app.font_scroll == 5);
    SFH_REQUIRE(std::fabs(app.FontScrollThumb().b - kFontScroll.b) < 0.001f);
    SFH_REQUIRE(app.FontCandidateAt(kFontList.t) == 5);
    SFH_REQUIRE(app.FontCandidateAt(kFontList.t - 1.0f) == -1);
    SFH_REQUIRE(app.FontCandidateAt(kFontList.b) == -1);
    SFH_REQUIRE(app.HitTest(kSpineX + kFontList.l + 10.0f, kFontList.t + 10.0f) == HitId::font_candidate);
    app.reduced_motion = true;
    app.StartFontPickerTransition();
    SFH_REQUIRE(app.font_picker_transition_until_ms == 0);
}

SFH_TEST(manager_ui_font_page_actions_follow_draft_bindings) {
    using namespace ui_layout;
    SpellbookApp app(L"");
    app.mode = AppMode::installed;
    app.spread = 3;
    const auto hit = [&](RectF box, bool right = false) {
        return app.HitTest((right ? kSpineX : 0.0f) + (box.l + box.r) * 0.5f, (box.t + box.b) * 0.5f);
    };
    const auto row = FontRowBounds(1);
    SFH_REQUIRE(hit(FontPickBounds(row)) == HitId::font_pick);
    SFH_REQUIRE(hit(FontClearBounds(row)) == HitId::font_row);
    SFH_REQUIRE(hit(kFontClearAll) == HitId::none);
    app.font_bindings[1] = L"system:Arial";
    SFH_REQUIRE(hit(FontClearBounds(row)) == HitId::font_clear);
    SFH_REQUIRE(hit(kFontClearAll) == HitId::font_clear_all);
    SFH_REQUIRE(hit(kFontApply, true) == HitId::font_apply);
    app.saved_settings.vector_font_bindings = app.draft.vector_font_bindings = app.font_bindings;
    app.font_bindings = {};
    SFH_REQUIRE(hit(kFontClearAll) == HitId::none);
    SFH_REQUIRE(hit(kFontApply, true) == HitId::font_apply);
    SFH_REQUIRE(hit(kFontCopyDiagnostics, true) == HitId::p1_copy_diag);
    SFH_REQUIRE(BookPreviewEmphasisSlot(L"bold", true) == vector_font_profile_index("Baskerville-Bold"));
    SFH_REQUIRE(BookPreviewEmphasisSlot(L"bold_italic", true) == vector_font_profile_index("Baskerville-BoldItalic"));
    SFH_REQUIRE(BookPreviewEmphasisSlot(L"italic", true) == vector_font_profile_index("Baskerville-Italic"));
    SFH_REQUIRE(BookPreviewEmphasisSlot(L"bold", false) == vector_font_profile_index("Baskerville-Italic"));
}

SFH_TEST(manager_custom_font_presets_keep_individual_assignments) {
    CustomFontViewState view;
    SFH_REQUIRE(view.Assignments().empty());
    view.FillPreset(3, L"all.ttf");
    view.FillPreset(1, L"ui.ttf");
    view.FillPreset(2, L"choices.otf");
    view.FillPreset(0, L"story.ttf");
    view.sources[1] = L"hand-picked.otf";
    view.sources[4].clear();

    const auto assignments = view.Assignments();
    SFH_REQUIRE(assignments.size() == 8);
    SFH_REQUIRE(assignments[0].profile == L"Baskerville" && assignments[0].source_font == L"story.ttf");
    SFH_REQUIRE(assignments[1].profile == L"Baskerville-Bold" && assignments[1].source_font == L"hand-picked.otf");
    SFH_REQUIRE(assignments[2].source_font == L"story.ttf");
    SFH_REQUIRE(assignments[3].profile == L"Baskerville-Italic" && assignments[3].source_font == L"choices.otf");
    SFH_REQUIRE(assignments[4].profile == L"Helvetica-Bold" && assignments[4].source_font == L"ui.ttf");
    SFH_REQUIRE(assignments[5].profile == L"Helvetica-Oblique" && assignments[5].source_font == L"ui.ttf");
    SFH_REQUIRE(assignments.back().profile == L"ShangriLaNF" && assignments.back().source_font == L"all.ttf");
}

SFH_TEST(manager_page_curl_geometry_and_chained_flips) {
    // At rest corner (dist < 2), geometry requests opaque flat front page (zero underlying flash!)
    const CurlGeometry rest = ComputeCurlGeometry(kLeafX1, kLeafY1);
    SFH_REQUIRE(rest.flat_front);

    // Mid-curl produces valid non-empty front, peeled, and reflected back polygons
    const Vec2 mid = CurlArcPointForT(0.45f);
    const CurlGeometry g = ComputeCurlGeometry(mid.x, mid.y);
    SFH_REQUIRE(!g.flat_front);
    SFH_REQUIRE(g.front_poly.size() >= 3 && g.peeled_poly.size() >= 3 && g.back_poly.size() == g.peeled_poly.size());

    // Spine constraint keeps anchor within leaf radius
    const Vec2 far_pt = ConstrainCurlToSpine(-500.0f, -500.0f);
    SFH_REQUIRE(std::hypot(far_pt.x - kSpineX, far_pt.y - kLeafY1) <= kLeafW + 0.5f);

    // Chained 0 -> 2 flip steps cleanly through spread 1 to spread 2 (instant under reduced motion)
    CurlController ctrl;
    int spread = 0;
    ctrl.StartFlip(spread, 2, 1000);
    SFH_REQUIRE(ctrl.active && ctrl.pair == 0 && ctrl.chain_to == 2);
    SFH_REQUIRE(ctrl.Tick(1016, true, spread));
    SFH_REQUIRE(spread == 1 && ctrl.active && ctrl.pair == 1);
    SFH_REQUIRE(!ctrl.Tick(1032, true, spread));
    SFH_REQUIRE(spread == 2 && !ctrl.active);
}

SFH_TEST(manager_page_curl_riffle_skips_intermediate_spreads) {
    constexpr std::uint64_t start = 1000;
    for (const bool forward : {true, false}) {
        const int from = forward ? 0 : 2;
        const int to = forward ? 2 : 0;
        int spread = from;
        CurlController ctrl;
        ctrl.StartRiffle(from, to, 5, forward, start);
        SFH_REQUIRE(ctrl.active && ctrl.animating && ctrl.riffle_active);
        SFH_REQUIRE(ctrl.riffle_from == from && ctrl.riffle_to == to && ctrl.riffle_total == 5);
        SFH_REQUIRE(ctrl.riffle_forward == forward && ctrl.riffle_step == 0);
        for (std::uint64_t step = 0; step < 5; ++step) {
            const std::uint64_t sheet_start = start + step * 135;
            SFH_REQUIRE(ctrl.Tick(sheet_start, false, spread));
            const float first_x = ctrl.ax;
            SFH_REQUIRE(ctrl.Tick(sheet_start + 134, false, spread));
            SFH_REQUIRE(ctrl.riffle_active && ctrl.riffle_step == static_cast<int>(step) && spread == from);
            SFH_REQUIRE(forward ? ctrl.ax < first_x : ctrl.ax > first_x);
        }
        SFH_REQUIRE(!ctrl.Tick(start + 675, false, spread));
        SFH_REQUIRE(spread == to && ctrl.riffle_step == 5 && !ctrl.riffle_active && !ctrl.active && !ctrl.animating);

        spread = from;
        ctrl.StartRiffle(from, to, 5, forward, start);
        SFH_REQUIRE(!ctrl.Tick(start, true, spread));
        SFH_REQUIRE(spread == to && !ctrl.riffle_active && !ctrl.active);
    }

    CurlController ctrl;
    int spread = 0;
    ctrl.StartRiffle(0, 2, 1, true, start);
    SFH_REQUIRE(ctrl.riffle_total == 2);
    ctrl.StartRiffle(0, 2, 9, true, start);
    SFH_REQUIRE(ctrl.riffle_total == 8);
    SFH_REQUIRE(ctrl.Tick(start + 180, false, spread));
    ctrl.StartFlip(spread, 1, start + 180);
    SFH_REQUIRE(!ctrl.riffle_active && ctrl.riffle_total == 0 && ctrl.pair == 0 && ctrl.active);
    SFH_REQUIRE(!ctrl.Tick(start + 180, true, spread));
    SFH_REQUIRE(spread == 1);
}

SFH_TEST(manager_page_curl_fine_flip_preserves_fractional_chain_start) {
    constexpr double start = 1000.25;
    CurlController ctrl;
    int spread = 0;
    ctrl.StartFlipFine(spread, 2, start);
    SFH_REQUIRE(ctrl.TickFine(start + 290.0, false, spread));
    const float first_x = ctrl.ax;
    SFH_REQUIRE(ctrl.TickFine(start + 290.25, false, spread));
    SFH_REQUIRE(ctrl.ax < first_x && spread == 0);

    SFH_REQUIRE(ctrl.TickFine(start + 580.0, false, spread));
    SFH_REQUIRE(spread == 1 && ctrl.pair == 1);
    SFH_REQUIRE(ctrl.TickFine(start + 1159.75, false, spread));
    SFH_REQUIRE(spread == 1);
    SFH_REQUIRE(!ctrl.TickFine(start + 1160.0, false, spread));
    SFH_REQUIRE(spread == 2);
}

SFH_TEST(manager_page_curl_fine_riffle_eases_and_tracks_elapsed_pages) {
    constexpr double start = 1000.25;
    constexpr double page_ms = CurlController::kRifflePageMs;
    constexpr double elapsed = 32.25;
    for (const bool forward : {true, false}) {
        const int from = forward ? 0 : 2;
        const int to = forward ? 2 : 0;
        int spread = from;
        CurlController ctrl;
        ctrl.StartRiffleFine(from, to, 5, forward, start);
        SFH_REQUIRE(ctrl.TickFine(start + elapsed, false, spread));
        const Vec2 first{ctrl.ax, ctrl.ay};
        const double u = elapsed / page_ms;
        const double eased = 0.55 * u + 0.45 * (0.5 - 0.5 * std::cos(kPi * u));
        const Vec2 expected = CurlArcPointForT(static_cast<float>(forward ? eased : 1.0 - eased));
        SFH_REQUIRE(std::hypot(first.x - expected.x, first.y - expected.y) < 0.001f);

        SFH_REQUIRE(ctrl.TickFine(start + elapsed + 0.25, false, spread));
        SFH_REQUIRE(forward ? ctrl.ax < first.x : ctrl.ax > first.x);
        SFH_REQUIRE(ctrl.TickFine(start + 3.0 * page_ms + elapsed, false, spread));
        SFH_REQUIRE(ctrl.riffle_step == 3 && spread == from);
        SFH_REQUIRE(std::hypot(ctrl.ax - first.x, ctrl.ay - first.y) < 0.001f);
        SFH_REQUIRE(ctrl.TickFine(start + 5.0 * page_ms - 0.25, false, spread));
        SFH_REQUIRE(ctrl.riffle_step == 4 && spread == from);
        SFH_REQUIRE(!ctrl.TickFine(start + 5.0 * page_ms, false, spread));
        SFH_REQUIRE(ctrl.riffle_step == 5 && spread == to);
    }
}

SFH_TEST(manager_page_curl_fine_hover_matches_at_60_and_120_hz) {
    const auto position_after = [](int frames) {
        CurlController ctrl;
        ctrl.active = ctrl.hover_peel = true;
        ctrl.target_ax = kSpineX;
        ctrl.target_ay = kLeafY1 - 100.0f;
        int spread = 0;
        SFH_REQUIRE(ctrl.TickFine(0.0, false, spread));
        for (int frame = 1; frame <= frames; ++frame) {
            SFH_REQUIRE(ctrl.TickFine(100.0 * frame / frames, false, spread));
        }
        return Vec2{ctrl.ax, ctrl.ay};
    };
    const Vec2 at_60_hz = position_after(6);
    const Vec2 at_120_hz = position_after(12);
    const double expected_x = kSpineX + (kLeafX1 - kSpineX) * std::exp(-(16.0 + 100.0) / 48.0);
    SFH_REQUIRE(std::abs(at_60_hz.x - expected_x) < 0.001);
    SFH_REQUIRE(std::hypot(at_60_hz.x - at_120_hz.x, at_60_hz.y - at_120_hz.y) < 0.001f);
}

SFH_TEST(manager_obb_soft_alpha_shadow_falls_off_and_preserves_artwork) {
    DecodedImage straight;
    straight.width = straight.height = straight.display_width = straight.display_height = 9;
    straight.pixels.assign(9 * 9 * 4, 255);
    straight.pixels[(4 * 9 + 4) * 4 + 3] = 128;
    DecodedImage premultiplied = straight;
    PremultiplyBgraInPlace(premultiplied);
    BakeSoftAlphaShadow(straight, 10, 2, 1, 2, 0.75f);
    BakeSoftAlphaShadow(premultiplied, 10, 2, 1, 2, 0.75f);

    SFH_REQUIRE(straight.valid() && straight.premultiplied && straight.width == 29 && straight.height == 29);
    SFH_REQUIRE(straight.display_width == 9 && straight.display_height == 9);
    SFH_REQUIRE(premultiplied.premultiplied && straight.pixels == premultiplied.pixels);
    const auto pixel = [&](std::uint32_t x, std::uint32_t y) {
        return &straight.pixels[(static_cast<size_t>(y) * straight.width + x) * 4];
    };
    const auto* opaque = pixel(14, 18);
    SFH_REQUIRE(opaque[0] == 255 && opaque[1] == 255 && opaque[2] == 255 && opaque[3] == 255);
    SFH_REQUIRE(pixel(14, 14)[3] > 128 && pixel(14, 14)[3] < 255);
    const auto* shadow = pixel(14, 19);
    SFH_REQUIRE(shadow[2] > shadow[1] && shadow[1] > shadow[0] && shadow[0] > 0);
    SFH_REQUIRE(shadow[3] > pixel(14, 9)[3]);
    for (std::uint32_t y = 19; y < 23; ++y) {
        SFH_REQUIRE(pixel(14, y)[3] > pixel(14, y + 1)[3]);
    }
    SFH_REQUIRE(pixel(14, 23)[3] > 0 && pixel(14, 28)[3] == 0);
}

SFH_TEST(manager_obb_assets_decode_local_game_if_present) {
    const fs::path game_root = fs::path(__FILEW__).parent_path().parent_path().parent_path();
    const HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    ObbAssetBundle bundle;
    LoadHomePngs(bundle);
    LoadSettingsPngs(bundle);
    LoadSpellbookPngs(bundle);
    SFH_REQUIRE(bundle.flag_left.valid() && bundle.flag_right.valid());
    SFH_REQUIRE(bundle.flag_left.display_width == 399 && bundle.flag_left.display_height == 276);
    SFH_REQUIRE(bundle.flag_right.display_width == 468 && bundle.flag_right.display_height == 274);
    struct ExpectedAsset {
        const DecodedImage& image;
        std::uint32_t width;
        std::uint32_t height;
    };
    const ExpectedAsset textures[] = {
        {bundle.flag_left, 512, 256},        {bundle.flag_right, 512, 256},
        {bundle.canvas_highlight, 512, 256}, {bundle.stitches, 1024, 64},
        {bundle.toggle_track, 512, 128},     {bundle.gem_blue, 128, 128},
        {bundle.gem_off, 64, 64},
        {bundle.brass_ring, 256, 256},       {bundle.gold_medallion, 32, 32},
        {bundle.red_seal, 128, 128},         {bundle.red_seal_hi, 128, 128},
        {bundle.separator, 492, 3},
    };
    for (const auto& [image, width, height] : textures) {
        SFH_REQUIRE(image.valid() && image.premultiplied && image.width == width && image.height == height);
    }
    for (const auto& spell_page : bundle.spellbook_pages) {
        SFH_REQUIRE(spell_page.valid() && spell_page.premultiplied &&
                    spell_page.width == 683 && spell_page.height == 1024);
    }
    SFH_REQUIRE(bundle.monsters.empty());
    SFH_REQUIRE(bundle.linen_scrap.valid());
    const auto& linen = bundle.linen_scrap;
    SFH_REQUIRE(linen.premultiplied && linen.width == 536 && linen.height == 280);
    SFH_REQUIRE(bundle.linen_scrap_pad_x_ratio == 12.0f / 512.0f);
    SFH_REQUIRE(bundle.linen_scrap_pad_y_ratio == 12.0f / 256.0f);
    std::uint8_t rim_alpha = 0;
    std::uint8_t peak_alpha = 0;
    for (std::uint32_t y = 0; y < linen.height; ++y) {
        for (std::uint32_t x = 0; x < linen.width; ++x) {
            const auto a = linen.pixels[(static_cast<size_t>(y) * linen.width + x) * 4 + 3];
            peak_alpha = std::max(peak_alpha, a);
            if (x == 0 || x + 1 == linen.width || y == 0 || y + 1 == linen.height) {
                rim_alpha = std::max(rim_alpha, a);
            }
        }
    }
    SFH_REQUIRE(rim_alpha <= 1 && peak_alpha > 100);
    SFH_REQUIRE(bundle.feathered_map.valid() && bundle.feathered_map.width == 320 && bundle.feathered_map.height == 320);
    const fs::path leaf_png = fs::path(__FILEW__).parent_path().parent_path() / L"settings-app\\manager_assets\\leaf_right.png";
    const std::string png_raw = ReadBytes(leaf_png);
    DecodedImage leaf;
    SFH_REQUIRE(DecodeWicImage({reinterpret_cast<const std::uint8_t*>(png_raw.data()), png_raw.size()}, false, leaf));
    DecodedImage page;
    if (fs::is_regular_file(game_root / L"common.obb") && fs::is_regular_file(game_root / L"s1.obb")) {
        LoadObbMonsterCatalog(game_root.wstring(), bundle);
        SFH_REQUIRE(bundle.monsters.size() >= 60);
        DecodedImage monster;
        SFH_REQUIRE(LoadMonsterImage(bundle.monsters.front(), game_root.wstring(), monster));
        SFH_REQUIRE(monster.valid() && monster.display_width > 64 && monster.display_height > 64);
        SFH_REQUIRE(ComposeLinearBurnMonsterPage(leaf, monster, false, page));
        SFH_REQUIRE(page.valid() && page.width == 683 && page.height == 1024 && page.premultiplied);
    }

    for (const bool is_left : {true, false}) {
        const auto& spell_page = bundle.spellbook_pages[is_left ? 0 : 1];
        SFH_REQUIRE(ComposeSpellbookLeafPage(leaf, spell_page, is_left, page));
        SFH_REQUIRE(page.valid() && page.width == 683 && page.height == 1024 && page.premultiplied);
        bool artwork_visible = false;
        for (std::uint32_t y = 0; y < page.height; ++y) {
            const size_t row = static_cast<size_t>(y) * page.width;
            for (std::uint32_t x = 0; x < page.width; ++x) {
                const auto* pixel = &page.pixels[(row + x) * 4];
                const auto leaf_x = is_left ? page.width - 1 - x : x;
                const auto* paper = &leaf.pixels[(row + leaf_x) * 4];
                const auto alpha = paper[3];
                SFH_REQUIRE(pixel[3] == alpha && pixel[0] <= alpha && pixel[1] <= alpha && pixel[2] <= alpha);
                artwork_visible = artwork_visible || (alpha == 255 && !std::equal(pixel, pixel + 3, paper));
            }
        }
        SFH_REQUIRE(artwork_visible);
    }
    if (SUCCEEDED(hr)) CoUninitialize();
}

}  // namespace sfh::launcher

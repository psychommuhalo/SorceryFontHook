#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include "sfh/manager_settings.h"
#include "../settings-app/manager_obb_assets.h"
#include "../settings-app/manager_overlay_ops.h"
#include "../settings-app/manager_font_builder_ui.h"
#include "../settings-app/manager_ui_layout.h"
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
    WriteBytes(proxy, "current");
    WriteBytes(disabled, "previous");
    WriteBytes(hook / L"defaults/mods/SorceryFontHook.ini", "defaults");
    SFH_REQUIRE(EnableOverlay(dir.path, error));
    SFH_REQUIRE(DisableOverlay(dir.path, error));
    SFH_REQUIRE(DisableOverlay(dir.path, error));
    SFH_REQUIRE(!IsOverlayEnabled(dir.path) && ReadBytes(disabled) == "current");
    SFH_REQUIRE(EnableOverlay(dir.path, error));
    SFH_REQUIRE(!fs::exists(disabled) && ReadBytes(proxy) == "current");
    const auto ini = hook / L"mods/SorceryFontHook.ini";
    SFH_REQUIRE(ReadBytes(ini) == "defaults");
    WriteBytes(ini, "player");
    WriteBytes(hook / L"version.dll", "copy");
    SFH_REQUIRE(DisableOverlay(dir.path, error) && EnableOverlay(dir.path, error));
    SFH_REQUIRE(ReadBytes(proxy) == "current" && ReadBytes(ini) == "player");
    fs::remove(proxy);
    SFH_REQUIRE(EnableOverlay(dir.path, error) && ReadBytes(proxy) == "copy");
}

SFH_TEST(manager_glyphs_checks_bundled_vector_and_custom_faces) {
    TempDir dir(L"sfh-vector-glyphs");
    const auto config = fs::path(__FILEW__).parent_path().parent_path() / L"config";
    const auto hook = dir.path / L"SorceryFontHook";
    const auto vector = hook / L"mods/fonts/vector";
    fs::create_directories(vector);
    SFH_REQUIRE(fs::copy_file(config / L"font-profiles/Journal/LikeJianJianTi-Regular-ntgt.ttf",
                              vector / L"bundled.ttf"));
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
    s.language = L"original";
    SFH_REQUIRE(save_manager_settings(dir.path.wstring(), s, err));

    const std::string saved_ini = ReadBytes(dir.path / L"SorceryFontHook\\mods\\SorceryFontHook.ini");
    SFH_REQUIRE(saved_ini.find("show_selector=on") != std::string::npos);
    SFH_REQUIRE(saved_ini.find("combat_zh_punctuation_cleanup=off") != std::string::npos);
    SFH_REQUIRE(saved_ini.find("[punctuation]\r\nenabled=off") != std::string::npos);
    SFH_REQUIRE(saved_ini.find("[spirit_names]") != std::string::npos);
    ManagerSettings reloaded;
    SFH_REQUIRE(load_manager_settings(dir.path.wstring(), reloaded, err));
    SFH_REQUIRE(reloaded.kinsoku_mode == L"loose" && reloaded.typography_mode == L"strict");
    SFH_REQUIRE(!reloaded.cjk_latin_spacing);
    SFH_REQUIRE(reloaded.body_italic_style == L"bold_italic" && reloaded.language == L"original");

    // 2-way INI snippet round-trip
    const std::string snippet = format_manager_settings_snippet(s);
    ManagerSettings parsed;
    SFH_REQUIRE(parse_manager_settings_snippet(snippet, parsed, err));
    SFH_REQUIRE(std::fabs(parsed.font_scale - 1.25f) < 0.001f);
    SFH_REQUIRE(std::fabs(parsed.map_label_scale - 1.75f) < 0.001f);
    SFH_REQUIRE(parsed.show_selector == true);
    SFH_REQUIRE(parsed.punctuation_cleanup == false);
    SFH_REQUIRE(parsed.kinsoku_mode == L"loose" && parsed.typography_mode == L"strict");
    SFH_REQUIRE(!parsed.cjk_latin_spacing);
    SFH_REQUIRE(parsed.body_italic_style == L"bold_italic" && parsed.language == L"original");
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
    SFH_REQUIRE(kBookW == 1365.0f && kBookH == 1024.0f);
    SpellbookApp app(L"");
    app.mode = AppMode::installed;
    app.spread = 1;
    for (const auto& row : kPage1SettingRows) {
        for (size_t i = 0; i < row.segments.size(); ++i) {
            const auto box = row.SegmentBounds(i);
            SFH_REQUIRE(app.HitTest((box.l + box.r) * 0.5f, row.y) == row.segments[i].id);
        }
    }
    for (const auto& link : kPage1Links) {
        SFH_REQUIRE(app.HitTest((link.bounds.l + link.bounds.r) * 0.5f,
                               (link.bounds.t + link.bounds.b) * 0.5f) == link.id);
    }
    SFH_REQUIRE(app.HitTest(kSpineX + kGlyphBox.l + 10.0f, kGlyphBox.t + 10.0f) == HitId::p1_glyph_box);
    app.mode = AppMode::busy;
    SFH_REQUIRE(app.HitTest(kSpineX + kGlyphBox.l + 10.0f, kGlyphBox.t + 10.0f) == HitId::none);
    SFH_REQUIRE(app.HitTest(kBookW - 40.0f, 36.0f) == HitId::win_close);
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
    SFH_REQUIRE(app.HitTest(kSpineX + kFontList.l + 10.0f, kFontList.t + 10.0f) == HitId::font_candidate);
    app.reduced_motion = true;
    app.StartFontPickerTransition();
    SFH_REQUIRE(app.font_picker_transition_until_ms == 0);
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
    if (!fs::is_regular_file(game_root / L"common.obb") || !fs::is_regular_file(game_root / L"s1.obb")) {
        return;  // Skip smoothly in environments without game OBBs
    }
    const HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    ObbAssetBundle bundle;
    LoadObbAssetBundle(game_root.wstring(), bundle);
    SFH_REQUIRE(bundle.flag_left.valid() && bundle.flag_right.valid());
    SFH_REQUIRE(bundle.flag_left.display_width == 399 && bundle.flag_left.display_height == 276);
    SFH_REQUIRE(bundle.flag_right.display_width == 468 && bundle.flag_right.display_height == 274);
    struct ExpectedAsset {
        const DecodedImage& image;
        std::uint32_t width;
        std::uint32_t height;
    };
    const ExpectedAsset textures[] = {
        {bundle.canvas_highlight, 512, 256}, {bundle.stitches, 1024, 64},
        {bundle.toggle_track, 512, 128},     {bundle.gem_blue, 128, 128},
        {bundle.gem_off, 64, 64},
        {bundle.brass_ring, 256, 256},       {bundle.gold_medallion, 32, 32},
        {bundle.red_seal, 128, 128},         {bundle.red_seal_hi, 128, 128},
    };
    for (const auto& [image, width, height] : textures) {
        SFH_REQUIRE(image.valid() && image.premultiplied && image.width == width && image.height == height);
    }
    for (const auto& spell_page : bundle.spellbook_pages) {
        SFH_REQUIRE(spell_page.valid() && spell_page.premultiplied &&
                    spell_page.width == 512 && spell_page.height == 1024);
    }
    SFH_REQUIRE(bundle.linen_scrap.valid() && bundle.separator.valid());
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
    SFH_REQUIRE(bundle.monsters.size() >= 60);

    DecodedImage monster;
    SFH_REQUIRE(LoadMonsterImage(bundle.monsters.front(), game_root.wstring(), monster));
    SFH_REQUIRE(monster.valid() && monster.display_width > 64 && monster.display_height > 64);

    // Compose a Linear-Burn monster page using embedded leaf_right.png
    const fs::path leaf_png = fs::path(__FILEW__).parent_path().parent_path() / L"settings-app\\manager_assets\\leaf_right.png";
    const std::string png_raw = ReadBytes(leaf_png);
    DecodedImage leaf;
    SFH_REQUIRE(DecodeWicImage({reinterpret_cast<const std::uint8_t*>(png_raw.data()), png_raw.size()}, false, leaf));
    DecodedImage page;
    SFH_REQUIRE(ComposeLinearBurnMonsterPage(leaf, monster, false, page));
    SFH_REQUIRE(page.valid() && page.width == 683 && page.height == 1024 && page.premultiplied);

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

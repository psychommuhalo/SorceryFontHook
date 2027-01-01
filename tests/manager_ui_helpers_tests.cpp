#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include "sfh/manager_settings.h"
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
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace sfh::launcher {
namespace {
namespace fs = std::filesystem;
const auto config = fs::path(__FILEW__).parent_path().parent_path() / L"config";

struct TempDir {
    fs::path path;
    TempDir() {
        path = fs::temp_directory_path() / (L"sfh-ui-" + std::to_wstring(GetCurrentProcessId()) +
            L"-" + std::to_wstring(GetTickCount64()));
        SFH_REQUIRE(fs::create_directory(path));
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

// The x86 test target writes little-endian PAK and ZIP fields directly.
std::string le16(std::uint16_t value) {
    return {reinterpret_cast<const char*>(&value), sizeof(value)};
}

std::string le32(std::uint32_t value) {
    return {reinterpret_cast<const char*>(&value), sizeof(value)};
}

std::string LocalePak(std::string_view key, std::string_view payload) {
    constexpr unsigned key_offset = 16 + 24;
    const auto start = (key_offset + key.size() + 15u) & ~15u;
    std::string pak = "SFHPAK01" + le32(1) + le32(start);
    pak += le32(key_offset) + le32(key.size()) + le32(start);
    pak += le32(payload.size()) + le32(payload.size()) + le32(0);
    pak += key;
    pak.resize(start);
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

using Files = std::vector<std::pair<std::string, std::string>>;

std::string UpdateZip(const Files& files, bool deflate) {
    std::string body, directory;
    for (const auto& [name, content] : files) {
        std::string packed;
        if (deflate) {
            SFH_REQUIRE(content.size() <= 0xffff);
            const auto size = static_cast<std::uint16_t>(content.size());
            packed = '\x01' + le16(size) + le16(static_cast<std::uint16_t>(~size));
        }
        packed += content;
        const auto offset = body.size();
        auto header = le16(20) + le16(0x800) + le16(deflate ? 8 : 0) + le32(0);
        header += le32(FixtureZipCrc32(content)) + le32(packed.size()) + le32(content.size());
        header += le16(static_cast<std::uint16_t>(name.size())) + le16(0);
        body += le32(0x04034b50) + header + name + packed;
        directory += le32(0x02014b50) + le16(20) + header + std::string(10, '\0') + le32(offset) + name;
    }
    const auto count = le16(static_cast<std::uint16_t>(files.size()));
    return body + directory + le32(0x06054b50) + le32(0) + count + count +
           le32(directory.size()) + le32(body.size()) + le16(0);
}
}  // namespace

SFH_TEST(manager_overlay_restores_the_packaged_proxy) {
    TempDir dir;
    const auto hook = dir.path / L"SorceryFontHook";
    const auto proxy = dir.path / L"version.dll";
    const auto disabled = hook / L"version.dll.disabled";
    std::wstring error;
    wchar_t executable[MAX_PATH];
    SFH_REQUIRE(GetModuleFileNameW(nullptr, executable, MAX_PATH));
    const auto binaries = fs::path(executable).parent_path();
    const auto current = ReadBytes(binaries / L"version.dll");
    const auto vector = hook / L"mods/fonts/vector";
    fs::create_directories(vector);
    auto journal = config / L"font-profiles/Journal/LikeJianJianTi-Regular-ntgt.ttf";
    wchar_t fonts[MAX_PATH]{};
    if (!fs::is_regular_file(journal) && GetEnvironmentVariableW(L"SFH_H4_FONT_DIR", fonts, MAX_PATH))
        journal = fs::path(fonts) / journal.filename();
    SFH_REQUIRE(fs::is_regular_file(journal) && fs::copy_file(journal, vector / L"bundled.ttf"));
    SFH_REQUIRE(fs::copy_file(config / L"font-shared/FrexSansGB-Bold.ttf", vector / L"fallback.ttf"));
    SFH_REQUIRE(fs::copy_file(config / L"font-shared/SorceryFallbackSymbols.ttf", dir.path / L"custom.ttf"));

    std::string manifest = "fallback\tfile:fallback.ttf#0\r\n";
    for (const auto profile : vector_font_profiles)
        manifest += std::string(profile) + "\tfile:bundled.ttf#0\t0\t0\t24\t0\n";
    WriteBytes(vector / L"font-profiles.tsv", manifest);
    const auto pack = hook / L"localization/locale.sfhpak";
    WriteBytes(pack, LocalePak("ui-strings.tsv", "exact\tx\ty\n"));
    fs::copy_file(binaries / L"SorceryFontHook.dll", hook / L"SorceryFontHook.dll");
    WriteBytes(proxy, current);
    WriteBytes(disabled, "previous");
    const auto defaults = ReadBytes(config / L"SorceryFontHook.release.ini");
    WriteBytes(hook / L"defaults/mods/SorceryFontHook.ini", defaults);
    SFH_REQUIRE(EnableOverlay(dir.path, error));
    SFH_REQUIRE(DisableOverlay(dir.path, error));
    SFH_REQUIRE(!IsOverlayEnabled(dir.path) && ReadBytes(disabled) == current);
    SFH_REQUIRE(EnableOverlay(dir.path, error));
    SFH_REQUIRE(!fs::exists(disabled) && ReadBytes(proxy) == current);
    const auto ini = hook / L"mods/SorceryFontHook.ini";
    SFH_REQUIRE(ReadBytes(ini) == defaults);

    const auto bundled = DiagnoseGlyphs(dir.path, std::wstring(L"中★\n\U0001F600"));
    SFH_REQUIRE(bundled.find(L"已读取 9 款字体，检查 3 个字符。") != bundled.npos);
    SFH_REQUIRE(bundled.find(L"U+1F600　缺字　第 2 行，第 1 列") != bundled.npos);
    WriteBytes(pack, LocalePak("font-coverage.txt", "中★\U0001F600\n"));
    const auto coverage = DiagnoseGlyphs(dir.path, std::nullopt);
    SFH_REQUIRE(coverage.find(L"缺字 1 处") != coverage.npos && coverage.find(L"U+1F600") != coverage.npos);
    WriteBytes(pack, "bad");
    SFH_REQUIRE(DiagnoseGlyphs(dir.path, std::nullopt).starts_with(L"检查未完成"));
    WriteBytes(ini, "[vector_fonts]\nBaskerville=file:custom.ttf#0\n");
    const auto custom = DiagnoseGlyphs(dir.path, std::wstring(L"中"));
    SFH_REQUIRE(custom.find(L"U+4E2D　部分字体缺字") != custom.npos);

    WriteBytes(pack, LocalePak("ui-strings.tsv", "exact\tx\ty\n"));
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
    manifest.replace(manifest.find("bundled.ttf"), sizeof("bundled.ttf") - 1, "bad.ttf");
    WriteBytes(vector / L"font-profiles.tsv", manifest);
    WriteBytes(vector / L"bad.ttf", "OTTO");
    SFH_REQUIRE(!EnableOverlay(dir.path, error) && error.find(L"bad.ttf") != error.npos);
    fs::remove(vector / L"bad.ttf");
    WriteBytes(pack, "broken");
    SFH_REQUIRE(!EnableOverlay(dir.path, error));
    SFH_REQUIRE(error.find(L"bad.ttf") != error.npos && error.find(L"locale.sfhpak") != error.npos);
}

SFH_TEST(manager_settings_extended_toggles_and_snippet_sync) {
    TempDir dir;
    const auto defaults = ReadBytes(config / L"SorceryFontHook.release.ini");
    WriteBytes(dir.path / L"SorceryFontHook\\defaults\\mods\\SorceryFontHook.ini", defaults);
    WriteBytes(dir.path / L"SorceryFontHook\\mods\\SorceryFontHook.ini", defaults);

    ManagerSettings s;
    std::wstring err;
    SFH_REQUIRE(load_manager_settings(dir.path.wstring(), s, err));
    SFH_REQUIRE(s.show_selector.has_value() && !*s.show_selector);
    SFH_REQUIRE(s.punctuation_cleanup.has_value() && *s.punctuation_cleanup);
    SFH_REQUIRE(s.high_dpi == true && s.font_subpixel == L"off");
    SFH_REQUIRE(s.kinsoku_mode == L"strict" && s.typography_mode == L"standard" && s.cjk_latin_spacing);
    const std::string changes =
        "[general]\nhigh_dpi=off\nfont_subpixel=rgb\nkinsoku_mode=loose\ntypography_mode=strict\n"
        "cjk_latin_spacing=off\nfont_scale=1.25\nmap_label_scale=1.75\ncombat_zh_punctuation_cleanup=off\n"
        "body_italic_style=bold_italic\n[language]\nprofile=original\nshow_selector=on\n";
    SFH_REQUIRE(parse_manager_settings_snippet(changes, s, err));
    SFH_REQUIRE(save_manager_settings(dir.path.wstring(), s, err));

    const std::string saved_ini = ReadBytes(dir.path / L"SorceryFontHook\\mods\\SorceryFontHook.ini");
    for (auto key : {"show_selector=on", "combat_zh_punctuation_cleanup=off", "[punctuation]\r\nenabled=off",
                     "[spirit_names]", "high_dpi=off", "font_subpixel=rgb"})
        SFH_REQUIRE(saved_ini.find(key) != saved_ini.npos);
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
    ManagerSettings reloaded;
    SFH_REQUIRE(load_manager_settings(dir.path.wstring(), reloaded, err));
    SFH_REQUIRE(format_manager_settings_snippet(parsed) == snippet);
    SFH_REQUIRE(format_manager_settings_snippet(reloaded) == snippet);
    SFH_REQUIRE(!parse_manager_settings_snippet("[general]\nfont_scale=9.99\n", parsed, err));
    SFH_REQUIRE(!err.empty());
    SFH_REQUIRE(load_default_manager_settings(dir.path.wstring(), s, err));
    SFH_REQUIRE(std::fabs(s.font_scale - 1.15f) < 0.001f);
    SFH_REQUIRE(std::fabs(s.map_label_scale - 1.50f) < 0.001f);
}

SFH_TEST(manager_pack_import_requires_packed_ui_strings) {
    TempDir dir;
    const auto resource = dir.path / L"SorceryFontHook";
    const auto pak = resource / L"localization/locale.sfhpak";
    const auto receipt = resource / L"localization/update.manifest.json";
    const auto texture = resource / L"mods/textures/zh/test.png";
    const auto installed_pak = LocalePak("ui-strings.tsv", "exact\tCancel\t取消\n");
    WriteBytes(pak, installed_pak);
    WriteBytes(receipt, R"({"version":"installed"})");
    WriteBytes(texture, "installed texture");
    const auto loose = dir.path / L"update-folder";
    WriteBytes(loose / L"localization/payload/common/Story.json.raw", "data");
    SFH_REQUIRE(!ImportLocalizationPack(dir.path, loose).ok);
    const auto json = dir.path / L"story.json";
    WriteBytes(json, "old source");
    const auto legacy = ImportLocalizationPack(dir.path, json);
    SFH_REQUIRE(!legacy.ok && legacy.error == L"请导入作者发布的权威译文更新包（LocaleUpdate.zip）");
    const fs::path bad_zip = dir.path / L"evil.zip";
    WriteBytes(bad_zip, UpdateZip({{"localization/payload/../../escape", "blocked"}}, false));
    SFH_REQUIRE(!ImportLocalizationPack(dir.path, bad_zip).ok);
    SFH_REQUIRE(!fs::exists(dir.path / L"escape"));

    const auto zip = dir.path / L"LocaleUpdate.zip";
    const auto new_pak = LocalePak("ui-strings.tsv", "exact\tSave\t保存\n");
    Files files{
        {"update.manifest.json", R"({"version":"update"})"},
        {"localization/locale.sfhpak", LocalePak("common/Story.json", R"({"name":"ui-strings.tsv"})")},
        {"localization/textures/test.png", "updated texture"},
    };
    WriteBytes(zip, UpdateZip(files, false));
    const auto old = ImportLocalizationPack(dir.path, zip);
    SFH_REQUIRE(!old.ok && old.error == L"该译文更新包为旧版格式，与当前程序不兼容，已保留现有译文。");
    SFH_REQUIRE(ReadBytes(pak) == installed_pak);
    SFH_REQUIRE(ReadBytes(receipt) == R"({"version":"installed"})");
    SFH_REQUIRE(ReadBytes(texture) == "installed texture");

    files[1].second = new_pak;
    WriteBytes(zip, UpdateZip(files, false));
    const auto updated = ImportLocalizationPack(dir.path, zip);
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
    const auto zlib = test::game_directory() / L"zlib1.dll";
    const auto folder = dir.path / L"folder";
    WriteBytes(zip, UpdateZip(files, true));
    for (const auto& [name, bytes] : files) WriteBytes(folder / name, bytes);

    for (const auto& [source, first_stage] : {std::pair{zip, PackImportStage::extract},
                                             std::pair{folder, PackImportStage::read}}) {
        const auto game = dir.path / L"game" / source.stem();
        fs::create_directories(game);
        const auto target = game / L"SorceryFontHook/localization";
        std::vector<std::pair<PackImportStage, double>> updates;
        const auto imported = ImportLocalizationPack(game, source, zlib, [&](PackImportStage stage, double fraction) {
            updates.emplace_back(stage, fraction);
            if (stage == PackImportStage::write && fraction == 1.0)
                SFH_REQUIRE(fs::is_regular_file(target / L"update.manifest.json"));
        });
        SFH_REQUIRE(imported.ok && imported.files_imported == 2);
        SFH_REQUIRE(ReadBytes(target / L"locale.sfhpak") == new_pak);
        SFH_REQUIRE(updates.size() > 4);
        SFH_REQUIRE(updates.front().first == first_stage && updates.front().second == 0.0);
        SFH_REQUIRE(updates.back().first == PackImportStage::write && updates.back().second == 1.0);
        SFH_REQUIRE(std::ranges::is_sorted(updates));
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

SFH_TEST(manager_ui_hotkey_and_mirror_segments_sync_ini_and_dirty_pages) {
    SpellbookApp app(L"");
    app.hwnd = CreateWindowExW(0, L"STATIC", L"", WS_POPUP, 0, 0, 1280, 800,
                               nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    SFH_REQUIRE(app.hwnd != nullptr);
    app.mode = AppMode::installed;
    app.spread = 1;
    const auto raster = ClientRaster(app.hwnd);
    SFH_REQUIRE(raster.origin.x == 107 && raster.pixels.width == 1066);
    const auto margin = ui_layout::ClientToBook(raster, raster.origin.x - 1, 400);
    SFH_REQUIRE(app.HitTest(margin.x, margin.y) == HitId::none);
    const auto& toggle = kPage1SettingRows[5];
    const auto& mirror = kPage1SettingRows[6];
    const auto click = [&](RectF box) {
        const auto p = raster.PageTransform(false).TransformPoint({(box.l + box.r) * 0.5f, (box.t + box.b) * 0.5f});
        app.HandleLButtonDown(static_cast<int>(raster.origin.x + std::lround(p.x)),
                              static_cast<int>(raster.origin.y + std::lround(p.y)));
    };
    app.draft.high_dpi = true;
    app.saved_settings = app.draft;
    app.SyncIniTextFromDraft();
    app.dirty_p1_left = app.dirty_p1_right = false;
    click(ui_layout::kSettingsSwitches[0].row);
    SFH_REQUIRE(app.draft.high_dpi == false && app.ini_text.find(L"high_dpi=off") != app.ini_text.npos &&
                app.HasUnsavedSettings());
    click(kPage1SettingRows[1].SegmentBounds(2));
    click(ui_layout::kSettingsRevert);
    SFH_REQUIRE(!app.HasUnsavedSettings() && app.ini_text.find(L"high_dpi=on\r\nfont_subpixel=off") != app.ini_text.npos);
    click(toggle.SegmentBounds(0));
    SFH_REQUIRE(!app.draft.toggle_enabled && app.draft.toggle_key == "Q" && !app.capturing_toggle_key);
    SFH_REQUIRE(app.ini_text.find(L"toggle_enabled=off") != app.ini_text.npos);
    click(toggle.SegmentBounds(1));
    SFH_REQUIRE(app.draft.toggle_enabled && app.draft.toggle_key == "Q" && !app.capturing_toggle_key);
    click(toggle.SegmentBounds(1));
    SFH_REQUIRE(app.HandleToggleKeyCapture(VK_SHIFT) && app.capturing_toggle_key);
    SFH_REQUIRE(app.HandleToggleKeyCapture(VK_ESCAPE) && !app.capturing_toggle_key && app.draft.toggle_key == "Q");
    click(toggle.SegmentBounds(1));
    SFH_REQUIRE(app.capturing_toggle_key && app.HandleToggleKeyCapture(VK_F8) && !app.capturing_toggle_key);
    SFH_REQUIRE(app.ini_text.find(L"toggle_key=F8") != app.ini_text.npos);
    SFH_REQUIRE(app.dirty_p1_left && app.dirty_p1_right && app.HasUnsavedSettings());
    for (const auto index : {0, 1, 2, 0}) {
        click(mirror.SegmentBounds(1));
        SFH_REQUIRE(app.draft.update_mirror_url == kMirrorPresets[index].url);
    }
    click(mirror.SegmentBounds(0));
    SFH_REQUIRE(app.draft.update_mirror_url.empty() && mirror.IsSelected(app.draft, mirror.segments[0]));
    app.RevertDraftSettings();
    SFH_REQUIRE(app.draft.toggle_key == "Q" && !app.HasUnsavedSettings());
    DestroyWindow(app.hwnd);
    app.hwnd = nullptr;
}

SFH_TEST(manager_ui_split_font_picker_preserves_scroll_and_binding) {
    SpellbookApp app(L"");
    app.mode = AppMode::installed;
    app.spread = 3;
    using namespace ui_layout;
    app.font_picker_target = HitId::font_pick;
    for (size_t i = 0; i < 15; ++i) {
        app.font_matches.push_back(i);
        app.font_faces.push_back({L"字面", fs::path(L"collection.ttc"), static_cast<UINT32>(i)});
    }
    SFH_REQUIRE(app.FontPickerOpen() && app.MaxFontScroll() == 5);
    app.font_selected = 12;
    SFH_REQUIRE(app.FontPickerBinding() == L"file:collection.ttc#12");
    app.HandleFontPickerWheel(-WHEEL_DELTA / 2);
    SFH_REQUIRE(app.font_scroll == 0);
    app.HandleFontPickerWheel(-WHEEL_DELTA / 2);
    SFH_REQUIRE(app.font_scroll == 3 && app.font_wheel_delta == 0);
    app.ScrollFontPicker(100);
    SFH_REQUIRE(app.font_scroll == 5);
    SFH_REQUIRE(vector_font_profiles[kMapFlagPreviewSlot] == "Baskerville-Bold");
    SFH_REQUIRE(vector_font_profiles[kBattleHintPreviewSlot] == "Baskerville-BoldItalic");
}

SFH_TEST(manager_custom_font_presets_keep_individual_assignments) {
    CustomFontViewState view;
    view.FillPreset(3, L"all.ttf");
    view.FillPreset(1, L"ui.ttf");
    view.FillPreset(2, L"choices.otf");
    view.FillPreset(0, L"story.ttf");
    view.sources[1] = L"hand-picked.otf";
    view.sources[4].clear();
    const auto assignments = view.Assignments();
    SFH_REQUIRE(assignments.size() == 8);
    SFH_REQUIRE(assignments[1].profile == L"Baskerville-Bold" && assignments[1].source_font == L"hand-picked.otf");
    SFH_REQUIRE(assignments[3].profile == L"Baskerville-Italic" && assignments[3].source_font == L"choices.otf");
    SFH_REQUIRE(assignments[4].profile == L"Helvetica-Bold" && assignments[4].source_font == L"ui.ttf");
}

SFH_TEST(manager_page_curl_chained_flips) {
    CurlController ctrl;
    int spread = 0;
    ctrl.StartFlip(spread, 2, 1000);
    SFH_REQUIRE(ctrl.Tick(1016, true, spread));
    SFH_REQUIRE(spread == 1 && ctrl.active && ctrl.pair == 1);
    SFH_REQUIRE(!ctrl.Tick(1032, true, spread));
    SFH_REQUIRE(spread == 2 && !ctrl.active);
    ctrl.StartRiffle(2, 0, 5, false, 2000);
    SFH_REQUIRE(ctrl.Tick(2405, false, spread) && spread == 2);
    SFH_REQUIRE(!ctrl.Tick(2675, false, spread) && spread == 0);
}

SFH_TEST(manager_obb_assets_decode_local_game_if_present) {
    const auto game_root = test::game_directory();
    const HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    ObbAssetBundle bundle;
    LoadHomePngs(bundle);
    LoadSettingsPngs(bundle);
    LoadSpellbookPngs(bundle);
    SFH_REQUIRE(bundle.flag_left.valid() && bundle.flag_right.valid());
    SFH_REQUIRE(bundle.feathered_map.valid() && bundle.feathered_map.width == 320 && bundle.feathered_map.height == 320);
    const auto png_raw = ReadBytes(config.parent_path() / L"settings-app/manager_assets/leaf_right.png");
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
        SFH_REQUIRE(spell_page.valid() && spell_page.width == 683 && spell_page.height == 1024);
        SFH_REQUIRE(ComposeSpellbookLeafPage(leaf, spell_page, is_left, page));
        SFH_REQUIRE(page.valid() && page.width == 683 && page.height == 1024 && page.premultiplied);
    }
    if (SUCCEEDED(hr)) CoUninitialize();
}

}  // namespace sfh::launcher

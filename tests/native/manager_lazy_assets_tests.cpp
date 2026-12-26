#define WIN32_LEAN_AND_MEAN
#include "../native_test_paths.h"
#include "../../settings-app/launcher_manager_resource_ids.h"
#include "../../settings-app/manager_obb_assets.h"

#include <objbase.h>

SFH_TEST(manager_embedded_assets_load_only_the_requested_page) {
    using namespace sfh::launcher;
    const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    SFH_REQUIRE(SUCCEEDED(com));
    ObbAssetBundle bundle;
    LoadHomePngs(bundle);
    SFH_REQUIRE(bundle.flag_left.valid() && bundle.flag_right.valid() && bundle.linen_scrap.valid());
    SFH_REQUIRE(bundle.brass_ring.valid() && bundle.gold_medallion.valid() && bundle.separator.valid());
    SFH_REQUIRE(bundle.red_seal.valid() && bundle.red_seal_hi.valid());
    const auto& map = bundle.feathered_map;
    SFH_REQUIRE(map.valid() && map.premultiplied && map.width == 320 && map.height == 320);
    SFH_REQUIRE(map.pixels[3] == 0 && map.pixels[(160 * 320 + 160) * 4 + 3] == 255);
    SFH_REQUIRE(!bundle.canvas_highlight.valid() && bundle.monsters.empty());
    for (const auto& page : bundle.spellbook_pages) SFH_REQUIRE(!page.valid());

    LoadSettingsPngs(bundle);
    SFH_REQUIRE(bundle.flag_left.valid() && bundle.canvas_highlight.valid() && bundle.stitches.valid());
    SFH_REQUIRE(bundle.toggle_track.valid() && bundle.gem_blue.valid() && bundle.gem_off.valid());
    SFH_REQUIRE(bundle.monsters.empty());
    for (const auto& page : bundle.spellbook_pages) SFH_REQUIRE(!page.valid());

    LoadSpellbookPngs(bundle);
    SFH_REQUIRE(bundle.monsters.empty() && bundle.flag_left.valid());
    std::span<const std::uint8_t> leaf_bytes;
    SFH_REQUIRE(LoadModuleRcData(IDR_SFH_LEAF_RIGHT, leaf_bytes));
    DecodedImage leaf;
    SFH_REQUIRE(DecodeWicImage(leaf_bytes, false, leaf));
    for (std::size_t i = 0; i < bundle.spellbook_pages.size(); ++i) {
        const auto& page = bundle.spellbook_pages[i];
        SFH_REQUIRE(page.valid() && page.premultiplied && page.width == 683 && page.height == 1024);

        const bool is_left = i % 2 == 0;
        DecodedImage composed;
        SFH_REQUIRE(ComposeSpellbookLeafPage(leaf, page, is_left, composed));
        SFH_REQUIRE(composed.valid() && composed.premultiplied &&
                    composed.width == page.width && composed.height == page.height);
        for (const std::uint32_t x : {0u, 341u, 682u}) {
            constexpr std::size_t y = 512;
            const auto offset = (y * page.width + x) * 4;
            const auto leaf_x = is_left ? page.width - 1 - x : x;
            const auto alpha = leaf.pixels[(y * leaf.width + leaf_x) * 4 + 3];
            SFH_REQUIRE(page.pixels[offset + 3] == 255 && composed.pixels[offset + 3] == alpha);
            for (std::size_t c = 0; c < 3; ++c) {
                SFH_REQUIRE(composed.pixels[offset + c] == (page.pixels[offset + c] * alpha + 127) / 255);
            }
        }
    }
    CoUninitialize();
}

SFH_TEST(manager_embedded_images_fit_resource_budget) {
    constexpr unsigned int ids[]{
        IDR_SFH_FLAG_LEFT, IDR_SFH_FLAG_RIGHT, IDR_SFH_LINEN_SCRAP,
        IDR_SFH_BRASS_RING, IDR_SFH_GOLD_MEDALLION, IDR_SFH_RED_SEAL, IDR_SFH_RED_SEAL_HI,
        IDR_SFH_SEPARATOR, IDR_SFH_FEATHERED_MAP, IDR_SFH_CANVAS_HIGHLIGHT, IDR_SFH_STITCHES,
        IDR_SFH_TOGGLE_TRACK, IDR_SFH_GEM_BLUE, IDR_SFH_GEM_OFF,
        IDR_SFH_SPELLBOOK_04_LEFT, IDR_SFH_SPELLBOOK_05_RIGHT, IDR_SFH_SPELLBOOK_06_LEFT,
        IDR_SFH_SPELLBOOK_07_RIGHT, IDR_SFH_SPELLBOOK_11_LEFT, IDR_SFH_SPELLBOOK_13_RIGHT,
    };
    size_t total = 0;
    for (const auto id : ids) {
        std::span<const std::uint8_t> bytes;
        SFH_REQUIRE(sfh::launcher::LoadModuleRcData(id, bytes));
        total += bytes.size();
    }
    SFH_REQUIRE(total <= 650 * 1024);
}

SFH_TEST(manager_monster_catalog_loads_story_archives_on_request) {
    using namespace sfh::launcher;
    const auto root = sfh::test::game_directory();
    if (!std::filesystem::is_regular_file(root / L"s1.obb") ||
        !std::filesystem::is_regular_file(root / L"s2.obb")) return;

    const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    SFH_REQUIRE(SUCCEEDED(com));
    ObbAssetBundle bundle;
    LoadObbMonsterCatalog(root.wstring(), bundle);
    SFH_REQUIRE(bundle.monsters.size() >= 60);
    SFH_REQUIRE(!bundle.flag_left.valid() && !bundle.canvas_highlight.valid() && !bundle.feathered_map.valid());
    for (const auto& page : bundle.spellbook_pages) SFH_REQUIRE(!page.valid());

    ObbAssetBundle cached;
    LoadObbMonsterCatalog((root / L".").wstring(), cached);
    SFH_REQUIRE(cached.monsters.size() == bundle.monsters.size());
    for (size_t i = 0; i < bundle.monsters.size(); ++i) {
        const auto& first = bundle.monsters[i];
        const auto& second = cached.monsters[i];
        SFH_REQUIRE(first.obb_path == second.obb_path && first.ktx_entry == second.ktx_entry &&
                    first.ktx_offset == second.ktx_offset);
    }
    for (const auto* ref : {&cached.monsters.front(), &cached.monsters.back()}) {
        DecodedImage image;
        SFH_REQUIRE(LoadMonsterImage(*ref, root.wstring(), image));
        SFH_REQUIRE(image.valid() && !image.premultiplied && image.display_width > 64 && image.display_height > 64);
    }
    CoUninitialize();
}

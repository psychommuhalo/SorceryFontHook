#define WIN32_LEAN_AND_MEAN
#include "../native_test_paths.h"
#include "../../settings-app/manager_obb_assets.h"

namespace sfh::launcher {
void LoadObbHomeAssets(const std::wstring&, ObbAssetBundle&);
void LoadObbSettingsAssets(const std::wstring&, ObbAssetBundle&);
void LoadObbMonsterCatalog(const std::wstring&, ObbAssetBundle&);
void LoadObbSpellbookAssets(const std::wstring&, ObbAssetBundle&);
}

SFH_TEST(manager_obb_assets_load_only_the_requested_page) {
    using namespace sfh::launcher;
    const auto root = sfh::test::game_directory();
    if (!std::filesystem::is_regular_file(root / L"common.obb") ||
        !std::filesystem::is_regular_file(root / L"s1.obb") ||
        !std::filesystem::is_regular_file(root / L"s2.obb")) return;
    const auto game_root = root.wstring();
    ObbAssetBundle bundle;
    LoadObbHomeAssets(game_root, bundle);
    SFH_REQUIRE(bundle.flag_left.valid() && bundle.feathered_map.valid());
    SFH_REQUIRE(!bundle.canvas_highlight.valid() && bundle.monsters.empty());
    for (const auto& page : bundle.spellbook_pages) SFH_REQUIRE(!page.valid());

    LoadObbSettingsAssets(game_root, bundle);
    SFH_REQUIRE(bundle.flag_left.valid() && bundle.canvas_highlight.valid());
    SFH_REQUIRE(bundle.monsters.empty());
    for (const auto& page : bundle.spellbook_pages) SFH_REQUIRE(!page.valid());

    LoadObbMonsterCatalog(game_root, bundle);
    SFH_REQUIRE(bundle.monsters.size() >= 60);
    for (const auto& page : bundle.spellbook_pages) SFH_REQUIRE(!page.valid());

    LoadObbSpellbookAssets(game_root, bundle);
    SFH_REQUIRE(bundle.monsters.size() >= 60 && bundle.flag_left.valid());
    for (const auto& page : bundle.spellbook_pages) {
        SFH_REQUIRE(page.valid() && page.premultiplied);
    }
}

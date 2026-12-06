#include "sfh/config.h"
#include "sfh/external_resource_store.h"
#include "sfh/locale.h"
#include "test_framework.h"

#include <filesystem>
#include <fstream>
#include <string_view>

namespace {

class TempDirectory {
public:
    TempDirectory() {
        wchar_t path[MAX_PATH]{};
        wchar_t name[MAX_PATH]{};
        SFH_REQUIRE(GetTempPathW(MAX_PATH, path) != 0);
        SFH_REQUIRE(GetTempFileNameW(path, L"sfh", 0, name) != 0);
        std::error_code error;
        SFH_REQUIRE(std::filesystem::remove(name, error));
        SFH_REQUIRE(std::filesystem::create_directory(name, error));
        root_ = name;
    }
    ~TempDirectory() {
        std::error_code error;
        std::filesystem::remove_all(root_, error);
    }
    const std::filesystem::path& root() const noexcept { return root_; }
private:
    std::filesystem::path root_;
};

void write(const std::filesystem::path& path, std::string_view value) {
    std::ofstream output(path, std::ios::binary);
    SFH_REQUIRE(output.good());
    output.write(value.data(), static_cast<std::streamsize>(value.size()));
}

}

SFH_TEST(locale_state_toggles_atomically_between_chinese_and_english) {
    sfh::LocaleState state({VK_F8, sfh::LocaleMode::zh});
    SFH_REQUIRE(state.mode() == sfh::LocaleMode::zh);
    SFH_REQUIRE(state.toggle_virtual_key() == VK_F8);
    state.toggle();
    SFH_REQUIRE(state.mode() == sfh::LocaleMode::en);
    state.set_mode(sfh::LocaleMode::zh);
    SFH_REQUIRE(state.mode() == sfh::LocaleMode::zh);
}

SFH_TEST(locale_toggle_poller_starts_and_stops_cleanly) {
    sfh::LocaleState state({VK_F24, sfh::LocaleMode::zh});
    sfh::LocaleTogglePoller poller;
    SFH_REQUIRE(poller.start(state, GetCurrentProcessId()));
    SFH_REQUIRE(poller.running());
    Sleep(75);
    SFH_REQUIRE(state.mode() == sfh::LocaleMode::zh);
    poller.stop();
    SFH_REQUIRE(!poller.running());
}

SFH_TEST(locale_config_accepts_q_and_f12_and_rejects_unsafe_toggle) {
    TempDirectory temp;
    std::error_code error;
    SFH_REQUIRE(std::filesystem::create_directories(temp.root() / L"mods" / L"fonts", error));
    SFH_REQUIRE(!error);
    write(temp.root() / L"mods" / L"SorceryFontHook.ini",
          "[general]\nfont_root=mods/fonts\nlocale_root=mods/locales\n"
          "toggle_key=Q\nlocale_initial=en\nmax_resource_bytes=67108864\n"
          "[fonts]\nBaskerville=zh_Baskerville\n");
    auto loaded = sfh::load_config(temp.root());
    SFH_REQUIRE(loaded.status == sfh::ConfigLoadStatus::loaded);
    SFH_REQUIRE(loaded.config->locale().has_value());
    SFH_REQUIRE(loaded.config->locale()->toggle_virtual_key == 'Q');
    SFH_REQUIRE(loaded.config->locale()->initial_mode == sfh::LocaleMode::en);

    write(temp.root() / L"mods" / L"SorceryFontHook.ini",
          "[general]\nfont_root=mods/fonts\nlocale_root=mods/locales\n"
          "toggle_key=F12\nmax_resource_bytes=67108864\n"
          "[fonts]\nBaskerville=zh_Baskerville\n");
    loaded = sfh::load_config(temp.root());
    SFH_REQUIRE(loaded.status == sfh::ConfigLoadStatus::loaded);
    SFH_REQUIRE(loaded.config->locale()->toggle_virtual_key == VK_F12);

    write(temp.root() / L"mods" / L"SorceryFontHook.ini",
          "[general]\nfont_root=mods/fonts\nlocale_root=mods/locales\n"
          "toggle_key=CTRL\nmax_resource_bytes=67108864\n"
          "[fonts]\nBaskerville=zh_Baskerville\n");
    loaded = sfh::load_config(temp.root());
    SFH_REQUIRE(loaded.status == sfh::ConfigLoadStatus::loaded);
    SFH_REQUIRE(loaded.config->locale()->toggle_virtual_key == 'Q');
}

SFH_TEST(locale_store_reads_only_selected_safe_json_root) {
    TempDirectory temp;
    std::error_code error;
    SFH_REQUIRE(std::filesystem::create_directories(temp.root() / L"mods" / L"fonts", error));
    SFH_REQUIRE(!error);
    SFH_REQUIRE(std::filesystem::create_directories(
        temp.root() / L"mods" / L"locales" / L"zh" / L"common", error));
    SFH_REQUIRE(!error);
    SFH_REQUIRE(std::filesystem::create_directories(
        temp.root() / L"mods" / L"locales" / L"en" / L"common", error));
    SFH_REQUIRE(!error);
    write(temp.root() / L"mods" / L"locales" / L"zh" / L"common" / L"spellBook.json",
          "{\"language\":\"zh\"}");
    write(temp.root() / L"mods" / L"locales" / L"en" / L"common" / L"spellBook.json",
          "{\"language\":\"en\"}");
    SFH_REQUIRE(std::filesystem::create_directories(
        temp.root() / L"mods" / L"locales" / L"zh" / L"common" / L"FightScenes", error));
    SFH_REQUIRE(!error);
    write(temp.root() / L"mods" / L"locales" / L"zh" / L"common" / L"FightScenes" /
              L"combat-ai-defs.json", "{\"nested\":true}");
    write(temp.root() / L"mods" / L"SorceryFontHook.ini",
          "[general]\nfont_root=mods/fonts\nlocale_root=mods/locales\n"
          "max_resource_bytes=67108864\n[fonts]\nBaskerville=zh_Baskerville\n");
    const auto loaded = sfh::load_config(temp.root());
    SFH_REQUIRE(loaded.status == sfh::ConfigLoadStatus::loaded);
    sfh::ExternalResourceStore store(*loaded.config);
    const auto zh = store.load_locale_json("spellBook", "json", sfh::LocaleMode::zh, "common");
    const auto en = store.load_locale_json("spellBook", "json", sfh::LocaleMode::en, "common");
    SFH_REQUIRE(zh.bytes && en.bytes);
    SFH_REQUIRE(std::string(reinterpret_cast<const char*>(zh.bytes->data()), zh.bytes->size()) ==
                "{\"language\":\"zh\"}");
    SFH_REQUIRE(std::string(reinterpret_cast<const char*>(en.bytes->data()), en.bytes->size()) ==
                "{\"language\":\"en\"}");
    const auto nested = store.load_locale_json("FightScenes/combat-ai-defs", "json",
                                               sfh::LocaleMode::zh, "common");
    SFH_REQUIRE(nested.bytes);
    SFH_REQUIRE(!store.load_locale_json("..\\escape", "json", sfh::LocaleMode::zh,
                                        "common").bytes);
    SFH_REQUIRE(!store.load_locale_json("FightScenes//escape", "json", sfh::LocaleMode::zh,
                                        "common").bytes);
    SFH_REQUIRE(!store.load_locale_json("spellBook", "ktx", sfh::LocaleMode::zh,
                                        "common").bytes);
}

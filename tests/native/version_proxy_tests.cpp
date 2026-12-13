#include "sfh/bootstrap.h"
#include "sfh/config.h"
#include "sfh/external_resource_store.h"
#include "sfh/install_state_reader.h"
#include "sfh/runtime_layouts.h"
#include "../../src/pak_route_hook.h"
#include "test_framework.h"

#include <Windows.h>
#include <array>
#include <bit>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>

namespace sfh::detail {
bool running_under_wine() noexcept;
std::unique_ptr<LocaleState> make_overlay_locale_state(
    const Config& config, bool packed_locale, bool original_profile, Logger* logger);
bool dynamic_sentence_bootstrap_enabled(bool configured, bool packed_locale,
                                         const std::filesystem::path& backup_root,
                                         const installer::StateResult& state) noexcept;
}

namespace {
constexpr std::array export_names{
    "GetFileVersionInfoA", "GetFileVersionInfoByHandle", "GetFileVersionInfoExA",
    "GetFileVersionInfoExW", "GetFileVersionInfoSizeA", "GetFileVersionInfoSizeExA",
    "GetFileVersionInfoSizeExW", "GetFileVersionInfoSizeW", "GetFileVersionInfoW",
    "VerFindFileA", "VerFindFileW", "VerInstallFileA", "VerInstallFileW",
    "VerLanguageNameA", "VerLanguageNameW", "VerQueryValueA", "VerQueryValueW",
};

std::filesystem::path executable_path() {
    std::array<wchar_t, 32768> path{};
    const auto count = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    SFH_REQUIRE(count && count < path.size());
    return std::filesystem::path(path.data());
}

std::filesystem::path system_version_path() {
    std::array<wchar_t, MAX_PATH> path{};
    const auto count = GetSystemDirectoryW(path.data(), static_cast<UINT>(path.size()));
    SFH_REQUIRE(count && count < path.size());
    return std::filesystem::path(path.data()) / L"version.dll";
}

class ProxyTempDirectory {
public:
    ProxyTempDirectory() {
        std::array<wchar_t, MAX_PATH> parent{}, name{};
        SFH_REQUIRE(GetTempPathW(static_cast<DWORD>(parent.size()), parent.data()));
        SFH_REQUIRE(GetTempFileNameW(parent.data(), L"h7", 0, name.data()));
        path_ = name.data();
        SFH_REQUIRE(std::filesystem::remove(path_));
        SFH_REQUIRE(std::filesystem::create_directory(path_));
    }
    ~ProxyTempDirectory() {
        std::error_code error;
        std::filesystem::remove_all(path_, error);
    }
    const std::filesystem::path& path() const noexcept { return path_; }

private:
    std::filesystem::path path_;
};

void write_file(const std::filesystem::path& path, std::string_view contents) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    SFH_REQUIRE(output.write(contents.data(), static_cast<std::streamsize>(contents.size())));
}

void verify_forwarders(const std::filesystem::path& path, bool missing_private_api = false) {
    static_assert(sizeof(void*) == 4);
    SFH_REQUIRE(std::filesystem::file_size(path) <= 32 * 1024);
    const auto proxy = LoadLibraryW(path.c_str());
    SFH_REQUIRE(proxy);
    const auto system = LoadLibraryW(system_version_path().c_str());
    SFH_REQUIRE(system && system != proxy);
    const auto* base = reinterpret_cast<const unsigned char*>(proxy);
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS32*>(base + dos->e_lfanew);
    SFH_REQUIRE(nt->FileHeader.Machine == IMAGE_FILE_MACHINE_I386);
    const auto& exports_entry = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
    const auto* exports = reinterpret_cast<const IMAGE_EXPORT_DIRECTORY*>(base + exports_entry.VirtualAddress);
    SFH_REQUIRE(exports->NumberOfFunctions == 17 && exports->NumberOfNames == 17);
    const auto& imports_entry = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    const auto* imports = reinterpret_cast<const IMAGE_IMPORT_DESCRIPTOR*>(base + imports_entry.VirtualAddress);
    SFH_REQUIRE(_stricmp(reinterpret_cast<const char*>(base + imports[0].Name), "kernel32.dll") == 0);
    SFH_REQUIRE(imports[1].Name == 0);
    SFH_REQUIRE(nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_DELAY_IMPORT].Size == 0);
    for (std::size_t index = 0; index < export_names.size(); ++index) {
        const auto address = GetProcAddress(proxy, export_names[index]);
        SFH_REQUIRE(address && address == GetProcAddress(proxy, MAKEINTRESOURCEA(index + 1)));
        const auto* code = reinterpret_cast<const unsigned char*>(address);
        SFH_REQUIRE(code[0] == 0xff && code[1] == 0x25);
        const FARPROC* slot{};
        std::memcpy(&slot, code + 2, sizeof(slot));
        const auto real = GetProcAddress(system, export_names[index]);
        if (real && !(missing_private_api && index == 1)) {
            SFH_REQUIRE(*slot == real);
        } else {
            SFH_REQUIRE(index == 1);
            using ByHandle = BOOL (WINAPI*)(DWORD, HANDLE, LPVOID*, LPDWORD);
            const auto unavailable = std::bit_cast<ByHandle>(address);
            LPVOID data = reinterpret_cast<LPVOID>(1);
            DWORD size = 1;
            SFH_REQUIRE(!unavailable(0, INVALID_HANDLE_VALUE, &data, &size));
            SFH_REQUIRE(!data && !size && GetLastError() == ERROR_CALL_NOT_IMPLEMENTED);
        }
    }
    using LanguageName = DWORD (WINAPI*)(DWORD, LPWSTR, DWORD);
    const auto call_proxy = std::bit_cast<LanguageName>(GetProcAddress(proxy, "VerLanguageNameW"));
    const auto call_system = std::bit_cast<LanguageName>(GetProcAddress(system, "VerLanguageNameW"));
    std::array<wchar_t, 128> actual{}, expected{};
    SFH_REQUIRE(call_proxy(0x409, actual.data(), static_cast<DWORD>(actual.size())) ==
                call_system(0x409, expected.data(), static_cast<DWORD>(expected.size())));
    SFH_REQUIRE(actual == expected && actual[0]);
    FreeLibrary(system);
    FreeLibrary(proxy);
}
}

SFH_TEST(version_proxy_forwards_all_17_system_exports) {
    verify_forwarders(executable_path().parent_path() / L"version.dll");
}

namespace {
void run_proxy_child(bool with_hook, bool missing_private_api = false) {
    ProxyTempDirectory temp;
    const auto root = temp.path();
    const auto child = root / L"sfh-version-proxy-child.exe";
    const auto proxy_source = executable_path().parent_path() / L"version.dll";
    std::filesystem::copy_file(executable_path(), child);
    std::filesystem::copy_file(proxy_source, root / L"version.dll");
    if (missing_private_api) {
        std::ifstream input(root / L"version.dll", std::ios::binary);
        SFH_REQUIRE(input);
        std::string image{std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
        input.close();
        const std::string name = "GetFileVersionInfoByHandle";
        const auto lookup = image.find(name);
        SFH_REQUIRE(lookup != std::string::npos && image.find(name, lookup + name.size()) != std::string::npos);
        // The compiler's lookup string precedes the linker's public export name.
        image.replace(lookup, name.size(), name.size(), 'x');
        write_file(root / L"version.dll", image);
        write_file(root / L"missing-private-api", "1");
    }
    const auto cwd = root / L"other-working-directory";
    const auto decoy = cwd / L"SorceryFontHook";
    std::filesystem::create_directories(decoy);
    std::filesystem::copy_file(proxy_source, decoy / L"SorceryFontHook.dll");
    if (with_hook) {
        std::filesystem::create_directories(root / L"SorceryFontHook");
        // The CRT-free proxy also supplies an independently loadable stand-in.
        std::filesystem::copy_file(proxy_source, root / L"SorceryFontHook/SorceryFontHook.dll");
    }
    const auto quote = std::wstring(1, L'"');
    auto command = quote + child.native() + quote + L" --filter version_proxy_child_probe";
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    SFH_REQUIRE(CreateProcessW(child.c_str(), command.data(), nullptr, nullptr, FALSE,
                              CREATE_NO_WINDOW, nullptr, cwd.c_str(), &startup, &process));
    CloseHandle(process.hThread);
    const auto waited = WaitForSingleObject(process.hProcess, 15000);
    if (waited != WAIT_OBJECT_0) TerminateProcess(process.hProcess, 1);
    DWORD exit_code{};
    SFH_REQUIRE(GetExitCodeProcess(process.hProcess, &exit_code));
    CloseHandle(process.hProcess);
    SFH_REQUIRE(waited == WAIT_OBJECT_0 && exit_code == 0);
}
}

namespace {
constexpr std::string_view packed_ui =
    R"({"schema":"sorcery-ui-strings/v1","exact":{"Cancel":"取消"},"format":{}})";

std::string empty_layout_pack() {
    std::string rlb(38, 0);
    rlb.replace(0, 5, "RLB01");
    rlb[16] = 1;
    rlb[24] = 64;
    rlb[35] = 64;
    rlb += std::string(64, '3');
    constexpr auto align16 = [](size_t value) { return (value + 15) & ~size_t{15}; };
    constexpr auto start = align16(64 + 19 + 15);
    const auto ui_start = align16(start + rlb.size());
    std::string pack(start, 0);
    pack.replace(0, 8, "SFHPAK01");
    pack[8] = 2;
    pack[12] = static_cast<char>(start);
    pack[16] = 64;
    pack[20] = 19;
    pack[24] = static_cast<char>(start);
    pack[28] = static_cast<char>(rlb.size());
    pack[32] = static_cast<char>(rlb.size());
    pack[40] = 83;
    pack[44] = 15;
    pack[48] = static_cast<char>(ui_start);
    pack[52] = static_cast<char>(packed_ui.size());
    pack[56] = static_cast<char>(packed_ui.size());
    pack.replace(64, 19, "runtime-layouts.rlb");
    pack.replace(83, 15, "ui-strings.json");
    pack += rlb;
    pack.resize(ui_start, 0);
    pack += packed_ui;
    return pack;
}

constexpr std::string_view standalone_ini = R"([general]
font_root=mods/fonts
max_resource_bytes=67108864
dynamic_sentence_layout=on
[fonts]
Baskerville=zh_Baskerville
[language]
profile=)";
}

SFH_TEST(version_proxy_missing_hook_delegates) {
    run_proxy_child(false);
}

SFH_TEST(version_proxy_loads_fixed_game_directory_hook) {
    run_proxy_child(true);
}

SFH_TEST(version_proxy_child_probe) {
    const auto executable = executable_path();
    if (executable.filename() != L"sfh-version-proxy-child.exe") return;
    const auto root = executable.parent_path();
    verify_forwarders(root / L"version.dll", std::filesystem::exists(root / L"missing-private-api"));
    const auto hook = root / L"SorceryFontHook/SorceryFontHook.dll";
    if (std::filesystem::exists(hook)) {
        const auto deadline = GetTickCount64() + 5000;
        while (!GetModuleHandleW(hook.c_str()) && GetTickCount64() < deadline) Sleep(1);
        SFH_REQUIRE(GetModuleHandleW(hook.c_str()));
    } else {
        SFH_REQUIRE(!GetModuleHandleW(hook.c_str()));
    }
    SFH_REQUIRE(!GetModuleHandleW((std::filesystem::current_path() /
        L"SorceryFontHook/SorceryFontHook.dll").c_str()));
}

SFH_TEST(version_proxy_standalone_pack_loads_layouts_without_install_state) {
    ProxyTempDirectory temp;
    const auto root = temp.path() / L"SorceryFontHook";
    const auto backup = temp.path() / L"backup";
    const auto hook = root / L"SorceryFontHook.dll";
    const auto pak = root / L"localization/locale.sfhpak";
    write_file(hook, "readable-hook");
    write_file(pak, empty_layout_pack());
    const auto defaults = root / L"defaults/mods/SorceryFontHook.ini";
    write_file(defaults, std::string(standalone_ini) + "zh-CN");
    auto loaded = sfh::load_config(root);
    SFH_REQUIRE(loaded.config && loaded.config->dynamic_sentence_layout_enabled());
    auto locale = sfh::detail::make_overlay_locale_state(*loaded.config, true, false, nullptr);
    SFH_REQUIRE(locale && locale->mode() == sfh::LocaleMode::zh);
    const auto original_locale = sfh::detail::make_overlay_locale_state(*loaded.config, true, true, nullptr);
    SFH_REQUIRE(original_locale && original_locale->mode() == sfh::LocaleMode::en);
    const auto state = sfh::state_reader::read_install_state(backup);
    SFH_REQUIRE(!state.ok);
    const auto enabled = [&](bool packed) {
        return sfh::detail::dynamic_sentence_bootstrap_enabled(
            loaded.config->dynamic_sentence_layout_enabled(), packed, backup, state);
    };
    SFH_REQUIRE(enabled(true) && !enabled(false));
    const auto layouts = sfh::detail::load_dynamic_sentence_generation(temp.path(), hook);
    SFH_REQUIRE(layouts && layouts->registry_sha256() == std::string(64, '3'));
    const auto overlay = sfh::open_locale_pak(pak);
    const auto ui = sfh::read_locale_pak_metadata(overlay, "ui-strings.json");
    SFH_REQUIRE(ui.owner && ui.bytes.size() == packed_ui.size());
    SFH_REQUIRE(std::memcmp(ui.bytes.data(), packed_ui.data(), packed_ui.size()) == 0);
    write_file(root / L"mods/SorceryFontHook.ini", std::string(standalone_ini) + "original");
    loaded = sfh::load_config(root);
    SFH_REQUIRE(loaded.config && !enabled(true));
    locale = sfh::detail::make_overlay_locale_state(*loaded.config, true, false, nullptr);
    SFH_REQUIRE(locale && locale->mode() == sfh::LocaleMode::en);
    write_file(root / L"mods/SorceryFontHook.ini", std::string(standalone_ini) + "zh-CN");
    loaded = sfh::load_config(root);
    SFH_REQUIRE(loaded.config && enabled(true));
    write_file(backup / L"install.state", "incomplete-state");
    SFH_REQUIRE(!enabled(true));
    sfh::installer::StateResult original;
    original.ok = true;
    original.state.schema_version = 3;
    original.state.phase = "committed";
    original.state.active_profile = "original";
    SFH_REQUIRE(!sfh::detail::dynamic_sentence_bootstrap_enabled(true, true, backup, original));
    original.state.active_profile = "zh-CN";
    SFH_REQUIRE(sfh::detail::dynamic_sentence_bootstrap_enabled(true, true, backup, original));
    SFH_REQUIRE(std::filesystem::remove(backup / L"install.state"));

    constexpr std::string_view chinese_json = R"({"text":"独立中文资源"})";
    write_file(root / L"localization/zh/s1/FightScenes/probe.json", chinese_json);
    for (const std::string profile : {"zh-CN", "original"}) {
        auto ini = std::string(standalone_ini);
        ini.insert(ini.find("font_root="), R"(locale_root=localization
locale_initial=zh
)");
        write_file(root / L"mods/SorceryFontHook.ini", ini + profile);
        loaded = sfh::load_config(root);
        SFH_REQUIRE(loaded.config && !std::filesystem::exists(backup / L"install.state"));
        locale = sfh::detail::make_overlay_locale_state(*loaded.config, true, false, nullptr);
        SFH_REQUIRE(locale && (locale->mode() == sfh::LocaleMode::zh) == (profile == "zh-CN"));
        SFH_REQUIRE(enabled(true) == (profile == "zh-CN"));
        const sfh::ExternalResourceStore store(*loaded.config);
        const auto loader = sfh::make_pak_locale_loader(store);
        const auto resource = loader.load(loader.context, "FightScenes/probe", "json", locale->mode(), "s1");
        if (profile == "zh-CN") {
            SFH_REQUIRE(resource.bytes && resource.bytes->size() == chinese_json.size());
            SFH_REQUIRE(std::memcmp(resource.bytes->data(), chinese_json.data(), chinese_json.size()) == 0);
        } else {
            SFH_REQUIRE(!resource.bytes);
        }
    }
}

SFH_TEST(version_proxy_missing_private_export_keeps_dll_loadable) {
    run_proxy_child(false, true);
}

SFH_TEST(version_proxy_wine_follows_symlinked_localization_without_cycles) {
    if (!sfh::detail::running_under_wine()) {
        std::puts("SKIP Wine symlink traversal requires Wine");
        return;
    }
    ProxyTempDirectory temp;
    const auto root = temp.path() / L"SorceryFontHook";
    const auto assets = temp.path() / L"mounted-assets";
    std::filesystem::create_directories(root);
    std::filesystem::create_directories(assets / L"mods/fonts");
    std::filesystem::create_directories(assets / L"pages");
    std::filesystem::create_directories(assets / L"textures");
    std::filesystem::create_directory_symlink(assets / L"mods", root / L"mods");
    std::filesystem::create_directory_symlink(assets / L"pages", root / L"pages");
    std::filesystem::create_directory_symlink(assets / L"textures", root / L"textures");
    std::filesystem::create_directories(root / L"localization/zh/s1");
    std::filesystem::create_directories(assets / L"nested");
    std::filesystem::create_directory_symlink(assets / L"nested", root / L"localization/zh/s1/story");
    std::filesystem::create_directory_symlink(root / L"localization", assets / L"nested/again");
    write_file(assets / L"nested/page.json", "{}");
    write_file(root / L"mods/SorceryFontHook.ini", R"([general]
font_root=mods/fonts
spellbook_root=pages
ui_textures_root=textures
locale_root=localization
max_resource_bytes=67108864
[fonts]
Baskerville=zh_Baskerville
)");
    const auto loaded = sfh::load_config(root);
    SFH_REQUIRE(loaded.config);
    const sfh::ExternalResourceStore store(*loaded.config);
    SFH_REQUIRE(store.load_locale_json("story/page", "json", sfh::LocaleMode::zh, "s1").bytes);
    write_file(root / L"mods/SorceryFontHook.ini", R"([general]
font_root=../mounted-assets/mods/fonts
max_resource_bytes=67108864
[fonts]
Baskerville=zh_Baskerville
)");
    SFH_REQUIRE(sfh::load_config(root).status == sfh::ConfigLoadStatus::invalid);
}

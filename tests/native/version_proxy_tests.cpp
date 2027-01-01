#include "sfh/config.h"
#include "sfh/external_resource_store.h"
#include "../../runtime/src/pak_route_hook.h"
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
    const Config& config, bool packed_locale, Logger* logger);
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

HMODULE load_proxy(const std::filesystem::path& path) {
    static_assert(sizeof(void*) == 4);
    SFH_REQUIRE(std::filesystem::file_size(path) <= 32 * 1024);
    const auto proxy = LoadLibraryW(path.c_str());
    SFH_REQUIRE(proxy);
    return proxy;
}

void verify_forwarders(HMODULE proxy, bool missing_private_api = false) {
    // Exercise the first-call resolver before inspecting the final jump slots.
    using LanguageName = DWORD (WINAPI*)(DWORD, LPWSTR, DWORD);
    const auto call_proxy = std::bit_cast<LanguageName>(GetProcAddress(proxy, "VerLanguageNameW"));
    SFH_REQUIRE(call_proxy);
    std::array<wchar_t, 128> actual{}, expected{};
    const auto count = call_proxy(0x409, actual.data(), static_cast<DWORD>(actual.size()));
    const auto system = LoadLibraryW(system_version_path().c_str());
    SFH_REQUIRE(system && system != proxy);
    const auto call_system = std::bit_cast<LanguageName>(GetProcAddress(system, "VerLanguageNameW"));
    SFH_REQUIRE(call_system && count == call_system(0x409, expected.data(), static_cast<DWORD>(expected.size())));
    SFH_REQUIRE(actual == expected && actual[0]);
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
    FreeLibrary(system);
}
}

SFH_TEST(version_proxy_forwards_all_17_system_exports) {
    const auto proxy = load_proxy(executable_path().parent_path() / L"version.dll");
    verify_forwarders(proxy);
    FreeLibrary(proxy);
}

namespace {
HMODULE verify_attach_dpi(const std::filesystem::path& path, bool with_hook) {
    const auto user32 = GetModuleHandleW(L"user32.dll");
    SFH_REQUIRE(user32);
    using Context = DPI_AWARENESS_CONTEXT;
    const auto process_context = std::bit_cast<Context (WINAPI*)(HANDLE)>(
        GetProcAddress(user32, "GetDpiAwarenessContextForProcess"));
    const auto thread_context = std::bit_cast<Context (WINAPI*)()>(
        GetProcAddress(user32, "GetThreadDpiAwarenessContext"));
    const auto equal = std::bit_cast<BOOL (WINAPI*)(Context, Context)>(
        GetProcAddress(user32, "AreDpiAwarenessContextsEqual"));
    const auto valid = std::bit_cast<BOOL (WINAPI*)(Context)>(
        GetProcAddress(user32, "IsValidDpiAwarenessContext"));
    const auto aware = std::bit_cast<BOOL (WINAPI*)()>(GetProcAddress(user32, "IsProcessDPIAware"));
    SFH_REQUIRE(aware);
    const auto current = [=]() -> Context {
        if (process_context) return process_context(GetCurrentProcess());
        return thread_context ? thread_context() : nullptr;
    };

    const bool system_aware = std::filesystem::exists(path.parent_path() / L"system-aware");
    if (system_aware) {
        const auto set_aware = std::bit_cast<BOOL (WINAPI*)()>(GetProcAddress(user32, "SetProcessDPIAware"));
        SFH_REQUIRE(set_aware && set_aware() && aware());
    }
    const auto before = current();
    const auto was_aware = aware();
    const bool expect_off = std::filesystem::exists(path.parent_path() / L"expect-dpi-off");
    const auto proxy = load_proxy(path);
    if (!with_hook || system_aware || expect_off) {
        if (expect_off) SFH_REQUIRE(!was_aware);
        SFH_REQUIRE(aware() == was_aware);
        if (before && equal) SFH_REQUIRE(equal(current(), before));
        return proxy;
    }

    SFH_REQUIRE(!was_aware && aware());
    if (GetProcAddress(user32, "SetProcessDpiAwarenessContext")) {
        SFH_REQUIRE(valid && equal && current());
        Context expected = DPI_AWARENESS_CONTEXT_SYSTEM_AWARE;
        if (valid(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2)) {
            expected = DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2;
        } else if (valid(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE)) {
            expected = DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE;
        }
        SFH_REQUIRE(equal(current(), expected));
    }
    return proxy;
}

struct ProxyChildOptions {
    bool with_hook{};
    bool missing_private_api{};
    bool system_aware{};
    std::string_view user_ini{};
    std::string_view default_ini{};
    bool expect_dpi_off{};
};

void run_proxy_child(ProxyChildOptions options) {
    ProxyTempDirectory temp;
    const auto root = temp.path();
    const auto child = root / L"sfh-version-proxy-child.exe";
    const auto proxy_source = executable_path().parent_path() / L"version.dll";
    std::filesystem::copy_file(executable_path(), child);
    // Keep the proxy out of the child loader's search path until the DPI snapshot.
    const auto staged = root / L"version.staged";
    std::filesystem::copy_file(proxy_source, staged);
    if (options.system_aware) write_file(root / L"system-aware", "1");
    if (options.expect_dpi_off) write_file(root / L"expect-dpi-off", "1");
    if (options.missing_private_api) {
        std::ifstream input(staged, std::ios::binary);
        SFH_REQUIRE(input);
        std::string image{std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
        input.close();
        const std::string name = "GetFileVersionInfoByHandle";
        const auto lookup = image.find(name);
        SFH_REQUIRE(lookup != std::string::npos && image.find(name, lookup + name.size()) != std::string::npos);
        // The compiler's lookup string precedes the linker's public export name.
        image.replace(lookup, name.size(), name.size(), 'x');
        write_file(staged, image);
        write_file(root / L"missing-private-api", "1");
    }
    const auto cwd = root / L"other-working-directory";
    const auto decoy = cwd / L"SorceryFontHook";
    std::filesystem::create_directories(decoy);
    std::filesystem::copy_file(proxy_source, decoy / L"SorceryFontHook.dll");
    if (options.with_hook) {
        const auto directory = root / L"SorceryFontHook";
        std::filesystem::create_directories(directory);
        if (!options.user_ini.empty()) write_file(directory / L"mods/SorceryFontHook.ini", options.user_ini);
        if (!options.default_ini.empty()) {
            write_file(directory / L"defaults/mods/SorceryFontHook.ini", options.default_ini);
        }
        // The stand-in must never set DPI on behalf of the proxy.
        std::filesystem::copy_file(system_version_path(), directory / L"SorceryFontHook.dll");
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
constexpr std::string_view packed_ui_name = "ui-strings.tsv";
constexpr std::string_view packed_ui = "exact\tCancel\t取消\n";

std::string ui_pack() {
    constexpr auto start = (40 + packed_ui_name.size() + 15) & ~std::size_t{15};
    std::string pack(start, 0);
    pack.replace(0, 8, "SFHPAK01");
    pack[8] = 1;
    pack[12] = static_cast<char>(start);
    pack[16] = 40;
    pack[20] = static_cast<char>(packed_ui_name.size());
    pack[24] = static_cast<char>(start);
    pack[28] = static_cast<char>(packed_ui.size());
    pack[32] = static_cast<char>(packed_ui.size());
    pack.replace(40, packed_ui_name.size(), packed_ui_name);
    pack += packed_ui;
    return pack;
}

constexpr std::string_view standalone_ini = R"([general]
font_root=mods/fonts
max_resource_bytes=67108864
[fonts]
Baskerville=zh_Baskerville
[language]
profile=)";
}

SFH_TEST(version_proxy_missing_hook_delegates) {
    run_proxy_child({});
}

SFH_TEST(version_proxy_loads_fixed_game_directory_hook) {
    run_proxy_child({.with_hook = true});
}

SFH_TEST(version_proxy_respects_existing_system_dpi_awareness) {
    run_proxy_child({.with_hook = true, .system_aware = true});
}

SFH_TEST(version_proxy_high_dpi_off_still_loads_hook_and_user_ini_takes_priority) {
    constexpr auto off = "\xEF\xBB\xBF[ GeNeRaL ]\r\n\tHIGH_DPI = oFf ";
    constexpr auto on = "[general]\nhigh_dpi=on\n";
    run_proxy_child({.with_hook = true, .user_ini = off, .default_ini = on, .expect_dpi_off = true});
    run_proxy_child({.with_hook = true, .default_ini = off, .expect_dpi_off = true});
    run_proxy_child({.with_hook = true, .user_ini = on, .default_ini = off});
    run_proxy_child({.with_hook = true, .user_ini = "[general]\n; high_dpi=off\n[update]\nhigh_dpi=off\n",
                     .default_ini = off});
}

SFH_TEST(version_proxy_high_dpi_requires_a_complete_off_value_within_64_kib) {
    run_proxy_child({.with_hook = true, .user_ini = "[general]\nhigh_dpi=offsite\n"});
    const std::string tail = "\n[general]\nhigh_dpi=off";
    const std::string at_limit = ";" + std::string(65536 - tail.size() - 1, ' ') + tail;
    run_proxy_child({.with_hook = true, .user_ini = at_limit, .expect_dpi_off = true});
    run_proxy_child({.with_hook = true, .user_ini = at_limit + "\n"});
    run_proxy_child({.with_hook = true, .user_ini = at_limit + "site\n"});
}

SFH_TEST(version_proxy_child_probe) {
    const auto executable = executable_path();
    if (executable.filename() != L"sfh-version-proxy-child.exe") return;
    const auto root = executable.parent_path();
    const auto path = root / L"version.dll";
    std::filesystem::rename(root / L"version.staged", path);
    const auto hook = root / L"SorceryFontHook/SorceryFontHook.dll";
    const bool with_hook = std::filesystem::exists(hook);
    const auto proxy = verify_attach_dpi(path, with_hook);
    verify_forwarders(proxy, std::filesystem::exists(root / L"missing-private-api"));
    SFH_REQUIRE(FreeLibrary(proxy));
    if (with_hook) {
        const auto deadline = GetTickCount64() + 5000;
        while (!GetModuleHandleW(hook.c_str()) && GetTickCount64() < deadline) Sleep(1);
        SFH_REQUIRE(GetModuleHandleW(hook.c_str()));
    } else {
        SFH_REQUIRE(!GetModuleHandleW(path.c_str()));
        SFH_REQUIRE(!GetModuleHandleW(hook.c_str()));
    }
    SFH_REQUIRE(!GetModuleHandleW((std::filesystem::current_path() /
        L"SorceryFontHook/SorceryFontHook.dll").c_str()));
}

SFH_TEST(version_proxy_standalone_pack_loads_ui_and_selects_language) {
    ProxyTempDirectory temp;
    const auto root = temp.path() / L"SorceryFontHook";
    const auto pak = root / L"localization/locale.sfhpak";
    write_file(pak, ui_pack());
    const auto defaults = root / L"defaults/mods/SorceryFontHook.ini";
    write_file(defaults, std::string(standalone_ini) + "zh-CN");
    auto loaded = sfh::load_config(root);
    SFH_REQUIRE(loaded.config);
    auto locale = sfh::detail::make_overlay_locale_state(*loaded.config, true, nullptr);
    SFH_REQUIRE(locale && locale->mode() == sfh::LocaleMode::zh);
    const auto overlay = sfh::open_locale_pak(pak);
    const auto ui = sfh::read_locale_pak_metadata(overlay, packed_ui_name);
    SFH_REQUIRE(ui.owner && ui.bytes.size() == packed_ui.size());
    SFH_REQUIRE(std::memcmp(ui.bytes.data(), packed_ui.data(), packed_ui.size()) == 0);
    write_file(root / L"mods/SorceryFontHook.ini", std::string(standalone_ini) + "original");
    loaded = sfh::load_config(root);
    SFH_REQUIRE(loaded.config);
    locale = sfh::detail::make_overlay_locale_state(*loaded.config, true, nullptr);
    SFH_REQUIRE(locale && locale->mode() == sfh::LocaleMode::en);

    constexpr std::string_view chinese_json = R"({"text":"独立中文资源"})";
    write_file(root / L"localization/zh/s1/FightScenes/probe.json", chinese_json);
    for (const std::string profile : {"zh-CN", "original"}) {
        auto ini = std::string(standalone_ini);
        ini.insert(ini.find("font_root="), R"(locale_root=localization
locale_initial=zh
)");
        write_file(root / L"mods/SorceryFontHook.ini", ini + profile);
        loaded = sfh::load_config(root);
        SFH_REQUIRE(loaded.config);
        locale = sfh::detail::make_overlay_locale_state(*loaded.config, true, nullptr);
        SFH_REQUIRE(locale && (locale->mode() == sfh::LocaleMode::zh) == (profile == "zh-CN"));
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
    run_proxy_child({.missing_private_api = true});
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
    std::filesystem::create_directories(assets / L"textures");
    std::filesystem::create_directory_symlink(assets / L"mods", root / L"mods");
    std::filesystem::create_directory_symlink(assets / L"textures", root / L"textures");
    std::filesystem::create_directories(root / L"localization/zh/s1");
    std::filesystem::create_directories(assets / L"nested");
    std::filesystem::create_directory_symlink(assets / L"nested", root / L"localization/zh/s1/story");
    std::filesystem::create_directory_symlink(root / L"localization", assets / L"nested/again");
    write_file(assets / L"nested/page.json", "{}");
    write_file(root / L"mods/SorceryFontHook.ini", R"([general]
font_root=mods/fonts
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
ui_textures_root=../mounted-assets/textures
max_resource_bytes=67108864
[fonts]
Baskerville=zh_Baskerville
)");
    SFH_REQUIRE(sfh::load_config(root).status == sfh::ConfigLoadStatus::invalid);
}

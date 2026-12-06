#include "sfh/install_manifest.h"
#include "test_framework.h"

#include <Windows.h>

#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

constexpr std::string_view game_hash =
    "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA";
constexpr std::string_view zlib_hash =
    "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA";
constexpr std::string_view obb_hash =
    "43136407EE8051A025E41FB3FFF4D3218C620E3F8DAEE63BE4733FD3AA686598";
constexpr std::string_view packed_hash =
    "CCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCC";
constexpr std::string_view decoded_hash =
    "DDDDDDDDDDDDDDDDDDDDDDDDDDDDDDDDDDDDDDDDDDDDDDDDDDDDDDDDDDDDDDDD";

class TemporaryDirectory {
public:
    TemporaryDirectory() {
        static unsigned counter = 0;
        path_ = std::filesystem::temp_directory_path() /
            (L"sfh-install-manifest-test-" + std::to_wstring(GetCurrentProcessId()) + L"-" +
             std::to_wstring(++counter));
        std::filesystem::remove_all(path_);
        std::filesystem::create_directories(path_);
    }

    ~TemporaryDirectory() { std::filesystem::remove_all(path_); }

    const std::filesystem::path& path() const noexcept { return path_; }

private:
    std::filesystem::path path_;
};

std::string join_lines(const std::vector<std::string>& lines) {
    std::string result;
    for (const auto& line : lines) {
        result += line;
        result += "\r\n";
    }
    return result;
}

std::vector<std::string> valid_manifest_lines() {
    return {
        "schema\tsorcery-font-hook-obb-install/v1",
        "release\t1",
        "game\tSorcery!.exe\t8217088\t" + std::string(game_hash),
        "zlib\tzlib1.dll\t123456\t" + std::string(zlib_hash),
        "obb\tcommon.obb\t216860612\t" + std::string(obb_hash),
        "replace\tcommon.obb\tspellBook.json\tlocalization/payload/common/spellBook.json.zlib\t321\t" +
            std::string(packed_hash) + "\t456\t" + std::string(decoded_hash) + "\tzlib",
        "replace\tcommon.obb\ttext/%E4%B8%AD.json\tlocalization/payload/common/text/%E4%B8%AD.json.raw\t7\t" +
            std::string(decoded_hash) + "\t7\t" + std::string(packed_hash) + "\traw",
    };
}

void write_bytes(const std::filesystem::path& path, std::string_view bytes) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    SFH_REQUIRE(output.good());
    output.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    SFH_REQUIRE(output.good());
}

std::string read_bytes(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    SFH_REQUIRE(input.good());
    const auto end = input.tellg();
    SFH_REQUIRE(end != std::streampos{-1});
    std::string bytes(static_cast<std::size_t>(end), '\0');
    input.seekg(0, std::ios::beg);
    if (!bytes.empty()) input.read(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    SFH_REQUIRE(input.good());
    return bytes;
}

void require_invalid_manifest(const std::string& bytes) {
    TemporaryDirectory package;
    write_bytes(package.path() / L"localization" / L"install.manifest", bytes);
    const auto result = sfh::installer::load_install_manifest(package.path().wstring());
    SFH_REQUIRE(!result.ok);
    SFH_REQUIRE(!result.error.empty());
}

sfh::installer::Sha256 repeated_hash(unsigned char value) {
    sfh::installer::Sha256 result{};
    result.fill(value);
    return result;
}

sfh::installer::InstallState make_state(std::string transaction_id, std::string phase,
                                        unsigned char hash_seed) {
    sfh::installer::InstallState state;
    state.schema_version = 2;
    state.release = 7;
    state.base = "original";
    state.active_profile = "zh-CN";
    state.active_manifest_sha256 = repeated_hash(static_cast<unsigned char>(hash_seed + 3));
    state.payload_tree_sha256 = repeated_hash(static_cast<unsigned char>(hash_seed + 4));
    state.generation = 9;
    state.operation = "install";
    state.transaction_id = std::move(transaction_id);
    state.phase = std::move(phase);
    state.proxy_hash = repeated_hash(hash_seed);
    state.originals = {{"common.obb", 216'860'612, repeated_hash(0x22)},
                       {"Sorcery!.exe", 8'217'088, repeated_hash(0x33)}};
    state.installed = {{"common.obb", 216'860'700, repeated_hash(hash_seed + 1)},
                       {"Sorcery!.exe", 500'000, repeated_hash(hash_seed + 2)}};
    if (state.phase == "committed") {
        state.completed_swaps = {"common.obb", "Sorcery!.exe"};
    }
    return state;
}

std::vector<std::string> valid_state_lines() {
    return {
        "schema\tsorcery-font-hook-install-state/v2",
        "release\t1",
        "base\toriginal",
        "active_profile\tzh-CN",
        "active_manifest_sha256\tAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA",
        "payload_tree_sha256\tBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBB",
        "generation\t1",
        "operation\tinstall",
        "transaction\ttx-1",
        "phase\tcommitted",
        "proxy\t1111111111111111111111111111111111111111111111111111111111111111",
        "original\tcommon.obb\t10\t2222222222222222222222222222222222222222222222222222222222222222",
        "installed\tcommon.obb\t11\t3333333333333333333333333333333333333333333333333333333333333333",
        "swap\tcommon.obb",
    };
}

std::vector<std::string> valid_legacy_state_lines() {
    return {
        "schema\tsorcery-font-hook-install-state/v1",
        "release\t1",
        "transaction\ttx-1",
        "phase\tcommitted",
        "proxy\t1111111111111111111111111111111111111111111111111111111111111111",
        "original\tcommon.obb\t10\t2222222222222222222222222222222222222222222222222222222222222222",
        "installed\tcommon.obb\t11\t3333333333333333333333333333333333333333333333333333333333333333",
        "swap\tcommon.obb",
    };
}

void require_invalid_state(const std::string& bytes) {
    TemporaryDirectory backup;
    write_bytes(backup.path() / L"install.state", bytes);
    const auto result = sfh::installer::load_install_state(backup.path().wstring());
    SFH_REQUIRE(!result.ok);
    SFH_REQUIRE(!result.error.empty());
}

bool same_file(const sfh::installer::InstallFile& left,
               const sfh::installer::InstallFile& right) {
    return left.relative_path == right.relative_path && left.size == right.size &&
        left.hash == right.hash;
}

}

SFH_TEST(install_manifest_loads_exact_schema_and_decodes_percent_utf8_paths) {
    TemporaryDirectory package;
    write_bytes(package.path() / L"localization" / L"install.manifest",
                join_lines(valid_manifest_lines()));

    const auto result = sfh::installer::load_install_manifest(package.path().wstring());

    SFH_REQUIRE(result.ok);
    SFH_REQUIRE(result.error.empty());
    SFH_REQUIRE(result.manifest.release == 1);
    SFH_REQUIRE(result.manifest.game.relative_path == "Sorcery!.exe");
    SFH_REQUIRE(result.manifest.game.size == 8'217'088);
    SFH_REQUIRE(result.manifest.obbs.size() == 1);
    SFH_REQUIRE(result.manifest.obbs[0].original.relative_path == "common.obb");
    SFH_REQUIRE(result.manifest.obbs[0].replacements.size() == 2);
    SFH_REQUIRE(result.manifest.obbs[0].replacements[0].compressed);
    SFH_REQUIRE(!result.manifest.obbs[0].replacements[1].compressed);
    SFH_REQUIRE(result.manifest.obbs[0].replacements[1].entry_name ==
                "text/\xE4\xB8\xAD.json");
    SFH_REQUIRE(result.manifest.obbs[0].replacements[1].payload.relative_path ==
                "localization/payload/common/text/\xE4\xB8\xAD.json.raw");
}

SFH_TEST(install_manifest_rejects_malformed_records_hashes_and_ascii_transport) {
    const auto valid = valid_manifest_lines();
    std::vector<std::string> malformed;

    malformed.push_back("\xEF\xBB\xBF" + join_lines(valid));
    malformed.push_back(join_lines(valid) + std::string{"bad\x01line\r\n", 10});

    auto lines = valid;
    lines.push_back("mystery\tvalue");
    malformed.push_back(join_lines(lines));

    lines = valid;
    lines[2] = "game\tSorcery!.exe\t8217088";
    malformed.push_back(join_lines(lines));

    lines = valid;
    lines[2] = "game\tSorcery!.exe\t8217088\t" + std::string(game_hash);
    lines[2].back() = 'b';
    malformed.push_back(join_lines(lines));

    lines = valid;
    lines[4] = "obb\tcommon.obb\t216860612\t1234";
    malformed.push_back(join_lines(lines));

    lines = valid;
    lines.push_back("release\t2");
    malformed.push_back(join_lines(lines));

    for (const auto& bytes : malformed) require_invalid_manifest(bytes);
}

SFH_TEST(install_manifest_rejects_duplicates_unsafe_paths_and_windows_collisions) {
    const auto valid = valid_manifest_lines();
    std::vector<std::vector<std::string>> malformed;

    auto lines = valid;
    lines.push_back("obb\tcommon.obb\t216860612\t" + std::string(obb_hash));
    malformed.push_back(lines);

    lines = valid;
    lines.push_back(lines[5]);
    malformed.push_back(lines);

    const std::vector<std::string> unsafe_paths = {
        "C:/game/common.obb", "/common.obb", "dir\\common.obb", "dir/./common.obb",
        "dir/../common.obb", "dir/%2Fcommon.obb", "dir/%5Ccommon.obb",
    };
    for (const auto& path : unsafe_paths) {
        lines = valid;
        lines[4] = "obb\t" + path + "\t216860612\t" + std::string(obb_hash);
        lines[5].replace(8, std::string("common.obb").size(), path);
        lines[6].replace(8, std::string("common.obb").size(), path);
        malformed.push_back(lines);
    }

    lines = valid;
    lines.push_back("obb\tCommon.obb\t216860612\t" + std::string(obb_hash));
    malformed.push_back(lines);

    lines = valid;
    lines.push_back("replace\tcommon.obb\tSpellBook.json\tlocalization/payload/common/other.raw\t1\t" +
                    std::string(packed_hash) + "\t1\t" + std::string(decoded_hash) + "\traw");
    malformed.push_back(lines);

    lines = valid;
    lines.push_back("replace\tcommon.obb\tother.json\tLOCALIZATION/payload/common/spellBook.json.zlib\t1\t" +
                    std::string(packed_hash) + "\t1\t" + std::string(decoded_hash) + "\traw");
    malformed.push_back(lines);

    for (const auto& candidate : malformed) require_invalid_manifest(join_lines(candidate));
}

SFH_TEST(install_manifest_rejects_unsafe_replacement_entry_and_payload_paths) {
    const std::vector<std::string> unsafe_entries = {
        "C:/spellBook.json", "dir/../spellBook.json", "dir\\spellBook.json",
        "dir/%2FspellBook.json",
    };
    for (const auto& entry : unsafe_entries) {
        auto lines = valid_manifest_lines();
        lines[5] = "replace\tcommon.obb\t" + entry +
            "\tlocalization/payload/common/spellBook.json.zlib\t321\t" +
            std::string(packed_hash) + "\t456\t" + std::string(decoded_hash) + "\tzlib";
        require_invalid_manifest(join_lines(lines));
    }

    const std::vector<std::string> unsafe_payloads = {
        "C:/payload/spellBook.json.zlib", "localization/../spellBook.json.zlib",
        "localization\\payload\\spellBook.json.zlib",
        "localization/payload/%2FspellBook.json.zlib",
    };
    for (const auto& payload : unsafe_payloads) {
        auto lines = valid_manifest_lines();
        lines[5] = "replace\tcommon.obb\tspellBook.json\t" + payload + "\t321\t" +
            std::string(packed_hash) + "\t456\t" + std::string(decoded_hash) + "\tzlib";
        require_invalid_manifest(join_lines(lines));
    }
}

SFH_TEST(install_manifest_state_round_trips_atomically_in_game_root_backup) {
    TemporaryDirectory game_root;
    const auto backup_root = game_root.path() / L"backup";
    std::filesystem::create_directory(backup_root);

    const auto state = make_state("tx-123_A", "committed", 0x11);

    std::wstring error;
    SFH_REQUIRE(sfh::installer::write_install_state_atomic(backup_root.wstring(), state, error));
    SFH_REQUIRE(error.empty());
    SFH_REQUIRE(std::filesystem::is_regular_file(backup_root / L"install.state"));
    SFH_REQUIRE(!std::filesystem::exists(game_root.path() / L"SorceryFontHook" / L"backup"));
    for (const auto& entry : std::filesystem::directory_iterator(backup_root)) {
        SFH_REQUIRE(entry.path().filename() == L"install.state");
    }

    const auto loaded = sfh::installer::load_install_state(backup_root.wstring());
    SFH_REQUIRE(loaded.ok);
    SFH_REQUIRE(loaded.error.empty());
    SFH_REQUIRE(loaded.state.schema_version == 2);
    SFH_REQUIRE(loaded.state.release == state.release);
    SFH_REQUIRE(loaded.state.base == state.base);
    SFH_REQUIRE(loaded.state.active_profile == state.active_profile);
    SFH_REQUIRE(loaded.state.active_manifest_sha256 == state.active_manifest_sha256);
    SFH_REQUIRE(loaded.state.payload_tree_sha256 == state.payload_tree_sha256);
    SFH_REQUIRE(loaded.state.generation == state.generation);
    SFH_REQUIRE(loaded.state.operation == state.operation);
    SFH_REQUIRE(loaded.state.transaction_id == state.transaction_id);
    SFH_REQUIRE(loaded.state.phase == state.phase);
    SFH_REQUIRE(loaded.state.proxy_hash == state.proxy_hash);
    SFH_REQUIRE(loaded.state.originals.size() == state.originals.size());
    SFH_REQUIRE(loaded.state.installed.size() == state.installed.size());
    SFH_REQUIRE(loaded.state.completed_swaps == state.completed_swaps);
    SFH_REQUIRE(same_file(loaded.state.originals[0], state.originals[0]));
    SFH_REQUIRE(same_file(loaded.state.installed[1], state.installed[1]));
}

SFH_TEST(install_manifest_state_atomically_replaces_an_existing_state) {
    TemporaryDirectory game_root;
    const auto backup_root = game_root.path() / L"backup";
    std::filesystem::create_directory(backup_root);
    const auto original = make_state("tx-before", "staged", 0x10);
    const auto replacement = make_state("tx-after", "committed", 0x70);
    std::wstring error;

    SFH_REQUIRE(sfh::installer::write_install_state_atomic(backup_root.wstring(), original, error));
    const auto original_bytes = read_bytes(backup_root / L"install.state");
    SFH_REQUIRE(sfh::installer::write_install_state_atomic(backup_root.wstring(), replacement, error));
    const auto replacement_bytes = read_bytes(backup_root / L"install.state");

    SFH_REQUIRE(original_bytes != replacement_bytes);
    const auto loaded = sfh::installer::load_install_state(backup_root.wstring());
    SFH_REQUIRE(loaded.ok);
    SFH_REQUIRE(loaded.state.transaction_id == replacement.transaction_id);
    SFH_REQUIRE(loaded.state.phase == replacement.phase);
    SFH_REQUIRE(loaded.state.proxy_hash == replacement.proxy_hash);
    for (const auto& entry : std::filesystem::directory_iterator(backup_root)) {
        SFH_REQUIRE(entry.path().filename() == L"install.state");
    }
}

SFH_TEST(install_manifest_state_failed_rename_preserves_the_existing_state) {
    TemporaryDirectory game_root;
    const auto backup_root = game_root.path() / L"backup";
    std::filesystem::create_directory(backup_root);
    const auto original = make_state("tx-before", "committed", 0x20);
    const auto replacement = make_state("tx-after", "committed", 0x60);
    std::wstring error;
    SFH_REQUIRE(sfh::installer::write_install_state_atomic(backup_root.wstring(), original, error));
    const auto original_bytes = read_bytes(backup_root / L"install.state");

    const HANDLE locked = CreateFileW((backup_root / L"install.state").c_str(), GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    SFH_REQUIRE(locked != INVALID_HANDLE_VALUE);
    const bool written = sfh::installer::write_install_state_atomic(
        backup_root.wstring(), replacement, error);
    SFH_REQUIRE(CloseHandle(locked) != FALSE);

    SFH_REQUIRE(!written);
    SFH_REQUIRE(!error.empty());
    SFH_REQUIRE(read_bytes(backup_root / L"install.state") == original_bytes);
    const auto loaded = sfh::installer::load_install_state(backup_root.wstring());
    SFH_REQUIRE(loaded.ok);
    SFH_REQUIRE(loaded.state.transaction_id == original.transaction_id);
    SFH_REQUIRE(loaded.state.phase == original.phase);
    for (const auto& entry : std::filesystem::directory_iterator(backup_root)) {
        SFH_REQUIRE(entry.path().filename() == L"install.state");
    }
}

SFH_TEST(install_manifest_state_loader_rejects_unknown_duplicate_and_unsafe_records) {
    const auto valid = valid_state_lines();

    std::vector<std::vector<std::string>> malformed;
    auto lines = valid;
    lines.push_back("unknown\tvalue");
    malformed.push_back(lines);
    const std::vector<std::string> duplicate_singletons = {
        "schema\tsorcery-font-hook-install-state/v2", "release\t1", "base\toriginal",
        "active_profile\tzh-CN",
        "active_manifest_sha256\tAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA",
        "payload_tree_sha256\tBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBB",
        "generation\t2", "operation\tinstall", "transaction\ttx-2",
        "phase\tcommitted",
        "proxy\t4444444444444444444444444444444444444444444444444444444444444444",
    };
    for (const auto& duplicate : duplicate_singletons) {
        lines = valid;
        lines.push_back(duplicate);
        malformed.push_back(lines);
    }
    lines = valid;
    lines[11] = "original\t../common.obb\t10\t2222222222222222222222222222222222222222222222222222222222222222";
    malformed.push_back(lines);
    lines = valid;
    lines.push_back("installed\tCOMMON.OBB\t11\t4444444444444444444444444444444444444444444444444444444444444444");
    malformed.push_back(lines);
    lines = valid;
    lines[10].back() = 'a';
    malformed.push_back(lines);

    lines = valid;
    lines.push_back("swap\tCOMMON.OBB");
    malformed.push_back(lines);

    lines = valid;
    lines[11] = "original\tdir/%2Fcommon.obb\t10\t2222222222222222222222222222222222222222222222222222222222222222";
    malformed.push_back(lines);

    lines = valid;
    lines[2] = "base\tforeign";
    malformed.push_back(lines);
    lines = valid;
    lines[3] = "active_profile\tzh CN";
    malformed.push_back(lines);
    lines = valid;
    lines[4].back() = 'a';
    malformed.push_back(lines);
    lines = valid;
    lines[6] = "generation\t0";
    malformed.push_back(lines);
    lines = valid;
    lines[7] = "operation\tunknown";
    malformed.push_back(lines);
    lines = valid;
    lines[9] = "phase\tunknown";
    malformed.push_back(lines);
    lines = valid;
    lines[9] = "phase\tstaged";
    malformed.push_back(lines);
    lines = valid;
    lines.pop_back();
    malformed.push_back(lines);
    lines = valid;
    lines[13] = "swap\ts1.obb";
    lines.push_back("installed\ts1.obb\t12\t4444444444444444444444444444444444444444444444444444444444444444");
    lines.push_back("swap\tcommon.obb");
    malformed.push_back(lines);

    for (const auto& candidate : malformed) require_invalid_state(join_lines(candidate));

    require_invalid_state("\xEF\xBB\xBF" + join_lines(valid));
    auto control_bytes = join_lines(valid);
    control_bytes.insert(control_bytes.find("release"), 1, '\x01');
    require_invalid_state(control_bytes);
}

SFH_TEST(install_manifest_state_loads_legacy_v1_for_explicit_transaction_migration) {
    TemporaryDirectory backup;
    write_bytes(backup.path() / L"install.state", join_lines(valid_legacy_state_lines()));

    const auto loaded = sfh::installer::load_install_state(backup.path().wstring());

    SFH_REQUIRE(loaded.ok);
    SFH_REQUIRE(loaded.error.empty());
    SFH_REQUIRE(loaded.state.schema_version == 1);
    SFH_REQUIRE(loaded.state.base.empty());
    SFH_REQUIRE(loaded.state.active_profile.empty());
    SFH_REQUIRE(loaded.state.generation == 0);
    SFH_REQUIRE(loaded.state.operation.empty());
    SFH_REQUIRE(loaded.state.phase == "committed");
}

SFH_TEST(install_manifest_builds_player_generation_lock_separate_from_release_lock) {
    sfh::installer::InstallationGenerationLock generation;
    generation.paratranz_set_sha256 = repeated_hash(0x11);
    generation.registry_sha256 = repeated_hash(0x22);
    generation.runtime_layouts_sha256 = repeated_hash(0x33);
    generation.hook_dll_sha256 = repeated_hash(0x44);
    generation.obbs = {
        {"s1.obb", repeated_hash(0x88), repeated_hash(0x99)},
        {"common.obb", repeated_hash(0x66), repeated_hash(0x77)},
    };

    const auto result = sfh::installer::build_installation_generation_lock(generation);

    SFH_REQUIRE(result.ok);
    SFH_REQUIRE(result.canonical_json.find(
        "\"schema\":\"sorcery-installation-generation/v1\"") != std::string::npos);
    SFH_REQUIRE(result.canonical_json.find(
        "\"paratranz_set_sha256\":\"1111111111111111111111111111111111111111111111111111111111111111\"") !=
        std::string::npos);
    SFH_REQUIRE(result.canonical_json.find(
        "\"registry_sha256\":\"2222222222222222222222222222222222222222222222222222222222222222\"") !=
        std::string::npos);
    SFH_REQUIRE(result.canonical_json.find(
        "\"path\":\"common.obb\",\"input_sha256\":\"6666666666666666666666666666666666666666666666666666666666666666\","
        "\"output_sha256\":\"7777777777777777777777777777777777777777777777777777777777777777\"") !=
        std::string::npos);
    SFH_REQUIRE(result.canonical_json.find(
        "\"path\":\"s1.obb\",\"input_sha256\":\"8888888888888888888888888888888888888888888888888888888888888888\","
        "\"output_sha256\":\"9999999999999999999999999999999999999999999999999999999999999999\"") !=
        std::string::npos);
    SFH_REQUIRE(result.canonical_json.find(
        "\"runtime_layouts_sha256\":\"3333333333333333333333333333333333333333333333333333333333333333\"") !=
        std::string::npos);
    SFH_REQUIRE(result.canonical_json.find(
        "\"hook_dll_sha256\":\"4444444444444444444444444444444444444444444444444444444444444444\"") !=
        std::string::npos);
    SFH_REQUIRE(result.canonical_json.find("\"path\":\"common.obb\"") <
                result.canonical_json.find("\"path\":\"s1.obb\""));
    SFH_REQUIRE(result.canonical_json.ends_with("}\n"));
    SFH_REQUIRE(result.canonical_json.find("schema_sha256") == std::string::npos);
    SFH_REQUIRE(result.canonical_json.find("release.lock") == std::string::npos);
}

SFH_TEST(install_manifest_loads_strict_bounded_installation_generation_lock) {
    TemporaryDirectory temp;
    sfh::installer::InstallationGenerationLock generation;
    generation.paratranz_set_sha256 = repeated_hash(0x11);
    generation.registry_sha256 = repeated_hash(0x22);
    generation.runtime_layouts_sha256 = repeated_hash(0x33);
    generation.hook_dll_sha256 = repeated_hash(0x44);
    generation.obbs = {{"common.obb", repeated_hash(0x66), repeated_hash(0x77)}};
    const auto built = sfh::installer::build_installation_generation_lock(generation);
    SFH_REQUIRE(built.ok);
    const auto path = temp.path() / L"installation-generation.lock.json";
    write_bytes(path, built.canonical_json);

    const auto loaded = sfh::installer::load_installation_generation_lock(path.wstring());

    SFH_REQUIRE(loaded.ok);
    SFH_REQUIRE(loaded.error.empty());
    SFH_REQUIRE(loaded.generation.registry_sha256 == repeated_hash(0x22));
    SFH_REQUIRE(loaded.generation.paratranz_set_sha256 == repeated_hash(0x11));
    SFH_REQUIRE(loaded.generation.obbs.size() == 1);
    SFH_REQUIRE(loaded.generation.obbs[0].relative_path == "common.obb");
    SFH_REQUIRE(loaded.generation.obbs[0].input_sha256 == repeated_hash(0x66));
    SFH_REQUIRE(loaded.generation.obbs[0].output_sha256 == repeated_hash(0x77));
    SFH_REQUIRE(loaded.generation.runtime_layouts_sha256 == repeated_hash(0x33));
    SFH_REQUIRE(loaded.generation.hook_dll_sha256 == repeated_hash(0x44));
}

SFH_TEST(install_manifest_generation_lock_preserves_json_parse_error) {
    TemporaryDirectory temp;
    const auto path = temp.path() / L"installation-generation.lock.json";
    write_bytes(path, R"({"schema":)");

    const auto loaded = sfh::installer::load_installation_generation_lock(path.wstring());
    SFH_REQUIRE(!loaded.ok);
    SFH_REQUIRE(loaded.error == L"truncated JSON value");
}

SFH_TEST(install_manifest_generation_lock_rejects_noncanonical_or_unsafe_input) {
    TemporaryDirectory temp;
    sfh::installer::InstallationGenerationLock generation;
    generation.paratranz_set_sha256 = repeated_hash(0x11);
    generation.registry_sha256 = repeated_hash(0x22);
    generation.runtime_layouts_sha256 = repeated_hash(0x33);
    generation.hook_dll_sha256 = repeated_hash(0x44);
    generation.obbs = {{"common.obb", repeated_hash(0x66), repeated_hash(0x77)}};
    const auto built = sfh::installer::build_installation_generation_lock(generation);
    SFH_REQUIRE(built.ok);
    const auto path = temp.path() / L"installation-generation.lock.json";

    auto unknown = built.canonical_json;
    auto escaped = built.canonical_json;
    escaped.replace(escaped.find("common.obb"), 1, "\\u0063");
    for (const auto& noncanonical : {escaped, " " + built.canonical_json,
                                      built.canonical_json.substr(0, built.canonical_json.size() - 1)}) {
        write_bytes(path, noncanonical);
        SFH_REQUIRE(!sfh::installer::load_installation_generation_lock(path.wstring()).ok);
    }

    unknown.insert(unknown.find("\"paratranz_set_sha256\""), "\"unknown\":0,");
    write_bytes(path, unknown);
    SFH_REQUIRE(!sfh::installer::load_installation_generation_lock(path.wstring()).ok);

    auto uppercase = built.canonical_json;
    uppercase[uppercase.find(std::string(64, '1'))] = 'A';
    write_bytes(path, uppercase);
    SFH_REQUIRE(!sfh::installer::load_installation_generation_lock(path.wstring()).ok);

    auto unsafe = built.canonical_json;
    const auto common = unsafe.find("common.obb");
    SFH_REQUIRE(common != std::string::npos);
    unsafe.replace(common, std::string_view("common.obb").size(), "../bad.obb");
    write_bytes(path, unsafe);
    SFH_REQUIRE(!sfh::installer::load_installation_generation_lock(path.wstring()).ok);

    write_bytes(path, std::string(1024 * 1024 + 1, 'x'));
    SFH_REQUIRE(!sfh::installer::load_installation_generation_lock(path.wstring()).ok);
}

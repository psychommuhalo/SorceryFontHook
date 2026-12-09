#include "sfh/install_transaction.h"
#include "sfh/install_state_reader.h"
#include "sfh/native_archive_io.h"
#include "../tools/manager_pack_import.h"
#include "test_framework.h"

#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#include "native_test_paths.h"
#include <bcrypt.h>

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace sfh::test {
std::string make_locale_update_zip(const std::vector<std::pair<std::string, std::string>>& files, bool deflate);
}

namespace {

using sfh::installer::InstallFile;
using sfh::installer::InstallManifest;
using sfh::installer::InstallObb;
using sfh::installer::InstallPaths;
using sfh::installer::InstallPhase;
using sfh::installer::InstallReplacement;
using sfh::installer::InstallStatus;
using sfh::installer::Sha256;
using sfh::installer::GenerationArtifact;

class TemporaryGame {
public:
    TemporaryGame() {
        static std::atomic<unsigned long> sequence{};
        wchar_t temp[MAX_PATH]{};
        SFH_REQUIRE(GetTempPathW(MAX_PATH, temp) != 0);
        root_ = std::filesystem::path(temp) /
            (L"sfh-install-transaction-" + std::to_wstring(GetCurrentProcessId()) + L"-" +
             std::to_wstring(sequence.fetch_add(1)));
        SFH_REQUIRE(std::filesystem::create_directory(root_));
        resource_ = root_ / L"SorceryFontHook";
        SFH_REQUIRE(std::filesystem::create_directories(resource_ / L"payload"));
    }

    ~TemporaryGame() {
        std::error_code error;
        std::filesystem::remove_all(root_, error);
    }

    const std::filesystem::path& root() const { return root_; }
    const std::filesystem::path& resource() const { return resource_; }

private:
    std::filesystem::path root_;
    std::filesystem::path resource_;
};

void write_bytes(const std::filesystem::path& path, std::string_view bytes) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    SFH_REQUIRE(output.good());
    output.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    SFH_REQUIRE(output.good());
}

std::vector<std::byte> read_binary(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    SFH_REQUIRE(input.good());
    const auto end = input.tellg();
    SFH_REQUIRE(end != std::streampos{-1});
    std::vector<std::byte> bytes(static_cast<std::size_t>(end));
    input.seekg(0, std::ios::beg);
    if (!bytes.empty()) {
        input.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    }
    SFH_REQUIRE(input.good());
    return bytes;
}

char upper_hex(unsigned value) noexcept {
    return static_cast<char>(value < 10 ? '0' + value : 'A' + value - 10);
}

std::string format_hash(const Sha256& hash) {
    std::string result(hash.size() * 2, '0');
    for (std::size_t index = 0; index < hash.size(); ++index) {
        result[index * 2] = upper_hex(hash[index] >> 4);
        result[index * 2 + 1] = upper_hex(hash[index] & 0x0fU);
    }
    return result;
}

std::string file_record(const InstallFile& file) {
    return file.relative_path + "\t" + std::to_string(file.size) + "\t" + format_hash(file.hash);
}

std::string manifest_header(const InstallManifest& manifest) {
    return "schema\tsorcery-font-hook-obb-install/v1\r\nrelease\t" +
        std::to_string(manifest.release) + "\r\ngame\t" + file_record(manifest.game) +
        "\r\nzlib\t" + file_record(manifest.zlib) + "\r\n";
}

void write_generation_journal(const std::filesystem::path& root,
                              std::string_view phase,
                              std::size_t completed,
                              std::string_view destination,
                              std::string_view staged,
                              std::string_view rollback,
                              bool had_destination,
                              const Sha256& output_hash) {
    write_bytes(root / L".installation-generation.journal",
                "schema\tsorcery-installation-generation-journal/v1\r\n"
                "phase\t" + std::string(phase) + "\r\n"
                "completed\t" + std::to_string(completed) + "\r\n"
                "artifact\t" + std::string(destination) + "\t" +
                std::string(staged) + "\t" + std::string(rollback) + "\t" +
                (had_destination ? "1" : "0") + "\t" + format_hash(output_hash) +
                "\tgame\r\n");
}

void write_legacy_state(const std::filesystem::path& backup_root,
                        const sfh::installer::InstallState& state) {
    std::string bytes = "schema\tsorcery-font-hook-install-state/v1\r\nrelease\t" +
        std::to_string(state.release) + "\r\ntransaction\t" + state.transaction_id +
        "\r\nphase\t" + state.phase + "\r\nproxy\t" + format_hash(state.proxy_hash) + "\r\n";
    const auto append = [&](std::string_view kind, const InstallFile& file) {
        bytes += kind;
        bytes += '\t';
        bytes += file.relative_path;
        bytes += '\t';
        bytes += std::to_string(file.size);
        bytes += '\t';
        bytes += format_hash(file.hash);
        bytes += "\r\n";
    };
    for (const auto& file : state.originals) append("original", file);
    for (const auto& file : state.installed) append("installed", file);
    for (const auto& swap : state.completed_swaps) bytes += "swap\t" + swap + "\r\n";
    write_bytes(backup_root / L"install.state", bytes);
}

void append_u32(std::vector<std::byte>& bytes, std::uint32_t value) {
    for (unsigned shift = 0; shift != 32; shift += 8) {
        bytes.push_back(static_cast<std::byte>((value >> shift) & 0xffU));
    }
}

void store_u32(std::vector<std::byte>& bytes, std::size_t offset, std::uint32_t value) {
    for (unsigned shift = 0; shift != 32; shift += 8) {
        bytes[offset + shift / 8] = static_cast<std::byte>((value >> shift) & 0xffU);
    }
}

void align_16(std::vector<std::byte>& bytes) {
    bytes.resize((bytes.size() + 15U) & ~std::size_t{15}, std::byte{});
}

std::wstring current_test_executable();

std::vector<std::byte> make_obb(std::string_view entry, std::string_view payload) {
    std::vector<std::byte> bytes(16);
    std::memcpy(bytes.data(), "AP_Pack!", 8);
    const auto data_offset = static_cast<std::uint32_t>(bytes.size());
    for (const char value : payload) bytes.push_back(static_cast<std::byte>(value));
    align_16(bytes);
    const auto name_offset = static_cast<std::uint32_t>(bytes.size());
    for (const char value : entry) bytes.push_back(static_cast<std::byte>(value));
    align_16(bytes);
    const auto table_offset = static_cast<std::uint32_t>(bytes.size());
    append_u32(bytes, name_offset);
    append_u32(bytes, static_cast<std::uint32_t>(entry.size()));
    append_u32(bytes, data_offset);
    append_u32(bytes, static_cast<std::uint32_t>(payload.size()));
    append_u32(bytes, static_cast<std::uint32_t>(payload.size()));
    store_u32(bytes, 8, static_cast<std::uint32_t>(bytes.size()));
    store_u32(bytes, 12, table_offset);
    return bytes;
}

void write_binary(const std::filesystem::path& path, const std::vector<std::byte>& bytes) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    SFH_REQUIRE(output.good());
    output.write(reinterpret_cast<const char*>(bytes.data()),
                 static_cast<std::streamsize>(bytes.size()));
    SFH_REQUIRE(output.good());
}

Sha256 hash_bytes(const std::vector<std::byte>& bytes) {
    Sha256 result{};
    BCRYPT_ALG_HANDLE algorithm{};
    BCRYPT_HASH_HANDLE hash{};
    DWORD object_size{};
    DWORD copied{};
    SFH_REQUIRE(BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0) == 0);
    SFH_REQUIRE(BCryptGetProperty(algorithm, BCRYPT_OBJECT_LENGTH,
                                 reinterpret_cast<PUCHAR>(&object_size), sizeof(object_size),
                                 &copied, 0) == 0);
    std::vector<unsigned char> object(object_size);
    SFH_REQUIRE(BCryptCreateHash(algorithm, &hash, object.data(), object_size, nullptr, 0, 0) == 0);
    if (!bytes.empty()) {
        SFH_REQUIRE(BCryptHashData(hash,
                                  const_cast<PUCHAR>(reinterpret_cast<const UCHAR*>(bytes.data())),
                                  static_cast<ULONG>(bytes.size()), 0) == 0);
    }
    SFH_REQUIRE(BCryptFinishHash(hash, result.data(), static_cast<ULONG>(result.size()), 0) == 0);
    BCryptDestroyHash(hash);
    BCryptCloseAlgorithmProvider(algorithm, 0);
    return result;
}

InstallFile describe(const std::string& relative_path, const std::vector<std::byte>& bytes) {
    return {relative_path, bytes.size(), hash_bytes(bytes)};
}

struct Fixture {
    TemporaryGame game;
    InstallManifest manifest;
    InstallPaths paths;
    std::vector<std::byte> original_game;
    std::array<std::vector<std::byte>, 2> original_obbs;

    explicit Fixture(std::string_view payload_directory = "payload/") {
        static const auto game_image = read_binary(current_test_executable());
        original_game = game_image;
        original_obbs[0] = make_obb("text/a.json", "old-a");
        original_obbs[1] = make_obb("text/b.json", "old-b");
        const std::array<std::string, 2> obb_names{"common.obb", "s1.obb"};
        const std::array<std::string, 2> entry_names{"text/a.json", "text/b.json"};
        const std::array<std::string, 2> replacements{"new-a", "new-b"};

        write_binary(game.root() / L"Sorcery!.exe", original_game);
        write_bytes(game.root() / L"installer.exe", "proxy");
        static const auto zlib_image = read_binary(sfh::test::game_directory() / L"zlib1.dll");
        write_binary(game.root() / L"zlib1.dll", zlib_image);
        manifest.release = 7;
        manifest.game = describe("Sorcery!.exe", original_game);
        manifest.zlib = describe("zlib1.dll", read_binary(game.root() / L"zlib1.dll"));
        for (std::size_t index = 0; index != obb_names.size(); ++index) {
            write_binary(game.root() / std::filesystem::path(obb_names[index]), original_obbs[index]);
            const auto packed = std::vector<std::byte>(
                reinterpret_cast<const std::byte*>(replacements[index].data()),
                reinterpret_cast<const std::byte*>(replacements[index].data() + replacements[index].size()));
            const auto payload_path = std::string(payload_directory) + static_cast<char>('a' + index) + ".raw";
            write_binary(game.resource() / std::filesystem::path(payload_path), packed);
            InstallReplacement replacement;
            replacement.entry_name = entry_names[index];
            replacement.payload = describe(payload_path, packed);
            replacement.decoded_size = static_cast<std::uint32_t>(packed.size());
            replacement.decoded_hash = replacement.payload.hash;
            replacement.compressed = false;
            InstallObb obb;
            obb.original = describe(obb_names[index], original_obbs[index]);
            obb.replacements.push_back(replacement);
            manifest.obbs.push_back(obb);
        }
        paths = {game.root().wstring(), (game.root() / L"installer.exe").wstring(),
                 game.resource().wstring(), (game.root() / L"backup").wstring()};
    }

    bool is_vanilla() const {
        if (std::filesystem::exists(game.root() / L"backup") ||
            std::filesystem::exists(game.root() / L"Sorcery!.original.exe") ||
            read_binary(game.root() / L"Sorcery!.exe") != original_game) return false;
        return read_binary(game.root() / L"common.obb") == original_obbs[0] &&
               read_binary(game.root() / L"s1.obb") == original_obbs[1];
    }
};

std::string make_overlay_entry(std::string_view key, std::string_view packed,
                               std::size_t decoded_size, std::uint32_t codec) {
    const auto offset = static_cast<std::uint32_t>((40 + key.size() + 15) & ~std::size_t{15});
    std::string bytes("SFHPAK01");
    for (const std::uint32_t field : {1u, offset, 40u, static_cast<std::uint32_t>(key.size()),
            offset, static_cast<std::uint32_t>(packed.size()), static_cast<std::uint32_t>(decoded_size), codec}) {
        bytes.append(reinterpret_cast<const char*>(&field), sizeof(field));
    }
    bytes.append(key);
    bytes.resize(offset, '\0');
    bytes.append(packed);
    return bytes;
}

std::string make_overlay(Fixture& fixture, std::string_view value) {
    sfh::installer::ZlibApi zlib;
    std::wstring error;
    SFH_REQUIRE(zlib.load(fixture.game.root() / L"zlib1.dll", true, error));
    std::vector<std::byte> compressed;
    SFH_REQUIRE(zlib.compress(std::as_bytes(std::span(value)), compressed));
    return make_overlay_entry("common/text/a.json",
        {reinterpret_cast<const char*>(compressed.data()), compressed.size()}, value.size(), 1);
}

bool interrupt_overlay_operation(InstallPhase, std::wstring_view step, void* opaque) {
    return step != *static_cast<const std::wstring_view*>(opaque);
}

std::uint64_t file_index(const std::filesystem::path& path) {
    const auto file = CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE |
        FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    SFH_REQUIRE(file != INVALID_HANDLE_VALUE);
    BY_HANDLE_FILE_INFORMATION info{};
    const auto ok = GetFileInformationByHandle(file, &info);
    CloseHandle(file);
    SFH_REQUIRE(ok);
    return (static_cast<std::uint64_t>(info.nFileIndexHigh) << 32) | info.nFileIndexLow;
}

SFH_TEST(install_transaction_overlay_fresh_install_and_uninstall_recovery_preserve_each_obb) {
    using namespace sfh::installer;
    Fixture fixture;
    auto original_manifest = manifest_header(fixture.manifest);
    for (const auto& obb : fixture.manifest.obbs) {
        original_manifest += "obb\t" + file_record(obb.original) + "\r\n";
        for (const auto& replacement : obb.replacements)
            SFH_REQUIRE(std::filesystem::remove(fixture.game.resource() / replacement.payload.relative_path));
    }
    write_bytes(fixture.game.resource() / L"localization/install.manifest", original_manifest);
    const auto baseline = load_install_manifest(fixture.paths.resource_root);
    SFH_REQUIRE(baseline.ok);
    const auto first = fixture.game.root() / L"common.obb";
    const auto second = fixture.game.root() / L"s1.obb";
    const auto first_index = file_index(first), second_index = file_index(second);
    const auto first_stamp = std::filesystem::last_write_time(first);
    const auto second_stamp = std::filesystem::last_write_time(second);
    const auto pak = fixture.game.resource() / locale_overlay_path;
    write_bytes(pak, make_overlay(fixture, "new overlay"));
    const auto receipt = fixture.game.resource() / locale_update_manifest_path;
    write_bytes(receipt, R"({"version":"locale-one"})");
    const auto player = fixture.game.resource() / L"mods/SorceryFontHook.ini";
    write_bytes(player, "user settings");
    std::wstring_view stop = L"after:Sorcery!.exe";
    SFH_REQUIRE(!run_install_transaction(fixture.paths, baseline.manifest, interrupt_overlay_operation, &stop).ok);
    SFH_REQUIRE(inspect_installation_fast(fixture.paths, baseline.manifest).status == InstallStatus::recoverable);
    SFH_REQUIRE(recover_installation(fixture.paths, baseline.manifest).final_status == InstallStatus::vanilla);
    SFH_REQUIRE(fixture.is_vanilla());
    SFH_REQUIRE(run_install_transaction(fixture.paths, baseline.manifest).ok);
    SFH_REQUIRE(!std::filesystem::exists(fixture.paths.backup_root));
    SFH_REQUIRE(inspect_installation_fast(fixture.paths, baseline.manifest).status == InstallStatus::installed);
    SFH_REQUIRE(select_language_profile(fixture.paths, baseline.manifest, "original").ok);
    SFH_REQUIRE(sfh::state_reader::read_install_state(fixture.paths.backup_root).state.active_profile == "original");
    SFH_REQUIRE(select_language_profile(fixture.paths, baseline.manifest, "zh-CN").ok);
    SFH_REQUIRE(!uninstall_localization(fixture.paths, baseline.manifest, interrupt_overlay_operation, &stop).ok);
    SFH_REQUIRE(inspect_installation_fast(fixture.paths, baseline.manifest).status == InstallStatus::recoverable);
    SFH_REQUIRE(recover_installation(fixture.paths, baseline.manifest).ok);
    SFH_REQUIRE(fixture.is_vanilla());
    SFH_REQUIRE(file_index(first) == first_index && file_index(second) == second_index);
    SFH_REQUIRE(std::filesystem::last_write_time(first) == first_stamp);
    SFH_REQUIRE(std::filesystem::last_write_time(second) == second_stamp);
    SFH_REQUIRE(!std::filesystem::exists(pak) && !std::filesystem::exists(receipt));
    SFH_REQUIRE(std::filesystem::exists(player));
}

SFH_TEST(install_transaction_overlay_legacy_migration_verifies_and_restores_each_obb) {
    using namespace sfh::installer;
    Fixture fixture;
    SFH_REQUIRE(run_install_transaction(fixture.paths, fixture.manifest).ok);
    const auto first = fixture.game.root() / L"common.obb";
    const auto second = fixture.game.root() / L"s1.obb";
    const auto localized_first = read_binary(first);
    const auto localized_second = read_binary(second);
    SFH_REQUIRE(localized_first != fixture.original_obbs[0] && localized_second != fixture.original_obbs[1]);
    write_bytes(fixture.game.resource() / locale_overlay_path, make_overlay(fixture, "new overlay"));
    write_bytes(second, "third-party OBB");
    SFH_REQUIRE(!repair_installation(fixture.paths, fixture.manifest).ok);
    SFH_REQUIRE(read_binary(first) == localized_first);
    SFH_REQUIRE(std::filesystem::exists(fixture.paths.backup_root));
    write_binary(second, localized_second);
    std::wstring_view stop = L"after:common.obb";
    SFH_REQUIRE(!repair_installation(fixture.paths, fixture.manifest, interrupt_overlay_operation, &stop).ok);
    SFH_REQUIRE(recover_installation(fixture.paths, fixture.manifest).ok);
    SFH_REQUIRE(read_binary(first) == localized_first && read_binary(second) == localized_second);
    const auto migrated = repair_installation(fixture.paths, fixture.manifest);
    SFH_REQUIRE(migrated.ok && migrated.recovered_originals);
    SFH_REQUIRE(!std::filesystem::exists(fixture.paths.backup_root));
    SFH_REQUIRE(read_binary(first) == fixture.original_obbs[0] && read_binary(second) == fixture.original_obbs[1]);
    SFH_REQUIRE(uninstall_localization(fixture.paths, fixture.manifest).ok && fixture.is_vanilla());
}

SFH_TEST(install_transaction_overlay_zip_import_replaces_payload_and_receipt_together) {
    using namespace sfh::installer;
    Fixture fixture;
    const auto zip = fixture.game.root() / L"SorceryFontHook-LocaleUpdate.zip";
    const auto target = fixture.game.resource() / locale_overlay_path;
    const auto receipt = fixture.game.resource() / locale_update_manifest_path;
    const auto import = [&](std::string_view overlay, std::string_view metadata, bool deflate) {
        std::vector<std::pair<std::string, std::string>> files{{std::string(locale_overlay_path), std::string(overlay)}};
        if (!metadata.empty()) files.emplace_back("update.manifest.json", metadata);
        write_bytes(zip, sfh::test::make_locale_update_zip(files, deflate));
        return sfh::launcher::ImportLocalizationPack(fixture.game.root(), zip);
    };
    const auto one = make_overlay(fixture, "first translation");
    const auto two = make_overlay(fixture, "second translation");
    constexpr std::string_view version = R"({"version":"locale-two"})";
    const auto first = import(one, {}, false);
    SFH_REQUIRE(first.ok && first.files_imported == 1 && !std::filesystem::exists(receipt));
    SFH_REQUIRE(import(two, version, true).ok);
    const auto current = read_binary(target);
    const auto metadata = read_binary(receipt);
    SFH_REQUIRE(std::string_view(reinterpret_cast<const char*>(current.data()), current.size()) == two);
    SFH_REQUIRE(std::string_view(reinterpret_cast<const char*>(metadata.data()), metadata.size()) == version);
    const auto staged_overlay = fixture.game.root() / L".overlay-test.staged";
    const auto staged_receipt = fixture.game.root() / L".receipt-test.staged";
    write_bytes(staged_overlay, one);
    write_bytes(staged_receipt, R"({"version":"locale-interrupted"})");
    const std::vector<GenerationArtifact> artifacts{
        {std::string(locale_overlay_path), staged_overlay.wstring(),
            hash_bytes(read_binary(staged_overlay)), GenerationDestination::resource_root},
        {std::string(locale_update_manifest_path), staged_receipt.wstring(),
            hash_bytes(read_binary(staged_receipt)), GenerationDestination::resource_root},
    };
    const auto interrupt = [](std::wstring_view step, void*) { return step != L"after:localization/locale.sfhpak"; };
    SFH_REQUIRE(!commit_installation_generation(fixture.paths.game_root, artifacts, interrupt).ok);
    SFH_REQUIRE(recover_installation_generation(fixture.paths.game_root).ok);
    SFH_REQUIRE(read_binary(target) == current && read_binary(receipt) == metadata);
    SFH_REQUIRE(!import(std::string_view(one).substr(0, one.size() - 1), version, true).ok);
    SFH_REQUIRE(!import(one, R"({"version":4})", false).ok);
    SFH_REQUIRE(read_binary(target) == current && read_binary(receipt) == metadata);
    SFH_REQUIRE(import(one, {}, false).ok);
    const auto cleared = read_binary(receipt);
    SFH_REQUIRE(std::string_view(reinterpret_cast<const char*>(cleared.data()), cleared.size()) == "{}\n");
    SFH_REQUIRE(run_install_transaction(fixture.paths, fixture.manifest).ok);
    SFH_REQUIRE(std::filesystem::remove(target));
    SFH_REQUIRE(std::filesystem::remove(receipt));
    SFH_REQUIRE(std::filesystem::remove(target.parent_path()));
    SFH_REQUIRE(uninstall_localization(fixture.paths, fixture.manifest).ok && fixture.is_vanilla());
}

SFH_TEST(install_transaction_overlay_zip_import_with_textures_restores_all_files_on_failure) {
    using namespace sfh::installer;
    Fixture fixture;
    const auto zip = fixture.game.root() / L"SorceryFontHook-LocaleUpdate.zip";
    const auto target = fixture.game.resource() / locale_overlay_path;
    const auto receipt = fixture.game.resource() / locale_update_manifest_path;
    const auto png = fixture.game.resource() / L"mods/textures/zh/banner.png";
    const auto ktx = fixture.game.resource() / L"mods/textures/zh/button.ktx";
    const auto one = make_overlay(fixture, "first translation");
    const auto two = make_overlay(fixture, "second translation");
    const auto import = [&](std::string_view overlay, std::string_view metadata,
                            std::string_view png_bytes, std::string_view ktx_bytes, bool deflate) {
        std::vector<std::pair<std::string, std::string>> files{
            {std::string(locale_overlay_path), std::string(overlay)},
            {"localization/textures/banner.png", std::string(png_bytes)},
            {"localization/textures/button.ktx", std::string(ktx_bytes)},
        };
        if (!metadata.empty()) files.emplace_back("update.manifest.json", metadata);
        write_bytes(zip, sfh::test::make_locale_update_zip(files, deflate));
        return sfh::launcher::ImportLocalizationPack(fixture.game.root(), zip);
    };
    const auto first = import(one, {}, "first png", "first ktx", false);
    SFH_REQUIRE(first.ok && first.files_imported == 3 && !std::filesystem::exists(receipt));
    const auto second = import(two, R"({"version":"locale-two"})", "second png", "second ktx", true);
    SFH_REQUIRE(second.ok && second.files_imported == 3);
    const auto current = read_binary(target);
    const auto metadata = read_binary(receipt);
    const auto current_png = read_binary(png);
    const auto current_ktx = read_binary(ktx);
    SFH_REQUIRE(std::string_view(reinterpret_cast<const char*>(current.data()), current.size()) == two);
    SFH_REQUIRE(std::string_view(reinterpret_cast<const char*>(metadata.data()), metadata.size()) == R"({"version":"locale-two"})");
    SFH_REQUIRE(std::string_view(reinterpret_cast<const char*>(current_png.data()), current_png.size()) == "second png");
    SFH_REQUIRE(std::string_view(reinterpret_cast<const char*>(current_ktx.data()), current_ktx.size()) == "second ktx");

    // Block removal of the KTX after the batch has preserved the overlay and PNG.
    const auto locked = CreateFileW(ktx.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                                    FILE_ATTRIBUTE_NORMAL, nullptr);
    SFH_REQUIRE(locked != INVALID_HANDLE_VALUE);
    const auto interrupted = import(one, R"({"version":"locale-interrupted"})", "third png", "third ktx", true);
    CloseHandle(locked);
    SFH_REQUIRE(!interrupted.ok);
    SFH_REQUIRE(interrupted.error.find(L"cannot preserve generation rollback") != std::wstring::npos);
    SFH_REQUIRE(read_binary(target) == current && read_binary(receipt) == metadata);
    SFH_REQUIRE(read_binary(png) == current_png && read_binary(ktx) == current_ktx);
    SFH_REQUIRE(!std::filesystem::exists(fixture.game.root() / L".installation-generation.journal"));

    SFH_REQUIRE(import(one, {}, "third png", "third ktx", false).ok);
    const auto cleared = read_binary(receipt);
    SFH_REQUIRE(std::string_view(reinterpret_cast<const char*>(cleared.data()), cleared.size()) == "{}\n");
}

SFH_TEST(install_transaction_overlay_zip_import_rejects_corrupt_raw_story_crc) {
    using namespace sfh::installer;
    Fixture fixture;
    const auto zip = fixture.game.root() / L"SorceryFontHook-LocaleUpdate.zip";
    const auto target = fixture.game.resource() / locale_overlay_path;
    const auto receipt = fixture.game.resource() / locale_update_manifest_path;
    constexpr std::string_view key = "s1/Sorcery1.inkcontent";
    constexpr std::string_view story = "The story continues.";
    constexpr std::string_view old_story = "Old story.";
    const auto overlay = make_overlay_entry(key, story, story.size(), 0);
    const auto installed = make_overlay_entry(key, old_story, old_story.size(), 0);

    for (const bool deflate : {false, true}) {
        write_bytes(target, installed);
        write_bytes(receipt, R"({"version":"locale-old"})");
        const auto old_overlay = read_binary(target);
        const auto old_receipt = read_binary(receipt);
        auto archive = sfh::test::make_locale_update_zip({
            {std::string(locale_overlay_path), overlay}, {"update.manifest.json", R"({"version":"locale-new"})"},
        }, deflate);
        // The fixture's DEFLATE block stores literal bytes, so this flip also preserves the compressed stream.
        const auto story_offset = archive.find(story);
        SFH_REQUIRE(story_offset != std::string::npos);
        archive[story_offset] ^= 1;
        write_bytes(zip, archive);

        const auto result = sfh::launcher::ImportLocalizationPack(fixture.game.root(), zip);
        SFH_REQUIRE(!result.ok && result.error.find(L"CRC32") != std::wstring::npos);
        SFH_REQUIRE(read_binary(target) == old_overlay && read_binary(receipt) == old_receipt);

        archive[story_offset] ^= 1;
        write_bytes(zip, archive);
        SFH_REQUIRE(sfh::launcher::ImportLocalizationPack(fixture.game.root(), zip).ok);
    }
}

SFH_TEST(install_transaction_overlay_migrates_real_obbs_if_locale_archives_are_supplied) {
    using namespace sfh::installer;
    const auto get_path = [](const wchar_t* name) {
        std::array<wchar_t, 32768> value{};
        const auto length = GetEnvironmentVariableW(name, value.data(), static_cast<DWORD>(value.size()));
        return length && length < value.size() ? std::filesystem::path(value.data()) : std::filesystem::path{};
    };
    const auto legacy_zip = get_path(L"SFH_G2_LEGACY_ZIP");
    const auto overlay_zip = get_path(L"SFH_G2_OVERLAY_ZIP");
    const auto archived_fonts = get_path(L"SFH_G4_LEGACY_DISTANCE_DIR");
    if (legacy_zip.empty() && overlay_zip.empty() && archived_fonts.empty()) return;
    SFH_REQUIRE(!legacy_zip.empty() && !overlay_zip.empty());
    TemporaryGame game;
    const auto original_game = sfh::test::game_directory();
    const auto launcher = game.root() / L"installer.exe";
    using std::filesystem::copy_file;
    SFH_REQUIRE(copy_file(current_test_executable(), launcher));
    SFH_REQUIRE(copy_file(original_game / L"zlib1.dll", game.root() / L"zlib1.dll"));
    SFH_REQUIRE(sfh::launcher::ImportLocalizationPack(game.root(), legacy_zip).ok);
    const auto loaded = load_install_manifest(game.resource().wstring());
    SFH_REQUIRE(loaded.ok && loaded.manifest.obbs.size() == 5);
    const auto& manifest = loaded.manifest;
    SFH_REQUIRE(copy_file(original_game / manifest.game.relative_path, game.root() / manifest.game.relative_path));
    for (const auto& obb : manifest.obbs) {
        const auto& path = obb.original.relative_path;
        SFH_REQUIRE(copy_file(original_game / path, game.root() / path));
    }
    const InstallPaths paths{game.root().wstring(), launcher.wstring(), game.resource().wstring(),
                             (game.root() / L"backup").wstring()};
    const auto distance = game.resource() / L"mods/fonts/distance";
    const auto custom = distance / L"custom.font";
    const auto official = distance / L"zh_Baskerville.font";
    const auto edited = distance / L"zh_Helvetica.font";
    const auto lookalike = distance / L"zh_Journal.ktx";
    std::vector<std::filesystem::path> official_names;
    if (!archived_fonts.empty()) {
        std::filesystem::create_directories(distance);
        for (const auto& asset : std::filesystem::directory_iterator(archived_fonts)) {
            SFH_REQUIRE(asset.is_regular_file());
            official_names.push_back(asset.path().filename());
            SFH_REQUIRE(copy_file(asset.path(), distance / asset.path().filename()));
        }
        SFH_REQUIRE(official_names.size() == 18);
        SFH_REQUIRE(copy_file(official, custom));
        SFH_REQUIRE(copy_file(official, distance.parent_path() / official.filename()));
    }
    const auto check_original = [&](const std::filesystem::path& path, const InstallFile& file) {
        std::uint64_t size{};
        Sha256 hash{};
        SFH_REQUIRE(sha256_file(path, size, hash));
        SFH_REQUIRE(size == file.size && hash == file.hash);
    };
    const auto check_obbs = [&] {
        for (const auto& obb : manifest.obbs)
            check_original(game.root() / obb.original.relative_path, obb.original);
    };
    const auto installed_exe = game.root() / manifest.game.relative_path;
    const auto original_exe = game.root() / L"Sorcery!.original.exe";
    const auto check_installed_exe = [&] {
        SFH_REQUIRE(read_binary(installed_exe) == read_binary(launcher));
        check_original(original_exe, manifest.game);
    };
    const auto check_uninstalled = [&] {
        check_obbs();
        check_original(installed_exe, manifest.game);
        SFH_REQUIRE(!std::filesystem::exists(original_exe));
        SFH_REQUIRE(!std::filesystem::exists(paths.backup_root));
    };
    const auto milliseconds = [](std::chrono::steady_clock::time_point start) {
        return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    };
    check_obbs();
    auto start = std::chrono::steady_clock::now();
    SFH_REQUIRE(run_install_transaction(paths, manifest).ok);
    const auto legacy_install_ms = milliseconds(start);
    SFH_REQUIRE(std::filesystem::exists(paths.backup_root));
    check_installed_exe();
    check_original(std::filesystem::path(paths.backup_root) / manifest.game.relative_path, manifest.game);
    for (const auto& obb : manifest.obbs)
        check_original(std::filesystem::path(paths.backup_root) / obb.original.relative_path, obb.original);
    for (const auto& name : official_names)
        SFH_REQUIRE(std::filesystem::exists(distance / name));
    start = std::chrono::steady_clock::now();
    SFH_REQUIRE(sfh::launcher::ImportLocalizationPack(game.root(), overlay_zip).ok);
    const auto overlay_update_ms = milliseconds(start);
    if (!official_names.empty()) {
        std::wstring_view stop = L"after:common.obb";
        SFH_REQUIRE(!repair_installation(paths, manifest, interrupt_overlay_operation, &stop).ok);
        SFH_REQUIRE(recover_installation(paths, manifest).ok);
        SFH_REQUIRE(std::filesystem::exists(paths.backup_root));
        for (const auto& name : official_names)
            SFH_REQUIRE(std::filesystem::exists(distance / name));
    }
    const auto migrated = repair_installation(paths, manifest);
    SFH_REQUIRE(migrated.ok && migrated.recovered_originals);
    SFH_REQUIRE(!std::filesystem::exists(paths.backup_root));
    check_obbs();
    if (!official_names.empty()) {
        check_installed_exe();
        for (const auto& name : official_names)
            SFH_REQUIRE(!std::filesystem::exists(distance / name));
        SFH_REQUIRE(read_binary(custom) == read_binary(archived_fonts / official.filename()));
        SFH_REQUIRE(read_binary(distance.parent_path() / official.filename()) == read_binary(custom));
        SFH_REQUIRE(copy_file(archived_fonts / official.filename(), official));
        auto altered = read_binary(archived_fonts / edited.filename());
        SFH_REQUIRE(!altered.empty());
        altered.back() ^= std::byte{1};
        write_binary(edited, altered);
        write_bytes(lookalike / L"user.txt", "user directory");
        std::wstring_view stop = L"after:Sorcery!.exe";
        SFH_REQUIRE(!uninstall_localization(paths, manifest, interrupt_overlay_operation, &stop).ok);
        SFH_REQUIRE(std::filesystem::exists(official));
        SFH_REQUIRE(recover_installation(paths, manifest).ok);
        SFH_REQUIRE(!std::filesystem::exists(official));
        SFH_REQUIRE(read_binary(edited) == altered);
        SFH_REQUIRE(read_binary(custom) == read_binary(archived_fonts / official.filename()));
        SFH_REQUIRE(std::filesystem::is_regular_file(lookalike / L"user.txt"));
    } else {
        SFH_REQUIRE(uninstall_localization(paths, manifest).ok);
    }
    check_uninstalled();
    SFH_REQUIRE(sfh::launcher::ImportLocalizationPack(game.root(), overlay_zip).ok);
    if (!official_names.empty()) SFH_REQUIRE(copy_file(archived_fonts / official.filename(), official));
    start = std::chrono::steady_clock::now();
    SFH_REQUIRE(run_install_transaction(paths, manifest).ok);
    const auto overlay_install_ms = milliseconds(start);
    SFH_REQUIRE(!std::filesystem::exists(paths.backup_root));
    check_obbs();
    if (!official_names.empty()) {
        check_installed_exe();
        SFH_REQUIRE(!std::filesystem::exists(official));
        SFH_REQUIRE(uninstall_localization(paths, manifest).ok);
        check_uninstalled();
        SFH_REQUIRE(sfh::launcher::ImportLocalizationPack(game.root(), legacy_zip).ok);
        SFH_REQUIRE(run_install_transaction(paths, manifest).ok);
        SFH_REQUIRE(copy_file(archived_fonts / official.filename(), official));
        SFH_REQUIRE(uninstall_localization(paths, manifest).ok);
        check_uninstalled();
        SFH_REQUIRE(!std::filesystem::exists(official));
        SFH_REQUIRE(std::filesystem::is_regular_file(edited));
        std::printf("G4: %zu official distance files retired; renamed, edited and out-of-scope files preserved\n",
                    official_names.size());
    }
    std::printf("Five OBBs: legacy install %.3f ms, overlay install %.3f ms, overlay ZIP import %.3f ms\n",
                legacy_install_ms, overlay_install_ms, overlay_update_ms);
}

struct FailurePoint {
    std::size_t fail_at{};
    std::size_t calls{};
};

struct BackupTamperContext {
    Fixture* fixture{};
    bool tampered{};
};

struct GenerationFailurePoint {
    std::wstring checkpoint;
};

bool fail_generation_checkpoint(std::wstring_view checkpoint, void* context) {
    return checkpoint != static_cast<GenerationFailurePoint*>(context)->checkpoint;
}

struct GenerationExternalCreate {
    std::wstring checkpoint;
    std::filesystem::path path;
    std::string contents;
    bool continue_commit{};
};

bool create_external_file_at_generation_checkpoint(std::wstring_view checkpoint, void* context) {
    auto& create = *static_cast<GenerationExternalCreate*>(context);
    if (checkpoint != create.checkpoint) return true;
    write_bytes(create.path, create.contents);
    return create.continue_commit;
}

InstallManifest manifest_for_existing_fixture(const std::filesystem::path& root) {
    InstallManifest manifest;
    manifest.release = 7;
    manifest.game = describe("Sorcery!.exe", read_binary(root / L"Sorcery!.exe"));
    manifest.zlib = describe("zlib1.dll", read_binary(root / L"zlib1.dll"));
    const std::array<std::string, 2> obb_names{"common.obb", "s1.obb"};
    const std::array<std::string, 2> entry_names{"text/a.json", "text/b.json"};
    for (std::size_t index = 0; index != obb_names.size(); ++index) {
        const auto payload_path = std::string("payload/") + static_cast<char>('a' + index) + ".raw";
        const auto packed = read_binary(root / L"SorceryFontHook" / std::filesystem::path(payload_path));
        InstallReplacement replacement;
        replacement.entry_name = entry_names[index];
        replacement.payload = describe(payload_path, packed);
        replacement.decoded_size = static_cast<std::uint32_t>(packed.size());
        replacement.decoded_hash = replacement.payload.hash;
        replacement.compressed = false;
        InstallObb obb;
        obb.original = describe(obb_names[index], read_binary(root / std::filesystem::path(obb_names[index])));
        obb.replacements.push_back(std::move(replacement));
        manifest.obbs.push_back(std::move(obb));
    }
    return manifest;
}

InstallPaths fixture_paths_for_root(const std::filesystem::path& root) {
    return {root.wstring(), (root / L"installer.exe").wstring(),
            (root / L"SorceryFontHook").wstring(), (root / L"backup").wstring()};
}

bool environment_value(const wchar_t* name, std::wstring& value) {
    const DWORD count = GetEnvironmentVariableW(name, nullptr, 0);
    if (count == 0) return false;
    value.resize(count);
    const DWORD copied = GetEnvironmentVariableW(name, value.data(), count);
    if (copied != count - 1) return false;
    value.resize(copied);
    return true;
}

std::wstring current_test_executable() {
    std::wstring path(MAX_PATH, L'\0');
    const DWORD count = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    SFH_REQUIRE(count != 0 && count < path.size());
    path.resize(count);
    return path;
}

struct ChildProcess {
    PROCESS_INFORMATION info{};

    ~ChildProcess() {
        if (info.hThread) CloseHandle(info.hThread);
        if (info.hProcess) CloseHandle(info.hProcess);
    }

    bool start(std::wstring_view filter) {
        return start_path(current_test_executable(), filter);
    }

    bool start_path(const std::wstring& executable, std::wstring_view filter) {
        const std::wstring command = L"\"" + executable + L"\" --filter " +
            std::wstring(filter);
        std::vector<wchar_t> mutable_command(command.begin(), command.end());
        mutable_command.push_back(L'\0');
        STARTUPINFOW startup{};
        startup.cb = sizeof(startup);
        return CreateProcessW(executable.c_str(), mutable_command.data(), nullptr, nullptr, FALSE, 0,
                              nullptr, nullptr, &startup, &info) != FALSE;
    }

    DWORD wait(DWORD timeout) const { return WaitForSingleObject(info.hProcess, timeout); }

    DWORD exit_code() const {
        DWORD code = STILL_ACTIVE;
        SFH_REQUIRE(GetExitCodeProcess(info.hProcess, &code) != FALSE);
        return code;
    }
};

struct MutexHoldContext {
    HANDLE ready{};
    HANDLE release{};
    bool held{};
};

bool hold_install_mutex_at_first_checkpoint(InstallPhase phase, std::wstring_view path,
                                            void* context) {
    auto& hold = *static_cast<MutexHoldContext*>(context);
    if (hold.held || phase != InstallPhase::backing_up || path != L"before:backup") return true;
    hold.held = true;
    if (!SetEvent(hold.ready)) return false;
    return WaitForSingleObject(hold.release, 15'000) == WAIT_OBJECT_0;
}

void require_root_backup_matches_originals(const Fixture& fixture) {
    const auto backup = fixture.game.root() / L"backup";
    SFH_REQUIRE(std::filesystem::exists(backup));
    SFH_REQUIRE(read_binary(backup / L"Sorcery!.exe") == fixture.original_game);
    SFH_REQUIRE(read_binary(backup / L"common.obb") == fixture.original_obbs[0]);
    SFH_REQUIRE(read_binary(backup / L"s1.obb") == fixture.original_obbs[1]);
}

bool fail_at_checkpoint(InstallPhase, std::wstring_view, void* context) {
    auto& point = *static_cast<FailurePoint*>(context);
    return point.calls++ != point.fail_at;
}

bool tamper_game_obb_after_backup(InstallPhase phase, std::wstring_view path, void* context) {
    auto& tamper = *static_cast<BackupTamperContext*>(context);
    if (tamper.tampered || phase != InstallPhase::backing_up || path != L"after:backup") return true;
    auto bytes = read_binary(tamper.fixture->game.root() / L"common.obb");
    SFH_REQUIRE(!bytes.empty());
    bytes[0] ^= std::byte{0xff};
    write_binary(tamper.fixture->game.root() / L"common.obb", bytes);
    tamper.tampered = true;
    return true;
}

void require_stable_outcome(Fixture& fixture) {
    const auto first = sfh::installer::recover_installation(fixture.paths, fixture.manifest);
    const auto second = sfh::installer::recover_installation(fixture.paths, fixture.manifest);
    SFH_REQUIRE(first.ok);
    SFH_REQUIRE(second.ok);
    const auto inspection = sfh::installer::inspect_installation(fixture.paths, fixture.manifest);
    SFH_REQUIRE(inspection.status == InstallStatus::vanilla ||
                inspection.status == InstallStatus::installed);
    if (inspection.status == InstallStatus::vanilla) SFH_REQUIRE(fixture.is_vanilla());
}

}

SFH_TEST(install_transaction_recovers_every_install_checkpoint_without_mixed_files) {
    std::size_t checkpoint_count = 0;
    {
        Fixture fixture;
        FailurePoint point{(std::numeric_limits<std::size_t>::max)(), 0};
        const auto result = sfh::installer::run_install_transaction(
            fixture.paths, fixture.manifest, fail_at_checkpoint, &point);
        if (!result.ok) {
            std::fwprintf(stderr, L"install probe failed: %ls\n", result.error.c_str());
        }
        SFH_REQUIRE(result.ok);
        SFH_REQUIRE(result.final_status == InstallStatus::installed);
        checkpoint_count = point.calls;
        SFH_REQUIRE(checkpoint_count >= 12);
    }
    for (std::size_t fail_at = 0; fail_at != checkpoint_count; ++fail_at) {
        Fixture fixture;
        FailurePoint point{fail_at, 0};
        const auto result = sfh::installer::run_install_transaction(
            fixture.paths, fixture.manifest, fail_at_checkpoint, &point);
        SFH_REQUIRE(!result.ok);
        require_stable_outcome(fixture);
    }
}

SFH_TEST(install_transaction_uninstall_is_recoverable_and_idempotent_at_every_checkpoint) {
    Fixture baseline;
    const auto probe_install = sfh::installer::run_install_transaction(
        baseline.paths, baseline.manifest, nullptr, nullptr);
    SFH_REQUIRE(probe_install.ok);
    FailurePoint probe{(std::numeric_limits<std::size_t>::max)(), 0};
    const auto probe_uninstall = sfh::installer::uninstall_localization(
        baseline.paths, baseline.manifest, fail_at_checkpoint, &probe);
    SFH_REQUIRE(probe_uninstall.ok);
    SFH_REQUIRE(baseline.is_vanilla());
    SFH_REQUIRE(probe.calls >= 8);

    for (std::size_t fail_at = 0; fail_at != probe.calls; ++fail_at) {
        Fixture fixture;
        SFH_REQUIRE(sfh::installer::run_install_transaction(
            fixture.paths, fixture.manifest, nullptr, nullptr).ok);
        FailurePoint point{fail_at, 0};
        const auto result = sfh::installer::uninstall_localization(
            fixture.paths, fixture.manifest, fail_at_checkpoint, &point);
        SFH_REQUIRE(!result.ok);
        require_stable_outcome(fixture);
    }
}

SFH_TEST(install_transaction_requires_an_executable_and_a_readable_pe32_zlib) {
    Fixture fixture;
    const auto game = fixture.game.root() / L"Sorcery!.exe";
    const auto zlib = fixture.game.root() / L"zlib1.dll";
    SFH_REQUIRE(sfh::installer::inspect_installation(fixture.paths, fixture.manifest).status == InstallStatus::vanilla);
    write_binary(game, read_binary(zlib));
    SFH_REQUIRE(sfh::installer::inspect_installation(fixture.paths, fixture.manifest).status == InstallStatus::invalid);
    write_binary(game, fixture.original_game);
    write_bytes(zlib, "MZ");
    SFH_REQUIRE(sfh::installer::inspect_installation(fixture.paths, fixture.manifest).status == InstallStatus::invalid);
}

SFH_TEST(install_transaction_fast_inspection_rechecks_changed_same_size_obb) {
    Fixture fixture;
    using namespace sfh::installer;
    SFH_REQUIRE(run_install_transaction(fixture.paths, fixture.manifest).ok);
    const auto journal = fixture.game.root() / L"backup/install.state";
    const auto prior = read_binary(journal);
    SFH_REQUIRE(inspect_installation_fast(fixture.paths, fixture.manifest).status == InstallStatus::installed);
    SFH_REQUIRE(read_binary(journal) != prior);
    SFH_REQUIRE(inspect_installation_fast(fixture.paths, fixture.manifest).status == InstallStatus::installed);
    const auto path = fixture.game.root() / L"common.obb";
    const auto stamp = std::filesystem::last_write_time(path);
    auto bytes = read_binary(path);
    SFH_REQUIRE(bytes.size() > 16);
    bytes[16] ^= std::byte{1};
    write_binary(path, bytes);
    std::filesystem::last_write_time(path, stamp);
    SFH_REQUIRE(inspect_installation_fast(fixture.paths, fixture.manifest).status == InstallStatus::invalid);
}

SFH_TEST(install_transaction_repairs_a_supported_steam_restored_executable) {
    Fixture fixture;
    SFH_REQUIRE(sfh::installer::run_install_transaction(
        fixture.paths, fixture.manifest, nullptr, nullptr).ok);
    write_binary(fixture.game.root() / L"Sorcery!.exe", fixture.original_game);
    const auto before = sfh::installer::inspect_installation(fixture.paths, fixture.manifest);
    SFH_REQUIRE(before.status == InstallStatus::steam_restored);
    const auto repaired = sfh::installer::repair_installation(
        fixture.paths, fixture.manifest, nullptr, nullptr);
    SFH_REQUIRE(repaired.ok);
    SFH_REQUIRE(sfh::installer::inspect_installation(fixture.paths, fixture.manifest).status ==
                InstallStatus::installed);
}

SFH_TEST(install_transaction_rejects_unrelated_backup_and_conflicting_files_without_changes) {
    Fixture fixture;
    std::filesystem::create_directory(fixture.game.root() / L"backup");
    write_bytes(fixture.game.root() / L"backup" / L"unrelated.txt", "keep");
    const auto result = sfh::installer::run_install_transaction(
        fixture.paths, fixture.manifest, nullptr, nullptr);
    SFH_REQUIRE(!result.ok);
    SFH_REQUIRE(!result.error.empty());
    SFH_REQUIRE(read_binary(fixture.game.root() / L"Sorcery!.exe") == fixture.original_game);
    SFH_REQUIRE(std::filesystem::exists(fixture.game.root() / L"backup" / L"unrelated.txt"));
}

SFH_TEST(install_transaction_repairs_obbs_after_authoritative_zip_import) {
    Fixture fixture("localization/payload/");
    SFH_REQUIRE(sfh::installer::run_install_transaction(fixture.paths, fixture.manifest).ok);
    SFH_REQUIRE(sfh::installer::inspect_installation_fast(fixture.paths, fixture.manifest).status ==
                InstallStatus::installed);
    const auto unchanged_obb = fixture.game.root() / L"s1.obb";
    const auto unchanged_stamp = std::filesystem::last_write_time(unchanged_obb);
    const auto unchanged_bytes = read_binary(unchanged_obb);
    const auto old_state = sfh::installer::load_install_state(fixture.paths.backup_root);
    SFH_REQUIRE(old_state.ok);

    std::string manifest_bytes = manifest_header(fixture.manifest);
    std::vector<std::pair<std::string, std::string>> files{{"localization/runtime-layouts.json", "{}"}};
    for (const auto& obb : fixture.manifest.obbs) {
        const auto& original = obb.replacements.front();
        const std::string payload = obb.original.relative_path == "common.obb" ? "updated text/a.json" : "new-b";
        const auto bytes = std::as_bytes(std::span(payload));
        const auto updated = describe(original.payload.relative_path,
                                      std::vector<std::byte>(bytes.begin(), bytes.end()));
        manifest_bytes += "obb\t" + file_record(obb.original) + "\r\nreplace\t" + obb.original.relative_path +
            "\t" + original.entry_name + "\t" + file_record(updated) + "\t" + std::to_string(updated.size) +
            "\t" + format_hash(updated.hash) + "\traw\r\n";
        files.emplace_back(updated.relative_path, payload);
    }
    files.emplace_back("localization/install.manifest", manifest_bytes);
    const auto zip = fixture.game.root() / L"SorceryFontHook-LocaleUpdate.zip";
    write_bytes(zip, sfh::test::make_locale_update_zip(files, true));

    const auto imported = sfh::launcher::ImportLocalizationPack(fixture.game.root(), zip);
    SFH_REQUIRE(imported.ok && imported.files_imported == files.size());
    const auto updated = sfh::installer::load_install_manifest(fixture.paths.resource_root);
    SFH_REQUIRE(updated.ok);
    SFH_REQUIRE(sfh::installer::inspect_installation(fixture.paths, updated.manifest).status == InstallStatus::invalid);
    const auto repaired = sfh::installer::repair_installation(fixture.paths, updated.manifest);
    SFH_REQUIRE(repaired.ok && repaired.final_status == InstallStatus::installed);
    SFH_REQUIRE(std::filesystem::last_write_time(unchanged_obb) == unchanged_stamp);
    SFH_REQUIRE(read_binary(unchanged_obb) == unchanged_bytes);
    require_root_backup_matches_originals(fixture);

    const auto state = sfh::installer::load_install_state(fixture.paths.backup_root);
    SFH_REQUIRE(state.ok && state.state.generation == old_state.state.generation + 1);
    SFH_REQUIRE(state.state.active_manifest_sha256 != old_state.state.active_manifest_sha256);
    for (const auto& obb : updated.manifest.obbs) {
        const auto path = fixture.game.root() / obb.original.relative_path;
        const auto archive = sfh::installer::inspect_obb(path.wstring());
        SFH_REQUIRE(archive.ok && archive.entries.size() == 1);
        const auto& entry = archive.entries.front();
        const auto contents = read_binary(path);
        const std::string_view payload(reinterpret_cast<const char*>(contents.data() + entry.data_offset),
                                       entry.packed_size);
        SFH_REQUIRE(payload == (entry.name == "text/a.json" ? "updated text/a.json" : "new-b"));
    }
}

SFH_TEST(language_profile_switches_only_between_original_and_zh_cn_profiles) {
    Fixture fixture;

    const auto installed = sfh::installer::switch_localization_profile(
        fixture.paths, fixture.manifest, "zh-CN", nullptr, nullptr);
    SFH_REQUIRE(installed.ok);
    SFH_REQUIRE(installed.final_status == InstallStatus::installed);

    const auto restored = sfh::installer::switch_localization_profile(
        fixture.paths, fixture.manifest, "original", nullptr, nullptr);
    SFH_REQUIRE(restored.ok);
    SFH_REQUIRE(restored.final_status == InstallStatus::installed);
    require_root_backup_matches_originals(fixture);
    SFH_REQUIRE(read_binary(fixture.game.root() / L"common.obb") == fixture.original_obbs[0]);
    SFH_REQUIRE(read_binary(fixture.game.root() / L"s1.obb") == fixture.original_obbs[1]);
    SFH_REQUIRE(std::filesystem::exists(fixture.game.root() / L"Sorcery!.original.exe"));
    const auto original_state = sfh::installer::load_install_state(fixture.paths.backup_root);
    SFH_REQUIRE(original_state.ok);
    SFH_REQUIRE(original_state.state.active_profile == "original");

    const auto reinstalled = sfh::installer::switch_localization_profile(
        fixture.paths, fixture.manifest, "zh-CN", nullptr, nullptr);
    SFH_REQUIRE(reinstalled.ok);
    SFH_REQUIRE(reinstalled.final_status == InstallStatus::installed);
    require_root_backup_matches_originals(fixture);
    const auto zh_state = sfh::installer::load_install_state(fixture.paths.backup_root);
    SFH_REQUIRE(zh_state.ok);
    SFH_REQUIRE(zh_state.state.active_profile == "zh-CN");

    const auto unsupported = sfh::installer::switch_localization_profile(
        fixture.paths, fixture.manifest, "zh-TW", nullptr, nullptr);
    SFH_REQUIRE(!unsupported.ok);
    SFH_REQUIRE(unsupported.final_status == InstallStatus::invalid);
}

SFH_TEST(language_profile_initial_install_builds_zh_cn_from_the_published_backup_baseline) {
    Fixture fixture;
    BackupTamperContext tamper{&fixture, false};

    const auto result = sfh::installer::select_language_profile(
        fixture.paths, fixture.manifest, "zh-CN", tamper_game_obb_after_backup, &tamper);

    SFH_REQUIRE(tamper.tampered);
    SFH_REQUIRE(result.ok);
    SFH_REQUIRE(result.final_status == InstallStatus::installed);
    require_root_backup_matches_originals(fixture);
}

SFH_TEST(language_profile_recovers_every_interrupted_swap_to_a_complete_original_profile) {
    bool reached_a_complete_switch = false;
    for (std::size_t failed_checkpoint = 0; failed_checkpoint != 16; ++failed_checkpoint) {
        Fixture fixture;
        SFH_REQUIRE(sfh::installer::select_language_profile(
            fixture.paths, fixture.manifest, "zh-CN", nullptr, nullptr).ok);

        FailurePoint interruption{failed_checkpoint, 0};
        const auto switched = sfh::installer::select_language_profile(
            fixture.paths, fixture.manifest, "original", fail_at_checkpoint, &interruption);
        if (switched.ok) {
            reached_a_complete_switch = true;
            require_root_backup_matches_originals(fixture);
            break;
        }

        SFH_REQUIRE(sfh::installer::inspect_installation(fixture.paths, fixture.manifest).status ==
                    InstallStatus::recoverable);
        const auto recovered = sfh::installer::recover_installation(fixture.paths, fixture.manifest);
        SFH_REQUIRE(recovered.ok);
        SFH_REQUIRE(recovered.final_status == InstallStatus::installed);
        require_root_backup_matches_originals(fixture);
        SFH_REQUIRE(read_binary(fixture.game.root() / L"common.obb") == fixture.original_obbs[0]);
        SFH_REQUIRE(read_binary(fixture.game.root() / L"s1.obb") == fixture.original_obbs[1]);
        const auto state = sfh::installer::load_install_state(fixture.paths.backup_root);
        SFH_REQUIRE(state.ok);
        SFH_REQUIRE(state.state.active_profile == "original");
    }
    SFH_REQUIRE(reached_a_complete_switch);
}

SFH_TEST(language_profile_fails_closed_when_the_requested_profile_identity_is_tampered) {
    Fixture fixture;
    SFH_REQUIRE(sfh::installer::select_language_profile(
        fixture.paths, fixture.manifest, "zh-CN", nullptr, nullptr).ok);
    const auto state_path = fixture.game.root() / L"backup" / L"install.state";
    const auto raw = read_binary(state_path);
    std::string state(reinterpret_cast<const char*>(raw.data()), raw.size());
    const std::string record = "active_profile\tzh-CN";
    const auto marker = state.find(record);
    SFH_REQUIRE(marker != std::string::npos);
    state.replace(marker, record.size(), "active_profile\toriginal");
    write_bytes(state_path, state);

    const auto selection = sfh::installer::select_language_profile(
        fixture.paths, fixture.manifest, "original", nullptr, nullptr);

    SFH_REQUIRE(!selection.ok);
    SFH_REQUIRE(selection.final_status == InstallStatus::invalid);
    require_root_backup_matches_originals(fixture);
}

SFH_TEST(language_profile_original_state_survives_steam_repair_and_uninstall) {
    Fixture fixture;
    SFH_REQUIRE(sfh::installer::select_language_profile(
        fixture.paths, fixture.manifest, "zh-CN", nullptr, nullptr).ok);
    SFH_REQUIRE(sfh::installer::select_language_profile(
        fixture.paths, fixture.manifest, "original", nullptr, nullptr).ok);

    write_binary(fixture.game.root() / L"Sorcery!.exe", fixture.original_game);
    const auto repaired = sfh::installer::repair_installation(
        fixture.paths, fixture.manifest, nullptr, nullptr);

    SFH_REQUIRE(repaired.ok);
    SFH_REQUIRE(repaired.final_status == InstallStatus::installed);
    require_root_backup_matches_originals(fixture);
    const auto state = sfh::installer::load_install_state(fixture.paths.backup_root);
    SFH_REQUIRE(state.ok);
    SFH_REQUIRE(state.state.active_profile == "original");

    const auto uninstalled = sfh::installer::uninstall_localization(
        fixture.paths, fixture.manifest, nullptr, nullptr);
    SFH_REQUIRE(uninstalled.ok);
    SFH_REQUIRE(uninstalled.final_status == InstallStatus::vanilla);
    SFH_REQUIRE(fixture.is_vanilla());
}

SFH_TEST(language_profile_original_game_process_holder) {
    std::wstring ready_name;
    std::wstring release_name;
    if (!environment_value(L"SFH_PROFILE_ORIGINAL_READY", ready_name)) return;
    SFH_REQUIRE(environment_value(L"SFH_PROFILE_ORIGINAL_RELEASE", release_name));
    const HANDLE ready = OpenEventW(EVENT_MODIFY_STATE, FALSE, ready_name.c_str());
    const HANDLE release = OpenEventW(SYNCHRONIZE, FALSE, release_name.c_str());
    SFH_REQUIRE(ready != nullptr);
    SFH_REQUIRE(release != nullptr);
    SFH_REQUIRE(SetEvent(ready) != FALSE);
    SFH_REQUIRE(WaitForSingleObject(release, 20'000) == WAIT_OBJECT_0);
    CloseHandle(release);
    CloseHandle(ready);
}

SFH_TEST(language_profile_selection_refuses_another_original_game_process) {
    Fixture fixture;
    const auto suffix = std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64());
    const std::wstring ready_name = L"Local\\sfh-profile-original-ready-" + suffix;
    const std::wstring release_name = L"Local\\sfh-profile-original-release-" + suffix;
    const HANDLE ready = CreateEventW(nullptr, TRUE, FALSE, ready_name.c_str());
    const HANDLE release = CreateEventW(nullptr, TRUE, FALSE, release_name.c_str());
    SFH_REQUIRE(ready != nullptr);
    SFH_REQUIRE(release != nullptr);
    const auto child_directory = fixture.game.root() / L"profile-original-running";
    SFH_REQUIRE(std::filesystem::create_directory(child_directory));
    const auto child_path = child_directory / L"Sorcery!.original.exe";
    SFH_REQUIRE(CopyFileW(current_test_executable().c_str(), child_path.c_str(), TRUE) != FALSE);
    SFH_REQUIRE(SetEnvironmentVariableW(L"SFH_PROFILE_ORIGINAL_READY", ready_name.c_str()) != FALSE);
    SFH_REQUIRE(SetEnvironmentVariableW(L"SFH_PROFILE_ORIGINAL_RELEASE", release_name.c_str()) != FALSE);

    ChildProcess child;
    SFH_REQUIRE(child.start_path(child_path.wstring(), L"language_profile_original_game_process_holder"));
    SFH_REQUIRE(WaitForSingleObject(ready, 10'000) == WAIT_OBJECT_0);
    const auto selection = sfh::installer::select_language_profile(
        fixture.paths, fixture.manifest, "zh-CN", nullptr, nullptr);
    const bool rejected = !selection.ok && selection.final_status == InstallStatus::vanilla &&
        fixture.is_vanilla();

    SFH_REQUIRE(SetEvent(release) != FALSE);
    SFH_REQUIRE(child.wait(20'000) == WAIT_OBJECT_0);
    const DWORD exit_code = child.exit_code();
    SFH_REQUIRE(SetEnvironmentVariableW(L"SFH_PROFILE_ORIGINAL_READY", nullptr) != FALSE);
    SFH_REQUIRE(SetEnvironmentVariableW(L"SFH_PROFILE_ORIGINAL_RELEASE", nullptr) != FALSE);
    CloseHandle(release);
    CloseHandle(ready);
    SFH_REQUIRE(exit_code == 0);
    SFH_REQUIRE(rejected);
}

enum class RunningGameOperation {
    recover,
    repair,
    uninstall,
};

void require_running_game_operation_is_read_only(RunningGameOperation operation) {
    Fixture fixture;
    SFH_REQUIRE(sfh::installer::run_install_transaction(
        fixture.paths, fixture.manifest, nullptr, nullptr).ok);
    const auto current = sfh::installer::load_install_state(fixture.paths.backup_root);
    SFH_REQUIRE(current.ok);
    write_legacy_state(fixture.game.root() / L"backup", current.state);

    const auto state_path = fixture.game.root() / L"backup" / L"install.state";
    const auto journal = fixture.game.root() / L".installation-generation.journal";
    const auto staged = fixture.game.root() / L".running-game.staged";
    const auto rollback = fixture.game.root() / L".running-game.rollback";
    const auto destination = fixture.game.root() / L"common.obb";
    write_bytes(staged, "staged-must-survive");
    write_bytes(rollback, "rollback-must-survive");
    write_generation_journal(fixture.game.root(), "committed", 1, "common.obb",
                             ".running-game.staged", ".running-game.rollback", true,
                             describe("common.obb", read_binary(destination)).hash);
    const auto expected_state = read_binary(state_path);
    const auto expected_journal = read_binary(journal);
    const auto expected_staged = read_binary(staged);
    const auto expected_rollback = read_binary(rollback);
    const auto expected_destination = read_binary(destination);

    const auto suffix = std::to_wstring(GetCurrentProcessId()) + L"-" +
        std::to_wstring(GetTickCount64());
    const std::wstring ready_name = L"Local\\sfh-running-guard-ready-" + suffix;
    const std::wstring release_name = L"Local\\sfh-running-guard-release-" + suffix;
    const HANDLE ready = CreateEventW(nullptr, TRUE, FALSE, ready_name.c_str());
    const HANDLE release = CreateEventW(nullptr, TRUE, FALSE, release_name.c_str());
    SFH_REQUIRE(ready != nullptr);
    SFH_REQUIRE(release != nullptr);
    const auto child_directory = fixture.game.root() / L"running-guard";
    SFH_REQUIRE(std::filesystem::create_directory(child_directory));
    const auto child_path = child_directory / L"Sorcery!.original.exe";
    SFH_REQUIRE(CopyFileW(current_test_executable().c_str(), child_path.c_str(), TRUE) != FALSE);
    SFH_REQUIRE(SetEnvironmentVariableW(L"SFH_PROFILE_ORIGINAL_READY", ready_name.c_str()) != FALSE);
    SFH_REQUIRE(SetEnvironmentVariableW(L"SFH_PROFILE_ORIGINAL_RELEASE", release_name.c_str()) != FALSE);

    ChildProcess child;
    SFH_REQUIRE(child.start_path(child_path.wstring(), L"language_profile_original_game_process_holder"));
    SFH_REQUIRE(WaitForSingleObject(ready, 10'000) == WAIT_OBJECT_0);
    sfh::installer::InstallResult result;
    switch (operation) {
    case RunningGameOperation::recover:
        result = sfh::installer::recover_installation(fixture.paths, fixture.manifest);
        break;
    case RunningGameOperation::repair:
        result = sfh::installer::repair_installation(
            fixture.paths, fixture.manifest, nullptr, nullptr);
        break;
    case RunningGameOperation::uninstall:
        result = sfh::installer::uninstall_localization(
            fixture.paths, fixture.manifest, nullptr, nullptr);
        break;
    }

    const bool artifacts_remain = std::filesystem::is_regular_file(state_path) &&
        std::filesystem::is_regular_file(journal) && std::filesystem::is_regular_file(staged) &&
        std::filesystem::is_regular_file(rollback) && std::filesystem::is_regular_file(destination);
    const bool rejected_without_mutation = artifacts_remain && !result.ok &&
        result.error == L"Sorcery! is running" && read_binary(state_path) == expected_state &&
        read_binary(journal) == expected_journal && read_binary(staged) == expected_staged &&
        read_binary(rollback) == expected_rollback && read_binary(destination) == expected_destination;

    SFH_REQUIRE(SetEvent(release) != FALSE);
    SFH_REQUIRE(child.wait(20'000) == WAIT_OBJECT_0);
    const DWORD exit_code = child.exit_code();
    SFH_REQUIRE(SetEnvironmentVariableW(L"SFH_PROFILE_ORIGINAL_READY", nullptr) != FALSE);
    SFH_REQUIRE(SetEnvironmentVariableW(L"SFH_PROFILE_ORIGINAL_RELEASE", nullptr) != FALSE);
    CloseHandle(release);
    CloseHandle(ready);
    SFH_REQUIRE(exit_code == 0);
    SFH_REQUIRE(rejected_without_mutation);
}

SFH_TEST(install_transaction_recover_refuses_running_game_before_any_recovery_or_migration) {
    require_running_game_operation_is_read_only(RunningGameOperation::recover);
}

SFH_TEST(install_transaction_repair_refuses_running_game_before_any_recovery_or_migration) {
    require_running_game_operation_is_read_only(RunningGameOperation::repair);
}

SFH_TEST(install_transaction_uninstall_refuses_running_game_before_any_recovery_or_migration) {
    require_running_game_operation_is_read_only(RunningGameOperation::uninstall);
}

SFH_TEST(language_profile_selection_ignores_its_own_proxy_process) {
    std::wstring root;
    if (environment_value(L"SFH_PROFILE_SELF_ROOT", root)) {
        const auto root_path = std::filesystem::path(root);
        const auto result = sfh::installer::select_language_profile(
            fixture_paths_for_root(root_path), manifest_for_existing_fixture(root_path),
            "zh-CN", nullptr, nullptr);
        SFH_REQUIRE(result.ok);
        SFH_REQUIRE(result.final_status == InstallStatus::installed);
        return;
    }

    Fixture fixture;
    const auto child_directory = fixture.game.root() / L"profile-self";
    SFH_REQUIRE(std::filesystem::create_directory(child_directory));
    const auto child_path = child_directory / L"Sorcery!.exe";
    SFH_REQUIRE(CopyFileW(current_test_executable().c_str(), child_path.c_str(), TRUE) != FALSE);
    SFH_REQUIRE(SetEnvironmentVariableW(L"SFH_PROFILE_SELF_ROOT", fixture.game.root().c_str()) != FALSE);

    const std::wstring command = L"\"" + child_path.wstring() + L"\" --filter "
        L"language_profile_selection_ignores_its_own_proxy_process";
    std::vector<wchar_t> mutable_command(command.begin(), command.end());
    mutable_command.push_back(L'\0');
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION child{};
    SFH_REQUIRE(CreateProcessW(child_path.c_str(), mutable_command.data(), nullptr, nullptr, FALSE, 0,
                               nullptr, nullptr, &startup, &child) != FALSE);
    SFH_REQUIRE(WaitForSingleObject(child.hProcess, 20'000) == WAIT_OBJECT_0);
    DWORD exit_code = STILL_ACTIVE;
    SFH_REQUIRE(GetExitCodeProcess(child.hProcess, &exit_code) != FALSE);
    CloseHandle(child.hThread);
    CloseHandle(child.hProcess);
    SFH_REQUIRE(SetEnvironmentVariableW(L"SFH_PROFILE_SELF_ROOT", nullptr) != FALSE);
    SFH_REQUIRE(exit_code == 0);
}

SFH_TEST(install_transaction_migrates_a_verified_legacy_state_to_v2_before_mutation) {
    Fixture fixture;
    SFH_REQUIRE(sfh::installer::run_install_transaction(
        fixture.paths, fixture.manifest, nullptr, nullptr).ok);
    const auto current = sfh::installer::load_install_state(fixture.paths.backup_root);
    SFH_REQUIRE(current.ok);
    write_legacy_state(fixture.game.root() / L"backup", current.state);

    const auto repaired = sfh::installer::repair_installation(
        fixture.paths, fixture.manifest, nullptr, nullptr);

    SFH_REQUIRE(repaired.ok);
    const auto migrated = sfh::installer::load_install_state(fixture.paths.backup_root);
    SFH_REQUIRE(migrated.ok);
    SFH_REQUIRE(migrated.state.schema_version == 2);
    SFH_REQUIRE(migrated.state.base == "original");
    SFH_REQUIRE(migrated.state.active_profile == "zh-CN");
    SFH_REQUIRE(migrated.state.generation == 1);
    SFH_REQUIRE(migrated.state.operation == "install");
}

SFH_TEST(install_transaction_never_rewrites_the_root_backup_baseline) {
    Fixture fixture;
    SFH_REQUIRE(sfh::installer::run_install_transaction(
        fixture.paths, fixture.manifest, nullptr, nullptr).ok);
    require_root_backup_matches_originals(fixture);

    write_binary(fixture.game.root() / L"Sorcery!.exe", fixture.original_game);
    SFH_REQUIRE(sfh::installer::repair_installation(
        fixture.paths, fixture.manifest, nullptr, nullptr).ok);
    require_root_backup_matches_originals(fixture);

    FailurePoint interrupted{0, 0};
    const auto uninstall = sfh::installer::uninstall_localization(
        fixture.paths, fixture.manifest, fail_at_checkpoint, &interrupted);
    SFH_REQUIRE(!uninstall.ok);
    require_root_backup_matches_originals(fixture);
    SFH_REQUIRE(sfh::installer::recover_installation(fixture.paths, fixture.manifest).ok);
    SFH_REQUIRE(fixture.is_vanilla());
}

InstallManifest update_package_payloads(Fixture& fixture, std::string_view suffix,
                                        bool publish_obbs = false) {
    auto updated = fixture.manifest;
    for (std::size_t index = 0; index < updated.obbs.size(); ++index) {
        const std::string payload = "updated-" + std::to_string(index) + std::string(suffix);
        const auto bytes = std::vector<std::byte>(
            reinterpret_cast<const std::byte*>(payload.data()),
            reinterpret_cast<const std::byte*>(payload.data() + payload.size()));
        auto& replacement = updated.obbs[index].replacements.front();
        write_binary(fixture.game.resource() /
                         std::filesystem::path(replacement.payload.relative_path), bytes);
        replacement.payload = describe(replacement.payload.relative_path, bytes);
        replacement.decoded_size = static_cast<std::uint32_t>(bytes.size());
        replacement.decoded_hash = replacement.payload.hash;
        if (publish_obbs) {
            write_binary(fixture.game.root() /
                             std::filesystem::path(updated.obbs[index].original.relative_path),
                         make_obb(replacement.entry_name, payload));
        }
    }
    return updated;
}

std::vector<GenerationArtifact> stage_updated_obbs(Fixture& fixture,
                                                    const InstallManifest& manifest,
                                                    std::string_view suffix) {
    std::vector<GenerationArtifact> artifacts;
    for (std::size_t index = 0; index < manifest.obbs.size(); ++index) {
        const auto staged = fixture.game.root() /
            (L".prepared-" + std::to_wstring(index) + L".obb");
        const auto payload = std::string("prepared-") + std::to_string(index) +
            std::string(suffix);
        const auto bytes = make_obb(manifest.obbs[index].replacements.front().entry_name, payload);
        write_binary(staged, bytes);
        artifacts.push_back({manifest.obbs[index].original.relative_path, staged.wstring(),
                             describe(manifest.obbs[index].original.relative_path, bytes).hash});
    }
    return artifacts;
}

SFH_TEST(install_transaction_prepares_state_for_atomic_obb_generation_commit) {
    Fixture fixture;
    SFH_REQUIRE(sfh::installer::run_install_transaction(
        fixture.paths, fixture.manifest, nullptr, nullptr).ok);
    const auto old_state_bytes = read_binary(fixture.game.root() / L"backup" / L"install.state");
    const auto old_state = sfh::installer::load_install_state(fixture.paths.backup_root);
    SFH_REQUIRE(old_state.ok);
    auto updated_manifest = update_package_payloads(fixture, "-prepared");
    auto artifacts = stage_updated_obbs(fixture, updated_manifest, "-prepared");

    const auto prepared = sfh::installer::prepare_committed_install_state_artifact(
        fixture.paths, updated_manifest, artifacts);

    SFH_REQUIRE(prepared.ok);
    SFH_REQUIRE(prepared.artifact.relative_path == "install.state");
    SFH_REQUIRE(prepared.artifact.destination ==
                sfh::installer::GenerationDestination::backup_root);
    SFH_REQUIRE(std::filesystem::path(prepared.artifact.staged_path).parent_path() ==
                fixture.game.root());
    SFH_REQUIRE(read_binary(fixture.game.root() / L"backup" / L"install.state") ==
                old_state_bytes);
    artifacts.push_back(prepared.artifact);
    SFH_REQUIRE(sfh::installer::commit_installation_generation(
        fixture.paths.game_root, artifacts).ok);
    SFH_REQUIRE(sfh::installer::inspect_installation(fixture.paths, updated_manifest).status ==
                InstallStatus::installed);
    const auto state = sfh::installer::load_install_state(fixture.paths.backup_root);
    SFH_REQUIRE(state.ok);
    SFH_REQUIRE(state.state.generation == old_state.state.generation + 1);
    SFH_REQUIRE(state.state.operation == "repair");
    for (std::size_t index = 0; index < updated_manifest.obbs.size(); ++index) {
        SFH_REQUIRE(state.state.installed[index].hash == artifacts[index].output_sha256);
    }
}

SFH_TEST(install_transaction_rejects_prepared_state_when_destination_changes) {
    Fixture fixture;
    SFH_REQUIRE(sfh::installer::run_install_transaction(
        fixture.paths, fixture.manifest, nullptr, nullptr).ok);
    const auto old_obb = read_binary(fixture.game.root() / L"common.obb");
    auto updated_manifest = update_package_payloads(fixture, "-cas");
    auto artifacts = stage_updated_obbs(fixture, updated_manifest, "-cas");
    const auto prepared = sfh::installer::prepare_committed_install_state_artifact(
        fixture.paths, updated_manifest, artifacts);
    SFH_REQUIRE(prepared.ok);
    SFH_REQUIRE(prepared.artifact.destination_precondition.kind ==
                sfh::installer::GenerationDestinationPrecondition::exists);

    auto concurrent_state = sfh::installer::load_install_state(fixture.paths.backup_root);
    SFH_REQUIRE(concurrent_state.ok);
    ++concurrent_state.state.generation;
    concurrent_state.state.operation = "repair";
    std::wstring error;
    SFH_REQUIRE(sfh::installer::write_install_state_atomic(
        fixture.paths.backup_root, concurrent_state.state, error));
    const auto concurrent_state_bytes = read_binary(
        fixture.game.root() / L"backup" / L"install.state");

    artifacts.push_back(prepared.artifact);
    SFH_REQUIRE(!sfh::installer::commit_installation_generation(
        fixture.paths.game_root, artifacts).ok);
    SFH_REQUIRE(read_binary(fixture.game.root() / L"common.obb") == old_obb);
    SFH_REQUIRE(read_binary(fixture.game.root() / L"backup" / L"install.state") ==
                concurrent_state_bytes);
    SFH_REQUIRE(!std::filesystem::exists(
        fixture.game.root() / L".installation-generation.journal"));
}

SFH_TEST(install_transaction_prepared_state_rolls_back_with_interrupted_obb_generation) {
    for (const std::wstring checkpoint : {L"before:install.state", L"after:install.state"}) {
        Fixture fixture;
        SFH_REQUIRE(sfh::installer::run_install_transaction(
            fixture.paths, fixture.manifest, nullptr, nullptr).ok);
        const auto old_obb = read_binary(fixture.game.root() / L"common.obb");
        const auto old_state = read_binary(fixture.game.root() / L"backup" / L"install.state");
        std::vector<std::pair<std::filesystem::path, std::vector<std::byte>>> old_payloads;
        for (const auto& obb : fixture.manifest.obbs) {
            for (const auto& replacement : obb.replacements) {
                const auto path = fixture.game.resource() /
                    std::filesystem::path(replacement.payload.relative_path);
                old_payloads.emplace_back(path, read_binary(path));
            }
        }
        auto updated_manifest = update_package_payloads(fixture, "-rollback");
        auto artifacts = stage_updated_obbs(fixture, updated_manifest, "-rollback");
        const auto prepared = sfh::installer::prepare_committed_install_state_artifact(
            fixture.paths, updated_manifest, artifacts);
        SFH_REQUIRE(prepared.ok);
        artifacts.push_back(prepared.artifact);
        GenerationFailurePoint failure{checkpoint};

        SFH_REQUIRE(!sfh::installer::commit_installation_generation(
            fixture.paths.game_root, artifacts, fail_generation_checkpoint, &failure).ok);
        SFH_REQUIRE(sfh::installer::recover_installation_generation(
            fixture.paths.game_root).ok);
        SFH_REQUIRE(read_binary(fixture.game.root() / L"common.obb") == old_obb);
        SFH_REQUIRE(read_binary(fixture.game.root() / L"backup" / L"install.state") ==
                    old_state);
        for (const auto& [path, bytes] : old_payloads) write_binary(path, bytes);
        SFH_REQUIRE(sfh::installer::inspect_installation(fixture.paths, fixture.manifest).status ==
                    InstallStatus::installed);
    }
}

SFH_TEST(install_transaction_prepare_state_rejects_duplicate_and_unknown_obb_artifacts) {
    Fixture fixture;
    SFH_REQUIRE(sfh::installer::run_install_transaction(
        fixture.paths, fixture.manifest, nullptr, nullptr).ok);
    auto updated_manifest = update_package_payloads(fixture, "-invalid");
    auto artifacts = stage_updated_obbs(fixture, updated_manifest, "-invalid");
    artifacts.push_back(artifacts.front());
    SFH_REQUIRE(!sfh::installer::prepare_committed_install_state_artifact(
        fixture.paths, updated_manifest, artifacts).ok);
    artifacts.pop_back();
    artifacts.front().relative_path = "unknown.obb";
    SFH_REQUIRE(!sfh::installer::prepare_committed_install_state_artifact(
        fixture.paths, updated_manifest, artifacts).ok);
}

SFH_TEST(install_transaction_refresh_migrates_verified_package_identity) {
    Fixture fixture;
    SFH_REQUIRE(sfh::installer::run_install_transaction(
        fixture.paths, fixture.manifest, nullptr, nullptr).ok);
    const auto old_state = sfh::installer::load_install_state(fixture.paths.backup_root);
    SFH_REQUIRE(old_state.ok);

    auto updated_manifest = fixture.manifest;
    const std::array<std::string, 2> updated_payloads{"updated-a", "updated-b"};
    for (std::size_t index = 0; index < updated_manifest.obbs.size(); ++index) {
        const auto bytes = std::vector<std::byte>(
            reinterpret_cast<const std::byte*>(updated_payloads[index].data()),
            reinterpret_cast<const std::byte*>(updated_payloads[index].data() +
                                               updated_payloads[index].size()));
        auto& replacement = updated_manifest.obbs[index].replacements.front();
        write_binary(fixture.game.resource() /
                         std::filesystem::path(replacement.payload.relative_path), bytes);
        replacement.payload = describe(replacement.payload.relative_path, bytes);
        replacement.decoded_size = static_cast<std::uint32_t>(bytes.size());
        replacement.decoded_hash = replacement.payload.hash;
        write_binary(
            fixture.game.root() /
                std::filesystem::path(updated_manifest.obbs[index].original.relative_path),
            make_obb(replacement.entry_name, updated_payloads[index]));
    }

    const auto refreshed = sfh::installer::refresh_committed_obb_identity(
        fixture.paths, updated_manifest);
    SFH_REQUIRE(refreshed.ok);
    SFH_REQUIRE(sfh::installer::inspect_installation(fixture.paths, updated_manifest).status ==
                InstallStatus::installed);
    const auto updated_state = sfh::installer::load_install_state(fixture.paths.backup_root);
    SFH_REQUIRE(updated_state.ok);
    SFH_REQUIRE(updated_state.state.active_manifest_sha256 !=
                old_state.state.active_manifest_sha256);
    SFH_REQUIRE(updated_state.state.payload_tree_sha256 !=
                old_state.state.payload_tree_sha256);
    require_root_backup_matches_originals(fixture);

    Fixture backup_tamper;
    SFH_REQUIRE(sfh::installer::run_install_transaction(
        backup_tamper.paths, backup_tamper.manifest, nullptr, nullptr).ok);
    write_bytes(backup_tamper.game.root() / L"backup" / L"common.obb", "tamper");
    SFH_REQUIRE(!sfh::installer::refresh_committed_obb_identity(
        backup_tamper.paths, backup_tamper.manifest).ok);

    Fixture layout_tamper;
    SFH_REQUIRE(sfh::installer::run_install_transaction(
        layout_tamper.paths, layout_tamper.manifest, nullptr, nullptr).ok);
    write_bytes(layout_tamper.game.root() / L"common.obb", "tamper");
    SFH_REQUIRE(!sfh::installer::refresh_committed_obb_identity(
        layout_tamper.paths, layout_tamper.manifest).ok);
}

SFH_TEST(install_transaction_upgrade_migrates_original_and_recoverable_v2_states) {
    {
        Fixture fixture;
        SFH_REQUIRE(sfh::installer::select_language_profile(
            fixture.paths, fixture.manifest, "zh-CN", nullptr, nullptr).ok);
        SFH_REQUIRE(sfh::installer::select_language_profile(
            fixture.paths, fixture.manifest, "original", nullptr, nullptr).ok);
        const auto old_state = sfh::installer::load_install_state(fixture.paths.backup_root);
        SFH_REQUIRE(old_state.ok);
        auto updated_manifest = update_package_payloads(fixture, "-original");

        const auto selected = sfh::installer::select_language_profile(
            fixture.paths, updated_manifest, "original", nullptr, nullptr);

        SFH_REQUIRE(selected.ok);
        SFH_REQUIRE(selected.final_status == InstallStatus::installed);
        const auto migrated = sfh::installer::load_install_state(fixture.paths.backup_root);
        SFH_REQUIRE(migrated.ok);
        SFH_REQUIRE(migrated.state.generation == old_state.state.generation + 1);
        SFH_REQUIRE(migrated.state.active_manifest_sha256 !=
                    old_state.state.active_manifest_sha256);
        SFH_REQUIRE(migrated.state.payload_tree_sha256 != old_state.state.payload_tree_sha256);
        require_root_backup_matches_originals(fixture);
    }

    {
        Fixture fixture;
        SFH_REQUIRE(sfh::installer::select_language_profile(
            fixture.paths, fixture.manifest, "zh-CN", nullptr, nullptr).ok);
        auto updated_manifest = update_package_payloads(fixture, "-switch-old-zh");

        const auto selected = sfh::installer::select_language_profile(
            fixture.paths, updated_manifest, "original", nullptr, nullptr);

        SFH_REQUIRE(selected.ok);
        SFH_REQUIRE(selected.final_status == InstallStatus::installed);
        const auto state = sfh::installer::load_install_state(fixture.paths.backup_root);
        SFH_REQUIRE(state.ok);
        SFH_REQUIRE(state.state.active_profile == "original");
        SFH_REQUIRE(read_binary(fixture.game.root() / L"common.obb") == fixture.original_obbs[0]);
        SFH_REQUIRE(read_binary(fixture.game.root() / L"s1.obb") == fixture.original_obbs[1]);
        require_root_backup_matches_originals(fixture);
    }

    {
        Fixture fixture;
        SFH_REQUIRE(sfh::installer::select_language_profile(
            fixture.paths, fixture.manifest, "zh-CN", nullptr, nullptr).ok);
        auto updated_manifest = update_package_payloads(fixture, "-uninstall-old-zh");

        const auto uninstalled = sfh::installer::uninstall_localization(
            fixture.paths, updated_manifest, nullptr, nullptr);

        SFH_REQUIRE(uninstalled.ok);
        SFH_REQUIRE(uninstalled.final_status == InstallStatus::vanilla);
        SFH_REQUIRE(fixture.is_vanilla());
    }

    {
        Fixture fixture;
        SFH_REQUIRE(sfh::installer::select_language_profile(
            fixture.paths, fixture.manifest, "zh-CN", nullptr, nullptr).ok);
        write_binary(fixture.game.root() / L"Sorcery!.exe", fixture.original_game);
        write_bytes(fixture.game.root() / L"installer.exe", "new-proxy");
        auto updated_manifest = update_package_payloads(fixture, "-steam-zh", true);

        const auto refreshed = sfh::installer::refresh_committed_obb_identity(
            fixture.paths, updated_manifest);

        SFH_REQUIRE(refreshed.ok);
        SFH_REQUIRE(sfh::installer::inspect_installation(fixture.paths, updated_manifest).status ==
                    InstallStatus::steam_restored);
        const auto repaired = sfh::installer::repair_installation(
            fixture.paths, updated_manifest, nullptr, nullptr);
        SFH_REQUIRE(repaired.ok);
        SFH_REQUIRE(repaired.final_status == InstallStatus::installed);
        require_root_backup_matches_originals(fixture);
    }

    {
        Fixture fixture;
        SFH_REQUIRE(sfh::installer::select_language_profile(
            fixture.paths, fixture.manifest, "zh-CN", nullptr, nullptr).ok);
        SFH_REQUIRE(sfh::installer::select_language_profile(
            fixture.paths, fixture.manifest, "original", nullptr, nullptr).ok);
        write_binary(fixture.game.root() / L"Sorcery!.exe", fixture.original_game);
        write_bytes(fixture.game.root() / L"installer.exe", "new-proxy");
        auto updated_manifest = update_package_payloads(fixture, "-steam-original");

        const auto repaired = sfh::installer::repair_installation(
            fixture.paths, updated_manifest, nullptr, nullptr);

        SFH_REQUIRE(repaired.ok);
        SFH_REQUIRE(repaired.final_status == InstallStatus::installed);
        const auto state = sfh::installer::load_install_state(fixture.paths.backup_root);
        SFH_REQUIRE(state.ok);
        SFH_REQUIRE(state.state.active_profile == "original");
        require_root_backup_matches_originals(fixture);
    }

    {
        Fixture fixture;
        FailurePoint interruption{1, 0};
        SFH_REQUIRE(!sfh::installer::run_install_transaction(
            fixture.paths, fixture.manifest, fail_at_checkpoint, &interruption).ok);
        SFH_REQUIRE(sfh::installer::inspect_installation(fixture.paths, fixture.manifest).status ==
                    InstallStatus::recoverable);
        auto updated_manifest = update_package_payloads(fixture, "-install-recovery");

        const auto recovered = sfh::installer::recover_installation(
            fixture.paths, updated_manifest);

        SFH_REQUIRE(recovered.ok);
        SFH_REQUIRE(recovered.final_status == InstallStatus::vanilla);
        SFH_REQUIRE(fixture.is_vanilla());
    }

    {
        Fixture fixture;
        SFH_REQUIRE(sfh::installer::select_language_profile(
            fixture.paths, fixture.manifest, "zh-CN", nullptr, nullptr).ok);
        FailurePoint interruption{0, 0};
        SFH_REQUIRE(!sfh::installer::select_language_profile(
            fixture.paths, fixture.manifest, "original", fail_at_checkpoint, &interruption).ok);
        SFH_REQUIRE(sfh::installer::inspect_installation(fixture.paths, fixture.manifest).status ==
                    InstallStatus::recoverable);
        auto updated_manifest = update_package_payloads(fixture, "-switch-recovery");

        const auto recovered = sfh::installer::recover_installation(
            fixture.paths, updated_manifest);

        SFH_REQUIRE(recovered.ok);
        SFH_REQUIRE(recovered.final_status == InstallStatus::installed);
        SFH_REQUIRE(read_binary(fixture.game.root() / L"common.obb") == fixture.original_obbs[0]);
        SFH_REQUIRE(read_binary(fixture.game.root() / L"s1.obb") == fixture.original_obbs[1]);
        const auto state = sfh::installer::load_install_state(fixture.paths.backup_root);
        SFH_REQUIRE(state.ok);
        SFH_REQUIRE(state.state.active_profile == "original");
        require_root_backup_matches_originals(fixture);
    }
}

SFH_TEST(install_transaction_fails_closed_when_v2_identity_is_tampered) {
    Fixture fixture;
    SFH_REQUIRE(sfh::installer::run_install_transaction(
        fixture.paths, fixture.manifest, nullptr, nullptr).ok);
    const auto state_path = fixture.game.root() / L"backup" / L"install.state";
    const auto raw = read_binary(state_path);
    std::string state(reinterpret_cast<const char*>(raw.data()), raw.size());
    const auto marker = state.find("active_manifest_sha256\t");
    SFH_REQUIRE(marker != std::string::npos);
    const std::size_t hash_offset = marker + std::string("active_manifest_sha256\t").size();
    SFH_REQUIRE(hash_offset < state.size());
    state[hash_offset] = state[hash_offset] == 'A' ? 'B' : 'A';
    write_bytes(state_path, state);

    const auto inspection = sfh::installer::inspect_installation(fixture.paths, fixture.manifest);

    SFH_REQUIRE(inspection.status == InstallStatus::invalid);
    SFH_REQUIRE(!inspection.error.empty());
    require_root_backup_matches_originals(fixture);
}

SFH_TEST(install_transaction_named_mutex_holder_process) {
    std::wstring root;
    std::wstring ready_name;
    std::wstring release_name;
    if (!environment_value(L"SFH_INSTALL_MUTEX_ROOT", root)) return;
    SFH_REQUIRE(environment_value(L"SFH_INSTALL_MUTEX_READY", ready_name));
    SFH_REQUIRE(environment_value(L"SFH_INSTALL_MUTEX_RELEASE", release_name));
    const HANDLE ready = OpenEventW(EVENT_MODIFY_STATE, FALSE, ready_name.c_str());
    const HANDLE release = OpenEventW(SYNCHRONIZE, FALSE, release_name.c_str());
    SFH_REQUIRE(ready != nullptr);
    SFH_REQUIRE(release != nullptr);
    MutexHoldContext hold{ready, release, false};
    const auto root_path = std::filesystem::path(root);
    const auto result = sfh::installer::run_install_transaction(
        fixture_paths_for_root(root_path), manifest_for_existing_fixture(root_path),
        hold_install_mutex_at_first_checkpoint, &hold);
    CloseHandle(release);
    CloseHandle(ready);
    SFH_REQUIRE(result.ok);
}

SFH_TEST(install_transaction_named_mutex_contender_process) {
    std::wstring root;
    if (!environment_value(L"SFH_INSTALL_MUTEX_ROOT", root)) return;
    const auto root_path = std::filesystem::path(root);
    const auto result = sfh::installer::run_install_transaction(
        fixture_paths_for_root(root_path), manifest_for_existing_fixture(root_path), nullptr, nullptr);
    SFH_REQUIRE(result.ok);
}

SFH_TEST(install_transaction_named_mutex_serializes_two_processes) {
    Fixture fixture;
    const auto suffix = std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64());
    const std::wstring ready_name = L"Local\\sfh-install-mutex-ready-" + suffix;
    const std::wstring release_name = L"Local\\sfh-install-mutex-release-" + suffix;
    const HANDLE ready = CreateEventW(nullptr, TRUE, FALSE, ready_name.c_str());
    const HANDLE release = CreateEventW(nullptr, TRUE, FALSE, release_name.c_str());
    SFH_REQUIRE(ready != nullptr);
    SFH_REQUIRE(release != nullptr);
    SFH_REQUIRE(SetEnvironmentVariableW(L"SFH_INSTALL_MUTEX_ROOT", fixture.game.root().c_str()) != FALSE);
    SFH_REQUIRE(SetEnvironmentVariableW(L"SFH_INSTALL_MUTEX_READY", ready_name.c_str()) != FALSE);
    SFH_REQUIRE(SetEnvironmentVariableW(L"SFH_INSTALL_MUTEX_RELEASE", release_name.c_str()) != FALSE);

    ChildProcess holder;
    ChildProcess contender;
    SFH_REQUIRE(holder.start(L"install_transaction_named_mutex_holder_process"));
    SFH_REQUIRE(WaitForSingleObject(ready, 10'000) == WAIT_OBJECT_0);
    SFH_REQUIRE(contender.start(L"install_transaction_named_mutex_contender_process"));
    SFH_REQUIRE(contender.wait(300) == WAIT_TIMEOUT);
    SFH_REQUIRE(SetEvent(release) != FALSE);
    SFH_REQUIRE(holder.wait(20'000) == WAIT_OBJECT_0);
    SFH_REQUIRE(contender.wait(20'000) == WAIT_OBJECT_0);
    SFH_REQUIRE(holder.exit_code() == 0);
    SFH_REQUIRE(contender.exit_code() == 0);
    SFH_REQUIRE(SetEnvironmentVariableW(L"SFH_INSTALL_MUTEX_ROOT", nullptr) != FALSE);
    SFH_REQUIRE(SetEnvironmentVariableW(L"SFH_INSTALL_MUTEX_READY", nullptr) != FALSE);
    SFH_REQUIRE(SetEnvironmentVariableW(L"SFH_INSTALL_MUTEX_RELEASE", nullptr) != FALSE);
    CloseHandle(release);
    CloseHandle(ready);

    SFH_REQUIRE(sfh::installer::inspect_installation(fixture.paths, fixture.manifest).status ==
                InstallStatus::installed);
    require_root_backup_matches_originals(fixture);
}

SFH_TEST(install_transaction_recovers_each_new_generation_artifact_checkpoint_idempotently) {
    for (const std::wstring checkpoint : {
             L"before:runtime-layouts.json", L"after:runtime-layouts.json",
             L"before:installation-generation.lock.json",
             L"after:installation-generation.lock.json"}) {
        TemporaryGame game;
        write_bytes(game.root() / L"common.obb", "old-obb");
        write_bytes(game.root() / L"runtime-layouts.json", "old-layouts");
        write_bytes(game.root() / L"installation-generation.lock.json", "old-lock");
        const auto old_obb = read_binary(game.root() / L"common.obb");
        const auto old_layouts = read_binary(game.root() / L"runtime-layouts.json");
        const auto old_lock = read_binary(game.root() / L"installation-generation.lock.json");
        const auto staged_obb = game.root() / L".common.obb.staged";
        const auto staged_layouts = game.root() / L".runtime-layouts.staged";
        const auto staged_lock = game.root() / L".generation-lock.staged";
        write_bytes(staged_obb, "new-obb");
        write_bytes(staged_layouts, "new-layouts");
        write_bytes(staged_lock, "new-lock");
        const std::vector<GenerationArtifact> artifacts{
            {"common.obb", staged_obb.wstring(),
             describe("common.obb", read_binary(staged_obb)).hash},
            {"runtime-layouts.json", staged_layouts.wstring(),
             describe("runtime-layouts.json", read_binary(staged_layouts)).hash},
            {"installation-generation.lock.json", staged_lock.wstring(),
             describe("installation-generation.lock.json", read_binary(staged_lock)).hash},
        };
        GenerationFailurePoint failure{checkpoint};

        const auto interrupted = sfh::installer::commit_installation_generation(
            game.root().wstring(), artifacts, fail_generation_checkpoint, &failure);
        SFH_REQUIRE(!interrupted.ok);
        SFH_REQUIRE(sfh::installer::recover_installation_generation(game.root().wstring()).ok);
        SFH_REQUIRE(read_binary(game.root() / L"common.obb") == old_obb);
        SFH_REQUIRE(read_binary(game.root() / L"runtime-layouts.json") == old_layouts);
        SFH_REQUIRE(read_binary(game.root() / L"installation-generation.lock.json") == old_lock);
        SFH_REQUIRE(sfh::installer::recover_installation_generation(game.root().wstring()).ok);
    }

    TemporaryGame game;
    write_bytes(game.root() / L"common.obb", "old-obb");
    write_bytes(game.root() / L"runtime-layouts.json", "old-layouts");
    write_bytes(game.root() / L"installation-generation.lock.json", "old-lock");
    const auto staged_obb = game.root() / L".common.obb.staged";
    const auto staged_layouts = game.root() / L".runtime-layouts.staged";
    const auto staged_lock = game.root() / L".generation-lock.staged";
    write_bytes(staged_obb, "new-obb");
    write_bytes(staged_layouts, "new-layouts");
    write_bytes(staged_lock, "new-lock");
    const auto expected_obb = read_binary(staged_obb);
    const auto expected_layouts = read_binary(staged_layouts);
    const auto expected_lock = read_binary(staged_lock);
    const std::vector<GenerationArtifact> artifacts{
        {"common.obb", staged_obb.wstring(),
         describe("common.obb", expected_obb).hash},
        {"runtime-layouts.json", staged_layouts.wstring(),
         describe("runtime-layouts.json", expected_layouts).hash},
        {"installation-generation.lock.json", staged_lock.wstring(),
         describe("installation-generation.lock.json", expected_lock).hash},
    };
    SFH_REQUIRE(sfh::installer::commit_installation_generation(
        game.root().wstring(), artifacts).ok);
    SFH_REQUIRE(read_binary(game.root() / L"common.obb") == expected_obb);
    SFH_REQUIRE(read_binary(game.root() / L"runtime-layouts.json") == expected_layouts);
    SFH_REQUIRE(read_binary(game.root() / L"installation-generation.lock.json") == expected_lock);
    SFH_REQUIRE(!std::filesystem::exists(game.root() / L".installation-generation.journal"));
}

SFH_TEST(install_transaction_preserves_absent_destination_created_after_journal_publish) {
    TemporaryGame game;
    const auto existing = game.root() / L"common.obb";
    const auto config = game.resource() / L"startup-language.ini";
    const auto staged_existing = game.root() / L".common.staged";
    const auto staged_config = game.root() / L".config.staged";
    write_bytes(existing, "old-obb");
    write_bytes(staged_existing, "new-obb");
    write_bytes(staged_config, "packaged-default");
    const auto old_existing = read_binary(existing);
    GenerationArtifact config_artifact{
        "startup-language.ini", staged_config.wstring(),
        describe("startup-language.ini", read_binary(staged_config)).hash,
        sfh::installer::GenerationDestination::resource_root};
    config_artifact.destination_precondition.kind =
        sfh::installer::GenerationDestinationPrecondition::absent;
    const std::vector<GenerationArtifact> artifacts{
        {"common.obb", staged_existing.wstring(),
         describe("common.obb", read_binary(staged_existing)).hash},
        config_artifact,
    };
    GenerationExternalCreate create{L"before:startup-language.ini", config,
                                    "externally-created-config", true};

    const auto committed = sfh::installer::commit_installation_generation(
        game.root().wstring(), artifacts, create_external_file_at_generation_checkpoint, &create);
    SFH_REQUIRE(!committed.ok);
    SFH_REQUIRE(sfh::installer::recover_installation_generation(game.root().wstring()).ok);

    SFH_REQUIRE(read_binary(existing) == old_existing);
    SFH_REQUIRE(read_binary(config) == std::vector<std::byte>(
        reinterpret_cast<const std::byte*>(create.contents.data()),
        reinterpret_cast<const std::byte*>(create.contents.data() + create.contents.size())));
    SFH_REQUIRE(!std::filesystem::exists(game.root() / L".installation-generation.journal"));
    SFH_REQUIRE(!std::filesystem::exists(game.root() / L"backup"));
}

SFH_TEST(install_transaction_removes_owned_absent_destination_after_later_checkpoint_failure) {
    TemporaryGame game;
    const auto config = game.resource() / L"startup-language.ini";
    const auto existing = game.root() / L"common.obb";
    const auto staged_config = game.root() / L".config.staged";
    const auto staged_existing = game.root() / L".common.staged";
    write_bytes(existing, "old-obb");
    write_bytes(staged_config, "packaged-default");
    write_bytes(staged_existing, "new-obb");
    const auto old_existing = read_binary(existing);
    GenerationArtifact config_artifact{
        "startup-language.ini", staged_config.wstring(),
        describe("startup-language.ini", read_binary(staged_config)).hash,
        sfh::installer::GenerationDestination::resource_root};
    config_artifact.destination_precondition.kind =
        sfh::installer::GenerationDestinationPrecondition::absent;
    const std::vector<GenerationArtifact> artifacts{
        config_artifact,
        {"common.obb", staged_existing.wstring(),
         describe("common.obb", read_binary(staged_existing)).hash},
    };
    GenerationFailurePoint failure{L"before:common.obb"};

    const auto committed = sfh::installer::commit_installation_generation(
        game.root().wstring(), artifacts, fail_generation_checkpoint, &failure);
    SFH_REQUIRE(!committed.ok);
    SFH_REQUIRE(std::filesystem::is_regular_file(config));
    SFH_REQUIRE(sfh::installer::recover_installation_generation(game.root().wstring()).ok);

    SFH_REQUIRE(!std::filesystem::exists(config));
    SFH_REQUIRE(read_binary(existing) == old_existing);
    SFH_REQUIRE(!std::filesystem::exists(game.root() / L".installation-generation.journal"));
}

SFH_TEST(install_transaction_rejects_generation_journal_destination_names_before_mutation) {
    for (const std::string_view reserved : {
             ".installation-generation.journal",
             ".installation-generation.journal.tmp"}) {
        TemporaryGame game;
        const auto staged = game.root() / L".payload.staged";
        write_bytes(staged, "payload");
        const std::vector<GenerationArtifact> artifacts{
            {std::string(reserved), staged.wstring(),
             describe("payload", read_binary(staged)).hash},
        };

        const auto result = sfh::installer::commit_installation_generation(
            game.root().wstring(), artifacts);

        SFH_REQUIRE(!result.ok);
        SFH_REQUIRE(std::filesystem::is_regular_file(staged));
        SFH_REQUIRE(!std::filesystem::exists(
            game.root() / L".installation-generation.journal"));
        SFH_REQUIRE(!std::filesystem::exists(
            game.root() / L".installation-generation.journal.tmp"));
    }
}

SFH_TEST(install_transaction_rejects_generation_digest_mismatch_before_swap) {
    TemporaryGame game;
    write_bytes(game.root() / L"runtime-layouts.json", "old-layouts");
    write_bytes(game.root() / L"installation-generation.lock.json", "old-lock");
    const auto old_layouts = read_binary(game.root() / L"runtime-layouts.json");
    const auto old_lock = read_binary(game.root() / L"installation-generation.lock.json");
    const auto staged_layouts = game.root() / L".runtime-layouts.staged";
    const auto staged_lock = game.root() / L".generation-lock.staged";
    write_bytes(staged_layouts, "new-layouts");
    write_bytes(staged_lock, "new-lock");
    const std::vector<GenerationArtifact> artifacts{
        {"runtime-layouts.json", staged_layouts.wstring(),
         describe("runtime-layouts.json", read_binary(staged_layouts)).hash},
        {"installation-generation.lock.json", staged_lock.wstring(), Sha256{}},
    };

    const auto result = sfh::installer::commit_installation_generation(
        game.root().wstring(), artifacts);

    SFH_REQUIRE(!result.ok);
    SFH_REQUIRE(read_binary(game.root() / L"runtime-layouts.json") == old_layouts);
    SFH_REQUIRE(read_binary(game.root() / L"installation-generation.lock.json") == old_lock);
    SFH_REQUIRE(!std::filesystem::exists(game.root() / L".installation-generation.journal"));
}

SFH_TEST(install_transaction_publishes_generation_into_absent_destination) {
    TemporaryGame game;
    const auto staged = game.root() / L".common.obb.unified-staged";
    write_bytes(staged, "unified-new");
    const auto expected = read_binary(staged);
    const std::vector<GenerationArtifact> artifacts{{
        "common.obb", staged.wstring(), describe("common.obb", expected).hash,
    }};

    const auto result = sfh::installer::commit_installation_generation(
        game.root().wstring(), artifacts);

    SFH_REQUIRE(result.ok);
    SFH_REQUIRE(read_binary(game.root() / L"common.obb") == expected);
    SFH_REQUIRE(!std::filesystem::exists(game.root() / L".installation-generation.journal"));
}

SFH_TEST(install_transaction_top_level_install_retires_committed_generation_journal_idempotently) {
    Fixture fixture;
    SFH_REQUIRE(sfh::installer::run_install_transaction(
        fixture.paths, fixture.manifest, nullptr, nullptr).ok);
    const auto destination = fixture.game.root() / L"common.obb";
    const auto staged = fixture.game.root() / L".committed-common.staged";
    const auto rollback = fixture.game.root() / L".committed-common.rollback";
    write_bytes(staged, "stale-staged");
    write_bytes(rollback, "stale-rollback");
    write_generation_journal(fixture.game.root(), "committed", 1, "common.obb",
                             ".committed-common.staged", ".committed-common.rollback", true,
                             describe("common.obb", read_binary(destination)).hash);

    const auto recovered = sfh::installer::run_install_transaction(
        fixture.paths, fixture.manifest, nullptr, nullptr);
    const auto repeated = sfh::installer::run_install_transaction(
        fixture.paths, fixture.manifest, nullptr, nullptr);

    SFH_REQUIRE(recovered.ok);
    SFH_REQUIRE(repeated.ok);
    SFH_REQUIRE(!std::filesystem::exists(
        fixture.game.root() / L".installation-generation.journal"));
    SFH_REQUIRE(!std::filesystem::exists(staged));
    SFH_REQUIRE(!std::filesystem::exists(rollback));
}

SFH_TEST(install_transaction_generation_allows_nested_paths_only_in_resource_scope) {
    TemporaryGame game;
    const auto staged = game.root() / L".config.staged";
    write_bytes(staged, "config");
    const auto expected = read_binary(staged);
    const auto hash = describe("config", expected).hash;
    const std::vector<GenerationArtifact> unscoped{{"mods/config.ini", staged.wstring(), hash}};
    SFH_REQUIRE(!sfh::installer::commit_installation_generation(game.root().wstring(), unscoped).ok);
    SFH_REQUIRE(std::filesystem::is_regular_file(staged));

    const std::vector<GenerationArtifact> scoped{{"mods/config.ini", staged.wstring(), hash,
                                                   sfh::installer::GenerationDestination::resource_root}};
    SFH_REQUIRE(sfh::installer::commit_installation_generation(game.root().wstring(), scoped).ok);
    SFH_REQUIRE(read_binary(game.resource() / L"mods" / L"config.ini") == expected);
}

SFH_TEST(install_transaction_main_ini_materialization_is_idempotent) {
    TemporaryGame game;
    const InstallPaths paths{game.root().wstring(), {}, game.resource().wstring(), {}};
    const auto main = game.resource() / L"mods/SorceryFontHook.ini";
    const auto defaults = game.resource() / L"defaults/mods/SorceryFontHook.ini";
    SFH_REQUIRE(sfh::installer::ensure_user_config_materialized(paths).ok);
    SFH_REQUIRE(!std::filesystem::exists(main.parent_path()));
    SFH_REQUIRE(std::filesystem::create_directories(defaults));
    SFH_REQUIRE(sfh::installer::ensure_user_config_materialized(paths).ok);
    SFH_REQUIRE(!std::filesystem::exists(main.parent_path()));
    SFH_REQUIRE(std::filesystem::remove(defaults));

    write_bytes(defaults, "[general]\nfont_scale=1.15\n[language]\nprofile=zh-CN\n");
    const auto expected = read_binary(defaults);
    SFH_REQUIRE(sfh::installer::ensure_user_config_materialized(paths).ok);
    SFH_REQUIRE(read_binary(main) == expected);

    write_bytes(main, "[general]\nfont_scale=1.65\n[language]\nprofile=original\n");
    const auto customized = read_binary(main);
    SFH_REQUIRE(sfh::installer::ensure_user_config_materialized(paths).ok);
    SFH_REQUIRE(read_binary(main) == customized && read_binary(defaults) == expected);
    SFH_REQUIRE(!std::filesystem::exists(game.root() / L".installation-generation.journal"));
}

SFH_TEST(install_transaction_main_ini_imports_legacy_without_overwriting_main_values) {
    Fixture fixture;
    const auto main = fixture.game.resource() / L"mods/SorceryFontHook.ini";
    write_bytes(main, "[general]\nfont_scale=1.2\nmap_label_scale = 1.7\n[language]\nprofile=original\n");
    write_bytes(fixture.game.resource() / L"startup-language.ini", "[language]\nprofile=zh-CN\n");
    const auto legacy = fixture.game.resource() / L"dev/punctuation-rules.ini";
    write_bytes(legacy, "[settings]\nenabled=off\n[replace]\n,,=,\n");
    write_bytes(fixture.game.resource() / L"defaults/mods/SorceryFontHook.ini",
        "[general]\nfont_scale=1.0\nmap_label_scale=1.0\n[language]\nprofile=zh-CN\n"
        "[punctuation]\nenabled=on\n[punctuation_replace]\n!!=!\n");
    const auto original = read_binary(main);
    SFH_REQUIRE(sfh::installer::ensure_user_config_materialized(fixture.paths).ok);
    const auto bytes = read_binary(main);
    const std::string merged(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    SFH_REQUIRE(merged.starts_with(std::string(reinterpret_cast<const char*>(original.data()), original.size())));
    SFH_REQUIRE(merged.find("[punctuation]\nenabled=off") != merged.npos);
    SFH_REQUIRE(merged.find("[punctuation_replace]\n,,=,") != merged.npos);
    SFH_REQUIRE(merged.find("map_label_scale=1.0") == merged.npos);
    SFH_REQUIRE(std::filesystem::exists(legacy));
    SFH_REQUIRE(sfh::installer::ensure_user_config_materialized(fixture.paths).ok);
    SFH_REQUIRE(read_binary(main) == bytes);
}

SFH_TEST(install_transaction_main_ini_migration_rejects_concurrent_edits) {
    Fixture fixture;
    const auto main = fixture.game.resource() / L"mods/SorceryFontHook.ini";
    write_bytes(main, "[general]\nfont_scale=1.2\n");
    write_bytes(fixture.game.resource() / L"defaults/mods/SorceryFontHook.ini",
        "[general]\nfont_scale=1.0\n[language]\nprofile=zh-CN\n");
    auto prepared = sfh::installer::prepare_user_config_artifact(fixture.paths);
    SFH_REQUIRE(prepared.ok && prepared.artifact.has_value());
    write_bytes(main, "player-edited-during-prepare");
    const auto expected = read_binary(main);
    SFH_REQUIRE(!sfh::installer::commit_installation_generation(
        fixture.game.root().wstring(), {*prepared.artifact}).ok);
    SFH_REQUIRE(read_binary(main) == expected);
}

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
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <span>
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
        SFH_REQUIRE(std::filesystem::create_directory(resource_));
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

std::string make_overlay(const std::filesystem::path& game_root, std::string_view value);

struct Fixture {
    TemporaryGame game;
    InstallManifest manifest;
    InstallPaths paths;
    std::vector<std::byte> original_game;
    std::array<std::vector<std::byte>, 2> original_obbs;

    Fixture() {
        static const auto game_image = read_binary(current_test_executable());
        original_game = game_image;
        original_obbs[0] = make_obb("text/a.json", "old-a");
        original_obbs[1] = make_obb("text/b.json", "old-b");
        const std::array<std::string, 2> obb_names{"common.obb", "s1.obb"};

        write_binary(game.root() / L"Sorcery!.exe", original_game);
        write_bytes(game.root() / L"installer.exe", "proxy");
        static const auto zlib_image = read_binary(sfh::test::game_directory() / L"zlib1.dll");
        write_binary(game.root() / L"zlib1.dll", zlib_image);
        manifest.release = 7;
        manifest.game = describe("Sorcery!.exe", original_game);
        manifest.zlib = describe("zlib1.dll", read_binary(game.root() / L"zlib1.dll"));
        for (std::size_t index = 0; index != obb_names.size(); ++index) {
            write_binary(game.root() / std::filesystem::path(obb_names[index]), original_obbs[index]);
            InstallObb obb;
            obb.original = describe(obb_names[index], original_obbs[index]);
            manifest.obbs.push_back(obb);
        }
        auto manifest_text = manifest_header(manifest);
        for (const auto& obb : manifest.obbs) manifest_text += "obb\t" + file_record(obb.original) + "\r\n";
        write_bytes(game.resource() / L"localization/install.manifest", manifest_text);
        write_bytes(game.resource() / sfh::installer::locale_overlay_path, make_overlay(game.root(), "test translation"));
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

std::string make_overlay(const std::filesystem::path& game_root, std::string_view value) {
    sfh::installer::ZlibApi zlib;
    std::wstring error;
    SFH_REQUIRE(zlib.load(game_root / L"zlib1.dll", true, error));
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
    const auto baseline = load_install_manifest(fixture.paths.resource_root);
    SFH_REQUIRE(baseline.ok);
    const auto first = fixture.game.root() / L"common.obb";
    const auto second = fixture.game.root() / L"s1.obb";
    const auto first_index = file_index(first), second_index = file_index(second);
    const auto first_stamp = std::filesystem::last_write_time(first);
    const auto second_stamp = std::filesystem::last_write_time(second);
    const auto pak = fixture.game.resource() / locale_overlay_path;
    write_bytes(pak, make_overlay(fixture.game.root(), "new overlay"));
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
    SFH_REQUIRE(sfh::state_reader::read_install_state(fixture.game.resource()).state.active_profile == "original");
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
    const auto one = make_overlay(fixture.game.root(), "first translation");
    const auto two = make_overlay(fixture.game.root(), "second translation");
    constexpr std::string_view version = R"({"version":"locale-two"})";
    const auto first = import(one, {}, false);
    SFH_REQUIRE(!first.ok && first.error.find(L"update.manifest.json") != std::wstring::npos);
    SFH_REQUIRE(!std::filesystem::exists(receipt));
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
    SFH_REQUIRE(!import(one, {}, false).ok);
    SFH_REQUIRE(read_binary(target) == current && read_binary(receipt) == metadata);
    SFH_REQUIRE(run_install_transaction(fixture.paths, fixture.manifest).ok);
    SFH_REQUIRE(std::filesystem::remove(target));
    SFH_REQUIRE(std::filesystem::remove(receipt));
    SFH_REQUIRE(uninstall_localization(fixture.paths, fixture.manifest).ok && fixture.is_vanilla());
}

SFH_TEST(install_transaction_overlay_directory_import_preserves_identical_payload) {
    using namespace sfh::installer;
    Fixture fixture;
    const auto source = fixture.game.root() / L"update-folder";
    const auto target = fixture.game.resource() / locale_overlay_path;
    const auto overlay = make_overlay(fixture.game.root(), "folder translation");
    write_bytes(source / locale_overlay_path, overlay);
    write_bytes(source / L"update.manifest.json", R"({"version":"folder"})");
    const auto result = sfh::launcher::ImportLocalizationPack(fixture.game.root(), source);
    SFH_REQUIRE(result.ok && result.files_imported == 1);
    SFH_REQUIRE(read_binary(target) == read_binary(source / locale_overlay_path));
    const auto id = file_index(target);
    SFH_REQUIRE(sfh::launcher::ImportLocalizationPack(fixture.game.root(), source).ok);
    SFH_REQUIRE(file_index(target) == id);
}

SFH_TEST(install_transaction_overlay_zip_import_with_textures_restores_all_files_on_failure) {
    using namespace sfh::installer;
    Fixture fixture;
    const auto zip = fixture.game.root() / L"SorceryFontHook-LocaleUpdate.zip";
    const auto target = fixture.game.resource() / locale_overlay_path;
    const auto receipt = fixture.game.resource() / locale_update_manifest_path;
    const auto png = fixture.game.resource() / L"mods/textures/zh/banner.png";
    const auto ktx = fixture.game.resource() / L"mods/textures/zh/button.ktx";
    const auto one = make_overlay(fixture.game.root(), "first translation");
    const auto two = make_overlay(fixture.game.root(), "second translation");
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
    const auto first = import(one, R"({"version":"locale-one"})", "first png", "first ktx", false);
    SFH_REQUIRE(first.ok && first.files_imported == 3 && std::filesystem::exists(receipt));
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

    SFH_REQUIRE(!import(one, {}, "third png", "third ktx", false).ok);
    SFH_REQUIRE(read_binary(target) == current && read_binary(receipt) == metadata);
    SFH_REQUIRE(read_binary(png) == current_png && read_binary(ktx) == current_ktx);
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
    if (hold.held || phase != InstallPhase::committing_proxy || path != L"before:Sorcery!.exe") return true;
    hold.held = true;
    if (!SetEvent(hold.ready)) return false;
    return WaitForSingleObject(hold.release, 15'000) == WAIT_OBJECT_0;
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
    const auto journal = fixture.game.resource() / L"install.state";
    const auto prior = read_binary(journal);
    SFH_REQUIRE(inspect_installation_fast(fixture.paths, fixture.manifest).status == InstallStatus::installed);
    SFH_REQUIRE(read_binary(journal) == prior);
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

SFH_TEST(install_transaction_rejects_changed_obb_without_touching_previous_backup) {
    Fixture fixture;
    std::filesystem::create_directory(fixture.game.root() / L"backup");
    write_bytes(fixture.game.root() / L"backup" / L"unrelated.txt", "keep");
    const auto obb = fixture.game.root() / L"common.obb";
    write_bytes(obb, "modified OBB");
    const auto changed = read_binary(obb);
    const auto result = sfh::installer::run_install_transaction(
        fixture.paths, fixture.manifest, nullptr, nullptr);
    SFH_REQUIRE(!result.ok);
    SFH_REQUIRE(!result.error.empty());
    SFH_REQUIRE(read_binary(fixture.game.root() / L"Sorcery!.exe") == fixture.original_game);
    SFH_REQUIRE(read_binary(obb) == changed);
    SFH_REQUIRE(std::filesystem::exists(fixture.game.root() / L"backup" / L"unrelated.txt"));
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
    const bool rejected = !selection.ok && selection.error == L"Sorcery! is running" &&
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
    const auto state_path = fixture.game.resource() / L"install.state";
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

SFH_TEST(install_transaction_recover_refuses_running_game_before_journal_recovery) {
    require_running_game_operation_is_read_only(RunningGameOperation::recover);
}

SFH_TEST(install_transaction_repair_refuses_running_game_before_journal_recovery) {
    require_running_game_operation_is_read_only(RunningGameOperation::repair);
}

SFH_TEST(install_transaction_uninstall_refuses_running_game_before_journal_recovery) {
    require_running_game_operation_is_read_only(RunningGameOperation::uninstall);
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
    const auto paths = fixture_paths_for_root(root_path);
    const auto manifest = sfh::installer::load_install_manifest(paths.resource_root);
    SFH_REQUIRE(manifest.ok);
    const auto result = sfh::installer::run_install_transaction(
        paths, manifest.manifest, hold_install_mutex_at_first_checkpoint, &hold);
    CloseHandle(release);
    CloseHandle(ready);
    SFH_REQUIRE(result.ok);
}

SFH_TEST(install_transaction_named_mutex_contender_process) {
    std::wstring root;
    if (!environment_value(L"SFH_INSTALL_MUTEX_ROOT", root)) return;
    const auto root_path = std::filesystem::path(root);
    const auto paths = fixture_paths_for_root(root_path);
    const auto manifest = sfh::installer::load_install_manifest(paths.resource_root);
    SFH_REQUIRE(manifest.ok);
    const auto result = sfh::installer::run_install_transaction(paths, manifest.manifest);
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
    SFH_REQUIRE(!std::filesystem::exists(fixture.paths.backup_root));
    SFH_REQUIRE(read_binary(fixture.game.root() / L"common.obb") == fixture.original_obbs[0]);
    SFH_REQUIRE(read_binary(fixture.game.root() / L"s1.obb") == fixture.original_obbs[1]);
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
    const auto config = game.resource() / L"SorceryFontHook.ini";
    const auto staged_existing = game.root() / L".common.staged";
    const auto staged_config = game.root() / L".config.staged";
    write_bytes(existing, "old-obb");
    write_bytes(staged_existing, "new-obb");
    write_bytes(staged_config, "packaged-default");
    const auto old_existing = read_binary(existing);
    GenerationArtifact config_artifact{
        "SorceryFontHook.ini", staged_config.wstring(),
        describe("SorceryFontHook.ini", read_binary(staged_config)).hash,
        sfh::installer::GenerationDestination::resource_root};
    config_artifact.destination_precondition.kind =
        sfh::installer::GenerationDestinationPrecondition::absent;
    const std::vector<GenerationArtifact> artifacts{
        {"common.obb", staged_existing.wstring(),
         describe("common.obb", read_binary(staged_existing)).hash},
        config_artifact,
    };
    GenerationExternalCreate create{L"before:SorceryFontHook.ini", config,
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
    const auto config = game.resource() / L"SorceryFontHook.ini";
    const auto existing = game.root() / L"common.obb";
    const auto staged_config = game.root() / L".config.staged";
    const auto staged_existing = game.root() / L".common.staged";
    write_bytes(existing, "old-obb");
    write_bytes(staged_config, "packaged-default");
    write_bytes(staged_existing, "new-obb");
    const auto old_existing = read_binary(existing);
    GenerationArtifact config_artifact{
        "SorceryFontHook.ini", staged_config.wstring(),
        describe("SorceryFontHook.ini", read_binary(staged_config)).hash,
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

SFH_TEST(install_transaction_main_ini_keeps_existing_player_file_byte_for_byte) {
    Fixture fixture;
    const auto main = fixture.game.resource() / L"mods/SorceryFontHook.ini";
    write_bytes(main, "[general]\nfont_scale=1.2\n");
    write_bytes(fixture.game.resource() / L"defaults/mods/SorceryFontHook.ini",
        "[general]\nfont_scale=1.0\nmap_label_scale=1.0\n[language]\nprofile=zh-CN\n"
        "[punctuation]\nenabled=on\n[punctuation_replace]\n!!=!\n");
    const auto original = read_binary(main);
    const auto prepared = sfh::installer::prepare_user_config_artifact(fixture.paths);
    SFH_REQUIRE(prepared.ok && !prepared.artifact.has_value());
    SFH_REQUIRE(sfh::installer::ensure_user_config_materialized(fixture.paths).ok);
    SFH_REQUIRE(read_binary(main) == original);
}

SFH_TEST(install_transaction_main_ini_materialization_preserves_concurrent_player_creation) {
    Fixture fixture;
    const auto main = fixture.game.resource() / L"mods/SorceryFontHook.ini";
    write_bytes(fixture.game.resource() / L"defaults/mods/SorceryFontHook.ini",
        "[general]\nfont_scale=1.0\n[language]\nprofile=zh-CN\n");
    auto prepared = sfh::installer::prepare_user_config_artifact(fixture.paths);
    SFH_REQUIRE(prepared.ok && prepared.artifact.has_value());
    write_bytes(main, "player-created-during-prepare");
    const auto expected = read_binary(main);
    SFH_REQUIRE(!sfh::installer::commit_installation_generation(
        fixture.game.root().wstring(), {*prepared.artifact}).ok);
    SFH_REQUIRE(read_binary(main) == expected);
}

}

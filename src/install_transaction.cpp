#include "sfh/install_transaction.h"

#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#include "sfh/native_archive_io.h"
#include "sfh/install_state_reader.h"
#include "sfh/win32_handle.h"
#include <tlhelp32.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <span>
#include <string>
#include <system_error>
#include <vector>

namespace sfh::state_reader {
installer::StateResult read_install_state_with_identity(const std::filesystem::path& root,
                                                         std::string& file_identity);
}

namespace sfh::installer {
bool write_install_state_with_identity(const std::wstring& backup_root, const InstallState& state,
                                       std::string_view file_identity, std::wstring& error);
namespace {

namespace fs = std::filesystem;

constexpr std::wstring_view original_game_name = L"Sorcery!.original.exe";
constexpr wchar_t install_mutex_name[] = L"Local\\SorceryFontHook.OBB.Install.v2";
constexpr std::string_view original_profile = "original";
constexpr std::string_view zh_cn_profile = "zh-CN";
constexpr std::string_view overlay_base = "overlay";
constexpr std::wstring_view overlay_state_file = L"install.state";
constexpr std::wstring_view generation_journal_name = L".installation-generation.journal";

class InstallMutex {
public:
    InstallMutex() = default;
    ~InstallMutex() noexcept {
        if (owned_) ReleaseMutex(handle_.get());
    }
    InstallMutex(const InstallMutex&) = delete;
    InstallMutex& operator=(const InstallMutex&) = delete;

    bool acquire(std::wstring& error) {
        handle_.reset(CreateMutexW(nullptr, FALSE, install_mutex_name));
        if (!handle_) {
            error = windows_error(L"Create installation mutex");
            return false;
        }
        const DWORD waited = WaitForSingleObject(handle_.get(), INFINITE);
        if (waited != WAIT_OBJECT_0 && waited != WAIT_ABANDONED) {
            error = windows_error(L"Acquire installation mutex");
            return false;
        }
        owned_ = true;
        return true;
    }

private:
    UniqueHandle handle_;
    bool owned_{};
};

InstallResult failed(InstallStatus status, std::wstring error) {
    return {false, false, status, std::move(error)};
}

bool equals_ignore_case(std::wstring_view left, std::wstring_view right) {
    if (left.size() > INT_MAX || right.size() > INT_MAX) return false;
    return CompareStringOrdinal(left.data(), static_cast<int>(left.size()), right.data(),
                                static_cast<int>(right.size()), TRUE) == CSTR_EQUAL;
}

bool safe_component(const fs::path& path, bool directory, std::wstring& error) {
    const DWORD attributes = GetFileAttributesW(path.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES ||
        ((attributes & FILE_ATTRIBUTE_DIRECTORY) != 0) != directory ||
        (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
        error = L"unsafe path: " + path.wstring();
        return false;
    }
    return true;
}

bool absolute_normal(const fs::path& path) {
    return path.is_absolute() && path == path.lexically_normal();
}

bool safe_generation_parent(const fs::path& root, GenerationDestination scope,
                            std::string_view relative, bool create, std::wstring& error);
GenerationTransactionResult recover_generation(const fs::path& root);

bool beneath(const fs::path& child, const fs::path& root) {
    const auto child_text = child.lexically_normal().wstring();
    auto root_text = root.lexically_normal().wstring();
    if (!root_text.empty() && root_text.back() != L'\\') root_text.push_back(L'\\');
    return child_text.size() >= root_text.size() &&
        CompareStringOrdinal(child_text.data(), static_cast<int>(root_text.size()), root_text.data(),
                             static_cast<int>(root_text.size()), TRUE) == CSTR_EQUAL;
}

bool validate_paths(const InstallPaths& paths, std::wstring& error) {
    const fs::path game(paths.game_root);
    const fs::path launcher(paths.launcher_path);
    const fs::path resources(paths.resource_root);
    if (!absolute_normal(game) || !absolute_normal(launcher) || !absolute_normal(resources) ||
        !beneath(launcher, game) ||
        !equals_ignore_case(resources.wstring(), (game / L"SorceryFontHook").wstring())) {
        error = L"installer paths must be absolute and beneath the game directory";
        return false;
    }
    return safe_component(game, true, error) && safe_component(launcher, false, error) &&
        safe_component(resources, true, error);
}

std::string format_hash(const Sha256& hash) {
    return hex_digest(hash, true);
}

bool sha256_text(std::string_view bytes, Sha256& digest) {
    return sha256_bytes(std::as_bytes(std::span(bytes)), digest);
}
bool matches_path(const fs::path& path, const InstallFile& file) {
    const DWORD attributes = GetFileAttributesW(path.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES ||
        (attributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) != 0) return false;
    std::uint64_t size{};
    Sha256 hash{};
    return sha256_file(path, size, hash) && size == file.size && hash == file.hash;
}

bool matches(const fs::path& root, const InstallFile& file) {
    return matches_path(root / fs::path(file.relative_path), file);
}

bool validate_game_executable(const fs::path& path, std::wstring& error) {
    DWORD type{};
    if (GetBinaryTypeW(path.c_str(), &type) && type == SCS_32BIT_BINARY) return true;
    error = L"game executable is not PE32";
    return false;
}

bool validate_zlib_image(const fs::path& path, std::wstring& error) {
    std::ifstream in(path, std::ios::binary);
    std::array<unsigned char, 64> dos{};
    in.read(reinterpret_cast<char*>(dos.data()), dos.size());
    if (!in || dos[0] != 'M' || dos[1] != 'Z') { error = L"zlib runtime is not a PE32 image"; return false; }
    const std::uint32_t off = dos[0x3c] | (dos[0x3d] << 8) | (dos[0x3e] << 16) | (dos[0x3f] << 24);
    std::array<unsigned char, 26> pe{};
    in.seekg(off, std::ios::beg);
    in.read(reinterpret_cast<char*>(pe.data()), pe.size());
    if (!in || pe[0] != 'P' || pe[1] != 'E' || pe[2] || pe[3]) { error = L"zlib runtime has invalid PE signature"; return false; }
    const std::uint16_t magic = pe[24] | (pe[25] << 8);
    if (magic != 0x10b) { error = L"zlib runtime is not PE32"; return false; }
    return true;
}

void append_file_identity(std::string& bytes, std::string_view kind, const InstallFile& file) {
    bytes += kind;
    bytes += '\t';
    bytes += file.relative_path;
    bytes += '\t';
    bytes += std::to_string(file.size);
    bytes += '\t';
    bytes += format_hash(file.hash);
    bytes += '\n';
}

InstallFile describe(const fs::path& path, std::string relative) {
    InstallFile result;
    result.relative_path = std::move(relative);
    if (!sha256_file(path, result.size, result.hash)) result.relative_path.clear();
    return result;
}

std::wstring widen_ascii(std::string_view value) {
    return {value.begin(), value.end()};
}

bool checkpoint(CommitCheckpoint callback, InstallPhase phase, std::wstring_view path,
                void* context, std::wstring& error) {
    if (callback == nullptr || callback(phase, path, context)) return true;
    error = L"transaction interrupted at " + std::wstring(path);
    return false;
}

bool process_running() {
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) return true;
    PROCESSENTRY32W entry{sizeof(entry)};
    const DWORD current_process = GetCurrentProcessId();
    bool running = false;
    if (Process32FirstW(snapshot, &entry)) {
        do {
            if (entry.th32ProcessID != current_process &&
                (equals_ignore_case(entry.szExeFile, L"Sorcery!.exe") ||
                 equals_ignore_case(entry.szExeFile, original_game_name))) {
                running = true;
                break;
            }
        } while (Process32NextW(snapshot, &entry));
    }
    CloseHandle(snapshot);
    return running;
}

bool game_stopped(std::wstring& error) {
    if (!process_running()) return true;
    error = L"Sorcery! is running";
    return false;
}

std::vector<InstallFile> originals(const InstallManifest& manifest) {
    std::vector<InstallFile> result;
    result.push_back(manifest.game);
    for (const auto& obb : manifest.obbs) result.push_back(obb.original);
    return result;
}

bool same_file(const InstallFile& left, const InstallFile& right) noexcept {
    return left.relative_path == right.relative_path && left.size == right.size &&
        left.hash == right.hash;
}

bool append_disk_identity(const fs::path& path, const InstallFile& expected, bool obb,
                          std::string& identity) {
    const auto handle = CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES | (obb ? FILE_READ_DATA : 0U),
                                    FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                                    FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (handle == INVALID_HANDLE_VALUE) return false;
    BY_HANDLE_FILE_INFORMATION info{};
    FILE_BASIC_INFO basic{};
    std::array<unsigned char, 16> header{};
    DWORD read{};
    const bool ok = GetFileInformationByHandle(handle, &info) &&
        !(info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) &&
        GetFileInformationByHandleEx(handle, FileBasicInfo, &basic, sizeof(basic)) &&
        (!obb || (ReadFile(handle, header.data(), static_cast<DWORD>(header.size()), &read, nullptr) &&
                  read == header.size() && std::equal(header.begin(), header.begin() + 8, "AP_Pack!")));
    CloseHandle(handle);
    const std::uint64_t size = (static_cast<std::uint64_t>(info.nFileSizeHigh) << 32) | info.nFileSizeLow;
    if (!ok || size != expected.size) return false;
    const std::uint64_t index = (static_cast<std::uint64_t>(info.nFileIndexHigh) << 32) | info.nFileIndexLow;
    identity += std::to_string(size) + ":" + std::to_string(basic.LastWriteTime.QuadPart) +
        ":" + std::to_string(basic.ChangeTime.QuadPart) + ":" +
        std::to_string(info.dwVolumeSerialNumber) + ":" + std::to_string(index) + ":" +
        format_hash(expected.hash);
    if (obb) {
        constexpr std::string_view digits = "0123456789ABCDEF";
        for (const auto byte : header) {
            identity += digits[byte >> 4];
            identity += digits[byte & 15];
        }
    }
    identity += ',';
    return true;
}

bool remove_if_exists(const fs::path& path, std::wstring& error) {
    std::error_code ec;
    if (!fs::exists(path, ec)) return !ec;
    if (!fs::remove(path, ec) || ec) {
        error = L"cannot remove owned file: " + path.wstring();
        return false;
    }
    return true;
}

std::string next_transaction_id() {
    return std::to_string(GetCurrentProcessId()) + "-" +
        std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
}

bool has_overlay_state(const InstallPaths& paths) {
    return fs::exists(fs::symlink_status(fs::path(paths.resource_root) / overlay_state_file));
}

bool verify_overlay_package(const InstallPaths& paths, std::wstring& error) {
    const auto path = fs::path(paths.resource_root) / fs::path(locale_overlay_path);
    if (!safe_generation_parent(paths.game_root, GenerationDestination::resource_root,
                                locale_overlay_path, false, error) ||
        !safe_component(path, false, error)) return false;
    std::ifstream file(path, std::ios::binary);
    std::array<char, 8> magic{};
    if (!file.read(magic.data(), magic.size()) || std::string_view(magic.data(), magic.size()) != "SFHPAK01") {
        error = L"invalid locale overlay package";
        return false;
    }
    return true;
}

bool verify_overlay_contents(const InstallPaths& paths, std::wstring& error) {
    if (!verify_overlay_package(paths, error)) return false;
    const auto path = fs::path(paths.resource_root) / fs::path(locale_overlay_path);
    const auto size = fs::file_size(path);
    if (size > 128u * 1024 * 1024) {
        error = L"locale overlay package exceeds size limit";
        return false;
    }
    std::string bytes(static_cast<std::size_t>(size), '\0');
    std::ifstream file(path, std::ios::binary);
    if (!file.read(bytes.data(), bytes.size())) {
        error = L"cannot read locale overlay package";
        return false;
    }
    ZlibApi zlib;
    return zlib.load(fs::path(paths.game_root) / L"zlib1.dll", false, error) &&
        validate_locale_overlay(bytes, zlib, error);
}

bool overlay_baseline(const InstallManifest& manifest, Sha256& digest) {
    if (manifest.game.relative_path != "Sorcery!.exe" || manifest.zlib.relative_path != "zlib1.dll" ||
        manifest.obbs.empty()) return false;
    std::string bytes = "sorcery-font-hook-overlay-baseline/v1\n" + std::to_string(manifest.release) + '\n';
    append_file_identity(bytes, "game", manifest.game);
    append_file_identity(bytes, "zlib", manifest.zlib);
    for (const auto& obb : manifest.obbs) {
        const fs::path name(obb.original.relative_path);
        if (name.has_root_path() || name.has_parent_path() || name.extension() != L".obb") return false;
        append_file_identity(bytes, "obb", obb.original);
    }
    return sha256_text(bytes, digest);
}

bool verify_original_obbs(const fs::path& game, const InstallManifest& manifest, std::wstring& error) {
    for (const auto& obb : manifest.obbs) {
        if (!matches(game, obb.original)) {
            error = L"original OBB does not match the overlay baseline: " + widen_ascii(obb.original.relative_path);
            return false;
        }
    }
    return true;
}

bool verify_original_executable(const fs::path& game, const InstallManifest& manifest, std::wstring& error) {
    const auto exe = game / fs::path(manifest.game.relative_path);
    if (fs::exists(fs::symlink_status(game / original_game_name)) || !matches_path(exe, manifest.game)) {
        error = L"unrecognized original executable";
        return false;
    }
    return validate_game_executable(exe, error);
}

bool overlay_state_matches(const InstallState& state, const InstallManifest& manifest) {
    const auto expected = originals(manifest);
    Sha256 digest{};
    return state.base == overlay_base && state.release == manifest.release &&
        state.installed.size() == 1 && state.installed.front().relative_path == manifest.game.relative_path &&
        state.installed.front().hash == state.proxy_hash &&
        std::ranges::equal(state.originals, expected, same_file) &&
        overlay_baseline(manifest, digest) && state.active_manifest_sha256 == digest;
}

std::string overlay_disk_identity(const InstallPaths& paths, const InstallState& state) {
    const fs::path game(paths.game_root);
    std::string identity = "overlay," + format_hash(state.active_manifest_sha256) + ',';
    if (!append_disk_identity(game / original_game_name, state.originals.front(), false, identity) ||
        !append_disk_identity(game / fs::path(state.installed.front().relative_path),
                              state.installed.front(), false, identity)) return {};
    for (const auto& obb : std::span(state.originals).subspan(1)) {
        if (!append_disk_identity(game / fs::path(obb.relative_path), obb, true, identity)) return {};
    }
    return identity;
}

InstallInspection inspect_overlay_installation(const InstallPaths& paths, const InstallManifest& manifest,
                                                bool fast) {
    std::string stored;
    const auto loaded = state_reader::read_install_state_with_identity(paths.resource_root, stored);
    if (!loaded.ok) return {InstallStatus::invalid, {}, loaded.error};
    const auto& state = loaded.state;
    if (!overlay_state_matches(state, manifest))
        return {InstallStatus::invalid, {}, L"overlay installation identity does not match the manifest"};
    if (state.phase == "restoring") return {InstallStatus::recoverable, InstallPhase::restoring, {}};
    if (state.phase != "committed") return {InstallStatus::invalid, {}, L"unexpected overlay state phase"};
    std::wstring error;
    if (!verify_overlay_package(paths, error)) return {InstallStatus::invalid, {}, std::move(error)};
    const auto identity = overlay_disk_identity(paths, state);
    if (fast && !identity.empty() && identity == stored)
        return {InstallStatus::installed, InstallPhase::committed, {}};

    const fs::path game(paths.game_root);
    if (!verify_original_obbs(game, manifest, error)) return {InstallStatus::invalid, {}, std::move(error)};
    if (!matches_path(game / original_game_name, state.originals.front()))
        return {InstallStatus::invalid, {}, L"preserved original executable does not match the overlay baseline"};
    if (matches(game, state.installed.front())) {
        if (!identity.empty() && identity != stored && identity == overlay_disk_identity(paths, state))
            write_install_state_with_identity(paths.resource_root, state, identity, error);
        return {InstallStatus::installed, InstallPhase::committed, {}};
    }
    if (matches(game, state.originals.front()))
        return {InstallStatus::steam_restored, InstallPhase::committed, {}};
    return {InstallStatus::invalid, {}, L"executable does not match the overlay journal"};
}

InstallInspection inspect_vanilla_installation(const InstallPaths& paths, const InstallManifest& manifest) {
    Sha256 identity{};
    if (!overlay_baseline(manifest, identity))
        return {InstallStatus::invalid, {}, L"invalid original game identity in overlay install manifest"};
    const fs::path game(paths.game_root);
    std::wstring error;
    if (!verify_original_executable(game, manifest, error) || !verify_original_obbs(game, manifest, error))
        return {InstallStatus::invalid, {}, std::move(error)};
    if (!matches(game, manifest.zlib))
        return {InstallStatus::invalid, {}, L"zlib runtime does not match the overlay baseline"};
    return {InstallStatus::vanilla, {}, {}};
}

struct OverlayInstallStages {
    fs::path root;
    std::string transaction;
    std::vector<GenerationArtifact> files;

    ~OverlayInstallStages() {
        // When a journal exists its recovery owns the staged files and hard links.
        std::error_code ec;
        if (fs::exists(root / generation_journal_name, ec) || ec) return;
        for (const auto& file : files) DeleteFileW(file.staged_path.c_str());
    }

    GenerationArtifact& add(std::string path, const Sha256& digest,
                            GenerationDestination scope = GenerationDestination::game_root) {
        auto stage = root / (L".sfh-overlay-" + widen_ascii(transaction) + L"-" +
                             std::to_wstring(files.size()) + L".staged");
        return files.emplace_back(GenerationArtifact{std::move(path), stage.wstring(), digest, scope});
    }
};

bool write_overlay_stage(const GenerationArtifact& artifact, std::string_view bytes, std::wstring& error) {
    const HANDLE file = CreateFileW(artifact.staged_path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                                    FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        error = L"cannot create overlay transaction file";
        return false;
    }
    DWORD written{};
    const bool ok = WriteFile(file, bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr) &&
        written == bytes.size() && FlushFileBuffers(file);
    CloseHandle(file);
    if (!ok) error = L"cannot write overlay transaction file";
    return ok;
}

bool stage_overlay_state(const InstallState& state, OverlayInstallStages& staged, std::wstring& error) {
    std::string bytes;
    Sha256 digest{};
    if (!serialize_install_state(state, bytes, error) || !sha256_text(bytes, digest)) return false;
    const auto& artifact = staged.add("install.state", digest, GenerationDestination::resource_root);
    return write_overlay_stage(artifact, bytes, error);
}

InstallResult install_overlay(const InstallPaths& paths, const InstallManifest& manifest,
                              CommitCheckpoint callback, void* context) {
    std::wstring error;
    if (!verify_overlay_package(paths, error)) return failed(InstallStatus::invalid, std::move(error));
    const fs::path game(paths.game_root);
    const auto exe = game / fs::path(manifest.game.relative_path);
    const auto baseline = originals(manifest);
    Sha256 identity{};
    if (!overlay_baseline(manifest, identity))
        return failed(InstallStatus::invalid, L"invalid original game identity in overlay install manifest");

    const bool recorded_overlay = has_overlay_state(paths);
    InstallState previous;
    if (recorded_overlay) {
        const auto inspection = inspect_overlay_installation(paths, manifest, true);
        if (inspection.status == InstallStatus::installed)
            return {true, false, InstallStatus::installed, {}};
        if (inspection.status != InstallStatus::steam_restored)
            return failed(inspection.status, inspection.error);
        auto loaded = load_install_state(paths.resource_root);
        if (!loaded.ok || !overlay_state_matches(loaded.state, manifest))
            return failed(InstallStatus::invalid, L"cannot verify overlay repair state");
        previous = std::move(loaded.state);
    } else if (!verify_original_executable(game, manifest, error) || !verify_original_obbs(game, manifest, error)) {
        return failed(InstallStatus::invalid, std::move(error));
    }
    if (!safe_component(game / fs::path(manifest.zlib.relative_path), false, error) ||
        !validate_zlib_image(game / fs::path(manifest.zlib.relative_path), error) ||
        !matches(game, manifest.zlib)) return failed(InstallStatus::invalid, L"zlib runtime does not match the overlay baseline");
    if (!verify_overlay_contents(paths, error))
        return failed(InstallStatus::invalid, std::move(error));

    InstallState state;
    state.schema_version = 3;
    state.release = manifest.release;
    state.base = overlay_base;
    state.active_profile = recorded_overlay ? previous.active_profile : std::string(zh_cn_profile);
    state.active_manifest_sha256 = identity;
    // The overlay payload is replaced independently of this original-file baseline.
    state.payload_tree_sha256 = identity;
    if (previous.generation == (std::numeric_limits<std::uint64_t>::max)())
        return failed(InstallStatus::invalid, L"installation state generation is exhausted");
    state.generation = previous.generation + 1;
    state.operation = recorded_overlay ? "repair" : "install";
    state.transaction_id = next_transaction_id();
    state.phase = "committed";
    state.originals = baseline;
    OverlayInstallStages staged{game, state.transaction_id, {}};
    const auto proxy_candidate = fs::path(paths.resource_root) / L"SorceryFontHookProxy.exe";
    const auto proxy_source = fs::exists(proxy_candidate) ? proxy_candidate : fs::path(paths.launcher_path);
    if (!safe_component(proxy_source, false, error))
        return failed(InstallStatus::invalid, std::move(error));
    const auto proxy = describe(proxy_source, manifest.game.relative_path);
    if (proxy.relative_path.empty() || same_file(proxy, manifest.game))
        return failed(InstallStatus::invalid, L"cannot identify overlay launcher proxy");
    if (!recorded_overlay) {
        auto& original = staged.add("Sorcery!.original.exe", manifest.game.hash);
        original.destination_precondition.kind = GenerationDestinationPrecondition::absent;
        if (!CreateHardLinkW(original.staged_path.c_str(), exe.c_str(), nullptr))
            return failed(InstallStatus::invalid, L"cannot preserve original executable");
    }
    auto& artifact = staged.add(manifest.game.relative_path, proxy.hash);
    artifact.destination_precondition = {GenerationDestinationPrecondition::exists, manifest.game.hash};
    if (!CopyFileW(proxy_source.c_str(), artifact.staged_path.c_str(), TRUE))
        return failed(InstallStatus::invalid, L"cannot stage overlay launcher proxy");
    state.installed.push_back(proxy);
    state.proxy_hash = proxy.hash;
    state.completed_swaps.push_back(proxy.relative_path);
    if (!stage_overlay_state(state, staged, error))
        return failed(InstallStatus::invalid, error.empty() ? L"cannot stage overlay state" : error);
    struct CheckpointContext { CommitCheckpoint callback; void* context; };
    CheckpointContext check{callback, context};
    const auto on_swap = [](std::wstring_view event, void* opaque) {
        const auto& check = *static_cast<CheckpointContext*>(opaque);
        return check.callback(InstallPhase::committing_proxy, event, check.context);
    };
    const GenerationCheckpoint swap = callback ? +on_swap : nullptr;
    const auto committed = commit_installation_generation(paths.game_root, staged.files, swap, &check);
    if (!committed.ok) return failed(InstallStatus::recoverable, committed.error);
    const auto result = inspect_overlay_installation(paths, manifest, false);
    if (result.status != InstallStatus::installed) return failed(result.status, result.error);
    return {true, false, InstallStatus::installed, {}};
}

InstallResult uninstall_overlay(const InstallPaths& paths, const InstallManifest& manifest,
                                CommitCheckpoint callback, void* context) {
    std::wstring error;
    auto loaded = load_install_state(paths.resource_root);
    if (!loaded.ok || !overlay_state_matches(loaded.state, manifest))
        return failed(InstallStatus::invalid, L"unrecognized overlay installation state");
    auto& state = loaded.state;
    const fs::path game(paths.game_root);
    const fs::path resources(paths.resource_root);
    const auto exe = game / fs::path(manifest.game.relative_path);
    const auto original = game / original_game_name;
    const bool vanilla_exe = matches_path(exe, state.originals.front());
    const bool saved_original = fs::exists(original);
    if ((saved_original && !matches_path(original, state.originals.front())) ||
        (!vanilla_exe && (!saved_original || !matches_path(exe, state.installed.front()))))
        return failed(InstallStatus::invalid, L"cannot verify the original and installed executable");
    state.phase = "restoring";
    state.operation = "uninstall";
    if (!write_install_state_atomic(paths.resource_root, state, error) ||
        !checkpoint(callback, InstallPhase::restoring, L"before:Sorcery!.exe", context, error))
        return failed(InstallStatus::recoverable, std::move(error));
    if (!vanilla_exe) {
        if (!MoveFileExW(original.c_str(), exe.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
            return failed(InstallStatus::recoverable, L"cannot restore original executable");
    } else if (saved_original && !remove_if_exists(original, error)) {
        return failed(InstallStatus::recoverable, std::move(error));
    }
    if (!checkpoint(callback, InstallPhase::restoring, L"after:Sorcery!.exe", context, error))
        return failed(InstallStatus::recoverable, std::move(error));
    const auto package_path = resources / fs::path(locale_overlay_path);
    if (fs::exists(package_path.parent_path()) &&
        (!safe_generation_parent(game, GenerationDestination::resource_root, locale_overlay_path, false, error) ||
         !remove_if_exists(package_path, error) ||
         !remove_if_exists(resources / fs::path(locale_update_manifest_path), error)))
        return failed(InstallStatus::recoverable, std::move(error));
    if (!remove_if_exists(resources / overlay_state_file, error))
        return failed(InstallStatus::recoverable, std::move(error));
    return {true, true, InstallStatus::vanilla, {}};
}

InstallInspection inspect_installation_impl(const InstallPaths& paths, const InstallManifest& manifest, bool fast) {
    std::wstring error;
    if (!validate_paths(paths, error)) return {InstallStatus::invalid, {}, std::move(error)};
    std::error_code ec;
    if (fs::exists(fs::path(paths.game_root) / generation_journal_name, ec) || ec)
        return {InstallStatus::recoverable, {}, L"installation generation requires recovery"};
    return has_overlay_state(paths) ? inspect_overlay_installation(paths, manifest, fast)
                                    : inspect_vanilla_installation(paths, manifest);
}

}

InstallInspection inspect_installation(const InstallPaths& paths, const InstallManifest& manifest) {
    InstallMutex mutex;
    std::wstring error;
    if (!mutex.acquire(error)) return {InstallStatus::invalid, {}, std::move(error)};
    return inspect_installation_impl(paths, manifest, false);
}

InstallInspection inspect_installation_fast(const InstallPaths& paths, const InstallManifest& manifest) {
    InstallMutex mutex;
    std::wstring error;
    if (!mutex.acquire(error)) return {InstallStatus::invalid, {}, std::move(error)};
    return inspect_installation_impl(paths, manifest, true);
}

InstallResult run_install_transaction(const InstallPaths& paths, const InstallManifest& manifest,
                                      CommitCheckpoint callback, void* context) {
    return repair_installation(paths, manifest, callback, context);
}

InstallResult recover_installation(const InstallPaths& paths, const InstallManifest& manifest) {
    InstallMutex mutex;
    std::wstring error;
    if (!mutex.acquire(error) || !validate_paths(paths, error) || !game_stopped(error))
        return failed(InstallStatus::invalid, std::move(error));
    const auto generation = recover_generation(fs::path(paths.game_root));
    if (!generation.ok) return failed(InstallStatus::recoverable, generation.error);
    const auto inspection = inspect_installation_impl(paths, manifest, false);
    if (inspection.status == InstallStatus::recoverable && inspection.phase == InstallPhase::restoring)
        return uninstall_overlay(paths, manifest, nullptr, nullptr);
    if (inspection.status == InstallStatus::invalid || inspection.status == InstallStatus::recoverable)
        return failed(inspection.status, inspection.error);
    return {true, false, inspection.status, {}};
}

InstallResult repair_installation(const InstallPaths& paths, const InstallManifest& manifest,
                                  CommitCheckpoint callback, void* context) {
    try {
        InstallMutex mutex;
        std::wstring error;
        if (!mutex.acquire(error) || !validate_paths(paths, error) || !game_stopped(error))
            return failed(InstallStatus::invalid, std::move(error));
        const auto generation = recover_generation(fs::path(paths.game_root));
        if (!generation.ok) return failed(InstallStatus::recoverable, generation.error);
        if (has_overlay_state(paths)) {
            const auto state = load_install_state(paths.resource_root);
            if (state.ok && state.state.phase == "restoring")
                return uninstall_overlay(paths, manifest, callback, context);
        }
        return install_overlay(paths, manifest, callback, context);
    } catch (const std::exception& exception) {
        return failed(InstallStatus::invalid, L"overlay installation failed: " + widen_ascii(exception.what()));
    }
}

InstallResult uninstall_localization(const InstallPaths& paths, const InstallManifest& manifest,
                                     CommitCheckpoint callback, void* context) {
    InstallMutex mutex;
    std::wstring error;
    if (!mutex.acquire(error) || !validate_paths(paths, error) || !game_stopped(error))
        return failed(InstallStatus::invalid, std::move(error));
    const auto generation = recover_generation(fs::path(paths.game_root));
    if (!generation.ok) return failed(InstallStatus::recoverable, generation.error);
    if (has_overlay_state(paths)) return uninstall_overlay(paths, manifest, callback, context);
    const auto inspection = inspect_vanilla_installation(paths, manifest);
    if (inspection.status != InstallStatus::vanilla) return failed(inspection.status, inspection.error);
    return {true, false, InstallStatus::vanilla, {}};
}

InstallResult select_language_profile(const InstallPaths& paths, const InstallManifest& manifest,
                                      std::string_view active_profile,
                                      CommitCheckpoint callback, void* context) {
    try {
        if (active_profile != original_profile && active_profile != zh_cn_profile)
            return failed(InstallStatus::invalid, L"unsupported localization profile");
        InstallMutex mutex;
        std::wstring error;
        if (!mutex.acquire(error) || !validate_paths(paths, error) || !game_stopped(error))
            return failed(InstallStatus::invalid, std::move(error));
        const auto generation = recover_generation(fs::path(paths.game_root));
        if (!generation.ok) return failed(InstallStatus::recoverable, generation.error);
        auto inspection = inspect_installation_impl(paths, manifest, true);
        if (inspection.status == InstallStatus::vanilla && active_profile == original_profile)
            return {true, false, InstallStatus::vanilla, {}};
        if (inspection.status == InstallStatus::vanilla || inspection.status == InstallStatus::steam_restored) {
            const auto installed = install_overlay(paths, manifest, callback, context);
            if (!installed.ok) return installed;
            inspection.status = installed.final_status;
        }
        if (inspection.status != InstallStatus::installed) return failed(inspection.status, inspection.error);
        std::string disk_identity;
        auto loaded = state_reader::read_install_state_with_identity(paths.resource_root, disk_identity);
        if (!loaded.ok) return failed(InstallStatus::invalid, loaded.error);
        if (loaded.state.active_profile != active_profile) {
            loaded.state.active_profile = active_profile;
            if (!write_install_state_with_identity(paths.resource_root, loaded.state, disk_identity, error))
                return failed(InstallStatus::recoverable, std::move(error));
        }
        return {true, false, InstallStatus::installed, {}};
    } catch (const std::exception& exception) {
        return failed(InstallStatus::invalid, L"language profile selection failed: " + widen_ascii(exception.what()));
    }
}

PreparedUserConfig prepare_user_config_artifact(const InstallPaths& paths) {
    PreparedUserConfig result;
    fs::path staged;
    bool staged_owned{};
    try {
        const fs::path game(paths.game_root);
        const fs::path resources(paths.resource_root);
        constexpr std::string_view user_ini = "mods/SorceryFontHook.ini";
        constexpr std::string_view default_ini = "defaults/mods/SorceryFontHook.ini";
        const auto player = resources / fs::path(user_ini);
        if (fs::exists(fs::symlink_status(player))) {
            result.ok = safe_generation_parent(game, GenerationDestination::resource_root, user_ini,
                                               false, result.error) &&
                safe_component(player, false, result.error);
            return result;
        }
        const auto defaults = resources / fs::path(default_ini);
        const auto status = fs::symlink_status(defaults);
        if (!fs::exists(status) || fs::is_directory(status)) return {true, {}, {}};
        if (!safe_generation_parent(game, GenerationDestination::resource_root, default_ini,
                                    false, result.error) || !safe_component(defaults, false, result.error))
            return result;
        const auto size = fs::file_size(defaults);
        if (size == 0 || size > 65536) {
            result.error = L"Packaged default INI must be within 64 KiB and nonempty";
            return result;
        }
        std::ifstream input(defaults, std::ios::binary);
        std::string contents(static_cast<std::size_t>(size), '\0');
        Sha256 output{};
        if (!input.read(contents.data(), static_cast<std::streamsize>(size)) || !sha256_text(contents, output)) {
            result.error = L"Cannot read packaged default INI";
            return result;
        }
        UniqueHandle file;
        for (unsigned attempt = 0; attempt < 64; ++attempt) {
            staged = game / (L".sfh-user-config-" + std::to_wstring(GetCurrentProcessId()) +
                L"-" + std::to_wstring(GetTickCount64()) + L"-" + std::to_wstring(attempt) + L".staged");
            file.reset(CreateFileW(staged.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                                   FILE_ATTRIBUTE_NORMAL, nullptr));
            if (file) break;
            if (GetLastError() != ERROR_FILE_EXISTS && GetLastError() != ERROR_ALREADY_EXISTS) break;
        }
        if (!file) { result.error = L"Cannot stage main user INI"; return result; }
        staged_owned = true;
        DWORD written{};
        const bool written_ok = WriteFile(file.get(), contents.data(), static_cast<DWORD>(contents.size()),
                                         &written, nullptr) && written == contents.size() && FlushFileBuffers(file.get());
        file.reset();
        if (!written_ok) {
            DeleteFileW(staged.c_str());
            result.error = L"Cannot write and flush staged main user INI";
            return result;
        }
        result.artifact = GenerationArtifact{std::string(user_ini), staged.wstring(), output,
            GenerationDestination::resource_root, {GenerationDestinationPrecondition::absent}};
        result.ok = true;
        return result;
    } catch (...) {
        if (staged_owned) DeleteFileW(staged.c_str());
        result.error = L"Cannot prepare main user INI";
        return result;
    }
}

GenerationTransactionResult ensure_user_config_materialized(const InstallPaths& paths) {
    InstallMutex mutex;
    std::wstring error;
    if (!mutex.acquire(error)) return {false, std::move(error)};
    const auto recovered = recover_installation_generation(paths.game_root);
    if (!recovered.ok) return recovered;
    auto prepared = prepare_user_config_artifact(paths);
    if (!prepared.ok || !prepared.artifact) return {prepared.ok, std::move(prepared.error)};
    auto committed = commit_installation_generation(paths.game_root, {*prepared.artifact});
    std::error_code ec;
    if (!committed.ok && !fs::exists(fs::path(paths.game_root) / generation_journal_name, ec) && !ec)
        DeleteFileW(prepared.artifact->staged_path.c_str());
    return committed;
}

namespace {

constexpr std::string_view generation_journal_schema =
    "sorcery-installation-generation-journal/v1";

struct PendingGenerationArtifact {
    std::string relative_path;
    GenerationDestination destination_scope{GenerationDestination::game_root};
    fs::path destination;
    fs::path staged;
    fs::path rollback;
    bool had_destination{};
    Sha256 output_sha256{};
};

bool same_generation_file(const fs::path& left, const fs::path& right,
                          bool& same, std::wstring& error) {
    const auto open = [](const fs::path& path) {
        return CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    };
    const HANDLE left_handle = open(left);
    if (left_handle == INVALID_HANDLE_VALUE) {
        error = L"cannot open generation destination ownership proof";
        return false;
    }
    const HANDLE right_handle = open(right);
    if (right_handle == INVALID_HANDLE_VALUE) {
        CloseHandle(left_handle);
        error = L"cannot open staged generation ownership proof";
        return false;
    }
    BY_HANDLE_FILE_INFORMATION left_info{};
    BY_HANDLE_FILE_INFORMATION right_info{};
    const bool inspected = GetFileInformationByHandle(left_handle, &left_info) &&
                           GetFileInformationByHandle(right_handle, &right_info);
    CloseHandle(right_handle);
    CloseHandle(left_handle);
    if (!inspected) {
        error = L"cannot inspect generation destination ownership proof";
        return false;
    }
    same = left_info.dwVolumeSerialNumber == right_info.dwVolumeSerialNumber &&
           left_info.nFileIndexHigh == right_info.nFileIndexHigh &&
           left_info.nFileIndexLow == right_info.nFileIndexLow;
    return true;
}

bool generation_relative_path(std::string_view value, bool allow_nested) {
    if (value.empty() || value.front() == '/' || value.back() == '/' || value == "." || value == ".." ||
        value.find_first_of("\\\t\r\n") != std::string_view::npos) return false;
    for (const unsigned char byte : value) {
        if (byte < 0x20U || byte > 0x7eU || byte == ':' || byte == '"' || byte == '<' ||
            byte == '>' || byte == '|' || byte == '?' || byte == '*') return false;
    }
    std::size_t start = 0;
    while (start < value.size()) {
        const auto end = value.find('/', start);
        const auto component = value.substr(start, end == std::string_view::npos ? value.size() - start : end - start);
        if (component.empty() || component == "." || component == "..") return false;
        if (end == std::string_view::npos) return true;
        if (!allow_nested) return false;
        start = end + 1;
    }
    return false;
}

bool generation_relative_path(std::string_view value) {
    return generation_relative_path(value, false);
}

std::string_view generation_scope_name(GenerationDestination scope) {
    switch (scope) {
    case GenerationDestination::game_root: return "game";
    case GenerationDestination::backup_root: return "backup";
    case GenerationDestination::resource_root: return "resource";
    }
    return {};
}

bool parse_generation_scope(std::string_view text, GenerationDestination& scope) {
    if (text == "game") { scope = GenerationDestination::game_root; return true; }
    if (text == "backup") { scope = GenerationDestination::backup_root; return true; }
    if (text == "resource") { scope = GenerationDestination::resource_root; return true; }
    return false;
}

bool valid_generation_destination(GenerationDestination scope, std::string_view relative) {
    return generation_relative_path(relative, scope == GenerationDestination::resource_root);
}

fs::path generation_destination_root(const fs::path& root, GenerationDestination scope) {
    switch (scope) {
    case GenerationDestination::game_root: return root;
    case GenerationDestination::backup_root: return root / L"backup";
    case GenerationDestination::resource_root: return root / L"SorceryFontHook";
    }
    return {};
}

bool safe_generation_parent(const fs::path& root, GenerationDestination scope,
                            std::string_view relative, bool create, std::wstring& error) {
    fs::path current = generation_destination_root(root, scope);
    std::error_code ec;
    if (!fs::exists(current, ec)) {
        if (ec || !create || !fs::create_directories(current, ec) || ec) {
            error = L"cannot create generation destination scope";
            return false;
        }
    }
    if (!safe_component(current, true, error)) return false;
    const fs::path parent = current / widen_ascii(relative);
    for (const auto& component : parent.parent_path().lexically_relative(current)) {
        current /= component;
        if (!fs::exists(current, ec)) {
            if (ec || !create || !fs::create_directory(current, ec) || ec) {
                error = L"cannot create generation destination directory";
                return false;
            }
        }
        if (!safe_component(current, true, error)) return false;
    }
    return true;
}

void remove_empty_generation_parents(const fs::path& root, GenerationDestination scope,
                                     std::string_view relative) noexcept {
    if (scope == GenerationDestination::game_root) return;
    const fs::path scope_root = generation_destination_root(root, scope);
    fs::path current = (scope_root / widen_ascii(relative)).parent_path();
    std::error_code ec;
    while (current != scope_root && fs::is_empty(current, ec) && !ec) {
        fs::remove(current, ec);
        current = current.parent_path();
    }
    if (scope == GenerationDestination::backup_root && fs::is_empty(scope_root, ec) && !ec) {
        fs::remove(scope_root, ec);
    }
}

bool generation_name_equal(std::string_view left, std::string_view right) {
    if (left.size() != right.size()) return false;
    const auto fold = [](unsigned char byte) {
        return byte >= 'A' && byte <= 'Z' ? static_cast<unsigned char>(byte + ('a' - 'A')) : byte;
    };
    for (std::size_t index = 0; index < left.size(); ++index) {
        if (fold(static_cast<unsigned char>(left[index])) !=
            fold(static_cast<unsigned char>(right[index]))) return false;
    }
    return true;
}

bool add_generation_name(std::vector<std::string>& names, std::string_view candidate) {
    if (std::ranges::any_of(names, [&](const std::string& existing) {
            return generation_name_equal(existing, candidate);
        })) return false;
    names.emplace_back(candidate);
    return true;
}

bool ascii_filename(const fs::path& path, std::string& output) {
    output.clear();
    const auto value = path.filename().wstring();
    if (value.empty()) return false;
    output.reserve(value.size());
    for (const wchar_t character : value) {
        if (character < 0x20 || character > 0x7e || character == L'\t' || character == L'\r' ||
            character == L'\n') return false;
        output.push_back(static_cast<char>(character));
    }
    return true;
}

bool parse_generation_hash(std::string_view value, Sha256& hash) {
    return parse_hex_digest(value, hash, true);
}
std::vector<std::string_view> generation_fields(std::string_view line) {
    std::vector<std::string_view> result;
    std::size_t first = 0;
    while (true) {
        const auto end = line.find('\t', first);
        result.push_back(line.substr(first, end - first));
        if (end == std::string_view::npos) return result;
        first = end + 1;
    }
}

bool write_generation_journal(const fs::path& root, std::string_view phase,
                              std::size_t completed,
                              const std::vector<PendingGenerationArtifact>& artifacts,
                              std::wstring& error) {
    std::string bytes = "schema\t" + std::string(generation_journal_schema) + "\r\nphase\t" +
        std::string(phase) + "\r\ncompleted\t" + std::to_string(completed) + "\r\n";
    for (const auto& artifact : artifacts) {
        std::string staged;
        std::string rollback;
        if (!ascii_filename(artifact.staged, staged) || !ascii_filename(artifact.rollback, rollback)) {
            error = L"generation artifact filename is not journal-safe";
            return false;
        }
        bytes += "artifact\t" + artifact.relative_path + "\t" + staged + "\t" + rollback +
            "\t" + (artifact.had_destination ? "1" : "0") + "\t" +
            format_hash(artifact.output_sha256) + "\t" +
            std::string(generation_scope_name(artifact.destination_scope)) + "\r\n";
    }
    const fs::path journal = root / generation_journal_name;
    const fs::path temporary = root / L".installation-generation.journal.tmp";
    DeleteFileW(temporary.c_str());
    const HANDLE output = CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr,
                                      CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (output == INVALID_HANDLE_VALUE) {
        error = L"cannot create installation generation journal staging file (Win32 " +
            std::to_wstring(GetLastError()) + L")";
        return false;
    }
    bool wrote = true;
    std::size_t offset = 0;
    while (offset < bytes.size()) {
        const auto remaining = bytes.size() - offset;
        const DWORD requested = static_cast<DWORD>((std::min)(
            remaining, static_cast<std::size_t>((std::numeric_limits<DWORD>::max)())));
        DWORD bytes_written{};
        if (!WriteFile(output, bytes.data() + offset, requested, &bytes_written, nullptr) ||
            bytes_written == 0) {
            wrote = false;
            break;
        }
        offset += bytes_written;
    }
    if (!wrote || !FlushFileBuffers(output)) {
        error = L"cannot flush installation generation journal (Win32 " +
            std::to_wstring(GetLastError()) + L")";
        CloseHandle(output);
        DeleteFileW(temporary.c_str());
        return false;
    }
    CloseHandle(output);
    if (!MoveFileExW(temporary.c_str(), journal.c_str(),
                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        error = L"cannot publish installation generation journal";
        DeleteFileW(temporary.c_str());
        return false;
    }
    return true;
}

bool read_generation_journal(const fs::path& root, std::string& phase, std::size_t& completed,
                             std::vector<PendingGenerationArtifact>& artifacts,
                             std::wstring& error) {
    const fs::path journal = root / generation_journal_name;
    if (!safe_component(journal, false, error)) return false;
    std::error_code ec;
    const auto journal_size = fs::file_size(journal, ec);
    if (ec || journal_size > 1024U * 1024U) {
        error = L"installation generation journal exceeds its size bound";
        return false;
    }
    std::ifstream input(journal, std::ios::binary);
    if (!input) {
        error = L"cannot read installation generation journal";
        return false;
    }
    std::vector<std::string> lines;
    for (std::string line; std::getline(input, line);) {
        if (line.empty() || line.back() != '\r') {
            error = L"installation generation journal is not terminated CRLF";
            return false;
        }
        line.pop_back();
        lines.push_back(std::move(line));
    }
    if (!input.eof() || lines.size() < 4 ||
        lines[0] != "schema\t" + std::string(generation_journal_schema)) {
        error = L"installation generation journal schema is invalid";
        return false;
    }
    const auto phase_fields = generation_fields(lines[1]);
    const auto completed_fields = generation_fields(lines[2]);
    if (phase_fields.size() != 2 || phase_fields[0] != "phase" ||
        completed_fields.size() != 2 || completed_fields[0] != "completed" ||
        (phase_fields[1] != "verified" && phase_fields[1] != "swapping" &&
         phase_fields[1] != "committed")) {
        error = L"installation generation journal header is invalid";
        return false;
    }
    phase.assign(phase_fields[1]);
    std::uint64_t parsed_completed{};
    const auto parsed = std::from_chars(completed_fields[1].data(),
                                        completed_fields[1].data() + completed_fields[1].size(),
                                        parsed_completed);
    if (parsed.ec != std::errc{} || parsed.ptr != completed_fields[1].data() +
            completed_fields[1].size() || parsed_completed > SIZE_MAX) {
        error = L"installation generation journal count is invalid";
        return false;
    }
    completed = static_cast<std::size_t>(parsed_completed);
    std::vector<std::string> paths;
    for (std::size_t index = 3; index < lines.size(); ++index) {
        const auto fields = generation_fields(lines[index]);
        GenerationDestination scope = GenerationDestination::game_root;
        if ((fields.size() != 6 && fields.size() != 7) || fields[0] != "artifact" ||
            (fields.size() == 7 && !parse_generation_scope(fields[6], scope)) ||
            !valid_generation_destination(scope, fields[1]) || !generation_relative_path(fields[2]) ||
            !generation_relative_path(fields[3]) || (fields[4] != "0" && fields[4] != "1") ||
            !add_generation_name(paths, std::string(generation_scope_name(scope)) + ":" + std::string(fields[1])) ||
            !add_generation_name(paths, fields[2]) ||
            !add_generation_name(paths, fields[3]) ||
            generation_name_equal(fields[1], ".installation-generation.journal") ||
            generation_name_equal(fields[2], ".installation-generation.journal") ||
            generation_name_equal(fields[3], ".installation-generation.journal") ||
            generation_name_equal(fields[1], ".installation-generation.journal.tmp") ||
            generation_name_equal(fields[2], ".installation-generation.journal.tmp") ||
            generation_name_equal(fields[3], ".installation-generation.journal.tmp")) {
            error = L"installation generation journal artifact is invalid";
            return false;
        }
        PendingGenerationArtifact artifact;
        artifact.relative_path.assign(fields[1]);
        artifact.destination_scope = scope;
        artifact.destination = generation_destination_root(root, scope) / widen_ascii(fields[1]);
        artifact.staged = root / widen_ascii(fields[2]);
        artifact.rollback = root / widen_ascii(fields[3]);
        artifact.had_destination = fields[4] == "1";
        if (!parse_generation_hash(fields[5], artifact.output_sha256)) {
            error = L"installation generation journal digest is invalid";
            return false;
        }
        artifacts.push_back(std::move(artifact));
    }
    if (artifacts.empty() || completed > artifacts.size() ||
        (phase == "verified" && completed != 0) ||
        (phase == "committed" && completed != artifacts.size())) {
        error = L"installation generation journal progress is invalid";
        return false;
    }
    return true;
}

GenerationTransactionResult recover_generation(const fs::path& root) {
    std::error_code ec;
    const fs::path journal = root / generation_journal_name;
    if (!fs::exists(journal, ec)) {
        return ec ? GenerationTransactionResult{false, L"cannot inspect generation journal"}
                  : GenerationTransactionResult{true, {}};
    }
    std::string phase;
    std::size_t completed{};
    std::vector<PendingGenerationArtifact> artifacts;
    std::wstring error;
    if (!read_generation_journal(root, phase, completed, artifacts, error)) {
        return {false, std::move(error)};
    }
    if (phase == "committed") {
        for (const auto& artifact : artifacts) {
            std::uint64_t size{};
            Sha256 digest{};
            if (!safe_generation_parent(root, artifact.destination_scope, artifact.relative_path, false, error) ||
                !safe_component(artifact.destination, false, error) ||
                !sha256_file(artifact.destination, size, digest) ||
                digest != artifact.output_sha256) {
                return {false, L"committed installation generation digest mismatch"};
            }
        }
    } else {
        for (std::size_t index = artifacts.size(); index-- > 0;) {
            const auto& artifact = artifacts[index];
            const bool rollback_exists = fs::exists(artifact.rollback, ec);
            if (ec) return {false, L"cannot inspect generation rollback"};
            if (rollback_exists) {
                if (!safe_component(artifact.rollback, false, error)) {
                    return {false, std::move(error)};
                }
                // Preserve the rollback until the journal is retired so an
                // interrupted recovery can repeat this copy idempotently.
                if (!safe_generation_parent(root, artifact.destination_scope, artifact.relative_path,
                                            true, error)) return {false, std::move(error)};
                DeleteFileW(artifact.destination.c_str());
                if (!CopyFileW(artifact.rollback.c_str(), artifact.destination.c_str(), TRUE)) {
                    return {false, L"cannot restore generation rollback"};
                }
            } else if (!artifact.had_destination) {
                const bool destination_exists = fs::exists(artifact.destination, ec);
                if (ec) return {false, L"cannot inspect absent generation destination"};
                if (destination_exists) {
                    const bool staged_exists = fs::exists(artifact.staged, ec);
                    if (ec) return {false, L"cannot inspect staged generation ownership proof"};
                    if (!staged_exists) {
                        return {false, L"generation journal lost absent-destination ownership proof"};
                    }
                    bool owned{};
                    if (!safe_component(artifact.destination, false, error) ||
                        !safe_component(artifact.staged, false, error) ||
                        !same_generation_file(artifact.destination, artifact.staged, owned, error)) {
                        return {false, std::move(error)};
                    }
                    if (owned && !DeleteFileW(artifact.destination.c_str())) {
                        return {false, L"cannot remove owned absent generation destination"};
                    }
                }
            } else if (completed > index) {
                return {false, L"generation journal lost an expected rollback"};
            }
            remove_empty_generation_parents(root, artifact.destination_scope, artifact.relative_path);
        }
    }
    if (!DeleteFileW(journal.c_str()) && GetLastError() != ERROR_FILE_NOT_FOUND) {
        return {false, L"cannot retire installation generation journal"};
    }
    // Keep the original bytes and hard-link ownership proofs until recovery is final.
    for (const auto& artifact : artifacts) {
        DeleteFileW(artifact.staged.c_str());
        DeleteFileW(artifact.rollback.c_str());
    }
    DeleteFileW((root / L".installation-generation.journal.tmp").c_str());
    return {true, {}};
}

}  // namespace

GenerationTransactionResult recover_installation_generation(
    const std::wstring& destination_root) {
    try {
        const fs::path root(destination_root);
        std::wstring error;
        if (!absolute_normal(root)) {
            return {false, L"generation destination root is unsafe"};
        }
        std::error_code ec;
        if (!fs::exists(root, ec)) {
            return ec ? GenerationTransactionResult{false, L"cannot inspect generation destination root"}
                      : GenerationTransactionResult{true, {}};
        }
        if (!safe_component(root, true, error)) {
            return {false, error.empty() ? L"generation destination root is unsafe" :
                                           std::move(error)};
        }
        InstallMutex mutex;
        if (!mutex.acquire(error)) return {false, std::move(error)};
        return recover_generation(root);
    } catch (const std::exception& exception) {
        return {false, L"generation recovery failed: " + widen_ascii(exception.what())};
    }
}

bool validate_locale_overlay(std::string_view bytes, const ZlibApi& zlib, std::wstring& error) {
    constexpr std::uint32_t max_size = 128u * 1024 * 1024;
    constexpr std::uint32_t header_size = 16, entry_size = 24;
    const auto fail = [&] {
        error = L"invalid SFHPAK01 locale archive";
        return false;
    };
    if (bytes.size() < header_size || bytes.size() > max_size || !bytes.starts_with("SFHPAK01"))
        return fail();
    const auto read = [&](std::size_t offset) {
        std::uint32_t value{};
        std::memcpy(&value, bytes.data() + offset, sizeof(value));
        return value;
    };
    const auto align = [](std::uint32_t value) { return (value + 15u) & ~15u; };
    const auto count = read(8), data_start = read(12);
    if (count == 0 || count > 4096) return fail();
    auto key_cursor = header_size + entry_size * count;
    if (key_cursor > data_start || data_start > bytes.size()) return fail();
    auto data_cursor = data_start;
    std::uint64_t decoded_total = 0;
    std::string_view previous_key;
    std::vector<std::byte> decoded;
    constexpr std::array<std::string_view, 7> containers{
        "common", "s1", "s2", "s1_stub", "s2_stub", "s3_stub", "s4_stub"};
    for (std::uint32_t index = 0; index < count; ++index) {
        const auto row = header_size + entry_size * index;
        const auto key_size = read(row + 4), offset = read(row + 8);
        const auto stored_size = read(row + 12), size = read(row + 16), codec = read(row + 20);
        decoded_total += size;
        if (read(row) != key_cursor || !key_size || key_size > 255 || key_size > data_start - key_cursor ||
            offset != align(data_cursor) || offset > bytes.size() || !stored_size ||
            stored_size > bytes.size() - offset || !size || decoded_total > max_size) return fail();
        const auto key = bytes.substr(key_cursor, key_size);
        if (key <= previous_key || key.find_first_not_of(
                "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_.-/") != key.npos) return fail();
        auto part = key;
        const auto first_slash = part.find('/');
        if (first_slash != part.npos && std::ranges::find(containers, part.substr(0, first_slash)) == containers.end())
            return fail();
        for (;;) {
            const auto slash = part.find('/');
            const auto component = part.substr(0, slash);
            if (component.empty() || component.front() == '.' || component.back() == '.') return fail();
            if (slash == part.npos) break;
            part.remove_prefix(slash + 1);
        }
        if (codec == 0) {
            if (stored_size != size) return fail();
        } else if (codec != 1 || key.ends_with(".inkcontent") || key == "runtime-layouts.rlb" ||
                   !zlib.decompress(std::as_bytes(std::span(bytes.substr(offset, stored_size))), size, decoded)) {
            return fail();
        }
        previous_key = key;
        key_cursor += key_size;
        data_cursor = offset + stored_size;
    }
    return (align(key_cursor) == data_start && data_cursor == bytes.size()) || fail();
}

GenerationTransactionResult publish_locale_overlay(const std::wstring& game_root,
                                                    const std::vector<GenerationArtifact>& artifacts) {
    bool has_overlay = false;
    bool has_update_manifest = false;
    for (const auto& artifact : artifacts) {
        if (artifact.destination != GenerationDestination::resource_root)
            return {false, L"invalid locale overlay publication"};
        if (artifact.relative_path == locale_overlay_path) has_overlay = true;
        else if (artifact.relative_path == locale_update_manifest_path) has_update_manifest = true;
        else if (!artifact.relative_path.starts_with("mods/textures/zh/"))
            return {false, L"invalid locale overlay publication"};
    }
    if (!has_overlay || !has_update_manifest) return {false, L"locale overlay and update manifest are required"};
    return commit_installation_generation(game_root, artifacts);
}

GenerationTransactionResult commit_installation_generation(
    const std::wstring& destination_root,
    const std::vector<GenerationArtifact>& artifacts,
    GenerationCheckpoint callback,
    void* context) {
    try {
        const fs::path root(destination_root);
        std::wstring error;
        if (!absolute_normal(root) || !safe_component(root, true, error) || artifacts.empty()) {
            return {false, error.empty() ? L"generation artifact set is empty" : std::move(error)};
        }
        InstallMutex mutex;
        if (!mutex.acquire(error)) return {false, std::move(error)};
        const auto recovered = recover_generation(root);
        if (!recovered.ok) return recovered;
        std::vector<std::string> relative_paths;
        for (const auto& artifact : artifacts) {
            const std::string destination_key = std::string(generation_scope_name(artifact.destination)) +
                ":" + artifact.relative_path;
            if (!valid_generation_destination(artifact.destination, artifact.relative_path) ||
                (artifact.destination == GenerationDestination::game_root && generation_name_equal(artifact.relative_path,
                                      ".installation-generation.journal") ||
                 artifact.destination == GenerationDestination::game_root && generation_name_equal(artifact.relative_path,
                                      ".installation-generation.journal.tmp")) ||
                !add_generation_name(relative_paths, destination_key)) {
                return {false, L"generation artifact path is unsafe"};
            }
        }
        std::vector<std::string> staged_names;
        std::vector<PendingGenerationArtifact> pending;
        pending.reserve(artifacts.size());
        const auto sequence = std::to_wstring(GetTickCount64());
        for (std::size_t index = 0; index < artifacts.size(); ++index) {
            const auto& requested = artifacts[index];
            const fs::path staged(requested.staged_path);
            std::string staged_name;
            if (!absolute_normal(staged) ||
                !equals_ignore_case(staged.parent_path().wstring(), root.wstring()) ||
                !safe_component(staged, false, error) ||
                !ascii_filename(staged, staged_name) ||
                !add_generation_name(staged_names, staged_name) ||
                std::ranges::any_of(artifacts, [&](const GenerationArtifact& artifact) {
                    return artifact.destination == GenerationDestination::game_root &&
                        generation_name_equal(artifact.relative_path, staged_name);
                }) || generation_name_equal(staged_name, ".installation-generation.journal.tmp")) {
                return {false, error.empty() ? L"generation artifact path is unsafe" : std::move(error)};
            }
            std::uint64_t staged_size{};
            Sha256 staged_hash{};
            if (!sha256_file(staged, staged_size, staged_hash) ||
                staged_hash != requested.output_sha256) {
                return {false, L"generation artifact digest mismatch before swap"};
            }
            PendingGenerationArtifact item;
            item.relative_path = requested.relative_path;
            item.destination_scope = requested.destination;
            item.destination = generation_destination_root(root, requested.destination) /
                widen_ascii(requested.relative_path);
            item.staged = staged;
            item.rollback = root / (L".sfh-generation-" + sequence + L"-" +
                std::to_wstring(index) + L".rollback");
            item.had_destination = fs::exists(item.destination);
            if (fs::exists(item.rollback) ||
                (item.had_destination &&
                 !safe_generation_parent(root, item.destination_scope, item.relative_path, false, error)) ||
                (item.had_destination && !safe_component(item.destination, false, error))) {
                return {false, error.empty() ? L"generation rollback path already exists" :
                                               std::move(error)};
            }
            item.output_sha256 = requested.output_sha256;
            pending.push_back(std::move(item));
        }
        for (std::size_t index = 0; index < artifacts.size(); ++index) {
            const auto& precondition = artifacts[index].destination_precondition;
            if (precondition.kind == GenerationDestinationPrecondition::none) continue;
            const auto& item = pending[index];
            std::error_code destination_error;
            const bool destination_exists = fs::exists(item.destination, destination_error);
            if (destination_error) {
                return {false, L"cannot inspect generation destination precondition"};
            }
            if (precondition.kind == GenerationDestinationPrecondition::absent) {
                if (destination_exists) {
                    return {false, L"generation destination precondition mismatch"};
                }
                continue;
            }
            if (precondition.kind != GenerationDestinationPrecondition::exists ||
                !destination_exists || !safe_component(item.destination, false, error)) {
                return {false, L"generation destination precondition mismatch"};
            }
            std::uint64_t destination_size{};
            Sha256 destination_hash{};
            if (!sha256_file(item.destination, destination_size, destination_hash) ||
                destination_hash != precondition.sha256) {
                return {false, L"generation destination precondition mismatch"};
            }
        }
        std::size_t artifact_index{};
        std::erase_if(pending, [&](const PendingGenerationArtifact& item) {
            const auto& requested = artifacts[artifact_index++];
            if (!requested.reuse_identical_destination) return false;
            std::uint64_t size{};
            Sha256 digest{};
            if (item.had_destination && sha256_file(item.destination, size, digest) &&
                digest == item.output_sha256) return true;

            const HANDLE staged = CreateFileW(item.staged.c_str(), GENERIC_WRITE, FILE_SHARE_READ,
                nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
            if (staged == INVALID_HANDLE_VALUE) {
                error = L"cannot open staged generation artifact for flush";
                return false;
            }
            if (!FlushFileBuffers(staged)) error = L"cannot flush staged generation artifact";
            CloseHandle(staged);
            return false;
        });
        if (!error.empty()) return {false, std::move(error)};
        if (pending.empty()) return {true, {}};
        if (!write_generation_journal(root, "verified", 0, pending, error)) {
            return {false, std::move(error)};
        }
        const auto preserve = [&](const PendingGenerationArtifact& item) {
            if (!safe_generation_parent(root, item.destination_scope, item.relative_path, true, error)) {
                return false;
            }
            if (item.had_destination &&
                !MoveFileExW(item.destination.c_str(), item.rollback.c_str(), MOVEFILE_WRITE_THROUGH)) {
                error = L"cannot preserve generation rollback";
                return false;
            }
            return true;
        };
        if (!callback && !std::ranges::all_of(pending, preserve)) {
            return {false, std::move(error)};
        }
        // The batch publishes after all rollbacks are durable. Explicit
        // checkpoints retain their per-file before/after ordering.
        if (!callback && !write_generation_journal(root, "swapping", pending.size(), pending, error)) {
            return {false, std::move(error)};
        }
        for (std::size_t index = 0; index < pending.size(); ++index) {
            const auto& item = pending[index];
            std::wstring relative;
            if (callback) {
                relative = widen_ascii(item.relative_path);
                if (!callback(L"before:" + relative, context))
                    return {false, L"generation transaction interrupted before " + relative};
                if (!preserve(item) || !write_generation_journal(root, "swapping", index, pending, error))
                    return {false, std::move(error)};
            }
            const bool published = item.had_destination
                ? MoveFileExW(item.staged.c_str(), item.destination.c_str(), MOVEFILE_WRITE_THROUGH) != FALSE
                : CreateHardLinkW(item.destination.c_str(), item.staged.c_str(), nullptr) != FALSE;
            if (!published) return {false, L"cannot commit generation artifact"};
            if (callback) {
                if (!write_generation_journal(root, "swapping", index + 1, pending, error))
                    return {false, std::move(error)};
                if (!callback(L"after:" + relative, context))
                    return {false, L"generation transaction interrupted after " + relative};
            }
        }
        if (!write_generation_journal(root, "committed", pending.size(), pending, error)) {
            return {false, std::move(error)};
        }
        return recover_generation(root);
    } catch (const std::exception& exception) {
        return {false, L"generation transaction failed: " + widen_ascii(exception.what())};
    }
}

}

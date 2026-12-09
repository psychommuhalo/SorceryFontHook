#include "sfh/install_transaction.h"
#include "sfh/obb_archive.h"

#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#include "sfh/native_archive_io.h"
#include "sfh/install_state_reader.h"
#include <tlhelp32.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <future>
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
        if (owned_) ReleaseMutex(handle_);
        if (handle_) CloseHandle(handle_);
    }
    InstallMutex(const InstallMutex&) = delete;
    InstallMutex& operator=(const InstallMutex&) = delete;

    bool acquire(std::wstring& error) {
        handle_ = CreateMutexW(nullptr, FALSE, install_mutex_name);
        if (!handle_) {
            error = L"cannot create installation mutex (Win32 " + std::to_wstring(GetLastError()) + L")";
            return false;
        }
        const DWORD waited = WaitForSingleObject(handle_, INFINITE);
        if (waited != WAIT_OBJECT_0 && waited != WAIT_ABANDONED) {
            error = L"cannot acquire installation mutex (Win32 " + std::to_wstring(GetLastError()) + L")";
            return false;
        }
        owned_ = true;
        return true;
    }

private:
    HANDLE handle_{};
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

bool validate_paths(const InstallPaths& paths, bool backup_may_not_exist, std::wstring& error) {
    const fs::path game(paths.game_root);
    const fs::path launcher(paths.launcher_path);
    const fs::path resources(paths.resource_root);
    const fs::path backup(paths.backup_root);
    if (!absolute_normal(game) || !absolute_normal(launcher) || !absolute_normal(resources) ||
        !absolute_normal(backup) || !equals_ignore_case(backup.wstring(), (game / L"backup").wstring()) ||
        !beneath(launcher, game) || !beneath(resources, game)) {
        error = L"installer paths must be absolute and beneath the game directory";
        return false;
    }
    if (!safe_component(game, true, error) || !safe_component(launcher, false, error) ||
        !safe_component(resources, true, error)) return false;
    if (!backup_may_not_exist || fs::exists(backup)) {
        if (!safe_component(backup, true, error)) return false;
    }
    return true;
}

std::string format_hash(const Sha256& hash) {
    return hex_digest(hash, true);
}

bool sha256_text(std::string_view bytes, Sha256& digest) {
    return sha256_bytes(std::as_bytes(std::span(bytes)), digest);
}
bool matches(const fs::path& root, const InstallFile& file) {
    std::uint64_t size{};
    Sha256 hash{};
    return sha256_file(root / fs::path(file.relative_path), size, hash) &&
        size == file.size && hash == file.hash;
}

bool matches_path(const fs::path& path, const InstallFile& file) {
    std::uint64_t size{};
    Sha256 hash{};
    return sha256_file(path, size, hash) && size == file.size && hash == file.hash;
}

InstallFile describe(const fs::path& path, std::string relative);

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

bool observe_vanilla_inputs(const InstallPaths& paths, const InstallManifest& manifest,
                            std::vector<InstallFile>& observed, std::wstring& error) {
    const fs::path game(paths.game_root);
    const fs::path exe = game / fs::path(manifest.game.relative_path);
    if (!safe_component(exe, false, error) || !validate_game_executable(exe, error)) return false;
    InstallFile game_file = describe(exe, manifest.game.relative_path);
    if (game_file.relative_path.empty()) { error = L"cannot describe game executable"; return false; }
    observed.push_back(game_file);
    for (const auto& obb : manifest.obbs) {
        const fs::path path = game / fs::path(obb.original.relative_path);
        if (!safe_component(path, false, error)) return false;
        const auto parsed = inspect_obb(path.wstring());
        if (!parsed.ok) { error = parsed.error; return false; }
        for (const auto& replacement : obb.replacements) {
            const auto found = std::find_if(parsed.entries.begin(), parsed.entries.end(), [&](const ObbEntry& e) {
                return e.name == replacement.entry_name;
            });
            if (found == parsed.entries.end()) { error = L"required OBB entry is missing"; return false; }
        }
        auto file = describe(path, obb.original.relative_path);
        if (file.relative_path.empty()) { error = L"cannot describe original OBB"; return false; }
        observed.push_back(std::move(file));
    }
    const fs::path zlib = game / fs::path(manifest.zlib.relative_path);
    return safe_component(zlib, false, error) && validate_zlib_image(zlib, error);
}

std::wstring widen_ascii(std::string_view value);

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

void append_replacement_identity(std::string& bytes, const InstallObb& obb) {
    bytes += "obb\t" + obb.original.relative_path + "\n";
    for (const auto& replacement : obb.replacements) {
        bytes += "replace\t" + obb.original.relative_path + '\t' + replacement.entry_name + '\t' +
            replacement.payload.relative_path + '\t' + std::to_string(replacement.payload.size) + '\t' +
            format_hash(replacement.payload.hash) + '\t' + std::to_string(replacement.decoded_size) + '\t' +
            format_hash(replacement.decoded_hash) + '\t' + (replacement.compressed ? "zlib" : "raw") + '\n';
    }
}

bool manifest_identity(const InstallManifest& manifest, Sha256& digest) {
    std::string bytes = "sorcery-font-hook-install-manifest-identity/v1\nrelease\t" +
        std::to_string(manifest.release) + "\n";
    bytes += "game\t" + manifest.game.relative_path + "\n";
    bytes += "zlib\t" + manifest.zlib.relative_path + "\n";
    for (const auto& obb : manifest.obbs) append_replacement_identity(bytes, obb);
    return sha256_text(bytes, digest);
}

std::string obb_replacement_hash(const InstallObb& obb) {
    std::string bytes;
    append_replacement_identity(bytes, obb);
    Sha256 digest{};
    return sha256_text(bytes, digest) ? format_hash(digest) : std::string{};
}

bool profile_identity(const InstallManifest& manifest, std::string_view profile, Sha256& digest) {
    if (profile != original_profile && profile != zh_cn_profile) return false;
    Sha256 manifest_hash{};
    if (!manifest_identity(manifest, manifest_hash)) return false;
    return sha256_text("sorcery-font-hook-active-profile-identity/v1\nprofile\t" +
                           std::string(profile) + "\nmanifest\t" + format_hash(manifest_hash) + "\n",
                       digest);
}

bool payload_tree_identity(const InstallPaths& paths, const InstallManifest& manifest,
                           Sha256& digest, std::wstring& error) {
    std::vector<InstallFile> payloads;
    for (const auto& obb : manifest.obbs) {
        for (const auto& replacement : obb.replacements) {
            if (!matches_path(fs::path(paths.resource_root) / fs::path(replacement.payload.relative_path),
                              replacement.payload)) {
                error = L"payload hash mismatch: " + widen_ascii(replacement.payload.relative_path);
                return false;
            }
            payloads.push_back(replacement.payload);
        }
    }
    std::sort(payloads.begin(), payloads.end(), [](const InstallFile& left, const InstallFile& right) {
        return left.relative_path < right.relative_path;
    });
    std::string bytes = "sorcery-font-hook-payload-tree/v1\n";
    for (std::size_t index = 0; index < payloads.size(); ++index) {
        if (index != 0 && payloads[index - 1].relative_path == payloads[index].relative_path) {
            error = L"payload tree has duplicate path";
            return false;
        }
        append_file_identity(bytes, "payload", payloads[index]);
    }
    if (!sha256_text(bytes, digest)) {
        error = L"cannot hash payload tree identity";
        return false;
    }
    return true;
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

bool state_layout_matches_manifest(const InstallState& state, const InstallManifest& manifest,
                                   std::wstring& error) {
    if (state.schema_version >= 2 &&
        state.active_profile != original_profile && state.active_profile != zh_cn_profile) {
        error = L"state active profile is not supported";
        return false;
    }
    const auto expected_originals = originals(manifest);
    if (state.originals.size() != expected_originals.size()) {
        error = L"state original baseline has an unexpected file count";
        return false;
    }
    for (std::size_t index = 0; index < expected_originals.size(); ++index) {
        if (state.originals[index].relative_path != expected_originals[index].relative_path) {
            error = L"state original baseline does not match the manifest";
            return false;
        }
    }
    std::vector<std::string> expected_installed;
    for (const auto& obb : manifest.obbs) expected_installed.push_back(obb.original.relative_path);
    expected_installed.push_back(manifest.game.relative_path);
    if (state.installed.size() > expected_installed.size()) {
        error = L"state installed set has an unexpected file count";
        return false;
    }
    for (std::size_t index = 0; index < state.installed.size(); ++index) {
        if (state.installed[index].relative_path != expected_installed[index]) {
            error = L"state installed set has an unexpected file order";
            return false;
        }
    }
    if (state.schema_version >= 2 && state.active_profile == original_profile) {
        if (state.installed.size() != expected_installed.size()) {
            error = L"original profile state is missing a complete installed set";
            return false;
        }
        for (std::size_t index = 0; index < manifest.obbs.size(); ++index) {
            if (!same_file(state.installed[index], state.originals[index + 1])) {
                error = L"original profile state does not preserve the original OBB identity";
                return false;
            }
        }
        const auto& proxy = state.installed.back();
        if (proxy.relative_path != manifest.game.relative_path || proxy.hash != state.proxy_hash) {
            error = L"original profile state does not bind the launcher proxy";
            return false;
        }
    }
    return true;
}

bool verify_original_set(const fs::path& root, const std::vector<InstallFile>& files,
                         std::wstring& error) {
    for (const auto& file : files) {
        if (!matches(root, file)) { error = L"original file hash mismatch: " + widen_ascii(file.relative_path); return false; }
    }
    return true;
}

bool verified_proxy_layout(const InstallPaths& paths, const InstallManifest& manifest,
                           const InstallState& state) {
    const auto proxy = std::find_if(state.installed.begin(), state.installed.end(),
        [&](const InstallFile& file) {
            return file.relative_path == manifest.game.relative_path;
        });
    const fs::path game(paths.game_root);
    const auto original = std::find_if(state.originals.begin(), state.originals.end(), [&](const InstallFile& file) {
        return file.relative_path == manifest.game.relative_path;
    });
    return proxy != state.installed.end() && original != state.originals.end() && proxy->hash == state.proxy_hash &&
        matches_path(game / fs::path(proxy->relative_path), *proxy) &&
        matches_path(game / original_game_name, *original);
}

bool verified_steam_restored_layout(const InstallPaths& paths,
                                    const InstallManifest& manifest,
                                    const InstallState* state = nullptr) {
    const fs::path game(paths.game_root);
    const InstallFile* original = state ? [&]() -> const InstallFile* {
        const auto it = std::find_if(state->originals.begin(), state->originals.end(), [&](const InstallFile& f) {
            return f.relative_path == manifest.game.relative_path;
        }); return it == state->originals.end() ? nullptr : &*it;
    }() : nullptr;
    const InstallFile& expected = original ? *original : manifest.game;
    return matches_path(game / fs::path(manifest.game.relative_path), expected) &&
        matches_path(game / original_game_name, expected);
}

bool verified_committed_files(const InstallPaths& paths, const InstallManifest& manifest,
                              const InstallState& state, bool allow_steam_restored,
                              std::wstring& error) {
    if (state.schema_version < 2 || state.phase != "committed" ||
        !state_layout_matches_manifest(state, manifest, error) ||
        state.installed.size() != manifest.obbs.size() + 1 ||
        !verify_original_set(paths.backup_root, state.originals, error)) {
        if (error.empty()) error = L"committed installation layout is incomplete";
        return false;
    }
    const fs::path game(paths.game_root);
    for (std::size_t index = 0; index < manifest.obbs.size(); ++index) {
        if (!matches_path(game / fs::path(state.installed[index].relative_path),
                          state.installed[index])) {
            error = L"committed installation OBB does not match its journal";
            return false;
        }
    }
    if (!verified_proxy_layout(paths, manifest, state) &&
        (!allow_steam_restored || !verified_steam_restored_layout(paths, manifest, &state))) {
        error = L"committed installation launcher does not match its journal";
        return false;
    }
    return true;
}

bool verify_state_identity(const InstallPaths& paths, const InstallManifest& manifest,
                           const InstallState& state, std::wstring& error) {
    if (state.schema_version < 2 || state.base != "original" ||
        !state_layout_matches_manifest(state, manifest, error)) {
        if (error.empty()) error = L"state identity is not supported";
        return false;
    }
    Sha256 manifest_hash{};
    Sha256 payload_hash{};
    if (!profile_identity(manifest, state.active_profile, manifest_hash)) {
        if (error.empty()) error = L"cannot verify state identity";
        return false;
    }
    bool manifest_matches = state.active_manifest_sha256 == manifest_hash;
    if (!manifest_matches && state.active_profile == zh_cn_profile) {
        Sha256 legacy_manifest_hash{};
        manifest_matches = manifest_identity(manifest, legacy_manifest_hash) &&
            state.active_manifest_sha256 == legacy_manifest_hash;
    }
    if (!manifest_matches) {
        error = L"state identity hash mismatch";
        return false;
    }
    if (!payload_tree_identity(paths, manifest, payload_hash, error)) return false;
    if (state.payload_tree_sha256 != payload_hash) {
        error = L"state identity hash mismatch";
        return false;
    }
    return true;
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

std::string committed_file_identity(const InstallPaths& paths, const InstallManifest& manifest,
                                    const InstallState& state) {
    std::wstring error;
    Sha256 manifest_hash{};
    if (state.phase != "committed" || state.schema_version < 2 || state.base != "original" ||
        state.release != manifest.release || !state_layout_matches_manifest(state, manifest, error) ||
        state.installed.size() != manifest.obbs.size() + 1 ||
        !profile_identity(manifest, state.active_profile, manifest_hash) ||
        manifest_hash != state.active_manifest_sha256 || state.installed.back().hash != state.proxy_hash) {
        return {};
    }
    std::string identity = "v2," + format_hash(manifest_hash) + format_hash(state.payload_tree_sha256) + ",";
    for (const auto& obb : manifest.obbs) {
        const auto hash = obb_replacement_hash(obb);
        if (hash.empty()) return {};
        identity += hash;
    }
    identity += ',';
    const fs::path game(paths.game_root);
    const fs::path backup(paths.backup_root);
    const fs::path resources(paths.resource_root);
    struct FileIdentityInput {
        const fs::path& root;
        const InstallFile& file;
        bool obb;
    };
    std::vector<FileIdentityInput> files;
    for (std::size_t i = 0; i < state.originals.size(); ++i) {
        files.push_back({backup, state.originals[i], i != 0});
    }
    for (std::size_t i = 0; i < state.installed.size(); ++i) {
        files.push_back({game, state.installed[i], i < manifest.obbs.size()});
    }
    auto original_exe = state.originals.front();
    original_exe.relative_path = "Sorcery!.original.exe";
    files.push_back({game, original_exe, false});
    for (const auto& obb : manifest.obbs)
        for (const auto& replacement : obb.replacements) files.push_back({resources, replacement.payload, false});
    const auto read_files = [&](std::size_t begin, std::size_t end, std::string& output) {
        output.reserve(output.size() + (end - begin) * 128);
        for (std::size_t i = begin; i < end; ++i) {
            const auto& [root, file, obb] = files[i];
            if (!append_disk_identity(root / fs::path(file.relative_path), file, obb, output)) return false;
        }
        return true;
    };
    if (files.size() < 24) {
        if (!read_files(0, files.size(), identity)) return {};
        return identity;
    }
    // Join each group before releasing the manifest paths captured by the workers.
    constexpr std::size_t group_count = 6;
    std::array<std::future<std::string>, group_count - 1> pending;
    for (std::size_t group = 1; group < group_count; ++group) {
        pending[group - 1] = std::async(std::launch::async, [&, group] {
            std::string output;
            if (!read_files(files.size() * group / group_count,
                            files.size() * (group + 1) / group_count, output)) output.clear();
            return output;
        });
    }
    if (!read_files(0, files.size() / group_count, identity)) return {};
    for (auto& group : pending) {
        const auto output = group.get();
        if (output.empty()) return {};
        identity += output;
    }
    return identity;
}

bool migrate_legacy_state(const InstallPaths& paths, const InstallManifest& manifest,
                          InstallState& state, std::wstring& error) {
    if (state.schema_version != 1) return true;
    if (!state_layout_matches_manifest(state, manifest, error) ||
        !verify_original_set(paths.backup_root, state.originals, error)) {
        return false;
    }
    Sha256 manifest_hash{};
    Sha256 payload_hash{};
    if (!profile_identity(manifest, zh_cn_profile, manifest_hash) ||
        !payload_tree_identity(paths, manifest, payload_hash, error)) {
        if (error.empty()) error = L"cannot migrate legacy state identity";
        return false;
    }
    state.schema_version = 2;
    state.base = "original";
    state.active_profile = std::string(zh_cn_profile);
    state.active_manifest_sha256 = manifest_hash;
    state.payload_tree_sha256 = payload_hash;
    state.generation = 1;
    state.operation = state.phase == "restoring" ? "recover" : "install";
    if (!write_install_state_atomic(paths.backup_root, state, error)) return false;
    return true;
}

bool copy_verified(const fs::path& source, const fs::path& destination,
                   const InstallFile& expected, std::wstring& error) {
    std::error_code ec;
    fs::create_directories(destination.parent_path(), ec);
    if (ec || !CopyFileW(source.c_str(), destination.c_str(), TRUE) ||
        !matches_path(destination, expected)) {
        error = L"cannot create verified copy: " + destination.wstring();
        return false;
    }
    return true;
}

std::string phase_name(InstallPhase phase) {
    switch (phase) {
    case InstallPhase::backing_up: return "backing_up";
    case InstallPhase::staged: return "staged";
    case InstallPhase::committing_obbs: return "committing_obbs";
    case InstallPhase::committing_proxy: return "committing_proxy";
    case InstallPhase::committed: return "committed";
    case InstallPhase::restoring: return "restoring";
    }
    return {};
}

std::string operation_name(InstallOperation operation) {
    switch (operation) {
    case InstallOperation::install: return "install";
    case InstallOperation::recover: return "recover";
    case InstallOperation::repair: return "repair";
    case InstallOperation::uninstall: return "uninstall";
    case InstallOperation::switch_profile: return "switch";
    }
    return {};
}

InstallPhase parse_phase(std::string_view phase) {
    if (phase == "backing_up") return InstallPhase::backing_up;
    if (phase == "staged") return InstallPhase::staged;
    if (phase == "committing_obbs") return InstallPhase::committing_obbs;
    if (phase == "committing_proxy") return InstallPhase::committing_proxy;
    if (phase == "committed") return InstallPhase::committed;
    return InstallPhase::restoring;
}

bool write_phase(const InstallPaths& paths, InstallState& state, InstallPhase phase,
                 std::wstring& error) {
    state.phase = phase_name(phase);
    return write_install_state_atomic(paths.backup_root, state, error);
}

bool write_operation_phase(const InstallPaths& paths, InstallState& state,
                           InstallOperation operation, InstallPhase phase,
                           std::wstring& error) {
    state.operation = operation_name(operation);
    state.phase = phase_name(phase);
    return write_install_state_atomic(paths.backup_root, state, error);
}

std::wstring rollback_name(const InstallState& state, std::string_view relative) {
    return L".SorceryFontHook." + widen_ascii(state.transaction_id) + L"." +
        fs::path(relative).filename().wstring() + L".rollback";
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

bool retire_official_distance_fonts(const InstallPaths& paths, std::wstring& error) {
    // Exact members of the 2026-12-08 SorceryFontHook261208.zip player release.
    static constexpr struct {
        const wchar_t* name;
        std::uint64_t size;
        std::string_view sha256;
    } official[] = {
        {L"zh_Baskerville.font", 151652, "4a63b54014bc834e486cd6a11660b4c551e0758324e137e60d80b86526890dbb"},
        {L"zh_Baskerville.ktx", 16598721, "a77a8105a627831203ef97a39e06edef2820fe291b1d30fb8e3e0d08a6acbf08"},
        {L"zh_BaskervilleBold.font", 151460, "17ed260e4083b35b4e4ee474a22dc6c7f566284862a48700a8231316815ee085"},
        {L"zh_BaskervilleBold.ktx", 16631913, "017009cb8ab1d58622be709772b822bf7c5a2e75cd55ee320ba41e09b1d783f6"},
        {L"zh_BaskervilleBoldItalic.font", 151880, "093214190159667dc443341054cbdd7b070e6792ee8add557852b51d1859de68"},
        {L"zh_BaskervilleBoldItalic.ktx", 17651605, "f68d0c2feb0af221f5b743fd0187c3b547717dee23b5c12cd0ddfcb6dca8ffb0"},
        {L"zh_BaskervilleItalic.font", 151316, "20d20e731ad3ec87e9a5ec5e394a80188edf9c98da771549264ccb1248be4a1c"},
        {L"zh_BaskervilleItalic.ktx", 12983963, "166340d920e9c5743c2d77c17ffb44deb3e07c2ef4a65cdb0ac4a59ead2e3f82"},
        {L"zh_Helvetica.font", 147628, "2ca449a9a05fd78530670e9e1a691389977bc1ebd50008c65587b66c5b461430"},
        {L"zh_Helvetica.ktx", 12513671, "5354137e4385a92e3efc0d9df892f63406003790b483741aa8dfd5c830236078"},
        {L"zh_HelveticaBold.font", 147628, "6f25d166ec9390b3b93930b23d011cdc92c9bd1cb7acc929b1e03e65d9b47edd"},
        {L"zh_HelveticaBold.ktx", 13237706, "6698e2ec0dda18b53989f6116db7b8cc2c5d2d3e96e665da1006d596014246ac"},
        {L"zh_HelveticaOblique.font", 147988, "0a82506b2ad943badee43d62383310397fefb0a20c172c4e4f26f7bd109a8f80"},
        {L"zh_HelveticaOblique.ktx", 15760278, "fc94cd0cf902ba1b5b895f4aca491eca67a0143021c48bef7569ed68173d14a8"},
        {L"zh_Journal.font", 155992, "079c7adb75674f52f708373b70445caf5e90d9498978356da05c42a3deff3f9b"},
        {L"zh_Journal.ktx", 12481388, "e0720b2c690e2f10334f32a97a3669bd7db045abd8b69be019c03aa10595b2a7"},
        {L"zh_ShangriLaNF.font", 148420, "71e6f070344ce81b58f9632342d6c0e2502e17e1201080198f492c0d443510e5"},
        {L"zh_ShangriLaNF.ktx", 14451107, "d2220780ee48f305f1ab2c5af698e4daa3b868ebda482ffd27644e6ce6e56aa9"},
    };
    struct Handle {
        HANDLE value{INVALID_HANDLE_VALUE};
        ~Handle() { if (value != INVALID_HANDLE_VALUE) CloseHandle(value); }
    };
    const auto missing = [](DWORD code) { return code == ERROR_FILE_NOT_FOUND || code == ERROR_PATH_NOT_FOUND; };
    const auto fail = [&](const fs::path& path) {
        error = L"cannot retire old player font at: " + path.wstring();
        return false;
    };
    auto game = fs::path(paths.game_root).make_preferred();
    const auto resources = game / L"SorceryFontHook";
    if (!equals_ignore_case(resources.wstring(), fs::path(paths.resource_root).make_preferred().wstring())) return true;
    const auto mods = resources / L"mods";
    const auto fonts = mods / L"fonts";
    const auto distance = fonts / L"distance";
    const std::array parents{game, resources, mods, fonts, distance};
    std::array<Handle, parents.size()> directories;
    constexpr DWORD open_flags = FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT;
    // Hold each directory without delete sharing so the path cannot be swapped during cleanup.
    for (std::size_t index = 0; index < parents.size(); ++index) {
        const auto& path = parents[index];
        auto& directory = directories[index].value;
        directory = CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                nullptr, OPEN_EXISTING, open_flags, nullptr);
        if (directory == INVALID_HANDLE_VALUE) return missing(GetLastError()) || fail(path);
        BY_HANDLE_FILE_INFORMATION info{};
        if (!GetFileInformationByHandle(directory, &info)) return fail(path);
        if ((info.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) !=
            FILE_ATTRIBUTE_DIRECTORY) return true;
    }
    for (const auto& entry : official) {
        const auto path = distance / entry.name;
        // Verify and remove through the same handle, denying concurrent writes and replacement.
        const Handle file{CreateFileW(path.c_str(), GENERIC_READ | DELETE, FILE_SHARE_READ,
                                      nullptr, OPEN_EXISTING, open_flags, nullptr)};
        if (file.value == INVALID_HANDLE_VALUE) {
            if (missing(GetLastError())) continue;
            return fail(path);
        }
        BY_HANDLE_FILE_INFORMATION info{};
        if (!GetFileInformationByHandle(file.value, &info)) return fail(path);
        if ((info.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) != 0) continue;
        const auto size = (static_cast<std::uint64_t>(info.nFileSizeHigh) << 32) | info.nFileSizeLow;
        if (size != entry.size) continue;
        Sha256 hash{};
        if (!sha256_range(file.value, 0, size, hash)) return fail(path);
        if (hex_digest(hash) != entry.sha256) continue;
        FILE_DISPOSITION_INFO remove{TRUE};
        if (!SetFileInformationByHandle(file.value, FileDispositionInfo, &remove, sizeof(remove))) return fail(path);
    }
    return true;
}

bool restore_one(const InstallPaths& paths, const InstallFile& file,
                 const InstallState& state, std::wstring& error) {
    const fs::path game(paths.game_root);
    const fs::path backup(paths.backup_root);
    const fs::path destination = game / fs::path(file.relative_path);
    if (matches_path(destination, file)) {
        remove_if_exists(game / rollback_name(state, file.relative_path), error);
        return true;
    }
    if (!matches(backup, file)) {
        error = L"backup hash mismatch: " + widen_ascii(file.relative_path);
        return false;
    }
    std::error_code ec;
    fs::remove(destination, ec);
    ec.clear();
    fs::copy_file(backup / fs::path(file.relative_path), destination,
                  fs::copy_options::overwrite_existing, ec);
    if (ec || !matches_path(destination, file)) {
        error = L"cannot restore original: " + widen_ascii(file.relative_path);
        return false;
    }
    return remove_if_exists(game / rollback_name(state, file.relative_path), error);
}

InstallResult restore_all(const InstallPaths& paths, InstallState state, InstallOperation operation,
                          CommitCheckpoint callback, void* context) {
    std::wstring error;
    if (state.operation == "uninstall") operation = InstallOperation::uninstall;
    if (!write_operation_phase(paths, state, operation, InstallPhase::restoring, error))
        return failed(InstallStatus::recoverable, std::move(error));
    const auto& original_files = state.originals;
    std::vector<InstallFile> files;
    for (auto it = state.completed_swaps.rbegin(); it != state.completed_swaps.rend(); ++it) {
        const auto found = std::find_if(original_files.begin(), original_files.end(),
            [&](const InstallFile& file) { return file.relative_path == *it; });
        if (found == original_files.end())
            return failed(InstallStatus::recoverable, L"state swap is not an original file");
        files.push_back(*found);
    }
    for (auto it = original_files.rbegin(); it != original_files.rend(); ++it) {
        if (!std::ranges::any_of(files, [&](const InstallFile& file) {
                return file.relative_path == it->relative_path;
            })) {
            files.push_back(*it);
        }
    }
    for (const auto& file : files) {
        const auto path = widen_ascii(file.relative_path);
        if (!checkpoint(callback, InstallPhase::restoring, L"before:" + path, context, error))
            return failed(InstallStatus::recoverable, std::move(error));
        if (!restore_one(paths, file, state, error))
            return failed(InstallStatus::recoverable, std::move(error));
        if (!state.completed_swaps.empty() && state.completed_swaps.back() == file.relative_path) {
            state.completed_swaps.pop_back();
            if (!write_install_state_atomic(paths.backup_root, state, error))
                return failed(InstallStatus::recoverable, std::move(error));
        }
        if (!checkpoint(callback, InstallPhase::restoring, L"after:" + path, context, error))
            return failed(InstallStatus::recoverable, std::move(error));
    }
    const fs::path game(paths.game_root);
    const fs::path original_exe = game / original_game_name;
    if (fs::exists(original_exe) && !remove_if_exists(original_exe, error))
        return failed(InstallStatus::recoverable, std::move(error));
    if (!verify_original_set(game, state.originals, error))
        return failed(InstallStatus::recoverable, std::move(error));
    if (!checkpoint(callback, InstallPhase::restoring, L"before:backup", context, error))
        return failed(InstallStatus::recoverable, std::move(error));
    if (operation == InstallOperation::uninstall && !retire_official_distance_fonts(paths, error))
        return failed(InstallStatus::recoverable, std::move(error));
    std::error_code ec;
    fs::remove_all(paths.backup_root, ec);
    if (ec) return failed(InstallStatus::recoverable,
                          L"cannot delete backup: " + widen_ascii(ec.message()));
    if (!checkpoint(callback, InstallPhase::restoring, L"after:backup", context, error))
        return failed(InstallStatus::vanilla, std::move(error));
    return {true, true, InstallStatus::vanilla, {}};
}

std::vector<ObbReplacement> load_replacements(const InstallPaths& paths,
                                               const InstallObb& obb,
                                               std::wstring& error) {
    std::vector<ObbReplacement> result;
    for (const auto& item : obb.replacements) {
        const fs::path path = fs::path(paths.resource_root) / fs::path(item.payload.relative_path);
        std::ifstream input(path, std::ios::binary | std::ios::ate);
        const auto end = input.tellg();
        if (end == std::streampos{-1}) {
            error = L"cannot read payload: " + path.wstring();
            return {};
        }
        const auto length = static_cast<std::streamoff>(end);
        if (length < 0 || static_cast<std::uint64_t>(length) != item.payload.size ||
            static_cast<std::uint64_t>(length) > SIZE_MAX ||
            length > (std::numeric_limits<std::streamsize>::max)()) {
            error = L"payload size mismatch: " + path.wstring();
            return {};
        }
        ObbReplacement replacement;
        replacement.entry_name = item.entry_name;
        replacement.packed_bytes.resize(static_cast<std::size_t>(length));
        input.seekg(0, std::ios::beg);
        if (!replacement.packed_bytes.empty())
            input.read(reinterpret_cast<char*>(replacement.packed_bytes.data()),
                       static_cast<std::streamsize>(length));
        if (!input) {
            error = L"cannot read payload: " + path.wstring();
            return {};
        }
        replacement.packed_sha256 = item.payload.hash;
        replacement.decoded_size = item.decoded_size;
        replacement.decoded_sha256 = item.decoded_hash;
        replacement.compressed = item.compressed;
        result.push_back(std::move(replacement));
    }
    return result;
}

std::string next_transaction_id() {
    return std::to_string(GetCurrentProcessId()) + "-" +
        std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
}

bool active_proxy(const InstallPaths& paths, const InstallManifest& manifest,
                  const InstallState& state, InstallFile& proxy, std::wstring& error) {
    const fs::path game(paths.game_root);
    proxy = describe(game / fs::path(manifest.game.relative_path), manifest.game.relative_path);
    const auto original = std::find_if(state.originals.begin(), state.originals.end(), [&](const InstallFile& file) {
        return file.relative_path == manifest.game.relative_path;
    });
    if (proxy.relative_path.empty() || proxy.hash != state.proxy_hash ||
        original == state.originals.end() || !matches_path(game / original_game_name, *original)) {
        error = L"profile switch requires the verified launcher proxy and original executable";
        return false;
    }
    return true;
}

std::vector<InstallFile> original_profile_files(const InstallManifest& manifest,
                                                const InstallFile& proxy,
                                                const InstallState* state = nullptr) {
    std::vector<InstallFile> result;
    result.reserve(manifest.obbs.size() + 1);
    for (const auto& obb : manifest.obbs) {
        if (state) {
            const auto it = std::find_if(state->originals.begin(), state->originals.end(), [&](const InstallFile& f) {
                return f.relative_path == obb.original.relative_path;
            });
            if (it != state->originals.end()) { result.push_back(*it); continue; }
        }
        result.push_back(obb.original);
    }
    result.push_back(proxy);
    return result;
}

struct ProfileStage {
    const InstallObb* manifest{};
    fs::path temporary;
};

struct StagedProfileObb {
    InstallFile installed;
    std::wstring error;
};

StagedProfileObb stage_translated_obb(const InstallPaths& paths, const InstallObb& obb,
                                     const fs::path& temporary, const fs::path& zlib) {
    std::wstring error;
    const auto replacements = load_replacements(paths, obb, error);
    if (!error.empty()) return {{}, std::move(error)};
    const auto source = fs::path(paths.backup_root) / fs::path(obb.original.relative_path);
    const auto result = rebuild_obb(source.wstring(), temporary.wstring(), zlib.wstring(), replacements);
    if (!result.ok) return {{}, result.error};
    return {{obb.original.relative_path, result.output_size, result.output_hash}, {}};
}

bool stage_profile_from_backup(const InstallPaths& paths, const InstallManifest& manifest,
                               std::string_view target_profile, InstallState& state,
                               const InstallFile& proxy, std::vector<ProfileStage>& staged,
                               std::span<const InstallFile> reusable, std::wstring& error) {
    const fs::path game(paths.game_root);
    const fs::path backup(paths.backup_root);
    const fs::path zlib = game / fs::path(manifest.zlib.relative_path);
    std::vector<std::future<StagedProfileObb>> builds;
    if (target_profile == zh_cn_profile) state.installed.clear();
    for (const auto& obb : manifest.obbs) {
        const fs::path source = backup / fs::path(obb.original.relative_path);
        const fs::path destination = game / fs::path(obb.original.relative_path);
        const fs::path temporary = destination.parent_path() /
            (L".SorceryFontHook." + widen_ascii(state.transaction_id) + L"." +
             destination.filename().wstring() + L".profile.tmp");
        if (target_profile == zh_cn_profile) {
            const auto index = staged.size();
            if (index < reusable.size() && !reusable[index].relative_path.empty()) {
                staged.push_back({&obb, {}});
                continue;
            }
            builds.push_back(std::async(std::launch::async, stage_translated_obb,
                                        std::cref(paths), std::cref(obb), temporary, zlib));
        } else if (target_profile == original_profile) {
            const auto original = std::find_if(state.originals.begin(), state.originals.end(), [&](const InstallFile& file) {
                return file.relative_path == obb.original.relative_path;
            });
            if (original == state.originals.end() || !copy_verified(source, temporary, *original, error)) return false;
        } else {
            error = L"unsupported localization profile";
            return false;
        }
        staged.push_back({&obb, temporary});
    }
    auto build = builds.begin();
    for (std::size_t index = 0; target_profile == zh_cn_profile && index < staged.size(); ++index) {
        if (staged[index].temporary.empty()) {
            state.installed.push_back(reusable[index]);
            continue;
        }
        auto result = (build++)->get();
        if (!result.error.empty()) {
            if (error.empty()) error = std::move(result.error);
        } else {
            state.installed.push_back(std::move(result.installed));
        }
    }
    if (!error.empty()) {
        for (const auto& item : staged) if (!item.temporary.empty()) DeleteFileW(item.temporary.c_str());
        return false;
    }
    if (target_profile == zh_cn_profile) state.installed.push_back(proxy);
    return true;
}

InstallResult rebuild_profile_from_backup(const InstallPaths& paths, const InstallManifest& manifest,
                                          InstallState state, std::string_view target_profile,
                                          CommitCheckpoint callback, void* context,
                                          std::string_view previous_identity = {},
                                          bool backup_verified = false) {
    std::wstring error;
    if ((target_profile != original_profile && target_profile != zh_cn_profile) || process_running()) {
        return failed(InstallStatus::invalid,
                      target_profile != original_profile && target_profile != zh_cn_profile
                          ? L"unsupported localization profile"
                          : L"Sorcery! is running");
    }
    if (!backup_verified && !verify_original_set(paths.backup_root, state.originals, error)) {
        return failed(InstallStatus::invalid, std::move(error));
    }
    InstallFile proxy;
    if (!active_proxy(paths, manifest, state, proxy, error)) {
        return failed(InstallStatus::invalid, std::move(error));
    }
    if (state.generation == (std::numeric_limits<std::uint64_t>::max)()) {
        return failed(InstallStatus::invalid, L"installation state generation is exhausted");
    }

    std::vector<InstallFile> reusable;
    if (state.active_profile == zh_cn_profile && target_profile == zh_cn_profile &&
        state.installed.size() == manifest.obbs.size() + 1) {
        const auto prefix = "v2," + format_hash(state.active_manifest_sha256) +
            format_hash(state.payload_tree_sha256) + ",";
        if (previous_identity.starts_with(prefix)) {
            previous_identity.remove_prefix(prefix.size());
            if (previous_identity.find(',') == manifest.obbs.size() * 64) {
                reusable.resize(manifest.obbs.size());
                for (std::size_t i = 0; i < manifest.obbs.size(); ++i) {
                    if (previous_identity.substr(i * 64, 64) == obb_replacement_hash(manifest.obbs[i]))
                        reusable[i] = state.installed[i];
                }
            }
        }
    }
    ++state.generation;
    state.active_profile = std::string(target_profile);
    state.operation = operation_name(InstallOperation::switch_profile);
    state.transaction_id = next_transaction_id();
    state.completed_swaps.clear();
    state.proxy_hash = proxy.hash;
    if (target_profile == original_profile) {
        state.installed = original_profile_files(manifest, proxy, &state);
    } else {
        state.installed.clear();
    }
    if (!profile_identity(manifest, target_profile, state.active_manifest_sha256) ||
        !payload_tree_identity(paths, manifest, state.payload_tree_sha256, error) ||
        !write_operation_phase(paths, state, InstallOperation::switch_profile,
                               InstallPhase::backing_up, error)) {
        return failed(InstallStatus::recoverable,
                      error.empty() ? L"cannot create profile switch journal" : std::move(error));
    }

    std::vector<ProfileStage> staged;
    staged.reserve(manifest.obbs.size());
    if (!stage_profile_from_backup(paths, manifest, target_profile, state, proxy, staged, reusable, error)) {
        return failed(InstallStatus::recoverable, std::move(error));
    }
    if (!write_phase(paths, state, InstallPhase::staged, error) ||
        !write_phase(paths, state, InstallPhase::committing_obbs, error)) {
        return failed(InstallStatus::recoverable, std::move(error));
    }

    const fs::path game(paths.game_root);
    for (std::size_t index = 0; index < staged.size(); ++index) {
        const auto& item = staged[index];
        const auto path = widen_ascii(item.manifest->original.relative_path);
        if (!checkpoint(callback, InstallPhase::committing_obbs, L"before:" + path, context, error)) {
            return failed(InstallStatus::recoverable, std::move(error));
        }
        const fs::path destination = game / fs::path(item.manifest->original.relative_path);
        if ((!item.temporary.empty() && !MoveFileExW(item.temporary.c_str(), destination.c_str(),
                                                    MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) ||
             (callback && !matches_path(destination, state.installed[index]))) {
            return failed(InstallStatus::recoverable, L"cannot commit verified profile OBB");
        }
        state.completed_swaps.push_back(item.manifest->original.relative_path);
        if ((callback && !write_install_state_atomic(paths.backup_root, state, error)) ||
            !checkpoint(callback, InstallPhase::committing_obbs, L"after:" + path, context, error)) {
            return failed(InstallStatus::recoverable, std::move(error));
        }
    }

    if (!write_phase(paths, state, InstallPhase::committing_proxy, error) ||
        !checkpoint(callback, InstallPhase::committing_proxy, L"before:proxy", context, error)) {
        return failed(InstallStatus::recoverable, std::move(error));
    }
    const auto original_game = std::find_if(state.originals.begin(), state.originals.end(), [&](const InstallFile& f) {
        return f.relative_path == manifest.game.relative_path;
    });
    if (!matches_path(game / fs::path(proxy.relative_path), proxy) || original_game == state.originals.end() ||
        !matches_path(game / original_game_name, *original_game)) {
        return failed(InstallStatus::recoverable, L"launcher proxy changed during profile switch");
    }
    state.completed_swaps.push_back(proxy.relative_path);
    if ((callback && !write_install_state_atomic(paths.backup_root, state, error)) ||
        !checkpoint(callback, InstallPhase::committing_proxy, L"after:proxy", context, error) ||
        !write_phase(paths, state, InstallPhase::committed, error)) {
        return failed(InstallStatus::recoverable, std::move(error));
    }
    const auto final = inspect_installation_fast(paths, manifest);
    return final.status == InstallStatus::installed
        ? InstallResult{true, target_profile == original_profile, InstallStatus::installed, {}}
        : failed(final.status, final.error);
}

bool migrate_legacy_state_if_needed(const InstallPaths& paths, const InstallManifest& manifest,
                                    std::wstring& error) {
    std::error_code exists_error;
    if (!fs::exists(paths.backup_root, exists_error)) {
        if (exists_error) error = L"cannot inspect backup root";
        return !exists_error;
    }
    const auto loaded = load_install_state(paths.backup_root);
    if (!loaded.ok || loaded.state.release != manifest.release) {
        error = loaded.error.empty() ? L"unrecognized backup" : loaded.error;
        return false;
    }
    InstallState state = loaded.state;
    if (state.schema_version >= 2) {
        Sha256 current_manifest_hash{};
        Sha256 current_payload_hash{};
        Sha256 legacy_manifest_hash{};
        if (!profile_identity(manifest, state.active_profile, current_manifest_hash) ||
            !payload_tree_identity(paths, manifest, current_payload_hash, error) ||
            !manifest_identity(manifest, legacy_manifest_hash)) {
            if (!error.empty()) return false;
            error = L"cannot migrate installation profile identity";
            return false;
        }

        if (state.active_manifest_sha256 == current_manifest_hash &&
            state.payload_tree_sha256 == current_payload_hash) return true;

        const bool current_legacy_zh_identity = state.active_profile == zh_cn_profile &&
            state.active_manifest_sha256 == legacy_manifest_hash &&
            state.payload_tree_sha256 == current_payload_hash;
        if (state.phase == "committed" && state.active_profile == zh_cn_profile &&
            !current_legacy_zh_identity) {
            // A committed translated profile keeps its identity until the OBBs are updated.
            return true;
        }
        if (!state_layout_matches_manifest(state, manifest, error) ||
            !verify_original_set(paths.backup_root, state.originals, error)) {
            return false;
        }

        const fs::path game(paths.game_root);
        if (state.phase == "committed" && state.active_profile == original_profile) {
            for (const auto& obb : manifest.obbs) {
                const auto original = std::find_if(state.originals.begin(), state.originals.end(), [&](const InstallFile& file) {
                    return file.relative_path == obb.original.relative_path;
                });
                if (original == state.originals.end() || !matches(game, *original)) {
                    error = L"original profile migration found a modified OBB";
                    return false;
                }
            }
            if (!verified_proxy_layout(paths, manifest, state) &&
                !verified_steam_restored_layout(paths, manifest, &state)) {
                error = L"installation profile migration requires a verified launcher layout";
                return false;
            }
        } else if (state.phase != "committed" && state.operation == "switch" &&
                   !verified_proxy_layout(paths, manifest, state)) {
            error = L"installation profile migration requires the verified launcher proxy";
            return false;
        }
        if (state.generation == (std::numeric_limits<std::uint64_t>::max)()) {
            error = L"installation state generation is exhausted";
            return false;
        }
        state.active_manifest_sha256 = current_manifest_hash;
        state.payload_tree_sha256 = current_payload_hash;
        ++state.generation;
        return write_install_state_atomic(paths.backup_root, state, error);
    }
    return migrate_legacy_state(paths, manifest, state, error);
}

InstallInspection inspect_loaded_installation(const InstallPaths& paths,
                                               const InstallManifest& manifest,
                                               const StateResult& loaded) {
    std::wstring error;
    if (!validate_paths(paths, true, error)) return {InstallStatus::invalid, {}, std::move(error)};
    const fs::path game(paths.game_root);
    const fs::path backup(paths.backup_root);
    if (!fs::exists(backup)) {
        std::vector<InstallFile> observed;
        if (observe_vanilla_inputs(paths, manifest, observed, error) &&
            !fs::exists(game / original_game_name)) return {InstallStatus::vanilla, {}, {}};
        return {InstallStatus::invalid, {}, std::move(error)};
    }
    if (!loaded.ok || loaded.state.release != manifest.release)
        return {InstallStatus::invalid, {}, loaded.error.empty() ? L"unrecognized backup" : loaded.error};
    if (loaded.state.schema_version == 1) {
        const auto phase = parse_phase(loaded.state.phase);
        return {InstallStatus::recoverable, phase, L"legacy installation state requires migration"};
    }
    if (!verify_state_identity(paths, manifest, loaded.state, error))
        return {InstallStatus::invalid, {}, std::move(error)};
    const auto phase = parse_phase(loaded.state.phase);
    if (phase != InstallPhase::committed) return {InstallStatus::recoverable, phase, {}};
    if (!verify_original_set(backup, loaded.state.originals, error))
        return {InstallStatus::invalid, phase, std::move(error)};
    bool obbs_installed = true;
    for (const auto& obb : manifest.obbs) {
        const auto found = std::find_if(loaded.state.installed.begin(), loaded.state.installed.end(),
            [&](const InstallFile& file) { return file.relative_path == obb.original.relative_path; });
        obbs_installed = obbs_installed && found != loaded.state.installed.end() && matches(game, *found);
    }
    const fs::path proxy = game / fs::path(manifest.game.relative_path);
    const fs::path original = game / original_game_name;
    const auto original_game = std::find_if(loaded.state.originals.begin(), loaded.state.originals.end(),
        [&](const InstallFile& file) { return file.relative_path == manifest.game.relative_path; });
    std::uint64_t proxy_size{};
    Sha256 proxy_hash{};
    const bool proxy_installed = sha256_file(proxy, proxy_size, proxy_hash) &&
        proxy_hash == loaded.state.proxy_hash && original_game != loaded.state.originals.end() &&
        matches_path(original, *original_game);
    if (obbs_installed && proxy_installed) return {InstallStatus::installed, phase, {}};
    if (obbs_installed && original_game != loaded.state.originals.end() &&
        matches_path(proxy, *original_game) && matches_path(original, *original_game) &&
        validate_game_executable(proxy, error))
        return {InstallStatus::steam_restored, phase, {}};
    return {InstallStatus::invalid, phase, L"committed installation contains conflicting files"};
}

bool has_overlay_state(const InstallPaths& paths) {
    return fs::exists(fs::path(paths.resource_root) / overlay_state_file);
}

bool has_overlay_package(const InstallPaths& paths) {
    return fs::exists(fs::path(paths.resource_root) / fs::path(locale_overlay_path));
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
        if (name.has_parent_path() || name.extension() != L".obb") return false;
        append_file_identity(bytes, "obb", obb.original);
    }
    return sha256_text(bytes, digest);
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
    for (const auto& obb : std::span(state.originals).subspan(1)) {
        if (!matches(game, obb))
            return {InstallStatus::invalid, {}, L"original OBB does not match the overlay baseline: " +
                                                   widen_ascii(obb.relative_path)};
    }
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

// A migration may have committed the restored originals before retiring its old files.
bool retire_overlay_legacy_files(const InstallPaths& paths, const InstallManifest& manifest, std::wstring& error) {
    if (!retire_official_distance_fonts(paths, error)) return false;
    if (!fs::exists(paths.backup_root)) return true;
    const fs::path backup(paths.backup_root);
    if (!fs::exists(backup / overlay_state_file)) return true;
    const auto legacy = load_install_state(paths.backup_root);
    if (!legacy.ok || legacy.state.base == overlay_base || legacy.state.release != manifest.release ||
        !std::ranges::equal(legacy.state.originals, originals(manifest), same_file)) {
        error = L"cannot retire an unrecognized legacy backup";
        return false;
    }
    for (const auto& file : legacy.state.originals) {
        const auto path = backup / fs::path(file.relative_path);
        if (fs::exists(path) && (!safe_component(path, false, error) || !remove_if_exists(path, error)))
            return false;
    }
    if (!remove_if_exists(backup / overlay_state_file, error)) return false;
    std::error_code ec;
    fs::remove(backup, ec);
    return true;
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
    const auto original_exe = game / original_game_name;
    const auto baseline = originals(manifest);
    Sha256 identity{};
    if (!overlay_baseline(manifest, identity))
        return failed(InstallStatus::invalid, L"invalid original game identity in overlay install manifest");

    const bool recorded_overlay = has_overlay_state(paths);
    const auto backup = fs::path(paths.backup_root);
    if (!recorded_overlay && fs::exists(backup)) {
        const auto legacy = load_install_state(paths.backup_root);
        if (legacy.ok && legacy.state.phase != "committed") {
            const auto recovered = recover_installation(paths, manifest);
            if (!recovered.ok) return recovered;
        }
    }
    const bool migrating = !recorded_overlay && fs::exists(backup);
    StateResult previous;
    std::string profile(zh_cn_profile);
    if (recorded_overlay) {
        const auto inspection = inspect_overlay_installation(paths, manifest, !fs::exists(backup));
        if (inspection.status == InstallStatus::installed) {
            if (!retire_overlay_legacy_files(paths, manifest, error))
                return failed(InstallStatus::installed, std::move(error));
            return {true, false, InstallStatus::installed, {}};
        }
        if (inspection.status != InstallStatus::steam_restored)
            return failed(inspection.status, inspection.error);
        previous = load_install_state(paths.resource_root);
        profile = previous.state.active_profile;
    } else if (migrating) {
        previous = load_install_state(paths.backup_root);
        if (!previous.ok || previous.state.phase != "committed" || previous.state.release != manifest.release ||
            previous.state.base == overlay_base ||
            !std::ranges::equal(previous.state.originals, baseline, same_file) ||
            !state_layout_matches_manifest(previous.state, manifest, error) ||
            previous.state.installed.size() != baseline.size() ||
            !verify_original_set(backup, baseline, error) ||
            (!verified_proxy_layout(paths, manifest, previous.state) &&
             !verified_steam_restored_layout(paths, manifest, &previous.state))) {
            return failed(InstallStatus::invalid, error.empty() ? L"legacy installation cannot be verified for migration" : error);
        }
        if (previous.state.active_profile == original_profile) profile = original_profile;
    } else if (fs::exists(original_exe) || !matches_path(exe, manifest.game) ||
               !validate_game_executable(exe, error)) {
        return failed(InstallStatus::invalid, L"unrecognized original executable");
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
    state.active_profile = std::move(profile);
    state.active_manifest_sha256 = identity;
    // The overlay payload is replaced independently of this original-file baseline.
    state.payload_tree_sha256 = identity;
    if (previous.state.generation == (std::numeric_limits<std::uint64_t>::max)())
        return failed(InstallStatus::invalid, L"installation state generation is exhausted");
    state.generation = previous.state.generation + 1;
    state.operation = recorded_overlay ? "repair" : "install";
    state.transaction_id = next_transaction_id();
    state.phase = "committed";
    state.originals = baseline;
    OverlayInstallStages staged{game, state.transaction_id, {}};
    for (std::size_t index = 1; index < baseline.size(); ++index) {
        const auto& original = baseline[index];
        const auto target = game / fs::path(original.relative_path);
        const auto current = describe(target, original.relative_path);
        if (same_file(current, original)) continue;
        if (!migrating || !same_file(current, previous.state.installed[index - 1]))
            return failed(InstallStatus::invalid, L"unrecognized OBB: " + widen_ascii(original.relative_path));
        auto& artifact = staged.add(original.relative_path, original.hash);
        artifact.destination_precondition = {GenerationDestinationPrecondition::exists, current.hash};
        if (!CreateHardLinkW(artifact.staged_path.c_str(), (backup / fs::path(original.relative_path)).c_str(), nullptr))
            return failed(InstallStatus::invalid, L"cannot stage original OBB: " + widen_ascii(original.relative_path));
    }
    const auto proxy_candidate = fs::path(paths.resource_root) / L"SorceryFontHookProxy.exe";
    const auto proxy_source = fs::exists(proxy_candidate) ? proxy_candidate : fs::path(paths.launcher_path);
    if (!safe_component(proxy_source, false, error))
        return failed(InstallStatus::invalid, std::move(error));
    const auto proxy = describe(proxy_source, manifest.game.relative_path);
    if (proxy.relative_path.empty() || same_file(proxy, manifest.game))
        return failed(InstallStatus::invalid, L"cannot identify overlay launcher proxy");
    if (!recorded_overlay && !migrating) {
        auto& original = staged.add("Sorcery!.original.exe", manifest.game.hash);
        original.destination_precondition.kind = GenerationDestinationPrecondition::absent;
        if (!CreateHardLinkW(original.staged_path.c_str(), exe.c_str(), nullptr))
            return failed(InstallStatus::invalid, L"cannot preserve original executable");
    }
    if (!matches_path(exe, proxy)) {
        auto& artifact = staged.add(manifest.game.relative_path, proxy.hash);
        const auto& expected = migrating && !matches_path(exe, manifest.game)
            ? previous.state.installed.back() : manifest.game;
        artifact.destination_precondition = {GenerationDestinationPrecondition::exists, expected.hash};
        if (!CopyFileW(proxy_source.c_str(), artifact.staged_path.c_str(), TRUE))
            return failed(InstallStatus::invalid, L"cannot stage overlay launcher proxy");
    }
    state.installed.push_back(proxy);
    state.proxy_hash = proxy.hash;
    state.completed_swaps.push_back(proxy.relative_path);
    if (!stage_overlay_state(state, staged, error))
        return failed(InstallStatus::invalid, error.empty() ? L"cannot stage overlay state" : error);
    struct CheckpointContext { CommitCheckpoint callback; void* context; };
    CheckpointContext check{callback, context};
    const auto on_swap = [](std::wstring_view event, void* opaque) {
        const auto& check = *static_cast<CheckpointContext*>(opaque);
        const auto phase = event.ends_with(L".obb") ? InstallPhase::restoring : InstallPhase::committing_proxy;
        return check.callback(phase, event, check.context);
    };
    const GenerationCheckpoint swap = callback ? +on_swap : nullptr;
    const auto committed = commit_installation_generation(paths.game_root, staged.files, swap, &check);
    if (!committed.ok) return failed(InstallStatus::recoverable, committed.error);
    const auto result = inspect_overlay_installation(paths, manifest, false);
    if (result.status != InstallStatus::installed) return failed(result.status, result.error);
    if (!retire_overlay_legacy_files(paths, manifest, error))
        return failed(InstallStatus::installed, std::move(error));
    return {true, migrating, InstallStatus::installed, {}};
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
    if (fs::exists(paths.backup_root)) {
        for (const auto& file : std::span(state.originals).subspan(1)) {
            if (!matches(game, file))
                return failed(InstallStatus::invalid, L"cannot retire backup while an original OBB is missing or modified");
        }
    }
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
    if (!retire_overlay_legacy_files(paths, manifest, error))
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

}

InstallInspection inspect_installation(const InstallPaths& paths, const InstallManifest& manifest) {
    if (fs::exists(fs::path(paths.game_root) / generation_journal_name))
        return {InstallStatus::recoverable, {}, L"installation generation requires recovery"};
    if (has_overlay_state(paths)) {
        std::wstring error;
        if (!validate_paths(paths, true, error)) return {InstallStatus::invalid, {}, std::move(error)};
        return inspect_overlay_installation(paths, manifest, false);
    }
    return inspect_loaded_installation(paths, manifest, load_install_state(paths.backup_root));
}

InstallInspection inspect_installation_fast(const InstallPaths& paths, const InstallManifest& manifest) {
    std::wstring error;
    if (!validate_paths(paths, true, error)) return {InstallStatus::invalid, {}, std::move(error)};
    InstallMutex mutex;
    if (!mutex.acquire(error)) return {InstallStatus::invalid, {}, std::move(error)};
    std::error_code ec;
    if (fs::exists(fs::path(paths.game_root) / generation_journal_name, ec) || ec)
        return {InstallStatus::recoverable, {}, L"installation generation requires recovery"};
    if (has_overlay_state(paths)) return inspect_overlay_installation(paths, manifest, true);
    std::string stored;
    const auto loaded = state_reader::read_install_state_with_identity(paths.backup_root, stored);
    const auto identity = loaded.ok ? committed_file_identity(paths, manifest, loaded.state) : std::string{};
    if (!identity.empty() && identity == stored) return {InstallStatus::installed, InstallPhase::committed, {}};
    const auto inspection = inspect_loaded_installation(paths, manifest, loaded);
    if (inspection.status == InstallStatus::installed && !identity.empty() &&
        identity == committed_file_identity(paths, manifest, loaded.state)) {
        write_install_state_with_identity(paths.backup_root, loaded.state, identity, error);
    }
    return inspection;
}

InstallResult run_install_transaction(const InstallPaths& paths,
                                      const InstallManifest& manifest,
                                      CommitCheckpoint callback, void* context) {
    try {
        std::wstring error;
        InstallMutex mutex;
        if (!mutex.acquire(error)) return failed(InstallStatus::invalid, std::move(error));
        if (!validate_paths(paths, true, error))
            return failed(InstallStatus::invalid, std::move(error));
        if (!game_stopped(error))
            return failed(InstallStatus::vanilla, std::move(error));
        const auto generation = recover_generation(fs::path(paths.game_root));
        if (!generation.ok) return failed(InstallStatus::recoverable, generation.error);
        if (has_overlay_state(paths)) {
            const auto overlay = load_install_state(paths.resource_root);
            if (overlay.ok && overlay.state.phase == "restoring")
                return uninstall_overlay(paths, manifest, callback, context);
        }
        if (has_overlay_state(paths) || has_overlay_package(paths))
            return install_overlay(paths, manifest, callback, context);
        if (!migrate_legacy_state_if_needed(paths, manifest, error))
            return failed(InstallStatus::invalid, std::move(error));
        const auto inspection = inspect_installation(paths, manifest);
        if (inspection.status == InstallStatus::installed)
            return {true, false, InstallStatus::installed, {}};
        if (inspection.status != InstallStatus::vanilla)
            return failed(inspection.status, inspection.error.empty() ? L"installation is not vanilla" : inspection.error);
        std::vector<InstallFile> observed_originals;
        if (!validate_paths(paths, true, error) ||
            !observe_vanilla_inputs(paths, manifest, observed_originals, error))
            return failed(InstallStatus::vanilla, std::move(error));

        std::uint64_t required{};
        for (const auto& file : observed_originals) required += file.size;
        for (std::size_t i = 1; i < observed_originals.size(); ++i) required += observed_originals[i].size;
        std::error_code ec;
        const auto space = fs::space(paths.game_root, ec);
        if (ec || space.available < required + required / 10)
            return failed(InstallStatus::vanilla, L"insufficient free space for transaction");

        InstallState state;
        state.schema_version = 3;
        state.release = manifest.release;
        state.base = "original";
        state.active_profile = std::string(zh_cn_profile);
        if (!profile_identity(manifest, zh_cn_profile, state.active_manifest_sha256) ||
            !payload_tree_identity(paths, manifest, state.payload_tree_sha256, error)) {
            return failed(InstallStatus::vanilla,
                          error.empty() ? L"cannot compute installation identity" : std::move(error));
        }
        state.generation = 1;
        state.operation = "install";
        state.transaction_id = std::to_string(GetCurrentProcessId()) + "-" +
            std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
        state.phase = phase_name(InstallPhase::backing_up);
        state.originals = observed_originals;
        const fs::path staging = fs::path(paths.game_root) /
            (L"backup.staging-" + widen_ascii(state.transaction_id));
        fs::create_directory(staging, ec);
        if (ec) return failed(InstallStatus::vanilla, L"cannot create backup staging directory");
        for (const auto& file : state.originals) {
            if (!copy_verified(fs::path(paths.game_root) / fs::path(file.relative_path),
                               staging / fs::path(file.relative_path), file, error))
                return failed(InstallStatus::vanilla, std::move(error));
        }
        if (!write_install_state_atomic(staging.wstring(), state, error))
            return failed(InstallStatus::vanilla, std::move(error));
        if (!checkpoint(callback, InstallPhase::backing_up, L"before:backup", context, error)) {
            fs::remove_all(staging, ec);
            return failed(InstallStatus::vanilla, std::move(error));
        }
        fs::rename(staging, paths.backup_root, ec);
        if (ec) return failed(InstallStatus::vanilla, L"cannot publish root backup");
        if (!checkpoint(callback, InstallPhase::backing_up, L"after:backup", context, error))
            return failed(InstallStatus::recoverable, std::move(error));

        struct StagedObb { const InstallObb* manifest; fs::path path; std::future<StagedProfileObb> build; };
        std::vector<StagedObb> staged;
        const fs::path zlib = fs::path(paths.game_root) / fs::path(manifest.zlib.relative_path);
        staged.reserve(manifest.obbs.size());
        for (const auto& obb : manifest.obbs) {
            const fs::path destination = fs::path(paths.game_root) / fs::path(obb.original.relative_path);
            const auto temporary = destination.parent_path() / (L".SorceryFontHook." +
                widen_ascii(state.transaction_id) + L"." + destination.filename().wstring() + L".tmp");
            staged.push_back({&obb, temporary, std::async(std::launch::async, stage_translated_obb,
                             std::cref(paths), std::cref(obb), temporary, zlib)});
        }
        for (auto& item : staged) {
            auto result = item.build.get();
            if (!result.error.empty() && error.empty()) error = std::move(result.error);
            state.installed.push_back(std::move(result.installed));
        }
        if (!error.empty()) {
            for (const auto& item : staged) DeleteFileW(item.path.c_str());
            return failed(InstallStatus::recoverable, std::move(error));
        }
        for (const auto& item : staged) {
            if (!checkpoint(callback, InstallPhase::staged,
                            widen_ascii(item.manifest->original.relative_path), context, error))
                return failed(InstallStatus::recoverable, std::move(error));
        }
        if (!write_phase(paths, state, InstallPhase::staged, error) ||
            !write_phase(paths, state, InstallPhase::committing_obbs, error))
            return failed(InstallStatus::recoverable, std::move(error));
        for (auto& item : staged) {
            const auto relative = widen_ascii(item.manifest->original.relative_path);
            if (!checkpoint(callback, InstallPhase::committing_obbs, L"before:" + relative, context, error))
                return failed(InstallStatus::recoverable, std::move(error));
            const fs::path destination = fs::path(paths.game_root) / fs::path(item.manifest->original.relative_path);
            const fs::path rollback = fs::path(paths.game_root) /
                rollback_name(state, item.manifest->original.relative_path);
            fs::rename(destination, rollback, ec);
            if (ec) return failed(InstallStatus::recoverable, L"cannot stage OBB rollback: " + relative);
            fs::rename(item.path, destination, ec);
            if (ec) return failed(InstallStatus::recoverable, L"cannot commit OBB: " + relative);
            state.completed_swaps.push_back(item.manifest->original.relative_path);
            if (!write_install_state_atomic(paths.backup_root, state, error))
                return failed(InstallStatus::recoverable, std::move(error));
            if (!checkpoint(callback, InstallPhase::committing_obbs, L"after:" + relative, context, error))
                return failed(InstallStatus::recoverable, std::move(error));
        }

        if (!write_phase(paths, state, InstallPhase::committing_proxy, error))
            return failed(InstallStatus::recoverable, std::move(error));
        const fs::path game_exe = fs::path(paths.game_root) / fs::path(manifest.game.relative_path);
        const fs::path original_exe = fs::path(paths.game_root) / original_game_name;
        const fs::path proxy_temp = fs::path(paths.game_root) /
            (L".SorceryFontHook." + widen_ascii(state.transaction_id) + L".proxy.tmp");
        if (!checkpoint(callback, InstallPhase::committing_proxy, L"before:proxy-stage", context, error))
            return failed(InstallStatus::recoverable, std::move(error));
        fs::rename(game_exe, original_exe, ec);
        if (ec || !matches_path(original_exe, state.originals.front()))
            return failed(InstallStatus::recoverable, L"cannot preserve original executable");
        if (!CopyFileW(paths.launcher_path.c_str(), proxy_temp.c_str(), TRUE))
            return failed(InstallStatus::recoverable, L"cannot stage proxy executable");
        std::uint64_t proxy_size{};
        if (!sha256_file(proxy_temp, proxy_size, state.proxy_hash))
            return failed(InstallStatus::recoverable, L"cannot verify staged proxy");
        state.installed.push_back({manifest.game.relative_path, proxy_size, state.proxy_hash});
        if (!checkpoint(callback, InstallPhase::committing_proxy, L"after:proxy-stage", context, error) ||
            !checkpoint(callback, InstallPhase::committing_proxy, L"before:proxy-commit", context, error))
            return failed(InstallStatus::recoverable, std::move(error));
        fs::rename(proxy_temp, game_exe, ec);
        if (ec) return failed(InstallStatus::recoverable, L"cannot commit proxy executable");
        state.completed_swaps.push_back(manifest.game.relative_path);
        if (!write_install_state_atomic(paths.backup_root, state, error))
            return failed(InstallStatus::recoverable, std::move(error));
        if (!checkpoint(callback, InstallPhase::committing_proxy, L"after:proxy-commit", context, error) ||
            !checkpoint(callback, InstallPhase::committed, L"before:state", context, error))
            return failed(InstallStatus::recoverable, std::move(error));
        if (!write_phase(paths, state, InstallPhase::committed, error))
            return failed(InstallStatus::recoverable, std::move(error));
        if (!checkpoint(callback, InstallPhase::committed, L"after:state", context, error))
            return failed(InstallStatus::installed, std::move(error));
        const auto final = inspect_installation(paths, manifest);
        if (final.status != InstallStatus::installed) return failed(final.status, final.error);
        return {true, false, InstallStatus::installed, {}};
    } catch (const std::exception& exception) {
        return failed(InstallStatus::invalid, L"transaction failed: " + widen_ascii(exception.what()));
    }
}

PreparedUserConfig prepare_user_config_artifact(const InstallPaths& paths) {
    PreparedUserConfig result;
    fs::path staged;
    bool staged_owned{};
    try {
        const fs::path game(paths.game_root);
        const fs::path resources(paths.resource_root);
        const auto read = [&](std::string_view relative, std::string& text, bool& exists) {
            const auto path = resources / widen_ascii(relative);
            std::error_code ec;
            exists = fs::exists(path, ec);
            if (ec || (!exists && fs::is_symlink(fs::symlink_status(path)))) return false;
            if (!exists) return true;
            if (!safe_generation_parent(game, GenerationDestination::resource_root, relative,
                                        false, result.error) ||
                !safe_component(path, false, result.error)) return false;
            const auto size = fs::file_size(path, ec);
            if (ec || size == 0 || size > 65536) return false;
            std::ifstream input(path, std::ios::binary);
            text.resize(static_cast<std::size_t>(size));
            return bool(input.read(text.data(), static_cast<std::streamsize>(size)));
        };
        std::string current, defaults, language, punctuation;
        bool exists{}, packaged{}, legacy_language{}, legacy_punctuation{};
        if (!read("mods/SorceryFontHook.ini", current, exists) ||
            !read("defaults/mods/SorceryFontHook.ini", defaults, packaged) || !packaged) {
            result.error = L"Cannot read safe bounded user configuration inputs";
            return result;
        }
        const auto trim_line = [](std::string_view line) {
            const auto first = line.find_first_not_of(" \t\r\n");
            if (first == std::string_view::npos) return std::string_view{};
            return line.substr(first, line.find_last_not_of(" \t\r\n") - first + 1);
        };
        const auto section = [&](std::string_view text, std::string_view name) {
            if (text.starts_with("\xEF\xBB\xBF")) text.remove_prefix(3);
            std::size_t start = std::string_view::npos;
            for (std::size_t offset = 0; offset < text.size();) {
                const auto end = text.find('\n', offset);
                const auto line = trim_line(text.substr(offset, end == text.npos ? text.npos : end - offset));
                if (!line.empty() && line.front() == '[' && line.back() == ']') {
                    if (start != text.npos) return std::string(text.substr(start, offset - start));
                    if (line == name) start = offset;
                }
                if (end == text.npos) break;
                offset = end + 1;
            }
            return start == text.npos ? std::string{} : std::string(text.substr(start));
        };
        if ((!exists || section(current, "[language]").empty()) &&
            !read("startup-language.ini", language, legacy_language)) {
            result.error = L"Cannot read legacy language configuration";
            return result;
        }
        if ((!exists || section(current, "[punctuation]").empty() ||
             section(current, "[punctuation_replace]").empty()) &&
            !read("dev/punctuation-rules.ini", punctuation, legacy_punctuation)) {
            result.error = L"Cannot read legacy punctuation configuration";
            return result;
        }
        std::string merged = exists ? current : defaults;
        const auto import_section = [&](std::string_view name, const std::string& legacy,
                                         std::string_view old_name) {
            const auto existing = section(merged, name);
            if (exists && !existing.empty()) return;
            auto selected = section(legacy, old_name);
            if (selected.empty()) selected = section(defaults, name);
            else {
                const auto header = selected.find(old_name);
                selected.replace(header, old_name.size(), name);
            }
            if (selected.empty() || selected == existing) return;
            if (!existing.empty()) {
                const auto at = merged.find(existing);
                if (at + existing.size() < merged.size() && !selected.ends_with('\n'))
                    selected += existing.ends_with("\r\n") ? "\r\n" : "\n";
                merged.replace(at, existing.size(), selected);
            }
            else merged += "\n; \xE5\xB7\xB2\xE8\xBF\x81\xE7\xA7\xBB\xE5\x8E\x9F\xE9\x85\x8D\xE7\xBD\xAE\xEF\xBC\x9B\xE4\xBB\x8A\xE5\x90\x8E\xE8\xAF\xB7\xE5\x9C\xA8\xE6\x9C\xAC\xE4\xB8\xBB\x20\x49\x4E\x49\x20\xE4\xB8\xAD\xE8\xB0\x83\xE6\x95\xB4\xE3\x80\x82\n" + selected;
        };
        import_section("[language]", language, "[language]");
        import_section("[punctuation]", punctuation, "[settings]");
        import_section("[punctuation_replace]", punctuation, "[replace]");
        const auto general = section(merged, "[general]");
        const auto map_scale_line = [&](std::string_view settings) {
            while (!settings.empty()) {
                const auto end = settings.find('\n');
                const auto line = trim_line(settings.substr(0, end));
                const auto equals = line.find('=');
                if (equals != line.npos && trim_line(line.substr(0, equals)) == "map_label_scale")
                    return std::string(line);
                if (end == settings.npos) break;
                settings.remove_prefix(end + 1);
            }
            return std::string{};
        };
        const auto packaged_map_scale = map_scale_line(section(defaults, "[general]"));
        if (!general.empty() && map_scale_line(general).empty() && !packaged_map_scale.empty()) {
            const auto header = merged.find("[general]") + std::string_view("[general]").size();
            merged.insert(header, (general.find("\r\n") != general.npos ? "\r\n" : "\n") + packaged_map_scale);
        }
        if (merged.size() > 65536) {
            result.error = L"Merged user config exceeds 64 KiB";
            return result;
        }
        if (exists && merged == current) { result.ok = true; return result; }
        Sha256 previous{}, output{};
        if (!sha256_text(current, previous) || !sha256_text(merged, output)) return result;
        HANDLE file = INVALID_HANDLE_VALUE;
        for (unsigned attempt = 0; attempt < 64; ++attempt) {
            staged = game / (L".sfh-user-config-" + std::to_wstring(GetCurrentProcessId()) +
                L"-" + std::to_wstring(GetTickCount64()) + L"-" + std::to_wstring(attempt) + L".staged");
            file = CreateFileW(staged.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                               FILE_ATTRIBUTE_NORMAL, nullptr);
            if (file != INVALID_HANDLE_VALUE) break;
            if (GetLastError() != ERROR_FILE_EXISTS && GetLastError() != ERROR_ALREADY_EXISTS) break;
        }
        if (file == INVALID_HANDLE_VALUE) { result.error = L"Cannot stage main user INI"; return result; }
        staged_owned = true;
        DWORD written{};
        const bool written_ok = WriteFile(file, merged.data(), static_cast<DWORD>(merged.size()),
                                         &written, nullptr) && written == merged.size() && FlushFileBuffers(file);
        CloseHandle(file);
        if (!written_ok) {
            DeleteFileW(staged.c_str());
            result.error = L"Cannot write and flush staged main user INI";
            return result;
        }
        result.artifact = GenerationArtifact{"mods/SorceryFontHook.ini", staged.wstring(), output,
            GenerationDestination::resource_root,
            {exists ? GenerationDestinationPrecondition::exists : GenerationDestinationPrecondition::absent,
             previous}};
        result.ok = true;
        return result;
    } catch (...) {
        if (staged_owned) DeleteFileW(staged.c_str());
        result.error = L"Cannot prepare main user INI";
        return result;
    }
}

GenerationTransactionResult ensure_user_config_materialized(const InstallPaths& paths) {
    const auto defaults = fs::path(paths.resource_root) / L"defaults/mods/SorceryFontHook.ini";
    std::error_code ec;
    if (!fs::is_regular_file(defaults, ec)) {
        if (ec && ec != std::errc::no_such_file_or_directory)
            return {false, L"Cannot inspect packaged default INI: " + defaults.wstring()};
        return {true, {}};
    }

    auto prepared = prepare_user_config_artifact(paths);
    if (!prepared.ok || !prepared.artifact) return {prepared.ok, std::move(prepared.error)};
    return commit_installation_generation(paths.game_root, {*prepared.artifact});
}

InstallResult recover_installation(const InstallPaths& paths,
                                   const InstallManifest& manifest) {
    std::wstring error;
    InstallMutex mutex;
    if (!mutex.acquire(error)) return failed(InstallStatus::invalid, std::move(error));
    if (!validate_paths(paths, true, error))
        return failed(InstallStatus::invalid, std::move(error));
    if (!game_stopped(error)) return failed(InstallStatus::invalid, std::move(error));
    const auto generation = recover_generation(fs::path(paths.game_root));
    if (!generation.ok) return failed(InstallStatus::recoverable, generation.error);
    if (has_overlay_state(paths)) {
        const auto inspection = inspect_overlay_installation(paths, manifest, false);
        if (inspection.status == InstallStatus::recoverable)
            return uninstall_overlay(paths, manifest, nullptr, nullptr);
        if (inspection.status == InstallStatus::installed || inspection.status == InstallStatus::steam_restored) {
            if (!retire_overlay_legacy_files(paths, manifest, error))
                return failed(InstallStatus::recoverable, std::move(error));
            return {true, false, inspection.status, {}};
        }
        return failed(inspection.status, inspection.error);
    }
    if (!migrate_legacy_state_if_needed(paths, manifest, error))
        return failed(InstallStatus::invalid, std::move(error));
    const auto inspection = inspect_installation(paths, manifest);
    if (inspection.status == InstallStatus::vanilla || inspection.status == InstallStatus::installed ||
        inspection.status == InstallStatus::steam_restored)
        return {true, false, inspection.status, {}};
    if (inspection.status != InstallStatus::recoverable)
        return failed(inspection.status, inspection.error);
    const auto loaded = load_install_state(paths.backup_root);
    if (!loaded.ok) return failed(InstallStatus::invalid, loaded.error);
    if (loaded.state.operation == operation_name(InstallOperation::switch_profile)) {
        return rebuild_profile_from_backup(
            paths, manifest, loaded.state, original_profile, nullptr, nullptr);
    }
    return restore_all(paths, loaded.state, InstallOperation::recover, nullptr, nullptr);
}

InstallResult repair_installation(const InstallPaths& paths,
                                  const InstallManifest& manifest,
                                  CommitCheckpoint callback, void* context) {
    std::wstring lock_error;
    InstallMutex mutex;
    if (!mutex.acquire(lock_error)) return failed(InstallStatus::invalid, std::move(lock_error));
    if (!validate_paths(paths, true, lock_error))
        return failed(InstallStatus::invalid, std::move(lock_error));
    if (!game_stopped(lock_error))
        return failed(InstallStatus::invalid, std::move(lock_error));
    const auto generation = recover_generation(fs::path(paths.game_root));
    if (!generation.ok) return failed(InstallStatus::recoverable, generation.error);
    if (has_overlay_state(paths)) {
        const auto overlay = load_install_state(paths.resource_root);
        if (overlay.ok && overlay.state.phase == "restoring")
            return uninstall_overlay(paths, manifest, callback, context);
    }
    if (has_overlay_state(paths) || has_overlay_package(paths))
        return install_overlay(paths, manifest, callback, context);
    if (!migrate_legacy_state_if_needed(paths, manifest, lock_error))
        return failed(InstallStatus::invalid, std::move(lock_error));
    const auto inspection = inspect_installation(paths, manifest);
    if (inspection.status == InstallStatus::recoverable) {
        auto recovered = recover_installation(paths, manifest);
        if (!recovered.ok) return recovered;
        return run_install_transaction(paths, manifest, callback, context);
    }
    if (inspection.status == InstallStatus::installed)
        return {true, false, InstallStatus::installed, {}};
    if (inspection.status == InstallStatus::invalid) {
        std::string previous_identity;
        const auto loaded = state_reader::read_install_state_with_identity(paths.backup_root, previous_identity);
        if (loaded.ok && loaded.state.release == manifest.release && loaded.state.base == "original" &&
            verified_committed_files(paths, manifest, loaded.state, false, lock_error)) {
            return rebuild_profile_from_backup(
                paths, manifest, loaded.state, loaded.state.active_profile, callback, context,
                previous_identity, true);
        }
    }
    if (inspection.status != InstallStatus::steam_restored)
        return failed(inspection.status, inspection.error.empty() ? L"installation cannot be repaired" : inspection.error);
    std::wstring error;
    const auto loaded = load_install_state(paths.backup_root);
    if (!loaded.ok || loaded.state.completed_swaps.empty() ||
        loaded.state.completed_swaps.back() != manifest.game.relative_path) {
        return failed(InstallStatus::invalid, L"repair state is not a complete profile journal");
    }
    InstallState state = loaded.state;
    if (state.generation == (std::numeric_limits<std::uint64_t>::max)())
        return failed(InstallStatus::invalid, L"installation state generation is exhausted");
    ++state.generation;
    state.operation = "repair";
    state.phase = "committing_proxy";
    state.completed_swaps.pop_back();
    if (!write_install_state_atomic(paths.backup_root, state, error))
        return failed(InstallStatus::steam_restored, std::move(error));
    const fs::path game_exe = fs::path(paths.game_root) / fs::path(manifest.game.relative_path);
    const fs::path temp = fs::path(paths.game_root) / L".SorceryFontHook.repair.proxy.tmp";
    if (!checkpoint(callback, InstallPhase::committing_proxy, L"before:repair-proxy", context, error))
        return failed(InstallStatus::steam_restored, std::move(error));
    const auto original = std::find_if(state.originals.begin(), state.originals.end(), [&](const InstallFile& f) {
        return f.relative_path == manifest.game.relative_path;
    });
    if (original == state.originals.end() || !matches_path(game_exe, *original) ||
        !validate_game_executable(game_exe, error) || !CopyFileW(paths.launcher_path.c_str(), temp.c_str(), TRUE))
        return failed(InstallStatus::steam_restored, L"cannot replace Steam-restored executable");
    std::uint64_t proxy_size{};
    if (!sha256_file(temp, proxy_size, state.proxy_hash))
        return failed(InstallStatus::steam_restored, L"cannot verify repaired proxy");
    const auto installed = std::find_if(state.installed.begin(), state.installed.end(),
        [&](const InstallFile& file) { return file.relative_path == manifest.game.relative_path; });
    if (installed == state.installed.end())
        return failed(InstallStatus::invalid, L"repair state is missing the proxy entry");
    *installed = {manifest.game.relative_path, proxy_size, state.proxy_hash};
    if (!write_install_state_atomic(paths.backup_root, state, error))
        return failed(InstallStatus::steam_restored, std::move(error));
    if (!MoveFileExW(temp.c_str(), game_exe.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
        return failed(InstallStatus::steam_restored, L"cannot commit repaired proxy");
    state.completed_swaps.push_back(manifest.game.relative_path);
    if (!write_install_state_atomic(paths.backup_root, state, error) ||
        !write_phase(paths, state, InstallPhase::committed, error))
        return failed(InstallStatus::steam_restored, std::move(error));
    if (!checkpoint(callback, InstallPhase::committing_proxy, L"after:repair-proxy", context, error))
        return failed(InstallStatus::installed, std::move(error));
    const auto final = inspect_installation(paths, manifest);
    return final.status == InstallStatus::installed
        ? InstallResult{true, false, InstallStatus::installed, {}}
        : failed(final.status, final.error);
}

InstallResult uninstall_localization(const InstallPaths& paths,
                                     const InstallManifest& manifest,
                                     CommitCheckpoint callback, void* context) {
    std::wstring error;
    InstallMutex mutex;
    if (!mutex.acquire(error)) return failed(InstallStatus::invalid, std::move(error));
    if (!validate_paths(paths, true, error))
        return failed(InstallStatus::invalid, std::move(error));
    if (!game_stopped(error)) return failed(InstallStatus::invalid, std::move(error));
    const auto generation = recover_generation(fs::path(paths.game_root));
    if (!generation.ok) return failed(InstallStatus::recoverable, generation.error);
    if (has_overlay_state(paths)) return uninstall_overlay(paths, manifest, callback, context);
    if (!migrate_legacy_state_if_needed(paths, manifest, error))
        return failed(InstallStatus::invalid, std::move(error));
    const auto inspection = inspect_installation(paths, manifest);
    if (inspection.status == InstallStatus::vanilla)
        return {true, false, InstallStatus::vanilla, {}};
    if (inspection.status == InstallStatus::recoverable)
        return recover_installation(paths, manifest);
    if (inspection.status != InstallStatus::installed && inspection.status != InstallStatus::steam_restored) {
        const auto loaded = load_install_state(paths.backup_root);
        if (loaded.ok && verified_committed_files(
                paths, manifest, loaded.state, true, error)) {
            return restore_all(paths, loaded.state,
                               InstallOperation::uninstall, callback, context);
        }
        return failed(inspection.status, inspection.error);
    }
    const auto loaded = load_install_state(paths.backup_root);
    if (!loaded.ok) return failed(InstallStatus::invalid, loaded.error);
    return restore_all(paths, loaded.state, InstallOperation::uninstall, callback, context);
}

InstallResult select_language_profile(const InstallPaths& paths,
                                      const InstallManifest& manifest,
                                      std::string_view active_profile,
                                      CommitCheckpoint callback, void* context) {
    try {
        std::wstring error;
        InstallMutex mutex;
        if (!mutex.acquire(error)) return failed(InstallStatus::invalid, std::move(error));
        if (active_profile != original_profile && active_profile != zh_cn_profile)
            return failed(InstallStatus::invalid, L"unsupported localization profile");
        if (!validate_paths(paths, true, error))
            return failed(InstallStatus::invalid, std::move(error));
        if (!game_stopped(error)) {
            const auto status = inspect_installation(paths, manifest).status == InstallStatus::vanilla
                ? InstallStatus::vanilla
                : InstallStatus::invalid;
            return failed(status, std::move(error));
        }
        const auto generation = recover_generation(fs::path(paths.game_root));
        if (!generation.ok) return failed(InstallStatus::recoverable, generation.error);
        if (!has_overlay_state(paths) && has_overlay_package(paths) &&
            (active_profile == zh_cn_profile || fs::exists(paths.backup_root))) {
            const auto installed = install_overlay(paths, manifest, callback, context);
            if (!installed.ok) return installed;
        }
        if (has_overlay_state(paths)) {
            auto inspection = inspect_overlay_installation(paths, manifest, true);
            if (inspection.status == InstallStatus::steam_restored) {
                const auto repaired = install_overlay(paths, manifest, callback, context);
                if (!repaired.ok) return repaired;
                inspection = inspect_overlay_installation(paths, manifest, true);
            }
            if (inspection.status != InstallStatus::installed) return failed(inspection.status, inspection.error);
            std::string disk_identity;
            auto overlay = state_reader::read_install_state_with_identity(paths.resource_root, disk_identity);
            if (!overlay.ok) return failed(InstallStatus::invalid, overlay.error);
            if (overlay.state.active_profile != active_profile) {
                overlay.state.active_profile = active_profile;
                if (!write_install_state_with_identity(paths.resource_root, overlay.state, disk_identity, error))
                    return failed(InstallStatus::recoverable, std::move(error));
            }
            return {true, false, InstallStatus::installed, {}};
        }
        std::string stored;
        auto loaded = state_reader::read_install_state_with_identity(paths.backup_root, stored);
        auto identity = loaded.ok ? committed_file_identity(paths, manifest, loaded.state) : std::string{};
        const bool same_profile = loaded.ok && loaded.state.active_profile == active_profile;
        if (same_profile && !identity.empty() && identity == stored) {
            return {true, false, InstallStatus::installed, {}};
        }
        if (identity.empty()) {
            if (!migrate_legacy_state_if_needed(paths, manifest, error))
                return failed(InstallStatus::invalid, std::move(error));
            loaded = load_install_state(paths.backup_root);
            if (loaded.ok) identity = committed_file_identity(paths, manifest, loaded.state);
        }
        auto inspection = inspect_loaded_installation(paths, manifest, loaded);
        if (inspection.status == InstallStatus::recoverable) {
            const auto recovered = recover_installation(paths, manifest);
            if (!recovered.ok) return recovered;
            loaded = load_install_state(paths.backup_root);
            identity.clear();
            inspection = inspect_loaded_installation(paths, manifest, loaded);
        }
        if (inspection.status == InstallStatus::steam_restored) {
            const auto repaired = repair_installation(paths, manifest, callback, context);
            if (!repaired.ok) return repaired;
            loaded = load_install_state(paths.backup_root);
            identity.clear();
            inspection = inspect_loaded_installation(paths, manifest, loaded);
        }
        if (inspection.status == InstallStatus::vanilla) {
            return active_profile == original_profile
                ? InstallResult{true, false, InstallStatus::vanilla, {}}
                : run_install_transaction(paths, manifest, callback, context);
        }
        if (inspection.status != InstallStatus::installed) {
            if (active_profile == original_profile) {
                if (loaded.ok && verified_committed_files(
                        paths, manifest, loaded.state, false, error)) {
                    return rebuild_profile_from_backup(
                        paths, manifest, loaded.state, original_profile, callback, context);
                }
            }
            return failed(inspection.status, inspection.error.empty()
                ? L"installation cannot select a language profile" : inspection.error);
        }
        if (!loaded.ok) return failed(InstallStatus::invalid, loaded.error);
        if (loaded.state.active_profile == active_profile) {
            if (!identity.empty() && identity == committed_file_identity(paths, manifest, loaded.state))
                write_install_state_with_identity(paths.backup_root, loaded.state, identity, error);
            return {true, false, InstallStatus::installed, {}};
        }
        return rebuild_profile_from_backup(
            paths, manifest, loaded.state, active_profile, callback, context);
    } catch (const std::exception& exception) {
        return failed(InstallStatus::invalid, L"language profile selection failed: " +
                          widen_ascii(exception.what()));
    }
}

InstallResult switch_localization_profile(const InstallPaths& paths,
                                          const InstallManifest& manifest,
                                          std::string_view active_profile,
                                          CommitCheckpoint callback, void* context) {
    return select_language_profile(paths, manifest, active_profile, callback, context);
}

namespace {

InstallResult refresh_committed_state(const InstallPaths& paths, const InstallManifest& manifest,
                                      InstallState& state, std::span<const GenerationArtifact> pending) {
    std::wstring error;
    if (state.schema_version < 2 || state.phase != "committed" ||
        state.active_profile != zh_cn_profile || !state_layout_matches_manifest(state, manifest, error)) {
        return failed(InstallStatus::invalid,
                      error.empty() ? L"committed installation state is not refreshable" : error);
    }
    if (state.installed.size() != manifest.obbs.size() + 1) {
        return failed(InstallStatus::invalid, L"committed installation state has an incomplete installed set");
    }
    const fs::path game(paths.game_root);
    if (!verify_original_set(fs::path(paths.backup_root), state.originals, error)) {
        return failed(InstallStatus::invalid, std::move(error));
    }
    const auto& proxy = state.installed.back();
    if (proxy.relative_path != manifest.game.relative_path || proxy.hash != state.proxy_hash ||
        (!verified_proxy_layout(paths, manifest, state) &&
         !verified_steam_restored_layout(paths, manifest, &state))) {
        return failed(InstallStatus::invalid,
                      L"committed launcher layout is not refreshable");
    }
    std::vector<const GenerationArtifact*> staged_obbs(manifest.obbs.size(), nullptr);
    for (const auto& artifact : pending) {
        if (artifact.destination != GenerationDestination::game_root)
            return failed(InstallStatus::invalid, L"state artifact set contains a non-game destination");
        const auto obb = std::find_if(manifest.obbs.begin(), manifest.obbs.end(), [&](const InstallObb& candidate) {
            return candidate.original.relative_path == artifact.relative_path;
        });
        if (obb == manifest.obbs.end())
            return failed(InstallStatus::invalid, L"state artifact set contains an unknown OBB");
        auto& staged = staged_obbs[static_cast<std::size_t>(obb - manifest.obbs.begin())];
        if (staged) return failed(InstallStatus::invalid, L"state artifact set contains a duplicate OBB");
        staged = &artifact;
    }
    for (std::size_t index = 0; index < manifest.obbs.size(); ++index) {
        const auto& relative = manifest.obbs[index].original.relative_path;
        const auto* staged = staged_obbs[index];
        const auto path = staged ? fs::path(staged->staged_path) : game / fs::path(relative);
        if (staged && (!absolute_normal(path) ||
                       !equals_ignore_case(path.parent_path().wstring(), game.wstring()) ||
                       !safe_component(path, false, error))) {
            return failed(InstallStatus::invalid, error.empty() ? L"state artifact staged OBB is unsafe" : error);
        }
        if (!inspect_obb(path.wstring()).ok) {
            return failed(InstallStatus::invalid, staged ? L"state artifact staged OBB is unsafe" :
                                                         L"committed OBB layout is not refreshable");
        }
        auto installed = describe(path, relative);
        if (staged && (installed.relative_path.empty() || installed.hash != staged->output_sha256))
            return failed(InstallStatus::invalid, L"state artifact staged OBB digest mismatch");
        if (installed.relative_path.empty())
            return failed(InstallStatus::recoverable, L"cannot refresh installed OBB identity");
        state.installed[index] = std::move(installed);
    }
    Sha256 active_manifest_hash{};
    Sha256 payload_hash{};
    if (!profile_identity(manifest, zh_cn_profile, active_manifest_hash) ||
        !payload_tree_identity(paths, manifest, payload_hash, error)) {
        return failed(InstallStatus::invalid,
                      error.empty() ? L"cannot refresh package identity" : std::move(error));
    }
    state.active_manifest_sha256 = active_manifest_hash;
    state.payload_tree_sha256 = payload_hash;
    if (state.generation == (std::numeric_limits<std::uint64_t>::max)())
        return failed(InstallStatus::invalid, L"installation state generation is exhausted");
    ++state.generation;
    state.operation = "repair";
    return {true, false, InstallStatus::installed, {}};
}

}

InstallResult refresh_committed_obb_identity(const InstallPaths& paths,
                                             const InstallManifest& manifest) {
    std::wstring error;
    InstallMutex mutex;
    if (!mutex.acquire(error)) return failed(InstallStatus::invalid, std::move(error));
    if (!validate_paths(paths, true, error))
        return failed(InstallStatus::invalid, std::move(error));
    const auto generation = recover_generation(fs::path(paths.game_root));
    if (!generation.ok) return failed(InstallStatus::recoverable, generation.error);
    auto loaded = load_install_state(paths.backup_root);
    if (!loaded.ok) return failed(InstallStatus::invalid, std::move(loaded.error));
    const auto refreshed = refresh_committed_state(paths, manifest, loaded.state, {});
    if (!refreshed.ok) return refreshed;
    if (!write_install_state_atomic(paths.backup_root, loaded.state, error))
        return failed(InstallStatus::recoverable, std::move(error));
    return {true, false, InstallStatus::installed, {}};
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

PreparedGenerationArtifactResult prepare_committed_install_state_artifact(
    const InstallPaths& paths,
    const InstallManifest& manifest,
    const std::vector<GenerationArtifact>& pending_artifacts) {
    PreparedGenerationArtifactResult result;
    std::wstring error;
    fs::path temporary_directory;
    fs::path staged_path;
    const auto cleanup_artifacts = [&]() {
        if (!staged_path.empty()) DeleteFileW(staged_path.c_str());
        if (!temporary_directory.empty()) {
            std::error_code ec;
            fs::remove_all(temporary_directory, ec);
        }
    };
    try {
        InstallMutex mutex;
        if (!mutex.acquire(error)) {
            result.error = std::move(error);
            return result;
        }
        if (!validate_paths(paths, false, error)) {
            result.error = std::move(error);
            return result;
        }
        const auto generation = recover_generation(fs::path(paths.game_root));
        if (!generation.ok) {
            result.error = std::move(generation.error);
            return result;
        }

        const auto loaded = load_install_state(paths.backup_root);
        if (!loaded.ok) {
            result.error = std::move(loaded.error);
            return result;
        }
        const auto current_state_file = describe(
            fs::path(paths.backup_root) / L"install.state", "install.state");
        if (current_state_file.relative_path.empty()) {
            result.error = L"cannot describe current installation state";
            return result;
        }
        auto state = loaded.state;
        const auto refreshed = refresh_committed_state(paths, manifest, state, pending_artifacts);
        if (!refreshed.ok) {
            result.error = refreshed.error;
            return result;
        }
        state.release = manifest.release;

        // Serialize to a temporary directory, then publish a game-root child
        // that commit_installation_generation can atomically move into backup.
        const fs::path root(paths.game_root);
        bool reserved = false;
        for (unsigned attempt = 0; attempt < 64 && !reserved; ++attempt) {
            const auto tick = std::to_wstring(GetTickCount64() + attempt);
            temporary_directory = root / (L".sfh-install-state-" + tick + L"-" +
                                           std::to_wstring(attempt) + L".tmp");
            std::error_code ec;
            reserved = fs::create_directory(temporary_directory, ec) && !ec;
            if (!reserved && ec) {
                result.error = L"cannot create temporary state directory";
                cleanup_artifacts();
                return result;
            }
        }
        if (!reserved) {
            result.error = L"cannot reserve temporary state directory";
            cleanup_artifacts();
            return result;
        }
        if (!write_install_state_atomic(temporary_directory.wstring(), state, error)) {
            result.error = std::move(error);
            cleanup_artifacts();
            return result;
        }
        const fs::path temporary_state = temporary_directory / L"install.state";
        for (unsigned attempt = 0; attempt < 64; ++attempt) {
            staged_path = root / (L".sfh-install-state-" +
                                  std::to_wstring(GetTickCount64() + attempt) + L".staged");
            if (MoveFileExW(temporary_state.c_str(), staged_path.c_str(), MOVEFILE_WRITE_THROUGH))
                break;
            if (GetLastError() != ERROR_FILE_EXISTS && GetLastError() != ERROR_ALREADY_EXISTS) {
                result.error = L"cannot publish staged state artifact";
                cleanup_artifacts();
                return result;
            }
            staged_path.clear();
        }
        if (staged_path.empty()) {
            result.error = L"cannot reserve staged state artifact";
            cleanup_artifacts();
            return result;
        }
        std::error_code ec;
        fs::remove(temporary_directory, ec);
        if (ec) {
            result.error = L"cannot remove temporary state directory";
            cleanup_artifacts();
            return result;
        }
        const auto state_file = describe(staged_path, "install.state");
        if (state_file.relative_path.empty()) {
            result.error = L"cannot describe staged state artifact";
            cleanup_artifacts();
            return result;
        }
        GenerationArtifact state_artifact{state_file.relative_path, staged_path.wstring(),
                                          state_file.hash, GenerationDestination::backup_root,
                                          {GenerationDestinationPrecondition::exists,
                                           current_state_file.hash}};
        result.ok = true;
        result.artifact = std::move(state_artifact);
        temporary_directory.clear();
        staged_path.clear();
        return result;
    } catch (const std::exception& exception) {
        result.error = L"state artifact preparation failed: " + widen_ascii(exception.what());
    }
    cleanup_artifacts();
    return result;
}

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
    try {
        const fs::path root(game_root);
        std::wstring error;
        if (!absolute_normal(root) || !safe_component(root, true, error)) return {false, std::move(error)};
        InstallMutex mutex;
        if (!mutex.acquire(error)) return {false, std::move(error)};
        const auto recovered = recover_generation(root);
        if (!recovered.ok) return recovered;
        const auto receipt = generation_destination_root(root, GenerationDestination::resource_root) /
            fs::path(locale_update_manifest_path);
        const GenerationArtifact* overlay = nullptr;
        bool has_update_manifest = false;
        for (const auto& artifact : artifacts) {
            if (artifact.destination != GenerationDestination::resource_root)
                return {false, L"invalid locale overlay publication"};
            if (artifact.relative_path == locale_overlay_path) overlay = &artifact;
            else if (artifact.relative_path == locale_update_manifest_path) has_update_manifest = true;
            else if (!artifact.relative_path.starts_with("mods/textures/zh/"))
                return {false, L"invalid locale overlay publication"};
        }
        if (!overlay)
            return {false, L"invalid locale overlay publication"};
        if (has_update_manifest) return commit_installation_generation(game_root, artifacts);
        if (fs::exists(receipt)) {
            constexpr std::string_view empty_receipt = "{}\n";
            Sha256 digest{};
            if (!sha256_text(empty_receipt, digest)) return {false, L"cannot prepare empty update manifest"};
            OverlayInstallStages staged_receipt{root, next_transaction_id(), {}};
            const auto& clear = staged_receipt.add(std::string(locale_update_manifest_path), digest,
                                                  GenerationDestination::resource_root);
            if (!write_overlay_stage(clear, empty_receipt, error)) return {false, std::move(error)};
            auto generation = artifacts;
            generation.push_back(clear);
            return commit_installation_generation(game_root, generation);
        }
        if (artifacts.size() > 1) return commit_installation_generation(game_root, artifacts);
        const fs::path staged(overlay->staged_path);
        if (!absolute_normal(staged) || !equals_ignore_case(staged.parent_path().wstring(), root.wstring()) ||
            !safe_component(staged, false, error) || !safe_generation_parent(
                root, GenerationDestination::resource_root, locale_overlay_path, true, error))
            return {false, std::move(error)};
        const auto installed = receipt.parent_path() / L"locale.sfhpak";
        if (fs::exists(installed) && !safe_component(installed, false, error)) return {false, std::move(error)};
        const HANDLE file = CreateFileW(staged.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                                        FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE) return {false, L"cannot open staged locale overlay"};
        const bool flushed = FlushFileBuffers(file) != FALSE;
        CloseHandle(file);
        if (!flushed || !MoveFileExW(staged.c_str(), installed.c_str(),
                                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
            return {false, L"cannot publish locale overlay"};
        return {true, {}};
    } catch (const std::exception&) {
        return {false, L"cannot publish locale overlay"};
    }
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

#include "sfh/install_transaction.h"
#include "sfh/install_state_reader.h"
#include "sfh/native_archive_io.h"
#include "sfh/native_json.h"
#include "install_state_reader_internal.h"

#include <Windows.h>

#include <algorithm>
#include <exception>
#include <filesystem>
#include <limits>
#include <string_view>
#include <utility>

namespace sfh::state_reader {
installer::StateResult read_install_state_with_identity(const std::filesystem::path& root,
                                                         std::string& file_identity);
}

namespace {
using namespace sfh::state_reader;
using sfh::native_json::JsonValue;

constexpr std::uint64_t maximum_generation_lock_size = 1024ULL * 1024ULL;
constexpr std::wstring_view manifest_relative_path = L"localization\\install.manifest";
std::filesystem::path joined_path(const std::wstring& root, std::wstring_view relative) {
    return std::filesystem::path(root) / std::wstring(relative);
}

bool read_generation_lock_file(const std::filesystem::path& path, std::string& bytes,
                               std::wstring& error) {
    const DWORD attributes = GetFileAttributesW(path.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES ||
        (attributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) != 0) {
        error = L"installation generation lock is not a regular file";
        return false;
    }
    UniqueHandle file(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                  OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!file) {
        error = windows_error(L"open installation generation lock");
        return false;
    }
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(file.get(), &size) || size.QuadPart <= 0 ||
        static_cast<std::uint64_t>(size.QuadPart) > maximum_generation_lock_size) {
        error = L"installation generation lock size is invalid";
        return false;
    }
    bytes.resize(static_cast<std::size_t>(size.QuadPart));
    std::size_t completed = 0;
    while (completed < bytes.size()) {
        const DWORD request = static_cast<DWORD>((std::min)(
            bytes.size() - completed,
            static_cast<std::size_t>((std::numeric_limits<DWORD>::max)())));
        DWORD received{};
        if (!ReadFile(file.get(), bytes.data() + completed, request, &received, nullptr) ||
            received == 0) {
            error = windows_error(L"read installation generation lock");
            return false;
        }
        completed += received;
    }
    return true;
}

char upper_hex(unsigned value) noexcept {
    return static_cast<char>(value < 10 ? '0' + value : 'A' + value - 10);
}

std::string encode_path(std::string_view decoded) {
    std::string result;
    for (const unsigned char byte : decoded) {
        if (byte >= 0x20 && byte <= 0x7E && byte != '%') {
            result.push_back(static_cast<char>(byte));
        } else {
            result.push_back('%');
            result.push_back(upper_hex(byte >> 4));
            result.push_back(upper_hex(byte & 0x0F));
        }
    }
    return result;
}

struct PendingReplacement {
    std::string obb_path;
    sfh::installer::InstallReplacement replacement;
};

bool parse_manifest_rows(const std::vector<std::string_view>& lines,
                         sfh::installer::InstallManifest& manifest, std::wstring& error) {
    bool seen_schema = false;
    bool seen_release = false;
    bool seen_game = false;
    bool seen_zlib = false;
    std::vector<std::string> disk_paths;
    std::vector<PendingReplacement> pending;

    for (std::size_t line_index = 0; line_index < lines.size(); ++line_index) {
        const auto fields = split_fields(lines[line_index]);
        const std::string_view kind = fields.front();
        if (kind == "schema") {
            if (line_index != 0 || fields.size() != 2 || seen_schema ||
                fields[1] != "sorcery-font-hook-obb-install/v1") {
                error = L"invalid manifest schema record";
                return false;
            }
            seen_schema = true;
        } else if (kind == "release") {
            if (fields.size() != 2 || seen_release ||
                !parse_uint32(fields[1], manifest.release, false)) {
                error = L"invalid release record";
                return false;
            }
            seen_release = true;
        } else if (kind == "game" || kind == "zlib") {
            bool& seen = kind == "game" ? seen_game : seen_zlib;
            auto& file = kind == "game" ? manifest.game : manifest.zlib;
            if (fields.size() != 4 || seen || !parse_file_fields(fields, 1, false, file) ||
                !add_unique_path(disk_paths, file.relative_path)) {
                error = L"invalid singleton file record";
                return false;
            }
            seen = true;
        } else if (kind == "obb") {
            sfh::installer::InstallObb obb;
            if (fields.size() != 4 || !parse_file_fields(fields, 1, false, obb.original) ||
                !add_unique_path(disk_paths, obb.original.relative_path)) {
                error = L"invalid or duplicate OBB record";
                return false;
            }
            manifest.obbs.push_back(std::move(obb));
        } else if (kind == "replace") {
            PendingReplacement item;
            std::uint64_t packed_size = 0;
            const std::wstring line_suffix = L" at line " + std::to_wstring(line_index + 1);
            if (fields.size() != 9) { error = L"wrong replacement field count" + line_suffix; return false; }
            if (!decode_path(fields[1], item.obb_path)) { error = L"invalid replacement OBB path" + line_suffix; return false; }
            if (!decode_path(fields[2], item.replacement.entry_name)) { error = L"invalid replacement entry path" + line_suffix; return false; }
            if (!decode_path(fields[3], item.replacement.payload.relative_path)) { error = L"invalid replacement payload path" + line_suffix; return false; }
            if (!parse_uint64(fields[4], packed_size, true)) { error = L"invalid replacement packed size" + line_suffix; return false; }
            if (!parse_hash(fields[5], item.replacement.payload.hash)) { error = L"invalid replacement packed hash" + line_suffix; return false; }
            if (!parse_uint32(fields[6], item.replacement.decoded_size, true)) { error = L"invalid replacement decoded size" + line_suffix; return false; }
            if (!parse_hash(fields[7], item.replacement.decoded_hash)) { error = L"invalid replacement decoded hash" + line_suffix; return false; }
            if (fields[8] != "raw" && fields[8] != "zlib") { error = L"invalid replacement policy" + line_suffix; return false; }
            if (!add_unique_path(disk_paths, item.replacement.payload.relative_path)) { error = L"duplicate replacement payload path" + line_suffix; return false; }
            item.replacement.payload.size = packed_size;
            item.replacement.compressed = fields[8] == "zlib";
            for (const auto& existing : pending) {
                if (windows_equal(existing.obb_path, item.obb_path) &&
                    windows_equal(existing.replacement.entry_name, item.replacement.entry_name)) {
                    error = L"duplicate or case-colliding replacement";
                    return false;
                }
            }
            pending.push_back(std::move(item));
        } else {
            error = L"unknown manifest record kind";
            return false;
        }
    }

    if (!seen_schema || !seen_release || !seen_game || !seen_zlib || manifest.obbs.empty()) {
        error = L"manifest is missing required records";
        return false;
    }
    for (auto& item : pending) {
        const auto found = std::find_if(manifest.obbs.begin(), manifest.obbs.end(),
            [&](const sfh::installer::InstallObb& obb) {
                return obb.original.relative_path == item.obb_path;
            });
        if (found == manifest.obbs.end()) {
            error = L"replacement references an unknown OBB";
            return false;
        }
        found->replacements.push_back(std::move(item.replacement));
    }
    return true;
}

bool validate_state_for_write(const sfh::installer::InstallState& state, std::wstring& error) {
    if ((state.schema_version != 2 && state.schema_version != 3) || state.release == 0 || !is_token(state.transaction_id) ||
        state.originals.empty() || !validate_state_journal(state, error)) {
        if (error.empty()) error = L"state is missing required values";
        return false;
    }
    if (!is_token(state.phase)) {
        error = L"state is missing required values";
        return false;
    }
    std::vector<std::string> original_paths;
    std::vector<std::string> installed_paths;
    std::vector<std::string> swap_paths;
    for (const auto& file : state.originals) {
        if (!validate_decoded_path(file.relative_path) ||
            !add_unique_path(original_paths, file.relative_path)) {
            error = L"state contains an invalid original path";
            return false;
        }
    }
    for (const auto& file : state.installed) {
        if (!validate_decoded_path(file.relative_path) ||
            !add_unique_path(installed_paths, file.relative_path)) {
            error = L"state contains an invalid installed path";
            return false;
        }
    }
    for (const auto& swap : state.completed_swaps) {
        if (!validate_decoded_path(swap) || !add_unique_path(swap_paths, swap) ||
            !std::ranges::any_of(state.installed, [&](const sfh::installer::InstallFile& file) {
                return file.relative_path == swap;
            })) {
            error = L"state contains an invalid completed swap";
            return false;
        }
    }
    return true;
}

std::string serialize_state(const sfh::installer::InstallState& state) {
    std::string bytes = "schema\t" + std::string(state.schema_version == 3 ? observed_state_schema : current_state_schema) + "\r\nrelease\t" +
        std::to_string(state.release) + "\r\nbase\t" + state.base +
        "\r\nactive_profile\t" + state.active_profile +
        "\r\nactive_manifest_sha256\t" + sfh::installer::hex_digest(state.active_manifest_sha256, true) +
        "\r\npayload_tree_sha256\t" + sfh::installer::hex_digest(state.payload_tree_sha256, true) +
        "\r\ngeneration\t" + std::to_string(state.generation) +
        "\r\noperation\t" + state.operation + "\r\ntransaction\t" + state.transaction_id +
        "\r\nphase\t" + state.phase + "\r\nproxy\t" + sfh::installer::hex_digest(state.proxy_hash, true) + "\r\n";
    const auto append_file = [&](std::string_view kind, const sfh::installer::InstallFile& file) {
        bytes += kind;
        bytes += '\t';
        bytes += encode_path(file.relative_path);
        bytes += '\t';
        bytes += std::to_string(file.size);
        bytes += '\t';
        bytes += sfh::installer::hex_digest(file.hash, true);
        bytes += "\r\n";
    };
    for (const auto& file : state.originals) append_file("original", file);
    for (const auto& file : state.installed) append_file("installed", file);
    for (const auto& swap : state.completed_swaps) {
        bytes += "swap\t" + encode_path(swap) + "\r\n";
    }
    return bytes;
}

bool write_all(HANDLE file, std::string_view bytes, std::wstring& error) {
    std::size_t completed = 0;
    while (completed < bytes.size()) {
        const auto remaining = bytes.size() - completed;
        const DWORD request = static_cast<DWORD>((std::min)(
            remaining, static_cast<std::size_t>((std::numeric_limits<DWORD>::max)())));
        DWORD written = 0;
        if (!WriteFile(file, bytes.data() + completed, request, &written, nullptr) || written == 0) {
            error = windows_error(L"write state file");
            return false;
        }
        completed += written;
    }
    return true;
}

bool flush_directory_where_supported(const std::filesystem::path& root, std::wstring& error) {
    UniqueHandle directory(CreateFileW(root.c_str(), GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS, nullptr));
    if (!directory) {
        const DWORD code = GetLastError();
        if (code == ERROR_ACCESS_DENIED || code == ERROR_INVALID_FUNCTION ||
            code == ERROR_INVALID_HANDLE || code == ERROR_NOT_SUPPORTED) {
            return true;
        }
        error = windows_error(L"open backup directory", code);
        return false;
    }
    if (FlushFileBuffers(directory.get())) return true;
    const DWORD code = GetLastError();
    if (code == ERROR_ACCESS_DENIED || code == ERROR_INVALID_FUNCTION ||
        code == ERROR_INVALID_HANDLE || code == ERROR_NOT_SUPPORTED) {
        return true;
    }
    error = windows_error(L"flush backup directory", code);
    return false;
}

constexpr char generation_schema[] = "sorcery-installation-generation/v1";

bool read_generation(const JsonValue& root, sfh::installer::InstallationGenerationLock& generation,
                     std::wstring& error) {
    const auto read_digest = [](const JsonValue& object, std::string_view key, sfh::installer::Sha256& digest) {
        const auto* value = object.member(key);
        return value && value->kind == JsonValue::Kind::string &&
            sfh::installer::parse_hex_digest(value->string_value, digest);
    };
    std::string schema;
    const auto* obbs = root.member("obbs");
    if (!sfh::native_json::string_member(root, "schema", schema, error) || schema != generation_schema ||
        !obbs || obbs->kind != JsonValue::Kind::array || obbs->array_value.empty() ||
        !read_digest(root, "paratranz_set_sha256", generation.paratranz_set_sha256) ||
        !read_digest(root, "registry_sha256", generation.registry_sha256) ||
        !read_digest(root, "runtime_layouts_sha256", generation.runtime_layouts_sha256) ||
        !read_digest(root, "hook_dll_sha256", generation.hook_dll_sha256)) return false;
    for (const auto& item : obbs->array_value) {
        sfh::installer::GenerationObbIdentity obb;
        if (!sfh::native_json::string_member(item, "path", obb.relative_path, error) ||
            !read_digest(item, "input_sha256", obb.input_sha256) ||
            !read_digest(item, "output_sha256", obb.output_sha256)) return false;
        generation.obbs.push_back(std::move(obb));
    }
    return true;
}

}

namespace sfh::installer {

ManifestResult load_install_manifest(const std::wstring& package_root) {
    ManifestResult result;
    try {
        std::string bytes;
        if (!read_text_file(joined_path(package_root, manifest_relative_path), bytes, result.error)) {
            return result;
        }
        return parse_install_manifest(bytes);
    } catch (const std::exception&) {
        result.error = L"manifest parsing failed";
        return result;
    }
}

ManifestResult parse_install_manifest(std::string_view bytes) {
    ManifestResult result;
    try {
        if (bytes.empty() || bytes.size() > 16U * 1024U * 1024U) {
            result.error = L"text file size is invalid";
            return result;
        }
        std::vector<std::string_view> lines;
        if (!split_ascii_crlf(bytes, lines, result.error) ||
            !parse_manifest_rows(lines, result.manifest, result.error)) {
            result.manifest = {};
            return result;
        }
        result.ok = true;
        return result;
    } catch (const std::exception&) {
        result.manifest = {};
        result.error = L"manifest parsing failed";
        return result;
    }
}

StateResult load_install_state(const std::wstring& backup_root) {
    std::string file_identity;
    return state_reader::read_install_state_with_identity(backup_root, file_identity);
}

bool serialize_install_state(const InstallState& state, std::string& bytes,
                             std::wstring& error) {
    error.clear();
    bytes.clear();
    try {
        if (!validate_state_for_write(state, error)) return false;
        bytes = serialize_state(state);
        return true;
    } catch (const std::exception&) {
        bytes.clear();
        error = L"state serialization failed";
        return false;
    }
}

bool write_install_state_with_identity(const std::wstring& backup_root, const InstallState& state,
                                       std::string_view file_identity, std::wstring& error) {
    error.clear();
    std::filesystem::path temporary;
    try {
        const auto root = std::filesystem::path(backup_root);
        if (!validate_backup_root(root, error)) return false;
        const auto final_path = root / std::wstring(state_file_name);
        const DWORD final_attributes = GetFileAttributesW(final_path.c_str());
        if (final_attributes != INVALID_FILE_ATTRIBUTES &&
            ((final_attributes & FILE_ATTRIBUTE_DIRECTORY) != 0 ||
             (final_attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0)) {
            error = L"state destination is not a regular file";
            return false;
        }

        UniqueHandle file;
        for (unsigned attempt = 0; attempt < 64; ++attempt) {
            const std::wstring name = L"install.state.tmp-" + std::to_wstring(GetCurrentProcessId()) +
                L"-" + std::to_wstring(GetTickCount64()) + L"-" + std::to_wstring(attempt);
            temporary = root / name;
            file.reset(CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                                   FILE_ATTRIBUTE_NORMAL, nullptr));
            if (file) break;
            if (GetLastError() != ERROR_FILE_EXISTS && GetLastError() != ERROR_ALREADY_EXISTS) {
                error = windows_error(L"create temporary state file");
                return false;
            }
        }
        if (!file) {
            error = L"cannot reserve a temporary state file";
            return false;
        }

        std::string bytes;
        if (!serialize_install_state(state, bytes, error)) {
            file.reset();
            DeleteFileW(temporary.c_str());
            return false;
        }
        if (!file_identity.empty()) {
            bytes += "file_identity\t";
            bytes += file_identity;
            bytes += "\r\n";
        }
        if (!write_all(file.get(), bytes, error) || !FlushFileBuffers(file.get())) {
            if (error.empty()) error = windows_error(L"flush temporary state file");
            file.reset();
            DeleteFileW(temporary.c_str());
            return false;
        }
        file.reset();

        if (!MoveFileExW(temporary.c_str(), final_path.c_str(),
                         MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            error = windows_error(L"publish state file");
            DeleteFileW(temporary.c_str());
            return false;
        }
        temporary.clear();
        return flush_directory_where_supported(root, error);
    } catch (const std::exception&) {
        if (!temporary.empty()) DeleteFileW(temporary.c_str());
        error = L"state serialization failed";
        return false;
    }
}

bool write_install_state_atomic(const std::wstring& backup_root, const InstallState& state,
                                std::wstring& error) {
    return write_install_state_with_identity(backup_root, state, {}, error);
}

GenerationLockResult build_installation_generation_lock(
    const InstallationGenerationLock& generation) {
    if (generation.obbs.empty()) {
        return {false, {}, L"installation generation has no OBB identities"};
    }
    std::vector<std::string> paths;
    std::vector<const GenerationObbIdentity*> canonical_obbs;
    canonical_obbs.reserve(generation.obbs.size());
    for (const auto& obb : generation.obbs) {
        if (!validate_decoded_path(obb.relative_path) ||
            !obb.relative_path.ends_with(".obb") ||
            obb.relative_path.find('/') != std::string::npos ||
            !add_unique_path(paths, obb.relative_path)) {
            return {false, {}, L"installation generation has an invalid OBB identity"};
        }
        canonical_obbs.push_back(&obb);
    }
    std::ranges::sort(canonical_obbs, {}, [](const GenerationObbIdentity* obb) {
        return obb->relative_path;
    });
    const auto digest = [](const Sha256& hash) {
        return JsonValue::string(hex_digest(hash));
    };
    auto obbs = JsonValue::array();
    for (const auto* obb : canonical_obbs) {
        auto item = JsonValue::object();
        item.object_value.emplace_back("path", JsonValue::string(obb->relative_path));
        item.object_value.emplace_back("input_sha256", digest(obb->input_sha256));
        item.object_value.emplace_back("output_sha256", digest(obb->output_sha256));
        obbs.array_value.push_back(std::move(item));
    }
    auto root = JsonValue::object();
    root.object_value.emplace_back("schema", JsonValue::string(generation_schema));
    root.object_value.emplace_back("paratranz_set_sha256", digest(generation.paratranz_set_sha256));
    root.object_value.emplace_back("registry_sha256", digest(generation.registry_sha256));
    root.object_value.emplace_back("obbs", std::move(obbs));
    root.object_value.emplace_back("runtime_layouts_sha256", digest(generation.runtime_layouts_sha256));
    root.object_value.emplace_back("hook_dll_sha256", digest(generation.hook_dll_sha256));
    return {true, native_json::serialize_json(root) + '\n', {}};
}

GenerationLockLoadResult load_installation_generation_lock(const std::wstring& path) {
    GenerationLockLoadResult result;
    try {
        std::string bytes;
        if (!read_generation_lock_file(std::filesystem::path(path), bytes, result.error))
            return result;
        const auto root = native_json::parse_json(bytes, result.error, 3, maximum_generation_lock_size);
        if (!root) {
            result.generation = {};
            return result;
        }
        if (!read_generation(*root, result.generation, result.error)) {
            result.generation = {};
            if (result.error.empty()) result.error = L"installation generation lock is not strict canonical JSON";
            return result;
        }
        const auto canonical = build_installation_generation_lock(result.generation);
        if (!canonical.ok || canonical.canonical_json != bytes) {
            result.generation = {};
            result.error = L"installation generation lock is not canonical";
            return result;
        }
        result.ok = true;
        return result;
    } catch (const std::exception&) {
        result.generation = {};
        result.error = L"installation generation lock parsing failed";
        return result;
    }
}

}

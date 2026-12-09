#include "sfh/install_state_reader.h"
#include "install_state_reader_internal.h"

#include <algorithm>
#include <charconv>
#include <exception>
#include <filesystem>
#include <limits>
#include <new>
#include <string_view>
#include <utility>

namespace sfh::state_reader {

constexpr std::uint64_t maximum_text_file_size = 16ULL * 1024ULL * 1024ULL;
constexpr std::string_view legacy_state_schema = "sorcery-font-hook-install-state/v1";
constexpr std::string_view original_base = "original";
constexpr std::string_view overlay_base = "overlay";

std::wstring windows_error(std::wstring_view operation, DWORD code) {
    return std::wstring(operation) + L" failed (Win32 " + std::to_wstring(code) + L")";
}

bool read_text_file(const std::filesystem::path& path, std::string& bytes, std::wstring& error) {
    UniqueHandle file(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                  OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!file) {
        error = windows_error(L"open text file");
        return false;
    }

    LARGE_INTEGER size{};
    if (!GetFileSizeEx(file.get(), &size) || size.QuadPart <= 0 ||
        static_cast<std::uint64_t>(size.QuadPart) > maximum_text_file_size) {
        error = L"text file size is invalid";
        return false;
    }

    try {
        bytes.resize(static_cast<std::size_t>(size.QuadPart));
    } catch (const std::bad_alloc&) {
        error = L"cannot allocate text file buffer";
        return false;
    }

    std::size_t completed = 0;
    while (completed < bytes.size()) {
        const auto remaining = bytes.size() - completed;
        const DWORD request = static_cast<DWORD>((std::min)(
            remaining, static_cast<std::size_t>((std::numeric_limits<DWORD>::max)())));
        DWORD received = 0;
        if (!ReadFile(file.get(), bytes.data() + completed, request, &received, nullptr) ||
            received == 0) {
            error = windows_error(L"read text file");
            return false;
        }
        completed += received;
    }
    return true;
}

bool split_ascii_crlf(std::string_view bytes, std::vector<std::string_view>& lines,
                      std::wstring& error) {
    if (bytes.size() >= 3 && static_cast<unsigned char>(bytes[0]) == 0xEF &&
        static_cast<unsigned char>(bytes[1]) == 0xBB &&
        static_cast<unsigned char>(bytes[2]) == 0xBF) {
        error = L"UTF-8 BOM is not allowed";
        return false;
    }
    if (bytes.size() < 2 || !bytes.ends_with("\r\n")) {
        error = L"text file must use terminated CRLF records";
        return false;
    }

    for (std::size_t index = 0; index < bytes.size(); ++index) {
        const unsigned char byte = static_cast<unsigned char>(bytes[index]);
        if (byte == '\t') continue;
        if (byte == '\r') {
            if (index + 1 >= bytes.size() || bytes[index + 1] != '\n') {
                error = L"bare carriage return is not allowed";
                return false;
            }
            continue;
        }
        if (byte == '\n') {
            if (index == 0 || bytes[index - 1] != '\r') {
                error = L"bare line feed is not allowed";
                return false;
            }
            continue;
        }
        if (byte < 0x20 || byte > 0x7E) {
            error = L"manifest transport must be ASCII without control bytes";
            return false;
        }
    }

    std::size_t first = 0;
    while (first < bytes.size()) {
        const std::size_t end = bytes.find("\r\n", first);
        if (end == std::string_view::npos || end == first) {
            error = L"empty or unterminated record is not allowed";
            return false;
        }
        lines.push_back(bytes.substr(first, end - first));
        first = end + 2;
    }
    return true;
}

std::vector<std::string_view> split_fields(std::string_view line) {
    std::vector<std::string_view> fields;
    std::size_t first = 0;
    while (true) {
        const std::size_t end = line.find('\t', first);
        fields.push_back(line.substr(first, end - first));
        if (end == std::string_view::npos) return fields;
        first = end + 1;
    }
}

bool parse_uint64(std::string_view text, std::uint64_t& value, bool allow_zero) noexcept {
    if (text.empty() || (text.size() > 1 && text.front() == '0')) return false;
    const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value, 10);
    return parsed.ec == std::errc{} && parsed.ptr == text.data() + text.size() &&
        (allow_zero || value != 0);
}

bool parse_uint32(std::string_view text, std::uint32_t& value, bool allow_zero) noexcept {
    std::uint64_t wide = 0;
    if (!parse_uint64(text, wide, allow_zero) ||
        wide > (std::numeric_limits<std::uint32_t>::max)()) {
        return false;
    }
    value = static_cast<std::uint32_t>(wide);
    return true;
}

static int hex_value(char character) noexcept {
    if (character >= '0' && character <= '9') return character - '0';
    if (character >= 'A' && character <= 'F') return character - 'A' + 10;
    return -1;
}

bool parse_hash(std::string_view text, sfh::installer::Sha256& hash) noexcept {
    if (text.size() != hash.size() * 2) return false;
    for (std::size_t index = 0; index < hash.size(); ++index) {
        const int high = hex_value(text[index * 2]);
        const int low = hex_value(text[index * 2 + 1]);
        if (high < 0 || low < 0) return false;
        hash[index] = static_cast<unsigned char>((high << 4) | low);
    }
    return true;
}

static bool utf8_to_wide(std::string_view text, std::wstring& wide) {
    if (text.empty() || text.size() > static_cast<std::size_t>((std::numeric_limits<int>::max)())) {
        return false;
    }
    const int count = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(),
                                          static_cast<int>(text.size()), nullptr, 0);
    if (count <= 0) return false;
    wide.resize(static_cast<std::size_t>(count));
    return MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(),
                               static_cast<int>(text.size()), wide.data(), count) == count;
}

static bool is_reserved_component(std::wstring_view component) {
    const std::size_t dot = component.find(L'.');
    std::wstring_view stem = component.substr(0, dot);
    if (CompareStringOrdinal(stem.data(), static_cast<int>(stem.size()), L"CON", 3, TRUE) == CSTR_EQUAL ||
        CompareStringOrdinal(stem.data(), static_cast<int>(stem.size()), L"PRN", 3, TRUE) == CSTR_EQUAL ||
        CompareStringOrdinal(stem.data(), static_cast<int>(stem.size()), L"AUX", 3, TRUE) == CSTR_EQUAL ||
        CompareStringOrdinal(stem.data(), static_cast<int>(stem.size()), L"NUL", 3, TRUE) == CSTR_EQUAL) {
        return true;
    }
    if (stem.size() == 4) {
        const bool numbered = stem[3] >= L'1' && stem[3] <= L'9';
        if (numbered &&
            (CompareStringOrdinal(stem.data(), 3, L"COM", 3, TRUE) == CSTR_EQUAL ||
             CompareStringOrdinal(stem.data(), 3, L"LPT", 3, TRUE) == CSTR_EQUAL)) {
            return true;
        }
    }
    return false;
}

bool validate_decoded_path(std::string_view path) {
    if (path.empty() || path.front() == '/' || path.back() == '/' ||
        path.find('\\') != std::string_view::npos) {
        return false;
    }
    std::wstring wide;
    if (!utf8_to_wide(path, wide)) return false;
    for (const wchar_t character : wide) {
        if (character < 0x20 || (character >= 0x7F && character <= 0x9F) ||
            character == L'<' || character == L'>' || character == L':' ||
            character == L'"' || character == L'|' || character == L'?' ||
            character == L'*' || character == L'\\') {
            return false;
        }
    }

    const std::wstring_view wide_view{wide};
    std::size_t first = 0;
    while (first < wide.size()) {
        const std::size_t end = wide.find(L'/', first);
        const std::wstring_view component = wide_view.substr(first, end - first);
        if (component.empty() || component == L"." || component == L".." ||
            component.back() == L'.' || component.back() == L' ' ||
            is_reserved_component(component)) {
            return false;
        }
        if (end == std::wstring::npos) break;
        first = end + 1;
    }
    return true;
}

bool decode_path(std::string_view encoded, std::string& decoded) {
    decoded.clear();
    decoded.reserve(encoded.size());
    for (std::size_t index = 0; index < encoded.size(); ++index) {
        const char character = encoded[index];
        if (character != '%') {
            if (character == '\\') return false;
            decoded.push_back(character);
            continue;
        }
        if (index + 2 >= encoded.size()) return false;
        const int high = hex_value(encoded[index + 1]);
        const int low = hex_value(encoded[index + 2]);
        if (high < 0 || low < 0) return false;
        const unsigned char byte = static_cast<unsigned char>((high << 4) | low);
        if (byte == '/' || byte == '\\' || byte < 0x20 || byte == 0x7F) return false;
        decoded.push_back(static_cast<char>(byte));
        index += 2;
    }
    return validate_decoded_path(decoded);
}

bool windows_equal(std::string_view left, std::string_view right) {
    std::wstring left_wide;
    std::wstring right_wide;
    if (!utf8_to_wide(left, left_wide) || !utf8_to_wide(right, right_wide)) return false;
    return CompareStringOrdinal(left_wide.data(), static_cast<int>(left_wide.size()),
                                right_wide.data(), static_cast<int>(right_wide.size()), TRUE) ==
        CSTR_EQUAL;
}

bool add_unique_path(std::vector<std::string>& paths, const std::string& path) {
    if (std::ranges::any_of(paths, [&](const std::string& existing) {
            return windows_equal(existing, path);
        })) {
        return false;
    }
    paths.push_back(path);
    return true;
}

bool is_token(std::string_view text) noexcept {
    if (text.empty()) return false;
    for (const char character : text) {
        const bool allowed = (character >= 'A' && character <= 'Z') ||
            (character >= 'a' && character <= 'z') ||
            (character >= '0' && character <= '9') || character == '-' || character == '_';
        if (!allowed) return false;
    }
    return true;
}

bool parse_file_fields(const std::vector<std::string_view>& fields, std::size_t path_index,
                       bool allow_zero_size, sfh::installer::InstallFile& file) {
    return decode_path(fields[path_index], file.relative_path) &&
        parse_uint64(fields[path_index + 1], file.size, allow_zero_size) &&
        parse_hash(fields[path_index + 2], file.hash);
}

static bool known_operation(std::string_view operation) noexcept {
    return operation == "install" || operation == "recover" || operation == "repair" ||
        operation == "uninstall" || operation == "switch";
}

static bool known_phase(std::string_view phase) noexcept {
    return phase == "backing_up" || phase == "staged" || phase == "committing_obbs" ||
        phase == "committing_proxy" || phase == "committed" || phase == "restoring";
}

static bool nonzero_hash(const sfh::installer::Sha256& hash) noexcept {
    return std::ranges::any_of(hash, [](unsigned char byte) { return byte != 0; });
}

static bool completed_swaps_are_prefix(const sfh::installer::InstallState& state) noexcept {
    if (state.completed_swaps.size() > state.installed.size()) return false;
    for (std::size_t index = 0; index < state.completed_swaps.size(); ++index) {
        if (state.completed_swaps[index] != state.installed[index].relative_path) return false;
    }
    return true;
}

bool validate_state_journal(const sfh::installer::InstallState& state, std::wstring& error) {
    if (!known_phase(state.phase) || !completed_swaps_are_prefix(state)) {
        error = L"state journal has an unknown phase or non-prefix completed swaps";
        return false;
    }
    if ((state.phase == "backing_up" || state.phase == "staged") &&
        !state.completed_swaps.empty()) {
        error = L"state journal records swaps before commit";
        return false;
    }
    if (state.phase == "committed" && state.completed_swaps.size() != state.installed.size()) {
        error = L"committed state does not record every installed swap";
        return false;
    }
    if (state.schema_version >= 2) {
        if (!known_operation(state.operation) ||
            (state.base != original_base && state.base != overlay_base) ||
            !is_token(state.active_profile) || !nonzero_hash(state.active_manifest_sha256) ||
            !nonzero_hash(state.payload_tree_sha256) || state.generation == 0) {
            error = L"state v2 identity is invalid";
            return false;
        }
        if (state.base == overlay_base &&
            (state.schema_version != 3 || state.phase == "committing_obbs" ||
             state.installed.size() != 1 || state.installed.front().relative_path != "Sorcery!.exe" ||
             state.originals.front().relative_path != "Sorcery!.exe" ||
             state.installed.front().hash != state.proxy_hash)) {
            error = L"overlay state must bind only the launcher proxy";
            return false;
        }
        if ((state.operation == "recover" || state.operation == "uninstall") &&
            state.phase != "restoring") {
            error = L"state operation and phase are mixed";
            return false;
        }
        if (state.operation == "repair" && state.phase != "committing_proxy" &&
            state.phase != "committed") {
            error = L"repair state has an invalid phase";
            return false;
        }
        if ((state.operation == "install" || state.operation == "switch") &&
            state.phase == "restoring") {
            error = L"profile operation cannot use a restoring phase";
            return false;
        }
    }
    return true;
}

static bool parse_state_rows(const std::vector<std::string_view>& lines,
                      sfh::installer::InstallState& state, std::string& file_identity,
                      std::wstring& error) {
    bool seen_schema = false;
    bool seen_release = false;
    bool seen_base = false;
    bool seen_active_profile = false;
    bool seen_active_manifest = false;
    bool seen_payload_tree = false;
    bool seen_generation = false;
    bool seen_operation = false;
    bool seen_transaction = false;
    bool seen_phase = false;
    bool seen_proxy = false;
    std::vector<std::string> original_paths;
    std::vector<std::string> installed_paths;
    std::vector<std::string> swap_paths;

    for (std::size_t line_index = 0; line_index < lines.size(); ++line_index) {
        const auto fields = split_fields(lines[line_index]);
        const std::string_view kind = fields.front();
        if (kind == "schema") {
            if (line_index != 0 || fields.size() != 2 || seen_schema) {
                error = L"invalid state schema record";
                return false;
            }
            if (fields[1] == legacy_state_schema) {
                state.schema_version = 1;
            } else if (fields[1] == current_state_schema) {
                state.schema_version = 2;
            } else if (fields[1] == observed_state_schema) {
                state.schema_version = 3;
            } else {
                error = L"invalid state schema record";
                return false;
            }
            seen_schema = true;
        } else if (kind == "release") {
            if (fields.size() != 2 || seen_release ||
                !parse_uint32(fields[1], state.release, false)) {
                error = L"invalid state release record";
                return false;
            }
            seen_release = true;
        } else if (kind == "base" || kind == "active_profile" ||
                   kind == "active_manifest_sha256" || kind == "payload_tree_sha256" ||
                   kind == "generation" || kind == "operation") {
            if (state.schema_version < 2 || fields.size() != 2) {
                error = L"invalid state v2 record";
                return false;
            }
            if (kind == "base") {
                if (seen_base || (fields[1] != original_base && fields[1] != overlay_base)) {
                    error = L"invalid state base";
                    return false;
                }
                state.base.assign(fields[1]);
                seen_base = true;
            } else if (kind == "active_profile") {
                if (seen_active_profile || !is_token(fields[1])) { error = L"invalid active profile"; return false; }
                state.active_profile.assign(fields[1]);
                seen_active_profile = true;
            } else if (kind == "active_manifest_sha256") {
                if (seen_active_manifest || !parse_hash(fields[1], state.active_manifest_sha256) ||
                    !nonzero_hash(state.active_manifest_sha256)) { error = L"invalid active manifest hash"; return false; }
                seen_active_manifest = true;
            } else if (kind == "payload_tree_sha256") {
                if (seen_payload_tree || !parse_hash(fields[1], state.payload_tree_sha256) ||
                    !nonzero_hash(state.payload_tree_sha256)) { error = L"invalid payload tree hash"; return false; }
                seen_payload_tree = true;
            } else if (kind == "generation") {
                if (seen_generation || !parse_uint64(fields[1], state.generation, false)) { error = L"invalid state generation"; return false; }
                seen_generation = true;
            } else {
                if (seen_operation || !known_operation(fields[1])) { error = L"invalid state operation"; return false; }
                state.operation.assign(fields[1]);
                seen_operation = true;
            }
        } else if (kind == "transaction" || kind == "phase") {
            bool& seen = kind == "transaction" ? seen_transaction : seen_phase;
            std::string& destination = kind == "transaction" ? state.transaction_id : state.phase;
            if (fields.size() != 2 || seen || !is_token(fields[1]) ||
                (kind == "phase" && !known_phase(fields[1]))) {
                error = L"invalid state token record";
                return false;
            }
            destination.assign(fields[1]);
            seen = true;
        } else if (kind == "proxy") {
            if (fields.size() != 2 || seen_proxy || !parse_hash(fields[1], state.proxy_hash)) {
                error = L"invalid proxy hash record";
                return false;
            }
            seen_proxy = true;
        } else if (kind == "original" || kind == "installed") {
            sfh::installer::InstallFile file;
            auto& paths = kind == "original" ? original_paths : installed_paths;
            auto& files = kind == "original" ? state.originals : state.installed;
            if (fields.size() != 4 || !parse_file_fields(fields, 1, true, file) ||
                !add_unique_path(paths, file.relative_path)) {
                error = L"invalid or duplicate state file record";
                return false;
            }
            files.push_back(std::move(file));
        } else if (kind == "file_identity") {
            if (fields.size() != 2 || fields[1].empty() || !file_identity.empty()) {
                error = L"invalid state file identity record";
                return false;
            }
            file_identity.assign(fields[1]);
        } else if (kind == "swap") {
            std::string path;
            if (fields.size() != 2 || !decode_path(fields[1], path) ||
                !add_unique_path(swap_paths, path)) {
                error = L"invalid or duplicate completed swap record";
                return false;
            }
            state.completed_swaps.push_back(std::move(path));
        } else {
            error = L"unknown state record kind";
            return false;
        }
    }

    const bool required_v2 = state.schema_version >= 2 && seen_base && seen_active_profile &&
        seen_active_manifest && seen_payload_tree && seen_generation && seen_operation;
    if (!seen_schema || !seen_release || !seen_transaction || !seen_phase || !seen_proxy ||
        state.originals.empty() || (state.schema_version >= 2 && !required_v2)) {
        error = L"state is missing required records";
        return false;
    }
    return validate_state_journal(state, error);
}

bool validate_backup_root(const std::filesystem::path& root, std::wstring& error) {
    const DWORD attributes = GetFileAttributesW(root.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0 ||
        (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
        error = L"backup root must be an existing non-reparse directory";
        return false;
    }
    return true;
}

installer::StateResult read_install_state_with_identity(const std::filesystem::path& root,
                                                         std::string& file_identity) {
    installer::StateResult result;
    file_identity.clear();
    try {
        if (!validate_backup_root(root, result.error)) return result;
        std::string bytes;
        if (!read_text_file(root / std::wstring(state_file_name), bytes, result.error)) return result;
        std::vector<std::string_view> lines;
        if (!split_ascii_crlf(bytes, lines, result.error) ||
            !parse_state_rows(lines, result.state, file_identity, result.error)) {
            result.state = {};
            return result;
        }
        result.ok = true;
        return result;
    } catch (const std::exception&) {
        result.state = {};
        result.error = L"state parsing failed";
        return result;
    }
}

installer::StateResult read_install_state(const std::filesystem::path& root) {
    std::string file_identity;
    if (root.filename() == L"backup") {
        const auto resources = root.parent_path() / L"SorceryFontHook";
        std::error_code error;
        if (std::filesystem::exists(resources / state_file_name, error))
            return read_install_state_with_identity(resources, file_identity);
    }
    return read_install_state_with_identity(root, file_identity);
}

}

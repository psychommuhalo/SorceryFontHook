#pragma once

#include "sfh/install_manifest.h"
#include <Windows.h>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace sfh::state_reader {

inline constexpr std::wstring_view state_file_name = L"install.state";
inline constexpr std::string_view current_state_schema = "sorcery-font-hook-install-state/v2";
inline constexpr std::string_view observed_state_schema = "sorcery-font-hook-install-state/v3";

class UniqueHandle {
public:
    explicit UniqueHandle(HANDLE value = INVALID_HANDLE_VALUE) noexcept : value_(value) {}
    ~UniqueHandle() noexcept { reset(); }
    UniqueHandle(const UniqueHandle&) = delete;
    UniqueHandle& operator=(const UniqueHandle&) = delete;
    HANDLE get() const noexcept { return value_; }
    explicit operator bool() const noexcept { return value_ != INVALID_HANDLE_VALUE; }
    void reset(HANDLE value = INVALID_HANDLE_VALUE) noexcept {
        if (value_ != INVALID_HANDLE_VALUE) CloseHandle(value_);
        value_ = value;
    }
private:
    HANDLE value_;
};

std::wstring windows_error(std::wstring_view operation, DWORD code = GetLastError());
bool read_text_file(const std::filesystem::path& path, std::string& bytes, std::wstring& error);
bool split_ascii_crlf(std::string_view bytes, std::vector<std::string_view>& lines, std::wstring& error);
std::vector<std::string_view> split_fields(std::string_view line);
bool parse_uint64(std::string_view text, std::uint64_t& value, bool allow_zero) noexcept;
bool parse_uint32(std::string_view text, std::uint32_t& value, bool allow_zero) noexcept;
bool parse_hash(std::string_view text, installer::Sha256& hash) noexcept;
bool validate_decoded_path(std::string_view path);
bool decode_path(std::string_view encoded, std::string& decoded);
bool windows_equal(std::string_view left, std::string_view right);
bool add_unique_path(std::vector<std::string>& paths, const std::string& path);
bool is_token(std::string_view text) noexcept;
bool parse_file_fields(const std::vector<std::string_view>& fields, std::size_t path_index,
                       bool allow_zero_size, installer::InstallFile& file);
bool validate_state_journal(const installer::InstallState& state, std::wstring& error);
bool validate_backup_root(const std::filesystem::path& root, std::wstring& error);

}

#pragma once

#include "sfh/obb_archive.h"

#include <windows.h>
#include <filesystem>

namespace sfh {
bool zlib_decompress(std::span<const std::byte> input, std::span<std::byte> output,
                     void* module = nullptr) noexcept;
}

namespace sfh::installer { class ZlibApi; }

namespace sfh::native_archive_io {
bool zlib_inflate_raw(const installer::ZlibApi& zlib, std::span<const std::byte> packed,
                      std::span<std::byte> decoded);
}

namespace sfh::installer {

class Sha256Stream {
public:
    Sha256Stream() = default;
    Sha256Stream(const Sha256Stream&) = delete;
    Sha256Stream& operator=(const Sha256Stream&) = delete;
    ~Sha256Stream();
    bool start();
    bool add(std::span<const std::byte> bytes);
    bool finish(Sha256& digest);
private:
    void* hash_{};
};

bool sha256_bytes(std::span<const std::byte> bytes, Sha256& digest);
bool sha256_range(HANDLE file, std::uint64_t offset, std::uint64_t size, Sha256& digest);
bool sha256_handle(HANDLE file, std::uint64_t& size, Sha256& digest);
bool sha256_file(const std::filesystem::path& path, std::uint64_t& size, Sha256& digest);
std::string hex_digest(const Sha256& digest, bool uppercase = false);
bool parse_hex_digest(std::string_view value, Sha256& digest, bool allow_uppercase = false);

class ZlibApi {
public:
    ZlibApi() = default;
    ZlibApi(const ZlibApi&) = delete;
    ZlibApi& operator=(const ZlibApi&) = delete;
    ~ZlibApi();
    bool load(const std::filesystem::path& path, bool require_encoder, std::wstring& error);
    bool decompress(std::span<const std::byte> packed, std::uint32_t decoded_size,
                    std::vector<std::byte>& decoded) const;
    bool compress(std::span<const std::byte> decoded, std::vector<std::byte>& packed) const;

private:
    friend bool native_archive_io::zlib_inflate_raw(const ZlibApi&, std::span<const std::byte>,
                                                    std::span<std::byte>);
    using Uncompress = int(__cdecl*)(unsigned char*, unsigned long*, const unsigned char*, unsigned long);
    using Compress2 = int(__cdecl*)(unsigned char*, unsigned long*, const unsigned char*, unsigned long, int);
    using CompressBound = unsigned long(__cdecl*)(unsigned long);
    HMODULE module_{};
    Uncompress uncompress_{};
    Compress2 compress2_{};
    CompressBound compress_bound_{};
};

}

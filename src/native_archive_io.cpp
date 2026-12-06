#define WIN32_LEAN_AND_MEAN
#include "sfh/native_archive_io.h"

#include <bcrypt.h>
#include <algorithm>
#include <limits>

namespace sfh::installer {
namespace {

class Hash {
public:
    bool start() {
        return BCryptOpenAlgorithmProvider(&algorithm_, BCRYPT_SHA256_ALGORITHM, nullptr, 0) >= 0 &&
            BCryptCreateHash(algorithm_, &hash_, nullptr, 0, nullptr, 0, 0) >= 0;
    }
    bool add(std::span<const std::byte> bytes) {
        return bytes.empty() || (bytes.size() <= ULONG_MAX && BCryptHashData(hash_,
            reinterpret_cast<PUCHAR>(const_cast<std::byte*>(bytes.data())),
            static_cast<ULONG>(bytes.size()), 0) >= 0);
    }
    bool finish(Sha256& digest) {
        return BCryptFinishHash(hash_, digest.data(), static_cast<ULONG>(digest.size()), 0) >= 0;
    }
    ~Hash() {
        if (hash_) BCryptDestroyHash(hash_);
        if (algorithm_) BCryptCloseAlgorithmProvider(algorithm_, 0);
    }
private:
    BCRYPT_ALG_HANDLE algorithm_{};
    BCRYPT_HASH_HANDLE hash_{};
};

}

bool sha256_bytes(std::span<const std::byte> bytes, Sha256& digest) {
    Hash hash;
    return hash.start() && hash.add(bytes) && hash.finish(digest);
}

bool sha256_range(HANDLE file, std::uint64_t offset, std::uint64_t size, Sha256& digest) {
    LARGE_INTEGER start{};
    start.QuadPart = static_cast<LONGLONG>(offset);
    Hash hash;
    if (!SetFilePointerEx(file, start, nullptr, FILE_BEGIN) || !hash.start()) return false;
    std::array<std::byte, 64 * 1024> buffer;
    while (size) {
        const DWORD requested = static_cast<DWORD>((std::min<std::uint64_t>)(buffer.size(), size));
        DWORD read{};
        if (!ReadFile(file, buffer.data(), requested, &read, nullptr) || read != requested ||
            !hash.add(std::span(buffer).first(read))) return false;
        size -= read;
    }
    return hash.finish(digest);
}

bool sha256_handle(HANDLE file, std::uint64_t& size, Sha256& digest) {
    LARGE_INTEGER length{};
    if (!GetFileSizeEx(file, &length) || length.QuadPart < 0) return false;
    size = static_cast<std::uint64_t>(length.QuadPart);
    return sha256_range(file, 0, size, digest);
}

bool sha256_file(const std::filesystem::path& path, std::uint64_t& size, Sha256& digest) {
    const auto file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                  nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    const bool ok = sha256_handle(file, size, digest);
    CloseHandle(file);
    return ok;
}

std::string hex_digest(const Sha256& digest, bool uppercase) {
    const char* digits = uppercase ? "0123456789ABCDEF" : "0123456789abcdef";
    std::string result;
    result.reserve(2 * digest.size());
    for (const auto byte : digest) {
        result.push_back(digits[byte >> 4]);
        result.push_back(digits[byte & 0xfU]);
    }
    return result;
}

bool parse_hex_digest(std::string_view value, Sha256& digest, bool allow_uppercase) {
    if (value.size() != 2 * digest.size()) return false;
    auto nibble = [allow_uppercase](char digit) {
        if (digit >= '0' && digit <= '9') return digit - '0';
        if (digit >= 'a' && digit <= 'f') return digit - 'a' + 10;
        if (allow_uppercase && digit >= 'A' && digit <= 'F') return digit - 'A' + 10;
        return -1;
    };
    for (std::size_t index = 0; index < digest.size(); ++index) {
        const auto high = nibble(value[2 * index]);
        const auto low = nibble(value[2 * index + 1]);
        if (high < 0 || low < 0) return false;
        digest[index] = static_cast<unsigned char>((high << 4) | low);
    }
    return true;
}

ZlibApi::~ZlibApi() {
    if (module_) FreeLibrary(module_);
}

bool ZlibApi::load(const std::filesystem::path& path, bool require_encoder, std::wstring& error) {
    if (!path.is_absolute()) { error = L"zlib path must be absolute"; return false; }
    const auto attributes = GetFileAttributesW(path.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES ||
        (attributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT))) {
        error = L"verified zlib library is missing: " + path.wstring();
        return false;
    }
    module_ = LoadLibraryExW(path.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!module_) { error = L"cannot load verified zlib library"; return false; }
    uncompress_ = reinterpret_cast<Uncompress>(GetProcAddress(module_, "uncompress"));
    compress2_ = reinterpret_cast<Compress2>(GetProcAddress(module_, "compress2"));
    if (!uncompress_ || (require_encoder && !compress2_)) {
        error = L"verified zlib library lacks required exports";
        return false;
    }
    return true;
}

bool ZlibApi::decompress(std::span<const std::byte> packed, std::uint32_t decoded_size,
                         std::vector<std::byte>& decoded) const {
    if (!uncompress_ || !decoded_size || packed.size() > ULONG_MAX) return false;
    decoded.resize(decoded_size);
    unsigned long output_size = decoded_size;
    return uncompress_(reinterpret_cast<unsigned char*>(decoded.data()), &output_size,
                       reinterpret_cast<const unsigned char*>(packed.data()),
                       static_cast<unsigned long>(packed.size())) == 0 && output_size == decoded_size;
}

bool ZlibApi::compress(std::span<const std::byte> decoded, std::vector<std::byte>& packed) const {
    if (!compress2_ || decoded.size() > ULONG_MAX) return false;
    auto capacity = (std::max<std::uint64_t>)(256, decoded.size() + std::uint64_t{128} + decoded.size() / 1000);
    for (unsigned attempt = 0; attempt < 8 && capacity <= ULONG_MAX; ++attempt, capacity *= 2) {
        packed.resize(static_cast<std::size_t>(capacity));
        auto output_size = static_cast<unsigned long>(capacity);
        const int result = compress2_(reinterpret_cast<unsigned char*>(packed.data()), &output_size,
                                      reinterpret_cast<const unsigned char*>(decoded.data()),
                                      static_cast<unsigned long>(decoded.size()), 9);
        if (!result) { packed.resize(output_size); return true; }
        if (result != -5) return false;
    }
    return false;
}

}

namespace sfh::native_archive_io {

bool zlib_inflate_raw(const installer::ZlibApi& zlib, std::span<const std::byte> packed,
                      std::span<std::byte> decoded) {
    struct ZStream {
        const unsigned char* next_in{};
        unsigned int avail_in{};
        unsigned long total_in{};
        unsigned char* next_out{};
        unsigned int avail_out{};
        unsigned long total_out{};
        const char* msg{};
        void* state{};
        void* zalloc{};
        void* zfree{};
        void* opaque{};
        int data_type{};
        unsigned long adler{};
        unsigned long reserved{};
    };
    if (!zlib.module_ || packed.size() > UINT_MAX || decoded.size() > UINT_MAX) return false;
    const auto version = reinterpret_cast<const char*(__cdecl*)()>(
        GetProcAddress(zlib.module_, "zlibVersion"));
    const auto init = reinterpret_cast<int(__cdecl*)(ZStream*, int, const char*, int)>(
        GetProcAddress(zlib.module_, "inflateInit2_"));
    const auto inflate = reinterpret_cast<int(__cdecl*)(ZStream*, int)>(
        GetProcAddress(zlib.module_, "inflate"));
    const auto end = reinterpret_cast<int(__cdecl*)(ZStream*)>(
        GetProcAddress(zlib.module_, "inflateEnd"));
    if (!version || !init || !inflate || !end) return false;

    ZStream stream{};
    if (init(&stream, -15, version(), static_cast<int>(sizeof(stream))) != 0) return false;
    unsigned char empty_output{};
    stream.next_in = reinterpret_cast<const unsigned char*>(packed.data());
    stream.avail_in = static_cast<unsigned int>(packed.size());
    stream.next_out = decoded.empty() ? &empty_output : reinterpret_cast<unsigned char*>(decoded.data());
    stream.avail_out = decoded.empty() ? 1u : static_cast<unsigned int>(decoded.size());
    constexpr int z_finish = 4;
    constexpr int z_stream_end = 1;
    const int result = inflate(&stream, z_finish);
    end(&stream);
    return result == z_stream_end && stream.total_in == packed.size() && stream.total_out == decoded.size();
}

}

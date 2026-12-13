#include "sfh/external_resource_store.h"
#include "sfh/atlas_image.h"
#include <Windows.h>
#include <algorithm>
#include <array>
#include <bit>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <limits>
#include <mutex>
#include <set>
#include <thread>
#include <unordered_map>
#include <utility>

#define CRND_HEADER_FILE_ONLY
#include "../third_party/crn_decomp.h"
#undef CRND_HEADER_FILE_ONLY

namespace sfh::detail {
bool running_under_wine() noexcept;
bool wine_symlink_on_path(const std::filesystem::path& path) noexcept;
}

namespace {
class UniqueHandle {
public:
    explicit UniqueHandle(HANDLE value) noexcept : value_(value) {}
    ~UniqueHandle() {
        if (value_ != INVALID_HANDLE_VALUE) {
            CloseHandle(value_);
        }
    }

    UniqueHandle(const UniqueHandle&) = delete;
    UniqueHandle& operator=(const UniqueHandle&) = delete;
    HANDLE get() const noexcept { return value_; }

private:
    HANDLE value_;
};

bool is_contained(const std::filesystem::path& root, const std::filesystem::path& candidate) noexcept {
    auto root_part = root.begin();
    auto candidate_part = candidate.begin();
    while (root_part != root.end()) {
        if (candidate_part == candidate.end() || *root_part != *candidate_part) {
            return false;
        }
        ++root_part;
        ++candidate_part;
    }
    return true;
}

bool is_allowed_resolved_path(const std::filesystem::path& root,
                              const std::filesystem::path& requested,
                              const std::filesystem::path& resolved) {
    return is_contained(root, requested.lexically_normal()) &&
        (is_contained(root, resolved) || sfh::detail::wine_symlink_on_path(requested));
}

using DirectoryIdentities = std::set<std::array<DWORD, 3>>;

bool enter_directory(const std::filesystem::path& path, DirectoryIdentities& visited) {
    const UniqueHandle directory(CreateFileW(path.c_str(), 0,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS, nullptr));
    BY_HANDLE_FILE_INFORMATION identity{};
    if (!GetFileInformationByHandle(directory.get(), &identity)) return false;
    return visited.insert({identity.dwVolumeSerialNumber, identity.nFileIndexHigh,
                           identity.nFileIndexLow}).second;
}

bool is_spellbook_page_name(std::string_view resource) noexcept {
    constexpr std::string_view prefix{"spellbook-"};
    if (!resource.starts_with(prefix) || resource.size() < prefix.size() + 3 ||
        resource[prefix.size()] < '0' || resource[prefix.size()] > '9' ||
        resource[prefix.size() + 1] < '0' || resource[prefix.size() + 1] > '9' ||
        resource[prefix.size() + 2] != '-') {
        return false;
    }
    const auto suffix = resource.substr(prefix.size() + 3);
    return suffix == "left" || suffix == "right" ||
        suffix == "left-unavailable" || suffix == "right-unavailable" ||
        suffix == "left-counter" || suffix == "right-counter" ||
        suffix == "left-unavailable-counter" || suffix == "right-unavailable-counter";
}

bool is_ui_texture_name(std::string_view name) noexcept {
    constexpr std::string_view characters{
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_.-"};
    if (name.empty() || name.ends_with('.') || name.find("..") != std::string_view::npos ||
        name.find_first_not_of(characters) != std::string_view::npos) {
        return false;
    }
    constexpr std::string_view prefix{"spellbook-"};
    return name.size() < prefix.size() + 3 ||
        _strnicmp(name.data(), prefix.data(), prefix.size()) != 0 ||
        name[prefix.size()] < '0' || name[prefix.size()] > '9' ||
        name[prefix.size() + 1] < '0' || name[prefix.size() + 1] > '9' ||
        name[prefix.size() + 2] != '-';
}

bool is_locale_json_name(std::string_view resource) noexcept {
    if (resource.empty() || resource.front() == '/' || resource.front() == '\\' ||
        (resource.size() >= 2 && resource[1] == ':')) return false;
    std::size_t segment_start = 0;
    for (std::size_t index = 0; index <= resource.size(); ++index) {
        if (index != resource.size() && resource[index] != '/' && resource[index] != '\\') continue;
        const auto segment = resource.substr(segment_start, index - segment_start);
        if (segment.empty() || segment == "." || segment == "..") return false;
        for (const char character : segment) {
            const bool valid = (character >= 'A' && character <= 'Z') ||
                (character >= 'a' && character <= 'z') ||
                (character >= '0' && character <= '9') || character == '_' ||
                character == '-' || character == '.';
            if (!valid) return false;
        }
        segment_start = index + 1;
    }
    return true;
}

constexpr std::array<std::string_view, 7> locale_containers{
    "common", "s1", "s1_stub", "s2", "s2_stub", "s3_stub", "s4_stub"};

std::size_t locale_container_index(std::string_view container) noexcept {
    return static_cast<std::size_t>(
        std::find(locale_containers.begin(), locale_containers.end(), container) -
        locale_containers.begin());
}

char resource_key_char(char value) noexcept {
    if (value == '\\') return '/';
    if (value >= 'A' && value <= 'Z') return static_cast<char>(value + ('a' - 'A'));
    return value;
}

struct ResourceKeyHash {
    using is_transparent = void;

    std::size_t operator()(std::string_view value) const noexcept {
        std::uint32_t hash = 2166136261u;
        for (const char character : value) {
            hash = (hash ^ static_cast<unsigned char>(resource_key_char(character))) * 16777619u;
        }
        return hash;
    }
};

struct ResourceKeyEqual {
    using is_transparent = void;

    bool operator()(std::string_view left, std::string_view right) const noexcept {
        return std::equal(left.begin(), left.end(), right.begin(), right.end(),
            [](char a, char b) { return resource_key_char(a) == resource_key_char(b); });
    }
};

using ResourceIndex = std::unordered_map<std::string, std::filesystem::path,
                                         ResourceKeyHash, ResourceKeyEqual>;

template <typename AddFile>
void index_files(const std::optional<std::filesystem::path>& root, bool recursive, AddFile add) {
    if (!root) return;
    std::error_code error;
    const bool wine = sfh::detail::running_under_wine();
    DirectoryIdentities visited;
    if (wine && recursive && !enter_directory(*root, visited)) return;
    const auto options = std::filesystem::directory_options::skip_permission_denied |
        (wine ? std::filesystem::directory_options::follow_directory_symlink
              : std::filesystem::directory_options::none);
    std::filesystem::recursive_directory_iterator it(
        *root, options, error), end;
    while (!error && it != end) {
        const auto& path = it->path();
        const DWORD attributes = GetFileAttributesW(path.c_str());
        if (attributes == INVALID_FILE_ATTRIBUTES ||
            (attributes & (FILE_ATTRIBUTE_DIRECTORY | (wine ? 0 : FILE_ATTRIBUTE_REPARSE_POINT))) != 0) {
            if (!recursive || attributes == INVALID_FILE_ATTRIBUTES ||
                ((attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0 && !wine)) {
                it.disable_recursion_pending();
            } else if (wine && !enter_directory(path, visited)) {
                it.disable_recursion_pending();
            }
        } else {
            std::error_code resolve_error;
            auto resolved = std::filesystem::weakly_canonical(path, resolve_error);
            if (!resolve_error && is_allowed_resolved_path(*root, path, resolved)) {
                add(path.lexically_relative(*root), wine ? path : std::move(resolved));
            }
        }
        it.increment(error);
    }
}

bool opened_at_path(HANDLE file, std::wstring_view expected) {
    // Resolve the opened handle so replacing an indexed parent with a junction
    // cannot redirect a read outside the path validated during indexing.
    std::array<wchar_t, MAX_PATH> buffer;
    auto count = GetFinalPathNameByHandleW(file, buffer.data(), static_cast<DWORD>(buffer.size()), 0);
    if (count == 0) return sfh::detail::wine_symlink_on_path(expected);
    std::wstring long_path;
    std::wstring_view actual;
    if (count < buffer.size()) {
        actual = {buffer.data(), count};
    } else {
        long_path.resize(count);
        count = GetFinalPathNameByHandleW(file, long_path.data(), count, 0);
        if (count == 0 || count >= long_path.size()) return sfh::detail::wine_symlink_on_path(expected);
        actual = {long_path.data(), count};
    }
    if (actual.starts_with(L"\\\\?\\UNC\\") && expected.starts_with(L"\\\\") &&
        !expected.starts_with(L"\\\\?\\")) {
        actual.remove_prefix(8);
        expected.remove_prefix(2);
    } else if (actual.starts_with(L"\\\\?\\") && !expected.starts_with(L"\\\\?\\")) {
        actual.remove_prefix(4);
    }
    return (actual.size() == expected.size() &&
        CompareStringOrdinal(actual.data(), static_cast<int>(actual.size()),
                             expected.data(), static_cast<int>(expected.size()), TRUE) == CSTR_EQUAL) ||
        sfh::detail::wine_symlink_on_path(expected);
}

bool resource_file_size(HANDLE file, const std::filesystem::path& path,
                        std::uint64_t limit, std::uint64_t& size) {
    FILE_ATTRIBUTE_TAG_INFO attributes{};
    LARGE_INTEGER length{};
    if (file == INVALID_HANDLE_VALUE ||
        !GetFileInformationByHandleEx(file, FileAttributeTagInfo, &attributes, sizeof(attributes)) ||
        (attributes.FileAttributes & (FILE_ATTRIBUTE_DIRECTORY |
            (sfh::detail::wine_symlink_on_path(path) ? 0 : FILE_ATTRIBUTE_REPARSE_POINT))) != 0 ||
        !GetFileSizeEx(file, &length) || length.QuadPart <= 0 ||
        static_cast<std::uint64_t>(length.QuadPart) > limit || !opened_at_path(file, path.native())) {
        return false;
    }
    size = static_cast<std::uint64_t>(length.QuadPart);
    return true;
}

HANDLE open_resource(const std::filesystem::path& path) noexcept {
    return CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN |
            (sfh::detail::wine_symlink_on_path(path) ? 0 : FILE_FLAG_OPEN_REPARSE_POINT), nullptr);
}

bool read_bytes(HANDLE file, std::span<std::byte> bytes) noexcept {
    while (!bytes.empty()) {
        const auto chunk = static_cast<DWORD>((std::min)(
            bytes.size(), static_cast<std::size_t>((std::numeric_limits<DWORD>::max)())));
        DWORD received{};
        if (!ReadFile(file, bytes.data(), chunk, &received, nullptr) || received == 0) return false;
        bytes = bytes.subspan(received);
    }
    return true;
}

sfh::ResourceBytes read_resource(const std::filesystem::path& path, std::uint64_t limit) {
    const UniqueHandle file(open_resource(path));
    std::uint64_t size{};
    if (!resource_file_size(file.get(), path, limit, size)) return {};
    auto bytes = std::make_shared<std::vector<std::byte>>(static_cast<std::size_t>(size));
    if (!read_bytes(file.get(), *bytes)) return {};
    return {std::move(bytes)};
}

std::uint32_t read_big_endian_u32(std::span<const std::byte> bytes,
                                  std::size_t offset) noexcept {
    return (std::to_integer<std::uint32_t>(bytes[offset]) << 24) |
        (std::to_integer<std::uint32_t>(bytes[offset + 1]) << 16) |
        (std::to_integer<std::uint32_t>(bytes[offset + 2]) << 8) |
        std::to_integer<std::uint32_t>(bytes[offset + 3]);
}

constexpr std::uint32_t spellbook_width = 1024;
constexpr std::uint32_t spellbook_height = 2048;
constexpr std::uint32_t spellbook_max_levels = std::bit_width(spellbook_height);
constexpr std::string_view ktx1_magic{"\xABKTX 11\xBB\r\n\x1A\n"};

bool has_ktx1_header(std::span<const std::byte> bytes) noexcept {
    return bytes.size() >= 64 &&
        std::memcmp(bytes.data(), ktx1_magic.data(), ktx1_magic.size()) == 0;
}

bool is_spellbook_dxt_ktx(std::span<const std::byte> bytes) noexcept {
    if (!has_ktx1_header(bytes)) return false;
    constexpr std::uint32_t little_marker = 0x01020304, big_marker = 0x04030201;
    const auto marker = read_big_endian_u32(bytes, 12);
    if (marker != little_marker && marker != big_marker) return false;
    const auto word = [&](std::size_t offset) {
        const auto value = read_big_endian_u32(bytes, offset);
        return marker == big_marker ? value :
            ((value & 0xff) << 24) | ((value & 0xff00) << 8) |
            ((value >> 8) & 0xff00) | (value >> 24);
    };
    if (word(16) != 0 || word(20) != 1 || word(24) != 0 ||
        word(36) != spellbook_width || word(40) != spellbook_height ||
        word(44) != 0 || word(48) != 0 || word(52) != 1) return false;

    constexpr std::uint32_t rgb_dxt1 = 0x83f0, rgba_dxt1 = 0x83f1, rgba_dxt5 = 0x83f3;
    const auto format = word(28);
    if (format != rgb_dxt1 && format != rgba_dxt1 && format != rgba_dxt5) return false;
    if (word(32) != (format == rgb_dxt1 ? 0x1907u : 0x1908u)) return false;
    const auto block_bytes = format == rgba_dxt5 ? 16u : 8u;

    const auto levels = (std::max)(word(56), 1u);
    const auto metadata = word(60);
    if (levels > spellbook_max_levels || metadata > bytes.size() - 64 || metadata % 4)
        return false;
    const auto data_start = std::size_t{64} + metadata;
    std::size_t offset = 64;
    while (offset < data_start) {
        const auto length = word(offset);
        offset += 4;
        if (!length || length > data_start - offset ||
            !std::memchr(bytes.data() + offset, 0, length)) return false;
        const auto padded = (std::size_t{length} + 3) & ~std::size_t{3};
        if (padded > data_start - offset) return false;
        offset += padded;
    }
    for (std::uint32_t level = 0; level < levels; ++level) {
        if (bytes.size() - offset < 4) return false;
        const auto width = (std::max)(spellbook_width >> level, 1u);
        const auto height = (std::max)(spellbook_height >> level, 1u);
        const auto expected = ((width + 3) / 4) * ((height + 3) / 4) * block_bytes;
        if (word(offset) != expected || expected > bytes.size() - offset - 4) return false;
        offset += 4 + expected;
    }
    return offset == bytes.size();
}

// Crunch's on-disk CRC-16, from the vendored crn_decomp.h.
std::uint16_t crn_crc16(std::span<const std::byte> bytes) noexcept {
    std::uint16_t crc = 0xffff;
    for (const auto byte : bytes) {
        const auto q = std::to_integer<unsigned>(byte) ^ (crc >> 8);
        const auto r = (q >> 4) ^ q;
        crc = static_cast<std::uint16_t>((crc << 8) ^ r ^ (r << 5) ^ (r << 12));
    }
    return static_cast<std::uint16_t>(~crc);
}

bool is_spellbook_crn(std::span<const std::byte> bytes) noexcept {
    using crnd::crn_header;
    if (bytes.size() < sizeof(crn_header)) return false;
    crn_header header;
    std::memcpy(&header, bytes.data(), sizeof(header));
    const auto levels = std::uint32_t{header.m_levels};
    const auto header_size = std::uint32_t{header.m_header_size};
    constexpr auto mip_table = offsetof(crn_header, m_level_ofs);
    if (header.m_sig != crn_header::cCRNSigValue || header.m_data_size != bytes.size() ||
        header.m_width != spellbook_width || header.m_height != spellbook_height ||
        header.m_faces != 1 || header.m_flags != 0 ||
        (header.m_format != cCRNFmtDXT1 && header.m_format != cCRNFmtDXT5) ||
        !levels || levels > spellbook_max_levels ||
        header_size < mip_table + 4 * levels || header_size >= bytes.size()) return false;

    const auto first_level = read_big_endian_u32(bytes, mip_table);
    auto offset = first_level;
    if (offset < header_size || offset >= bytes.size()) return false;
    for (std::uint32_t level = 1; level < levels; ++level) {
        const auto next = read_big_endian_u32(bytes, mip_table + 4 * level);
        if (next <= offset || next >= bytes.size()) return false;
        offset = next;
    }

    const auto data_range = [&](unsigned start, unsigned size) {
        return size && start >= header_size && start <= first_level &&
            size <= first_level - start;
    };
    const auto palette_range = [&](const crnd::crn_palette& palette) {
        return palette.m_num && palette.m_num <= cCRNMaxPaletteSize &&
            data_range(palette.m_ofs, palette.m_size);
    };
    if (!data_range(header.m_tables_ofs, header.m_tables_size) ||
        !palette_range(header.m_color_endpoints) || !palette_range(header.m_color_selectors))
        return false;
    if (header.m_format == cCRNFmtDXT5) {
        if (!palette_range(header.m_alpha_endpoints) || !palette_range(header.m_alpha_selectors))
            return false;
    } else if (header.m_alpha_endpoints.m_num || header.m_alpha_selectors.m_num) {
        return false;
    }

    constexpr auto crc_start = offsetof(crn_header, m_data_size);
    return crn_crc16(bytes.subspan(crc_start, header_size - crc_start)) == header.m_header_crc16 &&
        crn_crc16(bytes.subspan(header_size)) == header.m_data_crc16;
}

std::uint32_t png_crc32(std::span<const std::byte> bytes) noexcept {
    static constexpr auto table = [] {
        std::array<std::array<std::uint32_t, 256>, 8> result{};
        for (std::uint32_t index = 0; index < 256; ++index) {
            auto crc = index;
            for (int bit = 0; bit < 8; ++bit) {
                crc = (crc >> 1) ^ (0xedb88320u & (0u - (crc & 1u)));
            }
            result[0][index] = crc;
        }
        for (std::size_t slice = 1; slice < result.size(); ++slice) {
            for (std::size_t index = 0; index < result[slice].size(); ++index) {
                const auto crc = result[slice - 1][index];
                result[slice][index] = (crc >> 8) ^ result[0][crc & 0xff];
            }
        }
        return result;
    }();
    std::uint32_t crc = 0xffffffffu;
    // Win32 x86 reads the first four input bytes in little-endian order.
    while (bytes.size() >= 8) {
        std::uint32_t word;
        std::memcpy(&word, bytes.data(), sizeof(word));
        crc ^= word;
        crc = table[7][crc & 0xff] ^ table[6][(crc >> 8) & 0xff] ^
            table[5][(crc >> 16) & 0xff] ^ table[4][crc >> 24] ^
            table[3][std::to_integer<unsigned>(bytes[4])] ^
            table[2][std::to_integer<unsigned>(bytes[5])] ^
            table[1][std::to_integer<unsigned>(bytes[6])] ^
            table[0][std::to_integer<unsigned>(bytes[7])];
        bytes = bytes.subspan(8);
    }
    for (const auto value : bytes) {
        crc = (crc >> 8) ^ table[0][(crc ^ std::to_integer<unsigned>(value)) & 0xff];
    }
    return crc ^ 0xffffffffu;
}

bool chunk_type_equals(std::span<const std::byte> bytes, std::size_t offset,
                       std::string_view type) noexcept {
    for (std::size_t index = 0; index < type.size(); ++index) {
        if (bytes[offset + index] != static_cast<std::byte>(type[index])) return false;
    }
    return true;
}

bool is_strict_spellbook_png(std::span<const std::byte> bytes) noexcept {
    const auto header = sfh::decode_png_atlas_header(bytes);
    if (!header || header->size.width != spellbook_width || header->size.height != spellbook_height ||
        header->bit_depth != 8 || (header->color_type != 2 && header->color_type != 6) ||
        bytes[26] != std::byte{0} || bytes[27] != std::byte{0} ||
        (bytes[28] != std::byte{0} && bytes[28] != std::byte{1})) {
        return false;
    }

    std::size_t offset = 8;
    bool first_chunk = true;
    bool saw_idat = false;
    bool idat_finished = false;
    while (offset < bytes.size()) {
        if (bytes.size() - offset < 12) return false;
        const auto length = static_cast<std::size_t>(read_big_endian_u32(bytes, offset));
        if (length > bytes.size() - offset - 12) return false;
        const auto type_offset = offset + 4;
        const auto data_offset = type_offset + 4;
        const auto crc_offset = data_offset + length;
        if (png_crc32(bytes.subspan(type_offset, 4 + length)) !=
            read_big_endian_u32(bytes, crc_offset)) {
            return false;
        }

        const bool ihdr = chunk_type_equals(bytes, type_offset, "IHDR");
        const bool plte = chunk_type_equals(bytes, type_offset, "PLTE");
        const bool idat = chunk_type_equals(bytes, type_offset, "IDAT");
        const bool iend = chunk_type_equals(bytes, type_offset, "IEND");
        if (first_chunk) {
            if (!ihdr || length != 13) return false;
            first_chunk = false;
        } else if (ihdr) {
            return false;
        }
        if (plte && (saw_idat || length == 0 || length % 3 != 0)) return false;
        if (idat) {
            if (idat_finished) return false;
            saw_idat = true;
        } else if (saw_idat && !iend) {
            idat_finished = true;
        }
        if (!ihdr && !plte && !idat && !iend &&
            bytes[type_offset] >= std::byte{'A'} && bytes[type_offset] <= std::byte{'Z'}) {
            return false;
        }

        offset = crc_offset + 4;
        if (iend) return length == 0 && saw_idat && offset == bytes.size();
    }
    return false;
}

bool is_spellbook_texture(std::span<const std::byte> bytes) noexcept {
    if (has_ktx1_header(bytes)) return is_spellbook_dxt_ktx(bytes);
    if (bytes.size() >= 2 && bytes[0] == std::byte{'H'} && bytes[1] == std::byte{'x'})
        return is_spellbook_crn(bytes);
    return is_strict_spellbook_png(bytes);
}
}

namespace sfh {
struct ExternalResourceStore::Cache {
    struct AtlasFlight {
        ResourceBytes result;
        bool ready{};
        bool prewarmed{};
    };
    struct AtlasEntry {
        std::shared_ptr<AtlasFlight> flight;
        bool requested{};
    };
    struct TextureHit {
        std::string_view key;
        ResourceBytes data;
    };

    ResourceIndex ui_png;
    ResourceIndex ui_ktx;
    std::mutex ui_mutex;
    std::array<TextureHit, 16> ui_hits{};
    std::size_t ui_hit_bytes{};

    ResourceIndex spellbook_files;
    ResourceIndex locales[2][locale_containers.size()][2];
    std::mutex spellbook_mutex;
    std::array<TextureHit, 4> spellbook_pages{};

    std::mutex prewarm_lifecycle;
    std::mutex prepare_mutex;
    std::mutex atlas_mutex;
    std::condition_variable atlas_changed;
    std::vector<AtlasEntry> atlases;
    std::vector<std::size_t> warm_order;
    std::vector<std::thread> workers;
    void* prepare_context{};
    std::shared_ptr<void> (*prepare_atlas)(void*, const std::vector<std::byte>&) noexcept{};
    std::size_t warm_cursor{};
    std::size_t warm_slots{};
    bool cancelled{};
};

constexpr std::size_t max_warm_slots = 4;

ExternalResourceStore::ExternalResourceStore(const Config& config)
    : config_(config), cache_(std::make_unique<Cache>()) {
    cache_->atlases.resize(config_.mappings_.size());
    constexpr std::array<std::string_view, 6> priority{
        "zh_Baskerville", "zh_BaskervilleItalic", "zh_Helvetica",
        "zh_ShangriLaNF", "zh_BaskervilleBold", "zh_HelveticaBold"};
    const auto rank = [&](std::size_t index) {
        return std::find(priority.begin(), priority.end(), config_.mappings_[index].replacement_name);
    };
    for (std::size_t index = 0; index < config_.mappings_.size(); ++index) {
        cache_->warm_order.push_back(index);
    }
    std::stable_sort(cache_->warm_order.begin(), cache_->warm_order.end(),
        [&](std::size_t left, std::size_t right) { return rank(left) < rank(right); });

    index_files(config_.ui_textures_root_, false, [&](const auto& relative, auto resolved) {
        auto filename = relative.string();
        auto* index = &cache_->ui_png;
        if (ResourceKeyEqual{}(relative.extension().string(), ".ktx")) {
            index = &cache_->ui_ktx;
        } else if (!ResourceKeyEqual{}(relative.extension().string(), ".png")) {
            return;
        }
        filename.resize(filename.size() - 4);
        if (!is_ui_texture_name(filename)) return;
        const bool mapped_font = std::any_of(config_.mappings_.begin(), config_.mappings_.end(),
            [&](const auto& mapping) {
                return ResourceKeyEqual{}(filename, mapping.original_name) ||
                    ResourceKeyEqual{}(filename, mapping.replacement_name);
            });
        if (!mapped_font) index->try_emplace(std::move(filename), std::move(resolved));
    });
    index_files(config_.spellbook_root_, false, [&](const auto& relative, auto resolved) {
        auto filename = relative.string();
        if (!ResourceKeyEqual{}(relative.extension().string(), ".ktx")) return;
        filename.resize(filename.size() - 4);
        for (char& character : filename) character = resource_key_char(character);
        if (is_spellbook_page_name(filename)) {
            cache_->spellbook_files.try_emplace(std::move(filename), std::move(resolved));
        }
    });
    index_files(config_.locale_root_, true, [&](const auto& relative, auto resolved) {
        auto part = relative.begin();
        const auto end = relative.end();
        const auto language = part->string();
        const bool english = ResourceKeyEqual{}(language, "en");
        if (!english && !ResourceKeyEqual{}(language, "zh")) return;
        if (++part == end) return;
        auto container = part->string();
        for (char& character : container) character = resource_key_char(character);
        const auto index = locale_container_index(container);
        if (index == locale_containers.size() || ++part == end) return;
        const auto extension = relative.extension().string();
        const bool inkcontent = ResourceKeyEqual{}(extension, ".inkcontent");
        if (!inkcontent && !ResourceKeyEqual{}(extension, ".json")) return;
        std::filesystem::path name;
        for (; part != end; ++part) name /= *part;
        name.replace_extension();
        auto key = name.generic_string();
        if (is_locale_json_name(key)) {
            cache_->locales[english][index][inkcontent].try_emplace(std::move(key), std::move(resolved));
        }
    });
}

ExternalResourceStore::~ExternalResourceStore() {
    stop_atlas_prewarm();
}

std::optional<AtlasHeader> ExternalResourceStore::read_atlas_header(
        std::string_view replacement_name) const noexcept {
    try {
        for (const auto& mapping : config_.mappings_) {
            if (mapping.replacement_name != replacement_name) continue;
            if (!is_allowed_resolved_path(config_.font_root_,
                    config_.font_root_ / (mapping.replacement_name + ".ktx"), mapping.atlas_path)) return std::nullopt;
            const auto requested = config_.font_root_ / (mapping.replacement_name + ".ktx");
            const auto& path = sfh::detail::wine_symlink_on_path(requested) ? requested : mapping.atlas_path;
            const UniqueHandle file(open_resource(path));
            std::uint64_t size{};
            if (!resource_file_size(file.get(), path, config_.max_resource_bytes_, size)) {
                return std::nullopt;
            }
            std::array<std::byte, 68> header;
            const auto bytes = std::span(header).first(
                static_cast<std::size_t>((std::min)(size, std::uint64_t{header.size()})));
            if (!read_bytes(file.get(), bytes)) return std::nullopt;
            return decode_atlas_header(bytes, size);
        }
    } catch (...) {
        return std::nullopt;
    }
    return std::nullopt;
}

ResourceBytes ExternalResourceStore::load_atlas(std::string_view resource, std::string_view type) const noexcept {
    if (type != "ktx") return {};
    try {
        const auto& mappings = config_.mappings_;
        const auto mapping = std::find_if(mappings.begin(), mappings.end(), [&](const auto& candidate) {
            return candidate.replacement_name == resource;
        });
        if (mapping == mappings.end()) return {};
        auto& cache = *cache_;
        auto& entry = cache.atlases[static_cast<std::size_t>(mapping - mappings.begin())];
        std::unique_lock lock(cache.atlas_mutex);
        entry.requested = true;
        if (auto flight = entry.flight) {
            cache.atlas_changed.wait(lock, [&] { return flight->ready; });
            if (entry.flight == flight) {
                entry.flight.reset();
                if (flight->prewarmed) --cache.warm_slots;
                cache.atlas_changed.notify_all();
            }
            return flight->result;
        }
        auto flight = std::make_shared<Cache::AtlasFlight>();
        entry.flight = flight;
        lock.unlock();
        auto result = decode_atlas(*mapping);
        lock.lock();
        flight->result = result;
        flight->ready = true;
        entry.flight.reset();
        cache.atlas_changed.notify_all();
        return result;
    } catch (...) {
        return {};
    }
}

ResourceBytes ExternalResourceStore::decode_atlas(const FontMapping& mapping) const noexcept {
    try {
        auto loaded = load_mapping_file(mapping, true);
        if (!loaded.bytes) return {};
        const auto header = decode_png_atlas_header(*loaded.bytes);
        if (!header || header->bit_depth != 8 || header->color_type != 2) return loaded;
        auto decoded = decode_rgb8_png_to_ktx(*loaded.bytes);
        if (!decoded) return {};
        return {std::make_shared<std::vector<std::byte>>(std::move(*decoded))};
    } catch (...) {
        return {};
    }
}

ResourceBytes ExternalResourceStore::load_atlas_raw(std::string_view resource) const noexcept {
    for (const auto& mapping : config_.mappings_) {
        if (mapping.replacement_name == resource) return load_mapping_file(mapping, true);
    }
    return {};
}

ResourceBytes ExternalResourceStore::load_font(std::string_view replacement) const noexcept {
    for (const auto& mapping : config_.mappings_) {
        if (mapping.replacement_name == replacement) return load_mapping_file(mapping, false);
    }
    return {};
}

void ExternalResourceStore::start_atlas_prewarm(void* context,
        std::shared_ptr<void> (*prepare_atlas)(void*, const std::vector<std::byte>&) noexcept) noexcept {
    try {
        auto& cache = *cache_;
        std::lock_guard lifecycle(cache.prewarm_lifecycle);
        if (!cache.workers.empty() || cache.warm_order.empty()) return;
        {
            std::lock_guard lock(cache.atlas_mutex);
            cache.cancelled = false;
            cache.warm_cursor = 0;
            cache.prepare_context = context;
            cache.prepare_atlas = prepare_atlas;
        }
        const auto hardware = static_cast<std::size_t>(std::thread::hardware_concurrency());
        const std::size_t desired = (std::max)(std::size_t{2}, hardware / 2);
        const std::size_t worker_count = (std::min)(
            (std::min)(desired, max_warm_slots), cache.warm_order.size());
        cache.workers.reserve(worker_count);
        for (std::size_t i = 0; i < worker_count; ++i) {
            cache.workers.emplace_back(&ExternalResourceStore::prewarm_atlases, this);
        }
    } catch (...) {
        // A failed prewarm start leaves any started workers or the synchronous loader available.
    }
}

void ExternalResourceStore::stop_atlas_prewarm() noexcept {
    auto& cache = *cache_;
    std::lock_guard lifecycle(cache.prewarm_lifecycle);
    {
        std::lock_guard lock(cache.atlas_mutex);
        cache.cancelled = true;
        cache.atlas_changed.notify_all();
    }
    for (auto& worker : cache.workers) {
        if (worker.joinable()) worker.join();
    }
    cache.workers.clear();

    std::vector<std::shared_ptr<Cache::AtlasFlight>> discarded;
    {
        std::lock_guard lock(cache.atlas_mutex);
        discarded.reserve(cache.warm_slots);
        for (auto& entry : cache.atlases) {
            if (entry.flight && entry.flight->prewarmed) {
                discarded.push_back(std::move(entry.flight));
            }
        }
        cache.warm_slots = 0;
        cache.warm_cursor = 0;
        cache.prepare_context = nullptr;
        cache.prepare_atlas = nullptr;
    }
}

void ExternalResourceStore::prewarm_atlases() noexcept {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    auto& cache = *cache_;
    for (;;) {
        std::size_t index{};
        std::shared_ptr<Cache::AtlasFlight> flight;
        try {
            std::unique_lock lock(cache.atlas_mutex);
            cache.atlas_changed.wait(lock, [&] {
                return cache.cancelled || cache.warm_cursor >= cache.warm_order.size() ||
                    cache.warm_slots < max_warm_slots;
            });
            if (cache.cancelled || cache.warm_cursor >= cache.warm_order.size()) return;
            while (cache.warm_cursor < cache.warm_order.size()) {
                const auto candidate = cache.warm_order[cache.warm_cursor++];
                auto& entry = cache.atlases[candidate];
                if (!entry.requested && !entry.flight) {
                    index = candidate;
                    flight = std::make_shared<Cache::AtlasFlight>();
                    flight->prewarmed = true;
                    entry.flight = flight;
                    ++cache.warm_slots;
                    break;
                }
            }
            if (!flight) continue;
        } catch (...) {
            return;
        }

        auto result = decode_atlas(config_.mappings_[index]);

        try {
            std::unique_lock lock(cache.atlas_mutex);
            if (!cache.cancelled && result.bytes && cache.prepare_atlas) {
                auto* const prepare_context = cache.prepare_context;
                const auto prepare_atlas = cache.prepare_atlas;
                lock.unlock();
                std::shared_ptr<void> prepared;
                {
                    std::lock_guard prepare_lock(cache.prepare_mutex);
                    prepared = prepare_atlas(prepare_context, *result.bytes);
                }
                if (prepared) {
                    result.prepared_data = std::move(prepared);
                    result.bytes.reset();
                }
                lock.lock();
            }
            flight->result = std::move(result);
            flight->ready = true;
            if (!flight->result.bytes && !flight->result.prepared_data) {
                auto& entry = cache.atlases[index];
                if (entry.flight == flight) {
                    entry.flight.reset();
                    --cache.warm_slots;
                }
            }
            cache.atlas_changed.notify_all();
        } catch (...) {
            std::lock_guard lock(cache.atlas_mutex);
            flight->ready = true;
            auto& entry = cache.atlases[index];
            if (entry.flight == flight) {
                entry.flight.reset();
                --cache.warm_slots;
            }
            cache.atlas_changed.notify_all();
            return;
        }
    }
}

ResourceBytes ExternalResourceStore::load_spellbook_page(std::string_view resource) const noexcept {
    try {
        if (!is_spellbook_page_name(resource)) return {};
        const auto indexed = cache_->spellbook_files.find(resource);
        if (indexed == cache_->spellbook_files.end()) return {};

        std::lock_guard lock(cache_->spellbook_mutex);
        auto& pages = cache_->spellbook_pages;
        const auto cached = std::find_if(pages.begin(), pages.end(), [&](const auto& page) {
            return page.key == indexed->first;
        });
        if (cached != pages.end()) {
            std::rotate(pages.begin(), cached, cached + 1);
            return pages.front().data;
        }
        auto page = read_resource(indexed->second, config_.max_resource_bytes_);
        if (!page.bytes || !is_spellbook_texture(*page.bytes)) return {};
        std::move_backward(pages.begin(), pages.end() - 1, pages.end());
        pages.front() = {indexed->first, page};
        return page;
    } catch (...) {
        return {};
    }
}

ResourceBytes ExternalResourceStore::load_ui_texture(std::string_view resource,
                                                      std::string_view type,
                                                      LocaleMode mode) const noexcept {
    if (mode == LocaleMode::en || !config_.ui_textures_root_ ||
        (type != "ktx" && type != "png") || !is_ui_texture_name(resource)) return {};

    try {
        auto& cache = *cache_;
        const auto png_file = cache.ui_png.find(resource);
        const auto ktx_file = cache.ui_ktx.find(resource);
        if (png_file == cache.ui_png.end() && ktx_file == cache.ui_ktx.end()) return {};
        const auto& key = png_file != cache.ui_png.end() ? png_file->first : ktx_file->first;

        std::lock_guard lock(cache.ui_mutex);
        auto& hits = cache.ui_hits;
        const auto cached = std::find_if(hits.begin(), hits.end(), [&](const auto& hit) {
            return hit.key == key;
        });
        if (cached != hits.end()) {
            std::rotate(hits.begin(), cached, cached + 1);
            return hits.front().data;
        }

        ResourceBytes loaded;
        if (png_file != cache.ui_png.end())
            loaded = read_resource(png_file->second, config_.max_resource_bytes_);
        if (loaded.bytes) {
            const auto header = decode_png_atlas_header(*loaded.bytes);
            if (!header || header->bit_depth != 8 ||
                (header->color_type != 2 && header->color_type != 6)) return {};
        } else {
            if (ktx_file == cache.ui_ktx.end()) return {};
            loaded = read_resource(ktx_file->second, config_.max_resource_bytes_);
            if (!loaded.bytes || !has_ktx1_header(*loaded.bytes)) return {};
        }

        constexpr std::size_t max_ui_hit_bytes = 16 * 1024 * 1024;
        const auto size = loaded.bytes->size();
        if (size > max_ui_hit_bytes) return loaded;
        // Evict from the least recently used end. Live callers retain their shared bytes.
        if (hits.back().data.bytes) {
            cache.ui_hit_bytes -= hits.back().data.bytes->size();
            hits.back() = {};
        }
        for (auto oldest = hits.rbegin(); size > max_ui_hit_bytes - cache.ui_hit_bytes; ++oldest) {
            if (oldest->data.bytes) {
                cache.ui_hit_bytes -= oldest->data.bytes->size();
                *oldest = {};
            }
        }
        std::move_backward(hits.begin(), hits.end() - 1, hits.end());
        hits.front() = {key, loaded};
        cache.ui_hit_bytes += size;
        return loaded;
    } catch (...) {
        return {};
    }
}

ResourceBytes ExternalResourceStore::load_locale_json(std::string_view resource,
                                                       std::string_view type,
                                                       LocaleMode mode,
                                                       std::string_view container_directory) const noexcept {
    try {
        if (!config_.locale_root_ || (type != "json" && type != "inkcontent") ||
            !is_locale_json_name(resource)) return {};
        const auto container = locale_container_index(container_directory);
        if (container == locale_containers.size()) return {};
        const auto& index = cache_->locales[mode == LocaleMode::en][container][type == "inkcontent"];
        const auto found = index.find(resource);
        return found == index.end() ? ResourceBytes{} :
            read_resource(found->second, config_.max_resource_bytes_);
    } catch (...) {
        return {};
    }
}

ResourceBytes ExternalResourceStore::load_mapping_file(const FontMapping& mapping,
                                                        bool atlas) const noexcept {
    try {
        const auto& path = atlas ? mapping.atlas_path : mapping.font_path;
        const auto requested = config_.font_root_ / (mapping.replacement_name + (atlas ? ".ktx" : ".font"));
        if (!is_allowed_resolved_path(config_.font_root_, requested, path)) return {};
        return read_resource(sfh::detail::wine_symlink_on_path(requested) ? requested : path,
                             config_.max_resource_bytes_);
    } catch (...) {
        return {};
    }
}
}

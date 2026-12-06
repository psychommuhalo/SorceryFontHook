#include "sfh/external_resource_store.h"
#include "sfh/atlas_image.h"
#include <Windows.h>
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <limits>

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

bool is_locale_container_directory(std::string_view container) noexcept {
    return container == "common" || container == "s1" || container == "s1_stub" ||
        container == "s2" || container == "s2_stub" || container == "s3_stub" ||
        container == "s4_stub";
}

std::uint32_t read_big_endian_u32(std::span<const std::byte> bytes,
                                  std::size_t offset) noexcept {
    return (std::to_integer<std::uint32_t>(bytes[offset]) << 24) |
        (std::to_integer<std::uint32_t>(bytes[offset + 1]) << 16) |
        (std::to_integer<std::uint32_t>(bytes[offset + 2]) << 8) |
        std::to_integer<std::uint32_t>(bytes[offset + 3]);
}

std::uint32_t png_crc32(std::span<const std::byte> bytes) noexcept {
    std::uint32_t crc = 0xffffffffu;
    for (const auto value : bytes) {
        crc ^= std::to_integer<std::uint8_t>(value);
        for (int bit = 0; bit < 8; ++bit) {
            crc = (crc >> 1) ^ (0xedb88320u & (0u - (crc & 1u)));
        }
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
    if (!header || header->size.width != 1024 || header->size.height != 2048 ||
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
}

namespace sfh {
ExternalResourceStore::ExternalResourceStore(const Config& config) : config_(config) {}

ResourceBytes ExternalResourceStore::load_atlas(std::string_view resource, std::string_view type) const noexcept {
    if (type != "ktx") return {};
    auto loaded = load_mapping_file(resource, true);
    if (!loaded.bytes) return {};
    if (decode_rgb8_png_atlas_header(*loaded.bytes)) {
        auto decoded = decode_rgb8_png_to_ktx(*loaded.bytes);
        if (!decoded) return {};
        return {std::make_shared<std::vector<std::byte>>(std::move(*decoded))};
    }
    return loaded;
}

ResourceBytes ExternalResourceStore::load_atlas_raw(std::string_view resource) const noexcept {
    return load_mapping_file(resource, true);
}

ResourceBytes ExternalResourceStore::load_font(std::string_view replacement) const noexcept {
    return load_mapping_file(replacement, false);
}

namespace {
ResourceBytes read_external_texture(const std::filesystem::path& root,
                                    const std::filesystem::path& filename,
                                    std::uint64_t max_resource_bytes) {
    const auto path = root / filename;
    const DWORD attributes = GetFileAttributesW(path.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES ||
        (attributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) != 0) {
        return {};
    }

    std::error_code error;
    const auto resolved_path = std::filesystem::weakly_canonical(path, error);
    if (error || !is_contained(root, resolved_path)) return {};

    UniqueHandle file(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
        OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN |
            FILE_FLAG_OPEN_REPARSE_POINT,
        nullptr));
    if (file.get() == INVALID_HANDLE_VALUE) return {};

    FILE_ATTRIBUTE_TAG_INFO opened_attributes{};
    if (!GetFileInformationByHandleEx(file.get(), FileAttributeTagInfo, &opened_attributes,
                                      sizeof(opened_attributes)) ||
        (opened_attributes.FileAttributes &
         (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) != 0) {
        return {};
    }

    LARGE_INTEGER file_size{};
    if (!GetFileSizeEx(file.get(), &file_size) || file_size.QuadPart <= 0 ||
        static_cast<std::uint64_t>(file_size.QuadPart) > max_resource_bytes) {
        return {};
    }
    const auto size = static_cast<std::size_t>(file_size.QuadPart);
    auto bytes = std::make_shared<std::vector<std::byte>>(size);
    std::size_t offset = 0;
    while (offset < size) {
        const auto remaining = size - offset;
        const auto chunk = static_cast<DWORD>((std::min)(remaining,
            static_cast<std::size_t>((std::numeric_limits<DWORD>::max)())));
        DWORD bytes_read = 0;
        if (!ReadFile(file.get(), bytes->data() + offset, chunk, &bytes_read, nullptr) ||
            bytes_read == 0) {
            return {};
        }
        offset += bytes_read;
    }

    return {std::move(bytes)};
}
}

ResourceBytes ExternalResourceStore::load_spellbook_page(std::string_view resource) const noexcept {
    try {
        if (!config_.spellbook_root_ || !is_spellbook_page_name(resource)) return {};

        auto page = read_external_texture(*config_.spellbook_root_,
            std::string(resource) + ".ktx", config_.max_resource_bytes_);
        if (!page.bytes || !is_strict_spellbook_png(*page.bytes)) {
            return {};
        }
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
        const auto matches_resource = [resource](const std::string& name) {
            return name.size() == resource.size() &&
                _strnicmp(name.data(), resource.data(), resource.size()) == 0;
        };
        for (const auto& mapping : config_.mappings_) {
            if (matches_resource(mapping.original_name) || matches_resource(mapping.replacement_name)) {
                return {};
            }
        }

        const auto& root = *config_.ui_textures_root_;
        auto png = read_external_texture(root, std::string(resource) + ".png",
                                         config_.max_resource_bytes_);
        if (png.bytes) {
            const auto header = decode_png_atlas_header(*png.bytes);
            if (header && header->bit_depth == 8 &&
                (header->color_type == 2 || header->color_type == 6)) return png;
            return {};
        }

        auto ktx = read_external_texture(root, std::string(resource) + ".ktx",
                                         config_.max_resource_bytes_);
        constexpr std::string_view ktx1_magic{"\xABKTX 11\xBB\r\n\x1A\n"};
        if (ktx.bytes && ktx.bytes->size() >= 64 &&
            std::memcmp(ktx.bytes->data(), ktx1_magic.data(), ktx1_magic.size()) == 0) {
            return ktx;
        }
        return {};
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
            !is_locale_json_name(resource) ||
            !is_locale_container_directory(container_directory)) return {};
        const auto mode_name = mode == LocaleMode::en ? L"en" : L"zh";
        const auto path = *config_.locale_root_ / mode_name /
            std::filesystem::path(std::string(container_directory)) /
            std::filesystem::path(std::string(resource) + "." + std::string(type));
        const DWORD attributes = GetFileAttributesW(path.c_str());
        if (attributes == INVALID_FILE_ATTRIBUTES ||
            (attributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) != 0) {
            return {};
        }

        std::error_code error;
        const auto resolved_path = std::filesystem::weakly_canonical(path, error);
        if (error || !is_contained(*config_.locale_root_, resolved_path)) return {};

        UniqueHandle file(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
            OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN |
                FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
        if (file.get() == INVALID_HANDLE_VALUE) return {};
        FILE_ATTRIBUTE_TAG_INFO opened_attributes{};
        if (!GetFileInformationByHandleEx(file.get(), FileAttributeTagInfo, &opened_attributes,
                                          sizeof(opened_attributes)) ||
            (opened_attributes.FileAttributes &
             (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) != 0) {
            return {};
        }
        LARGE_INTEGER file_size{};
        if (!GetFileSizeEx(file.get(), &file_size) || file_size.QuadPart <= 0 ||
            static_cast<std::uint64_t>(file_size.QuadPart) > config_.max_resource_bytes_) {
            return {};
        }
        const auto size = static_cast<std::size_t>(file_size.QuadPart);
        auto bytes = std::make_shared<std::vector<std::byte>>(size);
        std::size_t offset = 0;
        while (offset < size) {
            const auto remaining = size - offset;
            const auto chunk = static_cast<DWORD>((std::min)(remaining,
                static_cast<std::size_t>((std::numeric_limits<DWORD>::max)())));
            DWORD bytes_read = 0;
            if (!ReadFile(file.get(), bytes->data() + offset, chunk, &bytes_read, nullptr) ||
                bytes_read == 0) return {};
            offset += bytes_read;
        }
        return {std::move(bytes)};
    } catch (...) {
        return {};
    }
}

ResourceBytes ExternalResourceStore::load_mapping_file(std::string_view replacement,
                                                        bool atlas) const noexcept {
    try {
        const FontMapping* match = nullptr;
        for (const auto& mapping : config_.mappings_) {
            if (mapping.replacement_name == replacement) {
                match = &mapping;
                break;
            }
        }
        if (match == nullptr) {
            return {};
        }

        std::error_code error;
        const auto resolved_path = std::filesystem::weakly_canonical(
            atlas ? match->atlas_path : match->font_path, error);
        if (error || !is_contained(config_.font_root_, resolved_path)) {
            return {};
        }

        UniqueHandle file(CreateFileW(resolved_path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
            OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
        if (file.get() == INVALID_HANDLE_VALUE) {
            return {};
        }
        LARGE_INTEGER file_size{};
        if (!GetFileSizeEx(file.get(), &file_size) || file_size.QuadPart <= 0 ||
            static_cast<std::uint64_t>(file_size.QuadPart) > config_.max_resource_bytes_) {
            return {};
        }

        const auto size = static_cast<std::size_t>(file_size.QuadPart);
        auto bytes = std::make_shared<std::vector<std::byte>>(size);
        std::size_t offset = 0;
        while (offset < size) {
            const auto remaining = size - offset;
            const auto chunk = static_cast<DWORD>((std::min)(remaining,
                static_cast<std::size_t>((std::numeric_limits<DWORD>::max)())));
            DWORD bytes_read = 0;
            if (!ReadFile(file.get(), bytes->data() + offset, chunk, &bytes_read, nullptr) || bytes_read == 0) {
                return {};
            }
            offset += bytes_read;
        }
        return {std::move(bytes)};
    } catch (...) {
        return {};
    }
}
}

#include "sfh/external_resource_store.h"
#include "sfh/atlas_image.h"
#include "sfh/win32_handle.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <limits>
#include <set>
#include <unordered_map>
#include <utility>

namespace sfh::detail {
bool running_under_wine() noexcept;
bool wine_symlink_on_path(const std::filesystem::path& path) noexcept;
}

namespace {
using sfh::UniqueHandle;
bool is_contained(const std::filesystem::path& root, const std::filesystem::path& candidate) noexcept {
    return std::mismatch(root.begin(), root.end(), candidate.begin(), candidate.end()).first == root.end();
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
    constexpr std::string_view characters{"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_.-"};
    for (;;) {
        const auto end = resource.find_first_of("/\\");
        const auto segment = resource.substr(0, end);
        if (segment.empty() || segment == "." || segment == ".." ||
            segment.find_first_not_of(characters) != segment.npos) return false;
        if (end == resource.npos) return true;
        resource.remove_prefix(end + 1);
    }
}
constexpr std::array<std::string_view, 9> locale_containers{
    "common", "s1", "s1_stub", "s2", "s2_stub", "s3", "s3_stub", "s4", "s4_stub"};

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
constexpr std::string_view ktx1_magic{"\xABKTX 11\xBB\r\n\x1A\n"};
bool has_ktx1_header(std::span<const std::byte> bytes) noexcept {
    return bytes.size() >= 64 &&
        std::memcmp(bytes.data(), ktx1_magic.data(), ktx1_magic.size()) == 0;
}

}

namespace sfh {
struct ExternalResourceStore::Index {
    ResourceIndex ui_png, ui_ktx;
    ResourceIndex locales[2][locale_containers.size()][2];
};

ExternalResourceStore::ExternalResourceStore(const Config& config)
    : config_(config), index_(std::make_unique<Index>()) {
    index_files(config_.ui_textures_root_, false, [&](const auto& relative, auto resolved) {
        auto filename = relative.string();
        auto* index = &index_->ui_png;
        if (ResourceKeyEqual{}(relative.extension().string(), ".ktx")) {
            index = &index_->ui_ktx;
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
            index_->locales[english][index][inkcontent].try_emplace(std::move(key), std::move(resolved));
        }
    });
}

ExternalResourceStore::~ExternalResourceStore() = default;

ResourceBytes ExternalResourceStore::load_ui_texture(std::string_view resource, std::string_view type,
                                                      LocaleMode mode) const noexcept {
    if (mode == LocaleMode::en || (type != "ktx" && type != "png") || !is_ui_texture_name(resource)) return {};
    try {
        if (const auto png = index_->ui_png.find(resource); png != index_->ui_png.end()) {
            auto data = read_resource(png->second, config_.max_resource_bytes_);
            if (data.bytes) {
                const auto header = decode_png_atlas_header(*data.bytes);
                if (!header || header->bit_depth != 8 || (header->color_type != 2 && header->color_type != 6)) return {};
                return data;
            }
        }
        const auto ktx = index_->ui_ktx.find(resource);
        if (ktx == index_->ui_ktx.end()) return {};
        auto data = read_resource(ktx->second, config_.max_resource_bytes_);
        return data.bytes && has_ktx1_header(*data.bytes) ? data : ResourceBytes{};
    } catch (const std::exception&) {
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
        const auto& index = index_->locales[mode == LocaleMode::en][container][type == "inkcontent"];
        const auto found = index.find(resource);
        return found == index.end() ? ResourceBytes{} :
            read_resource(found->second, config_.max_resource_bytes_);
    } catch (...) {
        return {};
    }
}

}

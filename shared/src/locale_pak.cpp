#include "sfh/locale_pak.h"
#include "sfh/native_archive_io.h"

#include <algorithm>
#include <cstring>

namespace sfh {
namespace {
constexpr std::size_t max_pak_size = 128 * 1024 * 1024;
constexpr std::size_t max_key_size = 255;
constexpr std::wstring_view volumes[] = {
    L"locale-s1.sfhpak", L"locale-s2.sfhpak", L"locale-s3.sfhpak", L"locale-s4.sfhpak",
};

std::size_t book_index(std::string_view container) noexcept {
    if (container.ends_with("_stub")) container.remove_suffix(5);
    if (container.size() == 2 && container[0] == 's' && container[1] >= '1' && container[1] <= '4')
        return container[1] - '1';
    return std::size(volumes);
}

bool valid_key(std::string_view key) noexcept {
    constexpr std::string_view allowed = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_.-";
    const auto container = key.substr(0, key.find('/'));
    if (container != key && container != "common" && book_index(container) == std::size(volumes))
        return false;
    for (;;) {
        const auto next = key.find('/');
        const auto part = key.substr(0, next);
        if (part.empty() || part.front() == '.' || part.back() == '.' ||
            part.find_first_not_of(allowed) != part.npos) return false;
        if (next == key.npos) return true;
        key.remove_prefix(next + 1);
    }
}

bool read_directory(LocalePak& pak) {
    const auto align_payload = [](std::size_t offset) { return (offset + 15) & ~std::size_t{15}; };
    struct Header {
        char magic[8];
        std::uint32_t count, data_start;
    } header;
    struct Row {
        std::uint32_t key_offset, key_size, offset, stored_size, size, codec;
    };
    const auto view = pak.view;
    std::memcpy(&header, view.data(), sizeof(header));
    if (std::memcmp(header.magic, "SFHPAK01", 8) || header.count > 4096) return false;
    std::size_t key_cursor = sizeof(header) + header.count * sizeof(Row);
    std::size_t data_cursor = header.data_start;
    if (key_cursor > data_cursor || data_cursor > view.size()) return false;

    pak.entries.reserve(header.count);
    std::size_t decoded_total = 0;
    std::string_view last_key;
    for (std::size_t i = 0; i < header.count; ++i) {
        Row row;
        std::memcpy(&row, view.data() + sizeof(header) + i * sizeof(Row), sizeof(Row));
        if (row.key_offset != key_cursor || row.key_size > max_key_size ||
            row.key_size > header.data_start - key_cursor || row.offset != align_payload(data_cursor) ||
            row.offset > view.size() || !row.stored_size || row.stored_size > view.size() - row.offset ||
            !row.size || row.size > max_pak_size - decoded_total) return false;
        const std::string_view key{reinterpret_cast<const char*>(view.data() + key_cursor), row.key_size};
        if (key <= last_key || !valid_key(key)) return false;
        if ((row.codec == 0 && row.stored_size != row.size) || row.codec > 1 ||
            (row.codec == 1 && key.ends_with(".inkcontent"))) return false;

        pak.entries.push_back({key, view.subspan(row.offset, row.stored_size), row.size, row.codec});
        last_key = key;
        key_cursor += row.key_size;
        data_cursor = row.offset + row.stored_size;
        decoded_total += row.size;
    }
    return header.data_start == align_payload(key_cursor) && data_cursor == view.size();
}

std::shared_ptr<LocalePak> map_locale_pak(const std::filesystem::path& path) noexcept try {
    auto pak = std::make_shared<LocalePak>();
    const auto file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE,
                                  nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return {};
    LARGE_INTEGER size{};
    HANDLE mapping{};
    if (GetFileSizeEx(file, &size) && size.QuadPart >= 16 && size.QuadPart <= max_pak_size)
        mapping = CreateFileMappingW(file, nullptr, PAGE_READONLY, 0, 0, nullptr);
    CloseHandle(file);
    if (!mapping) return {};
    const auto length = static_cast<std::size_t>(size.QuadPart);
    const auto* view = static_cast<const std::byte*>(MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, length));
    CloseHandle(mapping);
    if (!view) return {};
    pak->view = {view, length};
    return read_directory(*pak) ? std::move(pak) : nullptr;
} catch (...) {
    return {};
}

LocalePakBytes read_entry(const std::shared_ptr<const LocalePak>& pak, std::size_t index) noexcept {
    if (index == pak->entries.size()) return {};
    const auto& entry = pak->entries[index];
    if (entry.codec == 0) return {pak, entry.stored};
    try {
        auto decoded = std::make_shared_for_overwrite<std::byte[]>(entry.size);
        const std::span bytes{decoded.get(), entry.size};
        if (!zlib_decompress(entry.stored, bytes)) return {};
        return {std::move(decoded), bytes};
    } catch (...) {
        return {};
    }
}
}

LocalePak::~LocalePak() {
    if (!view.empty() && !lent_to_game.load(std::memory_order_relaxed)) UnmapViewOfFile(view.data());
}

std::size_t LocalePak::find(std::string_view key) const noexcept {
    const auto found = std::ranges::lower_bound(entries, key, {}, &Entry::key);
    if (found == entries.end() || found->key != key) return entries.size();
    return static_cast<std::size_t>(found - entries.begin());
}

std::size_t LocalePak::find(std::string_view container, std::string_view resource) const noexcept {
    if (container.size() >= max_key_size || resource.size() > max_key_size - container.size() - 1)
        return entries.size();
    char key[max_key_size];
    auto* cursor = std::copy(container.begin(), container.end(), key);
    *cursor++ = '/';
    const auto end = std::copy(resource.begin(), resource.end(), cursor);
    return find(std::string_view(key, end));
}

const LocalePak* LocalePak::book_volume(std::string_view container) const noexcept {
    const auto index = book_index(container);
    return index < book_volumes.size() ? book_volumes[index].get() : nullptr;
}

std::shared_ptr<const LocalePak> open_locale_pak(const std::filesystem::path& path) noexcept try {
    auto main = map_locale_pak(path);
    if (!main) return {};
    main->cache_size = main->entries.size();
    if (path.filename() != L"locale.sfhpak") return main;
    const auto directory = path.parent_path();
    for (std::size_t i = 0; i < std::size(volumes); ++i) {
        auto volume = map_locale_pak(directory / volumes[i]);
        if (!volume) continue;
        volume->cache_offset = main->cache_size;
        main->cache_size += volume->entries.size();
        main->book_volumes[i] = std::move(volume);
    }
    return main;
} catch (...) {
    return {};
}

LocalePakBytes read_locale_pak_metadata(const std::shared_ptr<const LocalePak>& pak,
                                       std::string_view key) noexcept {
    if (!pak || key.find('/') != key.npos) return {};
    return read_entry(pak, pak->find(key));
}

LocalePakBytes read_locale_pak_entry(const std::shared_ptr<const LocalePak>& pak,
                                    std::string_view container, std::string_view resource) noexcept {
    if (!pak) return {};
    const auto index = pak->find(container, resource);
    if (index != pak->entries.size()) return read_entry(pak, index);
    const auto* volume = pak->book_volume(container);
    if (!volume) return {};
    return read_entry({pak, volume}, volume->find(container, resource));
}
}

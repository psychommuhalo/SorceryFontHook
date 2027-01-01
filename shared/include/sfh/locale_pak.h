#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <string_view>
#include <vector>

namespace sfh {

class LocalePak {
public:
    struct Entry {
        std::string_view key;
        std::span<const std::byte> stored;
        std::uint32_t size;
        std::uint32_t codec;
    };

    ~LocalePak();
    std::size_t find(std::string_view key) const noexcept;
    std::size_t find(std::string_view container, std::string_view resource) const noexcept;
    const LocalePak* book_volume(std::string_view container) const noexcept;

    std::span<const std::byte> view;
    std::vector<Entry> entries;
    std::array<std::shared_ptr<const LocalePak>, 4> book_volumes;
    std::size_t cache_offset{};
    std::size_t cache_size{};
    // Set on the source volume after the game accepts a no-copy view.
    mutable std::atomic_bool lent_to_game{};
};

struct LocalePakBytes {
    std::shared_ptr<const void> owner;
    std::span<const std::byte> bytes;
};

std::shared_ptr<const LocalePak> open_locale_pak(const std::filesystem::path& path) noexcept;
LocalePakBytes read_locale_pak_metadata(const std::shared_ptr<const LocalePak>& pak,
                                       std::string_view key) noexcept;
LocalePakBytes read_locale_pak_entry(const std::shared_ptr<const LocalePak>& pak,
                                    std::string_view container, std::string_view resource) noexcept;

}

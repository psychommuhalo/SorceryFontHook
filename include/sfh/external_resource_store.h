#pragma once
#include "sfh/config.h"
#include "sfh/locale.h"
#include <cstddef>
#include <memory>
#include <string_view>
#include <vector>

namespace sfh {
struct ResourceBytes {
    std::shared_ptr<std::vector<std::byte>> bytes;
};

class ExternalResourceStore {
public:
    explicit ExternalResourceStore(const Config& config);
    ResourceBytes load_atlas(std::string_view resource, std::string_view type) const noexcept;
    ResourceBytes load_atlas_raw(std::string_view resource) const noexcept;
    ResourceBytes load_font(std::string_view replacement) const noexcept;
    ResourceBytes load_spellbook_page(std::string_view resource) const noexcept;
    ResourceBytes load_ui_texture(std::string_view resource, std::string_view type,
                                  LocaleMode mode) const noexcept;
    ResourceBytes load_locale_json(std::string_view resource, std::string_view type,
                                   LocaleMode mode,
                                   std::string_view container_directory) const noexcept;

private:
    ResourceBytes load_mapping_file(std::string_view replacement, bool atlas) const noexcept;
    Config config_;
};
}

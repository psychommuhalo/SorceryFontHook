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
    ~ExternalResourceStore();

    ResourceBytes load_ui_texture(std::string_view resource, std::string_view type,
                                  LocaleMode mode) const noexcept;
    ResourceBytes load_locale_json(std::string_view resource, std::string_view type,
                                   LocaleMode mode,
                                   std::string_view container_directory) const noexcept;

private:
    struct Index;
    Config config_;
    std::unique_ptr<Index> index_;
};
}

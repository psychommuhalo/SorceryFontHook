#pragma once
#include "sfh/atlas_image.h"
#include "sfh/config.h"
#include "sfh/locale.h"
#include <cstddef>
#include <memory>
#include <optional>
#include <string_view>
#include <vector>

namespace sfh {
struct ResourceBytes {
    std::shared_ptr<std::vector<std::byte>> bytes;
    std::shared_ptr<void> prepared_data{};
};

class ExternalResourceStore {
public:
    explicit ExternalResourceStore(const Config& config);
    ~ExternalResourceStore();

    std::optional<AtlasHeader> read_atlas_header(std::string_view replacement_name) const noexcept;
    // The context must remain alive until stop_atlas_prewarm() returns.
    void start_atlas_prewarm(void* context = nullptr,
        std::shared_ptr<void> (*prepare_atlas)(void*, const std::vector<std::byte>&) noexcept = nullptr) noexcept;
    void stop_atlas_prewarm() noexcept;
    ResourceBytes load_atlas(std::string_view resource, std::string_view type) const noexcept;
    ResourceBytes load_atlas_raw(std::string_view resource) const noexcept;
    ResourceBytes load_font(std::string_view replacement) const noexcept;
    // Returns validated PNG, KTX1/S3TC, or CRN container bytes for the game's loader.
    ResourceBytes load_spellbook_page(std::string_view resource) const noexcept;
    // Successful indexed lookups share the cached file bytes across callers.
    ResourceBytes load_ui_texture(std::string_view resource, std::string_view type,
                                  LocaleMode mode) const noexcept;
    ResourceBytes load_locale_json(std::string_view resource, std::string_view type,
                                   LocaleMode mode,
                                   std::string_view container_directory) const noexcept;

private:
    struct Cache;
    ResourceBytes load_mapping_file(const FontMapping& mapping, bool atlas) const noexcept;
    ResourceBytes decode_atlas(const FontMapping& mapping) const noexcept;
    void prewarm_atlases() noexcept;
    Config config_;
    std::unique_ptr<Cache> cache_;
};
}

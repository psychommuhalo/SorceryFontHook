#pragma once

#include "sfh/external_resource_store.h"
#include "sfh/hook_control.h"
#include "sfh/log.h"
#include "sfh/runtime_bridge.h"

#include <memory>
#include <optional>
#include <string_view>

namespace sfh {

struct LocaleResourceRequest {
    std::string_view resource;
    std::string_view type;
};

std::optional<LocaleResourceRequest> normalize_locale_resource_request(
    std::string_view resource) noexcept;

struct PakLocaleLoader {
    const void* context{};
    ResourceBytes (*load)(const void*, std::string_view, std::string_view,
                          LocaleMode, std::string_view) noexcept{};
};

PakLocaleLoader make_pak_locale_loader(const ExternalResourceStore& store) noexcept;

class LocalePak;

struct LocalePakBytes {
    // Keeps the mapping or decoded buffer alive for the lifetime of the view.
    std::shared_ptr<const void> owner;
    std::span<const std::byte> bytes;
};

// A main locale.sfhpak also loads optional locale-s1.sfhpak through locale-s4.sfhpak siblings.
// Resources prefer the main pak and use their book volume for missing entries.
// Metadata is read from the main pak.
std::shared_ptr<const LocalePak> open_locale_pak(const std::filesystem::path& path) noexcept;
LocalePakBytes read_locale_pak_metadata(const std::shared_ptr<const LocalePak>& pak,
                                       std::string_view name) noexcept;
ObjcId localized_map_title(ObjcId title, LocaleMode mode) noexcept;

class PakRouteObserver {
public:
    struct State;

    PakRouteObserver(const RuntimeApi& api, Logger* logger = nullptr) noexcept;
    PakRouteObserver(const RuntimeApi& api, PakLocaleLoader locale_loader,
                     const LocaleState* locale_state, Logger* logger = nullptr,
                     std::shared_ptr<const LocalePak> pak = {}) noexcept;
    ~PakRouteObserver();
    PakRouteObserver(const PakRouteObserver&) = delete;
    PakRouteObserver& operator=(const PakRouteObserver&) = delete;
    bool prepare(RuntimeBridge& bridge, HookGate& gate) noexcept;
    bool stage(HookTransaction& transaction) noexcept;
    void retire_after_rollback() noexcept;

private:
    std::shared_ptr<State> state_;
};

}

#pragma once

#include "sfh/external_resource_store.h"
#include "sfh/hook_control.h"
#include "sfh/locale_pak.h"
#include "sfh/log.h"
#include "sfh/runtime_bridge.h"

#include <memory>
#include <mutex>
#include <optional>
#include <string_view>
#include <utility>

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

// The main locale.sfhpak takes precedence over its locale-s1 through locale-s4
// siblings. Metadata comes from the main pak. LocalePakBytes owns its view.
class StoryRefreshHook;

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
    friend class StoryRefreshHook;
    inline static std::mutex install_mutex;
    StoryRefreshHook* story_{};
    Logger* logger() const noexcept;
    const RuntimeApi& api() const noexcept;
    const LocaleState* story_locale() const noexcept;
    HookGate& gate() const noexcept;
    std::recursive_mutex& knot_mutex() const noexcept;
    bool knots_enabled() const noexcept;
    std::optional<bool> ready_roots(LocaleMode mode) const noexcept;
    ObjcId find_item(const char* path) const;
    std::string_view container_for_item(ObjcId item) const;
    std::pair<ObjcId, ObjcId> json_pair(ObjcId item, std::string_view container, const char* resource) const;
    std::shared_ptr<State> state_;
};

}

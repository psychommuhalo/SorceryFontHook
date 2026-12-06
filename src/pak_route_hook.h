#pragma once

#include "sfh/external_resource_store.h"
#include "sfh/hook_control.h"
#include "sfh/log.h"
#include "sfh/runtime_bridge.h"

#include <memory>
#include <string_view>

namespace sfh {

struct PakLocaleLoader {
    const void* context{};
    ResourceBytes (*load)(const void*, std::string_view, std::string_view,
                          LocaleMode, std::string_view) noexcept{};
};

PakLocaleLoader make_pak_locale_loader(const ExternalResourceStore& store) noexcept;

// Captures the container selected by a nested PAK_Search lookup on this thread.
class PakLookupScope {
public:
    explicit PakLookupScope(std::string_view canonical_resource) noexcept;
    ~PakLookupScope() noexcept;

    PakLookupScope(const PakLookupScope&) = delete;
    PakLookupScope& operator=(const PakLookupScope&) = delete;

    std::string_view container_directory() const noexcept;
    static void record_current(std::string_view canonical_resource,
                               std::string_view container_directory) noexcept;

private:
    std::string_view canonical_resource_;
    std::string_view container_directory_;
    PakLookupScope* previous_{};
};

class PakRouteObserver {
public:
    struct State;

    PakRouteObserver(const RuntimeApi& api, Logger* logger = nullptr) noexcept;
    PakRouteObserver(const RuntimeApi& api, PakLocaleLoader locale_loader,
                     const LocaleState* locale_state, Logger* logger = nullptr) noexcept;
    bool prepare(RuntimeBridge& bridge, HookGate& gate) noexcept;
    bool stage() noexcept;
    bool rollback() noexcept;
    void retire_after_rollback() noexcept;

private:
    std::shared_ptr<State> state_;
};

}

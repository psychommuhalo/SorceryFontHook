#pragma once

#include "sfh/external_resource_store.h"
#include "sfh/hook_control.h"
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

struct UiTextureLoader {
    const void* context{};
    ResourceBytes (*load_texture)(const void*, std::string_view, std::string_view,
                                  LocaleMode) noexcept{};
};

UiTextureLoader make_ui_texture_loader(const ExternalResourceStore& store) noexcept;

class ResourceHookState {
public:
    struct State;

    ResourceHookState(const RuntimeApi& api, UiTextureLoader ui_texture_loader,
                      const LocaleState* locale_state = nullptr) noexcept;
    bool prepare(RuntimeBridge& bridge, HookGate& gate) noexcept;
    bool stage(HookTransaction& transaction) noexcept;
    void retire_after_rollback() noexcept;

private:
    std::shared_ptr<State> state_;
};

}

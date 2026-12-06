#pragma once

#include "sfh/external_resource_store.h"
#include "sfh/hook_control.h"
#include "sfh/runtime_bridge.h"

#include <memory>
#include <optional>
#include <string>
#include <string_view>

namespace sfh {

class Logger;

struct LocaleResourceRequest {
    std::string resource;
    std::string type;
    std::string canonical_resource;
};

std::optional<LocaleResourceRequest> normalize_locale_resource_request(
    std::string_view resource, std::optional<std::string_view> type);

struct AtlasLoader {
    const void* context{};
    ResourceBytes (*load_atlas)(const void*, std::string_view, std::string_view) noexcept{};
};

struct SpellbookPageLoader {
    const void* context{};
    ResourceBytes (*load_page)(const void*, std::string_view) noexcept{};
};

struct LocaleJsonLoader {
    const void* context{};
    ResourceBytes (*load_json)(const void*, std::string_view, std::string_view,
                              LocaleMode, std::string_view) noexcept{};
};

struct UiTextureLoader {
    const void* context{};
    ResourceBytes (*load_texture)(const void*, std::string_view, std::string_view,
                                  LocaleMode) noexcept{};
};

AtlasLoader make_atlas_loader(const ExternalResourceStore& store) noexcept;
SpellbookPageLoader make_spellbook_page_loader(const ExternalResourceStore& store) noexcept;
LocaleJsonLoader make_locale_json_loader(const ExternalResourceStore& store) noexcept;
UiTextureLoader make_ui_texture_loader(const ExternalResourceStore& store) noexcept;

class ResourceHookState {
public:
    struct State;

    ResourceHookState(const RuntimeApi& api, AtlasLoader loader,
                      SpellbookPageLoader spellbook_loader = {},
                      LocaleJsonLoader locale_loader = {},
                      const LocaleState* locale_state = nullptr,
                      Logger* logger = nullptr,
                      UiTextureLoader ui_texture_loader = {}) noexcept;
    bool prepare(RuntimeBridge& bridge, HookGate& gate) noexcept;
    bool stage(HookTransaction& transaction) noexcept;
    void retire_after_rollback() noexcept;

private:
    std::shared_ptr<State> state_;
};

}

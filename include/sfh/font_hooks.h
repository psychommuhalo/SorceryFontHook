#pragma once

#include "sfh/font_format.h"
#include "sfh/config.h"
#include "sfh/font_proxy.h"
#include "sfh/hook_control.h"
#include "sfh/log.h"
#include "sfh/run_plan.h"
#include "sfh/runtime_bridge.h"

#include <array>
#include <cstddef>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace sfh {

class DynamicFontAtlas;

enum class Route {
    original,
    external,
};

struct RouteDecision {
    Route route{Route::original};
    RunPlan plan;
    PlanError error{PlanError::none};
};

struct DiagnosticObservation {
    std::uint16_t codepoint{};
    std::uint32_t master_index{};
    std::uint32_t run_length{};
    std::uint32_t distinct_codepoint_count{};
};

using CarrierFont = std::array<std::byte, sizeof(DiskHeader) + sizeof(DiskGlyph)>;

RouteDecision decide_route(const MasterFont* master, bool enabled,
                           std::span<const char16_t> input) noexcept;
RouteDecision decide_route(const MasterFont* master, bool enabled,
                           std::span<const char16_t> input,
                           const LocaleState* locale_state) noexcept;
CarrierFont make_carrier_font(const MasterFont& master, const Glyph& missing) noexcept;

class FontIdentityRegistry {
public:
    struct Read {
        std::optional<HookGate::CallToken> guard;
        std::string_view name;
    };

    FontIdentityRegistry() noexcept;

    bool record(ObjcId object, std::string_view name) noexcept;
    Read read(ObjcId object) const noexcept;
    std::optional<std::string> find(ObjcId object) const noexcept;
    void erase(ObjcId object) noexcept;

private:
    struct State;
    std::shared_ptr<State> state_;
};

class FontHookState {
public:
    struct State;

    FontHookState(const RuntimeApi& api, const Config& config, ProxyRegistry& proxies,
                  ObjcClass proxy_class, Logger* logger = nullptr,
                  const LocaleState* locale_state = nullptr) noexcept;

    bool bind_resource(std::string_view replacement_name,
                       std::shared_ptr<const MasterFont> master) noexcept;
    bool bind_dynamic_atlas(std::string_view original_name, std::shared_ptr<const MasterFont> western,
                            std::unique_ptr<DynamicFontAtlas> atlas) noexcept;
    bool prepare(RuntimeBridge& bridge, HookGate& gate) noexcept;
    bool stage(HookTransaction& transaction) noexcept;
    bool release_cached_proxies_after_idle() noexcept;
    void retire_after_rollback() noexcept;
    bool mapping_enabled(std::string_view original_name) const noexcept;
    const FontIdentityRegistry& identities() const noexcept;
    std::optional<DiagnosticObservation> diagnostic_observation() const noexcept;

private:
    std::shared_ptr<State> state_;
};

ObjcId font_data_init_hook(ObjcId self, Selector command, ObjcId name, ObjcId data) noexcept;
void font_data_dealloc_hook(ObjcId self, Selector command) noexcept;
ObjcId font_run_hook(ObjcId self, Selector command, const uint16_t* characters,
                     uint32_t length, float kerning) noexcept;

}

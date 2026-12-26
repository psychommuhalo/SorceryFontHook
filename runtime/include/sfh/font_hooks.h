#pragma once

#include "sfh/atlas_image.h"
#include "sfh/config.h"
#include "sfh/font_proxy.h"
#include "sfh/hook_control.h"
#include "sfh/log.h"
#include "sfh/typography_engine.h"
#include "sfh/runtime_bridge.h"

#include <cstddef>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace sfh {

class DynamicFontAtlas;
struct DynamicFontAtlasOptions;
std::optional<OriginalWesternFont> load_original_western_font(const std::filesystem::path& game_root,
                                                              std::size_t profile) noexcept;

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
    ~FontHookState() noexcept;
    FontHookState(const FontHookState&) = delete;
    FontHookState& operator=(const FontHookState&) = delete;

    bool bind_dynamic_atlas(std::string_view original_name, std::shared_ptr<const MasterFont> western,
                            std::unique_ptr<DynamicFontAtlas> atlas) noexcept;
    bool bind_lazy_dynamic_atlas(std::string_view original_name, DynamicFontAtlasOptions options,
                                 std::filesystem::path game_root) noexcept;
    bool prepare(RuntimeBridge& bridge, HookGate& gate) noexcept;
    bool stage(HookTransaction& transaction) noexcept;
    bool release_cached_proxies_after_idle() noexcept;
    void retire_after_rollback() noexcept;
    bool mapping_enabled(std::string_view original_name) const noexcept;
    const FontIdentityRegistry& identities() const noexcept;

private:
    std::shared_ptr<State> state_;
};

ObjcId font_data_init_hook(ObjcId self, Selector command, ObjcId name, ObjcId data) noexcept;
void font_data_dealloc_hook(ObjcId self, Selector command) noexcept;
ObjcId font_run_hook(ObjcId self, Selector command, const uint16_t* characters,
                     uint32_t length, float kerning) noexcept;

}

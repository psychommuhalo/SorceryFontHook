#pragma once

#include "sfh/typography_engine.h"
#include "sfh/runtime_bridge.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>

namespace sfh {

class DynamicFontAtlas;
class DynamicPageTexture;
struct ProxyRegistryState;

struct DynamicTextureMethods {
    ObjcClass cls{};
    Selector init{};
    Selector name{};
    Selector size{};
};

struct ProxyState {
    ProxyState(std::shared_ptr<const MasterFont> master_value, const Header& header_value,
               const Glyph& missing_value) noexcept;
    ~ProxyState() noexcept;

    ProxyState(const ProxyState&) = delete;
    ProxyState& operator=(const ProxyState&) = delete;

    std::shared_ptr<const MasterFont> master;
    Header header{};
    Glyph missing_glyph{};
    std::unique_ptr<DynamicPageTexture> dynamic_texture;
};

class ProxyRegistry {
public:
    explicit ProxyRegistry(const RuntimeApi& api) noexcept;
    ~ProxyRegistry() noexcept;

    ProxyRegistry(const ProxyRegistry&) = delete;
    ProxyRegistry& operator=(const ProxyRegistry&) = delete;

    bool attach_page(ObjcId proxy, std::shared_ptr<const MasterFont> western, const Header& header,
                     const Glyph& missing, std::shared_ptr<DynamicFontAtlas> atlas, uint16_t page,
                     DynamicTextureMethods methods) noexcept;
    std::shared_ptr<const ProxyState> find(ObjcId proxy) const noexcept;
    void erase(ObjcId proxy) noexcept;

private:
    friend ObjcClass register_proxy_class(RuntimeBridge&, ProxyRegistry&) noexcept;
    RuntimeApi api_;
    std::shared_ptr<ProxyRegistryState> state_;
};

struct ConstructionReport {
    bool complete{};
    size_t glyph_calls{};
};

struct ConstructionContext {
    ObjcId proxy{};
    const RunPlan* plan{};
    size_t glyph_cursor{};
    size_t kerning_cursor{1};
    bool failed{};
    ConstructionContext* previous{};
    const ProxyState* state{};
};

class ConstructionScope {
public:
    ConstructionScope(ObjcId proxy, const RunPlan& plan) noexcept;
    ~ConstructionScope();

    ConstructionScope(const ConstructionScope&) = delete;
    ConstructionScope& operator=(const ConstructionScope&) = delete;
    ConstructionScope(ConstructionScope&& other) noexcept;
    ConstructionScope& operator=(ConstructionScope&&) = delete;

    static std::optional<ConstructionScope> try_enter(ObjcId proxy, const RunPlan& plan) noexcept;
    ConstructionReport finish() noexcept;

private:
    std::shared_ptr<const ProxyState> state_;
    ConstructionContext context_{};
    ConstructionReport report_{};
    bool owns_context_{};
    bool finished_{};
};

ObjcClass register_proxy_class(RuntimeBridge& bridge, ProxyRegistry& registry) noexcept;

const Header* proxy_header(ObjcId self, Selector command) noexcept;
ObjcId proxy_texture(ObjcId self, Selector command) noexcept;
const Glyph* proxy_data_for_glyph(ObjcId self, Selector command, uint8_t glyph) noexcept;
int16_t proxy_kerning(ObjcId self, Selector command, uint8_t left, uint8_t right) noexcept;
uint8_t proxy_glyph_for_char(ObjcId self, Selector command, uint32_t codepoint) noexcept;
uint32_t proxy_char_for_glyph(ObjcId self, Selector command, uint8_t glyph) noexcept;
int proxy_is_word_break(ObjcId self, Selector command, uint8_t token) noexcept;
int proxy_is_line_break(ObjcId self, Selector command, uint8_t token) noexcept;
void proxy_dealloc(ObjcId self, Selector command) noexcept;

}

#include "sfh/font_hooks.h"
#include "sfh/dynamic_font_atlas.h"
#include "sfh/objc_objects.h"
#include "sfh/font_shader.h"

#include <atomic>
#include <bit>
#include <cmath>
#include <cstring>
#include <limits>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace sfh {

namespace {
struct FontNameHash {
    using is_transparent = void;
    std::size_t operator()(std::string_view name) const noexcept {
        return std::hash<std::string_view>{}(name);
    }
};
}

struct FontIdentityRegistry::State {
    using Table = std::unordered_map<ObjcId, std::string>;
    std::mutex mutex;
    mutable HookGate readers;
    Table initial;
    std::unique_ptr<Table> owner;
    std::atomic<const Table*> table{&initial};

    void publish(std::unique_ptr<Table> next) noexcept {
        table.store(next.get(), std::memory_order_release);
        readers.wait_idle(INFINITE);
        owner = std::move(next);
    }
};

struct FontHookState::State {
    struct ProxyCache {
        std::mutex mutex;
        std::atomic<ObjcId> proxy{};
    };

    struct Resource {
        explicit Resource(std::shared_ptr<const MasterFont> value, const Glyph& fallback) noexcept
            : master(std::move(value)), missing(fallback) {}

        std::shared_ptr<const MasterFont> master;
        Glyph missing{};
        ProxyCache proxy_cache;
        std::atomic<bool> enabled{true};
    };

    struct DynamicResource {
        DynamicResource(std::shared_ptr<const MasterFont> master,
                        std::unique_ptr<DynamicFontAtlas> value)
            : western(std::move(master)), atlas(std::move(value)),
              pages(std::make_unique<std::atomic<ObjcId>[]>(atlas->page_limit())) {}

        std::shared_ptr<const MasterFont> western;
        std::shared_ptr<DynamicFontAtlas> atlas;
        std::mutex mutex;
        std::unique_ptr<std::atomic<ObjcId>[]> pages;
    };

    State(const RuntimeApi& api_value, const Config& config_value, ProxyRegistry& proxies_value,
          ObjcClass proxy_class_value, Logger* logger_value,
          const LocaleState* locale_state_value)
        : api(api_value), config(config_value), proxies(&proxies_value),
          proxy_class(proxy_class_value), logger(logger_value), locale_state(locale_state_value) {
        mappings.reserve(config.mappings().size());
        for (const auto& mapping : config.mappings()) {
            mappings.emplace(mapping.original_name, &mapping);
        }
        if (const auto& diagnostic = config.diagnostic_replacement();
            diagnostic && diagnostic->phrase.empty()) {
            pending_diagnostic.store(diagnostic->codepoint, std::memory_order_relaxed);
        }
    }

    void disable(std::string_view replacement_name) noexcept {
        const auto found = resources.find(replacement_name);
        if (found != resources.end()) found->second.enabled.store(false, std::memory_order_relaxed);
    }

    RuntimeApi api;
    ObjcObjects objects{api, ObjcObjects::Lookup::cached};
    Config config;
    std::unordered_map<std::string_view, const FontMapping*, FontNameHash, std::equal_to<>> mappings;
    ProxyRegistry* proxies{};
    ObjcClass proxy_class{};
    Logger* logger{};
    const LocaleState* locale_state{};
    ObjcClass font_data_class{};
    ObjcClass run_class{};
    ObjcIvar font_data_ivar{};
    ObjcIvar font_name_ivar{};
    Selector texture_selector{};
    Selector point_size_selector{};
    Selector dealloc_selector{};
    Selector markup_bold_selector{};
    Selector markup_bold_italic_selector{};
    ObjcMethod init_method{};
    ObjcMethod run_method{};
    ObjcMethod shader_method{};
    Selector page_proxy_init_selector{};
    Imp page_proxy_init{};
    DynamicTextureMethods texture_methods;
    ObjcMethod marker_style_method{};
    ObjcMethod font_factory_method{};
    ObjcMethod markup_italic_method{};
    Imp inherited_dealloc{};
    OriginalImpSlot init_original;
    OriginalImpSlot run_original;
    OriginalImpSlot shader_original;
    OriginalImpSlot marker_style_original;
    OriginalImpSlot font_factory_original;
    OriginalImpSlot markup_italic_original;
    HookGate* gate{};
    bool prepared{};
    bool stage_started{};
    bool dealloc_callback_published{};
    bool retired{};
    FontIdentityRegistry identities;
    std::atomic<std::uint32_t> pending_diagnostic{};
    mutable std::mutex diagnostic_mutex;
    std::optional<DiagnosticObservation> diagnostic_observation;
    std::unordered_map<std::string, Resource, FontNameHash, std::equal_to<>> resources;
    std::unordered_map<std::string, DynamicResource, FontNameHash, std::equal_to<>> dynamic_resources;
    mutable std::mutex missing_glyph_mutex;
    std::unordered_map<std::string, std::unordered_set<uint32_t>> missing_glyph_warnings;
};

namespace {

using FontDataInitFn = ObjcId (*)(ObjcId, Selector, ObjcId, ObjcId);
using DeallocFn = void (*)(ObjcId, Selector);
using RunFn = ObjcId (*)(ObjcId, Selector, const uint16_t*, uint32_t, float);
using TextureFn = ObjcId (*)(ObjcId, Selector);
using PointSizeFn = float (*)(ObjcId, Selector);

HookStateSlot<FontHookState::State> hook_state;
std::atomic<Imp> font_data_dealloc_delegate;
std::mutex hook_install_mutex;
thread_local bool run_hook_active{};
thread_local bool marker_font_active{};

template <typename Function>
Function typed_imp(Imp implementation) noexcept {
    static_assert(sizeof(Function) == sizeof(Imp));
    return std::bit_cast<Function>(implementation);
}

template <typename Function>
Imp callback_imp(Function callback) noexcept {
    static_assert(sizeof(Function) == sizeof(Imp));
    return std::bit_cast<Imp>(callback);
}

struct ReentrancyGuard {
    explicit ReentrancyGuard(bool& value) noexcept : slot(value), previous(value) { slot = true; }
    ~ReentrancyGuard() { slot = previous; }
    bool& slot;
    bool previous;
};

void marker_style_hook(ObjcId self, Selector command) noexcept {
    const auto state = hook_state.acquire();
    if (!state || !state->gate) return;
    auto call = state->gate->enter();
    const auto original = state->marker_style_original.wait();
    if (!original) return;
    try {
        if (call.extension_enabled() &&
            (!state->locale_state || state->locale_state->mode() != LocaleMode::en)) {
            ReentrancyGuard marker_scope{marker_font_active};
            typed_imp<DeallocFn>(original)(self, command);
        } else {
            typed_imp<DeallocFn>(original)(self, command);
        }
    } catch (...) {
    }
}

ObjcId marker_font_factory_hook(ObjcId self, Selector command, ObjcId name,
                                float size) noexcept {
    const auto state = hook_state.acquire();
    if (!state || !state->gate) return nullptr;
    auto call = state->gate->enter();
    const auto original = state->font_factory_original.wait();
    if (!original) return nullptr;
    // Scale the font when the marker creates it, so its measured layout and
    // rendered glyphs agree. Every restyle starts from the game's base size.
    if (call.extension_enabled() && marker_font_active && std::isfinite(size) && size > 0) {
        const auto scaled = size * state->config.map_label_scale();
        if (std::isfinite(scaled)) size = scaled;
    }
    using FactoryFn = ObjcId (*)(ObjcId, Selector, ObjcId, float);
    try {
        return typed_imp<FactoryFn>(original)(self, command, name, size);
    } catch (...) {
        return nullptr;
    }
}

ObjcId markup_italic_hook(ObjcId self, Selector command) noexcept {
    const auto state = hook_state.acquire();
    if (!state || !state->gate) return nullptr;
    auto call = state->gate->enter();
    const auto original = state->markup_italic_original.wait();
    if (!original) return nullptr;
    using FontGetterFn = ObjcId (*)(ObjcId, Selector);
    ObjcId italic_font{};
    try {
        italic_font = typed_imp<FontGetterFn>(original)(self, command);
        if (!call.extension_enabled() ||
            (state->locale_state && state->locale_state->mode() == LocaleMode::en) ||
            !italic_font) return italic_font;

        const auto& objects = state->objects;
        const auto* name = state->font_name_ivar ? objects.utf8_string(
            state->api.object_getIvar(italic_font, state->font_name_ivar)) : nullptr;
        constexpr auto body_italic_name = "Baskerville-Italic";
        const bool is_body_italic = name && *name ? std::strcmp(name, body_italic_name) == 0 :
            state->identities.read(state->api.object_getIvar(italic_font, state->font_data_ivar)).name ==
                body_italic_name;
        if (!is_body_italic) return italic_font;

        for (const auto selector : {state->markup_bold_italic_selector, state->markup_bold_selector}) {
            if (!selector) continue;
            if (const auto getter = state->api.objc_msg_lookup(self, selector)) {
                if (const auto font = typed_imp<FontGetterFn>(getter)(self, selector)) return font;
            }
        }
    } catch (...) {
    }
    return italic_font;
}

bool contains_non_ascii(const uint16_t* characters, uint32_t length) noexcept {
    if (!characters) return false;
    for (uint32_t index = 0; index < length; ++index) {
        if (characters[index] > 0x7Fu) return true;
    }
    return false;
}

const char* route_failure_reason(PlanError error) noexcept {
    switch (error) {
    case PlanError::missing_glyph: return "route_missing_glyph";
    case PlanError::surrogate: return "route_surrogate";
    case PlanError::too_long: return "route_too_long";
    case PlanError::allocation_failure: return "route_allocation_failure";
    case PlanError::none: break;
    }
    return "route_unknown";
}

bool first_missing_glyph_warning(FontHookState::State& state,
                                 const std::string& replacement_name, uint32_t codepoint) {
    std::lock_guard lock{state.missing_glyph_mutex};
    return state.missing_glyph_warnings[replacement_name].insert(codepoint).second;
}

void log_run_delegate(Logger* logger, std::string_view original,
                      std::string_view replacement, const char* reason,
                      const uint16_t* characters, uint32_t length,
                      ObjcId font_data, ObjcClass font_data_class,
                      float point_size, uint32_t failure_codepoint) noexcept {
    if (!logger || !reason) return;
    try {
        logger->write(
            LogSeverity::warning,
            "font run original=%.*s replacement=%.*s outcome=delegate reason=%s "
            "length=%lu first=U+%04X font_data=%p font_data_class=%p point_size=%.3f "
            "failure=U+%04X",
            static_cast<int>(original.size()), original.data(),
            static_cast<int>(replacement.size()), replacement.data(), reason,
            static_cast<unsigned long>(length),
            static_cast<unsigned>(characters && length ? characters[0] : 0),
            font_data, font_data_class, static_cast<double>(point_size),
            static_cast<unsigned>(failure_codepoint));
    } catch (...) {
    }
}

ObjcId font_shader_init_hook(ObjcId self, Selector command, const char* vertex,
                            const char* fragment, int mask) noexcept {
    using ProgramFn = ObjcId (*)(ObjcId, Selector, const char*, const char*, int);
    const auto state = hook_state.acquire();
    if (!state || !state->gate) return nullptr;
    const auto original = state->shader_original.wait();
    if (!original) return nullptr;
    auto call = state->gate->enter();
    if (call.extension_enabled() && vertex && fragment) {
        if (const auto selected = distance_font_shader(vertex, fragment)) {
            vertex = selected->vertex;
            fragment = selected->fragment;
            if (state->logger) state->logger->write(LogSeverity::info,
                "font shader outcome=distance_field mask=%d", mask);
        }
    }
    try { return typed_imp<ProgramFn>(original)(self, command, vertex, fragment, mask); }
    catch (...) { return nullptr; }
}

ObjcId make_proxy_carrier(const FontHookState::State& state, const std::string& name,
                          const MasterFont& master, const Glyph& missing,
                          const char*& failure) noexcept {
    const auto carrier = make_carrier_font(master, missing);
    const auto proxy_name = state.objects.string_with_utf8(name.c_str());
    const auto proxy_data = state.objects.data_with_bytes(carrier);
    if (!proxy_name || !proxy_data) {
        failure = "proxy_inputs_failed";
        return nullptr;
    }
    const auto allocated = state.objects.alloc(state.proxy_class);
    if (!allocated) {
        failure = "proxy_inputs_failed";
        return nullptr;
    }
    const auto proxy = state.objects.init_font_data(allocated, proxy_name, proxy_data);
    if (!proxy) failure = "proxy_init_failed";
    return proxy;
}

ObjcId dynamic_page_proxy(FontHookState::State& state,
                          FontHookState::State::DynamicResource& resource, uint16_t index) {
    auto& page = resource.pages[index];
    if (const auto proxy = page.load(std::memory_order_acquire)) return proxy;

    const std::lock_guard lock{resource.mutex};
    if (const auto proxy = page.load(std::memory_order_relaxed)) return proxy;
    const auto& objects = state.objects;
    const auto missing = resource.atlas->resolve(resource.western->missing_glyph()->codepoint);
    if (!missing) return nullptr;

    // The proxy answers the font selectors from its own state. AP_Font_Data's
    // data initializer would eagerly look up a game texture on this thread.
    const auto allocated = objects.alloc(state.proxy_class);
    if (!allocated) return nullptr;
    const auto proxy = typed_imp<TextureFn>(state.page_proxy_init)(allocated, state.page_proxy_init_selector);
    if (!proxy) return nullptr;
    if (!state.proxies->attach_page(proxy, resource.western, resource.atlas->header(), missing->glyph,
                                    resource.atlas, index, state.texture_methods)) {
        objects.release(proxy);
        return nullptr;
    }
    page.store(proxy, std::memory_order_release);
    return proxy;
}

constexpr auto synthetic_glyph_index = (std::numeric_limits<uint32_t>::max)();

bool is_han(char16_t ch) noexcept {
    return (ch >= u'\u3400' && ch <= u'\u4DBF') ||
        (ch >= u'\u4E00' && ch <= u'\u9FFF') || (ch >= u'\uF900' && ch <= u'\uFAFF');
}

bool is_opening_punctuation(char16_t ch) noexcept {
    return std::u16string_view{u"([{（［｛〈《「『【〔〖〘〚‘“"}.find(ch) != std::u16string_view::npos;
}

bool is_closing_punctuation(char16_t ch) noexcept {
    return std::u16string_view{u")]},.!?;:%）］｝〉》」』】〕〗〙〛’”，．。！？；：、％…—"}.find(ch) !=
        std::u16string_view::npos;
}

bool is_alphanumeric(char16_t ch) noexcept {
    return (ch >= u'A' && ch <= u'Z') || (ch >= u'a' && ch <= u'z') ||
        (ch >= u'0' && ch <= u'9') || (ch >= u'Ａ' && ch <= u'Ｚ') ||
        (ch >= u'ａ' && ch <= u'ｚ') || (ch >= u'０' && ch <= u'９');
}

bool needs_invisible_break(char16_t left, char16_t right) noexcept {
    if (is_han(left)) return is_han(right) || is_alphanumeric(right) || is_opening_punctuation(right);
    if (is_han(right)) return is_alphanumeric(left) || is_closing_punctuation(left);
    return (left > 0x7F || right > 0x7F) && is_closing_punctuation(left) && is_opening_punctuation(right);
}

bool build_dynamic_run_plan_into(const MasterFont& western, std::span<const uint16_t> input,
                                 RunPlan& plan) {
    plan.positions.clear();
    plan.tokens.clear();
    if (input.empty() || input.size() > 16383) return false;
    plan.positions.reserve(input.size() * 2 - 1);
    plan.tokens.reserve(input.size() * 2 - 1);
    const auto* space = western.glyph_for(u' ');
    size_t space_run_end = 0;
    bool protect_space_run = false;

    // Keep the static planner's break rules while allowing atlas-only codepoints.
    for (size_t i = 0; i < input.size(); ++i) {
        const auto ch = static_cast<char16_t>(input[i]);
        if (ch >= 0xD800 && ch <= 0xDFFF) return false;
        auto token = classify_break(ch);
        if (token == BreakToken::both) {
            if (!space) return false;
            if (ch == u'\r' && i + 1 < input.size() && input[i + 1] == u'\n') {
                token = BreakToken::ordinary;
            }
            Glyph glyph{ch};
            glyph.x_advance = space->x_advance;
            glyph.tail = space->tail;
            plan.positions.push_back({ch, synthetic_glyph_index, glyph});
            plan.tokens.push_back(static_cast<uint8_t>(token));
            continue;
        }

        if (i > 0 && needs_invisible_break(input[i - 1], ch)) {
            constexpr uint32_t invisible_break = 0x200B;
            plan.positions.push_back({invisible_break, synthetic_glyph_index, Glyph{invisible_break}});
            plan.tokens.push_back(static_cast<uint8_t>(BreakToken::word));
        }
        if (!plan.positions.empty()) {
            auto& previous = plan.positions.back();
            if (previous.glyph_index != synthetic_glyph_index) {
                if (const auto* ligature = western.ligature_for(previous.codepoint, ch)) {
                    const auto target = western.index_for(ligature->result);
                    if (!target) return false;
                    previous = {ligature->result, *target, western.glyphs()[*target]};
                    continue;
                }
            }
        }
        const auto glyph_index = western.index_for(ch);
        plan.positions.push_back({ch, glyph_index.value_or(synthetic_glyph_index - 1), Glyph{ch}});
        if (token == BreakToken::word) {
            if (i >= space_run_end) {
                space_run_end = i + 1;
                while (space_run_end < input.size() && classify_break(input[space_run_end]) == BreakToken::word) {
                    ++space_run_end;
                }
                protect_space_run = (i > 0 && is_opening_punctuation(input[i - 1])) ||
                    (space_run_end < input.size() && is_closing_punctuation(input[space_run_end]));
            }
            if (protect_space_run) token = BreakToken::ordinary;
        }
        plan.tokens.push_back(static_cast<uint8_t>(token));
    }
    return true;
}

struct RecentDynamicRun {
    std::weak_ptr<DynamicFontAtlas> atlas;
    std::vector<uint16_t> characters;
    RunPlan plan;
    uint16_t page{};
};

std::optional<uint16_t> resolve_dynamic_run(FontHookState::State::DynamicResource& resource,
                                            std::span<const uint16_t> input, RunPlan& plan) {
    if (!build_dynamic_run_plan_into(*resource.western, input, plan)) return std::nullopt;

    thread_local std::vector<uint32_t> codepoints;
    thread_local std::vector<DynamicAtlasGlyph> selected;
    codepoints.clear();
    codepoints.reserve(plan.positions.size());
    for (const auto& position : plan.positions) {
        if (position.glyph_index != synthetic_glyph_index) codepoints.push_back(position.codepoint);
    }
    if (codepoints.empty()) return std::nullopt;
    selected.resize(codepoints.size());
    const auto page = resource.atlas->resolve_run(codepoints, selected);
    if (!page) return std::nullopt;

    size_t i = 0;
    for (auto& position : plan.positions) {
        if (position.glyph_index != synthetic_glyph_index) position.glyph = selected[i++].glyph;
    }
    return page;
}

ObjcId construct_run(const FontHookState::State& state, ObjcId proxy, const RunPlan& plan,
                     float point_size, float kerning, bool temporary_proxy,
                     const char*& failure) noexcept {
    const auto& objects = state.objects;
    auto scope = ConstructionScope::try_enter(proxy, plan);
    if (!scope) {
        if (temporary_proxy) objects.release(proxy);
        failure = "construction_scope_failed";
        return nullptr;
    }
    const auto allocated = objects.alloc(state.run_class);
    const auto run = allocated ? objects.init_font_run(allocated, proxy, point_size, kerning,
                                                       plan.tokens) : nullptr;
    const auto report = scope->finish();
    const auto proxy_released = !temporary_proxy || objects.release(proxy);
    if (!proxy_released || !run || !report.complete || report.glyph_calls != plan.positions.size()) {
        if (run) objects.release(run);
        failure = !run ? "run_construction_failed" :
            !report.complete ? "construction_incomplete" :
            report.glyph_calls != plan.positions.size() ? "glyph_count_mismatch" : "proxy_release_failed";
        return nullptr;
    }
    if (const auto result = objects.autorelease(run)) return result;
    objects.release(run);
    failure = "autorelease_failed";
    return nullptr;
}

}

template<typename CodeUnit>
bool needs_replacement(std::span<const CodeUnit> input) noexcept {
    for (const auto code_unit : input) {
        // Native Western runs must retain their original face and shaping even
        // when they contain accented letters, smart quotes or ligatures.
        const bool western = code_unit <= char16_t{0x024F} ||
            (code_unit >= char16_t{0x1E00} && code_unit <= char16_t{0x1EFF}) ||
            (code_unit >= char16_t{0x2000} && code_unit <= char16_t{0x206F}) ||
            (code_unit >= char16_t{0x20A0} && code_unit <= char16_t{0x20CF}) ||
            (code_unit >= char16_t{0xFB00} && code_unit <= char16_t{0xFB06});
        if (!western) return true;
    }
    return false;
}

RouteDecision decide_route(const MasterFont* master, bool enabled,
                           std::span<const char16_t> input) noexcept {
    if (!enabled || !master || !needs_replacement(input)) return {};

    auto planned = build_run_plan(*master, input);
    if (!planned.ok()) return {Route::original, {}, planned.error};
    return {Route::external, std::move(*planned.plan), PlanError::none};
}

CarrierFont make_carrier_font(const MasterFont& master, const Glyph& missing) noexcept {
    CarrierFont carrier{};
    DiskHeader header{};
    DiskGlyph glyph{};
    std::memcpy(&header, &master.header(), sizeof(header));
    std::memcpy(&glyph, &missing, sizeof(glyph));
    header.glyph_count = 1;
    header.ligature_count = 0;
    header.kerning_count = 0;
    std::memcpy(carrier.data(), &header, sizeof(header));
    std::memcpy(carrier.data() + sizeof(header), &glyph, sizeof(glyph));
    return carrier;
}

FontIdentityRegistry::FontIdentityRegistry() noexcept {
    try {
        state_ = std::make_shared<State>();
    } catch (...) {
    }
}

bool FontIdentityRegistry::record(ObjcId object, std::string_view name) noexcept {
    if (!state_ || !object || name.empty()) return false;
    try {
        std::lock_guard lock{state_->mutex};
        const auto& current = *state_->table.load(std::memory_order_relaxed);
        const auto found = current.find(object);
        if (found != current.end() && found->second == name) return true;
        auto next = std::make_unique<State::Table>(current);
        next->insert_or_assign(object, name);
        state_->publish(std::move(next));
        return true;
    } catch (...) {
        return false;
    }
}

FontIdentityRegistry::Read FontIdentityRegistry::read(ObjcId object) const noexcept {
    if (!state_ || !object) return {};
    Read result{state_->readers.enter(), {}};
    const auto* table = state_->table.load(std::memory_order_acquire);
    const auto found = table->find(object);
    if (found != table->end()) result.name = found->second;
    return result;
}

std::optional<std::string> FontIdentityRegistry::find(ObjcId object) const noexcept {
    try {
        const auto found = read(object);
        if (!found.name.empty()) return std::string{found.name};
    } catch (...) {
    }
    return std::nullopt;
}

void FontIdentityRegistry::erase(ObjcId object) noexcept {
    if (!state_ || !object) return;
    try {
        std::lock_guard lock{state_->mutex};
        const auto& current = *state_->table.load(std::memory_order_relaxed);
        if (!current.contains(object)) return;
        auto next = std::make_unique<State::Table>(current);
        next->erase(object);
        state_->publish(std::move(next));
    } catch (...) {
    }
}

FontHookState::FontHookState(const RuntimeApi& api, const Config& config, ProxyRegistry& proxies,
                             ObjcClass proxy_class, Logger* logger,
                             const LocaleState* locale_state) noexcept {
    try {
        state_ = std::make_shared<State>(api, config, proxies, proxy_class, logger, locale_state);
    } catch (...) {
    }
}

bool FontHookState::bind_resource(std::string_view replacement_name,
                                  std::shared_ptr<const MasterFont> master) noexcept {
    if (!state_ || replacement_name.empty() || !master) return false;
    try {
        const auto* missing = master->missing_glyph();
        if (!missing) return false;
        std::lock_guard lock{hook_install_mutex};
        if (state_->prepared || state_->retired) return false;
        return state_->resources.try_emplace(std::string{replacement_name},
                                            std::move(master), *missing).second;
    } catch (...) {
        return false;
    }
}

bool FontHookState::bind_dynamic_atlas(std::string_view original_name,
                                       std::shared_ptr<const MasterFont> western,
                                       std::unique_ptr<DynamicFontAtlas> atlas) noexcept {
    if (!state_ || !western || !western->missing_glyph() || !atlas) return false;
    try {
        std::lock_guard lock{hook_install_mutex};
        if (state_->prepared || state_->retired || !state_->mappings.contains(original_name)) return false;
        return state_->dynamic_resources.try_emplace(std::string{original_name},
            std::move(western), std::move(atlas)).second;
    } catch (...) {
        return false;
    }
}

bool FontHookState::prepare(RuntimeBridge& bridge, HookGate& gate) noexcept {
    if (!state_) return false;
    try {
        std::lock_guard install_lock{hook_install_mutex};
        if (state_->prepared || state_->stage_started || state_->retired) return false;
        const auto& api = state_->api;
        if (!state_->proxy_class || !api.objc_getClass || !api.sel_registerName ||
            !api.class_getInstanceMethod || !api.class_getInstanceVariable ||
            !api.method_getImplementation || !api.method_getTypeEncoding ||
            !api.method_setImplementation || !api.object_getClass || !api.object_getIvar ||
            !api.objc_msg_lookup || !api.objc_msg_lookup_super || !api.class_addMethod) {
            return false;
        }

        const auto font_data_class = api.objc_getClass("AP_Font_Data");
        const auto font_class = api.objc_getClass("UIFont");
        const auto run_class = api.objc_getClass("AP_Font_Run");
        const auto string_class = api.objc_getClass("NSString");
        const auto init_selector = bridge.selector("initWithName:data:");
        const auto dealloc_selector = bridge.selector("dealloc");
        const auto run_selector = bridge.selector("runForChars:size:kerning:");
        const auto run_init_selector = bridge.selector(
            "initWithData:pointSize:kerning:glyphs:length:");
        const auto string_selector = bridge.selector("stringWithUTF8String:");
        const auto data_selector = bridge.selector("dataWithBytes:length:");
        const auto alloc_selector = bridge.selector("alloc");
        const auto autorelease_selector = bridge.selector("autorelease");
        const auto release_selector = bridge.selector("release");
        const auto utf8_selector = bridge.selector("UTF8String");
        const auto texture_selector = bridge.selector("texture");
        const auto point_size_selector = bridge.selector("pointSize");
        const auto init_method = font_data_class
            ? api.class_getInstanceMethod(font_data_class, init_selector) : nullptr;
        const auto dealloc_method = font_data_class
            ? api.class_getInstanceMethod(font_data_class, dealloc_selector) : nullptr;
        const auto inherited_dealloc = dealloc_method
            ? api.method_getImplementation(dealloc_method) : nullptr;
        const auto run_method = font_class
            ? api.class_getInstanceMethod(font_class, run_selector) : nullptr;
        const auto point_size_method = font_class
            ? api.class_getInstanceMethod(font_class, point_size_selector) : nullptr;
        const auto run_init_method = run_class
            ? api.class_getInstanceMethod(run_class, run_init_selector) : nullptr;
        const auto string_method = bridge.class_method("NSString", string_selector);
        const auto data_method = bridge.class_method("NSData", data_selector);
        const auto run_alloc_method = bridge.class_method("AP_Font_Run", alloc_selector);
        const auto proxy_meta = api.object_getClass(reinterpret_cast<ObjcId>(state_->proxy_class));
        const auto proxy_alloc_method = proxy_meta
            ? api.class_getInstanceMethod(proxy_meta, alloc_selector) : nullptr;
        const auto autorelease_method = run_class
            ? api.class_getInstanceMethod(run_class, autorelease_selector) : nullptr;
        const auto run_release_method = run_class
            ? api.class_getInstanceMethod(run_class, release_selector) : nullptr;
        const auto proxy_release_method = state_->proxy_class
            ? api.class_getInstanceMethod(state_->proxy_class, release_selector) : nullptr;
        const auto utf8_method = string_class
            ? api.class_getInstanceMethod(string_class, utf8_selector) : nullptr;
        const auto texture_method = font_data_class
            ? api.class_getInstanceMethod(font_data_class, texture_selector) : nullptr;
        const auto ivar = font_class
            ? api.class_getInstanceVariable(font_class, "_fontData") : nullptr;
        const auto name_ivar = font_class
            ? api.class_getInstanceVariable(font_class, "_fontName") : nullptr;
        if (!font_data_class || !font_class || !run_class || !string_class || !init_method || !dealloc_method ||
            !run_method || !point_size_method || !run_init_method || !string_method || !data_method ||
            !run_alloc_method || !proxy_alloc_method || !autorelease_method ||
            !run_release_method || !proxy_release_method || !utf8_method || !texture_method ||
            !ivar ||
            !encoding_equals(api.method_getTypeEncoding(init_method), "@16@0:4@8@12") ||
            !encoding_equals(api.method_getTypeEncoding(dealloc_method), "v8@0:4") ||
            !encoding_equals(api.method_getTypeEncoding(run_method), "@20@0:4^S8I12f16") ||
            !encoding_equals(api.method_getTypeEncoding(point_size_method), "f8@0:4") ||
            !encoding_equals(api.method_getTypeEncoding(run_init_method),
                             "@28@0:4@8f12f16*20I24") ||
            !encoding_equals(api.method_getTypeEncoding(string_method), "@12@0:4r*8") ||
            !encoding_equals(api.method_getTypeEncoding(data_method), "@16@0:4r^v8I12") ||
            !encoding_equals(api.method_getTypeEncoding(run_alloc_method), "@8@0:4") ||
            !encoding_equals(api.method_getTypeEncoding(proxy_alloc_method), "@8@0:4") ||
            !encoding_equals(api.method_getTypeEncoding(autorelease_method), "@8@0:4") ||
            !encoding_equals(api.method_getTypeEncoding(run_release_method), "Vv8@0:4") ||
            !encoding_equals(api.method_getTypeEncoding(proxy_release_method), "Vv8@0:4") ||
            !encoding_equals(api.method_getTypeEncoding(utf8_method), "r*8@0:4") ||
            !encoding_equals(api.method_getTypeEncoding(texture_method), "@8@0:4") ||
            !inherited_dealloc ||
            inherited_dealloc == callback_imp(&font_data_dealloc_hook)) {
            return false;
        }

        state_->font_data_class = font_data_class;
        state_->run_class = run_class;
        state_->font_data_ivar = ivar;
        state_->font_name_ivar = name_ivar;
        state_->texture_selector = texture_selector;
        state_->point_size_selector = point_size_selector;
        state_->dealloc_selector = dealloc_selector;
        state_->init_method = init_method;
        state_->run_method = run_method;
        state_->inherited_dealloc = inherited_dealloc;
        const auto body_italic_style = state_->config.body_italic_style();
        if (const auto markup_class = body_italic_style == BodyItalicStyle::italic
                ? nullptr : api.objc_getClass("INKMarkupFontSet")) {
            const auto italic_selector = bridge.selector("italic");
            const auto italic = italic_selector
                ? api.class_getInstanceMethod(markup_class, italic_selector) : nullptr;
            if (italic && encoding_equals(api.method_getTypeEncoding(italic), "@8@0:4")) {
                const auto font_getter = [&](const char* name) -> Selector {
                    const auto selector = bridge.selector(name);
                    const auto method = selector
                        ? api.class_getInstanceMethod(markup_class, selector) : nullptr;
                    return method && encoding_equals(api.method_getTypeEncoding(method), "@8@0:4")
                        ? selector : nullptr;
                };
                state_->markup_bold_selector = font_getter("bold");
                if (body_italic_style == BodyItalicStyle::bold_italic) {
                    state_->markup_bold_italic_selector = font_getter("boldItalic");
                }
                if (state_->markup_bold_selector || state_->markup_bold_italic_selector) {
                    state_->markup_italic_method = italic;
                }
            }
        }
        if (state_->config.map_label_scale() != 1.0f) {
            const auto style = bridge.instance_method("MapMarkerView", bridge.selector("restyleIfNeeded"));
            const auto factory = bridge.class_method("UIFont", bridge.selector("fontWithName:size:"));
            if (!style || !factory ||
                !encoding_equals(api.method_getTypeEncoding(style), "v8@0:4") ||
                !encoding_equals(api.method_getTypeEncoding(factory), "@16@0:4@8f12")) return false;
            state_->marker_style_method = style;
            state_->font_factory_method = factory;
        }
        bool static_shader = false;
        for (const auto& [name, resource] : state_->resources) {
            (void)name;
            static_shader |= resource.master->distance_field();
        }
        if (!state_->dynamic_resources.empty()) {
            auto& state = *state_;
            const auto texture_class = api.objc_getClass("AP_GLTexture");
            const auto init = bridge.selector("initWithName:target:");
            const auto name = bridge.selector("name");
            const auto size = bridge.selector("fixWidth:height:");
            const auto proxy_init = bridge.selector("init");
            const auto object_init = bridge.instance_method("NSObject", proxy_init);
            const auto valid = [&](Selector sel, std::string_view encoding) {
                const auto method = sel ? api.class_getInstanceMethod(texture_class, sel) : nullptr;
                return method && encoding_equals(api.method_getTypeEncoding(method), encoding);
            };
            if (texture_class && valid(init, "@16@0:4@8I12") &&
                valid(name, "I8@0:4") && valid(size, "v16@0:4i8i12") &&
                object_init && encoding_equals(api.method_getTypeEncoding(object_init), "@8@0:4")) {
                state.page_proxy_init = api.method_getImplementation(object_init);
                state.page_proxy_init_selector = proxy_init;
                state.texture_methods = {texture_class, init, name, size};
            }
        }
        if (static_shader || state_->page_proxy_init) {
            const auto selector = bridge.selector("initWithVertex:fragment:mask:");
            const auto method = bridge.instance_method("AP_GLProgram", selector);
            if (method && encoding_equals(api.method_getTypeEncoding(method), "@20@0:4r*8r*12i16")) {
                state_->shader_method = method;
            } else {
                if (static_shader) return false;
                state_->page_proxy_init = nullptr;
            }
        }
        state_->gate = &gate;
        gate.disable();

        if (!hook_state.install(state_)) {
            return false;
        }
        state_->prepared = true;
        return true;
    } catch (...) {
        hook_state.clear(state_.get());
        return false;
    }
}

bool FontHookState::stage(HookTransaction& transaction) noexcept {
    if (!state_) return false;
    try {
        std::lock_guard install_lock{hook_install_mutex};
        if (!state_->prepared || state_->stage_started || state_->retired) return false;
        state_->stage_started = true;
        Imp expected{};
        if (!font_data_dealloc_delegate.compare_exchange_strong(
                expected, state_->inherited_dealloc,
                std::memory_order_release, std::memory_order_acquire) &&
            expected != state_->inherited_dealloc) {
            state_->stage_started = false;
            return false;
        }
        if (!state_->api.class_addMethod(state_->font_data_class, state_->dealloc_selector,
                                         callback_imp(&font_data_dealloc_hook), "v8@0:4")) {
            // class_addMethod failed before publishing our trampoline.  Leave
            // the prepared state retryable; retire_after_rollback() will clear
            // the global slots when this failed attempt is abandoned.
            state_->stage_started = false;
            return false;
        }
        state_->dealloc_callback_published = true;
        if (state_->shader_method && !transaction.stage(state_->shader_method,
                "@20@0:4r*8r*12i16", callback_imp(&font_shader_init_hook),
                state_->shader_original)) return false;
        if (state_->marker_style_method &&
            (!transaction.stage(state_->font_factory_method, "@16@0:4@8f12",
                                callback_imp(&marker_font_factory_hook), state_->font_factory_original) ||
             !transaction.stage(state_->marker_style_method, "v8@0:4",
                                callback_imp(&marker_style_hook), state_->marker_style_original))) return false;
        if (state_->markup_italic_method && !transaction.stage(state_->markup_italic_method,
                "@8@0:4", callback_imp(&markup_italic_hook), state_->markup_italic_original)) return false;
        return transaction.stage(state_->init_method, "@16@0:4@8@12",
                                 callback_imp(&font_data_init_hook), state_->init_original) &&
            transaction.stage(state_->run_method, "@20@0:4^S8I12f16",
                              callback_imp(&font_run_hook), state_->run_original);
    } catch (...) {
        return false;
    }
}

RouteDecision decide_route(const MasterFont* master, bool enabled,
                           std::span<const char16_t> input,
                           const LocaleState* locale_state) noexcept {
    if (locale_state && locale_state->mode() == LocaleMode::en) return {};
    return decide_route(master, enabled, input);
}

bool FontHookState::release_cached_proxies_after_idle() noexcept {
    if (!state_) return true;
    try {
        const ObjcObjects objects(state_->api);
        bool released = true;
        for (auto& [name, resource] : state_->resources) {
            (void)name;
            auto& cache = resource.proxy_cache;
            std::lock_guard lock{cache.mutex};
            const auto proxy = cache.proxy.load(std::memory_order_relaxed);
            if (!proxy) continue;
            if (objects.release(proxy)) {
                cache.proxy.store(nullptr, std::memory_order_release);
            } else {
                released = false;
            }
        }
        for (auto& [name, resource] : state_->dynamic_resources) {
            (void)name;
            std::lock_guard lock{resource.mutex};
            if (!resource.atlas) continue;
            bool pages_released = true;
            for (uint16_t i = 0; i < resource.atlas->page_limit(); ++i) {
                auto& page = resource.pages[i];
                const auto proxy = page.load(std::memory_order_relaxed);
                if (!proxy) continue;
                if (objects.release(proxy)) {
                    page.store(nullptr, std::memory_order_relaxed);
                } else {
                    pages_released = false;
                }
            }
            // Surviving runs keep their atlas through their page proxy.
            if (pages_released) resource.atlas.reset();
            released &= pages_released;
        }
        return released;
    } catch (...) {
        return false;
    }
}

void FontHookState::retire_after_rollback() noexcept {
    if (!state_) return;
    try {
        std::lock_guard install_lock{hook_install_mutex};
        if (!state_->prepared || state_->retired) return;
        if (state_->gate) state_->gate->disable();
        state_->retired = true;
        state_->prepared = false;
        if (state_->dealloc_callback_published) return;
        if (hook_state.clear(state_.get())) {
            Imp expected = state_->inherited_dealloc;
            font_data_dealloc_delegate.compare_exchange_strong(
                expected, nullptr, std::memory_order_acq_rel, std::memory_order_acquire);
        }
    } catch (...) {
    }
}

bool FontHookState::mapping_enabled(std::string_view original_name) const noexcept {
    if (!state_) return false;
    try {
        std::lock_guard lock{hook_install_mutex};
        const auto mapping = state_->mappings.find(original_name);
        if (mapping == state_->mappings.end()) return false;
        const auto found = state_->resources.find(mapping->second->replacement_name);
        return (found != state_->resources.end() && found->second.enabled.load(std::memory_order_relaxed)) ||
            state_->dynamic_resources.contains(original_name);
    } catch (...) {
        return false;
    }
}

const FontIdentityRegistry& FontHookState::identities() const noexcept {
    static const FontIdentityRegistry empty;
    return state_ ? state_->identities : empty;
}

std::optional<DiagnosticObservation> FontHookState::diagnostic_observation() const noexcept {
    if (!state_) return std::nullopt;
    try {
        std::lock_guard lock{state_->diagnostic_mutex};
        return state_->diagnostic_observation;
    } catch (...) {
        return std::nullopt;
    }
}

ObjcId font_data_init_hook(ObjcId self, Selector command, ObjcId name, ObjcId data) noexcept {
    const auto state = hook_state.acquire();
    if (!state || !state->gate) return nullptr;
    auto call = state->gate->enter();
    const auto original = state->init_original.wait();
    if (!original) return nullptr;
    if (!call.extension_enabled()) {
        try {
            return typed_imp<FontDataInitFn>(original)(self, command, name, data);
        } catch (...) {
            return nullptr;
        }
    }
    ObjcId result{};
    try {
        result = typed_imp<FontDataInitFn>(original)(self, command, name, data);
    } catch (...) {
        return nullptr;
    }
    if (!result) return result;
    try {
        const auto* utf8 = name ? state->objects.utf8_string(name) : nullptr;
        if (utf8 && *utf8 && state->identities.record(result, utf8)) return result;
        state->identities.erase(result);
    } catch (...) {
    }
    return result;
}

void font_data_dealloc_hook(ObjcId self, Selector command) noexcept {
    const auto delegate = font_data_dealloc_delegate.load(std::memory_order_acquire);
    if (!delegate) return;
    const auto call_delegate = [&]() noexcept {
        try {
            typed_imp<DeallocFn>(delegate)(self, command);
        } catch (...) {
        }
    };
    const auto state = hook_state.acquire();
    if (!state || !state->gate) {
        call_delegate();
        return;
    }
    auto call = state->gate->enter();
    if (call.extension_enabled()) state->identities.erase(self);
    call_delegate();
}

ObjcId font_run_hook(ObjcId self, Selector command, const uint16_t* characters,
                     uint32_t length, float kerning) noexcept {
    const auto state = hook_state.acquire();
    if (!state || !state->gate) return nullptr;
    auto call = state->gate->enter();
    const auto original = state->run_original.wait();
    if (!original) return nullptr;
    const auto delegate = [&]() noexcept -> ObjcId {
        try {
            return typed_imp<RunFn>(original)(self, command, characters, length, kerning);
        } catch (...) {
            return nullptr;
        }
    };
    if (!call.extension_enabled()) return delegate();
    if (state->locale_state && state->locale_state->mode() == LocaleMode::en) {
        return delegate();
    }
    if (!characters) return delegate();
    const std::span<const uint16_t> input{characters, length};
    const bool use_external = needs_replacement(input);
    if (!use_external && !state->config.diagnostic_replacement()) return delegate();
    const bool non_ascii_input = contains_non_ascii(characters, length);
    ObjcId observed_font_data{};
    ObjcClass observed_font_data_class{};
    std::string unmapped_original;
    std::string_view ordinary_original;
    std::string_view ordinary_replacement;
    float observed_point_size{};
    uint32_t observed_failure_codepoint{};
    const auto log_ordinary_failure = [&](const char* reason) noexcept {
        if (!non_ascii_input) return;
        log_run_delegate(state->logger, ordinary_original, ordinary_replacement, reason,
                         characters, length, observed_font_data,
                         observed_font_data_class, observed_point_size,
                         observed_failure_codepoint);
    };
    if (run_hook_active) {
        log_ordinary_failure("reentrant_delegate");
        return delegate();
    }
    ReentrancyGuard guard{run_hook_active};
    bool diagnostic_active = false;
    std::string_view diagnostic_replacement;
    const DiagnosticReplacement* diagnostic_config = nullptr;
    std::uint32_t diagnostic_codepoint{};
    std::uint32_t diagnostic_distinct_count{};
    const auto log_diagnostic_failure = [&](const char* reason) noexcept {
        if (!diagnostic_active || !diagnostic_config || !state->logger) return;
        state->logger->write(
            LogSeverity::error,
            "diagnostic font=%s start=U+%04X codepoint=U+%04X outcome=failure reason=%s",
            diagnostic_config->original_name.c_str(),
            static_cast<unsigned>(diagnostic_codepoint),
            static_cast<unsigned>(diagnostic_codepoint), reason);
    };

    try {
        if (!self || !characters || !state->api.object_getIvar || !state->api.object_getClass ||
            !state->proxies || !state->font_data_ivar) {
            log_ordinary_failure("invalid_hook_input");
            return delegate();
        }
        const auto font_data = state->api.object_getIvar(self, state->font_data_ivar);
        observed_font_data = font_data;
        observed_font_data_class = font_data ? state->api.object_getClass(font_data) : nullptr;
        if (!font_data) {
            log_ordinary_failure("font_data_missing");
            return delegate();
        }
        if (observed_font_data_class != state->font_data_class) {
            log_ordinary_failure("font_data_class_mismatch");
            return delegate();
        }
        const FontMapping* mapping{};
        bool named{};
        {
            const auto identity = state->identities.read(font_data);
            named = !identity.name.empty();
            if (const auto found = state->mappings.find(identity.name); found != state->mappings.end()) {
                mapping = found->second;
            } else if (named && state->logger) {
                unmapped_original = identity.name;
                ordinary_original = unmapped_original;
            }
        }
        if (!named && state->font_name_ivar) {
            const auto font_name = state->api.object_getIvar(self, state->font_name_ivar);
            if (font_name) {
                const auto& objects = state->objects;
                if (const auto* recovered = objects.utf8_string(font_name)) {
                    const auto found = state->mappings.find(recovered);
                    if (found != state->mappings.end() && state->identities.record(font_data, recovered)) {
                        mapping = found->second;
                        if (state->logger) {
                            state->logger->write(LogSeverity::info,
                                "font identity original=%s outcome=recovered font_data=%p",
                                recovered, font_data);
                        }
                    }
                }
            }
        }
        if (!mapping) {
            log_ordinary_failure(named ? "mapping_missing" : "identity_missing");
            return delegate();
        }
        ordinary_original = mapping->original_name;
        ordinary_replacement = mapping->replacement_name;

        if (length > 16383) {
            log_ordinary_failure("run_too_long");
            return delegate();
        }

        float point_size{};
        try {
            const auto getter = state->api.objc_msg_lookup(self, state->point_size_selector);
            if (getter) {
                point_size = typed_imp<PointSizeFn>(getter)(self, state->point_size_selector);
            }
        } catch (...) {
        }
        point_size *= state->config.font_scale();
        observed_point_size = point_size;
        if (!std::isfinite(point_size) || point_size <= 0.0f) {
            log_diagnostic_failure("point_size_lookup_failed");
            log_ordinary_failure("point_size_lookup_failed");
            return delegate();
        }

        if (length != 0) {
            const auto* diagnostic = state->config.diagnostic_replacement_for(ordinary_original);
            const auto diagnostic_resource = diagnostic ? state->resources.find(ordinary_replacement)
                                                        : state->resources.end();
            if (diagnostic_resource != state->resources.end() &&
                diagnostic_resource->second.enabled.load(std::memory_order_relaxed)) {
                if (!diagnostic->phrase.empty()) {
                    diagnostic_codepoint = diagnostic->phrase.front();
                    diagnostic_distinct_count = static_cast<std::uint32_t>(diagnostic->phrase.size());
                    diagnostic_active = true;
                } else {
                    diagnostic_codepoint = diagnostic->codepoint;
                    diagnostic_distinct_count = diagnostic->distinct_count;
                    diagnostic_active = state->pending_diagnostic.compare_exchange_strong(
                        diagnostic_codepoint, 0, std::memory_order_acq_rel);
                }
                if (diagnostic_active) {
                    diagnostic_replacement = mapping->replacement_name;
                    diagnostic_config = diagnostic;
                }
            }
        }

        thread_local RunPlan plan;
        if (!diagnostic_active && use_external) {
            const auto found = state->dynamic_resources.find(ordinary_original);
            if (state->page_proxy_init && found != state->dynamic_resources.end() && found->second.atlas) {
                auto& resource = found->second;
                thread_local RecentDynamicRun recent;
                try {
                    // Atlas pages retain their positions until the atlas is destroyed.
                    // The weak owner distinguishes replacements even if addresses are reused.
                    if (recent.atlas.owner_before(resource.atlas) || resource.atlas.owner_before(recent.atlas) ||
                        recent.characters.size() != input.size() ||
                        std::memcmp(recent.characters.data(), input.data(), input.size_bytes()) != 0) {
                        recent.atlas.reset();
                        if (const auto page = resolve_dynamic_run(resource, input, recent.plan)) {
                            recent.characters.assign(input.begin(), input.end());
                            recent.page = *page;
                            recent.atlas = resource.atlas;
                        }
                    }
                    if (!recent.atlas.expired()) {
                        if (const auto proxy = dynamic_page_proxy(*state, resource, recent.page)) {
                            const char* failure{};
                            if (const auto run = construct_run(*state, proxy, recent.plan, point_size, kerning,
                                                               false, failure)) return run;
                        }
                    }
                } catch (...) {
                    // Retry the complete run with the static resource below.
                }
            }
        }

        const auto found = state->resources.find(ordinary_replacement);
        if (found == state->resources.end()) {
            log_ordinary_failure("resource_missing");
            return delegate();
        }
        auto& resource = found->second;
        if (!resource.enabled.load(std::memory_order_relaxed)) {
            log_ordinary_failure("mapping_disabled");
            return delegate();
        }

        PlanError plan_error = PlanError::none;
        if (diagnostic_active) {
            const auto& diagnostic = *diagnostic_config;
            std::u16string probe;
            if (!diagnostic.phrase.empty()) {
                probe.reserve(diagnostic.phrase.size());
                for (const auto codepoint : diagnostic.phrase) {
                    probe.push_back(static_cast<char16_t>(codepoint));
                }
            } else {
                probe.reserve(static_cast<size_t>(diagnostic.distinct_count) * diagnostic.repetitions);
                for (std::uint32_t repetition = 0; repetition < diagnostic.repetitions; ++repetition) {
                    for (std::uint32_t offset = 0; offset < diagnostic.distinct_count; ++offset) {
                        probe.push_back(static_cast<char16_t>(diagnostic.codepoint + offset));
                    }
                }
            }
            plan_error = build_run_plan_into(*resource.master, std::span<const char16_t>{probe}, plan);
            if (plan_error != PlanError::none) {
                log_diagnostic_failure("plan_failed");
                state->disable(mapping->replacement_name);
                return delegate();
            }
            std::lock_guard lock{state->diagnostic_mutex};
            state->diagnostic_observation = DiagnosticObservation{
                static_cast<std::uint16_t>(diagnostic_codepoint),
                plan.positions.front().glyph_index,
                static_cast<std::uint32_t>(plan.positions.size()),
                diagnostic_distinct_count};
        } else {
            if (!use_external || !resource.master ||
                (state->locale_state && state->locale_state->mode() == LocaleMode::en)) return delegate();
            plan_error = build_run_plan_into(*resource.master, input, plan);
        }
        if (plan_error != PlanError::none) {
            if (plan_error == PlanError::missing_glyph && resource.master && state->logger) {
                for (uint32_t index = 0; index < length; ++index) {
                    const uint32_t codepoint = characters[index];
                    if (classify_break(static_cast<char16_t>(codepoint)) == BreakToken::both) {
                        if (resource.master->glyph_for(u' ')) continue;
                        observed_failure_codepoint = u' ';
                        break;
                    }
                    if (!resource.master->index_for(codepoint)) {
                        observed_failure_codepoint = codepoint;
                        break;
                    }
                }
                if (!first_missing_glyph_warning(*state, mapping->replacement_name, observed_failure_codepoint)) {
                    return delegate();
                }
            }
            log_ordinary_failure(route_failure_reason(plan_error));
            return delegate();
        }

        const auto& objects = state->objects;
        const char* proxy_failure{};
        const auto create_proxy = [&]() noexcept -> ObjcId {
            const auto created = make_proxy_carrier(*state, mapping->replacement_name,
                                                    *resource.master, resource.missing, proxy_failure);
            if (!created) return nullptr;
            ObjcId texture{};
            try {
                ObjcSuper super{created, state->font_data_class};
                const auto getter = state->api.objc_msg_lookup_super(
                    &super, state->texture_selector);
                if (getter) texture = typed_imp<TextureFn>(getter)(created,
                                                                   state->texture_selector);
            } catch (...) {
            }
            if (!texture) {
                objects.release(created);
                proxy_failure = "texture_lookup_failed";
                return nullptr;
            }
            const auto attached = diagnostic_active && diagnostic_config
                ? state->proxies->attach_diagnostic(
                    created, resource.master, texture,
                    ProxyDiagnostic{state->logger, diagnostic_config->original_name,
                                    diagnostic_codepoint})
                : state->proxies->attach(created, resource.master, texture);
            if (!attached) {
                objects.release(created);
                proxy_failure = "proxy_attach_failed";
                return nullptr;
            }
            return created;
        };

        ObjcId proxy{};
        const bool temporary_proxy = diagnostic_active;
        if (temporary_proxy) {
            proxy = create_proxy();
        } else {
            auto& cache = resource.proxy_cache;
            proxy = cache.proxy.load(std::memory_order_acquire);
            if (!proxy) {
                std::lock_guard lock{cache.mutex};
                proxy = cache.proxy.load(std::memory_order_relaxed);
                if (!proxy) {
                    proxy = create_proxy();
                    cache.proxy.store(proxy, std::memory_order_release);
                    if (proxy && state->logger) {
                        state->logger->write(LogSeverity::info,
                                             "font proxy cache replacement=%s outcome=created",
                                             mapping->replacement_name.c_str());
                    }
                }
            }
        }
        if (!proxy) {
            const auto* reason = proxy_failure ? proxy_failure : "proxy_cache_failed";
            log_diagnostic_failure(reason);
            log_ordinary_failure(reason);
            state->disable(mapping->replacement_name);
            return delegate();
        }

        const auto autoreleased = construct_run(*state, proxy, plan, point_size, kerning,
                                                 temporary_proxy, proxy_failure);
        if (!autoreleased) {
            log_diagnostic_failure(proxy_failure);
            log_ordinary_failure(proxy_failure);
            state->disable(mapping->replacement_name);
            return delegate();
        }
        if (diagnostic_active && diagnostic_config) {
            if (state->logger) {
                state->logger->write(
                    LogSeverity::info,
                    "diagnostic font=%s replacement=%s start=U+%04X codepoint=U+%04X "
                    "point_size=%.3f kerning=%.3f source_run_length=%lu source_first=U+%04X "
                    "master_index=%lu run_length=%lu distinct_codepoints=%lu glyph_calls=%lu "
                    "construction_complete=true outcome=success",
                    diagnostic_config->original_name.c_str(),
                    mapping->replacement_name.c_str(),
                    static_cast<unsigned>(diagnostic_codepoint),
                    static_cast<unsigned>(diagnostic_codepoint),
                    static_cast<double>(point_size),
                    static_cast<double>(kerning),
                    static_cast<unsigned long>(length),
                    static_cast<unsigned>(characters[0]),
                    static_cast<unsigned long>(plan.positions.front().glyph_index),
                    static_cast<unsigned long>(plan.positions.size()),
                    static_cast<unsigned long>(diagnostic_distinct_count),
                    static_cast<unsigned long>(plan.positions.size()));
            }
        }
        return autoreleased;
    } catch (...) {
        if (diagnostic_active) {
            log_diagnostic_failure("exception");
            state->disable(diagnostic_replacement);
        }
        log_ordinary_failure("exception");
        return delegate();
    }
}

}

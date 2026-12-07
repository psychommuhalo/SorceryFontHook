#include "sfh/font_hooks.h"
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
    mutable std::mutex mutex;
    std::unordered_map<ObjcId, std::string> names;
};

struct FontHookState::State {
    struct ProxyCache {
        std::mutex mutex;
        std::atomic<ObjcId> proxy{};
    };

    struct Resource {
        std::shared_ptr<const MasterFont> master;
        Glyph missing{};
        std::shared_ptr<ProxyCache> proxy_cache;
        bool enabled{true};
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
        try {
            std::lock_guard lock{resource_mutex};
            const auto found = resources.find(std::string{replacement_name});
            if (found != resources.end()) found->second.enabled = false;
        } catch (...) {
        }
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
    mutable std::mutex resource_mutex;
    std::unordered_map<std::string, Resource> resources;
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
            state->identities.find(state->api.object_getIvar(italic_font, state->font_data_ivar)) ==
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
        state_->names.insert_or_assign(object, name);
        return true;
    } catch (...) {
        return false;
    }
}

std::optional<std::string> FontIdentityRegistry::find(ObjcId object) const noexcept {
    if (!state_ || !object) return std::nullopt;
    try {
        std::lock_guard lock{state_->mutex};
        const auto found = state_->names.find(object);
        if (found == state_->names.end()) return std::nullopt;
        return found->second;
    } catch (...) {
        return std::nullopt;
    }
}

void FontIdentityRegistry::erase(ObjcId object) noexcept {
    if (!state_ || !object) return;
    try {
        std::lock_guard lock{state_->mutex};
        state_->names.erase(object);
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
        uint32_t absent = (std::numeric_limits<uint32_t>::max)();
        while (master->index_for(absent) && absent != 0) --absent;
        const auto* missing = master->glyph_for(absent);
        if (!missing) return false;
        auto proxy_cache = std::make_shared<State::ProxyCache>();
        std::lock_guard lock{state_->resource_mutex};
        return state_->resources.emplace(std::string{replacement_name},
            State::Resource{std::move(master), *missing, std::move(proxy_cache), true}).second;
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
        for (const auto& [name, resource] : state_->resources) {
            (void)name;
            if (!resource.master->distance_field()) continue;
            const auto selector = bridge.selector("initWithVertex:fragment:mask:");
            const auto method = bridge.instance_method("AP_GLProgram", selector);
            if (!method || !encoding_equals(api.method_getTypeEncoding(method),
                                            "@20@0:4r*8r*12i16")) return false;
            state_->shader_method = method;
            break;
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
        std::vector<std::shared_ptr<State::ProxyCache>> caches;
        {
            std::lock_guard lock{state_->resource_mutex};
            caches.reserve(state_->resources.size());
            for (const auto& [name, resource] : state_->resources) {
                (void)name;
                if (resource.proxy_cache) caches.push_back(resource.proxy_cache);
            }
        }

        const ObjcObjects objects(state_->api);
        bool released = true;
        for (const auto& cache : caches) {
            std::lock_guard lock{cache->mutex};
            const auto proxy = cache->proxy.load(std::memory_order_relaxed);
            if (!proxy) continue;
            if (objects.release(proxy)) {
                cache->proxy.store(nullptr, std::memory_order_release);
            } else {
                released = false;
            }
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
        const auto mapping = state_->mappings.find(original_name);
        if (mapping == state_->mappings.end()) return false;
        std::lock_guard lock{state_->resource_mutex};
        const auto found = state_->resources.find(mapping->second->replacement_name);
        return found != state_->resources.end() && found->second.enabled;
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
    state->identities.erase(result);
    if (!name) return result;
    try {
        const auto& objects = state->objects;
        const auto* utf8 = objects.utf8_string(name);
        if (utf8) state->identities.record(result, utf8);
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
    std::string ordinary_original;
    std::string ordinary_replacement;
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
        auto identity = state->identities.find(font_data);
        if (!identity && state->font_name_ivar) {
            const auto font_name = state->api.object_getIvar(self, state->font_name_ivar);
            if (font_name) {
                const auto& objects = state->objects;
                if (const auto* recovered = objects.utf8_string(font_name);
                    recovered && state->mappings.contains(recovered) &&
                    state->identities.record(font_data, recovered)) {
                    identity = std::string{recovered};
                    if (state->logger) {
                        state->logger->write(
                            LogSeverity::info,
                            "font identity original=%s outcome=recovered font_data=%p",
                            recovered, font_data);
                    }
                }
            }
        }
        if (!identity) {
            log_ordinary_failure("identity_missing");
            return delegate();
        }
        ordinary_original = *identity;
        const auto mapped = state->mappings.find(*identity);
        if (mapped == state->mappings.end()) {
            log_ordinary_failure("mapping_missing");
            return delegate();
        }
        const auto* mapping = mapped->second;
        ordinary_replacement = mapping->replacement_name;

        if (length > 16383) {
            log_ordinary_failure("run_too_long");
            return delegate();
        }

        FontHookState::State::Resource resource;
        {
            std::lock_guard lock{state->resource_mutex};
            const auto found = state->resources.find(mapping->replacement_name);
            if (found == state->resources.end()) {
                log_ordinary_failure("resource_missing");
                return delegate();
            }
            if (!found->second.enabled) {
                log_ordinary_failure("mapping_disabled");
                return delegate();
            }
            resource = found->second;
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
            const auto* diagnostic = state->config.diagnostic_replacement_for(*identity);
            if (diagnostic) {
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
                if (!first_missing_glyph_warning(*state, ordinary_replacement, observed_failure_codepoint)) {
                    return delegate();
                }
            }
            log_ordinary_failure(route_failure_reason(plan_error));
            return delegate();
        }

        const auto& objects = state->objects;
        const char* proxy_failure{};
        const auto create_proxy = [&]() noexcept -> ObjcId {
            const auto carrier = make_carrier_font(*resource.master, resource.missing);
            const auto proxy_name = objects.string_with_utf8(mapping->replacement_name.c_str());
            const auto proxy_data = objects.data_with_bytes(carrier);
            const auto allocated_proxy = objects.alloc(state->proxy_class);
            if (!proxy_name || !proxy_data || !allocated_proxy) {
                if (allocated_proxy) objects.release(allocated_proxy);
                proxy_failure = "proxy_inputs_failed";
                return nullptr;
            }
            const auto created = objects.init_font_data(allocated_proxy, proxy_name, proxy_data);
            if (!created) {
                proxy_failure = "proxy_init_failed";
                return nullptr;
            }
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
        } else if (resource.proxy_cache) {
            auto& cache = *resource.proxy_cache;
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

        auto scope = ConstructionScope::try_enter(proxy, plan);
        if (!scope) {
            if (temporary_proxy) objects.release(proxy);
            log_diagnostic_failure("construction_scope_failed");
            log_ordinary_failure("construction_scope_failed");
            state->disable(mapping->replacement_name);
            return delegate();
        }
        const auto allocated_run = objects.alloc(state->run_class);
        const auto run = allocated_run
            ? objects.init_font_run(allocated_run, proxy, point_size, kerning,
                                    plan.tokens)
            : nullptr;
        const auto report = scope->finish();
        const auto proxy_released = !temporary_proxy || objects.release(proxy);
        if (!proxy_released || !run || !report.complete ||
            report.glyph_calls != plan.positions.size()) {
            if (run) objects.release(run);
            const char* const reason = !run ? "run_construction_failed" :
                !report.complete ? "construction_incomplete" :
                report.glyph_calls != plan.positions.size() ? "glyph_count_mismatch" :
                "proxy_release_failed";
            log_diagnostic_failure(reason);
            log_ordinary_failure(reason);
            state->disable(mapping->replacement_name);
            return delegate();
        }

        const auto autoreleased = objects.autorelease(run);
        if (!autoreleased) {
            objects.release(run);
            log_diagnostic_failure("autorelease_failed");
            log_ordinary_failure("autorelease_failed");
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
                    static_cast<unsigned long>(report.glyph_calls));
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

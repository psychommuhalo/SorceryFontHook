#include "resource_hook.h"
#include "pak_route_hook.h"

#include "sfh/log.h"
#include "sfh/objc_objects.h"

#include <atomic>
#include <bit>
#include <cstdint>
#include <limits>
#include <mutex>
#include <span>
#include <string>

namespace sfh {

namespace {

constexpr std::string_view json_suffix{".json"};
constexpr std::string_view inkcontent_suffix{".inkcontent"};

std::string_view locale_suffix_for(std::string_view type) noexcept {
    if (type == "json") return json_suffix;
    if (type == "inkcontent") return inkcontent_suffix;
    return {};
}

}

std::optional<LocaleResourceRequest> normalize_locale_resource_request(
    std::string_view resource, std::optional<std::string_view> type) {
    const auto build = [](std::string_view base, std::string_view resolved_type)
        -> std::optional<LocaleResourceRequest> {
        if (base.empty()) return std::nullopt;
        LocaleResourceRequest result;
        result.resource = base;
        result.type = resolved_type;
        result.canonical_resource.reserve(base.size() + resolved_type.size() + 1);
        result.canonical_resource.append(base);
        result.canonical_resource.push_back('.');
        result.canonical_resource.append(resolved_type);
        return result;
    };

    if (type) {
        const auto suffix = locale_suffix_for(*type);
        if (suffix.empty()) return std::nullopt;
        if (resource.ends_with(json_suffix) || resource.ends_with(inkcontent_suffix)) {
            if (!resource.ends_with(suffix)) return std::nullopt;
            return build(resource.substr(0, resource.size() - suffix.size()), *type);
        }
        return build(resource, *type);
    }
    if (resource.ends_with(json_suffix)) {
        return build(resource.substr(0, resource.size() - json_suffix.size()), "json");
    }
    if (resource.ends_with(inkcontent_suffix)) {
        return build(resource.substr(0, resource.size() - inkcontent_suffix.size()), "inkcontent");
    }
    return std::nullopt;
}

struct ResourceHookState::State {
    State(const RuntimeApi& api_value, AtlasLoader loader_value,
          SpellbookPageLoader spellbook_loader_value, LocaleJsonLoader locale_loader_value,
          const LocaleState* locale_state_value, Logger* logger_value,
          UiTextureLoader ui_texture_loader_value) noexcept
        : api(api_value), loader(loader_value), spellbook_loader(spellbook_loader_value),
          locale_loader(locale_loader_value), ui_texture_loader(ui_texture_loader_value),
          locale_state(locale_state_value),
          logger(logger_value) {}

    RuntimeApi api;
    AtlasLoader loader;
    SpellbookPageLoader spellbook_loader;
    LocaleJsonLoader locale_loader;
    UiTextureLoader ui_texture_loader;
    const LocaleState* locale_state{};
    Logger* logger{};
    ObjcMethod method{};
    OriginalImpSlot original;
    HookGate* gate{};
    bool prepared{};
    bool stage_started{};
    bool retired{};
};

namespace {

using ResourceFn = ObjcId (*)(ObjcId, Selector, ObjcId, ObjcId);

std::atomic<std::shared_ptr<ResourceHookState::State>> hook_state;
// Keep the most recently retired callback state reachable for callers which
// captured the replacement IMP before rollback.  The callback is a single
// process-wide function pointer, so it cannot carry its state in the IMP
// itself.  This fallback is deliberately consulted only when no live state is
// installed; it also bypasses the retired gate, whose owner may already have
// gone out of scope.
std::atomic<std::shared_ptr<ResourceHookState::State>> retired_hook_state;
std::mutex hook_install_mutex;
thread_local bool resource_hook_active{};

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

ResourceBytes load_store_atlas(const void* context, std::string_view resource,
                               std::string_view type) noexcept {
    if (!context) return {};
    return static_cast<const ExternalResourceStore*>(context)->load_atlas(resource, type);
}

ResourceBytes load_store_spellbook_page(const void* context, std::string_view resource) noexcept {
    if (!context) return {};
    return static_cast<const ExternalResourceStore*>(context)->load_spellbook_page(resource);
}

ResourceBytes load_store_locale_json(const void* context, std::string_view resource,
                                     std::string_view type, LocaleMode mode,
                                     std::string_view container_directory) noexcept {
    if (!context) return {};
    return static_cast<const ExternalResourceStore*>(context)->load_locale_json(
        resource, type, mode, container_directory);
}

ResourceBytes load_store_ui_texture(const void* context, std::string_view resource,
                                    std::string_view type, LocaleMode mode) noexcept {
    if (!context) return {};
    return static_cast<const ExternalResourceStore*>(context)->load_ui_texture(resource, type, mode);
}

ObjcId resource_hook(ObjcId self, Selector command, ObjcId resource_name,
                     ObjcId resource_type) noexcept {
    const auto active_state = hook_state.load(std::memory_order_acquire);
    const auto state = active_state
        ? active_state : retired_hook_state.load(std::memory_order_acquire);
    if (!state) return nullptr;
    if (!active_state) {
        const auto original = state->original.wait();
        if (!original) return nullptr;
        try {
            return typed_imp<ResourceFn>(original)(self, command, resource_name, resource_type);
        } catch (...) {
            return nullptr;
        }
    }
    if (!state->gate) return nullptr;
    auto call = state->gate->enter();
    const auto original = state->original.wait();
    if (!original) return nullptr;
    const auto delegate = [&]() noexcept -> ObjcId {
        try {
            return typed_imp<ResourceFn>(original)(self, command, resource_name, resource_type);
        } catch (...) {
            return nullptr;
        }
    };
    if (!call.extension_enabled() || resource_hook_active) return delegate();
    ReentrancyGuard guard{resource_hook_active};

    try {
        const ObjcObjects objects(state->api);
        const auto* resource_utf8 = objects.utf8_string(resource_name);
        if (!resource_utf8) return delegate();
        std::string resource{resource_utf8};
        std::string type;
        const bool nil_type = resource_type == nullptr;
        std::optional<LocaleResourceRequest> locale_request;
        const auto mode = state->locale_state ? state->locale_state->mode() : LocaleMode::zh;
        const bool ui_textures_enabled = state->ui_texture_loader.load_texture &&
            mode != LocaleMode::en;
        if (resource_type) {
            const auto* type_utf8 = objects.utf8_string(resource_type);
            if (!type_utf8) return delegate();
            type = type_utf8;
            locale_request = normalize_locale_resource_request(resource, type);
        } else {
            locale_request = normalize_locale_resource_request(resource, std::nullopt);
            if (locale_request) {
                resource = locale_request->resource;
                type = locale_request->type;
            } else {
                constexpr std::string_view ktx_suffix{".ktx"};
                constexpr std::string_view png_suffix{".png"};
                if (resource.size() > ktx_suffix.size() && resource.ends_with(ktx_suffix)) {
                    resource.resize(resource.size() - ktx_suffix.size());
                    type = "ktx";
                } else if (ui_textures_enabled && resource.size() > png_suffix.size() &&
                           resource.ends_with(png_suffix)) {
                    resource.resize(resource.size() - png_suffix.size());
                    type = "png";
                } else {
                    return delegate();
                }
            }
        }
        if (locale_request) {
            resource = locale_request->resource;
            type = locale_request->type;
            if (state->logger) {
                state->logger->write(
                    LogSeverity::info,
                    "locale request name=%s type=%s canonical=%s",
                    resource_utf8, resource_type ? type.c_str() : "<nil>",
                    locale_request->canonical_resource.c_str());
            }
        }
        if (nil_type && type != "png" && state->spellbook_loader.load_page) {
            const auto loaded = state->spellbook_loader.load_page(
                state->spellbook_loader.context, resource);
            if (loaded.bytes && !loaded.bytes->empty() &&
                loaded.bytes->size() <= (std::numeric_limits<uint32_t>::max)()) {
                const auto data = objects.data_with_bytes(std::span<const std::byte>{*loaded.bytes});
                if (data) return data;
            }
        }
        if (locale_request && state->locale_state && state->locale_loader.load_json) {
            PakLookupScope lookup{locale_request->canonical_resource};
            const auto original_data = delegate();
            const auto container_directory = lookup.container_directory();
            if (!original_data || container_directory.empty()) {
                if (state->logger) {
                    state->logger->write(
                        LogSeverity::warning,
                        "locale fallback canonical=%s original=%p container=%s",
                        locale_request->canonical_resource.c_str(), original_data,
                        container_directory.empty() ? "<unmapped>" :
                            std::string(container_directory).c_str());
                }
                return original_data;
            }
            const auto loaded = state->locale_loader.load_json(
                state->locale_loader.context, locale_request->resource, locale_request->type,
                state->locale_state->mode(),
                container_directory);
            if (loaded.bytes && !loaded.bytes->empty() &&
                loaded.bytes->size() <= (std::numeric_limits<uint32_t>::max)()) {
                const auto data = objects.data_with_bytes(std::span<const std::byte>{*loaded.bytes});
                if (data) {
                    if (state->logger) {
                        state->logger->write(
                            LogSeverity::info,
                            "locale override canonical=%s container=%s bytes=%u",
                            locale_request->canonical_resource.c_str(),
                            std::string(container_directory).c_str(),
                            static_cast<unsigned>(loaded.bytes->size()));
                    }
                    return data;
                }
            }
            if (state->logger) {
                state->logger->write(
                    LogSeverity::warning,
                    "locale fallback canonical=%s container=%s reason=external_unavailable",
                    locale_request->canonical_resource.c_str(),
                    std::string(container_directory).c_str());
            }
            return original_data;
        }
        if (ui_textures_enabled && (type == "ktx" || type == "png")) {
            const auto loaded = state->ui_texture_loader.load_texture(
                state->ui_texture_loader.context, resource, type, mode);
            if (loaded.bytes && !loaded.bytes->empty() &&
                loaded.bytes->size() <= (std::numeric_limits<uint32_t>::max)()) {
                const auto data = objects.data_with_bytes(std::span<const std::byte>{*loaded.bytes});
                if (data) return data;
            }
        }
        if (nil_type && type == "png") return delegate();
        if (!state->loader.load_atlas) return delegate();
        const auto loaded = state->loader.load_atlas(state->loader.context, resource, type);
        if (!loaded.bytes || loaded.bytes->empty() ||
            loaded.bytes->size() > (std::numeric_limits<uint32_t>::max)()) {
            return delegate();
        }
        const auto data = objects.data_with_bytes(std::span<const std::byte>{*loaded.bytes});
        return data ? data : delegate();
    } catch (...) {
        return delegate();
    }
}

}

AtlasLoader make_atlas_loader(const ExternalResourceStore& store) noexcept {
    return {&store, &load_store_atlas};
}

LocaleJsonLoader make_locale_json_loader(const ExternalResourceStore& store) noexcept {
    return {&store, &load_store_locale_json};
}

SpellbookPageLoader make_spellbook_page_loader(const ExternalResourceStore& store) noexcept {
    return {&store, &load_store_spellbook_page};
}

UiTextureLoader make_ui_texture_loader(const ExternalResourceStore& store) noexcept {
    return {&store, &load_store_ui_texture};
}

ResourceHookState::ResourceHookState(const RuntimeApi& api, AtlasLoader loader,
                                     SpellbookPageLoader spellbook_loader,
                                     LocaleJsonLoader locale_loader,
                                     const LocaleState* locale_state,
                                     Logger* logger, UiTextureLoader ui_texture_loader) noexcept {
    try {
        state_ = std::make_shared<State>(api, loader, spellbook_loader, locale_loader,
                                         locale_state, logger, ui_texture_loader);
    } catch (...) {
    }
}

bool ResourceHookState::prepare(RuntimeBridge& bridge, HookGate& gate) noexcept {
    if (!state_) return false;
    try {
        std::lock_guard install_lock{hook_install_mutex};
        if (state_->prepared || state_->stage_started || state_->retired) return false;
        const auto& api = state_->api;
        if (!state_->loader.load_atlas || !api.objc_getClass || !api.sel_registerName ||
            !api.class_getInstanceMethod || !api.method_getImplementation ||
            !api.method_getTypeEncoding || !api.method_setImplementation ||
            !api.object_getClass || !api.objc_msg_lookup) {
            return false;
        }

        const auto bundle_class = api.objc_getClass("AP_Bundle");
        const auto bundle_meta = bundle_class
            ? api.object_getClass(reinterpret_cast<ObjcId>(bundle_class)) : nullptr;
        const auto string_class = api.objc_getClass("NSString");
        const auto resource_selector = bridge.selector("dataForResource:ofType:");
        const auto utf8_selector = bridge.selector("UTF8String");
        const auto data_selector = bridge.selector("dataWithBytes:length:");
        const auto resource_method = bundle_meta
            ? api.class_getInstanceMethod(bundle_meta, resource_selector) : nullptr;
        const auto utf8_method = string_class
            ? api.class_getInstanceMethod(string_class, utf8_selector) : nullptr;
        const auto data_method = bridge.class_method("NSData", data_selector);
        if (!bundle_class || !bundle_meta || !string_class || !resource_method ||
            !utf8_method || !data_method ||
            !encoding_equals(api.method_getTypeEncoding(resource_method), "@16@0:4@8@12") ||
            !encoding_equals(api.method_getTypeEncoding(utf8_method), "r*8@0:4") ||
            !encoding_equals(api.method_getTypeEncoding(data_method), "@16@0:4r^v8I12")) {
            return false;
        }

        state_->method = resource_method;
        state_->gate = &gate;
        gate.disable();
        std::shared_ptr<State> expected;
        if (!hook_state.compare_exchange_strong(expected, state_, std::memory_order_acq_rel)) {
            return false;
        }
        state_->prepared = true;
        return true;
    } catch (...) {
        auto installed = state_;
        hook_state.compare_exchange_strong(installed, nullptr, std::memory_order_acq_rel);
        return false;
    }
}

bool ResourceHookState::stage(HookTransaction& transaction) noexcept {
    if (!state_) return false;
    try {
        std::lock_guard install_lock{hook_install_mutex};
        if (!state_->prepared || state_->stage_started || state_->retired) return false;
        state_->stage_started = true;
        const bool staged = transaction.stage(state_->method, "@16@0:4@8@12",
                                              callback_imp(&resource_hook), state_->original) != nullptr;
        if (!staged) state_->stage_started = false;
        return staged;
    } catch (...) {
        state_->stage_started = false;
        return false;
    }
}

void ResourceHookState::retire_after_rollback() noexcept {
    if (!state_) return;
    try {
        std::lock_guard install_lock{hook_install_mutex};
        if (!state_->prepared || state_->retired) return;
        state_->retired = true;
        state_->prepared = false;
        state_->stage_started = false;
        retired_hook_state.store(state_, std::memory_order_release);
        auto installed = state_;
        hook_state.compare_exchange_strong(installed, nullptr, std::memory_order_acq_rel);
    } catch (...) {
    }
}

}

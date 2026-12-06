#include "pak_route_hook.h"
#include "resource_hook.h"

#include "sfh/objc_objects.h"

#include <array>
#include <atomic>
#include <bit>
#include <cstdint>
#include <limits>
#include <mutex>
#include <string_view>

namespace sfh {

namespace {

thread_local PakLookupScope* active_lookup_scope{};

constexpr std::string_view class_method_encoding{"@12@0:4@8"};
constexpr std::string_view object_method_encoding{"@8@0:4"};
constexpr std::string_view dealloc_encoding{"v8@0:4"};

enum class RouteContainer : std::uint8_t {
    none,
    common,
    s1,
    s1_stub,
    s2,
    s2_stub,
    s3_stub,
    s4_stub,
};

const char* container_name(RouteContainer container) noexcept {
    switch (container) {
        case RouteContainer::common: return "common.obb";
        case RouteContainer::s1: return "s1.obb";
        case RouteContainer::s1_stub: return "s1_stub.obb";
        case RouteContainer::s2: return "s2.obb";
        case RouteContainer::s2_stub: return "s2_stub.obb";
        case RouteContainer::s3_stub: return "s3_stub.obb";
        case RouteContainer::s4_stub: return "s4_stub.obb";
        case RouteContainer::none: return "none";
    }
    return "none";
}

std::string_view container_directory(RouteContainer container) noexcept {
    switch (container) {
        case RouteContainer::common: return "common";
        case RouteContainer::s1: return "s1";
        case RouteContainer::s1_stub: return "s1_stub";
        case RouteContainer::s2: return "s2";
        case RouteContainer::s2_stub: return "s2_stub";
        case RouteContainer::s3_stub: return "s3_stub";
        case RouteContainer::s4_stub: return "s4_stub";
        case RouteContainer::none: return {};
    }
    return {};
}

bool ascii_equals_ignore_case(std::string_view actual, std::string_view expected) noexcept {
    if (actual.size() != expected.size()) return false;
    for (std::size_t index = 0; index < actual.size(); ++index) {
        auto character = actual[index];
        if (character >= 'A' && character <= 'Z') {
            character = static_cast<char>(character - 'A' + 'a');
        }
        if (character != expected[index]) return false;
    }
    return true;
}

RouteContainer normalized_container(std::string_view path) noexcept {
    const auto separator = path.find_last_of("\\/");
    const auto basename = separator == std::string_view::npos ? path : path.substr(separator + 1);
    if (ascii_equals_ignore_case(basename, "common.obb")) return RouteContainer::common;
    if (ascii_equals_ignore_case(basename, "s1.obb")) return RouteContainer::s1;
    if (ascii_equals_ignore_case(basename, "s1_stub.obb")) return RouteContainer::s1_stub;
    if (ascii_equals_ignore_case(basename, "s2.obb")) return RouteContainer::s2;
    if (ascii_equals_ignore_case(basename, "s2_stub.obb")) return RouteContainer::s2_stub;
    if (ascii_equals_ignore_case(basename, "s3_stub.obb")) return RouteContainer::s3_stub;
    if (ascii_equals_ignore_case(basename, "s4_stub.obb")) return RouteContainer::s4_stub;
    return RouteContainer::none;
}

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

using ObjectFn = ObjcId (*)(ObjcId, Selector, ObjcId);
using NoArgObjectFn = ObjcId (*)(ObjcId, Selector);
using DeallocFn = void (*)(ObjcId, Selector);

ObjcId pak_factory_hook(ObjcId self, Selector command, ObjcId mapped_file) noexcept;
ObjcId pak_item_hook(ObjcId self, Selector command, ObjcId resource) noexcept;
ObjcId pak_item_data_hook(ObjcId self, Selector command) noexcept;
void pak_dealloc_hook(ObjcId self, Selector command) noexcept;

struct RouteEntry {
    ObjcId pak{};
    RouteContainer container{RouteContainer::none};
};

enum class RememberResult : std::uint8_t { remembered, overflow, duplicate, ambiguous };

}

PakLookupScope::PakLookupScope(std::string_view canonical_resource) noexcept
    : canonical_resource_(canonical_resource), previous_(active_lookup_scope) {
    active_lookup_scope = this;
}

PakLookupScope::~PakLookupScope() noexcept {
    PakLookupScope** current = &active_lookup_scope;
    while (*current && *current != this) current = &(*current)->previous_;
    if (*current == this) *current = previous_;
}

std::string_view PakLookupScope::container_directory() const noexcept {
    return container_directory_;
}

void PakLookupScope::record_current(std::string_view canonical_resource,
                                    std::string_view container_directory) noexcept {
    auto* const current = active_lookup_scope;
    if (current && current->canonical_resource_ == canonical_resource) {
        current->container_directory_ = container_directory;
    }
}

struct PakRouteObserver::State {
    State(const RuntimeApi& api_value, PakLocaleLoader locale_loader_value,
          const LocaleState* locale_state_value, Logger* logger_value) noexcept
        : api(api_value), locale_loader(locale_loader_value), locale_state(locale_state_value),
          logger(logger_value) {}

    RuntimeApi api;
    PakLocaleLoader locale_loader;
    const LocaleState* locale_state{};
    Logger* logger{};
    ObjcMethod factory_method{};
    ObjcMethod item_method{};
    ObjcMethod item_data_method{};
    ObjcMethod dealloc_method{};
    ObjcIvar parent_ivar{};
    ObjcIvar name_ivar{};
    Selector factory_selector{};
    Selector item_selector{};
    Selector dealloc_selector{};
    OriginalImpSlot factory_original;
    OriginalImpSlot item_original;
    OriginalImpSlot item_data_original;
    OriginalImpSlot dealloc_original;
    HookGate* gate{};
    std::unique_ptr<HookTransaction> transaction;
    SRWLOCK route_lock = SRWLOCK_INIT;
    std::array<RouteEntry, 8> routes{};
    std::atomic_uint32_t route_overflow_count{};
    bool dealloc_enabled{};
    bool locale_enabled{};
    bool prepared{};
    bool stage_started{};
    bool retired{};
    std::atomic_bool callbacks_ready{};

    RememberResult remember(ObjcId pak, RouteContainer container) noexcept {
        if (!pak || container == RouteContainer::none) return RememberResult::ambiguous;
        AcquireSRWLockExclusive(&route_lock);
        RouteEntry* destination = nullptr;
        for (auto& route : routes) {
            if (route.pak == pak) {
                const bool same_container = route.container == container;
                ReleaseSRWLockExclusive(&route_lock);
                return same_container ? RememberResult::duplicate : RememberResult::ambiguous;
            }
            if (route.container == container && route.pak != nullptr) {
                ReleaseSRWLockExclusive(&route_lock);
                return RememberResult::ambiguous;
            }
            if (!destination && route.pak == nullptr) destination = &route;
        }
        if (destination) {
            *destination = {pak, container};
            ReleaseSRWLockExclusive(&route_lock);
            return RememberResult::remembered;
        }
        ReleaseSRWLockExclusive(&route_lock);
        route_overflow_count.fetch_add(1, std::memory_order_relaxed);
        return RememberResult::overflow;
    }

    RouteContainer container_for(ObjcId pak) noexcept {
        if (!pak) return RouteContainer::none;
        AcquireSRWLockShared(&route_lock);
        RouteContainer result = RouteContainer::none;
        for (const auto& route : routes) {
            if (route.pak == pak) {
                result = route.container;
                break;
            }
        }
        ReleaseSRWLockShared(&route_lock);
        return result;
    }

    void forget(ObjcId pak) noexcept {
        if (!pak) return;
        AcquireSRWLockExclusive(&route_lock);
        for (auto& route : routes) {
            if (route.pak == pak) {
                route = {};
                break;
            }
        }
        ReleaseSRWLockExclusive(&route_lock);
    }
};

namespace {

std::atomic<std::shared_ptr<PakRouteObserver::State>> hook_state;
std::atomic<Imp> factory_fallback;
std::atomic<Imp> item_fallback;
std::atomic<Imp> item_data_fallback;
std::atomic<Imp> dealloc_fallback;
std::mutex hook_install_mutex;

bool publish_fallbacks_before_stage(PakRouteObserver::State& state,
                                    bool include_dealloc) noexcept {
    const auto& api = state.api;
    const auto factory = api.method_getImplementation(state.factory_method);
    const auto item = api.method_getImplementation(state.item_method);
    if (!factory || !item || factory == callback_imp(&pak_factory_hook) ||
        item == callback_imp(&pak_item_hook) ||
        !encoding_equals(api.method_getTypeEncoding(state.factory_method), class_method_encoding) ||
        !encoding_equals(api.method_getTypeEncoding(state.item_method), class_method_encoding)) {
        return false;
    }
    factory_fallback.store(factory, std::memory_order_release);
    item_fallback.store(item, std::memory_order_release);
    if (state.locale_enabled) {
        const auto item_data = api.method_getImplementation(state.item_data_method);
        if (!item_data || item_data == callback_imp(&pak_item_data_hook) ||
            !encoding_equals(api.method_getTypeEncoding(state.item_data_method),
                             object_method_encoding)) {
            return false;
        }
        item_data_fallback.store(item_data, std::memory_order_release);
    }
    if (!include_dealloc) return true;
    const auto dealloc = api.method_getImplementation(state.dealloc_method);
    if (!dealloc || dealloc == callback_imp(&pak_dealloc_hook) ||
        !encoding_equals(api.method_getTypeEncoding(state.dealloc_method), dealloc_encoding)) {
        return false;
    }
    dealloc_fallback.store(dealloc, std::memory_order_release);
    return true;
}

ObjcId pak_factory_hook(ObjcId self, Selector command, ObjcId mapped_file) noexcept {
    const auto state = hook_state.load(std::memory_order_acquire);
    if (!state || !state->gate || !state->callbacks_ready.load(std::memory_order_acquire)) {
        const auto original = factory_fallback.load(std::memory_order_acquire);
        try {
            return original ? typed_imp<ObjectFn>(original)(self, command, mapped_file) : nullptr;
        } catch (...) {
            return nullptr;
        }
    }
    [[maybe_unused]] const auto call = state->gate->enter();
    const auto original = state->factory_original.wait();
    if (!original) return nullptr;
    const auto delegate = [&]() noexcept -> ObjcId {
        try {
            return typed_imp<ObjectFn>(original)(self, command, mapped_file);
        } catch (...) {
            return nullptr;
        }
    };
    const auto pak = delegate();
    if (!pak) return pak;

    try {
        const auto path = ObjcObjects(state->api).utf8_string(mapped_file);
        const auto container = path ? normalized_container(path) : RouteContainer::none;
        if (container == RouteContainer::none) {
            if (state->logger) {
                state->logger->write(LogSeverity::info,
                                     "pak route factory ignored pak=%p path=%s", pak,
                                     path ? path : "<unavailable>");
            }
            return pak;
        }
        const auto remembered = state->remember(pak, container);
        if (remembered == RememberResult::remembered) {
            if (state->logger) {
                state->logger->write(LogSeverity::info,
                                     "pak route factory pak=%p container=%s path=%s", pak,
                                     container_name(container), path);
            }
        } else if (state->logger) {
            const auto overflow = state->route_overflow_count.load(std::memory_order_relaxed);
            state->logger->write(
                LogSeverity::warning,
                "pak route factory rejected pak=%p container=%s reason=%s capacity=%u overflow=%u", pak,
                container_name(container),
                remembered == RememberResult::overflow ? "capacity" :
                remembered == RememberResult::duplicate ? "duplicate" : "ambiguous",
                static_cast<unsigned>(state->routes.size()), static_cast<unsigned>(overflow));
        }
    } catch (...) {
    }
    return pak;
}

ObjcId pak_item_hook(ObjcId self, Selector command, ObjcId resource) noexcept {
    const auto state = hook_state.load(std::memory_order_acquire);
    if (!state || !state->gate || !state->callbacks_ready.load(std::memory_order_acquire)) {
        const auto original = item_fallback.load(std::memory_order_acquire);
        try {
            return original ? typed_imp<ObjectFn>(original)(self, command, resource) : nullptr;
        } catch (...) {
            return nullptr;
        }
    }
    [[maybe_unused]] const auto call = state->gate->enter();
    const auto original = state->item_original.wait();
    if (!original) return nullptr;
    const auto delegate = [&]() noexcept -> ObjcId {
        try {
            return typed_imp<ObjectFn>(original)(self, command, resource);
        } catch (...) {
            return nullptr;
        }
    };
    const auto item = delegate();
    try {
        const auto path = ObjcObjects(state->api).utf8_string(resource);
        const auto resource_name = path ? path : "<unavailable>";
        if (state->logger) {
            state->logger->write(LogSeverity::info, "pak route lookup item=%p resource=%s",
                                 item, resource_name);
        }
        const auto parent = item && state->api.object_getIvar
            ? state->api.object_getIvar(item, state->parent_ivar) : nullptr;
        const auto container = state->container_for(parent);
        PakLookupScope::record_current(resource_name, container_directory(container));
        if (container == RouteContainer::none) {
            if (state->logger) {
                state->logger->write(LogSeverity::info,
                                     "pak route miss item=%p parent=%p resource=%s", item,
                                     parent, resource_name);
            }
        } else if (state->logger) {
            state->logger->write(LogSeverity::info,
                                 "pak route mapping item=%p parent=%p container=%s resource=%s",
                                 item, parent, container_name(container), resource_name);
        }
    } catch (...) {
    }
    return item;
}

void log_locale_fallback(const PakRouteObserver::State& state, const char* name,
                         std::string_view container, const char* reason) noexcept {
    if (!state.logger || !name || !reason) return;
    state.logger->write(LogSeverity::warning,
                        "pak item locale fallback name=%s container=%s reason=%s",
                        name, container.empty() ? "<unmapped>" : container.data(), reason);
}

ObjcId pak_item_data_hook(ObjcId self, Selector command) noexcept {
    const auto state = hook_state.load(std::memory_order_acquire);
    if (!state || !state->gate || !state->callbacks_ready.load(std::memory_order_acquire)) {
        const auto original = item_data_fallback.load(std::memory_order_acquire);
        try {
            return original ? typed_imp<NoArgObjectFn>(original)(self, command) : nullptr;
        } catch (...) {
            return nullptr;
        }
    }
    [[maybe_unused]] const auto call = state->gate->enter();
    const auto original = state->item_data_original.wait();
    if (!original) return nullptr;
    const auto delegate = [&]() noexcept -> ObjcId {
        try {
            return typed_imp<NoArgObjectFn>(original)(self, command);
        } catch (...) {
            return nullptr;
        }
    };
    const auto original_data = delegate();
    if (!call.extension_enabled() || !state->locale_enabled) return original_data;

    const char* name = nullptr;
    try {
        const auto parent = state->api.object_getIvar(self, state->parent_ivar);
        const auto name_object = state->api.object_getIvar(self, state->name_ivar);
        name = ObjcObjects(state->api).utf8_string(name_object);
        if (!name) return original_data;
        const auto request = normalize_locale_resource_request(name, std::nullopt);
        if (!request) return original_data;
        const auto container = container_directory(state->container_for(parent));
        if (!original_data) {
            log_locale_fallback(*state, name, container, "original_nil");
            return original_data;
        }
        if (container.empty()) {
            log_locale_fallback(*state, name, container, "unknown_container");
            return original_data;
        }
        const auto loaded = state->locale_loader.load(
            state->locale_loader.context, request->resource, request->type,
            state->locale_state->mode(), container);
        if (!loaded.bytes || loaded.bytes->empty() ||
            loaded.bytes->size() > (std::numeric_limits<std::uint32_t>::max)()) {
            log_locale_fallback(*state, name, container, "external_unavailable");
            return original_data;
        }
        const auto data = ObjcObjects(state->api).data_with_bytes(
            std::span<const std::byte>{*loaded.bytes});
        if (!data) {
            log_locale_fallback(*state, name, container, "nsdata_construction_failed");
            return original_data;
        }
        if (state->logger) {
            state->logger->write(LogSeverity::info,
                                 "pak item locale override name=%s container=%s bytes=%u",
                                 name, container.data(),
                                 static_cast<unsigned>(loaded.bytes->size()));
        }
        return data;
    } catch (...) {
        log_locale_fallback(*state, name, {}, "exception");
        return original_data;
    }
}

void pak_dealloc_hook(ObjcId self, Selector command) noexcept {
    const auto state = hook_state.load(std::memory_order_acquire);
    if (!state || !state->gate || !state->dealloc_enabled ||
        !state->callbacks_ready.load(std::memory_order_acquire)) {
        const auto original = dealloc_fallback.load(std::memory_order_acquire);
        try {
            if (original) typed_imp<DeallocFn>(original)(self, command);
        } catch (...) {
        }
        return;
    }
    const auto call = state->gate->enter();
    const auto original = state->dealloc_original.wait();
    if (!original) return;
    state->forget(self);
    try {
        typed_imp<DeallocFn>(original)(self, command);
    } catch (...) {
    }
}

bool stage_required_hooks(PakRouteObserver::State& state,
                          HookTransaction& transaction) noexcept {
    if (transaction.stage(state.factory_method, class_method_encoding,
                          callback_imp(&pak_factory_hook), state.factory_original) == nullptr ||
        transaction.stage(state.item_method, class_method_encoding,
                          callback_imp(&pak_item_hook), state.item_original) == nullptr) {
        return false;
    }
    return !state.locale_enabled ||
        transaction.stage(state.item_data_method, object_method_encoding,
                          callback_imp(&pak_item_data_hook), state.item_data_original) != nullptr;
}

}

PakLocaleLoader make_pak_locale_loader(const ExternalResourceStore& store) noexcept {
    return {
        &store,
        [](const void* context, std::string_view resource, std::string_view type,
           LocaleMode mode, std::string_view container) noexcept -> ResourceBytes {
            if (!context) return {};
            return static_cast<const ExternalResourceStore*>(context)->load_locale_json(
                resource, type, mode, container);
        }};
}

PakRouteObserver::PakRouteObserver(const RuntimeApi& api, Logger* logger) noexcept
    : PakRouteObserver(api, {}, nullptr, logger) {}

PakRouteObserver::PakRouteObserver(const RuntimeApi& api, PakLocaleLoader locale_loader,
                                   const LocaleState* locale_state, Logger* logger) noexcept {
    try {
        state_ = std::make_shared<State>(api, locale_loader, locale_state, logger);
    } catch (...) {
    }
}

bool PakRouteObserver::prepare(RuntimeBridge& bridge, HookGate& gate) noexcept {
    if (!state_) return false;
    try {
        std::lock_guard install_lock{hook_install_mutex};
        if (state_->prepared || state_->stage_started || state_->retired) return false;
        const auto& api = state_->api;
        if (!api.objc_getClass || !api.sel_registerName || !api.class_getInstanceMethod ||
            !api.method_getImplementation || !api.method_getTypeEncoding ||
            !api.method_setImplementation || !api.object_getClass ||
            !api.class_getInstanceVariable || !api.ivar_getOffset ||
            !api.object_getIvar || !api.class_getInstanceSize || !api.objc_msg_lookup) {
            return false;
        }

        const auto pak_class = api.objc_getClass("PAK");
        const auto search_class = api.objc_getClass("PAK_Search");
        const auto item_class = api.objc_getClass("PAK_Item");
        const auto factory_selector = bridge.selector("pakWithMemoryMappedFile:");
        const auto item_selector = bridge.selector("item:");
        const auto dealloc_selector = bridge.selector("dealloc");
        const auto data_selector = bridge.selector("data");
        const auto factory_method = bridge.class_method("PAK", factory_selector);
        const auto item_method = bridge.class_method("PAK_Search", item_selector);
        const auto parent_ivar = bridge.validated_ivar(item_class, "_parent");
        const bool locale_enabled = state_->locale_loader.load && state_->locale_state;
        const auto name_ivar = locale_enabled
            ? bridge.validated_ivar(item_class, "_name") : nullptr;
        const auto item_data_method = locale_enabled
            ? bridge.instance_method("PAK_Item", data_selector) : nullptr;
        if (!pak_class || !search_class || !item_class || !factory_selector || !item_selector ||
            !dealloc_selector || !factory_method || !item_method || !parent_ivar ||
            !encoding_equals(api.method_getTypeEncoding(factory_method), class_method_encoding) ||
            !encoding_equals(api.method_getTypeEncoding(item_method), class_method_encoding) ||
            (locale_enabled && (!data_selector || !name_ivar || !item_data_method ||
                !encoding_equals(api.method_getTypeEncoding(item_data_method),
                                 object_method_encoding)))) {
            return false;
        }

        const auto dealloc_method = api.class_getInstanceMethod(pak_class, dealloc_selector);
        const auto dealloc_implementation = dealloc_method
            ? api.method_getImplementation(dealloc_method) : nullptr;
        const bool dealloc_supported = dealloc_method && dealloc_implementation &&
            encoding_equals(api.method_getTypeEncoding(dealloc_method), dealloc_encoding) &&
            dealloc_implementation != callback_imp(&pak_dealloc_hook);

        state_->factory_method = factory_method;
        state_->item_method = item_method;
        state_->item_data_method = item_data_method;
        state_->dealloc_method = dealloc_supported ? dealloc_method : nullptr;
        state_->parent_ivar = parent_ivar;
        state_->name_ivar = name_ivar;
        state_->factory_selector = factory_selector;
        state_->item_selector = item_selector;
        state_->dealloc_selector = dealloc_selector;
        state_->dealloc_enabled = false;
        state_->locale_enabled = locale_enabled;
        state_->gate = &gate;
        std::shared_ptr<State> expected;
        if (!hook_state.compare_exchange_strong(expected, state_, std::memory_order_acq_rel)) {
            return false;
        }
        state_->prepared = true;
        if (!dealloc_supported && state_->logger) {
            state_->logger->write(LogSeverity::warning,
                                  "pak route observer dealloc cleanup unavailable");
        }
        return true;
    } catch (...) {
        auto installed = state_;
        hook_state.compare_exchange_strong(installed, nullptr, std::memory_order_acq_rel);
        return false;
    }
}

bool PakRouteObserver::stage() noexcept {
    if (!state_) return false;
    try {
        std::lock_guard install_lock{hook_install_mutex};
        if (!state_->prepared || state_->stage_started || state_->retired) return false;
        auto transaction = std::make_unique<HookTransaction>(state_->api);
        if (!publish_fallbacks_before_stage(*state_, state_->dealloc_method != nullptr)) {
            state_->prepared = false;
            state_->retired = true;
            auto installed = state_;
            hook_state.compare_exchange_strong(installed, nullptr, std::memory_order_acq_rel);
            return false;
        }
        if (!stage_required_hooks(*state_, *transaction)) {
            transaction->rollback();
            state_->prepared = false;
            state_->retired = true;
            state_->callbacks_ready.store(false, std::memory_order_release);
            auto installed = state_;
            hook_state.compare_exchange_strong(installed, nullptr, std::memory_order_acq_rel);
            return false;
        }

        if (state_->dealloc_method &&
            !transaction->stage(state_->dealloc_method, dealloc_encoding,
                                callback_imp(&pak_dealloc_hook), state_->dealloc_original)) {
            transaction->rollback();
            transaction = std::make_unique<HookTransaction>(state_->api);
            if (!publish_fallbacks_before_stage(*state_, false) ||
                !stage_required_hooks(*state_, *transaction)) {
                transaction->rollback();
                state_->prepared = false;
                state_->retired = true;
                state_->callbacks_ready.store(false, std::memory_order_release);
                auto installed = state_;
                hook_state.compare_exchange_strong(installed, nullptr, std::memory_order_acq_rel);
                return false;
            }
            if (state_->logger) {
                state_->logger->write(LogSeverity::warning,
                                      "pak route observer dealloc cleanup staging failed");
            }
        } else if (state_->dealloc_method) {
            state_->dealloc_enabled = true;
        }

        transaction->commit();
        state_->transaction = std::move(transaction);
        state_->stage_started = true;
        state_->callbacks_ready.store(true, std::memory_order_release);
        if (state_->logger) {
            state_->logger->write(LogSeverity::info,
                                  "pak route observer staged dealloc_cleanup=%s",
                                  state_->dealloc_enabled ? "enabled" : "disabled");
        }
        return true;
    } catch (...) {
        return false;
    }
}

bool PakRouteObserver::rollback() noexcept {
    if (!state_) return true;
    try {
        std::lock_guard install_lock{hook_install_mutex};
        if (state_->retired) return true;
        state_->callbacks_ready.store(false, std::memory_order_release);
        const bool rolled_back = !state_->transaction || state_->transaction->rollback();
        if (!rolled_back) return false;
        state_->stage_started = false;
        state_->retired = true;
        state_->prepared = false;
        return true;
    } catch (...) {
        return false;
    }
}

void PakRouteObserver::retire_after_rollback() noexcept {
    if (!state_) return;
    try {
        std::lock_guard install_lock{hook_install_mutex};
        if (!state_->retired) return;
        auto installed = state_;
        hook_state.compare_exchange_strong(installed, nullptr, std::memory_order_acq_rel);
    } catch (...) {
    }
}

}

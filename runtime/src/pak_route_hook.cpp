#include "pak_route_hook.h"
#include "story_refresh_hook.h"

#include "sfh/locale_pak.h"
#include "sfh/native_archive_io.h"
#include "sfh/objc_objects.h"
#include "sfh/runtime_util.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <string_view>
#include <shared_mutex>
#include <unordered_map>
#include <utility>
#include <vector>

namespace sfh {

std::optional<LocaleResourceRequest> normalize_locale_resource_request(
    std::string_view resource) noexcept {
    const auto dot = resource.rfind('.');
    if (dot == 0 || dot == std::string_view::npos) return std::nullopt;
    const auto type = resource.substr(dot + 1);
    if (type == "json" || type == "inkcontent" || type == "html")
        return LocaleResourceRequest{resource.substr(0, dot), type};
    return std::nullopt;
}

namespace {

constexpr std::string_view class_method_encoding{"@12@0:4@8"};
constexpr std::string_view object_method_encoding{"@8@0:4"};
constexpr std::string_view knot_init_encoding{"v12@0:4@8"};
constexpr std::string_view json_parse_encoding{"@20@0:4@8I12^@16"};
constexpr std::string_view no_copy_data_encoding{"@20@0:4^v8I12i16"};

constexpr std::array<std::string_view, 9> containers{
    "common.obb", "s1.obb", "s1_stub.obb", "s2.obb", "s2_stub.obb",
    "s3.obb", "s3_stub.obb", "s4.obb", "s4_stub.obb",
};
constexpr std::size_t max_routes = 64;

std::size_t container_index(std::string_view path) noexcept {
    const auto basename = path.substr(path.find_last_of("\\/") + 1);
    for (std::size_t i = 0; i < containers.size(); ++i) {
        const auto name = containers[i];
        if (name.size() == basename.size() && !_strnicmp(name.data(), basename.data(), name.size())) return i;
    }
    return containers.size();
}

using ObjectFn = ObjcId (*)(ObjcId, Selector, ObjcId);
using NoArgObjectFn = ObjcId (*)(ObjcId, Selector);
using KnotInitFn = void (*)(ObjcId, Selector, ObjcId);
using ClearStitchesFn = void (*)(ObjcId, Selector);
using JsonParseFn = ObjcId (*)(ObjcId, Selector, ObjcId, std::uint32_t, ObjcId*);
using NoCopyDataFn = ObjcId (*)(ObjcId, Selector, const void*, std::uint32_t, int);

struct StoryPair {
    std::string_view container;
    std::string_view name;
    std::string_view json;
    std::string_view ink;
};

constexpr std::array story_pairs{
    StoryPair{"s1_stub", "Sorcery1", "Sorcery1.json", "Sorcery1.inkcontent"},
    StoryPair{"s2_stub", "Sorcery2", "Sorcery2.json", "Sorcery2.inkcontent"},
    StoryPair{"s3_stub", "Sorcery3", "Sorcery3.json", "Sorcery3.inkcontent"},
    StoryPair{"s4_stub", "Sorcery4", "Sorcery4.json", "Sorcery4.inkcontent"},
};

constexpr std::size_t story_language(LocaleMode mode) noexcept {
    return mode == LocaleMode::zh ? 0 : 1;
}

struct StorySource {
    const PakRouteObserver::State* state{};
    std::size_t index{};
    LocaleMode mode{};
};

thread_local StorySource story_source;
thread_local StorySource knot_source;
thread_local bool refreshing_knot{};

}

struct PakRouteObserver::State {
    State(const RuntimeApi& api_value, PakLocaleLoader locale_loader_value,
          const LocaleState* locale_state_value, Logger* logger_value,
          std::shared_ptr<const LocalePak> pak_value)
        : api(api_value), locale_loader(locale_loader_value), locale_state(locale_state_value),
          logger(logger_value), overlay(std::move(pak_value)),
          cached(overlay ? overlay->cache_size : 0) {}

    ~State() {
        for (const auto& [self, root] : roots) {
            for (const auto& triple : root.languages) release_triple(triple);
        }
        for (const auto& entry : cached) objects.release(entry.data);
        for (const auto& story : stories) {
            for (const auto& pair : story.languages) {
                for (const auto data : pair) objects.release(data);
            }
        }
    }

    RuntimeApi api;
    ObjcObjects objects{api, ObjcObjects::Lookup::cached};
    PakLocaleLoader locale_loader;
    const LocaleState* locale_state{};
    Logger* logger{};
    std::shared_ptr<const LocalePak> overlay;
    struct CachedData {
        ObjcId data{};
        std::atomic_bool ready{};
    };
    struct CachedStory {
        // Members are JSON and ink, in that order.
        std::array<std::array<ObjcId, 2>, 2> languages{};
        bool checked_zh{};
    };
    using KnotTriple = std::array<ObjcId, 3>;
    struct RootKnot {
        std::size_t story{};
        LocaleMode active{};
        std::array<KnotTriple, 2> languages{};
    };
    std::vector<CachedData> cached;
    std::array<CachedStory, story_pairs.size()> stories{};
    std::mutex data_mutex;
    ObjcId nsdata_class{};
    Selector no_copy_selector{};
    NoCopyDataFn no_copy{};
    ObjcMethod factory_method{};
    ObjcMethod item_method{};
    ObjcMethod item_data_method{};
    Selector item_data_selector{};
    ObjcClass pak_class{};
    ObjcId search_class{};
    ObjectFn search_item{};
    ObjcIvar parent_ivar{};
    ObjcIvar name_ivar{};
    Selector item_selector{};
    OriginalImpSlot factory_original;
    OriginalImpSlot item_original;
    OriginalImpSlot item_data_original;
    ObjcClass knot_class{};
    ObjcMethod knot_init_method{};
    ObjcMethod knot_stitch_method{};
    ObjcMethod knot_block_method{};
    Selector knot_init_selector{};
    ObjcId json_class{};
    Selector json_selector{};
    JsonParseFn parse_json{};
    ObjcIvar knot_filename{};
    ObjcIvar knot_stitches{};
    std::array<std::ptrdiff_t, 3> knot_offsets{};
    Selector clear_stitches_selector{};
    OriginalImpSlot knot_init_original;
    OriginalImpSlot knot_stitch_original;
    OriginalImpSlot knot_block_original;
    std::recursive_mutex knot_mutex;
    std::unordered_map<ObjcId, RootKnot> roots;
    HookGate* gate{};
    std::shared_mutex route_mutex;
    std::unordered_map<ObjcId, std::size_t> routes;
    bool dealloc_enabled{};
    bool knots_prepared{};
    bool knot_enabled{};
    bool stage_started{};
    std::atomic_bool callbacks_ready{};

    ObjcId from_entry(const LocalePak& pak, std::size_t index, bool no_copy_required) const noexcept {
        const auto& entry = pak.entries[index];
        try {
            if (entry.codec == 0) {
                if (no_copy_required) {
                    if (!no_copy) return nullptr;
                    const auto data = no_copy(nsdata_class, no_copy_selector, entry.stored.data(), entry.size, 0);
                    // NSData with freeWhenDone:NO may outlive the hook. Keep lent views mapped until process exit.
                    if (data) pak.lent_to_game.store(true, std::memory_order_relaxed);
                    return data;
                }
                return objects.data_with_bytes(entry.stored);
            }
            auto buffer = std::make_unique_for_overwrite<std::byte[]>(entry.size);
            const std::span bytes{buffer.get(), entry.size};
            return zlib_decompress(entry.stored, bytes) ? objects.data_with_bytes(bytes) : nullptr;
        } catch (...) {
            return nullptr;
        }
    }

    ObjcId from_loose(std::string_view resource, std::string_view type,
                      LocaleMode mode, std::string_view container) const noexcept {
        if (!locale_loader.load) return nullptr;
        const auto loaded = locale_loader.load(locale_loader.context, resource, type, mode, container);
        if (!loaded.bytes || loaded.bytes->empty()) return nullptr;
        return objects.data_with_bytes(*loaded.bytes);
    }

    void load_zh_story(std::size_t index) {
        auto& cache = stories[index];
        if (cache.checked_zh) return;
        cache.checked_zh = true;
        const auto& story = story_pairs[index];
        const auto container = story.container;
        ObjcId json{};
        ObjcId ink{};
        if (!overlay) {
            json = from_loose(story.name, "json", LocaleMode::zh, container);
            if (json) ink = from_loose(story.name, "inkcontent", LocaleMode::zh, container);
        } else {
            // Read both entries from the same pak so the ranges match the ink offsets.
            for (const auto* pak : {overlay.get(), overlay->book_volume(story.container)}) {
                if (!pak) continue;
                const auto json_index = pak->find(container, story.json);
                const auto ink_index = pak->find(container, story.ink);
                if (json_index == pak->entries.size() || ink_index == pak->entries.size()) continue;
                json = from_entry(*pak, json_index, false);
                if (json) ink = from_entry(*pak, ink_index, true);
                break;
            }
        }
        if (!json || !ink) return;
        auto& pair = cache.languages[story_language(LocaleMode::zh)];
        pair = {objects.retain(json), objects.retain(ink)};
        if (pair[0] && pair[1]) return;
        for (const auto data : pair) objects.release(data);
        pair = {};
    }

    template <typename Delegate>
    ObjcId story_data(std::size_t index, bool is_json, LocaleMode mode, Delegate delegate) {
        const std::lock_guard lock{data_mutex};
        const std::size_t member = is_json ? 0 : 1;
        const auto& chinese = stories[index].languages[story_language(LocaleMode::zh)];
        if (mode == LocaleMode::zh) {
            load_zh_story(index);
            if (!chinese[member]) mode = LocaleMode::en;
        }
        auto& data = stories[index].languages[story_language(mode)][member];
        auto result = data;
        if (!result && mode == LocaleMode::en) {
            result = delegate();
            data = objects.retain(result);
        }
        if (result && is_json && knot_enabled && !refreshing_knot)
            story_source = {this, index, mode};
        return result;
    }

    bool prepare_knots(RuntimeBridge& bridge) noexcept;
    bool stage_knots(HookTransaction& transaction) noexcept;
    void remember_knot(ObjcId self, StorySource source);
    void forget_knot(ObjcId self) noexcept;
    void refresh_knot(ObjcId self, RootKnot& root, LocaleMode mode);
    std::array<ObjcId, 2> load_story_for_knot(std::size_t index, LocaleMode mode);
    KnotTriple read_triple(ObjcId self) const noexcept;
    bool retain_triple(KnotTriple value, KnotTriple& retained) const noexcept;
    void release_triple(const KnotTriple& triple) const noexcept;
    void write_triple(ObjcId self, const KnotTriple& retained) const noexcept;

    ObjcId entry_data(const LocalePak& pak, std::size_t index) {
        auto& cache = cached[pak.cache_offset + index];
        if (!cache.ready.load(std::memory_order_acquire)) {
            const std::lock_guard lock{data_mutex};
            if (!cache.ready.load(std::memory_order_relaxed)) {
                if (const auto data = from_entry(pak, index, false))
                    cache.data = objects.retain(data);
                cache.ready.store(true, std::memory_order_release);
            }
        }
        return cache.data;
    }

    std::string_view container_for(ObjcId item) {
        const auto parent = detail::objc_ivar(api, item, parent_ivar);
        if (!parent) return {};
        const std::shared_lock lock{route_mutex};
        const auto found = routes.find(parent);
        if (found == routes.end()) return {};
        const auto name = containers[found->second];
        return name.substr(0, name.size() - 4);
    }

    std::optional<ObjcId> overlay_data(std::string_view container, std::string_view name) {
        for (const auto* pak : {overlay.get(), overlay->book_volume(container)}) {
            if (!pak) continue;
            const auto index = pak->find(container, name);
            if (index != pak->entries.size()) return entry_data(*pak, index);
        }
        return std::nullopt;
    }

    ObjcId find_item(const char* path) const {
        if (!search_item || !search_class) return nullptr;
        const auto name = objects.string_with_utf8(path);
        return name ? search_item(search_class, item_selector, name) : nullptr;
    }
};

namespace {

HookStateSlot<PakRouteObserver::State> hook_state;

HookSlot factory_fallback;
HookSlot item_fallback;
HookSlot item_data_fallback;
HookSlot knot_init_fallback;
HookSlot knot_stitch_fallback;
HookSlot knot_block_fallback;
LocaleDeallocHook pak_cleanup;
LocaleDeallocHook knot_cleanup;

void refresh_pak_roots(void* context, LocaleMode mode) noexcept try {
    const auto state = hook_state.acquire();
    if (!state || state.get() != context || !state->callbacks_ready.load(std::memory_order_acquire)) return;
    const auto call = state->gate->enter();
    if (!call.extension_enabled() || !state->knot_enabled) return;
    const std::lock_guard lock{state->knot_mutex};
    for (auto& [self, root] : state->roots) state->refresh_knot(self, root, mode);
} catch (...) {
}

template<class... Args>
ObjcId call_original(Imp imp, ObjcId self, Selector command, Args... args) noexcept try {
    using Function = ObjcId (*)(ObjcId, Selector, Args...);
    return imp ? typed_imp<Function>(imp)(self, command, args...) : nullptr;
} catch (...) {
    return nullptr;
}

ObjcId pak_factory_hook(ObjcId self, Selector command, ObjcId mapped_file) noexcept {
    const auto state = hook_state.acquire();
    if (!state || !state->callbacks_ready) return call_original(factory_fallback.load(), self, command, mapped_file);
    [[maybe_unused]] const auto call = state->gate->enter();
    const auto pak = call_original(state->factory_original.wait(), self, command, mapped_file);
    if (!pak || !state->dealloc_enabled) return pak;

    try {
        const auto path = state->objects.utf8_string(mapped_file);
        const auto index = container_index(path ? path : "");
        if (index == containers.size()) {
            if (state->logger) {
                state->logger->write(LogSeverity::info,
                                     "pak route factory ignored pak=%p path=%s", pak,
                                     path ? path : "<unavailable>");
            }
            return pak;
        }
        const auto container = containers[index];
        const char* rejected = nullptr;
        {
            std::unique_lock lock{state->route_mutex};
            const auto found = state->routes.find(pak);
            if (found != state->routes.end()) {
                rejected = found->second == index ? "duplicate" : "ambiguous";
            } else if (state->routes.size() < max_routes) {
                state->routes.emplace(pak, index);
            } else {
                rejected = "capacity";
            }
        }
        if (!rejected) {
            if (state->logger) state->logger->write(LogSeverity::info,
                "pak route factory pak=%p container=%s path=%s", pak, container.data(), path);
        } else if (state->logger) {
            state->logger->write(LogSeverity::warning,
                "pak route factory rejected pak=%p container=%s reason=%s capacity=%u", pak,
                container.data(), rejected, static_cast<unsigned>(max_routes));
        }
    } catch (...) {
    }
    return pak;
}

ObjcId pak_item_hook(ObjcId self, Selector command, ObjcId resource) noexcept {
    const auto state = hook_state.acquire();
    if (!state || !state->callbacks_ready) return call_original(item_fallback.load(), self, command, resource);
    [[maybe_unused]] const auto call = state->gate->enter();
    const auto item = call_original(state->item_original.wait(), self, command, resource);
    try {
        const auto path = state->objects.utf8_string(resource);
        const auto resource_name = path ? path : "<unavailable>";
        const auto parent = detail::objc_ivar(state->api, item, state->parent_ivar);
        const auto container = state->container_for(item);
        state->logger->write(LogSeverity::info, "pak route lookup item=%p resource=%s", item, resource_name);
        if (container.empty()) {
            state->logger->write(LogSeverity::info, "pak route miss item=%p parent=%p resource=%s", item, parent, resource_name);
        } else {
            state->logger->write(LogSeverity::info,
                                 "pak route mapping item=%p parent=%p container=%.*s.obb resource=%s",
                                 item, parent, static_cast<int>(container.size()), container.data(), resource_name);
        }
    } catch (...) {
    }
    return item;
}

void log_locale_fallback(const PakRouteObserver::State& state, const char* name,
                         std::string_view container, const char* reason) noexcept {
    if (!state.logger || !name || !reason) return;
    if (container.empty()) container = "<unmapped>";
    state.logger->write(LogSeverity::warning,
                        "pak item locale fallback name=%s container=%.*s reason=%s",
                        name, static_cast<int>(container.size()), container.data(), reason);
}

ObjcId pak_item_data_hook(ObjcId self, Selector command) noexcept {
    const auto state = hook_state.acquire();
    if (!state || !state->callbacks_ready) return call_original(item_data_fallback.load(), self, command);
    const auto call = state->gate->enter();
    const auto delegate = [&] { return call_original(state->item_data_original.wait(), self, command); };
    if (!call.extension_enabled()) return delegate();

    const char* name = nullptr;
    try {
        const auto name_object = detail::objc_ivar(state->api, self, state->name_ivar);
        name = state->objects.utf8_string(name_object);
        if (!name) return delegate();
        const auto request = normalize_locale_resource_request(name);
        if (!request) return delegate();
        const auto container = state->container_for(self);
        if (container.empty()) {
            log_locale_fallback(*state, name, container, "unknown_container");
            return delegate();
        }
        const auto mode = state->locale_state->mode();
        for (std::size_t index = 0; index < story_pairs.size(); ++index) {
            const auto& pair = story_pairs[index];
            if (container == pair.container && (name == pair.json || name == pair.ink)) {
                const auto story_mode = knot_source.state == state.get() && knot_source.index == index
                    ? knot_source.mode : mode;
                return state->story_data(index, name == pair.json, story_mode, delegate);
            }
        }
        if (state->overlay && mode == LocaleMode::zh) {
            if (const auto data = state->overlay_data(container, name)) return *data ? *data : delegate();
        }
        const auto data = state->from_loose(request->resource, request->type, mode, container);
        if (data && state->logger)
            state->logger->write(LogSeverity::info, "pak item locale override name=%s container=%.*s",
                                 name, static_cast<int>(container.size()), container.data());
        return data ? data : delegate();
    } catch (...) {
        log_locale_fallback(*state, name, {}, "exception");
        return delegate();
    }
}

void pak_dealloc_hook(ObjcId self, Selector command) noexcept {
    const auto state = hook_state.acquire();
    if (state) {
        const std::unique_lock lock{state->route_mutex};
        state->routes.erase(self);
    }
    pak_cleanup.forward(self, command);
}

void knot_dealloc_hook(ObjcId self, Selector command) noexcept {
    const auto state = hook_state.acquire();
    if (state) state->forget_knot(self);
    knot_cleanup.forward(self, command);
}

void knot_init_hook(ObjcId self, Selector command, ObjcId dictionary) noexcept {
    try {
        const auto state = hook_state.acquire();
        const auto original = knot_init_fallback.load();
        if (!original) return;
        if (!state || !state->callbacks_ready.load(std::memory_order_acquire)) {
            typed_imp<KnotInitFn>(original)(self, command, dictionary);
            return;
        }
        const auto call = state->gate->enter();
        const auto source = story_source;
        typed_imp<KnotInitFn>(original)(self, command, dictionary);
        if (call.extension_enabled() && state->knot_enabled && !refreshing_knot)
            state->remember_knot(self, source);
    } catch (...) {
    }
}

ObjcId knot_lookup(ObjcId self, Selector command, ObjcId name, const HookSlot& fallback) noexcept {
    const auto original = fallback.load();
    if (!original) return nullptr;
    const auto delegate = [&]() { return typed_imp<ObjectFn>(original)(self, command, name); };
    try {
        const auto state = hook_state.acquire();
        if (!state || !state->callbacks_ready.load(std::memory_order_acquire) ||
            !state->knot_enabled || refreshing_knot) return delegate();
        const auto call = state->gate->enter();
        if (!call.extension_enabled()) return delegate();
        const std::lock_guard lock{state->knot_mutex};
        const auto root = state->roots.find(self);
        if (root == state->roots.end()) return delegate();
        try {
            state->refresh_knot(self, root->second, state->locale_state->mode());
        } catch (...) {
        }
        struct RestoreSource {
            StorySource previous = knot_source;
            ~RestoreSource() { knot_source = previous; }
        } restore;
        knot_source = {state.get(), root->second.story, root->second.active};
        return delegate();
    } catch (...) {
        return nullptr;
    }
}

ObjcId knot_stitch_hook(ObjcId self, Selector command, ObjcId name) noexcept {
    return knot_lookup(self, command, name, knot_stitch_fallback);
}

ObjcId knot_block_hook(ObjcId self, Selector command, ObjcId name) noexcept {
    return knot_lookup(self, command, name, knot_block_fallback);
}
bool stage_method(const RuntimeApi& api, HookTransaction& transaction, ObjcMethod method,
                  std::string_view encoding, Imp hook, HookSlot& fallback, OriginalImpSlot& original) {
    const auto imp = api.method_getImplementation(method);
    if (!imp || imp == hook || !encoding_equals(api.method_getTypeEncoding(method), encoding)) return false;
    fallback.store(imp);
    return transaction.stage(method, encoding, hook, original, imp) != nullptr;
}
}

bool PakRouteObserver::State::prepare_knots(RuntimeBridge& bridge) noexcept {
    if (!api.ivar_getTypeEncoding) return false;
    knot_class = api.objc_getClass("INKKnot");
    if (!knot_class) return false;
    knot_filename = detail::objc_ivar(api, knot_class, "_indexedContentFilename");
    knot_stitches = detail::objc_ivar(api, knot_class, "_stitches");
    if (!knot_filename || !knot_stitches) return false;
    constexpr std::array names{"_buildingBlocks", "_indexedContent", "_indexedStitchRanges"};
    for (std::size_t index = 0; index < names.size(); ++index) {
        const auto ivar = detail::objc_ivar(api, knot_class, names[index]);
        if (!ivar) return false;
        knot_offsets[index] = api.ivar_getOffset(ivar);
    }
    knot_init_selector = bridge.selector("commonInitWithDictionary:");
    knot_init_method = bridge.instance_method("INKKnot", knot_init_selector);
    knot_stitch_method = bridge.instance_method("INKKnot", bridge.selector("stitchNamed:"));
    knot_block_method = bridge.instance_method("INKKnot", bridge.selector("buildingBlockWithName:"));
    clear_stitches_selector = bridge.selector("removeAllObjects");
    json_selector = bridge.selector("JSONObjectWithData:options:error:");
    const auto json_method = bridge.class_method("NSJSONSerialization", json_selector);
    if (!json_method || !encoding_equals(api.method_getTypeEncoding(json_method), json_parse_encoding))
        return false;
    parse_json = typed_imp<JsonParseFn>(api.method_getImplementation(json_method));
    json_class = reinterpret_cast<ObjcId>(api.objc_getClass("NSJSONSerialization"));
    return parse_json && json_class && knot_init_method && knot_stitch_method && knot_block_method &&
        clear_stitches_selector;
}

bool PakRouteObserver::State::stage_knots(HookTransaction& transaction) noexcept {
    return knot_cleanup.stage(api, transaction, knot_class, callback_imp(&knot_dealloc_hook)) &&
        stage_method(api, transaction, knot_init_method, knot_init_encoding,
                     callback_imp(&knot_init_hook), knot_init_fallback, knot_init_original) &&
        stage_method(api, transaction, knot_stitch_method, class_method_encoding,
                     callback_imp(&knot_stitch_hook), knot_stitch_fallback, knot_stitch_original) &&
        stage_method(api, transaction, knot_block_method, class_method_encoding,
                     callback_imp(&knot_block_hook), knot_block_fallback, knot_block_original);
}

PakRouteObserver::State::KnotTriple PakRouteObserver::State::read_triple(ObjcId self) const noexcept {
    KnotTriple result{};
    for (std::size_t index = 0; index < result.size(); ++index) {
        const auto* slot = reinterpret_cast<const std::byte*>(self) + knot_offsets[index];
        std::memcpy(&result[index], slot, sizeof(ObjcId));
    }
    return result;
}

bool PakRouteObserver::State::retain_triple(KnotTriple value, KnotTriple& retained) const noexcept {
    KnotTriple owned{};
    for (std::size_t index = 0; index < value.size(); ++index) {
        if (!value[index]) continue;
        owned[index] = objects.retain(value[index]);
        if (!owned[index]) {
            release_triple(owned);
            return false;
        }
    }
    retained = owned;
    return true;
}

void PakRouteObserver::State::release_triple(const KnotTriple& triple) const noexcept {
    for (const auto object : triple) objects.release(object);
}

void PakRouteObserver::State::write_triple(ObjcId self, const KnotTriple& retained) const noexcept {
    const auto previous = read_triple(self);
    for (std::size_t index = 0; index < retained.size(); ++index) {
        auto* slot = reinterpret_cast<std::byte*>(self) + knot_offsets[index];
        std::memcpy(slot, &retained[index], sizeof(ObjcId));
    }
    release_triple(previous);
}

void PakRouteObserver::State::remember_knot(ObjcId self, StorySource source) {
    if (!self || api.object_getClass(self) != knot_class) return;
    const auto name = objects.utf8_string(detail::objc_ivar(api, self, knot_filename));
    if (!name) return;
    const auto found = std::find_if(story_pairs.begin(), story_pairs.end(),
                                    [&](const StoryPair& pair) { return pair.ink == name; });
    if (found == story_pairs.end()) return;
    const auto index = static_cast<std::size_t>(found - story_pairs.begin());
    if (source.state == this && source.index == index) story_source = {};
    const std::lock_guard lock{knot_mutex};
    const auto [root, inserted] = roots.try_emplace(self);
    if (!inserted) return;
    auto& tracked = root->second;
    tracked.story = index;
    tracked.active = source.state == this && source.index == index ? source.mode : locale_state->mode();
    const auto triple = read_triple(self);
    if (!triple[2] || !retain_triple(triple, tracked.languages[story_language(tracked.active)]))
        roots.erase(root);
}

void PakRouteObserver::State::forget_knot(ObjcId self) noexcept {
    const std::lock_guard lock{knot_mutex};
    auto root = roots.extract(self);
    if (root.empty()) return;
    for (const auto& triple : root.mapped().languages) release_triple(triple);
}

std::array<ObjcId, 2> PakRouteObserver::State::load_story_for_knot(std::size_t index, LocaleMode mode) {
    const std::lock_guard lock{data_mutex};
    auto& pair = stories[index].languages[story_language(mode)];
    if (mode == LocaleMode::zh) {
        load_zh_story(index);
    } else {
        const auto& story = story_pairs[index];
        const std::array members{story.json, story.ink};
        const auto original = typed_imp<NoArgObjectFn>(item_data_original.wait());
        for (std::size_t member = 0; original && member < members.size(); ++member) {
            if (pair[member]) continue;
            const auto item = find_item(members[member].data());
            if (container_for(item) == story.container)
                pair[member] = objects.retain(original(item, item_data_selector));
        }
    }
    return pair;
}

void PakRouteObserver::State::refresh_knot(ObjcId self, RootKnot& root, LocaleMode mode) {
    if (root.active == mode || refreshing_knot) return;
    const ReentrancyGuard guard{refreshing_knot};
    const auto stitches = detail::objc_ivar(api, self, knot_stitches);
    const auto cls = stitches ? api.object_getClass(stitches) : nullptr;
    const auto method = cls ? api.class_getInstanceMethod(cls, clear_stitches_selector) : nullptr;
    if (!method || !encoding_equals(api.method_getTypeEncoding(method), "v8@0:4")) return;
    const auto clear = typed_imp<ClearStitchesFn>(api.method_getImplementation(method));
    if (!clear) return;

    auto& target = root.languages[story_language(mode)];
    if (!target[1]) {
        const auto pair = load_story_for_knot(root.story, mode);
        if (!pair[0] || !pair[1]) return;
        if (target[2]) {
            target[1] = objects.retain(pair[1]);
        } else {
            const auto dictionary = parse_json(json_class, json_selector, pair[0], 0, nullptr);
            if (!dictionary) return;
            const auto temporary = objects.alloc(knot_class);
            if (!temporary) return;
            const auto release = [&](auto* object) { objects.release(object); };
            const std::unique_ptr<objc_object, decltype(release)> owned{temporary, release};
            const auto init = typed_imp<KnotInitFn>(knot_init_original.wait());
            init(temporary, knot_init_selector, dictionary);
            const auto filename = objects.utf8_string(detail::objc_ivar(api, temporary, knot_filename));
            if (!filename || story_pairs[root.story].ink != filename) return;
            auto triple = read_triple(temporary);
            triple[1] = pair[1];
            if (!triple[2] || !retain_triple(triple, target)) return;
        }
    }
    if (!target[1]) return;
    KnotTriple retained{};
    if (!retain_triple(target, retained)) return;
    try {
        clear(stitches, clear_stitches_selector);
    } catch (...) {
        release_triple(retained);
        return;
    }
    write_triple(self, retained);
    root.active = mode;
}

Logger* PakRouteObserver::logger() const noexcept { return state_->logger; }
const RuntimeApi& PakRouteObserver::api() const noexcept { return state_->api; }
HookGate& PakRouteObserver::gate() const noexcept { return *state_->gate; }
std::recursive_mutex& PakRouteObserver::knot_mutex() const noexcept { return state_->knot_mutex; }
ObjcId PakRouteObserver::find_item(const char* path) const { return state_->find_item(path); }
std::string_view PakRouteObserver::container_for_item(ObjcId item) const { return state_->container_for(item); }

const LocaleState* PakRouteObserver::story_locale() const noexcept {
    return state_ && state_->gate && state_->knots_prepared ? state_->locale_state : nullptr;
}

bool PakRouteObserver::knots_enabled() const noexcept {
    return state_ && state_->callbacks_ready && state_->knot_enabled;
}

std::optional<bool> PakRouteObserver::ready_roots(LocaleMode mode) const noexcept {
    for (const auto& [self, root] : state_->roots) {
        if (root.active != mode) return std::nullopt;
    }
    return !state_->roots.empty();
}

std::pair<ObjcId, ObjcId> PakRouteObserver::json_pair(ObjcId item, std::string_view container,
                                                      const char* resource) const {
    auto& state = *state_;
    const auto zh = state.overlay ? state.overlay_data(container, std::string(resource) + ".json").value_or(nullptr)
                                  : state.from_loose(resource, "json", LocaleMode::zh, container);
    if (!zh) return {};
    const auto en = typed_imp<NoArgObjectFn>(state.item_data_original.wait())(item, state.item_data_selector);
    if (!en) return {};
    return {state.parse_json(state.json_class, state.json_selector, en, 0, nullptr),
            state.parse_json(state.json_class, state.json_selector, zh, 0, nullptr)};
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
                                   const LocaleState* locale_state, Logger* logger,
                                   std::shared_ptr<const LocalePak> pak) noexcept {
    try {
        state_ = std::make_shared<State>(api, locale_loader, locale_state, logger, std::move(pak));
    } catch (...) {
    }
}

PakRouteObserver::~PakRouteObserver() {
    retire_after_rollback();
}

bool PakRouteObserver::prepare(RuntimeBridge& bridge, HookGate& gate) noexcept try {
    std::lock_guard install_lock{install_mutex};
    if (!state_ || state_->gate) return false;
    auto& state = *state_;
    const auto& api = state.api;
    if (!api.objc_getClass || !api.sel_registerName || !api.class_getInstanceMethod ||
        !api.method_getImplementation || !api.method_getTypeEncoding ||
        !api.method_setImplementation || !api.object_getClass ||
        !api.class_getInstanceVariable || !api.ivar_getOffset ||
        !api.object_getIvar || !api.class_getInstanceSize || !api.objc_msg_lookup) {
        return false;
    }

    state.pak_class = api.objc_getClass("PAK");
    const auto item_class = api.objc_getClass("PAK_Item");
    state.parent_ivar = bridge.validated_ivar(item_class, "_parent");
    state.factory_method = bridge.class_method("PAK", bridge.selector("pakWithMemoryMappedFile:"));
    const auto matches = [&](ObjcMethod method, std::string_view encoding) {
        return method && encoding_equals(api.method_getTypeEncoding(method), encoding);
    };
    if (!state.pak_class || !state.parent_ivar || !matches(state.factory_method, class_method_encoding)) return false;
    state.item_selector = bridge.selector("item:");
    const auto item = bridge.class_method("PAK_Search", state.item_selector);
    if (matches(item, class_method_encoding)) {
        state.search_item = typed_imp<ObjectFn>(api.method_getImplementation(item));
        state.search_class = reinterpret_cast<ObjcId>(api.objc_getClass("PAK_Search"));
        if (state.logger) state.item_method = item;
    } else if (state.logger) return false;
    if ((state.overlay || state.locale_loader.load) && state.locale_state) {
        state.name_ivar = bridge.validated_ivar(item_class, "_name");
        state.item_data_selector = bridge.selector("data");
        state.item_data_method = bridge.instance_method("PAK_Item", state.item_data_selector);
        if (!state.name_ivar || !matches(state.item_data_method, object_method_encoding)) return false;
        state.knots_prepared = state.prepare_knots(bridge);
        if (!state.knots_prepared && state.logger)
            state.logger->write(LogSeverity::warning, "INKKnot locale ABI unavailable");
    }
    if (state.overlay) {
        const auto selector = bridge.selector("dataWithBytesNoCopy:length:freeWhenDone:");
        const auto method = bridge.class_method("NSData", selector);
        if (matches(method, no_copy_data_encoding)) {
            state.no_copy = typed_imp<NoCopyDataFn>(api.method_getImplementation(method));
            state.no_copy_selector = selector;
            state.nsdata_class = reinterpret_cast<ObjcId>(api.objc_getClass("NSData"));
        }
    }
    if (!hook_state.install(state_)) return false;
    if (state.knots_prepared && !state.locale_state->register_refresh_listener(
            &state, &refresh_pak_roots, RefreshPhase::data_reload)) {
        hook_state.clear(&state);
        return false;
    }
    state.gate = &gate;
    return true;
} catch (...) {
    return false;
}

bool PakRouteObserver::stage(HookTransaction& transaction) noexcept try {
    std::lock_guard install_lock{install_mutex};
    if (!state_ || !state_->gate || state_->stage_started) return false;
    auto& state = *state_;
    state.stage_started = true;
    const auto checkpoint = transaction.checkpoint();
    const auto cancel = [&] {
        if (transaction.rollback_to(checkpoint)) state.stage_started = false;
        return false;
    };
    if (!stage_method(state.api, transaction, state.factory_method, class_method_encoding,
                      callback_imp(&pak_factory_hook), factory_fallback, state.factory_original)) return cancel();
    if (state.item_method && !stage_method(state.api, transaction, state.item_method, class_method_encoding,
                      callback_imp(&pak_item_hook), item_fallback, state.item_original)) return cancel();
    if (state.item_data_method && !stage_method(state.api, transaction, state.item_data_method, object_method_encoding,
                      callback_imp(&pak_item_data_hook), item_data_fallback, state.item_data_original)) return cancel();
    const auto dealloc_checkpoint = transaction.checkpoint();
    state.dealloc_enabled = pak_cleanup.stage(state.api, transaction, state.pak_class, callback_imp(&pak_dealloc_hook));
    if (!state.dealloc_enabled && !transaction.rollback_to(dealloc_checkpoint)) return cancel();
    if (state.dealloc_enabled && state.knots_prepared) {
        const auto knot_checkpoint = transaction.checkpoint();
        state.knot_enabled = state.stage_knots(transaction);
        if (!state.knot_enabled && !transaction.rollback_to(knot_checkpoint)) return cancel();
    }
    state.callbacks_ready = true;
    if (state.logger) state.logger->write(LogSeverity::info, "pak route observer staged dealloc_cleanup=%s",
                                         state.dealloc_enabled ? "enabled" : "disabled");
    return true;
} catch (...) {
    return false;
}

void PakRouteObserver::retire_after_rollback() noexcept {
    std::lock_guard install_lock{install_mutex};
    if (!state_ || !state_->gate) return;
    if (story_) story_->retire_locked();
    state_->callbacks_ready = false;
    if (state_->knots_prepared) state_->locale_state->unregister_refresh_listener(state_.get());
    hook_state.clear(state_.get());
    if (story_source.state == state_.get()) story_source = {};
    state_.reset();
}

}

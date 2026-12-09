#include "pak_route_hook.h"
#include "resource_hook.h"

#include "sfh/objc_objects.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <string_view>
#include <vector>

namespace sfh {

namespace {

constexpr std::string_view class_method_encoding{"@12@0:4@8"};
constexpr std::string_view object_method_encoding{"@8@0:4"};
constexpr std::string_view dealloc_encoding{"v8@0:4"};
constexpr std::string_view no_copy_data_encoding{"@20@0:4^v8I12i16"};
constexpr std::size_t pak_header_size = 16;
constexpr std::size_t pak_entry_size = 24;
constexpr std::size_t max_pak_size = 128 * 1024 * 1024;
constexpr std::size_t max_pak_entries = 4096;
constexpr std::size_t max_pak_key = 255;
constexpr std::uint32_t raw_codec = 0;
constexpr std::uint32_t zlib_codec = 1;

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

std::size_t align_payload(std::size_t offset) noexcept {
    return (offset + 15) & ~std::size_t{15};
}

std::uint32_t read_u32(std::span<const std::byte> bytes, std::size_t offset) noexcept {
    std::uint32_t value{};
    std::memcpy(&value, bytes.data() + offset, sizeof(value));
    return value;
}

bool valid_pak_key(std::string_view key) noexcept {
    if (key.empty() || key.size() > max_pak_key) return false;
    const auto slash = key.find('/');
    if (slash != std::string_view::npos) {
        constexpr std::array containers{
            RouteContainer::common, RouteContainer::s1, RouteContainer::s2,
            RouteContainer::s1_stub, RouteContainer::s2_stub,
            RouteContainer::s3_stub, RouteContainer::s4_stub,
        };
        if (std::none_of(containers.begin(), containers.end(), [&](RouteContainer item) {
                return container_directory(item) == key.substr(0, slash);
            })) return false;
    }
    while (true) {
        const auto next = key.find('/');
        const auto part = key.substr(0, next);
        if (part.empty() || part.front() == '.' || part.back() == '.') return false;
        for (const char c : part) {
            if (!(c >= 'A' && c <= 'Z') && !(c >= 'a' && c <= 'z') &&
                !(c >= '0' && c <= '9') && c != '_' && c != '-' && c != '.') return false;
        }
        if (next == std::string_view::npos) return true;
        key.remove_prefix(next + 1);
    }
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
using NoCopyDataFn = ObjcId (*)(ObjcId, Selector, const void*, std::uint32_t, int);
using ZlibUncompress = int(__cdecl*)(unsigned char*, unsigned long*,
                                     const unsigned char*, unsigned long);

struct StoryPair {
    std::string_view container;
    std::string_view name;
    std::string_view json;
    std::string_view ink;
};

constexpr std::array story_pairs{
    StoryPair{"s1_stub", "Sorcery1", "Sorcery1.json", "Sorcery1.inkcontent"},
    StoryPair{"s2_stub", "Sorcery2", "Sorcery2.json", "Sorcery2.inkcontent"},
};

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

class LocalePak {
public:
    struct Entry {
        std::string_view key;
        std::span<const std::byte> stored;
        std::uint32_t size{};
        std::uint32_t codec{};
    };

    ~LocalePak() {
        if (!view.empty() && !lent_to_game.load(std::memory_order_relaxed))
            UnmapViewOfFile(view.data());
    }

    bool read_directory() {
        if (view.size() < pak_header_size ||
            std::memcmp(view.data(), "SFHPAK01", 8) != 0) return false;
        const auto count = read_u32(view, 8);
        const auto data_start = read_u32(view, 12);
        if (count > max_pak_entries) return false;
        std::size_t key_cursor = pak_header_size + count * pak_entry_size;
        if (key_cursor > data_start || data_start > view.size()) return false;

        entries.reserve(count);
        std::size_t data_cursor = data_start;
        std::size_t decoded_total = 0;
        std::string_view last_key;
        for (std::size_t index = 0; index < count; ++index) {
            const auto row = pak_header_size + index * pak_entry_size;
            const auto key_offset = read_u32(view, row);
            const auto key_size = read_u32(view, row + 4);
            const auto offset = read_u32(view, row + 8);
            const auto stored_size = read_u32(view, row + 12);
            const auto size = read_u32(view, row + 16);
            const auto codec = read_u32(view, row + 20);
            if (key_offset != key_cursor || !key_size || key_size > data_start - key_cursor ||
                offset != align_payload(data_cursor) || offset > view.size() ||
                !stored_size || stored_size > view.size() - offset ||
                !size || size > max_pak_size - decoded_total) return false;
            const std::string_view key{
                reinterpret_cast<const char*>(view.data() + key_offset), key_size};
            if (key <= last_key || !valid_pak_key(key)) return false;
            const bool requires_raw = key.ends_with(".inkcontent") || key == "runtime-layouts.rlb";
            if ((codec == raw_codec && stored_size != size) ||
                (codec == zlib_codec && requires_raw) || codec > zlib_codec) return false;

            entries.push_back({key, view.subspan(offset, stored_size), size, codec});
            last_key = key;
            key_cursor += key_size;
            data_cursor = offset + stored_size;
            decoded_total += size;
        }
        return data_start == align_payload(key_cursor) && data_cursor == view.size();
    }

    std::size_t find(std::string_view key) const noexcept {
        const auto found = std::lower_bound(entries.begin(), entries.end(), key,
            [](const Entry& entry, std::string_view name) { return entry.key < name; });
        if (found == entries.end() || found->key != key) return entries.size();
        return static_cast<std::size_t>(found - entries.begin());
    }

    std::size_t find(std::string_view container, std::string_view name) const noexcept {
        if (name.size() > max_pak_key - container.size() - 1) return entries.size();
        std::array<char, max_pak_key> key;
        std::memcpy(key.data(), container.data(), container.size());
        key[container.size()] = '/';
        std::memcpy(key.data() + container.size() + 1, name.data(), name.size());
        return find({key.data(), container.size() + 1 + name.size()});
    }

    static bool decompress(const Entry& entry, std::span<std::byte> output) noexcept {
        const auto zlib = GetModuleHandleW(L"zlib1.dll");
        const auto uncompress = zlib
            ? std::bit_cast<ZlibUncompress>(GetProcAddress(zlib, "uncompress")) : nullptr;
        if (!uncompress) return false;
        auto size = static_cast<unsigned long>(output.size());
        const int result = uncompress(reinterpret_cast<unsigned char*>(output.data()), &size,
            reinterpret_cast<const unsigned char*>(entry.stored.data()),
            static_cast<unsigned long>(entry.stored.size()));
        return result == 0 && size == entry.size;
    }

    std::span<const std::byte> view;
    std::vector<Entry> entries;
    // NSData with freeWhenDone:NO may outlive the hook. The game opens one
    // archive per process, so keep views lent to it mapped until process exit.
    mutable std::atomic_bool lent_to_game{};
};

std::shared_ptr<const LocalePak> open_locale_pak(const std::filesystem::path& path) noexcept {
    try {
        auto pak = std::make_shared<LocalePak>();
        const auto file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE,
                                      nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE) return {};
        LARGE_INTEGER size{};
        HANDLE mapping{};
        if (GetFileSizeEx(file, &size) && size.QuadPart >= static_cast<LONGLONG>(pak_header_size) &&
            size.QuadPart <= static_cast<LONGLONG>(max_pak_size)) {
            mapping = CreateFileMappingW(file, nullptr, PAGE_READONLY, 0, 0, nullptr);
        }
        CloseHandle(file);
        if (!mapping) return {};
        const auto* view = static_cast<const std::byte*>(
            MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, 0));
        CloseHandle(mapping);
        if (!view) return {};
        pak->view = {view, static_cast<std::size_t>(size.QuadPart)};
        return pak->read_directory() ? std::move(pak) : nullptr;
    } catch (...) {
        return {};
    }
}

LocalePakBytes read_locale_pak_metadata(const std::shared_ptr<const LocalePak>& pak,
                                       std::string_view name) noexcept {
    if (!pak || name.find('/') != std::string_view::npos) return {};
    const auto index = pak->find(name);
    if (index == pak->entries.size()) return {};
    const auto& entry = pak->entries[index];
    if (entry.codec == raw_codec) return {pak, entry.stored};
    try {
        auto decoded = std::make_shared_for_overwrite<std::byte[]>(entry.size);
        const std::span bytes{decoded.get(), entry.size};
        if (!LocalePak::decompress(entry, bytes)) return {};
        return {std::move(decoded), bytes};
    } catch (...) {
        return {};
    }
}

struct PakRouteObserver::State {
    State(const RuntimeApi& api_value, PakLocaleLoader locale_loader_value,
          const LocaleState* locale_state_value, Logger* logger_value,
          std::shared_ptr<const LocalePak> pak_value)
        : api(api_value), locale_loader(locale_loader_value), locale_state(locale_state_value),
          logger(logger_value), overlay(std::move(pak_value)),
          cached(overlay ? overlay->entries.size() : 0) {}

    ~State() {
        for (const auto& entry : cached) objects.release(entry.data);
        for (const auto& story : stories) {
            objects.release(story.json);
            objects.release(story.ink);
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
        ObjcId json{};
        ObjcId ink{};
        std::atomic_bool ready{};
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

    ObjcId from_entry(std::size_t index, bool no_copy_required) const noexcept {
        if (index == overlay->entries.size()) return nullptr;
        const auto& entry = overlay->entries[index];
        try {
            if (entry.codec == raw_codec) {
                if (no_copy_required) {
                    if (!no_copy) return nullptr;
                    return no_copy(nsdata_class, no_copy_selector, entry.stored.data(), entry.size, 0);
                }
                return objects.data_with_bytes(entry.stored);
            }
            auto buffer = std::make_unique_for_overwrite<std::byte[]>(entry.size);
            const std::span bytes{buffer.get(), entry.size};
            return LocalePak::decompress(entry, bytes) ? objects.data_with_bytes(bytes) : nullptr;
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

    ObjcId story_data(std::size_t index, bool is_json, LocaleMode mode) {
        auto& cache = stories[index];
        if (!cache.ready.load(std::memory_order_acquire)) {
            const std::lock_guard lock{data_mutex};
            if (!cache.ready.load(std::memory_order_relaxed)) {
                const auto& story = story_pairs[index];
                ObjcId json{};
                ObjcId ink{};
                if (!overlay) {
                    json = from_loose(story.name, "json", mode, story.container);
                    if (json) ink = from_loose(story.name, "inkcontent", mode, story.container);
                } else if (mode == LocaleMode::zh) {
                    const auto json_index = overlay->find(story.container, story.json);
                    const auto ink_index = overlay->find(story.container, story.ink);
                    if (json_index != overlay->entries.size() && ink_index != overlay->entries.size()) {
                        json = from_entry(json_index, false);
                        if (json) ink = from_entry(ink_index, true);
                    }
                }
                if (json && ink) {
                    cache.json = objects.retain(json);
                    cache.ink = objects.retain(ink);
                    if (!cache.json || !cache.ink) {
                        objects.release(cache.json);
                        objects.release(cache.ink);
                        cache.json = nullptr;
                        cache.ink = nullptr;
                    } else if (overlay) {
                        overlay->lent_to_game.store(true, std::memory_order_relaxed);
                    }
                }
                // The engine can retain its range table across language toggles.
                // Keep the same generation for both files until process exit.
                cache.ready.store(true, std::memory_order_release);
            }
        }
        return is_json ? cache.json : cache.ink;
    }

    ObjcId entry_data(std::size_t index) {
        auto& cache = cached[index];
        if (!cache.ready.load(std::memory_order_acquire)) {
            const std::lock_guard lock{data_mutex};
            if (!cache.ready.load(std::memory_order_relaxed)) {
                if (const auto data = from_entry(index, false))
                    cache.data = objects.retain(data);
                cache.ready.store(true, std::memory_order_release);
            }
        }
        return cache.data;
    }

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

HookStateSlot<PakRouteObserver::State> hook_state;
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
    const auto state = hook_state.acquire();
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
        const auto path = state->objects.utf8_string(mapped_file);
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
    const auto state = hook_state.acquire();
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
        const auto path = state->objects.utf8_string(resource);
        const auto resource_name = path ? path : "<unavailable>";
        if (state->logger) {
            state->logger->write(LogSeverity::info, "pak route lookup item=%p resource=%s",
                                 item, resource_name);
        }
        const auto parent = item && state->api.object_getIvar
            ? state->api.object_getIvar(item, state->parent_ivar) : nullptr;
        const auto container = state->container_for(parent);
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
    const auto state = hook_state.acquire();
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
    if (!call.extension_enabled() || !state->locale_enabled) return delegate();

    const char* name = nullptr;
    try {
        const auto parent = state->api.object_getIvar(self, state->parent_ivar);
        const auto name_object = state->api.object_getIvar(self, state->name_ivar);
        name = state->objects.utf8_string(name_object);
        if (!name) return delegate();
        const auto request = normalize_locale_resource_request(name);
        if (!request) return delegate();
        const auto container = container_directory(state->container_for(parent));
        if (container.empty()) {
            log_locale_fallback(*state, name, container, "unknown_container");
            return delegate();
        }
        const auto mode = state->locale_state->mode();
        for (std::size_t index = 0; index < story_pairs.size(); ++index) {
            const auto& pair = story_pairs[index];
            if (container == pair.container && (name == pair.json || name == pair.ink)) {
                const auto data = state->story_data(index, name == pair.json, mode);
                return data ? data : delegate();
            }
        }
        if (state->overlay && mode == LocaleMode::zh) {
            const auto index = state->overlay->find(container, name);
            if (index != state->overlay->entries.size()) {
                if (const auto data = state->entry_data(index)) return data;
                return delegate();
            }
        }
        const auto data = state->from_loose(request->resource, request->type, mode, container);
        if (data && state->logger)
            state->logger->write(LogSeverity::info, "pak item locale override name=%s container=%s",
                                 name, container.data());
        return data ? data : delegate();
    } catch (...) {
        log_locale_fallback(*state, name, {}, "exception");
        return delegate();
    }
}

void pak_dealloc_hook(ObjcId self, Selector command) noexcept {
    const auto state = hook_state.acquire();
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
                                   const LocaleState* locale_state, Logger* logger,
                                   std::shared_ptr<const LocalePak> pak) noexcept {
    try {
        state_ = std::make_shared<State>(api, locale_loader, locale_state, logger, std::move(pak));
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
        const bool locale_enabled = (state_->overlay || state_->locale_loader.load) && state_->locale_state;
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

        if (state_->overlay) {
            const auto selector = bridge.selector("dataWithBytesNoCopy:length:freeWhenDone:");
            const auto method = bridge.class_method("NSData", selector);
            if (method && encoding_equals(api.method_getTypeEncoding(method), no_copy_data_encoding)) {
                state_->no_copy = typed_imp<NoCopyDataFn>(api.method_getImplementation(method));
                state_->no_copy_selector = selector;
                state_->nsdata_class = reinterpret_cast<ObjcId>(api.objc_getClass("NSData"));
            }
        }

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
        if (!hook_state.install(state_)) {
            return false;
        }
        state_->prepared = true;
        if (!dealloc_supported && state_->logger) {
            state_->logger->write(LogSeverity::warning,
                                  "pak route observer dealloc cleanup unavailable");
        }
        return true;
    } catch (...) {
        hook_state.clear(state_.get());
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
            hook_state.clear(state_.get());
            return false;
        }
        if (!stage_required_hooks(*state_, *transaction)) {
            transaction->rollback();
            state_->prepared = false;
            state_->retired = true;
            state_->callbacks_ready.store(false, std::memory_order_release);
            hook_state.clear(state_.get());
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
                hook_state.clear(state_.get());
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
        hook_state.clear(state_.get());
    } catch (...) {
    }
}

}

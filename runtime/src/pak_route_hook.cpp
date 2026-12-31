#include "pak_route_hook.h"

#include "sfh/hook_slot.h"
#include "sfh/locale.h"
#include "sfh/native_archive_io.h"
#include "sfh/native_json.h"
#include "sfh/objc_objects.h"
#include "sfh/ui_text_hook.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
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
    s3,
    s3_stub,
    s4,
    s4_stub,
};

constexpr std::array<std::string_view, 10> container_names{
    "none", "common.obb", "s1.obb", "s1_stub.obb", "s2.obb", "s2_stub.obb",
    "s3.obb", "s3_stub.obb", "s4.obb", "s4_stub.obb",
};
constexpr std::array<std::wstring_view, 4> book_volume_names{
    L"locale-s1.sfhpak", L"locale-s2.sfhpak", L"locale-s3.sfhpak", L"locale-s4.sfhpak",
};

const char* container_name(RouteContainer container) noexcept {
    return container_names[static_cast<std::size_t>(container)].data();
}

std::string_view container_directory(RouteContainer container) noexcept {
    if (container == RouteContainer::none) return {};
    const auto name = container_names[static_cast<std::size_t>(container)];
    return name.substr(0, name.size() - 4);
}

std::size_t book_volume_index(RouteContainer container) noexcept {
    const auto index = static_cast<std::size_t>(container);
    const auto first_book = static_cast<std::size_t>(RouteContainer::s1);
    return index < first_book ? book_volume_names.size() : (index - first_book) / 2;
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
        if (std::none_of(container_names.begin() + 1, container_names.end(), [&](std::string_view name) {
                return name.substr(0, name.size() - 4) == key.substr(0, slash);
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
    for (std::size_t index = 1; index < container_names.size(); ++index) {
        if (ascii_equals_ignore_case(basename, container_names[index]))
            return static_cast<RouteContainer>(index);
    }
    return RouteContainer::none;
}

using ObjectFn = ObjcId (*)(ObjcId, Selector, ObjcId);
using NoArgObjectFn = ObjcId (*)(ObjcId, Selector);
using KnotInitFn = void (*)(ObjcId, Selector, ObjcId);
using ClearStitchesFn = void (*)(ObjcId, Selector);
using JsonParseFn = ObjcId (*)(ObjcId, Selector, ObjcId, std::uint32_t, ObjcId*);
using NoCopyDataFn = ObjcId (*)(ObjcId, Selector, const void*, std::uint32_t, int);

struct StoryPair {
    RouteContainer container;
    std::string_view name;
    std::string_view json;
    std::string_view ink;
};

struct ReleaseObject {
    const ObjcObjects* objects{};
    void operator()(ObjcId object) const noexcept { objects->release(object); }
};

using OwnedObject = std::unique_ptr<objc_object, ReleaseObject>;

constexpr std::array story_pairs{
    StoryPair{RouteContainer::s1_stub, "Sorcery1", "Sorcery1.json", "Sorcery1.inkcontent"},
    StoryPair{RouteContainer::s2_stub, "Sorcery2", "Sorcery2.json", "Sorcery2.inkcontent"},
    StoryPair{RouteContainer::s3_stub, "Sorcery3", "Sorcery3.json", "Sorcery3.inkcontent"},
    StoryPair{RouteContainer::s4_stub, "Sorcery4", "Sorcery4.json", "Sorcery4.inkcontent"},
};

ObjcId pak_factory_hook(ObjcId self, Selector command, ObjcId mapped_file) noexcept;
ObjcId pak_item_hook(ObjcId self, Selector command, ObjcId resource) noexcept;
ObjcId pak_item_data_hook(ObjcId self, Selector command) noexcept;
void pak_dealloc_hook(ObjcId self, Selector command) noexcept;
void knot_init_hook(ObjcId self, Selector command, ObjcId dictionary) noexcept;
ObjcId knot_stitch_hook(ObjcId self, Selector command, ObjcId name) noexcept;
ObjcId knot_block_hook(ObjcId self, Selector command, ObjcId name) noexcept;
void knot_dealloc_hook(ObjcId self, Selector command) noexcept;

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
            const bool requires_raw = key.ends_with(".inkcontent");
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

    std::span<const std::byte> view;
    std::vector<Entry> entries;
    std::array<std::shared_ptr<const LocalePak>, book_volume_names.size()> book_volumes;
    std::size_t cache_offset{};
    std::size_t cache_size{};

    const LocalePak* book_volume(RouteContainer container) const noexcept {
        const auto index = book_volume_index(container);
        return index < book_volumes.size() ? book_volumes[index].get() : nullptr;
    }

    // NSData with freeWhenDone:NO may outlive the hook. Keep lent views mapped until process exit.
    mutable std::atomic_bool lent_to_game{};
};

namespace {

struct SimpleFrame { float x, y, width, height; };

std::shared_ptr<LocalePak> map_locale_pak(const std::filesystem::path& path) noexcept {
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
            MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, static_cast<SIZE_T>(size.QuadPart)));
        CloseHandle(mapping);
        if (!view) return {};
        pak->view = {view, static_cast<std::size_t>(size.QuadPart)};
        return pak->read_directory() ? std::move(pak) : nullptr;
    } catch (...) {
        return {};
    }
}

}

std::shared_ptr<const LocalePak> open_locale_pak(const std::filesystem::path& path) noexcept {
    try {
        auto main = map_locale_pak(path);
        if (!main) return {};
        main->cache_size = main->entries.size();
        if (path.filename() == L"locale.sfhpak") {
            const auto directory = path.parent_path();
            for (std::size_t index = 0; index < book_volume_names.size(); ++index) {
                auto volume = map_locale_pak(directory / book_volume_names[index]);
                if (!volume) continue;
                volume->cache_offset = main->cache_size;
                main->cache_size += volume->entries.size();
                main->book_volumes[index] = std::move(volume);
            }
        }
        return main;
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
        if (!zlib_decompress(entry.stored, bytes)) return {};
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
          cached(overlay ? overlay->cache_size : 0) {}

    ~State() {
        release_caches();
    }

    void release_caches() noexcept {
        forget_story();
        content_displays.clear();
        for (const auto& [self, root] : roots) {
            for (const auto& triple : root.languages) release_triple(triple);
        }
        roots.clear();
        for (const auto& entry : cached) objects.release(entry.data);
        cached.clear();
        for (const auto& story : stories) {
            for (const auto& pair : story.languages) {
                for (const auto data : pair) objects.release(data);
            }
        }
        for (auto& story : stories) story = {};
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
    SRWLOCK route_lock = SRWLOCK_INIT;
    std::array<RouteEntry, container_names.size() - 1> routes{};
    std::atomic_uint32_t route_overflow_count{};
    bool dealloc_enabled{};
    bool locale_enabled{};
    bool knots_prepared{};
    bool knot_enabled{};
    struct ChunkEntry {
        OwnedObject chunk, name, context;
    };
    struct ContentSlot {
        OwnedObject view;
        std::string initial_markup;
        std::vector<OwnedObject> appended;
    };
    struct ChunkDisplay {
        OwnedObject content_array;
        std::vector<ContentSlot> text_views;
        std::vector<ObjcId> visible_views;
        ObjcId chunk{}, previous_chunk{}, reused_view{};
        std::string selected_path, selected_title, alternate_title;
    };
    struct PendingChoice {
        ObjcId previous{}, next{}, content_view{};
        std::string path, title;
    } pending_choice;
    struct SimpleDisplay {
        ObjcId chunk{}, previous{};
        SimpleFrame frame{};
        OwnedObject color;
        int out_of_metaphor{};
    };
    // These owners are weak and removed by their dealloc hooks.
    ObjcId active_story{}, options_view{}, options_chunk{}, latest_chunk{};
    bool title_options{};
    std::unordered_map<ObjcId, ChunkEntry> chunk_entries;
    std::unordered_set<ObjcId> non_replayable_chunks;
    std::unordered_map<ObjcId, std::vector<ChunkDisplay>> content_displays;
    std::unordered_map<ObjcId, SimpleDisplay> simple_displays;
    std::vector<ObjcId> markers;
    std::vector<std::pair<std::string, std::string>> map_titles;
    RouteContainer map_route{};
    ObjcClass chunk_class{}, chunk_view_class{}, string_class{}, simple_option_class{};
    ObjcIvar chunk_entry_name{}, custom_class_name{}, simple_label{}, simple_options{}, simple_option_path{}, simple_option_label{};
    std::atomic_bool views_enabled{};
    void forget_story() noexcept;
    void track_story(ObjcId story);
    void track_options(ObjcId view, ObjcId chunk, ObjcId options, bool titles);
    void capture_choice(ObjcId view, int index, ObjcId next);
    void track_content(ObjcId view, ObjcId array, ObjcId views, ObjcId reused);
    void track_append(ObjcId view, ObjcId chunk_view, ObjcId fragment);
    void bind_display(ChunkDisplay& display, ObjcId chunk, ObjcId previous);
    void prune_content(ObjcId view);
    void prune_entries();
    bool is_non_replayable_chunk(ObjcId chunk, bool* combat = nullptr) const;
    void recover_combat_pairs(ObjcId chunk, LocaleMode mode);
    void localize_chunk_array(ObjcId chunk, LocaleMode mode) const;

    Imp implementation(ObjcId receiver, Selector sel, std::string_view encoding = {}) const {
        const auto cls = receiver && sel ? api.object_getClass(receiver) : nullptr;
        const auto method = cls && sel ? api.class_getInstanceMethod(cls, sel) : nullptr;
        if (!encoding.empty() && (!method || !encoding_equals(api.method_getTypeEncoding(method), encoding))) return nullptr;
        return method ? api.method_getImplementation(method) : nullptr;
    }
    template<class Result = ObjcId, class... Args>
    Result send(ObjcId receiver, const char* name, Args... args) const {
        const auto sel = api.sel_registerName(name);
        const auto imp = implementation(receiver, sel);
        if (!imp) return Result();
        return typed_imp<Result (*)(ObjcId, Selector, Args...)>(imp)(receiver, sel, args...);
    }
    OwnedObject own(ObjcId object) const { return OwnedObject{object, ReleaseObject{&objects}}; }
    OwnedObject hold(ObjcId object) const { return own(objects.retain(object)); }
    ObjcId copy_context(ObjcId context) const {
        return send(context, "copyWithZone:", static_cast<void*>(nullptr));
    }
    std::uint32_t count(ObjcId array) const { return send<std::uint32_t>(array, "count"); }
    ObjcId at(ObjcId array, std::uint32_t index) const { return send(array, "objectAtIndex:", index); }
    std::string text(ObjcId value) const {
        const auto utf8 = value ? objects.utf8_string(value) : nullptr;
        return utf8 ? utf8 : "";
    }
    void refresh_views(LocaleMode mode);
    void load_map_titles();
    ObjcId map_title(ObjcId title, LocaleMode mode);
    OwnedObject replay_chunk(ObjcId chunk, ObjcId context, ObjcId before);
    void layout_text(ObjcId label) const;
    void layout_chunk(ObjcId view) const;
    ObjcId localized_markup(const ContentSlot& slot, LocaleMode mode) const;
    bool refresh_content(ObjcId view, const ChunkDisplay& display, ObjcId shadow, LocaleMode mode);
    bool refresh_selected_title(ObjcId view, ChunkDisplay& display, ObjcId shadow_options);
    void refresh_simple(ObjcId view, const SimpleDisplay& display, ObjcId shadow);
    ObjcId ivar(ObjcId object, ObjcIvar field) const {
        return object && field ? api.object_getIvar(object, field) : nullptr;
    }
    bool is_kind(ObjcId object, ObjcClass cls) const {
        return object && cls && send<ObjcBool>(object, "isKindOfClass:", cls);
    }
    bool contains(ObjcId array, ObjcId object) const;
    bool stage_views(HookTransaction& transaction) noexcept;
    bool listener_registered{};
    bool prepared{};
    bool stage_started{};
    bool retired{};
    std::atomic_bool callbacks_ready{};

    ObjcId from_entry(const LocalePak& pak, std::size_t index, bool no_copy_required) const noexcept {
        const auto& entry = pak.entries[index];
        try {
            if (entry.codec == raw_codec) {
                if (no_copy_required) {
                    if (!no_copy) return nullptr;
                    const auto data = no_copy(nsdata_class, no_copy_selector, entry.stored.data(), entry.size, 0);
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
        const auto container = container_directory(story.container);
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
    void refresh_knots(LocaleMode mode) noexcept;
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

enum ViewHook : std::size_t {
    hook_story, hook_options, hook_content, hook_marker, hook_custom, hook_action, hook_remove_content,
    hook_options_array, hook_options_titles, hook_story_init, hook_story_json, hook_saved_chunk,
    hook_choice_index, hook_choice_event, hook_append, hook_simple, hook_map_name, hook_map_alternative,
    hook_process_result, hook_clear_chunk, hook_append_string, hook_append_custom, hook_evaluate_block,
    view_hook_count
};
std::array<OriginalImpSlot, view_hook_count> view_originals;
std::array<LocaleDeallocHook, view_hook_count> view_cleanup;
thread_local bool replaying{};
thread_local ObjcId replay_chunk_target{};
thread_local ObjcId replay_source_array{};

struct EvaluationScope {
    static inline thread_local EvaluationScope* current{};
    ObjcId chunk;
    EvaluationScope* previous = current;

    explicit EvaluationScope(ObjcId self) : chunk(self) { current = this; }
    ~EvaluationScope() { current = previous; }

    static bool contains(ObjcId self) {
        for (auto frame = current; frame; frame = frame->previous) {
            if (frame->chunk == self) return true;
        }
        return false;
    }
};

void process_result(ObjcId self, Selector command) {
    const EvaluationScope scope{self};
    typed_imp<ClearStitchesFn>(view_originals[hook_process_result].wait())(self, command);
}

void mark_external_mutation(ObjcId self, ViewHook kind) {
    if (replaying || (kind != hook_clear_chunk && EvaluationScope::contains(self))) return;
    const auto state = hook_state.acquire();
    if (!state || !state->views_enabled) return;
    const auto call = state->gate->enter();
    if (!call.extension_enabled()) return;
    const std::lock_guard lock{state->knot_mutex};
    if (kind == hook_evaluate_block) {
        auto entry = state->ivar(self, state->chunk_entry_name);
        if (!entry) entry = state->send(self, "entryStitchFullName");
        if (state->text(entry) != "start") return;
    }
    state->non_replayable_chunks.insert(self);
}

template<ViewHook kind, class... Args>
void mutate_chunk(ObjcId self, Selector command, Args... args) {
    using Fn = void (*)(ObjcId, Selector, Args...);
    const auto original = typed_imp<Fn>(view_originals[kind].wait());
    try {
        mark_external_mutation(self, kind);
    } catch (...) {
        // A failed observation must still let the game append its original content.
    }
    original(self, command, args...);
}

template<ViewHook kind>
void view_dealloc(ObjcId self, Selector command) noexcept {
    {
        const auto state = hook_state.acquire();
        if (state && state->views_enabled) {
            const std::lock_guard lock{state->knot_mutex};
            if constexpr (kind == hook_story) {
                if (state->active_story == self) state->forget_story();
            } else if constexpr (kind == hook_options) {
                if (state->options_view == self) {
                    state->options_view = state->options_chunk = nullptr;
                    state->title_options = false;
                }
            } else if constexpr (kind == hook_content) {
                auto removed = state->content_displays.extract(self);
                if (state->pending_choice.content_view == self) state->pending_choice = {};
                try { state->prune_entries(); } catch (...) {}
            } else if constexpr (kind == hook_simple) {
                auto removed = state->simple_displays.extract(self);
                try { state->prune_entries(); } catch (...) {}
            } else {
                std::erase(state->markers, self);
            }
        }
    }
    view_cleanup[kind].forward(self, command);
}

ObjcId story_turn(ObjcId self, Selector command, ObjcId stitch, int silent) {
    using Fn = ObjcId (*)(ObjcId, Selector, ObjcId, int);
    const auto original = typed_imp<Fn>(view_originals[hook_story].wait());
    const auto state = hook_state.acquire();
    if (silent || replaying || !state || !state->views_enabled) return original(self, command, stitch, silent);
    const auto call = state->gate->enter();
    if (!call.extension_enabled()) return original(self, command, stitch, silent);
    auto snapshot = state->own(state->copy_context(state->send(state->send(self, "state"), "currentLogicContext")));
    auto name = state->hold(state->send(stitch, "fullName"));
    {
        const std::lock_guard lock{state->knot_mutex};
        state->track_story(self);
    }
    const auto chunk = original(self, command, stitch, silent);
    const std::lock_guard lock{state->knot_mutex};
    if (chunk && state->active_story == self) {
        state->latest_chunk = state->send(state->send(self, "state"), "latestChunk");
        state->chunk_entries.try_emplace(chunk, PakRouteObserver::State::ChunkEntry{
            state->hold(chunk), std::move(name), std::move(snapshot)});
        state->prune_entries();
    }
    return chunk;
}

template<ViewHook kind>
ObjcId story_init(ObjcId self, Selector command, ObjcId name, ObjcId data) {
    using Fn = ObjcId (*)(ObjcId, Selector, ObjcId, ObjcId);
    const auto original = typed_imp<Fn>(view_originals[kind].wait());
    const auto state = hook_state.acquire();
    if (!state || !state->views_enabled || replaying) return original(self, command, name, data);
    const auto call = state->gate->enter();
    const auto story = original(self, command, name, data);
    if (story && call.extension_enabled()) {
        const std::lock_guard lock{state->knot_mutex};
        state->track_story(story);
    }
    return story;
}

ObjcId saved_chunk(ObjcId self, Selector command, ObjcId dictionary, ObjcId context, ObjcId story) {
    using Fn = ObjcId (*)(ObjcId, Selector, ObjcId, ObjcId, ObjcId);
    const auto original = typed_imp<Fn>(view_originals[hook_saved_chunk].wait());
    const auto state = hook_state.acquire();
    if (!state || !state->views_enabled || replaying) return original(self, command, dictionary, context, story);
    const auto call = state->gate->enter();
    const auto chunk = original(self, command, dictionary, context, story);
    if (chunk && story && call.extension_enabled()) {
        const std::lock_guard lock{state->knot_mutex};
        state->track_story(story);
    }
    return chunk;
}

template<ViewHook kind>
void show_options(ObjcId self, Selector command, ObjcId input, float width) {
    using Fn = void (*)(ObjcId, Selector, ObjcId, float);
    const auto original = typed_imp<Fn>(view_originals[kind].wait());
    const auto state = hook_state.acquire();
    if (!state || !state->views_enabled || replaying) return original(self, command, input, width);
    const auto call = state->gate->enter();
    original(self, command, input, width);
    if (call.extension_enabled()) {
        const std::lock_guard lock{state->knot_mutex};
        if constexpr (kind == hook_options) state->track_options(self, input, nullptr, false);
        else state->track_options(self, nullptr, input, false);
    }
}

void show_titles(ObjcId self, Selector command, ObjcId titles) {
    const auto original = typed_imp<KnotInitFn>(view_originals[hook_options_titles].wait());
    const auto state = hook_state.acquire();
    if (!state || !state->views_enabled || replaying) return original(self, command, titles);
    const auto call = state->gate->enter();
    original(self, command, titles);
    if (call.extension_enabled()) {
        const std::lock_guard lock{state->knot_mutex};
        state->track_options(self, nullptr, nullptr, true);
    }
}

void choice_event(ObjcId self, Selector command, int index) {
    using Fn = void (*)(ObjcId, Selector, int);
    const auto original = typed_imp<Fn>(view_originals[hook_choice_event].wait());
    const auto state = hook_state.acquire();
    if (!state || !state->views_enabled || replaying) return original(self, command, index);
    const auto call = state->gate->enter();
    if (call.extension_enabled()) {
        const std::lock_guard lock{state->knot_mutex};
        state->capture_choice(self, index, nullptr);
    }
    original(self, command, index);
}

void choice_transition(ObjcId self, Selector command, int index, ObjcId next, ObjcId extra) {
    using Fn = void (*)(ObjcId, Selector, int, ObjcId, ObjcId);
    const auto original = typed_imp<Fn>(view_originals[hook_choice_index].wait());
    const auto state = hook_state.acquire();
    if (!state || !state->views_enabled || replaying) return original(self, command, index, next, extra);
    const auto call = state->gate->enter();
    if (call.extension_enabled()) {
        const std::lock_guard lock{state->knot_mutex};
        state->capture_choice(self, index, next);
    }
    original(self, command, index, next, extra);
}

ObjcId show_content(ObjcId self, Selector command, ObjcId array, ObjcId reused) {
    using Fn = ObjcId (*)(ObjcId, Selector, ObjcId, ObjcId);
    const auto original = typed_imp<Fn>(view_originals[hook_content].wait());
    const auto state = hook_state.acquire();
    if (!state || !state->views_enabled || replaying) return original(self, command, array, reused);
    const auto call = state->gate->enter();
    const auto views = original(self, command, array, reused);
    if (call.extension_enabled()) {
        const std::lock_guard lock{state->knot_mutex};
        state->track_content(self, array, views, reused);
    }
    return views;
}

void append_content(ObjcId self, Selector command, ObjcId text) {
    const auto original = typed_imp<KnotInitFn>(view_originals[hook_append].wait());
    const auto state = hook_state.acquire();
    if (!state || !state->views_enabled || replaying) return original(self, command, text);
    const auto call = state->gate->enter();
    if (call.extension_enabled()) {
        const std::lock_guard lock{state->knot_mutex};
        state->track_append(self, state->send(self, "lastChunkView"), text);
    }
    original(self, command, text);
}

using SimpleInit = ObjcId (*)(ObjcId, Selector, SimpleFrame, ObjcId, ObjcId, int);

ObjcId simple_init(ObjcId self, Selector command, SimpleFrame frame, ObjcId chunk, ObjcId color, int options) {
    const auto original = typed_imp<SimpleInit>(view_originals[hook_simple].wait());
    const auto state = hook_state.acquire();
    if (!state || !state->views_enabled || replaying) return original(self, command, frame, chunk, color, options);
    const auto call = state->gate->enter();
    const auto view = original(self, command, frame, chunk, color, options);
    if (view && chunk && call.extension_enabled()) {
        const std::lock_guard lock{state->knot_mutex};
        if (const auto story = state->send(chunk, "parent")) state->track_story(story);
        const auto history = state->send(state->active_story, "state");
        ObjcId previous{};
        for (int i = state->send<int>(history, "numberOfChunks") - 1; i > 0; --i) {
            if (state->send(history, "chunkAtIndex:", i) != chunk) continue;
            previous = state->send(history, "chunkAtIndex:", i - 1);
            break;
        }
        state->simple_displays.insert_or_assign(view, PakRouteObserver::State::SimpleDisplay{
            chunk, previous, frame, state->hold(color), options});
    }
    return view;
}

template<ViewHook kind>
ObjcId map_location_title(ObjcId self, Selector command) {
    const auto original = typed_imp<NoArgObjectFn>(view_originals[kind].wait());
    const auto state = hook_state.acquire();
    if (!state || !state->views_enabled || replaying) return original(self, command);
    const auto call = state->gate->enter();
    const auto title = original(self, command);
    if (!call.extension_enabled() || !title) return title;
    return localized_map_title(title, state->locale_state->mode());
}

struct ContentRange { std::uint32_t location, length; };

void remove_content(ObjcId self, Selector command, ContentRange range) {
    using Fn = void (*)(ObjcId, Selector, ContentRange);
    typed_imp<Fn>(view_originals[hook_remove_content].wait())(self, command, range);
    const auto state = hook_state.acquire();
    if (state && state->views_enabled && !replaying) {
        const std::lock_guard lock{state->knot_mutex};
        state->prune_content(self);
        state->prune_entries();
    }
}

void set_marker_title(ObjcId self, Selector command, ObjcId title) {
    typed_imp<KnotInitFn>(view_originals[hook_marker].wait())(self, command, title);
    const auto state = hook_state.acquire();
    if (state && state->views_enabled && !replaying) {
        const std::lock_guard lock{state->knot_mutex};
        auto& markers = state->markers;
        if (std::find(markers.begin(), markers.end(), self) == markers.end()) markers.push_back(self);
    }
}

template<ViewHook kind>
void evaluate_content(ObjcId self, Selector command, ObjcId chunk) {
    if (chunk && chunk == replay_chunk_target) {
        if constexpr (kind == hook_custom) {
            if (const auto state = hook_state.acquire()) {
                auto name = state->text(state->ivar(self, state->custom_class_name));
                if (name.empty()) name = state->text(state->send(self, "customContentClassName"));
                const auto cls = name.empty() ? nullptr : state->api.objc_getClass(name.c_str());
                for (std::uint32_t i = 0, n = state->count(replay_source_array); i < n; ++i) {
                    if (state->is_kind(state->at(replay_source_array, i), cls)) {
                        state->send<void>(chunk, "appendCustomContent:", self);
                        break;
                    }
                }
            }
        }
        return;
    }
    typed_imp<KnotInitFn>(view_originals[kind].wait())(self, command, chunk);
}

HookSlot factory_fallback;
HookSlot item_fallback;
HookSlot item_data_fallback;
HookSlot knot_init_fallback;
HookSlot knot_stitch_fallback;
HookSlot knot_block_fallback;
LocaleDeallocHook pak_cleanup;
LocaleDeallocHook knot_cleanup;
std::mutex hook_install_mutex;

bool publish_fallbacks_before_stage(PakRouteObserver::State& state) noexcept {
    const auto& api = state.api;
    const auto factory = api.method_getImplementation(state.factory_method);
    if (!factory || factory == callback_imp(&pak_factory_hook) ||
        !encoding_equals(api.method_getTypeEncoding(state.factory_method), class_method_encoding)) {
        return false;
    }
    factory_fallback.store(factory, std::memory_order_release);
    if (state.item_method) {
        const auto item = api.method_getImplementation(state.item_method);
        if (!item || item == callback_imp(&pak_item_hook) ||
            !encoding_equals(api.method_getTypeEncoding(state.item_method), class_method_encoding)) return false;
        item_fallback.store(item, std::memory_order_release);
    }
    if (state.locale_enabled) {
        const auto item_data = api.method_getImplementation(state.item_data_method);
        if (!item_data || item_data == callback_imp(&pak_item_data_hook) ||
            !encoding_equals(api.method_getTypeEncoding(state.item_data_method),
                             object_method_encoding)) {
            return false;
        }
        item_data_fallback.store(item_data, std::memory_order_release);
    }
    return true;
}

void refresh_pak_roots(void* context, LocaleMode mode) noexcept {
    const auto state = hook_state.acquire();
    if (!state || state.get() != context || !state->callbacks_ready.load(std::memory_order_acquire)) return;
    const auto call = state->gate->enter();
    if (call.extension_enabled()) state->refresh_knots(mode);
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
    if (!pak || !state->dealloc_enabled) return pak;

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
    if (container.empty()) container = "<unmapped>";
    state.logger->write(LogSeverity::warning,
                        "pak item locale fallback name=%s container=%.*s reason=%s",
                        name, static_cast<int>(container.size()), container.data(), reason);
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
        const auto route = state->container_for(parent);
        const auto container = container_directory(route);
        if (container.empty()) {
            log_locale_fallback(*state, name, container, "unknown_container");
            return delegate();
        }
        const auto mode = state->locale_state->mode();
        for (std::size_t index = 0; index < story_pairs.size(); ++index) {
            const auto& pair = story_pairs[index];
            if (route == pair.container && (name == pair.json || name == pair.ink)) {
                const auto story_mode = knot_source.state == state.get() && knot_source.index == index
                    ? knot_source.mode : mode;
                return state->story_data(index, name == pair.json, story_mode, delegate);
            }
        }
        if (state->overlay && mode == LocaleMode::zh) {
            for (const auto* pak : {state->overlay.get(), state->overlay->book_volume(route)}) {
                if (!pak) continue;
                const auto index = pak->find(container, name);
                if (index == pak->entries.size()) continue;
                if (const auto data = state->entry_data(*pak, index)) return data;
                return delegate();
            }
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
    if (state) state->forget(self);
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

bool stage_required_hooks(PakRouteObserver::State& state,
                          HookTransaction& transaction) noexcept {
    if (transaction.stage(state.factory_method, class_method_encoding,
                          callback_imp(&pak_factory_hook), state.factory_original) == nullptr ||
        (state.item_method && transaction.stage(state.item_method, class_method_encoding,
                          callback_imp(&pak_item_hook), state.item_original) == nullptr)) {
        return false;
    }
    return !state.locale_enabled ||
        transaction.stage(state.item_data_method, object_method_encoding,
                          callback_imp(&pak_item_data_hook), state.item_data_original) != nullptr;
}

}

bool PakRouteObserver::State::stage_views(HookTransaction& transaction) noexcept {
    chunk_class = api.objc_getClass("INKStoryChunk");
    chunk_view_class = api.objc_getClass("ChunkView");
    string_class = api.objc_getClass("NSString");
    if (!chunk_class || !chunk_view_class || !string_class) return false;
    const auto object_field = [&](ObjcClass cls, const char* name) -> ObjcIvar {
        const auto field = cls ? api.class_getInstanceVariable(cls, name) : nullptr;
        const auto type = field ? api.ivar_getTypeEncoding(field) : nullptr;
        return type && *type == '@' ? field : nullptr;
    };
    chunk_entry_name = object_field(chunk_class, "_entryStitchFullName");
    custom_class_name = object_field(api.objc_getClass("INKCustomContentElement"), "_customContentClassName");
    struct Binding {
        ViewHook kind;
        const char* type;
        const char* selector;
        const char* encoding;
        Imp hook;
        Imp cleanup{};
    };
    const Binding bindings[] = {
        {hook_story, "INKStory", "processNewChunkWithStitch:silently:", "@16@0:4@8i12",
            callback_imp(&story_turn), callback_imp(&view_dealloc<hook_story>)},
        {hook_options, "StoryOptionsView", "createOptionViewsForChunk:width:", "v16@0:4@8f12",
            callback_imp(&show_options<hook_options>), callback_imp(&view_dealloc<hook_options>)},
        {hook_content, "StoryContentView", "createContentViewsFromContentArray:reusingChunkView:", "@16@0:4@8@12",
            callback_imp(&show_content), callback_imp(&view_dealloc<hook_content>)},
        {hook_marker, "MapMarkerView", "setTitle:", "v12@0:4@8",
            callback_imp(&set_marker_title), callback_imp(&view_dealloc<hook_marker>)},
        {hook_custom, "INKCustomContentElement", "evaluateInChunk:", "v12@0:4@8", callback_imp(&evaluate_content<hook_custom>)},
        {hook_action, "INKActionContentElement", "evaluateInChunk:", "v12@0:4@8", callback_imp(&evaluate_content<hook_action>)},
    };
    const Binding optional[] = {
        {hook_clear_chunk, "INKStoryChunk", "removeAllContent", "v8@0:4",
            callback_imp<ClearStitchesFn>(&mutate_chunk<hook_clear_chunk>)},
        {hook_options_array, "StoryOptionsView", "createOptionViews:width:", "v16@0:4@8f12",
            callback_imp(&show_options<hook_options_array>)},
        {hook_options_titles, "StoryOptionsView", "createOptionViewsWithTitles:", "v12@0:4@8", callback_imp(&show_titles)},
        {hook_story_init, "INKStory", "initFromStoryName:data:", "@16@0:4@8@12", callback_imp(&story_init<hook_story_init>)},
        {hook_story_json, "INKStory", "initFromStoryJson:data:", "@16@0:4@8@12", callback_imp(&story_init<hook_story_json>)},
        {hook_saved_chunk, "INKStoryChunk", "initFromDictionary:usingInitialContext:story:", "@20@0:4@8@12@16",
            callback_imp(&saved_chunk)},
        {hook_choice_index, "StoryView", "choiceTransitionWithOptionIndex:newChunkContent:extraViewCreation:",
            "v20@0:4i8@12@?16", callback_imp(&choice_transition)},
        {hook_choice_event, "StoryView", "storyOptionIndexWasChosen:", "v12@0:4i8", callback_imp(&choice_event)},
        {hook_append, "StoryContentView", "appendStringContent:", "v12@0:4@8", callback_imp(&append_content)},
        {hook_remove_content, "StoryContentView", "removeContentInRange:", "v16@0:4{_NSRange=II}8",
            callback_imp(&remove_content)},
        {hook_map_name, "MapLocation", "descriptiveName", "@8@0:4", callback_imp(&map_location_title<hook_map_name>)},
        {hook_map_alternative, "MapLocation", "alternativeDescription", "@8@0:4",
            callback_imp(&map_location_title<hook_map_alternative>)}
    };
    const auto stage_binding = [&](const Binding& binding) {
        const auto cls = api.objc_getClass(binding.type);
        if (!cls) return false;
        const auto method = api.class_getInstanceMethod(cls, api.sel_registerName(binding.selector));
        return method && encoding_equals(api.method_getTypeEncoding(method), binding.encoding) &&
            (!binding.cleanup || view_cleanup[binding.kind].stage(api, transaction, cls, binding.cleanup)) &&
            transaction.stage(method, binding.encoding, binding.hook, view_originals[binding.kind]);
    };
    for (const auto& binding : bindings) if (!stage_binding(binding)) return false;

    for (const auto& binding : optional) {
        const auto checkpoint = transaction.checkpoint();
        if (!stage_binding(binding) && !transaction.rollback_to(checkpoint)) return false;
    }

    // These calls also happen during ordinary story evaluation.
    const auto process_checkpoint = transaction.checkpoint();
    if (stage_binding({hook_process_result, "INKStoryChunk", "processResult", "v8@0:4", callback_imp(&process_result)})) {
        using AppendStringFn = void (*)(ObjcId, Selector, ObjcId, int);
        const Binding mutations[] = {
            {hook_append_string, "INKStoryChunk", "appendString:asNewContentObject:", "v16@0:4@8i12",
                callback_imp<AppendStringFn>(&mutate_chunk<hook_append_string>)},
            {hook_append_custom, "INKStoryChunk", "appendCustomContent:", "v12@0:4@8",
                callback_imp<KnotInitFn>(&mutate_chunk<hook_append_custom>)},
            {hook_evaluate_block, "INKStoryChunk", "evaluateBuildingBlock:", "v12@0:4@8",
                callback_imp<KnotInitFn>(&mutate_chunk<hook_evaluate_block>)}
        };
        for (const auto& binding : mutations) {
            const auto checkpoint = transaction.checkpoint();
            if (!stage_binding(binding) && !transaction.rollback_to(checkpoint)) return false;
        }
    } else if (!transaction.rollback_to(process_checkpoint)) return false;

    const auto simple_class = api.objc_getClass("SimpleChunkView");
    simple_option_class = api.objc_getClass("SimpleOptionButton");
    simple_label = object_field(simple_class, "_contentLabel");
    simple_options = object_field(simple_class, "_options");
    simple_option_path = object_field(simple_option_class, "_linkPath");
    simple_option_label = object_field(simple_option_class, "_label");
    if (simple_label && simple_options && simple_option_path && simple_option_label) {
        const auto checkpoint = transaction.checkpoint();
        if (!stage_binding({hook_simple, "SimpleChunkView", "initWithFrame:forChunk:textColor:useOutOfMetaphorOptions:",
              "@36@0:4{CGRect={CGPoint=ff}{CGSize=ff}}8@24@28i32", callback_imp(&simple_init),
              callback_imp(&view_dealloc<hook_simple>)}) && !transaction.rollback_to(checkpoint)) return false;
    }
    return true;
}

bool PakRouteObserver::State::contains(ObjcId array, ObjcId object) const {
    if (!object) return false;
    for (std::uint32_t i = 0, n = count(array); i < n; ++i) {
        if (at(array, i) == object) return true;
    }
    return false;
}

void PakRouteObserver::State::forget_story() noexcept {
    active_story = options_view = options_chunk = latest_chunk = nullptr;
    title_options = false;
    pending_choice = {};
    for (auto& [view, displays] : content_displays)
        std::erase_if(displays, [](const ChunkDisplay& display) { return display.chunk != nullptr; });
    chunk_entries.clear();
    non_replayable_chunks.clear();
    simple_displays.clear();
}

void PakRouteObserver::State::track_story(ObjcId story) {
    if (active_story == story) return;
    forget_story();
    active_story = story;
}

void PakRouteObserver::State::track_options(ObjcId view, ObjcId chunk, ObjcId options, bool titles) {
    if (const auto story = send(chunk, "parent")) track_story(story);
    const auto latest = send(send(active_story, "state"), "latestChunk");
    const auto parent = send(view, "superview");
    const auto content = send(parent, "storyContentView");
    const bool belongs = content && send(parent, "storyOptionsView") == view;
    if (titles || (latest && (chunk ? chunk == latest : (options && send(latest, "options") == options) || belongs))) {
        latest_chunk = latest;
        options_view = view;
        options_chunk = titles ? nullptr : latest;
        title_options = titles;
    } else if (options_view == view) {
        options_view = options_chunk = nullptr;
        title_options = false;
    }
}

void PakRouteObserver::State::capture_choice(ObjcId view, int index, ObjcId next) {
    if (!active_story || index < 0) return;
    const auto content = send(view, "storyContentView");
    const auto state = send(active_story, "state");
    auto previous = send(state, "latestChunk");
    if (next) {
        for (int i = send<int>(state, "numberOfChunks"); i > 0;) {
            --i;
            if (send(state, "chunkAtIndex:", i) != next) continue;
            if (i > 0) previous = send(state, "chunkAtIndex:", i - 1);
            break;
        }
        if (previous == next) return;
        if (pending_choice.previous == previous && (!pending_choice.content_view || pending_choice.content_view == content)) {
            pending_choice.next = next;
            return;
        }
    } else if (title_options && send(view, "storyOptionsView") == options_view) {
        return;
    }
    const auto options = send(previous, "options");
    if (static_cast<std::uint32_t>(index) >= count(options)) return;
    auto option = send(previous, "optionAtIndex:", index);
    if (!option) option = at(options, static_cast<std::uint32_t>(index));
    auto path = text(send(option, "linkPath"));
    if (!path.empty()) pending_choice = {previous, next, content, std::move(path), text(send(option, "title"))};
}

void PakRouteObserver::State::bind_display(ChunkDisplay& display, ObjcId chunk, ObjcId previous) {
    display.chunk = chunk;
    display.previous_chunk = previous;
}

void PakRouteObserver::State::track_content(ObjcId view, ObjcId array, ObjcId views, ObjcId reused) {
    if (!array || (!views && !reused)) return;
    ChunkDisplay display;
    display.content_array = hold(array);
    if (!display.content_array) return;
    display.reused_view = reused;
    display.selected_title = text(send(reused, "title"));
    std::uint32_t cursor = 0;
    const auto length = count(array);
    for (std::uint32_t i = 0, n = count(views); i < n; ++i) {
        const auto child = at(views, i);
        if (!child) continue;
        display.visible_views.push_back(child);
        if (!is_kind(child, chunk_view_class)) continue;
        while (cursor < length) {
            const auto markup = at(array, cursor++);
            if (!is_kind(markup, string_class)) continue;
            display.text_views.push_back({hold(child), text(markup), {}});
            break;
        }
    }

    const auto state = send(active_story, "state");
    const auto end = send<int>(state, "numberOfChunks");
    for (int i = end; i > 0;) {
        --i;
        const auto chunk = send(state, "chunkAtIndex:", i);
        if (send(chunk, "evaluatedContentObjects") != array) continue;
        bind_display(display, chunk, i > 0 ? send(state, "chunkAtIndex:", i - 1) : nullptr);
        break;
    }

    auto& displays = content_displays[view];
    if (!display.chunk && end > 0 && pending_choice.next && reused) {
        const auto latest = send(state, "latestChunk");
        const auto source = send(latest, "evaluatedContentObjects");
        // A choice transition can pass a shallow copy of the story array.
        if (latest == pending_choice.next && !is_non_replayable_chunk(latest) &&
            pending_choice.content_view == view && length && length == count(source)) {
            std::uint32_t i = 0;
            while (i < length && at(array, i) == at(source, i)) ++i;
            if (i == length) bind_display(display, latest, end > 1 ? send(state, "chunkAtIndex:", end - 2) : nullptr);
        }
    }
    if (pending_choice.previous && (!pending_choice.content_view || pending_choice.content_view == view) &&
        ((pending_choice.next && pending_choice.next == display.chunk) ||
         (!pending_choice.next && pending_choice.previous == display.previous_chunk))) {
        display.selected_path = std::move(pending_choice.path);
        display.selected_title = std::move(pending_choice.title);
        pending_choice = {};
    }
    // When the game reuses a view, only its new display may update its body.
    for (auto& existing : displays) {
        for (auto& slot : existing.text_views) {
            if (slot.view && (slot.view.get() == reused || contains(views, slot.view.get()))) slot = {};
        }
        std::erase_if(existing.visible_views, [&](ObjcId child) {
            return child == reused || std::find(display.visible_views.begin(), display.visible_views.end(), child) != display.visible_views.end();
        });
        if (reused && (existing.reused_view == reused || contains(views, existing.reused_view))) existing.reused_view = nullptr;
    }
    displays.push_back(std::move(display));
    prune_entries();
}

void PakRouteObserver::State::track_append(ObjcId view, ObjcId chunk_view, ObjcId fragment) {
    if (!chunk_view || !fragment) return;
    const auto found = content_displays.find(view);
    if (found == content_displays.end()) return;
    for (auto& display : found->second) {
        for (auto& slot : display.text_views) {
            if (slot.view.get() != chunk_view) continue;
            if (auto pin = hold(fragment)) slot.appended.push_back(std::move(pin));
            return;
        }
    }
}

void PakRouteObserver::State::prune_content(ObjcId view) {
    const auto found = content_displays.find(view);
    if (found == content_displays.end()) return;
    const auto live = send(view, "contentViews");
    auto& displays = found->second;
    std::erase_if(displays, [&](ChunkDisplay& display) {
        std::erase_if(display.visible_views, [&](ObjcId child) { return !contains(live, child); });
        for (auto& slot : display.text_views) {
            if (slot.view && !contains(live, slot.view.get())) slot = {};
        }
        if (!contains(live, display.reused_view)) display.reused_view = nullptr;
        return display.visible_views.empty() && !display.reused_view;
    });
    if (displays.empty()) content_displays.erase(found);
}

void PakRouteObserver::State::prune_entries() {
    if (chunk_entries.empty() && non_replayable_chunks.empty()) return;
    std::unordered_set<ObjcId> retained;
    retained.insert(latest_chunk);
    if (pending_choice.previous) retained.insert(pending_choice.previous);
    for (const auto& [view, display] : simple_displays) {
        retained.insert(display.chunk);
        if (display.previous) retained.insert(display.previous);
    }
    for (const auto& [view, displays] : content_displays) {
        for (const auto& display : displays) {
            if (display.chunk) retained.insert(display.chunk);
            if (display.previous_chunk) retained.insert(display.previous_chunk);
        }
    }
    std::erase_if(chunk_entries, [&](const auto& entry) { return !retained.contains(entry.first); });
    if (non_replayable_chunks.empty()) return;
    const auto state = send(active_story, "state");
    for (int i = 0, n = send<int>(state, "numberOfChunks"); i < n; ++i) {
        const auto chunk = send(state, "chunkAtIndex:", i);
        if (non_replayable_chunks.contains(chunk)) retained.insert(chunk);
    }
    std::erase_if(non_replayable_chunks, [&](ObjcId chunk) { return !retained.contains(chunk); });
}

void PakRouteObserver::State::load_map_titles() {
    if (!search_item || !search_class) return;
    const auto item = search_item(search_class, item_selector, objects.string_with_utf8("map.json"));
    if (!item) return;
    const auto route = container_for(api.object_getIvar(item, parent_ivar));
    if (route == RouteContainer::none || route == map_route) return;
    const auto container = container_directory(route);
    ObjcId zh{};
    if (overlay) {
        for (const auto* pak : {overlay.get(), overlay->book_volume(route)}) {
            if (!pak) continue;
            const auto index = pak->find(container, "map.json");
            if (index != pak->entries.size()) zh = entry_data(*pak, index);
            if (zh) break;
        }
    } else {
        zh = from_loose("map", "json", LocaleMode::zh, container);
    }
    if (!zh) return;
    const auto en = typed_imp<NoArgObjectFn>(item_data_original.wait())(item, item_data_selector);
    if (!en) return;
    const auto member = [&](ObjcId dictionary, const char* name) {
        return send(dictionary, "objectForKey:", objects.string_with_utf8(name));
    };
    const auto source = member(parse_json(json_class, json_selector, en, 0, nullptr), "locations");
    const auto target = member(parse_json(json_class, json_selector, zh, 0, nullptr), "locations");
    if (!source || !target) return;
    std::vector<std::pair<std::string, std::string>> titles;
    const auto keys = send(source, "allKeys");
    for (std::uint32_t i = 0, n = count(keys); i < n; ++i) {
        const auto key = at(keys, i);
        const auto left = send(source, "objectForKey:", key);
        const auto right = send(target, "objectForKey:", key);
        for (const auto field : {"descriptiveName", "ancientDescriptiveName"}) {
            auto english = text(member(left, field));
            auto chinese = text(member(right, field));
            if (!english.empty() && !chinese.empty() && english != chinese)
                titles.emplace_back(std::move(english), std::move(chinese));
        }
    }
    map_titles = std::move(titles);
    map_route = route;
}

ObjcId PakRouteObserver::State::map_title(ObjcId title, LocaleMode mode) {
    const auto value = text(title);
    if (value.empty()) return title;
    load_map_titles();
    for (const auto& [en, zh] : map_titles) {
        if (value != en && value != zh) continue;
        // A waypoint may already be in the requested language when passed to a rewind prompt.
        remember_ui_pair(en, zh);
        const auto& target = mode == LocaleMode::zh ? zh : en;
        if (value == target) return title;
        if (const auto translated = objects.string_with_utf8(target.c_str())) return translated;
        break;
    }
    return title;
}

ObjcId localized_map_title(ObjcId title, LocaleMode mode) noexcept {
    const auto state = hook_state.acquire();
    if (state && state->views_enabled && state->callbacks_ready.load(std::memory_order_acquire)) {
        try {
            const std::lock_guard lock{state->knot_mutex};
            return state->map_title(title, mode);
        } catch (...) {}
    }
    return title;
}

OwnedObject PakRouteObserver::State::replay_chunk(ObjcId chunk, ObjcId context, ObjcId before) {
    ObjcId name{};
    if (const auto entry = chunk_entries.find(chunk); entry != chunk_entries.end()) {
        name = entry->second.name.get();
        if (entry->second.context) context = entry->second.context.get();
    }
    if (!name && chunk_entry_name) name = api.object_getIvar(chunk, chunk_entry_name);
    if (!name) name = send(send(chunk, "entryStitch"), "fullName");
    if (!name || !context) return {};
    const auto logic = own(copy_context(context));
    if (!logic || logic.get() == context) return {};
    const auto allocated = objects.alloc(chunk_class);
    if (!allocated) return {};
    auto shadow = own(send(allocated, "initWithStitchName:inLogicContext:parent:", name, logic.get(), active_story));
    if (shadow) {
        struct RestoreTarget {
            ObjcId previous = replay_chunk_target;
            ObjcId source = replay_source_array;
            ~RestoreTarget() { replay_chunk_target = previous; replay_source_array = source; }
        } restore;
        replay_chunk_target = shadow.get();
        replay_source_array = before;
        send<void>(shadow.get(), "setSilent:", 1);
        send<void>(shadow.get(), "processResult");
    }
    return shadow;
}

void PakRouteObserver::State::layout_text(ObjcId label) const {
    send<void>(label, "setNeedsTextLayout");
    send<void>(label, "setNeedsLayout");
}

void PakRouteObserver::State::layout_chunk(ObjcId view) const {
    layout_text(send(view, "contentView"));
    layout_text(send(view, "titleView"));
    send<void>(view, "setNeedsLayout");
    send<void>(view, "sizeToFit");
    send<void>(view, "layoutSubviews");
}

bool PakRouteObserver::State::is_non_replayable_chunk(ObjcId chunk, bool* combat) const {
    const auto data = send(chunk, "extraData");
    const auto enabled = [&](const char* key) {
        if (!data) return false;
        const auto flag = send(data, "objectForKey:", objects.string_with_utf8(key));
        return send<int>(flag, "boolValue") != 0;
    };
    const bool combat_only = enabled("isCombatOnlyChunk");
    if (combat) *combat = combat_only;
    return combat_only || non_replayable_chunks.contains(chunk) || enabled("isDiceScratchChunk");
}

namespace {
using FightNode = native_json::JsonValue;

// Saved rounds contain the rendered strings. Match the same branches of the
// two scene trees without running game logic or advancing the combat RNG.
std::string report_key(std::string_view value) {
    std::string result;
    while (!value.empty()) {
        // A stop at the end of a play disappears before a joining comma.
        if (value.starts_with("。")) { value.remove_prefix(3); continue; }
        const auto c = value.front();
        value.remove_prefix(1);
        if (c == ' ' || c == '\t' || c == '\r' || c == '.') continue;
        result += c >= 'A' && c <= 'Z' ? static_cast<char>(c + ('a' - 'A')) : c;
    }
    return result;
}

struct SavedReport {
    struct Part { std::string key, output; };
    using Parts = std::vector<Part>;
    const std::string input;
    const bool to_english;
    const std::string enemy_en, enemy_zh;
    Parts pieces;

    Part literal(std::string_view en, std::string_view zh) const {
        return {report_key(to_english ? zh : en), std::string{to_english ? en : zh}};
    }

    Parts expand(const FightNode& en, const FightNode& zh) const {
        if (en.kind != zh.kind) return {};
        if (en.kind == FightNode::Kind::string) return {literal(en.string_value, zh.string_value)};
        if (en.kind == FightNode::Kind::array) {
            Parts result(1);
            std::size_t i = 0;
            for (const auto& left : en.array_value) {
                // The locale compiler removes standalone English space nodes.
                const bool space = left.kind == FightNode::Kind::string && left.string_value == " ";
                if (space && (i == zh.array_value.size() || zh.array_value[i].string_value != " ")) {
                    if (to_english) {
                        for (auto& part : result) part.output += ' ';
                    }
                    continue;
                }
                if (i == zh.array_value.size()) return {};
                const auto tails = expand(left, zh.array_value[i++]);
                Parts joined;
                for (const auto& head : result) {
                    for (const auto& tail : tails) {
                        auto key = head.key + tail.key;
                        if (input.find(key) == input.npos) continue;
                        if (joined.size() >= 256) return {};
                        joined.push_back({std::move(key), head.output + tail.output});
                    }
                }
                if (joined.empty()) return {};
                result = std::move(joined);
            }
            if (i != zh.array_value.size()) return {};
            return result;
        }
        if (const auto tag = en.member("tag"); tag && !tag->array_value.empty()) {
            const auto& name = tag->array_value.front().string_value;
            // Plays are matched separately from the surrounding format string.
            if (name == "PLAYER TEXT" || name == "MONSTER TEXT") return Parts(1);
            if (name == "the monster" || name == "The monster") {
                const auto article = name.starts_with('T') ? "The " : "the ";
                return {literal(article + enemy_en, enemy_zh), literal("he", "他"),
                        literal("she", "她"), literal("it", "它"), literal("they", "他们")};
            }
            return {};
        }
        Parts result;
        const auto add = [&](const FightNode& left, const FightNode& right) {
            for (auto& part : expand(left, right)) result.push_back(std::move(part));
        };
        for (const auto key : {"sequence", "cycle", "random", "then", "otherwise"}) {
            const auto left = en.member(key), right = zh.member(key);
            if (!left || !right) continue;
            if (key == std::string_view{"then"} || key == std::string_view{"otherwise"}) {
                add(*left, *right);
            } else if (left->array_value.size() == right->array_value.size()) {
                for (std::size_t i = 0; i < left->array_value.size(); ++i)
                    add(left->array_value[i], right->array_value[i]);
            }
        }
        return result;
    }

    void collect(const FightNode& en, const FightNode& zh, unsigned levels = 0) {
        if (en.kind == FightNode::Kind::object && !en.member("tag") && !en.member("condition") &&
            !en.member("sequence") && !en.member("cycle") && !en.member("random")) {
            for (const auto& [key, value] : en.object_value) {
                if (const auto other = zh.member(key)) collect(value, *other, levels);
            }
        } else if (levels && en.kind == FightNode::Kind::array) {
            if (en.array_value.size() != zh.array_value.size()) return;
            for (std::size_t i = 0; i < en.array_value.size(); ++i)
                collect(en.array_value[i], zh.array_value[i], levels - 1);
        } else {
            for (auto& part : expand(en, zh)) {
                if (part.key.size() > 1 && !part.output.empty() && input.find(part.key) != input.npos)
                    pieces.push_back(std::move(part));
            }
        }
    }

    std::string render(const FightNode& en, const FightNode& zh) {
        for (const auto section : {"weakeningText", "failingText", "endText", "situationContent"}) {
            const auto left = en.member(section), right = zh.member(section);
            if (!left || !right) continue;
            if (std::string_view{section} != "situationContent") {
                collect(*left, *right);
                continue;
            }
            for (const auto& [name, situation] : left->object_value) {
                const auto other = right->member(name);
                if (!other) continue;
                for (const auto key : {"plays", "formatStrings"}) {
                    const auto a = situation.member(key), b = other->member(key);
                    if (a && b) collect(*a, *b, std::string_view{key} == "plays" ? 2 : 3);
                }
            }
        }
        // Two incompatible translations of the same prefix make the round ambiguous.
        std::unordered_map<std::size_t, std::optional<std::string>> matched{{0, std::string{}}};
        const auto extend = [&](std::size_t end, std::optional<std::string> text) {
            const auto [it, inserted] = matched.try_emplace(end, std::move(text));
            if (!inserted && it->second != text) it->second.reset();
        };
        for (std::size_t i = 0; i < input.size(); ++i) {
            if (!matched.contains(i)) continue;
            const auto& prefix = matched.at(i);
            if (input[i] == '\n') {
                extend(i + 1, prefix ? std::optional{*prefix + '\n'} : std::nullopt);
                continue;
            }
            for (const auto& part : pieces) {
                if (input.compare(i, part.key.size(), part.key) != 0) continue;
                if (!prefix) {
                    extend(i + part.key.size(), std::nullopt);
                    continue;
                }
                auto next = *prefix;
                while (!next.empty() && next.back() == ' ') next.pop_back();
                const auto first = part.output.find_first_not_of(' ');
                if (first == std::string::npos) continue;
                const auto tail = std::string_view{part.output}.substr(first);
                if (tail.starts_with(',') || tail.starts_with("，")) {
                    if (next.ends_with('.')) next.pop_back();
                    if (next.ends_with("。")) next.resize(next.size() - 3);
                } else if (to_english && !next.empty() && !next.ends_with('\n') && !tail.starts_with('<')) {
                    next += ' ';
                }
                next += tail;
                extend(i + part.key.size(), std::move(next));
            }
        }
        return matched[input.size()].value_or("");
    }
};
}

void PakRouteObserver::State::recover_combat_pairs(ObjcId chunk, LocaleMode mode) {
    if (!search_item || !search_class) return;
    const auto member = [&](ObjcId dictionary, const char* key) {
        return send(dictionary, "objectForKey:", objects.string_with_utf8(key));
    };
    const auto battle = member(send(chunk, "extraData"), "combat");
    const auto ref = text(member(member(battle, "enemyData"), "ref"));
    if (ref.empty() || ref.find_first_of("/\\") != ref.npos) return;
    const auto array = send(chunk, "evaluatedContentObjects");
    const bool to_english = mode == LocaleMode::en;
    std::optional<FightNode> en, zh;
    for (std::uint32_t i = 0, n = count(array); i < n; ++i) {
        const auto value = at(array, i);
        if (!is_kind(value, string_class) || localized_ui_title(value, mode) != value) continue;
        auto input = text(value);
        if (input.empty() || input.size() > 16384) continue;
        const auto other = to_english ? LocaleMode::zh : LocaleMode::en;
        if (localized_ui_title(value, other) != value) continue;
        if (!en) {
            const auto path = "FightScenes/" + ref + ".json";
            const auto item = search_item(search_class, item_selector, objects.string_with_utf8(path.c_str()));
            if (!item) return;
            const auto read = [&](LocaleMode language) -> std::optional<FightNode> {
                LocaleState::ScopedThreadMode scope{language};
                const auto data = send(item, "data");
                const auto bytes = send<const char*>(data, "bytes");
                const auto length = send<std::uint32_t>(data, "length");
                if (!bytes || !length || length > 4 * 1024 * 1024) return {};
                std::wstring error;
                return native_json::parse_json({bytes, length}, error);
            };
            en = read(LocaleMode::en);
            zh = read(LocaleMode::zh);
            if (!en || !zh || !en->member("name") || !zh->member("name")) return;
        }
        const auto& name = en->member("name")->string_value;
        auto translated_name = zh->member("name")->string_value;
        if (ref == "beggar_tutorial" && translated_name == "Beggar") translated_name = "乞丐";
        SavedReport report{report_key(input), to_english, name, translated_name, {}};
        // classifyWin: appends a UI format after the scene text, including legacy saves.
        const auto suffix = report.input.rfind("<br><i>");
        if (suffix != std::string::npos && report.input.ends_with("</i>")) {
            const auto tag = input.rfind("<i>");
            if (tag == input.npos || tag < 4) continue;
            auto message = input.substr(tag + 3, input.size() - tag - 7);
            const auto divider = to_english ? std::string_view{"。"} : std::string_view{". "};
            const auto end = message.find(divider);
            if (end == message.npos) continue;
            auto loss = message.substr(0, end);
            const auto rating = message.substr(end + divider.size());
            const auto translated = text(localized_ui_title(objects.string_with_utf8(rating.c_str()), mode));
            if (translated.empty() || translated == rating) continue;
            const auto zero = loss == "损失了否点体力" || loss == "未损失体力" || loss == "No stamina lost";
            if (!zero) {
                const auto first = loss.find_first_of("0123456789");
                if (first == loss.npos) continue;
                const auto number = loss.substr(first, loss.find_first_not_of("0123456789", first) - first);
                if (loss != (to_english ? "损失了" + number + "点体力" : number + " stamina lost")) continue;
                loss = to_english ? number + " stamina lost" : "损失了" + number + "点体力";
            } else {
                loss = to_english ? "No stamina lost" : "未损失体力";
            }
            report.pieces.push_back({report.input.substr(suffix),
                "<br><i>" + loss + (to_english ? ". " : "。") + translated + "</i>"});
        }
        const auto output = report.render(*en, *zh);
        if (output.empty() || report_key(output) == report.input) continue;
        const auto contains_han = [](std::string_view text) {
            return std::any_of(text.begin(), text.end(), [](unsigned char c) { return c >= 0xe4 && c <= 0xe9; });
        };
        if (contains_han(input) != to_english || contains_han(output) == to_english) continue;
        if (to_english) {
            remember_ui_pair(output, input);
            constexpr std::string_view legacy = "损失了否点体力。";
            if (const auto at_loss = input.rfind(legacy); at_loss != input.npos) {
                input.replace(at_loss, legacy.size(), "未损失体力。");
                remember_ui_pair(output, input);
            }
        } else {
            remember_ui_pair(input, output);
        }
    }
}

void PakRouteObserver::State::localize_chunk_array(ObjcId chunk, LocaleMode mode) const {
    const auto array = send(chunk, "evaluatedContentObjects");
    const auto selector = api.sel_registerName("replaceObjectAtIndex:withObject:");
    using Replace = void (*)(ObjcId, Selector, std::uint32_t, ObjcId);
    const auto replace = typed_imp<Replace>(implementation(array, selector, "v16@0:4I8@12"));
    if (!replace) return;
    for (std::uint32_t i = 0, n = count(array); i < n; ++i) {
        const auto value = at(array, i);
        if (!is_kind(value, string_class)) continue;
        const auto next = localized_ui_title(value, mode);
        if (next && next != value && !text(next).empty()) replace(array, selector, i, next);
    }
}

ObjcId PakRouteObserver::State::localized_markup(const ContentSlot& slot, LocaleMode mode) const {
    const auto initial = objects.string_with_utf8(slot.initial_markup.c_str());
    if (!initial) return nullptr;
    const auto other = mode == LocaleMode::en ? LocaleMode::zh : LocaleMode::en;
    bool matched = false;
    const auto translate = [&](ObjcId part) {
        const auto target = localized_ui_title(part, mode);
        if (target && target != part) {
            matched = true;
            return target;
        }
        const auto counterpart = localized_ui_title(part, other);
        if (!counterpart || counterpart == part) return part;
        matched = true;
        return localized_ui_title(counterpart, mode);
    };
    const auto first = translate(initial);
    if (slot.appended.empty()) return matched ? first : nullptr;
    auto combined = text(first);
    for (const auto& fragment : slot.appended) combined += text(translate(fragment.get()));
    return matched ? objects.string_with_utf8(combined.c_str()) : nullptr;
}

bool PakRouteObserver::State::refresh_content(ObjcId view, const ChunkDisplay& display, ObjcId shadow, LocaleMode mode) {
    if (display.text_views.empty()) return false;

    std::vector<ObjcId> after_strings;
    if (shadow) {
        const auto after = send(shadow, "evaluatedContentObjects");
        for (std::uint32_t i = 0, n = count(after); i < n; ++i) {
            const auto item = at(after, i);
            if (!is_kind(item, string_class)) continue;
            if (text(item).find_first_not_of(" \t\r\n\v\f") == std::string::npos) return false;
            after_strings.push_back(item);
        }
        if (after_strings.size() < display.text_views.size()) return false;
    }
    const auto parser = reinterpret_cast<ObjcId>(api.objc_getClass("INKMarkupParser"));
    const auto font = send(send(view, "skin"), "fontSet");
    const auto styles = send(view, "extraTextStyles");
    const auto content_selector = api.sel_registerName("setContent:");
    bool updated = false;
    for (std::size_t i = 0; i < display.text_views.size(); ++i) {
        const auto& slot = display.text_views[i];
        const auto chunk_view = slot.view.get();
        if (!contains(send(view, "contentViews"), chunk_view)) continue;
        ObjcId next{};
        if (!shadow) {
            next = localized_markup(slot, mode);
            if (text(next).empty()) continue;
        } else if ((i + 1 == display.text_views.size() && i + 1 < after_strings.size()) || !slot.appended.empty()) {
            auto combined = text(after_strings[i]);
            if (i + 1 == display.text_views.size()) {
                for (std::size_t j = i + 1; j < after_strings.size(); ++j) {
                    combined += "<br><br>";
                    combined += text(after_strings[j]);
                }
            }
            for (const auto& fragment : slot.appended) combined += text(localized_ui_title(fragment.get(), mode));
            next = objects.string_with_utf8(combined.c_str());
        } else {
            next = after_strings[i];
        }
        if (!next) continue;
        const auto styled = send(parser, "attributedStringFromMarkedUpString:withFont:customStyles:options:",
                                 next, font, styles, 0u);
        if (!styled) continue;
        if (const auto set_content = implementation(chunk_view, content_selector)) {
            typed_imp<KnotInitFn>(set_content)(chunk_view, content_selector, styled);
        } else {
            const auto label = send(chunk_view, "contentView");
            const auto attributed = api.sel_registerName("setAttributedText:");
            const auto set_text = implementation(label, attributed);
            if (!set_text) continue;
            typed_imp<KnotInitFn>(set_text)(label, attributed, styled);
        }
        layout_chunk(chunk_view);
        updated = true;
    }
    return updated;
}

bool PakRouteObserver::State::refresh_selected_title(ObjcId view, ChunkDisplay& display, ObjcId shadow_options) {
    const auto reused = display.reused_view;
    if (!contains(send(view, "contentViews"), reused)) return false;
    const auto live_options = send(display.previous_chunk, "options");
    const auto matches_title = [&](ObjcId option) {
        const auto title = text(send(option, "title"));
        return !title.empty() && (title == display.selected_title || title == display.alternate_title);
    };
    auto path = display.selected_path;
    if (path.empty()) {
        for (const auto options : {live_options, shadow_options}) {
            for (std::uint32_t i = 0, n = count(options); i < n; ++i) {
                const auto option = at(options, i);
                if (!matches_title(option)) continue;
                const auto candidate = text(send(option, "linkPath"));
                if (candidate.empty()) continue;
                if (!path.empty() && path != candidate) return false;
                path = candidate;
            }
        }
    }
    if (path.empty()) return false;
    ObjcId matched{};
    for (std::uint32_t i = 0, n = count(shadow_options); i < n; ++i) {
        const auto option = at(shadow_options, i);
        if (text(send(option, "linkPath")) != path) continue;
        const auto title = send(option, "title");
        if (matches_title(option)) { matched = title; break; }
        if (i < count(live_options)) {
            const auto live = at(live_options, i);
            if (text(send(live, "linkPath")) == path && matches_title(live)) { matched = title; break; }
        }
        if (!matched) matched = title;
    }
    if (!matched) return false;
    const auto pin = hold(reused);
    if (!pin) return false;
    display.selected_path = std::move(path);
    display.alternate_title = text(matched);
    send<void>(reused, "setTitle:", matched);
    layout_chunk(reused);
    return true;
}

void PakRouteObserver::State::refresh_simple(ObjcId view, const SimpleDisplay& display, ObjcId shadow) {
    const auto selector = api.sel_registerName("initWithFrame:forChunk:textColor:useOutOfMetaphorOptions:");
    const auto allocated = objects.alloc(api.object_getClass(view));
    const auto init = implementation(allocated, selector);
    if (!init) { objects.release(allocated); return; }
    const auto next = own(typed_imp<SimpleInit>(init)(allocated, selector, display.frame, shadow,
                                                      display.color.get(), display.out_of_metaphor));
    if (!next) return;
    const auto label = ivar(view, simple_label);
    if (const auto source_label = ivar(next.get(), simple_label)) {
        send<void>(label, "setAttributedText:", send(source_label, "attributedText"));
        layout_text(label);
    }
    const auto options = ivar(view, simple_options);
    const auto shadow_options = ivar(next.get(), simple_options);
    std::vector<bool> used(count(shadow_options));
    for (std::uint32_t i = 0, n = count(options); i < n; ++i) {
        const auto button = at(options, i);
        if (!is_kind(button, simple_option_class)) continue;
        const auto path = text(ivar(button, simple_option_path));
        if (path.empty()) continue;
        for (std::uint32_t j = 0; j < used.size(); ++j) {
            if (used[j]) continue;
            const auto candidate = at(shadow_options, j);
            if (!is_kind(candidate, simple_option_class)) continue;
            if (text(ivar(candidate, simple_option_path)) != path) continue;
            const auto option_label = ivar(button, simple_option_label);
            const auto source_label = ivar(candidate, simple_option_label);
            if (const auto rich = send(source_label, "attributedText")) {
                send<void>(option_label, "setAttributedText:", rich);
            } else if (const auto title = send(source_label, "text")) {
                send<void>(option_label, "setText:", title);
            }
            layout_text(option_label);
            send<void>(option_label, "sizeToFit");
            send<void>(button, "setNeedsLayout");
            send<void>(button, "sizeToFit");
            send<void>(button, "layoutSubviews");
            used[j] = true;
            break;
        }
    }
    send<void>(view, "setNeedsLayout");
    send<void>(view, "sizeToFit");
    send<void>(view, "layoutSubviews");
}

void PakRouteObserver::State::refresh_views(LocaleMode mode) {
    const ReentrancyGuard guard{replaying};
    struct Choice {
        std::string path, previous;
        OwnedObject title;
    };
    std::vector<Choice> choices;
    const auto story = hold(active_story);
    const auto state = send(story.get(), "state");
    const auto latest = send(state, "latestChunk");
    const auto pinned_options = hold(options_view);
    auto updated_options = own(nullptr);
    std::vector<OwnedObject> changed_content;
    const auto option_at = [&](ObjcId view, ObjcId buttons, std::uint32_t i) {
        const auto option = send(view, "optionViewAtIndex:", static_cast<int>(i));
        return option ? option : at(buttons, i);
    };
    const auto layout_option = [&](ObjcId option) {
        // The centered title needs the full width assigned by ChunkView.
        layout_text(send(option, "titleView"));
        send<void>(option, "setNeedsLayout");
        send<void>(option, "sizeToFit");
    };
    if (title_options && pinned_options) {
        const auto buttons = send(pinned_options.get(), "optionViews");
        for (std::uint32_t i = 0, n = count(buttons); i < n; ++i) {
            const auto button = option_at(pinned_options.get(), buttons, i);
            const auto title = send(button, "title");
            const auto next = localized_ui_title(title, mode);
            if (!next || next == title) continue;
            send<void>(pinned_options.get(), "setOptionTitleAtIndex:to:", static_cast<int>(i), next);
            layout_option(button);
            updated_options = hold(pinned_options.get());
        }
    }
    if ((!roots.empty() && state) || !content_displays.empty()) {
        std::vector<OwnedObject> views;
        views.reserve(content_displays.size());
        for (const auto& [view, displays] : content_displays) {
            auto pin = hold(view);
            if (pin) views.push_back(std::move(pin));
        }
        for (const auto& view : views) prune_content(view.get());
        auto current_options_view = pinned_options.get();
        if (!title_options && (!current_options_view || options_chunk != latest)) {
            for (const auto& view : views) {
                const auto parent = send(view.get(), "superview");
                if (send(parent, "storyContentView") != view.get()) continue;
                if (const auto recovered = send(parent, "storyOptionsView")) {
                    current_options_view = recovered;
                    break;
                }
            }
        }
        const auto live_options_view = hold(current_options_view);

        std::vector<ObjcId> history;
        std::vector<bool> skip_replay;
        std::unordered_map<ObjcId, std::size_t> by_array;
        std::unordered_map<ObjcId, std::size_t> by_chunk;
        for (int i = 0, n = send<int>(state, "numberOfChunks"); i < n; ++i) {
            const auto chunk = send(state, "chunkAtIndex:", i);
            const auto array = send(chunk, "evaluatedContentObjects");
            // Live turns can use temporary one-element arrays. Resolve their pairs
            // before refreshing any view, including those without a history binding.
            bool combat{};
            skip_replay.push_back(is_non_replayable_chunk(chunk, &combat));
            if (combat) {
                recover_combat_pairs(chunk, mode);
                localize_chunk_array(chunk, mode);
            }
            if (array) by_array.emplace(array, history.size());
            by_chunk.emplace(chunk, history.size());
            history.push_back(chunk);
        }

        struct DisplayRef { std::size_t view; ChunkDisplay* display; };
        std::vector<std::vector<DisplayRef>> displayed(history.size());
        std::vector<bool> changed(views.size());
        for (std::size_t i = 0; i < views.size(); ++i) {
            const auto found = content_displays.find(views[i].get());
            if (found == content_displays.end()) continue;
            for (auto& display : found->second) {
                const auto array = by_array.find(display.content_array.get());
                const auto bound = by_chunk.find(display.chunk);
                if (array == by_array.end() && bound == by_chunk.end()) {
                    if (refresh_content(views[i].get(), display, nullptr, mode)) changed[i] = true;
                    continue;
                }
                const auto j = array != by_array.end() ? array->second : bound->second;
                const auto chunk = history[j];
                const auto previous = j ? history[j - 1] : nullptr;
                if (display.chunk != chunk || display.previous_chunk != previous) bind_display(display, chunk, previous);
                displayed[j].push_back({i, &display});
            }
        }
        prune_entries();

        struct SimpleRef { OwnedObject view; const SimpleDisplay* display; };
        std::vector<std::vector<SimpleRef>> simple(history.size());
        for (const auto& [view, display] : simple_displays) {
            const auto index = by_chunk.find(display.chunk);
            if (index != by_chunk.end()) {
                if (auto pin = hold(view)) simple[index->second].push_back({std::move(pin), &display});
            }
        }
        auto previous_shadow = own(nullptr);
        for (std::size_t i = 0; i < history.size(); ++i) {
            const auto chunk = history[i];
            if (!chunk) { previous_shadow.reset(); continue; }
            if (skip_replay[i]) {
                previous_shadow.reset();
                for (const auto& ref : displayed[i]) {
                    if (refresh_content(views[ref.view].get(), *ref.display, nullptr, mode)) changed[ref.view] = true;
                }
                continue;
            }
            if (roots.empty()) continue;
            for (const auto& ref : displayed[i]) {
                if (refresh_selected_title(views[ref.view].get(), *ref.display,
                                           send(previous_shadow.get(), "options"))) changed[ref.view] = true;
            }
            const bool selected_next = i + 1 < history.size() &&
                std::any_of(displayed[i + 1].begin(), displayed[i + 1].end(), [](const DisplayRef& ref) {
                    return ref.display->reused_view && (!ref.display->selected_title.empty() || !ref.display->selected_path.empty());
                });
            previous_shadow.reset();
            if (chunk != latest && displayed[i].empty() && simple[i].empty() && !selected_next) continue;
            const auto context = i == 0 ? send(state, "initialLogicContext") : send(history[i - 1], "logicContext");
            const auto before = send(chunk, "evaluatedContentObjects");
            auto shadow = replay_chunk(chunk, context, before);
            if (!shadow) continue;
            for (const auto& ref : displayed[i]) {
                if (refresh_content(views[ref.view].get(), *ref.display, shadow.get(), mode)) changed[ref.view] = true;
            }
            for (const auto& ref : simple[i]) refresh_simple(ref.view.get(), *ref.display, shadow.get());
            previous_shadow = std::move(shadow);
        }

        if (!title_options && latest && !history.empty() && history.back() == latest && previous_shadow) {
            const auto option_view = live_options_view.get();
            const auto current = send(latest, "options");
            const auto other = send(previous_shadow.get(), "options");
            const auto count_other = count(other);
            std::vector<bool> used(count_other);
            const auto buttons = send(option_view, "optionViews");
            const auto visible = count(buttons);
            const bool bound = option_view == options_view && options_chunk == latest;
            for (std::uint32_t i = 0, n = count(current); i < n; ++i) {
                const auto option = at(current, i);
                const auto path = text(send(option, "linkPath"));
                if (path.empty()) continue;
                for (std::uint32_t j = 0; j < count_other; ++j) {
                    if (used[j]) continue;
                    const auto candidate = at(other, j);
                    if (text(send(candidate, "linkPath")) != path) continue;
                    const auto title = send(candidate, "title");
                    if (!title) continue;
                    used[j] = true;
                    const auto previous = text(send(option, "title"));
                    choices.push_back({path, previous, hold(title)});
                    const auto button = i < visible ? option_at(option_view, buttons, i) : nullptr;
                    if (button && (bound || text(send(button, "title")) == previous)) {
                        send<void>(option, "setTitle:", title);
                        send<void>(option_view, "setOptionTitleAtIndex:to:", static_cast<int>(i), title);
                        layout_option(button);
                        if (!updated_options) updated_options = hold(option_view);
                    }
                    break;
                }
            }
        }
        for (std::size_t i = 0; i < views.size(); ++i) {
            if (changed[i]) changed_content.push_back(std::move(views[i]));
        }
    }
    std::vector<OwnedObject> parents;
    const auto add_parent = [&](ObjcId parent) {
        if (parent && std::none_of(parents.begin(), parents.end(), [parent](const OwnedObject& pin) { return pin.get() == parent; })) {
            if (auto pin = hold(parent)) parents.push_back(std::move(pin));
        }
    };
    const auto options_parent = send(updated_options.get(), "superview");
    const auto options_content = send(options_parent, "storyContentView");
    if (options_content && std::none_of(changed_content.begin(), changed_content.end(),
                                      [options_content](const OwnedObject& pin) { return pin.get() == options_content; })) {
        if (auto pin = hold(options_content)) changed_content.push_back(std::move(pin));
    }
    for (const auto& view : changed_content) {
        add_parent(send(view.get(), "superview"));
        send<void>(view.get(), "allowLayoutUpdate");
        send<void>(view.get(), "setNeedsLayout");
        send<void>(view.get(), "layoutSubviews");
    }
    send<void>(updated_options.get(), "setNeedsLayout");
    send<void>(updated_options.get(), "layoutSubviews");
    add_parent(options_parent);
    for (const auto& pin : parents) {
        const auto parent = pin.get();
        send<void>(parent, "setNeedsLayout");
        send<void>(parent, "layoutSubviews");
        send<void>(parent, "updateContentSize");
    }
    const auto visible_markers = markers;
    for (const auto view : visible_markers) {
        if (std::find(markers.begin(), markers.end(), view) == markers.end()) continue;
        const auto pin = hold(view);
        if (!pin) continue;
        const auto info = send(view, "userInfo");
        auto path = text(send(info, "linkPath"));
        if (path.empty()) path = text(send(info, "objectForKey:", objects.string_with_utf8("linkPath")));
        if (path.empty()) path = text(info);
        const auto title = send(view, "title");
        const auto previous = text(title);
        ObjcId next{};
        for (const auto& choice : choices) {
            if (path == choice.path) { next = choice.title.get(); break; }
            if (!next && !previous.empty() && previous == choice.previous) next = choice.title.get();
        }
        if (!next) next = localized_ui_title(title, mode);
        if (!next || next == title) next = map_title(title, mode);
        if (next && next != title) {
            send<void>(view, "setTitle:", next);
            send<void>(view, "setNeedsRestyle");
        }
    }
}

bool PakRouteObserver::State::prepare_knots(RuntimeBridge& bridge) noexcept {
    if (!api.ivar_getTypeEncoding) return false;
    knot_class = api.objc_getClass("INKKnot");
    if (!knot_class) return false;
    const auto object_ivar = [&](const char* name) -> ObjcIvar {
        const auto ivar = bridge.validated_ivar(knot_class, name);
        const auto type = ivar ? api.ivar_getTypeEncoding(ivar) : nullptr;
        return type && *type == '@' ? ivar : nullptr;
    };
    knot_filename = object_ivar("_indexedContentFilename");
    knot_stitches = object_ivar("_stitches");
    if (!knot_filename || !knot_stitches) return false;
    constexpr std::array names{"_buildingBlocks", "_indexedContent", "_indexedStitchRanges"};
    for (std::size_t index = 0; index < names.size(); ++index) {
        const auto ivar = object_ivar(names[index]);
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
    const auto publish = [&](ObjcMethod method, std::string_view encoding, Imp replacement, HookSlot& fallback) {
        if (!encoding_equals(api.method_getTypeEncoding(method), encoding)) return false;
        const auto original = api.method_getImplementation(method);
        if (!original || original == replacement) return false;
        fallback.store(original);
        return true;
    };
    if (!publish(knot_init_method, knot_init_encoding, callback_imp(&knot_init_hook), knot_init_fallback) ||
        !publish(knot_stitch_method, class_method_encoding, callback_imp(&knot_stitch_hook), knot_stitch_fallback) ||
        !publish(knot_block_method, class_method_encoding, callback_imp(&knot_block_hook), knot_block_fallback))
        return false;
    return knot_cleanup.stage(api, transaction, knot_class, callback_imp(&knot_dealloc_hook)) &&
        transaction.stage(knot_init_method, knot_init_encoding, callback_imp(&knot_init_hook),
                          knot_init_original, knot_init_fallback.load()) &&
        transaction.stage(knot_stitch_method, class_method_encoding, callback_imp(&knot_stitch_hook),
                          knot_stitch_original, knot_stitch_fallback.load()) &&
        transaction.stage(knot_block_method, class_method_encoding, callback_imp(&knot_block_hook),
                          knot_block_original, knot_block_fallback.load());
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
    const auto name = objects.utf8_string(api.object_getIvar(self, knot_filename));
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
    } else if (search_item && search_class) {
        const auto& story = story_pairs[index];
        const std::array members{story.json, story.ink};
        const auto original = typed_imp<NoArgObjectFn>(item_data_original.wait());
        for (std::size_t member = 0; original && member < members.size(); ++member) {
            if (pair[member]) continue;
            const auto name = objects.string_with_utf8(members[member].data());
            if (!name) continue;
            const auto item = search_item(search_class, item_selector, name);
            const auto parent = item ? api.object_getIvar(item, parent_ivar) : nullptr;
            if (container_for(parent) == story.container)
                pair[member] = objects.retain(original(item, item_data_selector));
        }
    }
    return pair;
}

void PakRouteObserver::State::refresh_knot(ObjcId self, RootKnot& root, LocaleMode mode) {
    if (root.active == mode || refreshing_knot) return;
    const ReentrancyGuard guard{refreshing_knot};
    const auto stitches = api.object_getIvar(self, knot_stitches);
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
            const auto filename = objects.utf8_string(api.object_getIvar(temporary, knot_filename));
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

void PakRouteObserver::State::refresh_knots(LocaleMode mode) noexcept {
    try {
        const std::lock_guard lock{knot_mutex};
        for (auto& [self, root] : roots) refresh_knot(self, root, mode);
        if (views_enabled && !replaying && std::all_of(roots.begin(), roots.end(),
                [mode](const auto& entry) { return entry.second.active == mode; })) refresh_views(mode);
    } catch (...) {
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

PakRouteObserver::~PakRouteObserver() {
    retire_after_rollback();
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
        const bool log_items = state_->logger != nullptr;
        const auto item_class = api.objc_getClass("PAK_Item");
        const auto factory_selector = bridge.selector("pakWithMemoryMappedFile:");
        const auto item_selector = bridge.selector("item:");
        const auto data_selector = bridge.selector("data");
        const auto factory_method = bridge.class_method("PAK", factory_selector);
        const auto item_method = item_selector ? bridge.class_method("PAK_Search", item_selector) : nullptr;
        const auto parent_ivar = bridge.validated_ivar(item_class, "_parent");
        const bool locale_enabled = (state_->overlay || state_->locale_loader.load) && state_->locale_state;
        const auto name_ivar = locale_enabled
            ? bridge.validated_ivar(item_class, "_name") : nullptr;
        const auto item_data_method = locale_enabled
            ? bridge.instance_method("PAK_Item", data_selector) : nullptr;
        if (!pak_class || !item_class || !factory_selector || !factory_method ||
            !parent_ivar || !encoding_equals(api.method_getTypeEncoding(factory_method), class_method_encoding) ||
            (log_items && (!item_method ||
                !encoding_equals(api.method_getTypeEncoding(item_method), class_method_encoding))) ||
            (locale_enabled && (!data_selector || !name_ivar || !item_data_method ||
                !encoding_equals(api.method_getTypeEncoding(item_data_method),
                                 object_method_encoding)))) {
            return false;
        }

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
        state_->item_method = log_items ? item_method : nullptr;
        state_->item_data_method = item_data_method;
        state_->item_data_selector = data_selector;
        state_->pak_class = pak_class;
        state_->parent_ivar = parent_ivar;
        state_->name_ivar = name_ivar;
        state_->item_selector = item_selector;
        state_->locale_enabled = locale_enabled;
        state_->gate = &gate;
        if (locale_enabled && item_method &&
            encoding_equals(api.method_getTypeEncoding(item_method), class_method_encoding)) {
            state_->search_item = typed_imp<ObjectFn>(api.method_getImplementation(item_method));
            state_->search_class = reinterpret_cast<ObjcId>(api.objc_getClass("PAK_Search"));
        }
        if (!hook_state.install(state_)) {
            return false;
        }
        state_->prepared = true;
        state_->knots_prepared = locale_enabled && state_->prepare_knots(bridge);
        if (state_->knots_prepared) {
            state_->listener_registered = state_->locale_state->register_refresh_listener(
                state_.get(), &refresh_pak_roots);
            if (!state_->listener_registered) {
                state_->prepared = false;
                hook_state.clear(state_.get());
                return false;
            }
        } else if (locale_enabled && state_->logger) {
            state_->logger->write(LogSeverity::warning, "INKKnot locale ABI unavailable");
        }
        return true;
    } catch (...) {
        hook_state.clear(state_.get());
        return false;
    }
}

bool PakRouteObserver::stage(HookTransaction& transaction) noexcept {
    if (!state_) return false;
    try {
        std::lock_guard install_lock{hook_install_mutex};
        if (!state_->prepared || state_->stage_started || state_->retired) return false;
        if (!publish_fallbacks_before_stage(*state_)) {
            return false;
        }
        state_->stage_started = true;
        const auto checkpoint = transaction.checkpoint();
        if (!stage_required_hooks(*state_, transaction)) {
            if (transaction.rollback_to(checkpoint)) state_->stage_started = false;
            return false;
        }

        const auto dealloc_checkpoint = transaction.checkpoint();
        state_->dealloc_enabled = pak_cleanup.stage(state_->api, transaction, state_->pak_class,
                                                     callback_imp(&pak_dealloc_hook));
        if (!state_->dealloc_enabled && !transaction.rollback_to(dealloc_checkpoint)) {
            if (transaction.rollback_to(checkpoint)) state_->stage_started = false;
            return false;
        }
        if (state_->dealloc_enabled && state_->knots_prepared) {
            const auto knot_checkpoint = transaction.checkpoint();
            state_->knot_enabled = state_->stage_knots(transaction);
            if (!state_->knot_enabled && !transaction.rollback_to(knot_checkpoint)) {
                if (transaction.rollback_to(checkpoint)) state_->stage_started = false;
                return false;
            }
        }

        if (state_->knot_enabled) {
            const auto view_checkpoint = transaction.checkpoint();
            state_->views_enabled = state_->stage_views(transaction);
            if (!state_->views_enabled && !transaction.rollback_to(view_checkpoint)) return false;
            if (!state_->views_enabled && state_->logger)
                state_->logger->write(LogSeverity::warning, "live story view hooks unavailable");
        }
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

void PakRouteObserver::retire_after_rollback() noexcept {
    if (!state_) return;
    try {
        std::lock_guard install_lock{hook_install_mutex};
        if (!state_->prepared || state_->retired) return;
        state_->callbacks_ready.store(false, std::memory_order_release);
        state_->views_enabled.store(false, std::memory_order_release);
        if (state_->listener_registered) {
            state_->locale_state->unregister_refresh_listener(state_.get());
            state_->listener_registered = false;
        }
        state_->prepared = false;
        state_->retired = true;
        hook_state.clear(state_.get());
        state_->release_caches();
        if (story_source.state == state_.get()) story_source = {};
    } catch (...) {
    }
}

}

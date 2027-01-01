#pragma once

#include "sfh/atlas_image.h"
#include "sfh/config.h"
#include "sfh/font_proxy.h"
#include "sfh/hook_control.h"
#include "sfh/objc_objects.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace sfh {

class DpiWindowHookState;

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
    struct State {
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
    std::shared_ptr<State> state_;
};

inline FontIdentityRegistry::FontIdentityRegistry() noexcept {
    try {
        state_ = std::make_shared<State>();
    } catch (...) {}
}

inline FontIdentityRegistry::Read FontIdentityRegistry::read(ObjcId object) const noexcept {
    if (!state_ || !object) return {};
    Read result{state_->readers.enter(), {}};
    const auto* table = state_->table.load(std::memory_order_acquire);
    const auto found = table->find(object);
    if (found != table->end()) result.name = found->second;
    return result;
}

inline std::optional<std::string> FontIdentityRegistry::find(ObjcId object) const noexcept {
    try {
        const auto found = read(object);
        if (!found.name.empty()) return std::string{found.name};
    } catch (...) {}
    return std::nullopt;
}

class FontHookState {
public:
    struct State;

    FontHookState(const RuntimeApi& api, SharedDeallocHub& dealloc, const DpiWindowHookState& dpi,
                  const Config& config, ProxyRegistry& proxies, ObjcClass proxy_class,
                  Logger* logger = nullptr, const LocaleState* locale_state = nullptr) noexcept;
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

struct FontHookState::State {
    struct RunMeta {
        RunPlan plan;
        std::vector<GlyphMetricsCache> metrics;
        std::vector<int16_t> kern_after;
        std::vector<float> prefix;
        ObjcId proxy{};
        // The page proxy is retained by the atlas owner during layout and by each live run.
        const ProxyState* proxy_state{};
        float point_size{}, kerning{}, units_to_points{};
        float pixel_scale{};
        bool lcd_texture{};
        bool map_font{};
    };

    struct RunSlice {
        std::shared_ptr<const RunMeta> meta;
        size_t begin{}, end{};
        bool wrapped{};
        bool inclusive{};
        float split_width{};
    };

    struct LineHooks {
        std::mutex mutex;
        struct Slot { ObjcId run{}; void* data{}; RunSlice slice; };
        std::array<Slot, 64> slots{};
        Slot& slot(ObjcId run) noexcept {
            return slots[(reinterpret_cast<uintptr_t>(run) >> 4) % slots.size()];
        }
        std::unordered_map<ObjcId, Slot> runs;
        ObjcMethod split{}, subrun_init{}, finish{}, render{}, label_render{};
        OriginalImpSlot split_original, subrun_init_original, finish_original, render_original, label_render_original;
        Selector invalidate_layout{};
        Selector transform{}, parent{};
        ObjcMethod label_layout{};
        OriginalImpSlot layout_original;
        ObjcClass label_class{};
        struct MotionState {
            ObjcId key{};
            float tx_px{}, ty_px{}, last_scale{}, scale_drift{};
            ULONGLONG x_stable_since{}, y_stable_since{}, scale_stable_since{};
            bool rotated{};
            bool moved_x{}, moved_y{}, zoomed{}, has_relayout{};
        };
        std::array<MotionState, 128> motion{};
        size_t next_motion{};
        std::unordered_map<ObjcId, float> pending_layouts;
        std::optional<std::ptrdiff_t> font_data, positions, text_color, image_offset;
        struct Property { Selector get{}, set{}; } url, image;
        std::ptrdiff_t data{}, start{}, end{}, origin{}, width{}, cursor{}, line_runs{}, style{}, line_count{};
        Selector count{}, at{}, replace{}, alignment{};
    };

    static bool pixel_em(float em) noexcept { return em >= .5f && em <= DynamicFontAtlas::max_pixel_em; }

    struct Pages {
        Pages(std::shared_ptr<const MasterFont> master, std::unique_ptr<DynamicFontAtlas> value)
            : western(std::move(master)), atlas(std::move(value)),
              pages(std::make_unique<std::atomic<ObjcId>[]>(atlas->page_limit())) {}

        std::shared_ptr<const MasterFont> western;
        std::shared_ptr<DynamicFontAtlas> atlas;
        std::mutex mutex;
        std::unique_ptr<std::atomic<ObjcId>[]> pages;

        bool release_pages(const ObjcObjects& objects) noexcept {
            if (!atlas) return true;
            bool released = true;
            for (uint16_t i = 0; i < atlas->page_limit(); ++i) {
                const auto proxy = pages[i].load(std::memory_order_relaxed);
                if (!proxy) continue;
                if (objects.release(proxy)) pages[i].store(nullptr, std::memory_order_relaxed);
                else released = false;
            }
            if (released) atlas.reset();
            return released;
        }
    };

    struct PixelPages : Pages {
        PixelPages(std::shared_ptr<const MasterFont> master, std::unique_ptr<DynamicFontAtlas> value,
                   const ObjcObjects& owner, int bucket)
            : Pages(std::move(master), std::move(value)), objects(owner), key(bucket) {}
        ~PixelPages() { release_pages(objects); }
        const ObjcObjects& objects;
        int key;
    };

    struct DynamicResource {
        struct LazySource {
            DynamicFontAtlasOptions options;
            std::filesystem::path game_root;
            size_t profile;
        };

        DynamicResource(std::shared_ptr<const MasterFont> master, std::unique_ptr<DynamicFontAtlas> atlas)
            : base(std::make_unique<Pages>(std::move(master), std::move(atlas))) {}
        DynamicResource(LazySource source) : lazy(std::move(source)) {}

        mutable std::mutex mutex;
        std::optional<LazySource> lazy;
        std::unique_ptr<Pages> base;
        std::array<std::shared_ptr<PixelPages>, 12> pixels;

        std::unique_ptr<DynamicFontAtlas> create_atlas(std::shared_ptr<const MasterFont>& western,
                                                     std::optional<float> em, Logger* logger) {
            const auto* source = base ? base.get() : pixels.front().get();
            if (source) {
                western = source->western;
                const auto uv = em ? std::optional{*em / western->header().units_per_em} : std::nullopt;
                return source->atlas->create_variant_atlas(*western, uv, logger);
            }
            if (!lazy) return {};
            const auto original = load_original_western_font(lazy->game_root, lazy->profile);
            if (!original || !original->master || !original->master->missing_glyph()) {
                if (logger) logger->write(LogSeverity::warning, "font western data unavailable profile=%zu",
                                          lazy->profile);
                lazy.reset();
                return {};
            }
            western = original->master;
            const auto uv = em ? std::optional{*em / western->header().units_per_em} : std::nullopt;
            auto atlas = DynamicFontAtlas::create(lazy->options, {*western, original->coverage}, uv, logger);
            if (!atlas && uv)
                atlas = DynamicFontAtlas::create(lazy->options, {*western, original->coverage}, {}, logger);
            lazy.reset();
            return atlas;
        }

        Pages* base_pages(Logger* logger) {
            std::lock_guard lock{mutex};
            if (!base) {
                std::shared_ptr<const MasterFont> western;
                auto atlas = create_atlas(western, {}, logger);
                if (atlas) base = std::make_unique<Pages>(std::move(western), std::move(atlas));
            }
            return base.get();
        }

        std::shared_ptr<PixelPages> pixel_pages(float em, const ObjcObjects& objects, Logger* logger) {
            if (!pixel_em(em)) return {};
            const auto key = std::lround(em * 4.f);
            std::shared_ptr<PixelPages> evicted;
            std::lock_guard lock{mutex};
            auto found = std::find_if(pixels.begin(), pixels.end(), [key](const auto& item) {
                return item && item->key == key;
            });
            if (found == pixels.end() ||
                std::abs((*found)->atlas->header().uv_scale * (*found)->atlas->header().units_per_em - em) > em * .012f) {
                std::shared_ptr<const MasterFont> western;
                auto next = create_atlas(western, em, logger);
                if (!next) return {};
                if (!next->uses_pixel_coverage()) {
                    base = std::make_unique<Pages>(std::move(western), std::move(next));
                    return {};
                }
                if (found == pixels.end()) --found;
                auto replacement = std::make_shared<PixelPages>(std::move(western), std::move(next), objects, key);
                evicted = std::exchange(*found, std::move(replacement));
            }
            std::rotate(pixels.begin(), found, found + 1);
            return pixels.front();
        }
    };

    State(const RuntimeApi& runtime, SharedDeallocHub& hub, const DpiWindowHookState& window,
          const Config& settings, ProxyRegistry& registry, ObjcClass cls, Logger* log, const LocaleState* locale)
        : api(runtime), dealloc(hub), dpi(window), config(settings), proxies(registry), proxy_class(cls),
          logger(log), locale_state(locale) {}

    RuntimeApi api;
    SharedDeallocHub& dealloc;
    const DpiWindowHookState& dpi;
    ObjcObjects objects{api, ObjcObjects::Lookup::cached};
    Config config;
    ProxyRegistry& proxies;
    ObjcClass proxy_class{};
    Logger* logger{};
    const LocaleState* locale_state{};
    bool has_screen_scale{};
    std::atomic<float> measured_px_per_pt{};
    ObjcClass font_data_class{};
    ObjcClass run_class{};
    Selector run_alloc_selector{};
    Imp run_alloc{};
    ObjcIvar font_data_ivar{};
    ObjcIvar font_name_ivar{};
    Selector point_size_selector{};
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
    ObjcId font_factory_receiver{};
    Selector font_factory_selector{};
    ObjcMethod markup_italic_method{};
    OriginalImpSlot init_original, run_original, shader_original;
    OriginalImpSlot marker_style_original, font_factory_original, markup_italic_original;
    HookGate* gate{};
    bool prepared{};
    bool stage_started{};
    bool retired{};
    FontIdentityRegistry identities;
    std::atomic<unsigned> identity_revision{};
    std::mutex fonts_mutex;
    std::unordered_set<ObjcId> map_fonts, emphasis_italic_fonts;
    std::map<std::pair<std::string, float>, ObjcId> scaled_western_fonts;

    // Pin the exact UIFont instances until the owning pool is drained. Other
    // users of the same AP_Font_Data (e.g. option buttons) keep their own role.
    void remember_font(std::unordered_set<ObjcId>& fonts, ObjcId font) noexcept {
        if (!font) return;
        try {
            std::lock_guard lock{fonts_mutex};
            if (!fonts.insert(font).second) return;
            if (!objects.retain(font)) fonts.erase(font);
            else identity_revision.fetch_add(1, std::memory_order_release);
        } catch (...) {}
    }
    inline static std::atomic<unsigned> next_instance{};
    const unsigned instance = ++next_instance;
    std::unordered_map<const FontMapping*, DynamicResource> dynamic_resources;
    mutable std::mutex missing_glyph_mutex;
    std::unordered_map<std::string, std::unordered_set<uint32_t>> missing_glyph_warnings;
    LineHooks lines;
};

ObjcId font_data_init_hook(ObjcId self, Selector command, ObjcId name, ObjcId data) noexcept;
void font_data_dealloc_hook(ObjcId self, Selector command) noexcept;
ObjcId font_run_hook(ObjcId self, Selector command, const uint16_t* characters,
                     uint32_t length, float kerning) noexcept;

}

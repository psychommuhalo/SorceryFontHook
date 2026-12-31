#include "sfh/font_hooks.h"
#include "sfh/dynamic_font_atlas.h"
#include "sfh/hook_slot.h"
#include "sfh/objc_objects.h"
#include "sfh/font_shader.h"
#include "sfh/typography_engine.h"

#include <algorithm>
#include <atomic>
#include <cfloat>
#include <cmath>
#include <cstring>
#include <limits>
#include <map>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace sfh {

namespace detail { bool running_under_wine() noexcept; }

#ifdef SFH_STATIC
thread_local ULONGLONG motion_test_time{};
thread_local unsigned test_window_dpi{};
#endif

namespace {
struct FontNameHash {
    using is_transparent = void;
    std::size_t operator()(std::string_view name) const noexcept {
        return std::hash<std::string_view>{}(name);
    }
};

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

struct Transform { float a, b, c, d, tx, ty; };
struct Color { float rgba[4]; };
constexpr char render_encoding[] =
    "v48@0:4{CGAffineTransform=ffffff}8(_GLKVector4={?=ffff}{?=ffff}{?=ffff}[4f])32";
constexpr char label_render_encoding[] = "v36@0:4{CGAffineTransform=ffffff}8f32";
constexpr char image_render_encoding[] = "v44@0:4{CGSize=ff}8{CGAffineTransform=ffffff}16f40";
constexpr char subrun_encoding[] = "@20@0:4@8i12i16";
constexpr char screen_encoding[] = "v44@0:4{CGRect={CGPoint=ff}{CGSize=ff}}8{CGRect={CGPoint=ff}{CGSize=ff}}24f40";
constexpr char touch_encoding[] = "v16@0:4{CGPoint=ff}8";
constexpr char hover_encoding[] = "v20@0:4{CGPoint=ff}8@16";
constexpr char wheel_encoding[] = "i24@0:4f8f12{CGPoint=ff}16";

bool rotated(Transform bounds) noexcept {
    return std::abs(bounds.b) >= 1e-4f || std::abs(bounds.c) >= 1e-4f;
}

float measured_scale(Transform bounds, float half_height, bool rotation) noexcept {
    const float scale = std::abs(bounds.d) * half_height;
    return !rotation && std::isfinite(scale) ? scale : 0.f;
}

bool pixel_em(float em) noexcept { return em >= .5f && em <= DynamicFontAtlas::max_pixel_em; }

struct LabelRenderScope {
    float scale{};
    float snap_x{}, snap_y{};
    bool allow_relayout{};
    bool had_relayout{}, mismatch{};
};

thread_local LabelRenderScope* active_label{};
thread_local std::optional<float> layout_scale;

struct RunSlice {
    std::shared_ptr<const RunMeta> meta;
    size_t begin{}, end{};
    bool wrapped{};
    bool inclusive{};
    float split_width{};
};

struct LineHooks {
    std::mutex mutex;
    struct Slot { ObjcId run{}; RunSlice slice; };
    std::array<Slot, 64> slots{};
    Slot& slot(void* run_data) noexcept {
        return slots[(reinterpret_cast<uintptr_t>(run_data) >> 4) % slots.size()];
    }
    std::unordered_multimap<void*, std::pair<ObjcId, RunSlice>> runs;
    ObjcMethod split{}, subrun_init{}, finish{}, render{}, label_render{};
    OriginalImpSlot split_original, subrun_init_original, finish_original, render_original, label_render_original;
    Selector invalidate_layout{};
    ObjcId screen_class{};
    Selector main_screen{}, screen_scale{}, transform{}, parent{};
    ObjcMethod screen_bounds{}, update{}, touch{}, hover{}, wheel{};
    OriginalImpSlot screen_original, update_original, touch_original, hover_original, wheel_original;
    std::atomic<float> input_scale{1.f};
    ObjcMethod label_layout{};
    OriginalImpSlot layout_original;
    ObjcClass label_class{}, repeating_class{};
    ObjcMethod view_render{}, image_view_render{}, image_render{};
    OriginalImpSlot view_original, image_view_original, image_original;
    std::ptrdiff_t background{}, superview{}, tile_image{};
    Selector flight_bounds{};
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

    State(const RuntimeApi& api_value, const Config& config_value, ProxyRegistry& proxies_value,
          ObjcClass proxy_class_value, Logger* logger_value,
          const LocaleState* locale_state_value)
        : api(api_value), config(config_value), proxies(&proxies_value),
          proxy_class(proxy_class_value), logger(logger_value), locale_state(locale_state_value) {
        mappings.reserve(config.mappings().size());
        for (const auto& mapping : config.mappings()) {
            mappings.emplace(mapping.original_name, &mapping);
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
    std::atomic<uint32_t> rendered_generation{};
    std::atomic<float> ui_px_per_pt{0.f};
    ObjcClass font_data_class{};
    ObjcClass run_class{};
    Selector run_alloc_selector{};
    Imp run_alloc{};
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
    ObjcId font_factory_receiver{};
    Selector font_factory_selector{};
    ObjcMethod markup_italic_method{};
    OriginalImpSlot init_original;
    OriginalImpSlot run_original;
    OriginalImpSlot shader_original;
    OriginalImpSlot marker_style_original;
    OriginalImpSlot font_factory_original;
    OriginalImpSlot markup_italic_original;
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
    std::unordered_map<std::string, DynamicResource, FontNameHash, std::equal_to<>> dynamic_resources;
    mutable std::mutex missing_glyph_mutex;
    std::unordered_map<std::string, std::unordered_set<uint32_t>> missing_glyph_warnings;
    LineHooks lines;
};

namespace {

using FontDataInitFn = ObjcId (*)(ObjcId, Selector, ObjcId, ObjcId);
using DeallocFn = void (*)(ObjcId, Selector);
using RunFn = ObjcId (*)(ObjcId, Selector, const uint16_t*, uint32_t, float);
using TextureFn = ObjcId (*)(ObjcId, Selector);
using PointSizeFn = float (*)(ObjcId, Selector);
using FactoryFn = ObjcId (*)(ObjcId, Selector, ObjcId, float);

HookStateSlot<FontHookState::State> hook_state;
LocaleDeallocHook font_data_cleanup, run_cleanup, label_cleanup;
HookSlot retired_view, retired_image_view, retired_image;
HookSlot retired_layout;
HookSlot retired_screen, retired_update, retired_touch, retired_hover, retired_wheel;
HookSlot retired_init, retired_run, retired_split, retired_subrun_init, retired_finish, retired_render, retired_label_render;
HookSlot retired_shader, retired_font_factory, retired_marker_style, retired_markup_italic;
std::mutex hook_install_mutex;
constinit thread_local bool run_hook_active{};
constinit thread_local bool render_refresh_active{};
thread_local bool marker_font_active{};

void marker_style_hook(ObjcId self, Selector command) noexcept {
    const auto state = hook_state.acquire();
    auto call = state ? std::optional{state->gate->enter()} : std::nullopt;
    const auto original = state ? state->marker_style_original.wait() : retired_marker_style.load();
    if (!original) return;
    try {
        if (call && call->extension_enabled() &&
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
    auto call = state ? std::optional{state->gate->enter()} : std::nullopt;
    const auto original = state ? state->font_factory_original.wait() : retired_font_factory.load();
    if (!original) return nullptr;
    // Scale the font when the marker creates it, so its measured layout and
    // rendered glyphs agree. Every restyle starts from the game's base size.
    const bool marker = call && call->extension_enabled() && marker_font_active;
    if (marker && std::isfinite(size) && size > 0) {
        const auto scaled = size * state->config.map_label_scale();
        if (std::isfinite(scaled)) size = scaled;
    }
    try {
        const auto font = typed_imp<FactoryFn>(original)(self, command, name, size);
        if (marker) state->remember_font(state->map_fonts, font);
        return font;
    } catch (...) {
        return nullptr;
    }
}

float font_point_size(const FontHookState::State& state, ObjcId font) {
    const auto getter = state.api.objc_msg_lookup(font, state.point_size_selector);
    return getter ? typed_imp<PointSizeFn>(getter)(font, state.point_size_selector) : 0.f;
}

ObjcId scaled_western_font(FontHookState::State& state, ObjcId font, ObjcId font_data, float size) {
    if (!(size > 0) || !std::isfinite(size)) return nullptr;
    const auto factory = typed_imp<FactoryFn>(state.font_factory_original.wait());
    if (!factory) return nullptr;
    auto name = state.font_name_ivar ? state.api.object_getIvar(font, state.font_name_ivar) : nullptr;
    const auto* utf8 = name ? state.objects.utf8_string(name) : nullptr;
    std::pair<std::string, float> key{{}, size};
    if (utf8 && *utf8) {
        key.first = utf8;
    } else {
        const auto identity = state.identities.read(font_data);
        key.first = identity.name;
        if (key.first.empty()) return nullptr;
        name = state.objects.string_with_utf8(key.first.c_str());
        if (!name) return nullptr;
    }
    {
        std::lock_guard lock{state.fonts_mutex};
        if (const auto it = state.scaled_western_fonts.find(key); it != state.scaled_western_fonts.end())
            return it->second;
    }
    const auto scaled = factory(state.font_factory_receiver, state.font_factory_selector, name, size);
    if (!scaled) return nullptr;
    std::lock_guard lock{state.fonts_mutex};
    auto [it, added] = state.scaled_western_fonts.try_emplace(std::move(key), scaled);
    if (added && !state.objects.retain(scaled)) state.scaled_western_fonts.erase(it);
    else return it->second;
    return scaled;
}

ObjcId markup_italic_hook(ObjcId self, Selector command) noexcept {
    const auto state = hook_state.acquire();
    auto call = state ? std::optional{state->gate->enter()} : std::nullopt;
    const auto original = state ? state->markup_italic_original.wait() : retired_markup_italic.load();
    if (!original) return nullptr;
    using FontGetterFn = ObjcId (*)(ObjcId, Selector);
    ObjcId italic_font{};
    try {
        italic_font = typed_imp<FontGetterFn>(original)(self, command);
        if (!call || !call->extension_enabled() ||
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
        if (state->config.body_italic_style() == BodyItalicStyle::italic) {
            state->remember_font(state->emphasis_italic_fonts, italic_font);
            return italic_font;
        }

        for (const auto selector : {state->markup_bold_italic_selector, state->markup_bold_selector}) {
            if (!selector) continue;
            if (const auto getter = state->api.objc_msg_lookup(self, selector)) {
                if (const auto font = typed_imp<FontGetterFn>(getter)(self, selector)) {
                    if (selector == state->markup_bold_italic_selector)
                        state->remember_font(state->emphasis_italic_fonts, font);
                    return font;
                }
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
    auto call = state ? std::optional{state->gate->enter()} : std::nullopt;
    const auto original = state ? state->shader_original.wait() : retired_shader.load();
    if (!original) return nullptr;
    if (call && call->extension_enabled() && vertex && fragment) {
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

ObjcId dynamic_page_proxy(FontHookState::State& state,
                          FontHookState::State::Pages& resource, uint16_t index) {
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

TypographyOptions typography_options(const Config& config) noexcept {
    return {config.kinsoku_mode(), config.typography_mode(), config.cjk_latin_spacing()};
}

struct RecentDynamicRun {
    unsigned instance{};
    LocaleMode mode{};
    ObjcId font_data{};
    unsigned identity_revision{};
    ObjcId font{};
    float observed_scale{};
    FontHookState::State::Pages* resource{};
    std::weak_ptr<FontHookState::State::PixelPages> pixel_pages;
    std::vector<uint16_t> characters;
    std::shared_ptr<const RunMeta> meta;
    uint16_t page{};
};

std::optional<uint16_t> resolve_dynamic_run(FontHookState::State::Pages& resource,
                                            std::span<const uint16_t> input, RunMeta& meta,
                                            TypographyOptions options, float point_size, float kerning,
                                            bool italic_emphasis, PlanError& plan_error) {
    auto& plan = meta.plan;
    plan_error = plan_text(*resource.western, input, plan, options.kinsoku, true);
    if (plan_error != PlanError::none) return std::nullopt;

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

    meta.point_size = point_size;
    meta.kerning = kerning;
    meta.units_to_points = point_size / resource.atlas->header().units_per_em;
    meta.lcd_texture = resource.atlas->subpixel() != FontSubpixel::off;
    if (resource.atlas->uses_pixel_coverage())
        meta.pixel_scale = resource.atlas->header().uv_scale / meta.units_to_points;
    const size_t count = plan.positions.size();
    meta.metrics.resize(count);
    meta.kern_after.assign(count, 0);
    size_t index = 0;
    for (size_t i = 0; i < count; ++i) {
        auto& position = plan.positions[i];
        if (position.glyph_index == synthetic_glyph_index) {
            position.glyph.texture_x = DynamicFontAtlas::blank_texture_x;
            position.glyph.texture_y = 0;
            continue;
        }
        position.glyph = selected[index].glyph;
        meta.metrics[i] = selected[index++].metrics;
        if (i >= 2 && plan.positions[i - 1].codepoint == 0x200B) {
            const auto& left = meta.metrics[i - 2];
            meta.metrics[i - 1].em_units = left.jis_class == JisClass::latin
                ? meta.metrics[i].em_units : left.em_units;
        }
    }
    apply_spacing(plan, meta.metrics, options, meta.kern_after);
    if (italic_emphasis) {
        for (size_t i = count; i-- > 0;) {
            auto& glyph = plan.positions[i].glyph;
            const auto& metrics = meta.metrics[i];
            if (glyph.texture_x == DynamicFontAtlas::blank_texture_x || metrics.jis_class == JisClass::space)
                continue;
            if (metrics.rsb_em < .15f) {
                const long advance = glyph.x_advance + std::lround(metrics.em_units / 6.f);
                glyph.x_advance = static_cast<int16_t>((std::min)(advance, long{INT16_MAX}));
            }
            break;
        }
    }
    meta.prefix.resize(count + 1);
    for (size_t i = 0; i < count; ++i) {
        const auto& left = plan.positions[i];
        int pair_adjustment = 0;
        if (i + 1 < count) {
            const auto& right = plan.positions[i + 1];
            if (right.codepoint == 0x200B && right.glyph_index == synthetic_glyph_index) {
                const auto tracking = std::round(kerning / meta.units_to_points);
                meta.kern_after[i] = static_cast<int16_t>(std::clamp(meta.kern_after[i] - tracking, -32768.f, 32767.f));
            } else if (left.codepoint != 0x200B) {
                if (const auto* pair = resource.western->kerning_for(left.codepoint, right.codepoint))
                    pair_adjustment = pair->amount * (resource.atlas->header().units_per_em /
                                                      resource.western->header().units_per_em);
            }
        }
        meta.kern_after[i] = static_cast<int16_t>(std::clamp(meta.kern_after[i] + pair_adjustment, -32768, 32767));
        // Carry the unit conversion remainder between glyphs, including across break tokens.
        if (meta.pixel_scale > 0 && i + 1 < count && plan.positions[i + 1].glyph.texture_x /
            DynamicFontAtlas::page_size == 1) {
            const float uv = resource.atlas->header().uv_scale;
            const float next = (meta.prefix[i] + kerning) * meta.pixel_scale +
                (left.glyph.x_advance + meta.kern_after[i]) * uv;
            const long correction = std::lround((std::round(next) - next) / uv);
            meta.kern_after[i] = static_cast<int16_t>(std::clamp(meta.kern_after[i] + correction, -32768L, 32767L));
        }
        meta.prefix[i + 1] = meta.prefix[i] + kerning +
            (left.glyph.x_advance + meta.kern_after[i]) * meta.units_to_points;
    }
    return page;
}

ObjcId construct_run(const FontHookState::State& state, ObjcId proxy, const RunMeta& meta,
                     const char*& failure) noexcept {
    const auto& plan = meta.plan;
    KerningScope adjustments(plan, meta.kern_after, meta.proxy_state);
    const auto& objects = state.objects;
    auto scope = ConstructionScope::try_enter(proxy, plan);
    if (!scope) {
        failure = "construction_scope_failed";
        return nullptr;
    }
    const auto allocated = typed_imp<TextureFn>(state.run_alloc)(
        reinterpret_cast<ObjcId>(state.run_class), state.run_alloc_selector);
    const auto run = allocated ? objects.init_font_run(allocated, proxy, meta.point_size, meta.kerning,
                                                       plan.tokens) : nullptr;
    const auto report = scope->finish();
    if (!run || !report.complete || report.glyph_calls != plan.positions.size()) {
        if (run) objects.release(run);
        failure = !run ? "run_construction_failed" :
            !report.complete ? "construction_incomplete" :
            "glyph_count_mismatch";
        return nullptr;
    }
    if (const auto result = objects.autorelease(run)) return result;
    objects.release(run);
    failure = "autorelease_failed";
    return nullptr;
}

struct Point { float x, y; };
struct ViewBounds { Point origin, size; };

template<class T>
T field(ObjcId object, std::ptrdiff_t offset) noexcept {
    T result;
    std::memcpy(&result, reinterpret_cast<const std::byte*>(object) + offset, sizeof(result));
    return result;
}

void set_point(ObjcId object, std::ptrdiff_t offset, Point value) noexcept {
    std::memcpy(reinterpret_cast<std::byte*>(object) + offset, &value, sizeof(value));
}

void track_run(LineHooks& lines, ObjcId run, RunSlice slice) noexcept {
    if (!run || slice.begin >= slice.end) return;
    const auto data = field<void*>(run, lines.data);
    if (!data) return;
    const auto start = field<uint32_t>(run, lines.start);
    const auto end = field<uint32_t>(run, lines.end);
    if (end < start) return;
    const size_t length = slice.end - slice.begin;
    if (end - start > length || length - (end - start) > 1) return;
    slice.inclusive = end - start < length;
    try {
        std::lock_guard lock(lines.mutex);
        auto& slot = lines.slot(data);
        if (slot.run == run || (!slot.run && lines.runs.empty())) {
            slot = {run, std::move(slice)};
            return;
        }
        const auto [first, last] = lines.runs.equal_range(data);
        for (auto it = first; it != last; ++it) {
            if (it->second.first == run) {
                it->second.second = std::move(slice);
                return;
            }
        }
        if (!slot.run) slot = {run, std::move(slice)};
        else lines.runs.emplace(data, std::make_pair(run, std::move(slice)));
    } catch (...) {}
}

bool uses_dynamic_proxy(const FontHookState::State& state, ObjcId run) noexcept {
    if (!state.lines.font_data) return true;
    const auto font_data = field<ObjcId>(run, *state.lines.font_data);
    return font_data && state.api.object_getClass(font_data) == state.proxy_class;
}

RunSlice tracked_run(FontHookState::State& state, ObjcId run) {
    if (!uses_dynamic_proxy(state, run)) return {};
    auto& lines = state.lines;
    const auto data = field<void*>(run, lines.data);
    std::lock_guard lock(lines.mutex);
    const auto& slot = lines.slot(data);
    if (slot.run == run) return slot.slice;
    const auto [first, last] = lines.runs.equal_range(data);
    for (auto it = first; it != last; ++it)
        if (it->second.first == run) return it->second.second;
    return {};
}

ObjcId subrun_init_hook(ObjcId self, Selector command, ObjcId parent_run, int start, int end) noexcept {
    const auto state = hook_state.acquire();
    auto call = state ? std::optional{state->gate->enter()} : std::nullopt;
    using InitFn = ObjcId (*)(ObjcId, Selector, ObjcId, int, int);
    const auto init = typed_imp<InitFn>(state ? state->lines.subrun_init_original.wait() : retired_subrun_init.load());
    if (!init) return nullptr;
    const auto result = init(self, command, parent_run, start, end);
    if (!result || !parent_run || !call || !call->extension_enabled()) return result;
    try {
        const auto parent = tracked_run(*state, parent_run);
        if (!parent.meta) return result;
        auto& lines = state->lines;
        const auto base = field<uint32_t>(parent_run, lines.start);
        const auto first = field<uint32_t>(result, lines.start);
        const auto last = field<uint32_t>(result, lines.end);
        // Validate relative indices before adding the parent offset on Win32.
        if (last <= first || first < base || last - base > parent.end - parent.begin - parent.inclusive)
            return result;
        const auto begin = parent.begin + (first - base);
        const auto limit = parent.begin + (last - base) + parent.inclusive;
        track_run(lines, result, {parent.meta, begin, limit, false, parent.inclusive});
    } catch (...) {}
    return result;
}

float window_scale() noexcept {
#ifdef SFH_STATIC
    if (test_window_dpi) return test_window_dpi / 96.f;
#endif
    // SDL2's Windows SysWMinfo starts with SDL_version, subsystem and HWND.
    struct WindowInfo {
        uint8_t version[3]{2, 0, 4};
        int subsystem{};
        HWND hwnd{};
        std::byte reserved[64]{};
    } info;
    using Current = void* (*)();
    using GetInfo = int (*)(void*, WindowInfo*);
    using GetDpi = UINT (WINAPI*)(HWND);
    static const auto sdl = GetModuleHandleW(L"SDL2.dll");
    static const auto current = std::bit_cast<Current>(GetProcAddress(sdl, "SDL_GL_GetCurrentWindow"));
    static const auto get_info = std::bit_cast<GetInfo>(GetProcAddress(sdl, "SDL_GetWindowWMInfo"));
    static const auto get_dpi = std::bit_cast<GetDpi>(GetProcAddress(GetModuleHandleW(L"user32.dll"), "GetDpiForWindow"));
    const auto window = current ? current() : nullptr;
    if (!window || !get_info || !get_dpi || !get_info(window, &info) || info.subsystem != 1 || !info.hwnd)
        return 1.f;
    return get_dpi(info.hwnd) / 96.f;
}

void screen_bounds_hook(ObjcId self, Selector command, ViewBounds bounds, ViewBounds frame, float scale) noexcept {
    const auto state = hook_state.acquire();
    auto call = state ? std::optional{state->gate->enter()} : std::nullopt;
    using Set = void (*)(ObjcId, Selector, ViewBounds, ViewBounds, float);
    const auto set = typed_imp<Set>(state ? state->lines.screen_original.wait() : retired_screen.load());
    if (!set) return;
    if (call && call->extension_enabled() && scale > 0 && bounds.size.x > 0 && bounds.size.y > 0) {
        const float target = (std::max)(scale, window_scale());
        const float ratio = scale / target;
        // AP_Window truncates logical size * scale to the integer GL viewport.
        const auto logical = [=](float size) {
            const float pixels = size * scale;
            const float points = pixels / target;
            return points * target < pixels ? std::nextafter(points, FLT_MAX) : points;
        };
        for (auto rect : {&bounds, &frame}) {
            rect->origin.x *= ratio;
            rect->origin.y *= ratio;
            rect->size = {logical(rect->size.x), logical(rect->size.y)};
        }
        state->lines.input_scale.store(ratio, std::memory_order_relaxed);
        scale = target;
    }
    set(self, command, bounds, frame, scale);
}

float read_screen_scale(FontHookState::State& state) noexcept {
    const auto& lines = state.lines;
    const auto lookup = state.api.objc_msg_lookup;
    const auto main = typed_imp<TextureFn>(lookup(lines.screen_class, lines.main_screen));
    const auto screen = main ? main(lines.screen_class, lines.main_screen) : nullptr;
    if (!screen) return 0.f;
    const auto get = typed_imp<PointSizeFn>(lookup(screen, lines.screen_scale));
    const float scale = get ? get(screen, lines.screen_scale) : 0.f;
    if (!(scale > 0 && std::isfinite(scale))) return 0.f;
    state.ui_px_per_pt.store(scale, std::memory_order_relaxed);
    return scale;
}

float main_scale(FontHookState::State& state) noexcept {
    float scale = state.ui_px_per_pt.load(std::memory_order_relaxed);
    if (scale <= 0 && state.lines.screen_class) scale = read_screen_scale(state);
    return scale > 0 ? scale : DynamicFontAtlas::display_scale();
}

int window_update_hook(ObjcId self, Selector command) noexcept {
    const auto state = hook_state.acquire();
    auto call = state ? std::optional{state->gate->enter()} : std::nullopt;
    using Update = int (*)(ObjcId, Selector);
    const auto update = typed_imp<Update>(state ? state->lines.update_original.wait() : retired_update.load());
    if (call && call->extension_enabled()) read_screen_scale(*state);
    return update ? update(self, command) : 0;
}

Point logical_point(const LineHooks& lines, Point point) noexcept {
    const float ratio = lines.input_scale.load(std::memory_order_relaxed);
    return {point.x * ratio, point.y * ratio};
}

void touch_hook(ObjcId self, Selector command, Point point) noexcept {
    const auto state = hook_state.acquire();
    auto call = state ? std::optional{state->gate->enter()} : std::nullopt;
    using Touch = void (*)(ObjcId, Selector, Point);
    const auto touch = typed_imp<Touch>(state ? state->lines.touch_original.wait() : retired_touch.load());
    if (call && call->extension_enabled()) point = logical_point(state->lines, point);
    if (touch) touch(self, command, point);
}

void hover_hook(ObjcId self, Selector command, Point point, ObjcId event) noexcept {
    const auto state = hook_state.acquire();
    auto call = state ? std::optional{state->gate->enter()} : std::nullopt;
    using Hover = void (*)(ObjcId, Selector, Point, ObjcId);
    const auto hover = typed_imp<Hover>(state ? state->lines.hover_original.wait() : retired_hover.load());
    if (call && call->extension_enabled() && (event || point.x != -100.f || point.y != -100.f))
        point = logical_point(state->lines, point);
    if (hover) hover(self, command, point, event);
}

int wheel_hook(ObjcId self, Selector command, float x, float y, Point point) noexcept {
    const auto state = hook_state.acquire();
    auto call = state ? std::optional{state->gate->enter()} : std::nullopt;
    using Wheel = int (*)(ObjcId, Selector, float, float, Point);
    const auto wheel = typed_imp<Wheel>(state ? state->lines.wheel_original.wait() : retired_wheel.load());
    if (call && call->extension_enabled()) point = logical_point(state->lines, point);
    return wheel ? wheel(self, command, x, y, point) : 0;
}

float target_scale(FontHookState::State& state, ObjcId view) noexcept {
    const auto& lines = state.lines;
    // AP_View.transform reads the animation destination. UIFont.pointSize already
    // includes AP_Label's own font fitting and device-specific font multiplier.
    float scale = main_scale(state);
    for (unsigned depth = 0; view && depth < 64; ++depth) {
        using GetTransform = Transform (*)(ObjcId, Selector);
        const auto transform = typed_imp<GetTransform>(state.api.objc_msg_lookup(view, lines.transform));
        const auto parent = typed_imp<TextureFn>(state.api.objc_msg_lookup(view, lines.parent));
        if (!transform || !parent) break;
        const auto matrix = transform(view, lines.transform);
        if (rotated(matrix)) return 0.f;
        scale *= std::abs(matrix.d);
        view = parent(view, lines.parent);
    }
    return std::isfinite(scale) && scale > 0 ? scale : main_scale(state);
}

void label_layout_hook(ObjcId self, Selector command, float width) noexcept {
    const auto state = hook_state.acquire();
    auto call = state ? std::optional{state->gate->enter()} : std::nullopt;
    using Layout = void (*)(ObjcId, Selector, float);
    const auto layout = typed_imp<Layout>(state ? state->lines.layout_original.wait() : retired_layout.load());
    if (!layout) return;
    const auto previous = layout_scale;
    if (call && call->extension_enabled()) {
        layout_scale = target_scale(*state, self);
        try {
            auto& lines = state->lines;
            std::lock_guard lock(lines.mutex);
            lines.pending_layouts[self] = *layout_scale;
        } catch (...) {}
    }
    layout(self, command, width);
    layout_scale = previous;
}

LabelRenderScope observe_motion(LineHooks& lines, ObjcId key, Transform bounds,
                                DynamicFontAtlas::ViewportInfo vp, float scale, bool rotation) {
    const float x = bounds.tx * vp.width * .5f;
    const float y = bounds.ty * vp.height * .5f;
    std::lock_guard lock(lines.mutex);
#ifdef SFH_STATIC
    const auto now = motion_test_time ? motion_test_time : GetTickCount64();
#else
    const auto now = GetTickCount64();
#endif
    auto it = std::ranges::find(lines.motion, key, &LineHooks::MotionState::key);
    if (it == lines.motion.end()) {
        it = lines.motion.begin() + lines.next_motion;
        lines.next_motion = (lines.next_motion + 1) % lines.motion.size();
        *it = {key, x, y, scale, 0.f, now, now, now, rotation};
    } else {
        if (std::abs(x - it->tx_px) >= .02f) {
            it->moved_x = true;
            it->x_stable_since = now;
            it->tx_px = x;
        }
        if (std::abs(y - it->ty_px) >= .02f) {
            it->moved_y = true;
            it->y_stable_since = now;
            it->ty_px = y;
        }
        // Accumulate slow easing even when every individual frame is below the threshold.
        it->scale_drift += std::abs(scale - it->last_scale) / (std::max)(scale, .5f);
        it->last_scale = scale;
        if (rotation != it->rotated || it->scale_drift >= .0002f) {
            it->scale_stable_since = now;
            it->scale_drift = 0.f;
            it->zoomed = true;
            it->rotated = rotation;
            it->has_relayout = false;
        }
    }
    const auto x_ms = now - it->x_stable_since;
    const auto y_ms = now - it->y_stable_since;
    const auto scale_ms = now - it->scale_stable_since;
    // Ease the last fraction of a pixel into place instead of stepping at the timeout.
    const auto snap = [&](bool moved, ULONGLONG elapsed) {
        if (it->zoomed && (!moved || scale_ms < elapsed)) elapsed = scale_ms;
        if (!it->zoomed && !moved) return 1.f;
        if (elapsed <= 50) return 0.f;
        const float t = (std::min)(1.f, (elapsed - 50) / 70.f);
        return t * t * (3.f - 2.f * t);
    };
    return {scale, snap(it->moved_x, x_ms), snap(it->moved_y, y_ms),
            x_ms >= 120 && y_ms >= 120 && scale_ms >= 120, it->has_relayout};
}

void label_render_hook(ObjcId self, Selector command, Transform bounds, float alpha) noexcept {
    const auto state = hook_state.acquire();
    auto call = state ? std::optional{state->gate->enter()} : std::nullopt;
    using RenderFn = void (*)(ObjcId, Selector, Transform, float);
    const auto render = typed_imp<RenderFn>(state ? state->lines.label_render_original.wait()
                                                 : retired_label_render.load());
    if (!render) return;
    if (!call || !call->extension_enabled()) {
        render(self, command, bounds, alpha);
        return;
    }

    const auto vp = DynamicFontAtlas::viewport_info();
    if (!vp.main_framebuffer || vp.height <= 0) {
        render(self, command, bounds, alpha);
        return;
    }
    const float half_height = vp.height * .5f;
    const bool rotation = rotated(bounds);
    auto& lines = state->lines;
    auto scope = observe_motion(lines, self, bounds, vp, measured_scale(bounds, half_height, rotation), rotation);
    // sizeThatFits: may run before the label is attached to its scaled page.
    // Recheck once before the first draw, using the destination even during zoom.
    if (lines.label_layout && lines.invalidate_layout) {
        std::optional<float> previous_scale;
        {
            std::lock_guard lock(lines.mutex);
            if (const auto entry = lines.pending_layouts.extract(self)) previous_scale = entry.mapped();
        }
        if (previous_scale && std::abs(*previous_scale - target_scale(*state, self)) > .03f * *previous_scale) {
            if (auto invalidate = typed_imp<DeallocFn>(state->api.objc_msg_lookup(self, lines.invalidate_layout)))
                invalidate(self, lines.invalidate_layout);
        }
    }
    const auto previous = std::exchange(active_label, &scope);
    render(self, command, bounds, alpha);
    active_label = previous;

    if (!scope.allow_relayout || !lines.invalidate_layout || (!scope.mismatch && !scope.had_relayout)) return;
    try {
        const auto invalidate = scope.mismatch
            ? typed_imp<DeallocFn>(state->api.objc_msg_lookup(self, lines.invalidate_layout)) : nullptr;
        {
            std::lock_guard lock{lines.mutex};
            const auto it = std::ranges::find(lines.motion, self, &LineHooks::MotionState::key);
            if (it == lines.motion.end() || it->last_scale != scope.scale) return;
            if (!scope.mismatch) {
                it->has_relayout = false;
                return;
            }
            if (!invalidate || it->has_relayout) return;
            it->has_relayout = true;
        }
        invalidate(self, lines.invalidate_layout);
    } catch (...) {}
}

struct BlendApi {
    using BlendColor = void (WINAPI*)(float, float, float, float);
    using BlendFunc = void (WINAPI*)(unsigned, unsigned, unsigned, unsigned);
    using GetInteger = void (WINAPI*)(unsigned, int*);
    using GetFloat = void (WINAPI*)(unsigned, float*);
    void* context{};
    GetInteger get{};
    GetFloat floats{};
    BlendColor set_color{};
    BlendFunc set_factors{};

    bool bind(void* active) noexcept {
        if (!active) return false;
        if (active == context) return true;
        const auto desktop = GetModuleHandleW(L"opengl32.dll");
        using Current = HGLRC (WINAPI*)();
        const auto current = desktop ? std::bit_cast<Current>(GetProcAddress(desktop, "wglGetCurrentContext")) : nullptr;
        const bool wgl = current && current();
        const auto gl = wgl ? desktop : GetModuleHandleW(L"libGLESv2.dll");
        if (!gl) return false;
        using GetProc = PROC (WINAPI*)(const char*);
        const auto extension = wgl ? std::bit_cast<GetProc>(GetProcAddress(gl, "wglGetProcAddress")) : nullptr;
        const auto resolve = [&](const char* name) -> PROC {
            auto ptr = extension ? extension(name) : GetProcAddress(gl, name);
            const auto value = reinterpret_cast<uintptr_t>(ptr);
            return value <= 3 || value == UINTPTR_MAX ? nullptr : ptr;
        };
        context = nullptr;
        get = std::bit_cast<GetInteger>(GetProcAddress(gl, "glGetIntegerv"));
        floats = std::bit_cast<GetFloat>(GetProcAddress(gl, "glGetFloatv"));
        set_color = std::bit_cast<BlendColor>(resolve("glBlendColor"));
        set_factors = std::bit_cast<BlendFunc>(resolve("glBlendFuncSeparate"));
        if (!get || !floats || !set_color || !set_factors) return false;
        context = active;
        return true;
    }
};

struct LcdBlend {
    BlendApi::BlendColor set_color{};
    BlendApi::BlendFunc set_factors{};
    float previous[4]{};
    int src{}, dst{}, src_alpha{}, dst_alpha{};

    bool enable(const Color& ink) noexcept {
        thread_local BlendApi api;
        if (detail::running_under_wine() || !api.bind(DynamicFontAtlas::current_context())) return false;
        api.floats(0x8005, previous); // GL_BLEND_COLOR
        api.get(0x80c9, &src);
        api.get(0x80c8, &dst);
        api.get(0x80cb, &src_alpha);
        api.get(0x80ca, &dst_alpha);
        set_color = api.set_color;
        set_factors = api.set_factors;
        set_color(ink.rgba[0], ink.rgba[1], ink.rgba[2], 1.f);
        set_factors(0x8001, 0x0301, 0, 1); // CONSTANT_COLOR, ONE_MINUS_SRC_COLOR, ZERO, ONE
        return true;
    }

    ~LcdBlend() {
        if (!set_factors) return;
        set_factors(src, dst, src_alpha, dst_alpha);
        set_color(previous[0], previous[1], previous[2], previous[3]);
    }
};

void render_hook(ObjcId self, Selector command, Transform bounds, Color color) noexcept {
    const auto state = hook_state.acquire();
    auto call = state ? std::optional{state->gate->enter()} : std::nullopt;
    const auto release = [&](ObjcId run) noexcept { state->objects.release(run); };
    std::unique_ptr<std::remove_pointer_t<ObjcId>, decltype(release)> pinned_run{nullptr, release};
    if (call && call->extension_enabled() && state->locale_state && !render_refresh_active) {
        const auto generation = state->locale_state->generation();
        if (generation != state->rendered_generation.load(std::memory_order_relaxed)) {
            ReentrancyGuard guard{render_refresh_active};
            // A listener can rebuild the label that owns this run.
            pinned_run.reset(state->objects.retain(self));
            if (pinned_run) {
                const auto label = std::exchange(active_label, nullptr);
                state->locale_state->poll_refresh_on_main_thread();
                active_label = label;
                state->rendered_generation.store(generation, std::memory_order_relaxed);
            }
        }
    }
    using RenderFn = void (*)(ObjcId, Selector, Transform, Color);
    const auto render = typed_imp<RenderFn>(state ? state->lines.render_original.wait() : retired_render.load());
    if (!render) return;
    LcdBlend blend;
    if (call && call->extension_enabled() && state->lines.split) {
        try {
            const auto slice = tracked_run(*state, self);
            const auto image = state->lines.image_offset;
            const bool lcd = slice.meta && slice.meta->lcd_texture && color.rgba[3] > 0.f &&
                !(image && field<ObjcId>(self, *image));
            bool aligned = false;
            const auto vp = slice.meta && !slice.meta->map_font ? DynamicFontAtlas::viewport_info()
                                                               : DynamicFontAtlas::ViewportInfo{};
            if (vp.main_framebuffer && vp.height > 0) {
                const float half_height = vp.height * .5f;
                const bool rotation = rotated(bounds);
                const float scale = measured_scale(bounds, half_height, rotation);
                const auto motion = active_label ? *active_label
                    : observe_motion(state->lines, self, bounds, vp, scale, rotation);
                if (!state->lines.screen_class && motion.allow_relayout && scale >= .5f && scale <= 6.f &&
                    scale != state->ui_px_per_pt.load(std::memory_order_relaxed)) {
                    state->ui_px_per_pt.store(scale, std::memory_order_relaxed);
                }
                const float expected = slice.meta->pixel_scale;
                const float error = std::abs(scale - expected);
                if (active_label) {
                    active_label->mismatch |= expected > 0
                        ? rotation || error > .03f * expected
                        : pixel_em(slice.meta->point_size * scale);
                }
                if ((motion.snap_x || motion.snap_y) && vp.width > 0 && scale > 0 &&
                    expected > 0 && error <= .03f * expected) {
                    const float half_width = vp.width * .5f;
                    const auto origin = field<Point>(self, state->lines.origin);
                    const auto start = field<uint32_t>(self, state->lines.start);
                    float start_x = 0.f;
                    if (start > 0) {
                        const auto offset = state->lines.positions;
                        const auto* pos = offset ? field<const float*>(self, *offset) : nullptr;
                        start_x = pos && start < slice.meta->plan.positions.size()
                            ? pos[start] : slice.meta->prefix[slice.begin];
                    }
                    const float x = (bounds.tx + bounds.a * (origin.x - start_x) + 1.f) * half_width;
                    const float y = (bounds.ty + bounds.d * origin.y + 1.f) * half_height;
                    bounds.tx += motion.snap_x * (std::round(x) - x) / half_width;
                    bounds.ty += motion.snap_y * (std::round(y) - y) / half_height;
                    aligned = motion.snap_x == 1.f && motion.snap_y == 1.f &&
                        std::abs(bounds.a * half_width - expected) <= .03f * expected;
                }
            }
            // AP_Font_Run forwards this float4 directly to the font shader. Preserve image opacity.
            if (lcd) color.rgba[3] += aligned && blend.enable(color) ? 2.f : 4.f;
        } catch (...) {}
    }
    render(self, command, bounds, color);
}

void label_dealloc_hook(ObjcId self, Selector command) noexcept {
    const auto state = hook_state.acquire();
    auto call = state ? std::optional{state->gate->enter()} : std::nullopt;
    if (state) {
        auto& lines = state->lines;
        std::lock_guard lock(lines.mutex);
        const auto it = std::ranges::find(lines.motion, self, &LineHooks::MotionState::key);
        if (it != lines.motion.end()) *it = {};
        lines.pending_layouts.erase(self);
    }
    label_cleanup.forward(self, command);
}

void run_dealloc_hook(ObjcId self, Selector command) noexcept {
    const auto state = hook_state.acquire();
    auto call = state ? std::optional{state->gate->enter()} : std::nullopt;
    if (state && state->lines.split && uses_dynamic_proxy(*state, self)) {
        auto& lines = state->lines;
        std::lock_guard lock(lines.mutex);
        const auto data = field<void*>(self, lines.data);
        const auto motion = std::ranges::find(lines.motion, self, &LineHooks::MotionState::key);
        if (motion != lines.motion.end()) *motion = {};
        auto& slot = lines.slot(data);
        if (slot.run == self) slot = {};
        else if (!lines.runs.empty()) {
            const auto [first, last] = lines.runs.equal_range(data);
            for (auto it = first; it != last; ++it) {
                if (it->second.first == self) {
                    lines.runs.erase(it);
                    break;
                }
            }
        }
    }
    run_cleanup.forward(self, command);
}

float line_units(const RunSlice& slice) noexcept {
    for (size_t i = slice.begin; i < slice.end; ++i) {
        const auto& m = slice.meta->metrics[i];
        if (m.em_units > 0 && m.jis_class != JisClass::latin) return m.em_units;
    }
    return slice.meta->metrics[slice.begin].em_units;
}

float slice_width(const RunSlice& slice) noexcept {
    const auto& m = *slice.meta;
    const auto& last = m.plan.positions[slice.end - 1];
    return m.prefix[slice.end - 1] - m.prefix[slice.begin] + last.glyph.x_advance * m.units_to_points;
}

// Keep the original texture rectangle when moving the opening ink to the margin.
ObjcId rebake(FontHookState::State& state, ObjcId source, const RunSlice& slice,
              std::span<const float> delta, float shift, bool wrapped) {
    const auto& parent = *slice.meta;
    const float units = line_units(slice);
    if (!(units > 0) || (shift == 0 && std::ranges::all_of(delta, [](float d) { return d == 0; })))
        return source;
    auto line = std::make_shared<RunMeta>();
    line->point_size = parent.point_size;
    line->kerning = parent.kerning;
    line->units_to_points = parent.units_to_points;
    line->pixel_scale = parent.pixel_scale;
    line->lcd_texture = parent.lcd_texture;
    line->map_font = parent.map_font;
    line->proxy = parent.proxy;
    line->proxy_state = parent.proxy_state;
    const auto copy_range = [&](const auto& values, auto& target) {
        target.assign(values.begin() + slice.begin, values.begin() + slice.end);
    };
    copy_range(parent.plan.positions, line->plan.positions);
    copy_range(parent.plan.tokens, line->plan.tokens);
    copy_range(parent.metrics, line->metrics);
    copy_range(parent.kern_after, line->kern_after);
    line->prefix.resize(delta.size() + 1);
    const float uv = parent.pixel_scale * parent.units_to_points;
    float cumulative = 0;
    long previous = 0;
    for (size_t i = 0; i < delta.size(); ++i) {
        auto& position = line->plan.positions[i];
        auto& g = position.glyph;
        if (shift && position.glyph_index != synthetic_glyph_index &&
            line->metrics[i].jis_class == JisClass::opening) {
            const float displacement = shift * units;
            cumulative += uv > 0 ? std::round(displacement * uv) / uv : displacement;
            shift = 0;
            const long offset = std::lround(cumulative);
            if (uv > 0) cumulative = static_cast<float>(offset);
            if (g.offset_x + offset < INT16_MIN || g.box_right + offset > INT16_MAX) return source;
            g.offset_x = static_cast<int16_t>(g.offset_x + offset);
            g.box_right = static_cast<int16_t>(g.box_right + offset);
        }
        cumulative += delta[i] * units;
        const float base = parent.prefix[slice.begin + i + 1] - parent.prefix[slice.begin];
        long adjusted = std::lround(cumulative);
        if (uv > 0 && i + 1 < delta.size() &&
            line->plan.positions[i + 1].glyph.texture_x / DynamicFontAtlas::page_size == 1) {
            const float target = base + cumulative * parent.units_to_points;
            const float snapped = std::round(target * parent.pixel_scale) / parent.pixel_scale;
            adjusted = std::lround((snapped - base) / parent.units_to_points);
        }
        const auto advance = g.x_advance + adjusted - previous;
        if (advance < INT16_MIN || advance > INT16_MAX) return source;
        g.x_advance = static_cast<int16_t>(advance);
        line->prefix[i + 1] = base + adjusted * parent.units_to_points;
        previous = adjusted;
    }
    const char* failure{};
    const auto result = construct_run(state, line->proxy, *line, failure);
    if (!result) return source;
    set_point(result, state.lines.origin, field<Point>(source, state.lines.origin));
    if (const auto offset = state.lines.text_color) {
        std::memcpy(reinterpret_cast<std::byte*>(result) + *offset,
                    reinterpret_cast<const std::byte*>(source) + *offset, sizeof(Color));
    }
    for (const auto property : {state.lines.url, state.lines.image}) {
        if (!property.get) continue;
        const auto get = typed_imp<TextureFn>(state.api.objc_msg_lookup(source, property.get));
        const auto value = get ? get(source, property.get) : nullptr;
        if (!value) continue;
        using Setter = void (*)(ObjcId, Selector, ObjcId);
        if (auto set = typed_imp<Setter>(state.api.objc_msg_lookup(result, property.set)))
            set(result, property.set, value);
    }
    track_run(state.lines, result, {line, 0, delta.size(), wrapped});
    return result;
}

using SplitFn = ObjcId (*)(ObjcId, Selector, float, ObjcId*);

ObjcId split_hook(ObjcId self, Selector command, float width, ObjcId* leaving) noexcept {
    const auto state = hook_state.acquire();
    auto call = state ? std::optional{state->gate->enter()} : std::nullopt;
    const auto split = typed_imp<SplitFn>(state ? state->lines.split_original.wait() : retired_split.load());
    if (!split) return nullptr;
    if (!call || !call->extension_enabled() || !leaving || width < 0 || width >= FLT_MAX || !std::isfinite(width))
        return split(self, command, width, leaving);
    auto& lines = state->lines;
    auto head = split(self, command, width, leaving);
    if (!head || !*leaving) return head;
    try {
        const auto parent = tracked_run(*state, self);
        if (!parent.meta) return head;
        const auto& meta = *parent.meta;
        const auto start = field<uint32_t>(self, lines.start);
        const auto data = field<void*>(self, lines.data);
        const auto bounds = [&](ObjcId first, ObjcId rest, RunSlice& line, RunSlice& tail) {
            if (field<void*>(first, lines.data) != data || field<void*>(rest, lines.data) != data ||
                field<uint32_t>(first, lines.start) != start ||
                field<uint32_t>(rest, lines.end) != field<uint32_t>(self, lines.end)) return false;
            const auto end = field<uint32_t>(first, lines.end);
            const auto next = field<uint32_t>(rest, lines.start);
            if (end < start || next < end || next - start >= parent.end - parent.begin) return false;
            const auto length = end == start ? 0u : end - start + parent.inclusive;
            line = {parent.meta, parent.begin, parent.begin + length, true};
            tail = {parent.meta, parent.begin + (next - start), parent.end};
            return line.end <= tail.begin;
        };
        RunSlice line, tail;
        if (!bounds(head, *leaving, line, tail)) return head;
        if (line.begin == line.end) {
            track_run(lines, *leaving, tail);
            return head;
        }
        if (width == 0 || state->config.typography_mode() == TypographyMode::off) {
            track_run(lines, head, line);
            track_run(lines, *leaving, tail);
            return head;
        }
        const auto forced_break = [&](size_t index) {
            return meta.plan.tokens[index] == static_cast<uint8_t>(BreakToken::both);
        };
        if (forced_break(line.end - 1) || forced_break(line.end) || forced_break(tail.begin)) {
            line.wrapped = false;
            track_run(lines, head, line);
            track_run(lines, *leaving, tail);
            return head;
        }
        const auto options = typography_options(state->config);
        const float em = line_units(line) * meta.units_to_points;
        if (!(em > 0)) return head;
        std::vector<float> delta;
        const auto adjust = [&](const RunSlice& span) {
            delta.resize(span.end - span.begin);
            return layout_typography_line(std::span(meta.plan.positions).subspan(span.begin, delta.size()),
                std::span(meta.metrics).subspan(span.begin, delta.size()), options,
                {slice_width(span) / em, width / em, true, true, false, false, true, false}, delta);
        };
        // Ask the native splitter for the next legal break only when its ink fits.
        // Its returned tail keeps using the parent's VBO and index range.
        size_t candidate_end = tail.begin;
        if (meta.plan.positions[candidate_end].codepoint == 0x200B) ++candidate_end;
        while (candidate_end < parent.end && meta.plan.tokens[candidate_end] == 0) ++candidate_end;
        if (candidate_end == parent.end && slice_width(parent) > width) {
            const auto whole = adjust(parent);
            if (whole.overflow_em <= 0.0001f) {
                delta.back() -= whole.hanging_em;
                const auto fitted = rebake(*state, self, parent, delta, whole.shift_em, false);
                if (fitted != self) {
                    *leaving = nullptr;
                    return fitted;
                }
            }
        }
        if (candidate_end > tail.begin && candidate_end < parent.end &&
            meta.plan.tokens[candidate_end] == static_cast<uint8_t>(BreakToken::word)) {
            const RunSlice candidate{parent.meta, parent.begin, candidate_end};
            if (adjust(candidate).overflow_em <= 0.0001f) {
                ObjcId rest{};
                const auto trial = split(self, command, (std::max)(width, slice_width(candidate) + .001f), &rest);
                RunSlice longer, later;
                if (trial && rest && bounds(trial, rest, longer, later) && longer.end == candidate_end) {
                    head = trial;
                    *leaving = rest;
                    line = longer;
                    tail = later;
                }
            }
        }
        track_run(lines, *leaving, tail);
        if (lines.finish) line.split_width = width;
        track_run(lines, head, line);
        if (line.split_width) return head;
        const auto result = adjust(line);
        delta.back() -= result.hanging_em;
        return rebake(*state, head, line, delta, result.shift_em, true);
    } catch (...) {
        return head;
    }
}

void finish_label(FontHookState::State& state, ObjcId label) {
    auto& lines = state.lines;
    const auto width = field<float>(label, lines.width);
    auto cursor = field<Point>(label, lines.cursor);
    const auto list = field<ObjcId>(label, lines.line_runs);
    const auto style = field<ObjcId>(label, lines.style);
    if (!list) return;
    const auto& api = state.api;
    using CountFn = uint32_t (*)(ObjcId, Selector);
    using AtFn = ObjcId (*)(ObjcId, Selector, uint32_t);
    using ReplaceFn = void (*)(ObjcId, Selector, uint32_t, ObjcId);
    const auto lookup = [&](ObjcId object, Selector selector) {
        const auto cls = api.object_getClass(object);
        return cls && api.class_getInstanceMethod(cls, selector) ? api.objc_msg_lookup(object, selector) : nullptr;
    };
    const auto alignment = style ? typed_imp<CountFn>(lookup(style, lines.alignment)) : nullptr;
    const bool justify = alignment && alignment(style, lines.alignment) == 0 && width > 0 &&
        width < FLT_MAX && cursor.x > 0 && field<uint32_t>(label, lines.line_count) != 1;
    const auto count = typed_imp<CountFn>(lookup(list, lines.count));
    const auto at = typed_imp<AtFn>(lookup(list, lines.at));
    const auto replace = typed_imp<ReplaceFn>(lookup(list, lines.replace));
    if (!count || !at || !replace) return;
    const auto n = count(list, lines.count);
    if (!n) return;
    struct Part { ObjcId run; RunSlice slice; size_t offset; float em; float shift{}; };
    std::vector<Part> parts;
    std::vector<RunPosition> positions;
    std::vector<GlyphMetricsCache> metrics;
    float adjusted_width = cursor.x;
    const auto options = typography_options(state.config);
    for (uint32_t i = 0; i < n; ++i) {
        const auto run = at(list, lines.at, i);
        if (!run) return;
        const auto slice = api.object_getClass(run) == state.run_class ? tracked_run(state, run) : RunSlice{};
        const float em = slice.meta ? line_units(slice) * slice.meta->units_to_points : 0;
        parts.push_back({run, slice, positions.size(), em});
        if (!(em > 0)) continue;
        const auto& meta = *slice.meta;
        positions.insert(positions.end(), meta.plan.positions.begin() + slice.begin,
                         meta.plan.positions.begin() + slice.end);
        metrics.insert(metrics.end(), meta.metrics.begin() + slice.begin, meta.metrics.begin() + slice.end);
        // Keep style boundaries separate while sharing the whole line's tier budgets.
        positions.push_back({u'\n', synthetic_glyph_index, {}});
        metrics.emplace_back();
    }
    std::vector<float> delta(positions.size());
    for (auto& part : parts) {
        const auto& slice = part.slice;
        if (!slice.split_width || !(part.em > 0)) continue;
        const auto length = slice.end - slice.begin;
        const auto changes = std::span(delta).subspan(part.offset, length);
        const auto result = layout_typography_line(std::span(positions).subspan(part.offset, length),
            std::span(metrics).subspan(part.offset, length), options,
            {slice_width(slice) / part.em, slice.split_width / part.em, true, true, false, false, true, false},
            changes);
        changes.back() -= result.hanging_em;
        part.shift = result.shift_em;
        float adjustment = part.shift;
        for (const auto change : changes) adjustment += change;
        adjusted_width += adjustment * part.em;
    }
    const float em = parts.back().em;
    std::vector<float> fill;
    if (justify && parts.back().slice.wrapped && em > 0 && adjusted_width < width) {
        fill.resize(delta.size());
        justify_typography_line(positions, metrics, options,
            {adjusted_width / em, width / em, true, true, false, false, true, false}, fill);
    }
    float added = 0;
    for (uint32_t i = 0; i < n; ++i) {
        auto& part = parts[i];
        const auto& slice = part.slice;
        auto run = part.run;
        if (part.em > 0) {
            auto changes = std::span(delta).subspan(part.offset, slice.end - slice.begin);
            if (!fill.empty()) {
                for (size_t j = 0; j < changes.size(); ++j) changes[j] += fill[part.offset + j] * em / part.em;
            }
            run = rebake(state, run, slice, changes, part.shift, false);
        }
        if (added && api.object_getClass(run) == state.run_class) {
            auto origin = field<Point>(run, lines.origin);
            origin.x += added;
            set_point(run, lines.origin, origin);
        }
        if (run == part.run) continue;
        const auto baked = tracked_run(state, run);
        if (!baked.meta) continue;
        added += slice_width(baked) - slice_width(slice);
        replace(list, lines.replace, i, run);
    }
    cursor.x += added;
    set_point(label, lines.cursor, cursor);
}

void finish_hook(ObjcId self, Selector command) noexcept {
    const auto state = hook_state.acquire();
    auto call = state ? std::optional{state->gate->enter()} : std::nullopt;
    const auto original = state ? state->lines.finish_original.wait() : retired_finish.load();
    if (!original) return;
    try {
        if (call && call->extension_enabled()) finish_label(*state, self);
    } catch (...) {}
    typed_imp<DeallocFn>(original)(self, command);
}

struct TileScope { ObjcId image; Point extent; bool repeating; };
thread_local TileScope tile_scope{};

template<bool image_view>
void background_hook(ObjcId self, Selector command, Transform transform, float alpha) noexcept {
    const auto state = hook_state.acquire();
    auto call = state ? std::optional{state->gate->enter()} : std::nullopt;
    using Draw = void (*)(ObjcId, Selector, Transform, float);
    const auto draw = typed_imp<Draw>(state ? (image_view ? state->lines.image_view_original.wait()
                                                        : state->lines.view_original.wait())
                                          : (image_view ? retired_image_view.load() : retired_view.load()));
    if (!draw) return;
    TileScope tile{};
    if (call && call->extension_enabled()) {
        const auto& lines = state->lines;
        if constexpr (image_view) {
            const auto parent = field<ObjcId>(self, lines.superview);
            if (parent && state->api.object_getClass(parent) == lines.repeating_class)
                tile = {field<ObjcId>(parent, lines.tile_image), {}, true};
        } else if (const auto image = field<ObjcId>(self, lines.background)) {
            using Bounds = ViewBounds (*)(ObjcId, Selector);
            if (auto bounds = typed_imp<Bounds>(state->api.objc_msg_lookup(self, lines.flight_bounds)))
                tile = {image, bounds(self, lines.flight_bounds).size, false};
        }
    }
    const auto previous = std::exchange(tile_scope, tile);
    draw(self, command, transform, alpha);
    tile_scope = previous;
}

// Adjacent translucent tiles must share an edge. Keep the texture size intact
// and map both ends onto the same screen grid, including the inverted Y axis.
void align_tile_axis(float& origin, float& step, float length, int pixels, bool scrolling) noexcept {
    if (length <= 0 || pixels <= 0) return;
    const float half = .5f * pixels;
    const float grid = scrolling ? 64.f : 1.f;
    const auto edge = [=](float clip) {
        const float pixel = (clip + 1.f) * half;
        return std::round(pixel * grid) / grid;
    };
    const float first = edge(origin);
    const float last = edge(origin + step * length);
    if (first == last) return;
    origin = first / half - 1.f;
    step = (last - first) / (half * length);
}

void tile_hook(ObjcId self, Selector command, Point size, Transform transform, float alpha) noexcept {
    const auto state = hook_state.acquire();
    auto call = state ? std::optional{state->gate->enter()} : std::nullopt;
    using Draw = void (*)(ObjcId, Selector, Point, Transform, float);
    const auto draw = typed_imp<Draw>(state ? state->lines.image_original.wait() : retired_image.load());
    if (!draw) return;
    if (call && call->extension_enabled() && self == tile_scope.image && !transform.b && !transform.c &&
        (tile_scope.repeating || tile_scope.extent.x > size.x || tile_scope.extent.y > size.y)) {
        const auto vp = DynamicFontAtlas::viewport_info();
        if (vp.main_framebuffer) {
            if (tile_scope.repeating || tile_scope.extent.x > size.x)
                align_tile_axis(transform.tx, transform.a, size.x, vp.width, tile_scope.repeating);
            if (tile_scope.repeating || tile_scope.extent.y > size.y)
                align_tile_axis(transform.ty, transform.d, size.y, vp.height, tile_scope.repeating);
        }
    }
    draw(self, command, size, transform, alpha);
}

void prepare_lines(FontHookState::State& state, RuntimeBridge& bridge) {
    const auto& api = state.api;
    auto& lines = state.lines;
    const auto bind = [&](ObjcClass cls, const char* name, std::string_view types, std::ptrdiff_t& offset) {
        const auto ivar = bridge.validated_ivar(cls, name);
        const char* encoding = ivar ? api.ivar_getTypeEncoding(ivar) : nullptr;
        if (!encoding || !*encoding || types.find(*encoding) == types.npos) return false;
        offset = api.ivar_getOffset(ivar);
        if (*encoding != '{') return true;
        const std::string_view type(encoding);
        return type.ends_with("=ff}") && static_cast<size_t>(offset) + sizeof(Point) <= api.class_getInstanceSize(cls);
    };
    const auto method = [&](ObjcClass cls, Selector selector, const char* expected) -> ObjcMethod {
        const auto found = cls && selector ? api.class_getInstanceMethod(cls, selector) : nullptr;
        return found && encoding_equals(api.method_getTypeEncoding(found), expected) ? found : nullptr;
    };
    const auto cls = state.run_class;
    const auto screen = api.objc_getClass("UIScreen");
    const auto window = api.objc_getClass("AP_Window");
    const auto main = bridge.selector("mainScreen");
    const auto scale = bridge.selector("scale");
    const auto getter = bridge.class_method("UIScreen", main);
    if (getter && encoding_equals(api.method_getTypeEncoding(getter), "@8@0:4") &&
        method(screen, scale, "f8@0:4")) {
        lines.screen_class = reinterpret_cast<ObjcId>(screen);
        lines.main_screen = main;
        lines.screen_scale = scale;
        lines.update = method(window, bridge.selector("update"), "i8@0:4");
        if (state.config.high_dpi() && lines.update) {
            const auto touch = method(api.objc_getClass("Real_UITouch"), bridge.selector("setLocation:"), touch_encoding);
            const auto hover = method(window, bridge.selector("mouseMoved:withEvent:"), hover_encoding);
            const auto wheel = method(api.objc_getClass("MapView"), bridge.selector("handleMouseWheelX:Y:mousePos:"), wheel_encoding);
            const auto bounds = method(screen, bridge.selector("setBounds:applicationFrame:scale:"), screen_encoding);
            if (touch && hover && wheel && bounds) {
                lines.touch = touch;
                lines.hover = hover;
                lines.wheel = wheel;
                lines.screen_bounds = bounds;
            }
        }
    }
    const auto render = method(cls, bridge.selector("renderWithBoundsToGL:color:"), render_encoding);
    if (state.locale_state) lines.render = render;
    if (!state.page_proxy_init || !api.ivar_getTypeEncoding || !api.ivar_getOffset ||
        !api.class_getInstanceSize) return;
    const auto view = api.objc_getClass("AP_View");
    const auto draw = bridge.selector("renderWithBoundsToGL:alpha:");
    const auto image_render = method(api.objc_getClass("AP_Image"),
        bridge.selector("renderGLWithSize:transform:alpha:"), image_render_encoding);
    if (view && image_render && api.method_getImplementation(image_render)) {
        lines.flight_bounds = bridge.selector("inFlightBounds");
        if (bind(view, "_backgroundImage", "@", lines.background) &&
            method(view, lines.flight_bounds, "{CGRect={CGPoint=ff}{CGSize=ff}}8@0:4"))
            lines.view_render = method(view, draw, label_render_encoding);
        lines.repeating_class = api.objc_getClass("RepeatingBackgroundView");
        if (lines.repeating_class && bind(view, "_superview", "@", lines.superview) &&
            bind(lines.repeating_class, "_image", "@", lines.tile_image)) {
            const auto image_view = method(api.objc_getClass("AP_ImageView"), draw, label_render_encoding);
            if (image_view != method(view, draw, label_render_encoding)) lines.image_view_render = image_view;
        }
        if (lines.view_render || lines.image_view_render) lines.image_render = image_render;
    }
    if (!render && state.config.typography_mode() == TypographyMode::off) return;
    const auto split = method(cls, bridge.selector("splitAtWidth:leaving:"), "@16@0:4f8^@12");
    if (!split) return;
    if (!method(cls, state.dealloc_selector, "v8@0:4")) return;
    if (!bind(cls, "_runData", "^@", lines.data) || !bind(cls, "_start", "Ii", lines.start) ||
        !bind(cls, "_end", "Ii", lines.end) || !bind(cls, "_origin", "{", lines.origin)) return;
    std::ptrdiff_t font_data{};
    if (bind(cls, "_fontData", "@", font_data))
        lines.font_data = font_data;
    std::ptrdiff_t positions{};
    if (bind(cls, "_positions", "^", positions)) lines.positions = positions;
    std::ptrdiff_t image_offset{};
    if (bind(cls, "_image", "@", image_offset)) lines.image_offset = image_offset;
    if (const auto color = bridge.validated_ivar(cls, "_textColor")) {
        const auto offset = api.ivar_getOffset(color);
        const auto type = api.ivar_getTypeEncoding(color);
        if (type && std::string_view(type).starts_with("(_GLKVector4=") &&
            static_cast<size_t>(offset) + sizeof(Color) <= api.class_getInstanceSize(cls))
            lines.text_color = offset;
    }
    const auto property = [&](const char* getter, const char* setter) {
        const auto get = bridge.selector(getter);
        const auto set = bridge.selector(setter);
        return method(cls, get, "@8@0:4") && method(cls, set, "v12@0:4@8")
            ? LineHooks::Property{get, set} : LineHooks::Property{};
    };
    lines.url = property("url", "setUrl:");
    lines.image = property("image", "setImage:");
    const auto subrun = method(cls, bridge.selector("initWithRun:start:end:"), subrun_encoding);
    if (subrun && api.method_getImplementation(subrun)) lines.subrun_init = subrun;
    lines.split = split;
    lines.render = render;
    const auto label = api.objc_getClass("AP_Label");
    if (render) {
        const auto transform = bridge.selector("transform");
        const auto parent = bridge.selector("superview");
        if (lines.screen_class && method(view, transform, "{CGAffineTransform=ffffff}8@0:4") &&
            method(view, parent, "@8@0:4")) {
            lines.transform = transform;
            lines.parent = parent;
        }
        const auto label_render = method(label, bridge.selector("renderWithBoundsToGL:alpha:"), label_render_encoding);
        if (label_render && label_render != method(view, draw, label_render_encoding) &&
            api.method_getImplementation(label_render)) {
            lines.label_render = label_render;
            if (method(label, state.dealloc_selector, "v8@0:4")) lines.label_class = label;
        }
        const auto invalidate = bridge.selector("setNeedsTextLayout");
        if (method(label, invalidate, "v8@0:4")) lines.invalidate_layout = invalidate;
        if (lines.label_class && lines.invalidate_layout && lines.transform)
            lines.label_layout = method(label, bridge.selector("scaledTextLayoutWithWidth:"), "v12@0:4f8");
    }
    if (state.config.typography_mode() != TypographyMode::strict_mode) return;
    const auto finish = method(label, bridge.selector("finishCurrentLine"), "v8@0:4");
    if (!finish || !bind(label, "_layoutWidth", "f", lines.width) || !bind(label, "_cursor", "{", lines.cursor) ||
        !bind(label, "_currentLineRuns", "@", lines.line_runs) || !bind(label, "_currentStyle", "@", lines.style) ||
        !bind(label, "_numberOfLines", "Ii", lines.line_count)) return;
    lines.count = bridge.selector("count");
    lines.at = bridge.selector("objectAtIndex:");
    lines.replace = bridge.selector("replaceObjectAtIndex:withObject:");
    lines.alignment = bridge.selector("alignment");
    if (lines.count && lines.at && lines.replace && lines.alignment) lines.finish = finish;
}

bool needs_replacement(std::span<const uint16_t> input) noexcept {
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

FontHookState::~FontHookState() noexcept {
    retire_after_rollback();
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

bool FontHookState::bind_lazy_dynamic_atlas(std::string_view original_name, DynamicFontAtlasOptions options,
                                          std::filesystem::path game_root) noexcept {
    const auto profile = vector_font_profile_index(original_name);
    if (!state_ || profile == vector_font_profiles.size() || game_root.empty()) return false;
    try {
        std::lock_guard lock{hook_install_mutex};
        if (state_->prepared || state_->retired || !state_->mappings.contains(original_name)) return false;
        return state_->dynamic_resources.try_emplace(std::string{original_name},
            State::DynamicResource::LazySource{std::move(options), std::move(game_root), profile}).second;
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
            !encoding_equals(api.method_getTypeEncoding(texture_method), "@8@0:4")) {
            return false;
        }

        state_->font_data_class = font_data_class;
        state_->run_class = run_class;
        state_->run_alloc_selector = alloc_selector;
        state_->run_alloc = api.objc_msg_lookup(reinterpret_cast<ObjcId>(run_class), alloc_selector);
        if (!state_->run_alloc) return false;
        state_->font_data_ivar = ivar;
        state_->font_name_ivar = name_ivar;
        state_->texture_selector = texture_selector;
        state_->point_size_selector = point_size_selector;
        state_->dealloc_selector = dealloc_selector;
        state_->init_method = init_method;
        state_->run_method = run_method;
        const auto body_italic_style = state_->config.body_italic_style();
        if (const auto markup_class = api.objc_getClass("INKMarkupFontSet")) {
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
                if (body_italic_style == BodyItalicStyle::italic || state_->markup_bold_selector ||
                    state_->markup_bold_italic_selector) {
                    state_->markup_italic_method = italic;
                }
            }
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
        if (state_->page_proxy_init) {
            const auto selector = bridge.selector("initWithVertex:fragment:mask:");
            const auto method = bridge.instance_method("AP_GLProgram", selector);
            if (method && encoding_equals(api.method_getTypeEncoding(method), "@20@0:4r*8r*12i16")) {
                state_->shader_method = method;
            } else {
                state_->page_proxy_init = nullptr;
            }
        }
        if (state_->page_proxy_init || state_->locale_state) prepare_lines(*state_, bridge);
        const bool marker_scope = state_->config.map_label_scale() != 1.0f ||
            (state_->lines.render && state_->lines.split);
        if (marker_scope || state_->config.font_scale() != 1.0f) {
            const auto selector = bridge.selector("fontWithName:size:");
            const auto factory = bridge.class_method("UIFont", selector);
            if (factory && encoding_equals(api.method_getTypeEncoding(factory), "@16@0:4@8f12") &&
                api.method_getImplementation(factory)) {
                if (marker_scope) {
                    const auto style = bridge.instance_method("MapMarkerView", bridge.selector("restyleIfNeeded"));
                    if (style && encoding_equals(api.method_getTypeEncoding(style), "v8@0:4") &&
                        api.method_getImplementation(style)) state_->marker_style_method = style;
                }
                if (state_->marker_style_method || state_->config.font_scale() != 1.0f) {
                    state_->font_factory_method = factory;
                    state_->font_factory_receiver = reinterpret_cast<ObjcId>(font_class);
                    state_->font_factory_selector = selector;
                }
            }
        }
        state_->gate = &gate;
        gate.disable();

        if (!hook_state.install(state_)) {
            return false;
        }
        if (state_->locale_state && !state_->locale_state->register_refresh_listener(
                state_.get(), [](void* context, LocaleMode) noexcept {
                    static_cast<State*>(context)->identity_revision.fetch_add(1, std::memory_order_release);
                })) {
            hook_state.clear(state_.get());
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
        const auto fail = [&](const char* step) {
            if (state_->logger) state_->logger->write(LogSeverity::error, "stage_font failed step=%s", step);
            return false;
        };
        if (!font_data_cleanup.stage(state_->api, transaction, state_->font_data_class,
                                     callback_imp(&font_data_dealloc_hook))) {
            state_->stage_started = false;
            return fail("font_data_dealloc");
        }
        const auto stage = [&](ObjcMethod method, std::string_view encoding, Imp replacement,
                               OriginalImpSlot& original, HookSlot& retired) {
            const auto previous = state_->api.method_getImplementation(method);
            if (previous && previous != replacement) retired.store(previous);
            const auto displaced = transaction.stage(method, encoding, replacement, original);
            if (displaced && displaced != replacement) retired.store(displaced);
            return displaced != nullptr;
        };
        auto& lines = state_->lines;
        if (lines.update && !stage(lines.update, "i8@0:4", callback_imp(&window_update_hook),
                                   lines.update_original, retired_update)) return fail("window_update");
        if (lines.screen_bounds) {
            if (!stage(lines.touch, touch_encoding, callback_imp(&touch_hook), lines.touch_original, retired_touch) ||
                !stage(lines.hover, hover_encoding, callback_imp(&hover_hook), lines.hover_original, retired_hover) ||
                !stage(lines.wheel, wheel_encoding, callback_imp(&wheel_hook), lines.wheel_original, retired_wheel) ||
                !stage(lines.screen_bounds, screen_encoding, callback_imp(&screen_bounds_hook),
                       lines.screen_original, retired_screen)) return fail("screen_coordinates");
        }
        if (lines.label_layout && !stage(lines.label_layout, "v12@0:4f8", callback_imp(&label_layout_hook),
                                         lines.layout_original, retired_layout)) return fail("label_layout");
        if (lines.split) {
            if (!run_cleanup.stage(state_->api, transaction, state_->run_class, callback_imp(&run_dealloc_hook)))
                return fail("run_dealloc");
            if (!stage(lines.split, "@16@0:4f8^@12", callback_imp(&split_hook), lines.split_original, retired_split))
                return fail("split");
            if (lines.subrun_init && !stage(lines.subrun_init, subrun_encoding, callback_imp(&subrun_init_hook),
                    lines.subrun_init_original, retired_subrun_init)) return fail("subrun_init");
        }
        if (lines.finish && !stage(lines.finish, "v8@0:4", callback_imp(&finish_hook),
                                   lines.finish_original, retired_finish)) return fail("finish");
        if (lines.render && !stage(lines.render, render_encoding, callback_imp(&render_hook),
                                   lines.render_original, retired_render)) return fail("render");
        if (lines.label_class && !label_cleanup.stage(state_->api, transaction, lines.label_class,
                callback_imp(&label_dealloc_hook))) return fail("label_dealloc");
        if (lines.view_render && !stage(lines.view_render, label_render_encoding, callback_imp(&background_hook<false>),
                lines.view_original, retired_view)) return fail("view_render");
        if (lines.image_view_render && !stage(lines.image_view_render, label_render_encoding, callback_imp(&background_hook<true>),
                lines.image_view_original, retired_image_view)) return fail("image_view_render");
        if (lines.image_render && !stage(lines.image_render, image_render_encoding, callback_imp(&tile_hook),
                lines.image_original, retired_image)) return fail("image_render");
        if (lines.label_render && !stage(lines.label_render, label_render_encoding, callback_imp(&label_render_hook),
                lines.label_render_original, retired_label_render)) return fail("label_render");
        if (state_->shader_method && !stage(state_->shader_method, "@20@0:4r*8r*12i16",
                callback_imp(&font_shader_init_hook), state_->shader_original, retired_shader)) return fail("shader");
        if (state_->font_factory_method && !stage(state_->font_factory_method, "@16@0:4@8f12",
                callback_imp(&marker_font_factory_hook), state_->font_factory_original, retired_font_factory))
            return fail("font_factory");
        if (state_->marker_style_method && !stage(state_->marker_style_method, "v8@0:4",
                callback_imp(&marker_style_hook), state_->marker_style_original, retired_marker_style))
            return fail("marker_style");
        if (state_->markup_italic_method && !stage(state_->markup_italic_method, "@8@0:4",
                callback_imp(&markup_italic_hook), state_->markup_italic_original, retired_markup_italic))
            return fail("markup_italic");
        if (!stage(state_->init_method, "@16@0:4@8@12", callback_imp(&font_data_init_hook),
                   state_->init_original, retired_init)) return fail("init");
        if (!stage(state_->run_method, "@20@0:4^S8I12f16", callback_imp(&font_run_hook),
                   state_->run_original, retired_run)) return fail("run");
        return true;
    } catch (...) {
        return false;
    }
}

bool FontHookState::release_cached_proxies_after_idle() noexcept {
    if (!state_) return true;
    try {
        const ObjcObjects objects(state_->api);
        bool released = true;
        for (auto* fonts : {&state_->map_fonts, &state_->emphasis_italic_fonts}) {
            std::erase_if(*fonts, [&](ObjcId font) { return objects.release(font); });
            released &= fonts->empty();
        }
        std::erase_if(state_->scaled_western_fonts, [&](const auto& entry) { return objects.release(entry.second); });
        released &= state_->scaled_western_fonts.empty();
        for (auto& [name, resource] : state_->dynamic_resources) {
            (void)name;
            std::lock_guard lock{resource.mutex};
            // Surviving runs keep their atlas through their page proxy.
            for (auto& bucket : resource.pixels) {
                if (!bucket || bucket->release_pages(objects)) bucket.reset();
                else released = false;
            }
            if (resource.base && !resource.base->release_pages(objects)) released = false;
            else resource.base.reset();
            resource.lazy.reset();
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
        if (state_->locale_state) state_->locale_state->unregister_refresh_listener(state_.get());
        hook_state.clear(state_.get());
    } catch (...) {
    }
}

bool FontHookState::mapping_enabled(std::string_view original_name) const noexcept {
    if (!state_) return false;
    try {
        std::lock_guard lock{hook_install_mutex};
        const auto mapping = state_->mappings.find(original_name);
        if (mapping == state_->mappings.end()) return false;
        const auto found = state_->dynamic_resources.find(original_name);
        if (found == state_->dynamic_resources.end()) return false;
        const auto& resource = found->second;
        std::lock_guard resource_lock{resource.mutex};
        return resource.lazy || resource.base || resource.pixels.front();
    } catch (...) {
        return false;
    }
}

const FontIdentityRegistry& FontHookState::identities() const noexcept {
    static const FontIdentityRegistry empty;
    return state_ ? state_->identities : empty;
}

ObjcId font_data_init_hook(ObjcId self, Selector command, ObjcId name, ObjcId data) noexcept {
    const auto state = hook_state.acquire();
    auto call = state ? std::optional{state->gate->enter()} : std::nullopt;
    const auto original = state ? state->init_original.wait() : retired_init.load();
    if (!original) return nullptr;
    if (!call || !call->extension_enabled()) {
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
        if (!utf8 || !*utf8 || !state->identities.record(result, utf8)) state->identities.erase(result);
        state->identity_revision.fetch_add(1, std::memory_order_release);
    } catch (...) {
    }
    return result;
}

void font_data_dealloc_hook(ObjcId self, Selector command) noexcept {
    const auto state = hook_state.acquire();
    auto call = state ? std::optional{state->gate->enter()} : std::nullopt;
    if (call && call->extension_enabled()) {
        state->identities.erase(self);
        state->identity_revision.fetch_add(1, std::memory_order_release);
    }
    font_data_cleanup.forward(self, command);
}

ObjcId font_run_hook(ObjcId self, Selector command, const uint16_t* characters,
                     uint32_t length, float kerning) noexcept {
    const auto state = hook_state.acquire();
    auto call = state ? std::optional{state->gate->enter()} : std::nullopt;
    const auto original = state ? state->run_original.wait() : retired_run.load();
    if (!original) return nullptr;
    const auto delegate = [&]() noexcept -> ObjcId {
        try {
            return typed_imp<RunFn>(original)(self, command, characters, length, kerning);
        } catch (...) {
            return nullptr;
        }
    };
    if (!call || !call->extension_enabled()) return delegate();
    if (!characters || length == 0) return delegate();
    const std::span<const uint16_t> input{characters, length};
    const auto mode = state->locale_state ? state->locale_state->mode() : LocaleMode::zh;
    const float font_scale = state->config.font_scale();
    const bool replace = needs_replacement(input);
    if (!replace && (mode == LocaleMode::en || font_scale == 1.0f)) return delegate();
    ObjcId observed_font_data{};
    ObjcClass observed_font_data_class{};
    std::string unmapped_original;
    std::string_view ordinary_original;
    std::string_view ordinary_replacement;
    float observed_point_size{};
    uint32_t observed_failure_codepoint{};
    const auto log_ordinary_failure = [&](const char* reason) noexcept {
        if (!state->logger || !contains_non_ascii(characters, length)) return;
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
        if (!replace && state->font_factory_method) {
            const auto scaled = scaled_western_font(*state, self, font_data, font_point_size(*state, self) * font_scale);
            return scaled ? typed_imp<RunFn>(original)(scaled, command, characters, length, kerning) : delegate();
        }
        thread_local std::array<RecentDynamicRun, 16> recent_runs;
        const auto revision = state->identity_revision.load(std::memory_order_acquire);
        float observed_scale{};
        if (state->lines.render && state->lines.split) {
            if (layout_scale) observed_scale = *layout_scale;
            else if (active_label) {
                observed_scale = active_label->scale;
                if (observed_scale > 0 && !active_label->allow_relayout && !state->lines.label_layout) {
                    const float baseline = main_scale(*state);
                    if (observed_scale < .75f * baseline) observed_scale = baseline;
                }
            } else observed_scale = main_scale(*state);
        }
        for (auto entry = recent_runs.begin(); entry != recent_runs.end(); ++entry) {
            const auto& recent = *entry;
            if (!recent.meta || recent.instance != state->instance || recent.mode != mode ||
                recent.identity_revision != revision ||
                recent.font_data != font_data || recent.font != self || recent.observed_scale != observed_scale ||
                recent.meta->kerning != kerning || recent.characters.size() != input.size() ||
                std::memcmp(recent.characters.data(), input.data(), input.size_bytes()) != 0) continue;
            const auto pixels = recent.pixel_pages.lock();
            if (recent.meta->pixel_scale && !pixels) continue;
            const auto proxy = recent.resource->pages[recent.page].load(std::memory_order_acquire);
            if (!proxy || font_point_size(*state, self) * font_scale != recent.meta->point_size) continue;
            const char* failure{};
            const auto run = construct_run(*state, proxy, *recent.meta, failure);
            if (!run) {
                log_ordinary_failure(failure);
                return delegate();
            }
            if (state->lines.split)
                track_run(state->lines, run, {recent.meta, 0, recent.meta->plan.positions.size()});
            std::rotate(recent_runs.begin(), entry, entry + 1);
            return run;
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

        const float point_size = font_point_size(*state, self) * font_scale;
        observed_point_size = point_size;
        if (!std::isfinite(point_size) || point_size <= 0.0f || !std::isfinite(kerning)) {
            log_ordinary_failure("point_size_lookup_failed");
            return delegate();
        }

        const auto found = state->dynamic_resources.find(ordinary_original);
        if (found == state->dynamic_resources.end()) {
            log_ordinary_failure("resource_missing");
            return delegate();
        }
        auto& resources = found->second;
        if (!state->page_proxy_init) {
            log_ordinary_failure("dynamic_proxy_unavailable");
            return delegate();
        }

        bool map_font{}, italic_emphasis{};
        {
            std::lock_guard lock{state->fonts_mutex};
            map_font = state->map_fonts.contains(self);
            italic_emphasis = !map_font && state->emphasis_italic_fonts.contains(self);
        }
        std::shared_ptr<FontHookState::State::PixelPages> pixels;
        if (!map_font && observed_scale > 0)
            pixels = resources.pixel_pages(point_size * observed_scale, state->objects, state->logger);
        FontHookState::State::Pages* pages = pixels ? pixels.get() : resources.base_pages(state->logger);
        if (!pages) {
            log_ordinary_failure("atlas_unavailable");
            return delegate();
        }
        auto selected = std::make_shared<RunMeta>();
        selected->map_font = map_font;
        const auto options = typography_options(state->config);
        PlanError plan_error{};
        auto page = resolve_dynamic_run(*pages, input, *selected, options, point_size, kerning,
                                        italic_emphasis, plan_error);
        if (!page && pixels) {
            pixels.reset();
            pages = resources.base_pages(state->logger);
            if (!pages) return delegate();
            page = resolve_dynamic_run(*pages, input, *selected, options, point_size, kerning,
                                       italic_emphasis, plan_error);
        }
        auto& resource = *pages;
        if (!page) {
            const char* reason = "dynamic_run_unavailable";
            if (state->logger) {
                if (plan_error == PlanError::surrogate) {
                    reason = "route_surrogate";
                } else if (plan_error == PlanError::missing_glyph) {
                    observed_failure_codepoint = u' ';
                    reason = "route_missing_glyph";
                } else {
                    for (const auto& position : selected->plan.positions) {
                        if (position.glyph_index != synthetic_glyph_index &&
                            !resource.atlas->resolve(position.codepoint)) {
                            observed_failure_codepoint = position.codepoint;
                            reason = "route_missing_glyph";
                            break;
                        }
                    }
                }
                if (observed_failure_codepoint &&
                    !first_missing_glyph_warning(*state, mapping->replacement_name, observed_failure_codepoint)) {
                    return delegate();
                }
            }
            log_ordinary_failure(reason);
            return delegate();
        }

        const auto proxy = dynamic_page_proxy(*state, resource, *page);
        if (!proxy) {
            log_ordinary_failure("dynamic_proxy_failed");
            return delegate();
        }
        selected->proxy = proxy;
        selected->proxy_state = state->proxies->find(proxy).get();

        const char* failure{};
        const auto run = construct_run(*state, proxy, *selected, failure);
        if (!run) {
            log_ordinary_failure(failure);
            return delegate();
        }
        if (state->lines.split)
            track_run(state->lines, run, {selected, 0, selected->plan.positions.size()});

        try {
            auto& recent = recent_runs.back();
            recent.characters.assign(input.begin(), input.end());
            recent.instance = state->instance;
            recent.mode = mode;
            recent.font_data = font_data;
            recent.identity_revision = revision;
            recent.font = self;
            recent.observed_scale = observed_scale;
            recent.resource = pages;
            recent.pixel_pages = pixels;
            recent.meta = selected;
            recent.page = *page;
            std::rotate(recent_runs.begin(), recent_runs.end() - 1, recent_runs.end());
        } catch (...) {
        }
        return run;
    } catch (...) {
        log_ordinary_failure("exception");
        return delegate();
    }
}

}

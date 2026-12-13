#include "sfh/font_hooks.h"
#include "sfh/dynamic_font_atlas.h"
#include "sfh/objc_objects.h"
#include "sfh/font_shader.h"
#include "sfh/typography_engine.h"

#include <algorithm>
#include <atomic>
#include <bit>
#include <cfloat>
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
    bool map_font{};
};

struct Transform { float a, b, c, d, tx, ty; };
struct Color { float rgba[4]; };
constexpr char render_encoding[] =
    "v48@0:4{CGAffineTransform=ffffff}8(_GLKVector4={?=ffff}{?=ffff}{?=ffff}[4f])32";

struct RunSlice {
    std::shared_ptr<const RunMeta> meta;
    size_t begin{}, end{};
    bool wrapped{};
    bool inclusive{};
};

struct LineHooks {
    std::mutex mutex;
    struct Slot { ObjcId run{}; RunSlice slice; };
    std::array<Slot, 64> slots{};
    Slot& slot(void* run_data) noexcept {
        return slots[(reinterpret_cast<uintptr_t>(run_data) >> 4) % slots.size()];
    }
    std::unordered_multimap<void*, std::pair<ObjcId, RunSlice>> runs;
    ObjcMethod split{}, dealloc{}, finish{}, render{};
    OriginalImpSlot split_original, dealloc_original, finish_original, render_original;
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

    struct DynamicResource : Pages {
        using Pages::Pages;
        std::atomic<bool> diagnostic_enabled{true};
        std::mutex pixels_mutex;
        std::array<std::shared_ptr<PixelPages>, 4> pixels;

        std::shared_ptr<PixelPages> pixel_pages(float em, const ObjcObjects& objects) {
            if (!(em >= .5f && em <= 40.f)) return {};
            const auto key = std::lround(em);
            std::shared_ptr<PixelPages> evicted;
            std::lock_guard lock{pixels_mutex};
            auto found = std::find_if(pixels.begin(), pixels.end(), [key](const auto& item) {
                return item && item->key == key;
            });
            const float scale = em / western->header().units_per_em;
            if (found == pixels.end() || std::abs((*found)->atlas->header().uv_scale - scale) > scale * 1e-5f) {
                auto next = atlas->create_pixel_atlas(*western, scale);
                if (!next) return {};
                if (found == pixels.end()) --found;
                auto replacement = std::make_shared<PixelPages>(western, std::move(next), objects, key);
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
        if (const auto& diagnostic = config.diagnostic_replacement();
            diagnostic && diagnostic->phrase.empty()) {
            pending_diagnostic.store(diagnostic->codepoint, std::memory_order_relaxed);
        }
    }

    void disable_diagnostic(std::string_view original_name) noexcept {
        const auto found = dynamic_resources.find(original_name);
        if (found != dynamic_resources.end()) found->second.diagnostic_enabled.store(false, std::memory_order_relaxed);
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
    std::atomic<unsigned> identity_revision{};
    std::atomic<float> ui_px_per_pt{};
    std::mutex fonts_mutex;
    std::unordered_set<ObjcId> map_fonts, emphasis_italic_fonts;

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
    std::atomic<std::uint32_t> pending_diagnostic{};
    mutable std::mutex diagnostic_mutex;
    std::optional<DiagnosticObservation> diagnostic_observation;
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

HookStateSlot<FontHookState::State> hook_state;
std::atomic<Imp> font_data_dealloc_delegate;
std::mutex hook_install_mutex;
constinit thread_local bool run_hook_active{};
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
        const auto font = typed_imp<FactoryFn>(original)(self, command, name, size);
        if (call.extension_enabled() && marker_font_active) state->remember_font(state->map_fonts, font);
        return font;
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

ObjcId dynamic_page_proxy(FontHookState::State& state,
                          FontHookState::State::Pages& resource, uint16_t index,
                          const DiagnosticReplacement* diagnostic = nullptr,
                          uint32_t diagnostic_codepoint = 0) {
    auto& page = resource.pages[index];
    if (!diagnostic) {
        if (const auto proxy = page.load(std::memory_order_acquire)) return proxy;
    }

    const std::lock_guard lock{resource.mutex};
    if (!diagnostic) {
        if (const auto proxy = page.load(std::memory_order_relaxed)) return proxy;
    }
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
    if (diagnostic) {
        if (!state.proxies->attach_diagnostic(proxy, resource.western, nullptr,
                ProxyDiagnostic{state.logger, diagnostic->original_name, diagnostic_codepoint})) {
            objects.release(proxy);
            return nullptr;
        }
    } else {
        page.store(proxy, std::memory_order_release);
    }
    return proxy;
}

constexpr auto synthetic_glyph_index = (std::numeric_limits<uint32_t>::max)();

TypographyOptions typography_options(const Config& config) noexcept {
    return {config.kinsoku_mode(), config.typography_mode(), config.cjk_latin_spacing()};
}

struct RecentDynamicRun {
    unsigned instance{};
    ObjcId font_data{};
    unsigned identity_revision{};
    ObjcId font{};
    float observed_scale{};
    FontHookState::State::Pages* resource{};
    std::weak_ptr<FontHookState::State::PixelPages> pixel_pages;
    std::vector<uint16_t> characters;
    std::shared_ptr<RunMeta> meta;
    uint16_t page{};
};

std::optional<uint16_t> resolve_dynamic_run(FontHookState::State::Pages& resource,
                                            std::span<const uint16_t> input, RunMeta& meta,
                                            TypographyOptions options, float point_size, float kerning,
                                            bool italic_emphasis = false) {
    auto& plan = meta.plan;
    if (plan_text(*resource.western, input, plan, options.kinsoku, true) != PlanError::none)
        return std::nullopt;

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
                    pair_adjustment = pair->amount;
            }
        }
        meta.kern_after[i] = static_cast<int16_t>(std::clamp(meta.kern_after[i] + pair_adjustment, -32768, 32767));
        meta.prefix[i + 1] = meta.prefix[i] + kerning +
            (left.glyph.x_advance + meta.kern_after[i]) * meta.units_to_points;
    }
    return page;
}

ObjcId construct_run(const FontHookState::State& state, ObjcId proxy, const RunMeta& meta,
                     bool temporary_proxy,
                     const char*& failure) noexcept {
    const auto& plan = meta.plan;
    KerningScope adjustments(plan, meta.kern_after, meta.proxy_state);
    const auto& objects = state.objects;
    auto scope = ConstructionScope::try_enter(proxy, plan);
    if (!scope) {
        if (temporary_proxy) objects.release(proxy);
        failure = "construction_scope_failed";
        return nullptr;
    }
    const auto allocated = typed_imp<TextureFn>(state.run_alloc)(
        reinterpret_cast<ObjcId>(state.run_class), state.run_alloc_selector);
    const auto run = allocated ? objects.init_font_run(allocated, proxy, meta.point_size, meta.kerning,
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

struct Point { float x, y; };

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
    if (!run) return;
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

RunSlice tracked_run(LineHooks& lines, ObjcId run) {
    const auto data = field<void*>(run, lines.data);
    std::lock_guard lock(lines.mutex);
    const auto& slot = lines.slot(data);
    if (slot.run == run) return slot.slice;
    const auto [first, last] = lines.runs.equal_range(data);
    for (auto it = first; it != last; ++it)
        if (it->second.first == run) return it->second.second;
    return {};
}

void render_hook(ObjcId self, Selector command, Transform bounds, Color color) noexcept {
    const auto state = hook_state.acquire();
    if (!state) return;
    auto call = state->gate->enter();
    using RenderFn = void (*)(ObjcId, Selector, Transform, Color);
    const auto render = typed_imp<RenderFn>(state->lines.render_original.wait());
    if (!render) return;
    if (call.extension_enabled() && std::abs(bounds.b) < 1e-4f && std::abs(bounds.c) < 1e-4f) {
        try {
            const auto slice = tracked_run(state->lines, self);
            if (slice.meta && !slice.meta->map_font) {
                const float half_height = DynamicFontAtlas::viewport_height() * .5f;
                const float scale = std::abs(bounds.d) * half_height;
                if (scale > 0 && std::isfinite(scale)) {
                    const float expected = slice.meta->pixel_scale;
                    if (expected > 0 && std::abs(scale - expected) <= .03f * expected) {
                        const float origin_y = field<Point>(self, state->lines.origin).y;
                        const float y = (bounds.ty + bounds.d * origin_y + 1.f) * half_height;
                        bounds.ty += (std::round(y) - y) / half_height;
                    }
                    state->ui_px_per_pt.store(scale, std::memory_order_relaxed);
                }
            }
        } catch (...) {}
    }
    render(self, command, bounds, color);
}

void run_dealloc_hook(ObjcId self, Selector command) noexcept {
    const auto state = hook_state.acquire();
    if (!state) return;
    auto call = state->gate->enter();
    auto& lines = state->lines;
    const auto original = lines.dealloc_original.wait();
    if (!original) return;
    {
        std::lock_guard lock(lines.mutex);
        const auto data = field<void*>(self, lines.data);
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
    typed_imp<DeallocFn>(original)(self, command);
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
    float cumulative = 0;
    long previous = 0;
    for (size_t i = 0; i < delta.size(); ++i) {
        auto& position = line->plan.positions[i];
        auto& g = position.glyph;
        if (shift && position.glyph_index != synthetic_glyph_index &&
            line->metrics[i].jis_class == JisClass::opening) {
            cumulative += shift * units;
            shift = 0;
            const long offset = std::lround(cumulative);
            if (g.offset_x + offset < INT16_MIN || g.box_right + offset > INT16_MAX) return source;
            g.offset_x = static_cast<int16_t>(g.offset_x + offset);
            g.box_right = static_cast<int16_t>(g.box_right + offset);
        }
        cumulative += delta[i] * units;
        const long adjusted = std::lround(cumulative);
        const auto advance = g.x_advance + adjusted - previous;
        if (advance < INT16_MIN || advance > INT16_MAX) return source;
        g.x_advance = static_cast<int16_t>(advance);
        line->prefix[i + 1] = parent.prefix[slice.begin + i + 1] - parent.prefix[slice.begin] +
            adjusted * parent.units_to_points;
        previous = adjusted;
    }
    const char* failure{};
    const auto result = construct_run(state, line->proxy, *line, false, failure);
    if (!result) return source;
    set_point(result, state.lines.origin, field<Point>(source, state.lines.origin));
    track_run(state.lines, result, {line, 0, delta.size(), wrapped});
    return result;
}

using SplitFn = ObjcId (*)(ObjcId, Selector, float, ObjcId*);

ObjcId split_hook(ObjcId self, Selector command, float width, ObjcId* leaving) noexcept {
    const auto state = hook_state.acquire();
    if (!state) return nullptr;
    auto call = state->gate->enter();
    auto& lines = state->lines;
    const auto split = typed_imp<SplitFn>(lines.split_original.wait());
    if (!split) return nullptr;
    if (!call.extension_enabled() || !leaving || !(width > 0) || width >= FLT_MAX || !std::isfinite(width))
        return split(self, command, width, leaving);
    auto head = split(self, command, width, leaving);
    if (!head || !*leaving) return head;
    try {
        const auto parent = tracked_run(lines, self);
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
            line = {parent.meta, parent.begin, parent.begin + (end - start) + parent.inclusive, true};
            tail = {parent.meta, parent.begin + (next - start), parent.end};
            return line.end > line.begin && line.end <= tail.begin;
        };
        RunSlice line, tail;
        if (!bounds(head, *leaving, line, tail)) return head;
        if (state->config.typography_mode() == TypographyMode::off) {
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
        track_run(lines, head, line);
        const auto result = adjust(line);
        delta.back() -= result.hanging_em;
        return rebake(*state, head, line, delta, result.shift_em, true);
    } catch (...) {
        return head;
    }
}

void justify_label(FontHookState::State& state, ObjcId label) {
    auto& lines = state.lines;
    const auto width = field<float>(label, lines.width);
    auto cursor = field<Point>(label, lines.cursor);
    const auto list = field<ObjcId>(label, lines.line_runs);
    const auto style = field<ObjcId>(label, lines.style);
    if (!(width > 0 && width < FLT_MAX && cursor.x > 0 && cursor.x < width) || !list || !style ||
        field<uint32_t>(label, lines.line_count) == 1) return;
    const auto& api = state.api;
    using CountFn = uint32_t (*)(ObjcId, Selector);
    using AtFn = ObjcId (*)(ObjcId, Selector, uint32_t);
    using ReplaceFn = void (*)(ObjcId, Selector, uint32_t, ObjcId);
    const auto lookup = [&](ObjcId object, Selector selector) {
        const auto cls = api.object_getClass(object);
        return cls && api.class_getInstanceMethod(cls, selector) ? api.objc_msg_lookup(object, selector) : nullptr;
    };
    const auto alignment = typed_imp<CountFn>(lookup(style, lines.alignment));
    if (!alignment || alignment(style, lines.alignment) != 0) return;
    const auto count = typed_imp<CountFn>(lookup(list, lines.count));
    const auto at = typed_imp<AtFn>(lookup(list, lines.at));
    const auto replace = typed_imp<ReplaceFn>(lookup(list, lines.replace));
    if (!count || !at || !replace) return;
    const auto n = count(list, lines.count);
    if (!n) return;
    struct Part { ObjcId run; RunSlice slice; size_t offset; float em; };
    std::vector<Part> parts;
    std::vector<RunPosition> positions;
    std::vector<GlyphMetricsCache> metrics;
    for (uint32_t i = 0; i < n; ++i) {
        const auto run = at(list, lines.at, i);
        if (!run || api.object_getClass(run) != state.run_class) return;
        auto slice = tracked_run(lines, run);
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
    // A soft split is the positive evidence for another line. Final and hard breaks lack it.
    const float em = parts.back().em;
    if (!parts.back().slice.wrapped || !(em > 0)) return;
    std::vector<float> delta(positions.size());
    justify_typography_line(positions, metrics, typography_options(state.config),
        {cursor.x / em, width / em, true, true, false, false, true, false}, delta);
    float added = 0;
    for (uint32_t i = 0; i < n; ++i) {
        auto& part = parts[i];
        const auto& slice = part.slice;
        auto run = part.run;
        if (part.em > 0) {
            auto changes = std::span(delta).subspan(part.offset, slice.end - slice.begin);
            for (auto& value : changes) value *= em / part.em;
            run = rebake(state, run, slice, changes, 0, false);
        }
        auto origin = field<Point>(run, lines.origin);
        origin.x += added;
        set_point(run, lines.origin, origin);
        if (run == part.run) continue;
        const auto baked = tracked_run(lines, run);
        if (!baked.meta) continue;
        added += slice_width(baked) - slice_width(slice);
        replace(list, lines.replace, i, run);
    }
    cursor.x += added;
    set_point(label, lines.cursor, cursor);
}

void finish_hook(ObjcId self, Selector command) noexcept {
    const auto state = hook_state.acquire();
    if (!state) return;
    auto call = state->gate->enter();
    const auto original = state->lines.finish_original.wait();
    if (!original) return;
    try {
        if (call.extension_enabled()) justify_label(*state, self);
    } catch (...) {}
    typed_imp<DeallocFn>(original)(self, command);
}

void prepare_lines(FontHookState::State& state, RuntimeBridge& bridge) {
    const auto& api = state.api;
    if (!api.ivar_getTypeEncoding || !api.ivar_getOffset || !api.class_getInstanceSize) return;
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
    const auto render = method(cls, bridge.selector("renderWithBoundsToGL:color:"), render_encoding);
    if (!render && state.config.typography_mode() == TypographyMode::off) return;
    const auto split = method(cls, bridge.selector("splitAtWidth:leaving:"), "@16@0:4f8^@12");
    if (!split) return;
    const auto cleanup = method(cls, state.dealloc_selector, "v8@0:4");
    const auto base = bridge.superclass(cls);
    if (!cleanup || (base && api.class_getInstanceMethod(base, state.dealloc_selector) == cleanup)) return;
    if (!bind(cls, "_runData", "^@", lines.data) || !bind(cls, "_start", "Ii", lines.start) ||
        !bind(cls, "_end", "Ii", lines.end) || !bind(cls, "_origin", "{", lines.origin)) return;
    lines.split = split;
    lines.dealloc = cleanup;
    lines.render = render;
    if (state.config.typography_mode() != TypographyMode::strict_mode) return;
    const auto label = api.objc_getClass("AP_Label");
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
        state_->inherited_dealloc = inherited_dealloc;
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
        if (state_->page_proxy_init) prepare_lines(*state_, bridge);
        if (state_->config.map_label_scale() != 1.0f || state_->lines.render) {
            const auto style = bridge.instance_method("MapMarkerView", bridge.selector("restyleIfNeeded"));
            const auto factory = bridge.class_method("UIFont", bridge.selector("fontWithName:size:"));
            if (style && factory && encoding_equals(api.method_getTypeEncoding(style), "v8@0:4") &&
                encoding_equals(api.method_getTypeEncoding(factory), "@16@0:4@8f12") &&
                api.method_getImplementation(style) && api.method_getImplementation(factory)) {
                state_->marker_style_method = style;
                state_->font_factory_method = factory;
            } else if (state_->config.map_label_scale() != 1.0f) return false;
            else state_->lines.render = nullptr;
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
        auto& lines = state_->lines;
        if (lines.split &&
            (!transaction.stage(lines.dealloc, "v8@0:4", callback_imp(&run_dealloc_hook), lines.dealloc_original) ||
             !transaction.stage(lines.split, "@16@0:4f8^@12", callback_imp(&split_hook), lines.split_original)))
            return false;
        if (lines.finish && !transaction.stage(lines.finish, "v8@0:4", callback_imp(&finish_hook),
                                                lines.finish_original)) return false;
        if (lines.render && !transaction.stage(lines.render, render_encoding, callback_imp(&render_hook),
                                               lines.render_original)) return false;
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
        for (auto* fonts : {&state_->map_fonts, &state_->emphasis_italic_fonts}) {
            std::erase_if(*fonts, [&](ObjcId font) { return objects.release(font); });
            released &= fonts->empty();
        }
        for (auto& [name, resource] : state_->dynamic_resources) {
            (void)name;
            std::lock_guard lock{resource.mutex};
            // Surviving runs keep their atlas through their page proxy.
            for (auto& bucket : resource.pixels) {
                if (!bucket || bucket->release_pages(objects)) bucket.reset();
                else released = false;
            }
            released &= resource.release_pages(objects);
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
        const auto found = state_->dynamic_resources.find(original_name);
        return found != state_->dynamic_resources.end() && found->second.atlas;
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
        if (!utf8 || !*utf8 || !state->identities.record(result, utf8)) state->identities.erase(result);
        state->identity_revision.fetch_add(1, std::memory_order_release);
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
    if (call.extension_enabled()) {
        state->identities.erase(self);
        state->identity_revision.fetch_add(1, std::memory_order_release);
    }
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
    bool diagnostic_active = false;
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
        thread_local RecentDynamicRun recent;
        const auto revision = state->identity_revision.load(std::memory_order_acquire);
        const float observed_scale = state->ui_px_per_pt.load(std::memory_order_relaxed);
        std::shared_ptr<FontHookState::State::PixelPages> pixels;
        if (!state->config.diagnostic_replacement() && recent.font_data == font_data &&
            recent.font == self && recent.observed_scale == observed_scale &&
            recent.identity_revision == revision && recent.instance == state->instance && recent.meta &&
            (!recent.meta->pixel_scale || (pixels = recent.pixel_pages.lock())) &&
            recent.meta->kerning == kerning && recent.characters.size() == input.size() &&
            std::memcmp(recent.characters.data(), input.data(), input.size_bytes()) == 0) {
            const auto getter = state->api.objc_msg_lookup(self, state->point_size_selector);
            const auto proxy = recent.resource->pages[recent.page].load(std::memory_order_acquire);
            if (proxy && getter && typed_imp<PointSizeFn>(getter)(self, state->point_size_selector) *
                    state->config.font_scale() == recent.meta->point_size) {
                const char* reason{};
                const auto run = construct_run(*state, proxy, *recent.meta, false, reason);
                if (!run) {
                    log_ordinary_failure(reason);
                    return delegate();
                }
                if (state->lines.split)
                    track_run(state->lines, run, {recent.meta, 0, recent.meta->plan.positions.size()});
                return run;
            }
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
        if (!std::isfinite(point_size) || point_size <= 0.0f || !std::isfinite(kerning)) {
            log_diagnostic_failure("point_size_lookup_failed");
            log_ordinary_failure("point_size_lookup_failed");
            return delegate();
        }

        const auto found = state->dynamic_resources.find(ordinary_original);
        if (found == state->dynamic_resources.end() || !found->second.atlas) {
            log_ordinary_failure("resource_missing");
            return delegate();
        }
        auto& base = found->second;
        if (!state->page_proxy_init) {
            log_ordinary_failure("dynamic_proxy_unavailable");
            return delegate();
        }
        if (length != 0) {
            const auto* diagnostic = state->config.diagnostic_replacement_for(ordinary_original);
            if (diagnostic && base.diagnostic_enabled.load(std::memory_order_relaxed)) {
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
                    diagnostic_config = diagnostic;
                }
            }
        }

        bool map_font{}, italic_emphasis{};
        {
            std::lock_guard lock{state->fonts_mutex};
            map_font = state->map_fonts.contains(self);
            italic_emphasis = !map_font && state->emphasis_italic_fonts.contains(self);
        }
        if (!diagnostic_active && !map_font && observed_scale > 0)
            pixels = base.pixel_pages(point_size * observed_scale, state->objects);
        FontHookState::State::Pages* pages = &base;
        if (pixels) pages = pixels.get();
        std::optional<uint16_t> page;
        std::shared_ptr<RunMeta> selected;
        const auto options = typography_options(state->config);
        if (diagnostic_active) {
            const auto& diagnostic = *diagnostic_config;
            std::vector<uint16_t> probe;
            if (!diagnostic.phrase.empty()) {
                probe.reserve(diagnostic.phrase.size());
                for (const auto codepoint : diagnostic.phrase) {
                    probe.push_back(static_cast<uint16_t>(codepoint));
                }
            } else {
                probe.reserve(static_cast<size_t>(diagnostic.distinct_count) * diagnostic.repetitions);
                for (std::uint32_t repetition = 0; repetition < diagnostic.repetitions; ++repetition) {
                    for (std::uint32_t offset = 0; offset < diagnostic.distinct_count; ++offset) {
                        probe.push_back(static_cast<uint16_t>(diagnostic.codepoint + offset));
                    }
                }
            }
            selected = std::make_shared<RunMeta>();
            page = resolve_dynamic_run(base, probe, *selected, options, point_size, kerning);
            if (!page) {
                log_diagnostic_failure("plan_failed");
                state->disable_diagnostic(ordinary_original);
                return delegate();
            }
            std::lock_guard lock{state->diagnostic_mutex};
            state->diagnostic_observation = DiagnosticObservation{
                static_cast<std::uint16_t>(diagnostic_codepoint),
                selected->plan.positions.front().glyph_index,
                static_cast<std::uint32_t>(selected->plan.positions.size()),
                diagnostic_distinct_count};
        } else {
            if (!use_external) return delegate();
            // Glyph positions remain valid for the lifetime of their atlas.
            if (recent.instance != state->instance || recent.resource != pages || recent.font != self ||
                recent.identity_revision != revision || (pixels && recent.pixel_pages.lock() != pixels) ||
                !recent.meta || recent.meta->point_size != point_size || recent.meta->kerning != kerning ||
                recent.characters.size() != input.size() ||
                std::memcmp(recent.characters.data(), input.data(), input.size_bytes()) != 0) {
                recent.meta.reset();
                auto prepared = std::make_shared<RunMeta>();
                prepared->map_font = map_font;
                auto resolved = resolve_dynamic_run(*pages, input, *prepared, options, point_size, kerning,
                                                    italic_emphasis);
                if (!resolved && pixels) {
                    // Some DirectWrite implementations expose Factory2 but reject the requested rendering mode.
                    pixels.reset();
                    pages = &base;
                    resolved = resolve_dynamic_run(base, input, *prepared, options, point_size, kerning,
                                                   italic_emphasis);
                }
                if (resolved) {
                    recent.characters.assign(input.begin(), input.end());
                    recent.page = *resolved;
                    recent.resource = pages;
                    recent.pixel_pages = pixels;
                    recent.instance = state->instance;
                    recent.meta = std::move(prepared);
                }
            }
            if (recent.meta) {
                recent.font_data = font_data;
                recent.font = self;
                recent.observed_scale = observed_scale;
                recent.identity_revision = revision;
                page = recent.page;
                selected = recent.meta;
            }
        }
        auto& resource = *pages;
        if (!page) {
            const char* reason = "dynamic_run_unavailable";
            if (state->logger) {
                for (uint32_t index = 0; index < length; ++index) {
                    const uint32_t codepoint = characters[index];
                    if (codepoint >= 0xD800 && codepoint <= 0xDFFF) {
                        observed_failure_codepoint = codepoint;
                        reason = "route_surrogate";
                        break;
                    }
                    if (classify_break(static_cast<char16_t>(codepoint)) == BreakToken::both) {
                        if (resource.western->glyph_for(u' ')) continue;
                        observed_failure_codepoint = u' ';
                        reason = "route_missing_glyph";
                        break;
                    }
                    if (!resource.atlas->resolve(codepoint)) {
                        observed_failure_codepoint = codepoint;
                        reason = "route_missing_glyph";
                        break;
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

        const char* proxy_failure{};
        const auto proxy = dynamic_page_proxy(*state, resource, *page, diagnostic_config, diagnostic_codepoint);
        if (!proxy) {
            const auto* reason = "dynamic_proxy_failed";
            log_diagnostic_failure(reason);
            log_ordinary_failure(reason);
            if (diagnostic_active) state->disable_diagnostic(ordinary_original);
            return delegate();
        }

        if (!diagnostic_active && selected->proxy != proxy) {
            selected->proxy = proxy;
            selected->proxy_state = state->proxies->find(proxy).get();
        }
        const auto autoreleased = construct_run(*state, proxy, *selected, diagnostic_active, proxy_failure);
        if (!autoreleased) {
            log_diagnostic_failure(proxy_failure);
            log_ordinary_failure(proxy_failure);
            if (diagnostic_active) state->disable_diagnostic(ordinary_original);
            return delegate();
        }
        if (!diagnostic_active && state->lines.split) {
            track_run(state->lines, autoreleased, {selected, 0, selected->plan.positions.size()});
        }
        if (diagnostic_active && diagnostic_config) {
            const auto& plan = selected->plan;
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
            state->disable_diagnostic(ordinary_original);
        }
        log_ordinary_failure("exception");
        return delegate();
    }
}

}

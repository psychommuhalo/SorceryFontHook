#include "sfh/font_hooks.h"
#include "sfh/dpi_window_hook.h"
#include "sfh/runtime_util.h"
#include "sfh/font_shader.h"

#include <cfloat>
#include <cstring>
#include <limits>

namespace sfh {

#ifdef SFH_STATIC
thread_local ULONGLONG motion_test_time{};
#endif

namespace {
using RunMeta = FontHookState::State::RunMeta;
using RunSlice = FontHookState::State::RunSlice;
using LineHooks = FontHookState::State::LineHooks;

struct Transform { float a, b, c, d, tx, ty; };
struct Color { float rgba[4]; };
constexpr char render_encoding[] =
    "v48@0:4{CGAffineTransform=ffffff}8(_GLKVector4={?=ffff}{?=ffff}{?=ffff}[4f])32";
constexpr char label_render_encoding[] = "v36@0:4{CGAffineTransform=ffffff}8f32";
constexpr char subrun_encoding[] = "@20@0:4@8i12i16";

bool rotated(Transform bounds) noexcept {
    return std::abs(bounds.b) >= 1e-4f || std::abs(bounds.c) >= 1e-4f;
}

float measured_scale(Transform bounds, float half_height, bool rotation) noexcept {
    const float scale = std::abs(bounds.d) * half_height;
    return !rotation && std::isfinite(scale) ? scale : 0.f;
}

struct LabelRenderScope {
    float scale{};
    float snap_x{}, snap_y{};
    bool allow_relayout{};
    bool had_relayout{}, mismatch{};
};

thread_local LabelRenderScope* active_label{};
thread_local std::optional<float> layout_scale;

using FontDataInitFn = ObjcId (*)(ObjcId, Selector, ObjcId, ObjcId);
using DeallocFn = void (*)(ObjcId, Selector);
using RunFn = ObjcId (*)(ObjcId, Selector, const uint16_t*, uint32_t, float);
using TextureFn = ObjcId (*)(ObjcId, Selector);
using PointSizeFn = float (*)(ObjcId, Selector);
using FactoryFn = ObjcId (*)(ObjcId, Selector, ObjcId, float);

HookStateSlot<FontHookState::State> hook_state;
LocaleDeallocHook font_data_cleanup, run_cleanup;
HookSlot retired_layout;
HookSlot retired_init, retired_run, retired_split, retired_subrun_init, retired_finish, retired_render, retired_label_render;
HookSlot retired_shader, retired_font_factory, retired_marker_style, retired_markup_italic;
std::mutex hook_install_mutex;
constinit thread_local bool run_hook_active{};
thread_local bool marker_font_active{};

void marker_style_hook(ObjcId self, Selector command) noexcept {
    const auto state = hook_state.acquire();
    auto call = state ? std::optional{state->gate->enter()} : std::nullopt;
    const auto original = state ? state->marker_style_original.wait() : retired_marker_style.load();
    if (!original) return;
    try {
        std::optional<ReentrancyGuard> marker_scope;
        if (call && call->extension_enabled() &&
            (!state->locale_state || state->locale_state->mode() != LocaleMode::en))
            marker_scope.emplace(marker_font_active);
        typed_imp<DeallocFn>(original)(self, command);
    } catch (...) {}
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
    auto name = detail::objc_ivar(state.api, font, state.font_name_ivar);
    const auto* utf8 = state.objects.utf8_string(name);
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

        const auto* name = state->objects.utf8_string(detail::objc_ivar(state->api, italic_font, state->font_name_ivar));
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
    if (!state.proxies.attach_page(proxy, resource.western, resource.atlas->header(), missing->glyph,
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
            DynamicFontAtlas::page_size == shader_encoding::kPixelPlaneStart) {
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
        auto& slot = lines.slot(run);
        if (!slot.run || slot.run == run) {
            if (!slot.run && !lines.runs.empty()) lines.runs.erase(run);
            slot = {run, data, std::move(slice)};
        } else {
            lines.runs.insert_or_assign(run, LineHooks::Slot{run, data, std::move(slice)});
        }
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
    std::lock_guard lock(lines.mutex);
    const auto& slot = lines.slot(run);
    const auto data = field<void*>(run, lines.data);
    if (slot.run == run && slot.data == data) return slot.slice;
    const auto it = lines.runs.find(run);
    return it != lines.runs.end() && it->second.data == data ? it->second.slice : RunSlice{};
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

float main_scale(const FontHookState::State& state) noexcept {
    const float scale = state.has_screen_scale ? state.dpi.ui_px_per_pt()
                                              : state.measured_px_per_pt.load(std::memory_order_relaxed);
    return scale > 0 ? scale : DynamicFontAtlas::display_scale();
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
    if (!call || !call->extension_enabled()) return render(self, command, bounds, alpha);
    const auto vp = DynamicFontAtlas::viewport_info();
    if (!vp.main_framebuffer || vp.height <= 0) return render(self, command, bounds, alpha);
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

void render_hook(ObjcId self, Selector command, Transform bounds, Color color) noexcept {
    const auto state = hook_state.acquire();
    auto call = state ? std::optional{state->gate->enter()} : std::nullopt;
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
                if (!state->has_screen_scale && motion.allow_relayout && scale >= .5f && scale <= 6.f &&
                    scale != state->measured_px_per_pt.load(std::memory_order_relaxed))
                    state->measured_px_per_pt.store(scale, std::memory_order_relaxed);
                const float expected = slice.meta->pixel_scale;
                const float error = std::abs(scale - expected);
                if (active_label) {
                    active_label->mismatch |= expected > 0
                        ? rotation || error > .03f * expected
                        : FontHookState::State::pixel_em(slice.meta->point_size * scale);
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
            if (lcd) color.rgba[3] += aligned && blend.enable(color.rgba)
                ? shader_encoding::kLcdAlphaOffset : shader_encoding::kGrayAlphaOffset;
        } catch (...) {}
    }
    render(self, command, bounds, color);
}

void clear_label(ObjcId self) noexcept {
    const auto state = hook_state.acquire();
    auto call = state ? std::optional{state->gate->enter()} : std::nullopt;
    if (state) {
        auto& lines = state->lines;
        std::lock_guard lock(lines.mutex);
        const auto it = std::ranges::find(lines.motion, self, &LineHooks::MotionState::key);
        if (it != lines.motion.end()) *it = {};
        lines.pending_layouts.erase(self);
    }
}

void run_dealloc_hook(ObjcId self, Selector command) noexcept {
    const auto state = hook_state.acquire();
    auto call = state ? std::optional{state->gate->enter()} : std::nullopt;
    if (state && state->lines.split && uses_dynamic_proxy(*state, self)) {
        auto& lines = state->lines;
        std::lock_guard lock(lines.mutex);
        const auto motion = std::ranges::find(lines.motion, self, &LineHooks::MotionState::key);
        if (motion != lines.motion.end()) *motion = {};
        auto& slot = lines.slot(self);
        if (slot.run == self) slot = {};
        else lines.runs.erase(self);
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
            line->plan.positions[i + 1].glyph.texture_x / DynamicFontAtlas::page_size == shader_encoding::kPixelPlaneStart) {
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
        const auto forced_break = [&](size_t index) {
            return meta.plan.tokens[index] == static_cast<uint8_t>(BreakToken::both);
        };
        const bool plain = width == 0 || state->config.typography_mode() == TypographyMode::off;
        if (plain || forced_break(line.end - 1) || forced_break(line.end) || forced_break(tail.begin)) {
            line.wrapped = plain;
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

void prepare_lines(FontHookState::State& state, RuntimeBridge& bridge, const auto& method) {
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
    const auto cls = state.run_class;
    const auto view = api.objc_getClass("AP_View");
    const auto draw = bridge.selector("renderWithBoundsToGL:alpha:");
    const auto render = method(cls, bridge.selector("renderWithBoundsToGL:color:"), render_encoding);
    if (!render && state.config.typography_mode() == TypographyMode::off) return;
    const auto split = method(cls, bridge.selector("splitAtWidth:leaving:"), "@16@0:4f8^@12");
    if (!split) return;
    if (!method(cls, bridge.selector("dealloc"), "v8@0:4")) return;
    if (!bind(cls, "_runData", "^@", lines.data) || !bind(cls, "_start", "Ii", lines.start) ||
        !bind(cls, "_end", "Ii", lines.end) || !bind(cls, "_origin", "{", lines.origin)) return;
    std::ptrdiff_t field_offset{};
    if (bind(cls, "_fontData", "@", field_offset)) lines.font_data = field_offset;
    if (bind(cls, "_positions", "^", field_offset)) lines.positions = field_offset;
    if (bind(cls, "_image", "@", field_offset)) lines.image_offset = field_offset;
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
        if (state.has_screen_scale && method(view, transform, "{CGAffineTransform=ffffff}8@0:4") &&
            method(view, parent, "@8@0:4")) {
            lines.transform = transform;
            lines.parent = parent;
        }
        const auto label_render = method(label, draw, label_render_encoding);
        if (label_render && label_render != method(view, draw, label_render_encoding) &&
            api.method_getImplementation(label_render)) {
            lines.label_render = label_render;
            if (method(label, bridge.selector("dealloc"), "v8@0:4")) lines.label_class = label;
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

FontHookState::FontHookState(const RuntimeApi& api, SharedDeallocHub& dealloc, const DpiWindowHookState& dpi,
                             const Config& config, ProxyRegistry& proxies, ObjcClass proxy_class, Logger* logger,
                             const LocaleState* locale_state) noexcept {
    try {
        state_ = std::make_shared<State>(api, dealloc, dpi, config, proxies, proxy_class, logger, locale_state);
    } catch (...) {}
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
        const auto mapping = state_->config.mapping_for(original_name);
        if (state_->prepared || state_->retired || !mapping) return false;
        return state_->dynamic_resources.try_emplace(mapping,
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
        const auto mapping = state_->config.mapping_for(original_name);
        if (state_->prepared || state_->retired || !mapping) return false;
        return state_->dynamic_resources.try_emplace(mapping,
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

        auto& state = *state_;
        const auto method = [&](ObjcClass cls, Selector selector, std::string_view expected) -> ObjcMethod {
            const auto found = cls && selector ? api.class_getInstanceMethod(cls, selector) : nullptr;
            return found && encoding_equals(api.method_getTypeEncoding(found), expected) ? found : nullptr;
        };
        const auto meta = [&](ObjcClass cls) {
            return cls ? api.object_getClass(reinterpret_cast<ObjcId>(cls)) : nullptr;
        };
        const auto font = api.objc_getClass("UIFont");
        const auto string = api.objc_getClass("NSString");
        state.font_data_class = api.objc_getClass("AP_Font_Data");
        state.run_class = api.objc_getClass("AP_Font_Run");
        if (!font || !state.font_data_class || !state.run_class) return false;
        state.font_data_ivar = api.class_getInstanceVariable(font, "_fontData");
        state.font_name_ivar = api.class_getInstanceVariable(font, "_fontName");
        state.run_alloc_selector = bridge.selector("alloc");
        state.point_size_selector = bridge.selector("pointSize");
        state.init_method = method(state.font_data_class, bridge.selector("initWithName:data:"), "@16@0:4@8@12");
        state.run_method = method(font, bridge.selector("runForChars:size:kerning:"), "@20@0:4^S8I12f16");
        const auto release = bridge.selector("release");
        if (!state.init_method || !state.run_method || !state.font_data_ivar ||
            !method(state.font_data_class, bridge.selector("dealloc"), "v8@0:4") ||
            !method(state.font_data_class, bridge.selector("texture"), "@8@0:4") ||
            !method(font, state.point_size_selector, "f8@0:4") ||
            !method(state.run_class, bridge.selector("initWithData:pointSize:kerning:glyphs:length:"),
                    "@28@0:4@8f12f16*20I24") ||
            !method(meta(string), bridge.selector("stringWithUTF8String:"), "@12@0:4r*8") ||
            !method(meta(api.objc_getClass("NSData")), bridge.selector("dataWithBytes:length:"), "@16@0:4r^v8I12") ||
            !method(meta(state.run_class), state.run_alloc_selector, "@8@0:4") ||
            !method(meta(state.proxy_class), state.run_alloc_selector, "@8@0:4") ||
            !method(state.run_class, bridge.selector("autorelease"), "@8@0:4") ||
            !method(state.run_class, release, "Vv8@0:4") || !method(state.proxy_class, release, "Vv8@0:4") ||
            !method(string, bridge.selector("UTF8String"), "r*8@0:4")) return false;
        state.run_alloc = api.objc_msg_lookup(reinterpret_cast<ObjcId>(state.run_class), state.run_alloc_selector);
        if (!state.run_alloc) return false;

        const auto style = state.config.body_italic_style();
        if (const auto markup = api.objc_getClass("INKMarkupFontSet")) {
            const auto getter = [&](const char* name) -> Selector {
                const auto selector = bridge.selector(name);
                return method(markup, selector, "@8@0:4") ? selector : nullptr;
            };
            state.markup_bold_selector = getter("bold");
            if (style == BodyItalicStyle::bold_italic) state.markup_bold_italic_selector = getter("boldItalic");
            if (style == BodyItalicStyle::italic || state.markup_bold_selector || state.markup_bold_italic_selector)
                state.markup_italic_method = method(markup, bridge.selector("italic"), "@8@0:4");
        }
        if (!state.dynamic_resources.empty()) {
            const auto texture = api.objc_getClass("AP_GLTexture");
            const auto init = bridge.selector("initWithName:target:");
            const auto name = bridge.selector("name");
            const auto size = bridge.selector("fixWidth:height:");
            state.page_proxy_init_selector = bridge.selector("init");
            const auto object_init = method(api.objc_getClass("NSObject"), state.page_proxy_init_selector, "@8@0:4");
            const auto shader = method(api.objc_getClass("AP_GLProgram"),
                bridge.selector("initWithVertex:fragment:mask:"), "@20@0:4r*8r*12i16");
            if (shader && object_init && method(texture, init, "@16@0:4@8I12") &&
                method(texture, name, "I8@0:4") && method(texture, size, "v16@0:4i8i12")) {
                state.texture_methods = {texture, init, name, size};
                state.page_proxy_init = api.method_getImplementation(object_init);
                if (state.page_proxy_init) state.shader_method = shader;
            }
        }
        state.has_screen_scale = state.dpi.has_screen_scale();
        if (state.page_proxy_init && api.ivar_getTypeEncoding && api.ivar_getOffset && api.class_getInstanceSize)
            prepare_lines(state, bridge, method);
        const bool marker_scope = state.config.map_label_scale() != 1.0f || state.lines.render;
        if (marker_scope || state.config.font_scale() != 1.0f) {
            const auto selector = bridge.selector("fontWithName:size:");
            const auto factory = method(meta(font), selector, "@16@0:4@8f12");
            if (factory && api.method_getImplementation(factory)) {
                if (marker_scope) {
                    const auto restyle = method(api.objc_getClass("MapMarkerView"),
                                                bridge.selector("restyleIfNeeded"), "v8@0:4");
                    if (restyle && api.method_getImplementation(restyle)) state.marker_style_method = restyle;
                }
                if (state.marker_style_method || state.config.font_scale() != 1.0f) {
                    state.font_factory_method = factory;
                    state.font_factory_receiver = reinterpret_cast<ObjcId>(font);
                    state.font_factory_selector = selector;
                }
            }
        }
        state.gate = &gate;
        gate.disable();

        if (!hook_state.install(state_)) return false;
        if (state.locale_state && !state.locale_state->register_refresh_listener(
                state_.get(), [](void* context, LocaleMode) noexcept {
                    static_cast<State*>(context)->identity_revision.fetch_add(1, std::memory_order_release);
                }, RefreshPhase::render_cache)) {
            hook_state.clear(state_.get());
            return false;
        }
        state.prepared = true;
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
        if (lines.label_class && !state_->dealloc.stage_label(state_->api, transaction, clear_label))
            return fail("label_dealloc");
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
        state_->dealloc.remove_label(clear_label);
        hook_state.clear(state_.get());
    } catch (...) {
    }
}

bool FontHookState::mapping_enabled(std::string_view original_name) const noexcept {
    if (!state_) return false;
    try {
        std::lock_guard lock{hook_install_mutex};
        const auto found = state_->dynamic_resources.find(state_->config.mapping_for(original_name));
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
    ObjcId result{};
    try {
        result = typed_imp<FontDataInitFn>(original)(self, command, name, data);
    } catch (...) {
        return nullptr;
    }
    if (result && call && call->extension_enabled()) {
        const auto* utf8 = state->objects.utf8_string(name);
        if (!utf8 || !*utf8 || !state->identities.record(result, utf8)) state->identities.erase(result);
        state->identity_revision.fetch_add(1, std::memory_order_release);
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
    ObjcId font_data{};
    ObjcClass data_class{};
    std::string unmapped;
    const FontMapping* mapping{};
    float point_size{};
    uint32_t missing{};
    const auto fail = [&](const char* reason) noexcept {
        if (state->logger && std::ranges::any_of(input, [](uint16_t c) { return c > 0x7F; })) {
            state->logger->write(LogSeverity::warning,
                "font run original=%s replacement=%s outcome=delegate reason=%s "
                "length=%lu first=U+%04X font_data=%p font_data_class=%p point_size=%.3f failure=U+%04X",
                mapping ? mapping->original_name.c_str() : unmapped.c_str(),
                mapping ? mapping->replacement_name.c_str() : "", reason, static_cast<unsigned long>(length),
                unsigned(input.front()), font_data, data_class, double(point_size), unsigned(missing));
        }
        return delegate();
    };
    if (run_hook_active) return fail("reentrant_delegate");
    ReentrancyGuard guard{run_hook_active};
    try {
        if (!self) return fail("invalid_hook_input");
        font_data = state->api.object_getIvar(self, state->font_data_ivar);
        if (!font_data) return fail("font_data_missing");
        data_class = state->api.object_getClass(font_data);
        if (data_class != state->font_data_class) return fail("font_data_class_mismatch");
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
            if (!run) return fail(failure);
            if (state->lines.split)
                track_run(state->lines, run, {recent.meta, 0, recent.meta->plan.positions.size()});
            std::rotate(recent_runs.begin(), entry, entry + 1);
            return run;
        }
        bool named{};
        {
            const auto identity = state->identities.read(font_data);
            named = !identity.name.empty();
            mapping = state->config.mapping_for(identity.name);
            if (!mapping && state->logger) unmapped = identity.name;
        }
        if (!named) {
            const auto name = detail::objc_ivar(state->api, self, state->font_name_ivar);
            if (const auto recovered = state->objects.utf8_string(name)) {
                const auto found = state->config.mapping_for(recovered);
                if (found && state->identities.record(font_data, recovered)) {
                    mapping = found;
                    if (state->logger) state->logger->write(LogSeverity::info,
                        "font identity original=%s outcome=recovered font_data=%p", recovered, font_data);
                }
            }
        }
        if (!mapping) return fail(named ? "mapping_missing" : "identity_missing");
        if (length > 16383) return fail("run_too_long");
        point_size = font_point_size(*state, self) * font_scale;
        if (!std::isfinite(point_size) || point_size <= 0.f || !std::isfinite(kerning))
            return fail("point_size_lookup_failed");
        const auto found = state->dynamic_resources.find(mapping);
        if (found == state->dynamic_resources.end()) return fail("resource_missing");
        auto& resources = found->second;
        if (!state->page_proxy_init) return fail("dynamic_proxy_unavailable");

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
        if (!pages) return fail("atlas_unavailable");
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
            if (!state->logger) return delegate();
            if (plan_error == PlanError::surrogate) return fail("route_surrogate");
            if (plan_error == PlanError::missing_glyph) missing = u' ';
            else {
                for (const auto& position : selected->plan.positions) {
                    if (position.glyph_index != synthetic_glyph_index && !resource.atlas->resolve(position.codepoint)) {
                        missing = position.codepoint;
                        break;
                    }
                }
            }
            if (!missing) return fail("dynamic_run_unavailable");
            bool first;
            {
                std::lock_guard lock{state->missing_glyph_mutex};
                first = state->missing_glyph_warnings[mapping->replacement_name].insert(missing).second;
            }
            return first ? fail("route_missing_glyph") : delegate();
        }

        const auto proxy = dynamic_page_proxy(*state, resource, *page);
        if (!proxy) return fail("dynamic_proxy_failed");
        selected->proxy = proxy;
        selected->proxy_state = state->proxies.find(proxy).get();

        const char* failure{};
        const auto run = construct_run(*state, proxy, *selected, failure);
        if (!run) return fail(failure);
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
        return fail("exception");
    }
}

}

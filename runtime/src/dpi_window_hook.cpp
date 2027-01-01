#include "sfh/dpi_window_hook.h"
#include "sfh/config.h"
#include "sfh/runtime_util.h"
#include <cfloat>
#include <cmath>
#include <mutex>
#include <utility>

namespace sfh {
#ifdef SFH_STATIC
thread_local unsigned test_window_dpi{};
#endif

struct DpiWindowHookState::State {
    RuntimeApi api;
    bool high_dpi;
    const LocaleState* locale_state;
    HookGate* gate{};
    bool staged{};
    std::atomic<float> scale{};
    ObjcId screen_class{};
    Selector main_screen{}, screen_scale{};
    ObjcMethod screen_bounds{}, update{}, touch{}, hover{}, wheel{};
    OriginalImpSlot screen_original, update_original, touch_original, hover_original, wheel_original;
    std::atomic<float> input_scale{1.f};
    ObjcClass repeating_class{};
    ObjcMethod view_render{}, image_view_render{}, image_render{};
    OriginalImpSlot view_original, image_view_original, image_original;
    ObjcIvar background{}, superview{}, tile_image{};
    Selector flight_bounds{};
};

namespace {
using WindowState = DpiWindowHookState::State;
HookStateSlot<WindowState> hook_state;
std::mutex install_mutex;
HookSlot retired_view, retired_image_view, retired_image;
HookSlot retired_screen, retired_update, retired_touch, retired_hover, retired_wheel;
struct Point { float x, y; };
struct ViewBounds { Point origin, size; };
struct Transform { float a, b, c, d, tx, ty; };
constexpr char label_render_encoding[] = "v36@0:4{CGAffineTransform=ffffff}8f32";
constexpr char image_render_encoding[] = "v44@0:4{CGSize=ff}8{CGAffineTransform=ffffff}16f40";
constexpr char screen_encoding[] = "v44@0:4{CGRect={CGPoint=ff}{CGSize=ff}}8{CGRect={CGPoint=ff}{CGSize=ff}}24f40";
constexpr char touch_encoding[] = "v16@0:4{CGPoint=ff}8";
constexpr char hover_encoding[] = "v20@0:4{CGPoint=ff}8@16";
constexpr char wheel_encoding[] = "i24@0:4f8f12{CGPoint=ff}16";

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
    const auto set = typed_imp<Set>(state ? state->screen_original.wait() : retired_screen.load());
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
        state->input_scale.store(ratio, std::memory_order_relaxed);
        scale = target;
    }
    set(self, command, bounds, frame, scale);
}

void read_screen_scale(WindowState& state) noexcept {
    const auto lookup = state.api.objc_msg_lookup;
    using MainScreen = ObjcId (*)(ObjcId, Selector);
    using Scale = float (*)(ObjcId, Selector);
    const auto main = typed_imp<MainScreen>(lookup(state.screen_class, state.main_screen));
    const auto screen = main ? main(state.screen_class, state.main_screen) : nullptr;
    if (!screen) return;
    const auto get = typed_imp<Scale>(lookup(screen, state.screen_scale));
    const float scale = get ? get(screen, state.screen_scale) : 0.f;
    if (scale > 0 && std::isfinite(scale)) state.scale.store(scale, std::memory_order_relaxed);
}

int window_update_hook(ObjcId self, Selector command) noexcept {
    const auto state = hook_state.acquire();
    auto call = state ? std::optional{state->gate->enter()} : std::nullopt;
    using Update = int (*)(ObjcId, Selector);
    const auto update = typed_imp<Update>(state ? state->update_original.wait() : retired_update.load());
    if (!update) return 0;
    static thread_local bool updating{};
    if (!call || !call->extension_enabled() || updating) return update(self, command);
    ReentrancyGuard guard{updating};
    if (state->screen_class) read_screen_scale(*state);
    // Refresh before the frame owns any runs. A listener may reenter update.
    if (state->locale_state) state->locale_state->poll_refresh_on_main_thread();
    return update(self, command);
}

Point logical_point(const WindowState& state, Point point) noexcept {
    const float ratio = state.input_scale.load(std::memory_order_relaxed);
    return {point.x * ratio, point.y * ratio};
}

void touch_hook(ObjcId self, Selector command, Point point) noexcept {
    const auto state = hook_state.acquire();
    auto call = state ? std::optional{state->gate->enter()} : std::nullopt;
    using Touch = void (*)(ObjcId, Selector, Point);
    const auto touch = typed_imp<Touch>(state ? state->touch_original.wait() : retired_touch.load());
    if (call && call->extension_enabled()) point = logical_point(*state, point);
    if (touch) touch(self, command, point);
}

void hover_hook(ObjcId self, Selector command, Point point, ObjcId event) noexcept {
    const auto state = hook_state.acquire();
    auto call = state ? std::optional{state->gate->enter()} : std::nullopt;
    using Hover = void (*)(ObjcId, Selector, Point, ObjcId);
    const auto hover = typed_imp<Hover>(state ? state->hover_original.wait() : retired_hover.load());
    if (call && call->extension_enabled() && (event || point.x != -100.f || point.y != -100.f))
        point = logical_point(*state, point);
    if (hover) hover(self, command, point, event);
}

int wheel_hook(ObjcId self, Selector command, float x, float y, Point point) noexcept {
    const auto state = hook_state.acquire();
    auto call = state ? std::optional{state->gate->enter()} : std::nullopt;
    using Wheel = int (*)(ObjcId, Selector, float, float, Point);
    const auto wheel = typed_imp<Wheel>(state ? state->wheel_original.wait() : retired_wheel.load());
    if (call && call->extension_enabled()) point = logical_point(*state, point);
    return wheel ? wheel(self, command, x, y, point) : 0;
}

struct TileScope { ObjcId image; Point extent; bool repeating; };
thread_local TileScope tile_scope{};

template<bool image_view>
void background_hook(ObjcId self, Selector command, Transform transform, float alpha) noexcept {
    const auto state = hook_state.acquire();
    auto call = state ? std::optional{state->gate->enter()} : std::nullopt;
    using Draw = void (*)(ObjcId, Selector, Transform, float);
    const auto draw = typed_imp<Draw>(state ? (image_view ? state->image_view_original.wait()
                                                        : state->view_original.wait())
                                          : (image_view ? retired_image_view.load() : retired_view.load()));
    if (!draw) return;
    TileScope tile{};
    if (call && call->extension_enabled()) {
        if constexpr (image_view) {
            const auto parent = detail::objc_ivar(state->api, self, state->superview);
            if (parent && state->api.object_getClass(parent) == state->repeating_class)
                tile = {detail::objc_ivar(state->api, parent, state->tile_image), {}, true};
        } else if (const auto image = detail::objc_ivar(state->api, self, state->background)) {
            using Bounds = ViewBounds (*)(ObjcId, Selector);
            if (auto bounds = typed_imp<Bounds>(state->api.objc_msg_lookup(self, state->flight_bounds)))
                tile = {image, bounds(self, state->flight_bounds).size, false};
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
    const auto draw = typed_imp<Draw>(state ? state->image_original.wait() : retired_image.load());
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
}

DpiWindowHookState::DpiWindowHookState(const RuntimeApi& api, const Config& config,
                                       const LocaleState* locale_state) noexcept {
    try {
        state_ = std::make_shared<State>(api, config.high_dpi(), locale_state);
    } catch (...) {}
}

DpiWindowHookState::~DpiWindowHookState() noexcept { retire_after_rollback(); }

bool DpiWindowHookState::has_screen_scale() const noexcept { return state_->screen_class != nullptr; }

float DpiWindowHookState::ui_px_per_pt() const noexcept {
    const float scale = state_->scale.load(std::memory_order_relaxed);
    if (scale > 0 || !state_->screen_class) return scale;
    read_screen_scale(*state_);
    return state_->scale.load(std::memory_order_relaxed);
}

bool DpiWindowHookState::prepare(RuntimeBridge& bridge, HookGate& gate) noexcept {
    std::lock_guard lock{install_mutex};
    if (!state_ || state_->gate) return false;
    auto& state = *state_;
    const auto& api = state.api;
    const auto method = [&](ObjcClass cls, Selector selector, const char* expected) -> ObjcMethod {
        const auto found = cls && selector ? api.class_getInstanceMethod(cls, selector) : nullptr;
        return found && encoding_equals(api.method_getTypeEncoding(found), expected) ? found : nullptr;
    };
    const auto window = api.objc_getClass("AP_Window");
    state.update = method(window, bridge.selector("update"), "i8@0:4");
    const auto screen = api.objc_getClass("UIScreen");
    const auto main = bridge.selector("mainScreen");
    const auto scale = bridge.selector("scale");
    const auto getter = bridge.class_method("UIScreen", main);
    if (getter && encoding_equals(api.method_getTypeEncoding(getter), "@8@0:4") &&
        method(screen, scale, "f8@0:4")) {
        state.screen_class = reinterpret_cast<ObjcId>(screen);
        state.main_screen = main;
        state.screen_scale = scale;
    }
    if (state.high_dpi && state.update && state.screen_class) {
        const auto touch = method(api.objc_getClass("Real_UITouch"), bridge.selector("setLocation:"), touch_encoding);
        const auto hover = method(window, bridge.selector("mouseMoved:withEvent:"), hover_encoding);
        const auto wheel = method(api.objc_getClass("MapView"),
                                  bridge.selector("handleMouseWheelX:Y:mousePos:"), wheel_encoding);
        const auto bounds = method(screen, bridge.selector("setBounds:applicationFrame:scale:"), screen_encoding);
        if (touch && hover && wheel && bounds) {
            state.touch = touch;
            state.hover = hover;
            state.wheel = wheel;
            state.screen_bounds = bounds;
        }
    }
    const auto view = api.objc_getClass("AP_View");
    const auto draw = bridge.selector("renderWithBoundsToGL:alpha:");
    const auto image_render = method(api.objc_getClass("AP_Image"),
        bridge.selector("renderGLWithSize:transform:alpha:"), image_render_encoding);
    if (view && image_render && api.method_getImplementation(image_render)) {
        state.flight_bounds = bridge.selector("inFlightBounds");
        state.background = detail::objc_ivar(api, view, "_backgroundImage");
        const auto view_draw = method(view, draw, label_render_encoding);
        if (state.background && method(view, state.flight_bounds, "{CGRect={CGPoint=ff}{CGSize=ff}}8@0:4"))
            state.view_render = view_draw;
        state.repeating_class = api.objc_getClass("RepeatingBackgroundView");
        state.superview = detail::objc_ivar(api, view, "_superview");
        state.tile_image = detail::objc_ivar(api, state.repeating_class, "_image");
        if (state.superview && state.tile_image) {
            const auto image_view = method(api.objc_getClass("AP_ImageView"), draw, label_render_encoding);
            if (image_view != view_draw) state.image_view_render = image_view;
        }
        if (state.view_render || state.image_view_render) state.image_render = image_render;
    }
    state.gate = &gate;
    gate.disable();
    return hook_state.install(state_);
}

bool DpiWindowHookState::stage(HookTransaction& transaction) noexcept {
    std::lock_guard lock{install_mutex};
    if (!state_ || !hook_state.holds(state_.get()) || state_->staged) return false;
    state_->staged = true;
    auto& state = *state_;
    const auto stage = [&](ObjcMethod method, std::string_view encoding, Imp replacement,
                           OriginalImpSlot& original, HookSlot& retired) {
        const auto previous = state.api.method_getImplementation(method);
        if (previous && previous != replacement) retired.store(previous);
        const auto displaced = transaction.stage(method, encoding, replacement, original);
        if (displaced && displaced != replacement) retired.store(displaced);
        return displaced != nullptr;
    };
    if (state.update && !stage(state.update, "i8@0:4", callback_imp(&window_update_hook),
                               state.update_original, retired_update)) return false;
    if (state.screen_bounds) {
        if (!stage(state.touch, touch_encoding, callback_imp(&touch_hook), state.touch_original, retired_touch) ||
            !stage(state.hover, hover_encoding, callback_imp(&hover_hook), state.hover_original, retired_hover) ||
            !stage(state.wheel, wheel_encoding, callback_imp(&wheel_hook), state.wheel_original, retired_wheel) ||
            !stage(state.screen_bounds, screen_encoding, callback_imp(&screen_bounds_hook),
                   state.screen_original, retired_screen)) return false;
    }
    if (state.view_render && !stage(state.view_render, label_render_encoding, callback_imp(&background_hook<false>),
            state.view_original, retired_view)) return false;
    if (state.image_view_render && !stage(state.image_view_render, label_render_encoding, callback_imp(&background_hook<true>),
            state.image_view_original, retired_image_view)) return false;
    if (state.image_render && !stage(state.image_render, image_render_encoding, callback_imp(&tile_hook),
            state.image_original, retired_image)) return false;
    return true;
}

void DpiWindowHookState::retire_after_rollback() noexcept {
    std::lock_guard lock{install_mutex};
    if (!state_ || !hook_state.holds(state_.get())) return;
    state_->gate->disable();
    hook_state.clear(state_.get());
}
}

#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace sfh::launcher {

struct Vec2 {
    float x{};
    float y{};
};

// Canonical 2-page open spellbook geometry matching finalized prototype v8 (1365 x 1024).
inline constexpr float kBookW = 1365.0f;
inline constexpr float kBookH = 1024.0f;
inline constexpr float kPageW = 683.0f;
inline constexpr float kPageH = 1024.0f;
inline constexpr float kSpineX = 682.5f;
inline constexpr float kLeafX0 = kSpineX;
inline constexpr float kLeafX1 = kBookW * 0.9714f;
inline constexpr float kLeafY0 = kBookH * 0.0137f;
inline constexpr float kLeafY1 = kBookH * 0.9878f;
inline constexpr float kLeafW = kLeafX1 - kLeafX0;
inline constexpr float kLeafH = kLeafY1 - kLeafY0;
inline constexpr float kPi = 3.14159265358979323846f;

// Sutherland-Hodgman half-plane clip against (P - M) . N * side >= 0.
inline std::vector<Vec2> ClipPolyHalfPlane(const std::vector<Vec2>& poly,
                                           float mx, float my, float nx, float ny, float side) {
    std::vector<Vec2> out;
    if (poly.empty()) return out;
    out.reserve(poly.size() + 2);
    const std::size_t n = poly.size();
    for (std::size_t i = 0; i < n; ++i) {
        const Vec2 A = poly[i];
        const Vec2 B = poly[(i + 1) % n];
        const float da = ((A.x - mx) * nx + (A.y - my) * ny) * side;
        const float db = ((B.x - mx) * nx + (B.y - my) * ny) * side;
        if (da >= 0.0f && db >= 0.0f) {
            out.push_back(B);
        } else if (da >= 0.0f && db < 0.0f) {
            const float t = da / (da - db);
            out.push_back({A.x + (B.x - A.x) * t, A.y + (B.y - A.y) * t});
        } else if (da < 0.0f && db >= 0.0f) {
            const float t = da / (da - db);
            out.push_back({A.x + (B.x - A.x) * t, A.y + (B.y - A.y) * t});
            out.push_back(B);
        }
    }
    return out;
}

inline Vec2 ConstrainCurlToSpine(float ax, float ay) noexcept {
    float dx = ax - kSpineX;
    float dy = ay - kLeafY1;
    float d = std::hypot(dx, dy);
    if (d > kLeafW - 1.0f && d > 1e-4f) {
        ax = kSpineX + (dx / d) * (kLeafW - 1.0f);
        ay = kLeafY1 + (dy / d) * (kLeafW - 1.0f);
    }
    const float diag = std::hypot(kLeafW, kLeafH) - 1.0f;
    dx = ax - kSpineX;
    dy = ay - kLeafY0;
    d = std::hypot(dx, dy);
    if (d > diag && d > 1e-4f) {
        ax = kSpineX + (dx / d) * diag;
        ay = kLeafY0 + (dy / d) * diag;
    }
    ay = std::clamp(ay, kLeafY0 + kLeafH * 0.25f, kLeafY1 - 1.0f);
    return {ax, ay};
}

inline Vec2 CurlArcPointForT(float t) noexcept {
    const float c = std::clamp(t, 0.0f, 1.0f);
    const float ax = kSpineX + kLeafW * std::cos(kPi * c);
    const float s = std::max(0.0f, std::sin(kPi * c));
    const float ay = kLeafY1 - kLeafH * 0.155f * std::pow(s, 0.78f);
    return ConstrainCurlToSpine(ax, ay);
}

inline Vec2 ReflectPointAcrossFold(Vec2 p, float mx, float my, float nx, float ny) noexcept {
    const float d = (p.x - mx) * nx + (p.y - my) * ny;
    return {p.x - 2.0f * d * nx, p.y - 2.0f * d * ny};
}

struct CurlGeometry {
    bool flat_front{};
    float mx{};
    float my{};
    float nx{};
    float ny{};
    float arch_lift{};
    std::vector<Vec2> front_poly;
    std::vector<Vec2> peeled_poly;
    std::vector<Vec2> back_poly;
};

inline CurlGeometry ComputeCurlGeometry(float ax, float ay) {
    CurlGeometry g;
    const float vx = kLeafX1 - ax;
    const float vy = kLeafY1 - ay;
    const float dist = std::hypot(vx, vy);
    if (dist < 2.0f) {
        g.flat_front = true;
        return g;
    }
    g.mx = (kLeafX1 + ax) * 0.5f;
    g.my = (kLeafY1 + ay) * 0.5f;
    g.nx = vx / dist;
    g.ny = vy / dist;
    const float prog = std::clamp((kLeafX1 - ax) / (kLeafW * 2.0f), 0.0f, 1.0f);
    g.arch_lift = std::sin(prog * kPi);

    const std::vector<Vec2> page_poly = {
        {kLeafX0, kLeafY0}, {kLeafX1, kLeafY0}, {kLeafX1, kLeafY1}, {kLeafX0, kLeafY1}
    };
    g.front_poly = ClipPolyHalfPlane(page_poly, g.mx, g.my, g.nx, g.ny, -1.0f);
    g.peeled_poly = ClipPolyHalfPlane(page_poly, g.mx, g.my, g.nx, g.ny, 1.0f);
    g.back_poly.reserve(g.peeled_poly.size());
    for (const Vec2& p : g.peeled_poly) {
        g.back_poly.push_back(ReflectPointAcrossFold(p, g.mx, g.my, g.nx, g.ny));
    }
    return g;
}

struct CurlController {
    bool active{};
    int pair{};          // 0 = spread 0 <-> 1; 1 = spread 1 <-> 2
    bool dragging{};
    bool drag_moved{};
    bool drag_from_right{};
    bool hover_peel{};
    float ax{kLeafX1};
    float ay{kLeafY1};
    float target_ax{kLeafX1};
    float target_ay{kLeafY1};

    bool animating{};
    float from_t{};
    float to_t{};
    int chain_to{-1};
    double anim_start_ms_f{};
    double last_tick_ms_f{-1.0};
    float anim_duration_ms{580.0f};

    static constexpr std::uint64_t kRifflePageMs = 135;
    bool riffle_active{};
    int riffle_from{};
    int riffle_to{};
    int riffle_step{};   // Zero-based sheet index; equals riffle_total on settle.
    int riffle_total{};
    bool riffle_forward{};

    void StartRiffle(int from, int to, int total, bool forward, std::uint64_t now_ms) noexcept {
        StartRiffleFine(from, to, total, forward, static_cast<double>(now_ms));
    }

    void StartRiffleFine(int from, int to, int total, bool forward, double now_ms) noexcept {
        riffle_active = true;
        riffle_from = from;
        riffle_to = to;
        riffle_step = 0;
        riffle_total = std::clamp(total, 2, 8);
        riffle_forward = forward;
        active = animating = true;
        hover_peel = dragging = false;
        chain_to = -1;
        pair = forward ? std::clamp(from, 0, 1) : std::clamp(from, 1, 2) - 1;
        from_t = forward ? 0.0f : 1.0f;
        to_t = forward ? 1.0f : 0.0f;
        anim_start_ms_f = now_ms;
        last_tick_ms_f = -1.0;
        anim_duration_ms = static_cast<float>(kRifflePageMs);
        const Vec2 pt = CurlArcPointForT(from_t);
        ax = pt.x;
        ay = pt.y;
    }

    void StartFlip(int current_spread, int target_spread, std::uint64_t now_ms) noexcept {
        StartFlipFine(current_spread, target_spread, static_cast<double>(now_ms));
    }

    void StartFlipFine(int current_spread, int target_spread, double now_ms) noexcept {
        if (riffle_active) active = animating = false;
        riffle_active = riffle_forward = false;
        riffle_from = riffle_to = riffle_step = riffle_total = 0;
        target_spread = std::clamp(target_spread, 0, 2);
        if (!active && current_spread == target_spread) return;
        hover_peel = false;
        dragging = false;

        int step_pair = 0;
        float ft = 0.0f;
        float tt = 1.0f;
        int chain = -1;
        if (active) {
            step_pair = pair;
            const float cos_val = std::clamp((ax - kSpineX) / kLeafW, -1.0f, 1.0f);
            ft = std::clamp(std::acos(cos_val) / kPi, 0.0f, 1.0f);
            tt = (target_spread > step_pair) ? 1.0f : 0.0f;
            if (target_spread != step_pair && target_spread != step_pair + 1) chain = target_spread;
        } else {
            const int dir = (target_spread > current_spread) ? 1 : -1;
            step_pair = (dir > 0) ? current_spread : (current_spread - 1);
            ft = (dir > 0) ? 0.0f : 1.0f;
            tt = (dir > 0) ? 1.0f : 0.0f;
            if (std::abs(target_spread - current_spread) > 1) chain = target_spread;
            pair = step_pair;
            const Vec2 pt = CurlArcPointForT(ft);
            ax = pt.x;
            ay = pt.y;
            active = true;
        }
        animating = true;
        from_t = ft;
        to_t = tt;
        chain_to = chain;
        anim_start_ms_f = now_ms;
        last_tick_ms_f = -1.0;
        anim_duration_ms = std::max(240.0f, 580.0f * std::abs(tt - ft));
    }

    // Advance one frame. Returns true if still running animation/curl; updates current_spread on settle.
    bool Tick(std::uint64_t now_ms, bool reduced_motion, int& current_spread) noexcept {
        return TickFine(static_cast<double>(now_ms), reduced_motion, current_spread);
    }

    bool TickFine(double now_ms, bool reduced_motion, int& current_spread) noexcept {
        if (!active) {
            last_tick_ms_f = -1.0;
            return false;
        }
        if (riffle_active) {
            const double elapsed = std::max(0.0, now_ms - anim_start_ms_f);
            const double page = elapsed / kRifflePageMs;
            const bool settled = reduced_motion || page >= riffle_total;
            riffle_step = settled ? riffle_total : static_cast<int>(page);
            const double u = settled ? 1.0 : page - riffle_step;
            const double progress = 0.55 * u + 0.45 * (0.5 - 0.5 * std::cos(kPi * u));
            const Vec2 pt = CurlArcPointForT(static_cast<float>(from_t + (to_t - from_t) * progress));
            ax = pt.x;
            ay = pt.y;
            if (settled) {
                current_spread = riffle_to;
                riffle_active = active = animating = false;
            }
            return !settled;
        }
        if (animating) {
            const double elapsed = std::max(0.0, now_ms - anim_start_ms_f);
            const double dt = reduced_motion ? 1.0 : std::clamp(elapsed / anim_duration_ms, 0.0, 1.0);
            const double e = (dt < 0.5)
                ? (4.0 * dt * dt * dt)
                : (1.0 - std::pow(-2.0 * dt + 2.0, 3.0) * 0.5);
            const Vec2 pt = CurlArcPointForT(static_cast<float>(from_t + (to_t - from_t) * e));
            ax = pt.x;
            ay = pt.y;
            if (dt >= 1.0) {
                const int next_chain = chain_to;
                current_spread = (to_t >= 0.5f) ? (pair + 1) : pair;
                animating = false;
                active = false;
                chain_to = -1;
                if (next_chain >= 0 && next_chain != current_spread) {
                    StartFlipFine(current_spread, next_chain, now_ms);
                    return true;
                }
                return false;
            }
            return true;
        }

        const double dt_ms = last_tick_ms_f < 0.0 ? 16.0 : std::clamp(now_ms - last_tick_ms_f, 1.0, 50.0);
        last_tick_ms_f = now_ms;
        const float lerp = reduced_motion ? 1.0f : static_cast<float>(1.0 - std::exp(-dt_ms / 48.0));
        ax += (target_ax - ax) * lerp;
        ay += (target_ay - ay) * lerp;
        if (!dragging && !hover_peel && std::hypot(ax - target_ax, ay - target_ay) < 1.2f) {
            active = false;
            last_tick_ms_f = -1.0;
            return false;
        }
        if (hover_peel && !dragging && std::hypot(ax - target_ax, ay - target_ay) < 0.15f) {
            ax = target_ax;
            ay = target_ay;
            last_tick_ms_f = -1.0;
        }
        return true;
    }

    [[nodiscard]] bool NeedsContinuousAnimation() const noexcept {
        return active && (animating || riffle_active || dragging ||
                          std::hypot(ax - target_ax, ay - target_ay) >= 0.15f);
    }
};

}  // namespace sfh::launcher

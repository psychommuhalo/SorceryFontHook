#include "sfh/msdf_generator.h"
#include "outline_bold.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <d2d1.h>
#include <dwrite.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstring>
#include <limits>
#include <type_traits>
#include <utility>

#if defined(_M_IX86) || defined(_M_X64) || defined(__i386__) || defined(__x86_64__)
#define SFH_MSDF_X86 1
#include <immintrin.h>
#if defined(_MSC_VER)
#include <intrin.h>
#define SFH_MSDF_AVX2 __declspec(noinline)
#else
#define SFH_MSDF_AVX2 __attribute__((target("avx2"), noinline))
#endif
#endif

// Coloring, perpendicular-distance selection and protected interpolation correction
// adapted from https://github.com/Chlumsky/msdfgen (core), under the MIT license.
//
// Copyright (c) 2014 - 2026 Viktor Chlumsky
//
// Permission is hereby granted, free of charge, to any person obtaining a copy
// of this software and associated documentation files (the "Software"), to deal
// in the Software without restriction, including without limitation the rights
// to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
// copies of the Software, and to permit persons to whom the Software is
// furnished to do so, subject to the following conditions:
//
// The above copyright notice and this permission notice shall be included in all
// copies or substantial portions of the Software.
//
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
// IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
// FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
// AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
// LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
// OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
// SOFTWARE.

namespace sfh {
namespace {

constexpr float infinity = std::numeric_limits<float>::infinity();
constexpr int tile_side = 8;

using outline::Point;
using outline::Contour;

float dot(Point a, Point b) noexcept { return a.x*b.x+a.y*b.y; }
float cross(Point a, Point b) noexcept { return a.x*b.y-a.y*b.x; }
Point unit(Point p) noexcept {
    const float length = std::sqrt(dot(p, p));
    return length > 0 ? p*(1.0f/length) : Point{};
}

struct Bounds {
    float left{infinity}, top{infinity}, right{-infinity}, bottom{-infinity};
    void add(Point p) noexcept {
        left = std::min(left, p.x);
        top = std::min(top, p.y);
        right = std::max(right, p.x);
        bottom = std::max(bottom, p.y);
    }
};

struct Edge {
    Point p0, p1, p2;
    Point a, b; // p(t) = p0 + b*t + a*t*t
    Point start_dir, end_dir, start_domain, end_domain;
    Bounds bounds;
    float cubic_a{}, cubic_b{}, derivative_min_delta{}, b_length2{};
    float inverse_length2{};
    uint8_t color{7};
    bool line{};

    Point at(float t) const noexcept { return p0+(b+a*t)*t; }
    void prepare() noexcept {
        b = line ? p2-p0 : (p1-p0)*2;
        a = line ? Point{} : p0-p1*2+p2;
        start_dir = unit(dot(b, b) > 0 ? b : p2-p0);
        const Point end = b+a*2;
        end_dir = line ? start_dir : unit(dot(end, end) > 0 ? end : p2-p0);
        inverse_length2 = line ? 1.0f/dot(b, b) : 0;
        cubic_a = 2*dot(a, a);
        cubic_b = 3*dot(a, b);
        b_length2 = dot(b, b);
        derivative_min_delta = std::min(0.0f, 3*cubic_a+2*cubic_b);
        if (cubic_a > 0) {
            const float vertex = -cubic_b/(3*cubic_a);
            if (vertex > 0 && vertex < 1)
                derivative_min_delta = -cubic_b*cubic_b/(3*cubic_a);
        }
        bounds = {};
        bounds.add(p0);
        bounds.add(p2);
        if (a.x != 0) {
            const float t = -b.x/(2*a.x);
            if (t > 0 && t < 1) bounds.add(at(t));
        }
        if (a.y != 0) {
            const float t = -b.y/(2*a.y);
            if (t > 0 && t < 1) bounds.add(at(t));
        }
    }
};

struct Texel { std::array<float, 4> d{}; };

struct TileRange { int x0{}, y0{}, x1{}, y1{}; };

struct Scratch {
    std::vector<Edge> edges;
    std::vector<Contour> contours;
    std::vector<size_t> corners;
    std::vector<int> crossings;
    std::vector<size_t> offsets, cursors, candidates;
    std::vector<TileRange> ranges;
    std::vector<uint8_t> inside, stencil, order, correction;
    std::vector<Texel> texels;

    void trim() noexcept {
        constexpr size_t retained_bytes_per_buffer = 256 * 1024;
        const auto trim_buffer = [](auto& buffer) {
            using Buffer = std::remove_reference_t<decltype(buffer)>;
            if (buffer.capacity() > retained_bytes_per_buffer / sizeof(typename Buffer::value_type))
                Buffer{}.swap(buffer);
        };
        trim_buffer(edges);
        trim_buffer(contours);
        trim_buffer(corners);
        trim_buffer(crossings);
        trim_buffer(offsets);
        trim_buffer(cursors);
        trim_buffer(candidates);
        trim_buffer(ranges);
        trim_buffer(inside);
        trim_buffer(stencil);
        trim_buffer(order);
        trim_buffer(correction);
        trim_buffer(texels);
    }
};

class OutlineSink final : public IDWriteGeometrySink {
public:
    OutlineSink(Scratch& scratch, bool italic, bool quadratic) noexcept
        : scratch_(scratch), shear_(italic ? -0.20f : 0), quadratic_(quadratic) {}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** out) noexcept override {
        if (!out) return E_POINTER;
        *out = nullptr;
        if (id != __uuidof(IUnknown) && id != __uuidof(IDWriteGeometrySink)) return E_NOINTERFACE;
        *out = static_cast<IDWriteGeometrySink*>(this);
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() noexcept override { return ++references_; }
    ULONG STDMETHODCALLTYPE Release() noexcept override { return --references_; }
    void STDMETHODCALLTYPE SetFillMode(D2D1_FILL_MODE mode) noexcept override { fill_mode = mode; }
    void STDMETHODCALLTYPE SetSegmentFlags(D2D1_PATH_SEGMENT) noexcept override {}
    void STDMETHODCALLTYPE BeginFigure(D2D1_POINT_2F p, D2D1_FIGURE_BEGIN kind) noexcept override {
        if (open_) status = E_FAIL;
        open_ = true;
        filled_ = kind == D2D1_FIGURE_BEGIN_FILLED;
        first_ = current_ = transform(p);
        begin_ = scratch_.edges.size();
    }
    void STDMETHODCALLTYPE AddLines(const D2D1_POINT_2F* points, UINT count) noexcept override {
        if (!open_) status = E_FAIL;
        if (FAILED(status)) return;
        try {
            for (UINT i = 0; i < count; ++i) {
                const Point end = transform(points[i]);
                add(current_, (current_+end)*0.5f, end, true);
                current_ = end;
            }
        } catch (...) { status = E_OUTOFMEMORY; }
    }
    void STDMETHODCALLTYPE AddBeziers(const D2D1_BEZIER_SEGMENT* segments, UINT count) noexcept override {
        if (!open_) status = E_FAIL;
        if (FAILED(status)) return;
        try {
            for (UINT i = 0; i < count; ++i) {
                const Point c1 = transform(segments[i].point1);
                const Point c2 = transform(segments[i].point2);
                const Point end = transform(segments[i].point3);
                cubic(current_, c1, c2, end, 0);
                current_ = end;
            }
        } catch (...) { status = E_OUTOFMEMORY; }
    }
    void STDMETHODCALLTYPE EndFigure(D2D1_FIGURE_END) noexcept override {
        if (!open_) status = E_FAIL;
        open_ = false;
        if (FAILED(status)) return;
        try {
            if (filled_) {
                add(current_, (current_+first_)*0.5f, first_, true);
                if (scratch_.edges.size() > begin_)
                    scratch_.contours.push_back({begin_, scratch_.edges.size()});
            }
        } catch (...) { status = E_OUTOFMEMORY; }
    }
    HRESULT STDMETHODCALLTYPE Close() noexcept override {
        if (open_) status = E_FAIL;
        return status;
    }

    HRESULT status{S_OK};
    D2D1_FILL_MODE fill_mode{D2D1_FILL_MODE_WINDING};

private:
    Point transform(D2D1_POINT_2F p) noexcept {
        const Point result{p.x+shear_*p.y, p.y};
        if (!std::isfinite(result.x) || !std::isfinite(result.y)) status = E_INVALIDARG;
        return result;
    }
    void add(Point p0, Point p1, Point p2, bool line) {
        if (!filled_ || FAILED(status)) return;
        if (p0.x == p1.x && p0.y == p1.y && p0.x == p2.x && p0.y == p2.y) return;
        auto& edge = scratch_.edges.emplace_back();
        edge.p0 = p0;
        edge.p1 = p1;
        edge.p2 = p2;
        edge.line = line;
        edge.prepare();
    }
    void cubic(Point p0, Point c1, Point c2, Point p3, int depth) {
        if (FAILED(status)) return;
        // DWrite degree-elevates TrueType quadratics. Invert that elevation,
        // averaging the two control-point reconstructions to cancel float rounding.
        const Point control = ((c1*3-p0)+(c2*3-p3))*0.25f;
        const Point third = p3-c2*3+c1*3-p0;
        // The maximum deviation is |third|*sqrt(3)/36. Reserve 0.001px for
        // float rounding in the subdivision and control-point reconstruction.
        if (quadratic_ || dot(third, third) < 0.034992f) {
            add(p0, control, p3, false);
            return;
        }
        if (depth == 24) { status = E_FAIL; return; }
        const Point a = (p0+c1)*0.5f, b = (c1+c2)*0.5f, c = (c2+p3)*0.5f;
        const Point d = (a+b)*0.5f, e = (b+c)*0.5f, middle = (d+e)*0.5f;
        cubic(p0, a, d, middle, depth+1);
        cubic(middle, e, c, p3, depth+1);
    }

    Scratch& scratch_;
    float shear_{};
    bool quadratic_{}, open_{}, filled_{};
    ULONG references_{1};
    size_t begin_{};
    Point first_, current_;
};

void embolden_edges(Scratch& scratch, float em, float ratio, float advance, bool italic) {
    // Store each shared endpoint once. Lines have no control point, and
    // quadratics keep their original degree throughout the expansion.
    std::vector<Point> points;
    std::vector<Contour> contours;
    points.reserve(2*scratch.edges.size());
    contours.reserve(scratch.contours.size());
    for (const auto& contour : scratch.contours) {
        const auto begin = points.size();
        for (size_t i = contour.begin; i < contour.end; ++i) {
            const auto& edge = scratch.edges[i];
            points.push_back(edge.p0);
            if (!edge.line) points.push_back(edge.p1);
        }
        contours.push_back({begin, points.size()});
    }
    outline::embolden(points, contours, em, ratio, advance);
    if (italic) {
        for (auto& p : points) p.x -= .20f*p.y;
    }
    for (size_t i = 0; i < contours.size(); ++i) {
        const auto& contour = scratch.contours[i];
        size_t index = contours[i].begin;
        for (size_t j = contour.begin; j < contour.end; ++j) {
            auto& edge = scratch.edges[j];
            edge.p0 = points[index++];
            if (!edge.line) edge.p1 = points[index++];
            edge.p2 = points[index == contours[i].end ? contours[i].begin : index];
            if (edge.line) edge.p1 = (edge.p0+edge.p2)*.5f;
            edge.prepare();
        }
    }
}

std::pair<Edge, Edge> split_edge(const Edge& edge, float t) noexcept {
    const Point a = edge.p0+(edge.p1-edge.p0)*t;
    const Point b = edge.p1+(edge.p2-edge.p1)*t;
    const Point middle = a+(b-a)*t;
    Edge first = edge, second = edge;
    first.p1 = a;
    first.p2 = middle;
    second.p0 = middle;
    second.p1 = b;
    first.prepare();
    second.prepare();
    return {first, second};
}

void color_edges(Scratch& scratch) {
    auto& edges = scratch.edges;
    constexpr std::array<uint8_t, 3> colors{6, 5, 3};
    for (size_t ci = 0; ci < scratch.contours.size(); ++ci) {
        auto& contour = scratch.contours[ci];
        auto& corners = scratch.corners;
        corners.clear();
        Point previous = edges[contour.end-1].end_dir;
        for (size_t i = contour.begin; i < contour.end; ++i) {
            const Point current = edges[i].start_dir;
            if (dot(previous, current) <= 0 || std::abs(cross(previous, current)) > 0.141120008f)
                corners.push_back(i-contour.begin);
            previous = edges[i].end_dir;
        }
        if (corners.empty()) continue;
        // A one-corner contour needs three color spans even for a single curve.
        if (corners.size() == 1 && contour.end-contour.begin < 3) {
            const size_t count = contour.end-contour.begin;
            std::array<Edge, 6> parts{};
            for (size_t i = 0; i < count; ++i) {
                const auto first = split_edge(edges[contour.begin+i], 1.0f/3);
                const auto rest = split_edge(first.second, 0.5f);
                parts[3*i] = first.first;
                parts[3*i+1] = rest.first;
                parts[3*i+2] = rest.second;
            }
            const size_t added = 2*count;
            edges.insert(edges.begin()+static_cast<ptrdiff_t>(contour.end), added, Edge{});
            std::copy_n(parts.begin(), 3*count, edges.begin()+static_cast<ptrdiff_t>(contour.begin));
            contour.end += added;
            for (size_t i = ci+1; i < scratch.contours.size(); ++i) {
                scratch.contours[i].begin += added;
                scratch.contours[i].end += added;
            }
            corners[0] *= 3;
        }
        const size_t count = contour.end-contour.begin;
        const size_t start = corners[0];
        size_t span = 0;
        for (size_t i = 0; i < count; ++i) {
            const size_t index = (start+i)%count;
            if (corners.size() == 1) {
                const size_t third = (3*i+1)/count;
                edges[contour.begin+index].color = third == 1 ? 7 : colors[third == 0 ? 0 : 1];
            } else {
                if (span+1 < corners.size() && index == corners[span+1]) ++span;
                size_t color = span%2;
                if (span+1 == corners.size() && color == 0) color = 2;
                edges[contour.begin+index].color = colors[color];
            }
        }
    }
    for (const auto& contour : scratch.contours) {
        for (size_t i = contour.begin; i < contour.end; ++i) {
            const auto& previous = edges[i == contour.begin ? contour.end-1 : i-1];
            const auto& next = edges[i+1 == contour.end ? contour.begin : i+1];
            edges[i].start_domain = unit(previous.end_dir+edges[i].start_dir);
            edges[i].end_domain = unit(edges[i].end_dir+next.start_dir)*-1;
        }
    }
}

// Double coefficients avoid cancellation when a quadratic is nearly a line.
int quadratic_roots(double a, double b, double c, double* roots) noexcept {
    if (a == 0) {
        if (b == 0) return 0;
        roots[0] = -c/b;
        return 1;
    }
    const double discriminant = b*b-4*a*c;
    if (discriminant < 0) return 0;
    const double q = -0.5*(b+std::copysign(std::sqrt(discriminant), b));
    if (q == 0) { roots[0] = -b/(2*a); return 1; }
    roots[0] = q/a;
    roots[1] = c/q;
    return discriminant == 0 ? 1 : 2;
}

// Intersect central cuts with the unhinted curves. Narrow spans measure stems,
// while crossings along the length of a stroke are excluded by the upper bound.
struct StemSamples {
    std::array<float, 128> widths{};
    size_t count{};

    void sample(const std::vector<Edge>& edges, float cut, bool vertical_cut) noexcept {
        std::array<float, 32> hits{};
        size_t used = 0;
        for (const auto& edge : edges) {
            const auto& box = edge.bounds;
            const float low = vertical_cut ? box.left : box.top;
            const float high = vertical_cut ? box.right : box.bottom;
            if (cut < low || cut >= high) continue;
            const float a = vertical_cut ? edge.a.x : edge.a.y;
            const float b = vertical_cut ? edge.b.x : edge.b.y;
            const float c = (vertical_cut ? edge.p0.x : edge.p0.y)-cut;
            double roots[2];
            const int n = quadratic_roots(a, b, c, roots);
            for (int k = 0; k < n; ++k) {
                const float t = static_cast<float>(roots[k]);
                if (t < 0 || t > 1) continue;
                if (used == hits.size()) return;
                const Point p = edge.at(t);
                hits[used++] = vertical_cut ? p.y : p.x;
            }
        }
        if (used%2) return;
        std::sort(hits.begin(), hits.begin()+used);
        for (size_t i = 1; i < used && count < widths.size(); i += 2) {
            const float thickness = (hits[i]-hits[i-1])/probe_em;
            if (thickness > .007f && thickness < .18f) widths[count++] = thickness;
        }
    }

    float middle() noexcept {
        std::sort(widths.begin(), widths.begin()+count);
        return .5f*(widths[(count-1)/2]+widths[count/2]);
    }

    static constexpr float probe_em = 1024.f;
};

float polynomial(float a, float b, float c, float d, float t) noexcept {
    return ((a*t+b)*t+c)*t+d;
}

float increasing_root(float a, float b, float c, float d, float low, float high,
                      float f_low, float f_high) noexcept {
    if (f_low == 0) return low;
    if (f_high == 0) return high;
    float t = low-f_low*(high-low)/(f_high-f_low);
    for (int i = 0; i < 32; ++i) {
        const float value = polynomial(a, b, c, d, t);
        if (value == 0) break;
        const float derivative = (3*a*t+2*b)*t+c;
        const float step = value/derivative;
        if (std::abs(step) <= 1e-7f) return std::clamp(t-step, low, high);
        if (value < 0) low = t;
        else high = t;
        float next = t-step;
        if (!(next > low && next < high)) next = 0.5f*(low+high);
        if (next == t) break;
        t = next;
    }
    return t;
}

int distance_roots(const Edge& edge, float c, float d, float* roots) noexcept {
    // The squared-distance derivative is cubic with a nonnegative leading term.
    // Only its increasing intervals can contain minima. The middle (decreasing)
    // interval contains a maximum and can be skipped, retaining all true minima.
    const float a = edge.cubic_a, b = edge.cubic_b;
    const float f1 = a+b+c+d;
    if (a == 0) {
        if (c <= 0) return 0;
        const float t = -d/c;
        if (t <= 0 || t >= 1) return 0;
        roots[0] = t;
        return 1;
    }
    if (c+edge.derivative_min_delta > 0) {
        if (d >= 0 || f1 <= 0) return 0;
        roots[0] = increasing_root(a, b, c, d, 0, 1, d, f1);
        return 1;
    }
    const float discriminant = b*b-3*a*c;
    if (discriminant <= 0) {
        if (d >= 0 || f1 <= 0) return 0;
        roots[0] = increasing_root(a, b, c, d, 0, 1, d, f1);
        return 1;
    }
    const float q = -b-std::copysign(std::sqrt(discriminant), b);
    float first = q/(3*a), last = q != 0 ? c/q : 0;
    if (first > last) std::swap(first, last);
    first = std::clamp(first, 0.0f, 1.0f);
    last = std::clamp(last, 0.0f, 1.0f);
    int count = 0;
    const float f_first = polynomial(a, b, c, d, first);
    if (first > 0 && d <= 0 && f_first >= 0)
        roots[count++] = increasing_root(a, b, c, d, 0, first, d, f_first);
    const float f_last = polynomial(a, b, c, d, last);
    if (last < 1 && f_last <= 0 && f1 >= 0)
        roots[count++] = increasing_root(a, b, c, d, last, 1, f_last, f1);
    return count;
}

struct Distance {
    float squared{}, signed_value{}, alignment{}, perpendicular{};
};

Distance edge_distance(const Edge& edge, Point p, float limit) noexcept {
    const Point ap = p-edge.p0, bp = p-edge.p2;
    float best_t = 0;
    float best = dot(ap, ap);
    const float end = dot(bp, bp);
    if (end < best) { best = end; best_t = 1; }
    if (edge.line) {
        best_t = std::clamp(dot(ap, edge.b)*edge.inverse_length2, 0.0f, 1.0f);
        const Point delta = ap-edge.b*best_t;
        best = dot(delta, delta);
    } else {
        float roots[2];
        const float c = edge.b_length2-2*dot(ap, edge.a);
        const float d = -dot(ap, edge.b);
        const int count = distance_roots(edge, c, d, roots);
        for (int i = 0; i < count; ++i) {
            if (roots[i] > 0 && roots[i] < 1) {
                const float t = roots[i];
                const Point delta = p-edge.at(t);
                const float squared = dot(delta, delta);
                if (squared <= best) { best = squared; best_t = t; }
            }
        }
    }
    if (best > limit) return {best, 0, 0, 0};
    const Point tangent = best_t == 0 ? edge.start_dir :
        best_t == 1 ? edge.end_dir : edge.b+edge.a*(2*best_t);
    const Point delta = p-edge.at(best_t);
    const float distance = std::sqrt(best);
    const float signed_value = std::copysign(distance, cross(tangent, delta));
    float perpendicular = signed_value, alignment = 0;
    if (best_t == 0 && dot(ap, edge.start_dir) < 0) {
        perpendicular = cross(edge.start_dir, ap);
        alignment = std::abs(dot(ap, edge.start_dir));
    } else if (best_t == 1 && dot(bp, edge.end_dir) > 0) {
        perpendicular = cross(edge.end_dir, bp);
        alignment = std::abs(dot(bp, edge.end_dir));
    }
    return {best, signed_value, alignment, perpendicular};
}

struct Channel {
    float squared, alignment, signed_value, nearest_perpendicular;
    float negative, positive;
    void add_true(const Distance& d) noexcept {
        if (d.squared < squared || (d.squared == squared && d.alignment < alignment)) {
            squared = d.squared;
            alignment = d.alignment;
            signed_value = d.signed_value;
            nearest_perpendicular = d.perpendicular;
        }
    }
    void add_perpendicular(float value) noexcept {
        if (value <= 0) negative = std::max(negative, value);
        if (value >= 0) positive = std::min(positive, value);
    }
    float distance() const noexcept {
        const float selected = signed_value < 0 ? negative : positive;
        return std::abs(nearest_perpendicular) < std::abs(selected) ? nearest_perpendicular : selected;
    }
};

struct Pixel {
    std::array<Channel, 3> channels;
    float alpha_squared;
};

void add_distance(Pixel& pixel, const Edge& edge, Point p, float orientation,
                  const Distance* precomputed = nullptr) noexcept {
    const Point ap = p-edge.p0, bp = p-edge.p2;
    const bool before = dot(ap, edge.start_domain) > 0 && dot(ap, edge.start_dir) < 0;
    const bool after = dot(bp, edge.end_domain) > 0 && dot(bp, edge.end_dir) > 0;
    const float start = cross(edge.start_dir, ap)*orientation;
    const float end = cross(edge.end_dir, bp)*orientation;
    float limit = pixel.alpha_squared;
    for (size_t c = 0; c < 3; ++c) {
        if ((edge.color & (1u << c)) == 0) continue;
        auto& channel = pixel.channels[c];
        if (before) channel.add_perpendicular(start);
        if (after) channel.add_perpendicular(end);
        limit = std::max(limit, channel.squared);
    }
    // Once closer edges have won all affected channels, only endpoint extension
    // distances above can matter. Skip the polynomial and square root entirely.
    const float dx = std::max({edge.bounds.left-p.x, 0.0f, p.x-edge.bounds.right});
    const float dy = std::max({edge.bounds.top-p.y, 0.0f, p.y-edge.bounds.bottom});
    if (dx*dx+dy*dy > limit) return;
    Distance d = precomputed ? *precomputed : edge_distance(edge, p, limit);
    if (d.squared > limit) return;
    pixel.alpha_squared = std::min(pixel.alpha_squared, d.squared);
    d.signed_value *= orientation;
    d.perpendicular *= orientation;
    for (size_t c = 0; c < 3; ++c)
        if ((edge.color & (1u << c)) != 0) pixel.channels[c].add_true(d);
}

void fill_winding(Scratch& scratch, int width, int first_row, int last_row,
                  int left, int top, bool alternate) noexcept {
    // Quantize each intersection to the first sample on or after it. Summing
    // coincident deltas avoids sorting and preserves both fill rules.
    const auto first_sample = [](float position, int origin, int count) {
        const auto offset = static_cast<double>(position)-origin-0.5;
        const int sample = static_cast<int>(std::clamp(offset, 0.0, static_cast<double>(count)));
        return sample + (sample < count && sample < offset);
    };
    for (const auto& edge : scratch.edges) {
        if (edge.bounds.bottom <= top+first_row+0.5f || edge.bounds.top > top+last_row-0.5f) continue;
        if (edge.bounds.top == edge.bounds.bottom) continue;
        const float extremum = edge.a.y != 0 ? -edge.b.y/(2*edge.a.y) : 0;
        const std::array<float, 3> stops{0, extremum > 0 && extremum < 1 ? extremum : 1, 1};
        for (size_t j = 0; j < 2; ++j) {
            const float t0 = stops[j], t1 = stops[j+1];
            if (t0 == t1) break;
            const float y0 = edge.at(t0).y, y1 = edge.at(t1).y;
            if (y0 == y1) continue;
            const int first = std::max(first_row, first_sample(std::min(y0, y1), top, last_row));
            const int last = first_sample(std::max(y0, y1), top, last_row);
            for (int y = first; y < last; ++y) {
                const float py = static_cast<float>(top+y)+0.5f;
                double roots[2];
                const int count = quadratic_roots(edge.a.y, edge.b.y,
                    static_cast<double>(edge.p0.y)-py, roots);
                for (int r = 0; r < count; ++r) {
                    if (roots[r] < t0-1e-7 || roots[r] > t1+1e-7) continue;
                    const float t = std::clamp(static_cast<float>(roots[r]), t0, t1);
                    const int x = first_sample(edge.at(t).x, left, width);
                    if (x < width) scratch.crossings[static_cast<size_t>(y)*width+x] += y1 > y0 ? 1 : -1;
                    break;
                }
            }
        }
    }
    for (int y = first_row; y < last_row; ++y) {
        const auto* crossings = scratch.crossings.data()+static_cast<size_t>(y)*width;
        int winding = 0;
        auto* row = scratch.inside.data()+static_cast<size_t>(y)*width;
        for (int x = 0; x < width; ++x) {
            winding += crossings[x];
            row[x] = static_cast<uint8_t>(alternate ? (winding%2 != 0) : winding != 0);
        }
    }
}

using BoundsMask = unsigned (*)(const Edge&, float, float, float, const float*);

#if !SFH_MSDF_X86
unsigned bounds_scalar(const Edge& edge, float x, float y, float radius2, const float* limits) noexcept {
    const auto& b = edge.bounds;
    const float dy = std::max({b.top-y, 0.0f, y-b.bottom});
    unsigned mask = 0;
    for (unsigned i = 0; i < 8; ++i) {
        const float px = x+static_cast<float>(i);
        const float dx = std::max({b.left-px, 0.0f, px-b.right});
        const float squared = dx*dx+dy*dy;
        if (squared > radius2) continue;
        const Point ap{px-edge.p0.x, y-edge.p0.y}, bp{px-edge.p2.x, y-edge.p2.y};
        const bool before = dot(ap, edge.start_domain) > 0 && dot(ap, edge.start_dir) < 0;
        const bool after = dot(bp, edge.end_domain) > 0 && dot(bp, edge.end_dir) > 0;
        if (squared <= limits[i] || before || after) mask |= 1u << i;
    }
    return mask;
}

#else
// SIMD rejects lanes against their current channel radii while independently
// retaining endpoint-domain candidates needed to preserve sharp corners.
__m128 bounds_sse4(const Edge& edge, __m128 px, float y, float radius2, __m128 limits) noexcept {
    const auto& b = edge.bounds;
    const float dy = std::max({b.top-y, 0.0f, y-b.bottom});
    const __m128 left = _mm_set1_ps(b.left), right = _mm_set1_ps(b.right);
    const __m128 zero = _mm_setzero_ps();
    const __m128 dx = _mm_max_ps(zero, _mm_max_ps(_mm_sub_ps(left, px), _mm_sub_ps(px, right)));
    const __m128 squared = _mm_add_ps(_mm_mul_ps(dx, dx), _mm_set1_ps(dy*dy));
    const __m128 apx = _mm_sub_ps(px, _mm_set1_ps(edge.p0.x));
    const __m128 bpx = _mm_sub_ps(px, _mm_set1_ps(edge.p2.x));
    const __m128 start_domain = _mm_add_ps(_mm_mul_ps(apx, _mm_set1_ps(edge.start_domain.x)),
        _mm_set1_ps((y-edge.p0.y)*edge.start_domain.y));
    const __m128 start_direction = _mm_add_ps(_mm_mul_ps(apx, _mm_set1_ps(edge.start_dir.x)),
        _mm_set1_ps((y-edge.p0.y)*edge.start_dir.y));
    const __m128 end_domain = _mm_add_ps(_mm_mul_ps(bpx, _mm_set1_ps(edge.end_domain.x)),
        _mm_set1_ps((y-edge.p2.y)*edge.end_domain.y));
    const __m128 end_direction = _mm_add_ps(_mm_mul_ps(bpx, _mm_set1_ps(edge.end_dir.x)),
        _mm_set1_ps((y-edge.p2.y)*edge.end_dir.y));
    const __m128 before = _mm_and_ps(_mm_cmpgt_ps(start_domain, zero), _mm_cmplt_ps(start_direction, zero));
    const __m128 after = _mm_and_ps(_mm_cmpgt_ps(end_domain, zero), _mm_cmpgt_ps(end_direction, zero));
    return _mm_and_ps(_mm_cmple_ps(squared, _mm_set1_ps(radius2)),
        _mm_or_ps(_mm_cmple_ps(squared, limits), _mm_or_ps(before, after)));
}

unsigned bounds_sse2(const Edge& edge, float x, float y, float radius2, const float* limits) noexcept {
    const __m128 px = _mm_add_ps(_mm_set1_ps(x), _mm_setr_ps(0, 1, 2, 3));
    const unsigned low = static_cast<unsigned>(_mm_movemask_ps(
        bounds_sse4(edge, px, y, radius2, _mm_loadu_ps(limits))));
    return low | (static_cast<unsigned>(_mm_movemask_ps(
        bounds_sse4(edge, _mm_add_ps(px, _mm_set1_ps(4)), y, radius2, _mm_loadu_ps(limits+4)))) << 4);
}

bool supports_avx2() noexcept {
#if defined(_MSC_VER)
    int registers[4]{};
    __cpuid(registers, 0);
    const int last = registers[0];
    if (last < 7) return false;
    __cpuid(registers, 1);
    const int avx_os = (1 << 27) | (1 << 28);
    if ((registers[2] & avx_os) != avx_os || (_xgetbv(0) & 6) != 6) return false;
    __cpuidex(registers, 7, 0);
    return (registers[1] & (1 << 5)) != 0;
#else
    return __builtin_cpu_supports("avx2");
#endif
}
#endif

struct LineSamples {
    float squared[8], signed_value[8], alignment[8], perpendicular[8];
};
using SampleLine = void (*)(const Edge&, float, float, LineSamples&);

#if !SFH_MSDF_X86
void line_scalar(const Edge& edge, float x, float y, LineSamples& samples) noexcept {
    for (int i = 0; i < 8; ++i) {
        const auto d = edge_distance(edge, {x+static_cast<float>(i), y}, infinity);
        samples.squared[i] = d.squared;
        samples.signed_value[i] = d.signed_value;
        samples.alignment[i] = d.alignment;
        samples.perpendicular[i] = d.perpendicular;
    }
}

#else
void line_sse4(const Edge& edge, __m128 px, float y, int offset, LineSamples& samples) noexcept {
    const __m128 zero = _mm_setzero_ps();
    const __m128 apx = _mm_sub_ps(px, _mm_set1_ps(edge.p0.x));
    const __m128 bpx = _mm_sub_ps(px, _mm_set1_ps(edge.p2.x));
    const float apy = y-edge.p0.y, bpy = y-edge.p2.y;
    const __m128 projection = _mm_add_ps(_mm_mul_ps(apx, _mm_set1_ps(edge.start_dir.x)),
        _mm_set1_ps(apy*edge.start_dir.y));
    const __m128 length = _mm_set1_ps(dot(edge.p2-edge.p0, edge.start_dir));
    const __m128 perpendicular = _mm_sub_ps(_mm_set1_ps(apy*edge.start_dir.x),
        _mm_mul_ps(apx, _mm_set1_ps(edge.start_dir.y)));
    const __m128 head = _mm_cmplt_ps(projection, zero), tail = _mm_cmpgt_ps(projection, length);
    const __m128 head2 = _mm_add_ps(_mm_mul_ps(apx, apx), _mm_set1_ps(apy*apy));
    const __m128 tail2 = _mm_add_ps(_mm_mul_ps(bpx, bpx), _mm_set1_ps(bpy*bpy));
    __m128 squared = _mm_mul_ps(perpendicular, perpendicular);
    squared = _mm_or_ps(_mm_and_ps(head, head2), _mm_andnot_ps(head, squared));
    squared = _mm_or_ps(_mm_and_ps(tail, tail2), _mm_andnot_ps(tail, squared));
    const __m128 alignment = _mm_max_ps(zero, _mm_max_ps(_mm_sub_ps(zero, projection),
        _mm_sub_ps(projection, length)));
    const __m128 signed_value = _mm_or_ps(_mm_sqrt_ps(squared), _mm_and_ps(perpendicular, _mm_set1_ps(-0.0f)));
    _mm_storeu_ps(samples.squared+offset, squared);
    _mm_storeu_ps(samples.signed_value+offset, signed_value);
    _mm_storeu_ps(samples.alignment+offset, alignment);
    _mm_storeu_ps(samples.perpendicular+offset, perpendicular);
}

void line_sse2(const Edge& edge, float x, float y, LineSamples& samples) noexcept {
    const __m128 px = _mm_add_ps(_mm_set1_ps(x), _mm_setr_ps(0, 1, 2, 3));
    line_sse4(edge, px, y, 0, samples);
    line_sse4(edge, _mm_add_ps(px, _mm_set1_ps(4)), y, 4, samples);
}

#endif

TileRange tile_range(const Edge& edge, int left, int top, int cols, int rows, float radius) noexcept {
    const auto coordinate = [](double value, int count) {
        return static_cast<int>(std::clamp(value/tile_side, 0.0, static_cast<double>(count-1)));
    };
    return {coordinate(static_cast<double>(edge.bounds.left)-left-radius-0.5, cols),
        coordinate(static_cast<double>(edge.bounds.top)-top-radius-0.5, rows),
        coordinate(static_cast<double>(edge.bounds.right)-left+radius-0.5, cols),
        coordinate(static_cast<double>(edge.bounds.bottom)-top+radius-0.5, rows)};
}

void index_tiles(Scratch& scratch, int width, int height, int left, int top, float radius) {
    const int cols = (width-1)/tile_side+1, rows = (height-1)/tile_side+1;
    const size_t count = static_cast<size_t>(cols)*rows;
    scratch.offsets.assign(count+1, 0);
    scratch.ranges.clear();
    scratch.ranges.reserve(scratch.edges.size());
    for (const auto& edge : scratch.edges) {
        const auto range = tile_range(edge, left, top, cols, rows, radius);
        scratch.ranges.push_back(range);
        for (int y = range.y0; y <= range.y1; ++y)
            for (int x = range.x0; x <= range.x1; ++x)
                ++scratch.offsets[static_cast<size_t>(y)*cols+x+1];
    }
    for (size_t i = 1; i <= count; ++i) scratch.offsets[i] += scratch.offsets[i-1];
    scratch.candidates.resize(scratch.offsets.back());
    scratch.cursors.assign(scratch.offsets.begin(), scratch.offsets.end()-1);
    for (size_t i = 0; i < scratch.edges.size(); ++i) {
        const auto range = scratch.ranges[i];
        for (int y = range.y0; y <= range.y1; ++y) {
            for (int x = range.x0; x <= range.x1; ++x) {
                const size_t tile = static_cast<size_t>(y)*cols+x;
                scratch.candidates[scratch.cursors[tile]++] = i;
            }
        }
    }
}

float median(float a, float b, float c) noexcept {
    return std::max(std::min(a, b), std::min(std::max(a, b), c));
}
float median(const Texel& p) noexcept { return median(p.d[0], p.d[1], p.d[2]); }

#if SFH_MSDF_X86
// Keep a full scanline of a tile in structure-of-arrays form. The per-edge
// work, including the tie break at shared vertices, stays in eight lanes.
struct ChannelRow {
    __m256 squared, alignment, signed_value, perpendicular, negative, positive;
};

SFH_MSDF_AVX2 void render_avx2(Scratch& scratch, int width, int first_row, int last_row,
                            int left, int top, float radius, float orientation) {
    const int cols = (width-1)/tile_side+1;
    const auto zero = _mm256_setzero_ps();
    const auto sign_bit = _mm256_set1_ps(-0.0f);
    const auto direction = _mm256_and_ps(_mm256_set1_ps(orientation), sign_bit);
    const auto range = _mm256_set1_ps(radius);
    const auto range2 = _mm256_mul_ps(range, range);
    for (int y = first_row; y < last_row; ++y) {
        const float py = static_cast<float>(top+y)+0.5f;
        const auto vy = _mm256_set1_ps(py);
        for (int x = 0; x < width; x += tile_side) {
            const size_t index = static_cast<size_t>(y)*width+x;
            const size_t tile = static_cast<size_t>(y/tile_side)*cols+x/tile_side;
            const auto px = _mm256_add_ps(_mm256_set1_ps(static_cast<float>(left+x)),
                _mm256_setr_ps(.5f,1.5f,2.5f,3.5f,4.5f,5.5f,6.5f,7.5f));
            const int count = std::min(tile_side, width-x);
            alignas(32) float signs[8]{};
            for (int k = 0; k < count; ++k) signs[k] = scratch.inside[index+k] ? 0.0f : -0.0f;
            const auto winding = _mm256_load_ps(signs);
            const auto initial = _mm256_or_ps(winding, range);
            ChannelRow channels[3];
            for (auto& channel : channels)
                channel = {range2, _mm256_set1_ps(infinity), initial, initial,
                    _mm256_or_ps(sign_bit, range), range};
            for (size_t i = scratch.offsets[tile]; i < scratch.offsets[tile+1]; ++i) {
                const auto& edge = scratch.edges[scratch.candidates[i]];
                const auto& b = edge.bounds;
                if (py < b.top-radius || py > b.bottom+radius) continue;
                const auto dx = _mm256_max_ps(zero, _mm256_max_ps(_mm256_sub_ps(_mm256_set1_ps(b.left), px),
                    _mm256_sub_ps(px, _mm256_set1_ps(b.right))));
                const auto dy = _mm256_max_ps(zero, _mm256_max_ps(_mm256_sub_ps(_mm256_set1_ps(b.top), vy),
                    _mm256_sub_ps(vy, _mm256_set1_ps(b.bottom))));
                const auto bound = _mm256_add_ps(_mm256_mul_ps(dx, dx), _mm256_mul_ps(dy, dy));
                const auto band = _mm256_cmp_ps(bound, range2, _CMP_LE_OQ);
                if (!_mm256_movemask_ps(band)) continue;
                const auto ax = _mm256_sub_ps(px, _mm256_set1_ps(edge.p0.x));
                const auto ay = _mm256_sub_ps(vy, _mm256_set1_ps(edge.p0.y));
                const auto bx = _mm256_sub_ps(px, _mm256_set1_ps(edge.p2.x));
                const auto by = _mm256_sub_ps(vy, _mm256_set1_ps(edge.p2.y));
                const auto project = [](__m256 vx, __m256 vertical, Point v) {
                    return _mm256_add_ps(_mm256_mul_ps(vx, _mm256_set1_ps(v.x)),
                        _mm256_mul_ps(vertical, _mm256_set1_ps(v.y)));
                };
                const auto start = project(ax, ay, edge.start_dir);
                const auto end = project(bx, by, edge.end_dir);
                const auto head = _mm256_cmp_ps(start, zero, _CMP_LT_OQ);
                const auto tail = _mm256_cmp_ps(end, zero, _CMP_GT_OQ);
                const auto before = _mm256_and_ps(head,
                    _mm256_cmp_ps(project(ax, ay, edge.start_domain), zero, _CMP_GT_OQ));
                const auto after = _mm256_and_ps(tail,
                    _mm256_cmp_ps(project(bx, by, edge.end_domain), zero, _CMP_GT_OQ));
                auto limit = _mm256_max_ps(channels[edge.color == 6 ? 1 : 0].squared,
                    channels[edge.color == 3 ? 1 : 2].squared);
                if (edge.color == 7) limit = _mm256_max_ps(limit, channels[1].squared);
                const auto candidate = _mm256_cmp_ps(bound, limit, _CMP_LE_OQ);
                const auto extensions = _mm256_and_ps(band, _mm256_or_ps(before, after));
                if (!_mm256_movemask_ps(_mm256_or_ps(candidate, extensions))) continue;
                const auto left_perp = _mm256_sub_ps(_mm256_mul_ps(ay, _mm256_set1_ps(edge.start_dir.x)),
                    _mm256_mul_ps(ax, _mm256_set1_ps(edge.start_dir.y)));
                const auto right_perp = _mm256_sub_ps(_mm256_mul_ps(by, _mm256_set1_ps(edge.end_dir.x)),
                    _mm256_mul_ps(bx, _mm256_set1_ps(edge.end_dir.y)));
                if (_mm256_movemask_ps(extensions)) {
                    const auto extend = [&](const __m256 domain, const __m256 value) {
                        const auto valid = _mm256_and_ps(band, domain);
                        const auto neg = _mm256_and_ps(valid, _mm256_cmp_ps(value, zero, _CMP_LE_OQ));
                        const auto pos = _mm256_and_ps(valid, _mm256_cmp_ps(value, zero, _CMP_GE_OQ));
                        const auto negative = _mm256_blendv_ps(_mm256_or_ps(range, sign_bit), value, neg);
                        const auto positive = _mm256_blendv_ps(range, value, pos);
                        for (unsigned c = 0; c < 3; ++c) {
                            if (!(edge.color & (1u << c))) continue;
                            channels[c].negative = _mm256_max_ps(channels[c].negative, negative);
                            channels[c].positive = _mm256_min_ps(channels[c].positive, positive);
                        }
                    };
                    extend(before, _mm256_xor_ps(left_perp, direction));
                    extend(after, _mm256_xor_ps(right_perp, direction));
                    if (!_mm256_movemask_ps(candidate)) continue;
                }
                const auto head2 = _mm256_add_ps(_mm256_mul_ps(ax, ax), _mm256_mul_ps(ay, ay));
                const auto tail2 = _mm256_add_ps(_mm256_mul_ps(bx, bx), _mm256_mul_ps(by, by));
                __m256 squared, alignment, perpendicular, signed_value;
                if (edge.line) {
                    squared = _mm256_mul_ps(left_perp, left_perp);
                    squared = _mm256_blendv_ps(squared, head2, head);
                    squared = _mm256_blendv_ps(squared, tail2, tail);
                    alignment = _mm256_max_ps(zero, _mm256_max_ps(_mm256_sub_ps(zero, start), end));
                    signed_value = _mm256_or_ps(_mm256_sqrt_ps(squared), _mm256_and_ps(left_perp, sign_bit));
                    perpendicular = left_perp;
                } else {
                    const auto last = _mm256_cmp_ps(tail2, head2, _CMP_LT_OQ);
                    squared = _mm256_min_ps(head2, tail2);
                    const auto side = _mm256_blendv_ps(left_perp, right_perp, last);
                    alignment = _mm256_max_ps(zero, _mm256_blendv_ps(_mm256_sub_ps(zero, start), end, last));
                    signed_value = _mm256_or_ps(_mm256_sqrt_ps(squared), _mm256_and_ps(side, sign_bit));
                    perpendicular = _mm256_blendv_ps(signed_value, side, _mm256_cmp_ps(alignment, zero, _CMP_GT_OQ));
                    // On a monotone derivative, a minimum outside [0,1] is
                    // the endpoint already selected. Solve only interior or
                    // non-monotone lanes that can still win a channel.
                    const auto c = _mm256_sub_ps(_mm256_set1_ps(edge.b_length2),
                        _mm256_mul_ps(_mm256_set1_ps(2), project(ax, ay, edge.a)));
                    const auto possible = _mm256_or_ps(_mm256_andnot_ps(_mm256_or_ps(head, tail), band),
                        _mm256_cmp_ps(_mm256_add_ps(c, _mm256_set1_ps(edge.derivative_min_delta)), zero, _CMP_LE_OQ));
                    unsigned mask = _mm256_movemask_ps(_mm256_and_ps(possible, candidate));
                    if (mask) {
                        alignas(32) float distances[8], alignments[8], values[8], projections[8];
                        _mm256_store_ps(distances, squared);
                        _mm256_store_ps(alignments, alignment);
                        _mm256_store_ps(values, signed_value);
                        _mm256_store_ps(projections, perpendicular);
                        while (mask) {
                            const auto lane = std::countr_zero(mask);
                            mask &= mask-1;
                            const auto d = edge_distance(edge, {static_cast<float>(left+x+lane)+.5f, py}, infinity);
                            distances[lane] = d.squared;
                            alignments[lane] = d.alignment;
                            values[lane] = d.signed_value;
                            projections[lane] = d.perpendicular;
                        }
                        squared = _mm256_load_ps(distances);
                        alignment = _mm256_load_ps(alignments);
                        signed_value = _mm256_load_ps(values);
                        perpendicular = _mm256_load_ps(projections);
                    }
                }
                signed_value = _mm256_xor_ps(signed_value, direction);
                perpendicular = _mm256_xor_ps(perpendicular, direction);
                if (!_mm256_movemask_ps(_mm256_cmp_ps(squared, limit, _CMP_LE_OQ))) continue;
                for (unsigned c = 0; c < 3; ++c) {
                    if (!(edge.color & (1u << c))) continue;
                    auto& channel = channels[c];
                    const auto win = _mm256_or_ps(_mm256_cmp_ps(squared, channel.squared, _CMP_LT_OQ),
                        _mm256_and_ps(_mm256_cmp_ps(squared, channel.squared, _CMP_EQ_OQ),
                            _mm256_cmp_ps(alignment, channel.alignment, _CMP_LT_OQ)));
                    channel.squared = _mm256_min_ps(channel.squared, squared);
                    channel.alignment = _mm256_blendv_ps(channel.alignment, alignment, win);
                    channel.signed_value = _mm256_blendv_ps(channel.signed_value, signed_value, win);
                    channel.perpendicular = _mm256_blendv_ps(channel.perpendicular, perpendicular, win);
                }
            }
            alignas(32) float output[4][8];
            auto nearest = range2;
            for (int c = 0; c < 3; ++c) {
                const auto& channel = channels[c];
                nearest = _mm256_min_ps(nearest, channel.squared);
                const auto extension = _mm256_blendv_ps(channel.positive, channel.negative,
                    _mm256_cmp_ps(channel.signed_value, zero, _CMP_LT_OQ));
                const auto closer = _mm256_cmp_ps(_mm256_andnot_ps(sign_bit, channel.perpendicular),
                    _mm256_andnot_ps(sign_bit, extension), _CMP_LT_OQ);
                _mm256_store_ps(output[c], _mm256_blendv_ps(extension, channel.perpendicular, closer));
            }
            _mm256_store_ps(output[3], _mm256_or_ps(winding, _mm256_sqrt_ps(nearest)));
            for (int k = 0; k < count; ++k) {
                auto& pixel = scratch.texels[index+k];
                pixel.d = {output[0][k], output[1][k], output[2][k], output[3][k]};
                if (median(pixel)*pixel.d[3] < 0) pixel.d[0] = pixel.d[1] = pixel.d[2] = pixel.d[3];
            }
        }
    }
    _mm256_zeroupper();
}
#endif

void render_tiles(Scratch& scratch, int width, int height, int left, int top,
                  float radius, float orientation) {
#if SFH_MSDF_X86
    constexpr BoundsMask mask_bounds = bounds_sse2;
    constexpr SampleLine sample_line = line_sse2;
#else
    constexpr BoundsMask mask_bounds = bounds_scalar;
    constexpr SampleLine sample_line = line_scalar;
#endif
    const int cols = (width-1)/tile_side+1, rows = (height-1)/tile_side+1;
    const float radius2 = radius*radius;
    for (int ty = 0; ty < rows; ++ty) {
        for (int tx = 0; tx < cols; ++tx) {
            std::array<Pixel, tile_side*tile_side> pixels;
            const int x0 = tx*tile_side, y0 = ty*tile_side;
            const int nx = std::min(tile_side, width-x0), ny = std::min(tile_side, height-y0);
            for (int y = 0; y < ny; ++y) {
                for (int x = 0; x < nx; ++x) {
                    const size_t index = static_cast<size_t>(y0+y)*width+x0+x;
                    const float sign = scratch.inside[index] ? 1.0f : -1.0f;
                    auto& pixel = pixels[static_cast<size_t>(y)*tile_side+x];
                    pixel.alpha_squared = radius2;
                    for (auto& channel : pixel.channels)
                        channel = {radius2, infinity, sign*radius, sign*radius, -radius, radius};
                }
            }
            const size_t tile = static_cast<size_t>(ty)*cols+tx;
            for (size_t i = scratch.offsets[tile]; i < scratch.offsets[tile+1]; ++i) {
                const auto& edge = scratch.edges[scratch.candidates[i]];
                const size_t c0 = edge.color == 6 ? 1 : 0;
                const size_t c1 = edge.color == 3 ? 1 : 2;
                for (int y = 0; y < ny; ++y) {
                    const float px = static_cast<float>(left)+static_cast<float>(x0)+0.5f;
                    const float py = static_cast<float>(top)+static_cast<float>(y0+y)+0.5f;
                    if (py < edge.bounds.top-radius || py > edge.bounds.bottom+radius) continue;
                    std::array<float, 8> limits{};
                    const auto* row = pixels.data()+static_cast<size_t>(y)*tile_side;
                    for (int x = 0; x < nx; ++x) {
                        limits[x] = std::max(row[x].channels[c0].squared, row[x].channels[c1].squared);
                        if (edge.color == 7) limits[x] = std::max(limits[x], row[x].channels[1].squared);
                    }
                    unsigned mask = mask_bounds(edge, px, py, radius2, limits.data()) & ((1u << nx)-1);
                    LineSamples line;
                    if (mask != 0 && edge.line) sample_line(edge, px, py, line);
                    while (mask != 0) {
#if defined(_MSC_VER) && SFH_MSDF_X86
                        unsigned long bit{};
                        _BitScanForward(&bit, mask);
                        const unsigned x = bit;
#else
                        unsigned x = 0;
                        while ((mask & (1u << x)) == 0) ++x;
#endif
                        mask &= mask-1;
                        auto& pixel = pixels[static_cast<size_t>(y)*tile_side+x];
                        if (edge.line) {
                            const Distance d{line.squared[x], line.signed_value[x],
                                line.alignment[x], line.perpendicular[x]};
                            add_distance(pixel, edge, {px+static_cast<float>(x), py}, orientation, &d);
                        } else {
                            add_distance(pixel, edge, {px+static_cast<float>(x), py}, orientation);
                        }
                    }
                }
            }
            for (int y = 0; y < ny; ++y) {
                for (int x = 0; x < nx; ++x) {
                    const size_t index = static_cast<size_t>(y0+y)*width+x0+x;
                    const auto& pixel = pixels[static_cast<size_t>(y)*tile_side+x];
                    auto& output = scratch.texels[index];
                    for (size_t c = 0; c < 3; ++c)
                        output.d[c] = std::clamp(pixel.channels[c].distance(), -radius, radius);
                    output.d[3] = std::sqrt(pixel.alpha_squared)*(scratch.inside[index] ? 1.0f : -1.0f);
                    // Winding resolves reversed and intersecting contours at sample points.
                    if (median(output)*output.d[3] < 0)
                        output.d[0] = output.d[1] = output.d[2] = output.d[3];
                }
            }
        }
    }
}

void protect_corners(Scratch& scratch, int width, int height, int left, int top) {
    scratch.stencil.assign(scratch.texels.size(), 0);
    for (const auto& contour : scratch.contours) {
        uint8_t previous = scratch.edges[contour.end-1].color;
        for (size_t i = contour.begin; i < contour.end; ++i) {
            const auto& edge = scratch.edges[i];
            const unsigned common = previous & edge.color;
            previous = edge.color;
            if ((common & (common-1)) != 0) continue;
            // Coordinates before the first sample are in [-0.5, 0).
            const int x = static_cast<int>(static_cast<double>(edge.p0.x)-left+0.5)-1;
            const int y = static_cast<int>(static_cast<double>(edge.p0.y)-top+0.5)-1;
            for (int dy = 0; dy < 2; ++dy)
                for (int dx = 0; dx < 2; ++dx)
                    if (x+dx >= 0 && x+dx < width && y+dy >= 0 && y+dy < height)
                        scratch.stencil[static_cast<size_t>(y+dy)*width+x+dx] |= 1;
        }
    }
}

void check_pair(Scratch& scratch, size_t ai, size_t bi, float span, unsigned crossings) noexcept {
    const auto& a = scratch.texels[ai];
    const auto& b = scratch.texels[bi];
    // If the same two channels coincide at both endpoints, they determine
    // the median along the full segment regardless of the third channel.
    const unsigned distinct = scratch.order[ai] | scratch.order[bi];
    if (((distinct | (distinct >> 4)) & 7) != 7) return;
    const float am = median(a), bm = median(b);
    constexpr float ratio = 1.111111111f;
    const float minimum = std::min(am, bm), maximum = std::max(am, bm);
    crossings = (crossings | (crossings >> 4)) & 7;
    while (crossings) {
        const unsigned c = std::countr_zero(crossings);
        crossings &= crossings-1;
        const size_t next = (c+1)%3;
        const float da = a.d[c]-a.d[next], db = b.d[c]-b.d[next];
        const float t = da/(da-db);
        if (t <= 0.01f || t >= 0.99f) continue;
        std::array<float, 3> mixed;
        for (size_t k = 0; k < 3; ++k) mixed[k] = a.d[k]+t*(b.d[k]-a.d[k]);
        const float m = median(mixed[0], mixed[1], mixed[2]);
        const bool inversion = (minimum > 0 && m <= 0) || (maximum < 0 && m >= 0);
        if (!inversion && m >= minimum && m <= maximum) continue;
        const bool excessive = std::abs(m-am) > ratio*t*span || std::abs(m-bm) > ratio*(1-t)*span;
        if (!inversion && !excessive) continue;
        const float reference = a.d[3]+t*(b.d[3]-a.d[3]);
        const auto improvement = [&](bool first) {
            const float weight = first ? 1-t : t;
            const auto& pixel = first ? a : b;
            std::array<float, 3> corrected;
            for (size_t k = 0; k < 3; ++k)
                corrected[k] = mixed[k]+weight*(median(pixel)-pixel.d[k]);
            return std::abs(median(corrected[0], corrected[1], corrected[2])-reference);
        };
        const float ae = improvement(true), be = improvement(false), old = std::abs(m-reference);
        const bool allow_a = inversion || (scratch.stencil[ai] & 1) == 0;
        const bool allow_b = inversion || (scratch.stencil[bi] & 1) == 0;
        if (allow_a && ratio*ae < old && (!allow_b || ae <= be))
            std::atomic_ref(scratch.correction[ai]).store(1, std::memory_order_relaxed);
        else if (allow_b && ratio*be < old)
            std::atomic_ref(scratch.correction[bi]).store(1, std::memory_order_relaxed);
    }
}

void channel_order(Scratch& scratch, size_t first, size_t last) noexcept {
    // Encode both strict orderings of RG, GB and BR. A pair can only cross
    // where its two endpoints have opposite bits for the same channel pair.
    auto& order = scratch.order;
    for (size_t i = first; i < last; ++i) {
        const auto& d = scratch.texels[i].d;
#if SFH_MSDF_X86
        const auto rgb = _mm_loadu_ps(d.data());
        const auto gbr = _mm_shuffle_ps(rgb, rgb, _MM_SHUFFLE(3, 0, 2, 1));
        order[i] = static_cast<uint8_t>(_mm_movemask_ps(_mm_cmplt_ps(rgb, gbr)) |
            (_mm_movemask_ps(_mm_cmpgt_ps(rgb, gbr)) << 4));
#else
        order[i] = static_cast<uint8_t>((d[0]<d[1]) | ((d[1]<d[2])<<1) | ((d[2]<d[0])<<2) |
            ((d[0]>d[1])<<4) | ((d[1]>d[2])<<5) | ((d[2]>d[0])<<6));
#endif
    }
}

void correct_rows(Scratch& scratch, int width, int height, int first, int last) noexcept {
    const auto& order = scratch.order;
    for (int y = first; y < last; ++y) {
        for (int x = 0; x < width; ++x) {
            const size_t i = static_cast<size_t>(y)*width+x;
            const auto reversed = static_cast<uint8_t>((order[i] >> 4) | (order[i] << 4));
            if (!reversed) continue;
            const auto check = [&](size_t j, float span) {
                const unsigned crossings = order[j] & reversed;
                if (crossings) check_pair(scratch, i, j, span, crossings);
            };
            if (x+1 < width) check(i+1, 1);
            if (y+1 < height) {
                check(i+width, 1);
                if (x+1 < width) check(i+width+1, 1.414213562f);
                if (x > 0) check(i+width-1, 1.414213562f);
            }
        }
    }
}

#if SFH_MSDF_X86
// Single complex glyphs can occupy the pool by scanline. Batch callers
// already parallelize across glyphs and take the sequential row path.
struct RowJob {
    Scratch& scratch;
    int width, height, left, top;
    float radius, orientation;
    bool alternate;
    std::atomic<int> next{};
    std::array<std::atomic<unsigned char>, 128> ready{};

    void complete(int row) noexcept {
        if (ready[row].fetch_add(1, std::memory_order_acq_rel) == 1)
            correct_rows(scratch, width, height, row, row+1);
    }

    void run() noexcept {
        auto& job = *this;
        for (;;) {
            const int index = job.next.fetch_add(1, std::memory_order_relaxed);
            const int pairs = (job.height+1)/2;
            if (index >= pairs) break;
            // Schedule the dense center before the nearly empty padded rows.
            const int center = pairs / 2;
            const int pair = (index % 2 == 0) ? center + index/2 : center - (index+1)/2;
            const int first = 2*pair;
            const int last = std::min(first+2, job.height);
            fill_winding(job.scratch, job.width, first, last, job.left, job.top, job.alternate);
            render_avx2(job.scratch, job.width, first, last, job.left, job.top, job.radius, job.orientation);
            channel_order(job.scratch, first*job.width, last*job.width);
            // Only the boundary with another worker needs a rendezvous.
            if (first) job.complete(first-1);
            if (last < job.height) job.complete(last-1);
            const int local_end = last == job.height ? last : last-1;
            correct_rows(job.scratch, job.width, job.height, first, local_end);
        }
    }
};

struct RowWork {
    static void CALLBACK run(PTP_CALLBACK_INSTANCE, void* context, PTP_WORK) noexcept {
        static_cast<RowWork*>(context)->job->run();
    }

    ~RowWork() {
        if (work) CloseThreadpoolWork(work);
    }

    RowJob* job{};
    PTP_WORK work = CreateThreadpoolWork(run, this, nullptr);
};
#endif

void render(Scratch& scratch, int width, int height, int left, int top,
            float radius, float orientation, bool alternate, bool parallel_rows) {
    const auto count = static_cast<size_t>(width)*height;
    scratch.inside.resize(count);
    scratch.crossings.assign(count, 0);
    scratch.texels.resize(count);
    scratch.order.resize(count);
    scratch.correction.assign(count, 0);
    protect_corners(scratch, width, height, left, top);
#if SFH_MSDF_X86
    static const bool avx2 = supports_avx2();
    if (avx2 && parallel_rows && height >= 16 && height <= 128 && scratch.edges.size() >= 72) {
        static const auto workers = std::min<DWORD>(11,
            (std::max)(1ul, GetActiveProcessorCount(ALL_PROCESSOR_GROUPS)) - 1);
        thread_local RowWork rows;
        if (rows.work && workers) {
            RowJob job{scratch, width, height, left, top, radius, orientation, alternate};
            rows.job = &job;
            for (DWORD i = 0; i < workers; ++i) SubmitThreadpoolWork(rows.work);
            job.run();
            WaitForThreadpoolWorkCallbacks(rows.work, TRUE);
            rows.job = nullptr;
            return;
        }
    }
#endif
    fill_winding(scratch, width, 0, height, left, top, alternate);
#if SFH_MSDF_X86
    if (avx2) {
        render_avx2(scratch, width, 0, height, left, top, radius, orientation);
    } else
#endif
        render_tiles(scratch, width, height, left, top, radius, orientation);
    channel_order(scratch, 0, count);
    correct_rows(scratch, width, height, 0, height);
}

} // namespace

float measure_stem_ratio(IDWriteFontFace& face) noexcept {
    constexpr UINT32 cjk[]{0x4e00, 0x4e8c, 0x4e09, 0x53e3, 0x65e5, 0x76ee, 0x5de5, 0x5ddd};
    constexpr UINT32 latin[]{'H', 'I', 'E', 'F', 'N', 'T'};
    constexpr float fallback = .6f;
    try {
        Scratch scratch;
        scratch.edges.reserve(256);
        scratch.contours.reserve(16);
        StemSamples horizontal, vertical;
        for (const auto probes : {std::span<const UINT32>(cjk), std::span<const UINT32>(latin)}) {
            UINT16 glyphs[std::size(cjk)]{};
            if (FAILED(face.GetGlyphIndices(probes.data(), static_cast<UINT32>(probes.size()), glyphs)))
                continue;
            for (const auto glyph : glyphs) {
                if (!glyph) continue;
                scratch.edges.clear();
                scratch.contours.clear();
                OutlineSink sink(scratch, false, false);
                const float advance = 0;
                if (FAILED(face.GetGlyphRunOutline(StemSamples::probe_em, &glyph, &advance, nullptr,
                    1, FALSE, FALSE, &sink)) || FAILED(sink.Close()) || scratch.edges.empty()) continue;
                Bounds box;
                for (const auto& edge : scratch.edges) {
                    box.add({edge.bounds.left, edge.bounds.top});
                    box.add({edge.bounds.right, edge.bounds.bottom});
                }
                for (const float t : {.37f, .5f, .63f}) {
                    horizontal.sample(scratch.edges, box.left + t*(box.right-box.left), true);
                    vertical.sample(scratch.edges, box.top + t*(box.bottom-box.top), false);
                }
            }
            if (horizontal.count && vertical.count)
                return std::clamp(.82f*horizontal.middle()/vertical.middle(), .28f, .85f);
            horizontal.count = vertical.count = 0;
        }
    } catch (...) {
        return fallback;
    }
    return fallback;
}

std::optional<MsdfBitmap> generate_msdf(IDWriteFontFace& face, uint16_t glyph,
    float em, bool italic, int border, float distance_range, bool parallel_rows,
    float bold_ratio, float bold_advance_x) {
    if (!std::isfinite(em) || em <= 0 || border < 0 ||
        !std::isfinite(bold_ratio) || !std::isfinite(bold_advance_x) ||
        !std::isfinite(distance_range) || distance_range <= 0) return std::nullopt;
    try {
        thread_local Scratch scratch;
        struct TrimScratch {
            Scratch& scratch;
            ~TrimScratch() { scratch.trim(); }
        } trim{scratch};
        scratch.edges.clear();
        scratch.contours.clear();
        bool quadratic = face.GetType() == DWRITE_FONT_FACE_TYPE_TRUETYPE;
        if (face.GetType() == DWRITE_FONT_FACE_TYPE_OPENTYPE_COLLECTION) {
            const void* table{};
            UINT32 size{};
            void* context{};
            BOOL exists{};
            if (FAILED(face.TryGetFontTable(DWRITE_MAKE_OPENTYPE_TAG('g', 'l', 'y', 'f'),
                &table, &size, &context, &exists))) return std::nullopt;
            quadratic = exists != FALSE;
            if (exists) face.ReleaseFontTable(context);
        }
        const bool bold = bold_ratio > 0 && bold_advance_x > 0;
        OutlineSink sink(scratch, italic && !bold, quadratic);
        const float advance = 0;
        if (FAILED(face.GetGlyphRunOutline(em, &glyph, &advance, nullptr, 1, FALSE, FALSE, &sink)) ||
            FAILED(sink.Close())) return std::nullopt;
        MsdfBitmap result;
        if (scratch.edges.empty()) return result;
        if (bold) embolden_edges(scratch, em, bold_ratio, bold_advance_x, italic);
        color_edges(scratch);
        Bounds bounds;
        double signed_area = 0;
        for (const auto& edge : scratch.edges) {
            bounds.add({edge.bounds.left, edge.bounds.top});
            bounds.add({edge.bounds.right, edge.bounds.bottom});
            signed_area += cross(edge.p0, edge.b)+cross(edge.p0, edge.a)+cross(edge.b, edge.a)/3.0;
        }
        if (!std::isfinite(bounds.left) || !std::isfinite(bounds.top) ||
            !std::isfinite(bounds.right) || !std::isfinite(bounds.bottom)) return std::nullopt;
        const double left = std::floor(bounds.left), top = std::floor(bounds.top);
        const double right = std::ceil(bounds.right), bottom = std::ceil(bounds.bottom);
        const double low = static_cast<double>(std::numeric_limits<int>::min())+border;
        const double high = static_cast<double>(std::numeric_limits<int>::max())-border;
        if (left < low || top < low || right > high || bottom > high) return std::nullopt;
        const double full_width = right-left+2.0*border, full_height = bottom-top+2.0*border;
        if (right == left || bottom == top) return result;
        if (full_width > std::numeric_limits<int>::max() || full_height > std::numeric_limits<int>::max())
            return std::nullopt;
        const int width = static_cast<int>(full_width), height = static_cast<int>(full_height);
        const size_t count = static_cast<size_t>(width)*static_cast<size_t>(height);
        if (count/static_cast<size_t>(width) != static_cast<size_t>(height) || count > result.rgba.max_size()/4)
            return std::nullopt;
        result.left = static_cast<int>(left);
        result.top = static_cast<int>(top);
        result.width = static_cast<int>(right-left);
        result.height = static_cast<int>(bottom-top);
        const int padded_left = result.left-border, padded_top = result.top-border;
        const float radius = distance_range*0.5f;
        if (!std::isfinite(radius*radius) || radius*radius == 0 ||
            !std::isfinite(255.0f/distance_range)) return std::nullopt;
        index_tiles(scratch, width, height, padded_left, padded_top, radius);
        render(scratch, width, height, padded_left, padded_top, radius, signed_area < 0 ? -1.0f : 1.0f,
               !bold && sink.fill_mode == D2D1_FILL_MODE_ALTERNATE, parallel_rows);
        result.rgba.resize(count*4);
        const float scale = 255.0f/distance_range;
        for (size_t i = 0; i < count; ++i) {
            auto& pixel = scratch.texels[i];
            if (scratch.correction[i]) pixel.d[0] = pixel.d[1] = pixel.d[2] = median(pixel);
#if SFH_MSDF_X86
            const auto values = _mm_add_ps(_mm_set1_ps(128.0f), _mm_mul_ps(_mm_set1_ps(scale), _mm_loadu_ps(pixel.d.data())));
            const auto rgba = _mm_cvttps_epi32(_mm_max_ps(_mm_setzero_ps(), _mm_min_ps(values, _mm_set1_ps(255.0f))));
            const auto words = _mm_packs_epi32(rgba, rgba);
            const auto packed = _mm_cvtsi128_si32(_mm_packus_epi16(words, words));
            std::memcpy(result.rgba.data()+4*i, &packed, sizeof(packed));
#else
            for (size_t c = 0; c < 4; ++c)
                result.rgba[4*i+c] = static_cast<uint8_t>(std::clamp(128.0f+scale*pixel.d[c], 0.0f, 255.0f));
#endif
        }
        return result;
    } catch (...) {
        return std::nullopt;
    }
}

} // namespace sfh

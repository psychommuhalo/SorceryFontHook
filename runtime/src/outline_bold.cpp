// FreeType 2.13.3 outline bridge, https://freetype.org/ (FreeType License).
#include "outline_bold.h"

#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_OUTLINE_H

#include <algorithm>
#include <cmath>
#include <vector>

namespace sfh {
namespace outline {
namespace {

float length(Point v) noexcept {
    return std::sqrt(v.x*v.x + v.y*v.y);
}

// Walk by arc length, not by vertex count. A long straight segment contributes
// only up to the window, while short irregularities in printed type average out.
Point tangent(std::span<const Point> ring, size_t i, bool forward, float window) noexcept {
    const Point start = ring[i];
    Point end = start;
    for (size_t n = 1; n <= 8 && n < ring.size(); ++n) {
        if (forward) i = i+1 == ring.size() ? 0 : i+1;
        else i = i == 0 ? ring.size()-1 : i-1;
        const Point segment = ring[i]-end;
        const float distance = length(segment);
        if (distance >= window) {
            end = end + segment*(window/distance);
            break;
        }
        window -= distance;
        end = ring[i];
    }
    const Point chord = forward ? end-start : start-end;
    const float size = length(chord);
    return size > 0 ? chord*(1.f/size) : Point{};
}

float smooth(float t) noexcept {
    t = std::clamp(t, 0.f, 1.f);
    return t*t*(3.f-2.f*t);
}

Point join(Point before, Point after, float winding) noexcept {
    const Point sum = before+after;
    const Point normal{winding*sum.y, -winding*sum.x};
    const float size = length(normal);
    // The miter length is sec(turn/2). At a folded tip the bisector loses
    // precision, so continue along the incoming stroke rather than pinching it.
    constexpr float limit = 1.5f;
    if (size == 0.f) return before*limit;
    const Point direction = normal*(1.f/size);
    if (size < .4f) {
        const float blend = smooth(size/.4f);
        // The incoming normal keeps opposing directions from cancelling.
        const Point side{winding*before.y, -winding*before.x};
        const Point tip = direction*blend + before*(1.f-blend) + side*(blend*(1.f-blend));
        const float magnitude = length(tip);
        return magnitude > 0 ? tip*(limit/magnitude) : before*limit;
    }
    return direction*std::min(limit, 2.f/size);
}

} // namespace

void embolden(std::span<Point> points, std::span<const Contour> contours,
              float em, float dy_ratio, float bold_advance_x) {
    // Use a single winding for the glyph: counters run in the opposite direction
    // and must shrink as the outside grows. Reflections reverse this sign too.
    double area = 0;
    float perimeter = 0, horizontal = 0, vertical = 0;
    size_t longest = 0;
    for (const auto& contour : contours) {
        const auto ring = points.subspan(contour.begin, contour.end-contour.begin);
        longest = std::max(longest, ring.size());
        Point previous = ring.back();
        for (const Point p : ring) {
            area += static_cast<double>(previous.x)*p.y - static_cast<double>(previous.y)*p.x;
            const Point segment = p-previous;
            perimeter += length(segment);
            horizontal += std::abs(segment.x);
            vertical += std::abs(segment.y);
            previous = p;
        }
    }
    const float winding = area < 0 ? -1.f : 1.f;
    // First-order ink gain is proportional to projected perimeter normal to
    // the expansion axis. Ease between sparse (~6 em) and dense (~16 em) glyphs.
    const auto density = [=](float projection) {
        return smooth(((.4f*perimeter + 1.2f*projection)/em - 6.f)/10.f);
    };
    const float small_size = 1.f-smooth((em-14.f)/8.f);
    const float att_x = 1.f - (.58f-.06f*small_size)*density(vertical);
    const float att_y = 1.f - (.70f-.25f*small_size)*density(horizontal);
    const float center = .5f*bold_advance_x;
    const float dx = center*att_x;
    const float dy = center*dy_ratio*att_y;
    const float window = em*.022f;
    std::vector<Point> original;
    original.reserve(longest);
    for (const auto& contour : contours) {
        auto ring = points.subspan(contour.begin, contour.end-contour.begin);
        original.assign(ring.begin(), ring.end());
        for (size_t i = 0; i < ring.size(); ++i) {
            const Point before = tangent(original, i, false, window);
            const Point after = tangent(original, i, true, window);
            const Point outward = join(before, after, winding);
            ring[i] = original[i] + Point{center + dx*outward.x, dy*outward.y};
        }
    }
}

} // namespace outline

void embolden_outline(FT_Outline& glyph, float em, float dy_ratio, float bold_advance_x) {
    if (!glyph.n_points || !glyph.n_contours || !(em > 0 && dy_ratio > 0 && bold_advance_x > 0)) return;
    std::vector<outline::Point> points(glyph.n_points);
    std::vector<outline::Contour> contours(glyph.n_contours);
    size_t begin = 0;
    for (size_t i = 0; i < contours.size(); ++i) {
        const size_t end = static_cast<size_t>(glyph.contours[i])+1;
        if (end <= begin || end > points.size()) return;
        contours[i] = {begin, end};
        begin = end;
    }
    if (begin != points.size()) return;
    for (size_t i = 0; i < points.size(); ++i) {
        const auto& p = glyph.points[i];
        points[i] = {static_cast<float>(p.x)/64.f, static_cast<float>(p.y)/64.f};
    }
    outline::embolden(points, contours, em, dy_ratio, bold_advance_x);
    for (size_t i = 0; i < points.size(); ++i) {
        glyph.points[i] = {std::lround(points[i].x*64.f), std::lround(points[i].y*64.f)};
    }
    glyph.flags &= ~FT_OUTLINE_EVEN_ODD_FILL;
}

} // namespace sfh

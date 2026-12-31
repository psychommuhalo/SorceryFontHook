#pragma once

#include <cstddef>
#include <span>

struct IDWriteFontFace;
typedef struct FT_Outline_ FT_Outline;

namespace sfh {

// Measure once per face. The result is the vertical / horizontal expansion ratio.
float measure_stem_ratio(IDWriteFontFace& face) noexcept;

// FreeType coordinates are 26.6, y up. Both em and bold_advance_x are in pixels.
void embolden_outline(FT_Outline& outline, float em, float dy_ratio, float bold_advance_x);

namespace outline {

struct Point {
    float x{}, y{};
    Point operator+(Point b) const noexcept { return {x+b.x, y+b.y}; }
    Point operator-(Point b) const noexcept { return {x-b.x, y-b.y}; }
    Point operator*(float s) const noexcept { return {x*s, y*s}; }
};

struct Contour { std::size_t begin{}, end{}; };

// Closed control polygons. Signed area identifies the outside for both
// y-up FreeType and y-down DirectWrite paths.
void embolden(std::span<Point> points, std::span<const Contour> contours,
              float em, float dy_ratio, float bold_advance_x);

} // namespace outline
} // namespace sfh

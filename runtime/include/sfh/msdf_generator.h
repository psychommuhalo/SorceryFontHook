#pragma once

#include <cstdint>
#include <optional>
#include <vector>

struct IDWriteFontFace;

namespace sfh {

// Measure once per face. The result is the vertical / horizontal expansion ratio.
float measure_stem_ratio(IDWriteFontFace& face) noexcept;

struct MsdfBitmap {
    int left{}, top{}, width{}, height{};
    std::vector<uint8_t> rgba;
};

// Integer ink bounds in baseline-relative, downward-positive DWrite coordinates.
// Texel (0, 0) is (left-border, top-border). Row stride is (width+2*border)*4.
// RGB stores perpendicular distances and A Euclidean distance. Inside is >128,
// with a distance_range-wide transition from 0 to 255. Empty outlines succeed
// with zero bounds and an empty buffer. Calls on separate threads are independent.
// Synthetic bold expands the upright outline before shear. Pass a measured
// vertical/horizontal stem ratio and the extra advance in pixels to enable it.
std::optional<MsdfBitmap> generate_msdf(IDWriteFontFace& face, uint16_t glyph,
    float em, bool italic, int border, float distance_range,
    float bold_ratio = 0.f, float bold_advance_x = 0.f);

}

#pragma once

#include <cstdint>
#include <optional>
#include <vector>

struct IDWriteFontFace;

namespace sfh {

struct MsdfBitmap {
    int left{}, top{}, width{}, height{};
    std::vector<uint8_t> rgba;
};

// Integer ink bounds in baseline-relative, downward-positive DWrite coordinates.
// Texel (0, 0) is (left-border, top-border). Row stride is (width+2*border)*4.
// RGB stores perpendicular distances and A Euclidean distance. Inside is >128,
// with a distance_range-wide transition from 0 to 255. Empty outlines succeed
// with zero bounds and an empty buffer. Calls on separate threads are independent.
std::optional<MsdfBitmap> generate_msdf(IDWriteFontFace& face, uint16_t glyph,
    float em, bool italic, int border, float distance_range, bool parallel_rows = false);

}

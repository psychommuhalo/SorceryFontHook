#pragma once

#include <cstdint>
#include <span>
#include <vector>

namespace sfh {

enum class SdfEdtBackend { scalar, sse2, avx2, automatic };

SdfEdtBackend active_sdf_edt_backend() noexcept;

// Convert an even-sized, padded 2x coverage mask into a half-sized SDF.
// 128 is the contour. Values increase inward by 255 / pixel_range per output texel.
std::vector<std::uint8_t> make_sdf_edt(std::span<const std::uint8_t> coverage,
                                      int width, int height, float pixel_range = 6.0f,
                                      SdfEdtBackend backend = SdfEdtBackend::automatic);

}

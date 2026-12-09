#include "sfh/sdf_edt.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>

#if defined(_M_IX86) || defined(_M_X64) || defined(__i386__) || defined(__x86_64__)
#define SFH_EDT_X86 1
#include <immintrin.h>
#if defined(_MSC_VER)
#include <intrin.h>
#define SFH_EDT_SSE2 __declspec(noinline)
#define SFH_EDT_AVX2 __declspec(noinline)
#define SFH_EDT_INLINE_SSE2 __forceinline
#define SFH_EDT_INLINE_AVX2 __forceinline
#else
#define SFH_EDT_SSE2 __attribute__((target("sse2"), noinline))
#define SFH_EDT_AVX2 __attribute__((target("avx2"), noinline))
#define SFH_EDT_INLINE_SSE2 inline __attribute__((target("sse2"), always_inline))
#define SFH_EDT_INLINE_AVX2 inline __attribute__((target("avx2"), always_inline))
#endif
#endif

namespace sfh {
namespace {

constexpr auto infinity = std::numeric_limits<float>::infinity();
constexpr auto half_reciprocal_table = [] {
    std::array<float, 512> table{};
    for (std::size_t i = 1; i < table.size(); ++i) table[i] = 0.5f / static_cast<float>(i);
    return table;
}();

struct Scratch {
    std::vector<float> inside, outside, distances, site_costs, starts, large_reciprocals;
    std::vector<float> padded_column;
    std::vector<int> sites;
    std::vector<std::uint8_t> column;
};

// Felzenszwalb–Huttenlocher: keep only parabolas on the lower envelope.
void transform_line(float* line, int count, int* sites, float* site_costs,
                    float* starts, const float* half_reciprocal) {
    if (line[0] == 0.0f && std::all_of(line + 1, line + count, [](float f) { return f == 0.0f; })) return;
    int first = 0;
    while (first < count && line[first] == infinity) ++first;
    if (first == count) return;

    int last = 0;
    sites[0] = first;
    site_costs[0] = line[first];
    starts[0] = -infinity;
    for (int q = first + 1; q < count; ++q) {
        const float cost = line[q];
        if (cost == infinity) continue;
        const float middle = 0.5f * static_cast<float>(q);
        float start;
        for (;;) {
            const int p = sites[last];
            start = middle + 0.5f * static_cast<float>(p) +
                (cost - site_costs[last]) * half_reciprocal[q - p];
            if (start > starts[last]) break;
            --last;
        }
        sites[++last] = q;
        site_costs[last] = cost;
        starts[last] = start;
    }
    starts[last + 1] = infinity;
    int site = 0;
    for (int q = 0; q < count; ++q) {
        while (starts[site + 1] < static_cast<float>(q)) ++site;
        const float delta = static_cast<float>(q - sites[site]);
        line[q] = delta * delta + site_costs[site];
    }
}

constexpr auto make_seed_costs(bool toward_inside) {
    std::array<float, 256> result{};
    for (int alpha = 0; alpha < 256; ++alpha) {
        const float offset = std::max(0.0f, 0.5f - static_cast<float>(alpha) / 255.0f);
        result[toward_inside ? alpha : 255 - alpha] = alpha == 0 ? infinity : offset * offset;
    }
    return result;
}

void horizontal_distances(std::span<const std::uint8_t> coverage, int width, int height,
                          bool toward_inside, float* distances, float* line) {
    static constexpr auto ink_cost = make_seed_costs(true);
    static constexpr auto paper_cost = make_seed_costs(false);
    const auto& seed_cost = toward_inside ? ink_cost : paper_cost;
    const int empty = toward_inside ? 0 : 255;
    // Store the first pass transposed so the second pass reads consecutive texels.
    for (int y = 0; y < height; ++y) {
        const auto row = coverage.subspan(static_cast<std::size_t>(y) * width, width);
        // Every finite seed cost is <= 1/4, so only the closest site on each
        // side can win on the integer grid during this first pass.
        float delta = 0.0f;
        float cost = infinity;
        for (int x = 0; x < width; ++x) {
            if (row[x] != empty) {
                delta = 0.0f;
                cost = seed_cost[row[x]];
            }
            line[x] = delta * delta + cost;
            delta += 1.0f;
        }
        delta = 0.0f;
        cost = infinity;
        for (int x = width - 1; x >= 0; --x) {
            if (row[x] != empty) {
                delta = 0.0f;
                cost = seed_cost[row[x]];
            }
            distances[static_cast<std::size_t>(x) * height + y] = std::min(line[x], delta * delta + cost);
            delta += 1.0f;
        }
    }
}

float signed_distance(float inside, float outside) {
    // At least one field has a zero-cost seed at each source pixel.
    return outside != 0.0f ? std::sqrt(outside) : -std::sqrt(inside);
}

// The source grid is transposed. Encode one output column at a time, then the
// caller writes it in row-major atlas order. Divide by 8 for the 2x grid and 2x2 mean.
void encode_scalar(const float* inside, const float* outside, int stride,
                   int first, int count, float range, std::uint8_t* out) {
    for (int y = first; y < count; ++y) {
        const int i = y * 2;
        const float left = signed_distance(inside[i], outside[i]) +
            signed_distance(inside[i + 1], outside[i + 1]);
        const float right = signed_distance(inside[i + stride], outside[i + stride]) +
            signed_distance(inside[i + stride + 1], outside[i + stride + 1]);
        const float value = 128.0f + 31.875f * ((left + right) / range);
        out[y] = static_cast<std::uint8_t>(std::clamp(value, 0.0f, 255.0f));
    }
}

#if SFH_EDT_X86

// For a range <= 6, a source distance of 8 guarantees that all four samples
// in the 2x2 output cell saturate on the same side of the contour. Weighted
// Euclidean distance is 1-Lipschitz, and the cell diagonal is sqrt(2).
SFH_EDT_AVX2 void transform_bounded_avx2(float* field, int width, int height, float* scratch) {
    constexpr int radius = 8;
    constexpr float limit = radius * radius;
    std::fill_n(scratch, radius, limit);
    auto* source = scratch + radius;
    std::fill_n(source + height, radius, limit);
    const auto cap = _mm256_set1_ps(limit);
    for (int x = 0; x < width; ++x) {
        auto* column = field + static_cast<std::size_t>(x) * height;
        const auto first = column[0];
        if ((first == 0.0f || first == infinity) && column[height - 1] == first &&
            std::all_of(column + 1, column + height - 1, [first](float f) { return f == first; })) continue;
        std::copy_n(column, height, source);
        int y = 0;
        for (; y + 7 < height; y += 8) {
            auto best = _mm256_min_ps(cap, _mm256_loadu_ps(source + y));
            for (int d = 1; d < radius; ++d) {
                const auto nearest = _mm256_min_ps(_mm256_loadu_ps(source + y - d),
                                                    _mm256_loadu_ps(source + y + d));
                best = _mm256_min_ps(best, _mm256_add_ps(nearest, _mm256_set1_ps(static_cast<float>(d * d))));
            }
            _mm256_storeu_ps(column + y, best);
        }
        for (; y < height; ++y) {
            float best = std::min(limit, source[y]);
            for (int d = 1; d < radius; ++d) {
                best = std::min(best, std::min(source[y - d], source[y + d]) + static_cast<float>(d * d));
            }
            column[y] = best;
        }
    }
    _mm256_zeroupper();
}

SFH_EDT_INLINE_SSE2 __m128 signed_root_sse2(__m128 inside, __m128 outside) {
    const auto square = _mm_sub_ps(outside, inside);
    const auto sign = _mm_set1_ps(-0.0f);
    return _mm_or_ps(_mm_sqrt_ps(_mm_andnot_ps(sign, square)), _mm_and_ps(sign, square));
}

SFH_EDT_SSE2 void encode_sse2(const float* inside, const float* outside, int stride,
                              int count, float range, std::uint8_t* out) {
    const auto range4 = _mm_set1_ps(range);
    int y = 0;
    for (; y + 3 < count; y += 4) {
        const int i = 2 * y;
        const auto left0 = signed_root_sse2(_mm_loadu_ps(inside + i), _mm_loadu_ps(outside + i));
        const auto left1 = signed_root_sse2(_mm_loadu_ps(inside + i + 4), _mm_loadu_ps(outside + i + 4));
        const auto right0 = signed_root_sse2(_mm_loadu_ps(inside + i + stride), _mm_loadu_ps(outside + i + stride));
        const auto right1 = signed_root_sse2(_mm_loadu_ps(inside + i + stride + 4), _mm_loadu_ps(outside + i + stride + 4));
        const auto left = _mm_add_ps(_mm_shuffle_ps(left0, left1, _MM_SHUFFLE(2, 0, 2, 0)),
                                     _mm_shuffle_ps(left0, left1, _MM_SHUFFLE(3, 1, 3, 1)));
        const auto right = _mm_add_ps(_mm_shuffle_ps(right0, right1, _MM_SHUFFLE(2, 0, 2, 0)),
                                      _mm_shuffle_ps(right0, right1, _MM_SHUFFLE(3, 1, 3, 1)));
        const auto value = _mm_add_ps(_mm_set1_ps(128.0f), _mm_mul_ps(_mm_set1_ps(31.875f),
                                       _mm_div_ps(_mm_add_ps(left, right), range4)));
        const auto ints = _mm_cvttps_epi32(_mm_max_ps(_mm_setzero_ps(),
                                                     _mm_min_ps(value, _mm_set1_ps(255.0f))));
        const auto words = _mm_packs_epi32(ints, ints);
        const auto bytes = _mm_packus_epi16(words, words);
        const auto packed = _mm_cvtsi128_si32(bytes);
        std::copy_n(reinterpret_cast<const std::uint8_t*>(&packed), 4, out + y);
    }
    encode_scalar(inside, outside, stride, y, count, range, out);
}

SFH_EDT_INLINE_AVX2 __m256 signed_root_avx2(__m256 inside, __m256 outside) {
    const auto square = _mm256_sub_ps(outside, inside);
    const auto sign = _mm256_set1_ps(-0.0f);
    return _mm256_or_ps(_mm256_sqrt_ps(_mm256_andnot_ps(sign, square)), _mm256_and_ps(sign, square));
}

SFH_EDT_AVX2 void encode_avx2(const float* inside, const float* outside, int stride,
                              int count, float range, std::uint8_t* out) {
    const auto range8 = _mm256_set1_ps(range);
    int y = 0;
    for (; y + 7 < count; y += 8) {
        const int i = 2 * y;
        const auto left0 = signed_root_avx2(_mm256_loadu_ps(inside + i), _mm256_loadu_ps(outside + i));
        const auto left1 = signed_root_avx2(_mm256_loadu_ps(inside + i + 8), _mm256_loadu_ps(outside + i + 8));
        const auto right0 = signed_root_avx2(_mm256_loadu_ps(inside + i + stride), _mm256_loadu_ps(outside + i + stride));
        const auto right1 = signed_root_avx2(_mm256_loadu_ps(inside + i + stride + 8), _mm256_loadu_ps(outside + i + stride + 8));
        const auto left = _mm256_hadd_ps(left0, left1);
        const auto right = _mm256_hadd_ps(right0, right1);
        const auto value = _mm256_add_ps(_mm256_set1_ps(128.0f), _mm256_mul_ps(_mm256_set1_ps(31.875f),
                                          _mm256_div_ps(_mm256_add_ps(left, right), range8)));
        auto ints = _mm256_cvttps_epi32(_mm256_max_ps(_mm256_setzero_ps(),
                                                     _mm256_min_ps(value, _mm256_set1_ps(255.0f))));
        // hadd swaps the two middle pairs because AVX operates on separate 128-bit lanes.
        ints = _mm256_permute4x64_epi64(ints, _MM_SHUFFLE(3, 1, 2, 0));
        const auto words = _mm_packs_epi32(_mm256_castsi256_si128(ints), _mm256_extracti128_si256(ints, 1));
        _mm_storel_epi64(reinterpret_cast<__m128i*>(out + y), _mm_packus_epi16(words, words));
    }
    _mm256_zeroupper();
    encode_sse2(inside + 2 * y, outside + 2 * y, stride, count - y, range, out + y);
}

#endif

SdfEdtBackend detect_backend() noexcept {
#if SFH_EDT_X86 && defined(_MSC_VER)
    int registers[4]{};
    __cpuid(registers, 0);
    const int last_leaf = registers[0];
    if (last_leaf < 1) return SdfEdtBackend::scalar;
    __cpuid(registers, 1);
    const int avx_os = (1 << 27) | (1 << 28);
    const bool has_sse2 = (registers[3] & (1 << 26)) != 0;
    if (last_leaf >= 7 && (registers[2] & avx_os) == avx_os && (_xgetbv(0) & 6) == 6) {
        __cpuidex(registers, 7, 0);
        if ((registers[1] & (1 << 5)) != 0) return SdfEdtBackend::avx2;
    }
    if (has_sse2) return SdfEdtBackend::sse2;
#elif SFH_EDT_X86
    if (__builtin_cpu_supports("avx2")) return SdfEdtBackend::avx2;
    if (__builtin_cpu_supports("sse2")) return SdfEdtBackend::sse2;
#endif
    return SdfEdtBackend::scalar;
}

}

SdfEdtBackend active_sdf_edt_backend() noexcept {
    static const auto backend = detect_backend();
    return backend;
}

std::vector<std::uint8_t> make_sdf_edt(std::span<const std::uint8_t> coverage,
                                      int width, int height, float pixel_range,
                                      SdfEdtBackend backend) {
    if (width <= 0 || height <= 0 || (width % 2) || (height % 2) ||
        coverage.size() / width != static_cast<std::size_t>(height) || coverage.size() % width ||
        !std::isfinite(pixel_range) || pixel_range <= 0.0f) return {};

    thread_local Scratch scratch;
    scratch.inside.resize(coverage.size());
    scratch.outside.resize(coverage.size());
    scratch.distances.resize(width);
    horizontal_distances(coverage, width, height, true, scratch.inside.data(), scratch.distances.data());
    horizontal_distances(coverage, width, height, false, scratch.outside.data(), scratch.distances.data());

    using EncodeColumn = void (*)(const float*, const float*, int, int, float, std::uint8_t*);
    EncodeColumn encode = nullptr;
#if SFH_EDT_X86
    const auto available = active_sdf_edt_backend();
    backend = std::min(backend, available);
    if (backend == SdfEdtBackend::avx2) encode = encode_avx2;
    if (backend == SdfEdtBackend::sse2) encode = encode_sse2;
    if (backend == SdfEdtBackend::avx2 && pixel_range <= 6.0f) {
        scratch.padded_column.resize(static_cast<std::size_t>(height) + 16);
        transform_bounded_avx2(scratch.inside.data(), width, height, scratch.padded_column.data());
        transform_bounded_avx2(scratch.outside.data(), width, height, scratch.padded_column.data());
    } else
#else
    (void)backend;
#endif
    {
        scratch.sites.resize(height);
        scratch.starts.resize(static_cast<std::size_t>(height) + 1);
        scratch.site_costs.resize(height);
        const float* reciprocals = half_reciprocal_table.data();
        if (static_cast<std::size_t>(height) > half_reciprocal_table.size()) {
            const auto start = std::max(scratch.large_reciprocals.size(), std::size_t{1});
            if (static_cast<std::size_t>(height) > scratch.large_reciprocals.size()) {
                scratch.large_reciprocals.resize(height);
                for (auto i = start; i < static_cast<std::size_t>(height); ++i) {
                    scratch.large_reciprocals[i] = 0.5f / static_cast<float>(i);
                }
            }
            reciprocals = scratch.large_reciprocals.data();
        }
        for (auto* field : {scratch.inside.data(), scratch.outside.data()}) {
            for (int x = 0; x < width; ++x) {
                transform_line(field + static_cast<std::size_t>(x) * height, height, scratch.sites.data(),
                               scratch.site_costs.data(), scratch.starts.data(), reciprocals);
            }
        }
    }
    const int out_width = width / 2;
    const int out_height = height / 2;
    std::vector<std::uint8_t> sdf(coverage.size() / 4);
    scratch.column.resize(out_height);
    for (int x = 0; x < out_width; ++x) {
        const auto index = static_cast<std::size_t>(2 * x) * height;
        const auto* inside = scratch.inside.data() + index;
        const auto* outside = scratch.outside.data() + index;
        if (encode) encode(inside, outside, height, out_height, pixel_range, scratch.column.data());
        else encode_scalar(inside, outside, height, 0, out_height, pixel_range, scratch.column.data());
        for (int y = 0; y < out_height; ++y) sdf[static_cast<std::size_t>(y) * out_width + x] = scratch.column[y];
    }
    return sdf;
}

}

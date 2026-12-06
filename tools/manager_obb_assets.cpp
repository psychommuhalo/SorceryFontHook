#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include "manager_obb_assets.h"

#include "sfh/native_archive_io.h"
#include "sfh/obb_archive.h"

#include <windows.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <limits>
#include <unordered_map>

// Third-party public-domain BinomialLLC Crunch single-header transcoder.
// Source: https://github.com/BinomialLLC/crunch (Public Domain / Zlib-style).
#pragma warning(push, 0)
#include "../third_party/crn_decomp.h"
#pragma warning(pop)

namespace sfh::launcher {
namespace {

using Microsoft::WRL::ComPtr;
namespace fs = std::filesystem;

[[nodiscard]] std::uint8_t ClampByte(int v) noexcept {
    return static_cast<std::uint8_t>(v < 0 ? 0 : (v > 255 ? 255 : v));
}

void UnpackRgb565(std::uint16_t c, std::uint8_t& r, std::uint8_t& g, std::uint8_t& b) noexcept {
    r = static_cast<std::uint8_t>((((c >> 11) & 31) * 527 + 23) >> 6);
    g = static_cast<std::uint8_t>((((c >> 5) & 63) * 259 + 33) >> 6);
    b = static_cast<std::uint8_t>(((c & 31) * 527 + 23) >> 6);
}

void DecodeBcColorBlock(const std::uint8_t* block, bool is_dxt1,
                        std::uint8_t out_rgb[16][4]) noexcept {
    const std::uint16_t c0 = static_cast<std::uint16_t>(block[0] | (block[1] << 8));
    const std::uint16_t c1 = static_cast<std::uint16_t>(block[2] | (block[3] << 8));
    std::uint8_t pal[4][4]{};
    UnpackRgb565(c0, pal[0][2], pal[0][1], pal[0][0]);
    pal[0][3] = 255;
    UnpackRgb565(c1, pal[1][2], pal[1][1], pal[1][0]);
    pal[1][3] = 255;

    if (!is_dxt1 || c0 > c1) {
        for (int ch = 0; ch < 3; ++ch) {
            pal[2][ch] = static_cast<std::uint8_t>((2 * pal[0][ch] + pal[1][ch] + 1) / 3);
            pal[3][ch] = static_cast<std::uint8_t>((pal[0][ch] + 2 * pal[1][ch] + 1) / 3);
        }
        pal[2][3] = 255;
        pal[3][3] = 255;
    } else {
        for (int ch = 0; ch < 3; ++ch) {
            pal[2][ch] = static_cast<std::uint8_t>((pal[0][ch] + pal[1][ch]) / 2);
            pal[3][ch] = 0;
        }
        pal[2][3] = 255;
        pal[3][3] = 0;
    }

    const std::uint32_t bits = static_cast<std::uint32_t>(block[4]) |
                               (static_cast<std::uint32_t>(block[5]) << 8) |
                               (static_cast<std::uint32_t>(block[6]) << 16) |
                               (static_cast<std::uint32_t>(block[7]) << 24);
    for (int i = 0; i < 16; ++i) {
        const std::uint32_t idx = (bits >> (i * 2)) & 3u;
        std::memcpy(out_rgb[i], pal[idx], 4);
    }
}

void DecodeBc3AlphaBlock(const std::uint8_t* block, std::uint8_t out_a[16]) noexcept {
    std::uint8_t pal[8]{};
    pal[0] = block[0];
    pal[1] = block[1];
    if (pal[0] > pal[1]) {
        for (int i = 1; i <= 6; ++i) {
            pal[i + 1] = static_cast<std::uint8_t>(((7 - i) * pal[0] + i * pal[1] + 3) / 7);
        }
    } else {
        for (int i = 1; i <= 4; ++i) {
            pal[i + 1] = static_cast<std::uint8_t>(((5 - i) * pal[0] + i * pal[1] + 2) / 5);
        }
        pal[6] = 0;
        pal[7] = 255;
    }
    std::uint64_t bits = 0;
    for (int i = 0; i < 6; ++i) {
        bits |= static_cast<std::uint64_t>(block[2 + i]) << (i * 8);
    }
    for (int i = 0; i < 16; ++i) {
        out_a[i] = pal[(bits >> (i * 3)) & 7u];
    }
}

void DecodeDxtBlocksToBgra(const std::uint8_t* blocks, std::uint32_t width, std::uint32_t height,
                           std::uint32_t blocks_x, std::uint32_t blocks_y, bool is_dxt5,
                           std::vector<std::uint8_t>& bgra) {
    bgra.assign(static_cast<size_t>(width) * height * 4, 0);
    const std::uint32_t stride = is_dxt5 ? 16u : 8u;
    for (std::uint32_t by = 0; by < blocks_y; ++by) {
        for (std::uint32_t bx = 0; bx < blocks_x; ++bx) {
            const std::uint8_t* ptr = blocks + (static_cast<size_t>(by) * blocks_x + bx) * stride;
            std::uint8_t rgba[16][4]{};
            std::uint8_t alpha[16]{};
            if (is_dxt5) {
                DecodeBc3AlphaBlock(ptr, alpha);
                DecodeBcColorBlock(ptr + 8, false, rgba);
                for (int i = 0; i < 16; ++i) rgba[i][3] = alpha[i];
            } else {
                DecodeBcColorBlock(ptr, true, rgba);
            }
            for (int py = 0; py < 4; ++py) {
                const std::uint32_t y = by * 4 + py;
                if (y >= height) continue;
                for (int px = 0; px < 4; ++px) {
                    const std::uint32_t x = bx * 4 + px;
                    if (x >= width) continue;
                    std::memcpy(&bgra[(static_cast<size_t>(y) * width + x) * 4], rgba[py * 4 + px], 4);
                }
            }
        }
    }
}

bool ReadFileRange(const std::wstring& path, std::uint32_t offset, std::uint32_t size,
                   std::vector<std::uint8_t>& out) {
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                              nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER pos{};
    pos.QuadPart = offset;
    bool ok = SetFilePointerEx(file, pos, nullptr, FILE_BEGIN) != FALSE;
    if (ok) {
        out.resize(size);
        DWORD read{};
        ok = (size == 0) || (ReadFile(file, out.data(), size, &read, nullptr) != FALSE && read == size);
    }
    CloseHandle(file);
    return ok;
}

bool ReadObbEntryBytes(const std::wstring& obb_path, const installer::ObbEntry& entry,
                       const installer::ZlibApi* zlib, std::vector<std::uint8_t>& out) {
    std::vector<std::uint8_t> packed;
    if (!ReadFileRange(obb_path, entry.data_offset, entry.packed_size, packed)) return false;
    if (entry.original_size != 0 && entry.original_size != entry.packed_size && zlib) {
        std::vector<std::byte> decoded;
        if (zlib->decompress(std::as_bytes(std::span(packed)), entry.original_size, decoded)) {
            out.resize(decoded.size());
            std::memcpy(out.data(), decoded.data(), decoded.size());
            return true;
        }
    }
    out = std::move(packed);
    return true;
}

void ReadImgDisplaySize(const std::wstring& obb_path, const installer::ObbEntry& entry,
                        const installer::ZlibApi* zlib, int min_dimension,
                        std::uint32_t& width, std::uint32_t& height) {
    std::vector<std::uint8_t> bytes;
    std::int32_t vals[5]{};
    if (!ReadObbEntryBytes(obb_path, entry, zlib, bytes) || bytes.size() < sizeof(vals)) return;
    std::memcpy(vals, bytes.data(), sizeof(vals));
    if (vals[3] < min_dimension || vals[4] < min_dimension) return;
    width = static_cast<std::uint32_t>(vals[3]);
    height = static_cast<std::uint32_t>(vals[4]);
}

bool IsNumericStem(std::string_view name, std::string_view ext) {
    if (!name.ends_with(ext) || name.size() <= ext.size()) return false;
    const auto stem = name.substr(0, name.size() - ext.size());
    for (char ch : stem) {
        if (ch < '0' || ch > '9') return false;
    }
    return true;
}

// Bilinear resize of BGRA32, preserving the alpha representation.
DecodedImage ResizeBgra(const DecodedImage& src, std::uint32_t dst_w, std::uint32_t dst_h) {
    DecodedImage dst;
    dst.width = dst_w;
    dst.height = dst_h;
    dst.display_width = dst_w;
    dst.display_height = dst_h;
    dst.premultiplied = src.premultiplied;
    dst.pixels.resize(static_cast<size_t>(dst_w) * dst_h * 4);
    if (!src.valid() || dst_w == 0 || dst_h == 0) return dst;

    const float sx = static_cast<float>(src.width) / static_cast<float>(dst_w);
    const float sy = static_cast<float>(src.height) / static_cast<float>(dst_h);
    for (std::uint32_t y = 0; y < dst_h; ++y) {
        const float fy = std::max(0.0f, (static_cast<float>(y) + 0.5f) * sy - 0.5f);
        const std::uint32_t y0 = std::min(src.height - 1, static_cast<std::uint32_t>(fy));
        const std::uint32_t y1 = std::min(src.height - 1, y0 + 1);
        const float wy = fy - static_cast<float>(y0);
        for (std::uint32_t x = 0; x < dst_w; ++x) {
            const float fx = std::max(0.0f, (static_cast<float>(x) + 0.5f) * sx - 0.5f);
            const std::uint32_t x0 = std::min(src.width - 1, static_cast<std::uint32_t>(fx));
            const std::uint32_t x1 = std::min(src.width - 1, x0 + 1);
            const float wx = fx - static_cast<float>(x0);
            const std::uint8_t* p00 = &src.pixels[(static_cast<size_t>(y0) * src.width + x0) * 4];
            const std::uint8_t* p10 = &src.pixels[(static_cast<size_t>(y0) * src.width + x1) * 4];
            const std::uint8_t* p01 = &src.pixels[(static_cast<size_t>(y1) * src.width + x0) * 4];
            const std::uint8_t* p11 = &src.pixels[(static_cast<size_t>(y1) * src.width + x1) * 4];
            std::uint8_t* out = &dst.pixels[(static_cast<size_t>(y) * dst_w + x) * 4];
            for (int c = 0; c < 4; ++c) {
                const float top = p00[c] * (1.0f - wx) + p10[c] * wx;
                const float bot = p01[c] * (1.0f - wx) + p11[c] * wx;
                out[c] = ClampByte(static_cast<int>(std::lround(top * (1.0f - wy) + bot * wy)));
            }
        }
    }
    return dst;
}

// Fast 3-pass separable box blur approximating a true Gaussian blur (r ~ 7..9px).
void BoxBlurRgb(std::vector<std::uint8_t>& bgra, int w, int h, int radius) {
    if (radius <= 0 || w <= 0 || h <= 0) return;
    std::vector<std::uint8_t> tmp(bgra.size());
    const int diam = radius * 2 + 1;
    for (int pass = 0; pass < 3; ++pass) {
        // Horizontal
        for (int y = 0; y < h; ++y) {
            int sum[3]{};
            for (int kx = -radius; kx <= radius; ++kx) {
                const int sx = std::clamp(kx, 0, w - 1);
                const auto* p = &bgra[(static_cast<size_t>(y) * w + sx) * 4];
                sum[0] += p[0]; sum[1] += p[1]; sum[2] += p[2];
            }
            for (int x = 0; x < w; ++x) {
                auto* dst = &tmp[(static_cast<size_t>(y) * w + x) * 4];
                dst[0] = static_cast<std::uint8_t>(sum[0] / diam);
                dst[1] = static_cast<std::uint8_t>(sum[1] / diam);
                dst[2] = static_cast<std::uint8_t>(sum[2] / diam);
                dst[3] = 255;
                const int rem = std::clamp(x - radius, 0, w - 1);
                const int add = std::clamp(x + radius + 1, 0, w - 1);
                const auto* pr = &bgra[(static_cast<size_t>(y) * w + rem) * 4];
                const auto* pa = &bgra[(static_cast<size_t>(y) * w + add) * 4];
                sum[0] += pa[0] - pr[0];
                sum[1] += pa[1] - pr[1];
                sum[2] += pa[2] - pr[2];
            }
        }
        // Vertical
        for (int x = 0; x < w; ++x) {
            int sum[3]{};
            for (int ky = -radius; ky <= radius; ++ky) {
                const int sy = std::clamp(ky, 0, h - 1);
                const auto* p = &tmp[(static_cast<size_t>(sy) * w + x) * 4];
                sum[0] += p[0]; sum[1] += p[1]; sum[2] += p[2];
            }
            for (int y = 0; y < h; ++y) {
                auto* dst = &bgra[(static_cast<size_t>(y) * w + x) * 4];
                dst[0] = static_cast<std::uint8_t>(sum[0] / diam);
                dst[1] = static_cast<std::uint8_t>(sum[1] / diam);
                dst[2] = static_cast<std::uint8_t>(sum[2] / diam);
                dst[3] = 255;
                const int rem = std::clamp(y - radius, 0, h - 1);
                const int add = std::clamp(y + radius + 1, 0, h - 1);
                const auto* pr = &tmp[(static_cast<size_t>(rem) * w + x) * 4];
                const auto* pa = &tmp[(static_cast<size_t>(add) * w + x) * 4];
                sum[0] += pa[0] - pr[0];
                sum[1] += pa[1] - pr[1];
                sum[2] += pa[2] - pr[2];
            }
        }
    }
}

constexpr int kShadowBlurPasses = 3;

void BoxBlurAlpha(std::vector<float>& alpha, int width, int height, int radius) {
    if (radius == 0) return;
    std::vector<float> tmp(alpha.size());
    const float scale = 1.0f / static_cast<float>(radius * 2 + 1);
    const auto blur_line = [radius, scale](const float* src, float* dst, int length, size_t stride) {
        float sum = 0.0f;
        for (int i = 0; i <= radius; ++i) sum += src[static_cast<size_t>(i) * stride];
        for (int i = 0; i < length; ++i) {
            dst[static_cast<size_t>(i) * stride] = sum * scale;
            if (i >= radius) sum -= src[static_cast<size_t>(i - radius) * stride];
            if (i < length - radius - 1) sum += src[static_cast<size_t>(i + radius + 1) * stride];
        }
    };
    for (int pass = 0; pass < kShadowBlurPasses; ++pass) {
        for (int y = 0; y < height; ++y) {
            const size_t row = static_cast<size_t>(y) * width;
            blur_line(alpha.data() + row, tmp.data() + row, width, 1);
        }
        for (int x = 0; x < width; ++x) {
            blur_line(tmp.data() + x, alpha.data() + x, height, static_cast<size_t>(width));
        }
    }
}

float SmoothStep(float edge0, float edge1, float x) noexcept {
    const float t = std::clamp((x - edge0) / (edge1 - edge0), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

// Build the 320x320 dark-inked, Gaussian-blurred, radial-feathered circular map bitmap from S1_map.crn.
bool BuildFeatheredMapFromCrn(std::span<const std::uint8_t> crn_bytes, DecodedImage& out) {
    // Decode mip level 1 (2048x2048 from 4096x4096) for crisp detail & fast load (~15ms).
    DecodedImage mip;
    if (!DecodeCrunchToBgra(crn_bytes, 1, mip) || mip.width < 1024 || mip.height < 1024) return false;

    // Crop the wooden bridge / river bend / crossroads patch (1520..1980, 2060..2520 in 4096 space).
    const float scale = static_cast<float>(mip.width) / 4096.0f;
    const int cx0 = std::clamp(static_cast<int>(std::lround(1520.0f * scale)), 0, static_cast<int>(mip.width) - 4);
    const int cy0 = std::clamp(static_cast<int>(std::lround(2060.0f * scale)), 0, static_cast<int>(mip.height) - 4);
    const int cw = std::clamp(static_cast<int>(std::lround(460.0f * scale)), 4, static_cast<int>(mip.width) - cx0);
    const int ch = std::clamp(static_cast<int>(std::lround(460.0f * scale)), 4, static_cast<int>(mip.height) - cy0);

    DecodedImage cropped;
    cropped.width = static_cast<std::uint32_t>(cw);
    cropped.height = static_cast<std::uint32_t>(ch);
    cropped.pixels.resize(static_cast<size_t>(cw) * ch * 4);

    // Composite RGBA over woodblock dark ink (R=18, G=14, B=10) matching Sorcery!'s map shader!
    for (int y = 0; y < ch; ++y) {
        for (int x = 0; x < cw; ++x) {
            const auto* s = &mip.pixels[(static_cast<size_t>(cy0 + y) * mip.width + (cx0 + x)) * 4];
            auto* d = &cropped.pixels[(static_cast<size_t>(y) * cw + x) * 4];
            const int a = s[3];
            const int inv = 255 - a;
            d[0] = static_cast<std::uint8_t>((s[0] * a + 10 * inv) / 255);  // B
            d[1] = static_cast<std::uint8_t>((s[1] * a + 14 * inv) / 255);  // G
            d[2] = static_cast<std::uint8_t>((s[2] * a + 18 * inv) / 255);  // R
            d[3] = 255;
        }
    }

    constexpr int S = 320;
    DecodedImage sharp = ResizeBgra(cropped, S, S);
    DecodedImage blurred = sharp;
    BoxBlurRgb(blurred.pixels, S, S, 7);

    out.width = S;
    out.height = S;
    out.display_width = S;
    out.display_height = S;
    out.premultiplied = true;
    out.pixels.resize(static_cast<size_t>(S) * S * 4);

    const float half = S * 0.5f;
    for (int y = 0; y < S; ++y) {
        for (int x = 0; x < S; ++x) {
            const float dx = (static_cast<float>(x) + 0.5f - half) / half;
            const float dy = (static_cast<float>(y) + 0.5f - half) / half;
            const float r = std::hypot(dx, dy);

            // Outer Gaussian halo alpha & inner crisp core alpha (matches prototype v8 buildFeatheredMapCache!)
            const float a_out = (1.0f - SmoothStep(0.42f, 0.98f, r)) * 0.92f;
            const float a_in  = 1.0f - SmoothStep(0.38f, 0.84f, r);

            const auto* pb = &blurred.pixels[(static_cast<size_t>(y) * S + x) * 4];
            const auto* ps = &sharp.pixels[(static_cast<size_t>(y) * S + x) * 4];
            auto* dst = &out.pixels[(static_cast<size_t>(y) * S + x) * 4];

            // Porter-Duff source-over: sharp(a_in) OVER blurred(a_out) in premultiplied space
            const float a_tot = a_in + a_out * (1.0f - a_in);
            for (int c = 0; c < 3; ++c) {
                const float premul = ps[c] * a_in + pb[c] * a_out * (1.0f - a_in);
                dst[c] = ClampByte(static_cast<int>(std::lround(premul)));
            }
            dst[3] = ClampByte(static_cast<int>(std::lround(a_tot * 255.0f)));
        }
    }
    return true;
}

}  // namespace

bool DecodeWicImage(std::span<const std::uint8_t> encoded, bool premultiply, DecodedImage& out) {
    if (encoded.empty()) return false;
    ComPtr<IWICImagingFactory> factory;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(&factory)))) {
        return false;
    }
    ComPtr<IWICStream> stream;
    if (FAILED(factory->CreateStream(&stream))) return false;
    if (FAILED(stream->InitializeFromMemory(const_cast<BYTE*>(encoded.data()),
                                            static_cast<DWORD>(encoded.size())))) {
        return false;
    }
    ComPtr<IWICBitmapDecoder> decoder;
    if (FAILED(factory->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnLoad,
                                                &decoder))) {
        return false;
    }
    ComPtr<IWICBitmapFrameDecode> frame;
    if (FAILED(decoder->GetFrame(0, &frame))) return false;
    UINT w = 0, h = 0;
    if (FAILED(frame->GetSize(&w, &h)) || w == 0 || h == 0) return false;

    ComPtr<IWICFormatConverter> converter;
    if (FAILED(factory->CreateFormatConverter(&converter))) return false;
    const auto target_fmt = premultiply ? GUID_WICPixelFormat32bppPBGRA : GUID_WICPixelFormat32bppBGRA;
    if (FAILED(converter->Initialize(frame.Get(), target_fmt, WICBitmapDitherTypeNone, nullptr, 0.0,
                                     WICBitmapPaletteTypeCustom))) {
        return false;
    }

    out.width = w;
    out.height = h;
    out.display_width = w;
    out.display_height = h;
    out.premultiplied = premultiply;
    out.pixels.resize(static_cast<size_t>(w) * h * 4);
    const UINT stride = w * 4;
    if (FAILED(converter->CopyPixels(nullptr, stride, static_cast<UINT>(out.pixels.size()),
                                     out.pixels.data()))) {
        out = {};
        return false;
    }
    return true;
}

bool LoadModuleRcData(unsigned int resource_id, std::span<const std::uint8_t>& out) {
    const HMODULE mod = GetModuleHandleW(nullptr);
    HRSRC res = FindResourceW(mod, MAKEINTRESOURCEW(resource_id), MAKEINTRESOURCEW(10));  // RT_RCDATA
    if (!res) return false;
    HGLOBAL mem = LoadResource(mod, res);
    if (!mem) return false;
    const DWORD size = SizeofResource(mod, res);
    const void* ptr = LockResource(mem);
    if (!ptr || size == 0) return false;
    out = {static_cast<const std::uint8_t*>(ptr), size};
    return true;
}

bool DecodeCrunchToBgra(std::span<const std::uint8_t> crn_bytes, std::uint32_t preferred_level,
                        DecodedImage& out) {
    if (crn_bytes.size() < 20) return false;
    if (crn_bytes[0] != 'H' || crn_bytes[1] != 'x') {
        return DecodeWicImage(crn_bytes, false, out);
    }

    crnd::crn_texture_info tex_info{};
    if (!crnd::crnd_get_texture_info(crn_bytes.data(), static_cast<crnd::uint32>(crn_bytes.size()), &tex_info)) {
        return false;
    }
    if (tex_info.m_levels == 0 || tex_info.m_faces == 0) return false;
    const crnd::uint32 level = std::min<crnd::uint32>(preferred_level, tex_info.m_levels - 1);

    crnd::crn_level_info lvl_info{};
    if (!crnd::crnd_get_level_info(crn_bytes.data(), static_cast<crnd::uint32>(crn_bytes.size()),
                                   level, &lvl_info)) {
        return false;
    }
    const auto fundamental = crnd::crnd_get_fundamental_dxt_format(lvl_info.m_format);
    const bool is_dxt5 = (fundamental == cCRNFmtDXT5);
    const bool is_dxt1 = (fundamental == cCRNFmtDXT1);
    if (!is_dxt5 && !is_dxt1) return false;

    crnd::crnd_unpack_context ctx = crnd::crnd_unpack_begin(
        crn_bytes.data(), static_cast<crnd::uint32>(crn_bytes.size()));
    if (!ctx) return false;

    const std::uint32_t row_pitch = lvl_info.m_blocks_x * lvl_info.m_bytes_per_block;
    const std::uint32_t dst_size = row_pitch * lvl_info.m_blocks_y;
    std::vector<std::uint8_t> dxt_blocks(dst_size);
    void* dst_ptr = dxt_blocks.data();
    const bool unpacked = crnd::crnd_unpack_level(ctx, &dst_ptr, dst_size, row_pitch, level);
    crnd::crnd_unpack_end(ctx);
    if (!unpacked) return false;

    out.width = lvl_info.m_width;
    out.height = lvl_info.m_height;
    out.display_width = lvl_info.m_width;
    out.display_height = lvl_info.m_height;
    out.premultiplied = false;
    DecodeDxtBlocksToBgra(dxt_blocks.data(), lvl_info.m_width, lvl_info.m_height,
                          lvl_info.m_blocks_x, lvl_info.m_blocks_y, is_dxt5, out.pixels);
    return true;
}

void PremultiplyBgraInPlace(DecodedImage& img) {
    if (!img.valid() || img.premultiplied) return;
    for (size_t i = 0; i < img.pixels.size(); i += 4) {
        const unsigned int a = img.pixels[i + 3];
        img.pixels[i + 0] = static_cast<std::uint8_t>((img.pixels[i + 0] * a + 127) / 255);
        img.pixels[i + 1] = static_cast<std::uint8_t>((img.pixels[i + 1] * a + 127) / 255);
        img.pixels[i + 2] = static_cast<std::uint8_t>((img.pixels[i + 2] * a + 127) / 255);
    }
    img.premultiplied = true;
}

void BakeSoftAlphaShadow(DecodedImage& img, int pad_px, int blur_radius,
                         int offset_x, int offset_y, float peak_alpha) {
    if (!img.valid() || pad_px < 0 || blur_radius < 0 || !std::isfinite(peak_alpha)) return;

    // Keep the full blur support before shifting and clipping it to the output.
    const std::int64_t halo = static_cast<std::int64_t>(blur_radius) * kShadowBlurPasses;
    const std::int64_t max_margin = 2 * std::max<std::int64_t>(pad_px, halo);
    const std::int64_t max_width = img.width + max_margin;
    const std::int64_t max_height = img.height + max_margin;
    if (max_width > std::numeric_limits<int>::max() || max_height > std::numeric_limits<int>::max() ||
        static_cast<std::uint64_t>(max_width * max_height) > img.pixels.max_size() / 4) return;

    const int src_width = static_cast<int>(img.width);
    const int src_height = static_cast<int>(img.height);
    const int mask_width = src_width + static_cast<int>(2 * halo);
    const int mask_height = src_height + static_cast<int>(2 * halo);
    const int width = src_width + 2 * pad_px;
    const int height = src_height + 2 * pad_px;
    std::vector<float> alpha(static_cast<size_t>(mask_width) * mask_height);
    for (int y = 0; y < src_height; ++y) {
        const size_t src_row = static_cast<size_t>(y) * src_width * 4;
        const size_t mask_row = static_cast<size_t>(y + halo) * mask_width + static_cast<size_t>(halo);
        for (int x = 0; x < src_width; ++x) {
            alpha[mask_row + x] = static_cast<float>(img.pixels[src_row + static_cast<size_t>(x) * 4 + 3]);
        }
    }
    BoxBlurAlpha(alpha, mask_width, mask_height, blur_radius);

    std::vector<std::uint8_t> pixels(static_cast<size_t>(width) * height * 4);
    PremultiplyBgraInPlace(img);
    const float opacity = std::clamp(peak_alpha, 0.0f, 1.0f) / 255.0f;
    constexpr std::uint8_t transparent[4]{};
    constexpr float shadow_bgr[] = {10.0f, 18.0f, 26.0f};
    for (int y = 0; y < height; ++y) {
        const int sy = y - pad_px;
        const std::int64_t my = sy + halo - offset_y;
        for (int x = 0; x < width; ++x) {
            const int sx = x - pad_px;
            const std::int64_t mx = sx + halo - offset_x;
            const auto* src = transparent;
            if (sx >= 0 && sx < src_width && sy >= 0 && sy < src_height) {
                src = &img.pixels[(static_cast<size_t>(sy) * src_width + sx) * 4];
            }
            float shadow_alpha = 0.0f;
            if (mx >= 0 && mx < mask_width && my >= 0 && my < mask_height) {
                shadow_alpha = alpha[static_cast<size_t>(my) * mask_width + static_cast<size_t>(mx)] * opacity;
            }
            const float visible_shadow = shadow_alpha * (1.0f - src[3] / 255.0f);
            auto* dst = &pixels[(static_cast<size_t>(y) * width + x) * 4];
            for (int c = 0; c < 3; ++c) {
                dst[c] = ClampByte(static_cast<int>(std::lround(src[c] + shadow_bgr[c] * visible_shadow)));
            }
            dst[3] = ClampByte(static_cast<int>(std::lround(src[3] + 255.0f * visible_shadow)));
        }
    }
    img.width = static_cast<std::uint32_t>(width);
    img.height = static_cast<std::uint32_t>(height);
    img.pixels = std::move(pixels);
}

void LoadObbAssetBundle(const std::wstring& game_root, ObbAssetBundle& bundle) {
    bundle = {};
    const fs::path root(game_root);
    installer::ZlibApi zlib;
    std::wstring zlib_err;
    const bool has_zlib = zlib.load(root / L"zlib1.dll", false, zlib_err);
    const installer::ZlibApi* zlib_ptr = has_zlib ? &zlib : nullptr;

    // 1. common.obb UI assets
    const std::wstring common_path = (root / L"common.obb").wstring();
    if (const auto common = installer::inspect_obb(common_path); common.ok) {
        std::unordered_map<std::string, const installer::ObbEntry*> by_name;
        by_name.reserve(common.entries.size());
        for (const auto& e : common.entries) by_name.emplace(e.name, &e);

        auto load_ui = [&](const char* name, std::uint32_t mip_lvl, DecodedImage& dst) {
            const auto it = by_name.find(name);
            if (it == by_name.end()) return;
            std::vector<std::uint8_t> bytes;
            if (!ReadObbEntryBytes(common_path, *it->second, zlib_ptr, bytes)) return;
            if (DecodeCrunchToBgra(bytes, mip_lvl, dst)) PremultiplyBgraInPlace(dst);
        };
        auto load_flag = [&](const char* texture, const char* metadata, DecodedImage& flag) {
            load_ui(texture, 1, flag);
            const auto it = by_name.find(metadata);
            if (flag.valid() && it != by_name.end()) {
                ReadImgDisplaySize(common_path, *it->second, zlib_ptr, 1,
                                   flag.display_width, flag.display_height);
            }
        };
        load_flag("choice-flag-left.ktx", "choice-flag-left.img", bundle.flag_left);
        load_flag("choice-flag-right.ktx", "choice-flag-right.img", bundle.flag_right);
        load_ui("canvas1.ktx", 1, bundle.linen_scrap);
        if (bundle.linen_scrap.valid()) {
            constexpr int pad = 12;
            bundle.linen_scrap_pad_x_ratio = pad / static_cast<float>(bundle.linen_scrap.width);
            bundle.linen_scrap_pad_y_ratio = pad / static_cast<float>(bundle.linen_scrap.height);
            BakeSoftAlphaShadow(bundle.linen_scrap, pad, 4, 0, 2, 0.18f);
        }
        load_ui("canvas-highlight.ktx", 1, bundle.canvas_highlight);
        load_ui("stitches.ktx", 0, bundle.stitches);
        load_ui("dice-info-bar-bg.ktx", 0, bundle.toggle_track);
        load_ui("dice-info-bar-unit.ktx", 0, bundle.gem_blue);
        load_ui("dice-info-bar-unit-opp.ktx", 0, bundle.gem_red);
        load_ui("dice-info-bar-unit-used.ktx", 0, bundle.gem_off);
        load_ui("time-widget-ring.ktx", 0, bundle.brass_ring);
        load_ui("dot.ktx", 0, bundle.gold_medallion);
        load_ui("red-button.ktx", 0, bundle.red_seal);
        load_ui("red-button-highlight.ktx", 0, bundle.red_seal_hi);
        load_ui("settings-menu-item-separator.png", 0, bundle.separator);
        constexpr std::array spellbook_entries{
            "spellbook-04-left.ktx", "spellbook-05-right.ktx",
            "spellbook-06-left.ktx", "spellbook-07-right.ktx",
            "spellbook-11-left.ktx", "spellbook-13-right.ktx",
        };
        for (size_t i = 0; i < spellbook_entries.size(); ++i) {
            load_ui(spellbook_entries[i], 1, bundle.spellbook_pages[i]);
        }
    }

    // 2. s1.obb map + monster catalog & s2.obb monster catalog
    for (const wchar_t* obb_name : {L"s1.obb", L"s2.obb"}) {
        const std::wstring obb_path = (root / obb_name).wstring();
        const auto inspected = installer::inspect_obb(obb_path);
        if (!inspected.ok) continue;

        std::unordered_map<std::string, const installer::ObbEntry*> by_name;
        by_name.reserve(inspected.entries.size());
        for (const auto& e : inspected.entries) by_name.emplace(e.name, &e);

        if (std::wstring_view(obb_name) == L"s1.obb") {
            const auto map_it = by_name.find("S1_map.crn");
            if (map_it != by_name.end()) {
                std::vector<std::uint8_t> map_bytes;
                if (ReadObbEntryBytes(obb_path, *map_it->second, zlib_ptr, map_bytes)) {
                    BuildFeatheredMapFromCrn(map_bytes, bundle.feathered_map);
                }
            }
        }

        for (const auto& e : inspected.entries) {
            if (!IsNumericStem(e.name, ".ktx")) continue;
            const std::string img_name = e.name.substr(0, e.name.size() - 4) + ".img";
            std::uint32_t dw = 700, dh = 1180;
            const auto img_it = by_name.find(img_name);
            if (img_it != by_name.end() && img_it->second->packed_size >= 20) {
                ReadImgDisplaySize(obb_path, *img_it->second, zlib_ptr, 65, dw, dh);
            }
            bundle.monsters.push_back(MonsterRef{
                obb_path, e.name, e.data_offset, e.packed_size, e.original_size, dw, dh
            });
        }
    }
}

bool LoadMonsterImage(const MonsterRef& ref, const std::wstring& game_root, DecodedImage& out) {
    installer::ZlibApi zlib;
    std::wstring err;
    const bool has_zlib = zlib.load(fs::path(game_root) / L"zlib1.dll", false, err);
    installer::ObbEntry entry{};
    entry.name = ref.ktx_entry;
    entry.data_offset = ref.ktx_offset;
    entry.packed_size = ref.ktx_packed_size;
    entry.original_size = ref.ktx_original_size;

    std::vector<std::uint8_t> bytes;
    if (!ReadObbEntryBytes(ref.obb_path, entry, has_zlib ? &zlib : nullptr, bytes)) return false;
    // Decode mip 1 (512x512 or 512x1024) — super fast (<5ms) & matches our 683x1024 page!
    if (!DecodeCrunchToBgra(bytes, 1, out)) return false;
    out.display_width = ref.display_width ? ref.display_width : out.width;
    out.display_height = ref.display_height ? ref.display_height : out.height;
    return true;
}

bool ComposeLinearBurnMonsterPage(const DecodedImage& leaf_right_straight, const DecodedImage& monster,
                                  bool is_left_page, DecodedImage& out_premultiplied) {
    if (!leaf_right_straight.valid()) return false;
    const std::uint32_t W = leaf_right_straight.width;
    const std::uint32_t H = leaf_right_straight.height;

    DecodedImage page;
    page.width = W;
    page.height = H;
    page.display_width = W;
    page.display_height = H;
    page.premultiplied = false;
    page.pixels.resize(static_cast<size_t>(W) * H * 4);

    // Copy leaf (mirrored horizontally for left pages)
    for (std::uint32_t y = 0; y < H; ++y) {
        for (std::uint32_t x = 0; x < W; ++x) {
            const std::uint32_t sx = is_left_page ? (W - 1 - x) : x;
            std::memcpy(&page.pixels[(static_cast<size_t>(y) * W + x) * 4],
                        &leaf_right_straight.pixels[(static_cast<size_t>(y) * W + sx) * 4], 4);
        }
    }

    if (monster.valid()) {
        // Fit un-squashed monster (display_width : display_height) inside inner carved border!
        const int box_x = static_cast<int>(std::lround(W * (is_left_page ? 0.205f : 0.145f)));
        const int box_y = static_cast<int>(std::lround(H * 0.135f));
        const int box_w = static_cast<int>(std::lround(W * 0.650f));
        const int box_h = static_cast<int>(std::lround(H * 0.720f));
        const float aspect = static_cast<float>(monster.display_width) /
                             std::max(1.0f, static_cast<float>(monster.display_height));
        int dw = box_w;
        int dh = static_cast<int>(std::lround(static_cast<float>(dw) / aspect));
        if (dh > box_h) {
            dh = box_h;
            dw = static_cast<int>(std::lround(static_cast<float>(dh) * aspect));
        }
        dw = std::max(8, dw);
        dh = std::max(8, dh);
        const int dx = box_x + (box_w - dw) / 2;
        const int dy = box_y + (box_h - dh) / 2;

        const DecodedImage fitted = ResizeBgra(monster, static_cast<std::uint32_t>(dw),
                                               static_cast<std::uint32_t>(dh));
        for (int y = 0; y < dh; ++y) {
            const int py = dy + y;
            if (py < 0 || py >= static_cast<int>(H)) continue;
            const float fy = std::min({1.0f, y / 4.0f, (dh - 1 - y) / 4.0f});
            for (int x = 0; x < dw; ++x) {
                const int px = dx + x;
                if (px < 0 || px >= static_cast<int>(W)) continue;
                const float fx = std::min({1.0f, x / 4.0f, (dw - 1 - x) / 4.0f});
                const float alpha = fx * fy;
                const auto* ms = &fitted.pixels[(static_cast<size_t>(y) * dw + x) * 4];
                auto* bd = &page.pixels[(static_cast<size_t>(py) * W + px) * 4];
                // Exact Linear Burn with subtle paper-white lift (1.07x) matching prototype v8!
                for (int c = 0; c < 3; ++c) {
                    const int lifted = std::min(255, static_cast<int>(std::lround(ms[c] * 1.07f)));
                    const int burned = std::max(0, static_cast<int>(bd[c]) + lifted - 255);
                    bd[c] = ClampByte(static_cast<int>(std::lround(bd[c] * (1.0f - alpha) + burned * alpha)));
                }
            }
        }
    }

    PremultiplyBgraInPlace(page);
    out_premultiplied = std::move(page);
    return true;
}

bool ComposeSpellbookLeafPage(const DecodedImage& leaf_right_straight, const DecodedImage& spell_page,
                              bool is_left_page, DecodedImage& out_premultiplied) {
    constexpr int width = 683, height = 1024;
    constexpr int art_width = 644, art_height = 997, art_top = 14;
    if (!leaf_right_straight.valid() || leaf_right_straight.width != width ||
        leaf_right_straight.height != height || !spell_page.valid()) return false;

    DecodedImage premultiplied_art;
    if (!spell_page.premultiplied) {
        premultiplied_art = spell_page;
        PremultiplyBgraInPlace(premultiplied_art);
    }
    const DecodedImage fitted = ResizeBgra(spell_page.premultiplied ? spell_page : premultiplied_art,
                                           art_width, art_height);
    const int art_left = is_left_page ? width - art_width : 0;
    DecodedImage page;
    page.width = page.display_width = width;
    page.height = page.display_height = height;
    page.premultiplied = true;
    page.pixels.resize(static_cast<size_t>(width) * height * 4);

    constexpr std::uint8_t transparent[4]{};
    for (int y = 0; y < height; ++y) {
        const size_t row = static_cast<size_t>(y) * width;
        const int art_y = y - art_top;
        for (int x = 0; x < width; ++x) {
            const int leaf_x = is_left_page ? width - 1 - x : x;
            const auto* leaf = &leaf_right_straight.pixels[(row + leaf_x) * 4];
            const int art_x = x - art_left;
            const auto* art = transparent;
            if (art_x >= 0 && art_x < art_width && art_y >= 0 && art_y < art_height) {
                art = &fitted.pixels[(static_cast<size_t>(art_y) * art_width + art_x) * 4];
            }

            auto* dst = &page.pixels[(row + x) * 4];
            dst[3] = leaf[3];
            // Composite the artwork over the paper before applying the leaf's coverage.
            for (int c = 0; c < 3; ++c) {
                const int color = art[c] + (leaf[c] * (255 - art[3]) + 127) / 255;
                dst[c] = static_cast<std::uint8_t>((color * leaf[3] + 127) / 255);
            }
        }
    }
    out_premultiplied = std::move(page);
    return true;
}

}  // namespace sfh::launcher

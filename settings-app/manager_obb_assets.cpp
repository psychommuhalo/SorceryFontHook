#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include "launcher_manager_resource_ids.h"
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
#include <memory>
#include <mutex>
#include <unordered_map>

// Third-party public-domain BinomialLLC Crunch single-header transcoder.
// Source: https://github.com/BinomialLLC/crunch (Public Domain / Zlib-style).
#pragma warning(push, 0)
#include "third_party/crn_decomp.h"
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
                           std::uint32_t blocks_x, bool is_dxt5, std::vector<std::uint8_t>& bgra) {
    bgra.assign(static_cast<size_t>(width) * height * 4, 0);
    const std::uint32_t stride = is_dxt5 ? 16u : 8u;
    for (std::uint32_t by = 0; by * 4 < height; ++by) {
        for (std::uint32_t bx = 0; bx * 4 < width; ++bx) {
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
                if (y >= height) break;
                for (int px = 0; px < 4; ++px) {
                    const std::uint32_t x = bx * 4 + px;
                    if (x >= width) break;
                    std::memcpy(&bgra[(static_cast<size_t>(y) * width + x) * 4], rgba[py * 4 + px], 4);
                }
            }
        }
    }
}

struct ObbFile {
    HANDLE handle;
    explicit ObbFile(const std::wstring& path)
        : handle(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                             nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr)) {}
    ~ObbFile() { if (handle != INVALID_HANDLE_VALUE) CloseHandle(handle); }
    ObbFile(const ObbFile&) = delete;
    ObbFile& operator=(const ObbFile&) = delete;
};

bool ReadFileRange(HANDLE file, std::uint32_t offset, std::uint32_t size,
                   std::vector<std::uint8_t>& out) {
    if (file == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER pos{};
    pos.QuadPart = offset;
    bool ok = SetFilePointerEx(file, pos, nullptr, FILE_BEGIN) != FALSE;
    if (ok) {
        out.resize(size);
        DWORD read{};
        ok = (size == 0) || (ReadFile(file, out.data(), size, &read, nullptr) != FALSE && read == size);
    }
    return ok;
}

bool ReadObbEntryBytes(HANDLE file, const installer::ObbEntry& entry,
                       const installer::ZlibApi* zlib, std::vector<std::uint8_t>& out) {
    std::vector<std::uint8_t> packed;
    if (!ReadFileRange(file, entry.data_offset, entry.packed_size, packed)) return false;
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

void ReadImgDisplaySize(HANDLE file, const installer::ObbEntry& entry,
                        const installer::ZlibApi* zlib, int min_dimension,
                        std::uint32_t& width, std::uint32_t& height) {
    std::vector<std::uint8_t> bytes;
    std::int32_t vals[5]{};
    if (!ReadObbEntryBytes(file, entry, zlib, bytes) || bytes.size() < sizeof(vals)) return;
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
    constexpr std::uint32_t unit = 1U << 12;
    struct Column { std::uint32_t first, second, weight; };
    std::vector<Column> columns;
    columns.reserve(dst_w);
    for (std::uint32_t x = 0; x < dst_w; ++x) {
        const float fx = std::max(0.0f, (static_cast<float>(x) + 0.5f) * sx - 0.5f);
        const auto x0 = std::min(src.width - 1, static_cast<std::uint32_t>(fx));
        columns.push_back({x0, std::min(src.width - 1, x0 + 1),
                           static_cast<std::uint32_t>((fx - static_cast<float>(x0)) * unit + 0.5f)});
    }
    for (std::uint32_t y = 0; y < dst_h; ++y) {
        const float fy = std::max(0.0f, (static_cast<float>(y) + 0.5f) * sy - 0.5f);
        const std::uint32_t y0 = std::min(src.height - 1, static_cast<std::uint32_t>(fy));
        const std::uint32_t y1 = std::min(src.height - 1, y0 + 1);
        const auto wy = static_cast<std::uint32_t>((fy - static_cast<float>(y0)) * unit + 0.5f);
        for (std::uint32_t x = 0; x < dst_w; ++x) {
            const auto [x0, x1, wx] = columns[x];
            const std::uint8_t* p00 = &src.pixels[(static_cast<size_t>(y0) * src.width + x0) * 4];
            const std::uint8_t* p10 = &src.pixels[(static_cast<size_t>(y0) * src.width + x1) * 4];
            const std::uint8_t* p01 = &src.pixels[(static_cast<size_t>(y1) * src.width + x0) * 4];
            const std::uint8_t* p11 = &src.pixels[(static_cast<size_t>(y1) * src.width + x1) * 4];
            std::uint8_t* out = &dst.pixels[(static_cast<size_t>(y) * dst_w + x) * 4];
            for (int c = 0; c < 4; ++c) {
                const auto top = p00[c] * (unit - wx) + p10[c] * wx;
                const auto bot = p01[c] * (unit - wx) + p11[c] * wx;
                out[c] = static_cast<std::uint8_t>((top * (unit - wy) + bot * wy + unit * unit / 2) >> 24);
            }
        }
    }
    return dst;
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

}  // namespace

bool DecodeWicImage(std::span<const std::uint8_t> encoded, bool premultiply, DecodedImage& out,
                    IWICImagingFactory* factory) {
    if (encoded.empty()) return false;
    ComPtr<IWICImagingFactory> local_factory;
    if (!factory) {
        if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                    IID_PPV_ARGS(&local_factory)))) return false;
        factory = local_factory.Get();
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

    out.width = out.display_width = lvl_info.m_width;
    out.height = out.display_height = lvl_info.m_height;
    out.premultiplied = false;
    DecodeDxtBlocksToBgra(dxt_blocks.data(), out.width, out.height,
                          lvl_info.m_blocks_x, is_dxt5, out.pixels);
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

namespace {

const installer::ZlibApi* MonsterZlib(const fs::path& root) {
    static std::mutex mutex;
    static std::unique_ptr<installer::ZlibApi> zlib;
    const std::lock_guard lock(mutex);
    if (!zlib) {
        auto api = std::make_unique<installer::ZlibApi>();
        std::wstring error;
        if (api->load(root / L"zlib1.dll", false, error)) zlib = std::move(api);
    }
    return zlib.get();
}

void AppendStoryMonsters(const fs::path& root, const wchar_t* archive,
                         std::vector<MonsterRef>& catalog) {
    const auto path = (root / archive).lexically_normal().wstring();
    static std::mutex mutex;
    static std::unordered_map<std::wstring, std::vector<MonsterRef>> indexes;
    const std::lock_guard lock(mutex);
    if (const auto cached = indexes.find(path); cached != indexes.end()) {
        catalog.insert(catalog.end(), cached->second.begin(), cached->second.end());
        return;
    }

    const auto inspected = installer::inspect_obb(path);
    if (!inspected.ok) return;
    const ObbFile file(path);
    if (file.handle == INVALID_HANDLE_VALUE) return;
    const auto* zlib = MonsterZlib(root);
    std::unordered_map<std::string_view, const installer::ObbEntry*> by_name;
    by_name.reserve(inspected.entries.size());
    for (const auto& entry : inspected.entries) by_name.emplace(entry.name, &entry);
    std::vector<MonsterRef> monsters;
    for (const auto& entry : inspected.entries) {
        if (!IsNumericStem(entry.name, ".ktx")) continue;
        const auto metadata = by_name.find(entry.name.substr(0, entry.name.size() - 4) + ".img");
        std::uint32_t width = 700, height = 1180;
        if (metadata != by_name.end() && metadata->second->packed_size >= 20)
            ReadImgDisplaySize(file.handle, *metadata->second, zlib, 65, width, height);
        monsters.push_back({path, entry.name, entry.data_offset, entry.packed_size,
                            entry.original_size, width, height});
    }
    const auto& indexed = indexes.emplace(path, std::move(monsters)).first->second;
    catalog.insert(catalog.end(), indexed.begin(), indexed.end());
}

ComPtr<IWICImagingFactory> CreateWicFactory() {
    ComPtr<IWICImagingFactory> factory;
    CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory));
    return factory;
}

bool LoadEmbeddedPng(unsigned int id, IWICImagingFactory* factory, DecodedImage& image) {
    std::span<const std::uint8_t> bytes;
    return LoadModuleRcData(id, bytes) && DecodeWicImage(bytes, true, image, factory);
}

}  // namespace

void LoadHomePngs(ObbAssetBundle& bundle) {
    const auto wic = CreateWicFactory();
    if (!wic) return;
    if (LoadEmbeddedPng(IDR_SFH_FLAG_LEFT, wic.Get(), bundle.flag_left)) {
        bundle.flag_left.display_width = 399;
        bundle.flag_left.display_height = 276;
    }
    if (LoadEmbeddedPng(IDR_SFH_FLAG_RIGHT, wic.Get(), bundle.flag_right)) {
        bundle.flag_right.display_width = 468;
        bundle.flag_right.display_height = 274;
    }
    if (LoadEmbeddedPng(IDR_SFH_LINEN_SCRAP, wic.Get(), bundle.linen_scrap)) {
        // The 512x256 linen was exported with a 12-pixel shadow margin on each side.
        bundle.linen_scrap.display_width = 512;
        bundle.linen_scrap.display_height = 256;
        bundle.linen_scrap_pad_x_ratio = 12.0f / 512.0f;
        bundle.linen_scrap_pad_y_ratio = 12.0f / 256.0f;
    }
    LoadEmbeddedPng(IDR_SFH_BRASS_RING, wic.Get(), bundle.brass_ring);
    LoadEmbeddedPng(IDR_SFH_GOLD_MEDALLION, wic.Get(), bundle.gold_medallion);
    LoadEmbeddedPng(IDR_SFH_RED_SEAL, wic.Get(), bundle.red_seal);
    LoadEmbeddedPng(IDR_SFH_RED_SEAL_HI, wic.Get(), bundle.red_seal_hi);
    LoadEmbeddedPng(IDR_SFH_SEPARATOR, wic.Get(), bundle.separator);
    LoadEmbeddedPng(IDR_SFH_FEATHERED_MAP, wic.Get(), bundle.feathered_map);
}

void LoadSettingsPngs(ObbAssetBundle& bundle) {
    const auto wic = CreateWicFactory();
    if (!wic) return;
    LoadEmbeddedPng(IDR_SFH_CANVAS_HIGHLIGHT, wic.Get(), bundle.canvas_highlight);
    LoadEmbeddedPng(IDR_SFH_STITCHES, wic.Get(), bundle.stitches);
    LoadEmbeddedPng(IDR_SFH_TOGGLE_TRACK, wic.Get(), bundle.toggle_track);
    LoadEmbeddedPng(IDR_SFH_GEM_BLUE, wic.Get(), bundle.gem_blue);
    LoadEmbeddedPng(IDR_SFH_GEM_OFF, wic.Get(), bundle.gem_off);
}

void LoadObbMonsterCatalog(const std::wstring& game_root, ObbAssetBundle& bundle) {
    if (game_root.empty() || !bundle.monsters.empty()) return;
    const auto root = fs::absolute(game_root);
    std::vector<MonsterRef> monsters;
    AppendStoryMonsters(root, L"s1.obb", monsters);
    AppendStoryMonsters(root, L"s2.obb", monsters);
    bundle.monsters = std::move(monsters);
}

void LoadSpellbookPngs(ObbAssetBundle& bundle) {
    const auto wic = CreateWicFactory();
    if (!wic) return;
    constexpr std::array ids{
        IDR_SFH_SPELLBOOK_04_LEFT, IDR_SFH_SPELLBOOK_05_RIGHT,
        IDR_SFH_SPELLBOOK_06_LEFT, IDR_SFH_SPELLBOOK_07_RIGHT,
        IDR_SFH_SPELLBOOK_11_LEFT, IDR_SFH_SPELLBOOK_13_RIGHT,
    };
    for (std::size_t i = 0; i < ids.size(); ++i) {
        std::span<const std::uint8_t> bytes;
        if (LoadModuleRcData(ids[i], bytes)) {
            DecodeWicImage(bytes, true, bundle.spellbook_pages[i], wic.Get());
        }
    }
}

bool LoadMonsterImage(const MonsterRef& ref, const std::wstring& game_root, DecodedImage& out) {
    installer::ObbEntry entry{};
    entry.name = ref.ktx_entry;
    entry.data_offset = ref.ktx_offset;
    entry.packed_size = ref.ktx_packed_size;
    entry.original_size = ref.ktx_original_size;

    std::vector<std::uint8_t> bytes;
    const ObbFile file(ref.obb_path);
    if (file.handle == INVALID_HANDLE_VALUE) return false;
    const auto* zlib = !game_root.empty() && entry.original_size && entry.original_size != entry.packed_size
        ? MonsterZlib(fs::absolute(game_root)) : nullptr;
    if (!ReadObbEntryBytes(file.handle, entry, zlib, bytes)) return false;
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
            const int fy = std::min({4, y, dh - 1 - y});
            for (int x = 0; x < dw; ++x) {
                const int px = dx + x;
                if (px < 0 || px >= static_cast<int>(W)) continue;
                const int alpha = std::min({4, x, dw - 1 - x}) * fy;
                const auto* ms = &fitted.pixels[(static_cast<size_t>(y) * dw + x) * 4];
                auto* bd = &page.pixels[(static_cast<size_t>(py) * W + px) * 4];
                // Exact Linear Burn with subtle paper-white lift (1.07x) matching prototype v8!
                for (int c = 0; c < 3; ++c) {
                    const int lifted = std::min(255, (ms[c] * 107 + 50) / 100);
                    const int burned = std::max(0, static_cast<int>(bd[c]) + lifted - 255);
                    bd[c] = static_cast<std::uint8_t>((bd[c] * (16 - alpha) + burned * alpha + 8) / 16);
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
    constexpr std::uint32_t width = 683, height = 1024;
    if (!leaf_right_straight.valid() || leaf_right_straight.width != width ||
        leaf_right_straight.height != height || !spell_page.valid() ||
        spell_page.width != width || spell_page.height != height) return false;

    DecodedImage page;
    page.width = page.display_width = width;
    page.height = page.display_height = height;
    page.premultiplied = true;
    page.pixels.resize(static_cast<size_t>(width) * height * 4);

    for (std::uint32_t y = 0; y < height; ++y) {
        const size_t row = static_cast<size_t>(y) * width;
        for (std::uint32_t x = 0; x < width; ++x) {
            const auto leaf_x = is_left_page ? width - 1 - x : x;
            const auto alpha = leaf_right_straight.pixels[(row + leaf_x) * 4 + 3];
            const auto* color = &spell_page.pixels[(row + x) * 4];
            auto* dst = &page.pixels[(row + x) * 4];
            dst[3] = alpha;
            for (int c = 0; c < 3; ++c) {
                dst[c] = static_cast<std::uint8_t>((color[c] * alpha + 127) / 255);
            }
        }
    }
    out_premultiplied = std::move(page);
    return true;
}

}  // namespace sfh::launcher

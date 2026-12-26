#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include "manager_pack_import.h"
#include "launcher_manager_ui.h"

#include <windows.h>

#include "manager_overlay_ops.h"
#include "sfh/native_archive_io.h"
#include "sfh/native_json.h"

#include <array>
#include <cstdint>
#include <fstream>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace sfh::launcher {
namespace {

namespace fs = std::filesystem;
using installer::ZlibApi;
using PackFiles = std::map<std::string, std::string, std::less<>>;

constexpr std::size_t kMaxFileBytes = 64U * 1024U * 1024U;
constexpr std::size_t kMaxOverlayBytes = 128U * 1024U * 1024U;
constexpr std::size_t kMaxTotalImportBytes = 256U * 1024U * 1024U;
constexpr std::size_t kMaxImportFiles = 2048U;
constexpr std::size_t kMaxZipBytes = 128U * 1024U * 1024U;

constexpr auto kUpdateManifest = "update.manifest.json";
constexpr auto kInstalledUpdateManifest = "localization/update.manifest.json";
constexpr auto locale_overlay_path = "localization/locale.sfhpak";
constexpr std::string_view kTextures = "localization/textures/";
constexpr auto kUpdatePrompt = L"请导入作者发布的权威译文更新包（LocaleUpdate.zip）";

[[nodiscard]] std::uint16_t ReadLe16(const std::uint8_t* p) noexcept {
    return static_cast<std::uint16_t>(p[0] | (static_cast<std::uint16_t>(p[1]) << 8));
}

[[nodiscard]] std::uint32_t ReadLe32(const std::uint8_t* p) noexcept {
    return static_cast<std::uint32_t>(p[0]) |
           (static_cast<std::uint32_t>(p[1]) << 8) |
           (static_cast<std::uint32_t>(p[2]) << 16) |
           (static_cast<std::uint32_t>(p[3]) << 24);
}

enum class LocalePakFormat { invalid, legacy, current };

[[nodiscard]] LocalePakFormat CheckLocalePakDirectory(std::string_view pak) noexcept {
    // SFHPAK01 layout matches compiler/packager/locale_pak.py and the runtime reader.
    constexpr std::size_t header_size = 16;
    constexpr std::size_t entry_size = 24;
    constexpr auto invalid = LocalePakFormat::invalid;
    if (pak.size() < header_size || pak.size() > kMaxOverlayBytes || !pak.starts_with("SFHPAK01")) return invalid;

    const auto* bytes = reinterpret_cast<const std::uint8_t*>(pak.data());
    const auto count = ReadLe32(bytes + 8);
    const auto data_start = ReadLe32(bytes + 12);
    if (count > 4096) return invalid;
    std::size_t key_cursor = header_size + count * entry_size;
    if (key_cursor > data_start || data_start > pak.size()) return invalid;

    const auto align_payload = [](std::size_t offset) { return (offset + 15) & ~std::size_t{15}; };
    std::size_t data_cursor = data_start;
    std::size_t decoded_total = 0;
    std::string_view previous_key;
    bool has_ui_strings = false;
    for (std::size_t index = 0; index < count; ++index) {
        const auto* row = bytes + header_size + index * entry_size;
        const auto key_offset = ReadLe32(row);
        const auto key_size = ReadLe32(row + 4);
        const auto offset = ReadLe32(row + 8);
        const auto stored_size = ReadLe32(row + 12);
        const auto size = ReadLe32(row + 16);
        const auto codec = ReadLe32(row + 20);
        if (key_offset != key_cursor || !key_size || key_size > 255 || key_size > data_start - key_cursor ||
            offset != align_payload(data_cursor) || offset > pak.size() ||
            !stored_size || stored_size > pak.size() - offset || !size || size > kMaxOverlayBytes - decoded_total) {
            return invalid;
        }
        const auto key = pak.substr(key_offset, key_size);
        if (key <= previous_key || codec > 1 || (codec == 0 && stored_size != size) ||
            (codec == 1 && key.ends_with(".inkcontent"))) return invalid;

        has_ui_strings |= key == "ui-strings.tsv";
        previous_key = key;
        key_cursor += key_size;
        data_cursor = offset + stored_size;
        decoded_total += size;
    }
    if (data_start != align_payload(key_cursor) || data_cursor != pak.size()) return invalid;
    return has_ui_strings ? LocalePakFormat::current : LocalePakFormat::legacy;
}

[[nodiscard]] std::uint32_t ZipCrc32(std::string_view payload) noexcept {
    static constexpr auto table = [] {
        std::array<std::uint32_t, 256> values{};
        for (std::uint32_t index = 0; index < values.size(); ++index) {
            auto crc = index;
            for (int bit = 0; bit < 8; ++bit) {
                crc = (crc >> 1) ^ (0xedb88320u & (0u - (crc & 1u)));
            }
            values[index] = crc;
        }
        return values;
    }();
    std::uint32_t crc = 0xffffffffu;
    for (const unsigned char byte : payload) {
        crc = (crc >> 8) ^ table[(crc ^ byte) & 0xffu];
    }
    return ~crc;
}

[[nodiscard]] std::wstring AsciiLower(std::wstring_view text) {
    std::wstring out(text);
    for (wchar_t& ch : out) {
        if (ch >= L'A' && ch <= L'Z') ch = static_cast<wchar_t>(ch + (L'a' - L'A'));
    }
    return out;
}

[[nodiscard]] bool DecodeZipEntryName(std::string_view raw, bool is_utf8, std::wstring& out) {
    if (raw.empty()) return false;
    if (is_utf8) {
        out = Utf8ToWide(raw);
        return !out.empty();
    }
    const int n = MultiByteToWideChar(CP_ACP, 0, raw.data(), static_cast<int>(raw.size()), nullptr, 0);
    if (n <= 0) return false;
    out.assign(static_cast<std::size_t>(n), L'\0');
    return MultiByteToWideChar(CP_ACP, 0, raw.data(), static_cast<int>(raw.size()), out.data(), n) == n;
}

[[nodiscard]] bool SplitSafeRelativePath(std::wstring_view raw, std::vector<std::wstring>& parts) {
    parts.clear();
    if (raw.empty()) return false;
    if (raw.starts_with(L'/') || raw.starts_with(L'\\')) return false;
    if (raw.size() >= 2 && raw[1] == L':') return false;

    std::size_t pos = 0;
    while (pos < raw.size()) {
        const std::size_t sep = raw.find_first_of(L"/\\", pos);
        const std::wstring_view comp = (sep == std::wstring_view::npos) ? raw.substr(pos) : raw.substr(pos, sep - pos);
        pos = (sep == std::wstring_view::npos) ? raw.size() : sep + 1;
        if (comp.empty() || comp.back() == L'.' || comp.back() == L' ') return false;
        for (wchar_t ch : comp) {
            if (ch < 32 || ch == L':' || ch == L'*' || ch == L'?' || ch == L'"' || ch == L'<' || ch == L'>' || ch == L'|') {
                return false;
            }
        }
        parts.emplace_back(comp);
    }
    return !parts.empty();
}

std::string PackPath(const std::vector<std::wstring>& parts) {
    if (parts.size() == 1 && parts.front() == L"update.manifest.json") return kUpdateManifest;
    if (parts.front() != L"localization") return {};
    const bool texture = parts.size() == 3 && parts[1] == L"textures" &&
        (parts.back().ends_with(L".png") || parts.back().ends_with(L".ktx"));
    if (parts.size() != 2 && !texture) return {};
    std::string relative;
    for (const auto& part : parts) {
        if (!relative.empty()) relative += '/';
        for (wchar_t ch : part) {
            if (ch > 0x7e) return {};
            relative += static_cast<char>(ch);
        }
    }
    if (relative == locale_overlay_path || texture) return relative;
    return {};
}

bool ReadRegularFileBytes(const fs::path& path, std::size_t max_bytes, std::string& out, std::wstring& error) {
    std::error_code ec;
    const auto st = fs::symlink_status(path, ec);
    if (ec || !fs::is_regular_file(st) || fs::is_symlink(st)) {
        error = L"无法读取普通文件：" + path.wstring();
        return false;
    }
    const auto sz = fs::file_size(path, ec);
    if (ec || sz > max_bytes) {
        error = L"文件体积超出允许范围：" + path.wstring();
        return false;
    }
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        error = L"无法打开文件：" + path.wstring();
        return false;
    }
    out.resize(static_cast<std::size_t>(sz));
    if (!out.empty() && !in.read(out.data(), static_cast<std::streamsize>(out.size()))) {
        error = L"读取文件不完整：" + path.wstring();
        return false;
    }
    return true;
}

bool CollectFromZip(const fs::path& zip_path, const fs::path& game_root, const fs::path& zlib_override,
                    PackFiles& out, std::wstring& error, const PackImportProgress& progress) {
    if (progress) progress(PackImportStage::extract, 0.0);
    std::string raw;
    if (!ReadRegularFileBytes(zip_path, kMaxZipBytes, raw, error)) return false;
    const auto* bytes = reinterpret_cast<const std::uint8_t*>(raw.data());
    const std::size_t len = raw.size();
    if (len < 22) {
        error = L"无效的 ZIP 文件。";
        return false;
    }

    // Locate End of Central Directory (EOCD) scanning backward up to 65557 bytes.
    const std::size_t min_pos = (len > 65557) ? (len - 65557) : 0;
    std::size_t eocd = std::string::npos;
    for (std::size_t p = len - 22;; --p) {
        if (ReadLe32(bytes + p) == 0x06054b50u) {
            const std::uint16_t comment_len = ReadLe16(bytes + p + 20);
            if (p + 22 + comment_len == len) {
                eocd = p;
                break;
            }
        }
        if (p == min_pos) break;
    }
    if (eocd == std::string::npos) {
        error = L"无法解析 ZIP 目录结构。";
        return false;
    }

    const std::uint16_t total_entries = ReadLe16(bytes + eocd + 10);
    const std::uint32_t cd_size = ReadLe32(bytes + eocd + 12);
    const std::uint32_t cd_offset = ReadLe32(bytes + eocd + 16);
    if (static_cast<std::uint64_t>(cd_offset) + cd_size > eocd || total_entries > kMaxImportFiles * 4) {
        error = L"ZIP 中央目录范围无效。";
        return false;
    }

    std::optional<ZlibApi> inflater;
    const auto load_zlib = [&](const fs::path& path) {
        std::wstring load_error;
        if (inflater.emplace().load(path, false, load_error)) return true;
        inflater.reset();
        return false;
    };
    const auto ensure_inflater = [&]() {
        if (inflater || (!zlib_override.empty() && load_zlib(fs::absolute(zlib_override))) ||
            load_zlib(game_root / L"zlib1.dll")) return true;
        wchar_t exe_buf[MAX_PATH]{};
        const auto length = GetModuleFileNameW(nullptr, exe_buf, MAX_PATH);
        return length != 0 && length < MAX_PATH &&
            load_zlib(fs::path(exe_buf).parent_path() / L"zlib1.dll");
    };

    std::size_t total_unpacked = 0;
    std::size_t pos = cd_offset;
    for (std::uint16_t idx = 0; idx < total_entries; ++idx) {
        if (pos + 46 > cd_offset + cd_size || ReadLe32(bytes + pos) != 0x02014b50u) {
            error = L"ZIP 中央目录条目损坏。";
            return false;
        }
        const std::uint16_t flags = ReadLe16(bytes + pos + 8);
        const std::uint16_t method = ReadLe16(bytes + pos + 10);
        const std::uint32_t crc = ReadLe32(bytes + pos + 16);
        const std::uint32_t comp_size = ReadLe32(bytes + pos + 20);
        const std::uint32_t uncomp_size = ReadLe32(bytes + pos + 24);
        const std::uint16_t name_len = ReadLe16(bytes + pos + 28);
        const std::uint16_t extra_len = ReadLe16(bytes + pos + 30);
        const std::uint16_t comment_len = ReadLe16(bytes + pos + 32);
        const std::uint32_t lfh_offset = ReadLe32(bytes + pos + 42);
        if (pos + 46 + name_len + extra_len + comment_len > cd_offset + cd_size) {
            error = L"ZIP 条目长度越界。";
            return false;
        }
        const std::string_view raw_name(reinterpret_cast<const char*>(bytes + pos + 46), name_len);
        pos += 46 + name_len + extra_len + comment_len;

        std::wstring entry_name;
        if (!DecodeZipEntryName(raw_name, (flags & 0x0800u) != 0, entry_name) &&
            !DecodeZipEntryName(raw_name, false, entry_name)) {
            error = L"ZIP 条目路径无效。";
            return false;
        }
        std::vector<std::wstring> parts;
        if (!SplitSafeRelativePath(entry_name, parts)) {
            error = L"ZIP 内包含非法路径：" + entry_name;
            return false;
        }
        const bool is_directory = raw_name.ends_with('/') || raw_name.ends_with('\\');
        const auto relative = is_directory ? std::string{} : PackPath(parts);
        if ((flags & 0x0001u) != 0) {
            error = L"不支持加密的 ZIP 压缩包。";
            return false;
        }
        const auto file_limit = relative == locale_overlay_path ? kMaxOverlayBytes : kMaxFileBytes;
        if ((!relative.empty() && out.size() >= kMaxImportFiles) || uncomp_size > file_limit ||
            total_unpacked + uncomp_size > kMaxTotalImportBytes) {
            error = L"汉化包内文件数量或总大小超出限制。";
            return false;
        }

        if (static_cast<std::uint64_t>(lfh_offset) + 30 > cd_offset ||
            ReadLe32(bytes + lfh_offset) != 0x04034b50u) {
            error = L"ZIP 本地文件头损坏。";
            return false;
        }
        const std::uint16_t lfh_name_len = ReadLe16(bytes + lfh_offset + 26);
        const std::uint16_t lfh_extra_len = ReadLe16(bytes + lfh_offset + 28);
        const std::uint64_t data_off = static_cast<std::uint64_t>(lfh_offset) + 30 + lfh_name_len + lfh_extra_len;
        if (data_off + comp_size > cd_offset) {
            error = L"ZIP 条目数据区越界。";
            return false;
        }

        std::string decoded;
        std::string_view payload;
        if (method == 0) {
            if (comp_size != uncomp_size) {
                error = L"ZIP Stored 条目长度不一致。";
                return false;
            }
            payload = std::string_view(raw).substr(static_cast<std::size_t>(data_off), comp_size);
        } else if (method == 8) {
            if (!ensure_inflater()) {
                error = L"缺少 zlib1.dll，无法解压 Deflate 压缩的汉化包。";
                return false;
            }
            decoded.resize(uncomp_size);
            if (!native_archive_io::zlib_inflate_raw(*inflater,
                    std::as_bytes(std::span(bytes + data_off, comp_size)),
                    std::as_writable_bytes(std::span(decoded)))) {
                error = L"ZIP 条目解压失败或内容损坏。";
                return false;
            }
            payload = decoded;
        } else {
            error = L"不支持的 ZIP 压缩算法（仅支持 Stored 与 Deflate）。";
            return false;
        }

        if (ZipCrc32(payload) != crc ||
            ((flags & 0x0008u) == 0 && ReadLe32(bytes + lfh_offset + 14) != crc)) {
            error = L"ZIP CRC32 校验失败：" + entry_name;
            return false;
        }
        total_unpacked += payload.size();
        if (!relative.empty()) {
            if (method == 0) decoded.assign(payload);
            if (!out.emplace(relative, std::move(decoded)).second) {
                error = L"更新包内存在重复路径：" + fs::path(relative).wstring();
                return false;
            }
        }
        if (progress && idx + 1 < total_entries)
            progress(PackImportStage::extract, static_cast<double>(idx + 1) / static_cast<double>(total_entries));
    }
    if (pos != cd_offset + cd_size) {
        error = L"ZIP 中央目录条目数量无效。";
        return false;
    }
    if (progress) progress(PackImportStage::extract, 1.0);
    return true;
}

bool CollectFromDirectory(const fs::path& dir_path, PackFiles& out, std::wstring& error,
                          const PackImportProgress& progress) {
    if (progress) progress(PackImportStage::read, 0.0);
    std::error_code ec;
    const auto localization = dir_path / L"localization";
    if (!fs::exists(localization)) return true;
    std::vector<std::pair<std::string, fs::path>> sources;
    const auto update_manifest = dir_path / kUpdateManifest;
    if (fs::exists(update_manifest)) sources.emplace_back(kUpdateManifest, update_manifest);
    for (auto it = fs::recursive_directory_iterator(localization, fs::directory_options::none, ec);
         !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
        const auto st = it->symlink_status(ec);
        if (ec || fs::is_symlink(st) || !fs::is_regular_file(st)) continue;
        const auto rel = it->path().lexically_relative(dir_path).generic_wstring();
        std::vector<std::wstring> parts;
        if (!SplitSafeRelativePath(rel, parts)) continue;
        const auto relative = PackPath(parts);
        if (relative.empty()) continue;
        if (sources.size() >= kMaxImportFiles) {
            error = L"导入目录内的文件数量超出限制。";
            return false;
        }
        sources.emplace_back(relative, it->path());
    }
    if (ec) {
        error = L"遍历导入目录失败。";
        return false;
    }
    std::size_t total_bytes = 0;
    std::size_t files_read = 0;
    for (const auto& [relative, path] : sources) {
        std::string payload;
        const auto file_limit = relative == locale_overlay_path ? kMaxOverlayBytes : kMaxFileBytes;
        if (!ReadRegularFileBytes(path, file_limit, payload, error)) return false;
        if (total_bytes + payload.size() > kMaxTotalImportBytes) {
            error = L"导入目录总大小超出限制。";
            return false;
        }
        total_bytes += payload.size();
        out.emplace(relative, std::move(payload));
        ++files_read;
        if (progress) progress(PackImportStage::read, static_cast<double>(files_read) / static_cast<double>(sources.size()));
    }
    return true;
}

}  // namespace

bool IsCurrentLocalePak(std::string_view pak) noexcept {
    return CheckLocalePakDirectory(pak) == LocalePakFormat::current;
}

PackImportResult ImportLocalizationPack(const std::filesystem::path& game_root,
                                        const std::filesystem::path& source_path,
                                        const std::filesystem::path& zlib_path_override,
                                        const PackImportProgress& progress) {
    PackImportResult result;
    if (game_root.empty() || !game_root.is_absolute()) {
        result.error = L"游戏目录路径无效。";
        return result;
    }
    std::error_code ec;
    const auto st = fs::symlink_status(source_path, ec);
    if (ec || !fs::exists(st) || fs::is_symlink(st)) {
        result.error = L"所选汉化包路径不存在或无效。";
        return result;
    }

    try {
        PackFiles files;
        if (fs::is_directory(st)) {
            if (!CollectFromDirectory(source_path, files, result.error, progress)) return result;
        } else if (fs::is_regular_file(st) && AsciiLower(source_path.extension().wstring()) == L".zip") {
            if (!CollectFromZip(source_path, game_root, zlib_path_override, files, result.error, progress)) return result;
        }
        const auto overlay = files.find(locale_overlay_path);
        if (overlay == files.end()) {
            result.error = kUpdatePrompt;
            return result;
        }
        const auto receipt = files.find(kUpdateManifest);
        if (receipt == files.end()) {
            result.error = L"译文更新包缺少 update.manifest.json。";
            return result;
        }
        const auto& text = receipt->second;
        const auto json = text.size() <= 256u * 1024 ? native_json::parse_json(text, result.error) : std::nullopt;
        std::string version;
        if (!json || !native_json::string_member(*json, "version", version, result.error) || version.empty()) {
            result.error = L"译文更新包的 update.manifest.json 缺少有效版本。";
            return result;
        }
        const auto format = CheckLocalePakDirectory(overlay->second);
        if (format == LocalePakFormat::invalid) {
            result.error = L"译文更新包的 locale.sfhpak 格式无效。";
            return result;
        }
        if (format == LocalePakFormat::legacy) {
            result.error = L"该译文更新包为旧版格式，与当前程序不兼容，已保留现有译文。";
            return result;
        }

        std::vector<std::pair<fs::path, std::string>> artifacts;
        artifacts.reserve(files.size());
        for (auto& [relative, content] : files) {
            if (relative.starts_with(kTextures))
                artifacts.emplace_back("mods/textures/zh/" + relative.substr(kTextures.size()), std::move(content));
        }
        artifacts.emplace_back(locale_overlay_path, std::move(overlay->second));
        artifacts.emplace_back(kInstalledUpdateManifest, std::move(receipt->second));
        std::function<void(double)> write_progress;
        if (progress) write_progress = [&progress](double fraction) { progress(PackImportStage::write, fraction); };
        if (!CommitLocalePak(game_root, artifacts, result.error, write_progress)) return result;
        result.ok = true;
        result.files_imported = artifacts.size() - 1;
    } catch (const std::exception&) {
        result.error = L"无法读取或写入权威译文更新包。";
    }
    return result;
}

}  // namespace sfh::launcher

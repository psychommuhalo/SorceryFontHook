#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include "manager_pack_import.h"

#include <windows.h>

#include "sfh/install_transaction.h"
#include "sfh/native_archive_io.h"
#include "sfh/native_json.h"

#include <algorithm>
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
using namespace installer;
using PackFiles = std::map<std::string, std::string, std::less<>>;

constexpr std::size_t kMaxFileBytes = 64U * 1024U * 1024U;
constexpr std::size_t kMaxOverlayBytes = 128U * 1024U * 1024U;
constexpr std::size_t kMaxTotalImportBytes = 256U * 1024U * 1024U;
constexpr std::size_t kMaxImportFiles = 2048U;
constexpr std::size_t kMaxZipBytes = 128U * 1024U * 1024U;

constexpr auto kManifest = "localization/install.manifest";
constexpr auto kLayouts = "localization/runtime-layouts.json";
constexpr auto kCoverage = "localization/font-coverage.txt";
constexpr auto kUiStrings = "localization/ui-strings.json";
constexpr auto kUpdateManifest = "update.manifest.json";
constexpr auto kInstalledUpdateManifest = locale_update_manifest_path;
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
    const UINT cp = is_utf8 ? CP_UTF8 : CP_ACP;
    const DWORD flags = is_utf8 ? MB_ERR_INVALID_CHARS : 0;
    const int n = MultiByteToWideChar(cp, flags, raw.data(), static_cast<int>(raw.size()), nullptr, 0);
    if (n <= 0) return false;
    out.assign(static_cast<std::size_t>(n), L'\0');
    return MultiByteToWideChar(cp, flags, raw.data(), static_cast<int>(raw.size()), out.data(), n) == n;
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
    const bool payload = parts.size() > 2 && parts[1] == L"payload";
    const bool texture = parts.size() == 3 && parts[1] == L"textures" &&
        (parts.back().ends_with(L".png") || parts.back().ends_with(L".ktx"));
    if (parts.size() != 2 && !payload && !texture) return {};
    std::string relative;
    for (const auto& part : parts) {
        if (!relative.empty()) relative += '/';
        for (wchar_t ch : part) {
            if (ch > 0x7e) return {};
            relative += static_cast<char>(ch);
        }
    }
    if (relative == locale_overlay_path || relative == kManifest || relative == kLayouts ||
        relative == kCoverage || relative == kUiStrings ||
        payload || texture) return relative;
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
                    PackFiles& out, std::wstring& error) {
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
    if (static_cast<std::uint64_t>(cd_offset) + cd_size > len || total_entries > kMaxImportFiles * 4) {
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

        if (raw_name.empty() || raw_name.ends_with('/') || raw_name.ends_with('\\')) continue;
        std::wstring entry_name;
        if (!DecodeZipEntryName(raw_name, (flags & 0x0800u) != 0, entry_name)) {
            if (!DecodeZipEntryName(raw_name, false, entry_name)) continue;
        }
        std::vector<std::wstring> parts;
        if (!SplitSafeRelativePath(entry_name, parts)) {
            error = L"ZIP 内包含非法路径：" + entry_name;
            return false;
        }
        const auto relative = PackPath(parts);
        if (relative.empty()) continue;
        if ((flags & 0x0001u) != 0) {
            error = L"不支持加密的 ZIP 压缩包。";
            return false;
        }
        const auto file_limit = relative == locale_overlay_path ? kMaxOverlayBytes : kMaxFileBytes;
        if (out.size() >= kMaxImportFiles || uncomp_size > file_limit ||
            total_unpacked + uncomp_size > kMaxTotalImportBytes) {
            error = L"汉化包内文件数量或总大小超出限制。";
            return false;
        }

        if (static_cast<std::uint64_t>(lfh_offset) + 30 > len || ReadLe32(bytes + lfh_offset) != 0x04034b50u) {
            error = L"ZIP 本地文件头损坏。";
            return false;
        }
        const std::uint16_t lfh_name_len = ReadLe16(bytes + lfh_offset + 26);
        const std::uint16_t lfh_extra_len = ReadLe16(bytes + lfh_offset + 28);
        const std::uint64_t data_off = static_cast<std::uint64_t>(lfh_offset) + 30 + lfh_name_len + lfh_extra_len;
        if (data_off + comp_size > len) {
            error = L"ZIP 条目数据区越界。";
            return false;
        }

        std::string payload;
        if (method == 0) {
            if (comp_size != uncomp_size) {
                error = L"ZIP Stored 条目长度不一致。";
                return false;
            }
            payload.assign(reinterpret_cast<const char*>(bytes + data_off), comp_size);
        } else if (method == 8) {
            if (!ensure_inflater()) {
                error = L"缺少 zlib1.dll，无法解压 Deflate 压缩的汉化包。";
                return false;
            }
            payload.resize(uncomp_size);
            if (!native_archive_io::zlib_inflate_raw(*inflater,
                    std::as_bytes(std::span(bytes + data_off, comp_size)),
                    std::as_writable_bytes(std::span(payload)))) {
                error = L"ZIP 条目解压失败或内容损坏。";
                return false;
            }
        } else {
            error = L"不支持的 ZIP 压缩算法（仅支持 Stored 与 Deflate）。";
            return false;
        }

        if (relative == locale_overlay_path && ZipCrc32(payload) != crc) {
            error = L"译文覆盖包的 ZIP CRC32 校验失败。";
            return false;
        }
        total_unpacked += payload.size();
        if (!out.emplace(relative, std::move(payload)).second) {
            error = L"更新包内存在重复路径：" + fs::path(relative).wstring();
            return false;
        }
    }
    return true;
}

bool CollectFromDirectory(const fs::path& dir_path, PackFiles& out, std::wstring& error) {
    std::size_t total_bytes = 0;
    std::error_code ec;
    const auto localization = dir_path / L"localization";
    if (!fs::exists(localization)) return true;
    const auto update_manifest = dir_path / kUpdateManifest;
    if (fs::exists(update_manifest)) {
        std::string content;
        if (!ReadRegularFileBytes(update_manifest, kMaxFileBytes, content, error)) return false;
        total_bytes = content.size();
        out.emplace(kUpdateManifest, std::move(content));
    }
    for (auto it = fs::recursive_directory_iterator(localization, fs::directory_options::none, ec);
         !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
        const auto st = it->symlink_status(ec);
        if (ec || fs::is_symlink(st) || !fs::is_regular_file(st)) continue;
        const auto rel = it->path().lexically_relative(dir_path).generic_wstring();
        std::vector<std::wstring> parts;
        if (!SplitSafeRelativePath(rel, parts)) continue;
        const auto relative = PackPath(parts);
        if (relative.empty()) continue;
        if (out.size() >= kMaxImportFiles) {
            error = L"导入目录内的文件数量超出限制。";
            return false;
        }
        std::string payload;
        const auto file_limit = relative == locale_overlay_path ? kMaxOverlayBytes : kMaxFileBytes;
        if (!ReadRegularFileBytes(it->path(), file_limit, payload, error)) return false;
        if (total_bytes + payload.size() > kMaxTotalImportBytes) {
            error = L"导入目录总大小超出限制。";
            return false;
        }
        total_bytes += payload.size();
        out.emplace(relative, std::move(payload));
    }
    if (ec) {
        error = L"遍历导入目录失败。";
        return false;
    }
    return true;
}

bool WriteStagedFile(const fs::path& target, std::string_view content, std::wstring& error) {
    const HANDLE file = CreateFileW(target.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                                    FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        error = L"无法创建导入临时文件：" + target.wstring();
        return false;
    }

    DWORD written{};
    const bool ok = WriteFile(file, content.data(), static_cast<DWORD>(content.size()), &written, nullptr) &&
        written == content.size();
    CloseHandle(file);
    if (!ok) {
        DeleteFileW(target.c_str());
        error = L"写入更新包临时文件失败：" + target.wstring();
        return false;
    }
    return true;
}

struct StagedPack {
    std::vector<GenerationArtifact> artifacts;
    bool keep_artifacts{};

    ~StagedPack() {
        if (!keep_artifacts) {
            for (const auto& artifact : artifacts) DeleteFileW(artifact.staged_path.c_str());
        }
    }
};

}  // namespace

PackImportResult ImportLocalizationPack(const std::filesystem::path& game_root,
                                        const std::filesystem::path& source_path,
                                        const std::filesystem::path& zlib_path_override) {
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
            if (!CollectFromDirectory(source_path, files, result.error)) return result;
        } else if (fs::is_regular_file(st) && AsciiLower(source_path.extension().wstring()) == L".zip") {
            if (!CollectFromZip(source_path, game_root, zlib_path_override, files, result.error)) return result;
        }
        const auto overlay = files.find(locale_overlay_path);
        const bool is_overlay = overlay != files.end();
        const auto receipt = files.find(kUpdateManifest);
        if (is_overlay && std::ranges::any_of(files, [](const auto& file) {
                return file.first != locale_overlay_path && file.first != kUpdateManifest &&
                    !file.first.starts_with(kTextures);
            })) {
            result.error = L"单文件更新包只能包含译文覆盖包、更新清单和界面贴图。";
            return result;
        }
        if (!is_overlay && fs::exists(game_root / L"SorceryFontHook" / fs::path(locale_overlay_path))) {
            result.error = L"当前安装使用单文件译文，请导入新版译文更新包。";
            return result;
        }
        if (!is_overlay && !files.contains(kManifest)) {
            result.error = kUpdatePrompt;
            return result;
        }
        if (!is_overlay && !files.contains(kLayouts)) {
            result.error = L"权威译文更新包缺少 localization/runtime-layouts.json。";
            return result;
        }

        ManifestResult loaded;
        if (!is_overlay) loaded = parse_install_manifest(files.at(kManifest));
        if (!is_overlay && !loaded.ok) {
            result.error = L"权威译文更新包的安装清单有误：" + loaded.error;
            return result;
        }
        if (is_overlay) {
            ZlibApi zlib;
            const auto zlib_path = zlib_path_override.empty() ? game_root / L"zlib1.dll" : zlib_path_override;
            if (!zlib.load(zlib_path, false, result.error) ||
                !validate_locale_overlay(overlay->second, zlib, result.error)) return result;
            if (receipt != files.end()) {
                const auto& text = receipt->second;
                const auto json = text.size() <= 256u * 1024 ? native_json::parse_json(text, result.error) : std::nullopt;
                std::string version;
                if (!json || !native_json::string_member(*json, "version", version, result.error) || version.empty()) {
                    result.error = L"单文件更新包的 update.manifest.json 缺少有效版本。";
                    return result;
                }
                const auto* fingerprint = json->member("paratranz_fingerprint");
                Sha256 digest{};
                using Kind = native_json::JsonValue::Kind;
                if (fingerprint && fingerprint->kind != Kind::null_value &&
                    (fingerprint->kind != Kind::string || !parse_hex_digest(fingerprint->string_value, digest))) {
                    result.error = L"单文件更新包的更新指纹无效。";
                    return result;
                }
            }
        }

        const auto prefix = game_root / (L".sfh-import-" + std::to_wstring(GetCurrentProcessId()) + L"-" +
            std::to_wstring(GetCurrentThreadId()) + L"-" + std::to_wstring(GetTickCount64()));
        StagedPack staged;
        staged.artifacts.reserve(files.size());
        const auto stage = [&](const std::string& relative, std::string_view content, const Sha256& hash) {
            const auto path = prefix.wstring() + L"-" + std::to_wstring(staged.artifacts.size()) + L".staged";
            GenerationArtifact artifact{relative, path, hash, GenerationDestination::resource_root};
            artifact.reuse_identical_destination = true;
            if (!WriteStagedFile(path, content, result.error)) return false;
            staged.artifacts.push_back(std::move(artifact));
            return true;
        };
        for (const auto& obb : loaded.manifest.obbs) {
            for (const auto& replacement : obb.replacements) {
                const auto& payload = replacement.payload;
                const auto found = files.find(payload.relative_path);
                if (!payload.relative_path.starts_with("localization/payload/") || found == files.end() ||
                    found->second.size() != payload.size) {
                    result.error = L"更新包缺少清单所列的完整数据：" + fs::path(payload.relative_path).wstring();
                    return result;
                }
                if (!stage(found->first, found->second, payload.hash)) return result;
            }
        }
        const auto payload_count = staged.artifacts.size();
        for (const auto& [relative, content] : files) {
            if (relative.starts_with("localization/payload/")) continue;
            auto target = relative;
            if (relative == kUpdateManifest) target = kInstalledUpdateManifest;
            else if (relative.starts_with(kTextures)) target = "mods/textures/zh/" + relative.substr(kTextures.size());
            Sha256 hash{};
            if (!sha256_bytes(std::as_bytes(std::span(content)), hash)) {
                result.error = L"无法准备更新包文件：" + fs::path(relative).wstring();
                return result;
            }
            if (!stage(target, content, hash)) return result;
        }
        std::vector<std::wstring> imported_paths;
        imported_paths.reserve(staged.artifacts.size());
        for (const auto& artifact : staged.artifacts) {
            if (artifact.relative_path == kInstalledUpdateManifest) continue;
            imported_paths.emplace_back(artifact.relative_path.begin(), artifact.relative_path.end());
        }
        const auto root = game_root.wstring();
        const auto committed = is_overlay
            ? publish_locale_overlay(root, staged.artifacts)
            : commit_installation_generation(root, staged.artifacts);
        if (!committed.ok) {
            const auto recovered = recover_installation_generation(root);
            staged.keep_artifacts = !recovered.ok;
            result.error = L"无法导入权威译文更新包：" + committed.error;
            if (!recovered.ok) result.error += L"\r\n恢复更新前文件失败：" + recovered.error;
            return result;
        }
        result.ok = true;
        result.files_imported = imported_paths.size();
        result.routes_updated = payload_count;
        result.imported_relative_paths = std::move(imported_paths);
    } catch (const std::exception&) {
        result.error = L"无法读取或写入权威译文更新包。";
    }
    return result;
}

}  // namespace sfh::launcher

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include "manager_font_builder.h"

#ifdef SFH_STATIC
#include "manager_locale_updater.h"
#include "sfh/native_archive_io.h"
#include "sfh/native_json.h"

#include <windows.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <span>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>
#endif

namespace sfh::launcher {
namespace {

constexpr FontProfileSpec kFontProfiles[]{
    {L"Baskerville", L"正文 · 标准", L"正文与对话", true, false, false},
    {L"Baskerville-Bold", L"正文 · 粗体", L"加粗强调", true, false, false},
    {L"Baskerville-BoldItalic", L"正文 · 粗斜体", L"战斗提示与粗斜强调", true, false, false},
    {L"Baskerville-Italic", L"选项 · 斜体", L"内嵌斜体与底部选项", false, true, false},
    {L"Helvetica", L"界面 · 标准", L"菜单与提示文字", false, false, true},
    {L"Helvetica-Bold", L"界面 · 粗体", L"界面标题与按钮", false, false, true},
    {L"Helvetica-Oblique", L"界面 · 斜体", L"界面辅助斜体", false, false, true},
    {L"Journal", L"笔记", L"背包与笔记手写体", false, false, false},
    {L"ShangriLaNF", L"装饰标题", L"大标题与法术书花体", false, false, false},
};

}  // namespace

std::span<const FontProfileSpec> FontProfileCatalog() noexcept {
    return kFontProfiles;
}

#ifdef SFH_STATIC
namespace {

namespace fs = std::filesystem;
using installer::Sha256;

constexpr std::wstring_view kFontBuilderFeedUrl =
    L"https://github.com/psychommuhalo/SorceryFontHook/releases/download/font-builder-latest/font-builder.json";
constexpr std::size_t kFeedLimit = 256U * 1024U;
constexpr std::uint64_t kArchiveLimit = 128ULL * 1024ULL * 1024ULL;
constexpr std::uint64_t kExtractedLimit = 256ULL * 1024ULL * 1024ULL;
constexpr std::size_t kEntryLimit = 4096;

using font_builder::Feed;

struct BuilderInstall {
    std::string version;
    std::string archive_sha256;
};

struct Handle {
    HANDLE value{nullptr};
    ~Handle() { if (value) CloseHandle(value); }
    Handle() = default;
    explicit Handle(HANDLE handle) : value(handle) {}
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
};

struct Workspace {
    fs::path path;
    bool preserve{};
    ~Workspace() {
        if (path.empty() || preserve) return;
        std::error_code ec;
        fs::remove_all(path, ec);
    }
};

bool Fail(std::wstring& error, std::wstring message) {
    error = std::move(message);
    return false;
}

bool CheckNotCancelled(const std::atomic_bool& cancel, std::wstring& error) {
    return !cancel.load(std::memory_order_relaxed) || Fail(error, L"操作已取消");
}

bool CreateWorkspace(const fs::path& parent, std::wstring_view prefix, Workspace& workspace,
                     std::wstring& error) {
    static std::atomic_uint sequence{};
    const auto suffix = std::to_wstring(GetCurrentProcessId()) + L"-" +
        std::to_wstring(GetTickCount64()) + L"-" + std::to_wstring(++sequence);
    const auto path = parent / (std::wstring(prefix) + suffix);
    std::error_code ec;
    if (!fs::create_directory(path, ec)) return Fail(error, L"无法创建构字暂存目录：" + path.wstring());
    workspace.path = path;
    return true;
}

std::wstring Utf8ToWide(std::string_view text) {
    if (text.empty()) return {};
    const int length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
                                           text.data(), static_cast<int>(text.size()), nullptr, 0);
    if (!length) return {};
    std::wstring result(static_cast<std::size_t>(length), L'\0');
    if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(),
                             static_cast<int>(text.size()), result.data(), length)) return {};
    return result;
}

std::wstring WindowsError(std::wstring_view action) {
    return std::wstring(action) + L"（Win32 " + std::to_wstring(GetLastError()) + L"）";
}

bool ReadBytes(const fs::path& path, std::uint64_t limit, std::string& output, std::wstring& error) {
    std::error_code ec;
    if (!fs::is_regular_file(fs::symlink_status(path, ec)) || ec) {
        return Fail(error, L"无法读取文件：" + path.wstring());
    }
    const auto size = fs::file_size(path, ec);
    if (ec || size > limit) return Fail(error, L"文件体积超出允许范围：" + path.wstring());
    std::ifstream input(path, std::ios::binary);
    if (!input) return Fail(error, L"无法打开文件：" + path.wstring());
    output.resize(static_cast<std::size_t>(size));
    if (!output.empty() && !input.read(output.data(), static_cast<std::streamsize>(output.size()))) {
        return Fail(error, L"读取文件不完整：" + path.wstring());
    }
    return true;
}

bool WriteBytes(const fs::path& path, std::span<const std::byte> bytes, std::wstring& error) {
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    if (!output) return Fail(error, L"无法写入文件：" + path.wstring());
    if (!bytes.empty()) output.write(reinterpret_cast<const char*>(bytes.data()),
                                     static_cast<std::streamsize>(bytes.size()));
    output.close();
    if (!output) return Fail(error, L"写入文件失败：" + path.wstring());
    return true;
}

}  // namespace

namespace font_builder {

std::wstring FeedUrl(std::wstring_view mirror_url) {
    constexpr std::wstring_view locale_filename = L"/locale-update.json";
    constexpr std::wstring_view locale_tag = L"/locale-latest";
    const auto path = mirror_url.substr(0, mirror_url.find(L'?'));
    if (!path.ends_with(locale_filename)) return ResolveFeedUrl(mirror_url, kFontBuilderFeedUrl);

    auto directory = path.substr(0, path.size() - locale_filename.size());
    std::wstring builder_mirror;
    if (directory.ends_with(locale_tag)) {
        builder_mirror = directory.substr(0, directory.size() - locale_tag.size());
        builder_mirror += L"/font-builder-latest";
    } else {
        builder_mirror = directory;
    }
    builder_mirror += L"/font-builder.json";
    builder_mirror += mirror_url.substr(path.size());
    return ResolveFeedUrl(builder_mirror, kFontBuilderFeedUrl);
}

bool ParseFeed(std::string_view text, std::wstring_view feed_url, Feed& result, std::wstring& error) {
    error.clear();
    Feed parsed;
    const auto document = native_json::parse_json(text, error);
    if (!document || document->kind != native_json::JsonValue::Kind::object) {
        return Fail(error, L"构字工具清单格式无效");
    }
    std::string schema;
    if (!native_json::string_member(*document, "schema", schema, error) ||
        schema != "sorcery-font-builder-feed/v1") {
        return Fail(error, L"构字工具清单格式无效");
    }
    const auto* archive = document->member("archive");
    std::string archive_url;
    Sha256 digest{};
    std::int64_t size{};
    if (!archive || !native_json::string_member(*document, "version", parsed.version, error) ||
        !native_json::string_member(*archive, "url", archive_url, error) ||
        !native_json::string_member(*archive, "sha256", parsed.archive_sha256, error) ||
        !native_json::integer_member(*archive, "size", size, error) || size <= 0 ||
        static_cast<std::uint64_t>(size) > kArchiveLimit ||
        !installer::parse_hex_digest(parsed.archive_sha256, digest, true)) {
        return Fail(error, L"构字工具清单格式无效");
    }
    parsed.archive_url = Utf8ToWide(archive_url);
    parsed.archive_size = static_cast<std::uint64_t>(size);
    if (parsed.version.empty() || parsed.version.find('\0') != std::string::npos ||
        ResolveAssetUrl(L"", feed_url, parsed.archive_url).empty()) {
        return Fail(error, L"构字工具清单格式无效");
    }
    parsed.archive_sha256 = installer::hex_digest(digest, false);
    result = std::move(parsed);
    return true;
}

}  // namespace font_builder

namespace {

bool ReadInstalled(const fs::path& root, BuilderInstall& install) {
    std::wstring error;
    std::string text;
    if (!ReadBytes(root / L".installed.json", kFeedLimit, text, error)) return false;
    const auto document = native_json::parse_json(text, error);
    if (!document) return false;
    std::string schema;
    Sha256 digest{};
    if (!native_json::string_member(*document, "schema", schema, error) ||
        schema != "sorcery-font-builder-install/v1" ||
        !native_json::string_member(*document, "version", install.version, error) ||
        install.version.empty() || install.version.find('\0') != std::string::npos ||
        !native_json::string_member(*document, "sha256", install.archive_sha256, error) ||
        !installer::parse_hex_digest(install.archive_sha256, digest, true)) return false;
    install.archive_sha256 = installer::hex_digest(digest, false);
    return true;
}

bool BuilderFilesExist(const fs::path& root, bool bitmap) {
    std::error_code ec;
    return fs::is_regular_file(root / L"run-font-builder.cmd", ec) &&
        fs::is_regular_file(root / L"python/python.exe", ec) &&
        fs::is_regular_file(root / L"app/packages/packager/font_builder_cli.py", ec) &&
        fs::is_directory(root / L"profiles/font-profiles", ec) &&
        (bitmap || fs::is_regular_file(root / L"tools/msdf-atlas-gen.exe", ec));
}

bool SafeZipPath(std::string_view raw, fs::path& relative) {
    const auto wide = Utf8ToWide(raw);
    if (wide.empty() || wide.starts_with(L'/') || wide.starts_with(L'\\') ||
        (wide.size() >= 2 && wide[1] == L':')) return false;
    relative.clear();
    std::size_t start = 0;
    while (start < wide.size()) {
        const auto slash = wide.find_first_of(L"/\\", start);
        const auto component = wide.substr(start, slash == std::wstring::npos ? wide.size() - start : slash - start);
        if (component.empty() || component.back() == L'.' || component.back() == L' ' ||
            component.find_first_of(L":*?\"<>|") != std::wstring::npos ||
            std::ranges::any_of(component, [](wchar_t ch) { return ch < 32; })) return false;
        auto stem = component.substr(0, component.find(L'.'));
        while (stem.ends_with(L' ')) stem.pop_back();
        for (auto& ch : stem) if (ch >= L'a' && ch <= L'z') ch -= L'a' - L'A';
        if (stem == L"CON" || stem == L"PRN" || stem == L"AUX" || stem == L"NUL" ||
            (stem.size() == 4 && (stem.starts_with(L"COM") || stem.starts_with(L"LPT")) &&
             std::wstring_view(L"0123456789¹²³").find(stem.back()) != std::wstring_view::npos)) return false;
        relative /= component;
        if (slash == std::wstring::npos) break;
        start = slash + 1;
    }
    return !relative.empty();
}

std::uint16_t Le16(const std::uint8_t* bytes) {
    return static_cast<std::uint16_t>(bytes[0] | (static_cast<std::uint16_t>(bytes[1]) << 8));
}

std::uint32_t Le32(const std::uint8_t* bytes) {
    return static_cast<std::uint32_t>(bytes[0]) |
        (static_cast<std::uint32_t>(bytes[1]) << 8) |
        (static_cast<std::uint32_t>(bytes[2]) << 16) |
        (static_cast<std::uint32_t>(bytes[3]) << 24);
}

bool ExtractArchive(const fs::path& archive, const fs::path& destination,
                    const fs::path& zlib_path, const std::atomic_bool& cancel,
                    std::wstring& error) {
    std::string raw;
    if (!ReadBytes(archive, kArchiveLimit, raw, error)) return false;
    const auto* bytes = reinterpret_cast<const std::uint8_t*>(raw.data());
    const auto length = raw.size();
    if (length < 22) return Fail(error, L"构字工具包 ZIP 无效");
    const auto minimum = length > 65557 ? length - 65557 : 0;
    std::size_t eocd = std::string::npos;
    for (std::size_t offset = length - 22;; --offset) {
        if (Le32(bytes + offset) == 0x06054b50u && offset + 22 + Le16(bytes + offset + 20) == length) {
            eocd = offset;
            break;
        }
        if (offset == minimum) break;
    }
    if (eocd == std::string::npos) return Fail(error, L"构字工具包 ZIP 目录无效");
    const auto count = Le16(bytes + eocd + 10);
    const auto directory_size = Le32(bytes + eocd + 12);
    const auto directory_offset = Le32(bytes + eocd + 16);
    if (Le16(bytes + eocd + 4) || Le16(bytes + eocd + 6) || Le16(bytes + eocd + 8) != count ||
        count > kEntryLimit || static_cast<std::uint64_t>(directory_offset) + directory_size != eocd) {
        return Fail(error, L"构字工具包 ZIP 目录超出范围");
    }
    installer::ZlibApi zlib;
    bool zlib_loaded = false;
    const auto directory_end = static_cast<std::size_t>(directory_offset) + directory_size;
    std::size_t offset = directory_offset;
    std::uint64_t total{};
    for (std::uint16_t index = 0; index < count; ++index) {
        if (!CheckNotCancelled(cancel, error)) return false;
        if (offset + 46 > directory_end || Le32(bytes + offset) != 0x02014b50u) {
            return Fail(error, L"构字工具包 ZIP 条目无效");
        }
        const auto flags = Le16(bytes + offset + 8);
        const auto method = Le16(bytes + offset + 10);
        const auto compressed_size = Le32(bytes + offset + 20);
        const auto uncompressed_size = Le32(bytes + offset + 24);
        const auto name_size = Le16(bytes + offset + 28);
        const auto extra_size = Le16(bytes + offset + 30);
        const auto comment_size = Le16(bytes + offset + 32);
        const auto local_offset = Le32(bytes + offset + 42);
        if (offset + 46 + name_size + extra_size + comment_size > directory_end || (flags & 1)) {
            return Fail(error, L"构字工具包 ZIP 条目无效");
        }
        const std::string_view name(reinterpret_cast<const char*>(bytes + offset + 46), name_size);
        offset += 46 + name_size + extra_size + comment_size;
        fs::path relative;
        if (!SafeZipPath(name, relative) ||
            static_cast<std::uint64_t>(local_offset) + 30 > directory_offset ||
            Le32(bytes + local_offset) != 0x04034b50u) return Fail(error, L"构字工具包包含非法路径");
        const auto local_name_size = Le16(bytes + local_offset + 26);
        const auto local_extra_size = Le16(bytes + local_offset + 28);
        const auto data_offset = static_cast<std::uint64_t>(local_offset) + 30 + local_name_size + local_extra_size;
        if (data_offset + compressed_size > directory_offset || uncompressed_size > kArchiveLimit ||
            total + uncompressed_size > kExtractedLimit) return Fail(error, L"构字工具包内容超出范围");
        if (Le16(bytes + local_offset + 6) != flags || Le16(bytes + local_offset + 8) != method ||
            name != std::string_view(reinterpret_cast<const char*>(bytes + local_offset + 30), local_name_size)) {
            return Fail(error, L"构字工具包 ZIP 条目无效");
        }
        if (name.ends_with('/') || name.ends_with('\\')) continue;
        std::vector<std::byte> decoded(uncompressed_size);
        const auto packed = std::span<const std::byte>(reinterpret_cast<const std::byte*>(bytes + data_offset), compressed_size);
        if (method == 0) {
            if (compressed_size != uncompressed_size) return Fail(error, L"构字工具包 Stored 条目长度无效");
            std::copy(packed.begin(), packed.end(), decoded.begin());
        } else if (method == 8) {
            if (!zlib_loaded && !zlib.load(zlib_path, false, error)) return false;
            zlib_loaded = true;
            if (!native_archive_io::zlib_inflate_raw(zlib, packed, decoded)) {
                return Fail(error, L"构字工具包 Deflate 条目损坏");
            }
        } else {
            return Fail(error, L"构字工具包使用了不支持的压缩方式");
        }
        total += decoded.size();
        const auto output = destination / relative;
        std::error_code ec;
        fs::create_directories(output.parent_path(), ec);
        if (ec || fs::exists(output, ec) || ec) return Fail(error, L"构字工具包文件路径冲突");
        if (!WriteBytes(output, decoded, error)) return false;
    }
    return offset == directory_end || Fail(error, L"构字工具包 ZIP 目录无效");
}

bool WriteInstallManifest(const fs::path& root, const Feed& feed, std::wstring& error) {
    native_json::JsonValue document = native_json::JsonValue::object();
    document.object_value.emplace_back("schema", native_json::JsonValue::string("sorcery-font-builder-install/v1"));
    document.object_value.emplace_back("version", native_json::JsonValue::string(feed.version));
    document.object_value.emplace_back("sha256", native_json::JsonValue::string(feed.archive_sha256));
    const auto text = native_json::serialize_json(document);
    return WriteBytes(root / L".installed.json", std::as_bytes(std::span(text)), error);
}

bool InstallBuilder(const fs::path& target, const fs::path& archive, const fs::path& zlib_path,
                    const Feed& feed, bool bitmap, const std::atomic_bool& cancel, std::wstring& error) {
    const auto tools = target.parent_path();
    std::error_code ec;
    fs::create_directories(tools, ec);
    if (ec) return Fail(error, L"无法创建构字工具目录");
    Workspace workspace;
    if (!CreateWorkspace(tools, L".font-builder-kit-", workspace, error)) return false;
    const auto staging = workspace.path / L"new";
    const auto old = workspace.path / L"old";
    fs::create_directory(staging, ec);
    if (ec) return Fail(error, L"无法暂存构字工具包");
    if (!ExtractArchive(archive, staging, zlib_path, cancel, error)) return false;
    if (!BuilderFilesExist(staging, bitmap)) return Fail(error, L"构字工具包内容不完整");
    if (fs::exists(staging / L".installed.json", ec) || ec) {
        return Fail(error, L"构字工具包包含保留的安装清单路径");
    }
    if (!WriteInstallManifest(staging, feed, error) || !CheckNotCancelled(cancel, error)) return false;

    const bool had_target = fs::exists(target, ec);
    if (ec) return Fail(error, L"无法读取构字工具目录");
    if (had_target && !fs::is_regular_file(target / L".installed.json", ec)) {
        return Fail(error, L"现有构字工具目录缺少安装清单");
    }
    if (had_target) fs::rename(target, old, ec);
    if (ec) return Fail(error, L"无法暂存旧构字工具目录");
    bool published = false;
    if (CheckNotCancelled(cancel, error)) {
        fs::rename(staging, target, ec);
        published = !ec;
        if (published && CheckNotCancelled(cancel, error)) return true;
        if (ec) error = L"无法安装构字工具";
    }
    if (published) {
        fs::rename(target, staging, ec);
        if (ec) error += L"；无法撤回新工具目录";
    }
    if (had_target) {
        fs::rename(old, target, ec);
        if (ec) {
            workspace.preserve = true;
            error += L"；旧工具保留在 " + old.wstring();
        }
    }
    return false;
}

}  // namespace

namespace font_builder {

void ReportProgressLine(std::string_view line, const FontBuilderProgress& progress, std::wstring& error) {
    if (line.empty()) return;
    std::wstring parse_error;
    const auto object = native_json::parse_json(line, parse_error);
    if (!object || object->kind != native_json::JsonValue::Kind::object) return;
    std::string phase, profile, message, percent_text;
    native_json::string_member(*object, "phase", phase, parse_error, false);
    native_json::string_member(*object, "profile", profile, parse_error, false);
    native_json::string_member(*object, "message", message, parse_error, false);
    const auto* percent = object->member("percent");
    if (percent && percent->kind == native_json::JsonValue::Kind::number) percent_text = percent->number_value;
    int value{};
    if (!percent_text.empty()) {
        const auto parsed = std::from_chars(percent_text.data(), percent_text.data() + percent_text.size(), value);
        if (parsed.ec != std::errc{} || parsed.ptr != percent_text.data() + percent_text.size()) value = 0;
    }
    std::wstring text = Utf8ToWide(message);
    if (message == "Preparing font inputs") text = L"正在准备字体文件";
    else if (message == "Building fallback subsets") text = L"正在生成备用字形";
    else if (message == "Building font") text = L"正在构建字库";
    else if (message == "Publishing font batch") text = L"正在整理字库";
    else if (message == "Fonts installed") text = L"字库已生成";
    if (!profile.empty()) text = Utf8ToWide(profile) + L": " + text;
    if (phase == "error") error = text;
    if (progress && !text.empty()) progress((std::clamp)(value, 0, 100), text);
}

}  // namespace font_builder

namespace {

bool BuildEnvironment(const fs::path& root, const fs::path& game_root, const fs::path& source,
                      std::wstring_view profiles, bool bitmap, std::wstring& block, std::wstring& error) {
    const auto source_path = fs::path(source).make_preferred().wstring();
    const std::pair<std::wstring_view, std::wstring> arguments[]{
        {L"SFH_FONT_BUILDER_ROOT=", fs::path(root).make_preferred().wstring()},
        {L"SFH_FONT_BUILDER_GAME=", fs::path(game_root).make_preferred().wstring()},
        {L"SFH_FONT_BUILDER_SOURCE=", profiles.empty() ? L"" : source_path},
        {L"SFH_FONT_BUILDER_PROFILE_SOURCES=", profiles.empty() ? source_path : L""},
        {L"SFH_FONT_BUILDER_PROFILES=", std::wstring(profiles)},
        {L"SFH_FONT_BUILDER_MODE=", bitmap ? L"bitmap" : L"sdf"},
    };
    std::vector<std::wstring> entries;
    for (const auto& [key, value] : arguments) {
        if (std::ranges::any_of(value, [](wchar_t ch) { return ch == L'"' || ch < 32; })) {
            return Fail(error, L"构字参数包含无效字符");
        }
        // Python's Windows argument parser treats backslashes before a closing quote specially.
        const auto last = value.find_last_not_of(L'\\');
        const auto trailing = last == value.npos ? value.size() : value.size() - last - 1;
        entries.push_back(std::wstring(key) + L'"' + value + std::wstring(trailing, L'\\') + L'"');
    }

    struct Environment {
        wchar_t* value{GetEnvironmentStringsW()};
        ~Environment() { if (value) FreeEnvironmentStringsW(value); }
    } inherited;
    if (!inherited.value) return Fail(error, WindowsError(L"无法读取构字进程环境"));
    for (auto* entry = inherited.value; *entry;) {
        const std::wstring_view value(entry);
        if (std::ranges::none_of(arguments, [&](const auto& argument) {
            return _wcsnicmp(entry, argument.first.data(), argument.first.size()) == 0;
        })) entries.emplace_back(value);
        entry += value.size() + 1;
    }
    std::ranges::sort(entries, [](const auto& left, const auto& right) {
        return CompareStringOrdinal(left.c_str(), -1, right.c_str(), -1, TRUE) == CSTR_LESS_THAN;
    });
    for (const auto& entry : entries) {
        block += entry;
        block.push_back(L'\0');
    }
    block.push_back(L'\0');
    return true;
}

bool RunBuilderProcess(const fs::path& root, const fs::path& game_root, const fs::path& source,
                       std::wstring_view profiles, bool bitmap, const std::atomic_bool& cancel,
                       const FontBuilderProgress& progress, std::wstring& error) {
    if (!CheckNotCancelled(cancel, error)) return false;
    std::array<wchar_t, MAX_PATH> system{};
    const auto length = GetSystemDirectoryW(system.data(), static_cast<UINT>(system.size()));
    if (!length || length >= system.size()) return Fail(error, L"无法定位系统 cmd.exe");
    const auto cmd = fs::path(system.data()) / L"cmd.exe";
    std::wstring command = LR"(cmd.exe /d /v:off /s /c "".\run-font-builder.cmd" --builder-root %SFH_FONT_BUILDER_ROOT% --game-root %SFH_FONT_BUILDER_GAME%)";
    command += profiles.empty()
        ? L" --profile-sources %SFH_FONT_BUILDER_PROFILE_SOURCES%"
        : L" --source-font %SFH_FONT_BUILDER_SOURCE% --profiles %SFH_FONT_BUILDER_PROFILES%";
    command += LR"( --mode %SFH_FONT_BUILDER_MODE% --progress-json")";
    std::wstring environment;
    if (!BuildEnvironment(root, game_root, source, profiles, bitmap, environment, error)) return false;
    SECURITY_ATTRIBUTES security{sizeof(security), nullptr, TRUE};
    Handle read_pipe, write_pipe;
    if (!CreatePipe(&read_pipe.value, &write_pipe.value, &security, 0) ||
        !SetHandleInformation(read_pipe.value, HANDLE_FLAG_INHERIT, 0)) {
        return Fail(error, WindowsError(L"无法创建构字进程管道"));
    }
    Handle job(CreateJobObjectW(nullptr, nullptr));
    if (!job.value) return Fail(error, WindowsError(L"无法创建构字进程任务组"));
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!SetInformationJobObject(job.value, JobObjectExtendedLimitInformation, &limits, sizeof(limits))) {
        return Fail(error, WindowsError(L"无法配置构字进程任务组"));
    }
    Handle input(CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &security,
                             OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (input.value == INVALID_HANDLE_VALUE) {
        input.value = nullptr;
        return Fail(error, WindowsError(L"无法准备构字进程输入"));
    }
    STARTUPINFOW startup{sizeof(startup)};
    startup.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    startup.wShowWindow = SW_HIDE;
    startup.hStdInput = input.value;
    startup.hStdOutput = write_pipe.value;
    startup.hStdError = write_pipe.value;
    PROCESS_INFORMATION process_info{};
    // Python and the atlas generator inherit the hidden console.
    if (!CreateProcessW(cmd.c_str(), command.data(), nullptr, nullptr, TRUE,
                        CREATE_NEW_CONSOLE | CREATE_SUSPENDED | CREATE_UNICODE_ENVIRONMENT,
                        environment.data(), root.c_str(), &startup, &process_info)) {
        return Fail(error, WindowsError(L"无法启动构字进程"));
    }
    Handle process(process_info.hProcess), thread(process_info.hThread);
    if (!AssignProcessToJobObject(job.value, process.value)) {
        error = WindowsError(L"无法接管构字进程任务组");
        TerminateProcess(process.value, ERROR_PROCESS_ABORTED);
        WaitForSingleObject(process.value, INFINITE);
        return false;
    }
    CloseHandle(write_pipe.value);
    write_pipe.value = nullptr;
    if (ResumeThread(thread.value) == static_cast<DWORD>(-1)) {
        return Fail(error, WindowsError(L"无法运行构字进程"));
    }
    std::string pending;
    const auto consume_progress = [&] {
        DWORD available{};
        while (!cancel.load(std::memory_order_relaxed) &&
               PeekNamedPipe(read_pipe.value, nullptr, 0, nullptr, &available, nullptr) && available) {
            std::array<char, 4096> buffer{};
            DWORD read{};
            if (!ReadFile(read_pipe.value, buffer.data(), (std::min)(available, static_cast<DWORD>(buffer.size())),
                          &read, nullptr) || !read) break;
            pending.append(buffer.data(), read);
            std::size_t end{};
            while ((end = pending.find('\n')) != std::string::npos) {
                if (cancel.load(std::memory_order_relaxed)) return;
                auto line = std::string_view(pending).substr(0, end);
                if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
                font_builder::ReportProgressLine(line, progress, error);
                pending.erase(0, end + 1);
            }
        }
    };
    while (true) {
        consume_progress();
        if (!CheckNotCancelled(cancel, error)) {
            TerminateJobObject(job.value, ERROR_CANCELLED);
            WaitForSingleObject(process.value, INFINITE);
            return false;
        }
        const auto wait = WaitForSingleObject(process.value, 50);
        if (wait == WAIT_OBJECT_0) break;
        if (wait == WAIT_FAILED) return Fail(error, WindowsError(L"等待构字进程失败"));
    }
    consume_progress();
    if (!CheckNotCancelled(cancel, error)) return false;
    if (!pending.empty()) font_builder::ReportProgressLine(pending, progress, error);
    if (!CheckNotCancelled(cancel, error)) return false;
    DWORD exit_code{};
    if (!GetExitCodeProcess(process.value, &exit_code) || exit_code != 0) {
        if (error.empty()) error = L"构字进程失败（退出码 " + std::to_wstring(exit_code) + L"）";
        return false;
    }
    return error.empty();
}

}  // namespace

namespace font_builder {

bool DeployOutput(const fs::path& source_root, const fs::path& destination_root,
                  const std::atomic_bool& cancel, const FontBuilderProgress& progress, std::wstring& error) {
    error.clear();
    if (!CheckNotCancelled(cancel, error)) return false;
    struct Deployment {
        fs::path destination;
        fs::path staging;
        fs::path backup;
        bool backed_up{};
        bool installed{};
    };

    std::error_code ec;
    std::vector<fs::path> outputs;
    for (fs::directory_iterator it(source_root, ec), end; it != end && !ec; it.increment(ec)) {
        if (!CheckNotCancelled(cancel, error)) return false;
        if (it->is_regular_file(ec)) outputs.push_back(it->path());
        if (ec) break;
    }
    if (ec || outputs.empty()) return Fail(error, L"无法读取构字产物");
    std::ranges::sort(outputs);
    fs::create_directories(destination_root.parent_path(), ec);
    if (ec) return Fail(error, L"无法创建字体目录");
    Workspace workspace;
    if (!CreateWorkspace(destination_root.parent_path(), L".font-builder-deploy-", workspace, error)) return false;

    std::vector<Deployment> files;
    for (const auto& output : outputs) {
        if (!CheckNotCancelled(cancel, error)) return false;
        const auto index = std::to_wstring(files.size());
        files.push_back({destination_root / output.filename(), workspace.path / (L"new-" + index),
                         workspace.path / (L"old-" + index)});
        if (!CopyFileW(output.c_str(), files.back().staging.c_str(), TRUE)) {
            return Fail(error, WindowsError(L"无法暂存构字产物"));
        }
    }
    if (!CheckNotCancelled(cancel, error)) return false;
    const bool created_destination = fs::create_directory(destination_root, ec);
    if (ec) return Fail(error, L"无法创建字体目录");

    // Back up the entire batch before publishing any new file.
    for (auto& file : files) {
        if (!CheckNotCancelled(cancel, error)) break;
        const auto attributes = GetFileAttributesW(file.destination.c_str());
        if (attributes == INVALID_FILE_ATTRIBUTES && GetLastError() == ERROR_FILE_NOT_FOUND) continue;
        if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_DIRECTORY) ||
            !MoveFileExW(file.destination.c_str(), file.backup.c_str(), MOVEFILE_WRITE_THROUGH)) {
            error = L"无法备份字体：" + file.destination.wstring();
            break;
        }
        file.backed_up = true;
    }
    std::size_t installed = 0;
    if (error.empty()) {
        for (auto& file : files) {
            if (!CheckNotCancelled(cancel, error)) break;
            if (!MoveFileExW(file.staging.c_str(), file.destination.c_str(), MOVEFILE_WRITE_THROUGH)) {
                error = WindowsError(L"无法部署构字产物");
                break;
            }
            file.installed = true;
            ++installed;
            if (progress) progress(95 + static_cast<int>(4 * installed / files.size()), L"正在部署字体");
        }
    }
    if (installed == files.size() && CheckNotCancelled(cancel, error)) return true;

    for (auto it = files.rbegin(); it != files.rend(); ++it) {
        const bool restored = it->backed_up
            ? MoveFileExW(it->backup.c_str(), it->destination.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0
            : !it->installed || DeleteFileW(it->destination.c_str()) != 0;
        if (!restored) workspace.preserve = true;
    }
    if (workspace.preserve) error += L"；恢复未完成，暂存目录保留在 " + workspace.path.wstring();
    if (created_destination) {
        fs::remove(destination_root, ec);
        if (ec) error += L"；无法清理新建字体目录";
    }
    return false;
}

}  // namespace font_builder

namespace {

bool MakeBuildRoot(const fs::path& game_root, const std::atomic_bool& cancel,
                   const fs::path& temporary, std::wstring& error) {
    std::error_code ec;
    const auto original = fs::is_regular_file(game_root / L"backup/common.obb", ec)
        ? game_root / L"backup/common.obb" : game_root / L"common.obb";
    if (!fs::is_regular_file(original, ec)) return Fail(error, L"找不到原版 common.obb");
    fs::create_directories(temporary / L"backup", ec);
    if (ec) return Fail(error, L"无法创建构字工作目录");
    if (!CheckNotCancelled(cancel, error)) return false;
    if (!CreateHardLinkW((temporary / L"backup/common.obb").c_str(), original.c_str(), nullptr) &&
        !CopyFileW(original.c_str(), (temporary / L"backup/common.obb").c_str(), FALSE)) {
        return Fail(error, L"无法准备构字用原版 OBB");
    }
    return true;
}

struct FontBuildGroup {
    fs::path source_font;
    std::vector<std::wstring_view> profiles;
};

bool RunBuilder(const fs::path& game_root, std::wstring_view official_url, std::wstring_view mirror_url,
                std::span<const FontBuildGroup> groups, int profile_count, bool bitmap,
                const std::atomic_bool& cancel, const FontBuilderProgress& progress, std::wstring& error) {
    std::error_code ec;
    if (!fs::is_directory(game_root, ec)) return Fail(error, L"构字参数无效");
    const auto game = fs::absolute(game_root, ec);
    if (ec) return Fail(error, L"无法解析游戏目录");
    if (progress) progress(0, L"准备构字工具");

    const auto temp_root = fs::temp_directory_path(ec);
    if (ec) return Fail(error, L"无法读取系统临时目录");
    Workspace workspace;
    if (!CheckNotCancelled(cancel, error) || !CreateWorkspace(temp_root, L"sfh-font-builder-", workspace, error) ||
        !MakeBuildRoot(game, cancel, workspace.path, error)) return false;

    const auto builder_root = game / L"SorceryFontHook/tools/font-builder";
    BuilderInstall installed;
    const bool usable_install = ReadInstalled(builder_root, installed) && BuilderFilesExist(builder_root, bitmap);
    const auto feed_url = mirror_url.empty() ? std::wstring(official_url) : font_builder::FeedUrl(mirror_url);
    if (feed_url.empty()) return Fail(error, L"构字镜像地址无效");
    std::string feed_text;
    std::wstring feed_error;
    if (HttpFetchText(feed_url, kFeedLimit, 15000, &cancel, feed_text, feed_error)) {
        Feed selected;
        if (!font_builder::ParseFeed(feed_text, feed_url, selected, error)) return false;
        if (!usable_install || installed.version != selected.version || installed.archive_sha256 != selected.archive_sha256) {
            const auto archive_url = ResolveAssetUrl(mirror_url, feed_url, selected.archive_url);
            if (archive_url.empty()) return Fail(error, L"构字工具包地址无效");
            const auto archive = workspace.path / L"font-builder.zip";
            if (!CheckNotCancelled(cancel, error) ||
                !HttpDownloadVerifiedFile(archive_url, archive, selected.archive_size, selected.archive_sha256,
                                          kArchiveLimit, [&](double value) {
                                              if (progress) progress(3 + static_cast<int>(value * 17), L"下载构字工具包");
                                          }, &cancel, error) ||
                !InstallBuilder(builder_root, archive, game / L"zlib1.dll", selected, bitmap, cancel, error)) return false;
        }
    } else if (!CheckNotCancelled(cancel, error)) {
        return false;
    } else if (!usable_install) {
        return Fail(error, feed_error.empty() ? L"无法取得构字工具清单" : feed_error);
    }

    const auto run = [&](const fs::path& source, std::wstring_view profiles, int start, int end) {
        int build_percent = start;
        if (!CheckNotCancelled(cancel, error)) return false;
        if (progress) progress(start, L"启动构字进程");
        return RunBuilderProcess(builder_root, workspace.path, source, profiles, bitmap, cancel,
            [&](int value, const std::wstring& message) {
                build_percent = (std::max)(build_percent, start + value * (end - start) / 100);
                if (progress) progress(build_percent, message);
            }, error);
    };
    std::string script;
    if (groups.size() > 1 && !ReadBytes(builder_root / L"app/packages/packager/font_builder_cli.py",
                                        kArchiveLimit, script, error)) return false;
    if (script.find("--profile-sources") != script.npos) {
        auto document = native_json::JsonValue::object();
        for (const auto& group : groups) {
            const auto path = group.source_font.u8string();
            for (const auto profile : group.profiles) {
                std::string name(profile.size(), '\0');
                std::ranges::transform(profile, name.begin(), [](wchar_t ch) { return static_cast<char>(ch); });
                document.object_value.emplace_back(std::move(name),
                    native_json::JsonValue::string({reinterpret_cast<const char*>(path.data()), path.size()}));
            }
        }
        const auto text = native_json::serialize_json(document);
        const auto mapping = workspace.path / L"profile-sources.json";
        if (!WriteBytes(mapping, std::as_bytes(std::span(text)), error) || !run(mapping, L"", 20, 94)) return false;
    } else {
        int done = 0;
        for (const auto& group : groups) {
            std::wstring profiles;
            for (const auto name : group.profiles) {
                if (!profiles.empty()) profiles += L',';
                profiles += name;
            }
            const int start = 20 + 74 * done / profile_count;
            done += static_cast<int>(group.profiles.size());
            if (!run(group.source_font, profiles, start, 20 + 74 * done / profile_count)) return false;
        }
    }

    const auto output = workspace.path / L"SorceryFontHook/mods/fonts";
    const auto destination = game / L"SorceryFontHook/mods/fonts";
    if (!font_builder::DeployOutput(bitmap ? output : output / L"distance",
                                    bitmap ? destination : destination / L"distance", cancel, progress, error)) return false;
    if (progress) progress(100, L"构字完成");
    return true;
}

bool CheckBuilderMirror(const std::wstring& mirror_url, std::wstring& error) {
    return mirror_url.empty() || _wcsnicmp(mirror_url.c_str(), L"https://", 8) == 0 ||
        Fail(error, L"构字镜像须使用可信的 HTTPS 地址");
}

}  // namespace

bool font_builder::RunWithFeed(const fs::path& game_root, std::wstring_view official_url,
                               std::wstring_view mirror_url, const fs::path& font,
                               std::wstring_view profiles, bool bitmap, const std::atomic_bool& cancel,
                               const FontBuilderProgress& progress, std::wstring& error) {
    error.clear();
    if (!CheckNotCancelled(cancel, error)) return false;
    std::error_code ec;
    if (!fs::is_regular_file(font, ec) || profiles.empty()) return Fail(error, L"构字参数无效");
    const auto source = fs::absolute(font, ec);
    if (ec) return Fail(error, L"无法解析字体路径");
    const FontBuildGroup groups[]{{source, {profiles}}};
    return RunBuilder(game_root, official_url, mirror_url, groups, 1, bitmap, cancel, progress, error);
}

bool font_builder::RunBatchWithFeed(const fs::path& game_root, std::wstring_view official_url,
                                    std::wstring_view mirror_url, std::span<const FontProfileAssignment> assignments,
                                    bool bitmap, const std::atomic_bool& cancel, const FontBuilderProgress& progress,
                                    std::wstring& error) {
    error.clear();
    if (!CheckNotCancelled(cancel, error)) return false;
    const auto catalog = FontProfileCatalog();
    if (assignments.empty() || assignments.size() > catalog.size()) return Fail(error, L"构字参数无效");
    std::array<bool, std::size(kFontProfiles)> seen{};
    std::vector<FontBuildGroup> groups;
    for (const auto& assignment : assignments) {
        const auto profile = std::ranges::find_if(catalog, [&](const auto& spec) {
            return assignment.profile == spec.profile_name;
        });
        if (profile == catalog.end()) return Fail(error, L"未知字体配置：" + assignment.profile);
        const auto index = static_cast<std::size_t>(profile - catalog.begin());
        if (seen[index]) return Fail(error, L"字体配置重复：" + assignment.profile);
        seen[index] = true;

        const auto extension = assignment.source_font.extension().wstring();
        std::error_code ec;
        if ((_wcsicmp(extension.c_str(), L".ttf") != 0 && _wcsicmp(extension.c_str(), L".otf") != 0) ||
            !fs::is_regular_file(assignment.source_font, ec)) {
            return Fail(error, L"需要 .ttf 或 .otf 字体文件：" + assignment.source_font.wstring());
        }
        auto source = fs::canonical(assignment.source_font, ec);
        if (ec) return Fail(error, L"无法解析字体路径");
        const auto group = std::ranges::find(groups, source, &FontBuildGroup::source_font);
        if (group == groups.end()) groups.push_back({std::move(source), {assignment.profile}});
        else group->profiles.push_back(assignment.profile);
    }
    return RunBuilder(game_root, official_url, mirror_url, groups, static_cast<int>(assignments.size()),
                      bitmap, cancel, progress, error);
}

bool RunFontBuilder(const fs::path& game_root, const std::wstring& mirror_url, const fs::path& font,
                    const std::wstring& profiles, bool bitmap, const std::atomic_bool& cancel,
                    const FontBuilderProgress& progress, std::wstring& error) {
    if (!CheckNotCancelled(cancel, error) || !CheckBuilderMirror(mirror_url, error)) return false;
    return font_builder::RunWithFeed(game_root, kFontBuilderFeedUrl, mirror_url, font, profiles,
                                    bitmap, cancel, progress, error);
}

bool RunFontBuilderBatch(const fs::path& game_root, const std::wstring& mirror_url,
                         std::span<const FontProfileAssignment> assignments, bool bitmap,
                         const std::atomic_bool& cancel, const FontBuilderProgress& progress, std::wstring& error) {
    if (!CheckNotCancelled(cancel, error) || !CheckBuilderMirror(mirror_url, error)) return false;
    return font_builder::RunBatchWithFeed(game_root, kFontBuilderFeedUrl, mirror_url, assignments,
                                         bitmap, cancel, progress, error);
}
#endif

}  // namespace sfh::launcher

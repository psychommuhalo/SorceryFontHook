#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include "manager_locale_updater.h"

#include "sfh/native_archive_io.h"
#include "sfh/native_json.h"

#include <winhttp.h>

#include <algorithm>
#include <array>
#include <bit>
#include <charconv>
#include <cmath>
#include <filesystem>
#include <format>
#include <fstream>
#include <utility>

namespace sfh::launcher {
namespace {
namespace fs = std::filesystem;
using installer::Sha256;
constexpr std::size_t kFeedLimit = 256 * 1024;
constexpr std::uint64_t kLocaleArchiveLimit = 64 * 1024 * 1024;
constexpr int kNetworkTimeout = 15000;

#define SFH_WINHTTP_FUNCTIONS(X) \
    X(WinHttpCrackUrl) \
    X(WinHttpOpen) \
    X(WinHttpCloseHandle) \
    X(WinHttpSetTimeouts) \
    X(WinHttpConnect) \
    X(WinHttpOpenRequest) \
    X(WinHttpSetOption) \
    X(WinHttpSendRequest) \
    X(WinHttpReceiveResponse) \
    X(WinHttpQueryHeaders) \
    X(WinHttpReadData)

struct WinHttpApi {
    HMODULE module{LoadLibraryExW(L"winhttp.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32)};
    bool available{};
#define DECLARE_FUNCTION(name) decltype(&::name) name{};
    SFH_WINHTTP_FUNCTIONS(DECLARE_FUNCTION)
#undef DECLARE_FUNCTION

    WinHttpApi() {
        if (!module) return;
#define LOAD_FUNCTION(name) name = std::bit_cast<decltype(name)>(GetProcAddress(module, #name)); if (!name) return;
        SFH_WINHTTP_FUNCTIONS(LOAD_FUNCTION)
#undef LOAD_FUNCTION
        available = true;
    }
    ~WinHttpApi() { if (module) FreeLibrary(module); }
};
#undef SFH_WINHTTP_FUNCTIONS

const WinHttpApi& WinHttp() {
    static const WinHttpApi api;
    return api;
}

struct HttpUrl {
    std::wstring host;
    INTERNET_PORT port{};
    bool secure{};
    std::wstring target;
};

bool ParseUrl(std::wstring_view url, HttpUrl& parsed) {
    if (url.empty() || url.size() > 16384 || url.find_first_of(L"\\#") != url.npos) return false;
    for (const wchar_t ch : url) {
        if (ch <= L' ' || (ch >= 0x7f && ch <= 0x9f)) return false;
    }
    URL_COMPONENTS parts{};
    parts.dwStructSize = sizeof(parts);
    parts.dwSchemeLength = parts.dwHostNameLength = parts.dwUserNameLength =
        parts.dwPasswordLength = parts.dwUrlPathLength = parts.dwExtraInfoLength = DWORD(-1);
    const auto& api = WinHttp();
    if (!api.available || !api.WinHttpCrackUrl(url.data(), static_cast<DWORD>(url.size()), ICU_REJECT_USERPWD, &parts) ||
        parts.dwHostNameLength == 0 || parts.dwUserNameLength || parts.dwPasswordLength) return false;
    parsed.host.assign(parts.lpszHostName, parts.dwHostNameLength);
    parsed.secure = parts.nScheme == INTERNET_SCHEME_HTTPS;
    if (!parsed.secure && (parts.nScheme != INTERNET_SCHEME_HTTP ||
        (parsed.host != L"127.0.0.1" && _wcsicmp(parsed.host.c_str(), L"localhost") != 0))) return false;
    parsed.port = parts.nPort;
    if (!parsed.port) return false;
    parsed.target = parts.dwUrlPathLength ? std::wstring(parts.lpszUrlPath, parts.dwUrlPathLength) : L"/";
    if (parts.dwExtraInfoLength) parsed.target.append(parts.lpszExtraInfo, parts.dwExtraInfoLength);
    return true;
}

std::wstring_view WithoutQuery(std::wstring_view url) {
    return url.substr(0, url.find(L'?'));
}

std::wstring_view Origin(std::wstring_view url) {
    return url.substr(0, url.find_first_of(L"/?", url.find(L"://") + 3));
}

bool IsFeedUrl(std::wstring_view url) {
    return WithoutQuery(url).ends_with(L".json");
}

std::wstring JoinPrefix(std::wstring_view prefix, std::wstring_view url) {
    if (prefix.find(L'?') != prefix.npos) return {};
    std::wstring joined(prefix);
    if (!prefix.ends_with(L'/')) joined += L'/';
    return joined.append(url);
}

std::wstring ResolveRedirect(std::wstring_view url, std::wstring_view location) {
    if (location.starts_with(L"//")) return std::wstring(url.substr(0, url.find(L':') + 1)).append(location);
    if (location.find(L':') < location.find_first_of(L"/?")) return std::wstring(location);
    if (location.starts_with(L'/')) return std::wstring(Origin(url)).append(location);
    const auto path = WithoutQuery(url);
    if (location.starts_with(L'?')) return std::wstring(path).append(location);
    const auto origin = Origin(url);
    if (path == origin) return std::wstring(origin) + L"/" + std::wstring(location);
    return std::wstring(path.substr(0, path.rfind(L'/') + 1)).append(location);
}

struct InternetHandle {
    HINTERNET value{};
    ~InternetHandle() { if (value) WinHttp().WinHttpCloseHandle(value); }
};

bool Fail(std::wstring& error, std::wstring message) {
    error = std::move(message);
    return false;
}

bool CheckCancelled(const std::atomic_bool* flag, std::wstring& error) {
    return !flag || !flag->load() || Fail(error, L"操作已取消");
}

bool WinHttpError(const std::atomic_bool* flag, std::wstring& error) {
    const DWORD code = GetLastError();
    return CheckCancelled(flag, error) && Fail(error, L"网络请求失败（WinHTTP " + std::to_wstring(code) + L"）");
}

std::wstring RedirectLocation(HINTERNET request) {
    const auto& api = WinHttp();
    DWORD bytes{};
    if (api.WinHttpQueryHeaders(request, WINHTTP_QUERY_LOCATION, WINHTTP_HEADER_NAME_BY_INDEX,
                            nullptr, &bytes, WINHTTP_NO_HEADER_INDEX) ||
        GetLastError() != ERROR_INSUFFICIENT_BUFFER || bytes > 32768 || bytes < sizeof(wchar_t)) return {};
    std::wstring value(bytes / sizeof(wchar_t), L'\0');
    if (!api.WinHttpQueryHeaders(request, WINHTTP_QUERY_LOCATION, WINHTTP_HEADER_NAME_BY_INDEX,
                             value.data(), &bytes, WINHTTP_NO_HEADER_INDEX)) return {};
    value.resize(bytes / sizeof(wchar_t));
    return value;
}

template<typename Sink>
bool Receive(std::wstring_view url, std::uint64_t max_bytes, int timeout_ms, ULONGLONG deadline,
             const std::atomic_bool* cancel_flag, Sink sink, std::wstring& error) {
    if (!CheckCancelled(cancel_flag, error)) return false;
    const auto& api = WinHttp();
    if (!api.available) return Fail(error, L"无法加载系统 WinHTTP");
    HttpUrl target;
    if (!ParseUrl(url, target)) return Fail(error, L"更新地址无效，须使用 HTTPS 或本地回环 HTTP");
    std::wstring current(url);
    InternetHandle session{api.WinHttpOpen(L"SorceryFontHook/1", target.secure ? WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY :
        WINHTTP_ACCESS_TYPE_NO_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0)};
    if (!session.value) return WinHttpError(cancel_flag, error);
    for (int redirects = 0; redirects <= 5; ++redirects) {
        auto ready = [&] {
            return CheckCancelled(cancel_flag, error) &&
                (GetTickCount64() < deadline || Fail(error, L"网络请求超时"));
        };
        if (!ready()) return false;
        const auto now = GetTickCount64();
        if (now >= deadline) return Fail(error, L"网络请求超时");
        const int timeout = static_cast<int>((std::min)(static_cast<ULONGLONG>(timeout_ms), deadline - now));
        if (!api.WinHttpSetTimeouts(session.value, timeout, timeout, timeout, timeout))
            return WinHttpError(cancel_flag, error);
        InternetHandle connection{api.WinHttpConnect(session.value, target.host.c_str(), target.port, 0)};
        if (!connection.value) return WinHttpError(cancel_flag, error);
        InternetHandle request{api.WinHttpOpenRequest(connection.value, L"GET", target.target.c_str(),
            nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, target.secure ? WINHTTP_FLAG_SECURE : 0)};
        if (!request.value) return WinHttpError(cancel_flag, error);
        DWORD disabled = WINHTTP_DISABLE_REDIRECTS | WINHTTP_DISABLE_COOKIES | WINHTTP_DISABLE_AUTHENTICATION;
        if (!api.WinHttpSetOption(request.value, WINHTTP_OPTION_DISABLE_FEATURE, &disabled, sizeof(disabled)) ||
            !api.WinHttpSendRequest(request.value, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                                WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
            !api.WinHttpReceiveResponse(request.value, nullptr)) return WinHttpError(cancel_flag, error);
        if (!ready()) return false;
        DWORD status{}, bytes = sizeof(status);
        if (!api.WinHttpQueryHeaders(request.value, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                 WINHTTP_HEADER_NAME_BY_INDEX, &status, &bytes, WINHTTP_NO_HEADER_INDEX))
            return WinHttpError(cancel_flag, error);
        if (status == 301 || status == 302 || status == 303 || status == 307 || status == 308) {
            const auto location = RedirectLocation(request.value);
            HttpUrl next;
            const auto next_url = ResolveRedirect(current, location);
            if (redirects == 5 || location.empty() || !ParseUrl(next_url, next) ||
                (!next.secure && (target.secure || _wcsicmp(target.host.c_str(), next.host.c_str()) != 0 ||
                                  target.port != next.port))) return Fail(error, L"更新服务器重定向无效");
            current = next_url;
            target = std::move(next);
            continue;
        }
        if (status != 200) return Fail(error, L"更新服务器返回 HTTP " + std::to_wstring(status));
        std::array<char, 32 * 1024> buffer;
        std::uint64_t total{};
        while (ready()) {
            DWORD count{};
            if (!api.WinHttpReadData(request.value, buffer.data(), static_cast<DWORD>(buffer.size()), &count))
                return WinHttpError(cancel_flag, error);
            if (!ready()) return false;
            if (!count) return true;
            if (count > max_bytes - total) return Fail(error, L"更新内容超出大小上限");
            total += count;
            if (!sink(std::string_view(buffer.data(), count), total)) return false;
        }
        return false;
    }
    return false;
}

struct TemporaryDownload {
    fs::path path;
    HANDLE file{INVALID_HANDLE_VALUE};
    bool owns_path{};
    void Close() {
        if (file != INVALID_HANDLE_VALUE) CloseHandle(std::exchange(file, INVALID_HANDLE_VALUE));
    }
    ~TemporaryDownload() {
        Close();
        if (owns_path) DeleteFileW(path.c_str());
    }
};

std::wstring Utf8ToWide(std::string_view text) {
    const int size = static_cast<int>(text.size());
    const int count = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), size, nullptr, 0);
    if (!count) return {};
    std::wstring wide(static_cast<std::size_t>(count), L'\0');
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), size, wide.data(), count);
    return wide;
}

bool ParsePercent(const native_json::JsonValue& value, double& out) {
    if (value.kind != native_json::JsonValue::Kind::number) return false;
    const char* begin = value.number_value.data();
    const char* end = begin + value.number_value.size();
    const auto parsed = std::from_chars(begin, end, out);
    return parsed.ec == std::errc{} && parsed.ptr == end && std::isfinite(out) && out >= 0 && out <= 100;
}

bool ReadInstalledIdentity(const fs::path& path, std::string& fingerprint, std::wstring& version) {
    std::ifstream file(path, std::ios::binary);
    if (!file) return false;
    std::string text(kFeedLimit + 1, '\0');
    file.read(text.data(), static_cast<std::streamsize>(text.size()));
    if (file.bad() || file.gcount() == static_cast<std::streamsize>(text.size())) return false;
    text.resize(static_cast<std::size_t>(file.gcount()));
    std::wstring error;
    const auto manifest = native_json::parse_json(text, error);
    if (!manifest) return false;
    std::string raw_version;
    native_json::string_member(*manifest, "version", raw_version, error, false);
    version = Utf8ToWide(raw_version);
    native_json::string_member(*manifest, "paratranz_fingerprint", fingerprint, error, false);
    Sha256 digest{};
    if (installer::parse_hex_digest(fingerprint, digest, true)) fingerprint = installer::hex_digest(digest);
    else fingerprint.clear();
    return !version.empty() || !fingerprint.empty();
}

}  // namespace

std::wstring ResolveFeedUrl(std::wstring_view mirror_url, std::wstring_view default_feed_url) {
    HttpUrl parsed;
    if (!ParseUrl(default_feed_url, parsed)) return {};
    if (mirror_url.empty()) return std::wstring(default_feed_url);
    if (!ParseUrl(mirror_url, parsed)) return {};
    const auto resolved = IsFeedUrl(mirror_url) ? std::wstring(mirror_url) : JoinPrefix(mirror_url, default_feed_url);
    return ParseUrl(resolved, parsed) ? resolved : std::wstring{};
}

std::wstring ResolveAssetUrl(std::wstring_view mirror_url, std::wstring_view feed_url,
                             std::wstring_view asset_url) {
    HttpUrl feed, asset, resolved;
    if (!ParseUrl(feed_url, feed) || !ParseUrl(asset_url, asset)) return {};
    if (mirror_url.empty()) return (asset.secure || !feed.secure) ? std::wstring(asset_url) : std::wstring{};
    if (!ParseUrl(mirror_url, resolved)) return {};
    std::wstring result;
    if (IsFeedUrl(mirror_url)) {
        if (Origin(asset_url) == Origin(feed_url)) return std::wstring(asset_url);
        const auto path = WithoutQuery(asset.target);
        const auto filename = path.substr(path.rfind(L'/') + 1);
        if (filename.empty() || filename == L"." || filename == L"..") return {};
        result = ResolveRedirect(feed_url, filename);
    } else {
        result = JoinPrefix(mirror_url, asset_url);
        if (asset_url.starts_with(std::wstring(WithoutQuery(mirror_url)) +
                                  (mirror_url.ends_with(L'/') ? L"" : L"/"))) result = asset_url;
    }
    return ParseUrl(result, resolved) ? result : std::wstring{};
}

bool HttpFetchText(std::wstring_view url, std::size_t max_bytes, int timeout_ms,
                   const std::atomic_bool* cancel_flag, std::string& out_text, std::wstring& out_error) {
    out_text.clear();
    out_error.clear();
    if (timeout_ms <= 0) return Fail(out_error, L"网络超时配置无效");
    std::string text;
    if (!Receive(url, max_bytes, timeout_ms, GetTickCount64() + static_cast<ULONGLONG>(timeout_ms),
        cancel_flag, [&](std::string_view chunk, std::uint64_t) { text.append(chunk); return true; },
        out_error)) return false;
    out_text = std::move(text);
    return true;
}

bool HttpDownloadVerifiedFile(std::wstring_view url, const fs::path& destination,
                              std::uint64_t expected_size, std::string_view expected_sha256,
                              std::uint64_t max_bytes, const DownloadProgress& progress_cb,
                              const std::atomic_bool* cancel_flag, std::wstring& out_error) {
    out_error.clear();
    if (!CheckCancelled(cancel_flag, out_error)) return false;
    Sha256 expected{}, actual{};
    if (!expected_size || expected_size > max_bytes ||
        !installer::parse_hex_digest(expected_sha256, expected, true))
        return Fail(out_error, L"更新包大小或 SHA-256 无效");

    static std::atomic_uint sequence{};
    auto path = destination;
    path += L".download." + std::to_wstring(GetCurrentProcessId()) + L"." +
        std::to_wstring(GetTickCount64()) + L"." + std::to_wstring(++sequence);
    TemporaryDownload download{std::move(path)};
    download.file = CreateFileW(download.path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                                CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (download.file == INVALID_HANDLE_VALUE) return Fail(out_error, L"无法创建更新包临时文件");
    download.owns_path = true;
    if (progress_cb) progress_cb(0.0);
    if (!Receive(url, expected_size, kNetworkTimeout, GetTickCount64() + 5 * 60 * 1000, cancel_flag,
        [&](std::string_view chunk, std::uint64_t total) {
            DWORD written{};
            const auto count = static_cast<DWORD>(chunk.size());
            if (!WriteFile(download.file, chunk.data(), count, &written, nullptr) || written != count)
                return Fail(out_error, L"无法写入更新包临时文件");
            if (progress_cb && total < expected_size)
                progress_cb(static_cast<double>(total) / static_cast<double>(expected_size));
            return true;
        }, out_error)) return false;
    std::uint64_t actual_size{};
    LARGE_INTEGER length{};
    if (!GetFileSizeEx(download.file, &length) || static_cast<std::uint64_t>(length.QuadPart) != expected_size)
        return Fail(out_error, L"更新包大小与清单不一致");
    if (!installer::sha256_handle(download.file, actual_size, actual) || actual != expected)
        return Fail(out_error, L"更新包 SHA-256 与清单不一致");
    download.Close();
    if (!CheckCancelled(cancel_flag, out_error)) return false;
    if (!MoveFileExW(download.path.c_str(), destination.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
        return Fail(out_error, L"无法保存更新包");
    download.owns_path = false;
    if (progress_cb) progress_cb(1.0);
    return true;
}

std::wstring FormatLocaleProgress(const LocaleUpdateInfo& info, bool show_reviewed) {
    if (!info.has_progress) return {};
    auto text = std::format(L"已翻译 {:.1f}%", info.translated_percent);
    if (info.checked_percent) text += std::format(L" · 已检查 {:.1f}%", *info.checked_percent);
    if (show_reviewed && info.reviewed_percent)
        text += std::format(L" · 已审核 {:.1f}%", *info.reviewed_percent);
    return text;
}

LocaleUpdateInfo CheckLocaleUpdate(const fs::path& game_root, std::wstring_view mirror_url,
                                   const std::atomic_bool* cancel_flag) {
    LocaleUpdateInfo info;
    const auto feed_url = ResolveFeedUrl(mirror_url, kLocaleUpdateFeedUrl);
    std::string text;
    if (!HttpFetchText(feed_url, kFeedLimit, kNetworkTimeout, cancel_flag, text, info.error)) return info;
    const auto feed = native_json::parse_json(text, info.error);
    if (!feed) return info;
    std::string schema;
    if (!native_json::string_member(*feed, "schema", schema, info.error) || schema != "sorcery-locale-update-feed/v1") {
        info.error = L"译文更新清单格式无效";
        return info;
    }
    std::string pak_format;
    if (!native_json::string_member(*feed, "pak_format", pak_format, info.error) || pak_format != "ast-tsv-v2") {
        info.status = LocaleUpdateStatus::error;
        info.error = L"在线译文源尚未切换至新版格式，请稍后再试";
        return info;
    }
    const auto* archive = feed->member("archive");
    const auto* progress = feed->member("progress");
    const auto* fingerprint_value = feed->member("paratranz_fingerprint");
    using Kind = native_json::JsonValue::Kind;
    const bool has_fingerprint = fingerprint_value && fingerprint_value->kind != Kind::null_value;
    std::string version, archive_url;
    std::int64_t size{};
    Sha256 fingerprint{}, digest{};
    if (!native_json::string_member(*feed, "version", version, info.error) ||
        (has_fingerprint && (fingerprint_value->kind != Kind::string ||
            !installer::parse_hex_digest(fingerprint_value->string_value, fingerprint))) ||
        !archive || !native_json::string_member(*archive, "url", archive_url, info.error) ||
        !native_json::string_member(*archive, "sha256", info.archive_sha256, info.error) ||
        !installer::parse_hex_digest(info.archive_sha256, digest, true) ||
        !native_json::integer_member(*archive, "size", size, info.error) || size <= 0 ||
        static_cast<std::uint64_t>(size) > kLocaleArchiveLimit) {
        info.error = L"译文更新清单格式无效";
        return info;
    }
    if (has_fingerprint) info.paratranz_fingerprint = fingerprint_value->string_value;
    if (progress && progress->kind != Kind::null_value) {
        const auto parse_optional_percent = [&](std::string_view key, std::optional<double>& out) {
            const auto* value = progress->member(key);
            if (!value || value->kind == Kind::null_value) return true;
            double percent{};
            if (!ParsePercent(*value, percent)) return false;
            out = percent;
            return true;
        };
        const auto* percent = progress->member("percent");
        if (!percent || !ParsePercent(*percent, info.translated_percent) ||
            !parse_optional_percent("checked_percent", info.checked_percent) ||
            !parse_optional_percent("reviewed_percent", info.reviewed_percent)) {
            info.error = L"译文更新清单格式无效";
            return info;
        }
        info.has_progress = true;
    }
    info.version = Utf8ToWide(version);
    info.archive_url = ResolveAssetUrl(mirror_url, feed_url, Utf8ToWide(archive_url));
    if (info.version.empty() || info.version.find(L'\0') != info.version.npos ||
        info.archive_url.empty()) {
        info.error = L"译文更新清单格式无效";
        return info;
    }
    info.archive_size = static_cast<std::uint64_t>(size);
    std::string local_fingerprint;
    std::wstring local_version;
    const bool installed = ReadInstalledIdentity(game_root / L"SorceryFontHook" / L"localization" /
        L"update.manifest.json", local_fingerprint, local_version);
    if (!CheckCancelled(cancel_flag, info.error)) return info;
    const bool same = installed && (local_fingerprint.empty() || info.paratranz_fingerprint.empty() ? local_version == info.version :
        local_fingerprint == info.paratranz_fingerprint);
    info.status = same ? LocaleUpdateStatus::up_to_date : LocaleUpdateStatus::available;
    return info;
}

bool DownloadLocaleUpdate(const LocaleUpdateInfo& info, const fs::path& destination_zip,
                          const DownloadProgress& progress_cb, const std::atomic_bool* cancel_flag,
                          std::wstring& out_error) {
    return HttpDownloadVerifiedFile(info.archive_url, destination_zip, info.archive_size, info.archive_sha256,
                                    kLocaleArchiveLimit, progress_cb, cancel_flag, out_error);
}

}  // namespace sfh::launcher

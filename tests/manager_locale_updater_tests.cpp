#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <winsock2.h>

#include "../settings-app/manager_locale_updater.h"
#include "sfh/native_archive_io.h"
#include "test_framework.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <map>
#include <thread>
#include <vector>

#pragma comment(lib, "Ws2_32.lib")

namespace sfh::test {
namespace {

namespace fs = std::filesystem;
using namespace std::chrono_literals;
using namespace launcher;

struct Response {
    std::string body;
    std::string location;
    int first_status{};
    bool truncate_first{};
    std::atomic_bool* waiting{};
    int status_responses{1};
    int requests{};
};

class LoopbackServer {
public:
    LoopbackServer() {
        WSADATA data{};
        SFH_REQUIRE(WSAStartup(MAKEWORD(2, 2), &data) == 0);
        listener_ = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        SFH_REQUIRE(listener_ != INVALID_SOCKET);
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        SFH_REQUIRE(bind(listener_, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0);
        int length = sizeof(address);
        SFH_REQUIRE(getsockname(listener_, reinterpret_cast<sockaddr*>(&address), &length) == 0);
        port_ = ntohs(address.sin_port);
        SFH_REQUIRE(listen(listener_, SOMAXCONN) == 0);
    }

    ~LoopbackServer() {
        worker_.request_stop();
        if (worker_.joinable()) worker_.join();
        closesocket(listener_);
        WSACleanup();
    }

    std::wstring Url(std::wstring_view path) const {
        return (L"http://127.0.0.1:" + std::to_wstring(port_)).append(path);
    }

    void Start(std::map<std::string, Response> responses) {
        worker_ = std::jthread([this, responses = std::move(responses)](std::stop_token stop) mutable {
            while (!stop.stop_requested()) {
                fd_set fds;
                FD_ZERO(&fds);
                FD_SET(listener_, &fds);
                timeval wait{0, 50000};
                if (select(0, &fds, nullptr, nullptr, &wait) <= 0) continue;
                const auto client = accept(listener_, nullptr, nullptr);
                if (client == INVALID_SOCKET) continue;
                const DWORD timeout = 2000;
                setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout));
                setsockopt(client, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout));
                Serve(client, responses);
                closesocket(client);
            }
        });
    }

private:
    static void Send(SOCKET client, std::string_view data) {
        while (!data.empty()) {
            const int count = send(client, data.data(), static_cast<int>(data.size()), 0);
            if (count <= 0) break;
            data.remove_prefix(static_cast<std::size_t>(count));
        }
    }

    static void Serve(SOCKET client, std::map<std::string, Response>& responses) {
        std::string request;
        char buffer[1024];
        while (request.size() < 16384 && request.find("\r\n\r\n") == request.npos) {
            const int count = recv(client, buffer, sizeof(buffer), 0);
            if (count <= 0) return;
            request.append(buffer, static_cast<std::size_t>(count));
        }
        const auto end = request.find(' ', 4);
        const auto found = responses.find(request.substr(4, end - 4));
        if (found == responses.end()) {
            Send(client, "HTTP/1.1 404 Not Found\r\nConnection: close\r\nContent-Length: 0\r\n\r\n");
            return;
        }
        auto& response = found->second;
        const bool first = ++response.requests == 1;
        if (response.first_status && response.requests <= response.status_responses) {
            Send(client, "HTTP/1.1 " + std::to_string(response.first_status) +
                " Test\r\nConnection: close\r\nContent-Length: 0\r\n\r\n");
        } else if (!response.location.empty()) {
            Send(client, "HTTP/1.1 302 Found\r\nConnection: close\r\nContent-Length: 0\r\nLocation: " +
                         response.location + "\r\n\r\n");
        } else {
            Send(client, "HTTP/1.1 200 OK\r\nConnection: close\r\nContent-Length: " +
                         std::to_string(response.body.size()) + "\r\n\r\n");
            if (response.waiting || (first && response.truncate_first)) {
                Send(client, std::string_view(response.body).substr(0, 64 * 1024));
                if (response.waiting) {
                    response.waiting->store(true);
                    recv(client, buffer, sizeof(buffer), 0);
                }
            } else {
                Send(client, response.body);
            }
        }
    }

    SOCKET listener_{INVALID_SOCKET};
    unsigned short port_{};
    std::jthread worker_;
};

struct TempDirectory {
    fs::path path = fs::temp_directory_path() / (L"sfh-locale-updater-" +
        std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64()));

    TempDirectory() { SFH_REQUIRE(fs::create_directory(path)); }
    ~TempDirectory() {
        std::error_code error;
        fs::remove_all(path, error);
    }
};

std::string Hash(std::string_view body) {
    installer::Sha256 digest{};
    SFH_REQUIRE(installer::sha256_bytes(std::as_bytes(std::span(body)), digest));
    return installer::hex_digest(digest, true);
}

std::string ReadFile(const fs::path& path) {
    std::ifstream file(path, std::ios::binary);
    SFH_REQUIRE(file);
    return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

}  // namespace

SFH_TEST(locale_updater_resolves_official_prefix_and_complete_mirror_urls) {
    constexpr auto feed = L"https://github.com/org/repo/releases/download/tag/locale-update.json";
    constexpr auto asset = L"https://github.com/org/repo/releases/download/tag/update.zip";
    SFH_REQUIRE(ResolveFeedUrl(L"", feed) == feed);
    SFH_REQUIRE(ResolveAssetUrl(L"", feed, asset) == asset);
    for (const auto mirror : {L"https://mirror.example", L"https://mirror.example/"}) {
        const auto mirror_feed = ResolveFeedUrl(mirror, feed);
        const auto mirror_asset = std::wstring(L"https://mirror.example/") + asset;
        SFH_REQUIRE(mirror_feed == std::wstring(L"https://mirror.example/") + feed);
        SFH_REQUIRE(ResolveAssetUrl(mirror, mirror_feed, asset) == mirror_asset);
        SFH_REQUIRE(ResolveAssetUrl(mirror, mirror_feed, mirror_asset) == mirror_asset);
    }
    constexpr auto full = L"https://mirror.example/sfh/locale-update.json?key=foo";
    SFH_REQUIRE(ResolveFeedUrl(full, feed) == full);
    SFH_REQUIRE(ResolveAssetUrl(full, full, asset) == L"https://mirror.example/sfh/update.zip");
    SFH_REQUIRE(ResolveAssetUrl(full, full, L"https://mirror.example/files/update.zip?sig=123") ==
                L"https://mirror.example/files/update.zip?sig=123");
    SFH_REQUIRE(ResolveFeedUrl(L"http://localhost:1234/locale-update.json", feed) ==
                L"http://localhost:1234/locale-update.json");
    for (const auto invalid : {L"file:///update.json", L"http://example.test/update.json",
        L"http://127.0.0.1.evil.example/locale-update.json", L"https://user:pass@mirror.example/update.json",
        L"https://mirror.example/\r\nInjected", L"https://mirror.example\\update.json"}) {
        SFH_REQUIRE(ResolveFeedUrl(invalid, feed).empty());
        SFH_REQUIRE(ResolveAssetUrl(L"", feed, invalid).empty());
    }
    SFH_REQUIRE(ResolveAssetUrl(L"", feed, L"http://127.0.0.1:1234/update.zip").empty());
}

SFH_TEST(locale_updater_loopback_checks_fingerprint_and_version_and_downloads_verified_zip) {
    LoopbackServer server;
    const std::string body(96 * 1024, 'z');
    const std::string fingerprint(64, 'a');
    const auto hash = Hash(body);
    const auto archive = "\"archive\":{\"size\":" + std::to_string(body.size()) +
        ",\"url\":\"https://example.test/remote/update.zip\",\"sha256\":\"" + hash + "\"}}";
    const std::string prefix = R"({"schema":"sorcery-locale-update-feed/v1","version":"locale-preview",)";
    const auto supported_prefix = prefix + R"("pak_format":"ast-tsv-v2",)";
    const auto feed = supported_prefix + "\"paratranz_fingerprint\":\"" + fingerprint +
        R"(","progress":{"percent":88.5,"checked_percent":8.7,"reviewed_percent":1.6},)" + archive;
    const auto preview = supported_prefix + R"("paratranz_fingerprint":null,"progress":null,)" + archive;
    server.Start({{"/sfh/locale-update.json", {{}, "feed.json"}}, {"/sfh/feed.json", {feed, {}}},
                  {"/sfh/preview.json", {preview, {}}}, {"/sfh/update.zip", {body, {}}},
                  {"/sfh/no-progress.json", {supported_prefix + archive, {}}},
                  {"/sfh/old-progress.json", {supported_prefix + R"("progress":{"percent":100},)" + archive, {}}},
                  {"/sfh/null-progress.json", {supported_prefix +
                      R"("progress":{"percent":0,"checked_percent":null,"reviewed_percent":null},)" + archive, {}}},
                  {"/sfh/bad-percent.json", {supported_prefix + R"("progress":{"percent":101},)" + archive, {}}},
                  {"/sfh/bad-checked.json", {supported_prefix +
                      R"("progress":{"percent":100,"checked_percent":-1},)" + archive, {}}},
                  {"/sfh/bad-reviewed.json", {supported_prefix +
                      R"("progress":{"percent":100,"reviewed_percent":101},)" + archive, {}}},
                  {"/sfh/bad-type.json", {supported_prefix +
                      R"("progress":{"percent":100,"reviewed_percent":"1.6"},)" + archive, {}}},
                  {"/sfh/legacy.json", {prefix + archive, {}}},
                  {"/sfh/invalid-format-type.json", {prefix + R"("pak_format":2,)" + archive, {}}},
                  {"/sfh/unsupported-format.json", {prefix + R"("pak_format":"ast-tsv-v1",)" + archive, {}}}});

    TempDirectory temp;
    const auto mirror = server.Url(L"/sfh/locale-update.json");
    const auto info = CheckLocaleUpdate(temp.path, mirror);
    SFH_REQUIRE(info.status == LocaleUpdateStatus::available);
    SFH_REQUIRE(info.version == L"locale-preview");
    SFH_REQUIRE(info.paratranz_fingerprint == fingerprint);
    SFH_REQUIRE(info.has_progress && info.translated_percent == 88.5);
    SFH_REQUIRE(info.checked_percent == 8.7 && info.reviewed_percent == 1.6);
    SFH_REQUIRE(FormatLocaleProgress(info, false) == L"已翻译 88.5% · 已检查 8.7%");
    SFH_REQUIRE(FormatLocaleProgress(info, true) == L"已翻译 88.5% · 已检查 8.7% · 已审核 1.6%");
    SFH_REQUIRE(info.archive_url == server.Url(L"/sfh/update.zip"));

    for (const auto path : {L"/sfh/no-progress.json", L"/sfh/preview.json"}) {
        const auto absent = CheckLocaleUpdate(temp.path, server.Url(path));
        SFH_REQUIRE(absent.status == LocaleUpdateStatus::available && !absent.has_progress);
        SFH_REQUIRE(FormatLocaleProgress(absent, true).empty());
    }
    const auto old = CheckLocaleUpdate(temp.path, server.Url(L"/sfh/old-progress.json"));
    SFH_REQUIRE(old.status == LocaleUpdateStatus::available && old.has_progress);
    SFH_REQUIRE(!old.checked_percent && !old.reviewed_percent);
    SFH_REQUIRE(FormatLocaleProgress(old, true) == L"已翻译 100.0%");
    const auto nulls = CheckLocaleUpdate(temp.path, server.Url(L"/sfh/null-progress.json"));
    SFH_REQUIRE(nulls.status == LocaleUpdateStatus::available && nulls.has_progress);
    SFH_REQUIRE(FormatLocaleProgress(nulls, true) == L"已翻译 0.0%");

    for (const auto path : {L"/sfh/bad-percent.json", L"/sfh/bad-checked.json", L"/sfh/bad-reviewed.json",
                            L"/sfh/bad-type.json"}) {
        const auto rejected = CheckLocaleUpdate(temp.path, server.Url(path));
        SFH_REQUIRE(rejected.status == LocaleUpdateStatus::error && rejected.error == L"译文更新清单格式无效");
    }

    for (const auto path : {L"/sfh/legacy.json", L"/sfh/invalid-format-type.json", L"/sfh/unsupported-format.json"}) {
        const auto rejected = CheckLocaleUpdate(temp.path, server.Url(path));
        SFH_REQUIRE(rejected.status == LocaleUpdateStatus::error);
        SFH_REQUIRE(rejected.error == L"在线译文源尚未切换至新版格式，请稍后再试");
        SFH_REQUIRE(rejected.archive_url.empty());
    }

    const auto zip = temp.path / L"download.zip";
    std::vector<double> progress;
    std::wstring error;
    SFH_REQUIRE(DownloadLocaleUpdate(info, zip, [&](double value) { progress.push_back(value); }, nullptr, error));
    SFH_REQUIRE(progress.size() >= 3 && progress.front() == 0.0 && progress.back() == 1.0);
    SFH_REQUIRE(ReadFile(zip) == body);

    auto bad = info;
    bad.archive_sha256[0] = hash[0] == '0' ? '1' : '0';
    SFH_REQUIRE(!DownloadLocaleUpdate(bad, zip, {}, nullptr, error));
    SFH_REQUIRE(error.find(L"SHA-256") != error.npos);
    SFH_REQUIRE(ReadFile(zip) == body);
    bad = info;
    ++bad.archive_size;
    SFH_REQUIRE(!DownloadLocaleUpdate(bad, zip, {}, nullptr, error));
    SFH_REQUIRE(error.find(L"大小") != error.npos);
    std::atomic_bool cancel{};
    SFH_REQUIRE(!DownloadLocaleUpdate(info, zip, [&](double value) { if (value > 0) cancel = true; }, &cancel, error));
    SFH_REQUIRE(cancel && !error.empty() && ReadFile(zip) == body);
    SFH_REQUIRE(std::distance(fs::directory_iterator(temp.path), fs::directory_iterator{}) == 1);

    const auto manifest = temp.path / L"SorceryFontHook" / L"localization" / L"update.manifest.json";
    fs::create_directories(manifest.parent_path());
    std::ofstream(manifest) << "{\"version\":\"previous\",\"paratranz_fingerprint\":\"" << fingerprint << "\"}";
    SFH_REQUIRE(CheckLocaleUpdate(temp.path, mirror).status == LocaleUpdateStatus::up_to_date);
    SFH_REQUIRE(CheckLocaleUpdate(temp.path, server.Url(L"/sfh/preview.json")).status == LocaleUpdateStatus::available);
    std::ofstream(manifest) << "{\"version\":\"locale-preview\",\"paratranz_fingerprint\":\""
                            << std::string(64, 'b') << "\"}";
    SFH_REQUIRE(CheckLocaleUpdate(temp.path, mirror).status == LocaleUpdateStatus::available);
    SFH_REQUIRE(CheckLocaleUpdate(temp.path, server.Url(L"/sfh/preview.json")).status == LocaleUpdateStatus::up_to_date);
    std::ofstream(manifest) << R"({"version":"locale-preview"})";
    SFH_REQUIRE(CheckLocaleUpdate(temp.path, mirror).status == LocaleUpdateStatus::up_to_date);
}

SFH_TEST(locale_updater_rejects_unsafe_redirects_and_limits_loopback_response) {
    LoopbackServer server;
    server.Start({{"/ok", {"123456789", {}}}, {"/redirect", {{}, "/ok"}},
                  {"/scheme", {{}, "file:///unsafe"}}, {"/remote", {{}, "http://example.test/no"}},
                  {"/chain", {{}, "/chain"}}});
    std::string text;
    std::wstring error;
    SFH_REQUIRE(HttpFetchText(server.Url(L"/redirect"), 9, 3000, nullptr, text, error));
    SFH_REQUIRE(text == "123456789" && error.empty());
    for (const auto path : {L"/scheme", L"/remote", L"/chain"}) {
        SFH_REQUIRE(!HttpFetchText(server.Url(path), 100, 3000, nullptr, text, error));
        SFH_REQUIRE(text.empty() && error.find(L"重定向") != error.npos);
    }
    SFH_REQUIRE(!HttpFetchText(server.Url(L"/ok"), 8, 3000, nullptr, text, error));
    SFH_REQUIRE(text.empty() && !error.empty());
    const std::atomic_bool cancel{true};
    SFH_REQUIRE(!HttpFetchText(server.Url(L"/ok"), 100, 3000, &cancel, text, error));
    SFH_REQUIRE(text.empty() && error.find(L"取消") != error.npos);
}

SFH_TEST(locale_updater_retries_transient_responses_and_restarts_partial_downloads) {
    LoopbackServer server;
    const std::string body(96 * 1024, 'x');
    server.Start({{"/retry", {"recovered", {}, 503}}, {"/missing", {"unexpected", {}, 404}},
                  {"/exhausted", {"recovered", {}, 503, false, nullptr, 3}},
                  {"/partial.zip", {body, {}, 0, true}}});
    std::string text;
    std::wstring error;
    SFH_REQUIRE(HttpFetchText(server.Url(L"/retry"), 100, 3000, nullptr, text, error));
    SFH_REQUIRE(text == "recovered" && error.empty());
    SFH_REQUIRE(!HttpFetchText(server.Url(L"/missing"), 100, 3000, nullptr, text, error));
    SFH_REQUIRE(text.empty() && error.find(L"HTTP 404") != error.npos);
    SFH_REQUIRE(!HttpFetchText(server.Url(L"/exhausted"), 100, 3000, nullptr, text, error));
    SFH_REQUIRE(text.empty() && error.find(L"HTTP 503") != error.npos);
    SFH_REQUIRE(HttpFetchText(server.Url(L"/exhausted"), 100, 3000, nullptr, text, error));
    SFH_REQUIRE(text == "recovered" && error.empty());

    TempDirectory temp;
    const auto zip = temp.path / L"download.zip";
    int starts = 0;
    SFH_REQUIRE(HttpDownloadVerifiedFile(server.Url(L"/partial.zip"), zip, body.size(), Hash(body), body.size(),
        [&](double progress) { if (progress == 0) ++starts; }, nullptr, error));
    SFH_REQUIRE(starts == 2 && error.empty());
    SFH_REQUIRE(ReadFile(zip) == body);
    SFH_REQUIRE(std::distance(fs::directory_iterator(temp.path), fs::directory_iterator{}) == 1);
}

SFH_TEST(locale_updater_cancels_a_stalled_read_without_leaving_partial_zip) {
    std::atomic_bool waiting{}, received{}, cancel{};
    LoopbackServer server;
    const std::string body(96 * 1024, 'x');
    server.Start({{"/stall.zip", {body, {}, 0, false, &waiting}}});
    TempDirectory temp;
    const auto zip = temp.path / L"download.zip";
    std::ofstream(zip, std::ios::binary) << "installed";

    auto cancelled_at = std::chrono::steady_clock::time_point{};
    std::jthread ui([&](std::stop_token stop) {
        while (!stop.stop_requested() && (!waiting || !received)) std::this_thread::sleep_for(5ms);
        if (stop.stop_requested()) return;
        std::this_thread::sleep_for(100ms);
        cancelled_at = std::chrono::steady_clock::now();
        cancel = true;
    });
    std::wstring error;
    SFH_REQUIRE(!HttpDownloadVerifiedFile(server.Url(L"/stall.zip"), zip, body.size(), Hash(body), body.size(),
        [&](double progress) { if (progress > 0) received = true; }, &cancel, error));
    const auto finished = std::chrono::steady_clock::now();
    ui.request_stop();
    ui.join();
    SFH_REQUIRE(cancel && error == L"操作已取消");
    SFH_REQUIRE(finished - cancelled_at < 1s);
    SFH_REQUIRE(ReadFile(zip) == "installed");
    SFH_REQUIRE(std::distance(fs::directory_iterator(temp.path), fs::directory_iterator{}) == 1);
}

}  // namespace sfh::test

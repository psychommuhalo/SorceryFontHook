#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <winsock2.h>
#include <windows.h>
#include <tlhelp32.h>

#include "test_framework.h"

#include "../tools/manager_font_builder.h"
#include "sfh/native_archive_io.h"
#include "sfh/native_json.h"

#include <atomic>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <map>
#include <thread>
#include <vector>

#pragma comment(lib, "Ws2_32.lib")

namespace {

namespace fs = std::filesystem;
using namespace sfh::launcher;
using namespace sfh::launcher::font_builder;

struct TempDirectory {
    fs::path path = fs::temp_directory_path() / (L"sfh-font-builder-test-" +
        std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(++sequence));

    TempDirectory() { SFH_REQUIRE(fs::create_directory(path)); }
    ~TempDirectory() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }

    inline static unsigned sequence{};
};

void WriteFile(const fs::path& path, std::string_view contents) {
    fs::create_directories(path.parent_path());
    std::ofstream file(path, std::ios::binary);
    SFH_REQUIRE(file.write(contents.data(), static_cast<std::streamsize>(contents.size())));
}

std::string ReadFile(const fs::path& path) {
    std::ifstream file(path, std::ios::binary);
    SFH_REQUIRE(file);
    return {std::istreambuf_iterator<char>(file), {}};
}

void PrepareInstalledKit(const fs::path& game, std::string_view cli) {
    const auto kit = game / L"SorceryFontHook/tools/font-builder";
    WriteFile(game / L"common.obb", "original OBB");
    WriteFile(kit / L".installed.json", R"({"schema":"sorcery-font-builder-install/v1","version":"old","sha256":")" +
        std::string(64, 'a') + "\"}");
    WriteFile(kit / L"python/python.exe", "");
    WriteFile(kit / L"app/packages/packager/font_builder_cli.py", cli);
    WriteFile(kit / L"profiles/font-profiles/Baskerville/font-converter.ini", "");
    WriteFile(kit / L"tools/msdf-atlas-gen.exe", "");
}

void AppendLittleEndian(std::string& bytes, std::uint32_t value, unsigned width) {
    for (unsigned i = 0; i < width; ++i) bytes.push_back(static_cast<char>(value >> (i * 8)));
}

std::string StoredZip(std::initializer_list<std::string_view> names) {
    std::string zip, directory;
    for (const auto name : names) {
        const auto offset = static_cast<std::uint32_t>(zip.size());
        const auto length = static_cast<std::uint32_t>(name.size());
        AppendLittleEndian(zip, 0x04034b50, 4);
        AppendLittleEndian(zip, 20, 2);
        zip.append(20, '\0');
        AppendLittleEndian(zip, length, 2);
        zip.append(2, '\0');
        zip.append(name);
        AppendLittleEndian(directory, 0x02014b50, 4);
        AppendLittleEndian(directory, 20, 2);
        AppendLittleEndian(directory, 20, 2);
        directory.append(20, '\0');
        AppendLittleEndian(directory, length, 2);
        directory.append(12, '\0');
        AppendLittleEndian(directory, offset, 4);
        directory.append(name);
    }
    const auto offset = static_cast<std::uint32_t>(zip.size());
    zip += directory;
    AppendLittleEndian(zip, 0x06054b50, 4);
    zip.append(4, '\0');
    AppendLittleEndian(zip, static_cast<std::uint32_t>(names.size()), 2);
    AppendLittleEndian(zip, static_cast<std::uint32_t>(names.size()), 2);
    AppendLittleEndian(zip, static_cast<std::uint32_t>(directory.size()), 4);
    AppendLittleEndian(zip, offset, 4);
    zip.append(2, '\0');
    return zip;
}

std::string FeedText(std::wstring_view url, std::string_view version, std::size_t size, std::string_view hash) {
    std::string ascii_url;
    for (const auto ch : url) {
        SFH_REQUIRE(ch <= 127);
        ascii_url.push_back(static_cast<char>(ch));
    }
    return R"({"schema":"sorcery-font-builder-feed/v1","version":")" + std::string(version) +
        R"(","archive":{"url":")" + ascii_url + R"(","size":)" +
        std::to_string(size) + R"(,"sha256":")" + std::string(hash) + R"("}})";
}

class LoopbackServer {
public:
    LoopbackServer() {
        WSADATA data{};
        SFH_REQUIRE(WSAStartup(MAKEWORD(2, 2), &data) == 0);
        listener_ = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        SFH_REQUIRE(listener_ != INVALID_SOCKET);
        address_.sin_family = AF_INET;
        address_.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        SFH_REQUIRE(bind(listener_, reinterpret_cast<sockaddr*>(&address_), sizeof(address_)) == 0);
        int length = sizeof(address_);
        SFH_REQUIRE(getsockname(listener_, reinterpret_cast<sockaddr*>(&address_), &length) == 0);
        SFH_REQUIRE(listen(listener_, SOMAXCONN) == 0);
    }

    ~LoopbackServer() {
        worker_.request_stop();
        worker_.join();
        closesocket(listener_);
        WSACleanup();
    }

    std::wstring Url(std::wstring_view path) const {
        return (L"http://127.0.0.1:" + std::to_wstring(ntohs(address_.sin_port))).append(path);
    }

    void Start(std::map<std::string, std::string> responses) {
        worker_ = std::jthread([this, responses = std::move(responses)](std::stop_token stop) {
            while (!stop.stop_requested()) {
                fd_set readable;
                FD_ZERO(&readable);
                FD_SET(listener_, &readable);
                timeval poll{0, 50000};
                if (select(0, &readable, nullptr, nullptr, &poll) != 1) continue;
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
    static void Serve(SOCKET client, const std::map<std::string, std::string>& responses) {
        std::string request;
        while (request.size() < 4096 && request.find("\r\n\r\n") == request.npos) {
            char buffer[512];
            const int count = recv(client, buffer, sizeof(buffer), 0);
            if (count <= 0) return;
            request.append(buffer, static_cast<std::size_t>(count));
        }
        const auto end = request.find(' ', 4);
        if (!request.starts_with("GET ") || end == request.npos) return;
        const auto found = responses.find(request.substr(4, end - 4));
        std::string response = "HTTP/1.1 404 Not Found\r\nConnection: close\r\nContent-Length: 0\r\n\r\n";
        if (found != responses.end()) {
            response = "HTTP/1.1 200 OK\r\nConnection: close\r\nContent-Length: " +
                std::to_string(found->second.size()) + "\r\n\r\n" + found->second;
        }
        std::string_view remaining = response;
        while (!remaining.empty()) {
            const int count = send(client, remaining.data(), static_cast<int>(remaining.size()), 0);
            if (count <= 0) return;
            remaining.remove_prefix(static_cast<std::size_t>(count));
        }
    }

    SOCKET listener_{INVALID_SOCKET};
    sockaddr_in address_{};
    std::jthread worker_;
};

SFH_TEST(font_builder_rejects_invalid_arguments_without_side_effects) {
    TempDirectory temp;
    const std::atomic_bool cancel{false};
    std::wstring error;
    SFH_REQUIRE(!RunFontBuilder(temp.path, L"", temp.path / L"missing.ttf", L"Baskerville", false, cancel, {}, error));
    SFH_REQUIRE(error == L"构字参数无效");
    SFH_REQUIRE(fs::is_empty(temp.path));
}

SFH_TEST(font_builder_honors_cancellation_before_download_or_build) {
    TempDirectory temp;
    const auto font = temp.path / L"source.ttf";
    WriteFile(font, "font");
    WriteFile(temp.path / L"common.obb", "original OBB");
    const std::atomic_bool cancel{true};
    std::wstring error;
    SFH_REQUIRE(!RunFontBuilder(temp.path, L"", font, L"Baskerville", false, cancel,
        [](int, const std::wstring&) { SFH_REQUIRE(false); }, error));
    SFH_REQUIRE(error == L"操作已取消");
    SFH_REQUIRE(!fs::exists(temp.path / L"SorceryFontHook"));
}

SFH_TEST(font_builder_batch_catalog_and_argument_validation) {
    const std::pair<std::wstring_view, std::wstring_view> expected[]{
        {L"Baskerville", L"正文 · 标准"}, {L"Baskerville-Bold", L"正文 · 粗体"},
        {L"Baskerville-BoldItalic", L"正文 · 粗斜体"}, {L"Baskerville-Italic", L"选项 · 斜体"},
        {L"Helvetica", L"界面 · 标准"}, {L"Helvetica-Bold", L"界面 · 粗体"},
        {L"Helvetica-Oblique", L"界面 · 斜体"}, {L"Journal", L"笔记"}, {L"ShangriLaNF", L"装饰标题"},
    };
    const auto catalog = FontProfileCatalog();
    SFH_REQUIRE(catalog.size() == std::size(expected));
    for (std::size_t i = 0; i < catalog.size(); ++i) {
        SFH_REQUIRE(expected[i].first == catalog[i].profile_name);
        SFH_REQUIRE(expected[i].second == catalog[i].display_name);
        SFH_REQUIRE(*catalog[i].usage_hint);
        SFH_REQUIRE(catalog[i].in_body_preset == (i < 3));
        SFH_REQUIRE(catalog[i].in_choice_preset == (i == 3));
        SFH_REQUIRE(catalog[i].in_ui_preset == (i >= 4 && i <= 6));
    }

    TempDirectory temp;
    const auto font = temp.path / L"source.TTF";
    const auto collection = temp.path / L"source.ttc";
    const auto directory = temp.path / L"folder.otf";
    WriteFile(font, "font");
    WriteFile(collection, "collection");
    SFH_REQUIRE(fs::create_directory(directory));
    const std::vector<FontProfileAssignment> invalid_batches[]{
        {}, {{L"", font}}, {{L"Unknown", font}}, {{L"Baskerville", font}, {L"Baskerville", font}},
        {{L"Baskerville", collection}}, {{L"Baskerville", directory}}, {{L"Baskerville", temp.path / L"missing.ttf"}},
    };
    std::atomic_bool cancel{false};
    std::wstring error;
    const FontBuilderProgress unexpected_progress = [](int, const std::wstring&) { SFH_REQUIRE(false); };
    for (const auto& assignments : invalid_batches) {
        SFH_REQUIRE(!RunFontBuilderBatch(temp.path, L"", assignments, true, cancel, unexpected_progress, error));
        SFH_REQUIRE(!error.empty());
    }
    const FontProfileAssignment valid[]{{L"Baskerville", font}};
    SFH_REQUIRE(!RunFontBuilderBatch(temp.path, L"http://127.0.0.1:1/", valid, true, cancel, unexpected_progress, error));
    SFH_REQUIRE(error.find(L"HTTPS") != error.npos);
    cancel = true;
    SFH_REQUIRE(!RunFontBuilderBatch(temp.path, L"", valid, true, cancel, unexpected_progress, error));
    SFH_REQUIRE(error == L"操作已取消");
    SFH_REQUIRE(!fs::exists(temp.path / L"SorceryFontHook"));
}

SFH_TEST(font_builder_reports_json_progress_and_child_errors) {
    std::vector<std::pair<int, std::wstring>> messages;
    const FontBuilderProgress progress = [&](int percent, const std::wstring& text) { messages.emplace_back(percent, text); };
    std::wstring error;
    ReportProgressLine("native tool log", progress, error);
    ReportProgressLine(R"({"phase":"build","profile":"Baskerville","percent":42,"message":"构字"})", progress, error);
    ReportProgressLine(R"({"phase":"done","percent":105,"message":"发布完成"})", progress, error);
    ReportProgressLine(R"({"phase":"error","percent":-1,"message":"字体无效"})", progress, error);
    const std::vector<std::pair<int, std::wstring>> expected{
        {42, L"Baskerville: 构字"}, {100, L"发布完成"}, {0, L"字体无效"}
    };
    SFH_REQUIRE(messages == expected);
    SFH_REQUIRE(error == L"字体无效");
}

SFH_TEST(font_builder_restores_old_fonts_after_cancel_and_publish_failure) {
    TempDirectory temp;
    const auto source = temp.path / L"output";
    const auto destination = temp.path / L"fonts" / L"distance";
    WriteFile(source / L"A.font", "new font");
    WriteFile(source / L"B.ktx", "new atlas");
    WriteFile(source / L"C.font", "new second font");
    WriteFile(destination / L"A.font", "old font");
    WriteFile(destination / L"C.font", "old second font");
    WriteFile(destination / L"other.font", "unselected");

    std::atomic_bool cancel{false};
    std::wstring error;
    SFH_REQUIRE(!DeployOutput(source, destination, cancel, [&](int percent, const std::wstring&) {
        SFH_REQUIRE(percent > 95 && percent < 100);
        SFH_REQUIRE(ReadFile(destination / L"A.font") == "new font");
        cancel = true;
    }, error));
    SFH_REQUIRE(cancel && error == L"操作已取消");
    SFH_REQUIRE(ReadFile(destination / L"A.font") == "old font");
    SFH_REQUIRE(ReadFile(destination / L"C.font") == "old second font");
    SFH_REQUIRE(!fs::exists(destination / L"B.ktx"));

    cancel = false;
    SFH_REQUIRE(!DeployOutput(source, destination, cancel, [&](int, const std::wstring&) {
        SFH_REQUIRE(fs::create_directory(destination / L"B.ktx"));
    }, error));
    SFH_REQUIRE(error.find(L"无法部署构字产物") != error.npos);
    SFH_REQUIRE(ReadFile(destination / L"A.font") == "old font");
    SFH_REQUIRE(ReadFile(destination / L"C.font") == "old second font");
    SFH_REQUIRE(ReadFile(destination / L"other.font") == "unselected");
    SFH_REQUIRE(fs::remove(destination / L"B.ktx"));
    SFH_REQUIRE(DeployOutput(source, destination, cancel, {}, error));
    SFH_REQUIRE(ReadFile(destination / L"A.font") == "new font");
    SFH_REQUIRE(ReadFile(destination / L"B.ktx") == "new atlas");
    SFH_REQUIRE(ReadFile(destination / L"C.font") == "new second font");
    SFH_REQUIRE(ReadFile(destination / L"other.font") == "unselected");
    SFH_REQUIRE(std::distance(fs::directory_iterator(destination.parent_path()), fs::directory_iterator{}) == 1);
}

SFH_TEST(font_builder_resolves_the_configured_mirror_and_validates_feed_manifest) {
    const auto official_url = FeedUrl(L"");
    const auto asset = L"https://github.com/psychommuhalo/SorceryFontHook/releases/download/v1/kit.zip";
    const std::wstring mirror_setting = L"https://mirror.example/repo/releases/download/locale-latest/locale-update.json?token=x";
    const auto mirror_url = FeedUrl(mirror_setting);
    SFH_REQUIRE(mirror_url == L"https://mirror.example/repo/releases/download/font-builder-latest/font-builder.json?token=x");
    SFH_REQUIRE(FeedUrl(L"https://mirror.example/") == L"https://mirror.example/" + official_url);
    Feed official, mirror;
    std::wstring error;
    SFH_REQUIRE(ParseFeed(FeedText(asset, "v1", 99, std::string(64, 'a')), official_url, official, error));
    SFH_REQUIRE(ParseFeed(FeedText(asset, "v1", 99, std::string(64, 'A')), mirror_url, mirror, error));
    SFH_REQUIRE(mirror.archive_sha256 == official.archive_sha256);
    SFH_REQUIRE(!ParseFeed(FeedText(asset, "v1", 0, std::string(64, 'a')), official_url, official, error));
    SFH_REQUIRE(!ParseFeed(FeedText(L"file:///kit.zip", "v1", 99, std::string(64, 'a')), official_url, official, error));
    SFH_REQUIRE(!ParseFeed(FeedText(asset, "v1", 99, std::string(64, 'z')), official_url, official, error));
    SFH_REQUIRE(official.version == "v1" && official.archive_size == 99);
    const std::atomic_bool cancel{false};
    SFH_REQUIRE(!RunFontBuilder({}, L"http://127.0.0.1:1/font-builder.json", {}, L"all", false, cancel, {}, error));
    SFH_REQUIRE(error.find(L"HTTPS") != error.npos);
}

SFH_TEST(font_builder_rejects_tampered_zip_and_preserves_the_installed_kit) {
    TempDirectory temp;
    const auto game = temp.path / L"game";
    const auto kit = game / L"SorceryFontHook/tools/font-builder";
    const auto font = temp.path / L"old font.ttf";
    const auto manifest = kit / L".installed.json";
    const auto old_manifest = R"({"schema":"sorcery-font-builder-install/v1","version":"old","sha256":")" +
        std::string(64, 'a') + "\"}";
    WriteFile(font, "source font");
    WriteFile(game / L"common.obb", "original OBB");
    WriteFile(manifest, old_manifest);
    WriteFile(kit / L"old.txt", "old kit");

    const auto zip = StoredZip({"run-font-builder.cmd", "python/python.exe", "app/packages/packager/font_builder_cli.py",
                                "profiles/font-profiles/Baskerville/font-converter.ini"});
    auto tampered = zip;
    tampered[0] ^= 1;
    const auto unsafe = StoredZip({"../escape.txt"});
    const auto hash = [](std::string_view bytes) {
        sfh::installer::Sha256 digest{};
        SFH_REQUIRE(sfh::installer::sha256_bytes(std::as_bytes(std::span(bytes)), digest));
        return sfh::installer::hex_digest(digest, false);
    };
    LoopbackServer server;
    const auto feed = FeedText(L"https://publisher.example/kit.zip", "v1", zip.size(), hash(zip));
    const auto unsafe_feed = FeedText(server.Url(L"/unsafe/kit.zip"), "v2", unsafe.size(), hash(unsafe));
    server.Start({{"/mirror/font-builder.json", feed},
                  {"/mirror/kit.zip", tampered}, {"/good/font-builder.json", feed}, {"/good/kit.zip", zip},
                  {"/unsafe/font-builder.json", unsafe_feed}, {"/unsafe/kit.zip", unsafe}});

    std::atomic_bool cancel{false};
    std::wstring error;
    auto run = [&](std::wstring_view official, std::wstring_view mirror, bool bitmap) {
        return RunWithFeed(game, server.Url(official), mirror, font, L"all", bitmap, cancel, {}, error);
    };
    SFH_REQUIRE(!run(L"/official/font-builder.json", server.Url(L"/mirror/locale-update.json"), true));
    SFH_REQUIRE(error.find(L"SHA-256") != error.npos);
    SFH_REQUIRE(ReadFile(manifest) == old_manifest && ReadFile(kit / L"old.txt") == "old kit");
    SFH_REQUIRE(!run(L"/unsafe/font-builder.json", L"", true));
    SFH_REQUIRE(error.find(L"非法路径") != error.npos && !fs::exists(kit.parent_path() / L"escape.txt"));
    SFH_REQUIRE(ReadFile(manifest) == old_manifest && ReadFile(kit / L"old.txt") == "old kit");

    const auto good_mirror = server.Url(L"/good/locale-update.json");
    SFH_REQUIRE(!run(L"/official/font-builder.json", good_mirror, false));
    SFH_REQUIRE(error.find(L"内容不完整") != error.npos && ReadFile(manifest) == old_manifest);
    SFH_REQUIRE(!run(L"/official/font-builder.json", good_mirror, true));
    SFH_REQUIRE(error.find(L"无法读取构字产物") != error.npos);
    SFH_REQUIRE(!fs::exists(kit / L"old.txt"));
    SFH_REQUIRE(fs::is_regular_file(kit / L"profiles/font-profiles/Baskerville/font-converter.ini"));
    SFH_REQUIRE(ReadFile(manifest).find("\"v1\"") != std::string::npos);
    SFH_REQUIRE(ReadFile(manifest).find(hash(zip)) != std::string::npos);
    SFH_REQUIRE(!run(L"/missing/font-builder.json", L"", true));
    SFH_REQUIRE(error.find(L"无法读取构字产物") != error.npos);
    SFH_REQUIRE(!run(L"/missing/font-builder.json", L"", false));
    SFH_REQUIRE(error.find(L"404") != error.npos);
}

SFH_TEST(font_builder_launches_cmd_with_literal_paths_sdf_and_bitmap_and_tracks_progress) {
    TempDirectory temp;
    const auto game = temp.path / L"构字 Game & ! %TEMP%";
    const auto kit = game / L"SorceryFontHook/tools/font-builder";
    const auto font = temp.path / L"我的 字体 & ! %TEMP% ^ (a).ttf";
    auto gate = font;
    gate += L".ready";
    WriteFile(font, "source font");
    PrepareInstalledKit(game, "");
    WriteFile(kit / L"run-font-builder.cmd",
        "@echo off\r\n"
        "if not \"%~1\"==\"--builder-root\" exit /b 11\r\n"
        "if not \"%~2\"==\"%CD%\" exit /b 12\r\n"
        "if not \"%~3\"==\"--game-root\" exit /b 13\r\n"
        "if not exist \"%~4\\backup\\common.obb\" exit /b 14\r\n"
        "if not \"%~5\"==\"--source-font\" exit /b 15\r\n"
        "if not exist \"%~6\" exit /b 16\r\n"
        "if not \"%~7\"==\"--profiles\" exit /b 17\r\n"
        "set \"out=%~4\\SorceryFontHook\\mods\\fonts\"\r\n"
        "set \"font=%~6\"\r\n"
        "set \"profiles=%~8\"\r\n"
        "shift\r\n"
        "shift\r\n"
        "if not \"%~7\"==\"--mode\" exit /b 19\r\n"
        "if not \"%~9\"==\"--progress-json\" exit /b 20\r\n"
        "if \"%~8\"==\"sdf\" set \"out=%out%\\distance\"\r\n"
        "if \"%~8\"==\"sdf\" if not \"%profiles%\"==\"Baskerville,Other\" exit /b 21\r\n"
        "if \"%~8\"==\"bitmap\" if not \"%profiles%\"==\"all\" exit /b 22\r\n"
        "echo {\"phase\":\"build\",\"percent\":42,\"message\":\"child started\"}\r\n"
        ":wait\r\n"
        "if not exist \"%font%.ready\" goto wait\r\n"
        "mkdir \"%out%\"\r\n"
        "type \"%font%\" >\"%out%\\A.font\"\r\n"
        "echo {\"phase\":\"done\",\"percent\":100,\"message\":\"child done\"}\r\n");

    const std::atomic_bool cancel{false};
    const auto output = game / L"SorceryFontHook/mods/fonts";
    std::wstring error;
    LoopbackServer server;
    server.Start({});
    for (const bool bitmap : {false, true}) {
        std::vector<int> progress;
        DWORD child_id{};
        const bool built = RunWithFeed(game, server.Url(L"/offline/font-builder.json"), L"", font,
            bitmap ? L"all" : L"Baskerville,Other", bitmap, cancel, [&](int value, const std::wstring& message) {
                progress.push_back(value);
                if (message != L"child started") return;
                const auto snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
                SFH_REQUIRE(snapshot != INVALID_HANDLE_VALUE);
                PROCESSENTRY32W entry{sizeof(entry)};
                for (BOOL found = Process32FirstW(snapshot, &entry); found; found = Process32NextW(snapshot, &entry)) {
                    if (entry.th32ParentProcessID != GetCurrentProcessId() || std::wstring_view(entry.szExeFile) != L"cmd.exe") continue;
                    const auto child = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, entry.th32ProcessID);
                    SFH_REQUIRE(child);
                    DWORD exit{};
                    SFH_REQUIRE(GetExitCodeProcess(child, &exit) && exit == STILL_ACTIVE);
                    CloseHandle(child);
                    child_id = entry.th32ProcessID;
                    break;
                }
                CloseHandle(snapshot);
                SFH_REQUIRE(child_id != 0);
                WriteFile(gate, "continue");
            }, error);
        if (!built) std::fwprintf(stderr, L"font builder child error: %ls\n", error.c_str());
        SFH_REQUIRE(built && child_id != 0);
        const std::vector<int> expected{0, 20, 51, 94, 99, 100};
        SFH_REQUIRE(progress == expected);
        SFH_REQUIRE(ReadFile((bitmap ? output : output / L"distance") / L"A.font") == "source font");
        SFH_REQUIRE(fs::remove(gate));
    }
}

SFH_TEST(font_builder_batch_groups_old_kit_runs_and_deploys_only_after_all_succeed) {
    TempDirectory temp;
    const auto game = temp.path / L"game";
    const auto destination = game / L"SorceryFontHook/mods/fonts/distance";
    const auto body = temp.path / L"body.TTF";
    const auto ui = temp.path / L"ui.otf";
    WriteFile(body, "new body");
    WriteFile(ui, "new interface");
    WriteFile(destination / L"A.font", "old body");
    WriteFile(destination / L"B.font", "old interface");
    PrepareInstalledKit(game, "--source-font");
    WriteFile(game / L"SorceryFontHook/tools/font-builder/run-font-builder.cmd",
        "@echo off\r\n"
        "if not \"%~5\"==\"--source-font\" exit /b 11\r\n"
        "set \"out=%~4\\SorceryFontHook\\mods\\fonts\\distance\"\r\n"
        "if \"%~8\"==\"Baskerville,Baskerville-Bold\" goto body\r\n"
        "if not \"%~8\"==\"Helvetica\" exit /b 12\r\n"
        "if not exist \"%out%\\A.font\" exit /b 13\r\n"
        "echo {\"phase\":\"build\",\"percent\":50,\"message\":\"interface\"}\r\n"
        "if exist \"%~6.fail\" exit /b 14\r\n"
        "type \"%~6\" >\"%out%\\B.font\"\r\n"
        "goto done\r\n"
        ":body\r\n"
        "echo {\"phase\":\"build\",\"percent\":50,\"message\":\"body\"}\r\n"
        "mkdir \"%out%\"\r\n"
        "type \"%~6\" >\"%out%\\A.font\"\r\n"
        ":done\r\n"
        "echo {\"phase\":\"done\",\"percent\":100,\"message\":\"done\"}\r\n");

    LoopbackServer server;
    server.Start({});
    const FontProfileAssignment assignments[]{
        {L"Baskerville", body}, {L"Helvetica", ui}, {L"Baskerville-Bold", temp.path / L"." / body.filename()},
    };
    std::atomic_bool cancel{false};
    std::wstring error;
    std::vector<int> points;
    const auto run = [&](bool cancel_build) {
        points.clear();
        return RunBatchWithFeed(game, server.Url(L"/offline/font-builder.json"), L"", assignments, false,
            cancel, [&](int value, const std::wstring& message) {
                points.push_back(value);
                if (message != L"interface") return;
                SFH_REQUIRE(ReadFile(destination / L"A.font") == "old body");
                SFH_REQUIRE(ReadFile(destination / L"B.font") == "old interface");
                if (cancel_build) cancel = true;
            }, error);
    };
    const auto fail = temp.path / L"ui.otf.fail";
    WriteFile(fail, "fail second group");
    SFH_REQUIRE(!run(false));
    SFH_REQUIRE(error.find(L"14") != error.npos);
    SFH_REQUIRE(ReadFile(destination / L"A.font") == "old body");
    SFH_REQUIRE(ReadFile(destination / L"B.font") == "old interface");
    SFH_REQUIRE(fs::remove(fail));

    SFH_REQUIRE(!run(true));
    SFH_REQUIRE(cancel && error == L"操作已取消");
    SFH_REQUIRE(ReadFile(destination / L"A.font") == "old body");
    SFH_REQUIRE(ReadFile(destination / L"B.font") == "old interface");

    cancel = false;
    SFH_REQUIRE(run(false));
    const std::vector<int> expected{0, 20, 44, 69, 69, 81, 94, 97, 99, 100};
    SFH_REQUIRE(points == expected);
    SFH_REQUIRE(ReadFile(destination / L"A.font") == "new body");
    SFH_REQUIRE(ReadFile(destination / L"B.font") == "new interface");
}

SFH_TEST(font_builder_batch_uses_utf8_mapping_only_for_multiple_sources_with_new_kit) {
    TempDirectory temp;
    const auto game = temp.path / L"构字 & ! %TEMP%";
    const auto destination = game / L"SorceryFontHook/mods/fonts";
    const auto body = temp.path / L"正文 & ! %TEMP% ^ (a).ttf";
    const auto ui = temp.path / L"界面.otf";
    WriteFile(body, "source font");
    WriteFile(ui, "interface font");
    PrepareInstalledKit(game, "--profile-sources");
    WriteFile(game / L"SorceryFontHook/tools/font-builder/run-font-builder.cmd",
        "@echo off\r\n"
        "set \"out=%~4\\SorceryFontHook\\mods\\fonts\"\r\n"
        "mkdir \"%out%\"\r\n"
        "if \"%~5\"==\"--source-font\" goto single\r\n"
        "if not \"%~5\"==\"--profile-sources\" exit /b 11\r\n"
        "if not \"%~7\"==\"--mode\" exit /b 12\r\n"
        "if not \"%~8\"==\"bitmap\" exit /b 13\r\n"
        "if not \"%~9\"==\"--progress-json\" exit /b 14\r\n"
        "type \"%~6\" >\"%out%\\A.font\"\r\n"
        "goto done\r\n"
        ":single\r\n"
        "if not \"%~7\"==\"--profiles\" exit /b 15\r\n"
        "if not \"%~8\"==\"Baskerville,Helvetica\" exit /b 16\r\n"
        "type \"%~6\" >\"%out%\\A.font\"\r\n"
        ":done\r\n"
        "echo {\"phase\":\"done\",\"percent\":100,\"message\":\"done\"}\r\n");

    LoopbackServer server;
    server.Start({});
    FontProfileAssignment assignments[]{{L"Baskerville", body}, {L"Helvetica", ui}};
    const std::atomic_bool cancel{false};
    std::wstring error;
    const auto run = [&] {
        std::vector<int> points;
        SFH_REQUIRE(RunBatchWithFeed(game, server.Url(L"/offline/font-builder.json"), L"", assignments, true,
            cancel, [&](int value, const std::wstring&) { points.push_back(value); }, error));
        const std::vector<int> expected{0, 20, 94, 99, 100};
        SFH_REQUIRE(points == expected);
    };
    run();
    const auto document = sfh::native_json::parse_json(ReadFile(destination / L"A.font"), error);
    SFH_REQUIRE(document && document->object_value.size() == 2);
    for (const auto& [name, source] : {std::pair{"Baskerville", body}, std::pair{"Helvetica", ui}}) {
        std::string value;
        const auto utf8 = fs::canonical(source).u8string();
        SFH_REQUIRE(sfh::native_json::string_member(*document, name, value, error));
        SFH_REQUIRE(value == std::string(reinterpret_cast<const char*>(utf8.data()), utf8.size()));
    }

    assignments[1].source_font = temp.path / L"." / body.filename();
    run();
    SFH_REQUIRE(ReadFile(destination / L"A.font") == "source font");
}

}

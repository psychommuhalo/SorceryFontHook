#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <string_view>

namespace sfh::launcher {

using FontBuilderProgress = std::function<void(int, const std::wstring&)>;

namespace font_builder {

struct Feed {
    std::string version;
    std::wstring archive_url;
    std::uint64_t archive_size{};
    std::string archive_sha256;
};

std::wstring FeedUrl(std::wstring_view mirror_url);
bool ParseFeed(std::string_view text, std::wstring_view feed_url, Feed& result, std::wstring& error);
void ReportProgressLine(std::string_view line, const FontBuilderProgress& progress, std::wstring& error);
bool DeployOutput(const std::filesystem::path& source, const std::filesystem::path& destination,
                  const std::atomic_bool& cancel, const FontBuilderProgress& progress, std::wstring& error);
bool RunWithFeed(const std::filesystem::path& game_root, std::wstring_view official_url,
                 std::wstring_view mirror_url, const std::filesystem::path& font,
                 std::wstring_view profiles, bool bitmap, const std::atomic_bool& cancel,
                 const FontBuilderProgress& progress, std::wstring& error);

}  // namespace font_builder

bool RunFontBuilder(const std::filesystem::path& game_root,
                    const std::wstring& mirror_url,
                    const std::filesystem::path& font,
                    const std::wstring& profiles,
                    bool bitmap,
                    const std::atomic_bool& cancel,
                    const FontBuilderProgress& progress,
                    std::wstring& error);

}  // namespace sfh::launcher

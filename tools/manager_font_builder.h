#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <span>
#include <string>
#include <string_view>

namespace sfh::launcher {

using FontBuilderProgress = std::function<void(int, const std::wstring&)>;

struct FontProfileSpec {
    const wchar_t* profile_name;
    const wchar_t* display_name;
    const wchar_t* usage_hint;
    bool in_body_preset;
    bool in_choice_preset;
    bool in_ui_preset;
};

struct FontProfileAssignment {
    std::wstring profile;
    std::filesystem::path source_font;
};

std::span<const FontProfileSpec> FontProfileCatalog() noexcept;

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
bool RunBatchWithFeed(const std::filesystem::path& game_root, std::wstring_view official_url,
                      std::wstring_view mirror_url, std::span<const FontProfileAssignment> assignments,
                      bool bitmap, const std::atomic_bool& cancel, const FontBuilderProgress& progress,
                      std::wstring& error);

}  // namespace font_builder

bool RunFontBuilder(const std::filesystem::path& game_root,
                    const std::wstring& mirror_url,
                    const std::filesystem::path& font,
                    const std::wstring& profiles,
                    bool bitmap,
                    const std::atomic_bool& cancel,
                    const FontBuilderProgress& progress,
                    std::wstring& error);
bool RunFontBuilderBatch(const std::filesystem::path& game_root, const std::wstring& mirror_url,
                         std::span<const FontProfileAssignment> assignments, bool bitmap,
                         const std::atomic_bool& cancel, const FontBuilderProgress& progress,
                         std::wstring& error);

}  // namespace sfh::launcher

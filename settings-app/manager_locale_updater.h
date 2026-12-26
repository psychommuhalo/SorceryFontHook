#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

namespace sfh::launcher {

inline constexpr std::wstring_view kLocaleUpdateFeedUrl =
    L"https://github.com/psychommuhalo/SorceryFontHook/releases/download/locale-latest/locale-update.json";

using DownloadProgress = std::function<void(double)>;

// An empty result indicates an unsupported or malformed URL.
std::wstring ResolveFeedUrl(std::wstring_view mirror_url, std::wstring_view default_feed_url);
std::wstring ResolveAssetUrl(std::wstring_view mirror_url, std::wstring_view feed_url,
                             std::wstring_view asset_url);

bool HttpFetchText(std::wstring_view url, std::size_t max_bytes, int timeout_ms,
                   const std::atomic_bool* cancel_flag, std::string& out_text,
                   std::wstring& out_error);
// Progress returns to zero when an attempt restarts. The destination is replaced after verification.
bool HttpDownloadVerifiedFile(std::wstring_view url, const std::filesystem::path& destination,
                              std::uint64_t expected_size, std::string_view expected_sha256,
                              std::uint64_t max_bytes, const DownloadProgress& progress_cb,
                              const std::atomic_bool* cancel_flag, std::wstring& out_error);

enum class LocaleUpdateStatus { up_to_date, available, error };

struct LocaleUpdateInfo {
    LocaleUpdateStatus status{LocaleUpdateStatus::error};
    std::wstring version;
    std::string paratranz_fingerprint;
    double translated_percent{};
    std::wstring archive_url;
    std::uint64_t archive_size{};
    std::string archive_sha256;
    std::wstring error;
    bool has_progress{};
    std::optional<double> checked_percent;
    std::optional<double> reviewed_percent;
};

std::wstring FormatLocaleProgress(const LocaleUpdateInfo& info, bool show_reviewed);
LocaleUpdateInfo CheckLocaleUpdate(const std::filesystem::path& game_root,
                                   std::wstring_view mirror_url,
                                   const std::atomic_bool* cancel_flag = nullptr);
bool DownloadLocaleUpdate(const LocaleUpdateInfo& info, const std::filesystem::path& destination_zip,
                          const DownloadProgress& progress_cb, const std::atomic_bool* cancel_flag,
                          std::wstring& out_error);

}  // namespace sfh::launcher

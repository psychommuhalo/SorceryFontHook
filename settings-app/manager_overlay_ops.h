#pragma once

#include <filesystem>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <utility>

namespace sfh::launcher {

bool IsCurrentLocalePak(std::string_view pak) noexcept;
bool IsOverlayEnabled(const std::filesystem::path& game_root);
bool EnableOverlay(const std::filesystem::path& game_root, std::wstring& error);
bool DisableOverlay(const std::filesystem::path& game_root, std::wstring& error);
bool CommitLocalePak(const std::filesystem::path& game_root,
                     std::span<const std::pair<std::filesystem::path, std::string>> files,
                     std::wstring& error, const std::function<void(double)>& progress = {});

}

#pragma once

#include <filesystem>
#include <span>
#include <string>
#include <utility>

namespace sfh::launcher {

bool IsOverlayEnabled(const std::filesystem::path& game_root);
bool EnableOverlay(const std::filesystem::path& game_root, std::wstring& error);
bool DisableOverlay(const std::filesystem::path& game_root, std::wstring& error);
bool CommitLocalePak(const std::filesystem::path& game_root,
                     std::span<const std::pair<std::filesystem::path, std::string>> files,
                     std::wstring& error);

}

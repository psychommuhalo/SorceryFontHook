#pragma once

#include <windows.h>

#include <filesystem>
#include <string>

namespace sfh::launcher {

void ShowFontBuilderDialog(HWND owner, const std::filesystem::path& game_root, const std::wstring& mirror_url);

}  // namespace sfh::launcher

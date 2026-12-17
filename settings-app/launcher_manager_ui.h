#pragma once

#include <string>
#include <string_view>

namespace sfh::launcher {

inline constexpr wchar_t kGameFilename[] = L"Sorcery!.exe";

int RunManager(const std::wstring& game_root);
std::wstring Utf8ToWide(std::string_view value);
std::string WideToUtf8(std::wstring_view value);

}

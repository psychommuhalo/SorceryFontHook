#pragma once

#include <filesystem>
#include <optional>
#include <string>

namespace sfh::launcher {
std::wstring DiagnoseGlyphs(const std::filesystem::path& game, const std::optional<std::wstring>& pasted);
}

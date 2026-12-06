#pragma once

#include <cstddef>
#include <filesystem>
#include <string>
#include <vector>

namespace sfh::launcher {

struct PackImportResult {
    bool ok{};
    std::size_t files_imported{};
    std::size_t routes_updated{};
    std::vector<std::wstring> imported_relative_paths;
    std::wstring error;
};

// Publish an authoritative update ZIP or directory into SorceryFontHook/localization/.
PackImportResult ImportLocalizationPack(const std::filesystem::path& game_root,
                                        const std::filesystem::path& source_path,
                                        const std::filesystem::path& zlib_path_override = {});

}  // namespace sfh::launcher

#pragma once

#include <cstddef>
#include <filesystem>
#include <functional>
#include <string>

namespace sfh::launcher {

struct PackImportResult {
    bool ok{};
    std::size_t files_imported{};
    std::wstring error;
};

enum class PackImportStage { read, extract, write };
// Reports a fraction within the current stage. The observer must not throw.
using PackImportProgress = std::function<void(PackImportStage, double)>;

// Publish an authoritative update ZIP or directory into SorceryFontHook/localization/.
PackImportResult ImportLocalizationPack(const std::filesystem::path& game_root,
                                        const std::filesystem::path& source_path,
                                        const std::filesystem::path& zlib_path_override = {},
                                        const PackImportProgress& progress = {});

}  // namespace sfh::launcher

#pragma once

#include "sfh/install_manifest.h"
#include <filesystem>

namespace sfh::state_reader {

installer::StateResult read_install_state(const std::filesystem::path& root);

}

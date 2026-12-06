#pragma once

#include "test_framework.h"
#include <Windows.h>
#include <filesystem>

namespace sfh::test {

inline std::filesystem::path fixtures() {
    return std::filesystem::path(__FILEW__).parent_path() / L"fixtures";
}

inline std::filesystem::path game_directory() {
    const DWORD size = GetEnvironmentVariableW(L"SORCERY_GAME_DIR", nullptr, 0);
    if (!size) return std::filesystem::path(__FILEW__).parent_path().parent_path().parent_path();
    std::wstring path(size, L'\0');
    const DWORD count = GetEnvironmentVariableW(L"SORCERY_GAME_DIR", path.data(), size);
    SFH_REQUIRE(count && count < size);
    path.resize(count);
    return std::filesystem::absolute(path);
}

}

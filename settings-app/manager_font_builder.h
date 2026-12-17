#pragma once

#include <filesystem>
#include <span>
#include <string>

namespace sfh::launcher {

struct FontProfileSpec {
    const wchar_t* profile_name;
    const wchar_t* display_name;
    const wchar_t* usage_hint;
    bool in_body_preset;
    bool in_choice_preset;
    bool in_ui_preset;
};

struct FontProfileAssignment {
    std::wstring profile;
    std::filesystem::path source_font;
};

std::span<const FontProfileSpec> FontProfileCatalog() noexcept;

}  // namespace sfh::launcher

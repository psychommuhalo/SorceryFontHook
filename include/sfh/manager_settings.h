#pragma once

#include "sfh/config.h"

#include <optional>
#include <string>
#include <string_view>

namespace sfh::launcher {

struct ManagerSettings {
    float font_scale = 1.0f;
    float map_label_scale = 1.0f;
    std::wstring font_rendering = L"auto";
    std::wstring language = L"zh-CN";
    std::optional<bool> show_selector;
    std::optional<bool> punctuation_cleanup;
    std::optional<bool> dynamic_sentence_layout;
    std::wstring update_mirror_url;
    std::wstring body_italic_style = L"bold";
    std::array<std::wstring, vector_font_profiles.size()> vector_font_bindings{};
};

bool load_manager_settings(const std::wstring& game_root, ManagerSettings& settings, std::wstring& error);
bool save_manager_settings(const std::wstring& game_root, const ManagerSettings& settings, std::wstring& error);
bool materialize_and_save_manager_settings(const std::wstring& game_root, const ManagerSettings& settings,
                                           std::wstring& error);
bool load_default_manager_settings(const std::wstring& game_root, ManagerSettings& settings, std::wstring& error);

std::string format_manager_settings_snippet(const ManagerSettings& settings);
bool parse_manager_settings_snippet(std::string_view snippet_utf8, ManagerSettings& settings, std::wstring& error);

}

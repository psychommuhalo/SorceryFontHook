#define WIN32_LEAN_AND_MEAN
#include "sfh/launcher_policy.h"
#include "sfh/native_json.h"

namespace sfh::launcher {

[[nodiscard]] std::wstring ParentDirectory(const std::wstring_view path) {
    const size_t separator = path.find_last_of(L"\\/");
    if (separator == std::wstring_view::npos) {
        return {};
    }
    const size_t directory_length = separator == 2 && path.size() >= 3 && path[1] == L':' ? 3 : separator;
    return std::wstring(path.substr(0, directory_length));
}

[[nodiscard]] EntryRole EntryRoleFromFilename(const std::wstring_view filename) noexcept {
    if (EqualsIgnoreCase(filename, kGameFilename)) return EntryRole::player_proxy;
    if (EqualsIgnoreCase(filename, kInstallerFilename)) return EntryRole::install;
    if (EqualsIgnoreCase(filename, kUninstallerFilename)) return EntryRole::uninstall;
    return EntryRole::unsupported;
}

[[nodiscard]] bool EntryPathsFromLauncherPath(const std::wstring_view launcher_path, EntryPaths& paths) {
    const std::wstring directory = ParentDirectory(launcher_path);
    if (directory.empty()) return false;
    paths.launcher_path = launcher_path;
    paths.directory = directory;
    paths.game_path = directory + L"\\" + std::wstring(kGameFilename);
    paths.original_game_path = directory + L"\\" + std::wstring(kOriginalGameFilename);
    paths.dll_path = directory + L"\\SorceryFontHook\\SorceryFontHook.dll";
    return true;
}

[[nodiscard]] ParseResult ParseArguments(const int argument_count, wchar_t* const arguments[]) {
    if (argument_count != 5 || arguments == nullptr) {
        return {};
    }

    LauncherArguments parsed;
    bool saw_game = false;
    bool saw_dll = false;

    for (int index = 1; index < argument_count; index += 2) {
        if (arguments[index] == nullptr || arguments[index + 1] == nullptr || arguments[index + 1][0] == L'\0') {
            return {};
        }

        const std::wstring_view option(arguments[index]);
        if (option == L"--game" && !saw_game) {
            parsed.game_path = arguments[index + 1];
            saw_game = true;
        } else if (option == L"--dll" && !saw_dll) {
            parsed.dll_path = arguments[index + 1];
            saw_dll = true;
        } else {
            return {};
        }
    }

    return {saw_game && saw_dll, std::move(parsed)};
}

[[nodiscard]] bool PlayerArgumentsFromLauncherPath(const std::wstring_view launcher_path,
                                                    LauncherArguments& arguments) {
    EntryPaths paths;
    if (!EntryPathsFromLauncherPath(launcher_path, paths)) return false;
    arguments.game_path = std::move(paths.original_game_path);
    arguments.dll_path = std::move(paths.dll_path);
    return true;
}

[[nodiscard]] StartupLanguageConfig DefaultStartupLanguageConfig() noexcept {
    return {};
}

[[nodiscard]] StartupLanguageConfigParseResult StartupLanguageConfigForOpenError(const DWORD error) {
    if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) {
        return {true, DefaultStartupLanguageConfig(), {}};
    }
    return {false, DefaultStartupLanguageConfig(),
            L"无法读取启动语言配置 startup-language.ini。游戏未启动，也未修改 OBB。错误=" +
                std::to_wstring(error)};
}

static std::string_view TrimAsciiWhitespace(std::string_view value) noexcept {
    while (!value.empty() && (value.front() == ' ' || value.front() == '\t' || value.front() == '\r')) {
        value.remove_prefix(1);
    }
    while (!value.empty() && (value.back() == ' ' || value.back() == '\t' || value.back() == '\r')) {
        value.remove_suffix(1);
    }
    return value;
}

[[nodiscard]] bool IsValidUtf8(std::string_view text) noexcept {
    return sfh::utf8::valid_utf8(text);
}

[[nodiscard]] StartupLanguageConfigParseResult StartupLanguageConfigError(
    const size_t line, std::wstring_view detail) {
    return {false, DefaultStartupLanguageConfig(),
            L"启动语言配置第 " + std::to_wstring(line) + L" 行无效：" + std::wstring(detail)};
}

[[nodiscard]] StartupLanguageConfigParseResult ParseStartupLanguageConfig(
    std::string_view contents, const bool shared_ini) {
    if (contents.size() >= 3 && static_cast<unsigned char>(contents[0]) == 0xEF &&
        static_cast<unsigned char>(contents[1]) == 0xBB && static_cast<unsigned char>(contents[2]) == 0xBF) {
        contents.remove_prefix(3);
    }
    if (!IsValidUtf8(contents)) {
        return StartupLanguageConfigError(1, L"必须是严格 UTF-8 编码。");
    }

    bool saw_language_section = false;
    bool in_language_section = false;
    bool saw_show_selector = false;
    bool saw_profile = false;
    bool saw_selector_default = false;
    bool show_selector = false;
    StartupProfileChoice profile = StartupProfileChoice::zh_cn;
    StartupProfileChoice selector_default = StartupProfileChoice::zh_cn;
    size_t line_number = 0;
    size_t offset = 0;

    while (offset < contents.size()) {
        const size_t newline = contents.find('\n', offset);
        const std::string_view line = TrimAsciiWhitespace(contents.substr(
            offset, newline == std::string_view::npos ? std::string_view::npos : newline - offset));
        offset = newline == std::string_view::npos ? contents.size() : newline + 1;
        ++line_number;
        if (line.empty() || line.front() == ';' || line.front() == '#' ||
            (line.size() >= 2 && line[0] == '/' && line[1] == '/')) continue;
        if (line == "[language]") {
            if (saw_language_section) return StartupLanguageConfigError(line_number, L"只能有一个 [language] 节。");
            saw_language_section = true;
            in_language_section = true;
            continue;
        }
        if (shared_ini && line.front() == '[' && line.back() == ']') {
            in_language_section = false;
            continue;
        }
        if (shared_ini && !in_language_section) continue;
        if (!saw_language_section) {
            return StartupLanguageConfigError(line_number, L"第一项必须是 [language] 节。");
        }
        if (line.front() == '[') return StartupLanguageConfigError(line_number, L"不支持其他节。");
        const size_t equals = line.find('=');
        if (equals == std::string_view::npos || line.find('=', equals + 1) != std::string_view::npos) {
            return StartupLanguageConfigError(line_number, L"必须是 key=value。");
        }
        const std::string_view key = TrimAsciiWhitespace(line.substr(0, equals));
        const std::string_view value = TrimAsciiWhitespace(line.substr(equals + 1));
        if (key == "show_selector") {
            if (saw_show_selector || (value != "on" && value != "off")) {
                return StartupLanguageConfigError(line_number, L"show_selector 只能出现一次且值必须为 on 或 off。");
            }
            saw_show_selector = true;
            show_selector = value == "on";
        } else if (key == "profile") {
            if (saw_profile || (value != "zh-CN" && value != "original")) {
                return StartupLanguageConfigError(line_number, L"profile 只能出现一次且值必须为 zh-CN 或 original。");
            }
            saw_profile = true;
            profile = value == "zh-CN" ? StartupProfileChoice::zh_cn : StartupProfileChoice::original;
        } else if (key == "selector_default") {
            if (saw_selector_default || (value != "zh-CN" && value != "original")) {
                return StartupLanguageConfigError(line_number, L"selector_default 只能出现一次且值必须为 zh-CN 或 original。");
            }
            saw_selector_default = true;
            selector_default = value == "zh-CN" ? StartupProfileChoice::zh_cn : StartupProfileChoice::original;
        } else {
            return StartupLanguageConfigError(line_number, L"只允许 show_selector、profile 和 selector_default。");
        }
    }

    if (!saw_language_section) return StartupLanguageConfigError(line_number + 1, L"缺少 [language] 节。");
    if (!saw_show_selector || !saw_profile || !saw_selector_default) {
        return StartupLanguageConfigError(line_number + 1, L"必须同时设置 show_selector、profile 和 selector_default。");
    }
    return {true, {show_selector, profile, selector_default}, {}};
}

[[nodiscard]] bool HasLanguageSection(std::string_view contents) {
    if (contents.starts_with("\xEF\xBB\xBF")) contents.remove_prefix(3);
    while (!contents.empty()) {
        const auto newline = contents.find('\n');
        const auto line = TrimAsciiWhitespace(contents.substr(0, newline));
        if (line == "[language]") return true;
        if (newline == std::string_view::npos) break;
        contents.remove_prefix(newline + 1);
    }
    return false;
}

[[nodiscard]] unsigned int StartupSelectorDialogFlags(const StartupProfileChoice selector_default) noexcept {
    return selector_default == StartupProfileChoice::original ? MB_DEFBUTTON2 : MB_DEFBUTTON1;
}

[[nodiscard]] StartupProfileChoice StartupProfileForConfiguredChoice(
    const StartupLanguageConfig& config, const StartupProfileChoice dialog_choice) noexcept {
    return config.show_selector ? dialog_choice : config.profile;
}

[[nodiscard]] bool LanguageProfileSelectionAllowsLaunch(
    const StartupProfileChoice selected_profile, const bool selection_ok,
    const sfh::installer::InstallStatus final_status) noexcept {
    if (!selection_ok) return false;
    return final_status == sfh::installer::InstallStatus::installed ||
           (selected_profile == StartupProfileChoice::original &&
            final_status == sfh::installer::InstallStatus::vanilla);
}

[[nodiscard]] bool EqualsIgnoreCase(const std::wstring_view left, const std::wstring_view right) {
    if (left.size() > static_cast<size_t>(INT_MAX) || right.size() > static_cast<size_t>(INT_MAX)) {
        return false;
    }
    return CompareStringOrdinal(
               left.data(), static_cast<int>(left.size()), right.data(), static_cast<int>(right.size()), TRUE) == CSTR_EQUAL;
}

[[nodiscard]] bool SameFileIdentity(const FileIdentity& left, const FileIdentity& right) noexcept {
    return left.volume_serial_number == right.volume_serial_number &&
           left.file_index_high == right.file_index_high && left.file_index_low == right.file_index_low;
}

[[nodiscard]] bool IsSafePathComponent(const DWORD attributes, const bool require_directory) noexcept {
    if ((attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
        return false;
    }
    const bool is_directory = (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    return is_directory == require_directory;
}

[[nodiscard]] RemoteAllocationCleanup ChooseRemoteAllocationCleanup(
    const bool remote_thread_completed,
    const bool,
    const DWORD process_wait_result) noexcept {
    if (remote_thread_completed) {
        return RemoteAllocationCleanup::virtual_free;
    }
    if (process_wait_result == WAIT_OBJECT_0) {
        return RemoteAllocationCleanup::process_exit;
    }
    return RemoteAllocationCleanup::job_close;
}

[[nodiscard]] ResumeJobAction ChooseResumeJobAction(const DWORD resume_result) noexcept {
    return resume_result == 1 ? ResumeJobAction::disarm_job : ResumeJobAction::keep_kill_on_close;
}

[[nodiscard]] DWORD ResumeDiagnosticError(
    const DWORD resume_result, const DWORD failure_error) noexcept {
    return resume_result == static_cast<DWORD>(-1) ? failure_error : ERROR_SUCCESS;
}

static bool IsTransientRemoteModuleLookupError(const DWORD error) noexcept {
    return error == ERROR_SUCCESS || error == ERROR_PARTIAL_COPY || error == ERROR_BAD_LENGTH;
}

[[nodiscard]] RemoteModulePollAction ChooseRemoteModulePollAction(
    const DWORD lookup_error,
    const DWORD process_wait_result,
    const unsigned int attempts_remaining) noexcept {
    if (process_wait_result == WAIT_OBJECT_0) {
        return RemoteModulePollAction::child_exited;
    }
    if (process_wait_result != WAIT_TIMEOUT) {
        return RemoteModulePollAction::wait_failed;
    }
    if (!IsTransientRemoteModuleLookupError(lookup_error)) {
        return RemoteModulePollAction::lookup_failed;
    }
    return attempts_remaining != 0 ? RemoteModulePollAction::retry : RemoteModulePollAction::timeout;
}

[[nodiscard]] StartupProfileChoice ProfileChoiceFromDialogResult(const int result) noexcept {
    if (result == IDYES) return StartupProfileChoice::zh_cn;
    if (result == IDNO) return StartupProfileChoice::original;
    return StartupProfileChoice::cancelled;
}

}

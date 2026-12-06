#pragma once

#include "sfh/install_transaction.h"

#include <windows.h>

namespace sfh::launcher {

constexpr std::wstring_view kGameFilename = L"Sorcery!.exe";
constexpr std::wstring_view kOriginalGameFilename = L"Sorcery!.original.exe";
constexpr std::wstring_view kInstallerFilename = L"Install SorceryFontHook.exe";
constexpr std::wstring_view kUninstallerFilename = L"Uninstall SorceryFontHook.exe";
struct LauncherArguments {
    std::wstring game_path;
    std::wstring dll_path;
};

struct ParseResult {
    bool success = false;
    LauncherArguments arguments;
};

struct FileIdentity {
    DWORD volume_serial_number = 0;
    DWORD file_index_high = 0;
    DWORD file_index_low = 0;
};

enum class RemoteAllocationCleanup {
    virtual_free,
    process_exit,
    job_close,
};

enum class ResumeJobAction {
    keep_kill_on_close,
    disarm_job,
};

enum class RemoteModulePollAction {
    retry,
    child_exited,
    wait_failed,
    lookup_failed,
    timeout,
};

enum class StartupProfileChoice {
    original,
    zh_cn,
    cancelled,
};

struct StartupLanguageConfig {
    const bool show_selector = false;
    const StartupProfileChoice profile = StartupProfileChoice::zh_cn;
    const StartupProfileChoice selector_default = StartupProfileChoice::zh_cn;
};

struct StartupLanguageConfigParseResult {
    bool ok = false;
    StartupLanguageConfig config;
    std::wstring error;
};

struct InjectionResult {
    std::wstring_view stage = L"complete";
    DWORD win32_error = ERROR_SUCCESS;

    [[nodiscard]] bool Succeeded() const noexcept {
        return stage == L"complete";
    }
};

enum class EntryRole {
    player_proxy,
    install,
    uninstall,
    unsupported,
};

struct EntryPaths {
    std::wstring launcher_path;
    std::wstring directory;
    std::wstring game_path;
    std::wstring original_game_path;
    std::wstring dll_path;
};


[[nodiscard]] std::wstring ParentDirectory(const std::wstring_view path);
[[nodiscard]] EntryRole EntryRoleFromFilename(const std::wstring_view filename) noexcept;
[[nodiscard]] bool EntryPathsFromLauncherPath(const std::wstring_view launcher_path, EntryPaths& paths);
[[nodiscard]] ParseResult ParseArguments(const int argument_count, wchar_t* const arguments[]);
[[nodiscard]] bool PlayerArgumentsFromLauncherPath(const std::wstring_view launcher_path,
                                                    LauncherArguments& arguments);
[[nodiscard]] StartupLanguageConfig DefaultStartupLanguageConfig() noexcept;
[[nodiscard]] StartupLanguageConfigParseResult StartupLanguageConfigForOpenError(const DWORD error);
[[nodiscard]] bool IsValidUtf8(std::string_view text) noexcept;
[[nodiscard]] StartupLanguageConfigParseResult StartupLanguageConfigError(
    const size_t line, std::wstring_view detail);
[[nodiscard]] StartupLanguageConfigParseResult ParseStartupLanguageConfig(
    std::string_view contents, const bool shared_ini = false);
[[nodiscard]] bool HasLanguageSection(std::string_view contents);
[[nodiscard]] unsigned int StartupSelectorDialogFlags(const StartupProfileChoice selector_default) noexcept;
[[nodiscard]] StartupProfileChoice StartupProfileForConfiguredChoice(
    const StartupLanguageConfig& config, const StartupProfileChoice dialog_choice) noexcept;
[[nodiscard]] bool LanguageProfileSelectionAllowsLaunch(
    const StartupProfileChoice selected_profile, const bool selection_ok,
    const sfh::installer::InstallStatus final_status) noexcept;
[[nodiscard]] bool EqualsIgnoreCase(const std::wstring_view left, const std::wstring_view right);
[[nodiscard]] bool SameFileIdentity(const FileIdentity& left, const FileIdentity& right) noexcept;
[[nodiscard]] bool IsSafePathComponent(const DWORD attributes, const bool require_directory) noexcept;
[[nodiscard]] RemoteAllocationCleanup ChooseRemoteAllocationCleanup(
    const bool remote_thread_completed,
    const bool,
    const DWORD process_wait_result) noexcept;
[[nodiscard]] ResumeJobAction ChooseResumeJobAction(const DWORD resume_result) noexcept;
[[nodiscard]] DWORD ResumeDiagnosticError(
    const DWORD resume_result, const DWORD failure_error) noexcept;
[[nodiscard]] RemoteModulePollAction ChooseRemoteModulePollAction(
    const DWORD lookup_error,
    const DWORD process_wait_result,
    const unsigned int attempts_remaining) noexcept;
[[nodiscard]] StartupProfileChoice ProfileChoiceFromDialogResult(const int result) noexcept;

}

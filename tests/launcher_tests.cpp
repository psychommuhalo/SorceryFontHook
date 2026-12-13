#define WIN32_LEAN_AND_MEAN
#include "sfh/launcher_policy.h"
#include "test_framework.h"

#include <vector>

namespace sfh::launcher {
namespace {

[[nodiscard]] bool TestParse(std::vector<std::wstring> values, const bool expected_success) {
    std::vector<wchar_t*> arguments;
    arguments.reserve(values.size());
    for (std::wstring& value : values) {
        arguments.push_back(value.data());
    }
    return ParseArguments(static_cast<int>(arguments.size()), arguments.data()).success == expected_success;
}

[[nodiscard]] bool StartupLanguageConfigEquals(const StartupLanguageConfig& config, const bool show_selector,
                                                const StartupProfileChoice profile,
                                                const StartupProfileChoice selector_default) noexcept {
    return config.show_selector == show_selector && config.profile == profile &&
           config.selector_default == selector_default;
}

}

SFH_TEST(launcher_startup_language_config_and_selection) {
    const auto defaults = DefaultStartupLanguageConfig();
    const auto shared = ParseStartupLanguageConfig(
        "\xEF\xBB\xBF[general]\nfont_scale=1.2\nbody_italic_style=italic\n"
        "kinsoku_mode=loose\ntypography_mode=off\ncjk_latin_spacing=off\n[language]\n"
        "show_selector=on\nprofile=original\nselector_default=zh-CN\n"
        "[punctuation]\nenabled=on\n[punctuation_replace]\n,,=,\n", true);
    const auto shared_duplicate = ParseStartupLanguageConfig(
        "[language]\nshow_selector=on\nprofile=original\nselector_default=zh-CN\n"
        "[general]\nfont_scale=1.2\n[language]\nprofile=zh-CN\n", true);
    const auto with_bom = ParseStartupLanguageConfig(
        "\xEF\xBB\xBF; \xE4\xB8\xAD\xE6\x96\x87\xE6\xB3\xA8\xE9\x87\x8A\n[language]\n"
        "show_selector=on\nprofile=original\nselector_default=original\n");
    const auto without_bom = ParseStartupLanguageConfig(
        "// \xE4\xB8\xAD\xE6\x96\x87\xE6\xB3\xA8\xE9\x87\x8A\n[language]\n"
        "show_selector=off\nprofile=zh-CN\nselector_default=zh-CN\n");
    const auto invalid_value = ParseStartupLanguageConfig(
        "[language]\nshow_selector=yes\nprofile=zh-CN\nselector_default=zh-CN\n");
    const auto invalid_key = ParseStartupLanguageConfig(
        "[language]\nshow_selector=off\nprofile=zh-CN\nselector_default=zh-CN\nextra=value\n");
    const auto invalid_profile = ParseStartupLanguageConfig(
        "[language]\nshow_selector=off\nprofile=zh\nselector_default=zh-CN\n");
    const auto invalid_selector_default = ParseStartupLanguageConfig(
        "[language]\nshow_selector=off\nprofile=zh-CN\nselector_default=default\n");
    const auto duplicate_section = ParseStartupLanguageConfig(
        "[language]\nshow_selector=off\nprofile=zh-CN\nselector_default=zh-CN\n[language]\n");
    const auto invalid_overlong = ParseStartupLanguageConfig("\xC0\xAF");
    const auto invalid_surrogate = ParseStartupLanguageConfig("\xED\xA0\x80");
    const auto invalid_out_of_range = ParseStartupLanguageConfig("\xF4\x90\x80\x80");
    const auto invalid_truncated = ParseStartupLanguageConfig("\xE4\xB8");
    SFH_REQUIRE(invalid_truncated.error == L"启动语言配置第 1 行无效：必须是严格 UTF-8 编码。");
    const auto invalid_continuation = ParseStartupLanguageConfig("\xE4\x41\x80");
    const auto missing_file = StartupLanguageConfigForOpenError(ERROR_FILE_NOT_FOUND);
    const auto missing_path = StartupLanguageConfigForOpenError(ERROR_PATH_NOT_FOUND);
    const auto other_open_error = StartupLanguageConfigForOpenError(ERROR_ACCESS_DENIED);
    const bool valid = shared.ok && StartupLanguageConfigEquals(
               shared.config, true, StartupProfileChoice::original, StartupProfileChoice::zh_cn) &&
           !shared_duplicate.ok &&
           StartupLanguageConfigEquals(defaults, false, StartupProfileChoice::zh_cn, StartupProfileChoice::zh_cn) &&
           with_bom.ok && StartupLanguageConfigEquals(
               with_bom.config, true, StartupProfileChoice::original, StartupProfileChoice::original) &&
           without_bom.ok && StartupLanguageConfigEquals(
               without_bom.config, false, StartupProfileChoice::zh_cn, StartupProfileChoice::zh_cn) &&
           !invalid_value.ok && !invalid_key.ok && !invalid_profile.ok && !invalid_selector_default.ok &&
           !duplicate_section.ok && !invalid_overlong.ok && !invalid_surrogate.ok && !invalid_out_of_range.ok &&
           !invalid_truncated.ok && !invalid_continuation.ok && missing_file.ok && missing_path.ok &&
           StartupLanguageConfigEquals(
               missing_file.config, false, StartupProfileChoice::zh_cn, StartupProfileChoice::zh_cn) &&
           StartupLanguageConfigEquals(
               missing_path.config, false, StartupProfileChoice::zh_cn, StartupProfileChoice::zh_cn) &&
           !other_open_error.ok &&
           StartupProfileForConfiguredChoice(
               {false, StartupProfileChoice::zh_cn, StartupProfileChoice::original},
               StartupProfileChoice::cancelled) == StartupProfileChoice::zh_cn &&
           StartupProfileForConfiguredChoice(
               {false, StartupProfileChoice::original, StartupProfileChoice::zh_cn},
               StartupProfileChoice::cancelled) == StartupProfileChoice::original &&
           LanguageProfileSelectionAllowsLaunch(
               StartupProfileChoice::original, true, sfh::installer::InstallStatus::vanilla) &&
           !LanguageProfileSelectionAllowsLaunch(
               StartupProfileChoice::zh_cn, true, sfh::installer::InstallStatus::vanilla) &&
           !LanguageProfileSelectionAllowsLaunch(
               StartupProfileChoice::original, false, sfh::installer::InstallStatus::vanilla) &&
           !LanguageProfileSelectionAllowsLaunch(
               StartupProfileChoice::zh_cn, false, sfh::installer::InstallStatus::installed) &&
           StartupSelectorDialogFlags(StartupProfileChoice::zh_cn) == MB_DEFBUTTON1 &&
           StartupSelectorDialogFlags(StartupProfileChoice::original) == MB_DEFBUTTON2;
    SFH_REQUIRE(valid);
}

SFH_TEST(launcher_argument_parser_paths_and_launch_decisions) {
    constexpr FileIdentity original_identity{1, 2, 3};
    constexpr FileIdentity changed_volume{4, 2, 3};
    constexpr FileIdentity changed_index{1, 2, 4};
    const bool valid = TestParse({L"launcher", L"--game", L"C:\\Sorcery!.exe", L"--dll", L"C:\\hook.dll"}, true) &&
           TestParse({L"launcher", L"--dll", L"C:\\hook.dll", L"--game", L"C:\\Sorcery!.exe"}, true) &&
           TestParse({L"launcher"}, false) &&
           TestParse({L"launcher", L"--game", L"C:\\Sorcery!.exe", L"--dll"}, false) &&
           TestParse({L"launcher", L"--game", L"C:\\Sorcery!.exe", L"--dll", L"C:\\hook.dll", L"extra"}, false) &&
           TestParse({L"launcher", L"--game", L"C:\\Sorcery!.exe", L"--game", L"C:\\other.exe"}, false) &&
           TestParse({L"launcher", L"--dll", L"C:\\hook.dll", L"--dll", L"C:\\other.dll"}, false) &&
           TestParse({L"launcher", L"--game", L"", L"--dll", L"C:\\hook.dll"}, false) &&
           TestParse({L"launcher", L"--game", L"C:\\Sorcery!.exe", L"--dll", L""}, false) &&
           TestParse({L"launcher", L"--unknown", L"value", L"--dll", L"C:\\hook.dll"}, false) &&
           [&] {
               LauncherArguments player;
               return PlayerArgumentsFromLauncherPath(L"C:\\Games\\Sorcery!\\Sorcery!.exe", player) &&
                   player.game_path == L"C:\\Games\\Sorcery!\\Sorcery!.original.exe" &&
                   player.dll_path == L"C:\\Games\\Sorcery!\\SorceryFontHook\\SorceryFontHook.dll";
           }() &&
           EntryRoleFromFilename(kInstallerFilename) == EntryRole::install &&
           EntryRoleFromFilename(kUninstallerFilename) == EntryRole::uninstall &&
           EntryRoleFromFilename(kGameFilename) == EntryRole::player_proxy &&
           EntryRoleFromFilename(L"SorceryFontHook.exe") == EntryRole::unsupported &&
           [&] {
               EntryPaths paths;
               return EntryPathsFromLauncherPath(L"C:\\Games\\Sorcery!\\Sorcery!.exe", paths) &&
                   paths.game_path == L"C:\\Games\\Sorcery!\\Sorcery!.exe" &&
                   paths.original_game_path == L"C:\\Games\\Sorcery!\\Sorcery!.original.exe" &&
                   paths.dll_path == L"C:\\Games\\Sorcery!\\SorceryFontHook\\SorceryFontHook.dll";
           }() &&
           ParentDirectory(L"C:\\Sorcery!.exe") == L"C:\\" &&
           SameFileIdentity(original_identity, original_identity) &&
           !SameFileIdentity(original_identity, changed_volume) &&
           !SameFileIdentity(original_identity, changed_index) &&
           IsSafePathComponent(FILE_ATTRIBUTE_DIRECTORY, true) &&
           !IsSafePathComponent(FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT, true) &&
           IsSafePathComponent(FILE_ATTRIBUTE_NORMAL, false) &&
           !IsSafePathComponent(FILE_ATTRIBUTE_REPARSE_POINT, false) &&
           ChooseRemoteAllocationCleanup(true, false, WAIT_FAILED) == RemoteAllocationCleanup::virtual_free &&
           ChooseRemoteAllocationCleanup(false, true, WAIT_OBJECT_0) == RemoteAllocationCleanup::process_exit &&
           ChooseRemoteAllocationCleanup(false, true, WAIT_TIMEOUT) == RemoteAllocationCleanup::job_close &&
           ChooseRemoteAllocationCleanup(false, false, WAIT_OBJECT_0) == RemoteAllocationCleanup::process_exit &&
           ChooseResumeJobAction(static_cast<DWORD>(-1)) == ResumeJobAction::keep_kill_on_close &&
           ChooseResumeJobAction(1) == ResumeJobAction::disarm_job &&
           ChooseResumeJobAction(2) == ResumeJobAction::keep_kill_on_close &&
           ResumeDiagnosticError(static_cast<DWORD>(-1), ERROR_INVALID_HANDLE) == ERROR_INVALID_HANDLE &&
           ResumeDiagnosticError(0, ERROR_INVALID_HANDLE) == ERROR_SUCCESS &&
           ResumeDiagnosticError(2, ERROR_INVALID_HANDLE) == ERROR_SUCCESS &&
           ChooseRemoteModulePollAction(ERROR_PARTIAL_COPY, WAIT_TIMEOUT, 1) ==
               RemoteModulePollAction::retry &&
           ChooseRemoteModulePollAction(ERROR_BAD_LENGTH, WAIT_TIMEOUT, 1) == RemoteModulePollAction::retry &&
           ChooseRemoteModulePollAction(ERROR_SUCCESS, WAIT_TIMEOUT, 1) == RemoteModulePollAction::retry &&
           ChooseRemoteModulePollAction(ERROR_ACCESS_DENIED, WAIT_TIMEOUT, 1) ==
               RemoteModulePollAction::lookup_failed &&
           ChooseRemoteModulePollAction(ERROR_INVALID_PARAMETER, WAIT_OBJECT_0, 1) ==
               RemoteModulePollAction::child_exited &&
           ChooseRemoteModulePollAction(ERROR_PARTIAL_COPY, WAIT_FAILED, 1) ==
               RemoteModulePollAction::wait_failed &&
           ChooseRemoteModulePollAction(ERROR_PARTIAL_COPY, WAIT_TIMEOUT, 0) ==
               RemoteModulePollAction::timeout &&
           ProfileChoiceFromDialogResult(IDYES) == StartupProfileChoice::zh_cn &&
           ProfileChoiceFromDialogResult(IDNO) == StartupProfileChoice::original &&
           ProfileChoiceFromDialogResult(IDCANCEL) == StartupProfileChoice::cancelled &&
           InjectionResult{L"create_process", ERROR_INVALID_HANDLE}.stage == L"create_process";
    SFH_REQUIRE(valid);
}


}

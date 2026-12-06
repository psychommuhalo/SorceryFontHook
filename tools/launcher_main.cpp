#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <tlhelp32.h>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "sfh/install_transaction.h"
#include "sfh/launcher_policy.h"
#include "launcher_manager_ui.h"

using namespace sfh::launcher;

namespace {
constexpr DWORD kRemoteThreadTimeoutMilliseconds = 15'000;
constexpr DWORD kRemoteModulePollIntervalMilliseconds = 25;
constexpr unsigned int kRemoteModulePollAttempts = 200;
constexpr DWORD kMaxStartupLanguageConfigBytes = 8 * 1024;
constexpr DWORD kMaxMainConfigBytes = 64 * 1024;

class UniqueHandle {
public:
    UniqueHandle() noexcept = default;
    explicit UniqueHandle(HANDLE handle) noexcept : handle_(handle) {}
    ~UniqueHandle() noexcept {
        Reset();
    }

    UniqueHandle(const UniqueHandle&) = delete;
    UniqueHandle& operator=(const UniqueHandle&) = delete;

    UniqueHandle(UniqueHandle&& other) noexcept : handle_(std::exchange(other.handle_, nullptr)) {}
    UniqueHandle& operator=(UniqueHandle&& other) noexcept {
        if (this != &other) {
            Reset(std::exchange(other.handle_, nullptr));
        }
        return *this;
    }

    [[nodiscard]] HANDLE Get() const noexcept {
        return handle_;
    }

    [[nodiscard]] bool IsValid() const noexcept {
        return handle_ != nullptr && handle_ != INVALID_HANDLE_VALUE;
    }

    void Reset(HANDLE handle = nullptr) noexcept {
        if (IsValid()) {
            CloseHandle(handle_);
        }
        handle_ = handle;
    }

private:
    HANDLE handle_ = nullptr;
};

struct VerifiedFile {
    std::wstring canonical_path;
    UniqueHandle file;
    std::vector<UniqueHandle> locked_directories;
    FileIdentity identity;
};

[[nodiscard]] sfh::installer::InstallPaths TransactionPaths(const EntryPaths& paths) {
    return {paths.directory, paths.launcher_path, paths.directory + L"\\SorceryFontHook",
            paths.directory + L"\\backup"};
}

[[nodiscard]] bool LoadTransactionManifest(
    const EntryPaths& paths, sfh::installer::InstallManifest& manifest, std::wstring& failure) {
    auto loaded = sfh::installer::load_install_manifest(paths.directory + L"\\SorceryFontHook");
    if (!loaded.ok) {
        failure = std::move(loaded.error);
        return false;
    }
    manifest = std::move(loaded.manifest);
    return true;
}

[[nodiscard]] bool OpenVerifiedFileWithAccess(
    const std::wstring& input, DWORD desired_access, VerifiedFile& verified_file);
[[nodiscard]] bool CurrentLauncherPath(std::wstring& path) {
    for (DWORD capacity = MAX_PATH; capacity <= 32768; capacity *= 2) {
        std::wstring candidate(static_cast<size_t>(capacity), L'\0');
        const DWORD written = GetModuleFileNameW(nullptr, candidate.data(), capacity);
        if (written == 0) return false;
        if (written < capacity - 1) {
            candidate.resize(written);
            path = std::move(candidate);
            return true;
        }
    }
    return false;
}

[[nodiscard]] StartupLanguageConfigParseResult LoadStartupLanguageConfig(const EntryPaths& paths) {
    const std::wstring root = paths.directory + L"\\SorceryFontHook\\";
    struct Candidate { const wchar_t* relative; bool shared; };
    // Only a missing section permits fallback. Invalid user choices must not be
    // hidden by packaged defaults, including before a legacy install is migrated.
    constexpr Candidate candidates[] = {
        {L"mods\\SorceryFontHook.ini", true},
        {L"startup-language.ini", false},
        {L"defaults\\mods\\SorceryFontHook.ini", true},
        {L"defaults\\startup-language.ini", false},
    };
    for (const auto& candidate : candidates) {
        const auto path = root + candidate.relative;
        const auto attributes = GetFileAttributesW(path.c_str());
        if (attributes == INVALID_FILE_ATTRIBUTES) {
            const auto error = GetLastError();
            if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) continue;
            return StartupLanguageConfigForOpenError(error);
        }
        VerifiedFile file;
        if (!OpenVerifiedFileWithAccess(path, GENERIC_READ | FILE_READ_ATTRIBUTES, file))
            return StartupLanguageConfigForOpenError(GetLastError());
        LARGE_INTEGER size{};
        if (!GetFileSizeEx(file.file.Get(), &size) || size.QuadPart < 0 ||
            size.QuadPart > (candidate.shared ? kMaxMainConfigBytes : kMaxStartupLanguageConfigBytes)) {
            return StartupLanguageConfigError(1, L"配置文件过大或无法读取：" + path);
        }
        std::string contents(static_cast<size_t>(size.QuadPart), '\0');
        DWORD read{};
        if (!contents.empty() && (!ReadFile(file.file.Get(), contents.data(),
                static_cast<DWORD>(contents.size()), &read, nullptr) || read != contents.size()))
            return StartupLanguageConfigError(1, L"无法完整读取配置文件：" + path);
        if (!IsValidUtf8(contents))
            return StartupLanguageConfigError(1, L"配置必须是严格 UTF-8 编码：" + path);
        if (candidate.shared && !HasLanguageSection(contents)) continue;
        auto parsed = ParseStartupLanguageConfig(contents, candidate.shared);
        if (!parsed.ok) parsed.error += L" 游戏未启动，也未修改 OBB。配置文件：" + path;
        return parsed;
    }
    return {true, DefaultStartupLanguageConfig(), {}};
}

[[nodiscard]] StartupProfileChoice ChooseStartupProfile(const StartupLanguageConfig& config) {
    if (!config.show_selector) return config.profile;
    const int result = MessageBoxW(nullptr, L"使用简体中文启动游戏吗？\n\n"
        L"选择“否”使用原版语言，选择“取消”退出启动。", L"Sorcery! · 启动语言",
        MB_YESNOCANCEL | MB_ICONQUESTION | StartupSelectorDialogFlags(config.selector_default));
    if (!result) ReportLauncherError(9, L"无法打开启动语言选择窗口。", std::to_wstring(GetLastError()));
    return StartupProfileForConfiguredChoice(config, ProfileChoiceFromDialogResult(result));
}

[[nodiscard]] bool QueryFileInformation(
    const HANDLE file, BY_HANDLE_FILE_INFORMATION& information, FileIdentity& identity) noexcept {
    if (!GetFileInformationByHandle(file, &information)) {
        return false;
    }
    identity = {information.dwVolumeSerialNumber, information.nFileIndexHigh, information.nFileIndexLow};
    return true;
}

[[nodiscard]] bool GetFullCanonicalInputPath(const std::wstring& input, std::wstring& full_path) {
    if (input.empty() || input.size() < 4 || input[1] != L':' || (input[2] != L'\\' && input[2] != L'/')) {
        return false;
    }
    const DWORD full_length = GetFullPathNameW(input.c_str(), 0, nullptr, nullptr);
    if (full_length == 0) {
        return false;
    }

    std::wstring normalized(static_cast<size_t>(full_length), L'\0');
    const DWORD written = GetFullPathNameW(input.c_str(), full_length, normalized.data(), nullptr);
    if (written == 0 || written >= full_length) {
        return false;
    }
    normalized.resize(written);
    if (!EqualsIgnoreCase(input, normalized)) {
        return false;
    }
    full_path = std::move(normalized);
    return true;
}

[[nodiscard]] bool CanonicalPathFromHandle(const HANDLE file, std::wstring& canonical_path) {
    const DWORD final_length = GetFinalPathNameByHandleW(file, nullptr, 0, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    if (final_length == 0) {
        return false;
    }

    std::wstring final_path(static_cast<size_t>(final_length), L'\0');
    const DWORD final_written =
        GetFinalPathNameByHandleW(file, final_path.data(), final_length, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    if (final_written == 0 || final_written >= final_length) {
        return false;
    }
    final_path.resize(final_written);

    constexpr std::wstring_view extended_path_prefix = L"\\\\?\\";
    if (final_path.starts_with(extended_path_prefix)) {
        final_path.erase(0, extended_path_prefix.size());
    }
    canonical_path = std::move(final_path);
    return true;
}

[[nodiscard]] bool LockDirectory(const std::wstring& path, std::vector<UniqueHandle>& locked_directories) {
    UniqueHandle directory(CreateFileW(
        path.c_str(),
        FILE_READ_ATTRIBUTES | FILE_TRAVERSE,
        FILE_SHARE_READ | FILE_SHARE_WRITE,
        nullptr,
        OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT,
        nullptr));
    if (!directory.IsValid()) {
        return false;
    }

    BY_HANDLE_FILE_INFORMATION information{};
    FileIdentity unused_identity{};
    if (!QueryFileInformation(directory.Get(), information, unused_identity) ||
        !IsSafePathComponent(information.dwFileAttributes, true)) {
        return false;
    }
    locked_directories.push_back(std::move(directory));
    return true;
}

[[nodiscard]] bool LockParentDirectories(
    const std::wstring& full_path, std::vector<UniqueHandle>& locked_directories) {
    if (!LockDirectory(full_path.substr(0, 3), locked_directories)) {
        return false;
    }

    size_t component_start = 3;
    for (;;) {
        const size_t separator = full_path.find_first_of(L"\\/", component_start);
        if (separator == std::wstring::npos) {
            break;
        }
        if (!LockDirectory(full_path.substr(0, separator), locked_directories)) {
            return false;
        }
        component_start = separator + 1;
    }
    return true;
}

[[nodiscard]] bool OpenVerifiedFile(const std::wstring& input, VerifiedFile& verified_file) {
    return OpenVerifiedFileWithAccess(input, GENERIC_READ | FILE_READ_ATTRIBUTES, verified_file);
}

[[nodiscard]] bool OpenVerifiedFileWithAccess(
    const std::wstring& input, const DWORD desired_access, VerifiedFile& verified_file) {
    VerifiedFile candidate;
    std::wstring full_path;
    if (!GetFullCanonicalInputPath(input, full_path) ||
        !LockParentDirectories(full_path, candidate.locked_directories)) {
        return false;
    }

    candidate.file.Reset(CreateFileW(
        full_path.c_str(),
        desired_access,
        FILE_SHARE_READ,
        nullptr,
        OPEN_EXISTING,
        FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_SEQUENTIAL_SCAN,
        nullptr));
    if (!candidate.file.IsValid()) {
        return false;
    }

    BY_HANDLE_FILE_INFORMATION information{};
    if (!QueryFileInformation(candidate.file.Get(), information, candidate.identity) ||
        !IsSafePathComponent(information.dwFileAttributes, false) ||
        !CanonicalPathFromHandle(candidate.file.Get(), candidate.canonical_path) ||
        !EqualsIgnoreCase(full_path, candidate.canonical_path)) {
        return false;
    }

    verified_file = std::move(candidate);
    return true;
}

[[nodiscard]] bool PathStillIdentifiesVerifiedFile(const VerifiedFile& verified_file) {
    UniqueHandle current(CreateFileW(
        verified_file.canonical_path.c_str(),
        FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ,
        nullptr,
        OPEN_EXISTING,
        FILE_FLAG_OPEN_REPARSE_POINT,
        nullptr));
    if (!current.IsValid()) {
        return false;
    }

    BY_HANDLE_FILE_INFORMATION information{};
    FileIdentity current_identity{};
    return QueryFileInformation(current.Get(), information, current_identity) &&
           IsSafePathComponent(information.dwFileAttributes, false) &&
           SameFileIdentity(verified_file.identity, current_identity);
}

[[nodiscard]] std::wstring_view Filename(const std::wstring_view path) {
    const size_t separator = path.find_last_of(L"\\/");
    return separator == std::wstring_view::npos ? path : path.substr(separator + 1);
}

[[nodiscard]] bool PathExists(const std::wstring& path) noexcept {
    return GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES;
}

struct RemoteModuleLookupResult {
    std::uintptr_t base = 0;
    std::wstring_view failure_stage = L"remote_kernel32_not_found";
    DWORD win32_error = ERROR_SUCCESS;
};

[[nodiscard]] RemoteModuleLookupResult FindRemoteKernel32Base(const DWORD process_id) {
    UniqueHandle snapshot(CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, process_id));
    if (!snapshot.IsValid()) {
        const DWORD error = GetLastError();
        return {0, L"snapshot_remote_modules", error};
    }

    MODULEENTRY32W module{};
    module.dwSize = sizeof(module);
    if (!Module32FirstW(snapshot.Get(), &module)) {
        const DWORD error = GetLastError();
        if (error == ERROR_NO_MORE_FILES) {
            return {};
        }
        return {0, L"enumerate_remote_modules", error};
    }

    for (;;) {
        if (EqualsIgnoreCase(module.szModule, L"kernel32.dll")) {
            return {reinterpret_cast<std::uintptr_t>(module.modBaseAddr), {}, ERROR_SUCCESS};
        }
        if (Module32NextW(snapshot.Get(), &module)) {
            continue;
        }
        const DWORD error = GetLastError();
        if (error == ERROR_NO_MORE_FILES) {
            return {};
        }
        return {0, L"enumerate_remote_modules", error};
    }
}

[[nodiscard]] RemoteModuleLookupResult WaitForRemoteKernel32Base(
    const HANDLE process, const DWORD process_id) {
    for (unsigned int attempt = 0; attempt < kRemoteModulePollAttempts; ++attempt) {
        const RemoteModuleLookupResult lookup = FindRemoteKernel32Base(process_id);
        if (lookup.base != 0) {
            return lookup;
        }

        const DWORD process_wait_result = WaitForSingleObject(process, 0);
        const DWORD process_wait_error = process_wait_result == WAIT_FAILED ? GetLastError() : ERROR_SUCCESS;
        const unsigned int attempts_remaining = kRemoteModulePollAttempts - attempt - 1;
        const RemoteModulePollAction action =
            ChooseRemoteModulePollAction(lookup.win32_error, process_wait_result, attempts_remaining);
        if (action == RemoteModulePollAction::child_exited) {
            return {0, L"child_exited_before_remote_kernel32", ERROR_SUCCESS};
        }
        if (action == RemoteModulePollAction::wait_failed) {
            return {0, L"wait_for_remote_kernel32", process_wait_error};
        }
        if (action == RemoteModulePollAction::lookup_failed) {
            return lookup;
        }
        if (action == RemoteModulePollAction::timeout) {
            return {0, L"remote_kernel32_timeout", ERROR_SUCCESS};
        }
        Sleep(kRemoteModulePollIntervalMilliseconds);
    }
    return {0, L"remote_kernel32_timeout", ERROR_SUCCESS};
}

class ChildProcessGuard {
public:
    struct TerminationOutcome {
        bool termination_requested = false;
        DWORD process_wait_result = WAIT_FAILED;
    };

    ChildProcessGuard(HANDLE process, HANDLE thread, UniqueHandle job) noexcept
        : process_(process), thread_(thread), job_(std::move(job)) {}
    ~ChildProcessGuard() noexcept {
        static_cast<void>(Terminate());
    }

    ChildProcessGuard(const ChildProcessGuard&) = delete;
    ChildProcessGuard& operator=(const ChildProcessGuard&) = delete;

    [[nodiscard]] HANDLE Process() const noexcept {
        return process_.Get();
    }

    [[nodiscard]] HANDLE Thread() const noexcept {
        return thread_.Get();
    }

    [[nodiscard]] bool DisarmJob(DWORD& error) noexcept {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION information{};
        if (!SetInformationJobObject(
                job_.Get(), JobObjectExtendedLimitInformation, &information, sizeof(information))) {
            error = GetLastError();
            return false;
        }
        error = ERROR_SUCCESS;
        return true;
    }

    void MarkResumed() noexcept {
        resumed_ = true;
    }

    [[nodiscard]] TerminationOutcome Terminate() noexcept {
        if (resumed_ || !process_.IsValid()) {
            return {};
        }
        if (termination_confirmed_) {
            return {termination_requested_, WAIT_OBJECT_0};
        }
        if (termination_attempted_) {
            return {termination_requested_, process_wait_result_};
        }

        termination_attempted_ = true;
        termination_requested_ =
            TerminateProcess(process_.Get(), ERROR_PROCESS_ABORTED) != FALSE || termination_requested_;
        process_wait_result_ = WaitForSingleObject(process_.Get(), kRemoteThreadTimeoutMilliseconds);
        termination_confirmed_ = process_wait_result_ == WAIT_OBJECT_0;
        return {termination_requested_, process_wait_result_};
    }

private:
    UniqueHandle process_;
    UniqueHandle thread_;
    UniqueHandle job_;
    bool resumed_ = false;
    bool termination_attempted_ = false;
    bool termination_requested_ = false;
    bool termination_confirmed_ = false;
    DWORD process_wait_result_ = WAIT_FAILED;
};

class ProcThreadAttributeList {
public:
    ProcThreadAttributeList() noexcept = default;
    ~ProcThreadAttributeList() noexcept {
        if (attributes_ != nullptr) {
            DeleteProcThreadAttributeList(attributes_);
        }
    }

    ProcThreadAttributeList(const ProcThreadAttributeList&) = delete;
    ProcThreadAttributeList& operator=(const ProcThreadAttributeList&) = delete;

    [[nodiscard]] bool InitializeForJob(const HANDLE job, DWORD& error) {
        SIZE_T bytes = 0;
        InitializeProcThreadAttributeList(nullptr, 1, 0, &bytes);
        if (bytes == 0) {
            error = GetLastError();
            return false;
        }
        storage_.resize(bytes);
        attributes_ = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage_.data());
        if (!InitializeProcThreadAttributeList(attributes_, 1, 0, &bytes)) {
            error = GetLastError();
            attributes_ = nullptr;
            return false;
        }
        job_handle_ = job;
        if (!UpdateProcThreadAttribute(
                attributes_, 0, PROC_THREAD_ATTRIBUTE_JOB_LIST, &job_handle_, sizeof(job_handle_), nullptr, nullptr)) {
            error = GetLastError();
            return false;
        }
        error = ERROR_SUCCESS;
        return true;
    }

    [[nodiscard]] LPPROC_THREAD_ATTRIBUTE_LIST Get() const noexcept {
        return attributes_;
    }

private:
    std::vector<unsigned char> storage_;
    LPPROC_THREAD_ATTRIBUTE_LIST attributes_ = nullptr;
    HANDLE job_handle_ = nullptr;
};

[[nodiscard]] bool CreateKillOnCloseJob(UniqueHandle& job, DWORD& error) {
    UniqueHandle candidate(CreateJobObjectW(nullptr, nullptr));
    if (!candidate.IsValid()) {
        error = GetLastError();
        return false;
    }
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION information{};
    information.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!SetInformationJobObject(
            candidate.Get(), JobObjectExtendedLimitInformation, &information, sizeof(information))) {
        error = GetLastError();
        return false;
    }
    job = std::move(candidate);
    error = ERROR_SUCCESS;
    return true;
}

[[nodiscard]] InjectionResult InjectAndResume(const VerifiedFile& game_file, const VerifiedFile& dll_file) {
    if (!PathStillIdentifiesVerifiedFile(game_file) || !PathStillIdentifiesVerifiedFile(dll_file)) {
        return {L"verify_inputs", ERROR_SUCCESS};
    }

    UniqueHandle job;
    DWORD helper_error = ERROR_SUCCESS;
    if (!CreateKillOnCloseJob(job, helper_error)) {
        return {L"create_kill_on_close_job", helper_error};
    }
    ProcThreadAttributeList attributes;
    if (!attributes.InitializeForJob(job.Get(), helper_error)) {
        return {L"initialize_job_attributes", helper_error};
    }

    std::wstring command_line = L"\"" + game_file.canonical_path + L"\"";
    const std::wstring working_directory = ParentDirectory(game_file.canonical_path);
    STARTUPINFOEXW startup_information{};
    startup_information.StartupInfo.cb = sizeof(startup_information);
    startup_information.lpAttributeList = attributes.Get();
    PROCESS_INFORMATION process_information{};

    if (!CreateProcessW(
            game_file.canonical_path.c_str(),
            command_line.data(),
            nullptr,
            nullptr,
            FALSE,
            CREATE_SUSPENDED | EXTENDED_STARTUPINFO_PRESENT,
            nullptr,
            working_directory.c_str(),
            &startup_information.StartupInfo,
            &process_information)) {
        const DWORD error = GetLastError();
        return {L"create_process", error};
    }

    ChildProcessGuard child(process_information.hProcess, process_information.hThread, std::move(job));
    if (!PathStillIdentifiesVerifiedFile(game_file) || !PathStillIdentifiesVerifiedFile(dll_file)) {
        return {L"verify_inputs_after_create", ERROR_SUCCESS};
    }

    const SIZE_T dll_path_bytes = (dll_file.canonical_path.size() + 1) * sizeof(wchar_t);
    void* remote_path = VirtualAllocEx(
        child.Process(), nullptr, dll_path_bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (remote_path == nullptr) {
        const DWORD error = GetLastError();
        return {L"allocate_remote_path", error};
    }

    InjectionResult result{L"verify_dll_before_load", ERROR_SUCCESS};
    RemoteAllocationCleanup allocation_cleanup = RemoteAllocationCleanup::virtual_free;
    do {
        SIZE_T bytes_written = 0;
        if (!WriteProcessMemory(
                child.Process(), remote_path, dll_file.canonical_path.c_str(), dll_path_bytes, &bytes_written)) {
            result = {L"write_remote_path", GetLastError()};
            break;
        }
        if (bytes_written != dll_path_bytes) {
            result = {L"write_remote_path", ERROR_SUCCESS};
            break;
        }

        if (!PathStillIdentifiesVerifiedFile(dll_file)) {
            result = {L"verify_dll_before_load", ERROR_SUCCESS};
            break;
        }

        const HMODULE local_kernel32 = GetModuleHandleW(L"kernel32.dll");
        if (local_kernel32 == nullptr) {
            result = {L"resolve_local_kernel32", GetLastError()};
            break;
        }
        const FARPROC local_load_library = GetProcAddress(local_kernel32, "LoadLibraryW");
        if (local_load_library == nullptr) {
            result = {L"resolve_local_load_library", GetLastError()};
            break;
        }

        const DWORD resume_result = ResumeThread(child.Thread());
        DWORD resume_error = ERROR_SUCCESS;
        if (resume_result == static_cast<DWORD>(-1)) {
            resume_error = GetLastError();
        }
        if (ChooseResumeJobAction(resume_result) != ResumeJobAction::disarm_job) {
            result = {L"resume_primary_thread", ResumeDiagnosticError(resume_result, resume_error)};
            break;
        }

        const std::uintptr_t local_base = reinterpret_cast<std::uintptr_t>(local_kernel32);
        const std::uintptr_t local_function = reinterpret_cast<std::uintptr_t>(local_load_library);
        const RemoteModuleLookupResult remote_kernel32 =
            WaitForRemoteKernel32Base(child.Process(), process_information.dwProcessId);
        if (remote_kernel32.base == 0) {
            result = {remote_kernel32.failure_stage, remote_kernel32.win32_error};
            break;
        }
        if (local_function < local_base || local_function - local_base > UINTPTR_MAX - remote_kernel32.base) {
            result = {L"compute_remote_load_library", ERROR_SUCCESS};
            break;
        }

        const std::uintptr_t remote_function = remote_kernel32.base + (local_function - local_base);
        UniqueHandle remote_thread(CreateRemoteThread(
            child.Process(),
            nullptr,
            0,
            reinterpret_cast<LPTHREAD_START_ROUTINE>(remote_function),
            remote_path,
            0,
            nullptr));
        if (!remote_thread.IsValid()) {
            result = {L"create_remote_thread", GetLastError()};
            break;
        }

        const DWORD wait_result = WaitForSingleObject(remote_thread.Get(), kRemoteThreadTimeoutMilliseconds);
        if (wait_result != WAIT_OBJECT_0) {
            result = wait_result == WAIT_FAILED
                         ? InjectionResult{L"wait_remote_thread", GetLastError()}
                         : InjectionResult{L"remote_thread_timeout", ERROR_SUCCESS};
            const ChildProcessGuard::TerminationOutcome outcome = child.Terminate();
            allocation_cleanup = ChooseRemoteAllocationCleanup(
                false, outcome.termination_requested, outcome.process_wait_result);
            break;
        }

        DWORD remote_exit_code = 0;
        if (!GetExitCodeThread(remote_thread.Get(), &remote_exit_code)) {
            result = {L"query_remote_thread_exit", GetLastError()};
            break;
        }
        if (remote_exit_code == 0) {
            result = {L"remote_load_library", ERROR_SUCCESS};
            break;
        }
        if (!PathStillIdentifiesVerifiedFile(dll_file)) {
            result = {L"verify_dll_after_load", ERROR_SUCCESS};
            break;
        }

        if (!VirtualFreeEx(child.Process(), remote_path, 0, MEM_RELEASE)) {
            result = {L"free_remote_path", GetLastError()};
            break;
        }
        remote_path = nullptr;

        if (!child.DisarmJob(helper_error)) {
            result = {L"disarm_kill_on_close_job", helper_error};
            break;
        }
        child.MarkResumed();
        result = {};
    } while (false);

    if (remote_path != nullptr && allocation_cleanup == RemoteAllocationCleanup::virtual_free) {
        VirtualFreeEx(child.Process(), remote_path, 0, MEM_RELEASE);
    }
    return result;
}

bool RunManagerOperation(const EntryPaths& paths, EntryRole role, ManagerStage stage,
                         void* window, std::wstring& failure) {
    using namespace sfh::installer;
    stage(window, L"正在读取安装清单…");
    InstallManifest manifest;
    if (!LoadTransactionManifest(paths, manifest, failure)) return false;
    const auto transaction_paths = TransactionPaths(paths);
    InstallResult result;
    if (role == EntryRole::uninstall) {
        stage(window, L"正在检查并还原原版游戏文件…");
        result = uninstall_localization(transaction_paths, manifest);
    } else if (!PathExists(transaction_paths.backup_root)) {
        stage(window, L"正在校验并保存原版游戏文件…");
        result = run_install_transaction(transaction_paths, manifest);
    } else {
        stage(window, L"正在检查已有安装…");
        auto inspection = inspect_installation(transaction_paths, manifest);
        if (inspection.status == InstallStatus::recoverable) {
            stage(window, L"正在恢复上次安装…");
            result = recover_installation(transaction_paths, manifest);
            if (!result.ok) { failure = result.error; return false; }
            inspection = inspect_installation(transaction_paths, manifest);
        }
        const bool install = inspection.status == InstallStatus::vanilla;
        stage(window, install ? L"正在安装汉化…" : L"正在修复汉化文件…");
        result = install ? run_install_transaction(transaction_paths, manifest)
                         : repair_installation(transaction_paths, manifest);
    }
    if (result.ok && role != EntryRole::uninstall) {
        stage(window, L"正在检查玩家设置…");
        auto config = ensure_user_config_materialized(transaction_paths);
        failure = std::move(config.error);
        return config.ok;
    }
    failure = std::move(result.error);
    return result.ok;
}

}  // namespace

int wmain(const int argument_count, wchar_t* const arguments[]) {
    const bool explicit_developer_arguments = argument_count == 5;
    const bool uninstall_switch =
        argument_count == 2 && arguments[1] != nullptr && EqualsIgnoreCase(arguments[1], L"--uninstall");
    ParseResult parsed = ParseArguments(argument_count, arguments);
    if (argument_count == 1 || uninstall_switch) {
        std::wstring launcher_path;
        EntryPaths entry_paths;
        if (!CurrentLauncherPath(launcher_path) || !EntryPathsFromLauncherPath(launcher_path, entry_paths)) {
            return ReportLauncherError(2, L"无法确定启动器所在的游戏目录。", launcher_path);
        }

        EntryRole role = EntryRoleFromFilename(Filename(launcher_path));
        if (uninstall_switch) {
            if (role != EntryRole::install && role != EntryRole::uninstall) {
                return ReportLauncherError(2, L"请从汉化包的安装或卸载入口打开。", launcher_path);
            }
            role = EntryRole::uninstall;
        }
        if (role == EntryRole::install || role == EntryRole::uninstall) {
            return RunManager(entry_paths, role, RunManagerOperation);
        }
        if (role != EntryRole::player_proxy) {
            return ReportLauncherError(2, L"请从汉化包的安装、卸载或游戏入口打开。", launcher_path);
        }
        sfh::installer::InstallManifest manifest;
        std::wstring failure;
        if (!LoadTransactionManifest(entry_paths, manifest, failure)) {
            return ReportLauncherError(9, L"无法读取安装清单。请检查汉化包是否完整。", failure);
        }
        const auto startup_config = LoadStartupLanguageConfig(entry_paths);
        if (!startup_config.ok) {
            return ReportLauncherError(9, L"无法读取启动语言设置。", startup_config.error);
        }
        const auto transaction_paths = TransactionPaths(entry_paths);
        const auto profile = ChooseStartupProfile(startup_config.config);
        if (profile == StartupProfileChoice::cancelled) {
            std::fwprintf(stderr, L"Language selection was cancelled. The game was not launched.\n");
            return 9;
        }
        const auto selection = sfh::installer::select_language_profile(
            transaction_paths, manifest,
            profile == StartupProfileChoice::zh_cn ? "zh-CN" : "original");
        if (!LanguageProfileSelectionAllowsLaunch(profile, selection.ok, selection.final_status)) {
            return ReportLauncherError(9, L"游戏语言切换失败。请退出游戏后用汉化管理器修复。",
                                       selection.error);
        }
        parsed.success = PlayerArgumentsFromLauncherPath(launcher_path, parsed.arguments);
    }
    if (!parsed.success) {
        return ReportLauncherError(2, L"启动参数无效。", L"SorceryFontHook.exe --game <游戏路径> --dll <汉化库路径>",
                                   argument_count == 1);
    }

    VerifiedFile game_file;
    VerifiedFile dll_file;
    if (!OpenVerifiedFile(parsed.arguments.game_path, game_file) ||
        !OpenVerifiedFile(parsed.arguments.dll_path, dll_file)) {
        return ReportLauncherError(3, L"无法打开游戏或汉化库。请检查安装目录。",
                                   parsed.arguments.game_path + L"\n" + parsed.arguments.dll_path, !explicit_developer_arguments);
    }

    const std::wstring_view game_filename = Filename(game_file.canonical_path);
    if ((!explicit_developer_arguments && !EqualsIgnoreCase(game_filename, kOriginalGameFilename)) ||
        (explicit_developer_arguments && !EqualsIgnoreCase(game_filename, kGameFilename) &&
         !EqualsIgnoreCase(game_filename, kOriginalGameFilename))) {
        return ReportLauncherError(4, L"游戏程序文件名与启动入口不符。", game_file.canonical_path, !explicit_developer_arguments);
    }

    DWORD game_type{};
    if (!GetBinaryTypeW(game_file.canonical_path.c_str(), &game_type) || game_type != SCS_32BIT_BINARY) {
        return ReportLauncherError(5, L"Windows 无法将游戏识别为 32 位程序。", game_file.canonical_path);
    }

    const InjectionResult injection = InjectAndResume(game_file, dll_file);
    if (!injection.Succeeded()) {
        return ReportLauncherError(6, L"游戏启动失败。请退出游戏后用汉化管理器修复。",
            std::wstring(injection.stage) + L"（Windows 错误码 " + std::to_wstring(injection.win32_error) + L"）",
            !explicit_developer_arguments);
    }
    return 0;
}

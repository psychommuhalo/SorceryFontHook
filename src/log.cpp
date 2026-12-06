#include "sfh/log.h"

#include <strsafe.h>
#include <array>
#include <cstdarg>

namespace {
const char* severity_name(sfh::LogSeverity severity) noexcept {
    switch (severity) {
        case sfh::LogSeverity::debug: return "DEBUG";
        case sfh::LogSeverity::info: return "INFO";
        case sfh::LogSeverity::warning: return "WARN";
        case sfh::LogSeverity::error: return "ERROR";
    }
    return nullptr;
}
}

namespace sfh {
bool detail::write_all(HANDLE file, const char* bytes, DWORD byte_count,
                       WriteFileFunction write_file) noexcept {
    DWORD completed = 0;
    while (completed < byte_count) {
        DWORD bytes_written = 0;
        if (write_file(file, bytes + completed, byte_count - completed, &bytes_written, nullptr) == FALSE ||
            bytes_written == 0) {
            return false;
        }
        completed += bytes_written;
    }
    return true;
}

Logger::~Logger() noexcept {
    close();
}

bool Logger::open(const wchar_t* path) noexcept {
    AcquireSRWLockExclusive(&lock_);
    if (file_ != INVALID_HANDLE_VALUE) {
        CloseHandle(file_);
        file_ = INVALID_HANDLE_VALUE;
    }
    if (path != nullptr) {
        file_ = CreateFileW(path, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                            OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    }
    const bool opened = file_ != INVALID_HANDLE_VALUE;
    ReleaseSRWLockExclusive(&lock_);
    return opened;
}

void Logger::close() noexcept {
    AcquireSRWLockExclusive(&lock_);
    if (file_ != INVALID_HANDLE_VALUE) {
        CloseHandle(file_);
        file_ = INVALID_HANDLE_VALUE;
    }
    ReleaseSRWLockExclusive(&lock_);
}

bool Logger::write(LogSeverity severity, const char* format, ...) noexcept {
    constexpr std::size_t record_capacity = 2048;
    std::array<char, record_capacity> record{};
    const char* const severity_text = severity_name(severity);
    if (severity_text == nullptr || format == nullptr) return false;

    const HRESULT prefix_result = StringCchPrintfA(
        record.data(), record.size(), "[pid=%lu tid=%lu severity=%s] ",
        GetCurrentProcessId(), GetCurrentThreadId(), severity_text);
    if (FAILED(prefix_result)) return false;

    std::size_t prefix_length = 0;
    if (FAILED(StringCchLengthA(record.data(), record.size(), &prefix_length))) return false;
    const std::size_t message_capacity = record.size() - prefix_length - 1;

    va_list arguments;
    va_start(arguments, format);
    const HRESULT message_result = StringCchVPrintfA(
        record.data() + prefix_length, message_capacity, format, arguments);
    va_end(arguments);
    if (FAILED(message_result) && message_result != STRSAFE_E_INSUFFICIENT_BUFFER) return false;

    std::size_t message_length = 0;
    if (FAILED(StringCchLengthA(record.data() + prefix_length, message_capacity, &message_length))) {
        return false;
    }
    const std::size_t content_length = prefix_length + message_length;
    record[content_length] = '\r';
    record[content_length + 1] = '\n';
    const DWORD record_length = static_cast<DWORD>(content_length + 2);

    AcquireSRWLockExclusive(&lock_);
    const bool written = file_ != INVALID_HANDLE_VALUE &&
        detail::write_all(file_, record.data(), record_length, &WriteFile);
    ReleaseSRWLockExclusive(&lock_);
    return written;
}
}

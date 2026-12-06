#pragma once
#include <Windows.h>

namespace sfh {
enum class LogSeverity : unsigned char {
    debug = 0,
    info = 1,
    warning = 2,
    error = 3,
};

namespace detail {
using WriteFileFunction = decltype(&WriteFile);
bool write_all(HANDLE file, const char* bytes, DWORD byte_count,
               WriteFileFunction write_file) noexcept;
}

class Logger {
public:
    Logger() noexcept = default;
    ~Logger() noexcept;

    Logger(const Logger&) = delete;
    Logger& operator=(const Logger&) = delete;

    bool open(const wchar_t* path) noexcept;
    void close() noexcept;
    bool write(LogSeverity severity, const char* format, ...) noexcept;

private:
    SRWLOCK lock_ = SRWLOCK_INIT;
    HANDLE file_ = INVALID_HANDLE_VALUE;
};
}

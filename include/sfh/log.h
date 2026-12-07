#pragma once
#include <Windows.h>
#include <array>
#include <atomic>
#include <cstdint>
#include <deque>
#include <optional>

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

    // open, close, flush and error writes require a live thread pool outside loader lock.
    bool open(const wchar_t* path) noexcept;
    void close() noexcept;
    void set_min_level(LogSeverity severity) noexcept;
    bool flush() noexcept;
    // Filtered records are successful no-ops.
    bool write(LogSeverity severity, const char* format, ...) noexcept;

private:
    static constexpr std::size_t buffer_capacity = 64 * 1024;
    struct Batch {
        Batch() noexcept {}
        std::array<char, buffer_capacity> bytes;
        DWORD size{};
    };

    static void CALLBACK drain(PTP_CALLBACK_INSTANCE, void* context, PTP_TIMER) noexcept;
    void schedule_locked(DWORD delay_ms) noexcept;
    bool enqueue_locked() noexcept;
    void wait_locked(std::uint64_t target) noexcept;
    bool flush_locked() noexcept;
    void close_locked() noexcept;

    std::atomic<LogSeverity> min_level_{LogSeverity::warning};
    SRWLOCK lifecycle_lock_ = SRWLOCK_INIT;
    SRWLOCK lock_ = SRWLOCK_INIT;
    CONDITION_VARIABLE drained_ = CONDITION_VARIABLE_INIT;
    HANDLE file_ = INVALID_HANDLE_VALUE;
    PTP_TIMER timer_{};
    std::array<char, buffer_capacity> buffer_;
    DWORD buffered_bytes_{};
    std::optional<std::deque<Batch>> pending_;
    std::uint64_t submitted_{};
    std::uint64_t completed_{};
    std::uint64_t first_failed_batch_{};
    bool draining_{};
    bool closing_{};
};
}

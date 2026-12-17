#include "sfh/log.h"

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstring>

namespace {
const DWORD process_id = GetCurrentProcessId();
constexpr DWORD partial_batch_delay_ms = 10;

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
    AcquireSRWLockExclusive(&lifecycle_lock_);
    AcquireSRWLockExclusive(&lock_);
    close_locked();
    if (path != nullptr) {
        file_ = CreateFileW(path, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                            OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file_ != INVALID_HANDLE_VALUE) {
            timer_ = CreateThreadpoolTimer(&Logger::drain, this, nullptr);
            if (!timer_) {
                CloseHandle(file_);
                file_ = INVALID_HANDLE_VALUE;
            }
        }
    }
    const bool opened = file_ != INVALID_HANDLE_VALUE;
    ReleaseSRWLockExclusive(&lock_);
    ReleaseSRWLockExclusive(&lifecycle_lock_);
    return opened;
}

void Logger::close() noexcept {
    AcquireSRWLockExclusive(&lifecycle_lock_);
    AcquireSRWLockExclusive(&lock_);
    close_locked();
    ReleaseSRWLockExclusive(&lock_);
    ReleaseSRWLockExclusive(&lifecycle_lock_);
}

void Logger::set_min_level(LogSeverity severity) noexcept {
    min_level_.store(severity, std::memory_order_relaxed);
}

bool Logger::flush() noexcept {
    AcquireSRWLockShared(&lifecycle_lock_);
    AcquireSRWLockExclusive(&lock_);
    const bool written = flush_locked();
    ReleaseSRWLockExclusive(&lock_);
    ReleaseSRWLockShared(&lifecycle_lock_);
    return written;
}

void Logger::schedule_locked(DWORD delay_ms) noexcept {
    if (draining_) return;
    // A negative FILETIME is a relative delay in units of 100 ns.
    ULARGE_INTEGER due{};
    due.QuadPart = static_cast<ULONGLONG>(delay_ms == 0 ? -1LL : -10000LL * delay_ms);
    FILETIME deadline{due.LowPart, due.HighPart};
    SetThreadpoolTimer(timer_, &deadline, 0, 0);
}

void CALLBACK Logger::drain(PTP_CALLBACK_INSTANCE, void* context, PTP_TIMER) noexcept {
    auto& logger = *static_cast<Logger*>(context);
    AcquireSRWLockExclusive(&logger.lock_);
    if (!logger.timer_ || logger.draining_) {
        ReleaseSRWLockExclusive(&logger.lock_);
        return;
    }
    logger.draining_ = true;
    logger.enqueue_locked();
    while (logger.pending_ && !logger.pending_->empty()) {
        const auto& batch = logger.pending_->front();
        const HANDLE file = logger.file_;
        ReleaseSRWLockExclusive(&logger.lock_);
        // Keep the front batch in the deque while producers append behind it.
        const bool written = detail::write_all(file, batch.bytes.data(), batch.size, &WriteFile);
        AcquireSRWLockExclusive(&logger.lock_);
        logger.pending_->pop_front();
        ++logger.completed_;
        if (!written && !logger.first_failed_batch_) logger.first_failed_batch_ = logger.completed_;
        WakeAllConditionVariable(&logger.drained_);
    }
    logger.draining_ = false;
    if (logger.buffered_bytes_ != 0 && !logger.closing_) {
        // Follow up immediately on records that arrived during the write.
        logger.schedule_locked(logger.enqueue_locked() ? 0 : partial_batch_delay_ms);
    }
    ReleaseSRWLockExclusive(&logger.lock_);
}

bool Logger::enqueue_locked() noexcept {
    if (buffered_bytes_ == 0) return true;
    try {
        if (!pending_) pending_.emplace();
        pending_->emplace_back();
    } catch (...) {
        return false;
    }
    auto& batch = pending_->back();
    std::memcpy(batch.bytes.data(), buffer_.data(), buffered_bytes_);
    batch.size = buffered_bytes_;
    buffered_bytes_ = 0;
    ++submitted_;
    return true;
}

void Logger::wait_locked(std::uint64_t target) noexcept {
    if (completed_ < target) schedule_locked(0);
    while (completed_ < target) {
        SleepConditionVariableSRW(&drained_, &lock_, INFINITE, 0);
    }
}

bool Logger::flush_locked() noexcept {
    if (file_ == INVALID_HANDLE_VALUE || !enqueue_locked()) return false;
    const auto target = submitted_;
    wait_locked(target);
    return first_failed_batch_ == 0 || first_failed_batch_ > target;
}

void Logger::close_locked() noexcept {
    if (file_ == INVALID_HANDLE_VALUE) return;
    closing_ = true;
    enqueue_locked();
    wait_locked(submitted_);
    const HANDLE file = file_;
    const PTP_TIMER timer = timer_;
    SetThreadpoolTimer(timer, nullptr, 0, 0);
    timer_ = nullptr;
    file_ = INVALID_HANDLE_VALUE;
    ReleaseSRWLockExclusive(&lock_);
    WaitForThreadpoolTimerCallbacks(timer, TRUE);
    CloseThreadpoolTimer(timer);
    // If batching ran out of memory, close can still write the final buffer in order.
    if (buffered_bytes_ != 0) detail::write_all(file, buffer_.data(), buffered_bytes_, &WriteFile);
    CloseHandle(file);
    AcquireSRWLockExclusive(&lock_);
    buffered_bytes_ = 0;
    pending_.reset();
    submitted_ = completed_ = first_failed_batch_ = 0;
    closing_ = false;
}

bool Logger::write(LogSeverity severity, const char* format, ...) noexcept {
    if (severity < min_level_.load(std::memory_order_relaxed)) return true;

    std::array<char, 2048> record;
    const char* const severity_text = severity_name(severity);
    if (severity_text == nullptr || format == nullptr) return false;

    const int prefix_result = std::snprintf(
        record.data(), record.size(), "[pid=%lu tid=%lu severity=%s] ",
        process_id, GetCurrentThreadId(), severity_text);
    if (prefix_result < 0 || static_cast<std::size_t>(prefix_result) >= record.size() - 1) {
        return false;
    }

    const auto prefix_length = static_cast<std::size_t>(prefix_result);
    const std::size_t message_capacity = record.size() - prefix_length - 1;

    va_list arguments;
    va_start(arguments, format);
    const int message_result = std::vsnprintf(
        record.data() + prefix_length, message_capacity, format, arguments);
    va_end(arguments);
    if (message_result < 0) return false;

    const auto message_length = (std::min)(static_cast<std::size_t>(message_result),
                                            message_capacity - 1);
    const std::size_t content_length = prefix_length + message_length;
    record[content_length] = '\r';
    record[content_length + 1] = '\n';
    const DWORD record_length = static_cast<DWORD>(content_length + 2);

    const bool immediate = severity == LogSeverity::error;
    if (immediate) AcquireSRWLockShared(&lifecycle_lock_);
    AcquireSRWLockExclusive(&lock_);
    bool written = !closing_ && file_ != INVALID_HANDLE_VALUE;
    if (written && record_length > buffer_.size() - buffered_bytes_) {
        written = enqueue_locked();
        if (written && !immediate) schedule_locked(0);
    }
    if (written) {
        const bool was_empty = buffered_bytes_ == 0;
        std::memcpy(buffer_.data() + buffered_bytes_, record.data(), record_length);
        buffered_bytes_ += record_length;
        if (immediate) {
            written = flush_locked();
        } else if (buffered_bytes_ == buffer_.size() && enqueue_locked()) {
            schedule_locked(0);
        } else if (severity == LogSeverity::warning) {
            schedule_locked(0);
        } else if (was_empty && completed_ == submitted_) {
            schedule_locked(partial_batch_delay_ms);
        }
    }
    ReleaseSRWLockExclusive(&lock_);
    if (immediate) ReleaseSRWLockShared(&lifecycle_lock_);
    return written;
}
}

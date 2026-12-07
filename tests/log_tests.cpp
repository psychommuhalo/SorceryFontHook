#include "sfh/log.h"
#include "test_framework.h"

#include <Windows.h>
#include <array>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <latch>
#include <set>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {
struct ScriptedWriteStep {
    BOOL result;
    DWORD bytes_written;
};

struct ScriptedWriteState {
    std::vector<ScriptedWriteStep> steps;
    std::vector<DWORD> requested_sizes;
    std::string written_bytes;
    std::size_t next_step{};
};

ScriptedWriteState* active_write_state{};

BOOL WINAPI scripted_write(HANDLE, const void* bytes, DWORD byte_count, DWORD* bytes_written,
                           OVERLAPPED*) {
    SFH_REQUIRE(active_write_state != nullptr);
    SFH_REQUIRE(active_write_state->next_step < active_write_state->steps.size());
    const auto step = active_write_state->steps[active_write_state->next_step++];
    SFH_REQUIRE(step.bytes_written <= byte_count);
    active_write_state->requested_sizes.push_back(byte_count);
    *bytes_written = step.bytes_written;
    if (step.result != FALSE) {
        active_write_state->written_bytes.append(static_cast<const char*>(bytes), step.bytes_written);
    }
    return step.result;
}

bool run_scripted_write(std::string_view bytes, ScriptedWriteState& state) {
    active_write_state = &state;
    const bool result = sfh::detail::write_all(
        GetCurrentProcess(), bytes.data(), static_cast<DWORD>(bytes.size()), &scripted_write);
    active_write_state = nullptr;
    return result;
}

class TempDirectory {
public:
    TempDirectory() {
        std::array<wchar_t, MAX_PATH> temp_path{};
        std::array<wchar_t, MAX_PATH> temp_name{};
        SFH_REQUIRE(GetTempPathW(static_cast<DWORD>(temp_path.size()), temp_path.data()) != 0);
        SFH_REQUIRE(GetTempFileNameW(temp_path.data(), L"sfh", 0, temp_name.data()) != 0);
        std::error_code error;
        SFH_REQUIRE(std::filesystem::remove(temp_name.data(), error));
        SFH_REQUIRE(!error);
        SFH_REQUIRE(std::filesystem::create_directory(temp_name.data(), error));
        SFH_REQUIRE(!error);
        path_ = temp_name.data();
    }

    ~TempDirectory() {
        std::error_code error;
        std::filesystem::remove_all(path_, error);
    }

    const std::filesystem::path& path() const noexcept { return path_; }

private:
    std::filesystem::path path_;
};

void write_file(const std::filesystem::path& path, std::string_view contents) {
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    SFH_REQUIRE(output.good());
    output.write(contents.data(), static_cast<std::streamsize>(contents.size()));
    SFH_REQUIRE(output.good());
}

std::string read_file(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary);
    SFH_REQUIRE(input.good());
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}

std::vector<std::string> split_records(std::string_view contents) {
    std::vector<std::string> records;
    std::size_t start = 0;
    while (start < contents.size()) {
        const auto end = contents.find("\r\n", start);
        SFH_REQUIRE(end != std::string_view::npos);
        records.emplace_back(contents.substr(start, end - start));
        start = end + 2;
    }
    return records;
}

bool wait_for_background_write(const std::filesystem::path& path) {
    const auto started = GetTickCount64();
    while (GetTickCount64() - started < 5000) {
        if (std::filesystem::file_size(path) != 0) return true;
        Sleep(10);
    }
    return false;
}
}

SFH_TEST(logger_write_all_retries_short_writes_until_complete) {
    ScriptedWriteState state{{{TRUE, 2}, {TRUE, 3}, {TRUE, 1}}};

    SFH_REQUIRE(run_scripted_write("abcdef", state));
    SFH_REQUIRE(state.requested_sizes == std::vector<DWORD>({6, 4, 1}));
    SFH_REQUIRE(state.written_bytes == "abcdef");
    SFH_REQUIRE(state.next_step == state.steps.size());
}

SFH_TEST(logger_write_all_stops_on_zero_progress) {
    ScriptedWriteState state{{{TRUE, 0}, {TRUE, 6}}};

    SFH_REQUIRE(!run_scripted_write("abcdef", state));
    SFH_REQUIRE(state.requested_sizes == std::vector<DWORD>({6}));
    SFH_REQUIRE(state.written_bytes.empty());
    SFH_REQUIRE(state.next_step == 1);
}

SFH_TEST(logger_write_all_stops_on_later_failure) {
    ScriptedWriteState state{{{TRUE, 2}, {FALSE, 0}, {TRUE, 4}}};

    SFH_REQUIRE(!run_scripted_write("abcdef", state));
    SFH_REQUIRE(state.requested_sizes == std::vector<DWORD>({6, 4}));
    SFH_REQUIRE(state.written_bytes == "ab");
    SFH_REQUIRE(state.next_step == 2);
}

SFH_TEST(logger_appends_prefixed_crlf_record_and_closes_with_scope) {
    TempDirectory temp;
    const auto path = temp.path() / L"append.log";
    write_file(path, "existing\r\n");

    const auto process_id = GetCurrentProcessId();
    const auto thread_id = GetCurrentThreadId();
    {
        sfh::Logger logger;
        SFH_REQUIRE(logger.open(path.c_str()));
        SFH_REQUIRE(logger.write(sfh::LogSeverity::warning, "message %u", 17U));
    }

    const auto expected = std::string("existing\r\n[pid=") + std::to_string(process_id) +
        " tid=" + std::to_string(thread_id) + " severity=WARN] message 17\r\n";
    SFH_REQUIRE(read_file(path) == expected);

    const HANDLE exclusive = CreateFileW(path.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING,
                                         FILE_ATTRIBUTE_NORMAL, nullptr);
    SFH_REQUIRE(exclusive != INVALID_HANDLE_VALUE);
    SFH_REQUIRE(CloseHandle(exclusive) != 0);
}

SFH_TEST(logger_truncates_oversized_record_within_buffer_and_keeps_crlf) {
    TempDirectory temp;
    const auto path = temp.path() / L"truncate.log";
    const std::string message(4096, 'x');

    sfh::Logger logger;
    SFH_REQUIRE(logger.open(path.c_str()));
    SFH_REQUIRE(logger.write(sfh::LogSeverity::error, "%s", message.c_str()));
    logger.close();

    const auto contents = read_file(path);
    SFH_REQUIRE(contents.size() <= 2048);
    SFH_REQUIRE(contents.size() > 2);
    SFH_REQUIRE(contents.ends_with("\r\n"));
    SFH_REQUIRE(contents.find("severity=ERROR") != std::string::npos);
}

SFH_TEST(logger_serializes_concurrent_writers_as_complete_records) {
    TempDirectory temp;
    const auto path = temp.path() / L"concurrent.log";
    constexpr unsigned thread_count = 8;
    constexpr unsigned records_per_thread = 180;

    sfh::Logger logger;
    logger.set_min_level(sfh::LogSeverity::debug);
    SFH_REQUIRE(logger.open(path.c_str()));
    std::latch start_line(thread_count + 1);
    std::vector<std::thread> threads;
    for (unsigned thread = 0; thread < thread_count; ++thread) {
        threads.emplace_back([&logger, &start_line, thread] {
            start_line.arrive_and_wait();
            for (unsigned record = 0; record < records_per_thread; ++record) {
                SFH_REQUIRE(logger.write(sfh::LogSeverity::debug, "worker=%u record=%u", thread, record));
            }
        });
    }
    start_line.arrive_and_wait();
    for (auto& thread : threads) thread.join();
    SFH_REQUIRE(wait_for_background_write(path));
    logger.close();

    const auto records = split_records(read_file(path));
    SFH_REQUIRE(records.size() == thread_count * records_per_thread);
    std::set<std::string> actual_messages;
    for (const auto& record : records) {
        SFH_REQUIRE(record.starts_with("[pid="));
        SFH_REQUIRE(record.find(" tid=") != std::string::npos);
        const auto prefix_end = record.find(" severity=DEBUG] ");
        SFH_REQUIRE(prefix_end != std::string::npos);
        actual_messages.insert(record.substr(prefix_end + std::string_view(" severity=DEBUG] ").size()));
    }
    SFH_REQUIRE(actual_messages.size() == records.size());
    for (unsigned thread = 0; thread < thread_count; ++thread) {
        for (unsigned record = 0; record < records_per_thread; ++record) {
            SFH_REQUIRE(actual_messages.contains("worker=" + std::to_string(thread) +
                                                 " record=" + std::to_string(record)));
        }
    }
}

SFH_TEST(logger_closed_and_invalid_paths_fail_without_partial_records) {
    TempDirectory temp;
    const auto path = temp.path() / L"closed.log";
    write_file(path, "preserved");

    sfh::Logger logger;
    SFH_REQUIRE(!logger.write(sfh::LogSeverity::warning, "closed"));
    SFH_REQUIRE(logger.open(path.c_str()));
    logger.close();
    SFH_REQUIRE(!logger.write(sfh::LogSeverity::warning, "after close"));
    SFH_REQUIRE(read_file(path) == "preserved");

    const auto invalid_path = temp.path() / L"missing" / L"invalid.log";
    SFH_REQUIRE(!logger.open(invalid_path.c_str()));
    SFH_REQUIRE(!logger.write(sfh::LogSeverity::warning, "invalid"));
    SFH_REQUIRE(!std::filesystem::exists(invalid_path));
}

SFH_TEST(logger_filters_info_by_default_and_drains_on_flush_or_error) {
    TempDirectory temp;
    const auto path = temp.path() / L"buffered.log";
    sfh::Logger logger;
    SFH_REQUIRE(logger.open(path.c_str()));
    SFH_REQUIRE(logger.write(sfh::LogSeverity::info, "filtered"));
    SFH_REQUIRE(logger.write(sfh::LogSeverity::warning, "buffered warning"));
    SFH_REQUIRE(logger.flush());
    const auto warnings = split_records(read_file(path));
    SFH_REQUIRE(warnings.size() == 1);
    SFH_REQUIRE(warnings.front().ends_with("severity=WARN] buffered warning"));

    logger.set_min_level(sfh::LogSeverity::info);
    SFH_REQUIRE(logger.write(sfh::LogSeverity::info, "enabled info"));
    SFH_REQUIRE(logger.write(sfh::LogSeverity::error, "immediate error"));
    const auto records = split_records(read_file(path));
    SFH_REQUIRE(records.size() == 3);
    SFH_REQUIRE(records[1].ends_with("severity=INFO] enabled info"));
    SFH_REQUIRE(records[2].ends_with("severity=ERROR] immediate error"));
}

SFH_TEST(logger_drains_partial_batch_and_preserves_order_across_reopen) {
    TempDirectory temp;
    const auto first_path = temp.path() / L"first.log";
    const auto next_path = temp.path() / L"next.log";
    const std::string message(1800, 'x');
    sfh::Logger logger;
    SFH_REQUIRE(logger.open(first_path.c_str()));
    SFH_REQUIRE(logger.write(sfh::LogSeverity::warning, "idle warning"));
    SFH_REQUIRE(wait_for_background_write(first_path));

    constexpr unsigned count = 100;
    for (unsigned index = 0; index < count; ++index) {
        SFH_REQUIRE(logger.write(sfh::LogSeverity::warning, "%s %u", message.c_str(), index));
    }
    SFH_REQUIRE(logger.write(sfh::LogSeverity::error, "after all warnings"));
    const auto records = split_records(read_file(first_path));
    SFH_REQUIRE(records.size() == count + 2);
    SFH_REQUIRE(records.front().ends_with("severity=WARN] idle warning"));
    for (unsigned index = 0; index < count; ++index) {
        SFH_REQUIRE(records[index + 1].ends_with(message + " " + std::to_string(index)));
    }
    SFH_REQUIRE(records.back().ends_with("severity=ERROR] after all warnings"));

    SFH_REQUIRE(logger.write(sfh::LogSeverity::warning, "before reopen"));
    SFH_REQUIRE(logger.open(next_path.c_str()));
    const auto first_records = split_records(read_file(first_path));
    SFH_REQUIRE(first_records.size() == count + 3);
    SFH_REQUIRE(first_records.back().ends_with("severity=WARN] before reopen"));

    SFH_REQUIRE(logger.write(sfh::LogSeverity::warning, "before close"));
    logger.close();
    const auto next_records = split_records(read_file(next_path));
    SFH_REQUIRE(next_records.size() == 1);
    SFH_REQUIRE(next_records.front().ends_with("severity=WARN] before close"));
}

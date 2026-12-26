#pragma once

#include <windows.h>
#include <objbase.h>
#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>
#include <utility>

namespace sfh::launcher {

// Tasks return a continuation so only the window thread updates views and controls.
class UiTaskQueue {
    using Completion = std::function<void()>;
    using Task = std::function<Completion()>;
    std::mutex mutex_;
    std::condition_variable wake_;
    std::deque<Task> pending_;
    std::deque<Completion> ready_;
    bool stopping_{};
    std::thread worker_;

    void Run(HWND window) {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
        const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        std::unique_lock lock(mutex_);
        for (;;) {
            wake_.wait(lock, [this] { return stopping_ || !pending_.empty(); });
            if (stopping_) break;
            auto task = std::move(pending_.front());
            pending_.pop_front();
            lock.unlock();
            auto complete = task();
            lock.lock();
            if (stopping_) break;
            ready_.push_back(std::move(complete));
            PostMessageW(window, message, 0, 0);
        }
        lock.unlock();
        if (SUCCEEDED(com)) CoUninitialize();
    }

public:
    static constexpr UINT message = WM_APP + 1;

    void Submit(HWND window, Task task) {
        std::lock_guard lock(mutex_);
        if (stopping_) return;
        if (!worker_.joinable()) worker_ = std::thread([this, window] { Run(window); });
        pending_.push_back(std::move(task));
        wake_.notify_one();
    }

    void Dispatch() {
        Completion complete;
        {
            std::lock_guard lock(mutex_);
            if (ready_.empty()) return;
            complete = std::move(ready_.front());
            ready_.pop_front();
        }
        complete();
    }

    void Stop() {
        {
            std::lock_guard lock(mutex_);
            stopping_ = true;
            pending_.clear();
            ready_.clear();
        }
        wake_.notify_one();
        if (worker_.joinable()) worker_.join();
    }

    ~UiTaskQueue() { Stop(); }
};

}  // namespace sfh::launcher

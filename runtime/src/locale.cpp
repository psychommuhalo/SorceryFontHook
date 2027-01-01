#include "sfh/locale.h"

#include "sfh/log.h"

#include <algorithm>
#include <bit>

namespace sfh {
namespace {
constinit thread_local std::optional<LocaleMode> thread_mode;
}

LocaleState::ScopedThreadMode::ScopedThreadMode(LocaleMode mode) noexcept
    : previous_(thread_mode) {
    thread_mode = mode;
}

LocaleState::ScopedThreadMode::~ScopedThreadMode() noexcept {
    thread_mode = previous_;
}

const char* locale_mode_name(LocaleMode mode) noexcept {
    return mode == LocaleMode::en ? "en" : "zh";
}

LocaleState::LocaleState(LocaleConfig config, Logger* logger) noexcept
    : mode_(static_cast<std::uint8_t>(config.initial_mode)),
      toggle_virtual_key_(config.toggle_virtual_key), toggle_enabled_(config.toggle_enabled),
      logger_(logger) {}

LocaleMode LocaleState::mode() const noexcept {
    if (thread_mode) return *thread_mode;
    return static_cast<LocaleMode>(mode_.load(std::memory_order_acquire));
}

void LocaleState::set_mode(LocaleMode mode) noexcept {
    const auto value = static_cast<std::uint8_t>(mode);
    const auto previous = mode_.exchange(value, std::memory_order_acq_rel);
    if (previous == value) return;
    generation_.fetch_add(1, std::memory_order_release);
    if (logger_) logger_->write(LogSeverity::info, "locale mode=%s", locale_mode_name(mode));
}

void LocaleState::toggle() noexcept {
    const auto previous = mode_.fetch_xor(1u, std::memory_order_acq_rel);
    generation_.fetch_add(1, std::memory_order_release);
    const auto next = static_cast<LocaleMode>(previous ^ 1u);
    if (logger_) logger_->write(LogSeverity::info, "locale toggled mode=%s", locale_mode_name(next));
}

bool LocaleState::register_refresh_listener(void* context, Refresh callback, RefreshPhase phase) const noexcept {
    std::lock_guard lock{refresh_lock_};
    if (!callback || listener_count_ == listeners_.size()) return false;
    const auto end = listeners_.begin() + listener_count_;
    const auto slot = std::ranges::upper_bound(listeners_.begin(), end, phase, {}, &Listener::phase);
    std::move_backward(slot, end, end + 1);
    *slot = {context, callback, phase};
    ++listener_count_;
    return true;
}

void LocaleState::unregister_refresh_listener(void* context) const noexcept {
    std::lock_guard lock{refresh_lock_};
    const auto begin = listeners_.begin();
    const auto tail = std::ranges::remove(begin, begin + listener_count_, context, &Listener::context);
    listener_count_ = tail.begin() - begin;
}

void LocaleState::poll_refresh_on_main_thread() const noexcept {
    // Leave pending global changes for the next poll outside a shadow evaluation.
    if (thread_mode) return;
    if (dispatched_.load(std::memory_order_relaxed) == generation()) return;
    std::lock_guard lock{refresh_lock_};
    const auto current = generation_.load(std::memory_order_acquire);
    if (dispatched_.exchange(current, std::memory_order_relaxed) == current) return;
    const auto language = mode();
    for (std::size_t i = 0; i < listener_count_; ++i) {
        const auto& listener = listeners_[i];
        listener.callback(listener.context, language);
    }
}

bool LocaleDeallocHook::stage(const RuntimeApi& api, HookTransaction& transaction,
                              ObjcClass cls, Imp replacement) noexcept {
    if (!cls || !replacement || !api.class_getSuperclass || !api.sel_registerName ||
        !api.class_getInstanceMethod || !api.method_getTypeEncoding ||
        !api.method_getImplementation) return false;
    const auto sel = api.sel_registerName("dealloc");
    auto method = api.class_getInstanceMethod(cls, sel);
    if (!method || !encoding_equals(api.method_getTypeEncoding(method), "v8@0:4")) return false;
    const auto parent = api.class_getSuperclass(cls);
    if (parent && method == api.class_getInstanceMethod(parent, sel)) {
        const auto parent_imp = api.method_getImplementation(method);
        if (!parent_imp || !api.class_addMethod || !api.objc_msg_lookup_super) return false;
        parent_.store(parent, std::memory_order_release);
        lookup_super_.store(api.objc_msg_lookup_super, std::memory_order_release);
        // GNUstep libobjc2 skips creating a subclass dtable slot when class_addMethod
        // installs the same IMP already cached from the superclass. Install replacement
        // directly (distinct from parent_imp) and record parent_imp for rollback.
        if (api.class_addMethod(cls, sel, replacement, "v8@0:4")) {
            const auto local = api.class_getInstanceMethod(cls, sel);
            if (!local || local == method) return false;
            inherited_ = local;
            inherited_class_ = cls;
            return transaction.record_added(local, "v8@0:4", parent_imp, original_);
        }
        if (inherited_ && inherited_class_ == cls) {
            return transaction.stage(inherited_, "v8@0:4", replacement, original_) != nullptr;
        }
        return false;
    }
    parent_.store(nullptr, std::memory_order_release);
    lookup_super_.store(nullptr, std::memory_order_release);
    return transaction.stage(method, "v8@0:4", replacement, original_) != nullptr;
}

void LocaleDeallocHook::forward(ObjcId self, Selector command) noexcept {
    const auto parent = parent_.load(std::memory_order_acquire);
    const auto lookup_super = lookup_super_.load(std::memory_order_acquire);
    ObjcSuper super{self, parent};
    const auto imp = (parent && lookup_super) ? lookup_super(&super, command) : original_.wait();
    if (!imp) return;
    std::bit_cast<void (*)(ObjcId, Selector)>(imp)(self, command);
}

SharedDeallocHub::~SharedDeallocHub() noexcept {
    std::lock_guard lock{mutex_};
    if (active_ == this) active_ = nullptr;
}

bool SharedDeallocHub::stage_label(const RuntimeApi& api, HookTransaction& transaction, Callback callback) noexcept {
    std::lock_guard lock{mutex_};
    if (!callback || !api.objc_getClass || (active_ && active_ != this)) return false;
    if (!active_) {
        if (!hook_.stage(api, transaction, api.objc_getClass("AP_Label"), std::bit_cast<Imp>(&dealloc))) return false;
        active_ = this;
    }
    const auto slot = std::ranges::find(callbacks_, nullptr);
    if (slot == callbacks_.end()) return false;
    *slot = callback;
    return true;
}

void SharedDeallocHub::remove_label(Callback callback) noexcept {
    std::lock_guard lock{mutex_};
    std::ranges::fill(std::ranges::remove(callbacks_, callback), nullptr);
}

void SharedDeallocHub::dealloc(ObjcId self, Selector command) noexcept {
    std::unique_lock lock{mutex_};
    const auto callbacks = active_ ? active_->callbacks_ : decltype(callbacks_){};
    lock.unlock();
    for (auto callback : callbacks) {
        if (callback) callback(self);
    }
    hook_.forward(self, command);
}

std::uint8_t LocaleState::toggle_virtual_key() const noexcept {
    return toggle_virtual_key_;
}

bool LocaleState::toggle_enabled() const noexcept {
    return toggle_enabled_;
}

LocaleTogglePoller::~LocaleTogglePoller() noexcept {
    stop();
}

bool LocaleTogglePoller::start(LocaleState& state, DWORD process_id) noexcept {
    if (thread_ || stop_event_ || !process_id || !state.toggle_enabled() || !state.toggle_virtual_key())
        return false;

    const HANDLE stop_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!stop_event) return false;

    state_ = &state;
    process_id_ = process_id;
    stop_event_ = stop_event;
    thread_ = CreateThread(nullptr, 0, &thread_entry, this, 0, nullptr);
    if (!thread_) {
        CloseHandle(stop_event_);
        stop_event_ = nullptr;
        state_ = nullptr;
        process_id_ = 0;
        return false;
    }
    return true;
}

void LocaleTogglePoller::stop() noexcept {
    if (stop_event_) SetEvent(stop_event_);
    if (thread_) {
        WaitForSingleObject(thread_, INFINITE);
        CloseHandle(thread_);
        thread_ = nullptr;
    }
    if (stop_event_) {
        CloseHandle(stop_event_);
        stop_event_ = nullptr;
    }
    state_ = nullptr;
    process_id_ = 0;
}

DWORD WINAPI LocaleTogglePoller::thread_entry(void* value) noexcept {
    auto* self = static_cast<LocaleTogglePoller*>(value);
    if (!self || !self->state_ || !self->stop_event_) return 0;

    // Resolve the user32 functions at runtime to preserve the hook's import table.
    using GetAsyncKeyStateFn = SHORT(WINAPI*)(int);
    using GetForegroundWindowFn = HWND(WINAPI*)();
    using GetWindowThreadProcessIdFn = DWORD(WINAPI*)(HWND, LPDWORD);
    HMODULE user32 = GetModuleHandleW(L"user32.dll");
    bool loaded_user32 = false;
    if (!user32) {
        user32 = LoadLibraryW(L"user32.dll");
        loaded_user32 = user32 != nullptr;
    }
    const auto get_async_key_state = user32
        ? std::bit_cast<GetAsyncKeyStateFn>(GetProcAddress(user32, "GetAsyncKeyState"))
        : nullptr;
    const auto get_foreground_window = user32
        ? std::bit_cast<GetForegroundWindowFn>(GetProcAddress(user32, "GetForegroundWindow"))
        : nullptr;
    const auto get_window_thread_process_id = user32
        ? std::bit_cast<GetWindowThreadProcessIdFn>(GetProcAddress(user32, "GetWindowThreadProcessId"))
        : nullptr;

    const HANDLE process_handle = OpenProcess(SYNCHRONIZE, FALSE, self->process_id_);

    if (get_async_key_state && get_foreground_window && get_window_thread_process_id) {
        const auto virtual_key = self->state_->toggle_virtual_key();
        bool was_pressed = (get_async_key_state(virtual_key) & 0x8000) != 0;
        const HANDLE wait_handles[] = {self->stop_event_, process_handle};
        const DWORD wait_count = process_handle ? 2u : 1u;
        for (;;) {
            const bool pressed = (get_async_key_state(virtual_key) & 0x8000) != 0;
            if (pressed && !was_pressed) {
                DWORD foreground_pid{};
                const auto foreground = get_foreground_window();
                if (foreground && get_window_thread_process_id(foreground, &foreground_pid) &&
                    foreground_pid == self->process_id_) {
                    self->state_->toggle();
                }
            }
            was_pressed = pressed;

            const DWORD result = WaitForMultipleObjects(wait_count, wait_handles, FALSE, 50);
            if (result == WAIT_OBJECT_0 ||
                (process_handle && result == WAIT_OBJECT_0 + 1)) {
                break;
            }
        }
    } else {
        // Still honour shutdown when user32 is unavailable (for example in a
        // non-interactive test host).
        WaitForSingleObject(self->stop_event_, INFINITE);
    }

    if (process_handle) CloseHandle(process_handle);
    if (loaded_user32) FreeLibrary(user32);
    return 0;
}

}

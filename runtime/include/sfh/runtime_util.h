#pragma once

#include <Windows.h>
#include <bit>

namespace sfh::detail {
inline void enable_dpi_awareness() noexcept {
    const auto user32 = GetModuleHandleW(L"user32.dll");
    if (!user32) return;

    using SetContext = BOOL (WINAPI*)(DPI_AWARENESS_CONTEXT);
    const auto set_context = std::bit_cast<SetContext>(GetProcAddress(user32, "SetProcessDpiAwarenessContext"));
    if (set_context) {
        const DPI_AWARENESS_CONTEXT contexts[] = {
            DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2,
            DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE,
            DPI_AWARENESS_CONTEXT_SYSTEM_AWARE,
        };
        for (const auto context : contexts) {
            if (set_context(context) || GetLastError() == ERROR_ACCESS_DENIED) return;
        }
        return;
    }
    using SetAware = BOOL (WINAPI*)();
    const auto set_aware = std::bit_cast<SetAware>(GetProcAddress(user32, "SetProcessDPIAware"));
    if (set_aware) set_aware();
}
}

#ifndef SFH_DPI_CONFIG_ONLY
#include "sfh/hook_slot.h"
#include <algorithm>
#include <filesystem>
#include <string_view>

namespace sfh::shader_encoding {
inline constexpr float kPixelPlaneStart = 1.0f;
inline constexpr float kBlankPlane = 2.0f;
inline constexpr float kPixelPlaneEnd = kBlankPlane - 4.0f / 2048.0f;
inline constexpr float kMsdfPlaneStart = 4.0f;
inline constexpr float kLcdAlphaOffset = 2.0f;
inline constexpr float kGrayAlphaOffset = 4.0f;
}

namespace sfh::detail {
inline bool running_under_wine() noexcept {
    static const bool detected = [] {
        const auto ntdll = GetModuleHandleW(L"ntdll.dll");
        return ntdll && GetProcAddress(ntdll, "wine_get_version");
    }();
    return detected;
}

inline bool wine_symlink_on_path(const std::filesystem::path& path) noexcept {
    if (!running_under_wine()) return false;
    try {
        auto current = path.root_path();
        for (const auto& component : path.relative_path()) {
            current /= component;
            const auto attributes = GetFileAttributesW(current.c_str());
            if (attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_REPARSE_POINT))
                return true;
        }
    } catch (...) {
    }
    return false;
}

inline bool is_allowed_resolved_path(const std::filesystem::path& root,
                                     const std::filesystem::path& requested,
                                     const std::filesystem::path& resolved) {
    const auto contained = [&](const std::filesystem::path& candidate) {
        return std::mismatch(root.begin(), root.end(), candidate.begin(), candidate.end()).first == root.end();
    };
    return contained(requested.lexically_normal()) && (contained(resolved) || wine_symlink_on_path(requested));
}

// An empty encoding selects direct IMP dispatch for methods already known to the hook.
template<class Ret = ObjcId, class... Args>
Ret objc_send(const RuntimeApi& api, ObjcId receiver, const char* name,
              std::string_view encoding = {}, Args... args) {
    const auto selector = receiver && api.sel_registerName ? api.sel_registerName(name) : nullptr;
    const auto cls = selector ? api.object_getClass(receiver) : nullptr;
    const auto method = cls ? api.class_getInstanceMethod(cls, selector) : nullptr;
    if (!method) return Ret();
    if (!encoding.empty() && !encoding_equals(api.method_getTypeEncoding(method), encoding)) return Ret();
    const auto imp = encoding.empty() ? api.method_getImplementation(method) : api.objc_msg_lookup(receiver, selector);
    if (!imp) return Ret();
    using Function = Ret (*)(ObjcId, Selector, Args...);
    return typed_imp<Function>(imp)(receiver, selector, args...);
}

inline ObjcIvar objc_ivar(const RuntimeApi& api, ObjcClass cls, const char* name) noexcept {
    const auto ivar = RuntimeBridge(api).validated_ivar(cls, name);
    const auto type = ivar && api.ivar_getTypeEncoding ? api.ivar_getTypeEncoding(ivar) : nullptr;
    return type && *type == '@' ? ivar : nullptr;
}

template<class T = ObjcId>
T objc_ivar(const RuntimeApi& api, ObjcId object, ObjcIvar field) noexcept {
    return object && field ? reinterpret_cast<T>(api.object_getIvar(object, field)) : nullptr;
}
}
#endif

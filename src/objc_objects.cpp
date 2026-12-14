#include "sfh/objc_objects.h"

#include <bit>
#include <limits>

namespace sfh {
namespace {

template <typename Function>
Function typed_imp(Imp implementation) noexcept {
    static_assert(sizeof(Function) == sizeof(Imp));
    return std::bit_cast<Function>(implementation);
}

using ObjectFn = ObjcId (*)(ObjcId, Selector);
using StringFn = ObjcId (*)(ObjcId, Selector, const char*);
using DataFn = ObjcId (*)(ObjcId, Selector, const void*, uint32_t);
using FontDataFn = ObjcId (*)(ObjcId, Selector, ObjcId, ObjcId);
using FontRunFn = ObjcId (*)(ObjcId, Selector, ObjcId, float, float, const char*, uint32_t);
using ReleaseFn = void (*)(ObjcId, Selector);
using Utf8Fn = const char* (*)(ObjcId, Selector);
using SetStringFn = void (*)(ObjcId, Selector, ObjcId);
using StringLengthFn = uint32_t (*)(ObjcId, Selector);
struct ObjcRange {
    uint32_t location;
    uint32_t length;
};
using ReplaceCharactersFn = void (*)(ObjcId, Selector, ObjcRange, ObjcId);

}

Imp ObjcObjects::validated_imp(ObjcId receiver, Method slot, Selector& selector) const noexcept {
    if (!receiver || !api_.sel_registerName ||
        !api_.object_getClass || !api_.class_getInstanceMethod ||
        !api_.method_getTypeEncoding || !api_.objc_msg_lookup) {
        return nullptr;
    }
    try {
        static constexpr std::pair<const char*, std::string_view> specs[] = {
            {"stringWithUTF8String:", "@12@0:4r*8"},
            {"dataWithBytes:length:", "@16@0:4r^v8I12"},
            {"alloc", "@8@0:4"},
            {"initWithName:data:", "@16@0:4@8@12"},
            {"initWithData:pointSize:kerning:glyphs:length:", "@28@0:4@8f12f16*20I24"},
            {"autorelease", "@8@0:4"}, {"release", "Vv8@0:4"}, {"retain", "@8@0:4"},
            {"UTF8String", "r*8@0:4"}, {"setString:", "v12@0:4@8"},
            {"string", "@8@0:4"}, {"length", "I8@0:4"}, {"mutableCopy", "@8@0:4"},
            {"replaceCharactersInRange:withString:", "v20@0:4{_NSRange=II}8@16"},
        };
        static_assert(std::size(specs) == static_cast<std::size_t>(Method::count));
        const auto index = static_cast<std::size_t>(slot);
        if (lookup_ == Lookup::dynamic) {
            selector = api_.sel_registerName(specs[index].first);
            const auto cls = selector ? api_.object_getClass(receiver) : nullptr;
            const auto method = cls ? api_.class_getInstanceMethod(cls, selector) : nullptr;
            return method && encoding_equals(api_.method_getTypeEncoding(method), specs[index].second)
                ? api_.objc_msg_lookup(receiver, selector) : nullptr;
        }
        auto& cache = methods_[index];
        selector = cache.selector.load(std::memory_order_relaxed);
        if (!selector) {
            selector = api_.sel_registerName(specs[index].first);
            if (!selector) return nullptr;
            cache.selector.store(selector, std::memory_order_relaxed);
        }
        const auto cls = api_.object_getClass(receiver);
        if (!cls) return nullptr;
        const auto reserved = reinterpret_cast<ObjcClass>(&cache);
        const auto start = (reinterpret_cast<std::uintptr_t>(cls) >> 3) % cache.slots.size();
        Cache::Slot* vacant = nullptr;
        for (std::size_t offset = 0; offset < cache.slots.size(); ++offset) {
            auto& entry = cache.slots[(start + offset) % cache.slots.size()];
            const auto owner = entry.owner.load(std::memory_order_acquire);
            if (owner == cls) return entry.implementation;
            if (!owner) {
                vacant = &entry;
                break;
            }
        }
        const auto method = api_.class_getInstanceMethod(cls, selector);
        if (!method || !encoding_equals(api_.method_getTypeEncoding(method), specs[index].second))
            return nullptr;
        const auto implementation = api_.objc_msg_lookup(receiver, selector);
        if (implementation && vacant) {
            ObjcClass empty{};
            if (vacant->owner.compare_exchange_strong(empty, reserved, std::memory_order_relaxed)) {
                vacant->implementation = implementation;
                vacant->owner.store(cls, std::memory_order_release);
            }
        }
        return implementation;
    } catch (...) {
        return nullptr;
    }
}

ObjcId ObjcObjects::class_receiver(const char* name, std::atomic<ObjcId>& cached) const {
    if (lookup_ == Lookup::dynamic)
        return api_.objc_getClass ? reinterpret_cast<ObjcId>(api_.objc_getClass(name)) : nullptr;
    auto receiver = cached.load(std::memory_order_relaxed);
    if (!receiver && api_.objc_getClass) {
        receiver = reinterpret_cast<ObjcId>(api_.objc_getClass(name));
        if (receiver) cached.store(receiver, std::memory_order_relaxed);
    }
    return receiver;
}

ObjcId ObjcObjects::string_with_utf8(const char* value) const noexcept {
    if (!value || !api_.objc_getClass || !api_.sel_registerName) return nullptr;
    try {
        const auto receiver = class_receiver("NSString", string_class_);
        Selector selector{};
        const auto implementation = validated_imp(receiver, Method::string, selector);
        return implementation ? typed_imp<StringFn>(implementation)(receiver, selector, value)
                              : nullptr;
    } catch (...) {
        return nullptr;
    }
}

ObjcId ObjcObjects::data_with_bytes(std::span<const std::byte> bytes) const noexcept {
    if (bytes.size() > (std::numeric_limits<uint32_t>::max)() || !api_.objc_getClass ||
        !api_.sel_registerName) {
        return nullptr;
    }
    try {
        const auto receiver = class_receiver("NSData", data_class_);
        Selector selector{};
        const auto implementation = validated_imp(receiver, Method::data, selector);
        return implementation
            ? typed_imp<DataFn>(implementation)(receiver, selector, bytes.data(),
                                                static_cast<uint32_t>(bytes.size()))
            : nullptr;
    } catch (...) {
        return nullptr;
    }
}

ObjcId ObjcObjects::alloc(ObjcClass cls) const noexcept {
    if (!cls || !api_.sel_registerName) return nullptr;
    try {
        const auto receiver = reinterpret_cast<ObjcId>(cls);
        Selector selector{};
        const auto implementation = validated_imp(receiver, Method::alloc, selector);
        return implementation ? typed_imp<ObjectFn>(implementation)(receiver, selector) : nullptr;
    } catch (...) {
        return nullptr;
    }
}

ObjcId ObjcObjects::init_font_data(ObjcId object, ObjcId name, ObjcId data) const noexcept {
    if (!object || !name || !data || !api_.sel_registerName) return nullptr;
    try {
        Selector selector{};
        const auto implementation = validated_imp(object, Method::font_data, selector);
        return implementation
            ? typed_imp<FontDataFn>(implementation)(object, selector, name, data)
            : nullptr;
    } catch (...) {
        return nullptr;
    }
}

ObjcId ObjcObjects::init_font_run(ObjcId object, ObjcId data, float point_size, float kerning,
                                  std::span<const uint8_t> glyphs) const noexcept {
    if (!object || !data || glyphs.size() > (std::numeric_limits<uint32_t>::max)() ||
        !api_.sel_registerName) {
        return nullptr;
    }
    try {
        Selector selector{};
        const auto implementation = validated_imp(object, Method::font_run, selector);
        return implementation
            ? typed_imp<FontRunFn>(implementation)(object, selector, data, point_size, kerning,
                                                   reinterpret_cast<const char*>(glyphs.data()),
                                                   static_cast<uint32_t>(glyphs.size()))
            : nullptr;
    } catch (...) {
        return nullptr;
    }
}

ObjcId ObjcObjects::autorelease(ObjcId object) const noexcept {
    if (!object || !api_.sel_registerName) return nullptr;
    try {
        Selector selector{};
        const auto implementation = validated_imp(object, Method::autorelease, selector);
        return implementation ? typed_imp<ObjectFn>(implementation)(object, selector) : nullptr;
    } catch (...) {
        return nullptr;
    }
}

bool ObjcObjects::release(ObjcId object) const noexcept {
    if (!object || !api_.sel_registerName) return false;
    try {
        Selector selector{};
        const auto implementation = validated_imp(object, Method::release, selector);
        if (!implementation) return false;
        typed_imp<ReleaseFn>(implementation)(object, selector);
        return true;
    } catch (...) {
        return false;
    }
}

ObjcId ObjcObjects::retain(ObjcId object) const noexcept {
    try {
        Selector selector{};
        const auto implementation = validated_imp(object, Method::retain, selector);
        return implementation ? typed_imp<ObjectFn>(implementation)(object, selector) : nullptr;
    } catch (...) {
        return nullptr;
    }
}

const char* ObjcObjects::utf8_string(ObjcId string) const noexcept {
    if (!string || !api_.sel_registerName) return nullptr;
    try {
        Selector selector{};
        const auto implementation = validated_imp(string, Method::utf8, selector);
        return implementation ? typed_imp<Utf8Fn>(implementation)(string, selector) : nullptr;
    } catch (...) {
        return nullptr;
    }
}

bool ObjcObjects::set_string(ObjcId string, ObjcId value) const noexcept {
    try {
        Selector selector{};
        const auto implementation = validated_imp(string, Method::set_string, selector);
        if (!implementation) return false;
        typed_imp<SetStringFn>(implementation)(string, selector, value);
        return true;
    } catch (...) {
        return false;
    }
}

ObjcId ObjcObjects::attributed_string_text(ObjcId attr) const noexcept {
    try {
        Selector selector{};
        const auto implementation = validated_imp(attr, Method::attributed_text, selector);
        return implementation ? typed_imp<ObjectFn>(implementation)(attr, selector) : nullptr;
    } catch (...) {
        return nullptr;
    }
}

uint32_t ObjcObjects::string_length(ObjcId string) const noexcept {
    try {
        Selector selector{};
        const auto implementation = validated_imp(string, Method::string_length, selector);
        return implementation ? typed_imp<StringLengthFn>(implementation)(string, selector) : 0;
    } catch (...) {
        return 0;
    }
}

ObjcId ObjcObjects::mutable_copy(ObjcId object) const noexcept {
    try {
        Selector selector{};
        const auto implementation = validated_imp(object, Method::mutable_copy, selector);
        return implementation ? typed_imp<ObjectFn>(implementation)(object, selector) : nullptr;
    } catch (...) {
        return nullptr;
    }
}

bool ObjcObjects::replace_characters_in_range(ObjcId mutable_attr, uint32_t location,
                                            uint32_t length, ObjcId replacement) const noexcept {
    if (!replacement) return false;
    try {
        Selector selector{};
        const auto implementation = validated_imp(mutable_attr, Method::replace_characters, selector);
        if (!implementation) return false;
        typed_imp<ReplaceCharactersFn>(implementation)(mutable_attr, selector, {location, length},
                                                       replacement);
        return true;
    } catch (...) {
        return false;
    }
}

}

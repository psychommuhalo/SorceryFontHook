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

}

Imp ObjcObjects::validated_imp(ObjcId receiver, const char* selector_name,
                               const char* encoding) const noexcept {
    if (!receiver || !selector_name || !encoding || !api_.sel_registerName ||
        !api_.object_getClass || !api_.class_getInstanceMethod ||
        !api_.method_getTypeEncoding || !api_.objc_msg_lookup) {
        return nullptr;
    }
    try {
        const auto selector = api_.sel_registerName(selector_name);
        const auto cls = selector ? api_.object_getClass(receiver) : nullptr;
        const auto method = cls ? api_.class_getInstanceMethod(cls, selector) : nullptr;
        if (!method || !encoding_equals(api_.method_getTypeEncoding(method), encoding)) {
            return nullptr;
        }
        return api_.objc_msg_lookup(receiver, selector);
    } catch (...) {
        return nullptr;
    }
}

ObjcId ObjcObjects::string_with_utf8(const char* value) const noexcept {
    if (!value || !api_.objc_getClass || !api_.sel_registerName) return nullptr;
    try {
        const auto receiver = reinterpret_cast<ObjcId>(api_.objc_getClass("NSString"));
        const auto selector = api_.sel_registerName("stringWithUTF8String:");
        const auto implementation = validated_imp(receiver, "stringWithUTF8String:",
                                                  "@12@0:4r*8");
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
        const auto receiver = reinterpret_cast<ObjcId>(api_.objc_getClass("NSData"));
        const auto selector = api_.sel_registerName("dataWithBytes:length:");
        const auto implementation = validated_imp(receiver, "dataWithBytes:length:",
                                                  "@16@0:4r^v8I12");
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
        const auto selector = api_.sel_registerName("alloc");
        const auto implementation = validated_imp(receiver, "alloc", "@8@0:4");
        return implementation ? typed_imp<ObjectFn>(implementation)(receiver, selector) : nullptr;
    } catch (...) {
        return nullptr;
    }
}

ObjcId ObjcObjects::init_font_data(ObjcId object, ObjcId name, ObjcId data) const noexcept {
    if (!object || !name || !data || !api_.sel_registerName) return nullptr;
    try {
        const auto selector = api_.sel_registerName("initWithName:data:");
        const auto implementation = validated_imp(object, "initWithName:data:",
                                                  "@16@0:4@8@12");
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
        const auto selector = api_.sel_registerName(
            "initWithData:pointSize:kerning:glyphs:length:");
        const auto implementation = validated_imp(
            object, "initWithData:pointSize:kerning:glyphs:length:",
            "@28@0:4@8f12f16*20I24");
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
        const auto selector = api_.sel_registerName("autorelease");
        const auto implementation = validated_imp(object, "autorelease", "@8@0:4");
        return implementation ? typed_imp<ObjectFn>(implementation)(object, selector) : nullptr;
    } catch (...) {
        return nullptr;
    }
}

bool ObjcObjects::release(ObjcId object) const noexcept {
    if (!object || !api_.sel_registerName) return false;
    try {
        const auto selector = api_.sel_registerName("release");
        const auto implementation = validated_imp(object, "release", "Vv8@0:4");
        if (!implementation) return false;
        typed_imp<ReleaseFn>(implementation)(object, selector);
        return true;
    } catch (...) {
        return false;
    }
}

const char* ObjcObjects::utf8_string(ObjcId string) const noexcept {
    if (!string || !api_.sel_registerName) return nullptr;
    try {
        const auto selector = api_.sel_registerName("UTF8String");
        const auto implementation = validated_imp(string, "UTF8String", "r*8@0:4");
        return implementation ? typed_imp<Utf8Fn>(implementation)(string, selector) : nullptr;
    } catch (...) {
        return nullptr;
    }
}

}

#pragma once

#include "sfh/runtime_bridge.h"

#include <cstddef>
#include <cstdint>
#include <span>

namespace sfh {

class ObjcObjects {
public:
    explicit ObjcObjects(const RuntimeApi& api) noexcept : api_(api) {}

    ObjcId string_with_utf8(const char* value) const noexcept;
    ObjcId data_with_bytes(std::span<const std::byte> bytes) const noexcept;
    ObjcId alloc(ObjcClass cls) const noexcept;
    ObjcId init_font_data(ObjcId object, ObjcId name, ObjcId data) const noexcept;
    ObjcId init_font_run(ObjcId object, ObjcId data, float point_size, float kerning,
                         std::span<const uint8_t> glyphs) const noexcept;
    ObjcId autorelease(ObjcId object) const noexcept;
    bool release(ObjcId object) const noexcept;
    const char* utf8_string(ObjcId string) const noexcept;

private:
    Imp validated_imp(ObjcId receiver, const char* selector_name,
                      const char* encoding) const noexcept;

    RuntimeApi api_;
};

}

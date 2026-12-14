#pragma once

#include "sfh/runtime_bridge.h"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <span>

namespace sfh {

class ObjcObjects {
public:
    enum class Lookup { dynamic, cached };
    explicit ObjcObjects(const RuntimeApi& api, Lookup lookup = Lookup::dynamic) noexcept
        : api_(api), lookup_(lookup) {}

    ObjcId string_with_utf8(const char* value) const noexcept;
    ObjcId data_with_bytes(std::span<const std::byte> bytes) const noexcept;
    ObjcId alloc(ObjcClass cls) const noexcept;
    ObjcId init_font_data(ObjcId object, ObjcId name, ObjcId data) const noexcept;
    ObjcId init_font_run(ObjcId object, ObjcId data, float point_size, float kerning,
                         std::span<const uint8_t> glyphs) const noexcept;
    ObjcId autorelease(ObjcId object) const noexcept;
    bool release(ObjcId object) const noexcept;
    ObjcId retain(ObjcId object) const noexcept;
    const char* utf8_string(ObjcId string) const noexcept;
    bool set_string(ObjcId string, ObjcId value) const noexcept;
    ObjcId attributed_string_text(ObjcId attr) const noexcept;
    uint32_t string_length(ObjcId string) const noexcept;
    ObjcId mutable_copy(ObjcId object) const noexcept;
    bool replace_characters_in_range(ObjcId mutable_attr, uint32_t location, uint32_t length,
                                     ObjcId replacement) const noexcept;

private:
    enum class Method : std::size_t {
        string, data, alloc, font_data, font_run, autorelease, release, retain,
        utf8, set_string, attributed_text, string_length, mutable_copy, replace_characters, count
    };

    struct Cache {
        std::atomic<Selector> selector{};
        struct Slot {
            std::atomic<ObjcClass> owner{};
            Imp implementation{};
        };
        std::array<Slot, 8> slots;
    };

    Imp validated_imp(ObjcId receiver, Method method, Selector& selector) const noexcept;
    ObjcId class_receiver(const char* name, std::atomic<ObjcId>& cached) const;

    RuntimeApi api_;
    Lookup lookup_;
    mutable std::array<Cache, static_cast<std::size_t>(Method::count)> methods_{};
    mutable std::atomic<ObjcId> string_class_{};
    mutable std::atomic<ObjcId> data_class_{};
};

}

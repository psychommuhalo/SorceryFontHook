#pragma once

#include <cstdint>
#include <initializer_list>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace sfh::native_json {

struct JsonValue {
    enum class Kind { null_value, boolean, number, string, array, object };
    Kind kind{Kind::null_value};
    bool boolean_value{};
    std::string number_value;
    std::string string_value;
    std::vector<JsonValue> array_value;
    std::vector<std::pair<std::string, JsonValue>> object_value;

    static JsonValue null() { return {}; }
    static JsonValue boolean(bool value) {
        JsonValue result;
        result.kind = Kind::boolean;
        result.boolean_value = value;
        return result;
    }
    static JsonValue number(std::string value) {
        JsonValue result;
        result.kind = Kind::number;
        result.number_value = std::move(value);
        return result;
    }
    static JsonValue string(std::string value) {
        JsonValue result;
        result.kind = Kind::string;
        result.string_value = std::move(value);
        return result;
    }
    static JsonValue array() {
        JsonValue result;
        result.kind = Kind::array;
        return result;
    }
    static JsonValue object() {
        JsonValue result;
        result.kind = Kind::object;
        return result;
    }

    const JsonValue* member(std::string_view key) const noexcept {
        if (kind != Kind::object) return nullptr;
        for (const auto& item : object_value) {
            if (item.first == key) return &item.second;
        }
        return nullptr;
    }
    JsonValue* member(std::string_view key) noexcept {
        if (kind != Kind::object) return nullptr;
        for (auto& item : object_value) {
            if (item.first == key) return &item.second;
        }
        return nullptr;
    }
};

std::optional<JsonValue> parse_json(std::string_view text, std::wstring& error);
std::optional<JsonValue> parse_json(std::string_view text, std::wstring& error,
                                    std::size_t max_depth, std::size_t max_string_bytes);
void append_json_string(std::string_view value, std::string& output);
void serialize_json(const JsonValue& value, std::string& output);
std::string serialize_json(const JsonValue& value);
bool read_json_member(const JsonValue& object, std::string_view key, const JsonValue*& value,
                      std::wstring& error, bool required = true);
bool string_member(const JsonValue& object, std::string_view key, std::string& output,
                   std::wstring& error, bool required = true);
bool integer_member(const JsonValue& object, std::string_view key, std::int64_t& output,
                    std::wstring& error, bool required = true);
bool bool_member(const JsonValue& object, std::string_view key, bool& output,
                 std::wstring& error, bool required = true);
bool object_has_only(const JsonValue& value, std::initializer_list<std::string_view> allowed,
                     std::wstring& error);

}

namespace sfh::utf8 {

bool append_utf8(std::uint32_t codepoint, std::string& output);
bool valid_utf8(std::string_view input) noexcept;
bool decode_utf8(std::string_view input, std::vector<std::uint32_t>& codepoints,
                 bool bmp_only, std::wstring& error);

}

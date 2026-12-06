#include "sfh/native_json.h"

#include <charconv>
#include <set>

namespace sfh::native_json {

namespace detail {

bool scan_utf8(std::string_view input, std::vector<std::uint32_t>* codepoints,
               bool bmp_only, std::wstring* error) {
    const auto fail = [error](const wchar_t* message) {
        if (error) *error = message;
        return false;
    };
    for (std::size_t index = 0; index < input.size();) {
        const auto first = static_cast<unsigned char>(input[index]);
        std::uint32_t value{};
        std::size_t count{};
        if (first <= 0x7fU) {
            value = first;
            count = 1;
        } else if (first >= 0xc2U && first <= 0xdfU) {
            value = first & 0x1fU;
            count = 2;
        } else if (first >= 0xe0U && first <= 0xefU) {
            value = first & 0x0fU;
            count = 3;
        } else if (first >= 0xf0U && first <= 0xf4U) {
            value = first & 0x07U;
            count = 4;
        } else return fail(L"invalid UTF-8 sequence");
        if (index + count > input.size()) {
            return fail(L"truncated UTF-8 sequence");
        }
        for (std::size_t offset = 1; offset < count; ++offset) {
            const auto byte = static_cast<unsigned char>(input[index + offset]);
            if ((byte & 0xc0U) != 0x80U) return fail(L"invalid UTF-8 continuation byte");
            value = (value << 6) | (byte & 0x3fU);
        }
        if ((count == 2 && value < 0x80U) || (count == 3 && value < 0x800U) ||
            (count == 4 && value < 0x10000U) || value > 0x10ffffU ||
            (value >= 0xd800U && value <= 0xdfffU) || (bmp_only && value > 0xffffU)) {
            return fail(bmp_only ? L"translation contains a non-BMP or surrogate character"
                                 : L"invalid Unicode scalar value");
        }
        if (codepoints) codepoints->push_back(value);
        index += count;
    }
    return true;
}

}

namespace {

class JsonParser {
public:
    JsonParser(std::string_view input, std::size_t max_depth, std::size_t max_string_bytes)
        : input_(input), max_depth_(max_depth), max_string_bytes_(max_string_bytes) {}

    std::optional<JsonValue> parse(std::wstring& error) {
        skip_space();
        JsonValue value;
        if (!parse_value(value, 0, error)) return std::nullopt;
        skip_space();
        if (position_ != input_.size()) {
            error = L"trailing bytes after JSON value";
            return std::nullopt;
        }
        return value;
    }

private:
    static bool is_space(unsigned char value) noexcept {
        return value == ' ' || value == '\t' || value == '\r' || value == '\n';
    }

    void skip_space() noexcept {
        while (position_ < input_.size() && is_space(static_cast<unsigned char>(input_[position_])))
            ++position_;
    }

    bool parse_value(JsonValue& output, std::size_t depth, std::wstring& error) {
        if (depth > max_depth_) {
            error = L"JSON nesting depth exceeds limit";
            return false;
        }
        skip_space();
        if (position_ >= input_.size()) {
            error = L"truncated JSON value";
            return false;
        }
        switch (input_[position_]) {
        case 'n': return parse_literal("null", JsonValue::null(), output, error);
        case 't': return parse_literal("true", JsonValue::boolean(true), output, error);
        case 'f': return parse_literal("false", JsonValue::boolean(false), output, error);
        case '"': {
            std::string value;
            if (!parse_string(value, error)) return false;
            output = JsonValue::string(std::move(value));
            return true;
        }
        case '[': return parse_array(output, depth, error);
        case '{': return parse_object(output, depth, error);
        default:
            if (input_[position_] == '-' ||
                (input_[position_] >= '0' && input_[position_] <= '9')) {
                std::string number;
                if (!parse_number(number, error)) return false;
                output = JsonValue::number(std::move(number));
                return true;
            }
            error = L"invalid JSON value";
            return false;
        }
    }

    bool parse_literal(std::string_view literal, JsonValue value, JsonValue& output,
                       std::wstring& error) {
        if (input_.substr(position_, literal.size()) != literal) {
            error = L"invalid JSON literal";
            return false;
        }
        position_ += literal.size();
        output = std::move(value);
        return true;
    }

    bool parse_string(std::string& output, std::wstring& error) {
        if (position_ >= input_.size() || input_[position_] != '"') {
            error = L"JSON string must start with a quote";
            return false;
        }
        ++position_;
        output.clear();
        while (position_ < input_.size()) {
            const unsigned char byte = static_cast<unsigned char>(input_[position_++]);
            if (byte == '"') {
                return detail::scan_utf8(output, nullptr, false, &error);
            }
            if (byte == '\\') {
                if (position_ >= input_.size()) {
                    error = L"truncated JSON escape";
                    return false;
                }
                const char escaped = input_[position_++];
                switch (escaped) {
                case '"': output.push_back('"'); break;
                case '\\': output.push_back('\\'); break;
                case '/': output.push_back('/'); break;
                case 'b': output.push_back('\b'); break;
                case 'f': output.push_back('\f'); break;
                case 'n': output.push_back('\n'); break;
                case 'r': output.push_back('\r'); break;
                case 't': output.push_back('\t'); break;
                case 'u': {
                    std::uint32_t high{};
                    if (!parse_hex_quad(high, error)) return false;
                    if (high >= 0xd800U && high <= 0xdbffU) {
                        if (position_ + 6 > input_.size() || input_[position_] != '\\' ||
                            input_[position_ + 1] != 'u') {
                            error = L"unpaired JSON high surrogate";
                            return false;
                        }
                        position_ += 2;
                        std::uint32_t low{};
                        if (!parse_hex_quad(low, error) || low < 0xdc00U || low > 0xdfffU) {
                            error = L"invalid JSON surrogate pair";
                            return false;
                        }
                        if (!sfh::utf8::append_utf8(0x10000U + ((high - 0xd800U) << 10) + low - 0xdc00U,
                                         output)) {
                            error = L"invalid JSON Unicode escape";
                            return false;
                        }
                    } else if (high >= 0xdc00U && high <= 0xdfffU) {
                        error = L"unpaired JSON low surrogate";
                        return false;
                    } else if (!sfh::utf8::append_utf8(high, output)) {
                        error = L"invalid JSON Unicode escape";
                        return false;
                    }
                    break;
                }
                default:
                    error = L"invalid JSON escape";
                    return false;
                }
            } else {
                if (byte < 0x20U) {
                    error = L"JSON string contains a control character";
                    return false;
                }
                output.push_back(static_cast<char>(byte));
            }
            if (output.size() > max_string_bytes_) {
                error = L"JSON string exceeds size limit";
                return false;
            }
        }
        error = L"unterminated JSON string";
        return false;
    }

    bool parse_hex_quad(std::uint32_t& value, std::wstring& error) {
        if (position_ + 4 > input_.size()) {
            error = L"truncated JSON Unicode escape";
            return false;
        }
        value = 0;
        for (unsigned index = 0; index != 4; ++index) {
            const unsigned char byte = static_cast<unsigned char>(input_[position_++]);
            unsigned digit{};
            if (byte >= '0' && byte <= '9') digit = byte - '0';
            else if (byte >= 'a' && byte <= 'f') digit = byte - 'a' + 10;
            else if (byte >= 'A' && byte <= 'F') digit = byte - 'A' + 10;
            else {
                error = L"invalid JSON Unicode escape";
                return false;
            }
            value = (value << 4) | digit;
        }
        return true;
    }

    bool parse_number(std::string& output, std::wstring& error) {
        const auto start = position_;
        if (input_[position_] == '-') ++position_;
        if (position_ >= input_.size()) {
            error = L"truncated JSON number";
            return false;
        }
        if (input_[position_] == '0') {
            ++position_;
            if (position_ < input_.size() && input_[position_] >= '0' && input_[position_] <= '9') {
                error = L"JSON number has a leading zero";
                return false;
            }
        } else if (input_[position_] >= '1' && input_[position_] <= '9') {
            while (position_ < input_.size() && input_[position_] >= '0' && input_[position_] <= '9')
                ++position_;
        } else {
            error = L"invalid JSON number";
            return false;
        }
        if (position_ < input_.size() && input_[position_] == '.') {
            ++position_;
            if (position_ >= input_.size() || input_[position_] < '0' || input_[position_] > '9') {
                error = L"invalid JSON fraction";
                return false;
            }
            while (position_ < input_.size() && input_[position_] >= '0' && input_[position_] <= '9')
                ++position_;
        }
        if (position_ < input_.size() && (input_[position_] == 'e' || input_[position_] == 'E')) {
            ++position_;
            if (position_ < input_.size() && (input_[position_] == '+' || input_[position_] == '-')) ++position_;
            if (position_ >= input_.size() || input_[position_] < '0' || input_[position_] > '9') {
                error = L"invalid JSON exponent";
                return false;
            }
            while (position_ < input_.size() && input_[position_] >= '0' && input_[position_] <= '9')
                ++position_;
        }
        output.assign(input_.substr(start, position_ - start));
        return true;
    }

    bool parse_array(JsonValue& output, std::size_t depth, std::wstring& error) {
        ++position_;
        output = JsonValue::array();
        skip_space();
        if (position_ < input_.size() && input_[position_] == ']') {
            ++position_;
            return true;
        }
        for (;;) {
            JsonValue value;
            if (!parse_value(value, depth + 1, error)) return false;
            output.array_value.push_back(std::move(value));
            skip_space();
            if (position_ >= input_.size()) {
                error = L"unterminated JSON array";
                return false;
            }
            if (input_[position_] == ']') {
                ++position_;
                return true;
            }
            if (input_[position_] != ',') {
                error = L"JSON array requires a comma";
                return false;
            }
            ++position_;
            skip_space();
        }
    }

    bool parse_object(JsonValue& output, std::size_t depth, std::wstring& error) {
        ++position_;
        output = JsonValue::object();
        std::set<std::string> keys;
        skip_space();
        if (position_ < input_.size() && input_[position_] == '}') {
            ++position_;
            return true;
        }
        for (;;) {
            skip_space();
            std::string key;
            if (!parse_string(key, error)) return false;
            if (!keys.insert(key).second) {
                error = L"duplicate JSON object member";
                return false;
            }
            skip_space();
            if (position_ >= input_.size() || input_[position_] != ':') {
                error = L"JSON object member requires a colon";
                return false;
            }
            ++position_;
            JsonValue value;
            if (!parse_value(value, depth + 1, error)) return false;
            output.object_value.emplace_back(std::move(key), std::move(value));
            skip_space();
            if (position_ >= input_.size()) {
                error = L"unterminated JSON object";
                return false;
            }
            if (input_[position_] == '}') {
                ++position_;
                return true;
            }
            if (input_[position_] != ',') {
                error = L"JSON object requires a comma";
                return false;
            }
            ++position_;
        }
    }

    std::string_view input_;
    std::size_t max_depth_;
    std::size_t max_string_bytes_;
    std::size_t position_{};
};

}

}

namespace sfh::utf8 {

bool append_utf8(std::uint32_t codepoint, std::string& output) {
    if (codepoint > 0x10ffffU || (codepoint >= 0xd800U && codepoint <= 0xdfffU)) return false;
    if (codepoint <= 0x7fU) {
        output.push_back(static_cast<char>(codepoint));
    } else if (codepoint <= 0x7ffU) {
        output.push_back(static_cast<char>(0xc0U | (codepoint >> 6)));
        output.push_back(static_cast<char>(0x80U | (codepoint & 0x3fU)));
    } else if (codepoint <= 0xffffU) {
        output.push_back(static_cast<char>(0xe0U | (codepoint >> 12)));
        output.push_back(static_cast<char>(0x80U | ((codepoint >> 6) & 0x3fU)));
        output.push_back(static_cast<char>(0x80U | (codepoint & 0x3fU)));
    } else {
        output.push_back(static_cast<char>(0xf0U | (codepoint >> 18)));
        output.push_back(static_cast<char>(0x80U | ((codepoint >> 12) & 0x3fU)));
        output.push_back(static_cast<char>(0x80U | ((codepoint >> 6) & 0x3fU)));
        output.push_back(static_cast<char>(0x80U | (codepoint & 0x3fU)));
    }
    return true;
}

bool valid_utf8(std::string_view input) noexcept {
    return sfh::native_json::detail::scan_utf8(input, nullptr, false, nullptr);
}

bool decode_utf8(std::string_view input, std::vector<std::uint32_t>& codepoints,
                 bool bmp_only, std::wstring& error) {
    codepoints.clear();
    return sfh::native_json::detail::scan_utf8(input, &codepoints, bmp_only, &error);
}

}

namespace sfh::native_json {

std::optional<JsonValue> parse_json(std::string_view text, std::wstring& error) {
    return parse_json(text, error, 256, 64U * 1024U * 1024U);
}

std::optional<JsonValue> parse_json(std::string_view text, std::wstring& error,
                                    std::size_t max_depth, std::size_t max_string_bytes) {
    return JsonParser(text, max_depth, max_string_bytes).parse(error);
}

void append_json_string(std::string_view value, std::string& output) {
    output.push_back('"');
    constexpr char hex[] = "0123456789abcdef";
    for (unsigned char byte : value) {
        switch (byte) {
        case '"': output += "\\\""; break;
        case '\\': output += "\\\\"; break;
        case '\b': output += "\\b"; break;
        case '\f': output += "\\f"; break;
        case '\n': output += "\\n"; break;
        case '\r': output += "\\r"; break;
        case '\t': output += "\\t"; break;
        default:
            if (byte < 0x20U) {
                output += "\\u00";
                output.push_back(hex[byte >> 4]);
                output.push_back(hex[byte & 0xfU]);
            } else {
                output.push_back(static_cast<char>(byte));
            }
            break;
        }
    }
    output.push_back('"');
}

void serialize_json(const JsonValue& value, std::string& output) {
    switch (value.kind) {
    case JsonValue::Kind::null_value: output += "null"; break;
    case JsonValue::Kind::boolean: output += value.boolean_value ? "true" : "false"; break;
    case JsonValue::Kind::number: output += value.number_value; break;
    case JsonValue::Kind::string: append_json_string(value.string_value, output); break;
    case JsonValue::Kind::array:
        output.push_back('[');
        for (std::size_t index = 0; index < value.array_value.size(); ++index) {
            if (index) output.push_back(',');
            serialize_json(value.array_value[index], output);
        }
        output.push_back(']');
        break;
    case JsonValue::Kind::object:
        output.push_back('{');
        for (std::size_t index = 0; index < value.object_value.size(); ++index) {
            if (index) output.push_back(',');
            append_json_string(value.object_value[index].first, output);
            output.push_back(':');
            serialize_json(value.object_value[index].second, output);
        }
        output.push_back('}');
        break;
    }
}

std::string serialize_json(const JsonValue& value) {
    std::string output;
    output.reserve(1024);
    serialize_json(value, output);
    return output;
}

bool read_json_member(const JsonValue& object, std::string_view key, const JsonValue*& value,
                      std::wstring& error, bool required) {
    if (object.kind != JsonValue::Kind::object) {
        error = L"JSON value must be an object";
        return false;
    }
    value = object.member(key);
    if (!value && required) {
        error = L"missing JSON member: " + std::wstring(key.begin(), key.end());
        return false;
    }
    return true;
}

bool string_member(const JsonValue& object, std::string_view key, std::string& output,
                   std::wstring& error, bool required) {
    const JsonValue* value = nullptr;
    if (!read_json_member(object, key, value, error, required)) return false;
    if (!value) return true;
    if (value->kind != JsonValue::Kind::string) {
        error = L"JSON member must be a string: " + std::wstring(key.begin(), key.end());
        return false;
    }
    output = value->string_value;
    return true;
}

bool integer_member(const JsonValue& object, std::string_view key, std::int64_t& output,
                    std::wstring& error, bool required) {
    const JsonValue* value = nullptr;
    if (!read_json_member(object, key, value, error, required)) return false;
    if (!value) return true;
    if (value->kind != JsonValue::Kind::number || value->number_value.find_first_of(".eE") != std::string::npos) {
        error = L"JSON member must be an integer: " + std::wstring(key.begin(), key.end());
        return false;
    }
    const auto text = std::string_view(value->number_value);
    const auto parsed = std::from_chars(text.data(), text.data() + text.size(), output);
    if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size()) {
        error = L"JSON integer is out of range: " + std::wstring(key.begin(), key.end());
        return false;
    }
    return true;
}

bool bool_member(const JsonValue& object, std::string_view key, bool& output,
                 std::wstring& error, bool required) {
    const JsonValue* value = nullptr;
    if (!read_json_member(object, key, value, error, required)) return false;
    if (!value) return true;
    if (value->kind != JsonValue::Kind::boolean) {
        error = L"JSON member must be boolean: " + std::wstring(key.begin(), key.end());
        return false;
    }
    output = value->boolean_value;
    return true;
}

bool object_has_only(const JsonValue& value, std::initializer_list<std::string_view> allowed,
                     std::wstring& error) {
    if (value.kind != JsonValue::Kind::object) {
        error = L"JSON value must be an object";
        return false;
    }
    for (const auto& member : value.object_value) {
        bool found = false;
        for (const auto key : allowed) if (member.first == key) { found = true; break; }
        if (!found) {
            error = L"unknown JSON member: " + std::wstring(member.first.begin(), member.first.end());
            return false;
        }
    }
    return true;
}

}

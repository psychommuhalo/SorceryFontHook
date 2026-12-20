#include "sfh/ui_text_hook.h"
#include "sfh/locale.h"
#include "test_framework.h"

#include <array>
#include <bit>
#include <chrono>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <set>
#include <string>
#include <string_view>

namespace {

struct Method {
    std::string_view owner;
    std::string_view selector;
    const char* encoding;
    sfh::Imp implementation;
};

template <typename Function>
sfh::Imp imp(Function function) {
    return std::bit_cast<sfh::Imp>(function);
}

const std::string_view classes[]{
    "GSPlaceholderString", "NSString", "NSStringMeta", "AP_Label", "AP_Button", "AP_AlertView",
    "NXConstantString", "NSAttributedString", "NSMutableAttributedString", "NSNumber",
    "GSMutableString", "NSMutableString", "TooltipView", "GSAttributedString",
    "GSMutableAttributedString", "AdventureSheet", "DiceGameViewController", "DiceGame"};
const std::string_view selectors[]{
    "UTF8String", "stringWithUTF8String:", "initWithFormat:locale:arguments:", "setText:",
    "setTitle:forState:", "setTitle:", "setMessage:", "retain", "release", "setAttributedText:",
    "string", "length", "mutableCopy", "replaceCharactersInRange:withString:", "alloc",
    "appendFormat:", "appendString:", "stringByAppendingFormat:", "stringByAppendingString:",
    "initWithString:hasDownWidget:", "initWithString:attributes:", "initialSummaryText",
    "diceGameViewDidChooseOption:", "buttonTitleAtIndex:", "processDiceDialogue:creatingDialogue:appending:",
    "diceValueString:asPlural:", "areOrIs:"};

enum AttributedMethod : std::size_t {
    attributed_setter = 11, attributed_text, string_length, constant_length, mutable_copy,
    replace_characters, attributed_release,
    ns_alloc, gsmut_append_str, gsmut_append_fmt, ns_append_copy, ns_append_fmt,
    tooltip_init_method, gs_attr_init_method, gsmut_attr_init_method,
    mut_append_str_method, adv_initial_summary_method, dice_option_method, alert_button_title_method,
    dice_dialogue_method, dice_value_method, dice_verb_method, method_count
};
std::array<Method, method_count> methods{};
sfh::ObjcId seen_text{};
sfh::ObjcId seen_locale{};
sfh::ObjcId seen_arg0{};
sfh::ObjcId seen_arg1{};
sfh::ObjcId seen_receiver{};
int seen_number{};
int utf8_calls{};
bool fail_attributed_stage{};
bool extended_format_capture{};
std::string replacement;
std::string appended_buffer;
std::string appended_copy_result;
std::set<std::string> retained_strings;
alignas(8) char constant_hit[] = "DAY %d";
alignas(8) char constant_miss[] = "TRY %d";
alignas(8) char constant_cancel[] = "Cancel";
alignas(8) char number_marker[] = "NSNumber";
bool constant_fixture{};

struct AttributedFixture {
    struct Text {
        sfh::ObjcId plain{};
        int font{};
        int color{};
        int paragraph_style{};
    };
    struct Range { uint32_t location; uint32_t length; };

    Text original{};
    Text copy{};
    sfh::ObjcId seen{};
    sfh::ObjcId nested_seen{};
    Text seen_value{};
    Range replaced_range{};
    unsigned reads{};
    unsigned copies{};
    unsigned replacements{};
    unsigned releases{};
    unsigned releases_at_forward{};
    unsigned forwards{};
    bool fail_copy{};
    bool fail_replace{};
    bool reenter_on_read{};
};
AttributedFixture attributed;

sfh::ObjcId as_object(const char* text) {
    return reinterpret_cast<sfh::ObjcId>(const_cast<char*>(text));
}

void invoke_attributed_setter(sfh::ObjcId value);

const char* utf8_string(sfh::ObjcId self, sfh::Selector) {
    ++utf8_calls;
    return reinterpret_cast<const char*>(self);
}

sfh::ObjcId string_with_utf8(sfh::ObjcId, sfh::Selector, const char* text) {
    if (constant_fixture) {
        const auto& stored = *retained_strings.emplace(text).first;
        return reinterpret_cast<sfh::ObjcId>(const_cast<char*>(stored.c_str()));
    }
    replacement = text;
    return reinterpret_cast<sfh::ObjcId>(replacement.data());
}

sfh::ObjcId retain(sfh::ObjcId self, sfh::Selector) { return self; }
void release(sfh::ObjcId, sfh::Selector) {}

sfh::ObjcId attributed_string(sfh::ObjcId self, sfh::Selector) {
    ++attributed.reads;
    if (attributed.reenter_on_read) {
        attributed.reenter_on_read = false;
        invoke_attributed_setter(self);
        attributed.nested_seen = attributed.seen;
    }
    return reinterpret_cast<AttributedFixture::Text*>(self)->plain;
}

uint32_t utf16_length(sfh::ObjcId self, sfh::Selector) {
    const auto count = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
        reinterpret_cast<const char*>(self), -1, nullptr, 0);
    return count > 0 ? static_cast<uint32_t>(count - 1) : 0;
}

sfh::ObjcId copy_attributed(sfh::ObjcId self, sfh::Selector) {
    ++attributed.copies;
    if (attributed.fail_copy) return nullptr;
    attributed.copy = *reinterpret_cast<AttributedFixture::Text*>(self);
    return reinterpret_cast<sfh::ObjcId>(&attributed.copy);
}

void replace_attributed(sfh::ObjcId self, sfh::Selector, AttributedFixture::Range range,
                        sfh::ObjcId text) {
    ++attributed.replacements;
    if (attributed.fail_replace) throw 1;
    attributed.replaced_range = range;
    reinterpret_cast<AttributedFixture::Text*>(self)->plain = text;
}

void release_attributed(sfh::ObjcId, sfh::Selector) {
    ++attributed.releases;
    attributed.copy = {};
}

void original_attributed(sfh::ObjcId, sfh::Selector, sfh::ObjcId value) {
    ++attributed.forwards;
    attributed.seen = value;
    attributed.releases_at_forward = attributed.releases;
    attributed.seen_value = value ? *reinterpret_cast<AttributedFixture::Text*>(value)
                                  : AttributedFixture::Text{};
}

sfh::ObjcId original_format(sfh::ObjcId self, sfh::Selector, sfh::ObjcId text,
                            sfh::ObjcId locale, std::va_list arguments) {
    seen_text = text;
    seen_locale = locale;
    if (extended_format_capture) {
        const std::string_view fmt = reinterpret_cast<const char*>(text);
        if (fmt.find("$d") != fmt.npos && fmt.find("$@") != fmt.npos) {
            seen_number = va_arg(arguments, int);
            seen_arg0 = va_arg(arguments, sfh::ObjcId);
        } else if (fmt.find("%d") != fmt.npos && fmt.find("%@") != fmt.npos) {
            seen_number = va_arg(arguments, int);
            seen_arg0 = va_arg(arguments, sfh::ObjcId);
        } else if (fmt.find("%@") != fmt.npos) {
            seen_arg0 = va_arg(arguments, sfh::ObjcId);
            if (fmt.find("%@", fmt.find("%@") + 2) != fmt.npos) {
                seen_arg1 = va_arg(arguments, sfh::ObjcId);
            }
        } else if (fmt.find("%d") != fmt.npos) {
            seen_number = va_arg(arguments, int);
        }
        return text;
    }
    seen_number = va_arg(arguments, int);
    return self;
}

sfh::ObjcId fake_ns_alloc(sfh::ObjcId, sfh::Selector) {
    return as_object("placeholder");
}

void fake_append_string(sfh::ObjcId, sfh::Selector, sfh::ObjcId text) {
    seen_text = text;
    if (text) appended_buffer += reinterpret_cast<const char*>(text);
}

void original_append_format(sfh::ObjcId, sfh::Selector, sfh::ObjcId text, ...) {
    seen_text = text;
}

sfh::ObjcId fake_string_by_appending(sfh::ObjcId self, sfh::Selector, sfh::ObjcId text) {
    seen_receiver = self;
    seen_text = text;
    appended_copy_result = std::string(reinterpret_cast<const char*>(self)) +
        std::string(reinterpret_cast<const char*>(text));
    return as_object(appended_copy_result.c_str());
}

sfh::ObjcId original_string_by_appending_format(sfh::ObjcId self, sfh::Selector, sfh::ObjcId text, ...) {
    seen_receiver = self;
    seen_text = text;
    return self;
}

sfh::ObjcId original_tooltip_init(sfh::ObjcId self, sfh::Selector, sfh::ObjcId text, std::int32_t widget) {
    seen_text = text;
    seen_number = widget;
    return self;
}

sfh::ObjcId original_attr_init(sfh::ObjcId self, sfh::Selector, sfh::ObjcId text, sfh::ObjcId attrs) {
    seen_text = text;
    seen_locale = attrs;
    return self;
}

sfh::Selector fake_selector(const char* name);

sfh::ObjcId original_initial_summary(sfh::ObjcId self, sfh::Selector) {
    using AppendFn = void (*)(sfh::ObjcId, sfh::Selector, sfh::ObjcId);
    std::bit_cast<AppendFn>(methods[mut_append_str_method].implementation)(
        self, fake_selector("appendString:"), as_object(" all four parts of "));
    return self;
}

void original_setter(sfh::ObjcId, sfh::Selector, sfh::ObjcId text) {
    seen_text = text;
}

void original_button(sfh::ObjcId self, sfh::Selector selector, sfh::ObjcId text, std::int32_t state) {
    original_setter(self, selector, text);
    seen_number = state;
}

sfh::ObjcId original_alert_button_title(sfh::ObjcId, sfh::Selector, std::int32_t index) {
    seen_number = index;
    return as_object(index == 0 ? "取消" : "未知按钮");
}

sfh::ObjcId original_dice_dialogue(sfh::ObjcId self, sfh::Selector, sfh::ObjcId text,
                                 std::int32_t creating, sfh::ObjcId append) {
    seen_text = text;
    seen_number = creating;
    seen_arg0 = append;
    return self;
}

sfh::ObjcId original_dice_value(sfh::ObjcId self, sfh::Selector, std::int32_t value, std::int32_t plural) {
    seen_number = value;
    seen_arg0 = as_object(plural ? "plural" : "singular");
    return self;
}

sfh::ObjcId original_dice_verb(sfh::ObjcId, sfh::Selector, std::int32_t count) {
    return as_object(count == 1 ? "is" : "are");
}

sfh::ObjcClass fake_class(const char* name) {
    for (const auto& cls : classes) {
        if (cls == name) return reinterpret_cast<sfh::ObjcClass>(const_cast<std::string_view*>(&cls));
    }
    return nullptr;
}

sfh::Selector fake_selector(const char* name) {
    for (const auto& selector : selectors) {
        if (selector == name) {
            return reinterpret_cast<sfh::Selector>(const_cast<std::string_view*>(&selector));
        }
    }
    return nullptr;
}

sfh::ObjcClass fake_object_class(sfh::ObjcId object) {
    if (object == as_object(number_marker)) return fake_class("NSNumber");
    if (object == as_object("placeholder")) return fake_class("GSPlaceholderString");
    if (object == as_object("mutstr")) return fake_class("GSMutableString");
    if (object == reinterpret_cast<sfh::ObjcId>(&attributed.original))
        return fake_class("NSAttributedString");
    if (object == reinterpret_cast<sfh::ObjcId>(&attributed.copy))
        return fake_class("NSMutableAttributedString");
    if (constant_fixture && (object == as_object(constant_hit) || object == as_object(constant_miss) ||
                             object == as_object(constant_cancel))) {
        return fake_class("NXConstantString");
    }
    return fake_class(object == reinterpret_cast<sfh::ObjcId>(fake_class("NSString"))
                          ? "NSStringMeta" : "NSString");
}

sfh::ObjcMethod fake_method(sfh::ObjcClass owner, sfh::Selector selector) {
    const auto name = *reinterpret_cast<const std::string_view*>(selector);
    if (!constant_fixture && (name == "retain" ||
        (name == "release" && owner == fake_class("NSString")))) return nullptr;
    for (auto& method : methods) {
        if (method.owner == *reinterpret_cast<const std::string_view*>(owner) &&
            method.selector == *reinterpret_cast<const std::string_view*>(selector)) {
            return reinterpret_cast<sfh::ObjcMethod>(&method);
        }
    }
    return nullptr;
}

const char* fake_encoding(sfh::ObjcMethod method) {
    return reinterpret_cast<Method*>(method)->encoding;
}

sfh::Imp fake_get_imp(sfh::ObjcMethod method) {
    return reinterpret_cast<Method*>(method)->implementation;
}

sfh::Imp fake_set_imp(sfh::ObjcMethod method, sfh::Imp replacement_imp) {
    auto& entry = *reinterpret_cast<Method*>(method);
    if (fail_attributed_stage && entry.selector == "setAttributedText:" &&
        replacement_imp != imp(&original_attributed)) return nullptr;
    const auto previous = entry.implementation;
    entry.implementation = replacement_imp;
    return previous;
}

sfh::Imp fake_lookup(sfh::ObjcId object, sfh::Selector selector) {
    const auto method = fake_method(fake_object_class(object), selector);
    return method ? fake_get_imp(method) : nullptr;
}

sfh::RuntimeApi fake_api() {
    methods = {{
        {"NSString", "UTF8String", "r*8@0:4", imp(&utf8_string)},
        {"NSStringMeta", "stringWithUTF8String:", "@12@0:4r*8", imp(&string_with_utf8)},
        {"GSPlaceholderString", "initWithFormat:locale:arguments:", "@20@0:4@8@12*16",
            imp(&original_format)},
        {"AP_Label", "setText:", "v12@0:4@8", imp(&original_setter)},
        {"AP_Button", "setTitle:forState:", "v16@0:4@8i12", imp(&original_button)},
        {"AP_AlertView", "setTitle:", "v12@0:4@8", imp(&original_setter)},
        {"AP_AlertView", "setMessage:", "v12@0:4@8", imp(&original_setter)},
        {"NSString", "initWithFormat:locale:arguments:", "@20@0:4@8@12*16", imp(&original_format)},
        {"NXConstantString", "UTF8String", "r*8@0:4", imp(&utf8_string)},
        {"NSString", "retain", "@8@0:4", imp(&retain)},
        {"NSString", "release", "Vv8@0:4", imp(&release)},
        {"AP_Label", "setAttributedText:", "v12@0:4@8", imp(&original_attributed)},
        {"NSAttributedString", "string", "@8@0:4", imp(&attributed_string)},
        {"NSString", "length", "I8@0:4", imp(&utf16_length)},
        {"NXConstantString", "length", "I8@0:4", imp(&utf16_length)},
        {"NSAttributedString", "mutableCopy", "@8@0:4", imp(&copy_attributed)},
        {"NSMutableAttributedString", "replaceCharactersInRange:withString:",
            "v20@0:4{_NSRange=II}8@16", imp(&replace_attributed)},
        {"NSMutableAttributedString", "release", "Vv8@0:4", imp(&release_attributed)},
        {"NSStringMeta", "alloc", "@8@0:4", imp(&fake_ns_alloc)},
        {"GSMutableString", "appendString:", "v12@0:4@8", imp(&fake_append_string)},
        {"GSMutableString", "appendFormat:", "v12@0:4@8", imp(&original_append_format)},
        {"NSString", "stringByAppendingString:", "@12@0:4@8", imp(&fake_string_by_appending)},
        {"NSString", "stringByAppendingFormat:", "@12@0:4@8", imp(&original_string_by_appending_format)},
        {"TooltipView", "initWithString:hasDownWidget:", "@16@0:4@8i12", imp(&original_tooltip_init)},
        {"GSAttributedString", "initWithString:attributes:", "@16@0:4@8@12", imp(&original_attr_init)},
        {"GSMutableAttributedString", "initWithString:attributes:", "@16@0:4@8@12", imp(&original_attr_init)},
        {"NSMutableString", "appendString:", "v12@0:4@8", imp(&fake_append_string)},
        {"AdventureSheet", "initialSummaryText", "@8@0:4", imp(&original_initial_summary)},
        {"DiceGameViewController", "diceGameViewDidChooseOption:", "v12@0:4@8", imp(&original_setter)},
        {"AP_AlertView", "buttonTitleAtIndex:", "@12@0:4i8", imp(&original_alert_button_title)},
        {"DiceGame", "processDiceDialogue:creatingDialogue:appending:", "@20@0:4@8i12@16",
            imp(&original_dice_dialogue)},
        {"DiceGame", "diceValueString:asPlural:", "@16@0:4i8i12", imp(&original_dice_value)},
        {"DiceGame", "areOrIs:", "@12@0:4i8", imp(&original_dice_verb)},
    }};
    fail_attributed_stage = false;
    extended_format_capture = false;
    constant_fixture = false;
    retained_strings.clear();
    appended_buffer.clear();
    appended_copy_result.clear();
    attributed = {};
    seen_text = seen_locale = seen_arg0 = seen_arg1 = seen_receiver = nullptr;
    seen_number = utf8_calls = 0;
    sfh::RuntimeApi api{};
    api.objc_getClass = &fake_class;
    api.sel_registerName = &fake_selector;
    api.class_getInstanceMethod = &fake_method;
    api.method_getTypeEncoding = &fake_encoding;
    api.method_getImplementation = &fake_get_imp;
    api.method_setImplementation = &fake_set_imp;
    api.object_getClass = &fake_object_class;
    api.objc_msg_lookup = &fake_lookup;
    return api;
}

constexpr auto dictionary_tsv =
    "exact\tCancel\t\xe5\x8f\x96\xe6\xb6\x88\n"
    "exact\tA\xf0\x9f\x98\x80\t\xe6\xac\xa2\xe7\xac\x91\n"
    "exact\tView items\\n\t查看物品\\n\n"
    "exact\tA\\tB\\r\\\\n\tC\\tD\\r\\\\n\r\n"
    "format\tDAY %d\t\xe7\xac\xac %d \xe5\xa4\xa9\n"
    "format\tEnter this spell name at the start of\\nPart %d to continue any of your saved adventures."
    "\t在第%d部开篇输入此法术名，\\n即可继续你已保存的任意冒险进度。\n";

constexpr auto dice_dictionary_tsv =
    "exact\tCancel\t取消\n"
    "exact\tAbort\t取消\n"
    "exact\tRoll dice\t掷骰子\n"
    "exact\tRoll dice again\t再次掷骰子\n"
    "exact\tCall!\t开盅！\n"
    "exact\tReveal dice\t开盅看骰\n"
    "exact\tContinue\t继续\n"
    "format\tBid %@\t叫点%@\n";

class TempDirectory {
public:
    TempDirectory() {
        std::array<wchar_t, MAX_PATH> temp{};
        std::array<wchar_t, MAX_PATH> name{};
        const auto length = GetTempPathW(static_cast<DWORD>(temp.size()), temp.data());
        SFH_REQUIRE(length != 0 && length < temp.size());
        SFH_REQUIRE(GetTempFileNameW(temp.data(), L"sfh", 0, name.data()) != 0);
        root = name.data();
        SFH_REQUIRE(std::filesystem::remove(root));
        SFH_REQUIRE(std::filesystem::create_directories(root / L"localization"));
    }
    ~TempDirectory() {
        std::error_code error;
        std::filesystem::remove_all(root, error);
    }
    void write_dictionary(std::string_view tsv) const {
        std::ofstream output(root / L"localization" / L"ui-strings.tsv", std::ios::binary);
        SFH_REQUIRE(static_cast<bool>(output << tsv));
    }
    std::filesystem::path root;
};

std::string_view seen_string() {
    return reinterpret_cast<const char*>(seen_text);
}

std::string_view object_string(sfh::ObjcId text) {
    SFH_REQUIRE(text != nullptr);
    return reinterpret_cast<const char*>(text);
}

void invoke_setter(std::size_t index, const char* text) {
    using SetterFn = void (*)(sfh::ObjcId, sfh::Selector, sfh::ObjcId);
    std::bit_cast<SetterFn>(methods[index].implementation)(
        nullptr, fake_selector(methods[index].selector.data()), as_object(text));
}

using AttributedSetter = void (*)(sfh::ObjcId, sfh::Selector, sfh::ObjcId);

void invoke_attributed_setter(sfh::ObjcId value) {
    std::bit_cast<AttributedSetter>(methods[attributed_setter].implementation)(
        nullptr, fake_selector("setAttributedText:"), value);
}

sfh::ObjcId invoke_format(std::size_t index, sfh::ObjcId locale, const char* text, ...) {
    using FormatFn = sfh::ObjcId (*)(sfh::ObjcId, sfh::Selector, sfh::ObjcId, sfh::ObjcId,
                                    std::va_list);
    std::va_list arguments;
    va_start(arguments, text);
    const auto result = std::bit_cast<FormatFn>(methods[index].implementation)(
        as_object("self"), fake_selector("initWithFormat:locale:arguments:"), as_object(text),
        locale, arguments);
    va_end(arguments);
    return result;
}

class UiTextHookFixture {
public:
    explicit UiTextHookFixture(bool capture = false, std::string_view tsv = dictionary_tsv)
        : hook(api, directory.root, write_dictionary(capture, tsv), &locale) {
        SFH_REQUIRE(hook.prepare(bridge, gate));
        if (!hook.stage(transaction)) {
            hook.retire_after_rollback();
            SFH_REQUIRE(false);
        }
        transaction.commit();
    }

    ~UiTextHookFixture() {
        gate.disable();
        transaction.rollback();
        gate.wait_idle(1000);
        hook.retire_after_rollback();
    }

    TempDirectory directory;
    sfh::LocaleState locale{{}};
    sfh::HookGate gate;

private:
    bool write_dictionary(bool capture, std::string_view tsv) const {
        directory.write_dictionary(tsv);
        return capture;
    }

    sfh::RuntimeApi api = fake_api();
    sfh::RuntimeBridge bridge{api};
    sfh::UiTextHookState hook;
    sfh::HookTransaction transaction{api};
};

}

SFH_TEST(ui_text_skips_missing_empty_and_damaged_dictionaries) {
    TempDirectory directory;
    const auto api = fake_api();
    sfh::RuntimeBridge bridge(api);
    sfh::HookGate gate;
    SFH_REQUIRE(!sfh::UiTextHookState(api, directory.root, false, nullptr).prepare(bridge, gate));
    for (const auto tsv : {
            "exact\tCancel",
            "unknown\tCancel\tOK",
            "exact\tCancel\tOK\\x",
            "exact\tCancel\tOK\\",
            "exact\tCancel\tOK\nformat\tDAY %d",
            ""}) {
        directory.write_dictionary(tsv);
        SFH_REQUIRE(!sfh::UiTextHookState(api, directory.root, false, nullptr).prepare(bridge, gate));
    }
}

SFH_TEST(ui_text_replaces_exact_setters_and_format_before_forwarding_arguments) {
    TempDirectory directory;
    directory.write_dictionary(dictionary_tsv);
    const auto api = fake_api();
    sfh::RuntimeBridge bridge(api);
    sfh::HookGate gate;
    sfh::LocaleState locale({});
    sfh::UiTextHookState hook(api, directory.root, false, &locale);
    SFH_REQUIRE(hook.prepare(bridge, gate));
    sfh::HookTransaction transaction(api);
    SFH_REQUIRE(hook.stage(transaction));
    transaction.commit();
    invoke_setter(3, "Cancel");
    SFH_REQUIRE(seen_string() == "Cancel" && utf8_calls == 0);

    gate.enable();
    for (const auto index : {3u, 5u, 6u}) {
        invoke_setter(index, "Cancel");
        SFH_REQUIRE(seen_string() == "\xe5\x8f\x96\xe6\xb6\x88");
    }
    invoke_setter(3, "View items\n");
    SFH_REQUIRE(seen_string() == "查看物品\n");
    invoke_setter(3, "A\tB\r\\n");
    SFH_REQUIRE(seen_string() == "C\tD\r\\n");
    using ButtonFn = void (*)(sfh::ObjcId, sfh::Selector, sfh::ObjcId, std::int32_t);
    std::bit_cast<ButtonFn>(methods[4].implementation)(
        nullptr, fake_selector("setTitle:forState:"), as_object("Cancel"), 4);
    SFH_REQUIRE(seen_string() == "\xe5\x8f\x96\xe6\xb6\x88" && seen_number == 4);

    const auto locale_object = as_object("locale");
    SFH_REQUIRE(invoke_format(2, locale_object, "DAY %d", 7) != nullptr);
    SFH_REQUIRE(seen_string() == "\xe7\xac\xac %d \xe5\xa4\xa9");
    SFH_REQUIRE(seen_locale == locale_object && seen_number == 7);
    SFH_REQUIRE(invoke_format(2, locale_object,
        "Enter this spell name at the start of\nPart %d to continue any of your saved adventures.", 4) != nullptr);
    SFH_REQUIRE(seen_string() == "在第%d部开篇输入此法术名，\n即可继续你已保存的任意冒险进度。" && seen_number == 4);
    SFH_REQUIRE(methods[7].implementation == imp(&original_format));

    locale.set_mode(sfh::LocaleMode::en);
    const auto before = utf8_calls;
    invoke_setter(3, "Cancel");
    SFH_REQUIRE(seen_string() == "Cancel");
    SFH_REQUIRE(invoke_format(2, locale_object, "DAY %d", 8) != nullptr);
    SFH_REQUIRE(seen_string() == "DAY %d" && seen_number == 8 && utf8_calls == before);

    gate.disable();
    SFH_REQUIRE(transaction.rollback());
    SFH_REQUIRE(gate.wait_idle(1000));
    hook.retire_after_rollback();
    SFH_REQUIRE(methods[2].implementation == imp(&original_format));
    SFH_REQUIRE(methods[4].implementation == imp(&original_button));
}

SFH_TEST(ui_text_perf_1m_formats) {
    TempDirectory directory;
    directory.write_dictionary(dictionary_tsv);
    const auto api = fake_api();
    constant_fixture = true;
    sfh::RuntimeBridge bridge(api);
    sfh::HookGate gate;
    sfh::UiTextHookState hook(api, directory.root, false, nullptr);
    SFH_REQUIRE(hook.prepare(bridge, gate));
    sfh::HookTransaction transaction(api);
    SFH_REQUIRE(hook.stage(transaction));
    transaction.commit();
    gate.enable();
    SFH_REQUIRE(invoke_format(2, nullptr, constant_hit, 7) != nullptr);
    SFH_REQUIRE(seen_string() == "\xe7\xac\xac %d \xe5\xa4\xa9");
    SFH_REQUIRE(invoke_format(2, nullptr, constant_miss, 7) != nullptr);
    SFH_REQUIRE(seen_string() == "TRY %d");
    for (const auto* text : {constant_hit, constant_miss}) {
        const auto calls_before = utf8_calls;
        const auto start = std::chrono::steady_clock::now();
        for (unsigned i = 0; i < 1000000; ++i) (void)invoke_format(2, nullptr, text, 7);
        const auto elapsed = std::chrono::steady_clock::now() - start;
        std::printf("PERF UI %s 1m: %.3f ms, %d UTF8String calls\n", text,
                    std::chrono::duration<double, std::milli>(elapsed).count(),
                    utf8_calls - calls_before);
    }
    gate.disable();
    SFH_REQUIRE(transaction.rollback());
    SFH_REQUIRE(gate.wait_idle(1000));
    hook.retire_after_rollback();
}

SFH_TEST(ui_text_skips_only_methods_with_mismatched_abi) {
    TempDirectory directory;
    directory.write_dictionary(dictionary_tsv);
    const auto api = fake_api();
    methods[2].encoding = "@16@0:4@8*12";
    methods[3].encoding = "v16@0:4@8i12";
    methods[attributed_setter].encoding = "v16@0:4@8i12";
    const auto originals = methods;
    for (std::size_t index = dice_option_method; index <= dice_verb_method; ++index) {
        methods[index].encoding = "@8@0:4";
    }
    sfh::RuntimeBridge bridge(api);
    sfh::HookGate gate;
    sfh::UiTextHookState hook(api, directory.root, false, nullptr);
    SFH_REQUIRE(hook.prepare(bridge, gate));
    sfh::HookTransaction transaction(api);
    SFH_REQUIRE(hook.stage(transaction));
    gate.enable();
    SFH_REQUIRE(methods[2].implementation == imp(&original_format));
    SFH_REQUIRE(methods[3].implementation == imp(&original_setter));
    SFH_REQUIRE(methods[7].implementation == imp(&original_format));
    SFH_REQUIRE(methods[attributed_setter].implementation == imp(&original_attributed));
    for (std::size_t index = dice_option_method; index <= dice_verb_method; ++index) {
        SFH_REQUIRE(methods[index].implementation == originals[index].implementation);
    }
    invoke_setter(6, "Cancel");
    SFH_REQUIRE(seen_string() == "\xe5\x8f\x96\xe6\xb6\x88");
    gate.disable();
    SFH_REQUIRE(transaction.rollback());
    SFH_REQUIRE(gate.wait_idle(1000));
    hook.retire_after_rollback();
}

SFH_TEST(ui_text_falls_back_to_nsstring_when_placeholder_lacks_initializer) {
    TempDirectory directory;
    directory.write_dictionary(dictionary_tsv);
    const auto api = fake_api();
    methods[2].owner = {};
    sfh::RuntimeBridge bridge(api);
    sfh::HookGate gate;
    sfh::UiTextHookState hook(api, directory.root, false, nullptr);
    SFH_REQUIRE(hook.prepare(bridge, gate));
    sfh::HookTransaction transaction(api);
    SFH_REQUIRE(hook.stage(transaction));
    gate.enable();
    SFH_REQUIRE(invoke_format(7, nullptr, "DAY %d", 5) != nullptr);
    SFH_REQUIRE(seen_string() == "\xe7\xac\xac %d \xe5\xa4\xa9" && seen_number == 5);
    gate.disable();
    SFH_REQUIRE(transaction.rollback());
    SFH_REQUIRE(gate.wait_idle(1000));
    hook.retire_after_rollback();
}

SFH_TEST(ui_text_failed_stage_restores_its_methods_only) {
    TempDirectory directory;
    directory.write_dictionary(dictionary_tsv);
    const auto api = fake_api();
    fail_attributed_stage = true;
    sfh::RuntimeBridge bridge(api);
    sfh::HookGate gate;
    sfh::UiTextHookState hook(api, directory.root, false, nullptr);
    SFH_REQUIRE(hook.prepare(bridge, gate));
    sfh::OriginalImpSlot earlier;
    sfh::HookTransaction transaction(api);
    const auto unrelated = reinterpret_cast<sfh::ObjcMethod>(&methods[7]);
    SFH_REQUIRE(transaction.stage(unrelated, methods[7].encoding, imp(&original_format),
                                  earlier) != nullptr);
    SFH_REQUIRE(!hook.stage(transaction));
    SFH_REQUIRE(transaction.checkpoint() == 1);
    SFH_REQUIRE(methods[2].implementation == imp(&original_format));
    SFH_REQUIRE(methods[3].implementation == imp(&original_setter));
    SFH_REQUIRE(methods[4].implementation == imp(&original_button));
    SFH_REQUIRE(methods[5].implementation == imp(&original_setter));
    SFH_REQUIRE(methods[6].implementation == imp(&original_setter));
    SFH_REQUIRE(methods[attributed_setter].implementation == imp(&original_attributed));
    SFH_REQUIRE(transaction.rollback());
    SFH_REQUIRE(gate.wait_idle(1000));
    hook.retire_after_rollback();
}

SFH_TEST(ui_text_capture_appends_only_distinct_visible_ascii_misses) {
    TempDirectory directory;
    const auto api = fake_api();
    sfh::RuntimeBridge bridge(api);
    sfh::HookGate gate;
    sfh::UiTextHookState hook(api, directory.root, true, nullptr);
    SFH_REQUIRE(hook.prepare(bridge, gate));
    sfh::HookTransaction transaction(api);
    SFH_REQUIRE(hook.stage(transaction));
    gate.enable();
    for (const auto text : {"New button", "New button", "*** debug", "Line\nbreak", "42",
                            "\xe5\x8f\x96\xe6\xb6\x88", "OK"}) {
        invoke_setter(3, text);
        SFH_REQUIRE(seen_string() == text);
    }
    const std::string long_text(241, 'A');
    invoke_setter(3, long_text.c_str());
    std::ifstream input(directory.root / L"ui-untranslated.txt");
    const std::string captured{std::istreambuf_iterator<char>{input}, {}};
    SFH_REQUIRE(captured == "New button\nOK\n");
    gate.disable();
    SFH_REQUIRE(transaction.rollback());
    SFH_REQUIRE(gate.wait_idle(1000));
    hook.retire_after_rollback();
}

SFH_TEST(ui_text_attributed_translates_copy_preserves_style_and_reuses_cache) {
    UiTextHookFixture fixture;
    constant_fixture = true;
    attributed.original = {as_object(constant_cancel), 17, 31, 42};
    const auto input = reinterpret_cast<sfh::ObjcId>(&attributed.original);
    const auto copy = reinterpret_cast<sfh::ObjcId>(&attributed.copy);

    invoke_attributed_setter(input);
    SFH_REQUIRE(attributed.seen == input && attributed.reads == 0);
    fixture.gate.enable();
    for (unsigned count : {1u, 2u}) {
        invoke_attributed_setter(input);
        SFH_REQUIRE(attributed.seen == copy);
        SFH_REQUIRE(std::string_view(reinterpret_cast<const char*>(attributed.seen_value.plain)) ==
                    "\xe5\x8f\x96\xe6\xb6\x88");
        SFH_REQUIRE(attributed.seen_value.font == 17 && attributed.seen_value.color == 31 &&
                    attributed.seen_value.paragraph_style == 42);
        SFH_REQUIRE(attributed.original.plain == as_object(constant_cancel));
        SFH_REQUIRE(attributed.replaced_range.location == 0 && attributed.replaced_range.length == 6);
        SFH_REQUIRE(attributed.copies == count && attributed.replacements == count &&
                    attributed.releases == count && attributed.releases_at_forward == count - 1);
        SFH_REQUIRE(utf8_calls == 1 && retained_strings.size() == 1);
    }

    fixture.locale.set_mode(sfh::LocaleMode::en);
    invoke_attributed_setter(input);
    SFH_REQUIRE(attributed.seen == input && attributed.reads == 2 && utf8_calls == 1);
    fixture.locale.set_mode(sfh::LocaleMode::zh);
    invoke_attributed_setter(nullptr);
    SFH_REQUIRE(attributed.seen == nullptr && attributed.reads == 2);
}

SFH_TEST(ui_text_attributed_uses_utf16_range_and_forwards_reentrant_setter) {
    UiTextHookFixture fixture;
    fixture.gate.enable();
    attributed.original = {as_object("A\xf0\x9f\x98\x80"), 1, 2, 3};
    const auto input = reinterpret_cast<sfh::ObjcId>(&attributed.original);
    attributed.reenter_on_read = true;
    invoke_attributed_setter(input);
    SFH_REQUIRE(attributed.nested_seen == input && attributed.forwards == 2);
    SFH_REQUIRE(attributed.reads == 1 && attributed.copies == 1 && attributed.releases == 1);
    SFH_REQUIRE(attributed.replaced_range.location == 0 && attributed.replaced_range.length == 3);
    SFH_REQUIRE(std::string_view(reinterpret_cast<const char*>(attributed.seen_value.plain)) ==
                "\xe6\xac\xa2\xe7\xac\x91");
}

SFH_TEST(ui_text_attributed_falls_back_when_copy_or_replacement_fails) {
    UiTextHookFixture fixture;
    fixture.gate.enable();
    attributed.original.plain = as_object("Cancel");
    const auto input = reinterpret_cast<sfh::ObjcId>(&attributed.original);

    attributed.fail_copy = true;
    invoke_attributed_setter(input);
    SFH_REQUIRE(attributed.seen == input && attributed.copies == 1);
    SFH_REQUIRE(attributed.replacements == 0 && attributed.releases == 0);

    attributed.fail_copy = false;
    methods[replace_characters].encoding = "v16@0:4II8";
    invoke_attributed_setter(input);
    SFH_REQUIRE(attributed.seen == input && attributed.copies == 2);
    SFH_REQUIRE(attributed.replacements == 0 && attributed.releases == 1 &&
                attributed.releases_at_forward == 1);

    methods[replace_characters].encoding = "v20@0:4{_NSRange=II}8@16";
    attributed.fail_replace = true;
    invoke_attributed_setter(input);
    SFH_REQUIRE(attributed.seen == input && attributed.copies == 3);
    SFH_REQUIRE(attributed.replacements == 1 && attributed.releases == 2 &&
                attributed.releases_at_forward == 2);
    SFH_REQUIRE(attributed.original.plain == as_object("Cancel") && attributed.forwards == 3);
}

SFH_TEST(ui_text_attributed_captures_visible_misses_once_and_forwards_original) {
    UiTextHookFixture fixture(true);
    fixture.gate.enable();
    attributed.original.plain = as_object("Unknown label");
    const auto input = reinterpret_cast<sfh::ObjcId>(&attributed.original);
    invoke_attributed_setter(input);
    invoke_attributed_setter(input);
    SFH_REQUIRE(attributed.seen == input && attributed.forwards == 2 && attributed.copies == 0);

    std::ifstream output(fixture.directory.root / L"ui-untranslated.txt");
    const std::string captured{std::istreambuf_iterator<char>{output}, {}};
    SFH_REQUIRE(captured == "Unknown label\n");
}

SFH_TEST(ui_text_translates_format_object_args_padded_buttons_tooltips_and_composers) {
    TempDirectory directory;
    directory.write_dictionary(
        "exact\tBrilliant boxing!\t精湛的拳法！\n"
        "exact\tTry Again\t重试\n"
        "exact\t Share\t分享\n"
        "exact\tA prayer to your spirit will heal you.\t向你的守灵祈祷可治愈伤势。\n"
        "exact\tClick your character to continue\t点击你的角色以继续\n"
        "exact\tRequires \t需要\n"
        "exact\tGodless\t无神庇佑\n"
        "exact\tThe round is yours!\t本回合你赢了！\n"
        "exact\t all four parts of \t全四部的\n"
        "format\t<br><i>%@ stamina lost. %@</i>\t<br><i>损失了%@点体力。%@</i>\n"
        "format\t (Game +%d)\t（新游戏+%d）\n"
        "format\t%2$@ %1$d\t%2$@ %1$d号\n");
    const auto api = fake_api();
    constant_fixture = true;
    extended_format_capture = true;
    sfh::RuntimeBridge bridge(api);
    sfh::HookGate gate;
    sfh::UiTextHookState hook(api, directory.root, false, nullptr);
    SFH_REQUIRE(hook.prepare(bridge, gate));
    sfh::HookTransaction transaction(api);
    SFH_REQUIRE(hook.stage(transaction));
    transaction.commit();
    gate.enable();

    // 1. Format string with NSNumber + translated NSString %@ arg (Brilliant boxing!)
    SFH_REQUIRE(invoke_format(2, nullptr, "<br><i>%@ stamina lost. %@</i>",
                              as_object(number_marker), as_object("Brilliant boxing!")) != nullptr);
    SFH_REQUIRE(seen_string() == "<br><i>损失了%@点体力。%@</i>");
    SFH_REQUIRE(seen_arg0 == as_object(number_marker));
    SFH_REQUIRE(std::string_view(reinterpret_cast<const char*>(seen_arg1)) == "精湛的拳法！");

    // 2. Positional format (%2$@ %1$d)
    SFH_REQUIRE(invoke_format(2, nullptr, "%2$@ %1$d", 3, as_object("Try Again")) != nullptr);
    SFH_REQUIRE(seen_number == 3);
    SFH_REQUIRE(std::string_view(reinterpret_cast<const char*>(seen_arg0)) == "重试");

    // 3. UI composition formats (" %@ " for roundRectButton, "%@ %@" for SpiritViewController)
    SFH_REQUIRE(invoke_format(2, nullptr, " %@ ", as_object("Try Again")) != nullptr);
    SFH_REQUIRE(seen_string() == " %@ ");
    SFH_REQUIRE(std::string_view(reinterpret_cast<const char*>(seen_arg0)) == "重试");

    SFH_REQUIRE(invoke_format(2, nullptr, "%@ %@",
                              as_object("A prayer to your spirit will heal you."),
                              as_object("Brilliant boxing!")) != nullptr);
    SFH_REQUIRE(std::string_view(reinterpret_cast<const char*>(seen_arg0)) == "向你的守灵祈祷可治愈伤势。");
    SFH_REQUIRE(std::string_view(reinterpret_cast<const char*>(seen_arg1)) == "精湛的拳法！");

    // 4. AP_Button space-padded fallback + exact spaced match (" Share")
    using ButtonFn = void (*)(sfh::ObjcId, sfh::Selector, sfh::ObjcId, std::int32_t);
    std::bit_cast<ButtonFn>(methods[4].implementation)(
        nullptr, fake_selector("setTitle:forState:"), as_object(" Try Again "), 0);
    SFH_REQUIRE(seen_string() == " 重试 ");
    std::bit_cast<ButtonFn>(methods[4].implementation)(
        nullptr, fake_selector("setTitle:forState:"), as_object(" Share"), 0);
    SFH_REQUIRE(seen_string() == "分享");

    // 5. TooltipView initWithString:hasDownWidget: & GSAttributedString / GSMutableAttributedString init
    using TooltipFn = sfh::ObjcId (*)(sfh::ObjcId, sfh::Selector, sfh::ObjcId, std::int32_t);
    std::bit_cast<TooltipFn>(methods[tooltip_init_method].implementation)(
        as_object("tip"), fake_selector("initWithString:hasDownWidget:"),
        as_object("Click your character to continue"), 1);
    SFH_REQUIRE(seen_string() == "点击你的角色以继续" && seen_number == 1);

    using AttrInitFn = sfh::ObjcId (*)(sfh::ObjcId, sfh::Selector, sfh::ObjcId, sfh::ObjcId);
    std::bit_cast<AttrInitFn>(methods[gsmut_attr_init_method].implementation)(
        as_object("attr"), fake_selector("initWithString:attributes:"), as_object("Requires "), nullptr);
    SFH_REQUIRE(seen_string() == "需要");

    // 6. GSMutableString appendFormat:
    using AppendFmtFn = void (*)(sfh::ObjcId, sfh::Selector, sfh::ObjcId, ...);
    appended_buffer.clear();
    std::bit_cast<AppendFmtFn>(methods[gsmut_append_fmt].implementation)(
        as_object("mutstr"), fake_selector("appendFormat:"), as_object(" (Game +%d)"), 2);
    SFH_REQUIRE(appended_buffer == "（新游戏+%d）" && seen_number == 2);

    // 7. NSString stringByAppendingFormat: (UI format translates self; non-UI format leaves self alone)
    using AppendCopyFmtFn = sfh::ObjcId (*)(sfh::ObjcId, sfh::Selector, sfh::ObjcId, ...);
    std::bit_cast<AppendCopyFmtFn>(methods[ns_append_fmt].implementation)(
        as_object("Godless"), fake_selector("stringByAppendingFormat:"), as_object(" (Game +%d)"), 3);
    SFH_REQUIRE(std::string_view(reinterpret_cast<const char*>(seen_receiver)) == "无神庇佑");
    std::bit_cast<AppendCopyFmtFn>(methods[ns_append_fmt].implementation)(
        as_object("The round is yours!"), fake_selector("stringByAppendingFormat:"),
        as_object(" %@"), as_object("Brilliant boxing!"));
    SFH_REQUIRE(std::string_view(reinterpret_cast<const char*>(seen_receiver)) == "本回合你赢了！");
    SFH_REQUIRE(std::string_view(reinterpret_cast<const char*>(seen_arg0)) == "精湛的拳法！");
    std::bit_cast<AppendCopyFmtFn>(methods[ns_append_fmt].implementation)(
        as_object("Godless"), fake_selector("stringByAppendingFormat:"), as_object(".%@"), as_object("Try Again"));
    SFH_REQUIRE(std::string_view(reinterpret_cast<const char*>(seen_receiver)) == "Godless");

    // 8. Scoped NSMutableString appendString: (only active inside AdventureSheet initialSummaryText)
    using SetterFn = void (*)(sfh::ObjcId, sfh::Selector, sfh::ObjcId);
    appended_buffer.clear();
    std::bit_cast<SetterFn>(methods[mut_append_str_method].implementation)(
        as_object("mutstr"), fake_selector("appendString:"), as_object(" all four parts of "));
    SFH_REQUIRE(appended_buffer == " all four parts of ");

    appended_buffer.clear();
    using NoArgFn = sfh::ObjcId (*)(sfh::ObjcId, sfh::Selector);
    std::bit_cast<NoArgFn>(methods[adv_initial_summary_method].implementation)(
        as_object("sheet"), fake_selector("initialSummaryText"));
    SFH_REQUIRE(appended_buffer == "全四部的");

    gate.disable();
    SFH_REQUIRE(transaction.rollback());
    SFH_REQUIRE(gate.wait_idle(1000));
    hook.retire_after_rollback();
}

SFH_TEST(ui_text_reverse_maps_dice_options_and_restores_each_dice_hook) {
    {
        UiTextHookFixture fixture(false, dice_dictionary_tsv);
        fixture.gate.enable();
        struct Choice { const char* text; const char* key; };
        constexpr Choice choices[]{
            {"掷骰子", "Roll dice"}, {"再次掷骰子", "Roll dice again"},
            {"叫点3个四点", "Bid"}, {"开盅！", "Call!"}, {"开盅看骰", "Reveal dice"}, {"继续", "Continue"},
        };
        for (const auto& choice : choices) {
            invoke_setter(dice_option_method, choice.text);
            SFH_REQUIRE(object_string(seen_text) == choice.key);
        }
        const auto* english = "Bid three fours";
        invoke_setter(dice_option_method, english);
        SFH_REQUIRE(seen_text == as_object(english));

        fixture.locale.set_mode(sfh::LocaleMode::en);
        invoke_setter(dice_option_method, choices[0].text);
        SFH_REQUIRE(seen_text == as_object(choices[0].text));
    }
    SFH_REQUIRE(methods[dice_option_method].implementation == imp(&original_setter));
    SFH_REQUIRE(methods[alert_button_title_method].implementation == imp(&original_alert_button_title));
    SFH_REQUIRE(methods[dice_dialogue_method].implementation == imp(&original_dice_dialogue));
    SFH_REQUIRE(methods[dice_value_method].implementation == imp(&original_dice_value));
    SFH_REQUIRE(methods[dice_verb_method].implementation == imp(&original_dice_verb));
}

SFH_TEST(ui_text_reverse_maps_alert_button_title_using_first_tsv_row) {
    UiTextHookFixture fixture(false, dice_dictionary_tsv);
    fixture.gate.enable();
    using Fn = sfh::ObjcId (*)(sfh::ObjcId, sfh::Selector, std::int32_t);
    const auto title_at = std::bit_cast<Fn>(methods[alert_button_title_method].implementation);
    const auto selector = fake_selector("buttonTitleAtIndex:");
    const auto alert = as_object("alert");
    SFH_REQUIRE(object_string(title_at(alert, selector, 0)) == "Cancel" && seen_number == 0);
    SFH_REQUIRE(object_string(title_at(alert, selector, 1)) == "未知按钮" && seen_number == 1);
    fixture.locale.set_mode(sfh::LocaleMode::en);
    SFH_REQUIRE(object_string(title_at(alert, selector, 0)) == "取消" && seen_number == 0);
}

SFH_TEST(ui_text_extracts_and_appends_dice_dialogue_with_punctuation) {
    UiTextHookFixture fixture;
    fixture.gate.enable();
    using Fn = sfh::ObjcId (*)(sfh::ObjcId, sfh::Selector, sfh::ObjcId, std::int32_t, sfh::ObjcId);
    const auto process = std::bit_cast<Fn>(methods[dice_dialogue_method].implementation);
    const auto selector = fake_selector("processDiceDialogue:creatingDialogue:appending:");
    const auto dice = as_object("dice");
    const auto call = [&](const char* text, std::int32_t creating, const char* append) {
        return process(dice, selector, as_object(text), creating, as_object(append));
    };
    const auto* monk = "“我就是你眼前看到的这样，”僧人正色答道，“一介卑微的僧人罢了。”";
    SFH_REQUIRE(object_string(call(monk, 1, nullptr)) == "我就是你眼前看到的这样，一介卑微的僧人罢了。");
    SFH_REQUIRE(object_string(call("僧人说：'轮到我了,' 又说‘请开盅！’", 1, "")) == "轮到我了,请开盅！");
    SFH_REQUIRE(object_string(call("僧人移开骰盅。", 0, "叫点3个四点")) == "僧人移开骰盅。“叫点3个四点。”");
    SFH_REQUIRE(object_string(call("僧人说：'轮到我了,'", 0, "叫点3个四点")) == "僧人说：'轮到我了。叫点3个四点。'");
    SFH_REQUIRE(object_string(call("僧人说：“准备好了！”", 0, "开盅！")) == "僧人说：“准备好了！开盅！”");
    SFH_REQUIRE(call(monk, 0, nullptr) == as_object(monk));
    SFH_REQUIRE(call(monk, 0, "") == as_object(monk));

    const auto* english = "'My turn,' the monk said.";
    const auto* append = "Bid three fours";
    SFH_REQUIRE(call(english, 1, append) == dice);
    SFH_REQUIRE(seen_text == as_object(english) && seen_number == 1 && seen_arg0 == as_object(append));
    fixture.locale.set_mode(sfh::LocaleMode::en);
    SFH_REQUIRE(call(monk, 0, append) == dice);
    SFH_REQUIRE(seen_text == as_object(monk) && seen_number == 0 && seen_arg0 == as_object(append));
}

SFH_TEST(ui_text_localizes_dice_values_and_forwards_out_of_range_values) {
    UiTextHookFixture fixture;
    fixture.gate.enable();
    using Fn = sfh::ObjcId (*)(sfh::ObjcId, sfh::Selector, std::int32_t, std::int32_t);
    const auto value_string = std::bit_cast<Fn>(methods[dice_value_method].implementation);
    const auto selector = fake_selector("diceValueString:asPlural:");
    const auto dice = as_object("dice");
    constexpr const char* faces[]{"一点", "二点", "三点", "四点"};
    for (std::int32_t value = 1; value <= 4; ++value) {
        for (const auto plural : {0, 1}) {
            SFH_REQUIRE(object_string(value_string(dice, selector, value, plural)) == faces[value - 1]);
        }
    }
    for (const auto value : {0, 5}) {
        SFH_REQUIRE(value_string(dice, selector, value, 1) == dice && seen_number == value);
        SFH_REQUIRE(object_string(seen_arg0) == "plural");
    }
    fixture.locale.set_mode(sfh::LocaleMode::en);
    SFH_REQUIRE(value_string(dice, selector, 1, 0) == dice && seen_number == 1);
    SFH_REQUIRE(object_string(seen_arg0) == "singular");
}

SFH_TEST(ui_text_omits_dice_verb_in_chinese) {
    UiTextHookFixture fixture;
    fixture.gate.enable();
    using Fn = sfh::ObjcId (*)(sfh::ObjcId, sfh::Selector, std::int32_t);
    const auto verb = std::bit_cast<Fn>(methods[dice_verb_method].implementation);
    const auto selector = fake_selector("areOrIs:");
    const auto dice = as_object("dice");
    SFH_REQUIRE(object_string(verb(dice, selector, 1)).empty());
    SFH_REQUIRE(object_string(verb(dice, selector, 2)).empty());
    fixture.locale.set_mode(sfh::LocaleMode::en);
    SFH_REQUIRE(object_string(verb(dice, selector, 1)) == "is");
    SFH_REQUIRE(object_string(verb(dice, selector, 2)) == "are");
}

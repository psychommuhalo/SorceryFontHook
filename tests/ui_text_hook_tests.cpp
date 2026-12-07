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
    "NXConstantString"};
const std::string_view selectors[]{
    "UTF8String", "stringWithUTF8String:", "initWithFormat:locale:arguments:", "setText:",
    "setTitle:forState:", "setTitle:", "setMessage:", "retain", "release"};

std::array<Method, 11> methods{};
sfh::ObjcId seen_text{};
sfh::ObjcId seen_locale{};
int seen_number{};
int utf8_calls{};
bool fail_message_stage{};
std::string replacement;
std::set<std::string> retained_strings;
alignas(8) char constant_hit[] = "DAY %d";
alignas(8) char constant_miss[] = "TRY %d";
bool constant_fixture{};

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

sfh::ObjcId original_format(sfh::ObjcId self, sfh::Selector, sfh::ObjcId text,
                            sfh::ObjcId locale, std::va_list arguments) {
    seen_text = text;
    seen_locale = locale;
    seen_number = va_arg(arguments, int);
    return self;
}

void original_setter(sfh::ObjcId, sfh::Selector, sfh::ObjcId text) {
    seen_text = text;
}

void original_button(sfh::ObjcId self, sfh::Selector selector, sfh::ObjcId text, std::int32_t state) {
    original_setter(self, selector, text);
    seen_number = state;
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
    if (constant_fixture && (object == reinterpret_cast<sfh::ObjcId>(constant_hit) ||
                             object == reinterpret_cast<sfh::ObjcId>(constant_miss))) {
        return fake_class("NXConstantString");
    }
    return fake_class(object == reinterpret_cast<sfh::ObjcId>(fake_class("NSString"))
                          ? "NSStringMeta" : "NSString");
}

sfh::ObjcMethod fake_method(sfh::ObjcClass owner, sfh::Selector selector) {
    const auto name = *reinterpret_cast<const std::string_view*>(selector);
    if (!constant_fixture && (name == "retain" || name == "release")) return nullptr;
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
    if (fail_message_stage && entry.selector == "setMessage:" &&
        replacement_imp != imp(&original_setter)) return nullptr;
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
        {"NSString", "release", "v8@0:4", imp(&release)},
    }};
    fail_message_stage = false;
    constant_fixture = false;
    retained_strings.clear();
    seen_text = seen_locale = nullptr;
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

constexpr auto dictionary_json = R"({
    "schema":"sorcery-ui-strings/v1",
    "exact":{"Cancel":"\u53d6\u6d88"},
    "format":{"DAY %d":"\u7b2c %d \u5929"}
})";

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
    void write_dictionary(std::string_view json) const {
        std::ofstream output(root / L"localization" / L"ui-strings.json", std::ios::binary);
        SFH_REQUIRE(static_cast<bool>(output << json));
    }
    std::filesystem::path root;
};

sfh::ObjcId as_object(const char* text) {
    return reinterpret_cast<sfh::ObjcId>(const_cast<char*>(text));
}

std::string_view seen_string() {
    return reinterpret_cast<const char*>(seen_text);
}

void invoke_setter(std::size_t index, const char* text) {
    using SetterFn = void (*)(sfh::ObjcId, sfh::Selector, sfh::ObjcId);
    std::bit_cast<SetterFn>(methods[index].implementation)(
        nullptr, fake_selector(methods[index].selector.data()), as_object(text));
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

}

SFH_TEST(ui_text_skips_missing_empty_and_damaged_dictionaries) {
    TempDirectory directory;
    const auto api = fake_api();
    sfh::RuntimeBridge bridge(api);
    sfh::HookGate gate;
    SFH_REQUIRE(!sfh::UiTextHookState(api, directory.root, false, nullptr).prepare(bridge, gate));
    for (const auto json : {
            "{",
            R"({"schema":"unknown","exact":{"Cancel":"OK"},"format":{}})",
            R"({"schema":"sorcery-ui-strings/v1","exact":{"Cancel":"OK"},"format":[]})",
            R"({"schema":"sorcery-ui-strings/v1","exact":{},"format":{}})"}) {
        directory.write_dictionary(json);
        SFH_REQUIRE(!sfh::UiTextHookState(api, directory.root, false, nullptr).prepare(bridge, gate));
    }
}

SFH_TEST(ui_text_replaces_exact_setters_and_format_before_forwarding_arguments) {
    TempDirectory directory;
    directory.write_dictionary(dictionary_json);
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
    using ButtonFn = void (*)(sfh::ObjcId, sfh::Selector, sfh::ObjcId, std::int32_t);
    std::bit_cast<ButtonFn>(methods[4].implementation)(
        nullptr, fake_selector("setTitle:forState:"), as_object("Cancel"), 4);
    SFH_REQUIRE(seen_string() == "\xe5\x8f\x96\xe6\xb6\x88" && seen_number == 4);

    const auto locale_object = as_object("locale");
    SFH_REQUIRE(invoke_format(2, locale_object, "DAY %d", 7) != nullptr);
    SFH_REQUIRE(seen_string() == "\xe7\xac\xac %d \xe5\xa4\xa9");
    SFH_REQUIRE(seen_locale == locale_object && seen_number == 7);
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
    directory.write_dictionary(dictionary_json);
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
    directory.write_dictionary(dictionary_json);
    const auto api = fake_api();
    methods[2].encoding = "@16@0:4@8*12";
    methods[3].encoding = "v16@0:4@8i12";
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
    invoke_setter(6, "Cancel");
    SFH_REQUIRE(seen_string() == "\xe5\x8f\x96\xe6\xb6\x88");
    gate.disable();
    SFH_REQUIRE(transaction.rollback());
    SFH_REQUIRE(gate.wait_idle(1000));
    hook.retire_after_rollback();
}

SFH_TEST(ui_text_falls_back_to_nsstring_when_placeholder_lacks_initializer) {
    TempDirectory directory;
    directory.write_dictionary(dictionary_json);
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
    directory.write_dictionary(dictionary_json);
    const auto api = fake_api();
    fail_message_stage = true;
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

#include "sfh/ui_text_hook.h"
#include "sfh/locale.h"
#include "test_framework.h"
#include "test_objc_stub.h"
#include "sfh/hook_slot.h"

#include <cstdarg>
#include <fstream>
#include <set>
#include <optional>
#include <stdexcept>

namespace {
using namespace sfh;

constexpr auto dictionary =
    "exact\tCancel\t取消\n"
    "exact\tAbort\t取消\n"
    "exact\tRoll dice\t掷骰子\n"
    "exact\tRoll dice again\t再次掷骰子\n"
    "exact\tCall!\t开盅！\n"
    "exact\tReveal dice\t开盅看骰\n"
    "exact\tContinue\t继续\n"
    "format\tBid %@\t叫点%@\n"
    "exact\tA😀\t欢笑\n"
    "exact\tView items\\n\t查看物品\\n\n"
    "exact\tA\\tB\\r\\\\n\tC\\tD\\r\\\\n\r\n"
    "exact\tNo\t否\n"
    "exact\tPerfect punch-up!\t漂亮的对拳！\n"
    "exact\tBrilliant boxing!\t精湛的拳法！\n"
    "exact\tBridge\t桥\n"
    "exact\tStart\t起点\n"
    "exact\tTitle\t题目\n"
    "format\tResult %@\t结果%@\n"
    "format\t / %@\t／%@\n"
    "format\tDAY %d\t第 %d 天\n"
    "format\t%2$@ %1$d\t%2$@ %1$d号\n"
    "format\t<br><i>%@ stamina lost. %@</i>\t<br><i>损失了%@点体力。%@</i>\n";

struct View {
    ObjcId first{}, second{}, parent{}, category{}, names{}, category_view{};
    ObjcId spell_name{};
    int updates{}, layouts{};
    bool destroyed{};
};
struct Range { unsigned start, length; };
struct RichText { ObjcId plain; int font, color, paragraph; };
ObjcId id(auto& value) { return reinterpret_cast<ObjcId>(&value); }
View& view(ObjcId value) { return *reinterpret_cast<View*>(value); }
const std::string& bytes(ObjcId value) { return *reinterpret_cast<const std::string*>(value); }
constexpr auto format_name = "initWithFormat:locale:arguments:";
constexpr auto choice_name = "diceGameViewDidChooseOption:";
constexpr auto dialogue_name = "processDiceDialogue:creatingDialogue:appending:";

struct UiFixture {
    static inline UiFixture* active{};
    test::StubRuntime runtime;
    RuntimeApi api = runtime.api();
    RuntimeBridge bridge{api};
    HookGate gate;
    HookTransaction transaction{api};
    std::filesystem::path directory = std::filesystem::temp_directory_path() /
        (L"sfh-ui-" + std::to_wstring(GetCurrentProcessId()));
    LocaleState locale{{}};
    SharedDeallocHub labels;
    ObjcClass root = runtime.add_class("NSObject");
    ObjcClass strings = runtime.add_class("NSString", root);
    ObjcClass constants = runtime.add_class("NXConstantString", strings);
    ObjcClass dict = runtime.add_class("NSDictionary", root);
    std::set<std::string> pool;
    std::map<ObjcId, int> refs;
    View plain, rich, buttons, dialog, game, box, speech, options, story, receiver;
    View parameters, monk_en, monk_zh, inventory, book, keys, spells_en, spells_zh;
    std::map<ObjcId, std::map<ObjcId, ObjcId>> entries;
    std::string buffer;
    RichText original{}, copy{};
    Range range{};
    bool fail_copy{}, fail_replace{};
    int reads{}, number{};
    ObjcId seen_locale{}, seen_format{}, argument{}, extra{};
    std::vector<std::pair<ObjcMethod, Imp>> originals;
    std::optional<UiTextHookState> hooks;

    ObjcId text(std::string value) {
        const auto& entry = *pool.insert(std::move(value)).first;
        auto result = id(const_cast<std::string&>(entry));
        runtime.objects.try_emplace(result, strings);
        return result;
    }

    ObjcClass bind(View& item, const char* name) {
        const auto cls = runtime.add_class(name, root, sizeof(View));
        runtime.objects[id(item)] = cls;
        return cls;
    }

    void method(ObjcClass cls, const char* name, const char* encoding, auto fn) {
        const auto imp = callback_imp(+fn);
        originals.emplace_back(runtime.add_method(cls, name, imp, encoding), imp);
    }

    template<typename Result = void, typename... Args>
    Result send(ObjcId self, const char* name, Args... args) {
        const auto cmd = runtime.selector(name);
        const auto imp = api.objc_msg_lookup(self, cmd);
        SFH_REQUIRE(imp);
        return typed_imp<Result (*)(ObjcId, Selector, Args...)>(imp)(self, cmd, args...);
    }

    template<typename... Args>
    static ObjcId init_text(ObjcId self, Selector, ObjcId value, Args...) {
        view(self).first = value;
        return self;
    }
    static ObjcId get(ObjcId self, Selector) { return view(self).first; }
    static void set(ObjcId self, Selector, ObjcId value) {
        view(self).first = value;
        ++view(self).updates;
    }

    static void append_format(ObjcId, Selector, ObjcId, ...) {}
    static ObjcId append_copy(ObjcId self, Selector, ObjcId, ...) { return self; }

    static ObjcId render(ObjcId, Selector, ObjcId pattern, ObjcId language, std::va_list args) {
        auto& f = *active;
        f.seen_locale = language;
        f.seen_format = pattern;
        const auto& fmt = bytes(pattern);
        if (fmt.find("%d") != fmt.npos || fmt.find("$d") != fmt.npos) {
            f.number = va_arg(args, int);
            if (fmt.find("$@") != fmt.npos) f.argument = va_arg(args, ObjcId);
            return pattern;
        }
        std::string result = fmt;
        for (auto pos = result.find("%@"); pos != result.npos; ) {
            const auto& value = bytes(va_arg(args, ObjcId));
            result.replace(pos, 2, value);
            pos = result.find("%@", pos + value.size());
        }
        return f.text(result);
    }

    ObjcId format(ObjcId language, ObjcId pattern, ...) {
        std::va_list args;
        va_start(args, pattern);
        const auto result = send<ObjcId>(id(receiver), format_name, pattern, language, args);
        va_end(args);
        return result;
    }

    explicit UiFixture(bool native_alert = false, bool placeholder_init = true) {
        active = this;
        SFH_REQUIRE(std::filesystem::create_directory(directory));
        SFH_REQUIRE(std::filesystem::create_directory(directory / L"localization"));
        const auto placeholder = runtime.add_class("GSPlaceholderString", strings);
        runtime.objects[id(receiver)] = placeholder;
        const auto label = bind(plain, "AP_Label");
        runtime.objects[id(rich)] = label;
        const auto button = bind(buttons, "AP_Button");
        const auto alert = bind(dialog, "AP_AlertView");
        bind(story, "ChunkView");
        method(root, "retain", "@8@0:4", [](ObjcId self, Selector) {
            ++active->refs[self];
            return self;
        });
        method(root, "release", "Vv8@0:4", [](ObjcId self, Selector) { --active->refs[self]; });
        method(root, "dealloc", "v8@0:4", [](ObjcId self, Selector) { view(self).destroyed = true; });
        method(root, "layoutIfNeeded", "v8@0:4", [](ObjcId self, Selector) { ++view(self).layouts; });
        method(label, "superview", "@8@0:4", [](ObjcId self, Selector) { return view(self).parent; });
        method(label, "text", "@8@0:4", get);
        method(label, "setText:", "v12@0:4@8", set);
        method(label, "setAttributedText:", "v12@0:4@8", set);
        if (native_alert) {
            runtime.add_ivar(alert, "_header", offsetof(View, first));
            runtime.add_ivar(alert, "_body", offsetof(View, second));
            method(alert, "show", "v8@0:4", [](ObjcId self, Selector) { ++view(self).updates; });
        } else {
            method(alert, "setTitle:", "v12@0:4@8", set);
            method(alert, "setMessage:", "v12@0:4@8", [](ObjcId self, Selector, ObjcId msg) {
                view(self).second = msg;
                ++view(self).updates;
            });
        }
        method(button, "setTitle:forState:", "v16@0:4@8i12", [](ObjcId self, Selector, ObjcId title, int state) {
            (state ? view(self).second : view(self).first) = title;
            active->number = state;
        });
        method(strings, "UTF8String", "r*8@0:4", [](ObjcId self, Selector) {
            ++active->reads;
            return bytes(self).c_str();
        });
        runtime.add_class_method(strings, "stringWithUTF8String:", callback_imp(+[](ObjcId, Selector, const char* s) {
            return active->text(s);
        }), "@12@0:4r*8");
        runtime.add_class_method(strings, "alloc", callback_imp(+[](ObjcId, Selector) {
            return id(active->receiver);
        }), "@8@0:4");
        if (placeholder_init) method(placeholder, format_name, "@20@0:4@8@12*16", render);
        method(strings, format_name, "@20@0:4@8@12*16", render);
        const auto mutable_string = runtime.add_class("GSMutableString", strings);
        runtime.objects[id(buffer)] = mutable_string;
        method(mutable_string, "appendString:", "v12@0:4@8", [](ObjcId, Selector, ObjcId suffix) {
            active->buffer += bytes(suffix);
        });
        method(mutable_string, "setString:", "v12@0:4@8", [](ObjcId, Selector, ObjcId s) { active->buffer = bytes(s); });
        method(mutable_string, "appendFormat:", "v12@0:4@8", append_format);
        method(strings, "stringByAppendingString:", "@12@0:4@8", [](ObjcId self, Selector, ObjcId suffix) {
            return active->text(bytes(self) + bytes(suffix));
        });
        method(strings, "stringByAppendingFormat:", "@12@0:4@8", append_copy);
        const auto attr = runtime.add_class("NSAttributedString", root);
        const auto mutable_attr = runtime.add_class("NSMutableAttributedString", attr);
        runtime.objects[id(original)] = attr;
        runtime.objects[id(copy)] = mutable_attr;
        method(strings, "length", "I8@0:4", [](ObjcId self, Selector) {
            return static_cast<unsigned>(MultiByteToWideChar(CP_UTF8, 0, bytes(self).c_str(), -1, nullptr, 0) - 1);
        });
        method(attr, "string", "@8@0:4", [](ObjcId self, Selector) { return reinterpret_cast<RichText*>(self)->plain; });
        method(attr, "mutableCopy", "@8@0:4", [](ObjcId, Selector) -> ObjcId {
            if (active->fail_copy) return nullptr;
            active->copy = active->original;
            ++active->refs[id(active->copy)];
            return id(active->copy);
        });
        method(mutable_attr, "replaceCharactersInRange:withString:", "v20@0:4{_NSRange=II}8@16",
            [](ObjcId, Selector, Range span, ObjcId s) {
                if (active->fail_replace) throw std::runtime_error("replace");
                active->range = span;
                active->copy.plain = s;
            });
        register_dice(alert);
        register_resources();
    }

    void register_dice(ObjcClass alert) {
        const auto dice = bind(game, "DiceGame");
        const auto info = bind(box, "DiceInfoBox");
        const auto bubble = bind(speech, "DiceDialogueView");
        for (auto* item : {&parameters, &monk_en, &monk_zh}) runtime.objects[id(*item)] = dict;
        entries[id(parameters)][text("opponent")] = text("monk");
        entries[id(monk_en)][text("name")] = text("Monk");
        entries[id(monk_zh)][text("name")] = text("僧人");
        method(bind(options, "DiceGameViewController"), choice_name, "v12@0:4@8", set);
        method(alert, "buttonTitleAtIndex:", "@12@0:4i8", [](ObjcId, Selector, int index) {
            active->number = index;
            return active->text(index == 0 ? "取消" : "未知按钮");
        });
        method(dice, dialogue_name, "@20@0:4@8i12@16", [](ObjcId self, Selector, ObjcId s, int creating, ObjcId bid) {
            active->argument = s;
            active->number = creating;
            active->extra = bid;
            return self;
        });
        method(dice, "diceValueString:asPlural:", "@16@0:4i8i12", [](ObjcId self, Selector, int face, int plural) {
            active->number = face;
            active->argument = active->text(plural ? "plural" : "singular");
            return self;
        });
        method(dice, "areOrIs:", "@12@0:4i8", [](ObjcId, Selector, int count) {
            return active->text(count == 1 ? "is" : "are");
        });
        method(dice, "initWithState:story:parameters:", "@20@0:4@8@12@16", init_text<ObjcId, ObjcId>);
        method(bubble, "initWithText:bid:thinkingText:", "@20@0:4@8@12@16", init_text<ObjcId, ObjcId>);
        method(info, "initWithText:", "@12@0:4@8", init_text<>);
        method(dice, "opponentData", "@8@0:4", get);
        method(dice, "setOpponentData:", "v12@0:4@8", set);
        for (auto cls : {info, bubble}) {
            method(cls, "text", "@8@0:4", get);
            method(cls, "setText:", "v12@0:4@8", set);
        }
    }

    void register_resources() {
        runtime.add_class_method(dict, "dictionaryWithResource:ofType:", callback_imp(+[](
                ObjcId, Selector, ObjcId file, ObjcId type) {
            auto& f = *active;
            if (!type) {
                SFH_REQUIRE(file == f.text("inventory.json") || file == f.text("spellBook.json"));
                auto& resource = file == f.text("inventory.json") ? f.inventory : f.book;
                ++resource.updates;
                return id(resource);
            }
            SFH_REQUIRE(file == f.text("monk") && type == f.text("minjson"));
            return id(f.locale.mode() == LocaleMode::zh ? f.monk_zh : f.monk_en);
        }), "@16@0:4@8@12");
        for (auto name : {"objectForKeyedSubscript:", "objectForKey:"})
            method(dict, name, "@12@0:4@8", [](ObjcId self, Selector, ObjcId key) {
                SFH_REQUIRE(key);
                return active->entries[self][key];
            });
    }

    void write_dictionary(std::string_view tsv) const {
        std::ofstream output(directory / L"localization" / L"ui-strings.tsv", std::ios::binary);
        SFH_REQUIRE(static_cast<bool>(output << tsv));
    }

    void install(LocaleMode start = LocaleMode::zh, bool capture = false) {
        locale.set_mode(start);
        write_dictionary(dictionary);
        hooks.emplace(api, labels, directory, capture, &locale, nullptr);
        SFH_REQUIRE(hooks->prepare(bridge, gate));
        SFH_REQUIRE(hooks->stage(transaction));
        transaction.commit();
        gate.enable();
    }

    void toggle() {
        locale.toggle();
        locale.poll_refresh_on_main_thread();
    }

    ~UiFixture() {
        gate.disable();
        SFH_REQUIRE(transaction.rollback() && gate.wait_idle(1000));
        if (hooks) hooks->retire_after_rollback();
        for (const auto& [method_ptr, original_imp] : originals)
            SFH_REQUIRE(method_ptr->implementation == original_imp);
        std::error_code error;
        std::filesystem::remove_all(directory, error);
    }
};
}

SFH_TEST(ui_text_skips_missing_empty_and_damaged_dictionaries) {
    UiFixture f;
    SFH_REQUIRE(!UiTextHookState(f.api, f.labels, f.directory, false, nullptr, {}).prepare(f.bridge, f.gate));
    for (auto tsv : {"", "unknown\tCancel\tOK", "exact\tCancel\tOK\\x", "exact\tCancel\tOK\nformat\tDAY %d"}) {
        f.write_dictionary(tsv);
        SFH_REQUIRE(!UiTextHookState(f.api, f.labels, f.directory, false, nullptr, {}).prepare(f.bridge, f.gate));
    }
}

SFH_TEST(ui_text_replaces_exact_setters_and_format_before_forwarding_arguments) {
    UiFixture f;
    f.install();
    const auto cancel = f.text("Cancel");
    f.gate.disable();
    f.send(id(f.plain), "setText:", cancel);
    SFH_REQUIRE(f.plain.first == cancel && f.reads == 0);
    f.gate.enable();
    f.send(id(f.plain), "setText:", f.text("View items\n"));
    SFH_REQUIRE(bytes(f.plain.first) == "查看物品\n");
    f.send(id(f.plain), "setText:", f.text("A\tB\r\\n"));
    SFH_REQUIRE(bytes(f.plain.first) == "C\tD\r\\n");
    f.send(id(f.buttons), "setTitle:forState:", cancel, 4);
    SFH_REQUIRE(bytes(f.buttons.second) == "取消" && f.number == 4);
    SFH_REQUIRE(localized_ui_title(f.text("Abort"), LocaleMode::zh) == f.text("取消"));
    SFH_REQUIRE(localized_ui_title(f.text("取消"), LocaleMode::en) == cancel);
    const auto language = f.text("locale");
    const auto day = f.text("DAY %d");
    const auto miss = f.text("TRY %d");
    for (auto pattern : {day, miss}) f.runtime.objects[pattern] = f.constants;
    SFH_REQUIRE(f.format(nullptr, miss, 7) == miss);
    SFH_REQUIRE(f.format(language, day, 7) == f.text("第 %d 天"));
    SFH_REQUIRE(f.seen_locale == language && f.number == 7);
    f.format(language, f.text("%2$@ %1$d"), 3, cancel);
    SFH_REQUIRE(f.number == 3 && f.argument == f.text("取消") && bytes(f.seen_format) == "%2$@ %1$d号");
    SFH_REQUIRE(f.format(nullptr, f.text(" %@ "), cancel) == f.text(" 取消 "));
    f.toggle();
    SFH_REQUIRE(f.buttons.second == cancel && f.number == 4);
    SFH_REQUIRE(f.format(language, day, 8) == day && f.number == 8);
}

SFH_TEST(ui_text_capture_appends_only_distinct_visible_ascii_misses) {
    UiFixture f;
    f.install(LocaleMode::zh, true);
    for (auto s : {"New button", "New button", "*** debug", "Line\nbreak", "42", "取消", "OK"})
        f.send(id(f.plain), "setText:", f.text(s));
    std::ifstream input(f.directory / L"ui-untranslated.txt");
    const std::string captured{std::istreambuf_iterator<char>{input}, {}};
    SFH_REQUIRE(captured == "New button\nOK\n");
}

SFH_TEST(ui_text_live_views_switch_from_english_preserve_attributes_and_forget_dealloc) {
    UiFixture f;
    f.install(LocaleMode::en);
    f.original = {f.text("A😀"), 17, 31, 42};
    f.send(id(f.plain), "setText:", f.text("Cancel"));
    f.send(id(f.rich), "setAttributedText:", id(f.original));
    f.send(id(f.buttons), "setTitle:forState:", f.text(" Cancel "), 0);
    f.send(id(f.buttons), "setTitle:forState:", f.text("Continue"), 1);
    f.locale.set_mode(LocaleMode::zh);
    SFH_REQUIRE(bytes(f.plain.first) == "Cancel" && f.rich.first == id(f.original) && f.plain.layouts == 0);
    f.locale.poll_refresh_on_main_thread();
    SFH_REQUIRE(bytes(f.plain.first) == "取消" && f.plain.layouts == 1);
    SFH_REQUIRE(f.rich.first == id(f.copy) && bytes(f.copy.plain) == "欢笑" && bytes(f.original.plain) == "A😀");
    SFH_REQUIRE(f.copy.font == 17 && f.copy.color == 31 && f.copy.paragraph == 42);
    SFH_REQUIRE(f.range.start == 0 && f.range.length == 3);
    SFH_REQUIRE(bytes(f.buttons.first) == " 取消 " && bytes(f.buttons.second) == "继续");
    f.toggle();
    SFH_REQUIRE(f.rich.first == id(f.original) && bytes(f.buttons.first) == " Cancel ");
    for (auto item : {id(f.buttons), id(f.rich)}) f.send(item, "dealloc");
    f.toggle();
    SFH_REQUIRE(f.rich.destroyed && f.buttons.destroyed && f.rich.layouts == 2 && f.buttons.layouts == 4);
    SFH_REQUIRE(f.refs[id(f.original)] == 0 && f.refs[id(f.copy)] == 0);
    f.plain.parent = id(f.story);
    f.send(id(f.plain), "setText:", f.text("Cancel"));
    SFH_REQUIRE(bytes(f.plain.first) == "Cancel");
    f.plain.parent = nullptr;
    f.toggle();
    SFH_REQUIRE(f.plain.layouts == 3);
}

SFH_TEST(ui_text_attributed_falls_back_when_copy_or_replacement_fails) {
    UiFixture f;
    f.install();
    f.original.plain = f.text("Cancel");
    for (auto* fail : {&f.fail_copy, &f.fail_replace}) {
        *fail = true;
        f.send(id(f.rich), "setAttributedText:", id(f.original));
        SFH_REQUIRE(f.rich.first == id(f.original) && f.refs[id(f.copy)] == 0);
        *fail = false;
    }
}

SFH_TEST(ui_text_provenance_keeps_last_512_pairs_bidirectionally) {
    UiFixture f;
    f.install();
    for (unsigned i = 0; i < 513; ++i)
        remember_ui_pair("Location " + std::to_string(i), "地点 " + std::to_string(i));
    const auto first = f.text("Location 0");
    SFH_REQUIRE(localized_ui_title(first, LocaleMode::zh) == first);
    for (unsigned i = 1; i < 513; ++i) {
        const auto en = f.text("Location " + std::to_string(i));
        const auto zh = f.text("地点 " + std::to_string(i));
        SFH_REQUIRE(localized_ui_title(en, LocaleMode::zh) == zh);
        SFH_REQUIRE(localized_ui_title(zh, LocaleMode::en) == en);
    }
}

SFH_TEST(ui_text_tracks_nested_formats_and_alert_fields_from_both_starting_languages) {
    using Append = void (*)(ObjcId, Selector, ObjcId, ...);
    using AppendCopy = ObjcId (*)(ObjcId, Selector, ObjcId, ...);
    for (auto start : {LocaleMode::en, LocaleMode::zh}) {
        UiFixture f;
        f.install(start);
        const bool zh = start == LocaleMode::zh;
        const auto inner = f.format(nullptr, f.text(zh ? "结果%@" : "Result %@"), f.text(zh ? "桥" : "Bridge"));
        SFH_REQUIRE(inner == f.text(zh ? "结果桥" : "Result Bridge"));
        f.buffer = zh ? "起点" : "Start";
        const auto append = f.runtime.selector("appendFormat:");
        typed_imp<Append>(f.api.objc_msg_lookup(id(f.buffer), append))(id(f.buffer), append, f.text(" %@"), inner);
        SFH_REQUIRE(f.buffer == (zh ? "起点 结果桥" : "Start Result Bridge"));
        const auto title = f.text(zh ? "题目" : "Title");
        const auto cmd = f.runtime.selector("stringByAppendingFormat:");
        const auto result = typed_imp<AppendCopy>(f.api.objc_msg_lookup(title, cmd))(
            title, cmd, f.text(zh ? "／%@" : " / %@"), f.text(f.buffer));
        const auto english = f.text("Title / Start Result Bridge");
        const auto chinese = f.text("题目／起点 结果桥");
        SFH_REQUIRE(result == (zh ? chinese : english));
        f.send(id(f.plain), "setText:", result);
        f.send(id(f.dialog), "setTitle:", result);
        f.send(id(f.dialog), "setMessage:", f.text(zh ? "桥" : "Bridge"));
        f.toggle();
        SFH_REQUIRE(f.plain.first == (zh ? english : chinese) && f.dialog.first == f.plain.first);
        SFH_REQUIRE(f.dialog.second == f.text(zh ? "Bridge" : "桥") && f.dialog.updates == 4);
        f.send(id(f.dialog), "dealloc");
        f.toggle();
        SFH_REQUIRE(f.plain.first == result && f.dialog.updates == 4);
    }
}

SFH_TEST(ui_text_renders_zero_stamina_loss_without_translating_no_as_boolean_and_keeps_bilingual_pair) {
    for (auto start : {LocaleMode::zh, LocaleMode::en}) {
        UiFixture f;
        f.install(start);
        const auto check = [&](const char* loss, const char* suffix, const char* english, const char* chinese) {
            const auto result = f.format(nullptr, f.text("<br><i>%@ stamina lost. %@</i>"), f.text(loss), f.text(suffix));
            SFH_REQUIRE(result == f.text(start == LocaleMode::zh ? chinese : english));
            SFH_REQUIRE(localized_ui_title(f.text(english), LocaleMode::zh) == f.text(chinese));
            SFH_REQUIRE(localized_ui_title(f.text(chinese), LocaleMode::en) == f.text(english));
        };
        check("No", "Perfect punch-up!", "<br><i>No stamina lost. Perfect punch-up!</i>",
              "<br><i>未损失体力。漂亮的对拳！</i>");
        check("3", "Brilliant boxing!", "<br><i>3 stamina lost. Brilliant boxing!</i>",
              "<br><i>损失了3点体力。精湛的拳法！</i>");
        f.locale.set_mode(LocaleMode::zh);
        f.send(id(f.buttons), "setTitle:forState:", f.text("No"), 0);
        SFH_REQUIRE(bytes(f.buttons.first) == "否");
    }
}

SFH_TEST(ui_text_reloads_dice_opponent_before_refreshing_live_dialogue) {
    UiFixture f;
    f.install(LocaleMode::en);
    const ObjcId nil{};
    f.send<ObjcId>(id(f.game), "initWithState:story:parameters:", id(f.monk_en), nil, id(f.parameters));
    f.send<ObjcId>(id(f.box), "initWithText:", f.text("Monk"));
    f.send<ObjcId>(id(f.speech), "initWithText:bid:thinkingText:", f.text("Monk"), nil, nil);
    for (bool zh : {true, false, true}) {
        f.toggle();
        SFH_REQUIRE(f.game.first == id(zh ? f.monk_zh : f.monk_en));
        SFH_REQUIRE(f.box.first == f.text(zh ? "僧人" : "Monk") && f.speech.first == f.box.first);
    }
    for (auto item : {id(f.game), id(f.box), id(f.speech)}) f.send(item, "dealloc");
    f.toggle();
    for (auto item : {f.game, f.box, f.speech}) SFH_REQUIRE(item.destroyed && item.updates == 3);
}

SFH_TEST(ui_text_reverse_maps_dice_options_and_restores_each_dice_hook) {
    UiFixture f;
    f.install();
    const std::pair<const char*, const char*> choices[]{
        {"掷骰子", "Roll dice"}, {"再次掷骰子", "Roll dice again"}, {"叫点3个四点", "Bid"},
        {"开盅！", "Call!"}, {"开盅看骰", "Reveal dice"}, {"继续", "Continue"}, {"Bid three fours", "Bid three fours"},
    };
    for (auto [title, key] : choices) {
        f.send(id(f.options), choice_name, f.text(title));
        SFH_REQUIRE(bytes(f.options.first) == key);
    }
    SFH_REQUIRE(f.send<ObjcId>(id(f.dialog), "buttonTitleAtIndex:", 0) == f.text("Cancel") && f.number == 0);
    SFH_REQUIRE(f.send<ObjcId>(id(f.dialog), "buttonTitleAtIndex:", 1) == f.text("未知按钮") && f.number == 1);
    const auto face = [&](int value, int plural) {
        return f.send<ObjcId>(id(f.game), "diceValueString:asPlural:", value, plural);
    };
    SFH_REQUIRE(face(1, 0) == f.text("一点") && face(4, 1) == f.text("四点"));
    SFH_REQUIRE(face(5, 1) == id(f.game) && f.number == 5 && bytes(f.argument) == "plural");
    SFH_REQUIRE(f.send<ObjcId>(id(f.game), "areOrIs:", 2) == f.text(""));
    f.toggle();
    f.send(id(f.options), choice_name, f.text("掷骰子"));
    SFH_REQUIRE(bytes(f.options.first) == "Roll dice");
    SFH_REQUIRE(face(1, 0) == id(f.game) && bytes(f.argument) == "singular");
    SFH_REQUIRE(f.send<ObjcId>(id(f.game), "areOrIs:", 2) == f.text("are"));
}

SFH_TEST(ui_text_extracts_and_appends_dice_dialogue_with_punctuation) {
    UiFixture f;
    f.install();
    const auto call = [&](const char* line, int creating, const char* bid) {
        return f.send<ObjcId>(id(f.game), dialogue_name, f.text(line), creating, bid ? f.text(bid) : nullptr);
    };
    const auto monk = "“我就是你眼前看到的这样，”僧人正色答道，“一介卑微的僧人罢了。”";
    SFH_REQUIRE(bytes(call(monk, 1, nullptr)) == "我就是你眼前看到的这样，一介卑微的僧人罢了。");
    SFH_REQUIRE(bytes(call("僧人移开骰盅。", 0, "叫点3个四点")) == "僧人移开骰盅。“叫点3个四点。”");
    SFH_REQUIRE(bytes(call("僧人说：'轮到我了,'", 0, "叫点3个四点")) == "僧人说：'轮到我了。叫点3个四点。'");
    SFH_REQUIRE(bytes(call("僧人说：“准备好了！”", 0, "开盅！")) == "僧人说：“准备好了！开盅！”");
    SFH_REQUIRE(call(monk, 0, nullptr) == f.text(monk));
    SFH_REQUIRE(call("My turn", 1, "Bid") == id(f.game) && f.number == 1 && bytes(f.extra) == "Bid");
    f.toggle();
    SFH_REQUIRE(call(monk, 0, "Bid") == id(f.game) && f.argument == f.text(monk) && f.number == 0);
}

SFH_TEST(ui_text_refreshes_native_alert_labels_when_the_game_has_no_alert_setters) {
    UiFixture f(true);
    f.install(LocaleMode::en);
    f.dialog.first = id(f.plain);
    f.dialog.second = id(f.rich);
    f.send(id(f.plain), "setText:", f.text("Cancel"));
    f.send(id(f.rich), "setText:", f.text("Continue"));
    f.send(id(f.dialog), "show");
    f.toggle();
    SFH_REQUIRE(f.plain.first == f.text("取消") && f.rich.first == f.text("继续"));
    SFH_REQUIRE(f.dialog.layouts == 3 && f.dialog.updates == 1);
    f.send(id(f.dialog), "dealloc");
    f.toggle();
    SFH_REQUIRE(f.dialog.destroyed && f.dialog.layouts == 3);
    SFH_REQUIRE(f.plain.first == f.text("取消") && f.rich.first == f.text("继续"));
}

SFH_TEST(ui_text_reloads_open_secondary_views_and_retires_destroyed_owners) {
    UiFixture f;
    const auto potions = f.text("potions");
    View bag, button, buttons{id(button)}, visual{id(buttons)}, names{potions}, categories_en, categories_zh;
    View panel{id(f.plain)}, spell{nullptr, id(panel)}, row_en, row_zh, preface{nullptr, id(f.rich)}, page, pages{id(page)};
    const auto inventory = f.bind(bag, "InventoryViewController");
    const auto casting = f.bind(spell, "SpellcastingViewController");
    const auto intro = f.bind(preface, "SpellBookPrefacePageView");
    const auto list = f.bind(pages, "NSArray");
    for (auto item : {&buttons, &names, &f.keys}) f.runtime.objects[id(*item)] = list;
    for (auto item : {&f.inventory, &f.book, &categories_en, &categories_zh, &page,
                      &f.spells_en, &f.spells_zh, &row_en, &row_zh})
        f.runtime.objects[id(*item)] = f.dict;
    f.runtime.add_ivar(inventory, "_inventoryContent", offsetof(View, first));
    f.runtime.add_ivar(inventory, "_inventoryView", offsetof(View, second));
    f.runtime.add_ivar(inventory, "_currentCategoryData", offsetof(View, category));
    f.runtime.add_ivar(inventory, "_categoryNames", offsetof(View, names));
    f.runtime.add_ivar(inventory, "_categoryView", offsetof(View, category_view));
    f.runtime.add_ivar(f.bind(visual, "InventoryView"), "_inventoryButtons", offsetof(View, first));
    f.runtime.add_ivar(casting, "_spellbookContents", offsetof(View, first));
    f.runtime.add_ivar(casting, "_spellDescriptionView", offsetof(View, second));
    f.runtime.add_ivar(f.bind(panel, "SpellDescriptionView"), "_descriptionLabel", offsetof(View, first));
    f.runtime.add_ivar(intro, "_bodyText", offsetof(View, first));
    f.runtime.add_ivar(intro, "_bodyTextLabel", offsetof(View, second));
    const auto update = [](ObjcId self, Selector) { ++view(self).updates; };
    f.method(list, "count", "I8@0:4", [](ObjcId self, Selector) { return view(self).first ? 1u : 0u; });
    f.method(list, "objectAtIndex:", "@12@0:4I8", [](ObjcId self, Selector, unsigned i) {
        return i ? nullptr : view(self).first;
    });
    f.method(list, "firstObject", "@8@0:4", UiFixture::get);
    f.method(list, "removeAllObjects", "v8@0:4", [](ObjcId self, Selector) { view(self).first = nullptr; });
    f.method(f.bind(button, "CategoryButton"), "removeFromSuperview", "v8@0:4", update);
    for (auto name : {"addInventoryCategoryButtons", "createOrRefreshCategoryView"})
        f.method(inventory, name, "v8@0:4", update);
    f.method(f.dict, "allKeysForObject:", "@12@0:4@8", [](ObjcId self, Selector, ObjcId value) {
        auto& data = *UiFixture::active;
        SFH_REQUIRE(data.entries[self][data.keys.first] == value);
        return id(data.keys);
    });
    f.method(inventory, "initWithJsonIndexFilename:", "@12@0:4@8", [](ObjcId self, Selector, ObjcId) { return self; });
    f.method(casting, "spellbookContents", "@8@0:4", [](ObjcId self, Selector) {
        auto& cache = view(self);
        if (!cache.first) {
            ++cache.updates;
            auto& data = *UiFixture::active;
            cache.first = id(data.locale.mode() == LocaleMode::zh ? data.spells_zh : data.spells_en);
        }
        return cache.first;
    });
    f.method(casting, "spellComplete", "i8@0:4", [](ObjcId, Selector) { return 1; });
    f.method(casting, "currentSpellName", "@8@0:4", [](ObjcId self, Selector) { return view(self).spell_name; });
    struct Frame { float x, y, width, height; };
    f.method(intro, "initWithFrame:bodyText:", "@28@0:4{CGRect={CGPoint=ff}{CGSize=ff}}8@24",
        [](ObjcId self, Selector, Frame, ObjcId body) {
            view(self).first = body;
            return self;
        });
    f.method(intro, "refreshText", "v8@0:4", [](ObjcId self, Selector cmd) {
        UiFixture::set(view(self).second, cmd, view(self).first);
    });

    f.keys.first = potions;
    bag = {id(categories_en), id(visual), nullptr, f.text("Potions"), id(names), id(button)};
    f.entries[id(categories_en)][potions] = bag.category;
    f.entries[id(categories_zh)][potions] = f.text("药水");
    spell.spell_name = f.text("ZAP");
    f.entries[id(f.spells_en)][spell.spell_name] = id(row_en);
    f.entries[id(f.spells_zh)][spell.spell_name] = id(row_zh);
    f.entries[id(row_en)][f.text("summary")] = f.text("Lightning flash");
    f.entries[id(row_zh)][f.text("summary")] = f.text("闪电");
    f.entries[id(f.book)][f.text("pages")] = id(pages);
    f.entries[id(page)][f.text("name")] = f.text("preface");
    f.entries[id(page)][f.text("bodyText")] = f.text("卷首文");
    f.install(LocaleMode::en);
    f.send<ObjcId>(id(bag), "initWithJsonIndexFilename:", f.text("inventory.json"));
    SFH_REQUIRE(f.send<ObjcId>(id(spell), "spellbookContents") == id(f.spells_en));
    f.send<ObjcId>(id(preface), "initWithFrame:bodyText:", Frame{}, f.text("Spellbook preface"));
    for (bool zh : {true, false}) {
        const auto categories = id(zh ? categories_zh : categories_en);
        const auto summary = f.text(zh ? "闪电" : "Lightning flash");
        f.entries[id(f.inventory)][f.text("categories")] = categories;
        f.toggle();
        SFH_REQUIRE(bag.first == categories && bag.category == f.text(zh ? "药水" : "Potions"));
        SFH_REQUIRE(button.updates == 1 && !buttons.first && !names.first && bag.updates == (zh ? 2 : 4));
        SFH_REQUIRE(spell.updates == (zh ? 2 : 3) && f.plain.first == summary);
        SFH_REQUIRE(f.book.updates == 1 && f.rich.first == f.text(zh ? "卷首文" : "Spellbook preface"));
    }
    f.send(id(bag), "dealloc");
    f.send(id(preface), "dealloc");
    spell.spell_name = nullptr;
    f.toggle();
    SFH_REQUIRE(bag.destroyed && f.inventory.updates == 2 && bag.updates == 4);
    SFH_REQUIRE(f.refs[f.text("inventory.json")] == 0 && f.refs[f.text("卷首文")] == 0);
    SFH_REQUIRE(preface.destroyed && f.rich.updates == 2 && f.rich.first == f.text("Spellbook preface"));
    SFH_REQUIRE(spell.updates == 4 && f.plain.first == f.text("Lightning flash"));
    f.send(id(spell), "dealloc");
    f.toggle();
    SFH_REQUIRE(spell.destroyed && spell.updates == 4);
}

SFH_TEST(ui_text_refreshes_tooltip_rewind_and_credits) {
    UiFixture f;
    View tip{id(f.plain)}, rewind{id(f.plain)}, credits;
    auto tooltip = f.bind(tip, "TooltipView");
    auto button = f.bind(rewind, "TimeWidgetRewindButton");
    auto web = f.bind(credits, "AP_WebView");
    f.runtime.add_ivar(tooltip, "_textLabel", offsetof(View, first));
    f.runtime.add_ivar(button, "_titleLabel", offsetof(View, first));
    f.method(tooltip, "initWithString:hasDownWidget:", "@16@0:4@8i12", [](ObjcId self, Selector cmd, ObjcId s, int flag) {
        SFH_REQUIRE(flag == 1);
        UiFixture::set(view(self).first, cmd, s);
        return self;
    });
    f.method(web, "loadHtmlResource:", "v12@0:4@8", UiFixture::set);
    f.method(button, "setTitle:", "v12@0:4@8", [](ObjcId self, Selector cmd, ObjcId s) {
        UiFixture::set(view(self).first, cmd, s);
    });
    f.method(button, "layoutTitle", "v8@0:4", [](ObjcId self, Selector) { ++view(self).updates; });
    f.install(LocaleMode::en);
    f.send(id(credits), "loadHtmlResource:", f.text("s1/credits.html"));
    f.send<ObjcId>(id(tip), "initWithString:hasDownWidget:", f.text("Cancel"), 1);
    f.toggle();
    SFH_REQUIRE(credits.updates == 2 && f.plain.first == f.text("取消") && f.plain.layouts > 0);
    f.send(id(tip), "dealloc");
    f.send(id(credits), "dealloc");
    f.send(id(rewind), "setTitle:", f.text("取消"));
    f.toggle();
    SFH_REQUIRE(tip.destroyed && credits.destroyed && credits.updates == 2);
    SFH_REQUIRE(rewind.updates == 1 && f.plain.first == f.text("Cancel"));
    f.send(id(rewind), "dealloc");
    f.toggle();
    SFH_REQUIRE(rewind.destroyed && rewind.updates == 1 && f.plain.first == f.text("Cancel"));
}

SFH_TEST(ui_text_skips_only_methods_with_mismatched_abi) {
    UiFixture f(false, false);
    const auto setter = f.runtime.find_method(f.runtime.object_class(id(f.plain)), f.runtime.selector("setText:"));
    setter->encoding = "invalid";
    f.install();
    f.send(id(f.plain), "setText:", f.text("Cancel"));
    SFH_REQUIRE(f.plain.first == f.text("Cancel"));
    SFH_REQUIRE(f.format(nullptr, f.text("DAY %d"), 9) == f.text("第 %d 天") && f.number == 9);
    f.send(id(f.buttons), "setTitle:forState:", f.text("Cancel"), 0);
    SFH_REQUIRE(f.buttons.first == f.text("取消"));
}

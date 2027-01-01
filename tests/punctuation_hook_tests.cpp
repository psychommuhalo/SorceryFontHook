#include "sfh/combat_hook.h"
#include "sfh/punctuation_hook.h"
#include "sfh/ui_text_hook.h"
#include "test_framework.h"
#include "test_objc_stub.h"
#include "sfh/hook_slot.h"

#include <array>
#include <stdexcept>
#include <thread>

namespace sfh {
extern std::array<std::uint32_t, 1249> test_report_random;
}

namespace {
using namespace sfh;

struct Fixture {
    test::StubRuntime runtime;
    RuntimeApi api = runtime.api();
    ObjcClass root = runtime.add_class("NSObject");
    ObjcClass generator_cls = runtime.add_class("CombatTextGenerator", root, sizeof(Generator));
    ObjcClass combat_cls = runtime.add_class("Combat", root, sizeof(Battle));
    ObjcClass dictionary_cls = runtime.add_class("NSDictionary", root);
    ObjcClass string_cls = runtime.add_class("NSString", root);
    ObjcClass array_cls = runtime.add_class("NSMutableArray", root);
    ObjcClass content_cls = runtime.add_class("TextGenContent", root);
    ObjcClass combat_state_cls = runtime.add_class("CombatState", root);
    ObjcClass chunk_cls = runtime.add_class("INKStoryChunk", root);

    struct Outcome { int winner, attack, defence; };
    struct Object {
        int owners{};
        std::string_view text{};
    };
    struct Generator {
        Object object{1};
        ObjcId dictionary{}, modifiers{}, player{}, monster{};
        int female{};
    } generator_data, shadow;
    struct Battle {
        Object object{1};
        ObjcId ref{}, generator{}, name{};
        int proper{};
    } battle;

    static inline Fixture* active{};
    const std::filesystem::path report_directory = std::filesystem::temp_directory_path() /
        (L"sfh-report-" + std::to_wstring(GetCurrentProcessId()));
    RuntimeBridge bridge{api};
    HookGate gate;
    SharedDeallocHub labels;
    HookTransaction transaction{api};
    LocaleState locale{{.initial_mode = LocaleMode::en}};
    Object english, chinese, pronouns, modifier_set;
    Object player_mods, monster_mods;
    std::array<Object, 4> arrays{};
    std::map<std::string, Object, std::less<>> strings;
    Object state{1}, copy{}, data{}, choices{}, first{0, "line.0.12"}, second{0, "line.1.0"};
    Object page{}, backing{};
    std::string story;
    ObjcId custom_word{}, gender{}, nested{};
    int delegated{};
    bool fail_read{}, reenter{}, fail_snapshot{}, throw_shadow{}, extra_choice{};
    unsigned choice_count{3};
    std::uint32_t branch{};
    int cycles{4}, copied_cycles{}, primary_calls{}, shadow_calls{}, draws{}, shadow_inits{}, shadow_releases{};
    std::vector<int> replayed;
    int loads{}, rebuilt{}, arrays_created{}, destroyed{};
    bool fail_load{}, fail_write{};

    static ObjcId id(Object& value) { return reinterpret_cast<ObjcId>(&value); }
    static Object& object(ObjcId value) { return *reinterpret_cast<Object*>(value); }
    ObjcId text(std::string_view value) {
        const auto [entry, added] = strings.try_emplace(std::string{value});
        auto result = id(entry->second);
        if (added) {
            entry->second.text = entry->first;
            runtime.objects[result] = string_cls;
        }
        return result;
    }
    static void replace(ObjcId& field, ObjcId value) {
        if (value) ++object(value).owners;
        if (field) --object(field).owners;
        field = value;
    }

    template<typename Result = ObjcId, typename... Args>
    Result send(ObjcId receiver, const char* name, Args... args) {
        const auto sel = runtime.selector(name);
        const auto imp = api.objc_msg_lookup(receiver, sel);
        SFH_REQUIRE(imp);
        return typed_imp<Result (*)(ObjcId, Selector, Args...)>(imp)(receiver, sel, args...);
    }

    void method(ObjcClass owner, const char* name, const char* encoding, auto fn) {
        runtime.add_method(owner, name, callback_imp(+fn), encoding);
    }

    void class_method(ObjcClass owner, const char* name, const char* encoding, auto fn) {
        runtime.add_class_method(owner, name, callback_imp(+fn), encoding);
    }

    Fixture() {
        active = this;
        shadow.object.owners = 0;
        runtime.objects[id(battle.object)] = combat_cls;
        runtime.objects[id(generator_data.object)] = generator_cls;
        runtime.objects[id(shadow.object)] = generator_cls;
        runtime.objects[id(state)] = combat_state_cls;
        runtime.objects[id(copy)] = combat_state_cls;
        runtime.objects[id(page)] = chunk_cls;
        runtime.objects[id(backing)] = string_cls;
        for (auto& item : arrays) runtime.objects[id(item)] = array_cls;
        for (auto* item : {&choices, &first, &second}) runtime.objects[id(*item)] = content_cls;
        for (auto* item : {&english, &chinese, &pronouns, &modifier_set, &player_mods, &monster_mods, &data})
            runtime.objects[id(*item)] = dictionary_cls;
        runtime.add_ivar(combat_cls, "_enemyRef", offsetof(Battle, ref));
        runtime.add_ivar(combat_cls, "_textGenerator", offsetof(Battle, generator));
        runtime.add_ivar(combat_cls, "_enemyName", offsetof(Battle, name));
        runtime.add_ivar(combat_cls, "_enemyNameIsProperNoun", offsetof(Battle, proper), "i");
        runtime.add_ivar(generator_cls, "_enemyDictionary", offsetof(Generator, dictionary));
        runtime.add_ivar(generator_cls, "_encounterModifierSet", offsetof(Generator, modifiers));
        runtime.add_ivar(generator_cls, "_playerContent", offsetof(Generator, player));
        runtime.add_ivar(generator_cls, "_monsterContent", offsetof(Generator, monster));
        runtime.add_ivar(generator_cls, "_playerIsFemale", offsetof(Generator, female), "i");

        method(generator_cls, "tidyPunctuationAndCasing:", "@12@0:4@8",
            [](ObjcId self, Selector, ObjcId input) {
                if (std::exchange(active->reenter, false))
                    active->nested = active->send(self, "tidyPunctuationAndCasing:", input);
                return input;
            });
        method(chunk_cls, "appendString:", "v12@0:4@8", [](ObjcId, Selector, ObjcId fragment) {
            active->story += object(fragment).text;
        });
        method(chunk_cls, "currentEvaluatedString", "@8@0:4", [](ObjcId, Selector) { return id(active->backing); });
        method(string_cls, "setString:", "v12@0:4@8", [](ObjcId self, Selector, ObjcId value) {
            SFH_REQUIRE(self == id(active->backing));
            active->story = object(value).text;
        });
        method(root, "dealloc", "v8@0:4", [](ObjcId self, Selector) {
            ++active->destroyed;
            if (self == id(active->battle.object)) {
                replace(active->battle.name, nullptr);
                replace(active->battle.ref, nullptr);
                if (auto generator = std::exchange(active->battle.generator, nullptr)) active->destroy(generator);
            } else if (active->runtime.object_class(self) == active->generator_cls) {
                auto& value = self == id(active->generator_data.object) ? active->generator_data : active->shadow;
                if (&value == &active->shadow) ++active->shadow_releases;
                for (auto field : {&value.dictionary, &value.modifiers, &value.player, &value.monster})
                    replace(*field, nullptr);
            }
        });
        method(combat_cls, "initWithDictionary:", "@12@0:4@8", [](ObjcId self, Selector, ObjcId) {
            auto& fixture = *active;
            const auto dictionary = id(fixture.english);
            fixture.battle.generator = fixture.send(id(fixture.generator_data.object),
                "initWithEnemyDictionary:modifierSet:", dictionary, id(fixture.modifier_set));
            replace(fixture.battle.ref, fixture.text("goblin"));
            replace(fixture.battle.name, fixture.text("Goblin"));
            return self;
        });
        method(generator_cls, "initWithEnemyDictionary:modifierSet:", "@16@0:4@8@12",
            [](ObjcId self, Selector, ObjcId dictionary, ObjcId mods) {
                auto& fixture = *active;
                SFH_REQUIRE(mods == id(fixture.modifier_set));
                if (self == id(fixture.shadow.object)) {
                    ++fixture.shadow_inits;
                    replace(fixture.shadow.dictionary, dictionary);
                    return self;
                }
                replace(fixture.generator_data.dictionary, dictionary);
                replace(fixture.generator_data.modifiers, id(fixture.arrays[0]));
                replace(fixture.generator_data.player, fixture.text("Previous player line"));
                replace(fixture.generator_data.monster, fixture.text("Previous monster line"));
                return self;
            });
        class_method(dictionary_cls, "dictionaryWithResource:ofType:", "@16@0:4@8@12",
            [](ObjcId, Selector, ObjcId path, ObjcId type) -> ObjcId {
                SFH_REQUIRE(object(path).text == "FightScenes/goblin.json" && !type);
                ++active->loads;
                if (active->fail_load) return nullptr;
                return active->locale.mode() == LocaleMode::zh ? id(active->chinese) : id(active->english);
            });
        class_method(array_cls, "array", "@8@0:4", [](ObjcId, Selector) {
            return id(active->arrays.at(++active->arrays_created));
        });
        method(generator_cls, "getAttackDefendModsFromDictionary:", "v12@0:4@8",
            [](ObjcId self, Selector, ObjcId set) {
                SFH_REQUIRE(self == id(active->generator_data.object));
                SFH_REQUIRE(set == id(active->player_mods) || set == id(active->monster_mods));
                SFH_REQUIRE(active->generator_data.modifiers == id(active->arrays[active->arrays_created]));
                ++active->rebuilt;
            });
        method(dictionary_cls, "objectForKey:", "@12@0:4@8", [](ObjcId dictionary, Selector, ObjcId key) -> ObjcId {
            const auto name = object(key).text;
            if (dictionary == id(active->modifier_set)) {
                if (name == "player") return id(active->player_mods);
                if (name == "monster") return id(active->monster_mods);
            } else if (dictionary == id(active->pronouns)) {
                if (name == "his") return active->custom_word;
                if (name == "he") return active->text("这只地精");
            } else if (dictionary == id(active->english) || dictionary == id(active->chinese)) {
                const auto is_chinese = dictionary == id(active->chinese);
                if (name == "gender") return active->gender;
                if (name == "name") return active->text(is_chinese ? "地精" : "Goblin");
                if (name == "line") return active->text(is_chinese ? "地精挥剑。" : "The goblin swings.");
                if (is_chinese && name == "proper") return active->text("true");
                if (is_chinese && name == "pronouns") return id(active->pronouns);
            }
            return nullptr;
        });
        class_method(string_cls, "stringWithUTF8String:", "@12@0:4r*8",
            [](ObjcId, Selector, const char* value) {
                return active->fail_write ? nullptr : active->text(value);
            });
        method(string_cls, "UTF8String", "r*8@0:4", [](ObjcId value, Selector) {
            if (active->fail_read) throw std::runtime_error("UTF8String");
            return value == id(active->backing) ? active->story.c_str() : object(value).text.data();
        });
        method(generator_cls, "genderedPronoun:", "@12@0:4@8", [](ObjcId self, Selector, ObjcId) {
            SFH_REQUIRE(self == id(active->generator_data.object));
            ++active->delegated;
            return active->text("it");
        });
        method(root, "retain", "@8@0:4", [](ObjcId value, Selector) {
            ++object(value).owners;
            return value;
        });
        method(root, "release", "Vv8@0:4", [](ObjcId value, Selector) {
            if (--object(value).owners == 0 && value == id(active->shadow.object)) active->destroy(value);
        });
        method(string_cls, "boolValue", "i8@0:4", [](ObjcId value, Selector) -> int { return object(value).text == "true"; });
        class_method(root, "alloc", "@8@0:4", [](ObjcId receiver, Selector) {
            auto& value = receiver == reinterpret_cast<ObjcId>(active->generator_cls) ? active->shadow.object : active->copy;
            SFH_REQUIRE(value.owners == 0);
            ++value.owners;
            return id(value);
        });
        method(combat_state_cls, "dictionaryOfData", "@8@0:4", [](ObjcId self, Selector) -> ObjcId {
            SFH_REQUIRE(self == id(active->state));
            if (active->fail_snapshot) throw std::runtime_error("snapshot");
            return id(active->data);
        });
        method(combat_state_cls, "initWithDictionary:", "@12@0:4@8",
            [](ObjcId self, Selector, ObjcId source) {
                SFH_REQUIRE(self == id(active->copy) && source == id(active->data));
                // The dictionary still aliases the live cycle counters until initWithDictionary:.
                active->copied_cycles = active->cycles;
                return self;
            });
        method(content_cls, "getRandom", "@8@0:4", [](ObjcId self, Selector) {
            SFH_REQUIRE(self == id(active->choices));
            return id(active->draws++ % 2 == 0 ? active->first : active->second);
        });
        method(content_cls, "path", "@8@0:4", [](ObjcId self, Selector) { return active->text(object(self).text); });
        method(content_cls, "array", "@8@0:4", [](ObjcId, Selector) { return id(active->arrays[0]); });
        method(array_cls, "count", "I8@0:4", [](ObjcId self, Selector) {
            SFH_REQUIRE(self == id(active->arrays[0]));
            return active->choice_count;
        });
        method(content_cls, "contentAtIndex:", "@12@0:4i8", [](ObjcId self, Selector, int index) {
            SFH_REQUIRE(self == id(active->choices));
            active->replayed.push_back(index);
            return id(index == 0 ? active->second : active->first);
        });
        method(runtime.add_class("AP_Label", root), "setText:", "v12@0:4@8", [](ObjcId, Selector, ObjcId) {});
        method(generator_cls, "reportTextFromOutcome:state:", "@24@0:4{?=iii}8@20",
            [](ObjcId self, Selector command, Outcome outcome, ObjcId input) {
                SFH_REQUIRE(command == active->runtime.selector("reportTextFromOutcome:state:"));
                SFH_REQUIRE(outcome.winner == -1 && outcome.attack == 17 && outcome.defence == 3);
                auto& fixture = *active;
                const bool replay = self == id(fixture.shadow.object);
                auto& random = test_report_random;
                const auto draw_branch = ++random.front();
                random.back() += replay ? 2u : 1u;
                if (replay) SFH_REQUIRE(fixture.branch == draw_branch);
                else fixture.branch = draw_branch;
                const auto& current = replay ? fixture.shadow : fixture.generator_data;
                const bool is_chinese = fixture.locale.mode() == LocaleMode::zh;
                SFH_REQUIRE(current.dictionary == id(is_chinese ? fixture.chinese : fixture.english));
                if (replay) {
                    ++fixture.shadow_calls;
                    SFH_REQUIRE(input == id(fixture.copy) && fixture.copy.owners == 1);
                    SFH_REQUIRE(fixture.copied_cycles == fixture.cycles - 1);
                    SFH_REQUIRE(current.female == (fixture.generator_cls->ivars.contains("_playerIsFemale") ? 1 : 0));
                    if (fixture.throw_shadow) throw std::runtime_error("shadow report");
                } else {
                    SFH_REQUIRE(self == id(fixture.generator_data.object) && input == id(fixture.state));
                    ++fixture.primary_calls;
                }
                const int cycle = replay ? fixture.copied_cycles++ : fixture.cycles++;
                const auto draw = [&] { return fixture.send(id(fixture.choices), "getRandom"); };
                const auto one = draw();
                const auto two = draw();
                if (replay && fixture.extra_choice) draw();
                if (!replay || fixture.choice_count) {
                    SFH_REQUIRE(one == id(fixture.first) && two == id(fixture.second));
                }
                return fixture.text((is_chinese ? "战报" : "Report ") + std::to_string(cycle));
            });
    }

    void install(auto& hooks, UiTextHookState* ui = nullptr, CombatHookState* combat = nullptr) {
        SFH_REQUIRE(hooks.prepare(bridge, gate));
        if (combat) SFH_REQUIRE(combat->prepare(bridge, gate));
        if (ui) SFH_REQUIRE(ui->prepare(bridge, gate));
        SFH_REQUIRE(hooks.stage(transaction));
        if (combat) SFH_REQUIRE(combat->stage(transaction));
        if (ui) SFH_REQUIRE(ui->stage(transaction));
        transaction.commit();
        gate.enable();
    }

    void retire(auto& hooks) {
        gate.disable();
        SFH_REQUIRE(transaction.rollback());
        SFH_REQUIRE(gate.wait_idle(1000));
        hooks.retire_after_rollback();
    }

    void destroy(ObjcId value) { send<void>(value, "dealloc"); }

    void switch_to(LocaleMode mode) {
        locale.set_mode(mode);
        locale.poll_refresh_on_main_thread();
    }

    void start_battle() {
        auto self = id(battle.object);
        SFH_REQUIRE(send(self, "initWithDictionary:", ObjcId{}) == self);
        generator_data.female = 1;
    }

    void require_report(bool paired) {
        const auto mode = locale.mode();
        const auto generation = locale.generation();
        const int before = cycles;
        const auto random_before = test_report_random;
        const auto english_line = text("Report " + std::to_string(before));
        const auto chinese_line = text("战报" + std::to_string(before));
        const auto result = send(id(generator_data.object), "reportTextFromOutcome:state:",
                                 Outcome{-1, 17, 3}, id(state));
        SFH_REQUIRE(result == (mode == LocaleMode::en ? english_line : chinese_line));
        SFH_REQUIRE(cycles == before + 1 && primary_calls == cycles - 4 && draws == 2 * primary_calls);
        SFH_REQUIRE(test_report_random.front() == random_before.front() + 1);
        SFH_REQUIRE(test_report_random.back() == random_before.back() + 1);
        SFH_REQUIRE(state.owners == 1 && copy.owners == 0 && generator_data.female == 1);
        SFH_REQUIRE(locale.mode() == mode && locale.generation() == generation);
        SFH_REQUIRE(localized_ui_title(english_line, LocaleMode::zh) == (paired ? chinese_line : english_line));
        SFH_REQUIRE(localized_ui_title(chinese_line, LocaleMode::en) == (paired ? english_line : chinese_line));
    }

    void require_text(std::string_view name, std::string_view line, std::string_view expected_pronoun) {
        SFH_REQUIRE(object(battle.name).text == name);
        const auto phrase = send(generator_data.dictionary, "objectForKey:", text("line"));
        SFH_REQUIRE(object(phrase).text == line);
        const auto word = send(id(generator_data.object), "genderedPronoun:", text("he"));
        SFH_REQUIRE(object(word).text == expected_pronoun);
    }
};
}

SFH_TEST(punctuation_transform_matches_through_inline_tags_and_fullwidth_spaces) {
    const CompiledPunctuationRules rules(compiled_punctuation_rules());
    const std::pair<const char*, const char*> cases[]{
        {"英雄，，。", "英雄。"},
        {"英雄。，", "英雄，"},
        {"The Skunkbear.  ，但", "The Skunkbear，但"},
        {"他，　\xc2\xa0。", "他。"},
        {"他——。她？”，他说；。", "他——她？”他说。"},
        {"<i>他，</i><b>”。</b>", "<i>他。</i><b>”</b>"},
        {"<a title='你，。 > test'>你，。</a><br><br>你，。", "<a title='你，。 > test'>你。</a><br><br>你。"},
        {"你 <i>在</i> 家，<i>你</i> 在这里", "你<i>在</i>家，<i>你</i>在这里"},
    };
    std::string output;
    for (const auto& [input, expected] : cases) {
        SFH_REQUIRE(rules.repair(input, output));
        SFH_REQUIRE(output == expected);
        SFH_REQUIRE(!rules.repair(expected, output));
    }
    output = "sentinel";
    for (const auto text : {"他！？她？！", "他。<br>。", "你 <i> 在</i>", "使用 <i>Pray</i> 按钮", "\xe4\xbd"})
        SFH_REQUIRE(!rules.repair(text, output));
    SFH_REQUIRE(output == "sentinel");
    SFH_REQUIRE(repair_chinese_boundaries_utf8("末  日。 它能<i>改变 </i>你！！", output, rules.rules(), false));
    SFH_REQUIRE(output == "末  日。它能<i>改变</i>你！！");
}

SFH_TEST(punctuation_hook_repairs_four_zh_boundaries_after_original_and_preserves_other_text) {
    Fixture f;
    PunctuationHookState hooks(f.api, true, &f.locale);
    f.install(hooks);
    const auto self = Fixture::id(f.generator_data.object);
    const auto command = f.runtime.selector("tidyPunctuationAndCasing:");
    const auto tidy = typed_imp<ObjcId (*)(ObjcId, Selector, ObjcId)>(f.api.objc_msg_lookup(self, command));
    const auto input = f.text("英雄，，。");
    SFH_REQUIRE(tidy(self, command, input) == input);
    f.switch_to(LocaleMode::zh);
    const auto mixed = f.text("你 拔出长剑，!怪物退后。 ，你 再次进攻？？");
    SFH_REQUIRE(tidy(self, command, mixed) == f.text("你拔出长剑！怪物退后，你再次进攻？"));
    f.reenter = true;
    SFH_REQUIRE(tidy(self, command, input) == f.text("英雄。"));
    SFH_REQUIRE(f.nested == input);
    for (auto* fail : {&f.fail_read, &f.fail_write}) {
        *fail = true;
        SFH_REQUIRE(tidy(self, command, input) == input);
        *fail = false;
    }
    f.gate.disable();
    SFH_REQUIRE(tidy(self, command, input) == input);
    f.retire(hooks);
    SFH_REQUIRE(tidy(self, command, input) == input);
}

SFH_TEST(punctuation_hook_static_zh_profile_allows_cleanup_without_locale_poller) {
    Fixture fixed;
    PunctuationHookState static_zh(fixed.api, true, true);
    fixed.install(static_zh);
    const auto generator = Fixture::id(fixed.generator_data.object);
    SFH_REQUIRE(fixed.send(generator, "tidyPunctuationAndCasing:", fixed.text("你，。")) == fixed.text("你。"));
    fixed.retire(static_zh);
}

SFH_TEST(punctuation_hook_honors_developer_rule_settings) {
    PunctuationRules rules;
    rules.replacements = {{u".,", u"，"}, {u"，。", u"。"}};
    std::string result;
    SFH_REQUIRE(repair_chinese_boundaries_utf8("英雄. \t,。", result, rules) && result == "英雄。");
    rules.cjk_only = false;
    rules.ignore_spaces_between = false;
    rules.repeat_until_stable = false;
    SFH_REQUIRE(repair_chinese_boundaries_utf8("English.,", result, rules) && result == "English，");
    SFH_REQUIRE(!repair_chinese_boundaries_utf8("英雄. \t,", result, rules));
    SFH_REQUIRE(repair_chinese_boundaries_utf8("英雄.,。", result, rules) && result == "英雄，。");
    rules.repeat_until_stable = true;
    rules.replacements = {{u"，。", u"。，"}, {u"。，", u"，。"}};
    SFH_REQUIRE(!repair_chinese_boundaries_utf8("英雄，。", result, rules));
    rules.replacements = {{u"，", u"。"}};
    SFH_REQUIRE(!repair_chinese_boundaries_utf8("英雄，", result, rules));
}

SFH_TEST(punctuation_hook_language_hooks_work_with_combat_cleanup_off) {
    Fixture f;
    std::string tsv = "gender\tword\ttranslation\r\nmale\this\t这位剑客的\r\nmale\thimself\t自己";
    PunctuationHookState hooks(f.api, false, &f.locale);
    CombatHookState combat(f.api, &f.locale, nullptr, tsv);
    tsv.assign(tsv.size(), 'x');
    f.install(hooks, nullptr, &combat);
    const auto self = Fixture::id(f.generator_data.object);
    f.generator_data.dictionary = Fixture::id(f.chinese);
    const auto pronoun = [&](const char* word) { return f.send(self, "genderedPronoun:", f.text(word)); };
    const auto append = [&](const char* part) { f.send<void>(Fixture::id(f.page), "appendString:", f.text(part)); };
    f.switch_to(LocaleMode::zh);
    SFH_REQUIRE(f.send(self, "tidyPunctuationAndCasing:", f.text("英雄，。")) == f.text("英雄，。"));
    f.gender = f.text("male");
    f.custom_word = f.text("鳄鱼的");
    SFH_REQUIRE(pronoun("His") == f.custom_word);
    f.custom_word = f.text("");
    SFH_REQUIRE(pronoun("His") == f.text("这位剑客的"));
    SFH_REQUIRE(pronoun("Himself") == f.text("自己"));
    f.generator_data.dictionary = Fixture::id(f.english);
    for (const auto& [gender, word] : std::array{std::pair{"male", "他"}, std::pair{"female", "她"},
                                                std::pair{"plural", "它们"}, std::pair{"neuter", "它"}}) {
        f.gender = f.text(gender);
        for (auto request : {"he", "He", "he's", "He's", "him", "Him"})
            SFH_REQUIRE(pronoun(request) == f.text(word));
    }
    f.gender = f.text("neuterReflectPlayer");
    SFH_REQUIRE(pronoun("he") == f.text("他"));
    f.generator_data.female = 0x100;
    SFH_REQUIRE(pronoun("he") == f.text("她") && f.delegated == 0);
    SFH_REQUIRE(pronoun("unknown") == f.text("it"));
    for (auto part : {"刺客 DOP<i>.</i>", ".", "正如<i>你 </i>", "在改变。 ", "它能"}) append(part);
    SFH_REQUIRE(f.story == "刺客 DOP<i>。</i>正如<i>你</i>在改变。它能");
    f.story.clear();
    for (auto part : {"末 ", " 日<i>  ", "降 </i>", " 临", "。<i title='甲 乙'>", "你 </i>", "在这里"}) append(part);
    SFH_REQUIRE(f.story == "末  日<i>  降 </i> 临。<i title='甲 乙'>你</i>在这里");
    f.switch_to(LocaleMode::en);
    SFH_REQUIRE(pronoun("he") == f.text("it") && f.delegated == 2);
    f.story.clear();
    append("刺客 DOP<i>.</i>");
    append(".");
    SFH_REQUIRE(f.story == "刺客 DOP<i>.</i>.");
    f.retire(hooks);
    combat.retire_after_rollback();
}

SFH_TEST(punctuation_combat_reload_switches_existing_battle_and_releases_tracking) {
    Fixture fixture;
    for (auto cls : {fixture.content_cls, fixture.chunk_cls}) cls->registered = false;
    CombatHookState hooks(fixture.api, &fixture.locale);
    fixture.install(hooks);
    SFH_REQUIRE(fixture.transaction.checkpoint() == 5);
    const auto battle = Fixture::id(fixture.battle.object);
    fixture.start_battle();
    SFH_REQUIRE(fixture.modifier_set.owners == 1);
    fixture.require_text("Goblin", "The goblin swings.", "it");
    auto& locale = fixture.locale;
    locale.set_mode(LocaleMode::zh);
    const auto generation = locale.generation();
    {
        LocaleState::ScopedThreadMode other(LocaleMode::en);
        LocaleMode observed{};
        std::thread reader([&] { observed = locale.mode(); });
        reader.join();
        SFH_REQUIRE(observed == LocaleMode::zh && locale.mode() == LocaleMode::en);
        {
            LocaleState::ScopedThreadMode nested(LocaleMode::zh);
            locale.poll_refresh_on_main_thread();
            SFH_REQUIRE(locale.mode() == LocaleMode::zh && fixture.loads == 0);
        }
        locale.poll_refresh_on_main_thread();
        SFH_REQUIRE(locale.mode() == LocaleMode::en && fixture.loads == 0);
    }
    SFH_REQUIRE(locale.mode() == LocaleMode::zh && locale.generation() == generation);
    locale.poll_refresh_on_main_thread();
    fixture.require_text("地精", "地精挥剑。", "这只地精");
    SFH_REQUIRE(fixture.battle.proper == 1);
    SFH_REQUIRE(!fixture.generator_data.player && !fixture.generator_data.monster);
    SFH_REQUIRE(Fixture::object(fixture.text("Previous player line")).owners == 0);
    SFH_REQUIRE(Fixture::object(fixture.text("Previous monster line")).owners == 0);
    SFH_REQUIRE(fixture.english.owners == 0 && fixture.chinese.owners == 1);
    SFH_REQUIRE(fixture.arrays[0].owners == 0 && fixture.arrays[1].owners == 1);
    SFH_REQUIRE(fixture.rebuilt == 2);

    fixture.fail_load = true;
    fixture.switch_to(LocaleMode::en);
    fixture.require_text("地精", "地精挥剑。", "这只地精");
    SFH_REQUIRE(fixture.battle.proper == 1 && fixture.rebuilt == 2);
    fixture.fail_load = false;
    fixture.switch_to(LocaleMode::zh);
    fixture.switch_to(LocaleMode::en);
    fixture.require_text("Goblin", "The goblin swings.", "it");
    SFH_REQUIRE(fixture.battle.proper == 0 && fixture.rebuilt == 4);
    SFH_REQUIRE(fixture.english.owners == 1 && fixture.chinese.owners == 0);
    SFH_REQUIRE(fixture.arrays[1].owners == 0 && fixture.arrays[2].owners == 1);

    fixture.destroy(battle);
    SFH_REQUIRE(fixture.destroyed == 2 && fixture.modifier_set.owners == 0);
    SFH_REQUIRE(fixture.english.owners == 0 && fixture.arrays[2].owners == 0);
    fixture.switch_to(LocaleMode::zh);
    SFH_REQUIRE(fixture.loads == 3);
    fixture.switch_to(LocaleMode::en);
    fixture.start_battle();
    SFH_REQUIRE(fixture.modifier_set.owners == 1);
    fixture.retire(hooks);
    SFH_REQUIRE(fixture.modifier_set.owners == 0);
    const auto sel = fixture.runtime.selector("dealloc");
    for (auto cls : {fixture.combat_cls, fixture.generator_cls})
        SFH_REQUIRE(fixture.runtime.lookup(cls, sel) == fixture.runtime.lookup(fixture.root, sel));
    fixture.switch_to(LocaleMode::zh);
    SFH_REQUIRE(fixture.loads == 3);
    fixture.destroy(battle);
    SFH_REQUIRE(fixture.destroyed == 4 && fixture.english.owners == 0);
}

SFH_TEST(punctuation_combat_report_replays_on_a_copy_and_releases_cached_generators) {
    Fixture fixture;
    CombatHookState hooks(fixture.api, &fixture.locale);
    UiTextHookState ui(fixture.api, fixture.labels, fixture.report_directory, true, nullptr, {});
    fixture.install(hooks, &ui);
    fixture.start_battle();
    SFH_REQUIRE(fixture.loads == 0 && fixture.shadow_inits == 0);
    const auto failed_report = [&](bool& failure) {
        failure = true;
        fixture.require_report(false);
        failure = false;
    };
    failed_report(fixture.fail_snapshot);
    fixture.first.text = "bad.12x";
    fixture.require_report(false);
    fixture.first.text = "line.0.12";
    SFH_REQUIRE(fixture.loads == 0 && fixture.shadow_calls == 0);
    failed_report(fixture.fail_load);
    fixture.require_report(true);
    fixture.require_report(true);
    SFH_REQUIRE((fixture.replayed == std::vector<int>{2, 0, 2, 0}));
    SFH_REQUIRE(fixture.shadow_inits == 1 && fixture.shadow_calls == 2 && fixture.loads == 2);
    SFH_REQUIRE(fixture.shadow.object.owners == 1 && fixture.modifier_set.owners == 1);
    fixture.choice_count = 0;
    fixture.require_report(false);
    fixture.choice_count = 3;
    failed_report(fixture.extra_choice);
    failed_report(fixture.throw_shadow);
    fixture.switch_to(LocaleMode::zh);
    SFH_REQUIRE(fixture.shadow_releases == 1 && fixture.shadow.object.owners == 0);
    fixture.require_report(true);
    SFH_REQUIRE(fixture.shadow_inits == 2 && fixture.shadow.dictionary == Fixture::id(fixture.english));

    const auto battle = Fixture::id(fixture.battle.object);
    const auto generator_id = Fixture::id(fixture.generator_data.object);
    fixture.battle.generator = nullptr;
    fixture.destroy(battle);
    SFH_REQUIRE(fixture.shadow_releases == 2 && fixture.modifier_set.owners == 1);
    fixture.destroy(generator_id);
    SFH_REQUIRE(fixture.modifier_set.owners == 0);
    fixture.switch_to(LocaleMode::en);
    fixture.start_battle();
    fixture.require_report(true);
    fixture.destroy(generator_id);
    SFH_REQUIRE(fixture.shadow_releases == 3 && fixture.modifier_set.owners == 0);
    fixture.battle.generator = nullptr;
    fixture.destroy(battle);

    fixture.start_battle();
    fixture.require_report(true);
    fixture.retire(hooks);
    ui.retire_after_rollback();
    SFH_REQUIRE(fixture.shadow_releases == 4 && fixture.modifier_set.owners == 0);
    fixture.destroy(battle);
    SFH_REQUIRE(fixture.english.owners == 0 && fixture.chinese.owners == 0);
}

SFH_TEST(punctuation_combat_report_optional_abi_and_missing_gender) {
    for (auto bad : {"reportTextFromOutcome:state:", "getRandom", "contentAtIndex:", ""}) {
        Fixture fixture;
        fixture.generator_cls->ivars.erase("_playerIsFemale");
        for (auto cls : {fixture.generator_cls, fixture.content_cls})
            if (auto method = fixture.runtime.find_method(cls, fixture.runtime.selector(bad))) method->encoding = "invalid";
        CombatHookState hooks(fixture.api, &fixture.locale);
        UiTextHookState ui(fixture.api, fixture.labels, fixture.report_directory, true, nullptr, {});
        fixture.install(hooks, &ui);
        fixture.start_battle();
        fixture.require_report(!*bad);
        SFH_REQUIRE(fixture.shadow_calls == (*bad ? 0 : 1));
        fixture.destroy(Fixture::id(fixture.battle.object));
        fixture.retire(hooks);
        ui.retire_after_rollback();
    }
}

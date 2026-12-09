#include "sfh/punctuation_hook.h"
#include "test_framework.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <string>
#include <string_view>

namespace {

template <std::size_t Size>
std::string check_appends(const std::array<std::string_view, Size>& fragments) {
    const sfh::PunctuationRules rules;
    sfh::InterwordAppendCursor cursor;
    std::string whole;
    for (const auto fragment : fragments) {
        const auto boundary = whole.size();
        whole += fragment;
        std::string expected = "unchanged";
        std::string actual = expected;
        const bool changed = sfh::repair_chinese_boundaries_utf8(whole, expected, rules, false);
        SFH_REQUIRE(sfh::repair_chinese_interword_append_utf8(
            whole, boundary, cursor, actual, rules) == changed);
        SFH_REQUIRE(actual == expected);
        if (changed) whole = std::move(actual);
    }
    return whole;
}

}  // namespace

SFH_TEST(text_hot_path_append_preserves_split_markup_and_cjk_spacing) {
    using namespace std::string_view_literals;
    SFH_REQUIRE(check_appends(std::array{
        "甲 乙<"sv, "font name='甲 乙 > 丙'"sv, " title=\"甲 乙 > 丙\""sv,
        ">甲"sv, " \t"sv, "乙</"sv, "font>甲 < 乙"sv, "<i>甲 乙</i>甲"sv,
        " 乙"sv}) == "甲乙<font name='甲 乙 > 丙' title=\"甲 乙 > 丙\">甲乙</font>甲 < 乙<i>甲乙</i>甲乙");
    SFH_REQUIRE(check_appends(std::array{
        "甲 乙<i title='"sv, ">甲 乙"sv, "'>甲"sv, " 乙</i>"sv, "甲 <"sv,
        "! 乙"sv, "甲 乙"sv}) == "甲乙<i title='>甲 乙'>甲乙</i>甲 <! 乙甲乙");
}

SFH_TEST(text_hot_path_compiled_punctuation_preserves_rules_and_boundaries) {
    auto rules = sfh::compiled_punctuation_rules();
    const sfh::CompiledPunctuationRules standard(rules);
    std::string output;
    SFH_REQUIRE(standard.repair("甲 乙，!<i title='，!'>丙 丁？？</i>", output));
    SFH_REQUIRE(output == "甲乙！<i title='，!'>丙丁？</i>");

    rules.replacements = {{u"甲乙丙", u"丁"}};
    const sfh::CompiledPunctuationRules custom(rules);
    SFH_REQUIRE(custom.repair("甲 乙丙", output));
    SFH_REQUIRE(output == "丁");
    SFH_REQUIRE(!custom.repair("甲乙<i>丙</i>", output));
    SFH_REQUIRE(!custom.repair("甲乙丙<i title='", output));
    SFH_REQUIRE(output == "丁");
}

SFH_TEST(text_hot_path_compiled_punctuation_validates_utf8_before_replacement) {
    using namespace std::string_view_literals;
    const sfh::CompiledPunctuationRules compiled(sfh::compiled_punctuation_rules());
    std::string output = "unchanged";
    for (const auto invalid : {"\xc0\xaf"sv, "\xe0\x80\xaf"sv, "\xed\xa0\x80"sv,
                               "\xf0\x80\x80\xaf"sv, "\xf4\x90\x80\x80"sv,
                               "\xe4\xbd"sv, "\xe4!\xa0"sv, "\0"sv}) {
        const auto text = "甲 乙，!" + std::string(invalid);
        bool invalid_utf8{};
        SFH_REQUIRE(!compiled.repair(text, output, false, &invalid_utf8));
        SFH_REQUIRE(invalid_utf8 && output == "unchanged");
        SFH_REQUIRE(!compiled.repair("甲 乙，!<i title='" + std::string(invalid) + "'>",
                                    output, false, &invalid_utf8));
        SFH_REQUIRE(invalid_utf8 && output == "unchanged");
    }
    bool invalid_utf8 = true;
    SFH_REQUIRE(!compiled.repair("\U00010424! !", output, false, &invalid_utf8));
    SFH_REQUIRE(!invalid_utf8 && output == "unchanged");
    SFH_REQUIRE(compiled.repair("\xc2\xa0甲 乙，!\U00010424", output, false, &invalid_utf8));
    SFH_REQUIRE(!invalid_utf8 && output == "\xc2\xa0甲乙！\U00010424");
}

SFH_TEST(text_hot_path_perf_tagged_append) {
    using Clock = std::chrono::steady_clock;
    using namespace std::string_view_literals;
    const sfh::PunctuationRules rules;
    const auto run = [&](bool incremental) {
        const auto start = Clock::now();
        std::size_t repairs{};
        for (int round = 0; round < 100; ++round) {
            sfh::InterwordAppendCursor cursor;
            std::string text;
            for (int append = 0; append < 100; ++append) {
                const auto boundary = text.size();
                text += append % 25 == 0 ? "祂以 黑豹的<i>面目</i>现身"sv
                                         : "<i>祂以黑豹</i>的面目现身"sv;
                std::string output;
                const bool changed = incremental
                    ? sfh::repair_chinese_interword_append_utf8(text, boundary, cursor, output, rules)
                    : sfh::repair_chinese_boundaries_utf8(text, output, rules, false);
                if (changed) {
                    ++repairs;
                    text.swap(output);
                }
            }
            SFH_REQUIRE(text.size() == 3400);
        }
        SFH_REQUIRE(repairs == 400);
        return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
    };
    std::array<double, 5> full{}, incremental{};
    for (std::size_t i = 0; i < full.size(); ++i) {
        full[i] = run(false);
        incremental[i] = run(true);
    }
    std::ranges::sort(full);
    std::ranges::sort(incremental);
    std::printf("PERF tagged append 100x100 median: full %.3f ms, incremental %.3f ms\n",
                full[2], incremental[2]);
}

SFH_TEST(text_hot_path_perf_punctuation_table_reuse) {
    using Clock = std::chrono::steady_clock;
    const auto rules = sfh::compiled_punctuation_rules();
    const sfh::CompiledPunctuationRules compiled(rules);
    constexpr std::string_view input = "你 拔出长剑，!怪物退后。 ，你 再次进攻？？";
    std::string expected;
    SFH_REQUIRE(sfh::repair_chinese_boundaries_utf8(input, expected, rules));
    const auto run = [&](bool reuse) {
        const auto start = Clock::now();
        std::size_t repaired{};
        for (int i = 0; i < 100000; ++i) {
            std::string output;
            const bool changed = reuse ? compiled.repair(input, output)
                : sfh::repair_chinese_boundaries_utf8(input, output, rules);
            if (changed && output == expected) ++repaired;
        }
        SFH_REQUIRE(repaired == 100000);
        return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
    };
    std::array<double, 5> one_shot{}, reused{};
    for (std::size_t i = 0; i < one_shot.size(); ++i) {
        one_shot[i] = run(false);
        reused[i] = run(true);
    }
    std::ranges::sort(one_shot);
    std::ranges::sort(reused);
    std::printf("PERF punctuation 100k median: rebuild %.3f ms, reused %.3f ms\n",
                one_shot[2], reused[2]);
}

#include "sfh/typography_engine.h"
#include "test_framework.h"

#include <array>
#include <cfloat>
#include <cmath>
#include <cstring>
#include <limits>
#include <string_view>

namespace {

using sfh::GlyphMetricsCache;
using sfh::JisClass;
using sfh::TypographyLine;
constexpr auto synthetic = (std::numeric_limits<uint32_t>::max)();

struct TypographyRun {
    sfh::RunPlan plan;
    std::vector<GlyphMetricsCache> metrics;
    std::vector<int16_t> kern;

    explicit TypographyRun(std::u32string_view text) {
        for (const uint32_t cp : text) {
            const bool carrier = cp == 0x200B;
            plan.positions.push_back({cp, carrier ? synthetic : 0u, sfh::Glyph{cp}});
            plan.tokens.push_back(static_cast<uint8_t>(carrier ? sfh::BreakToken::word : sfh::BreakToken::ordinary));
            metrics.push_back({0.05f, 0.05f, 1.0f, 1200.0f, sfh::jis_class(cp)});
        }
        kern.resize(text.size());
    }

    void space(sfh::TypographyOptions options = {}) { sfh::apply_spacing(plan, metrics, options, kern); }
};

bool close_enough(float a, float b) noexcept { return std::abs(a-b) < 0.0001f; }

}

SFH_TEST(typography_engine_classifies_jis_punctuation_kana_and_width_variants) {
    SFH_REQUIRE(sfh::jis_class(U'丹') == JisClass::han);
    SFH_REQUIRE(sfh::jis_class(0x20000) == JisClass::han);
    SFH_REQUIRE(sfh::jis_class(U'é') == JisClass::latin);
    SFH_REQUIRE(sfh::jis_class(U'５') == JisClass::latin);
    SFH_REQUIRE(sfh::jis_class(U'ﬃ') == JisClass::latin);
    SFH_REQUIRE(sfh::jis_class(U'〝') == JisClass::opening);
    SFH_REQUIRE(sfh::jis_class(U'〟') == JisClass::closing);
    SFH_REQUIRE(sfh::jis_class(U'︑') == JisClass::comma);
    SFH_REQUIRE(sfh::jis_class(U'｡') == JisClass::full_stop);
    SFH_REQUIRE(sfh::jis_class(U'⁉') == JisClass::punctuation);
    SFH_REQUIRE(sfh::jis_class(U'・') == JisClass::middle_dot);
    SFH_REQUIRE(sfh::jis_class(U'〜') == JisClass::hyphen);
    SFH_REQUIRE(sfh::jis_class(U'‥') == JisClass::inseparable);
    SFH_REQUIRE(sfh::jis_class(U'々') == JisClass::iteration);
    SFH_REQUIRE(sfh::jis_class(U'ｰ') == JisClass::prolonged);
    SFH_REQUIRE(sfh::jis_class(U'ㇰ') == JisClass::small_kana);
    SFH_REQUIRE(sfh::jis_class(U'ユ') == JisClass::kana);
    SFH_REQUIRE(sfh::jis_class(U'￥') == JisClass::prefix);
    SFH_REQUIRE(sfh::jis_class(U'㎏') == JisClass::postfix);
    SFH_REQUIRE(sfh::jis_class(0xFE0F) == JisClass::combining);
    SFH_REQUIRE(sfh::jis_class(0x2060) == JisClass::word_joiner);
}

SFH_TEST(typography_engine_plans_supplementary_han_as_one_glyph) {
    const sfh::DiskHeader header{{'f', 'o', 'n', 't', 'e', 'x', '0', '2'},
        3, 0, 0, 1000, 800, 0, 1000, 64, 1.0f, {0, 0}};
    const std::array glyphs{sfh::DiskGlyph{u'A'}, sfh::DiskGlyph{0x20000}, sfh::DiskGlyph{0x20020}};
    std::array<std::byte, sizeof(header) + sizeof(glyphs)> bytes{};
    std::memcpy(bytes.data(), &header, sizeof(header));
    std::memcpy(bytes.data() + sizeof(header), glyphs.data(), sizeof(glyphs));
    const auto master = sfh::parse_font(bytes, {64, 64});
    SFH_REQUIRE(master.ok());

    sfh::RunPlan plan;
    const std::u16string_view text = u"A\U00020000\U00020020";
    SFH_REQUIRE(sfh::plan_text(*master.font, text, plan, sfh::KinsokuMode::strict, false) ==
                sfh::PlanError::none);
    SFH_REQUIRE(plan.positions.size() == 5 && plan.tokens.size() == 5);
    SFH_REQUIRE(plan.positions[0].codepoint == u'A');
    for (const size_t slot : {size_t{1}, size_t{3}}) {
        SFH_REQUIRE(plan.positions[slot].codepoint == 0x200B);
        SFH_REQUIRE(plan.tokens[slot] == static_cast<uint8_t>(sfh::BreakToken::word));
    }
    SFH_REQUIRE(plan.positions[2].glyph.codepoint == 0x20000);
    SFH_REQUIRE(plan.positions[4].glyph.codepoint == 0x20020);
    SFH_REQUIRE(plan.tokens[4] == static_cast<uint8_t>(sfh::BreakToken::ordinary));

    const uint16_t missing[] = {0xD840, 0xDC01};
    SFH_REQUIRE(sfh::plan_text(*master.font, missing, plan, sfh::KinsokuMode::strict, true) ==
                sfh::PlanError::none);
    SFH_REQUIRE(plan.positions.size() == 1 && plan.positions[0].codepoint == 0x20001);
    SFH_REQUIRE(sfh::plan_text(*master.font, missing, plan, sfh::KinsokuMode::strict, false) ==
                sfh::PlanError::missing_glyph);
    const uint16_t malformed[] = {0xDC00, u'A', 0xD840};
    for (const auto input : {std::span(malformed).first<2>(), std::span(malformed).last<2>()}) {
        SFH_REQUIRE(sfh::plan_text(*master.font, input, plan, sfh::KinsokuMode::strict, true) ==
                    sfh::PlanError::surrogate);
        SFH_REQUIRE(plan.positions.empty() && plan.tokens.empty());
    }
}

SFH_TEST(typography_engine_routes_breakable_spacing_and_optical_kerning) {
    TypographyRun run(U"A\u200B丹）\u200B（乙");
    run.metrics[3].rsb_em = 0.4f;
    run.metrics[5].lsb_em = 0.4f;
    run.kern[2] = 7;
    run.space();
    SFH_REQUIRE(run.plan.positions[1].glyph.x_advance == 200);
    SFH_REQUIRE(run.plan.positions[4].glyph.x_advance == -780);
    SFH_REQUIRE(run.kern[2] == 7);

    TypographyRun unbreakable(U"A\u200B丹");
    unbreakable.plan.tokens[1] = static_cast<uint8_t>(sfh::BreakToken::ordinary);
    unbreakable.space();
    SFH_REQUIRE(unbreakable.plan.positions[1].glyph.x_advance == 0);
    SFH_REQUIRE(unbreakable.kern[0] == 200);

    TypographyRun adjacent(U"甲・乙");
    adjacent.metrics[0].rsb_em = 0.1f;
    adjacent.metrics[1].lsb_em = 0.45f;
    adjacent.metrics[1].rsb_em = 0.25f;
    adjacent.kern[0] = 12;
    adjacent.space();
    SFH_REQUIRE(adjacent.kern[0] == -108);
    SFH_REQUIRE(adjacent.kern[1] == 0);

    TypographyRun threshold(U"甲。?乙");
    threshold.metrics[0].rsb_em = 0.45f;
    threshold.metrics[1].lsb_em = 0;
    threshold.metrics[1].rsb_em = 0;
    threshold.metrics[2].lsb_em = 0.15f;
    threshold.space();
    SFH_REQUIRE(threshold.kern[0] == 0 && threshold.kern[1] == 0);
    threshold.metrics[2].lsb_em = 0.25f;
    threshold.space();
    SFH_REQUIRE(threshold.kern[1] == -120);

    TypographyRun disabled(U"A\u200B丹\u200B２");
    disabled.space({sfh::KinsokuMode::strict, sfh::TypographyMode::standard, false});
    SFH_REQUIRE(disabled.plan.positions[1].glyph.x_advance == 0 && disabled.plan.positions[3].glyph.x_advance == 0);
    disabled.space({sfh::KinsokuMode::strict, sfh::TypographyMode::off, true});
    SFH_REQUIRE(disabled.plan.positions[1].glyph.x_advance == 200 && disabled.plan.positions[3].glyph.x_advance == 200);
    TypographyRun optical_off(U"甲・乙");
    optical_off.metrics[1].lsb_em = optical_off.metrics[1].rsb_em = 0.5f;
    optical_off.space({sfh::KinsokuMode::strict, sfh::TypographyMode::off, true});
    SFH_REQUIRE(optical_off.kern[0] == 0 && optical_off.kern[1] == 0);

    TypographyRun narrow(U"］\u200BA\u200B（乙Ａカ");
    narrow.metrics[0].rsb_em = narrow.metrics[4].lsb_em = 0.4f;
    narrow.space();
    SFH_REQUIRE(narrow.plan.positions[1].glyph.x_advance == 0);
    SFH_REQUIRE(narrow.plan.positions[3].glyph.x_advance == 0);
    SFH_REQUIRE(narrow.kern[5] == 200 && narrow.kern[6] == 0);
}

SFH_TEST(typography_engine_aligns_line_edges_and_hangs_only_terminal_stop_ink) {
    TypographyRun run(U"（甲。\u200B");
    run.metrics[0].lsb_em = 0.4f;
    run.metrics[2].lsb_em = 0.1f;
    run.metrics[2].rsb_em = 0.4f;
    constexpr TypographyLine line{3.0f, 2.0f, true, true, false, false, true, false};
    std::array<float, 4> delta{};
    const auto result = sfh::layout_typography_line(run.plan.positions, run.metrics, {}, line, delta);
    SFH_REQUIRE(close_enough(result.shift_em, -0.4f));
    SFH_REQUIRE(close_enough(delta[2], -0.4f));
    SFH_REQUIRE(delta[3] == 0);
    SFH_REQUIRE(close_enough(result.hanging_em, 0.2f));
    SFH_REQUIRE(close_enough(result.overflow_em, 0));
    run.plan.positions[2].codepoint = U'）';
    run.metrics[2].jis_class = JisClass::closing;
    const auto closing = sfh::layout_typography_line(run.plan.positions, run.metrics, {}, line, delta);
    SFH_REQUIRE(closing.hanging_em == 0 && close_enough(closing.overflow_em, 0.2f));
}

SFH_TEST(typography_engine_strict_line_consumes_punctuation_latin_then_han_budget) {
    TypographyRun run(U"甲\u200B（乙\u200BA\u200B丙\u200B丁");
    run.metrics[2].lsb_em = 0.6f;
    const sfh::TypographyOptions options{sfh::KinsokuMode::strict, sfh::TypographyMode::strict_mode, true};
    run.space(options);
    std::array<float, 10> delta{};
    TypographyLine line{10.1f, 10.0f, true, true, false, false, true, false};
    auto result = sfh::layout_typography_line(run.plan.positions, run.metrics, options, line, delta);
    SFH_REQUIRE(close_enough(delta[1], -0.1f));
    SFH_REQUIRE(delta[4] == 0 && delta[6] == 0 && delta[8] == 0 && close_enough(result.overflow_em, 0));
    line.width_em = 10.35f;
    result = sfh::layout_typography_line(run.plan.positions, run.metrics, options, line, delta);
    SFH_REQUIRE(close_enough(delta[1], -0.2f));
    SFH_REQUIRE(close_enough(delta[4], -0.075f) && close_enough(delta[6], -0.075f));
    SFH_REQUIRE(delta[8] == 0 && close_enough(result.overflow_em, 0));
    line.width_em = 10.5f;
    result = sfh::layout_typography_line(run.plan.positions, run.metrics, options, line, delta);
    SFH_REQUIRE(close_enough(delta[4], -1.0f/12.0f) && close_enough(delta[6], -1.0f/12.0f));
    SFH_REQUIRE(close_enough(delta[8], -0.02f));
    SFH_REQUIRE(close_enough(result.overflow_em, 0.5f-0.2f-1.0f/6.0f-0.02f));
}

SFH_TEST(typography_engine_line_exclusions_and_separate_justification) {
    TypographyRun run(U"（甲\u200B乙 丙）");
    run.metrics.front().lsb_em = 0.4f;
    run.metrics.back().rsb_em = 0.4f;
    constexpr TypographyLine line{5.0f, 5.5f, true, true, false, false, true, false};
    const std::array<TypographyLine, 7> excluded{{
        {5, 5.5f, false, true, false, false, true, false},
        {5, 5.5f, true, false, false, false, true, false},
        {5, 5.5f, true, true, true, false, true, false},
        {5, 5.5f, true, true, false, true, true, false},
        {5, 5.5f, true, true, false, false, false, false},
        {5, 5.5f, true, true, false, false, true, true},
        {5, FLT_MAX, true, true, false, false, true, false},
    }};
    const std::array<float, 7> zero{};
    auto delta = zero;
    for (const auto flags : excluded) {
        delta.fill(1.0f);
        const auto result = sfh::layout_typography_line(run.plan.positions, run.metrics, {}, flags, delta);
        SFH_REQUIRE(result.shift_em == 0 && result.hanging_em == 0 && result.overflow_em == 0);
        SFH_REQUIRE(delta == zero);
    }
    sfh::layout_typography_line(run.plan.positions, run.metrics, {}, line, delta);
    SFH_REQUIRE(delta[2] == 0 && delta[4] == 0 && close_enough(delta[6], -0.4f));
    sfh::justify_typography_line(run.plan.positions, run.metrics, {}, line, delta);
    SFH_REQUIRE(delta[2] == 0.5f && delta[4] == 0 && delta[6] == 0);

    TypographyRun stretchy(U"甲\u200B乙");
    std::array<float, 3> stretch{};
    const sfh::TypographyOptions strict{sfh::KinsokuMode::strict, sfh::TypographyMode::strict_mode, true};
    sfh::justify_typography_line(stretchy.plan.positions, stretchy.metrics, strict,
        {2.0f, 1.99f, true, true, false, false, true, false}, stretch);
    SFH_REQUIRE(close_enough(stretch[1], -0.01f));
}

SFH_TEST(typography_engine_expands_punctuation_then_latin_then_han_gaps) {
    TypographyRun run(U"甲\u200B（乙\u200BA\u200B丙\u200B丁");
    run.metrics[2].lsb_em = 0.6f;
    run.space();
    std::array<float, 10> delta{};
    TypographyLine line{10.0f, 10.1f, true, true, false, false, true, false};
    sfh::justify_typography_line(run.plan.positions, run.metrics, {}, line, delta);
    SFH_REQUIRE(close_enough(delta[1], 0.1f));
    SFH_REQUIRE(delta[4] == 0 && delta[6] == 0 && delta[8] == 0);

    line.available_em = 10.3f;
    sfh::justify_typography_line(run.plan.positions, run.metrics, {}, line, delta);
    SFH_REQUIRE(close_enough(delta[1], 0.2f));
    SFH_REQUIRE(close_enough(delta[4], 0.05f) && close_enough(delta[6], 0.05f) && delta[8] == 0);

    line.available_em = 10.5f;
    sfh::justify_typography_line(run.plan.positions, run.metrics, {}, line, delta);
    SFH_REQUIRE(close_enough(delta[1], 0.2f));
    SFH_REQUIRE(close_enough(delta[4], 1.0f/12.0f) && close_enough(delta[6], 1.0f/12.0f));
    SFH_REQUIRE(close_enough(delta[8], 0.5f-0.2f-1.0f/6.0f));

    TypographyRun pair(U"甲。」");
    pair.metrics[1].rsb_em = 0.4f;
    pair.space();
    SFH_REQUIRE(pair.kern[1] == -360);
    std::array<float, 3> pair_delta{};
    line.available_em = 10.1f;
    sfh::justify_typography_line(pair.plan.positions, pair.metrics, {}, line, pair_delta);
    SFH_REQUIRE(pair_delta[0] == 0 && close_enough(pair_delta[1], 0.1f) && pair_delta[2] == 0);
}

SFH_TEST(typography_engine_justification_preserves_joined_spaces_and_number_groups) {
    TypographyRun run(U"甲\u2060乙\u00A0丙\u200Bぁ 1．\u200B2 A B");
    std::array<float, 16> delta{};
    constexpr TypographyLine line{10.0f, 10.6f, true, true, false, false, true, false};
    sfh::justify_typography_line(run.plan.positions, run.metrics, {}, line, delta);
    SFH_REQUIRE(delta[0] == 0 && delta[3] == 0 && delta[5] == 0 && delta[10] == 0);
    for (const auto i : {7u, 12u, 14u}) SFH_REQUIRE(close_enough(delta[i], 0.2f));
}

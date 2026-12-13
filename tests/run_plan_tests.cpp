#include "sfh/run_plan.h"
#include "sfh/typography_engine.h"
#include "test_framework.h"

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <memory>
#include <limits>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace {

using Bytes = std::vector<std::byte>;

std::unique_ptr<const sfh::MasterFont> make_master(uint16_t count, uint32_t first_codepoint) {
    sfh::DiskHeader header{};
    std::memcpy(header.magic, "fontex02", 8);
    header.glyph_count = count;
    header.units_per_em = 1000;
    header.atlas_size = 1024;

    Bytes bytes(sizeof(header) + size_t(count) * sizeof(sfh::DiskGlyph));
    std::memcpy(bytes.data(), &header, sizeof(header));
    for (uint32_t index = 0; index < count; ++index) {
        sfh::DiskGlyph glyph{};
        glyph.codepoint = first_codepoint + index;
        glyph.x_advance = 64;
        glyph.box_right = 64;
        glyph.box_bottom = 64;
        glyph.texture_x = static_cast<uint16_t>(index);
        std::memcpy(
            bytes.data() + sizeof(header) + size_t(index) * sizeof(glyph),
            &glyph,
            sizeof(glyph));
    }

    auto parsed = sfh::parse_font(bytes, {1024, 1024});
    SFH_REQUIRE(parsed.ok());
    return std::move(parsed.font);
}

}

SFH_TEST(run_plan_plans_600_distinct_han_positions_without_byte_ids) {
    auto master = make_master(600, 0x4E00u);
    std::u16string text;
    for (uint32_t index = 0; index < 600; ++index) {
        text.push_back(static_cast<char16_t>(0x4E00u + index));
    }

    auto result = sfh::build_run_plan(*master, text);

    SFH_REQUIRE(result.ok());
    SFH_REQUIRE(result.plan->positions.size() == 1199u);
    SFH_REQUIRE(result.plan->tokens.size() == 1199u);
    SFH_REQUIRE(result.plan->positions[1198].codepoint == 0x4E00u + 599u);
    SFH_REQUIRE(result.plan->positions[1198].glyph_index == 599u);
    SFH_REQUIRE(result.plan->positions[1198].glyph.codepoint == 0x4E00u + 599u);
    SFH_REQUIRE(&result.plan->positions[1198].glyph != master->glyph_for(0x4E00u + 599u));
    SFH_REQUIRE(result.plan->tokens[1198] == uint8_t(sfh::BreakToken::ordinary));
}

SFH_TEST(run_plan_classifies_break_tokens) {
    const char16_t word_breaks[] = {
        u'\t', u' ', u'\u00A0'
    };
    for (const auto ch : word_breaks) {
        SFH_REQUIRE(sfh::classify_break(ch) == sfh::BreakToken::word);
    }

    SFH_REQUIRE(sfh::classify_break(u'\n') == sfh::BreakToken::both);
    SFH_REQUIRE(sfh::classify_break(u'\r') == sfh::BreakToken::both);

    const char16_t ordinary_breaks[] = {
        u'\u3400', u'\u4DBF', u'\u4E00', u'\u9FFF', u'\uF900', u'\uFAFF',
        u'\uFF08', u'\u300A', u'\u300C', u'\u300E', u'\u3010', u'\u3014', u'\u3008',
        u'\uFF0C', u'\u3002', u'\uFF01', u'\uFF1F', u'\uFF1B', u'\uFF1A', u'\u3001',
        u'\uFF09', u'\u300B', u'\u300D', u'\u300F', u'\u3011', u'\u3015', u'\u3009', u'A'
    };
    for (const auto ch : ordinary_breaks) {
        SFH_REQUIRE(sfh::classify_break(ch) == sfh::BreakToken::ordinary);
    }
}

std::unique_ptr<const sfh::MasterFont> make_master(
    std::initializer_list<uint32_t> codepoints,
    std::initializer_list<sfh::DiskLigature> ligatures = {}) {
    sfh::DiskHeader header{};
    std::memcpy(header.magic, "fontex02", 8);
    header.glyph_count = static_cast<uint16_t>(codepoints.size());
    header.units_per_em = 1000;
    header.atlas_size = 1024;
    header.ligature_count = static_cast<uint16_t>(ligatures.size());

    Bytes bytes(sizeof(header) + codepoints.size() * sizeof(sfh::DiskGlyph) + ligatures.size()*sizeof(sfh::DiskLigature));
    std::memcpy(bytes.data(), &header, sizeof(header));
    size_t index = 0;
    for (const auto codepoint : codepoints) {
        sfh::DiskGlyph glyph{};
        glyph.codepoint = codepoint;
        glyph.x_advance = 64;
        glyph.box_right = 64;
        glyph.box_bottom = 64;
        glyph.texture_x = static_cast<uint16_t>(index);
        glyph.tail = static_cast<uint16_t>(0x4000u + index);
        std::memcpy(bytes.data() + sizeof(header) + index * sizeof(glyph), &glyph,
                    sizeof(glyph));
        ++index;
    }

    if (ligatures.size()) std::memcpy(bytes.data()+sizeof(header)+codepoints.size()*sizeof(sfh::DiskGlyph),
                                   ligatures.begin(),ligatures.size()*sizeof(sfh::DiskLigature));
    auto parsed = sfh::parse_font(bytes, {header.atlas_size, header.atlas_size});
    SFH_REQUIRE(parsed.ok());
    return std::move(parsed.font);
}

SFH_TEST(run_plan_preserves_native_ligatures_in_mixed_distance_text) {
    auto master = make_master({0x4E00u,'f','i',0xFB00u,0xFB03u},
                               {{'f','f',0xFB00u,0},{0xFB00u,'i',0xFB03u,0}});
    auto result = sfh::build_run_plan(*master,std::u16string{u"一ffi一"});
    SFH_REQUIRE(result.ok());
    SFH_REQUIRE(result.plan->positions.size()==5);
    SFH_REQUIRE(result.plan->positions[2].codepoint==0xFB03u);
    SFH_REQUIRE(result.plan->positions[2].glyph.tail==master->glyph_for(0xFB03u)->tail);
    SFH_REQUIRE(result.plan->tokens == std::vector<uint8_t>({0, 1, 0, 1, 0}));
}

SFH_TEST(run_plan_does_not_mark_wrapped_han_glyphs_as_discardable_word_breaks) {
    const char16_t wrapped_without_loss[] = {
        u'\u72EC', u'\u754C', u'\u626F',
        u'\u3400', u'\u4E00', u'\u9FFF', u'\uF900', u'\uFAFF',
    };
    for (const auto ch : wrapped_without_loss) {
        SFH_REQUIRE(sfh::classify_break(ch) == sfh::BreakToken::ordinary);
    }

    SFH_REQUIRE(sfh::classify_break(u' ') == sfh::BreakToken::word);
    SFH_REQUIRE(sfh::classify_break(u'\n') == sfh::BreakToken::both);
    SFH_REQUIRE(sfh::classify_break(u'\r') == sfh::BreakToken::both);
}

SFH_TEST(run_plan_inserts_invisible_word_break_between_han_glyphs) {
    auto master = make_master(2, 0x4E00u);

    auto result = sfh::build_run_plan(*master, std::u16string{u"\u4E00\u4E01"});

    SFH_REQUIRE(result.ok());
    SFH_REQUIRE(result.plan->positions.size() == 3u);
    SFH_REQUIRE(result.plan->tokens == std::vector<uint8_t>({
        uint8_t(sfh::BreakToken::ordinary),
        uint8_t(sfh::BreakToken::word),
        uint8_t(sfh::BreakToken::ordinary),
    }));
    const auto& invisible = result.plan->positions[1];
    SFH_REQUIRE(invisible.codepoint == 0x200Bu);
    SFH_REQUIRE(invisible.glyph_index == (std::numeric_limits<uint32_t>::max)());
    SFH_REQUIRE(invisible.glyph.codepoint == 0x200Bu);
    SFH_REQUIRE(invisible.glyph.x_advance == 0);
    SFH_REQUIRE(invisible.glyph.offset_x == 0);
    SFH_REQUIRE(invisible.glyph.offset_y == 0);
    SFH_REQUIRE(invisible.glyph.box_right == 0);
    SFH_REQUIRE(invisible.glyph.box_bottom == 0);
}

SFH_TEST(run_plan_invisible_breaks_respect_cjk_opening_and_closing_punctuation) {
    auto master = make_master({0x201Cu, 0x4E00u, 0x3002u, 0x4E01u, 0x201Du,
                               0xFF0Eu, 0x4E02u});

    const auto opening = sfh::build_run_plan(*master, std::u16string{u"\u201C\u4E00"});
    SFH_REQUIRE(opening.ok());
    SFH_REQUIRE(opening.plan->positions.size() == 2u);

    const auto closing = sfh::build_run_plan(*master, std::u16string{u"\u4E00\u3002\u4E01"});
    SFH_REQUIRE(closing.ok());
    SFH_REQUIRE(closing.plan->positions.size() == 4u);
    SFH_REQUIRE(closing.plan->positions[2].codepoint == 0x200Bu);

    const auto quote = sfh::build_run_plan(*master, std::u16string{u"\u4E00\u201D"});
    SFH_REQUIRE(quote.ok());
    SFH_REQUIRE(quote.plan->positions.size() == 2u);

    const auto fullwidth_period = sfh::build_run_plan(
        *master, std::u16string{u"\u4E00\uFF0E\u4E02"});
    SFH_REQUIRE(fullwidth_period.ok());
    SFH_REQUIRE(fullwidth_period.plan->positions.size() == 4u);
    SFH_REQUIRE(fullwidth_period.plan->positions[2].codepoint == 0x200Bu);
}

SFH_TEST(run_plan_narrow_line_backs_up_before_spell_and_explicit_space_comma) {
    const auto master = make_master({u'你', u'放', u'一', u'个', u'D', u'O', u'P', u' ', u'，', u'我', u'们'});
    const std::u16string text = u"你放一个DOP ，我们";
    const auto result = sfh::build_run_plan(*master, text);
    SFH_REQUIRE(result.ok());
    const auto& plan = *result.plan;
    std::u16string visible;
    std::vector<size_t> breaks;
    for (size_t index = 0; index < plan.positions.size(); ++index) {
        const auto& position = plan.positions[index];
        if (plan.tokens[index] == uint8_t(sfh::BreakToken::word)) {
            SFH_REQUIRE(position.codepoint == 0x200Bu && position.glyph.x_advance == 0);
            breaks.push_back(visible.size());
        } else {
            visible.push_back(static_cast<char16_t>(position.codepoint));
            if (position.codepoint == u' ') {
                SFH_REQUIRE(position.glyph_index == master->index_for(u' '));
                SFH_REQUIRE(position.glyph.x_advance == master->glyph_for(u' ')->x_advance);
                SFH_REQUIRE(position.glyph.tail == master->glyph_for(u' ')->tail);
            }
        }
    }
    SFH_REQUIRE(visible == text);
    SFH_REQUIRE(breaks == std::vector<size_t>({1, 2, 3, 4, 9, 10}));

    for (size_t columns = 7; columns <= 9; ++columns) {
        size_t advance = 0;
        size_t next_line = 0;
        for (size_t index = 0; index < plan.positions.size(); ++index) {
            advance += plan.positions[index].glyph.x_advance;
            if (advance > columns * 64u) break;
            if (plan.tokens[index] == uint8_t(sfh::BreakToken::word)) next_line = index + 1;
        }
        SFH_REQUIRE(plan.positions[next_line].codepoint == (columns < 9 ? u'D' : u'我'));
    }
}

SFH_TEST(run_plan_keeps_punctuation_clusters_and_spaces_together_at_soft_breaks) {
    const auto master = make_master({u'甲', u'乙', u' ', u'“', u'‘', u'’', u'”', u'。', u'［', u'％',
                                     u'］', u'…', u'—', u'.', u',', u'Ａ', u'２', u'．'});
    const std::vector<std::u16string> groups = {
        u"甲  。”,", u"甲  ’”", u"“‘  甲", u"［  甲  ％］", u"甲……", u"甲——", u"甲 .", u"Ａ２．２",
    };
    for (const auto& group : groups) {
        const auto result = sfh::build_run_plan(*master, group);
        SFH_REQUIRE(result.ok());
        SFH_REQUIRE(result.plan->tokens == std::vector<uint8_t>(group.size(), 0));
        for (size_t index = 0; index < group.size(); ++index) {
            SFH_REQUIRE(result.plan->positions[index].codepoint == group[index]);
        }
    }
    const auto spaced = sfh::build_run_plan(*master, std::u16string{u"甲 乙"});
    SFH_REQUIRE(spaced.ok());
    SFH_REQUIRE(spaced.plan->tokens == std::vector<uint8_t>({0, 1, 0}));
    const auto newline = sfh::build_run_plan(*master, std::u16string{u"甲 \r\n 。”"});
    SFH_REQUIRE(newline.ok());
    SFH_REQUIRE(newline.plan->tokens == std::vector<uint8_t>({0, 1, 0, 3, 0, 0, 0}));
}

SFH_TEST(run_plan_synthesizes_zero_width_line_breaks_without_font_glyphs) {
    auto master = make_master({uint32_t(u' '), 0x4F60u, 0x597Du});

    const auto result = sfh::build_run_plan(
        *master, std::u16string{u"\u4F60\n\u597D\r\u4F60\u2028\u597D\u2029"});

    SFH_REQUIRE(result.ok());
    SFH_REQUIRE(result.plan->positions.size() == 8u);
    SFH_REQUIRE(result.plan->tokens == std::vector<uint8_t>({
        uint8_t(sfh::BreakToken::ordinary),
        uint8_t(sfh::BreakToken::both),
        uint8_t(sfh::BreakToken::ordinary),
        uint8_t(sfh::BreakToken::both),
        uint8_t(sfh::BreakToken::ordinary),
        uint8_t(sfh::BreakToken::both),
        uint8_t(sfh::BreakToken::ordinary),
        uint8_t(sfh::BreakToken::both),
    }));
    const auto* space = master->glyph_for(uint32_t(u' '));
    SFH_REQUIRE(space != nullptr);
    for (const auto index : {1u, 3u, 5u, 7u}) {
        const auto& position = result.plan->positions[index];
        SFH_REQUIRE(position.glyph_index == (std::numeric_limits<uint32_t>::max)());
        SFH_REQUIRE(position.glyph.codepoint == position.codepoint);
        SFH_REQUIRE(position.glyph.x_advance == space->x_advance);
        SFH_REQUIRE(position.glyph.tail == space->tail);
        SFH_REQUIRE(position.glyph.offset_x == 0);
        SFH_REQUIRE(position.glyph.offset_y == 0);
        SFH_REQUIRE(position.glyph.box_right == 0);
        SFH_REQUIRE(position.glyph.box_bottom == 0);
        SFH_REQUIRE(position.glyph.texture_x == 0);
        SFH_REQUIRE(position.glyph.texture_y == 0);
    }
}

SFH_TEST(run_plan_treats_crlf_as_one_break_without_losing_positions) {
    auto master = make_master({uint32_t(u' '), 0x4F60u, 0x597Du});
    const std::u16string text{u"\u4F60\r\n\n\u597D"};

    const auto result = sfh::build_run_plan(*master, text);

    SFH_REQUIRE(result.ok());
    SFH_REQUIRE(result.plan->positions.size() == text.size());
    SFH_REQUIRE(result.plan->positions[1].codepoint == uint32_t(u'\r'));
    SFH_REQUIRE(result.plan->positions[2].codepoint == uint32_t(u'\n'));
    SFH_REQUIRE(result.plan->positions[3].codepoint == uint32_t(u'\n'));
    SFH_REQUIRE(result.plan->tokens == std::vector<uint8_t>({
        uint8_t(sfh::BreakToken::ordinary),
        uint8_t(sfh::BreakToken::ordinary),
        uint8_t(sfh::BreakToken::both),
        uint8_t(sfh::BreakToken::both),
        uint8_t(sfh::BreakToken::ordinary),
    }));
}

SFH_TEST(run_plan_rejects_missing_surrogate_and_index_overflow) {
    auto master = make_master(1, uint32_t(u'A'));

    SFH_REQUIRE(sfh::build_run_plan(*master, u"B").error == sfh::PlanError::missing_glyph);
    SFH_REQUIRE(sfh::build_run_plan(*master, std::u16string(1, char16_t(0xD800))).error
        == sfh::PlanError::surrogate);
    SFH_REQUIRE(sfh::build_run_plan(*master, std::u16string(1, char16_t(0xDFFF))).error
        == sfh::PlanError::surrogate);
    SFH_REQUIRE(sfh::build_run_plan(*master, std::u16string(16384, u'A')).error
        == sfh::PlanError::too_long);
    SFH_REQUIRE(sfh::build_run_plan(*master, std::u16string(16383, u'A')).ok());
}

SFH_TEST(run_plan_preserves_one_position_per_input_code_unit) {
    auto master = make_master(2, uint32_t(u'A'));
    const std::u16string text = u"AB";

    auto result = sfh::build_run_plan(*master, text);

    SFH_REQUIRE(result.ok());
    SFH_REQUIRE(result.plan->positions.size() == text.size());
    SFH_REQUIRE(result.plan->tokens.size() == text.size());
    SFH_REQUIRE(result.plan->positions[0].codepoint == uint32_t(u'A'));
    SFH_REQUIRE(result.plan->positions[1].codepoint == uint32_t(u'B'));
}

SFH_TEST(run_plan_accepts_empty_input) {
    auto master = make_master(1, uint32_t(u'A'));

    auto result = sfh::build_run_plan(*master, std::span<const char16_t>{});

    SFH_REQUIRE(result.ok());
    SFH_REQUIRE(result.plan->positions.empty());
    SFH_REQUIRE(result.plan->tokens.empty());
}

SFH_TEST(run_plan_static_and_dynamic_share_breaks_ligatures_and_crlf) {
    const auto master = make_master({u'A', u'B', u'(', u')', u'（', u'）', u'f', u'i', u' ',
                                     0xFB00, 0xFB03, u'甲'},
                                    {{'f', 'f', 0xFB00, 0}, {0xFB00, 'i', 0xFB03, 0}});
    constexpr std::u16string_view input = u"A(ffi)B\r\n甲（A）B";
    sfh::RunPlan dynamic;
    const auto stat = sfh::build_run_plan(*master, input);
    SFH_REQUIRE(stat.ok());
    SFH_REQUIRE(sfh::plan_text(*master, input, dynamic, sfh::KinsokuMode::strict, true) == sfh::PlanError::none);
    SFH_REQUIRE(stat.plan->tokens == dynamic.tokens);
    SFH_REQUIRE(stat.plan->positions.size() == dynamic.positions.size());
    std::u16string planned;
    for (size_t i = 0; i < dynamic.positions.size(); ++i) {
        SFH_REQUIRE(dynamic.positions[i].glyph_index == stat.plan->positions[i].glyph_index);
        planned.push_back(static_cast<char16_t>(dynamic.positions[i].codepoint));
    }
    SFH_REQUIRE(planned == u"A\u200B(ﬃ)\u200BB\r\n甲\u200B（A）\u200BB");
    const auto missing = u"A龘B";
    SFH_REQUIRE(sfh::plan_text(*master, std::u16string_view{missing}, dynamic, sfh::KinsokuMode::strict, true)
        == sfh::PlanError::none);
    SFH_REQUIRE(dynamic.positions.size() == 5);
    SFH_REQUIRE(dynamic.positions[2].glyph_index == (std::numeric_limits<uint32_t>::max)()-1);
    SFH_REQUIRE(sfh::build_run_plan(*master, std::u16string_view{missing}).error == sfh::PlanError::missing_glyph);
}

SFH_TEST(run_plan_jis_strict_keeps_narrow_kana_iteration_and_joined_clusters) {
    const auto master = make_master({u'甲', u'乙', u'ぁ', u'々', u'ー', u'・', u'…', u'‥', u'〳', u'〵', u'—',
                                     u' ', u'Ａ', u'２', u'．', u'￥', u'㎏', u'\u00A0'});
    for (const std::u16string_view cluster : {u"甲ぁ", u"甲々", u"甲ー", u"甲・", u"甲 ぁ", u"￥２㎏",
                                              u"甲……‥", u"甲——", u"甲〳〵", u"Ａ２．２", u"甲\u00A0乙"}) {
        const auto result = sfh::build_run_plan(*master, cluster);
        SFH_REQUIRE(result.ok());
        SFH_REQUIRE(result.plan->tokens == std::vector<uint8_t>(cluster.size(), 0));
    }
    sfh::RunPlan loose;
    for (const std::u16string_view cluster : {u"甲ぁ", u"甲々", u"甲ー", u"甲・"}) {
        SFH_REQUIRE(sfh::plan_text(*master, cluster, loose, sfh::KinsokuMode::loose, false) == sfh::PlanError::none);
        SFH_REQUIRE(loose.tokens == std::vector<uint8_t>({0, 1, 0}));
        SFH_REQUIRE(loose.positions[1].codepoint == 0x200B);
    }
    SFH_REQUIRE(sfh::plan_text(*master, std::u16string_view{u"甲\u200Bぁ"}, loose, sfh::KinsokuMode::strict, false)
        == sfh::PlanError::none);
    SFH_REQUIRE(loose.tokens == std::vector<uint8_t>({0, 0, 0}));
}

SFH_TEST(run_plan_loose_allows_the_strict_only_jis_nonstarters) {
    const auto master = make_master({u'甲', u'·', u'・', u'：', u'；', u'～', u'々', u'°', u'℃', u'‰', u'％'});
    sfh::RunPlan plan;
    for (const char16_t cp : std::u16string_view{u"·・：；～々°℃‰％"}) {
        const std::u16string input{u'甲', cp};
        SFH_REQUIRE(sfh::plan_text(*master, input, plan, sfh::KinsokuMode::strict, false) == sfh::PlanError::none);
        SFH_REQUIRE(plan.tokens == std::vector<uint8_t>({0, 0}));
        SFH_REQUIRE(sfh::plan_text(*master, input, plan, sfh::KinsokuMode::loose, false) == sfh::PlanError::none);
        SFH_REQUIRE(plan.tokens == std::vector<uint8_t>({0, 1, 0}));
    }
}

SFH_TEST(run_plan_folds_han_ligatures_before_inserting_break_carriers) {
    const auto master = make_master({u'甲', u'乙', u'丙', u'丁'}, {{u'甲', u'乙', u'丁', 0}});
    constexpr std::u16string_view input = u"甲乙丙";
    for (const bool dynamic : {false, true}) {
        sfh::RunPlan plan;
        SFH_REQUIRE(sfh::plan_text(*master, input, plan, sfh::KinsokuMode::strict, dynamic)
            == sfh::PlanError::none);
        SFH_REQUIRE(plan.tokens == std::vector<uint8_t>({0, 1, 0}));
        SFH_REQUIRE(plan.positions[0].codepoint == u'丁');
        SFH_REQUIRE(plan.positions[0].glyph_index == master->index_for(u'丁'));
        SFH_REQUIRE(plan.positions[1].codepoint == 0x200B);
        SFH_REQUIRE(plan.positions[2].codepoint == u'丙');
    }
}

SFH_TEST(run_plan_keeps_explicit_zero_width_break_inside_decimal_group_inseparable) {
    const auto master = make_master({u'１', u'．', u'２'});
    const auto result = sfh::build_run_plan(*master, std::u16string_view{u"１．\u200B２"});
    SFH_REQUIRE(result.ok());
    SFH_REQUIRE(result.plan->tokens == std::vector<uint8_t>({0, 0, 0, 0}));
}

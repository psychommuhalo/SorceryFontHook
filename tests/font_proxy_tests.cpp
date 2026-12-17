#include "sfh/dynamic_font_atlas.h"
#include "sfh/font_proxy.h"
#include <chrono>
#include <cstdio>
#include "test_framework.h"

#include <array>
#include <atomic>
#include <bit>
#include <cstring>
#include <memory>
#include <string>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

namespace {

using sfh::Imp;
using sfh::ObjcClass;
using sfh::ObjcId;
using sfh::ObjcMethod;
using sfh::ObjcSuper;
using sfh::Selector;

template <typename Function>
Imp as_imp(Function function) {
    static_assert(sizeof(Function) == sizeof(Imp));
    return std::bit_cast<Imp>(function);
}

ObjcId proxy_at(uintptr_t value) {
    return reinterpret_cast<ObjcId>(value);
}

ObjcClass class_at(uintptr_t value) {
    return reinterpret_cast<ObjcClass>(value);
}

Selector selector_at(uintptr_t value) {
    return reinterpret_cast<Selector>(value);
}

ObjcMethod method_at(uintptr_t value) {
    return reinterpret_cast<ObjcMethod>(value);
}

constexpr std::array<const char*, 9> method_names{
    "header",
    "texture",
    "dataForGlyph:",
    "kerningForGlyph1:glyph2:",
    "glyphForChar:",
    "charForGlyph:",
    "isWordBreak:",
    "isLineBreak:",
    "dealloc",
};

constexpr std::array<const char*, 9> method_encodings{
    "r^{Header=[8c]ssssssssf[2s]}8@0:4",
    "@8@0:4",
    "r^{Glyph=IsssssSS}12@0:4C8",
    "s16@0:4C8C12",
    "C12@0:4I8",
    "I12@0:4C8",
    "i12@0:4C8",
    "i12@0:4C8",
    "v8@0:4",
};

int throwing_selector_index = -1;

int selector_index(Selector selector) {
    const auto value = reinterpret_cast<uintptr_t>(selector);
    return value >= 1 && value <= method_names.size() ? static_cast<int>(value - 1) : -1;
}

Selector fake_sel_register_name(const char* name) {
    for (size_t index = 0; index < method_names.size(); ++index) {
        if (static_cast<int>(index) == throwing_selector_index) throw index;
        if (std::strcmp(name, method_names[index]) == 0) return selector_at(index + 1);
    }
    return nullptr;
}

ObjcClass fake_objc_get_class(const char* name) {
    return std::strcmp(name, "AP_Font_Data") == 0 ? class_at(1) : nullptr;
}

ObjcMethod fake_class_get_instance_method(ObjcClass cls, Selector selector) {
    const auto index = selector_index(selector);
    return cls == class_at(1) && index >= 0 && index < static_cast<int>(method_encodings.size())
        ? method_at(static_cast<uintptr_t>(index + 1))
        : nullptr;
}

int bad_encoding_index = -1;
int throwing_encoding_index = -1;

const char* fake_method_get_type_encoding(ObjcMethod method) {
    const auto index = static_cast<int>(reinterpret_cast<uintptr_t>(method)) - 1;
    if (index == throwing_encoding_index) throw index;
    if (index == bad_encoding_index) return "bad";
    return index >= 0 && index < static_cast<int>(method_encodings.size())
        ? method_encodings[static_cast<size_t>(index)]
        : nullptr;
}

int super_dealloc_calls{};
ObjcClass observed_super_class{};

void fake_super_dealloc(ObjcId, Selector) {
    ++super_dealloc_calls;
}

Imp fake_objc_msg_lookup_super(ObjcSuper* value, Selector selector) {
    observed_super_class = value ? value->super_class : nullptr;
    return selector == selector_at(9) ? as_imp(&fake_super_dealloc) : nullptr;
}

ObjcClass fake_allocate_class_pair(ObjcClass parent, const char* name, size_t extra) {
    return parent == class_at(1) && std::strcmp(name, "SFH_FontDataProxy") == 0 && extra == 0
        ? class_at(2)
        : nullptr;
}

struct AddedMethod {
    Selector selector;
    Imp implementation;
    std::string encoding;
};

std::vector<AddedMethod> added_methods;
int fail_add_index = -1;
int dispose_calls{};
int register_calls{};

sfh::ObjcBool fake_class_add_method(ObjcClass cls, Selector selector, Imp implementation,
                                    const char* encoding) {
    const auto call_index = static_cast<int>(added_methods.size());
    added_methods.push_back({selector, implementation, encoding ? encoding : ""});
    return cls == class_at(2) && call_index != fail_add_index;
}

void fake_register_class_pair(ObjcClass cls) {
    if (cls == class_at(2)) ++register_calls;
}

void fake_dispose_class_pair(ObjcClass cls) {
    if (cls == class_at(2)) ++dispose_calls;
}

sfh::RuntimeApi make_runtime_api() {
    sfh::RuntimeApi api{};
    api.objc_getClass = &fake_objc_get_class;
    api.sel_registerName = &fake_sel_register_name;
    api.class_getInstanceMethod = &fake_class_get_instance_method;
    api.method_getTypeEncoding = &fake_method_get_type_encoding;
    api.objc_msg_lookup_super = &fake_objc_msg_lookup_super;
    api.objc_allocateClassPair = &fake_allocate_class_pair;
    api.class_addMethod = &fake_class_add_method;
    api.objc_registerClassPair = &fake_register_class_pair;
    api.objc_disposeClassPair = &fake_dispose_class_pair;
    return api;
}

struct Fixture {
    sfh::RuntimeApi api{make_runtime_api()};
    sfh::RuntimeBridge bridge{api};
    std::unique_ptr<sfh::ProxyRegistry> registry{std::make_unique<sfh::ProxyRegistry>(api)};
    ObjcClass proxy_class{};
};

Fixture& fixture() {
    static Fixture value;
    return value;
}

void ensure_registered() {
    auto& value = fixture();
    SFH_REQUIRE(value.registry != nullptr);
    if (!value.proxy_class) {
        value.proxy_class = sfh::register_proxy_class(value.bridge, *value.registry);
    }
    SFH_REQUIRE(value.proxy_class == class_at(2));
}

std::shared_ptr<const sfh::MasterFont> make_master(
    const std::vector<uint32_t>& codepoints,
    const std::vector<sfh::DiskKerning>& kernings = {}) {
    sfh::DiskHeader header{};
    std::memcpy(header.magic, "fontex02", 8);
    header.glyph_count = static_cast<uint16_t>(codepoints.size() + 1);
    header.kerning_count = static_cast<uint16_t>(kernings.size());
    header.units_per_em = 1000;
    header.atlas_size = 1;
    header.uv_scale = 1.0f;

    std::vector<std::byte> bytes(sizeof(header) + size_t(header.glyph_count) * sizeof(sfh::DiskGlyph)
                                 + kernings.size() * sizeof(sfh::DiskKerning));
    size_t offset = 0;
    std::memcpy(bytes.data() + offset, &header, sizeof(header));
    offset += sizeof(header);

    sfh::DiskGlyph missing{};
    missing.codepoint = '?';
    missing.x_advance = 64;
    std::memcpy(bytes.data() + offset, &missing, sizeof(missing));
    offset += sizeof(missing);

    for (const auto codepoint : codepoints) {
        sfh::DiskGlyph glyph{};
        glyph.codepoint = codepoint;
        glyph.x_advance = static_cast<int16_t>(64 + (codepoint & 31u));
        std::memcpy(bytes.data() + offset, &glyph, sizeof(glyph));
        offset += sizeof(glyph);
    }
    for (const auto& kerning : kernings) {
        std::memcpy(bytes.data() + offset, &kerning, sizeof(kerning));
        offset += sizeof(kerning);
    }

    auto parsed = sfh::parse_font(bytes, {1, 1});
    SFH_REQUIRE(parsed.ok());
    return std::shared_ptr<const sfh::MasterFont>{std::move(parsed.font)};
}

std::shared_ptr<sfh::DynamicFontAtlas> make_atlas(const sfh::MasterFont& master) {
    sfh::DynamicFontAtlasOptions options;
    options.primary.file = std::filesystem::path(__FILEW__).parent_path().parent_path()
        / L"config/font-shared/ChillDuanHeiSongPro_Regular.otf";
    options.calibration = sfh::DynamicFontCalibration{48.0f, 0.0f};
    constexpr std::array<uint8_t, 1> coverage{};
    auto atlas = sfh::DynamicFontAtlas::create(options, {master, coverage});
    SFH_REQUIRE(atlas);
    return atlas;
}

sfh::RunPlan make_plan(const sfh::MasterFont& master,
                       const std::vector<uint32_t>& codepoints,
                       const std::vector<uint8_t>& tokens) {
    SFH_REQUIRE(codepoints.size() == tokens.size());
    sfh::RunPlan plan;
    plan.positions.reserve(codepoints.size());
    plan.tokens = tokens;
    for (const auto codepoint : codepoints) {
        const auto index = master.index_for(codepoint);
        const auto* glyph = master.glyph_for(codepoint);
        SFH_REQUIRE(index.has_value());
        SFH_REQUIRE(glyph != nullptr);
        plan.positions.push_back({codepoint, *index, *glyph});
    }
    return plan;
}

static_assert(std::is_same_v<decltype(&sfh::proxy_header),
                             const sfh::Header* (*)(ObjcId, Selector) noexcept>);
static_assert(std::is_same_v<decltype(&sfh::proxy_texture),
                             ObjcId (*)(ObjcId, Selector) noexcept>);
static_assert(std::is_same_v<decltype(&sfh::proxy_data_for_glyph),
                             const sfh::Glyph* (*)(ObjcId, Selector, uint8_t) noexcept>);
static_assert(std::is_same_v<decltype(&sfh::proxy_kerning),
                             int16_t (*)(ObjcId, Selector, uint8_t, uint8_t) noexcept>);
static_assert(std::is_same_v<decltype(&sfh::proxy_glyph_for_char),
                             uint8_t (*)(ObjcId, Selector, uint32_t) noexcept>);
static_assert(std::is_same_v<decltype(&sfh::proxy_char_for_glyph),
                             uint32_t (*)(ObjcId, Selector, uint8_t) noexcept>);
static_assert(std::is_same_v<decltype(&sfh::proxy_is_word_break),
                             int (*)(ObjcId, Selector, uint8_t) noexcept>);
static_assert(std::is_same_v<decltype(&sfh::proxy_is_line_break),
                             int (*)(ObjcId, Selector, uint8_t) noexcept>);
static_assert(std::is_same_v<decltype(&sfh::proxy_dealloc),
                             void (*)(ObjcId, Selector) noexcept>);

}

SFH_TEST(proxy_registration_disposes_allocated_class_when_runtime_throws) {
    auto& value = fixture();
    throwing_encoding_index = 2;
    dispose_calls = 0;
    register_calls = 0;
    SFH_REQUIRE(sfh::register_proxy_class(value.bridge, *value.registry) == nullptr);
    SFH_REQUIRE(dispose_calls == 1);
    SFH_REQUIRE(register_calls == 0);
    throwing_encoding_index = -1;
}

SFH_TEST(proxy_registration_disposes_allocated_class_when_selector_throws) {
    const auto api = make_runtime_api();
    sfh::RuntimeBridge bridge{api};
    sfh::ProxyRegistry registry{api};
    throwing_selector_index = 2;
    added_methods.clear();
    dispose_calls = 0;
    register_calls = 0;

    SFH_REQUIRE(sfh::register_proxy_class(bridge, registry) == nullptr);
    SFH_REQUIRE(dispose_calls == 1);
    SFH_REQUIRE(register_calls == 0);

    throwing_selector_index = -1;
    fail_add_index = 0;
    SFH_REQUIRE(sfh::register_proxy_class(bridge, registry) == nullptr);
    SFH_REQUIRE(dispose_calls == 2);
    SFH_REQUIRE(register_calls == 0);
    fail_add_index = -1;
    added_methods.clear();
}

SFH_TEST(proxy_registration_validates_encodings_and_rolls_back_before_success) {
    auto& value = fixture();
    auto missing_selector_api = value.api;
    missing_selector_api.sel_registerName = nullptr;
    sfh::ProxyRegistry missing_selector_registry{missing_selector_api};
    added_methods.clear();
    dispose_calls = 0;
    register_calls = 0;
    SFH_REQUIRE(sfh::register_proxy_class(value.bridge, missing_selector_registry) == nullptr);
    SFH_REQUIRE(added_methods.empty());
    SFH_REQUIRE(dispose_calls == 0);
    SFH_REQUIRE(register_calls == 0);

    const auto lookup_super = value.api.objc_msg_lookup_super;
    value.api.objc_msg_lookup_super = nullptr;
    sfh::ProxyRegistry missing_super_registry{value.api};
    added_methods.clear();
    dispose_calls = 0;
    register_calls = 0;
    SFH_REQUIRE(sfh::register_proxy_class(value.bridge, missing_super_registry) == nullptr);
    SFH_REQUIRE(added_methods.empty());
    SFH_REQUIRE(dispose_calls == 0);
    SFH_REQUIRE(register_calls == 0);
    value.api.objc_msg_lookup_super = lookup_super;

    bad_encoding_index = 3;
    added_methods.clear();
    dispose_calls = 0;
    register_calls = 0;
    SFH_REQUIRE(sfh::register_proxy_class(value.bridge, *value.registry) == nullptr);
    SFH_REQUIRE(added_methods.empty());
    SFH_REQUIRE(dispose_calls == 1);
    SFH_REQUIRE(register_calls == 0);

    bad_encoding_index = -1;
    fail_add_index = 4;
    SFH_REQUIRE(sfh::register_proxy_class(value.bridge, *value.registry) == nullptr);
    SFH_REQUIRE(dispose_calls == 2);
    SFH_REQUIRE(register_calls == 0);

    fail_add_index = -1;
    added_methods.clear();
    value.proxy_class = sfh::register_proxy_class(value.bridge, *value.registry);
    SFH_REQUIRE(value.proxy_class == class_at(2));
    SFH_REQUIRE(register_calls == 1);
    SFH_REQUIRE(added_methods.size() == method_encodings.size());
    for (size_t index = 0; index < method_encodings.size(); ++index) {
        SFH_REQUIRE(added_methods[index].selector == selector_at(index + 1));
        SFH_REQUIRE(added_methods[index].implementation != nullptr);
        SFH_REQUIRE(added_methods[index].encoding == method_encodings[index]);
    }
}

SFH_TEST(proxy_page_sidecar_exposes_header_and_missing_glyph) {
    ensure_registered();
    auto& registry = *fixture().registry;
    const auto proxy = proxy_at(100);
    const auto master = make_master({0x4E39u});
    const auto atlas = make_atlas(*master);

    SFH_REQUIRE(registry.attach_page(proxy, master, atlas->header(), *master->missing_glyph(), atlas, 0, {}));
    const auto state = registry.find(proxy);
    SFH_REQUIRE(state != nullptr);
    SFH_REQUIRE(state->master == master);
    SFH_REQUIRE(state->header.glyph_count == master->header().glyph_count);
    SFH_REQUIRE(state->missing_glyph.codepoint == uint32_t('?'));
    SFH_REQUIRE(sfh::proxy_header(proxy, nullptr) == &state->header);
    SFH_REQUIRE(sfh::proxy_char_for_glyph(proxy, nullptr, 9) == uint32_t('?'));
    SFH_REQUIRE(sfh::proxy_glyph_for_char(proxy, nullptr, 0x4E39u) == 0);

    registry.erase(proxy);
    SFH_REQUIRE(!registry.find(proxy));
}

SFH_TEST(proxy_streams_by_position_not_token_value) {
    ensure_registered();
    auto& registry = *fixture().registry;
    const auto proxy = proxy_at(200);
    sfh::DiskKerning pair{};
    pair.left = 0x4E39u;
    pair.right = 0x4E3Au;
    pair.amount = -77;
    const auto master = make_master({0x4E39u, 0x4E3Au, 0x4E3Bu}, {pair});
    const auto atlas = make_atlas(*master);
    SFH_REQUIRE(registry.attach_page(proxy, master, atlas->header(), *master->missing_glyph(), atlas, 0, {}));
    const auto plan = make_plan(*master, {0x4E39u, 0x4E3Au, 0x4E3Bu}, {1, 1, 1});

    sfh::ConstructionScope scope(proxy, plan);
    const auto* a = sfh::proxy_data_for_glyph(proxy, nullptr, 1);
    const auto* b = sfh::proxy_data_for_glyph(proxy, nullptr, 1);
    const auto kern = sfh::proxy_kerning(proxy, nullptr, 1, 1);
    const auto* c = sfh::proxy_data_for_glyph(proxy, nullptr, 1);
    SFH_REQUIRE(a && a->codepoint == 0x4E39u);
    SFH_REQUIRE(b && b->codepoint == 0x4E3Au);
    SFH_REQUIRE(c && c->codepoint == 0x4E3Bu);
    SFH_REQUIRE(kern == -77);
    const auto report = scope.finish();
    SFH_REQUIRE(report.complete);
    SFH_REQUIRE(report.glyph_calls == 3u);
    registry.erase(proxy);
}

SFH_TEST(proxy_run_plan_and_glyph_timing) {
    ensure_registered();
    auto& registry = *fixture().registry;
    const auto proxy = proxy_at(201);
    const auto master = make_master({0x4E39u, 0x4E3Au, 0x4E3Bu});
    const auto atlas = make_atlas(*master);
    SFH_REQUIRE(registry.attach_page(proxy, master, atlas->header(), *master->missing_glyph(), atlas, 0, {}));
    const std::u16string_view text = u"\u4e39\u4e3a\u4e3b\u4e39\u4e3a\u4e3b";
    constexpr unsigned iterations = 100'000;
    unsigned completed = 0;
    sfh::RunPlan plan;
    const auto start = std::chrono::steady_clock::now();
    for (unsigned i = 0; i < iterations; ++i) {
        if (sfh::plan_text(*master, std::span<const char16_t>{text}, plan, sfh::KinsokuMode::strict, true) !=
            sfh::PlanError::none) break;
        sfh::ConstructionScope scope(proxy, plan);
        for (std::size_t index = 0; index < plan.positions.size(); ++index) {
            sfh::proxy_data_for_glyph(proxy, nullptr, 0);
            if (index) sfh::proxy_kerning(proxy, nullptr, 0, 0);
        }
        completed += scope.finish().complete;
    }
    const auto elapsed = std::chrono::duration<double, std::milli>(
        std::chrono::steady_clock::now() - start).count();
    std::printf("Run planning and proxy callbacks: %u runs in %.3f ms\n", iterations, elapsed);
    registry.erase(proxy);
    SFH_REQUIRE(completed == iterations);
}

SFH_TEST(proxy_rejects_nested_context_and_detects_mismatch) {
    ensure_registered();
    auto& registry = *fixture().registry;
    const auto proxy = proxy_at(300);
    const auto other = proxy_at(301);
    const auto master = make_master({0x4E39u, 0x4E3Au});
    const auto atlas = make_atlas(*master);
    SFH_REQUIRE(registry.attach_page(proxy, master, atlas->header(), *master->missing_glyph(), atlas, 0, {}));
    SFH_REQUIRE(registry.attach_page(other, master, atlas->header(), *master->missing_glyph(), atlas, 0, {}));
    const auto plan = make_plan(*master, {0x4E39u, 0x4E3Au}, {1, 1});

    sfh::ConstructionScope outer(proxy, plan);
    SFH_REQUIRE(!sfh::ConstructionScope::try_enter(proxy, plan));
    const auto* fallback = sfh::proxy_data_for_glyph(other, nullptr, 1);
    SFH_REQUIRE(fallback && fallback->codepoint == uint32_t('?'));
    sfh::proxy_data_for_glyph(proxy, nullptr, 1);
    const auto report = outer.finish();
    SFH_REQUIRE(!report.complete);
    SFH_REQUIRE(report.glyph_calls == 1u);
    registry.erase(other);
    registry.erase(proxy);
}

SFH_TEST(proxy_direct_nested_same_proxy_shadows_and_restores_outer_context) {
    ensure_registered();
    auto& registry = *fixture().registry;
    const auto proxy = proxy_at(320);
    const auto master = make_master({0x4E39u, 0x4E3Au});
    const auto atlas = make_atlas(*master);
    SFH_REQUIRE(registry.attach_page(proxy, master, atlas->header(), *master->missing_glyph(), atlas, 0, {}));
    const auto plan = make_plan(*master, {0x4E39u, 0x4E3Au}, {1, 1});

    sfh::ConstructionScope outer(proxy, plan);
    const auto* first = sfh::proxy_data_for_glyph(proxy, nullptr, 1);
    SFH_REQUIRE(first && first->codepoint == 0x4E39u);
    {
        sfh::ConstructionScope nested(proxy, plan);
        const auto* blocked = sfh::proxy_data_for_glyph(proxy, nullptr, 1);
        SFH_REQUIRE(blocked && blocked->codepoint == uint32_t('?'));
        const auto report = nested.finish();
        SFH_REQUIRE(!report.complete);
        SFH_REQUIRE(report.glyph_calls == 0u);
    }
    const auto* second = sfh::proxy_data_for_glyph(proxy, nullptr, 1);
    SFH_REQUIRE(second && second->codepoint == 0x4E3Au);
    SFH_REQUIRE(outer.finish().complete);
    registry.erase(proxy);
}

SFH_TEST(proxy_direct_nested_other_proxy_does_not_fail_outer_context) {
    ensure_registered();
    auto& registry = *fixture().registry;
    const auto outer_proxy = proxy_at(330);
    const auto nested_proxy = proxy_at(331);
    const auto master = make_master({0x4E39u});
    const auto atlas = make_atlas(*master);
    SFH_REQUIRE(registry.attach_page(outer_proxy, master, atlas->header(), *master->missing_glyph(), atlas, 0, {}));
    SFH_REQUIRE(registry.attach_page(nested_proxy, master, atlas->header(), *master->missing_glyph(), atlas, 0, {}));
    const auto plan = make_plan(*master, {0x4E39u}, {1});

    sfh::ConstructionScope outer(outer_proxy, plan);
    {
        sfh::ConstructionScope nested(nested_proxy, plan);
        const auto* blocked = sfh::proxy_data_for_glyph(nested_proxy, nullptr, 1);
        SFH_REQUIRE(blocked && blocked->codepoint == uint32_t('?'));
    }
    const auto* glyph = sfh::proxy_data_for_glyph(outer_proxy, nullptr, 1);
    SFH_REQUIRE(glyph && glyph->codepoint == 0x4E39u);
    SFH_REQUIRE(outer.finish().complete);
    registry.erase(nested_proxy);
    registry.erase(outer_proxy);
}

SFH_TEST(proxy_outer_first_finish_unlinks_finished_context_from_nested_scope) {
    ensure_registered();
    auto& registry = *fixture().registry;
    const auto proxy = proxy_at(340);
    const auto master = make_master({0x4E39u});
    const auto atlas = make_atlas(*master);
    SFH_REQUIRE(registry.attach_page(proxy, master, atlas->header(), *master->missing_glyph(), atlas, 0, {}));
    const auto plan = make_plan(*master, {0x4E39u}, {1});

    sfh::ConstructionScope outer(proxy, plan);
    sfh::ConstructionScope nested(proxy, plan);
    SFH_REQUIRE(!outer.finish().complete);
    const auto* blocked = sfh::proxy_data_for_glyph(proxy, nullptr, 1);
    SFH_REQUIRE(blocked && blocked->codepoint == uint32_t('?'));
    SFH_REQUIRE(!nested.finish().complete);
    const auto* fallback = sfh::proxy_data_for_glyph(proxy, nullptr, 1);
    SFH_REQUIRE(fallback && fallback->codepoint == uint32_t('?'));
    registry.erase(proxy);
}

SFH_TEST(proxy_middle_first_finish_skips_finished_frame_and_restores_outer_scope) {
    ensure_registered();
    auto& registry = *fixture().registry;
    const auto proxy = proxy_at(350);
    const auto master = make_master({0x4E39u});
    const auto atlas = make_atlas(*master);
    SFH_REQUIRE(registry.attach_page(proxy, master, atlas->header(), *master->missing_glyph(), atlas, 0, {}));
    const auto plan = make_plan(*master, {0x4E39u}, {1});

    sfh::ConstructionScope outer(proxy, plan);
    sfh::ConstructionScope middle(proxy, plan);
    sfh::ConstructionScope inner(proxy, plan);
    SFH_REQUIRE(!middle.finish().complete);
    SFH_REQUIRE(!inner.finish().complete);
    const auto* glyph = sfh::proxy_data_for_glyph(proxy, nullptr, 1);
    SFH_REQUIRE(glyph && glyph->codepoint == 0x4E39u);
    SFH_REQUIRE(outer.finish().complete);
    registry.erase(proxy);
}

SFH_TEST(proxy_move_updates_nested_link_before_non_lifo_finish) {
    ensure_registered();
    auto& registry = *fixture().registry;
    const auto proxy = proxy_at(360);
    const auto master = make_master({0x4E39u});
    const auto atlas = make_atlas(*master);
    SFH_REQUIRE(registry.attach_page(proxy, master, atlas->header(), *master->missing_glyph(), atlas, 0, {}));
    const auto plan = make_plan(*master, {0x4E39u}, {1});

    sfh::ConstructionScope outer(proxy, plan);
    sfh::ConstructionScope nested(proxy, plan);
    sfh::ConstructionScope moved(std::move(outer));
    SFH_REQUIRE(!moved.finish().complete);
    SFH_REQUIRE(!nested.finish().complete);
    auto fresh = sfh::ConstructionScope::try_enter(proxy, plan);
    SFH_REQUIRE(fresh.has_value());
    const auto* glyph = sfh::proxy_data_for_glyph(proxy, nullptr, 1);
    SFH_REQUIRE(glyph && glyph->codepoint == 0x4E39u);
    SFH_REQUIRE(fresh->finish().complete);
    registry.erase(proxy);
}

SFH_TEST(proxy_all_non_lifo_finishes_leave_try_enter_available) {
    ensure_registered();
    auto& registry = *fixture().registry;
    const auto proxy = proxy_at(370);
    const auto master = make_master({0x4E39u});
    const auto atlas = make_atlas(*master);
    SFH_REQUIRE(registry.attach_page(proxy, master, atlas->header(), *master->missing_glyph(), atlas, 0, {}));
    const auto plan = make_plan(*master, {0x4E39u}, {1});

    sfh::ConstructionScope outer(proxy, plan);
    sfh::ConstructionScope middle(proxy, plan);
    sfh::ConstructionScope inner(proxy, plan);
    SFH_REQUIRE(!outer.finish().complete);
    SFH_REQUIRE(!middle.finish().complete);
    SFH_REQUIRE(!inner.finish().complete);
    auto fresh = sfh::ConstructionScope::try_enter(proxy, plan);
    SFH_REQUIRE(fresh.has_value());
    const auto* glyph = sfh::proxy_data_for_glyph(proxy, nullptr, 1);
    SFH_REQUIRE(glyph && glyph->codepoint == 0x4E39u);
    SFH_REQUIRE(fresh->finish().complete);
    registry.erase(proxy);
}

SFH_TEST(proxy_break_callbacks_cover_all_semantic_tokens) {
    ensure_registered();
    constexpr std::array<int, 4> word{0, 1, 0, 1};
    constexpr std::array<int, 4> line{0, 0, 1, 1};
    for (uint8_t token = 0; token < 4; ++token) {
        SFH_REQUIRE(sfh::proxy_is_word_break(nullptr, nullptr, token) == word[token]);
        SFH_REQUIRE(sfh::proxy_is_line_break(nullptr, nullptr, token) == line[token]);
    }
}

SFH_TEST(proxy_outside_context_returns_sidecar_missing_glyph) {
    ensure_registered();
    auto& registry = *fixture().registry;
    const auto proxy = proxy_at(400);
    const auto master = make_master({0x4E39u});
    const auto atlas = make_atlas(*master);
    SFH_REQUIRE(registry.attach_page(proxy, master, atlas->header(), *master->missing_glyph(), atlas, 0, {}));

    const auto* glyph = sfh::proxy_data_for_glyph(proxy, nullptr, 1);
    SFH_REQUIRE(glyph && glyph->codepoint == uint32_t('?'));
    SFH_REQUIRE(sfh::proxy_kerning(proxy, nullptr, 1, 1) == 0);
    registry.erase(proxy);
}

SFH_TEST(proxy_dealloc_erases_sidecar_then_calls_current_superclass) {
    ensure_registered();
    auto& registry = *fixture().registry;
    const auto proxy = proxy_at(500);
    const auto master = make_master({0x4E39u});
    const auto atlas = make_atlas(*master);
    SFH_REQUIRE(registry.attach_page(proxy, master, atlas->header(), *master->missing_glyph(), atlas, 0, {}));
    super_dealloc_calls = 0;
    observed_super_class = nullptr;

    sfh::proxy_dealloc(proxy, selector_at(9));

    SFH_REQUIRE(!registry.find(proxy));
    SFH_REQUIRE(super_dealloc_calls == 1);
    SFH_REQUIRE(observed_super_class == class_at(1));
}

SFH_TEST(proxy_streams_four_threads_without_cross_thread_codepoints) {
    ensure_registered();
    auto& registry = *fixture().registry;
    constexpr size_t thread_count = 4;
    constexpr size_t positions_per_thread = 600;
    std::vector<uint32_t> all_codepoints;
    all_codepoints.reserve(thread_count * positions_per_thread);
    for (size_t index = 0; index < thread_count * positions_per_thread; ++index) {
        all_codepoints.push_back(0x4E00u + static_cast<uint32_t>(index));
    }
    const auto master = make_master(all_codepoints);
    const auto atlas = make_atlas(*master);
    std::array<sfh::RunPlan, thread_count> plans;
    std::array<ObjcId, thread_count> proxies{};
    std::array<sfh::ConstructionReport, thread_count> reports{};
    for (size_t thread = 0; thread < thread_count; ++thread) {
        const auto begin = all_codepoints.begin() + thread * positions_per_thread;
        std::vector<uint32_t> codepoints(begin, begin + positions_per_thread);
        plans[thread] = make_plan(*master, codepoints, std::vector<uint8_t>(positions_per_thread, 1));
        proxies[thread] = proxy_at(600 + thread);
        SFH_REQUIRE(registry.attach_page(proxies[thread], master, atlas->header(),
                                        *master->missing_glyph(), atlas, 0, {}));
    }

    std::atomic<bool> crossed{false};
    std::array<std::thread, thread_count> threads;
    for (size_t thread = 0; thread < thread_count; ++thread) {
        threads[thread] = std::thread([&, thread] {
            sfh::ConstructionScope scope(proxies[thread], plans[thread]);
            for (size_t position = 0; position < positions_per_thread; ++position) {
                const auto* glyph = sfh::proxy_data_for_glyph(proxies[thread], nullptr, 1);
                const auto expected = 0x4E00u + static_cast<uint32_t>(thread * positions_per_thread + position);
                if (!glyph || glyph->codepoint != expected) crossed.store(true, std::memory_order_relaxed);
            }
            reports[thread] = scope.finish();
        });
    }
    for (auto& thread : threads) thread.join();

    SFH_REQUIRE(!crossed.load(std::memory_order_relaxed));
    for (size_t thread = 0; thread < thread_count; ++thread) {
        SFH_REQUIRE(reports[thread].complete);
        SFH_REQUIRE(reports[thread].glyph_calls == positions_per_thread);
        registry.erase(proxies[thread]);
    }
}

SFH_TEST(proxy_duplicate_attach_page_preserves_sidecar) {
    ensure_registered();
    auto& registry = *fixture().registry;
    const auto proxy = proxy_at(900);
    const auto master = make_master({0x4E39u});
    const auto atlas = make_atlas(*master);

    SFH_REQUIRE(registry.attach_page(proxy, master, atlas->header(), *master->missing_glyph(), atlas, 0, {}));
    const auto state = registry.find(proxy);
    SFH_REQUIRE(!registry.attach_page(proxy, master, atlas->header(), *master->missing_glyph(), atlas, 0, {}));
    SFH_REQUIRE(state && registry.find(proxy) == state);
    registry.erase(proxy);
}

SFH_TEST(proxy_callbacks_and_super_dealloc_survive_registry_facade_destruction) {
    ensure_registered();
    auto& value = fixture();
    const auto proxy = proxy_at(950);
    const auto master = make_master({0x4E39u});
    const auto atlas = make_atlas(*master);
    SFH_REQUIRE(value.registry->attach_page(proxy, master, atlas->header(), *master->missing_glyph(), atlas, 0, {}));
    super_dealloc_calls = 0;
    observed_super_class = nullptr;

    value.registry.reset();
    std::thread callback_thread([&] {
        SFH_REQUIRE(sfh::proxy_data_for_glyph(proxy, nullptr, 1) == nullptr);
        sfh::proxy_dealloc(proxy, selector_at(9));
    });
    callback_thread.join();

    SFH_REQUIRE(super_dealloc_calls == 1);
    SFH_REQUIRE(observed_super_class == class_at(1));
}

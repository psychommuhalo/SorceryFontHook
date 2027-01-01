#include "sfh/dynamic_font_atlas.h"
#include "sfh/font_proxy.h"
#include "sfh/hook_slot.h"
#include "test_framework.h"
#include "test_objc_stub.h"

#include <array>
#include <chrono>
#include <thread>
#include <vector>

namespace {
using namespace sfh;

struct Method {
    const char* name;
    const char* encoding;
    Imp callback;
};

const Method methods[]{
    {"header", "r^{Header=[8c]ssssssssf[2s]}8@0:4", callback_imp(&proxy_header)},
    {"texture", "@8@0:4", callback_imp(&proxy_texture)},
    {"dataForGlyph:", "r^{Glyph=IsssssSS}12@0:4C8", callback_imp(&proxy_data_for_glyph)},
    {"kerningForGlyph1:glyph2:", "s16@0:4C8C12", callback_imp(&proxy_kerning)},
    {"glyphForChar:", "C12@0:4I8", callback_imp(&proxy_glyph_for_char)},
    {"charForGlyph:", "I12@0:4C8", callback_imp(&proxy_char_for_glyph)},
    {"isWordBreak:", "i12@0:4C8", callback_imp(&proxy_is_word_break)},
    {"isLineBreak:", "i12@0:4C8", callback_imp(&proxy_is_line_break)},
    {"dealloc", "v8@0:4", callback_imp(&proxy_dealloc)},
};

int super_calls{};
void super_dealloc(ObjcId self, Selector) {
    SFH_REQUIRE(!proxy_header(self, nullptr));
    ++super_calls;
}

struct Fixture {
    test::StubRuntime runtime;
    RuntimeApi api = runtime.api();
    RuntimeBridge bridge{api};
    ObjcClass parent = runtime.add_class("AP_Font_Data");
    std::unique_ptr<ProxyRegistry> registry = std::make_unique<ProxyRegistry>(api);
    ObjcClass subclass{};

    Fixture() {
        for (const auto& method : methods)
            runtime.add_method(parent, method.name, nullptr, method.encoding);
        runtime.find_method(parent, runtime.selector("dealloc"))->implementation = callback_imp(&super_dealloc);
    }
};

Fixture& runtime_fixture() {
    static Fixture fixture;
    return fixture;
}

Fixture& registered() {
    auto& fixture = runtime_fixture();
    if (!fixture.subclass) {
        fixture.subclass = register_proxy_class(fixture.bridge, *fixture.registry);
        SFH_REQUIRE(fixture.subclass && fixture.subclass->parent == fixture.parent);
        SFH_REQUIRE(fixture.api.objc_getClass("SFH_FontDataProxy") == fixture.subclass);
        for (const auto& method : methods) {
            const auto sel = fixture.runtime.selector(method.name);
            const auto installed = fixture.runtime.find_method(fixture.subclass, sel);
            SFH_REQUIRE(installed && installed->implementation == method.callback);
            SFH_REQUIRE(installed->encoding == method.encoding);
        }
    }
    return fixture;
}

std::shared_ptr<const MasterFont> make_master() {
    struct FontBytes {
        DiskHeader header{};
        DiskGlyph glyphs[2401]{};
        DiskKerning pair{u'丹', u'为', -77, 0};
    } bytes;
    auto& header = bytes.header;
    std::memcpy(header.magic, "fontex02", 8);
    header.glyph_count = 2401;
    header.kerning_count = 1;
    header.units_per_em = 1000;
    header.atlas_size = 1;
    header.uv_scale = 1.f;
    for (unsigned i = 0; i < header.glyph_count; ++i) {
        bytes.glyphs[i].codepoint = i ? 0x4E00u + i - 1 : '?';
        bytes.glyphs[i].x_advance = 64;
    }
    auto parsed = parse_font(std::as_bytes(std::span{&bytes, 1}), {1, 1});
    SFH_REQUIRE(parsed.ok());
    return std::shared_ptr<const MasterFont>{std::move(parsed.font)};
}

std::shared_ptr<DynamicFontAtlas> make_atlas(const MasterFont& master) {
    DynamicFontAtlasOptions options;
    options.primary.file = std::filesystem::path(__FILEW__).parent_path().parent_path()
        / L"config/font-shared/ChillDuanHeiSongPro_Regular.otf";
    options.calibration = DynamicFontCalibration{48.0f, 0.0f};
    constexpr std::array<uint8_t, 1> coverage{};
    auto atlas = DynamicFontAtlas::create(options, {master, coverage});
    SFH_REQUIRE(atlas);
    return atlas;
}

const auto& western_font() {
    static const auto font = make_master();
    return font;
}

struct Page {
    Fixture& fixture = registered();
    ObjcId proxy = reinterpret_cast<ObjcId>(this);
    const std::shared_ptr<const MasterFont>& master = western_font();

    Page() {
        fixture.runtime.objects[proxy] = fixture.subclass;
        SFH_REQUIRE(attach());
    }

    ~Page() {
        if (fixture.registry) fixture.registry->erase(proxy);
        fixture.runtime.objects.erase(proxy);
    }

    bool attach() const {
        static const auto atlas = make_atlas(*master);
        return fixture.registry->attach_page(proxy, master, atlas->header(), *master->missing_glyph(), atlas, 0, {});
    }

    RunPlan plan(uint32_t first, size_t count) const {
        RunPlan result;
        result.tokens.assign(count, 1);
        for (uint32_t cp = first; cp < first + count; ++cp)
            result.positions.push_back({cp, master->index_for(cp).value(), *master->glyph_for(cp)});
        return result;
    }

    uint32_t next() const {
        const auto glyph = proxy_data_for_glyph(proxy, nullptr, 1);
        SFH_REQUIRE(glyph);
        return glyph->codepoint;
    }
};
} // namespace

SFH_TEST(proxy_registration_validates_encodings_and_rolls_back_before_success) {
    auto& f = runtime_fixture();
    const auto rejected = [&](RuntimeApi api) {
        ProxyRegistry registry(api);
        SFH_REQUIRE(!register_proxy_class(f.bridge, registry));
        SFH_REQUIRE(!f.runtime.classes.contains("SFH_FontDataProxy"));
    };
    auto api = f.api;
    api.objc_msg_lookup_super = nullptr;
    rejected(api);
    api = f.api;
    api.sel_registerName = nullptr;
    rejected(api);
    api.sel_registerName = [](const char*) -> Selector { throw 1; };
    rejected(api);
    api = f.api;
    api.method_getTypeEncoding = [](ObjcMethod) -> const char* { throw 1; };
    rejected(api);
    api = f.api;
    api.class_addMethod = [](ObjcClass cls, Selector sel, Imp imp, const char* type) -> ObjcBool {
        return cls->methods.size() < 4 && test::StubRuntime::add_method(cls, sel, imp, type);
    };
    rejected(api);
    const auto kern = f.runtime.find_method(f.parent, f.runtime.selector(methods[3].name));
    kern->encoding = "i8@0:4";
    rejected(f.api);
    kern->encoding = methods[3].encoding;
    registered();
}

SFH_TEST(proxy_page_sidecar_exposes_header_and_missing_glyph) {
    Page page;
    const auto proxy = page.proxy;
    auto& registry = *page.fixture.registry;
    const auto original = registry.find(proxy);
    SFH_REQUIRE(original && !page.attach() && registry.find(proxy) == original);
    SFH_REQUIRE(proxy_header(proxy, nullptr)->glyph_count == page.master->header().glyph_count);
    SFH_REQUIRE(proxy_char_for_glyph(proxy, nullptr, 9) == '?');
    SFH_REQUIRE(proxy_glyph_for_char(proxy, nullptr, u'丹') == 0);
    SFH_REQUIRE(page.next() == '?' && proxy_kerning(proxy, nullptr, 1, 1) == 0);
    const auto sel = page.fixture.runtime.selector("dealloc");
    const auto callback = page.fixture.api.objc_msg_lookup(proxy, sel);
    const auto before = super_calls;
    typed_imp<decltype(&proxy_dealloc)>(callback)(proxy, sel);
    SFH_REQUIRE(!registry.find(proxy) && super_calls == before + 1);
}

SFH_TEST(proxy_streams_by_position_not_token_value) {
    Page page;
    const auto plan = page.plan(u'丹', 3);
    ConstructionScope scope(page.proxy, plan);
    SFH_REQUIRE(page.next() == u'丹');
    SFH_REQUIRE(page.next() == u'为');
    SFH_REQUIRE(proxy_kerning(page.proxy, nullptr, 1, 1) == -77);
    SFH_REQUIRE(page.next() == u'主');
    const auto report = scope.finish();
    SFH_REQUIRE(report.complete && report.glyph_calls == 3);
}

SFH_TEST(proxy_rejects_nested_context_and_detects_mismatch) {
    Page page, other;
    const auto plan = page.plan(u'丹', 2);
    for (auto* target : {&page, &other}) {
        ConstructionScope outer(page.proxy, plan);
        SFH_REQUIRE(page.next() == u'丹');
        SFH_REQUIRE(!ConstructionScope::try_enter(target->proxy, plan));
        ConstructionScope nested(target->proxy, plan);
        SFH_REQUIRE(target->next() == '?');
        const auto report = nested.finish();
        SFH_REQUIRE(!report.complete && !report.glyph_calls);
        SFH_REQUIRE(page.next() == u'为');
        SFH_REQUIRE(outer.finish().complete);
    }
    ConstructionScope mismatch(page.proxy, plan);
    SFH_REQUIRE(other.next() == '?');
    SFH_REQUIRE(page.next() == u'丹');
    SFH_REQUIRE(page.next() == u'为');
    SFH_REQUIRE(!mismatch.finish().complete);
}

SFH_TEST(proxy_move_updates_nested_link_before_non_lifo_finish) {
    Page page;
    const auto plan = page.plan(u'丹', 1);
    for (const bool outer_first : {true, false}) {
        ConstructionScope outer(page.proxy, plan);
        ConstructionScope middle(page.proxy, plan);
        ConstructionScope inner(page.proxy, plan);
        ConstructionScope moved(std::move(outer));
        if (outer_first) SFH_REQUIRE(!moved.finish().complete);
        SFH_REQUIRE(!middle.finish().complete);
        SFH_REQUIRE(page.next() == '?');
        SFH_REQUIRE(!inner.finish().complete);
        if (!outer_first) {
            SFH_REQUIRE(page.next() == u'丹');
            SFH_REQUIRE(moved.finish().complete);
        }
        auto fresh = ConstructionScope::try_enter(page.proxy, plan);
        SFH_REQUIRE(fresh && page.next() == u'丹');
        SFH_REQUIRE(fresh->finish().complete);
    }
}

SFH_TEST(proxy_break_callbacks_cover_all_semantic_tokens) {
    constexpr std::array<int, 4> word{0, 1, 0, 1};
    constexpr std::array<int, 4> line{0, 0, 1, 1};
    for (uint8_t token = 0; token < 4; ++token) {
        SFH_REQUIRE(proxy_is_word_break(nullptr, nullptr, token) == word[token]);
        SFH_REQUIRE(proxy_is_line_break(nullptr, nullptr, token) == line[token]);
    }
}

SFH_TEST(proxy_streams_four_threads_without_cross_thread_codepoints) {
    Page pages[4];
    std::vector<std::thread> workers;
    for (unsigned i = 0; i < std::size(pages); ++i) {
        workers.emplace_back([&, i] {
            auto& page = pages[i];
            const auto first = 0x4E00u + i * 600;
            const auto plan = page.plan(first, 600);
            ConstructionScope scope(page.proxy, plan);
            for (unsigned j = 0; j < 600; ++j) SFH_REQUIRE(page.next() == first + j);
            const auto report = scope.finish();
            SFH_REQUIRE(report.complete && report.glyph_calls == 600);
        });
    }
    for (auto& worker : workers) worker.join();
}

SFH_TEST(proxy_run_plan_and_glyph_timing) {
    Page page;
    const auto proxy = page.proxy;
    const std::u16string_view text = u"\u4e39\u4e3a\u4e3b\u4e39\u4e3a\u4e3b";
    constexpr unsigned iterations = 100'000;
    unsigned completed = 0;
    RunPlan plan;
    const auto start = std::chrono::steady_clock::now();
    for (unsigned i = 0; i < iterations; ++i) {
        if (plan_text(*page.master, std::span<const char16_t>{text}, plan, KinsokuMode::strict, true) !=
            PlanError::none) break;
        ConstructionScope scope(proxy, plan);
        for (std::size_t index = 0; index < plan.positions.size(); ++index) {
            proxy_data_for_glyph(proxy, nullptr, 0);
            if (index) proxy_kerning(proxy, nullptr, 0, 0);
        }
        completed += scope.finish().complete;
    }
    const auto elapsed = std::chrono::duration<double, std::milli>(
        std::chrono::steady_clock::now() - start).count();
    std::printf("Run planning and proxy callbacks: %u runs in %.3f ms\n", iterations, elapsed);
    SFH_REQUIRE(completed == iterations);
}

SFH_TEST(proxy_callbacks_and_super_dealloc_survive_registry_facade_destruction) {
    Page page;
    const auto before = super_calls;
    const auto sel = page.fixture.runtime.selector("dealloc");
    page.fixture.registry.reset();
    std::thread callback([&] {
        SFH_REQUIRE(!proxy_data_for_glyph(page.proxy, nullptr, 1));
        proxy_dealloc(page.proxy, sel);
    });
    callback.join();
    SFH_REQUIRE(super_calls == before + 1);
}

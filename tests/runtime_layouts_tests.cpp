#include "sfh/runtime_layouts.h"
#include "sfh/native_json.h"
#include "test_framework.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <memory>

#include <Windows.h>
#include <array>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>

namespace {

class RuntimeLayoutsTempDirectory {
public:
    RuntimeLayoutsTempDirectory() {
        std::array<wchar_t, MAX_PATH> directory{};
        std::array<wchar_t, MAX_PATH> name{};
        SFH_REQUIRE(GetTempPathW(static_cast<DWORD>(directory.size()), directory.data()) != 0);
        SFH_REQUIRE(GetTempFileNameW(directory.data(), L"srl", 0, name.data()) != 0);
        std::error_code error;
        SFH_REQUIRE(std::filesystem::remove(name.data(), error));
        SFH_REQUIRE(!error);
        SFH_REQUIRE(std::filesystem::create_directory(name.data(), error));
        SFH_REQUIRE(!error);
        path_ = name.data();
    }

    ~RuntimeLayoutsTempDirectory() {
        std::error_code error;
        std::filesystem::remove_all(path_, error);
    }

    const std::filesystem::path& path() const noexcept { return path_; }

private:
    std::filesystem::path path_;
};

constexpr std::string_view registry_sha256 =
    "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";

void write_layouts(const std::filesystem::path& path, std::string_view contents) {
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    SFH_REQUIRE(output.good());
    output.write(contents.data(), static_cast<std::streamsize>(contents.size()));
    SFH_REQUIRE(output.good());
}

std::string valid_runtime_layouts() {
    return
        "{\"schema_version\":2,\"registry_sha256\":\"" + std::string(registry_sha256) +
        "\",\"layouts\":["
        "{\"layout_id\":\"child\",\"runtime_path\":\"/fight/child\","
        "\"source_fingerprint\":\"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\","
        "\"captures\":[],\"operations\":[{\"kind\":\"literal\",\"text\":\"child\"}],"
        "\"dependencies\":[]},"
        "{\"layout_id\":\"root\",\"runtime_path\":\"/fight/root\","
        "\"source_fingerprint\":\"bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb\","
        "\"captures\":[{\"slot\":1,\"runtime_path\":\"/fight/root/1\"},"
        "{\"slot\":2,\"runtime_path\":\"/fight/root/2\"}],"
        "\"operations\":[{\"kind\":\"slot\",\"slot\":2},"
        "{\"kind\":\"literal\",\"text\":\"以%1$s击中\"},"
        "{\"kind\":\"slot\",\"slot\":1}],\"dependencies\":[\"child\"]}]}";
}

std::string valid_runtime_layouts_v3() {
    return
        "{\"schema_version\":3,\"registry_sha256\":\"" + std::string(registry_sha256) +
        "\",\"layouts\":["
        "{\"backend\":\"branch-flush-v1\",\"layout_id\":\"body\","
        "\"parent_runtime_path\":\"s2/stitches/body/content\",\"window\":[1,4],"
        "\"source_fingerprint\":\"cccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccc\","
        "\"hook_contract_id\":\"sorcery-branch-flush-hook-contract/v1\","
        "\"captures\":["
        "{\"id\":\"/content/1\",\"kind\":\"slot\",\"path\":\"/content/1\",\"slot\":1,"
        "\"expected_text\":\"A\",\"expected_utf8_sha256\":\""
        "559aead08264d5795d3909718cdd05abd49572e84fe55590eef31a88a08fdffd\"},"
        "{\"id\":\"/content/2/then/0\",\"kind\":\"literal\","
        "\"path\":\"/content/2/then/0\",\"expected_text\":\"<br>\","
        "\"expected_utf8_sha256\":\""
        "65aef1adba8672a5fe7932d9f9f0dc35c2435893f65112acac628d2dc17a0bcf\"}],"
        "\"branches\":["
        "{\"id\":\"otherwise\",\"required_captures\":[\"/content/1\"],"
        "\"operations\":[{\"kind\":\"slot\",\"capture\":\"/content/1\"}],"
        "\"tail_diverts\":[]},"
        "{\"id\":\"then\",\"required_captures\":[\"/content/1\",\"/content/2/then/0\"],"
        "\"operations\":[{\"kind\":\"literal\",\"text\":\"先\"},"
        "{\"kind\":\"slot\",\"capture\":\"/content/1\"}],"
        "\"tail_diverts\":[{\"path\":\"/content/3\",\"destination\":\"exit/a\"}]}]},"
        "{\"backend\":\"concat-v2\",\"layout_id\":\"root\","
        "\"runtime_path\":\"/fight/root\","
        "\"source_fingerprint\":\"bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb\","
        "\"captures\":[{\"slot\":1,\"runtime_path\":\"/fight/root/1\"}],"
        "\"operations\":[{\"kind\":\"slot\",\"slot\":1}],\"dependencies\":[]}]}";
}

std::string replace_once(std::string input, std::string_view from, std::string_view to) {
    const auto position = input.find(from);
    SFH_REQUIRE(position != std::string::npos);
    input.replace(position, from.size(), to);
    return input;
}

std::string cyclic_dependency_chain(std::size_t layout_count) {
    SFH_REQUIRE(layout_count > 1);
    std::string result =
        "{\"schema_version\":2,\"registry_sha256\":\"" + std::string(registry_sha256) +
        "\",\"layouts\":[";
    for (std::size_t index = 0; index < layout_count; ++index) {
        if (index != 0) result.push_back(',');
        const auto id = "node-" + std::to_string(index);
        const auto dependency = "node-" + std::to_string(
            index + 1 == layout_count ? 0 : index + 1);
        result +=
            "{\"layout_id\":\"" + id + "\",\"runtime_path\":\"/" + id +
            "\",\"source_fingerprint\":\""
            "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\","
            "\"captures\":[],\"operations\":[{\"kind\":\"literal\",\"text\":\"x\"}],"
            "\"dependencies\":[\"" + dependency + "\"]}";
    }
    result += "]}";
    return result;
}

}

SFH_TEST(runtime_layouts_loads_strict_schema_and_builds_owned_indexes) {
    RuntimeLayoutsTempDirectory temp;
    const auto path = temp.path() / L"runtime-layouts.json";
    write_layouts(path, valid_runtime_layouts());

    const auto loaded = sfh::load_runtime_layouts(path, registry_sha256, {});
    SFH_REQUIRE(loaded.ok());
    SFH_REQUIRE(loaded.value->registry_sha256() == registry_sha256);
    SFH_REQUIRE(loaded.value->layouts().size() == 2);
    const auto* root = loaded.value->find_by_layout_id("root");
    SFH_REQUIRE(root != nullptr);
    SFH_REQUIRE(root == loaded.value->find_by_runtime_path("/fight/root"));
    SFH_REQUIRE(root->captures.size() == 2);
    SFH_REQUIRE(root->captures[0].slot == 1);
    SFH_REQUIRE(root->captures[0].runtime_path == "/fight/root/1");
    SFH_REQUIRE(root->dependencies.size() == 1);
    SFH_REQUIRE(root->dependencies[0] == "child");
    SFH_REQUIRE(loaded.value->find_by_layout_id("missing") == nullptr);
}

SFH_TEST(runtime_layouts_preserves_json_string_and_number_rules) {
    RuntimeLayoutsTempDirectory temp;
    const auto path = temp.path() / L"runtime-layouts.json";
    const auto valid = valid_runtime_layouts();
    write_layouts(path, replace_once(valid, "以%1$s击中", R"(\u4ee5\ud83d\ude00)"));
    const auto loaded = sfh::load_runtime_layouts(path, registry_sha256, {});
    SFH_REQUIRE(loaded.ok());
    const auto* layout = loaded.value->find_by_layout_id("root");
    SFH_REQUIRE(layout && layout->operations[1].text == "以😀");
    for (const auto& malformed : {replace_once(valid, "以%1$s击中", R"(\ud83d)"),
                                  replace_once(valid, "以%1$s击中", "\xc0\xaf"),
                                  replace_once(valid, "\"schema_version\":2", "\"schema_version\":2,\"schema_version\":2"),
                                  replace_once(valid, R"("layout_id":"root")",
                                      R"("layout_id":"root","layout_\u0069d":"root")")}) {
        write_layouts(path, malformed);
        SFH_REQUIRE(sfh::load_runtime_layouts(path, registry_sha256, {}).error == sfh::RuntimeLayoutsError::malformed);
    }
    for (const auto* number : {"1.0", "1e0", "-0", "4294967296"}) {
        write_layouts(path, replace_once(valid, "\"slot\":1", std::string("\"slot\":") + number));
        SFH_REQUIRE(sfh::load_runtime_layouts(path, registry_sha256, {}).error == sfh::RuntimeLayoutsError::invalid_capture);
    }
}

SFH_TEST(runtime_layouts_json_limits_count_nesting_and_decoded_bytes) {
    const std::string nested = std::string(64, '[') + "0" + std::string(64, ']');
    std::wstring error;
    SFH_REQUIRE(sfh::native_json::parse_json(nested, error, 64, 3));
    SFH_REQUIRE(!sfh::native_json::parse_json("[" + nested + "]", error, 64, 3));
    SFH_REQUIRE(sfh::native_json::parse_json("[" + nested + "]", error));
    SFH_REQUIRE(sfh::native_json::parse_json(R"("\u4ee5")", error, 64, 3));
    SFH_REQUIRE(!sfh::native_json::parse_json(R"("\u4ee5")", error, 64, 2));
}

SFH_TEST(runtime_layouts_v3_loads_concat_and_branch_flush_indexes) {
    RuntimeLayoutsTempDirectory temp;
    const auto path = temp.path() / L"runtime-layouts.json";
    write_layouts(path, valid_runtime_layouts_v3());

    const auto loaded = sfh::load_runtime_layouts_v3(path, registry_sha256, {});
    SFH_REQUIRE(loaded.ok());
    SFH_REQUIRE(loaded.value->layouts().size() == 1);
    SFH_REQUIRE(loaded.value->layouts()[0].backend == sfh::LayoutBackend::concat_v2);
    SFH_REQUIRE(loaded.value->branch_flush_layouts().size() == 1);
    const auto* branch = loaded.value->find_branch_flush(
        "s2/stitches/body/content", 1);
    SFH_REQUIRE(branch != nullptr);
    SFH_REQUIRE(branch->layout_id == "body");
    SFH_REQUIRE(branch->window_begin == 1);
    SFH_REQUIRE(branch->window_end == 4);
    SFH_REQUIRE(branch->captures.size() == 2);
    SFH_REQUIRE(branch->captures[0].kind == sfh::BranchFlushCaptureKind::slot);
    SFH_REQUIRE(branch->captures[0].slot == 1);
    SFH_REQUIRE(branch->captures[1].kind == sfh::BranchFlushCaptureKind::literal);
    SFH_REQUIRE(branch->captures[1].slot == 0);
    SFH_REQUIRE(branch->branches.size() == 2);
    SFH_REQUIRE(branch->branches[1].operations[1].capture == "/content/1");
    SFH_REQUIRE(branch->branches[1].tail_diverts.size() == 1);
    SFH_REQUIRE(branch->branches[1].tail_diverts[0].path == "/content/3");
    SFH_REQUIRE(branch->branches[1].tail_diverts[0].destination == "exit/a");
    SFH_REQUIRE(loaded.value->find_branch_flush("s2/stitches/body/content", 2) == nullptr);
}

SFH_TEST(runtime_layouts_v2_and_v3_loaders_reject_the_other_schema) {
    RuntimeLayoutsTempDirectory temp;
    const auto path = temp.path() / L"runtime-layouts.json";

    write_layouts(path, valid_runtime_layouts_v3());
    auto loaded = sfh::load_runtime_layouts(path, registry_sha256, {});
    SFH_REQUIRE(!loaded.ok());
    SFH_REQUIRE(loaded.error == sfh::RuntimeLayoutsError::schema_mismatch);

    loaded = sfh::load_runtime_layouts_v3(
        path, "not-the-published-registry", {});
    SFH_REQUIRE(loaded.ok());

    write_layouts(path, valid_runtime_layouts());
    loaded = sfh::load_runtime_layouts_v3(path, registry_sha256, {});
    SFH_REQUIRE(!loaded.ok());
    SFH_REQUIRE(loaded.error == sfh::RuntimeLayoutsError::schema_mismatch);
}

SFH_TEST(runtime_layouts_v3_rejects_noncanonical_or_unsafe_branch_data) {
    RuntimeLayoutsTempDirectory temp;
    const auto path = temp.path() / L"runtime-layouts.json";

    write_layouts(path, replace_once(valid_runtime_layouts_v3(),
        "\"id\":\"/content/2/then/0\"", "\"id\":\"/content/1\""));
    auto loaded = sfh::load_runtime_layouts_v3(path, registry_sha256, {});
    SFH_REQUIRE(!loaded.ok());
    SFH_REQUIRE(loaded.error == sfh::RuntimeLayoutsError::invalid_capture);

    write_layouts(path, replace_once(valid_runtime_layouts_v3(),
        "\"id\":\"otherwise\"", "\"id\":\"z-otherwise\""));
    loaded = sfh::load_runtime_layouts_v3(path, registry_sha256, {});
    SFH_REQUIRE(!loaded.ok());
    SFH_REQUIRE(loaded.error == sfh::RuntimeLayoutsError::malformed);

    write_layouts(path, replace_once(valid_runtime_layouts_v3(),
        "\"capture\":\"/content/1\"", "\"capture\":\"/missing\""));
    loaded = sfh::load_runtime_layouts_v3(path, registry_sha256, {});
    SFH_REQUIRE(!loaded.ok());
    SFH_REQUIRE(loaded.error == sfh::RuntimeLayoutsError::invalid_capture);

    write_layouts(path, valid_runtime_layouts_v3());
    sfh::LayoutLimits limits;
    limits.max_tail_diverts_per_branch = 0;
    loaded = sfh::load_runtime_layouts_v3(path, registry_sha256, limits);
    SFH_REQUIRE(!loaded.ok());
    SFH_REQUIRE(loaded.error == sfh::RuntimeLayoutsError::limit_exceeded);
}

SFH_TEST(runtime_layouts_v3_ignores_legacy_capture_hash_contents) {
    RuntimeLayoutsTempDirectory temp;
    const auto path = temp.path() / L"runtime-layouts.json";

    const auto stale_hash = replace_once(valid_runtime_layouts_v3(),
        "\"expected_utf8_sha256\":\"559aead08264d5795d3909718cdd05abd49572e84fe55590eef31a88a08fdffd\"",
        "\"expected_utf8_sha256\":\"stale-or-missing-from-old-export\"");
    write_layouts(path, stale_hash);

    const auto loaded = sfh::load_runtime_layouts_v3(path, registry_sha256, {});

    SFH_REQUIRE(loaded.ok());
    SFH_REQUIRE(loaded.value->branch_flush_layouts().size() == 1);
    SFH_REQUIRE(loaded.value->branch_flush_layouts()[0].captures[0].expected_text == "A");
    SFH_REQUIRE(loaded.value->branch_flush_layouts()[0].captures[0].expected_utf8_sha256 ==
                "stale-or-missing-from-old-export");
}

SFH_TEST(runtime_layouts_accepts_missing_or_nonhash_source_fingerprint_telemetry) {
    RuntimeLayoutsTempDirectory temp;
    const auto path = temp.path() / L"runtime-layouts.json";
    const std::string branch_fingerprint(64, 'c');

    auto stale = replace_once(valid_runtime_layouts_v3(),
        "\"source_fingerprint\":\"" + branch_fingerprint + "\"",
        "\"source_fingerprint\":\"stale-branch-provenance\"");
    write_layouts(path, stale);
    auto loaded = sfh::load_runtime_layouts_v3(path, registry_sha256, {});
    SFH_REQUIRE(loaded.ok());
    SFH_REQUIRE(loaded.value->branch_flush_layouts()[0].source_fingerprint ==
                "stale-branch-provenance");

    const auto missing = replace_once(stale,
        "\"source_fingerprint\":\"stale-branch-provenance\",", "");
    write_layouts(path, missing);
    loaded = sfh::load_runtime_layouts_v3(path, registry_sha256, {});
    SFH_REQUIRE(loaded.ok());
    SFH_REQUIRE(loaded.value->branch_flush_layouts()[0].source_fingerprint.empty());
}

SFH_TEST(runtime_layouts_rejects_schema_and_unknown_fields_without_digest_gate) {
    RuntimeLayoutsTempDirectory temp;
    const auto path = temp.path() / L"runtime-layouts.json";

    write_layouts(path, valid_runtime_layouts());
    auto loaded = sfh::load_runtime_layouts(path, "not-the-published-registry", {});
    SFH_REQUIRE(loaded.ok());

    write_layouts(path, replace_once(valid_runtime_layouts(),
        "\"schema_version\":2", "\"schema_version\":1"));
    loaded = sfh::load_runtime_layouts(path, registry_sha256, {});
    SFH_REQUIRE(!loaded.ok());
    SFH_REQUIRE(loaded.error == sfh::RuntimeLayoutsError::schema_mismatch);

    write_layouts(path, replace_once(valid_runtime_layouts(),
        "\"layouts\":[", "\"unexpected\":true,\"layouts\":["));
    loaded = sfh::load_runtime_layouts(path, registry_sha256, {});
    SFH_REQUIRE(!loaded.ok());
    SFH_REQUIRE(loaded.error == sfh::RuntimeLayoutsError::malformed);
}

SFH_TEST(runtime_layouts_compatibility_digest_arguments_do_not_gate_readable_json) {
    RuntimeLayoutsTempDirectory temp;
    const auto path = temp.path() / L"runtime-layouts.json";
    write_layouts(path, valid_runtime_layouts());

    const auto loaded = sfh::load_runtime_layouts(
        path, "registry-value-from-another-install", "layout-value-from-another-install", {});
    SFH_REQUIRE(loaded.ok());
    SFH_REQUIRE(loaded.value->registry_sha256() == registry_sha256);

    write_layouts(path, valid_runtime_layouts_v3());
    const auto loaded_v3 = sfh::load_runtime_layouts_v3(
        path, "registry-value-from-another-install", "layout-value-from-another-install", {});
    SFH_REQUIRE(loaded_v3.ok());
    SFH_REQUIRE(loaded_v3.value->registry_sha256() == registry_sha256);
}

SFH_TEST(runtime_layouts_v3_preview_templates_accepts_8192_layouts) {
    RuntimeLayoutsTempDirectory temp;
    const auto path = temp.path() / L"runtime-layouts.json";
    std::string json = "{\"schema_version\":3,\"registry_sha256\":\"" + std::string(registry_sha256) + "\",\"layouts\":[";
    for (int index = 0; index < 8192; ++index) {
        const auto id = std::to_string(10000 + index);
        if (index) json += ',';
        json += "{\"backend\":\"concat-v2\",\"layout_id\":\"" + id + "\",\"runtime_path\":\"/" + id +
            "\",\"captures\":[],\"operations\":[{\"kind\":\"literal\",\"text\":\"x\"}],\"dependencies\":[]}";
    }
    write_layouts(path, json + "]}");
    SFH_REQUIRE(sfh::load_runtime_layouts_v3(path, {}, {}).ok());
    write_layouts(path, json + ",{}]}");
    SFH_REQUIRE(sfh::load_runtime_layouts_v3(path, {}, {}).error == sfh::RuntimeLayoutsError::limit_exceeded);
}

SFH_TEST(runtime_layouts_rejects_invalid_capture_maps_and_limits) {
    RuntimeLayoutsTempDirectory temp;
    const auto path = temp.path() / L"runtime-layouts.json";

    write_layouts(path, replace_once(valid_runtime_layouts(),
        "{\"slot\":2,\"runtime_path\":\"/fight/root/2\"}",
        "{\"slot\":1,\"runtime_path\":\"/fight/root/2\"}"));
    auto loaded = sfh::load_runtime_layouts(path, registry_sha256, {});
    SFH_REQUIRE(!loaded.ok());
    SFH_REQUIRE(loaded.error == sfh::RuntimeLayoutsError::invalid_capture);

    write_layouts(path, valid_runtime_layouts());
    sfh::LayoutLimits limits;
    limits.max_layouts = 1;
    loaded = sfh::load_runtime_layouts(path, registry_sha256, limits);
    SFH_REQUIRE(!loaded.ok());
    SFH_REQUIRE(loaded.error == sfh::RuntimeLayoutsError::limit_exceeded);

    limits = {};
    limits.max_operations_per_layout = 2;
    loaded = sfh::load_runtime_layouts(path, registry_sha256, limits);
    SFH_REQUIRE(!loaded.ok());
    SFH_REQUIRE(loaded.error == sfh::RuntimeLayoutsError::limit_exceeded);
}

SFH_TEST(runtime_layouts_rejects_nul_in_concat_capture_paths_and_dependencies) {
    RuntimeLayoutsTempDirectory temp;
    const auto path = temp.path() / L"runtime-layouts.json";

    write_layouts(path, replace_once(valid_runtime_layouts(),
        "\"runtime_path\":\"/fight/root/1\"",
        "\"runtime_path\":\"/fight/root/\\u0000\""));
    auto loaded = sfh::load_runtime_layouts(path, registry_sha256, {});
    SFH_REQUIRE(!loaded.ok());
    SFH_REQUIRE(loaded.error == sfh::RuntimeLayoutsError::invalid_capture);

    write_layouts(path, replace_once(valid_runtime_layouts(),
        "\"dependencies\":[\"child\"]",
        "\"dependencies\":[\"child\\u0000\"]"));
    loaded = sfh::load_runtime_layouts(path, registry_sha256, {});
    SFH_REQUIRE(!loaded.ok());
    SFH_REQUIRE(loaded.error == sfh::RuntimeLayoutsError::invalid_dependency);
}

SFH_TEST(runtime_layouts_requires_closed_acyclic_dependencies) {
    RuntimeLayoutsTempDirectory temp;
    const auto path = temp.path() / L"runtime-layouts.json";

    write_layouts(path, replace_once(valid_runtime_layouts(),
        "\"dependencies\":[\"child\"]", "\"dependencies\":[\"missing\"]"));
    auto loaded = sfh::load_runtime_layouts(path, registry_sha256, {});
    SFH_REQUIRE(!loaded.ok());
    SFH_REQUIRE(loaded.error == sfh::RuntimeLayoutsError::invalid_dependency);

    write_layouts(path, replace_once(valid_runtime_layouts(),
        "\"dependencies\":[]},", "\"dependencies\":[\"root\"]},"));
    loaded = sfh::load_runtime_layouts(path, registry_sha256, {});
    SFH_REQUIRE(!loaded.ok());
    SFH_REQUIRE(loaded.error == sfh::RuntimeLayoutsError::invalid_dependency);

    write_layouts(path, valid_runtime_layouts());
    sfh::LayoutLimits limits;
    limits.max_dependency_depth = 1;
    loaded = sfh::load_runtime_layouts(path, registry_sha256, limits);
    SFH_REQUIRE(!loaded.ok());
    SFH_REQUIRE(loaded.error == sfh::RuntimeLayoutsError::limit_exceeded);
}

SFH_TEST(runtime_layouts_stops_dependency_descent_at_the_configured_depth) {
    RuntimeLayoutsTempDirectory temp;
    const auto path = temp.path() / L"runtime-layouts.json";
    write_layouts(path, cyclic_dependency_chain(128));

    sfh::LayoutLimits limits;
    limits.max_dependency_depth = 3;
    const auto loaded = sfh::load_runtime_layouts(path, registry_sha256, limits);
    SFH_REQUIRE(!loaded.ok());
    SFH_REQUIRE(loaded.error == sfh::RuntimeLayoutsError::limit_exceeded);
}

SFH_TEST(runtime_layouts_composes_literal_and_slot_operations_as_data) {
    sfh::CompiledLayout layout;
    layout.captures = {{1, "/one"}, {2, "/two"}};
    layout.operations = {
        {sfh::LayoutOperationKind::slot, {}, 2},
        {sfh::LayoutOperationKind::literal, "%1$s以", 0},
        {sfh::LayoutOperationKind::slot, {}, 1},
    };
    const std::array<std::string_view, 2> slots{"剑", "战士"};

    const auto applied = sfh::compose_layout(layout, slots, 64);
    SFH_REQUIRE(applied.ok());
    SFH_REQUIRE(applied.output == "战士%1$s以剑");
}

SFH_TEST(runtime_layouts_composition_fails_closed_on_missing_or_oversized_slots) {
    sfh::CompiledLayout layout;
    layout.captures = {{1, "/one"}, {2, "/two"}};
    layout.operations = {
        {sfh::LayoutOperationKind::slot, {}, 1},
        {sfh::LayoutOperationKind::slot, {}, 2},
    };

    const std::array<std::string_view, 1> missing{"only-one"};
    auto applied = sfh::compose_layout(layout, missing, 64);
    SFH_REQUIRE(!applied.ok());
    SFH_REQUIRE(applied.error == sfh::LayoutApplyError::missing_slot);
    SFH_REQUIRE(applied.output.empty());

    const std::array<std::string_view, 2> slots{"unused", "too-large"};
    applied = sfh::compose_layout(layout, slots, 3);
    SFH_REQUIRE(!applied.ok());
    SFH_REQUIRE(applied.error == sfh::LayoutApplyError::output_too_large);
    SFH_REQUIRE(applied.output.empty());

    layout.captures = {{2, "/two"}};
    applied = sfh::compose_layout(layout, slots, 64);
    SFH_REQUIRE(!applied.ok());
    SFH_REQUIRE(applied.error == sfh::LayoutApplyError::invalid_layout);
    SFH_REQUIRE(applied.output.empty());
}

SFH_TEST(runtime_layouts_composition_rejects_a_missing_slot_operation) {
    sfh::CompiledLayout layout;
    layout.captures = {{1, "/one"}, {2, "/two"}};
    layout.operations = {
        {sfh::LayoutOperationKind::slot, {}, 1},
        {sfh::LayoutOperationKind::literal, " only", 0},
    };
    const std::array<std::string_view, 2> slots{"one", "two"};

    const auto applied = sfh::compose_layout(layout, slots, 64);
    SFH_REQUIRE(!applied.ok());
    SFH_REQUIRE(applied.error == sfh::LayoutApplyError::invalid_layout);
    SFH_REQUIRE(applied.output.empty());
}

SFH_TEST(runtime_layouts_composition_rejects_a_duplicate_slot_operation) {
    sfh::CompiledLayout layout;
    layout.captures = {{1, "/one"}, {2, "/two"}};
    layout.operations = {
        {sfh::LayoutOperationKind::slot, {}, 1},
        {sfh::LayoutOperationKind::literal, " and ", 0},
        {sfh::LayoutOperationKind::slot, {}, 1},
    };
    const std::array<std::string_view, 2> slots{"one", "two"};

    const auto applied = sfh::compose_layout(layout, slots, 64);
    SFH_REQUIRE(!applied.ok());
    SFH_REQUIRE(applied.error == sfh::LayoutApplyError::invalid_layout);
    SFH_REQUIRE(applied.output.empty());
}

SFH_TEST(runtime_layouts_perf_real_file) {
    wchar_t* value{};
    SFH_REQUIRE(_wdupenv_s(&value, nullptr, L"SORCERY_PERF_LAYOUTS") == 0);
    const std::unique_ptr<wchar_t, decltype(&std::free)> path(value, &std::free);
    if (!path) return;
    const auto start = std::chrono::steady_clock::now();
    const auto result = sfh::load_runtime_layouts_v3(path.get(), {}, sfh::LayoutLimits{});
    const auto elapsed = std::chrono::steady_clock::now() - start;
    SFH_REQUIRE(result.ok());
    std::printf("PERF runtime layouts %zu concat + %zu branch: %.3f ms\n",
                result.value->layouts().size(), result.value->branch_flush_layouts().size(),
                std::chrono::duration<double, std::milli>(elapsed).count());
}

SFH_TEST(runtime_layouts_profile_gate_requires_committed_zh_cn) {
    SFH_REQUIRE(sfh::dynamic_sentence_layout_enabled_for_profile(
        true, 2, "committed", "zh-CN"));
    SFH_REQUIRE(sfh::dynamic_sentence_layout_enabled_for_profile(
        true, 3, "committed", "zh-CN"));
    SFH_REQUIRE(!sfh::dynamic_sentence_layout_enabled_for_profile(
        false, 2, "committed", "zh-CN"));
    SFH_REQUIRE(!sfh::dynamic_sentence_layout_enabled_for_profile(
        true, 2, "committed", "original"));
    SFH_REQUIRE(!sfh::dynamic_sentence_layout_enabled_for_profile(
        true, 2, "pending", "zh-CN"));
    SFH_REQUIRE(!sfh::dynamic_sentence_layout_enabled_for_profile(
        true, 1, "committed", "zh-CN"));
    SFH_REQUIRE(!sfh::dynamic_sentence_layout_enabled_for_profile(
        true, 4, "committed", "zh-CN"));
}

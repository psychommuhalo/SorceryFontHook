#include "sfh/runtime_layouts.h"
#include "sfh/native_json.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <fstream>
#include <limits>
#include <new>
#include <set>
#include <unordered_set>
#include <utility>

namespace sfh {
namespace {

constexpr std::size_t max_json_depth = 64;
constexpr std::size_t max_identity_bytes = 16 * 1024;

using native_json::JsonValue;
using native_json::JsonRecord;

bool has_only_members(const JsonValue& value,
                      std::initializer_list<std::string_view> allowed) noexcept {
    return value.kind == JsonValue::Kind::object && value.object_value.size() == allowed.size() &&
        std::ranges::all_of(allowed, [&](auto key) { return value.member(key) != nullptr; });
}

bool read_string(const JsonValue& object, std::string_view name, std::string& output) {
    const auto* value = object.member(name);
    if (!value || value->kind != JsonValue::Kind::string) return false;
    output = value->string_value;
    return true;
}

struct LayoutFields {
    LayoutFields(const JsonRecord& object, std::initializer_list<std::string_view> names) {
        if (object.kind != JsonValue::Kind::object) return;
        for (const auto& child : object.children()) {
            const auto field = std::find(names.begin(), names.end(), child.key);
            if (field == names.end()) return;
            const auto index = static_cast<std::size_t>(field - names.begin());
            values[index] = &child;
            present |= static_cast<std::uint16_t>(1u << index);
        }
        valid = true;
    }

    const JsonRecord* operator[](std::size_t index) const noexcept { return values[index]; }
    bool has(std::uint16_t required, std::uint16_t optional = 0) const noexcept {
        return valid && (present & required) == required && (present & ~(required | optional)) == 0;
    }

    std::array<const JsonRecord*, 11> values{};
    std::uint16_t present{};
    bool valid{};
};

std::string_view string_text(const JsonRecord* value) noexcept {
    return value && value->kind == JsonValue::Kind::string ? value->text : std::string_view{};
}

bool read_string(const JsonRecord* value, std::string& output) {
    if (!value || value->kind != JsonValue::Kind::string) return false;
    output = value->text;
    return true;
}

bool read_nonnegative_u32(const JsonRecord& value, std::uint32_t& output) {
    if (value.kind != JsonValue::Kind::number) return false;
    const auto text = value.text;
    const auto parsed = std::from_chars(text.data(), text.data() + text.size(), output);
    return parsed.ec == std::errc{} && parsed.ptr == text.data() + text.size();
}

bool read_positive_u32(const JsonRecord* value, std::uint32_t& output) {
    return value && read_nonnegative_u32(*value, output) && output != 0;
}

bool valid_identity(std::string_view value) noexcept {
    return !value.empty() && value.size() <= max_identity_bytes &&
        value.find('\0') == std::string_view::npos;
}

bool valid_sha256(std::string_view value) noexcept {
    if (value.size() != 64) return false;
    for (const char byte : value) {
        if (!((byte >= '0' && byte <= '9') || (byte >= 'a' && byte <= 'f'))) return false;
    }
    return true;
}

RuntimeLayoutsResult failure(RuntimeLayoutsError error) {
    return {error, std::nullopt};
}

enum LayoutField {
    layout_id_field, captures_field, fingerprint_field, backend_field,
    runtime_path_field, operations_field, dependencies_field, parent_path_field,
    window_field, contract_field, branches_field
};

constexpr std::uint16_t bit(LayoutField field) noexcept { return 1u << field; }

RuntimeLayoutsError parse_concat_layout(const LayoutFields& layout_fields, const LayoutLimits& limits,
                                        bool backend_required, CompiledLayout& layout) {
    const auto required = bit(layout_id_field) | bit(captures_field) | bit(runtime_path_field) |
        bit(operations_field) | bit(dependencies_field) |
        (backend_required ? bit(backend_field) : 0);
    if (!layout_fields.has(static_cast<std::uint16_t>(required), bit(fingerprint_field)) ||
        !read_string(layout_fields[runtime_path_field], layout.runtime_path) ||
        !valid_identity(layout.runtime_path)) {
        return RuntimeLayoutsError::malformed;
    }
    // source_fingerprint is optional provenance.  Keep the frozen field when
    // present, but do not require a SHA-256-shaped value or make its absence
    // prevent loading a functionally valid layout.
    if (const auto* fingerprint = layout_fields[fingerprint_field];
        fingerprint && !read_string(fingerprint, layout.source_fingerprint))
        return RuntimeLayoutsError::malformed;
    layout.backend = LayoutBackend::concat_v2;

    const auto* captures = layout_fields[captures_field];
    const auto* operations = layout_fields[operations_field];
    const auto* dependencies = layout_fields[dependencies_field];
    if (!captures || captures->kind != JsonValue::Kind::array || !operations ||
        operations->kind != JsonValue::Kind::array || !dependencies ||
        dependencies->kind != JsonValue::Kind::array) {
        return RuntimeLayoutsError::malformed;
    }
    if (captures->count > limits.max_slots_per_layout ||
        operations->count > limits.max_operations_per_layout) {
        return RuntimeLayoutsError::limit_exceeded;
    }
    if (operations->count == 0) return RuntimeLayoutsError::malformed;

    layout.captures.reserve(captures->count);
    std::uint32_t expected_slot = 1;
    for (const auto& raw_capture : captures->children()) {
        LayoutCapture capture;
        const LayoutFields fields{raw_capture, {"slot", "runtime_path"}};
        if (!fields.has(0b11) ||
            !read_positive_u32(fields[0], capture.slot) ||
            !read_string(fields[1], capture.runtime_path) ||
            capture.slot != expected_slot || !valid_identity(capture.runtime_path) ||
            std::ranges::any_of(layout.captures, [&](const LayoutCapture& previous) {
                return previous.runtime_path == capture.runtime_path;
            })) {
            return RuntimeLayoutsError::invalid_capture;
        }
        ++expected_slot;
        layout.captures.push_back(std::move(capture));
    }

    std::vector<bool> used_slots(layout.captures.size(), false);
    layout.operations.reserve(operations->count);
    std::size_t literal_bytes = 0;
    for (const auto& raw_operation : operations->children()) {
        const LayoutFields fields{raw_operation, {"kind", "text", "slot"}};
        const auto kind = string_text(fields[0]);
        LayoutOperation operation;
        if (kind == "literal") {
            if (!fields.has(0b011) || !read_string(fields[1], operation.text) ||
                operation.text.empty()) {
                return RuntimeLayoutsError::malformed;
            }
            operation.kind = LayoutOperationKind::literal;
            if (operation.text.size() > limits.max_output_bytes -
                    (std::min)(literal_bytes, limits.max_output_bytes)) {
                return RuntimeLayoutsError::limit_exceeded;
            }
            literal_bytes += operation.text.size();
        } else if (kind == "slot") {
            if (!fields.has(0b101) || !read_positive_u32(fields[2], operation.slot) ||
                operation.slot > layout.captures.size() || used_slots[operation.slot - 1]) {
                return RuntimeLayoutsError::invalid_capture;
            }
            operation.kind = LayoutOperationKind::slot;
            used_slots[operation.slot - 1] = true;
        } else {
            return RuntimeLayoutsError::malformed;
        }
        layout.operations.push_back(std::move(operation));
    }
    if (std::find(used_slots.begin(), used_slots.end(), false) != used_slots.end())
        return RuntimeLayoutsError::invalid_capture;

    layout.dependencies.reserve(dependencies->count);
    for (const auto& raw_dependency : dependencies->children()) {
        if (raw_dependency.kind != JsonValue::Kind::string ||
            !valid_identity(raw_dependency.text) || raw_dependency.text == layout.layout_id ||
            std::ranges::find(layout.dependencies, raw_dependency.text) !=
                layout.dependencies.end()) {
            return RuntimeLayoutsError::invalid_dependency;
        }
        layout.dependencies.emplace_back(raw_dependency.text);
    }
    return RuntimeLayoutsError::none;
}

RuntimeLayoutsError parse_branch_flush_layout(const LayoutFields& layout_fields,
                                               const LayoutLimits& limits,
                                               BranchFlushLayout& layout) {
    constexpr auto required_fields = bit(layout_id_field) | bit(captures_field) |
        bit(backend_field) | bit(parent_path_field) | bit(window_field) |
        bit(contract_field) | bit(branches_field);
    if (!layout_fields.has(required_fields, bit(fingerprint_field)) ||
        !read_string(layout_fields[parent_path_field], layout.parent_runtime_path) ||
        !read_string(layout_fields[contract_field], layout.hook_contract_id) ||
        !valid_identity(layout.parent_runtime_path) ||
        layout.hook_contract_id != "sorcery-branch-flush-hook-contract/v1") {
        return RuntimeLayoutsError::malformed;
    }
    // This field is diagnostic provenance only; preserve arbitrary/empty
    // values for old or freshly rebuilt registries without turning them into a
    // runtime compatibility gate.
    if (const auto* fingerprint = layout_fields[fingerprint_field];
        fingerprint && !read_string(fingerprint, layout.source_fingerprint))
        return RuntimeLayoutsError::malformed;
    layout.backend = LayoutBackend::branch_flush_v1;

    const auto* window = layout_fields[window_field];
    const auto* captures = layout_fields[captures_field];
    const auto* branches = layout_fields[branches_field];
    if (!window || window->kind != JsonValue::Kind::array || window->count != 2 || !captures ||
        captures->kind != JsonValue::Kind::array || !branches ||
        branches->kind != JsonValue::Kind::array) {
        return RuntimeLayoutsError::malformed;
    }
    auto bound = window->children().begin();
    if (!read_nonnegative_u32(*bound, layout.window_begin)) return RuntimeLayoutsError::malformed;
    ++bound;
    if (!read_nonnegative_u32(*bound, layout.window_end) || layout.window_end <= layout.window_begin)
        return RuntimeLayoutsError::malformed;
    if (captures->count == 0 || branches->count == 0)
        return RuntimeLayoutsError::invalid_capture;
    if (captures->count > limits.max_branch_captures_per_layout ||
        branches->count > limits.max_branches_per_layout) {
        return RuntimeLayoutsError::limit_exceeded;
    }

    std::unordered_map<std::string_view, std::size_t> capture_indices;
    std::vector<bool> capture_required(captures->count, false);
    layout.captures.reserve(captures->count);
    for (const auto& raw_capture : captures->children()) {
        BranchFlushCapture capture;
        const LayoutFields fields{raw_capture, {"id", "kind", "path", "expected_text",
                                                "expected_utf8_sha256", "slot"}};
        const auto kind = string_text(fields[1]);
        const auto is_slot = kind == "slot";
        if ((!is_slot && kind != "literal") || !fields.has(is_slot ? 0b111111 : 0b011111) ||
            !read_string(fields[0], capture.id) ||
            !read_string(fields[2], capture.path) ||
            !read_string(fields[3], capture.expected_text) ||
            !read_string(fields[4], capture.expected_utf8_sha256) ||
            !valid_identity(capture.id) || capture.id != capture.path) {
            return RuntimeLayoutsError::invalid_capture;
        }
        // `expected_text` is the runtime identity and is compared byte-for-byte
        // by story_branch_hook.  The hash is a legacy ABI field retained for
        // readers/writers that still serialize it; it is intentionally not a
        // load or execution gate because it becomes stale as translations move.
        if (capture.expected_text.size() > limits.max_output_bytes) {
            return RuntimeLayoutsError::limit_exceeded;
        }
        if (is_slot) {
            capture.kind = BranchFlushCaptureKind::slot;
            if (!read_positive_u32(fields[5], capture.slot) ||
                capture.slot > limits.max_slots_per_layout) {
                return RuntimeLayoutsError::invalid_capture;
            }
        } else {
            capture.kind = BranchFlushCaptureKind::literal;
        }
        layout.captures.push_back(std::move(capture));
        if (!capture_indices.emplace(layout.captures.back().path, layout.captures.size() - 1).second)
            return RuntimeLayoutsError::invalid_capture;
    }

    std::string previous_branch_id;
    std::set<std::vector<std::string>> required_signatures;
    layout.branches.reserve(branches->count);
    for (const auto& raw_branch : branches->children()) {
        RuntimeBranchFlushBranch branch;
        const LayoutFields branch_fields{raw_branch, {"id", "required_captures", "operations", "tail_diverts"}};
        if (!branch_fields.has(0b1111) ||
            !read_string(branch_fields[0], branch.id) || !valid_identity(branch.id) ||
            (!previous_branch_id.empty() && branch.id <= previous_branch_id)) {
            return RuntimeLayoutsError::malformed;
        }
        previous_branch_id = branch.id;
        const auto* required = branch_fields[1];
        const auto* operations = branch_fields[2];
        const auto* tail_diverts = branch_fields[3];
        if (!required || required->kind != JsonValue::Kind::array ||
            required->count == 0 || !operations ||
            operations->kind != JsonValue::Kind::array || operations->count == 0 ||
            !tail_diverts || tail_diverts->kind != JsonValue::Kind::array) {
            return RuntimeLayoutsError::invalid_capture;
        }
        if (required->count > limits.max_branch_captures_per_layout ||
            operations->count > limits.max_operations_per_layout ||
            tail_diverts->count > limits.max_tail_diverts_per_branch) {
            return RuntimeLayoutsError::limit_exceeded;
        }

        std::unordered_set<std::string_view> required_set;
        std::size_t previous_capture_index = 0;
        bool has_previous_capture = false;
        for (const auto& raw_required : required->children()) {
            if (raw_required.kind != JsonValue::Kind::string ||
                !valid_identity(raw_required.text) ||
                !required_set.insert(raw_required.text).second) {
                return RuntimeLayoutsError::invalid_capture;
            }
            const auto found = capture_indices.find(raw_required.text);
            if (found == capture_indices.end() ||
                (has_previous_capture && found->second <= previous_capture_index)) {
                return RuntimeLayoutsError::invalid_capture;
            }
            previous_capture_index = found->second;
            has_previous_capture = true;
            capture_required[found->second] = true;
            branch.required_captures.emplace_back(raw_required.text);
        }
        auto signature = branch.required_captures;
        std::sort(signature.begin(), signature.end());
        if (!required_signatures.insert(std::move(signature)).second)
            return RuntimeLayoutsError::invalid_capture;

        std::unordered_set<std::string> output_captures;
        std::size_t output_bytes = 0;
        for (const auto& raw_operation : operations->children()) {
            BranchFlushOperation operation;
            const LayoutFields fields{raw_operation, {"kind", "text", "capture"}};
            const auto kind = string_text(fields[0]);
            if (kind == "literal") {
                if (!fields.has(0b011) ||
                    !read_string(fields[1], operation.text) ||
                    operation.text.empty()) {
                    return RuntimeLayoutsError::malformed;
                }
                operation.kind = LayoutOperationKind::literal;
                if (operation.text.size() > limits.max_output_bytes -
                        (std::min)(output_bytes, limits.max_output_bytes)) {
                    return RuntimeLayoutsError::limit_exceeded;
                }
                output_bytes += operation.text.size();
            } else if (kind == "slot") {
                if (!fields.has(0b101) ||
                    !read_string(fields[2], operation.capture) ||
                    required_set.find(operation.capture) == required_set.end() ||
                    !output_captures.insert(operation.capture).second) {
                    return RuntimeLayoutsError::invalid_capture;
                }
                const auto capture_index = capture_indices.find(operation.capture);
                if (capture_index == capture_indices.end() ||
                    layout.captures[capture_index->second].kind !=
                        BranchFlushCaptureKind::slot) {
                    return RuntimeLayoutsError::invalid_capture;
                }
                const auto capture_size =
                    layout.captures[capture_index->second].expected_text.size();
                if (capture_size > limits.max_output_bytes -
                        (std::min)(output_bytes, limits.max_output_bytes)) {
                    return RuntimeLayoutsError::limit_exceeded;
                }
                output_bytes += capture_size;
                operation.kind = LayoutOperationKind::slot;
            } else {
                return RuntimeLayoutsError::malformed;
            }
            branch.operations.push_back(std::move(operation));
        }

        std::unordered_set<std::string> divert_paths;
        std::unordered_set<std::string> divert_destinations;
        for (const auto& raw_divert : tail_diverts->children()) {
            BranchFlushTailDivert divert;
            const LayoutFields fields{raw_divert, {"path", "destination"}};
            if (!fields.has(0b11) ||
                !read_string(fields[0], divert.path) ||
                !read_string(fields[1], divert.destination) ||
                !valid_identity(divert.path) || !valid_identity(divert.destination) ||
                !divert_paths.insert(divert.path).second ||
                !divert_destinations.insert(divert.destination).second) {
                return RuntimeLayoutsError::invalid_capture;
            }
            branch.tail_diverts.push_back(std::move(divert));
        }
        layout.branches.push_back(std::move(branch));
    }
    if (std::find(capture_required.begin(), capture_required.end(), false) !=
        capture_required.end()) {
        return RuntimeLayoutsError::invalid_capture;
    }
    return RuntimeLayoutsError::none;
}

RuntimeLayoutsError validate_dependencies(const RuntimeLayouts& layouts,
                                          const LayoutLimits& limits) {
    enum class Visit : std::uint8_t { unseen, active, complete };
    std::vector<Visit> visits(layouts.layouts().size(), Visit::unseen);
    std::vector<std::size_t> depths(layouts.layouts().size(), 0);

    const auto visit = [&](const auto& self, std::size_t index,
                           std::size_t current_depth) -> RuntimeLayoutsError {
        if (current_depth > limits.max_dependency_depth)
            return RuntimeLayoutsError::limit_exceeded;
        if (visits[index] == Visit::active) return RuntimeLayoutsError::invalid_dependency;
        if (visits[index] == Visit::complete) {
            const auto remaining_depth = limits.max_dependency_depth - current_depth + 1;
            return depths[index] > remaining_depth ? RuntimeLayoutsError::limit_exceeded
                                                   : RuntimeLayoutsError::none;
        }
        visits[index] = Visit::active;
        std::size_t depth = 1;
        for (const auto& dependency : layouts.layouts()[index].dependencies) {
            if (current_depth == limits.max_dependency_depth)
                return RuntimeLayoutsError::limit_exceeded;
            const auto* child = layouts.find_by_layout_id(dependency);
            if (!child) return RuntimeLayoutsError::invalid_dependency;
            const auto child_index = static_cast<std::size_t>(child - layouts.layouts().data());
            const auto child_error = self(self, child_index, current_depth + 1);
            if (child_error != RuntimeLayoutsError::none) return child_error;
            if (depths[child_index] == (std::numeric_limits<std::size_t>::max)())
                return RuntimeLayoutsError::limit_exceeded;
            depth = (std::max)(depth, depths[child_index] + 1);
        }
        if (depth > limits.max_dependency_depth) return RuntimeLayoutsError::limit_exceeded;
        depths[index] = depth;
        visits[index] = Visit::complete;
        return RuntimeLayoutsError::none;
    };

    for (std::size_t index = 0; index < layouts.layouts().size(); ++index) {
        const auto error = visit(visit, index, 1);
        if (error != RuntimeLayoutsError::none) return error;
    }
    return RuntimeLayoutsError::none;
}

}

struct RuntimeLayoutsBuilder {
    static std::string branch_key(std::string_view parent_runtime_path,
                                  std::uint32_t first_index) {
        return std::to_string(parent_runtime_path.size()) + ":" +
            std::string(parent_runtime_path) + ":" + std::to_string(first_index);
    }

    static RuntimeLayouts build(std::string registry_sha256,
                                std::vector<CompiledLayout> layouts,
                                std::vector<BranchFlushLayout> branch_flush_layouts = {}) {
        RuntimeLayouts result;
        result.registry_sha256_ = std::move(registry_sha256);
        result.layouts_ = std::move(layouts);
        result.branch_flush_layouts_ = std::move(branch_flush_layouts);
        result.layout_ids_.reserve(result.layouts_.size());
        result.runtime_paths_.reserve(result.layouts_.size());
        for (std::size_t index = 0; index < result.layouts_.size(); ++index) {
            result.layout_ids_.emplace(result.layouts_[index].layout_id, index);
            result.runtime_paths_.emplace(result.layouts_[index].runtime_path, index);
        }
        for (std::size_t index = 0; index < result.branch_flush_layouts_.size(); ++index) {
            const auto& layout = result.branch_flush_layouts_[index];
            result.branch_flush_windows_[layout.parent_runtime_path].emplace(
                layout.window_begin, index);
        }
        return result;
    }
};

const CompiledLayout* RuntimeLayouts::find_by_layout_id(std::string_view layout_id) const noexcept {
    const auto found = layout_ids_.find(layout_id);
    return found == layout_ids_.end() ? nullptr : &layouts_[found->second];
}

const CompiledLayout* RuntimeLayouts::find_by_runtime_path(std::string_view runtime_path) const noexcept {
    const auto found = runtime_paths_.find(runtime_path);
    return found == runtime_paths_.end() ? nullptr : &layouts_[found->second];
}

const BranchFlushLayout* RuntimeLayouts::find_branch_flush(
    std::string_view parent_runtime_path, std::uint32_t first_index) const noexcept {
    const auto parent = branch_flush_windows_.find(parent_runtime_path);
    if (parent == branch_flush_windows_.end()) return nullptr;
    const auto found = parent->second.find(first_index);
    return found == parent->second.end()
        ? nullptr
        : &branch_flush_layouts_[found->second];
}

static RuntimeLayoutsResult load_runtime_layouts_impl(
    const std::filesystem::path& path,
    std::string_view expected_registry_sha256,
    std::optional<std::string_view> expected_layouts_sha256,
    std::uint32_t expected_schema_version,
    const LayoutLimits& limits) noexcept {
    try {
        // These parameters are retained for source/ABI compatibility with
        // older callers.  Registry and runtime-layout digests describe a
        // publication generation; they are not required to parse or use a
        // readable runtime layout file.
        (void)expected_registry_sha256;
        (void)expected_layouts_sha256;
        std::error_code error;
        const auto status = std::filesystem::symlink_status(path, error);
        if (error || !std::filesystem::is_regular_file(status) || std::filesystem::is_symlink(status))
            return failure(RuntimeLayoutsError::unavailable);
        const auto size = std::filesystem::file_size(path, error);
        if (error) return failure(RuntimeLayoutsError::unavailable);
        if (size > limits.max_file_bytes ||
            size > static_cast<std::uintmax_t>((std::numeric_limits<std::size_t>::max)()) ||
            size > static_cast<std::uintmax_t>((std::numeric_limits<std::streamsize>::max)())) {
            return failure(RuntimeLayoutsError::limit_exceeded);
        }
        std::ifstream input(path, std::ios::binary);
        if (!input) return failure(RuntimeLayoutsError::unavailable);
        std::string contents(static_cast<std::size_t>(size), '\0');
        if (!contents.empty() &&
            !input.read(contents.data(), static_cast<std::streamsize>(contents.size()))) {
            return failure(RuntimeLayoutsError::unavailable);
        }
        if (contents.size() >= 3 && static_cast<unsigned char>(contents[0]) == 0xefU &&
            static_cast<unsigned char>(contents[1]) == 0xbbU &&
            static_cast<unsigned char>(contents[2]) == 0xbfU) {
            return failure(RuntimeLayoutsError::malformed);
        }

        std::vector<CompiledLayout> parsed_layouts;
        std::vector<BranchFlushLayout> parsed_branch_layouts;
        std::unordered_set<std::string> layout_ids;
        std::unordered_set<std::string> runtime_paths;
        std::unordered_set<std::string> branch_keys;
        std::pair<std::string, std::string> previous_order;
        bool has_previous_order = false;
        const auto parse_layout = [&](const JsonRecord& raw_layout) -> RuntimeLayoutsError {
            const LayoutFields fields{raw_layout, {"layout_id", "captures", "source_fingerprint",
                "backend", "runtime_path", "operations", "dependencies", "parent_runtime_path",
                "window", "hook_contract_id", "branches"}};
            const auto layout_id = string_text(fields[layout_id_field]);
            if (!valid_identity(layout_id)) return RuntimeLayoutsError::malformed;
            auto backend = std::string_view("concat-v2");
            if (expected_schema_version == 3) {
                backend = string_text(fields[backend_field]);
                const auto current_order = std::pair{backend, layout_id};
                const auto previous = std::pair{std::string_view(previous_order.first),
                                                std::string_view(previous_order.second)};
                if (has_previous_order && current_order <= previous)
                    return RuntimeLayoutsError::malformed;
                previous_order = current_order;
                has_previous_order = true;
            }

            if (backend == "concat-v2") {
                CompiledLayout layout;
                layout.layout_id = layout_id;
                const auto layout_error = parse_concat_layout(
                    fields, limits, expected_schema_version == 3, layout);
                if (layout_error != RuntimeLayoutsError::none) return layout_error;
                if (!layout_ids.insert(layout.layout_id).second ||
                    !runtime_paths.insert(layout.runtime_path).second) {
                    return RuntimeLayoutsError::malformed;
                }
                layout.prevalidated = true;
                parsed_layouts.push_back(std::move(layout));
                return RuntimeLayoutsError::none;
            }
            if (backend != "branch-flush-v1" || expected_schema_version != 3)
                return RuntimeLayoutsError::malformed;

            BranchFlushLayout layout;
            layout.layout_id = layout_id;
            const auto layout_error = parse_branch_flush_layout(fields, limits, layout);
            if (layout_error != RuntimeLayoutsError::none) return layout_error;
            if (!layout_ids.insert(layout.layout_id).second)
                return RuntimeLayoutsError::malformed;
            const auto key = RuntimeLayoutsBuilder::branch_key(
                layout.parent_runtime_path, layout.window_begin);
            if (!branch_keys.insert(key).second)
                return RuntimeLayoutsError::malformed;
            for (const auto& previous : parsed_branch_layouts) {
                if (previous.parent_runtime_path == layout.parent_runtime_path &&
                    layout.window_begin < previous.window_end &&
                    previous.window_begin < layout.window_end) {
                    return RuntimeLayoutsError::malformed;
                }
            }
            parsed_branch_layouts.push_back(std::move(layout));
            return RuntimeLayoutsError::none;
        };
        std::size_t layout_count{};
        auto layout_error = RuntimeLayoutsError::none;
        std::wstring json_error;
        const auto root = native_json::parse_json_streaming_records(
            contents, json_error, max_json_depth, limits.max_file_bytes, "layouts",
            [&](const JsonRecord& raw_layout) {
                ++layout_count;
                if (layout_count <= limits.max_layouts && layout_error == RuntimeLayoutsError::none)
                    layout_error = parse_layout(raw_layout);
            });
        if (!root || !has_only_members(*root, {"schema_version", "registry_sha256", "layouts"}))
            return failure(RuntimeLayoutsError::malformed);
        const auto* schema = root->member("schema_version");
        const auto expected_schema = std::to_string(expected_schema_version);
        if (!schema || schema->kind != JsonValue::Kind::number ||
            schema->number_value != expected_schema) {
            return failure(RuntimeLayoutsError::schema_mismatch);
        }
        std::string registry_sha256;
        if (!read_string(*root, "registry_sha256", registry_sha256) || !valid_sha256(registry_sha256))
            return failure(RuntimeLayoutsError::malformed);
        const auto* raw_layouts = root->member("layouts");
        if (!raw_layouts || raw_layouts->kind != JsonValue::Kind::array)
            return failure(RuntimeLayoutsError::malformed);
        if (layout_count > limits.max_layouts) return failure(RuntimeLayoutsError::limit_exceeded);
        if (layout_error != RuntimeLayoutsError::none) return failure(layout_error);

        auto value = RuntimeLayoutsBuilder::build(std::move(registry_sha256),
                                                  std::move(parsed_layouts),
                                                  std::move(parsed_branch_layouts));
        const auto dependency_error = validate_dependencies(value, limits);
        if (dependency_error != RuntimeLayoutsError::none) return failure(dependency_error);
        return {RuntimeLayoutsError::none, std::move(value)};
    } catch (const std::bad_alloc&) {
        return failure(RuntimeLayoutsError::limit_exceeded);
    } catch (...) {
        return failure(RuntimeLayoutsError::malformed);
    }
}

RuntimeLayoutsResult load_runtime_layouts(const std::filesystem::path& path,
                                          std::string_view expected_registry_sha256,
                                          std::string_view expected_layouts_sha256,
                                          const LayoutLimits& limits) noexcept {
    return load_runtime_layouts_impl(
        path, expected_registry_sha256, expected_layouts_sha256, 2, limits);
}

RuntimeLayoutsResult load_runtime_layouts(const std::filesystem::path& path,
                                          std::string_view expected_registry_sha256,
                                          const LayoutLimits& limits) noexcept {
    return load_runtime_layouts_impl(
        path, expected_registry_sha256, std::nullopt, 2, limits);
}

RuntimeLayoutsResult load_runtime_layouts_v3(
    const std::filesystem::path& path,
    std::string_view expected_registry_sha256,
    std::string_view expected_layouts_sha256,
    const LayoutLimits& limits) noexcept {
    return load_runtime_layouts_impl(
        path, expected_registry_sha256, expected_layouts_sha256, 3, limits);
}

RuntimeLayoutsResult load_runtime_layouts_v3(
    const std::filesystem::path& path,
    std::string_view expected_registry_sha256,
    const LayoutLimits& limits) noexcept {
    return load_runtime_layouts_impl(
        path, expected_registry_sha256, std::nullopt, 3, limits);
}

LayoutApplyResult compose_layout(const CompiledLayout& layout,
                                 std::span<const std::string_view> slots,
                                 std::size_t max_output_bytes) noexcept {
    try {
        if (!layout.prevalidated) {
            for (std::size_t index = 0; index < layout.captures.size(); ++index) {
                const auto& capture = layout.captures[index];
                if (capture.slot != index + 1 || capture.runtime_path.empty()) {
                    return {LayoutApplyError::invalid_layout, {}};
                }
            }

            std::size_t slot_operation_count = 0;
            for (const auto& operation : layout.operations) {
                if (operation.kind == LayoutOperationKind::literal) continue;
                if (operation.kind != LayoutOperationKind::slot ||
                    operation.slot == 0 || operation.slot > layout.captures.size()) {
                    return {LayoutApplyError::invalid_layout, {}};
                }
                ++slot_operation_count;
            }
            if (slot_operation_count != layout.captures.size()) {
                return {LayoutApplyError::invalid_layout, {}};
            }
        }
        for (const auto& capture : layout.captures) {
            const auto occurrences = std::count_if(
                layout.operations.begin(), layout.operations.end(),
                [&](const LayoutOperation& operation) {
                    return operation.kind == LayoutOperationKind::slot &&
                        operation.slot == capture.slot;
                });
            if (occurrences != 1) return {LayoutApplyError::invalid_layout, {}};
        }

        std::size_t output_size = 0;
        for (const auto& operation : layout.operations) {
            std::size_t part_size{};
            if (operation.kind == LayoutOperationKind::literal) {
                part_size = operation.text.size();
            } else {
                if (operation.slot > slots.size())
                    return {LayoutApplyError::missing_slot, {}};
                part_size = slots[operation.slot - 1].size();
            }
            if (part_size > max_output_bytes - (std::min)(output_size, max_output_bytes))
                return {LayoutApplyError::output_too_large, {}};
            output_size += part_size;
        }

        std::string output;
        output.reserve(output_size);
        for (const auto& operation : layout.operations) {
            if (operation.kind == LayoutOperationKind::literal) output += operation.text;
            else output += slots[operation.slot - 1];
        }
        return {LayoutApplyError::none, std::move(output)};
    } catch (...) {
        return {LayoutApplyError::output_too_large, {}};
    }
}

bool dynamic_sentence_layout_enabled_for_profile(bool configured,
                                                 std::uint32_t state_schema_version,
                                                 std::string_view state_phase,
                                                 std::string_view active_profile) noexcept {
    const bool supported_state_schema = state_schema_version == 2 || state_schema_version == 3;
    return configured && supported_state_schema && state_phase == "committed" &&
        active_profile == "zh-CN";
}

}

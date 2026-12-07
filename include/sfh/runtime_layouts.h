#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace sfh {

struct RuntimeLayoutStringHash {
    using is_transparent = void;
    std::size_t operator()(std::string_view value) const noexcept {
        return std::hash<std::string_view>{}(value);
    }
};

struct LayoutLimits {
    std::size_t max_layouts{8192};
    std::size_t max_operations_per_layout{256};
    std::size_t max_output_bytes{1024 * 1024};
    std::size_t max_file_bytes{16 * 1024 * 1024};
    std::size_t max_slots_per_layout{64};
    std::size_t max_dependency_depth{16};
    std::size_t max_branch_captures_per_layout{256};
    std::size_t max_branches_per_layout{64};
    std::size_t max_tail_diverts_per_branch{64};
};

enum class LayoutBackend : std::uint8_t {
    concat_v2,
    branch_flush_v1,
};

struct LayoutCapture {
    std::uint32_t slot{};
    std::string runtime_path;
};

enum class LayoutOperationKind : std::uint8_t {
    literal,
    slot,
};

struct LayoutOperation {
    LayoutOperationKind kind{LayoutOperationKind::literal};
    std::string text;
    std::uint32_t slot{};
};

struct CompiledLayout {
    LayoutBackend backend{LayoutBackend::concat_v2};
    std::string layout_id;
    std::string runtime_path;
    // Optional source provenance for tooling; never a runtime identity or
    // compatibility gate.
    std::string source_fingerprint;
    std::vector<LayoutCapture> captures;
    std::vector<LayoutOperation> operations;
    std::vector<std::string> dependencies;
    bool prevalidated{};
};

enum class BranchFlushCaptureKind : std::uint8_t {
    slot,
    literal,
};

struct BranchFlushCapture {
    std::string id;
    BranchFlushCaptureKind kind{BranchFlushCaptureKind::literal};
    std::string path;
    std::uint32_t slot{};
    std::string expected_text;
    // Retained for v3 JSON/ABI compatibility. Runtime binding uses the exact
    // expected_text bytes; this legacy value is not a validity or execution gate.
    std::string expected_utf8_sha256;
};

struct BranchFlushOperation {
    LayoutOperationKind kind{LayoutOperationKind::literal};
    std::string text;
    std::string capture;
};

struct BranchFlushTailDivert {
    std::string path;
    std::string destination;
};

struct RuntimeBranchFlushBranch {
    std::string id;
    std::vector<std::string> required_captures;
    std::vector<BranchFlushOperation> operations;
    std::vector<BranchFlushTailDivert> tail_diverts;
};

struct BranchFlushLayout {
    LayoutBackend backend{LayoutBackend::branch_flush_v1};
    std::string layout_id;
    std::string parent_runtime_path;
    std::uint32_t window_begin{};
    std::uint32_t window_end{};
    // Optional source provenance for tooling; never a runtime identity or
    // compatibility gate.
    std::string source_fingerprint;
    std::string hook_contract_id;
    std::vector<BranchFlushCapture> captures;
    std::vector<RuntimeBranchFlushBranch> branches;
};

class RuntimeLayouts {
public:
    std::string_view registry_sha256() const noexcept { return registry_sha256_; }
    std::span<const CompiledLayout> layouts() const noexcept { return layouts_; }
    std::span<const BranchFlushLayout> branch_flush_layouts() const noexcept {
        return branch_flush_layouts_;
    }
    const CompiledLayout* find_by_layout_id(std::string_view layout_id) const noexcept;
    const CompiledLayout* find_by_runtime_path(std::string_view runtime_path) const noexcept;
    const BranchFlushLayout* find_branch_flush(std::string_view parent_runtime_path,
                                               std::uint32_t first_index) const noexcept;

private:
    std::string registry_sha256_;
    std::vector<CompiledLayout> layouts_;
    std::vector<BranchFlushLayout> branch_flush_layouts_;
    std::unordered_map<std::string, std::size_t, RuntimeLayoutStringHash, std::equal_to<>>
        layout_ids_;
    std::unordered_map<std::string, std::size_t, RuntimeLayoutStringHash, std::equal_to<>>
        runtime_paths_;
    std::unordered_map<
        std::string, std::unordered_map<std::uint32_t, std::size_t>,
        RuntimeLayoutStringHash, std::equal_to<>> branch_flush_windows_;

    friend struct RuntimeLayoutsBuilder;
};

enum class RuntimeLayoutsError : std::uint8_t {
    none,
    unavailable,
    malformed,
    schema_mismatch,
    digest_mismatch,
    limit_exceeded,
    invalid_capture,
    invalid_dependency,
};

struct RuntimeLayoutsResult {
    RuntimeLayoutsError error{RuntimeLayoutsError::malformed};
    std::optional<RuntimeLayouts> value;

    bool ok() const noexcept { return error == RuntimeLayoutsError::none && value.has_value(); }
};

// The expected digest parameters below are retained for callers built against
// the generation-bound ABI.  Runtime loading validates the file's schema and
// structure but does not compare publication digests.
RuntimeLayoutsResult load_runtime_layouts(const std::filesystem::path& path,
                                          std::string_view expected_registry_sha256,
                                          const LayoutLimits& limits) noexcept;
RuntimeLayoutsResult load_runtime_layouts_v3(const std::filesystem::path& path,
                                             std::string_view expected_registry_sha256,
                                             const LayoutLimits& limits) noexcept;
RuntimeLayoutsResult load_runtime_layouts_v3(const std::filesystem::path& path,
                                             std::string_view expected_registry_sha256,
                                             std::string_view expected_layouts_sha256,
                                             const LayoutLimits& limits) noexcept;
RuntimeLayoutsResult load_runtime_layouts(const std::filesystem::path& path,
                                          std::string_view expected_registry_sha256,
                                          std::string_view expected_layouts_sha256,
                                          const LayoutLimits& limits) noexcept;

enum class LayoutApplyError : std::uint8_t {
    none,
    missing_slot,
    output_too_large,
    invalid_layout,
};

struct LayoutApplyResult {
    LayoutApplyError error{LayoutApplyError::invalid_layout};
    std::string output;

    bool ok() const noexcept { return error == LayoutApplyError::none; }
};

LayoutApplyResult compose_layout(const CompiledLayout& layout,
                                 std::span<const std::string_view> slots,
                                 std::size_t max_output_bytes) noexcept;

bool dynamic_sentence_layout_enabled_for_profile(bool configured,
                                                 std::uint32_t state_schema_version,
                                                 std::string_view state_phase,
                                                 std::string_view active_profile) noexcept;

}

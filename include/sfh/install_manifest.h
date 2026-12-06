#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "sfh/obb_archive.h"

namespace sfh::installer {

struct InstallFile {
    std::string relative_path;
    std::uint64_t size{};
    Sha256 hash{};
};

struct InstallReplacement {
    std::string entry_name;
    InstallFile payload;
    std::uint32_t decoded_size{};
    Sha256 decoded_hash{};
    bool compressed{};
};

struct InstallObb {
    InstallFile original;
    std::vector<InstallReplacement> replacements;
};

struct InstallManifest {
    std::uint32_t release{};
    InstallFile game;
    InstallFile zlib;
    std::vector<InstallObb> obbs;
};

struct InstallState {
    std::uint32_t schema_version{};
    std::uint32_t release{};
    std::string base;
    std::string active_profile;
    Sha256 active_manifest_sha256{};
    Sha256 payload_tree_sha256{};
    std::uint64_t generation{};
    std::string operation;
    std::string transaction_id;
    std::string phase;
    Sha256 proxy_hash{};
    std::vector<InstallFile> originals;
    std::vector<InstallFile> installed;
    std::vector<std::string> completed_swaps;
};

struct GenerationObbIdentity {
    std::string relative_path;
    Sha256 input_sha256{};
    Sha256 output_sha256{};
};

struct InstallationGenerationLock {
    Sha256 paratranz_set_sha256{};
    Sha256 registry_sha256{};
    std::vector<GenerationObbIdentity> obbs;
    Sha256 runtime_layouts_sha256{};
    Sha256 hook_dll_sha256{};
};

struct ManifestResult {
    bool ok{};
    InstallManifest manifest;
    std::wstring error;
};

struct StateResult {
    bool ok{};
    InstallState state;
    std::wstring error;
};

struct GenerationLockResult {
    bool ok{};
    std::string canonical_json;
    std::wstring error;
};

struct GenerationLockLoadResult {
    bool ok{};
    InstallationGenerationLock generation;
    std::wstring error;
};

ManifestResult load_install_manifest(const std::wstring& package_root);
StateResult load_install_state(const std::wstring& backup_root);
bool serialize_install_state(const InstallState& state,
                             std::string& bytes,
                             std::wstring& error);
bool write_install_state_atomic(const std::wstring& backup_root,
                                const InstallState& state,
                                std::wstring& error);
GenerationLockResult build_installation_generation_lock(
    const InstallationGenerationLock& generation);
GenerationLockLoadResult load_installation_generation_lock(const std::wstring& path);

}

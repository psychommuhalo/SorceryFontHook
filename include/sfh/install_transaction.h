#pragma once

#include <string>
#include <optional>
#include <string_view>
#include <vector>

#include "sfh/install_manifest.h"

namespace sfh::installer {

class ZlibApi;

enum class InstallOperation { install, recover, repair, uninstall, switch_profile };
enum class InstallPhase { backing_up, staged, committing_obbs, committing_proxy, committed, restoring };
enum class InstallStatus { vanilla, installed, recoverable, steam_restored, invalid };

inline constexpr std::string_view locale_overlay_path = "localization/locale.sfhpak";
inline constexpr std::string_view locale_update_manifest_path = "localization/update.manifest.json";

using CommitCheckpoint = bool (*)(InstallPhase phase, std::wstring_view relative_path,
                                  void* context);

struct InstallPaths {
    std::wstring game_root;
    std::wstring launcher_path;
    std::wstring resource_root;
    std::wstring backup_root;
};

struct InstallInspection {
    InstallStatus status{};
    InstallPhase phase{};
    std::wstring error;
};

struct InstallResult {
    bool ok{};
    bool recovered_originals{};
    InstallStatus final_status{};
    std::wstring error;
};

enum class GenerationDestination { game_root, backup_root, resource_root };

enum class GenerationDestinationPrecondition { none, exists, absent };

struct GenerationDestinationExpectation {
    GenerationDestinationPrecondition kind{GenerationDestinationPrecondition::none};
    Sha256 sha256{};
};

struct GenerationArtifact {
    std::string relative_path;
    std::wstring staged_path;
    Sha256 output_sha256{};
    GenerationDestination destination{GenerationDestination::game_root};
    GenerationDestinationExpectation destination_precondition{};
    // Imported files defer flushing until the transaction has ruled out identical destinations.
    bool reuse_identical_destination{};
};

struct PreparedUserConfig {
    bool ok{};
    std::optional<GenerationArtifact> artifact;
    std::wstring error;
};

// Append missing shared sections without replacing any existing player values.
// Publish the returned artifact through the existing generation transaction.
PreparedUserConfig prepare_user_config_artifact(const InstallPaths& paths);

using GenerationCheckpoint = bool (*)(std::wstring_view checkpoint, void* context);

struct GenerationTransactionResult {
    bool ok{};
    std::wstring error;
};

GenerationTransactionResult ensure_user_config_materialized(const InstallPaths& paths);

struct PreparedGenerationArtifactResult {
    bool ok{};
    GenerationArtifact artifact;
    std::wstring error;
};

ManifestResult parse_install_manifest(std::string_view bytes);
InstallInspection inspect_installation(const InstallPaths& paths,
                                       const InstallManifest& manifest);
InstallInspection inspect_installation_fast(const InstallPaths& paths,
                                            const InstallManifest& manifest);
InstallResult run_install_transaction(const InstallPaths& paths,
                                      const InstallManifest& manifest,
                                      CommitCheckpoint checkpoint = nullptr,
                                      void* context = nullptr);
InstallResult recover_installation(const InstallPaths& paths,
                                   const InstallManifest& manifest);
InstallResult repair_installation(const InstallPaths& paths,
                                  const InstallManifest& manifest,
                                  CommitCheckpoint checkpoint = nullptr,
                                  void* context = nullptr);
InstallResult refresh_committed_obb_identity(const InstallPaths& paths,
                                             const InstallManifest& manifest);
PreparedGenerationArtifactResult prepare_committed_install_state_artifact(
    const InstallPaths& paths,
    const InstallManifest& manifest,
    const std::vector<GenerationArtifact>& pending_artifacts);
InstallResult uninstall_localization(const InstallPaths& paths,
                                     const InstallManifest& manifest,
                                     CommitCheckpoint checkpoint = nullptr,
                                     void* context = nullptr);
InstallResult select_language_profile(const InstallPaths& paths,
                                      const InstallManifest& manifest,
                                      std::string_view active_profile,
                                      CommitCheckpoint checkpoint = nullptr,
                                      void* context = nullptr);
InstallResult switch_localization_profile(const InstallPaths& paths,
                                          const InstallManifest& manifest,
                                          std::string_view active_profile,
                                          CommitCheckpoint checkpoint = nullptr,
                                          void* context = nullptr);
GenerationTransactionResult commit_installation_generation(
    const std::wstring& destination_root,
    const std::vector<GenerationArtifact>& artifacts,
    GenerationCheckpoint checkpoint = nullptr,
    void* context = nullptr);
GenerationTransactionResult recover_installation_generation(
    const std::wstring& destination_root);
bool validate_locale_overlay(std::string_view bytes, const ZlibApi& zlib, std::wstring& error);
GenerationTransactionResult publish_locale_overlay(const std::wstring& game_root,
                                                    const std::vector<GenerationArtifact>& artifacts);

}

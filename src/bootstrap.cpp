#include "sfh/bootstrap.h"

#include "resource_hook.h"
#include "pak_route_hook.h"
#include "spirit_hook.h"
#include "sfh/atlas_image.h"
#include "sfh/config.h"
#include "sfh/dynamic_font_atlas.h"
#include "sfh/dynamic_sentence_hook.h"
#include "sfh/external_resource_store.h"
#include "sfh/font_format.h"
#include "sfh/font_hooks.h"
#include "sfh/font_proxy.h"
#include "sfh/hook_control.h"
#include "sfh/install_state_reader.h"
#include "sfh/log.h"
#include "sfh/native_json.h"
#include "sfh/objc_objects.h"
#include "sfh/punctuation_hook.h"
#include "sfh/runtime_bridge.h"
#include "sfh/runtime_layouts.h"
#include "sfh/story_branch_hook.h"
#include "sfh/ui_text_hook.h"

#include <Windows.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <charconv>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <memory>
#include <new>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace sfh::detail {
namespace {
constexpr DWORD startup_idle_timeout_ms = 5000;

bool action_cancelled(const BootstrapActions& actions) noexcept {
    return actions.cancelled && actions.cancelled(actions.context);
}

BootstrapState startup_failure(const BootstrapActions& actions, const char* stage = nullptr) noexcept {
    if (stage && actions.report_terminal) {
        actions.report_terminal(actions.context, BootstrapState::disabled, stage);
    }
    if (actions.disable) actions.disable(actions.context);
    const bool rolled_back = actions.rollback && actions.rollback(actions.context);
    if (actions.wait_idle) {
        actions.wait_idle(actions.context, startup_idle_timeout_ms, rolled_back);
    }
    return BootstrapState::disabled;
}
}

bool is_committed_zh_cn_profile(std::uint32_t schema_version, std::string_view phase,
                                std::string_view active_profile) noexcept {
    return dynamic_sentence_layout_enabled_for_profile(
        true, schema_version, phase, active_profile);
}

bool dynamic_sentence_bootstrap_enabled(bool configured, std::uint32_t schema_version,
                                         std::string_view phase,
                                         std::string_view active_profile) noexcept {
    return configured && is_committed_zh_cn_profile(
        schema_version, phase, active_profile);
}

static DynamicFontFace vector_face(const VectorFontBinding& binding,
                                   const std::filesystem::path& relative_to) {
    const std::filesystem::path path{std::u8string(binding.value.begin(), binding.value.end())};
    DynamicFontFace face;
    face.face_index = binding.face_index;
    const auto extension = path.extension().wstring();
    const bool font_file = _wcsicmp(extension.c_str(), L".ttf") == 0 ||
        _wcsicmp(extension.c_str(), L".otf") == 0 || _wcsicmp(extension.c_str(), L".ttc") == 0 ||
        _wcsicmp(extension.c_str(), L".otc") == 0;
    if (binding.source == VectorFontSource::file || (binding.source == VectorFontSource::bare &&
        (path.has_parent_path() || font_file))) {
        face.file = relative_to / path;
    } else {
        face.family = path.native();
    }
    return face;
}

std::optional<DynamicFontAtlasOptions> vector_profile_options(
    const native_json::JsonValue& manifest, std::string_view name, const VectorFontBinding* custom,
    const std::filesystem::path& vector_root, const std::filesystem::path& game_root) {
    const auto* profiles = manifest.member("profiles");
    const auto* profile = profiles ? profiles->member(name) : nullptr;
    if (!profile) return {};
    std::string source;
    std::wstring error;
    DynamicFontAtlasOptions options;
    if (!native_json::string_member(*profile, "source", source, error) ||
        !native_json::bool_member(*profile, "bold", options.bold, error, false) ||
        !native_json::bool_member(*profile, "italic", options.italic, error, false)) return {};
    const auto binding = parse_vector_font_binding(source);
    if (!binding) return {};
    options.primary = vector_face(*binding, vector_root);
    if (custom) {
        options.official_fallback = std::move(options.primary);
        options.primary = vector_face(*custom, game_root);
    } else {
        const auto read_number = [&](const char* key, float& value) {
            const auto* field = profile->member(key);
            if (!field || field->kind != native_json::JsonValue::Kind::number) return false;
            const auto& text = field->number_value;
            const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
            return parsed.ec == std::errc{} && parsed.ptr == text.data() + text.size() && std::isfinite(value);
        };
        DynamicFontCalibration calibration;
        if (!read_number("pixel_size", calibration.pixel_size) || calibration.pixel_size <= 0 ||
            !read_number("baseline_shift_px", calibration.baseline_shift_px)) return {};
        options.calibration = calibration;
    }
    const auto* fallbacks = manifest.member("fallbacks");
    if (!fallbacks || fallbacks->kind != native_json::JsonValue::Kind::array) return {};
    for (const auto& entry : fallbacks->array_value) {
        const auto next = parse_vector_font_binding(entry.string_value);
        if (!next) return {};
        options.additional_fallbacks.push_back(vector_face(*next, vector_root));
    }
    return options;
}

std::unique_ptr<PakRouteObserver> make_pak_routes(
    const RuntimeApi& api, const ExternalResourceStore& store,
    const LocaleState* locale_state, Logger* logger) {
    if (!locale_state) return {};
    return std::make_unique<PakRouteObserver>(
        api, make_pak_locale_loader(store), locale_state, logger);
}

static std::shared_ptr<const RuntimeLayouts> load_dynamic_sentence_generation(
    const std::filesystem::path& generation_root,
    const std::filesystem::path& hook_dll_path,
    const std::shared_ptr<const LocalePak>& pak) noexcept {
    try {
        // The loaded module is already the hook selected by the process.  Keep
        // only the useful path/readability check; generation locks and file
        // digests are publication metadata, not a runtime layout contract.
        if (hook_dll_path.empty()) return {};
        std::ifstream hook_dll(hook_dll_path, std::ios::binary);
        if (!hook_dll) {
            return {};
        }
        auto metadata = read_locale_pak_metadata(pak, "runtime-layouts.rlb");
        if (!metadata.bytes.empty()) {
            auto rlb = load_runtime_layouts_rlb(metadata.bytes);
            if (!rlb.ok()) return {};
            auto loaded = RuntimeLayouts::from_rlb(std::move(*rlb.value), std::move(metadata.owner));
            if (!loaded.ok()) return {};
            return std::make_shared<const RuntimeLayouts>(std::move(*loaded.value));
        }
        const std::array directories{
            hook_dll_path.parent_path() / L"localization",
            generation_root / L"localization",
            generation_root,
        };
        const auto find_layouts = [&](const wchar_t* name) -> std::filesystem::path {
            for (const auto& directory : directories) {
                auto path = directory / name;
                std::error_code error;
                if (std::filesystem::is_regular_file(path, error)) return path;
            }
            return {};
        };
        const auto rlb_path = find_layouts(L"runtime-layouts.rlb");
        if (!rlb_path.empty()) {
            auto rlb = load_runtime_layouts_rlb(rlb_path);
            if (!rlb.ok()) return {};
            auto loaded = RuntimeLayouts::from_rlb(std::move(*rlb.value));
            if (!loaded.ok()) return {};
            return std::make_shared<const RuntimeLayouts>(std::move(*loaded.value));
        }
        if (pak) return {};
        const auto json_path = find_layouts(L"runtime-layouts.json");
        if (json_path.empty()) return {};
        auto loaded = load_runtime_layouts_v3(json_path, {}, {});
        if (!loaded.ok()) return {};
        return std::make_shared<const RuntimeLayouts>(std::move(*loaded.value));
    } catch (...) {
        return {};
    }
}

std::shared_ptr<const RuntimeLayouts> load_dynamic_sentence_generation(
    const std::filesystem::path& generation_root,
    const std::filesystem::path& hook_dll_path) noexcept {
    try {
        const auto pak = open_locale_pak(hook_dll_path.parent_path() / L"localization" / L"locale.sfhpak");
        return load_dynamic_sentence_generation(generation_root, hook_dll_path, pak);
    } catch (...) {
        return {};
    }
}

BootstrapState run_bootstrap(const BootstrapActions& actions) noexcept {
    if (!actions.load_config) return startup_failure(actions);
    const auto config = actions.load_config(actions.context);
    if (config == BootstrapConfig::delegate) return BootstrapState::delegating;
    if (config != BootstrapConfig::ready) return startup_failure(actions);

    struct StartupStage {
        const char* name;
        bool (*action)(void*) noexcept;
    };
    const std::array mandatory_prepare_stages{
        StartupStage{"load_masters", actions.load_masters},
        StartupStage{"wait_runtime", actions.wait_runtime},
        StartupStage{"pin_module", actions.pin_module},
        StartupStage{"register_proxy", actions.register_proxy},
        StartupStage{"prepare_font", actions.prepare_font},
        StartupStage{"prepare_resource", actions.prepare_resource},
    };
    const std::array mandatory_stage_stages{
        StartupStage{"stage_font", actions.stage_font},
        StartupStage{"stage_resource", actions.stage_resource},
    };
    const std::array optional_prepare_stages{
        actions.prepare_spirit, actions.prepare_pak, actions.prepare_punctuation,
        actions.prepare_dynamic_sentence, actions.prepare_ui_text,
    };
    const std::array optional_stage_stages{
        actions.stage_spirit, actions.stage_pak, actions.stage_punctuation,
        actions.stage_dynamic_sentence, actions.stage_ui_text,
    };
    for (const auto stage : mandatory_prepare_stages) {
        if (!stage.action) return startup_failure(actions, stage.name);
        if (action_cancelled(actions)) return startup_failure(actions);
        if (!stage.action(actions.context)) {
            return action_cancelled(actions)
                ? startup_failure(actions) : startup_failure(actions, stage.name);
        }
    }
    for (const auto stage : optional_prepare_stages) {
        if (stage) stage(actions.context);
        if (action_cancelled(actions)) return startup_failure(actions);
    }
    for (const auto stage : mandatory_stage_stages) {
        if (!stage.action) return startup_failure(actions, stage.name);
        if (action_cancelled(actions)) return startup_failure(actions);
        if (!stage.action(actions.context)) {
            return action_cancelled(actions)
                ? startup_failure(actions) : startup_failure(actions, stage.name);
        }
    }
    for (const auto stage : optional_stage_stages) {
        if (stage) stage(actions.context);
        if (action_cancelled(actions)) return startup_failure(actions);
    }
    if (!actions.commit || !actions.enable || action_cancelled(actions)) {
        return startup_failure(actions);
    }
    actions.commit(actions.context);
    if (action_cancelled(actions)) return startup_failure(actions);
    actions.enable(actions.context);
    if (action_cancelled(actions)) return startup_failure(actions);
    if (actions.report_terminal) {
        actions.report_terminal(actions.context, BootstrapState::active, nullptr);
    }
    return BootstrapState::active;
}

bool stop_bootstrap(const BootstrapActions& actions, DWORD timeout_ms) noexcept {
    if (!actions.cancel || !actions.join || !actions.disable || !actions.rollback ||
        !actions.wait_idle) {
        return false;
    }
    actions.cancel(actions.context);
    if (!actions.join(actions.context, timeout_ms)) return false;
    void* const cleanup_context = actions.refresh_context
        ? actions.refresh_context() : actions.context;
    actions.disable(cleanup_context);
    const bool rolled_back = actions.rollback(cleanup_context);
    const bool idle = actions.wait_idle(cleanup_context, timeout_ms, rolled_back);
    return rolled_back && idle;
}
}

namespace {
struct LoadedMaster {
    std::string replacement;
    std::shared_ptr<const sfh::MasterFont> font;
    std::unique_ptr<sfh::DynamicFontAtlas> dynamic;
};

struct ProductionContext {
    sfh::Logger logger;
    std::optional<sfh::Config> config;
    std::unique_ptr<sfh::LocaleState> locale_state;
    sfh::LocaleTogglePoller locale_poller;
    std::unique_ptr<sfh::ExternalResourceStore> store;
    std::shared_ptr<const sfh::LocalePak> locale_pak;
    std::vector<LoadedMaster> masters;
    bool has_static_fonts{};
    sfh::RuntimeApi api;
    std::unique_ptr<sfh::RuntimeBridge> bridge;
    std::unique_ptr<sfh::ProxyRegistry> registry;
    sfh::ObjcClass proxy_class{};
    sfh::HookGate gate;
    std::unique_ptr<sfh::FontHookState> font_hooks;
    std::unique_ptr<sfh::SpiritHookState> spirit_hooks;
    std::unique_ptr<sfh::UiTextHookState> ui_text_hooks;
    std::unique_ptr<sfh::ResourceHookState> resource_hooks;
    std::unique_ptr<sfh::PakRouteObserver> pak_routes;
    std::unique_ptr<sfh::PunctuationHookState> punctuation_hooks;
    std::shared_ptr<const sfh::RuntimeLayouts> dynamic_layouts;
    std::unique_ptr<sfh::DynamicSentenceHookState> dynamic_sentence_hooks;
    std::unique_ptr<sfh::StoryBranchHookState> story_branch_hooks;
    bool pak_routes_prepared{};
    bool spirit_hooks_prepared{};
    bool ui_text_static_zh_profile{true};
    bool punctuation_hooks_prepared{};
    bool punctuation_static_zh_profile{};
    bool ui_textures_static_zh_profile{};
    bool dynamic_sentence_hooks_prepared{};
    bool story_branch_hooks_prepared{};
    std::unique_ptr<sfh::HookTransaction> transaction;
};

std::atomic<sfh::BootstrapState> bootstrap_state_value{sfh::BootstrapState::idle};
std::atomic<bool> bootstrap_cancelled{};
SRWLOCK lifecycle_lock = SRWLOCK_INIT;
SRWLOCK shutdown_lock = SRWLOCK_INIT;
HANDLE worker_handle{};
std::atomic<ProductionContext*> production_context{};

ProductionContext* context(void* value) noexcept {
    return static_cast<ProductionContext*>(value);
}

std::optional<std::filesystem::path> dll_path() noexcept {
    try {
        std::array<wchar_t, 32768> path{};
        const DWORD length = GetModuleFileNameW(sfh::module(), path.data(),
                                                static_cast<DWORD>(path.size()));
        if (length == 0 || length >= path.size()) return std::nullopt;
        return std::filesystem::path(path.data(), path.data() + length);
    } catch (...) {
        return std::nullopt;
    }
}

std::optional<std::filesystem::path> game_directory() noexcept {
    try {
        std::array<wchar_t, 32768> path{};
        const DWORD length = GetModuleFileNameW(nullptr, path.data(),
                                                static_cast<DWORD>(path.size()));
        if (length == 0 || length >= path.size()) return std::nullopt;
        return std::filesystem::path(path.data(), path.data() + length).parent_path();
    } catch (...) {
        return std::nullopt;
    }
}

sfh::detail::BootstrapConfig production_load_config(void* value) noexcept {
    auto* current = context(value);
    if (!current) return sfh::detail::BootstrapConfig::invalid;
    try {
        const auto hook_dll_path = dll_path();
        if (!hook_dll_path) return sfh::detail::BootstrapConfig::invalid;
        const auto directory = hook_dll_path->parent_path();
        const auto log_path = directory / L"SorceryFontHook.log";
        current->logger.open(log_path.c_str());

        auto loaded = sfh::load_config(directory);
        if (loaded.status == sfh::ConfigLoadStatus::missing) {
            current->logger.write(sfh::LogSeverity::info, "configuration missing; delegating");
            return sfh::detail::BootstrapConfig::delegate;
        }
        if (loaded.status != sfh::ConfigLoadStatus::loaded || !loaded.config) {
            current->logger.write(sfh::LogSeverity::error, "configuration invalid; disabling");
            return sfh::detail::BootstrapConfig::invalid;
        }
        current->config = std::move(loaded.config);
        if (current->config->diagnostic_replacement()) {
            current->logger.set_min_level(sfh::LogSeverity::info);
        }
        if (current->config->mappings().empty()) {
            current->logger.write(sfh::LogSeverity::info, "configuration empty; delegating");
            return sfh::detail::BootstrapConfig::delegate;
        }
        current->store = std::make_unique<sfh::ExternalResourceStore>(*current->config);
        current->locale_pak = sfh::open_locale_pak(directory / L"localization" / L"locale.sfhpak");
        if (current->config->locale() && current->config->locale_root()) {
            current->locale_state = std::make_unique<sfh::LocaleState>(
                *current->config->locale(), &current->logger);
            current->logger.write(sfh::LogSeverity::info,
                                  "locale switching enabled initial=%s toggle_vk=%u",
                                  sfh::locale_mode_name(current->locale_state->mode()),
                                  static_cast<unsigned>(current->locale_state->toggle_virtual_key()));
        }
        const bool needs_install_state =
            current->locale_pak ||
            (current->config->ui_text_localization_enabled() && !current->locale_state) ||
            (current->config->combat_zh_punctuation_cleanup_enabled() && !current->locale_state) ||
            (current->config->ui_textures_root() && !current->locale_state) ||
            current->config->dynamic_sentence_layout_enabled();
        sfh::installer::StateResult install_state;
        if (needs_install_state) {
            const auto installation_game_root = game_directory();
            const auto backup_root = installation_game_root
                ? *installation_game_root / L"backup"
                : directory.parent_path() / L"backup";
            install_state = sfh::state_reader::read_install_state(backup_root);
        }
        if (install_state.ok && install_state.state.active_profile == "original") {
            current->ui_text_static_zh_profile = false;
        }
        if (current->locale_pak && !current->locale_state) {
            sfh::LocaleConfig locale;
            if (!current->ui_text_static_zh_profile) locale.initial_mode = sfh::LocaleMode::en;
            current->locale_state = std::make_unique<sfh::LocaleState>(locale, &current->logger);
        }
        if (current->config->ui_textures_root() && !current->locale_state && install_state.ok) {
            current->ui_textures_static_zh_profile = sfh::detail::is_committed_zh_cn_profile(
                install_state.state.schema_version, install_state.state.phase,
                install_state.state.active_profile);
        }
        if (current->config->combat_zh_punctuation_cleanup_enabled() && !current->locale_state) {
            current->punctuation_static_zh_profile = install_state.ok &&
                sfh::detail::is_committed_zh_cn_profile(
                    install_state.state.schema_version, install_state.state.phase,
                    install_state.state.active_profile);
            if (!current->punctuation_static_zh_profile) {
                current->logger.write(sfh::LogSeverity::warning,
                                      "combat zh punctuation hook disabled reason=profile_state");
            }
        }
        if (current->config->dynamic_sentence_layout_enabled()) {
            const bool profile_enabled = install_state.ok &&
                sfh::detail::dynamic_sentence_bootstrap_enabled(
                    true, install_state.state.schema_version, install_state.state.phase,
                    install_state.state.active_profile);
            if (!profile_enabled) {
                current->logger.write(sfh::LogSeverity::warning,
                                      "dynamic sentence hook disabled reason=profile_state");
            } else {
                try {
                    const auto generation_game_root = game_directory();
                    const auto generation_root = generation_game_root
                        ? *generation_game_root : directory;
                    current->dynamic_layouts = sfh::detail::load_dynamic_sentence_generation(
                        generation_root, *hook_dll_path, current->locale_pak);
                    if (!current->dynamic_layouts) {
                        current->logger.write(
                            sfh::LogSeverity::warning,
                            "dynamic sentence hook disabled reason=generation_artifacts");
                    }
                } catch (...) {
                    current->dynamic_layouts.reset();
                    current->logger.write(sfh::LogSeverity::warning,
                                          "dynamic sentence hook disabled reason=load_exception");
                }
            }
        }
        return sfh::detail::BootstrapConfig::ready;
    } catch (...) {
        return sfh::detail::BootstrapConfig::invalid;
    }
}

bool production_load_masters(void* value) noexcept {
    auto* current = context(value);
    if (!current || !current->config || !current->store) return false;
    try {
        const auto hook = dll_path();
        const auto game = game_directory();
        if (!hook || !game) return false;
        const auto vector_root = hook->parent_path() / L"mods/fonts/vector";
        const auto manifest_path = vector_root / L"font-profiles.json";
        std::optional<sfh::native_json::JsonValue> manifest;
        std::ifstream input(manifest_path, std::ios::binary | std::ios::ate);
        if (input) {
            const auto size = input.tellg();
            if (size <= 0 || size > 1024 * 1024) return false;
            std::string contents(static_cast<size_t>(size), '\0');
            input.seekg(0);
            if (!input.read(contents.data(), size)) return false;
            std::wstring error;
            manifest = sfh::native_json::parse_json(contents, error);
            if (!manifest) return false;
        }
        current->masters.reserve(current->config->mappings().size());
        for (const auto& mapping : current->config->mappings()) {
            if (bootstrap_cancelled.load(std::memory_order_acquire)) return false;
            if (manifest && sfh::vector_font_profile_index(mapping.original_name) < sfh::vector_font_profiles.size()) {
                const auto options = sfh::detail::vector_profile_options(*manifest, mapping.original_name,
                    current->config->vector_font_binding_for(mapping.original_name), vector_root, *game);
                const auto western = sfh::load_original_western_font(*game, mapping.original_name);
                if (!options || !western) return false;
                auto dynamic = sfh::DynamicFontAtlas::create(*options, {*western->master, western->coverage});
                if (!dynamic) return false;
                current->masters.push_back({mapping.original_name, western->master, std::move(dynamic)});
                continue;
            }
            const auto atlas = current->store->read_atlas_header(mapping.replacement_name);
            if (!atlas) return false;
            const auto font = current->store->load_font(mapping.replacement_name);
            if (!font.bytes) return false;
            auto parsed = sfh::parse_font_with_atlas_size(*font.bytes, *atlas);
            if (!parsed.ok()) return false;
            std::shared_ptr<const sfh::MasterFont> master{std::move(parsed.font)};
            current->masters.push_back({mapping.replacement_name, std::move(master), {}});
            current->has_static_fonts = true;
        }
        return current->masters.size() == current->config->mappings().size();
    } catch (...) {
        return false;
    }
}

bool runtime_classes_ready(const sfh::RuntimeApi& api) noexcept {
    return api.objc_getClass && api.objc_getClass("UIFont") &&
        api.objc_getClass("AP_Font_Data") && api.objc_getClass("AP_Font_Run") &&
        api.objc_getClass("AP_Bundle");
}

bool production_wait_runtime(void* value) noexcept {
    auto* current = context(value);
    if (!current) return false;
    const ULONGLONG deadline = GetTickCount64() + 15000;
    HMODULE runtime_module{};
    sfh::RuntimeApi api;
    bool api_resolved{};
    DWORD delay = 1;
    for (;;) {
        if (bootstrap_cancelled.load(std::memory_order_acquire)) return false;
        if (!runtime_module) {
            runtime_module = GetModuleHandleW(L"objc2.dll");
            if (runtime_module) api_resolved = api.resolve(runtime_module);
        }
        if (api_resolved && runtime_classes_ready(api)) {
            current->api = api;
            try {
                current->bridge = std::make_unique<sfh::RuntimeBridge>(current->api);
            } catch (...) {
                return false;
            }
            return true;
        }
        const ULONGLONG now = GetTickCount64();
        if (now >= deadline) {
            const bool font = api_resolved && api.objc_getClass("UIFont");
            const bool font_data = api_resolved && api.objc_getClass("AP_Font_Data");
            const bool font_run = api_resolved && api.objc_getClass("AP_Font_Run");
            const bool bundle = api_resolved && api.objc_getClass("AP_Bundle");
            current->logger.write(
                sfh::LogSeverity::error,
                "runtime readiness timeout module=%d api_resolved=%d UIFont=%d "
                "AP_Font_Data=%d AP_Font_Run=%d AP_Bundle=%d",
                runtime_module != nullptr, api_resolved, font, font_data, font_run, bundle);
            return false;
        }
        Sleep(static_cast<DWORD>((std::min)(static_cast<ULONGLONG>(delay), deadline - now)));
        delay = delay == 1 ? 2 : delay == 2 ? 5 : 10;
    }
}

bool production_pin_module(void*) noexcept {
    HMODULE pinned{};
    return GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                  GET_MODULE_HANDLE_EX_FLAG_PIN,
                              reinterpret_cast<LPCWSTR>(&bootstrap_state_value), &pinned) != FALSE;
}

bool production_register_proxy(void* value) noexcept {
    auto* current = context(value);
    if (!current || !current->config || !current->store || !current->bridge) return false;
    try {
        current->registry = std::make_unique<sfh::ProxyRegistry>(current->api);
        current->proxy_class = sfh::register_proxy_class(*current->bridge, *current->registry);
        if (!current->proxy_class) return false;

        current->font_hooks = std::make_unique<sfh::FontHookState>(
            current->api, *current->config, *current->registry, current->proxy_class,
            &current->logger, current->locale_state.get());
        sfh::UiTextureLoader ui_texture_loader;
        if (current->config->ui_textures_root() &&
            (current->locale_state || current->ui_textures_static_zh_profile)) {
            ui_texture_loader = sfh::make_ui_texture_loader(*current->store);
        }
        current->resource_hooks = std::make_unique<sfh::ResourceHookState>(
            current->api, sfh::make_atlas_loader(*current->store),
            sfh::make_spellbook_page_loader(*current->store),
            current->locale_state.get(),
            &current->logger, ui_texture_loader);
        if (current->locale_pak) {
            current->pak_routes = std::make_unique<sfh::PakRouteObserver>(
                current->api, sfh::make_pak_locale_loader(*current->store),
                current->locale_state.get(), &current->logger, current->locale_pak);
        } else {
            current->pak_routes = sfh::detail::make_pak_routes(
                current->api, *current->store, current->locale_state.get(), &current->logger);
        }
        if (current->dynamic_layouts) {
            try {
                current->dynamic_sentence_hooks =
                    std::make_unique<sfh::DynamicSentenceHookState>(
                        current->api, current->dynamic_layouts, true, &current->logger);
                std::filesystem::path branch_trace_path;
                if (current->config->branch_flush_record_enabled()) {
                    if (const auto path = dll_path())
                        branch_trace_path = path->parent_path() / L"branch-trace.jsonl";
                }
                current->story_branch_hooks =
                    std::make_unique<sfh::StoryBranchHookState>(
                        current->api, current->dynamic_layouts, true, &current->logger,
                        current->config->developer_punctuation_rules(), std::move(branch_trace_path));
            } catch (...) {
                current->dynamic_sentence_hooks.reset();
                current->story_branch_hooks.reset();
                current->logger.write(sfh::LogSeverity::warning,
                                      "dynamic sentence hook disabled reason=allocation");
            }
        }
        if (current->config->combat_zh_punctuation_cleanup_enabled()) {
            if (current->locale_state) {
                current->punctuation_hooks = std::make_unique<sfh::PunctuationHookState>(
                    current->api, true, current->locale_state.get(), &current->logger,
                    current->config->developer_punctuation_rules());
            } else if (current->punctuation_static_zh_profile) {
                current->punctuation_hooks = std::make_unique<sfh::PunctuationHookState>(
                    current->api, true, true, &current->logger,
                    current->config->developer_punctuation_rules());
            }
        }
        if (!current->config->spirit_names().empty()) {
            current->spirit_hooks = std::make_unique<sfh::SpiritHookState>(
                current->api, *current->config, &current->logger);
        }
        current->transaction = std::make_unique<sfh::HookTransaction>(current->api);
        for (auto& master : current->masters) {
            if (master.dynamic) {
                if (!current->font_hooks->bind_dynamic_atlas(master.replacement, master.font,
                                                            std::move(master.dynamic))) return false;
            } else if (!current->font_hooks->bind_resource(master.replacement, master.font)) return false;
        }
        return true;
    } catch (...) {
        return false;
    }
}

bool production_prepare_font(void* value) noexcept {
    auto* current = context(value);
    return current && current->font_hooks && current->bridge &&
        current->font_hooks->prepare(*current->bridge, current->gate);
}

bool production_prepare_resource(void* value) noexcept {
    auto* current = context(value);
    return current && current->resource_hooks && current->bridge &&
        current->resource_hooks->prepare(*current->bridge, current->gate);
}

bool production_prepare_spirit(void* value) noexcept {
    auto* current = context(value);
    if (!current || !current->spirit_hooks || !current->bridge) return true;
    current->spirit_hooks_prepared = current->spirit_hooks->prepare(*current->bridge, current->gate);
    if (!current->spirit_hooks_prepared) {
        current->logger.write(sfh::LogSeverity::warning,
                              "spirit name hook unavailable; continuing without spirit names");
    }
    return true;
}

bool production_prepare_pak(void* value) noexcept {
    auto* current = context(value);
    if (!current || !current->pak_routes || !current->bridge) return true;
    current->pak_routes_prepared = current->pak_routes->prepare(*current->bridge, current->gate);
    return true;
}

bool production_prepare_ui_text(void* value) noexcept {
    auto* current = context(value);
    if (!current || !current->config || !current->bridge ||
        !current->config->ui_text_localization_enabled() ||
        (!current->locale_state && !current->ui_text_static_zh_profile)) return true;
    try {
        const auto path = dll_path();
        if (!path) return true;
        auto hook = std::make_unique<sfh::UiTextHookState>(
            current->api, path->parent_path(), current->config->ui_text_capture_enabled(),
            current->locale_state.get());
        if (hook->prepare(*current->bridge, current->gate)) {
            current->ui_text_hooks = std::move(hook);
        }
    } catch (...) {
        current->logger.write(sfh::LogSeverity::warning, "UI text hook unavailable");
    }
    return true;
}

bool production_stage_font(void* value) noexcept {
    auto* current = context(value);
    return current && current->font_hooks && current->transaction &&
        current->font_hooks->stage(*current->transaction);
}

bool production_stage_resource(void* value) noexcept {
    auto* current = context(value);
    return current && current->resource_hooks && current->transaction &&
        current->resource_hooks->stage(*current->transaction);
}

bool production_stage_spirit(void* value) noexcept {
    auto* current = context(value);
    if (!current || !current->spirit_hooks || !current->spirit_hooks_prepared ||
        !current->transaction) {
        return true;
    }
    if (!current->spirit_hooks->stage(*current->transaction)) {
        current->spirit_hooks_prepared = false;
        current->logger.write(sfh::LogSeverity::warning,
                              "spirit name hook staging failed; continuing without spirit names");
    }
    return true;
}

bool production_stage_pak(void* value) noexcept {
    auto* current = context(value);
    if (!current || !current->pak_routes || !current->pak_routes_prepared) return true;
    current->pak_routes->stage();
    return true;
}

bool production_stage_ui_text(void* value) noexcept {
    auto* current = context(value);
    if (current && current->ui_text_hooks && current->transaction &&
        !current->ui_text_hooks->stage(*current->transaction)) {
        current->logger.write(sfh::LogSeverity::warning, "UI text hook staging failed");
    }
    return true;
}

bool production_prepare_punctuation(void* value) noexcept {
    auto* current = context(value);
    if (!current || !current->punctuation_hooks || !current->bridge) return true;
    current->punctuation_hooks_prepared = current->punctuation_hooks->prepare(
        *current->bridge, current->gate);
    return true;
}

bool production_prepare_dynamic_sentence(void* value) noexcept {
    auto* current = context(value);
    if (!current || !current->bridge) return true;
    if (current->dynamic_sentence_hooks) {
        current->dynamic_sentence_hooks_prepared = current->dynamic_sentence_hooks->prepare(
            *current->bridge, current->gate);
    }
    if (current->story_branch_hooks) {
        current->story_branch_hooks_prepared = current->story_branch_hooks->prepare(
            *current->bridge, current->gate);
    }
    if (current->dynamic_sentence_hooks && !current->dynamic_sentence_hooks_prepared) {
        current->logger.write(sfh::LogSeverity::warning,
                              "dynamic sentence hook unavailable; continuing with original sentences");
    }
    return true;
}

bool production_stage_punctuation(void* value) noexcept {
    auto* current = context(value);
    if (!current || !current->punctuation_hooks || !current->punctuation_hooks_prepared ||
        !current->transaction) {
        return true;
    }
    if (!current->punctuation_hooks->stage(*current->transaction)) {
        current->punctuation_hooks_prepared = false;
    }
    return true;
}

bool production_stage_dynamic_sentence(void* value) noexcept {
    auto* current = context(value);
    if (!current || !current->transaction) return true;
    if (current->dynamic_sentence_hooks && current->dynamic_sentence_hooks_prepared &&
        !current->dynamic_sentence_hooks->stage(*current->transaction)) {
        current->dynamic_sentence_hooks_prepared = false;
        current->logger.write(sfh::LogSeverity::warning,
                              "dynamic sentence hook staging failed; continuing with fonts");
    }
    if (current->story_branch_hooks && current->story_branch_hooks_prepared &&
        !current->story_branch_hooks->stage(*current->transaction)) {
        current->story_branch_hooks_prepared = false;
        current->logger.write(sfh::LogSeverity::warning,
                              "story branch hook staging failed; continuing with concat layouts");
    }
    return true;
}

void production_commit(void* value) noexcept {
    auto* current = context(value);
    if (current && current->transaction) current->transaction->commit();
}

std::shared_ptr<void> prepare_atlas_data(void* value,
                                      const std::vector<std::byte>& bytes) noexcept {
    auto& api = context(value)->api;
    try {
        const sfh::ObjcObjects objects(api);
        const auto cls = api.objc_getClass("NSData");
        const auto selector = api.sel_registerName("initWithBytes:length:");
        const auto method = cls ? api.class_getInstanceMethod(cls, selector) : nullptr;
        if (!method || !sfh::encoding_equals(api.method_getTypeEncoding(method),
                                             "@16@0:4r^v8I12")) return {};
        const auto allocated = objects.alloc(cls);
        if (!allocated) return {};
        const auto imp = api.objc_msg_lookup(allocated, selector);
        if (!imp) {
            objects.release(allocated);
            return {};
        }
        using InitData = sfh::ObjcId (*)(sfh::ObjcId, sfh::Selector, const void*, uint32_t);
        const auto data = std::bit_cast<InitData>(imp)(allocated, selector, bytes.data(),
                                                       static_cast<uint32_t>(bytes.size()));
        if (!data) return {};
        return std::shared_ptr<void>(data, [&api](sfh::ObjcId item) {
            sfh::ObjcObjects(api).release(item);
        });
    } catch (...) {
        return {};
    }
}

void production_enable(void* value) noexcept {
    auto* current = context(value);
    if (!current) return;

    // Synchronize poller start with production_cancel().  The worker may be
    // finishing its final enable callback while shutdown is already waiting
    // to cancel it; keeping the shared lock across start prevents stop() from
    // racing the poller's non-atomic handle state.
    AcquireSRWLockShared(&lifecycle_lock);
    if (!bootstrap_cancelled.load(std::memory_order_acquire)) {
        current->gate.enable();
        if (current->has_static_fonts) current->store->start_atlas_prewarm(current, &prepare_atlas_data);
        if (current->locale_state && current->config && current->config->locale() &&
            !current->locale_poller.start(
                *current->locale_state, GetCurrentProcessId())) {
            current->logger.write(sfh::LogSeverity::warning,
                                  "locale switching poller failed; locale remains static");
        }
    }
    ReleaseSRWLockShared(&lifecycle_lock);
}

void production_report_terminal(void* value, sfh::BootstrapState state,
                                const char* stage) noexcept {
    auto* current = context(value);
    if (!current) return;
    if (state == sfh::BootstrapState::active) {
        current->logger.write(sfh::LogSeverity::info, "bootstrap outcome=active");
    } else if (stage) {
        current->logger.write(sfh::LogSeverity::error,
                              "bootstrap stage=%s outcome=failure", stage);
    }
}

bool production_cancelled(void*) noexcept {
    return bootstrap_cancelled.load(std::memory_order_acquire);
}

void production_cancel(void*) noexcept {
    auto* current = production_context.load(std::memory_order_acquire);
    AcquireSRWLockExclusive(&lifecycle_lock);
    bootstrap_cancelled.store(true, std::memory_order_release);
    bootstrap_state_value.store(sfh::BootstrapState::stopping, std::memory_order_release);
    ReleaseSRWLockExclusive(&lifecycle_lock);
    // Set cancellation before stopping the poller.  Otherwise a concurrent
    // final enable can start it after stop() returns and leave a live thread
    // behind during shutdown.
    if (current) current->locale_poller.stop();
}

bool production_join(void*, DWORD timeout_ms) noexcept {
    AcquireSRWLockShared(&lifecycle_lock);
    const HANDLE handle = worker_handle;
    ReleaseSRWLockShared(&lifecycle_lock);
    if (!handle) return true;
    if (WaitForSingleObject(handle, timeout_ms) != WAIT_OBJECT_0) return false;
    if (auto* current = production_context.load(std::memory_order_acquire); current && current->store) {
        current->store->stop_atlas_prewarm();
    }

    AcquireSRWLockExclusive(&lifecycle_lock);
    if (worker_handle == handle) {
        CloseHandle(worker_handle);
        worker_handle = nullptr;
    }
    ReleaseSRWLockExclusive(&lifecycle_lock);
    return true;
}

void* production_refresh_context() noexcept {
    return production_context.load(std::memory_order_acquire);
}

void production_disable(void* value) noexcept {
    auto* current = context(value);
    if (current) current->gate.disable();
}

bool production_rollback(void* value) noexcept {
    auto* current = context(value);
    if (!current) return true;
    const bool primary_rolled_back = !current->transaction || current->transaction->rollback();
    const bool pak_rolled_back = !current->pak_routes || current->pak_routes->rollback();
    return primary_rolled_back && pak_rolled_back;
}

bool production_wait_idle(void* value, DWORD timeout_ms, bool rollback_succeeded) noexcept {
    auto* current = context(value);
    if (!current) return true;
    if (!current->gate.wait_idle(timeout_ms)) return false;
    if (!rollback_succeeded) return true;
    if (current->story_branch_hooks) current->story_branch_hooks->retire_after_rollback();
    if (current->dynamic_sentence_hooks) {
        current->dynamic_sentence_hooks->retire_after_rollback();
    }
    if (current->punctuation_hooks) current->punctuation_hooks->retire_after_rollback();
    if (current->pak_routes) current->pak_routes->retire_after_rollback();
    if (current->resource_hooks) current->resource_hooks->retire_after_rollback();
    if (current->spirit_hooks) current->spirit_hooks->retire_after_rollback();
    if (current->ui_text_hooks) current->ui_text_hooks->retire_after_rollback();
    if (current->font_hooks) current->font_hooks->retire_after_rollback();
    return !current->font_hooks || current->font_hooks->release_cached_proxies_after_idle();
}

sfh::detail::BootstrapActions production_actions(ProductionContext* current) noexcept {
    return {current, &production_load_config, &production_load_masters, &production_wait_runtime,
            &production_pin_module, &production_register_proxy, &production_prepare_font,
             &production_prepare_spirit, &production_prepare_resource, &production_stage_font,
             &production_stage_spirit, &production_stage_resource,
             &production_commit, &production_enable, &production_cancelled, &production_cancel,
             &production_join, &production_refresh_context, &production_disable, &production_rollback,
             &production_wait_idle, &production_report_terminal,
             &production_prepare_pak, &production_stage_pak,
             &production_prepare_punctuation, &production_stage_punctuation,
             &production_prepare_dynamic_sentence, &production_stage_dynamic_sentence,
             &production_prepare_ui_text, &production_stage_ui_text};
}

DWORD WINAPI bootstrap_worker(void*) noexcept {
    auto* current = new (std::nothrow) ProductionContext;
    production_context.store(current, std::memory_order_release);

    const auto result = sfh::detail::run_bootstrap(production_actions(current));
    AcquireSRWLockExclusive(&lifecycle_lock);
    if (bootstrap_state_value.load(std::memory_order_acquire) != sfh::BootstrapState::stopping) {
        bootstrap_state_value.store(result, std::memory_order_release);
    }
    ReleaseSRWLockExclusive(&lifecycle_lock);
    return 0;
}
}

namespace sfh {
bool start_bootstrap() noexcept {
    AcquireSRWLockExclusive(&lifecycle_lock);
    if (bootstrap_state_value.load(std::memory_order_acquire) != BootstrapState::idle) {
        ReleaseSRWLockExclusive(&lifecycle_lock);
        return false;
    }
    bootstrap_cancelled.store(false, std::memory_order_release);
    bootstrap_state_value.store(BootstrapState::starting, std::memory_order_release);
    worker_handle = CreateThread(nullptr, 0, &bootstrap_worker, nullptr, 0, nullptr);
    if (!worker_handle) {
        bootstrap_state_value.store(BootstrapState::disabled, std::memory_order_release);
        ReleaseSRWLockExclusive(&lifecycle_lock);
        return false;
    }
    ReleaseSRWLockExclusive(&lifecycle_lock);
    return true;
}

BootstrapState bootstrap_state() noexcept {
    return bootstrap_state_value.load(std::memory_order_acquire);
}

bool shutdown_for_test(DWORD timeout_ms) noexcept {
    AcquireSRWLockExclusive(&shutdown_lock);
    auto* current = production_context.load(std::memory_order_acquire);
    const bool stopped = detail::stop_bootstrap(production_actions(current), timeout_ms);
    if (stopped) {
        current = production_context.load(std::memory_order_acquire);
        if (current) current->logger.close();
        bootstrap_state_value.store(BootstrapState::stopped, std::memory_order_release);
    }
    ReleaseSRWLockExclusive(&shutdown_lock);
    return stopped;
}

extern "C" BOOL WINAPI SorceryFontHook_ShutdownForTest() noexcept {
    return shutdown_for_test(5000) ? TRUE : FALSE;
}
}

#include "sfh/bootstrap.h"

#include "resource_hook.h"
#include "pak_route_hook.h"
#include "story_refresh_hook.h"
#include "spirit_hook.h"
#include "sfh/combat_hook.h"
#include "sfh/config.h"
#include "sfh/dpi_window_hook.h"
#include "sfh/dynamic_font_atlas.h"
#include "sfh/external_resource_store.h"
#include "sfh/font_hooks.h"
#include "sfh/font_proxy.h"
#include "sfh/hook_control.h"
#include "sfh/locale_pak.h"
#include "sfh/log.h"
#include "sfh/punctuation_hook.h"
#include "sfh/runtime_bridge.h"
#include "sfh/ui_text_hook.h"
#include "sfh/utf8.h"

#include <Windows.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <charconv>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <limits>
#include <memory>
#include <new>
#include <optional>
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

std::unique_ptr<LocaleState> make_overlay_locale_state(
    const Config& config, bool packed_locale, Logger* logger) {
    if (!config.locale() && !packed_locale) return {};
    return std::make_unique<LocaleState>(config.locale().value_or(LocaleConfig{}), logger);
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

struct FontProfile {
    std::optional<VectorFontBinding> source;
    DynamicFontCalibration calibration;
    bool bold{};
    bool italic{};
};

struct FontProfiles {
    std::array<FontProfile, vector_font_profiles.size()> profiles;
    std::vector<VectorFontBinding> fallbacks;
};

static bool parse_decimal(std::string_view text, float& value) {
    const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
    return parsed.ec == std::errc{} && parsed.ptr == text.data() + text.size() && std::isfinite(value);
}

static std::optional<FontProfiles> parse_font_profiles_tsv(std::istream& input) {
    FontProfiles result;
    std::string row;
    while (std::getline(input, row)) {
        if (row.ends_with('\r')) row.pop_back();
        if (row.empty()) continue;
        std::array<std::string_view, 6> fields;
        std::size_t count = 0;
        std::string_view rest = row;
        for (;;) {
            if (count == fields.size()) return {};
            const auto tab = rest.find('\t');
            fields[count++] = rest.substr(0, tab);
            if (tab == rest.npos) break;
            rest.remove_prefix(tab + 1);
        }
        const bool fallback = fields[0] == "fallback";
        if (count != (fallback ? 2u : fields.size()) || !valid_utf8(fields[1])) return {};
        auto source = parse_vector_font_binding(fields[1]);
        if (!source) return {};
        if (fallback) {
            result.fallbacks.push_back(std::move(*source));
            continue;
        }
        const auto index = vector_font_profile_index(fields[0]);
        if (index == result.profiles.size()) return {};
        auto& profile = result.profiles[index];
        if (profile.source || (fields[2] != "0" && fields[2] != "1") ||
            (fields[3] != "0" && fields[3] != "1") ||
            !parse_decimal(fields[4], profile.calibration.pixel_size) || profile.calibration.pixel_size <= 0 ||
            !parse_decimal(fields[5], profile.calibration.baseline_shift_px)) return {};
        profile.source = std::move(source);
        profile.bold = fields[2] == "1";
        profile.italic = fields[3] == "1";
    }
    if (!input.eof()) return {};
    return result;
}

static std::optional<DynamicFontAtlasOptions> vector_profile_options(
    const FontProfiles& manifest, std::size_t index, const VectorFontBinding* custom,
    const std::filesystem::path& vector_root, const std::filesystem::path& game_root) {
    const auto& profile = manifest.profiles[index];
    if (!profile.source) return {};
    DynamicFontAtlasOptions options;
    options.bold = profile.bold;
    options.italic = profile.italic;
    options.primary = vector_face(*profile.source, vector_root);
    if (custom) {
        options.official_fallback = std::move(options.primary);
        options.primary = vector_face(*custom, game_root);
    } else {
        options.calibration = profile.calibration;
    }
    options.additional_fallbacks.reserve(manifest.fallbacks.size());
    for (const auto& fallback : manifest.fallbacks)
        options.additional_fallbacks.push_back(vector_face(fallback, vector_root));
    return options;
}

std::unique_ptr<PakRouteObserver> make_pak_routes(
    const RuntimeApi& api, const ExternalResourceStore& store,
    const LocaleState* locale_state, Logger* logger, std::shared_ptr<const LocalePak> pak) {
    if (!locale_state) return {};
    return std::make_unique<PakRouteObserver>(
        api, make_pak_locale_loader(store), locale_state, logger, std::move(pak));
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
        actions.prepare_ui_text,
    };
    const std::array optional_stage_stages{
        actions.stage_spirit, actions.stage_pak, actions.stage_punctuation,
        actions.stage_ui_text,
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
struct ProductionContext {
    sfh::Logger logger;
    std::optional<sfh::Config> config;
    std::unique_ptr<sfh::LocaleState> locale_state;
    sfh::LocaleTogglePoller locale_poller;
    std::unique_ptr<sfh::ExternalResourceStore> store;
    std::shared_ptr<const sfh::LocalePak> locale_pak;
    sfh::RuntimeApi api;
    std::unique_ptr<sfh::RuntimeBridge> bridge;
    std::unique_ptr<sfh::ProxyRegistry> registry;
    sfh::ObjcClass proxy_class{};
    sfh::HookGate gate;
    sfh::SharedDeallocHub labels;
    std::unique_ptr<sfh::DpiWindowHookState> window_hooks;
    std::unique_ptr<sfh::FontHookState> font_hooks;
    std::unique_ptr<sfh::SpiritHookState> spirit_hooks;
    std::unique_ptr<sfh::UiTextHookState> ui_text_hooks;
    std::unique_ptr<sfh::ResourceHookState> resource_hooks;
    std::unique_ptr<sfh::PakRouteObserver> pak_routes;
    std::unique_ptr<sfh::StoryRefreshHook> story_hooks;
    std::unique_ptr<sfh::CombatHookState> combat_hooks;
    std::unique_ptr<sfh::PunctuationHookState> punctuation_hooks;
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
            current->logger.write(sfh::LogSeverity::warning, "SorceryFontHook.ini missing error=%lu", ERROR_FILE_NOT_FOUND);
            return sfh::detail::BootstrapConfig::delegate;
        }
        if (loaded.status != sfh::ConfigLoadStatus::loaded || !loaded.config) {
            current->logger.write(sfh::LogSeverity::error, "SorceryFontHook.ini invalid error=%lu", ERROR_INVALID_DATA);
            return sfh::detail::BootstrapConfig::invalid;
        }
        current->config = std::move(loaded.config);
        current->logger.set_min_level(current->config->log_level());
        if (current->config->mappings().empty()) {
            current->logger.write(sfh::LogSeverity::info, "configuration empty; delegating");
            return sfh::detail::BootstrapConfig::delegate;
        }
        current->locale_pak = sfh::open_locale_pak(directory / L"localization" / L"locale.sfhpak");
        if (current->locale_pak) current->config->use_packed_locale();
        else {
            const auto pak = directory / L"localization" / L"locale.sfhpak";
            const DWORD error = GetFileAttributesW(pak.c_str()) == INVALID_FILE_ATTRIBUTES
                ? GetLastError() : ERROR_INVALID_DATA;
            current->logger.write(sfh::LogSeverity::warning, "open %ls failed error=%lu", pak.c_str(), error);
        }
        current->store = std::make_unique<sfh::ExternalResourceStore>(*current->config);
        current->locale_state = sfh::detail::make_overlay_locale_state(
            *current->config, current->locale_pak != nullptr, &current->logger);
        return sfh::detail::BootstrapConfig::ready;
    } catch (...) {
        return sfh::detail::BootstrapConfig::invalid;
    }
}

bool bind_font_profiles(ProductionContext& current) {
    const auto hook = dll_path();
    const auto game = game_directory();
    if (!hook || !game) return false;
    const auto vector_root = hook->parent_path() / L"mods/fonts/vector";
    const auto path = vector_root / L"font-profiles.tsv";
    std::ifstream table(path, std::ios::binary);
    if (!table) {
        current.logger.write(sfh::LogSeverity::error, "open %ls failed errno=%d", path.c_str(), errno);
        return false;
    }
    const auto profiles = sfh::detail::parse_font_profiles_tsv(table);
    if (!profiles) {
        current.logger.write(sfh::LogSeverity::error, "invalid font-profiles.tsv error=%lu", ERROR_INVALID_DATA);
        return false;
    }
    for (const auto& mapping : current.config->mappings()) {
        const auto index = sfh::vector_font_profile_index(mapping.original_name);
        if (index == profiles->profiles.size()) return false;
        auto options = sfh::detail::vector_profile_options(*profiles, index,
            current.config->vector_font_binding_for(mapping.original_name), vector_root, *game);
        if (options) options->subpixel = current.config->font_subpixel();
        if (!options || !current.font_hooks->bind_lazy_dynamic_atlas(mapping.original_name, std::move(*options), *game)) {
            current.logger.write(sfh::LogSeverity::error, "font-profiles.tsv invalid profile=%s error=%lu",
                                 mapping.original_name.c_str(), ERROR_INVALID_DATA);
            return false;
        }
    }
    return true;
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
                "objc2.dll readiness timeout error=%lu module=%d api_resolved=%d UIFont=%d "
                "AP_Font_Data=%d AP_Font_Run=%d AP_Bundle=%d",
                runtime_module ? ERROR_TIMEOUT : ERROR_MOD_NOT_FOUND,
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

        const auto* locale = current->locale_state.get();
        current->window_hooks = std::make_unique<sfh::DpiWindowHookState>(
            current->api, *current->config, locale);
        current->font_hooks = std::make_unique<sfh::FontHookState>(
            current->api, current->labels, *current->window_hooks, *current->config,
            *current->registry, current->proxy_class, &current->logger, locale);
        if (current->config->ui_textures_root()) {
            current->resource_hooks = std::make_unique<sfh::ResourceHookState>(
                current->api, sfh::make_ui_texture_loader(*current->store), locale);
        }
        current->pak_routes = sfh::detail::make_pak_routes(
            current->api, *current->store, locale, &current->logger, current->locale_pak);
        if (current->pak_routes) {
            current->story_hooks = std::make_unique<sfh::StoryRefreshHook>(*current->pak_routes);
        }
        const bool cleanup = current->config->combat_zh_punctuation_cleanup_enabled();
        const auto& rules = current->config->developer_punctuation_rules();
        const auto pronouns = sfh::read_locale_pak_metadata(current->locale_pak, "combat-pronouns.tsv");
        std::string_view tsv = rules.combat_pronouns_tsv;
        if (!pronouns.bytes.empty()) {
            tsv = {reinterpret_cast<const char*>(pronouns.bytes.data()), pronouns.bytes.size()};
        }
        const auto create_text_hooks = [&](auto language) {
            current->punctuation_hooks = std::make_unique<sfh::PunctuationHookState>(
                current->api, cleanup, language, &current->logger, rules);
            current->combat_hooks = std::make_unique<sfh::CombatHookState>(
                current->api, language, &current->logger, tsv);
        };
        if (locale) create_text_hooks(locale);
        else create_text_hooks(true);
        if (!current->config->spirit_names().empty()) {
            current->spirit_hooks = std::make_unique<sfh::SpiritHookState>(
                current->api, *current->config, locale, &current->logger, current->locale_pak);
        }
        current->transaction = std::make_unique<sfh::HookTransaction>(current->api);
        return bind_font_profiles(*current);
    } catch (...) {
        return false;
    }
}

bool production_prepare_font(void* value) noexcept {
    auto& current = *context(value);
    return current.window_hooks->prepare(*current.bridge, current.gate) &&
        current.font_hooks->prepare(*current.bridge, current.gate);
}

bool production_prepare_resource(void* value) noexcept {
    auto& current = *context(value);
    return !current.resource_hooks || current.resource_hooks->prepare(*current.bridge, current.gate);
}

bool production_prepare_spirit(void* value) noexcept {
    auto& current = *context(value);
    if (current.spirit_hooks && !current.spirit_hooks->prepare(*current.bridge, current.gate)) {
        current.spirit_hooks.reset();
        current.logger.write(sfh::LogSeverity::warning,
                             "spirit name hook unavailable; continuing without spirit names");
    }
    return true;
}

bool production_prepare_pak(void* value) noexcept {
    auto& current = *context(value);
    if (!current.pak_routes) return true;
    if (!current.pak_routes->prepare(*current.bridge, current.gate)) {
        current.story_hooks.reset();
        current.pak_routes.reset();
    } else if (!current.story_hooks->prepare()) {
        current.story_hooks.reset();
    }
    return true;
}

bool production_prepare_punctuation(void* value) noexcept {
    auto& current = *context(value);
    if (!current.punctuation_hooks->prepare(*current.bridge, current.gate)) current.punctuation_hooks.reset();
    if (!current.combat_hooks->prepare(*current.bridge, current.gate)) current.combat_hooks.reset();
    return true;
}

bool production_prepare_ui_text(void* value) noexcept {
    auto& current = *context(value);
    if (!current.config->ui_text_localization_enabled()) return true;
    try {
        const auto path = dll_path();
        if (!path) return true;
        auto hook = std::make_unique<sfh::UiTextHookState>(
            current.api, current.labels, path->parent_path(), current.config->ui_text_capture_enabled(),
            current.locale_state.get(), current.locale_pak);
        if (hook->prepare(*current.bridge, current.gate)) current.ui_text_hooks = std::move(hook);
    } catch (...) {
        current.logger.write(sfh::LogSeverity::warning, "UI text hook unavailable");
    }
    return true;
}

bool production_stage_font(void* value) noexcept {
    auto& current = *context(value);
    return current.window_hooks->stage(*current.transaction) && current.font_hooks->stage(*current.transaction);
}

bool production_stage_resource(void* value) noexcept {
    auto& current = *context(value);
    return !current.resource_hooks || current.resource_hooks->stage(*current.transaction);
}

bool stage_optional(ProductionContext& current, const auto& hook) noexcept {
    if (!hook) return true;
    auto& transaction = *current.transaction;
    const auto checkpoint = transaction.checkpoint();
    if (hook->stage(transaction)) return true;
    if (transaction.rollback_to(checkpoint)) {
        hook->retire_after_rollback();
    } else {
        bootstrap_cancelled.store(true, std::memory_order_release);
    }
    return false;
}

bool production_stage_spirit(void* value) noexcept {
    auto& current = *context(value);
    if (!stage_optional(current, current.spirit_hooks)) {
        current.logger.write(sfh::LogSeverity::warning,
                             "spirit name hook staging failed; continuing without spirit names");
    }
    return true;
}

bool production_stage_pak(void* value) noexcept {
    auto& current = *context(value);
    if (stage_optional(current, current.pak_routes)) {
        stage_optional(current, current.story_hooks);
    } else {
        if (current.story_hooks) current.story_hooks->retire_after_rollback();
        current.logger.write(sfh::LogSeverity::warning, "pak route staging failed");
    }
    return true;
}

bool production_stage_ui_text(void* value) noexcept {
    auto& current = *context(value);
    if (!stage_optional(current, current.ui_text_hooks)) {
        current.logger.write(sfh::LogSeverity::warning, "UI text hook staging failed");
    }
    return true;
}

bool production_stage_punctuation(void* value) noexcept {
    auto& current = *context(value);
    stage_optional(current, current.punctuation_hooks);
    if (!bootstrap_cancelled.load(std::memory_order_acquire)) stage_optional(current, current.combat_hooks);
    return true;
}

void production_commit(void* value) noexcept {
    auto* current = context(value);
    if (current && current->transaction) current->transaction->commit();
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
        if (current->locale_state && current->locale_state->toggle_enabled() && current->config &&
            (current->config->locale_root() || current->locale_pak) &&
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
    return !current->transaction || current->transaction->rollback();
}

bool production_wait_idle(void* value, DWORD timeout_ms, bool rollback_succeeded) noexcept {
    auto* current = context(value);
    if (!current) return true;
    if (!current->gate.wait_idle(timeout_ms)) return false;
    if (!rollback_succeeded) return true;
    if (current->ui_text_hooks) current->ui_text_hooks->retire_after_rollback();
    if (current->combat_hooks) current->combat_hooks->retire_after_rollback();
    if (current->punctuation_hooks) current->punctuation_hooks->retire_after_rollback();
    if (current->story_hooks) current->story_hooks->retire_after_rollback();
    if (current->pak_routes) current->pak_routes->retire_after_rollback();
    if (current->spirit_hooks) current->spirit_hooks->retire_after_rollback();
    if (current->resource_hooks) current->resource_hooks->retire_after_rollback();
    if (current->font_hooks) current->font_hooks->retire_after_rollback();
    if (current->window_hooks) current->window_hooks->retire_after_rollback();
    return !current->font_hooks || current->font_hooks->release_cached_proxies_after_idle();
}

sfh::detail::BootstrapActions production_actions(ProductionContext* current) noexcept {
    return {current, &production_load_config, &production_wait_runtime,
            &production_pin_module, &production_register_proxy, &production_prepare_font,
             &production_prepare_spirit, &production_prepare_resource, &production_stage_font,
             &production_stage_spirit, &production_stage_resource,
             &production_commit, &production_enable, &production_cancelled, &production_cancel,
             &production_join, &production_refresh_context, &production_disable, &production_rollback,
             &production_wait_idle, &production_report_terminal,
             &production_prepare_pak, &production_stage_pak,
             &production_prepare_punctuation, &production_stage_punctuation,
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

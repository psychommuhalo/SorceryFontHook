#include "sfh/bootstrap.h"
#include "sfh/dynamic_font_atlas.h"
#include "sfh/native_json.h"
#include "sfh/install_state_reader.h"
#include "sfh/runtime_layouts.h"
#include "../src/pak_route_hook.h"
#include "../src/resource_hook.h"
#include "test_framework.h"
#include <Windows.h>
#include <array>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

namespace sfh::detail {
std::optional<DynamicFontAtlasOptions> vector_profile_options(
    const native_json::JsonValue&, std::string_view, const VectorFontBinding*,
    const std::filesystem::path&, const std::filesystem::path&);
std::unique_ptr<PakRouteObserver> make_pak_routes(
    const RuntimeApi& api, const ExternalResourceStore& store,
    const LocaleState* locale_state, Logger* logger);
AtlasLoader make_original_font_atlas_loader() noexcept;
}

SFH_TEST(bootstrap_font_resources_delegate_to_original_bundle) {
    const auto loader = sfh::detail::make_original_font_atlas_loader();
    SFH_REQUIRE(loader.load_atlas);
    for (const auto name : {"Baskerville", "zh_Baskerville", "fonts/Baskerville.font",
                            "fonts/zh_Baskerville.ktx"}) {
        for (const auto type : {"font", "ktx", "png", ""}) {
            const auto loaded = loader.load_atlas(loader.context, name, type);
            SFH_REQUIRE(!loaded.bytes && !loaded.prepared_data);
        }
    }
}

SFH_TEST(bootstrap_vector_default_calibration_and_custom_face_fallback) {
    std::wstring error;
    const auto manifest = sfh::native_json::parse_json(R"({"profiles":{"Baskerville-Bold":
        {"source":"body.ttf","bold":true,"pixel_size":86,"baseline_shift_px":-7.46}},
        "fallbacks":["fallback-ofl.otf","symbols.ttf"]})", error);
    SFH_REQUIRE(manifest);
    const std::filesystem::path fonts = L"D:/game/SorceryFontHook/mods/fonts/vector";
    const std::filesystem::path game = L"D:/game";
    const auto options = [&](const sfh::VectorFontBinding* custom) {
        return sfh::detail::vector_profile_options(*manifest, "Baskerville-Bold", custom, fonts, game);
    };
    const auto defaults = options(nullptr);
    SFH_REQUIRE(defaults && defaults->bold && !defaults->italic);
    SFH_REQUIRE(defaults->primary.file == fonts / L"body.ttf");
    SFH_REQUIRE(defaults->calibration && defaults->calibration->pixel_size == 86.0f);
    SFH_REQUIRE(defaults->additional_fallbacks.size() == 2);
    const auto local = sfh::parse_vector_font_binding("file:custom/book.ttc#2");
    SFH_REQUIRE(local);
    const auto customized = options(&*local);
    SFH_REQUIRE(customized && !customized->calibration);
    SFH_REQUIRE(customized->primary.file == game / L"custom/book.ttc" && customized->primary.face_index == 2);
    SFH_REQUIRE(customized->official_fallback.file == defaults->primary.file);
    const auto system = sfh::parse_vector_font_binding("system:Microsoft YaHei");
    SFH_REQUIRE(system && options(&*system)->primary.family == L"Microsoft YaHei");
}

namespace {
enum class Event : std::uint8_t {
    config,
    masters,
    runtime,
    pin,
    proxy,
    prepare_font,
    prepare_spirit,
    prepare_resource,
    stage_font,
    stage_spirit,
    stage_resource,
    commit,
    enable,
    cancel,
    join,
    disable,
    rollback,
    wait_idle,
    prepare_pak,
    stage_pak,
    prepare_punctuation,
    stage_punctuation,
    prepare_dynamic_sentence,
    stage_dynamic_sentence,
    prepare_dynamic_concat,
    prepare_dynamic_story,
    stage_dynamic_concat,
    stage_dynamic_story,
    retire_dynamic_story,
    retire_dynamic_concat,
    retire_punctuation,
};

struct FakeBootstrap {
    std::vector<Event> events;
    std::vector<std::string> terminal_reports;
    sfh::detail::BootstrapConfig config_result{sfh::detail::BootstrapConfig::ready};
    int failed_stage{-1};
    int current_stage{};
    int rollback_failures{};
    int drain_calls{};
    int cancel_after_stage{-1};
    bool is_cancelled{};
    bool cancel_on_enable{};
    bool enabled{};
    bool punctuation_stage_succeeded{true};
    bool dynamic_concat_stage_succeeded{true};
    bool dynamic_story_stage_succeeded{true};
    bool punctuation_prepared{};
    bool dynamic_concat_prepared{};
    bool dynamic_story_prepared{};
    bool cancel_on_punctuation_stage{};
    bool cancel_on_dynamic_stage{};
    int transaction_initializations{};
    int append_owner_registrations{};

    bool stage(Event event) {
        events.push_back(event);
        const bool succeeded = current_stage++ != failed_stage;
        if (current_stage == cancel_after_stage) is_cancelled = true;
        return succeeded;
    }
};

FakeBootstrap& fake(void* context) {
    return *static_cast<FakeBootstrap*>(context);
}

void report_terminal(void* context, sfh::BootstrapState state, const char* stage) noexcept {
    auto& reports = fake(context).terminal_reports;
    if (state == sfh::BootstrapState::active) {
        reports.emplace_back("active");
    } else {
        reports.emplace_back(stage ? stage : "missing-stage");
    }
}

sfh::detail::BootstrapConfig load_config(void* context) noexcept {
    auto& value = fake(context);
    value.events.push_back(Event::config);
    if (value.current_stage++ == value.failed_stage) return sfh::detail::BootstrapConfig::invalid;
    return value.config_result;
}

#define SFH_STAGE_ACTION(name, event) \
    bool name(void* context) noexcept { return fake(context).stage(Event::event); }

SFH_STAGE_ACTION(load_masters, masters)
SFH_STAGE_ACTION(wait_runtime, runtime)
SFH_STAGE_ACTION(pin_module, pin)
SFH_STAGE_ACTION(register_proxy, proxy)
SFH_STAGE_ACTION(prepare_font, prepare_font)
SFH_STAGE_ACTION(prepare_spirit, prepare_spirit)
SFH_STAGE_ACTION(prepare_resource, prepare_resource)
SFH_STAGE_ACTION(stage_font, stage_font)
SFH_STAGE_ACTION(stage_spirit, stage_spirit)
SFH_STAGE_ACTION(stage_resource, stage_resource)
SFH_STAGE_ACTION(prepare_pak, prepare_pak)
SFH_STAGE_ACTION(stage_pak, stage_pak)

#undef SFH_STAGE_ACTION

bool failing_prepare_pak(void* context) noexcept {
    fake(context).events.push_back(Event::prepare_pak);
    return false;
}

bool failing_stage_pak(void* context) noexcept {
    fake(context).events.push_back(Event::stage_pak);
    return false;
}

bool failing_prepare_punctuation(void* context) noexcept {
    fake(context).events.push_back(Event::prepare_punctuation);
    return false;
}

bool failing_stage_punctuation(void* context) noexcept {
    fake(context).events.push_back(Event::stage_punctuation);
    return false;
}

bool failing_prepare_dynamic_sentence(void* context) noexcept {
    fake(context).events.push_back(Event::prepare_dynamic_sentence);
    return false;
}

bool failing_stage_dynamic_sentence(void* context) noexcept {
    fake(context).events.push_back(Event::stage_dynamic_sentence);
    return false;
}

void commit(void* context) noexcept { fake(context).events.push_back(Event::commit); }
void enable(void* context) noexcept {
    auto& value = fake(context);
    value.events.push_back(Event::enable);
    if (value.cancel_on_enable) {
        value.is_cancelled = true;
        return;
    }
    value.enabled = true;
}
bool cancelled(void* context) noexcept { return fake(context).is_cancelled; }
void cancel(void* context) noexcept { fake(context).events.push_back(Event::cancel); }
bool join(void* context, DWORD) noexcept {
    fake(context).events.push_back(Event::join);
    return true;
}
void disable(void* context) noexcept { fake(context).events.push_back(Event::disable); }
bool rollback(void* context) noexcept {
    auto& value = fake(context);
    value.events.push_back(Event::rollback);
    if (value.rollback_failures == 0) return true;
    --value.rollback_failures;
    return false;
}
bool wait_idle(void* context, DWORD, bool rollback_succeeded) noexcept {
    auto& value = fake(context);
    value.events.push_back(Event::wait_idle);
    if (rollback_succeeded) ++value.drain_calls;
    return true;
}

bool matrix_register_proxy(void* context) noexcept {
    auto& value = fake(context);
    ++value.transaction_initializations;
    return value.stage(Event::proxy);
}

bool matrix_prepare_punctuation(void* context) noexcept {
    auto& value = fake(context);
    value.events.push_back(Event::prepare_punctuation);
    value.punctuation_prepared = true;
    return true;
}

bool matrix_prepare_dynamic_sentence(void* context) noexcept {
    auto& value = fake(context);
    value.events.push_back(Event::prepare_dynamic_sentence);
    value.events.push_back(Event::prepare_dynamic_concat);
    value.dynamic_concat_prepared = true;
    value.events.push_back(Event::prepare_dynamic_story);
    value.dynamic_story_prepared = true;
    // StoryBranchHookState is the sole appendString: owner for both features.
    ++value.append_owner_registrations;
    return true;
}

bool matrix_stage_punctuation(void* context) noexcept {
    auto& value = fake(context);
    value.events.push_back(Event::stage_punctuation);
    if (value.punctuation_prepared && !value.punctuation_stage_succeeded) {
        value.punctuation_prepared = false;
    }
    if (value.cancel_on_punctuation_stage) value.is_cancelled = true;
    return true;
}

bool matrix_stage_dynamic_sentence(void* context) noexcept {
    auto& value = fake(context);
    value.events.push_back(Event::stage_dynamic_sentence);
    value.events.push_back(Event::stage_dynamic_concat);
    if (value.dynamic_concat_prepared && !value.dynamic_concat_stage_succeeded) {
        value.dynamic_concat_prepared = false;
    }
    value.events.push_back(Event::stage_dynamic_story);
    if (value.dynamic_story_prepared && !value.dynamic_story_stage_succeeded) {
        value.dynamic_story_prepared = false;
    }
    if (value.cancel_on_dynamic_stage) value.is_cancelled = true;
    return true;
}

bool matrix_wait_idle(void* context, DWORD timeout_ms, bool rollback_succeeded) noexcept {
    auto& value = fake(context);
    if (!wait_idle(context, timeout_ms, rollback_succeeded)) return false;
    if (rollback_succeeded) {
        // This mirrors production_wait_idle: the append owner is retired before
        // the concat hook, then the punctuation owner.
        value.events.push_back(Event::retire_dynamic_story);
        value.events.push_back(Event::retire_dynamic_concat);
        value.events.push_back(Event::retire_punctuation);
    }
    return true;
}

sfh::detail::BootstrapActions actions_for(FakeBootstrap& value) {
    sfh::detail::BootstrapActions actions{
            &value, &load_config, &load_masters, &wait_runtime, &pin_module, &register_proxy,
            &prepare_font, &prepare_spirit, &prepare_resource,
            &stage_font, &stage_spirit, &stage_resource, &commit, &enable,
            &cancelled, &cancel, &join, nullptr, &disable, &rollback, &wait_idle};
    actions.report_terminal = &report_terminal;
    return actions;
}

bool events_equal(const std::vector<Event>& actual, std::initializer_list<Event> expected) {
    return actual == std::vector<Event>{expected};
}

struct PublicationRace {
    std::vector<Event> events;
    void* published{};
    bool cleanup_context_correct{true};
};

class GenerationTempDirectory {
public:
    GenerationTempDirectory() {
        std::array<wchar_t, MAX_PATH> directory{};
        std::array<wchar_t, MAX_PATH> name{};
        SFH_REQUIRE(GetTempPathW(static_cast<DWORD>(directory.size()), directory.data()) != 0);
        SFH_REQUIRE(GetTempFileNameW(directory.data(), L"sbg", 0, name.data()) != 0);
        std::error_code error;
        SFH_REQUIRE(std::filesystem::remove(name.data(), error));
        SFH_REQUIRE(!error);
        SFH_REQUIRE(std::filesystem::create_directory(name.data(), error));
        SFH_REQUIRE(!error);
        path_ = name.data();
    }

    ~GenerationTempDirectory() {
        std::error_code error;
        std::filesystem::remove_all(path_, error);
    }

    const std::filesystem::path& path() const noexcept { return path_; }

private:
    std::filesystem::path path_;
};

void write_generation_file(const std::filesystem::path& path, std::string_view contents) {
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    SFH_REQUIRE(output.good());
    output.write(contents.data(), static_cast<std::streamsize>(contents.size()));
    SFH_REQUIRE(output.good());
}

PublicationRace* publication_race{};

void race_cancel(void*) noexcept {
    publication_race->events.push_back(Event::cancel);
}

bool race_join(void*, DWORD) noexcept {
    publication_race->events.push_back(Event::join);
    publication_race->published = publication_race;
    return true;
}

void* race_refresh_context() noexcept {
    return publication_race->published;
}

void race_disable(void* context) noexcept {
    publication_race->cleanup_context_correct &= context == publication_race->published;
    publication_race->events.push_back(Event::disable);
}

bool race_rollback(void* context) noexcept {
    publication_race->cleanup_context_correct &= context == publication_race->published;
    publication_race->events.push_back(Event::rollback);
    return true;
}

bool race_wait_idle(void* context, DWORD, bool rollback_succeeded) noexcept {
    publication_race->cleanup_context_correct &= context == publication_race->published;
    publication_race->cleanup_context_correct &= rollback_succeeded;
    publication_race->events.push_back(Event::wait_idle);
    return true;
}
}

SFH_TEST(target_is_32_bit) {
    SFH_REQUIRE(sizeof(void*) == 4);
}

SFH_TEST(module_round_trips) {
    auto value = reinterpret_cast<HMODULE>(0x12340000u);
    sfh::set_module(value);
    SFH_REQUIRE(sfh::module() == value);
}

SFH_TEST(bootstrap_no_config_delegates_without_later_actions) {
    FakeBootstrap value;
    value.config_result = sfh::detail::BootstrapConfig::delegate;

    SFH_REQUIRE(sfh::detail::run_bootstrap(actions_for(value)) == sfh::BootstrapState::delegating);
    SFH_REQUIRE(events_equal(value.events, {Event::config}));
}

SFH_TEST(bootstrap_failures_disable_and_rollback_without_later_actions) {
    constexpr std::array stages{
        Event::config, Event::masters, Event::runtime, Event::pin, Event::proxy,
        Event::prepare_font, Event::prepare_resource,
        Event::stage_font, Event::stage_resource,
    };
    for (int failed = 0; failed < static_cast<int>(stages.size()); ++failed) {
        FakeBootstrap value;
        value.failed_stage = failed;
        auto actions = actions_for(value);
        actions.prepare_spirit = nullptr;
        actions.stage_spirit = nullptr;

        SFH_REQUIRE(sfh::detail::run_bootstrap(actions) == sfh::BootstrapState::disabled);
        SFH_REQUIRE(value.events.size() == static_cast<std::size_t>(failed + 4));
        for (int completed = 0; completed <= failed; ++completed) {
            SFH_REQUIRE(value.events[completed] == stages[completed]);
        }
        SFH_REQUIRE(value.events[failed + 1] == Event::disable);
        SFH_REQUIRE(value.events[failed + 2] == Event::rollback);
        SFH_REQUIRE(value.events[failed + 3] == Event::wait_idle);
    }
}

SFH_TEST(bootstrap_success_commits_once_and_enables_last) {
    FakeBootstrap value;

    SFH_REQUIRE(sfh::detail::run_bootstrap(actions_for(value)) == sfh::BootstrapState::active);
    SFH_REQUIRE(events_equal(value.events,
        {Event::config, Event::masters, Event::runtime, Event::pin, Event::proxy,
         Event::prepare_font, Event::prepare_resource, Event::prepare_spirit,
         Event::stage_font, Event::stage_resource, Event::stage_spirit,
         Event::commit, Event::enable}));
}

SFH_TEST(bootstrap_reports_failed_stage_and_active_terminal_state) {
    FakeBootstrap failure;
    failure.failed_stage = 2;
    SFH_REQUIRE(sfh::detail::run_bootstrap(actions_for(failure)) ==
                sfh::BootstrapState::disabled);
    SFH_REQUIRE(failure.terminal_reports == std::vector<std::string>{"wait_runtime"});

    FakeBootstrap success;
    SFH_REQUIRE(sfh::detail::run_bootstrap(actions_for(success)) == sfh::BootstrapState::active);
    SFH_REQUIRE(success.terminal_reports == std::vector<std::string>{"active"});
}

SFH_TEST(bootstrap_cancellation_before_next_stage_is_not_reported_as_stage_failure) {
    FakeBootstrap value;
    value.cancel_after_stage = 2;

    SFH_REQUIRE(sfh::detail::run_bootstrap(actions_for(value)) ==
                sfh::BootstrapState::disabled);
    SFH_REQUIRE(value.terminal_reports.empty());
    SFH_REQUIRE(events_equal(value.events,
        {Event::config, Event::masters, Event::disable, Event::rollback, Event::wait_idle}));
}

SFH_TEST(bootstrap_cancellation_during_enable_is_not_reported_active) {
    FakeBootstrap value;
    value.cancel_on_enable = true;

    SFH_REQUIRE(sfh::detail::run_bootstrap(actions_for(value)) ==
                sfh::BootstrapState::disabled);
    SFH_REQUIRE(!value.enabled);
    SFH_REQUIRE(value.terminal_reports.empty());
    SFH_REQUIRE(value.events[value.events.size() - 3] == Event::disable);
    SFH_REQUIRE(value.events[value.events.size() - 2] == Event::rollback);
    SFH_REQUIRE(value.events[value.events.size() - 1] == Event::wait_idle);
}

SFH_TEST(bootstrap_shutdown_orders_actions_and_retries_failed_rollback) {
    FakeBootstrap value;
    value.rollback_failures = 1;
    const auto actions = actions_for(value);

    SFH_REQUIRE(!sfh::detail::stop_bootstrap(actions, 123));
    SFH_REQUIRE(events_equal(value.events,
        {Event::cancel, Event::join, Event::disable, Event::rollback, Event::wait_idle}));
    SFH_REQUIRE(value.drain_calls == 0);

    value.events.clear();
    SFH_REQUIRE(sfh::detail::stop_bootstrap(actions, 123));
    SFH_REQUIRE(events_equal(value.events,
        {Event::cancel, Event::join, Event::disable, Event::rollback, Event::wait_idle}));
    SFH_REQUIRE(value.drain_calls == 1);
}

SFH_TEST(bootstrap_leaves_pak_routes_inactive_without_locale_state) {
    const sfh::RuntimeApi api{};
    const sfh::ExternalResourceStore store{sfh::Config{}};

    SFH_REQUIRE(!sfh::detail::make_pak_routes(api, store, nullptr, nullptr));
}

SFH_TEST(bootstrap_optional_pak_failure_does_not_disable_font_resource_startup) {
    FakeBootstrap value;
    auto actions = actions_for(value);
    actions.prepare_pak = &failing_prepare_pak;
    actions.stage_pak = &failing_stage_pak;

    SFH_REQUIRE(sfh::detail::run_bootstrap(actions) == sfh::BootstrapState::active);
    SFH_REQUIRE(events_equal(value.events,
        {Event::config, Event::masters, Event::runtime, Event::pin, Event::proxy,
         Event::prepare_font, Event::prepare_resource, Event::prepare_spirit,
         Event::prepare_pak, Event::stage_font, Event::stage_resource,
         Event::stage_spirit, Event::stage_pak, Event::commit, Event::enable}));
}

SFH_TEST(bootstrap_optional_punctuation_failure_does_not_disable_font_resource_startup) {
    FakeBootstrap value;
    auto actions = actions_for(value);
    actions.prepare_punctuation = &failing_prepare_punctuation;
    actions.stage_punctuation = &failing_stage_punctuation;

    SFH_REQUIRE(sfh::detail::run_bootstrap(actions) == sfh::BootstrapState::active);
    SFH_REQUIRE(events_equal(value.events,
        {Event::config, Event::masters, Event::runtime, Event::pin, Event::proxy,
         Event::prepare_font, Event::prepare_resource, Event::prepare_spirit,
         Event::prepare_punctuation, Event::stage_font, Event::stage_resource,
         Event::stage_spirit, Event::stage_punctuation, Event::commit, Event::enable}));
}

SFH_TEST(bootstrap_optional_spirit_failure_does_not_disable_font_resource_startup) {
    FakeBootstrap value;
    auto actions = actions_for(value);
    actions.prepare_spirit = &failing_prepare_pak;
    actions.stage_spirit = &failing_stage_pak;

    SFH_REQUIRE(sfh::detail::run_bootstrap(actions) == sfh::BootstrapState::active);
    SFH_REQUIRE(events_equal(value.events,
        {Event::config, Event::masters, Event::runtime, Event::pin, Event::proxy,
         Event::prepare_font, Event::prepare_resource, Event::prepare_pak,
         Event::stage_font, Event::stage_resource, Event::stage_pak,
         Event::commit, Event::enable}));
}

SFH_TEST(bootstrap_optional_dynamic_sentence_failure_does_not_disable_font_resource_startup) {
    FakeBootstrap value;
    auto actions = actions_for(value);
    actions.prepare_dynamic_sentence = &failing_prepare_dynamic_sentence;
    actions.stage_dynamic_sentence = &failing_stage_dynamic_sentence;

    SFH_REQUIRE(sfh::detail::run_bootstrap(actions) == sfh::BootstrapState::active);
    SFH_REQUIRE(events_equal(value.events,
        {Event::config, Event::masters, Event::runtime, Event::pin, Event::proxy,
         Event::prepare_font, Event::prepare_resource, Event::prepare_spirit,
         Event::prepare_dynamic_sentence, Event::stage_font, Event::stage_resource,
         Event::stage_spirit, Event::stage_dynamic_sentence, Event::commit, Event::enable}));
}

SFH_TEST(bootstrap_punctuation_dynamic_shared_transaction_lifecycle_matrix) {
    constexpr auto startup_events = std::array{
        Event::config, Event::masters, Event::runtime, Event::pin, Event::proxy,
        Event::prepare_font, Event::prepare_resource, Event::prepare_punctuation,
        Event::prepare_dynamic_sentence, Event::prepare_dynamic_concat,
        Event::prepare_dynamic_story, Event::stage_font, Event::stage_resource,
        Event::stage_punctuation, Event::stage_dynamic_sentence, Event::stage_dynamic_concat,
        Event::stage_dynamic_story, Event::commit, Event::enable,
    };
    constexpr auto shutdown_events = std::array{
        Event::cancel, Event::join, Event::disable, Event::rollback, Event::wait_idle,
        Event::retire_dynamic_story, Event::retire_dynamic_concat, Event::retire_punctuation,
    };

    // Optional stage failures are best-effort: punctuation and dynamic owners
    // may independently decline while the shared font/resource transaction
    // still commits. The dynamic fan-in always visits concat before story.
    for (const auto [punctuation_ok, concat_ok, story_ok] : std::array{
             std::tuple{true, true, true},
             std::tuple{false, true, true},  // punctuation failure, dynamic success
             std::tuple{true, false, true},  // punctuation success, concat failure
             std::tuple{true, true, false},  // punctuation success, story failure
         }) {
        FakeBootstrap value;
        value.punctuation_stage_succeeded = punctuation_ok;
        value.dynamic_concat_stage_succeeded = concat_ok;
        value.dynamic_story_stage_succeeded = story_ok;
        auto actions = actions_for(value);
        actions.register_proxy = &matrix_register_proxy;
        actions.prepare_spirit = nullptr;
        actions.stage_spirit = nullptr;
        actions.prepare_punctuation = &matrix_prepare_punctuation;
        actions.stage_punctuation = &matrix_stage_punctuation;
        actions.prepare_dynamic_sentence = &matrix_prepare_dynamic_sentence;
        actions.stage_dynamic_sentence = &matrix_stage_dynamic_sentence;
        actions.wait_idle = &matrix_wait_idle;

        SFH_REQUIRE(sfh::detail::run_bootstrap(actions) == sfh::BootstrapState::active);
        SFH_REQUIRE(value.transaction_initializations == 1);
        SFH_REQUIRE(value.append_owner_registrations == 1);
        SFH_REQUIRE(value.punctuation_prepared == punctuation_ok);
        SFH_REQUIRE(value.dynamic_concat_prepared == concat_ok);
        SFH_REQUIRE(value.dynamic_story_prepared == story_ok);
        SFH_REQUIRE(std::vector<Event>(value.events.begin(), value.events.end()) ==
                    std::vector<Event>(startup_events.begin(), startup_events.end()));

        SFH_REQUIRE(sfh::detail::stop_bootstrap(actions, 123));
        auto expected = std::vector<Event>(startup_events.begin(), startup_events.end());
        expected.insert(expected.end(), shutdown_events.begin(), shutdown_events.end());
        SFH_REQUIRE(value.events == expected);
    }
}

SFH_TEST(bootstrap_punctuation_dynamic_cancellation_near_optional_stage_rolls_back_before_retire) {
    constexpr auto prefix = std::array{
        Event::config, Event::masters, Event::runtime, Event::pin, Event::proxy,
        Event::prepare_font, Event::prepare_resource, Event::prepare_punctuation,
        Event::prepare_dynamic_sentence, Event::prepare_dynamic_concat,
        Event::prepare_dynamic_story, Event::stage_font, Event::stage_resource,
    };
    for (const bool cancel_during_punctuation : {true, false}) {
        FakeBootstrap value;
        value.cancel_on_punctuation_stage = cancel_during_punctuation;
        value.cancel_on_dynamic_stage = !cancel_during_punctuation;
        auto actions = actions_for(value);
        actions.register_proxy = &matrix_register_proxy;
        actions.prepare_spirit = nullptr;
        actions.stage_spirit = nullptr;
        actions.prepare_punctuation = &matrix_prepare_punctuation;
        actions.stage_punctuation = &matrix_stage_punctuation;
        actions.prepare_dynamic_sentence = &matrix_prepare_dynamic_sentence;
        actions.stage_dynamic_sentence = &matrix_stage_dynamic_sentence;
        actions.wait_idle = &matrix_wait_idle;

        SFH_REQUIRE(sfh::detail::run_bootstrap(actions) == sfh::BootstrapState::disabled);
        SFH_REQUIRE(value.transaction_initializations == 1);
        SFH_REQUIRE(value.append_owner_registrations == 1);
        SFH_REQUIRE(value.events.size() >= prefix.size() + 5);
        for (std::size_t index{}; index != prefix.size(); ++index) {
            SFH_REQUIRE(value.events[index] == prefix[index]);
        }
        auto expected = std::vector<Event>(prefix.begin(), prefix.end());
        if (cancel_during_punctuation) {
            expected.insert(expected.end(), {
                Event::stage_punctuation, Event::disable, Event::rollback, Event::wait_idle,
                Event::retire_dynamic_story, Event::retire_dynamic_concat,
                Event::retire_punctuation});
        } else {
            expected.insert(expected.end(), {
                Event::stage_punctuation, Event::stage_dynamic_sentence,
                Event::stage_dynamic_concat, Event::stage_dynamic_story,
                Event::disable, Event::rollback, Event::wait_idle,
                Event::retire_dynamic_story, Event::retire_dynamic_concat,
                Event::retire_punctuation});
        }
        SFH_REQUIRE(value.events == expected);
    }
}

SFH_TEST(bootstrap_dynamic_sentence_profile_requires_config_and_committed_zh_cn_state) {
    SFH_REQUIRE(sfh::detail::dynamic_sentence_bootstrap_enabled(
        true, 2, "committed", "zh-CN"));
    SFH_REQUIRE(sfh::detail::dynamic_sentence_bootstrap_enabled(
        true, 3, "committed", "zh-CN"));
    SFH_REQUIRE(!sfh::detail::dynamic_sentence_bootstrap_enabled(
        false, 2, "committed", "zh-CN"));
    SFH_REQUIRE(!sfh::detail::dynamic_sentence_bootstrap_enabled(
        true, 1, "committed", "zh-CN"));
    SFH_REQUIRE(!sfh::detail::dynamic_sentence_bootstrap_enabled(
        true, 4, "committed", "zh-CN"));
    SFH_REQUIRE(!sfh::detail::dynamic_sentence_bootstrap_enabled(
        true, 2, "staged", "zh-CN"));
    SFH_REQUIRE(!sfh::detail::dynamic_sentence_bootstrap_enabled(
        true, 2, "committed", "original"));
}

SFH_TEST(bootstrap_dynamic_sentence_generation_loads_readable_layouts_without_generation_digests) {
    GenerationTempDirectory temp;
    const auto layouts_path = temp.path() / L"runtime-layouts.json";
    const auto dll_path = temp.path() / L"SorceryFontHook.dll";
    const std::string registry_hash(64, '2');
    const std::string layouts =
        "{\"schema_version\":3,\"registry_sha256\":\"" + registry_hash +
        "\",\"layouts\":[]}";
    constexpr std::string_view dll = "same-generation-hook";
    write_generation_file(layouts_path, layouts);
    write_generation_file(dll_path, dll);
    SFH_REQUIRE(sfh::detail::load_dynamic_sentence_generation(temp.path(), dll_path) != nullptr);

    write_generation_file(layouts_path, layouts + "\n");
    SFH_REQUIRE(sfh::detail::load_dynamic_sentence_generation(temp.path(), dll_path) != nullptr);

    write_generation_file(dll_path, "tampered-hook");
    SFH_REQUIRE(sfh::detail::load_dynamic_sentence_generation(temp.path(), dll_path) != nullptr);

    write_generation_file(dll_path, dll);
    const std::string layouts_v2 =
        "{\"schema_version\":2,\"registry_sha256\":\"" + registry_hash +
        "\",\"layouts\":[]}";
    write_generation_file(layouts_path, layouts_v2);
    SFH_REQUIRE(sfh::detail::load_dynamic_sentence_generation(temp.path(), dll_path) == nullptr);
}

SFH_TEST(bootstrap_dynamic_sentence_generation_prefers_installed_dll_localization_path) {
    GenerationTempDirectory temp;
    const auto game_root = temp.path();
    const auto install_dir = game_root / L"SorceryFontHook";
    const auto dll_path = install_dir / L"SorceryFontHook.dll";
    const auto installed_layouts = install_dir / L"localization" / L"runtime-layouts.json";
    const auto flat_layouts = game_root / L"runtime-layouts.json";
    const std::string registry_hash(64, '3');
    const std::string valid_layouts =
        "{\"schema_version\":3,\"registry_sha256\":\"" + registry_hash +
        "\",\"layouts\":[]}";
    const std::string invalid_layouts =
        "{\"schema_version\":2,\"registry_sha256\":\"" + registry_hash +
        "\",\"layouts\":[]}";

    std::filesystem::create_directories(installed_layouts.parent_path());
    write_generation_file(dll_path, "installed-hook");
    write_generation_file(installed_layouts, valid_layouts);
    SFH_REQUIRE(sfh::detail::load_dynamic_sentence_generation(game_root, dll_path) != nullptr);

    // Installed path takes priority and fails closed when damaged even if a flat fallback exists.
    write_generation_file(flat_layouts, valid_layouts);
    write_generation_file(installed_layouts, invalid_layouts);
    SFH_REQUIRE(sfh::detail::load_dynamic_sentence_generation(game_root, dll_path) == nullptr);
}

SFH_TEST(bootstrap_dynamic_sentence_generation_prefers_packed_then_loose_rlb) {
    GenerationTempDirectory temp;
    const auto directory = temp.path() / L"localization";
    const auto dll = temp.path() / L"SorceryFontHook.dll";
    const auto pak = directory / L"locale.sfhpak";
    const auto loose_rlb = directory / L"runtime-layouts.rlb";
    const auto loose_json = directory / L"runtime-layouts.json";
    std::filesystem::create_directories(directory);
    write_generation_file(dll, "hook");

    // Empty RLB from compile_rlb, with a single 64-byte registry ID.
    const auto registry = std::string(64, '3');
    const auto rlb = std::string(
        "RLB01\0\0\0" "\0\0\0\0" "\0\0\0\0" "\1\0\0\0"
        "\0\0\0\0" "\x40\0\0\0" "\0\0\0\0" "\0\0\0\x40\0\0", 38) + registry;
    const auto load = [&] { return sfh::detail::load_dynamic_sentence_generation(temp.path(), dll); };
    write_generation_file(loose_json, "invalid JSON");
    write_generation_file(loose_rlb, rlb);
    SFH_REQUIRE(load());

    // The raw RLB starts at offset 64 in this single-entry SFHPAK01.
    const auto packed = std::string(
        "SFHPAK01" "\1\0\0\0" "\x40\0\0\0" "\x28\0\0\0" "\x13\0\0\0"
        "\x40\0\0\0" "\x66\0\0\0" "\x66\0\0\0" "\0\0\0\0"
        "runtime-layouts.rlb\0\0\0\0\0", 64) + rlb;
    write_generation_file(pak, packed);
    write_generation_file(loose_rlb, "invalid RLB");
    const auto mapped_layouts = load();
    SFH_REQUIRE(mapped_layouts && mapped_layouts->registry_sha256() == registry);

    std::filesystem::remove(loose_rlb);
    write_generation_file(loose_json,
        "{\"schema_version\":3,\"registry_sha256\":\"" + registry + "\",\"layouts\":[]}");
    const auto staged = directory / L"staged.sfhpak";
    write_generation_file(staged, std::string_view("SFHPAK01" "\0\0\0\0" "\x10\0\0\0", 16));
    SFH_REQUIRE(MoveFileExW(staged.c_str(), pak.c_str(), MOVEFILE_REPLACE_EXISTING));
    SFH_REQUIRE(mapped_layouts->registry_sha256() == registry);
    SFH_REQUIRE(!load());
    write_generation_file(loose_rlb, rlb);
    SFH_REQUIRE(load());
    std::filesystem::remove(loose_rlb);
    std::filesystem::remove(pak);
    SFH_REQUIRE(load());
}

SFH_TEST(bootstrap_profile_reader_rejects_incomplete_or_corrupt_committed_state) {
    GenerationTempDirectory temp;
    const auto path = temp.path() / L"install.state";
    const std::string digest(64, 'A');
    for (const auto schema : {2, 3}) {
        const auto journal = "schema\tsorcery-font-hook-install-state/v" + std::to_string(schema) +
            "\r\nrelease\t1\r\ntransaction\ttx\r\nphase\tcommitted\r\nbase\toriginal\r\n"
            "active_profile\tzh-CN\r\nactive_manifest_sha256\t" + digest +
            "\r\npayload_tree_sha256\t" + digest + "\r\ngeneration\t1\r\noperation\tinstall\r\n"
            "proxy\t" + digest + "\r\noriginal\tcommon.obb\t1\t" + digest +
            "\r\ninstalled\tcommon.obb\t1\t" + digest + "\r\n";
        write_generation_file(path, journal + "swap\tcommon.obb\r\n");
        const auto loaded = sfh::state_reader::read_install_state(temp.path());
        SFH_REQUIRE(loaded.ok && sfh::detail::is_committed_zh_cn_profile(
            loaded.state.schema_version, loaded.state.phase, loaded.state.active_profile));
        for (const auto* suffix : {"", "swap\twrong.obb\r\n", "swap\tcommon.obb\r\nactive_profile\tzh-CN\r\n"}) {
            write_generation_file(path, journal + suffix);
            SFH_REQUIRE(!sfh::state_reader::read_install_state(temp.path()).ok);
        }
    }
}

SFH_TEST(bootstrap_static_punctuation_profile_requires_committed_zh_cn_state) {
    SFH_REQUIRE(sfh::detail::is_committed_zh_cn_profile(2, "committed", "zh-CN"));
    SFH_REQUIRE(sfh::detail::is_committed_zh_cn_profile(3, "committed", "zh-CN"));
    SFH_REQUIRE(!sfh::detail::is_committed_zh_cn_profile(1, "committed", "zh-CN"));
    SFH_REQUIRE(!sfh::detail::is_committed_zh_cn_profile(4, "committed", "zh-CN"));
    SFH_REQUIRE(!sfh::detail::is_committed_zh_cn_profile(2, "staged", "zh-CN"));
    SFH_REQUIRE(!sfh::detail::is_committed_zh_cn_profile(2, "committed", "original"));
}

SFH_TEST(bootstrap_punctuation_and_dynamic_share_the_committed_zh_cn_profile_gate) {
    for (const auto [schema_version, phase, active_profile] : std::array{
             std::tuple{2U, std::string_view{"committed"}, std::string_view{"zh-CN"}},
             std::tuple{3U, std::string_view{"committed"}, std::string_view{"zh-CN"}},
             std::tuple{1U, std::string_view{"committed"}, std::string_view{"zh-CN"}},
             std::tuple{2U, std::string_view{"staged"}, std::string_view{"zh-CN"}},
             std::tuple{2U, std::string_view{"committed"}, std::string_view{"original"}},
         }) {
        SFH_REQUIRE(sfh::detail::dynamic_sentence_bootstrap_enabled(
                        true, schema_version, phase, active_profile) ==
                    sfh::detail::is_committed_zh_cn_profile(
                        schema_version, phase, active_profile));
    }
}

SFH_TEST(bootstrap_shutdown_refreshes_context_published_during_join) {
    PublicationRace value;
    publication_race = &value;
    sfh::detail::BootstrapActions actions{};
    actions.cancel = &race_cancel;
    actions.join = &race_join;
    actions.refresh_context = &race_refresh_context;
    actions.disable = &race_disable;
    actions.rollback = &race_rollback;
    actions.wait_idle = &race_wait_idle;

    SFH_REQUIRE(sfh::detail::stop_bootstrap(actions, 123));
    SFH_REQUIRE(value.cleanup_context_correct);
    SFH_REQUIRE(events_equal(value.events,
        {Event::cancel, Event::join, Event::disable, Event::rollback, Event::wait_idle}));
    publication_race = nullptr;
}

#include "sfh/bootstrap.h"
#include "../runtime/src/pak_route_hook.h"
#include "test_framework.h"
#include <Windows.h>
#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace sfh::detail {
std::unique_ptr<PakRouteObserver> make_pak_routes(
    const RuntimeApi& api, const ExternalResourceStore& store,
    const LocaleState* locale_state, Logger* logger);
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

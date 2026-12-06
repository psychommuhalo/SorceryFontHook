#include "sfh/hook_control.h"
#include "test_framework.h"
#include <Windows.h>
#include <utility>

namespace {
struct GateCall {
    sfh::HookGate* gate;
    HANDLE entered;
    HANDLE release;
};

DWORD WINAPI hold_gate_call(void* context) {
    const auto call = static_cast<GateCall*>(context);
    const auto token = call->gate->enter();
    SetEvent(call->entered);
    WaitForSingleObject(call->release, INFINITE);
    return token.extension_enabled() ? 1u : 0u;
}
}

SFH_TEST(hook_gate_snapshots_enablement_and_counts_every_call) {
    sfh::HookGate gate;

    {
        const auto token = gate.enter();
        SFH_REQUIRE(!token.extension_enabled());
        SFH_REQUIRE(!gate.wait_idle(0));
    }
    SFH_REQUIRE(gate.wait_idle(0));

    gate.enable();
    {
        const auto token = gate.enter();
        SFH_REQUIRE(token.extension_enabled());
    }

    gate.disable();
    const auto token = gate.enter();
    SFH_REQUIRE(!token.extension_enabled());
}

SFH_TEST(hook_gate_wait_idle_times_out_until_the_in_flight_call_exits) {
    sfh::HookGate gate;
    gate.enable();
    GateCall call{&gate,
                  CreateEventW(nullptr, TRUE, FALSE, nullptr),
                  CreateEventW(nullptr, TRUE, FALSE, nullptr)};
    SFH_REQUIRE(call.entered != nullptr);
    SFH_REQUIRE(call.release != nullptr);
    const auto thread = CreateThread(nullptr, 0, &hold_gate_call, &call, 0, nullptr);
    SFH_REQUIRE(thread != nullptr);
    SFH_REQUIRE(WaitForSingleObject(call.entered, 1000) == WAIT_OBJECT_0);

    SFH_REQUIRE(!gate.wait_idle(10));
    SFH_REQUIRE(SetEvent(call.release) != FALSE);
    SFH_REQUIRE(gate.wait_idle(1000));
    SFH_REQUIRE(WaitForSingleObject(thread, 1000) == WAIT_OBJECT_0);

    DWORD exit_code = 0;
    SFH_REQUIRE(GetExitCodeThread(thread, &exit_code) != FALSE);
    SFH_REQUIRE(exit_code == 1u);
    SFH_REQUIRE(CloseHandle(thread) != FALSE);
    SFH_REQUIRE(CloseHandle(call.release) != FALSE);
    SFH_REQUIRE(CloseHandle(call.entered) != FALSE);
}

SFH_TEST(hook_gate_call_token_moves_release_each_call_exactly_once) {
    sfh::HookGate gate;

    {
        auto first = gate.enter();
        auto second = gate.enter();
        sfh::HookGate::CallToken moved{std::move(first)};
        SFH_REQUIRE(!gate.wait_idle(0));

        second = std::move(moved);
        SFH_REQUIRE(!gate.wait_idle(0));
    }

    SFH_REQUIRE(gate.wait_idle(0));
}

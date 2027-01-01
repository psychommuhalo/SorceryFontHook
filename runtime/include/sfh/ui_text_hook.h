#pragma once

#include "sfh/hook_control.h"
#include "sfh/runtime_bridge.h"

#include <filesystem>
#include <memory>
#include <string_view>

namespace sfh {
class LocalePak;
class LocaleState;
class SharedDeallocHub;
enum class LocaleMode : std::uint8_t;

class UiTextHookState {
public:
    UiTextHookState(const RuntimeApi& api, SharedDeallocHub& hub, const std::filesystem::path& dll_directory,
                    bool capture, const LocaleState* locale_state, std::shared_ptr<const LocalePak> pak);
    ~UiTextHookState() noexcept;

    bool prepare(RuntimeBridge& bridge, HookGate& gate) noexcept;
    bool stage(HookTransaction& transaction) noexcept;
    void retire_after_rollback() noexcept;

    struct State;

private:
    std::shared_ptr<State> state_;
};

ObjcId localized_ui_title(ObjcId title, LocaleMode mode) noexcept;
void remember_ui_pair(std::string_view english, std::string_view chinese) noexcept;
// Apply a name already selected by the SpiritView listener.
void refresh_spirit_name_label(const RuntimeApi& api, ObjcId label, ObjcId name) noexcept;
void relayout_localized_view(const RuntimeApi& api, ObjcId view) noexcept;
}

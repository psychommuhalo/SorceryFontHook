#pragma once

#include "pak_route_hook.h"

namespace sfh {

ObjcId localized_map_title(ObjcId title, LocaleMode mode) noexcept;

class StoryRefreshHook {
public:
    struct State;

    explicit StoryRefreshHook(PakRouteObserver& routes) noexcept : routes_(routes) {}
    ~StoryRefreshHook();
    StoryRefreshHook(const StoryRefreshHook&) = delete;
    StoryRefreshHook& operator=(const StoryRefreshHook&) = delete;
    bool prepare() noexcept;
    bool stage(HookTransaction& transaction) noexcept;
    void retire_after_rollback() noexcept;

private:
    friend class PakRouteObserver;
    void retire_locked() noexcept;
    PakRouteObserver& routes_;
    std::shared_ptr<State> state_;
};

}

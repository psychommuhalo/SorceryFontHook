#include "sfh/font_proxy.h"
#include "sfh/log.h"

#include <array>
#include <atomic>
#include <bit>
#include <limits>
#include <mutex>
#include <string_view>
#include <unordered_map>
#include <utility>

namespace sfh {

struct ProxyRegistryState {
    bool insert(ObjcId proxy, std::shared_ptr<ProxyState> state,
                std::optional<ProxyDiagnostic> diagnostic) noexcept {
        try {
            std::lock_guard lock{mutex};
            if (shutting_down || states.find(proxy) != states.end()) return false;
            state->diagnostic = std::move(diagnostic);
            if (states.emplace(proxy, state).second) return true;
        } catch (...) {
        }
        if (state) state->diagnostic.reset();
        return false;
    }

    std::shared_ptr<const ProxyState> find(ObjcId proxy) const noexcept {
        try {
            std::lock_guard lock{mutex};
            if (shutting_down) return nullptr;
            const auto found = states.find(proxy);
            return found == states.end() ? nullptr : found->second;
        } catch (...) {
            return nullptr;
        }
    }

    void erase(ObjcId proxy) noexcept {
        std::shared_ptr<const ProxyState> removed;
        try {
            {
                std::lock_guard lock{mutex};
                const auto found = states.find(proxy);
                if (found == states.end()) return;
                removed = std::move(found->second);
                states.erase(found);
            }
        } catch (...) {
        }
    }

    void shutdown() noexcept {
        try {
            decltype(states) removed;
            {
                std::lock_guard lock{mutex};
                shutting_down = true;
                removed.swap(states);
            }
        } catch (...) {
        }
    }

    mutable std::mutex mutex;
    std::unordered_map<ObjcId, std::shared_ptr<const ProxyState>> states;
    bool shutting_down{};
};

namespace {

using RetainFn = ObjcId (*)(ObjcId, Selector);
using ReleaseFn = void (*)(ObjcId, Selector);
using DeallocFn = void (*)(ObjcId, Selector);

thread_local ConstructionContext* active_context{};
std::mutex registration_mutex;

ConstructionContext** find_context_link(ConstructionContext* context) noexcept {
    for (auto link = &active_context; *link; link = &(*link)->previous) {
        if (*link == context) return link;
    }
    return nullptr;
}

struct CallbackState {
    RuntimeApi api;
    ObjcClass parent;
    std::shared_ptr<ProxyRegistryState> registry;
};

std::atomic<std::shared_ptr<const CallbackState>> callback_state;

template <typename Function>
Function typed_imp(Imp implementation) noexcept {
    static_assert(sizeof(Function) == sizeof(Imp));
    return std::bit_cast<Function>(implementation);
}

template <typename Function>
Imp callback_imp(Function callback) noexcept {
    static_assert(sizeof(Function) == sizeof(Imp));
    return std::bit_cast<Imp>(callback);
}

std::shared_ptr<const ProxyState> state_for(ObjcId proxy) noexcept {
    const auto state = callback_state.load(std::memory_order_acquire);
    return state ? state->registry->find(proxy) : nullptr;
}

const Glyph* fallback_for(ObjcId proxy) noexcept {
    const auto state = state_for(proxy);
    return state ? &state->missing_glyph : nullptr;
}

const Glyph* find_missing_glyph(const MasterFont& master) noexcept {
    uint32_t candidate = (std::numeric_limits<uint32_t>::max)();
    while (master.index_for(candidate)) --candidate;
    return master.glyph_for(candidate);
}

struct MethodSpec {
    const char* name;
    const char* encoding;
    Imp implementation;
};

class ClassPairGuard {
public:
    ClassPairGuard(const RuntimeApi& api, ObjcClass cls) noexcept : api_(api), cls_(cls) {}
    ~ClassPairGuard() noexcept {
        if (!cls_) return;
        try {
            api_.objc_disposeClassPair(cls_);
        } catch (...) {
        }
    }

    void release() noexcept { cls_ = nullptr; }

private:
    const RuntimeApi& api_;
    ObjcClass cls_;
};

}

ProxyState::ProxyState(std::shared_ptr<const MasterFont> master_value, const Header& header_value,
                       const Glyph& missing_value, ObjcId texture_value,
                       Selector release_selector, Imp release_imp) noexcept
    : master(std::move(master_value)), header(header_value), missing_glyph(missing_value),
      texture(texture_value), texture_release_selector(release_selector),
      texture_release_imp(release_imp) {}

ProxyState::~ProxyState() noexcept {
    if (diagnostic && diagnostic->logger) {
        diagnostic->logger->write(
            LogSeverity::info,
            "diagnostic texture font=%s start=U+%04X texture_calls=%llu",
            diagnostic->font.c_str(),
            static_cast<unsigned>(diagnostic->start_codepoint),
            static_cast<unsigned long long>(
                texture_calls.load(std::memory_order_relaxed)));
    }
    if (!texture || !texture_release_selector || !texture_release_imp) return;
    try {
        typed_imp<ReleaseFn>(texture_release_imp)(texture, texture_release_selector);
    } catch (...) {
    }
}

ProxyRegistry::ProxyRegistry(const RuntimeApi& api) noexcept : api_(api) {
    try {
        state_ = std::make_shared<ProxyRegistryState>();
    } catch (...) {
    }
}

ProxyRegistry::~ProxyRegistry() noexcept {
    if (state_) state_->shutdown();
}

bool ProxyRegistry::attach(ObjcId proxy, std::shared_ptr<const MasterFont> master,
                           ObjcId texture) noexcept {
    return attach(proxy, std::move(master), texture, std::nullopt);
}

bool ProxyRegistry::attach_diagnostic(ObjcId proxy,
                                      std::shared_ptr<const MasterFont> master,
                                      ObjcId texture, ProxyDiagnostic diagnostic) noexcept {
    return attach(proxy, std::move(master), texture, std::move(diagnostic));
}

bool ProxyRegistry::attach(ObjcId proxy, std::shared_ptr<const MasterFont> master,
                           ObjcId texture, std::optional<ProxyDiagnostic> diagnostic) noexcept {
    if (!state_ || !proxy || !master) return false;
    const auto* missing = find_missing_glyph(*master);
    if (!missing) return false;

    Selector release_selector{};
    Imp release_imp{};
    try {
        auto state = std::make_shared<ProxyState>(master, master->header(), *missing,
                                                  nullptr, nullptr, nullptr);
        if (texture) {
            if (!api_.sel_registerName || !api_.objc_msg_lookup) return false;
            const auto retain_selector = api_.sel_registerName("retain");
            release_selector = api_.sel_registerName("release");
            const auto retain_imp = retain_selector
                ? api_.objc_msg_lookup(texture, retain_selector)
                : nullptr;
            release_imp = release_selector
                ? api_.objc_msg_lookup(texture, release_selector)
                : nullptr;
            if (!retain_imp || !release_imp) return false;
            typed_imp<RetainFn>(retain_imp)(texture, retain_selector);
            state->texture = texture;
            state->texture_release_selector = release_selector;
            state->texture_release_imp = release_imp;
        }

        return state_->insert(proxy, state, std::move(diagnostic));
    } catch (...) {
        return false;
    }
}

std::shared_ptr<const ProxyState> ProxyRegistry::find(ObjcId proxy) const noexcept {
    return state_ ? state_->find(proxy) : nullptr;
}

void ProxyRegistry::erase(ObjcId proxy) noexcept {
    if (state_) state_->erase(proxy);
}

ConstructionScope::ConstructionScope(ObjcId proxy, const RunPlan& plan) noexcept
    : context_{proxy, active_context ? nullptr : &plan, 0, 1, active_context != nullptr,
               active_context},
      owns_context_(true) {
    active_context = &context_;
}

ConstructionScope::~ConstructionScope() {
    finish();
}

ConstructionScope::ConstructionScope(ConstructionScope&& other) noexcept
    : context_(other.context_), report_(other.report_), owns_context_(other.owns_context_),
      finished_(other.finished_) {
    if (owns_context_) {
        if (auto link = find_context_link(&other.context_)) *link = &context_;
    }
    other.owns_context_ = false;
    other.finished_ = true;
}

std::optional<ConstructionScope> ConstructionScope::try_enter(ObjcId proxy,
                                                               const RunPlan& plan) noexcept {
    if (active_context) return std::nullopt;
    return std::optional<ConstructionScope>{std::in_place, proxy, plan};
}

ConstructionReport ConstructionScope::finish() noexcept {
    if (finished_) return report_;
    finished_ = true;
    if (!owns_context_) return report_;
    const auto link = find_context_link(&context_);
    if (!link) {
        context_.failed = true;
    } else {
        if (link != &active_context) context_.failed = true;
        *link = context_.previous;
    }
    context_.previous = nullptr;
    owns_context_ = false;
    report_.glyph_calls = context_.glyph_cursor;
    report_.complete = context_.plan &&
        context_.glyph_cursor == context_.plan->positions.size() && !context_.failed;
    return report_;
}

ObjcClass register_proxy_class(RuntimeBridge&, ProxyRegistry& registry) noexcept {
    try {
        std::lock_guard registration_lock{registration_mutex};
        if (callback_state.load(std::memory_order_acquire) || !registry.state_) return nullptr;
        const auto& api = registry.api_;
        if (!api.objc_getClass || !api.sel_registerName || !api.class_getInstanceMethod ||
            !api.method_getTypeEncoding || !api.objc_allocateClassPair ||
            !api.class_addMethod || !api.objc_registerClassPair ||
            !api.objc_disposeClassPair || !api.objc_msg_lookup_super) {
            return nullptr;
        }
        const auto parent = api.objc_getClass("AP_Font_Data");
        if (!parent) return nullptr;

        const std::array<MethodSpec, 9> methods{{
            {"header", "r^{Header=[8c]ssssssssf[2s]}8@0:4", callback_imp(&proxy_header)},
            {"texture", "@8@0:4", callback_imp(&proxy_texture)},
            {"dataForGlyph:", "r^{Glyph=IsssssSS}12@0:4C8", callback_imp(&proxy_data_for_glyph)},
            {"kerningForGlyph1:glyph2:", "s16@0:4C8C12", callback_imp(&proxy_kerning)},
            {"glyphForChar:", "C12@0:4I8", callback_imp(&proxy_glyph_for_char)},
            {"charForGlyph:", "I12@0:4C8", callback_imp(&proxy_char_for_glyph)},
            {"isWordBreak:", "i12@0:4C8", callback_imp(&proxy_is_word_break)},
            {"isLineBreak:", "i12@0:4C8", callback_imp(&proxy_is_line_break)},
            {"dealloc", "v8@0:4", callback_imp(&proxy_dealloc)},
        }};
        const auto proxy_class = api.objc_allocateClassPair(parent, "SFH_FontDataProxy", 0);
        if (!proxy_class) return nullptr;
        ClassPairGuard class_guard{api, proxy_class};
        std::array<Selector, methods.size()> selectors{};
        for (size_t index = 0; index < methods.size(); ++index) {
            selectors[index] = api.sel_registerName(methods[index].name);
            const auto method = selectors[index]
                ? api.class_getInstanceMethod(parent, selectors[index])
                : nullptr;
            if (!method || !encoding_equals(api.method_getTypeEncoding(method),
                                            methods[index].encoding)) {
                return nullptr;
            }
        }

        for (size_t index = 0; index < methods.size(); ++index) {
            if (!api.class_addMethod(proxy_class, selectors[index], methods[index].implementation,
                                     methods[index].encoding)) {
                return nullptr;
            }
        }

        auto state = std::make_shared<CallbackState>(CallbackState{api, parent, registry.state_});
        callback_state.store(state, std::memory_order_release);
        try {
            api.objc_registerClassPair(proxy_class);
        } catch (...) {
            callback_state.store(nullptr, std::memory_order_release);
            throw;
        }
        class_guard.release();
        return proxy_class;
    } catch (...) {
        return nullptr;
    }
}

const Header* proxy_header(ObjcId self, Selector) noexcept {
    try {
        const auto state = state_for(self);
        return state ? &state->header : nullptr;
    } catch (...) {
        return nullptr;
    }
}

ObjcId proxy_texture(ObjcId self, Selector) noexcept {
    try {
        const auto state = state_for(self);
        if (state && state->diagnostic) {
            state->texture_calls.fetch_add(1, std::memory_order_relaxed);
        }
        return state ? state->texture : nullptr;
    } catch (...) {
        return nullptr;
    }
}

const Glyph* proxy_data_for_glyph(ObjcId self, Selector, uint8_t) noexcept {
    try {
        const auto state = state_for(self);
        if (!active_context) return state ? &state->missing_glyph : nullptr;
        if (active_context->proxy != self || !active_context->plan || !state) {
            active_context->failed = true;
            return state ? &state->missing_glyph : nullptr;
        }
        const auto position = active_context->glyph_cursor++;
        if (position >= active_context->plan->positions.size()) {
            active_context->failed = true;
            return &state->missing_glyph;
        }
        return &active_context->plan->positions[position].glyph;
    } catch (...) {
        if (active_context) active_context->failed = true;
        return fallback_for(self);
    }
}

int16_t proxy_kerning(ObjcId self, Selector, uint8_t, uint8_t) noexcept {
    try {
        if (!active_context) return 0;
        const auto state = state_for(self);
        if (active_context->proxy != self || !active_context->plan || !state) {
            active_context->failed = true;
            return 0;
        }
        const auto right = active_context->kerning_cursor++;
        if (right >= active_context->plan->positions.size()) {
            active_context->failed = true;
            return 0;
        }
        const auto& left_position = active_context->plan->positions[right - 1];
        const auto& right_position = active_context->plan->positions[right];
        const auto* kerning = state->master->kerning_for(left_position.codepoint,
                                                         right_position.codepoint);
        return kerning ? kerning->amount : 0;
    } catch (...) {
        if (active_context) active_context->failed = true;
        return 0;
    }
}

uint8_t proxy_glyph_for_char(ObjcId, Selector, uint32_t) noexcept {
    return 0;
}

uint32_t proxy_char_for_glyph(ObjcId self, Selector, uint8_t) noexcept {
    try {
        const auto state = state_for(self);
        return state ? state->missing_glyph.codepoint : 0;
    } catch (...) {
        return 0;
    }
}

int proxy_is_word_break(ObjcId, Selector, uint8_t token) noexcept {
    return (token & static_cast<uint8_t>(BreakToken::word)) != 0 ? 1 : 0;
}

int proxy_is_line_break(ObjcId, Selector, uint8_t token) noexcept {
    return (token & static_cast<uint8_t>(BreakToken::line)) != 0 ? 1 : 0;
}

void proxy_dealloc(ObjcId self, Selector command) noexcept {
    try {
        const auto state = callback_state.load(std::memory_order_acquire);
        if (!state) return;
        state->registry->erase(self);
        ObjcSuper super{self, state->parent};
        const auto implementation = state->api.objc_msg_lookup_super(&super, command);
        if (implementation) typed_imp<DeallocFn>(implementation)(self, command);
    } catch (...) {
    }
}

}

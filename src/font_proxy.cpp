#include "sfh/font_proxy.h"
#include "sfh/dynamic_font_atlas.h"
#include "sfh/hook_control.h"
#include "sfh/log.h"
#include "sfh/objc_objects.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <limits>
#include <mutex>
#include <string_view>
#include <utility>
#include <vector>

namespace sfh {

struct ProxyRegistryState {
    using Entry = std::pair<ObjcId, std::shared_ptr<const ProxyState>>;
    using Table = std::vector<Entry>;

    struct Read {
        HookGate::CallToken guard;
        const Entry* entry;
        const ProxyState* get() const noexcept { return entry ? entry->second.get() : nullptr; }
    };

    static auto locate(const Table& table, ObjcId proxy) noexcept {
        return std::find_if(table.begin(), table.end(),
                            [proxy](const auto& entry) { return entry.first == proxy; });
    }

    Read read(ObjcId proxy) const noexcept {
        auto guard = readers.enter();
        if (const auto* table = published.load(std::memory_order_acquire)) {
            const auto entry = locate(*table, proxy);
            if (entry != table->end()) return {std::move(guard), &*entry};
        }
        return {std::move(guard), nullptr};
    }

    bool insert(ObjcId proxy, std::shared_ptr<ProxyState> state,
                std::optional<ProxyDiagnostic> diagnostic) noexcept {
        try {
            std::lock_guard lock{mutex};
            auto& current = tables[active];
            auto& next = tables[1 - active];
            if (shutting_down || locate(current, proxy) != current.end()) return false;
            next.reserve(current.size() + 1);
            state->diagnostic = std::move(diagnostic);
            next.assign(current.begin(), current.end());
            next.emplace_back(proxy, state);
            publish(next);
            return true;
        } catch (...) {
        }
        if (state) state->diagnostic.reset();
        return false;
    }

    std::shared_ptr<const ProxyState> find(ObjcId proxy) const noexcept {
        const auto found = read(proxy);
        return found.entry ? found.entry->second : nullptr;
    }

    void erase(ObjcId proxy) noexcept {
        std::shared_ptr<const ProxyState> removed;
        {
            std::lock_guard lock{mutex};
            auto& current = tables[active];
            auto& next = tables[1 - active];
            const auto found = locate(current, proxy);
            if (found == current.end()) return;
            removed = found->second;
            next.assign(current.cbegin(), found);
            next.insert(next.end(), found + 1, current.cend());
            publish(next);
        }
    }

    void shutdown() noexcept {
        Table previous;
        {
            std::lock_guard lock{mutex};
            shutting_down = true;
            published.store(nullptr, std::memory_order_release);
            readers.wait_idle(INFINITE);
            previous.swap(tables[active]);
        }
    }

private:
    void publish(const Table& next) noexcept {
        published.store(&next, std::memory_order_release);
        readers.wait_idle(INFINITE);
        tables[active].clear();
        active = 1 - active;
    }

    mutable HookGate readers;
    std::atomic<const Table*> published{};
    std::mutex mutex;
    std::array<Table, 2> tables;
    std::size_t active{};
    bool shutting_down{};
};

namespace {

using RetainFn = ObjcId (*)(ObjcId, Selector);
using ReleaseFn = void (*)(ObjcId, Selector);
using DeallocFn = void (*)(ObjcId, Selector);

constinit thread_local ConstructionContext* active_context{};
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

std::unique_ptr<const CallbackState> callback_owner;
std::atomic<const CallbackState*> callback_state{};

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
    const auto* callbacks = callback_state.load(std::memory_order_acquire);
    if (!callbacks) return nullptr;
    const auto found = callbacks->registry->read(proxy);
    const auto* state = found.get();
    return state ? &state->missing_glyph : nullptr;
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

// AP_GLTexture's initializer binds its new texture on the current unit.
class TextureBindingGuard {
public:
    ~TextureBindingGuard() {
        DynamicFontAtlas::bind_texture_2d(previous_);
    }

    static constexpr uint32_t target = 0x0DE1; // GL_TEXTURE_2D

private:
    uint32_t previous_{DynamicFontAtlas::bound_texture_2d()};
};

}

class DynamicPageTexture {
public:
    DynamicPageTexture(const RuntimeApi& api, std::shared_ptr<DynamicFontAtlas> atlas,
                       uint16_t page, DynamicTextureMethods methods) noexcept
        : api_(api), atlas_(std::move(atlas)), page_(page), methods_(methods) {}

    ~DynamicPageTexture() {
        if (const auto texture = texture_.load(std::memory_order_relaxed)) objects_.release(texture);
    }

    ObjcId for_draw() noexcept {
        if (const auto texture = texture_.load(std::memory_order_acquire)) {
            return upload(texture);
        }
        if (!DynamicFontAtlas::has_current_context()) return nullptr;
        try {
            const std::lock_guard lock{mutex_};
            if (const auto texture = texture_.load(std::memory_order_relaxed)) {
                return upload(texture);
            }
            context_ = DynamicFontAtlas::current_context();
            if (!context_) return nullptr;
            const auto texture = create_texture();
            if (!texture) return nullptr;
            // The atlas can finish only part of an upload. Keep the same game
            // texture and context for retries, including the initial upload.
            texture_.store(texture, std::memory_order_release);
            return upload(texture);
        } catch (...) {
            return nullptr;
        }
    }

private:
    ObjcId upload(ObjcId texture) const noexcept {
        return DynamicFontAtlas::current_context() == context_ && atlas_->upload_page(page_, gl_name_) ? texture : nullptr;
    }

    ObjcId create_texture() {
        using InitTexture = ObjcId (*)(ObjcId, Selector, ObjcId, uint32_t);
        using TextureName = uint32_t (*)(ObjcId, Selector);
        using TextureSize = void (*)(ObjcId, Selector, int, int);
        ObjcId texture{};
        {
            TextureBindingGuard restore_binding;
            const auto allocated = objects_.alloc(methods_.cls);
            if (!allocated) return nullptr;
            const auto init = api_.objc_msg_lookup(allocated, methods_.init);
            if (!init) {
                objects_.release(allocated);
                return nullptr;
            }
            texture = typed_imp<InitTexture>(init)(allocated, methods_.init, nullptr,
                                                  TextureBindingGuard::target);
        }
        if (!texture) return nullptr;
        const auto name = api_.objc_msg_lookup(texture, methods_.name);
        const auto size = api_.objc_msg_lookup(texture, methods_.size);
        gl_name_ = name ? typed_imp<TextureName>(name)(texture, methods_.name) : 0;
        if (!gl_name_ || !size) {
            objects_.release(texture);
            return nullptr;
        }
        const auto side = atlas_->header().atlas_size;
        typed_imp<TextureSize>(size)(texture, methods_.size, side, side);
        return texture;
    }

    RuntimeApi api_;
    ObjcObjects objects_{api_};
    std::shared_ptr<DynamicFontAtlas> atlas_;
    uint16_t page_;
    DynamicTextureMethods methods_;
    std::mutex mutex_;
    void* context_{};
    uint32_t gl_name_{};
    std::atomic<ObjcId> texture_{};
};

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
    return master && master->missing_glyph() && attach(proxy, master, texture, master->header(),
                                                        *master->missing_glyph(), std::nullopt);
}

bool ProxyRegistry::attach_page(ObjcId proxy, std::shared_ptr<const MasterFont> western,
                                const Header& header, const Glyph& missing,
                                std::shared_ptr<DynamicFontAtlas> atlas, uint16_t page,
                                DynamicTextureMethods methods) noexcept {
    if (!state_ || !proxy || !western || !atlas) return false;
    try {
        auto state = std::make_shared<ProxyState>(std::move(western), header, missing,
                                                  nullptr, nullptr, nullptr);
        state->dynamic_texture = std::make_unique<DynamicPageTexture>(api_, std::move(atlas), page, methods);
        return state_->insert(proxy, state, std::nullopt);
    } catch (...) {
        return false;
    }
}

bool ProxyRegistry::attach_diagnostic(ObjcId proxy,
                                      std::shared_ptr<const MasterFont> master,
                                      ObjcId texture, ProxyDiagnostic diagnostic) noexcept {
    if (state_ && !texture) {
        try {
            const auto page = state_->find(proxy);
            if (page && page->dynamic_texture && page->master == master) {
                // The caller has just attached this private page proxy and has
                // not handed it to a run or the page cache yet.
                std::const_pointer_cast<ProxyState>(page)->diagnostic = std::move(diagnostic);
                return true;
            }
        } catch (...) {
            return false;
        }
    }
    return master && master->missing_glyph() && attach(proxy, master, texture, master->header(),
                                                        *master->missing_glyph(), std::move(diagnostic));
}

bool ProxyRegistry::attach(ObjcId proxy, std::shared_ptr<const MasterFont> master,
                           ObjcId texture, const Header& header, const Glyph& missing,
                           std::optional<ProxyDiagnostic> diagnostic) noexcept {
    if (!state_ || !proxy || !master) return false;

    Selector release_selector{};
    Imp release_imp{};
    try {
        auto state = std::make_shared<ProxyState>(std::move(master), header, missing,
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
               active_context, KerningScope::pinned_state(plan)},
      owns_context_(true) {
    if (!context_.state) {
        state_ = state_for(proxy);
        context_.state = state_.get();
    }
    active_context = &context_;
}

ConstructionScope::~ConstructionScope() {
    finish();
}

ConstructionScope::ConstructionScope(ConstructionScope&& other) noexcept
    : state_(std::move(other.state_)), context_(other.context_),
      report_(other.report_), owns_context_(other.owns_context_),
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

        auto state = std::make_unique<CallbackState>(CallbackState{api, parent, registry.state_});
        api.objc_registerClassPair(proxy_class);
        callback_owner = std::move(state);
        callback_state.store(callback_owner.get(), std::memory_order_release);
        class_guard.release();
        return proxy_class;
    } catch (...) {
        return nullptr;
    }
}

const Header* proxy_header(ObjcId self, Selector) noexcept {
    if (active_context && active_context->proxy == self && active_context->state) {
        return &active_context->state->header;
    }
    const auto* callbacks = callback_state.load(std::memory_order_acquire);
    if (!callbacks) return nullptr;
    const auto found = callbacks->registry->read(self);
    const auto* state = found.get();
    return state ? &state->header : nullptr;
}

ObjcId proxy_texture(ObjcId self, Selector) noexcept {
    const auto* callbacks = callback_state.load(std::memory_order_acquire);
    if (!callbacks) return nullptr;
    std::shared_ptr<const ProxyState> dynamic;
    {
        const auto found = callbacks->registry->read(self);
        const auto* state = found.get();
        if (!state) return nullptr;
        if (state->diagnostic) state->texture_calls.fetch_add(1, std::memory_order_relaxed);
        if (!state->dynamic_texture) return state->texture;
        dynamic = found.entry->second;
    }
    return dynamic->dynamic_texture->for_draw();
}

const Glyph* proxy_data_for_glyph(ObjcId self, Selector, uint8_t) noexcept {
    auto* context = active_context;
    if (!context || context->proxy != self) {
        if (context) context->failed = true;
        return fallback_for(self);
    }
    const auto* state = context->state;
    if (!context->plan || !state) {
        context->failed = true;
        return state ? &state->missing_glyph : nullptr;
    }
    const auto position = context->glyph_cursor++;
    if (position >= context->plan->positions.size()) {
        context->failed = true;
        return &state->missing_glyph;
    }
    return &context->plan->positions[position].glyph;
}

constinit thread_local KerningScope* KerningScope::active_{};

KerningScope::KerningScope(const RunPlan& plan, std::span<const int16_t> kern_after,
                           const ProxyState* state) noexcept
    : plan_(&plan), kern_after_(kern_after), state_(state), previous_(active_) {
    active_ = this;
}

const ProxyState* KerningScope::pinned_state(const RunPlan& plan) noexcept {
    return active_ && active_->plan_ == &plan ? active_->state_ : nullptr;
}

KerningScope::~KerningScope() noexcept {
    for (auto link = &active_; *link; link = &(*link)->previous_) {
        if (*link == this) {
            *link = previous_;
            break;
        }
    }
}

const int16_t* KerningScope::lookup(const RunPlan& plan, size_t left) noexcept {
    const auto* scope = active_;
    if (!scope || scope->plan_ != &plan || left >= scope->kern_after_.size()) return nullptr;
    return &scope->kern_after_[left];
}

int16_t proxy_kerning(ObjcId self, Selector, uint8_t, uint8_t) noexcept {
    auto* context = active_context;
    if (!context) return 0;
    if (context->proxy != self || !context->plan || !context->state) {
        context->failed = true;
        return 0;
    }
    const auto right = context->kerning_cursor++;
    if (right == 0 || right >= context->plan->positions.size()) {
        context->failed = true;
        return 0;
    }
    const auto left = right - 1;
    if (const auto* cached = KerningScope::lookup(*context->plan, left)) return *cached;
    const auto left_codepoint = context->plan->positions[left].codepoint;
    const auto right_codepoint = context->plan->positions[right].codepoint;
    const auto* kerning = left_codepoint == 0x200B || right_codepoint == 0x200B ? nullptr :
        context->state->master->kerning_for(left_codepoint, right_codepoint);
    return kerning ? kerning->amount : 0;
}

uint8_t proxy_glyph_for_char(ObjcId, Selector, uint32_t) noexcept {
    return 0;
}

uint32_t proxy_char_for_glyph(ObjcId self, Selector, uint8_t) noexcept {
    const auto* callbacks = callback_state.load(std::memory_order_acquire);
    if (!callbacks) return 0;
    const auto found = callbacks->registry->read(self);
    const auto* state = found.get();
    return state ? state->missing_glyph.codepoint : 0;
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

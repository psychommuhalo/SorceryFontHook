#include "spirit_hook.h"
#include "pak_route_hook.h"

#include "sfh/hook_slot.h"
#include "sfh/objc_objects.h"
#include "sfh/ui_text_hook.h"

#include <atomic>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

namespace sfh {

struct SpiritHookState::State {
    struct NameHash {
        using is_transparent = void;
        std::size_t operator()(std::string_view name) const noexcept {
            return std::hash<std::string_view>{}(name);
        }
    };
    struct Translation {
        explicit Translation(std::string_view value) : display_name(value) {}
        std::string display_name;
        std::atomic<ObjcId> retained{};
    };
    struct LiveName {
        explicit LiveName(const ObjcObjects& runtime) noexcept : objects(runtime) {}
        ~LiveName() {
            objects.release(english);
            objects.release(chinese);
        }
        const ObjcObjects& objects;
        ObjcId english{};
        ObjcId chinese{};
    };
    struct LiveFile {
        LiveFile(const ObjcObjects& runtime, ObjcId file) noexcept
            : objects(runtime), filename(objects.retain(file)) {}
        ~LiveFile() { objects.release(filename); }
        const ObjcObjects& objects;
        ObjcId filename{};
    };
    struct ControllerText {
        ObjcClass cls{};
        ObjcMethod initializer{};
        ObjcId dictionary_class{};
        ObjcId string_class{};
        ObjcIvar current_spirit{};
        std::ptrdiff_t current_description{};
        std::ptrdiff_t current_god{};
        ObjcIvar description_label{};
        ObjcIvar heading_label{};
    };

    State(const RuntimeApi& api_value, const Config& config, const LocaleState* locale_state_value,
          Logger* logger_value, const std::shared_ptr<const LocalePak>& pak)
        : api(api_value), logger(logger_value), locale_state(locale_state_value) {
        mappings.reserve(config.spirit_names().size());
        const auto table = read_locale_pak_metadata(pak, "ui-strings.tsv");
        if (table.bytes.empty()) {
            for (const auto& mapping : config.spirit_names())
                mappings.try_emplace(mapping.original_name, mapping.display_name);
            return;
        }
        packed_names = true;
        std::string_view rows{reinterpret_cast<const char*>(table.bytes.data()), table.bytes.size()};
        while (!rows.empty()) {
            const auto end = rows.find('\n');
            auto row = rows.substr(0, end);
            rows.remove_prefix(end == rows.npos ? rows.size() : end + 1);
            if (!row.starts_with("exact\t")) continue;
            row.remove_prefix(6);
            const auto tab = row.find('\t');
            if (tab == row.npos || !config.spirit_name_for(row.substr(0, tab))) continue;
            mappings.try_emplace(std::string(row.substr(0, tab)), row.substr(tab + 1));
        }
    }

    RuntimeApi api;
    ObjcObjects objects{api, ObjcObjects::Lookup::cached};
    std::unordered_map<std::string, Translation, NameHash, std::equal_to<>> mappings;
    Logger* logger{};
    const LocaleState* locale_state{};
    ObjcClass spirit_class{};
    ObjcIvar name_label{};
    ObjcMethod method{};
    OriginalImpSlot original;
    ControllerText controller;
    OriginalImpSlot original_controller;
    HookGate* gate{};
    std::atomic_flag mapping_logged = ATOMIC_FLAG_INIT;
    std::mutex live_mutex;
    std::unordered_map<ObjcId, std::shared_ptr<LiveName>> live;
    std::unordered_map<ObjcId, std::shared_ptr<LiveFile>> live_controllers;
    std::atomic<bool> tracking{};
    bool packed_names{};
    bool tracking_controllers{};
    bool listening{};
    bool prepared{};
    bool stage_started{};
    bool retired{};
};

namespace {

constexpr std::string_view spirit_encoding =
    "@44@0:4{CGRect={CGPoint=ff}{CGSize=ff}}8@24@28i32i36i40";
constexpr std::string_view file_encoding = "@12@0:4@8";
constexpr std::string_view dictionary_encoding = "@16@0:4@8@12";

using SpiritFn = ObjcId (*)(ObjcId, Selector, SpiritFrame, ObjcId, ObjcId,
                            std::int32_t, std::int32_t, std::int32_t);
using ControllerFn = ObjcId (*)(ObjcId, Selector, ObjcId);
using FormatFn = ObjcId (*)(ObjcId, Selector, ObjcId, ...);

HookStateSlot<SpiritHookState::State> hook_state;
HookSlot retired_original;
HookSlot retired_controller;
LocaleDeallocHook spirit_cleanup;
LocaleDeallocHook controller_cleanup;
std::mutex hook_install_mutex;
thread_local bool initializing_spirit{};

void remember_name(SpiritHookState::State& state, ObjcId view, ObjcId english, ObjcId chinese) noexcept {
    if (!view || !state.tracking.load(std::memory_order_acquire)) return;
    std::shared_ptr<SpiritHookState::State::LiveName> previous;
    try {
        std::shared_ptr<SpiritHookState::State::LiveName> next;
        if (english && chinese && english != chinese) {
            next = std::make_shared<SpiritHookState::State::LiveName>(state.objects);
            next->english = state.objects.retain(english);
            next->chinese = state.objects.retain(chinese);
            if (!next->english || !next->chinese) next.reset();
        }
        std::lock_guard lock{state.live_mutex};
        if (const auto current = state.live.find(view); current != state.live.end()) {
            previous = std::exchange(current->second, std::move(next));
            if (!current->second) state.live.erase(current);
        } else if (next) {
            state.live.emplace(view, std::move(next));
        }
    } catch (...) {
    }
}

template <auto Live, LocaleDeallocHook& Cleanup>
void spirit_dealloc(ObjcId self, Selector command) noexcept {
    {
        const auto state = hook_state.acquire();
        if (state) {
            auto& live = state.get()->*Live;
            typename std::remove_reference_t<decltype(live)>::node_type removed;
            {
                std::lock_guard lock{state->live_mutex};
                removed = live.extract(self);
            }
        }
    }
    Cleanup.forward(self, command);
}

Imp lookup(const RuntimeApi& api, ObjcId receiver, Selector selector, std::string_view encoding) {
    const auto cls = receiver ? api.object_getClass(receiver) : nullptr;
    const auto method = cls && selector ? api.class_getInstanceMethod(cls, selector) : nullptr;
    return method && encoding_equals(api.method_getTypeEncoding(method), encoding)
        ? api.objc_msg_lookup(receiver, selector) : nullptr;
}

template <typename Result, typename... Args>
Result send(SpiritHookState::State& state, ObjcId receiver, const char* name,
            std::string_view encoding, Args... args) {
    const auto selector = state.api.sel_registerName(name);
    if (const auto imp = lookup(state.api, receiver, selector, encoding))
        return typed_imp<Result (*)(ObjcId, Selector, Args...)>(imp)(receiver, selector, args...);
    if constexpr (!std::is_void_v<Result>) return {};
}

void refresh_controller(SpiritHookState::State& state, ObjcId controller, ObjcId filename,
                        LocaleMode mode) {
    const auto& text = state.controller;
    const auto& objects = state.objects;
    const auto dictionary = send<ObjcId>(state, text.dictionary_class, "dictionaryWithResource:ofType:",
                                         dictionary_encoding, filename, ObjcId{});
    const auto entry = [&](ObjcId source, ObjcId key) {
        return key ? send<ObjcId>(state, source, "objectForKeyedSubscript:", file_encoding, key) : nullptr;
    };
    const auto spirits = dictionary ? entry(dictionary, objects.string_with_utf8("spirits")) : nullptr;
    auto description = spirits ? entry(spirits, state.api.object_getIvar(controller, text.current_spirit)) : nullptr;
    if (spirits && !description) description = entry(spirits, objects.string_with_utf8("other"));

    // This ARC ivar owns its string. Retain the replacement before dropping the old value.
    auto* storage = reinterpret_cast<std::byte*>(controller) + text.current_description;
    ObjcId previous{};
    std::memcpy(&previous, storage, sizeof(previous));
    if (description && objects.utf8_string(description) && description != previous) {
        if (const auto replacement = objects.retain(description)) {
            std::memcpy(storage, &replacement, sizeof(replacement));
            objects.release(previous);
        }
    }

    const auto view = send<ObjcId>(state, controller, "spiritView", "@8@0:4");
    if (!view) return;
    std::int32_t god{};
    std::memcpy(&god, reinterpret_cast<const std::byte*>(controller) + text.current_god, sizeof(god));
    // The game uses 0 for the spirit guide and 1 when the player has neither a spirit nor a god.
    if (god == 1) {
        description = localized_ui_title(objects.string_with_utf8(
            "You are empty. No presence walks beside you. You have no Spirit, and no God."), mode);
    } else {
        std::memcpy(&description, storage, sizeof(description));
        if (const auto label = state.api.object_getIvar(view, text.heading_label)) {
            ObjcId heading{};
            if (god == 0) {
                heading = localized_ui_title(objects.string_with_utf8("Your Spirit is the"), mode);
            } else {
                const auto female = send<std::int32_t>(state, controller, "isGodFemale", "i8@0:4");
                const auto format = objects.string_with_utf8("Your %@ is");
                const auto god_name = objects.string_with_utf8(female ? "Goddess" : "God");
                const auto selector = state.api.sel_registerName("stringWithFormat:");
                if (format && god_name) {
                    if (const auto imp = lookup(state.api, text.string_class, selector, file_encoding))
                        heading = typed_imp<FormatFn>(imp)(text.string_class, selector, format, god_name);
                }
            }
            if (heading) refresh_spirit_name_label(state.api, label, heading);
        }
    }
    if (description)
        refresh_spirit_name_label(state.api, state.api.object_getIvar(view, text.description_label), description);
    send<void>(state, controller, "refreshTextContent", "v8@0:4");
    relayout_localized_view(state.api, view);
}

template <typename Record, typename Refresh>
void refresh_live(SpiritHookState::State& state,
                  const std::unordered_map<ObjcId, std::shared_ptr<Record>>& live, Refresh refresh) {
    std::vector<std::pair<ObjcId, std::shared_ptr<Record>>> work;
    {
        std::lock_guard lock{state.live_mutex};
        work.assign(live.begin(), live.end());
    }
    for (const auto& [object, record] : work) {
        ObjcId retained{};
        {
            std::lock_guard lock{state.live_mutex};
            const auto current = live.find(object);
            if (current != live.end() && current->second == record) retained = state.objects.retain(object);
        }
        if (!retained) continue;
        try {
            refresh(retained, *record);
        } catch (...) {
        }
        state.objects.release(retained);
    }
}

void refresh_names(void* context, LocaleMode mode) noexcept {
    auto& state = *static_cast<SpiritHookState::State*>(context);
    const auto call = state.gate->enter();
    if (!call.extension_enabled() || !state.tracking.load(std::memory_order_acquire)) return;
    try {
        refresh_live(state, state.live, [&](ObjcId view, const auto& name) {
            if (const auto label = state.api.object_getIvar(view, state.name_label)) {
                refresh_spirit_name_label(state.api, label, mode == LocaleMode::zh ? name.chinese : name.english);
                relayout_localized_view(state.api, view);
            }
        });
        refresh_live(state, state.live_controllers, [&](ObjcId controller, const auto& file) {
            refresh_controller(state, controller, file.filename, mode);
        });
    } catch (...) {
    }
}

ObjcId controller_hook(ObjcId self, Selector command, ObjcId filename) noexcept {
    const auto state = hook_state.acquire();
    const auto original = state ? state->original_controller.wait() : retired_controller.load();
    if (!original) return nullptr;
    const auto delegate = [&]() noexcept -> ObjcId {
        try {
            return typed_imp<ControllerFn>(original)(self, command, filename);
        } catch (...) {
            return nullptr;
        }
    };
    if (!state) return delegate();
    const auto call = state->gate->enter();
    const auto result = delegate();
    try {
        if (result && filename && call.extension_enabled() &&
            state->tracking.load(std::memory_order_acquire) && state->tracking_controllers) {
            auto file = std::make_shared<SpiritHookState::State::LiveFile>(state->objects, filename);
            if (file->filename) {
                std::lock_guard lock{state->live_mutex};
                auto& record = state->live_controllers[result];
                record.swap(file);
            }
        }
    } catch (...) {
    }
    return result;
}

ObjcId spirit_hook(ObjcId self, Selector command, SpiritFrame frame,
                   ObjcId name, ObjcId description, std::int32_t is_spirit,
                   std::int32_t no_spirit, std::int32_t is_female) noexcept {
    const auto state = hook_state.acquire();
    const auto original = state ? state->original.wait() : retired_original.load();
    if (!original) return nullptr;
    const auto delegate = [&](ObjcId selected_name) noexcept -> ObjcId {
        try {
            return typed_imp<SpiritFn>(original)(self, command, frame, selected_name,
                                                  description, is_spirit, no_spirit, is_female);
        } catch (...) {
            return nullptr;
        }
    };
    if (!state) return delegate(name);
    auto call = state->gate->enter();
    if (!call.extension_enabled() || initializing_spirit) return delegate(name);
    const bool chinese = !state->locale_state || state->locale_state->mode() == LocaleMode::zh;
    const bool track = state->tracking.load(std::memory_order_acquire);
    if (!chinese && !track) return delegate(name);
    const ReentrancyGuard initializing{initializing_spirit};

    const auto apply = [&](ObjcId replacement) noexcept {
        const auto view = delegate(chinese && replacement ? replacement : name);
        if (track) remember_name(*state, view, name, replacement);
        return view;
    };
    if (!name) return apply(nullptr);

    try {
        const auto& objects = state->objects;
        const auto* original_utf8 = objects.utf8_string(name);
        if (!original_utf8) return apply(nullptr);
        const auto mapping = state->mappings.find(std::string_view{original_utf8});
        if (mapping == state->mappings.end()) return apply(nullptr);
        auto& translation = mapping->second;
        if (!state->packed_names) remember_ui_pair(mapping->first, translation.display_name);
        auto replacement = translation.retained.load(std::memory_order_acquire);
        if (!replacement) {
            replacement = objects.string_with_utf8(translation.display_name.c_str());
            if (!replacement) return apply(nullptr);
            if (const auto retained = objects.retain(replacement)) {
                ObjcId existing{};
                if (translation.retained.compare_exchange_strong(existing, retained,
                                                                  std::memory_order_acq_rel)) {
                    replacement = retained;
                } else {
                    objects.release(retained);
                    replacement = existing;
                }
            }
        }
        if (state->logger && !state->mapping_logged.test_and_set(std::memory_order_relaxed)) {
            state->logger->write(LogSeverity::info, "spirit name mapped %s -> %s",
                                 mapping->first.c_str(), translation.display_name.c_str());
        }
        return apply(replacement);
    } catch (...) {
        return apply(nullptr);
    }
}

}

SpiritHookState::SpiritHookState(const RuntimeApi& api, const Config& config,
                                 const LocaleState* locale_state, Logger* logger,
                                 const std::shared_ptr<const LocalePak>& pak) noexcept {
    try {
        if (!config.spirit_names().empty()) {
            state_ = std::make_shared<State>(api, config, locale_state, logger, pak);
        }
    } catch (...) {
    }
}

SpiritHookState::~SpiritHookState() noexcept {
    retire_after_rollback();
}

bool SpiritHookState::prepare(RuntimeBridge& bridge, HookGate& gate) noexcept {
    if (!state_) return false;
    try {
        std::lock_guard install_lock{hook_install_mutex};
        if (state_->prepared || state_->stage_started || state_->retired) return false;
        const auto& api = state_->api;
        if (!api.objc_getClass || !api.sel_registerName || !api.class_getInstanceMethod ||
            !api.method_getImplementation || !api.method_getTypeEncoding ||
            !api.method_setImplementation || !api.object_getClass || !api.objc_msg_lookup) {
            return false;
        }

        const auto spirit_class = api.objc_getClass("SpiritView");
        const auto string_class = api.objc_getClass("NSString");
        const auto spirit_selector = bridge.selector(
            "initWithFrame:spiritName:description:isSpirit:noSpirit:isFemale:");
        const auto utf8_selector = bridge.selector("UTF8String");
        const auto string_selector = bridge.selector("stringWithUTF8String:");
        const auto spirit_method = spirit_class
            ? api.class_getInstanceMethod(spirit_class, spirit_selector) : nullptr;
        const auto utf8_method = string_class
            ? api.class_getInstanceMethod(string_class, utf8_selector) : nullptr;
        const auto string_method = bridge.class_method("NSString", string_selector);
        if (!spirit_class || !string_class || !spirit_method || !utf8_method || !string_method ||
            !encoding_equals(api.method_getTypeEncoding(spirit_method), spirit_encoding) ||
            !encoding_equals(api.method_getTypeEncoding(utf8_method), "r*8@0:4") ||
            !encoding_equals(api.method_getTypeEncoding(string_method), "@12@0:4r*8")) {
            return false;
        }

        state_->spirit_class = spirit_class;
        state_->method = spirit_method;
        if (state_->locale_state && api.object_getIvar && api.ivar_getTypeEncoding) {
            const auto object_ivar = [&](ObjcClass cls, const char* name) -> ObjcIvar {
                const auto ivar = bridge.validated_ivar(cls, name);
                const auto encoding = ivar ? api.ivar_getTypeEncoding(ivar) : nullptr;
                return encoding && *encoding == '@' ? ivar : nullptr;
            };
            state_->name_label = object_ivar(spirit_class, "_nameLabel");

            const auto controller = api.objc_getClass("SpiritViewController");
            const auto dictionary = api.objc_getClass("NSDictionary");
            const auto initializer = bridge.instance_method("SpiritViewController", bridge.selector("initWithFile:"));
            const auto view = bridge.instance_method("SpiritViewController", bridge.selector("spiritView"));
            const auto refresh = bridge.instance_method("SpiritViewController", bridge.selector("refreshTextContent"));
            const auto load = bridge.class_method("NSDictionary", bridge.selector("dictionaryWithResource:ofType:"));
            const auto current_spirit = object_ivar(controller, "_currentSpirit");
            const auto current_description = object_ivar(controller, "_currentSpiritDescription");
            const auto current_god = bridge.validated_ivar(controller, "_currentGod");
            const auto description_label = object_ivar(spirit_class, "_descriptionLabel");
            const auto heading_label = object_ivar(spirit_class, "_yourSpiritIsLabel");
            const auto matches = [&](ObjcMethod method, std::string_view encoding) {
                return method && encoding_equals(api.method_getTypeEncoding(method), encoding);
            };
            if (controller && dictionary && current_spirit && current_description && current_god &&
                description_label && heading_label && encoding_equals(api.ivar_getTypeEncoding(current_god), "i") &&
                matches(initializer, file_encoding) && matches(view, "@8@0:4") &&
                matches(refresh, "v8@0:4") && matches(load, dictionary_encoding)) {
                state_->controller = {controller, initializer, reinterpret_cast<ObjcId>(dictionary),
                                      reinterpret_cast<ObjcId>(string_class), current_spirit,
                                      api.ivar_getOffset(current_description), api.ivar_getOffset(current_god),
                                      description_label, heading_label};
            }
        }
        state_->gate = &gate;
        gate.disable();
        if (!hook_state.install(state_)) {
            return false;
        }
        state_->prepared = true;
        return true;
    } catch (...) {
        hook_state.clear(state_.get());
        return false;
    }
}

bool SpiritHookState::stage(HookTransaction& transaction) noexcept {
    if (!state_) return false;
    try {
        std::lock_guard install_lock{hook_install_mutex};
        if (!state_->prepared || state_->stage_started || state_->retired) return false;
        state_->stage_started = true;
        const auto checkpoint = transaction.checkpoint();
        const auto original = transaction.stage(state_->method, spirit_encoding,
                                                callback_imp(&spirit_hook), state_->original);
        if (!original) return false;
        retired_original.store(original);
        if (state_->name_label && !spirit_cleanup.stage(state_->api, transaction, state_->spirit_class,
                callback_imp(&spirit_dealloc<&State::live, spirit_cleanup>))) {
            state_->name_label = nullptr;
        }
        if (const auto initializer = state_->controller.initializer) {
            const auto optional_checkpoint = transaction.checkpoint();
            if (const auto controller_imp = transaction.stage(initializer, file_encoding,
                    callback_imp(&controller_hook), state_->original_controller)) {
                retired_controller.store(controller_imp);
                state_->tracking_controllers = controller_cleanup.stage(state_->api, transaction,
                    state_->controller.cls, callback_imp(&spirit_dealloc<&State::live_controllers, controller_cleanup>));
            }
            if (!state_->tracking_controllers && !transaction.rollback_to(optional_checkpoint)) return false;
        }
        if (state_->name_label || state_->tracking_controllers) {
            state_->listening = state_->locale_state->register_refresh_listener(state_.get(), &refresh_names);
            if (!state_->listening) {
                transaction.rollback_to(checkpoint);
                return false;
            }
            state_->tracking.store(true, std::memory_order_release);
        }
        if (state_->logger) {
            state_->logger->write(LogSeverity::info, "spirit name hook staged mappings=%u",
                                 static_cast<unsigned>(state_->mappings.size()));
        }
        return true;
    } catch (...) {
        return false;
    }
}

void SpiritHookState::retire_after_rollback() noexcept {
    if (!state_) return;
    try {
        std::lock_guard install_lock{hook_install_mutex};
        if (!state_->prepared || state_->retired) return;
        state_->retired = true;
        state_->prepared = false;
        state_->tracking.store(false, std::memory_order_release);
        if (std::exchange(state_->listening, false))
            state_->locale_state->unregister_refresh_listener(state_.get());
        hook_state.clear(state_.get());
        state_->live.clear();
        state_->live_controllers.clear();
        if (state_->stage_started) {
            for (auto& [name, translation] : state_->mappings) {
                if (const auto retained =
                        translation.retained.exchange(nullptr, std::memory_order_acq_rel)) {
                    state_->objects.release(retained);
                }
            }
        }
    } catch (...) {
    }
}

}

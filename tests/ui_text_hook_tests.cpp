#include "sfh/ui_text_hook.h"
#include "sfh/locale.h"
#include "test_framework.h"

#include <array>
#include <bit>
#include <chrono>
#include <cstddef>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <set>
#include <string>
#include <string_view>

namespace {

struct Method {
    std::string_view owner;
    std::string_view selector;
    const char* encoding;
    sfh::Imp implementation;
};

template <typename Function>
sfh::Imp imp(Function function) {
    return std::bit_cast<sfh::Imp>(function);
}

const std::string_view classes[]{
    "GSPlaceholderString", "NSString", "NSStringMeta", "AP_Label", "AP_Button", "AP_AlertView",
    "NXConstantString", "NSAttributedString", "NSMutableAttributedString", "NSNumber",
    "GSMutableString", "NSMutableString", "TooltipView", "GSAttributedString",
    "GSMutableAttributedString", "AdventureSheet", "DiceGameViewController", "DiceGame", "AP_View",
    "INKMarkupParser", "INKMarkupParserMeta", "ChunkView", "SimpleChunkView", "SimpleOptionButton",
    "InventoryViewController", "InventoryView", "SpellcastingViewController", "SpellDescriptionView",
    "SpellBookPrefacePageView", "AP_WebView", "NSDictionary", "NSDictionaryMeta", "ResourceList",
    "TimeWidgetRewindButton", "SecondaryView", "DiceInfoBox", "DiceDialogueView"};
const std::string_view selectors[]{
    "UTF8String", "stringWithUTF8String:", "initWithFormat:locale:arguments:", "setText:",
    "setTitle:forState:", "setTitle:", "setMessage:", "retain", "release", "setAttributedText:",
    "string", "length", "mutableCopy", "replaceCharactersInRange:withString:", "alloc",
    "appendFormat:", "appendString:", "stringByAppendingFormat:", "stringByAppendingString:",
    "initWithString:hasDownWidget:", "initWithString:attributes:", "initialSummaryText",
    "diceGameViewDidChooseOption:", "buttonTitleAtIndex:", "processDiceDialogue:creatingDialogue:appending:",
    "diceValueString:asPlural:", "areOrIs:", "dealloc", "setNeedsLayout", "layoutIfNeeded",
    "setString:", "superview", "attributedStringFromMarkedUpString:withFont:customStyles:options:",
    "initWithJsonIndexFilename:", "dictionaryWithResource:ofType:", "objectForKeyedSubscript:",
    "allKeysForObject:", "firstObject", "count", "objectAtIndex:", "removeAllObjects", "removeFromSuperview",
    "addInventoryCategoryButtons", "createOrRefreshCategoryView", "spellbookContents", "spellComplete",
    "currentSpellName", "layoutDescriptionLabel", "initWithFrame:bodyText:", "refreshText", "loadHtmlResource:",
    "sizeToFit", "layoutTitle", "show", "initWithState:story:parameters:", "opponentData", "setOpponentData:",
    "objectForKey:", "initWithText:", "initWithText:bid:thinkingText:", "text"};

enum AttributedMethod : std::size_t {
    attributed_setter = 11, attributed_text, string_length, constant_length, mutable_copy,
    replace_characters, attributed_release,
    ns_alloc, gsmut_append_str, gsmut_append_fmt, ns_append_copy, ns_append_fmt,
    tooltip_init_method, gs_attr_init_method, gsmut_attr_init_method,
    mut_append_str_method, adv_initial_summary_method, dice_option_method, alert_button_title_method,
    dice_dialogue_method, dice_value_method, dice_verb_method, view_dealloc_method,
    button_dealloc_method, view_dirty_method, view_layout_method, view_retain_method,
    view_release_method, attr_retain_method, copy_retain_method, attr_release_method,
    label_dealloc_method, alert_dealloc_method, mutable_utf8_method, mutable_set_string_method,
    view_parent_method, markup_method, method_count
};
std::array<Method, method_count> methods{};
sfh::ObjcId seen_text{};
sfh::ObjcId seen_locale{};
sfh::ObjcId seen_arg0{};
sfh::ObjcId seen_arg1{};
sfh::ObjcId seen_receiver{};
int seen_number{};
int utf8_calls{};
bool fail_attributed_stage{};
bool extended_format_capture{};
bool render_bilingual_formats{};
bool append_during_format{};
std::string replacement;
std::string appended_buffer;
std::string appended_copy_result;
std::set<std::string> retained_strings;
alignas(8) char constant_hit[] = "DAY %d";
alignas(8) char constant_miss[] = "TRY %d";
alignas(8) char constant_cancel[] = "Cancel";
alignas(8) char number_marker[] = "NSNumber";
bool constant_fixture{};

struct LiveView {
    bool button{};
    const char* owner{};
    sfh::ObjcId parent{};
    bool destroyed{};
    int dirty{};
    int layouts{};
    int forwards{};
    std::string plain;
    std::array<std::string, 2> titles;
};
std::array<LiveView, 3> live_views{};
int live_references{};
int attribute_references{};
int copy_references{};
int super_dealloc_calls{};
bool allow_local_dealloc{};
bool reenter_live_setter{};

struct ResourceView {
    const char* owner{};
    std::array<sfh::ObjcId, 6> slots{};
    unsigned updates{};
    bool destroyed{};
};

enum Resource : std::size_t {
    inventory_controller, inventory_visual, spell_controller, spell_visual, preface_visual, credits_visual,
    inventory_root, categories_en, categories_zh, active_category_en, active_category_zh, inventory_names,
    inventory_button_list, inventory_button, category_keys, spell_data_en, spell_data_zh, spell_row_en, spell_row_zh,
    preface_root, preface_pages, preface_row, tooltip_visual, rewind_visual, native_alert,
    dice_game, dice_parameters, opponent_en, opponent_zh, dice_info, dice_dialogue, resource_count
};
std::array<ResourceView, resource_count> resource_views{};
bool secondary_runtime{};
bool secondary_chinese{};
unsigned inventory_loads{};
unsigned spell_loads{};
unsigned preface_loads{};
unsigned nil_dictionary_keys{};
bool has_spell_name{};

sfh::ObjcId resource_object(Resource resource) { return reinterpret_cast<sfh::ObjcId>(&resource_views[resource]); }

ResourceView* find_resource_view(sfh::ObjcId object) {
    for (auto& view : resource_views) if (reinterpret_cast<sfh::ObjcId>(&view) == object) return &view;
    return nullptr;
}

sfh::ObjcId live_object(LiveView& view) { return reinterpret_cast<sfh::ObjcId>(&view); }

LiveView* find_live_view(sfh::ObjcId object) {
    for (auto& view : live_views) if (live_object(view) == object) return &view;
    return nullptr;
}

struct AttributedFixture {
    struct Text {
        sfh::ObjcId plain{};
        int font{};
        int color{};
        int paragraph_style{};
    };
    struct Range { uint32_t location; uint32_t length; };

    Text original{};
    Text copy{};
    sfh::ObjcId seen{};
    sfh::ObjcId nested_seen{};
    Text seen_value{};
    Range replaced_range{};
    unsigned reads{};
    unsigned copies{};
    unsigned replacements{};
    unsigned releases{};
    unsigned releases_at_forward{};
    unsigned forwards{};
    bool fail_copy{};
    bool fail_replace{};
    bool reenter_on_read{};
};
AttributedFixture attributed;

sfh::ObjcId as_object(const char* text) {
    return reinterpret_cast<sfh::ObjcId>(const_cast<char*>(text));
}

void invoke_attributed_setter(sfh::ObjcId value, sfh::ObjcId view = nullptr);

const char* utf8_string(sfh::ObjcId self, sfh::Selector) {
    ++utf8_calls;
    return reinterpret_cast<const char*>(self);
}

sfh::ObjcId string_with_utf8(sfh::ObjcId, sfh::Selector, const char* text) {
    if (constant_fixture) {
        const auto& stored = *retained_strings.emplace(text).first;
        return reinterpret_cast<sfh::ObjcId>(const_cast<char*>(stored.c_str()));
    }
    replacement = text;
    return reinterpret_cast<sfh::ObjcId>(replacement.data());
}

sfh::ObjcId retain(sfh::ObjcId self, sfh::Selector) { return self; }
void release(sfh::ObjcId, sfh::Selector) {}
const char* mutable_utf8(sfh::ObjcId, sfh::Selector) { return appended_buffer.c_str(); }
void mutable_set_string(sfh::ObjcId, sfh::Selector, sfh::ObjcId text) {
    appended_buffer = reinterpret_cast<const char*>(text);
}

sfh::ObjcId attributed_string(sfh::ObjcId self, sfh::Selector) {
    ++attributed.reads;
    if (attributed.reenter_on_read) {
        attributed.reenter_on_read = false;
        invoke_attributed_setter(self);
        attributed.nested_seen = attributed.seen;
    }
    return reinterpret_cast<AttributedFixture::Text*>(self)->plain;
}

uint32_t utf16_length(sfh::ObjcId self, sfh::Selector) {
    const auto count = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
        reinterpret_cast<const char*>(self), -1, nullptr, 0);
    return count > 0 ? static_cast<uint32_t>(count - 1) : 0;
}

sfh::ObjcId copy_attributed(sfh::ObjcId self, sfh::Selector) {
    ++attributed.copies;
    if (attributed.fail_copy) return nullptr;
    attributed.copy = *reinterpret_cast<AttributedFixture::Text*>(self);
    if (allow_local_dealloc) copy_references = 1;
    return reinterpret_cast<sfh::ObjcId>(&attributed.copy);
}

void replace_attributed(sfh::ObjcId self, sfh::Selector, AttributedFixture::Range range,
                        sfh::ObjcId text) {
    ++attributed.replacements;
    if (attributed.fail_replace) throw 1;
    attributed.replaced_range = range;
    reinterpret_cast<AttributedFixture::Text*>(self)->plain = text;
}

void release_attributed(sfh::ObjcId, sfh::Selector) {
    ++attributed.releases;
    if (copy_references && --copy_references) return;
    attributed.copy = {};
}

sfh::ObjcId retain_view(sfh::ObjcId self, sfh::Selector) { ++live_references; return self; }
void release_view(sfh::ObjcId, sfh::Selector) { --live_references; }
sfh::ObjcId retain_attr(sfh::ObjcId self, sfh::Selector) { ++attribute_references; return self; }
void release_attr(sfh::ObjcId, sfh::Selector) { --attribute_references; }
sfh::ObjcId retain_copy(sfh::ObjcId self, sfh::Selector) {
    ++copy_references;
    return self;
}
void original_dealloc(sfh::ObjcId self, sfh::Selector) { find_live_view(self)->destroyed = true; }
void original_set_needs_layout(sfh::ObjcId self, sfh::Selector) { ++find_live_view(self)->dirty; }
void original_layout(sfh::ObjcId self, sfh::Selector) { ++find_live_view(self)->layouts; }
sfh::ObjcId original_superview(sfh::ObjcId self, sfh::Selector) {
    const auto view = find_live_view(self);
    return view ? view->parent : nullptr;
}

void original_attributed(sfh::ObjcId self, sfh::Selector, sfh::ObjcId value) {
    ++attributed.forwards;
    attributed.seen = value;
    attributed.releases_at_forward = attributed.releases;
    attributed.seen_value = value ? *reinterpret_cast<AttributedFixture::Text*>(value)
                                  : AttributedFixture::Text{};
    if (auto* view = find_live_view(self)) ++view->forwards;
}

sfh::Selector fake_selector(const char* name);

sfh::ObjcId original_format(sfh::ObjcId self, sfh::Selector, sfh::ObjcId text,
                            sfh::ObjcId locale, std::va_list arguments) {
    seen_text = text;
    seen_locale = locale;
    if (append_during_format) {
        append_during_format = false;
        using AppendFn = void (*)(sfh::ObjcId, sfh::Selector, sfh::ObjcId, ...);
        std::bit_cast<AppendFn>(methods[gsmut_append_fmt].implementation)(
            as_object("mutstr"), fake_selector("appendFormat:"), as_object(" (Game +%d)"), 4);
        return self;
    }
    if (render_bilingual_formats) {
        std::string rendered;
        const std::string_view fmt = reinterpret_cast<const char*>(text);
        for (std::size_t pos = 0; pos < fmt.size(); ++pos) {
            if (fmt.substr(pos).starts_with("%@")) {
                const auto argument = va_arg(arguments, sfh::ObjcId);
                rendered += reinterpret_cast<const char*>(argument);
                ++pos;
            } else {
                rendered += fmt[pos];
            }
        }
        return string_with_utf8(nullptr, nullptr, rendered.c_str());
    }
    if (extended_format_capture) {
        const std::string_view fmt = reinterpret_cast<const char*>(text);
        if (fmt.find("$d") != fmt.npos && fmt.find("$@") != fmt.npos) {
            seen_number = va_arg(arguments, int);
            seen_arg0 = va_arg(arguments, sfh::ObjcId);
        } else if (fmt.find("%d") != fmt.npos && fmt.find("%@") != fmt.npos) {
            seen_number = va_arg(arguments, int);
            seen_arg0 = va_arg(arguments, sfh::ObjcId);
        } else if (fmt.find("%@") != fmt.npos) {
            seen_arg0 = va_arg(arguments, sfh::ObjcId);
            if (fmt.find("%@", fmt.find("%@") + 2) != fmt.npos) {
                seen_arg1 = va_arg(arguments, sfh::ObjcId);
            }
        } else if (fmt.find("%d") != fmt.npos) {
            seen_number = va_arg(arguments, int);
        }
        return text;
    }
    seen_number = va_arg(arguments, int);
    return self;
}

sfh::ObjcId fake_ns_alloc(sfh::ObjcId, sfh::Selector) {
    return as_object("placeholder");
}

void fake_append_string(sfh::ObjcId, sfh::Selector, sfh::ObjcId text) {
    seen_text = text;
    if (text) appended_buffer += reinterpret_cast<const char*>(text);
}

void original_append_format(sfh::ObjcId, sfh::Selector, sfh::ObjcId text, ...) {
    seen_text = text;
}

sfh::ObjcId fake_string_by_appending(sfh::ObjcId self, sfh::Selector, sfh::ObjcId text) {
    seen_receiver = self;
    seen_text = text;
    appended_copy_result = std::string(reinterpret_cast<const char*>(self)) +
        std::string(reinterpret_cast<const char*>(text));
    if (render_bilingual_formats) return string_with_utf8(nullptr, nullptr, appended_copy_result.c_str());
    return as_object(appended_copy_result.c_str());
}

sfh::ObjcId original_string_by_appending_format(sfh::ObjcId self, sfh::Selector, sfh::ObjcId text, ...) {
    seen_receiver = self;
    seen_text = text;
    return self;
}

sfh::ObjcId original_tooltip_init(sfh::ObjcId self, sfh::Selector, sfh::ObjcId text, std::int32_t widget) {
    seen_text = text;
    seen_number = widget;
    return self;
}

sfh::ObjcId original_attr_init(sfh::ObjcId self, sfh::Selector, sfh::ObjcId text, sfh::ObjcId attrs) {
    seen_text = text;
    seen_locale = attrs;
    return self;
}

sfh::ObjcId original_markup(sfh::ObjcId self, sfh::Selector, sfh::ObjcId text, sfh::ObjcId font,
                            sfh::ObjcId styles, std::uint32_t options) {
    using InitFn = sfh::ObjcId (*)(sfh::ObjcId, sfh::Selector, sfh::ObjcId, sfh::ObjcId);
    seen_number = static_cast<int>(options);
    seen_arg0 = font;
    return std::bit_cast<InitFn>(methods[gs_attr_init_method].implementation)(
        self, fake_selector("initWithString:attributes:"), text, styles);
}

struct NativeFrame { float x, y, width, height; };
void original_setter(sfh::ObjcId self, sfh::Selector command, sfh::ObjcId text);

sfh::ObjcId resource_dictionary_load(sfh::ObjcId, sfh::Selector, sfh::ObjcId name, sfh::ObjcId type) {
    if (type && std::string_view{reinterpret_cast<const char*>(type)} == "minjson" &&
        std::string_view{reinterpret_cast<const char*>(name)} == "monk")
        return resource_object(secondary_chinese ? opponent_zh : opponent_en);
    if (type) return nullptr;
    const std::string_view path = reinterpret_cast<const char*>(name);
    if (path == "inventory.json") {
        ++inventory_loads;
        return resource_object(inventory_root);
    }
    if (path == "spellBook.json") {
        ++preface_loads;
        return resource_object(preface_root);
    }
    return nullptr;
}

sfh::ObjcId resource_dictionary_key(sfh::ObjcId self, sfh::Selector, sfh::ObjcId key) {
    if (!key) {
        ++nil_dictionary_keys;
        return nullptr;
    }
    const std::string_view text = reinterpret_cast<const char*>(key);
    if (self == resource_object(dice_parameters) && text == "opponent") return as_object("monk");
    if (self == resource_object(opponent_en) && text == "name") return as_object("Monk");
    if (self == resource_object(opponent_zh) && text == "name") return as_object("僧人");
    if (self == resource_object(inventory_root) && text == "categories")
        return resource_object(secondary_chinese ? categories_zh : categories_en);
    if (self == resource_object(categories_en) && text == "potions") return resource_object(active_category_en);
    if (self == resource_object(categories_zh) && text == "potions") return resource_object(active_category_zh);
    if (self == resource_object(spell_data_en) && text == "ZAP") return resource_object(spell_row_en);
    if (self == resource_object(spell_data_zh) && text == "ZAP") return resource_object(spell_row_zh);
    if (self == resource_object(spell_row_en) && text == "summary") return as_object("Lightning flash");
    if (self == resource_object(spell_row_zh) && text == "summary") return as_object("闪电");
    if (self == resource_object(preface_root) && text == "pages") return resource_object(preface_pages);
    if (self == resource_object(preface_row) && text == "name") return as_object("preface");
    if (self == resource_object(preface_row) && text == "bodyText")
        return as_object(secondary_chinese ? "卷首文" : "Spellbook preface");
    return nullptr;
}

sfh::ObjcId resource_keys(sfh::ObjcId self, sfh::Selector, sfh::ObjcId value) {
    if ((self == resource_object(categories_en) && value == resource_object(active_category_en)) ||
        (self == resource_object(categories_zh) && value == resource_object(active_category_zh)))
        return resource_object(category_keys);
    return nullptr;
}

sfh::ObjcId resource_list_item(sfh::ObjcId self, sfh::Selector, std::uint32_t i) {
    const auto view = find_resource_view(self);
    return i < view->slots.size() ? view->slots[i] : nullptr;
}

std::uint32_t resource_list_count(sfh::ObjcId self, sfh::Selector) {
    return find_resource_view(self)->slots[0] ? 1u : 0u;
}

void resource_update(sfh::ObjcId self, sfh::Selector) { ++find_resource_view(self)->updates; }
void resource_dealloc(sfh::ObjcId self, sfh::Selector) { find_resource_view(self)->destroyed = true; }

sfh::ObjcId resource_inventory_init(sfh::ObjcId self, sfh::Selector, sfh::ObjcId name) {
    const auto root = resource_dictionary_load(nullptr, nullptr, name, nullptr);
    const auto categories = resource_dictionary_key(root, nullptr, as_object("categories"));
    auto& slots = find_resource_view(self)->slots;
    slots[0] = categories;
    slots[4] = resource_dictionary_key(categories, nullptr, as_object("potions"));
    return self;
}

sfh::ObjcId resource_spellbook(sfh::ObjcId self, sfh::Selector) {
    auto& cache = find_resource_view(self)->slots[0];
    if (!cache) {
        ++spell_loads;
        cache = resource_object(secondary_chinese ? spell_data_zh : spell_data_en);
    }
    return cache;
}

void resource_preface_refresh(sfh::ObjcId self, sfh::Selector command) {
    auto* owner = find_resource_view(self);
    original_setter(owner->slots[1], command, owner->slots[0]);
    ++owner->updates;
}

sfh::ObjcId resource_preface_init(sfh::ObjcId self, sfh::Selector command, NativeFrame, sfh::ObjcId body) {
    find_resource_view(self)->slots[0] = body;
    resource_preface_refresh(self, command);
    return self;
}

void resource_load_credits(sfh::ObjcId self, sfh::Selector command, sfh::ObjcId) {
    resource_update(self, command);
}

void resource_rewind_title(sfh::ObjcId self, sfh::Selector command, sfh::ObjcId title) {
    original_setter(find_resource_view(self)->slots[0], command, title);
}

sfh::ObjcId resource_tooltip_init(sfh::ObjcId self, sfh::Selector command, sfh::ObjcId text, std::int32_t) {
    original_setter(find_resource_view(self)->slots[0], command, text);
    return self;
}

sfh::ObjcId dice_view_init(sfh::ObjcId self, sfh::Selector, sfh::ObjcId value) {
    find_resource_view(self)->slots[0] = value;
    return self;
}

sfh::ObjcId dice_init(sfh::ObjcId self, sfh::Selector cmd, sfh::ObjcId value, sfh::ObjcId, sfh::ObjcId) {
    return dice_view_init(self, cmd, value);
}

sfh::ObjcId dice_get(sfh::ObjcId self, sfh::Selector) {
    return find_resource_view(self)->slots[0];
}

void dice_set(sfh::ObjcId self, sfh::Selector cmd, sfh::ObjcId value) {
    dice_view_init(self, cmd, value);
    resource_update(self, cmd);
}

Method secondary_methods[]{
    {"DiceGame", "initWithState:story:parameters:", "@20@0:4@8@12@16", imp(&dice_init)},
    {"DiceGame", "opponentData", "@8@0:4", imp(&dice_get)},
    {"DiceGame", "setOpponentData:", "v12@0:4@8", imp(&dice_set)},
    {"DiceInfoBox", "initWithText:", "@12@0:4@8", imp(&dice_view_init)},
    {"DiceDialogueView", "initWithText:bid:thinkingText:", "@20@0:4@8@12@16", imp(&dice_init)},
    {"DiceInfoBox", "text", "@8@0:4", imp(&dice_get)},
    {"DiceInfoBox", "setText:", "v12@0:4@8", imp(&dice_set)},
    {"DiceDialogueView", "text", "@8@0:4", imp(&dice_get)},
    {"DiceDialogueView", "setText:", "v12@0:4@8", imp(&dice_set)},
    {"NSDictionary", "objectForKey:", "@12@0:4@8", imp(&resource_dictionary_key)},
    {"SecondaryView", "dealloc", "v8@0:4", imp(&resource_dealloc)},
    {"SecondaryView", "retain", "@8@0:4", imp(&retain)},
    {"SecondaryView", "release", "Vv8@0:4", imp(&release)},
    {"SecondaryView", "removeFromSuperview", "v8@0:4", imp(&resource_update)},
    {"NSDictionaryMeta", "dictionaryWithResource:ofType:", "@16@0:4@8@12", imp(&resource_dictionary_load)},
    {"NSDictionary", "objectForKeyedSubscript:", "@12@0:4@8", imp(&resource_dictionary_key)},
    {"NSDictionary", "allKeysForObject:", "@12@0:4@8", imp(&resource_keys)},
    {"ResourceList", "firstObject", "@8@0:4", imp(+[](sfh::ObjcId self, sfh::Selector cmd) { return resource_list_item(self, cmd, 0); })},
    {"ResourceList", "count", "I8@0:4", imp(&resource_list_count)},
    {"ResourceList", "objectAtIndex:", "@12@0:4I8", imp(&resource_list_item)},
    {"ResourceList", "removeAllObjects", "v8@0:4", imp(+[](sfh::ObjcId self, sfh::Selector cmd) {
        find_resource_view(self)->slots = {}; resource_update(self, cmd);
    })},
    {"InventoryViewController", "initWithJsonIndexFilename:", "@12@0:4@8", imp(&resource_inventory_init)},
    {"InventoryViewController", "addInventoryCategoryButtons", "v8@0:4", imp(&resource_update)},
    {"InventoryViewController", "createOrRefreshCategoryView", "v8@0:4", imp(&resource_update)},
    {"SpellcastingViewController", "spellbookContents", "@8@0:4", imp(&resource_spellbook)},
    {"SpellcastingViewController", "spellComplete", "i8@0:4", imp(+[](sfh::ObjcId, sfh::Selector) { return 1; })},
    {"SpellcastingViewController", "currentSpellName", "@8@0:4", imp(+[](sfh::ObjcId, sfh::Selector) {
        return has_spell_name ? as_object("ZAP") : nullptr;
    })},
    {"SpellcastingViewController", "layoutDescriptionLabel", "v8@0:4", imp(&resource_update)},
    {"SpellBookPrefacePageView", "initWithFrame:bodyText:", "@28@0:4{CGRect={CGPoint=ff}{CGSize=ff}}8@24", imp(&resource_preface_init)},
    {"SpellBookPrefacePageView", "refreshText", "v8@0:4", imp(&resource_preface_refresh)},
    {"AP_WebView", "loadHtmlResource:", "v12@0:4@8", imp(&resource_load_credits)},
    {"AP_WebView", "dealloc", "v8@0:4", imp(&resource_dealloc)},
    {"TooltipView", "initWithString:hasDownWidget:", "@16@0:4@8i12", imp(&resource_tooltip_init)},
    {"TimeWidgetRewindButton", "setTitle:", "v12@0:4@8", imp(&resource_rewind_title)},
    {"TimeWidgetRewindButton", "layoutTitle", "v8@0:4", imp(&resource_update)},
    {"AP_Label", "sizeToFit", "v8@0:4", imp(&original_layout)},
    {"AP_Label", "text", "@8@0:4", imp(+[](sfh::ObjcId self, sfh::Selector command) {
        return string_with_utf8(self, command, find_live_view(self)->plain.c_str());
    })},
    {"AP_AlertView", "show", "v8@0:4", imp(&resource_update)},
    {"AP_AlertView", "dealloc", "v8@0:4", imp(&resource_dealloc)},
    {"AP_AlertView", "setNeedsLayout", "v8@0:4", imp(+[](sfh::ObjcId, sfh::Selector) {})},
    {"AP_AlertView", "layoutIfNeeded", "v8@0:4", imp(&resource_update)},
};

struct ResourceIvar { const char* owner; const char* name; std::size_t slot; };
const ResourceIvar secondary_ivars[]{
    {"InventoryViewController", "_inventoryContent", 0}, {"InventoryViewController", "_inventoryView", 1},
    {"InventoryViewController", "_categoryView", 2}, {"InventoryViewController", "_categoryNames", 3},
    {"InventoryViewController", "_currentCategoryData", 4}, {"InventoryView", "_inventoryButtons", 0},
    {"SpellcastingViewController", "_spellbookContents", 0}, {"SpellcastingViewController", "_spellDescriptionView", 1},
    {"SpellDescriptionView", "_descriptionLabel", 0}, {"SpellBookPrefacePageView", "_bodyText", 0},
    {"SpellBookPrefacePageView", "_bodyTextLabel", 1}, {"TooltipView", "_textLabel", 0},
    {"TimeWidgetRewindButton", "_titleLabel", 0},
    {"AP_AlertView", "_header", 0}, {"AP_AlertView", "_body", 1},
};
std::array<Method, 8> secondary_dealloc_methods{};

sfh::ObjcId original_initial_summary(sfh::ObjcId self, sfh::Selector) {
    using AppendFn = void (*)(sfh::ObjcId, sfh::Selector, sfh::ObjcId);
    std::bit_cast<AppendFn>(methods[mut_append_str_method].implementation)(
        self, fake_selector("appendString:"), as_object(" all four parts of "));
    return self;
}

void original_setter(sfh::ObjcId self, sfh::Selector, sfh::ObjcId text) {
    seen_text = text;
    if (auto* view = find_live_view(self)) {
        ++view->forwards;
        view->plain = text ? reinterpret_cast<const char*>(text) : "";
        if (reenter_live_setter) {
            reenter_live_setter = false;
            invoke_attributed_setter(nullptr, self);
        }
    }
}

void original_button(sfh::ObjcId self, sfh::Selector selector, sfh::ObjcId text, std::int32_t state) {
    original_setter(self, selector, text);
    seen_number = state;
    if (auto* view = find_live_view(self); view && state >= 0 && state < 2) {
        view->titles[static_cast<std::size_t>(state)] = view->plain;
    }
}

sfh::ObjcId original_alert_button_title(sfh::ObjcId, sfh::Selector, std::int32_t index) {
    seen_number = index;
    return as_object(index == 0 ? "取消" : "未知按钮");
}

sfh::ObjcId original_dice_dialogue(sfh::ObjcId self, sfh::Selector, sfh::ObjcId text,
                                 std::int32_t creating, sfh::ObjcId append) {
    seen_text = text;
    seen_number = creating;
    seen_arg0 = append;
    return self;
}

sfh::ObjcId original_dice_value(sfh::ObjcId self, sfh::Selector, std::int32_t value, std::int32_t plural) {
    seen_number = value;
    seen_arg0 = as_object(plural ? "plural" : "singular");
    return self;
}

sfh::ObjcId original_dice_verb(sfh::ObjcId, sfh::Selector, std::int32_t count) {
    return as_object(count == 1 ? "is" : "are");
}

sfh::ObjcClass fake_class(const char* name) {
    for (const auto& cls : classes) {
        if (cls == name) return reinterpret_cast<sfh::ObjcClass>(const_cast<std::string_view*>(&cls));
    }
    return nullptr;
}

sfh::Selector fake_selector(const char* name) {
    for (const auto& selector : selectors) {
        if (selector == name) {
            return reinterpret_cast<sfh::Selector>(const_cast<std::string_view*>(&selector));
        }
    }
    return nullptr;
}

sfh::ObjcClass fake_object_class(sfh::ObjcId object) {
    if (const auto* view = find_live_view(object))
        return fake_class(view->owner ? view->owner : view->button ? "AP_Button" : "AP_Label");
    if (object == reinterpret_cast<sfh::ObjcId>(fake_class("INKMarkupParser"))) return fake_class("INKMarkupParserMeta");
    if (secondary_runtime) {
        if (const auto view = find_resource_view(object)) return view->owner ? fake_class(view->owner) : nullptr;
        if (object == reinterpret_cast<sfh::ObjcId>(fake_class("NSDictionary"))) return fake_class("NSDictionaryMeta");
    }
    if (object == as_object(number_marker)) return fake_class("NSNumber");
    if (object == as_object("placeholder")) return fake_class("GSPlaceholderString");
    if (object == as_object("mutstr")) return fake_class("GSMutableString");
    if (object == reinterpret_cast<sfh::ObjcId>(&attributed.original))
        return fake_class("NSAttributedString");
    if (object == reinterpret_cast<sfh::ObjcId>(&attributed.copy))
        return fake_class("NSMutableAttributedString");
    if (constant_fixture && (object == as_object(constant_hit) || object == as_object(constant_miss) ||
                             object == as_object(constant_cancel))) {
        return fake_class("NXConstantString");
    }
    return fake_class(object == reinterpret_cast<sfh::ObjcId>(fake_class("NSString"))
                          ? "NSStringMeta" : "NSString");
}

sfh::ObjcClass fake_superclass(sfh::ObjcClass cls) {
    if (secondary_runtime && cls) {
        const auto name = *reinterpret_cast<const std::string_view*>(cls);
        if (name == "DiceGame" || name == "DiceInfoBox" || name == "DiceDialogueView" ||
            name == "InventoryViewController" || name == "InventoryView" || name == "SpellcastingViewController" ||
            name == "SpellDescriptionView" || name == "SpellBookPrefacePageView" || name == "AP_WebView" ||
            name == "NSDictionary" || name == "ResourceList" || name == "TooltipView" || name == "TimeWidgetRewindButton")
            return fake_class("SecondaryView");
    }
    return cls == fake_class("AP_Label") || cls == fake_class("AP_Button") || cls == fake_class("AP_AlertView")
        ? fake_class("AP_View") : nullptr;
}

sfh::ObjcMethod fake_method(sfh::ObjcClass owner, sfh::Selector selector) {
    if (!selector || !owner) return nullptr;
    const auto name = *reinterpret_cast<const std::string_view*>(selector);
    if (!constant_fixture && owner == fake_class("NSString") &&
        (name == "retain" || name == "release")) return nullptr;
    if (secondary_runtime) {
        const auto owner_name = *reinterpret_cast<const std::string_view*>(owner);
        for (auto& method : secondary_dealloc_methods)
            if (method.owner == owner_name && method.selector == name) return reinterpret_cast<sfh::ObjcMethod>(&method);
        for (auto& method : secondary_methods)
            if (method.owner == owner_name && method.selector == name) return reinterpret_cast<sfh::ObjcMethod>(&method);
    }
    for (auto& method : methods) {
        if (method.owner == *reinterpret_cast<const std::string_view*>(owner) &&
            method.selector == *reinterpret_cast<const std::string_view*>(selector)) {
            return reinterpret_cast<sfh::ObjcMethod>(&method);
        }
    }
    return fake_method(fake_superclass(owner), selector);
}

const char* fake_encoding(sfh::ObjcMethod method) {
    return reinterpret_cast<Method*>(method)->encoding;
}

sfh::Imp fake_get_imp(sfh::ObjcMethod method) {
    return reinterpret_cast<Method*>(method)->implementation;
}

sfh::Imp fake_set_imp(sfh::ObjcMethod method, sfh::Imp replacement_imp) {
    auto& entry = *reinterpret_cast<Method*>(method);
    if (fail_attributed_stage && entry.selector == "setAttributedText:" &&
        replacement_imp != imp(&original_attributed)) return nullptr;
    const auto previous = entry.implementation;
    entry.implementation = replacement_imp;
    return previous;
}

sfh::Imp fake_lookup(sfh::ObjcId object, sfh::Selector selector) {
    const auto method = fake_method(fake_object_class(object), selector);
    return method ? fake_get_imp(method) : nullptr;
}

sfh::ObjcBool fake_add_method(sfh::ObjcClass owner, sfh::Selector selector, sfh::Imp implementation,
                            const char* encoding) {
    if (!allow_local_dealloc || selector != fake_selector("dealloc")) return 0;
    if (owner == fake_class("AP_Label")) {
        methods[label_dealloc_method] = {"AP_Label", "dealloc", encoding, implementation};
        return 1;
    }
    if (secondary_runtime && fake_superclass(owner) == fake_class("SecondaryView")) {
        for (auto& method : secondary_dealloc_methods) {
            if (!method.owner.empty()) continue;
            method = {*reinterpret_cast<const std::string_view*>(owner), "dealloc", encoding, implementation};
            return 1;
        }
    }
    return 0;
}

sfh::Imp fake_lookup_super(sfh::ObjcSuper* receiver, sfh::Selector selector) {
    ++super_dealloc_calls;
    return fake_get_imp(fake_method(receiver->super_class, selector));
}

sfh::RuntimeApi fake_api() {
    methods = {{
        {"NSString", "UTF8String", "r*8@0:4", imp(&utf8_string)},
        {"NSStringMeta", "stringWithUTF8String:", "@12@0:4r*8", imp(&string_with_utf8)},
        {"GSPlaceholderString", "initWithFormat:locale:arguments:", "@20@0:4@8@12*16",
            imp(&original_format)},
        {"AP_Label", "setText:", "v12@0:4@8", imp(&original_setter)},
        {"AP_Button", "setTitle:forState:", "v16@0:4@8i12", imp(&original_button)},
        {"AP_AlertView", "setTitle:", "v12@0:4@8", imp(&original_setter)},
        {"AP_AlertView", "setMessage:", "v12@0:4@8", imp(&original_setter)},
        {"NSString", "initWithFormat:locale:arguments:", "@20@0:4@8@12*16", imp(&original_format)},
        {"NXConstantString", "UTF8String", "r*8@0:4", imp(&utf8_string)},
        {"NSString", "retain", "@8@0:4", imp(&retain)},
        {"NSString", "release", "Vv8@0:4", imp(&release)},
        {"AP_Label", "setAttributedText:", "v12@0:4@8", imp(&original_attributed)},
        {"NSAttributedString", "string", "@8@0:4", imp(&attributed_string)},
        {"NSString", "length", "I8@0:4", imp(&utf16_length)},
        {"NXConstantString", "length", "I8@0:4", imp(&utf16_length)},
        {"NSAttributedString", "mutableCopy", "@8@0:4", imp(&copy_attributed)},
        {"NSMutableAttributedString", "replaceCharactersInRange:withString:",
            "v20@0:4{_NSRange=II}8@16", imp(&replace_attributed)},
        {"NSMutableAttributedString", "release", "Vv8@0:4", imp(&release_attributed)},
        {"NSStringMeta", "alloc", "@8@0:4", imp(&fake_ns_alloc)},
        {"GSMutableString", "appendString:", "v12@0:4@8", imp(&fake_append_string)},
        {"GSMutableString", "appendFormat:", "v12@0:4@8", imp(&original_append_format)},
        {"NSString", "stringByAppendingString:", "@12@0:4@8", imp(&fake_string_by_appending)},
        {"NSString", "stringByAppendingFormat:", "@12@0:4@8", imp(&original_string_by_appending_format)},
        {"TooltipView", "initWithString:hasDownWidget:", "@16@0:4@8i12", imp(&original_tooltip_init)},
        {"GSAttributedString", "initWithString:attributes:", "@16@0:4@8@12", imp(&original_attr_init)},
        {"GSMutableAttributedString", "initWithString:attributes:", "@16@0:4@8@12", imp(&original_attr_init)},
        {"NSMutableString", "appendString:", "v12@0:4@8", imp(&fake_append_string)},
        {"AdventureSheet", "initialSummaryText", "@8@0:4", imp(&original_initial_summary)},
        {"DiceGameViewController", "diceGameViewDidChooseOption:", "v12@0:4@8", imp(&original_setter)},
        {"AP_AlertView", "buttonTitleAtIndex:", "@12@0:4i8", imp(&original_alert_button_title)},
        {"DiceGame", "processDiceDialogue:creatingDialogue:appending:", "@20@0:4@8i12@16",
            imp(&original_dice_dialogue)},
        {"DiceGame", "diceValueString:asPlural:", "@16@0:4i8i12", imp(&original_dice_value)},
        {"DiceGame", "areOrIs:", "@12@0:4i8", imp(&original_dice_verb)},
        {"AP_View", "dealloc", "v8@0:4", imp(&original_dealloc)},
        {"AP_Button", "dealloc", "v8@0:4", imp(&original_dealloc)},
        {"AP_View", "setNeedsLayout", "v8@0:4", imp(&original_set_needs_layout)},
        {"AP_View", "layoutIfNeeded", "v8@0:4", imp(&original_layout)},
        {"AP_View", "retain", "@8@0:4", imp(&retain_view)},
        {"AP_View", "release", "Vv8@0:4", imp(&release_view)},
        {"NSAttributedString", "retain", "@8@0:4", imp(&retain_attr)},
        {"NSMutableAttributedString", "retain", "@8@0:4", imp(&retain_copy)},
        {"NSAttributedString", "release", "Vv8@0:4", imp(&release_attr)},
        {},
        {"AP_AlertView", "dealloc", "v8@0:4", imp(&original_dealloc)},
        {"GSMutableString", "UTF8String", "r*8@0:4", imp(&mutable_utf8)},
        {"GSMutableString", "setString:", "v12@0:4@8", imp(&mutable_set_string)},
        {"AP_View", "superview", "@8@0:4", imp(&original_superview)},
        {"INKMarkupParserMeta", "attributedStringFromMarkedUpString:withFont:customStyles:options:",
            "@24@0:4@8@12@16I20", imp(&original_markup)},
    }};
    fail_attributed_stage = false;
    extended_format_capture = false;
    render_bilingual_formats = false;
    append_during_format = false;
    constant_fixture = false;
    live_views = {};
    live_views[2].button = true;
    live_references = attribute_references = copy_references = super_dealloc_calls = 0;
    allow_local_dealloc = reenter_live_setter = false;
    secondary_runtime = secondary_chinese = false;
    has_spell_name = true;
    resource_views = {};
    secondary_dealloc_methods = {};
    inventory_loads = spell_loads = preface_loads = nil_dictionary_keys = 0;
    retained_strings.clear();
    appended_buffer.clear();
    appended_copy_result.clear();
    attributed = {};
    seen_text = seen_locale = seen_arg0 = seen_arg1 = seen_receiver = nullptr;
    seen_number = utf8_calls = 0;
    sfh::RuntimeApi api{};
    api.objc_getClass = &fake_class;
    api.sel_registerName = &fake_selector;
    api.class_getInstanceMethod = &fake_method;
    api.class_getSuperclass = &fake_superclass;
    api.class_addMethod = &fake_add_method;
    api.method_getTypeEncoding = &fake_encoding;
    api.method_getImplementation = &fake_get_imp;
    api.method_setImplementation = &fake_set_imp;
    api.object_getClass = &fake_object_class;
    api.objc_msg_lookup = &fake_lookup;
    api.objc_msg_lookup_super = &fake_lookup_super;
    api.class_getInstanceVariable = [](sfh::ObjcClass owner, const char* name) -> sfh::ObjcIvar {
        if (!secondary_runtime || !owner) return nullptr;
        for (const auto& ivar : secondary_ivars)
            if (owner == fake_class(ivar.owner) && std::string_view{name} == ivar.name)
                return reinterpret_cast<sfh::ObjcIvar>(const_cast<ResourceIvar*>(&ivar));
        return nullptr;
    };
    api.ivar_getTypeEncoding = [](sfh::ObjcIvar) -> const char* { return "@"; };
    api.class_getInstanceSize = [](sfh::ObjcClass) { return sizeof(ResourceView); };
    api.ivar_getOffset = [](sfh::ObjcIvar ivar) -> std::ptrdiff_t {
        return static_cast<std::ptrdiff_t>(offsetof(ResourceView, slots) +
            reinterpret_cast<ResourceIvar*>(ivar)->slot * sizeof(sfh::ObjcId));
    };
    api.object_getIvar = [](sfh::ObjcId obj, sfh::ObjcIvar ivar) {
        return find_resource_view(obj)->slots[reinterpret_cast<ResourceIvar*>(ivar)->slot];
    };
    return api;
}

constexpr auto dictionary_tsv =
    "exact\tCancel\t\xe5\x8f\x96\xe6\xb6\x88\n"
    "exact\tA\xf0\x9f\x98\x80\t\xe6\xac\xa2\xe7\xac\x91\n"
    "exact\tView items\\n\t查看物品\\n\n"
    "exact\tA\\tB\\r\\\\n\tC\\tD\\r\\\\n\r\n"
    "format\tDAY %d\t\xe7\xac\xac %d \xe5\xa4\xa9\n"
    "format\tEnter this spell name at the start of\\nPart %d to continue any of your saved adventures."
    "\t在第%d部开篇输入此法术名，\\n即可继续你已保存的任意冒险进度。\n";

constexpr auto dice_dictionary_tsv =
    "exact\tCancel\t取消\n"
    "exact\tAbort\t取消\n"
    "exact\tRoll dice\t掷骰子\n"
    "exact\tRoll dice again\t再次掷骰子\n"
    "exact\tCall!\t开盅！\n"
    "exact\tReveal dice\t开盅看骰\n"
    "exact\tContinue\t继续\n"
    "format\tBid %@\t叫点%@\n";

class TempDirectory {
public:
    TempDirectory() {
        std::array<wchar_t, MAX_PATH> temp{};
        std::array<wchar_t, MAX_PATH> name{};
        const auto length = GetTempPathW(static_cast<DWORD>(temp.size()), temp.data());
        SFH_REQUIRE(length != 0 && length < temp.size());
        SFH_REQUIRE(GetTempFileNameW(temp.data(), L"sfh", 0, name.data()) != 0);
        root = name.data();
        SFH_REQUIRE(std::filesystem::remove(root));
        SFH_REQUIRE(std::filesystem::create_directories(root / L"localization"));
    }
    ~TempDirectory() {
        std::error_code error;
        std::filesystem::remove_all(root, error);
    }
    void write_dictionary(std::string_view tsv) const {
        std::ofstream output(root / L"localization" / L"ui-strings.tsv", std::ios::binary);
        SFH_REQUIRE(static_cast<bool>(output << tsv));
    }
    std::filesystem::path root;
};

std::string_view seen_string() {
    return reinterpret_cast<const char*>(seen_text);
}

std::string_view object_string(sfh::ObjcId text) {
    SFH_REQUIRE(text != nullptr);
    return reinterpret_cast<const char*>(text);
}

void invoke_setter(std::size_t index, const char* text, sfh::ObjcId view = nullptr) {
    using SetterFn = void (*)(sfh::ObjcId, sfh::Selector, sfh::ObjcId);
    std::bit_cast<SetterFn>(methods[index].implementation)(
        view, fake_selector(methods[index].selector.data()), as_object(text));
}

using AttributedSetter = void (*)(sfh::ObjcId, sfh::Selector, sfh::ObjcId);

void invoke_attributed_setter(sfh::ObjcId value, sfh::ObjcId view) {
    std::bit_cast<AttributedSetter>(methods[attributed_setter].implementation)(
        view, fake_selector("setAttributedText:"), value);
}

sfh::ObjcId invoke_format(std::size_t index, sfh::ObjcId locale, const char* text, ...) {
    using FormatFn = sfh::ObjcId (*)(sfh::ObjcId, sfh::Selector, sfh::ObjcId, sfh::ObjcId,
                                    std::va_list);
    std::va_list arguments;
    va_start(arguments, text);
    const auto result = std::bit_cast<FormatFn>(methods[index].implementation)(
        as_object("self"), fake_selector("initWithFormat:locale:arguments:"), as_object(text),
        locale, arguments);
    va_end(arguments);
    return result;
}

class UiTextHookFixture {
public:
    explicit UiTextHookFixture(bool capture = false, std::string_view tsv = dictionary_tsv,
                               bool live = false, bool protect_labels = true, bool resources = false)
        : locale({.initial_mode = live ? sfh::LocaleMode::en : sfh::LocaleMode::zh}),
          hook(api, directory.root, write_dictionary(capture, tsv), &locale) {
        constant_fixture = live;
        allow_local_dealloc = live && protect_labels;
        secondary_runtime = resources;
        SFH_REQUIRE(hook.prepare(bridge, gate));
        if (!hook.stage(transaction)) {
            hook.retire_after_rollback();
            SFH_REQUIRE(false);
        }
        transaction.commit();
    }

    ~UiTextHookFixture() {
        gate.disable();
        transaction.rollback();
        gate.wait_idle(1000);
        hook.retire_after_rollback();
    }

    TempDirectory directory;
    sfh::LocaleState locale;
    sfh::HookGate gate;

private:
    bool write_dictionary(bool capture, std::string_view tsv) const {
        directory.write_dictionary(tsv);
        return capture;
    }

    sfh::RuntimeApi api = fake_api();
    sfh::RuntimeBridge bridge{api};
    sfh::UiTextHookState hook;
    sfh::HookTransaction transaction{api};
};

template <typename Result = void, typename... Args>
Result call_resource(Resource resource, const char* name, Args... args) {
    const auto object = resource_object(resource);
    const auto command = fake_selector(name);
    const auto method = fake_lookup(object, command);
    SFH_REQUIRE(method != nullptr);
    return std::bit_cast<Result (*)(sfh::ObjcId, sfh::Selector, Args...)>(method)(object, command, args...);
}

}

SFH_TEST(ui_text_skips_missing_empty_and_damaged_dictionaries) {
    TempDirectory directory;
    const auto api = fake_api();
    sfh::RuntimeBridge bridge(api);
    sfh::HookGate gate;
    SFH_REQUIRE(!sfh::UiTextHookState(api, directory.root, false, nullptr).prepare(bridge, gate));
    for (const auto tsv : {
            "exact\tCancel",
            "unknown\tCancel\tOK",
            "exact\tCancel\tOK\\x",
            "exact\tCancel\tOK\\",
            "exact\tCancel\tOK\nformat\tDAY %d",
            ""}) {
        directory.write_dictionary(tsv);
        SFH_REQUIRE(!sfh::UiTextHookState(api, directory.root, false, nullptr).prepare(bridge, gate));
    }
}

SFH_TEST(ui_text_replaces_exact_setters_and_format_before_forwarding_arguments) {
    TempDirectory directory;
    directory.write_dictionary(dictionary_tsv);
    const auto api = fake_api();
    sfh::RuntimeBridge bridge(api);
    sfh::HookGate gate;
    sfh::LocaleState locale({});
    sfh::UiTextHookState hook(api, directory.root, false, &locale);
    SFH_REQUIRE(hook.prepare(bridge, gate));
    sfh::HookTransaction transaction(api);
    SFH_REQUIRE(hook.stage(transaction));
    transaction.commit();
    invoke_setter(3, "Cancel");
    SFH_REQUIRE(seen_string() == "Cancel" && utf8_calls == 0);

    gate.enable();
    for (const auto index : {3u, 5u, 6u}) {
        invoke_setter(index, "Cancel");
        SFH_REQUIRE(seen_string() == "\xe5\x8f\x96\xe6\xb6\x88");
    }
    invoke_setter(3, "View items\n");
    SFH_REQUIRE(seen_string() == "查看物品\n");
    invoke_setter(3, "A\tB\r\\n");
    SFH_REQUIRE(seen_string() == "C\tD\r\\n");
    using ButtonFn = void (*)(sfh::ObjcId, sfh::Selector, sfh::ObjcId, std::int32_t);
    std::bit_cast<ButtonFn>(methods[4].implementation)(
        nullptr, fake_selector("setTitle:forState:"), as_object("Cancel"), 4);
    SFH_REQUIRE(seen_string() == "\xe5\x8f\x96\xe6\xb6\x88" && seen_number == 4);

    const auto locale_object = as_object("locale");
    SFH_REQUIRE(invoke_format(2, locale_object, "DAY %d", 7) != nullptr);
    SFH_REQUIRE(seen_string() == "\xe7\xac\xac %d \xe5\xa4\xa9");
    SFH_REQUIRE(seen_locale == locale_object && seen_number == 7);
    SFH_REQUIRE(invoke_format(2, locale_object,
        "Enter this spell name at the start of\nPart %d to continue any of your saved adventures.", 4) != nullptr);
    SFH_REQUIRE(seen_string() == "在第%d部开篇输入此法术名，\n即可继续你已保存的任意冒险进度。" && seen_number == 4);
    SFH_REQUIRE(methods[7].implementation == imp(&original_format));

    locale.set_mode(sfh::LocaleMode::en);
    invoke_setter(3, "Cancel");
    SFH_REQUIRE(seen_string() == "Cancel");
    SFH_REQUIRE(invoke_format(2, locale_object, "DAY %d", 8) != nullptr);
    SFH_REQUIRE(seen_string() == "DAY %d" && seen_number == 8);

    gate.disable();
    SFH_REQUIRE(transaction.rollback());
    SFH_REQUIRE(gate.wait_idle(1000));
    hook.retire_after_rollback();
    SFH_REQUIRE(methods[2].implementation == imp(&original_format));
    SFH_REQUIRE(methods[4].implementation == imp(&original_button));
}

SFH_TEST(ui_text_perf_1m_formats) {
    TempDirectory directory;
    directory.write_dictionary(dictionary_tsv);
    const auto api = fake_api();
    constant_fixture = true;
    sfh::RuntimeBridge bridge(api);
    sfh::HookGate gate;
    sfh::UiTextHookState hook(api, directory.root, false, nullptr);
    SFH_REQUIRE(hook.prepare(bridge, gate));
    sfh::HookTransaction transaction(api);
    SFH_REQUIRE(hook.stage(transaction));
    transaction.commit();
    gate.enable();
    SFH_REQUIRE(invoke_format(2, nullptr, constant_hit, 7) != nullptr);
    SFH_REQUIRE(seen_string() == "\xe7\xac\xac %d \xe5\xa4\xa9");
    SFH_REQUIRE(invoke_format(2, nullptr, constant_miss, 7) != nullptr);
    SFH_REQUIRE(seen_string() == "TRY %d");
    for (const auto* text : {constant_hit, constant_miss}) {
        const auto calls_before = utf8_calls;
        const auto start = std::chrono::steady_clock::now();
        for (unsigned i = 0; i < 1000000; ++i) (void)invoke_format(2, nullptr, text, 7);
        const auto elapsed = std::chrono::steady_clock::now() - start;
        std::printf("PERF UI %s 1m: %.3f ms, %d UTF8String calls\n", text,
                    std::chrono::duration<double, std::milli>(elapsed).count(),
                    utf8_calls - calls_before);
    }
    gate.disable();
    SFH_REQUIRE(transaction.rollback());
    SFH_REQUIRE(gate.wait_idle(1000));
    hook.retire_after_rollback();
}

SFH_TEST(ui_text_skips_only_methods_with_mismatched_abi) {
    TempDirectory directory;
    directory.write_dictionary(dictionary_tsv);
    const auto api = fake_api();
    methods[2].encoding = "@16@0:4@8*12";
    methods[3].encoding = "v16@0:4@8i12";
    methods[attributed_setter].encoding = "v16@0:4@8i12";
    const auto originals = methods;
    for (std::size_t index = dice_option_method; index <= dice_verb_method; ++index) {
        methods[index].encoding = "@8@0:4";
    }
    sfh::RuntimeBridge bridge(api);
    sfh::HookGate gate;
    sfh::UiTextHookState hook(api, directory.root, false, nullptr);
    SFH_REQUIRE(hook.prepare(bridge, gate));
    sfh::HookTransaction transaction(api);
    SFH_REQUIRE(hook.stage(transaction));
    gate.enable();
    SFH_REQUIRE(methods[2].implementation == imp(&original_format));
    SFH_REQUIRE(methods[3].implementation == imp(&original_setter));
    SFH_REQUIRE(methods[7].implementation == imp(&original_format));
    SFH_REQUIRE(methods[attributed_setter].implementation == imp(&original_attributed));
    for (std::size_t index = dice_option_method; index <= dice_verb_method; ++index) {
        SFH_REQUIRE(methods[index].implementation == originals[index].implementation);
    }
    invoke_setter(6, "Cancel");
    SFH_REQUIRE(seen_string() == "\xe5\x8f\x96\xe6\xb6\x88");
    gate.disable();
    SFH_REQUIRE(transaction.rollback());
    SFH_REQUIRE(gate.wait_idle(1000));
    hook.retire_after_rollback();
}

SFH_TEST(ui_text_falls_back_to_nsstring_when_placeholder_lacks_initializer) {
    TempDirectory directory;
    directory.write_dictionary(dictionary_tsv);
    const auto api = fake_api();
    methods[2].owner = {};
    sfh::RuntimeBridge bridge(api);
    sfh::HookGate gate;
    sfh::UiTextHookState hook(api, directory.root, false, nullptr);
    SFH_REQUIRE(hook.prepare(bridge, gate));
    sfh::HookTransaction transaction(api);
    SFH_REQUIRE(hook.stage(transaction));
    gate.enable();
    SFH_REQUIRE(invoke_format(7, nullptr, "DAY %d", 5) != nullptr);
    SFH_REQUIRE(seen_string() == "\xe7\xac\xac %d \xe5\xa4\xa9" && seen_number == 5);
    gate.disable();
    SFH_REQUIRE(transaction.rollback());
    SFH_REQUIRE(gate.wait_idle(1000));
    hook.retire_after_rollback();
}

SFH_TEST(ui_text_failed_stage_restores_its_methods_only) {
    TempDirectory directory;
    directory.write_dictionary(dictionary_tsv);
    const auto api = fake_api();
    fail_attributed_stage = true;
    sfh::RuntimeBridge bridge(api);
    sfh::HookGate gate;
    sfh::UiTextHookState hook(api, directory.root, false, nullptr);
    SFH_REQUIRE(hook.prepare(bridge, gate));
    sfh::OriginalImpSlot earlier;
    sfh::HookTransaction transaction(api);
    const auto unrelated = reinterpret_cast<sfh::ObjcMethod>(&methods[7]);
    SFH_REQUIRE(transaction.stage(unrelated, methods[7].encoding, imp(&original_format),
                                  earlier) != nullptr);
    SFH_REQUIRE(!hook.stage(transaction));
    SFH_REQUIRE(transaction.checkpoint() == 1);
    SFH_REQUIRE(methods[2].implementation == imp(&original_format));
    SFH_REQUIRE(methods[3].implementation == imp(&original_setter));
    SFH_REQUIRE(methods[4].implementation == imp(&original_button));
    SFH_REQUIRE(methods[5].implementation == imp(&original_setter));
    SFH_REQUIRE(methods[6].implementation == imp(&original_setter));
    SFH_REQUIRE(methods[attributed_setter].implementation == imp(&original_attributed));
    SFH_REQUIRE(transaction.rollback());
    SFH_REQUIRE(gate.wait_idle(1000));
    hook.retire_after_rollback();
}

SFH_TEST(ui_text_capture_appends_only_distinct_visible_ascii_misses) {
    TempDirectory directory;
    const auto api = fake_api();
    sfh::RuntimeBridge bridge(api);
    sfh::HookGate gate;
    sfh::UiTextHookState hook(api, directory.root, true, nullptr);
    SFH_REQUIRE(hook.prepare(bridge, gate));
    sfh::HookTransaction transaction(api);
    SFH_REQUIRE(hook.stage(transaction));
    gate.enable();
    for (const auto text : {"New button", "New button", "*** debug", "Line\nbreak", "42",
                            "\xe5\x8f\x96\xe6\xb6\x88", "OK"}) {
        invoke_setter(3, text);
        SFH_REQUIRE(seen_string() == text);
    }
    const std::string long_text(241, 'A');
    invoke_setter(3, long_text.c_str());
    std::ifstream input(directory.root / L"ui-untranslated.txt");
    const std::string captured{std::istreambuf_iterator<char>{input}, {}};
    SFH_REQUIRE(captured == "New button\nOK\n");
    gate.disable();
    SFH_REQUIRE(transaction.rollback());
    SFH_REQUIRE(gate.wait_idle(1000));
    hook.retire_after_rollback();
}

SFH_TEST(ui_text_attributed_translates_copy_preserves_style_and_reuses_cache) {
    UiTextHookFixture fixture;
    constant_fixture = true;
    attributed.original = {as_object(constant_cancel), 17, 31, 42};
    const auto input = reinterpret_cast<sfh::ObjcId>(&attributed.original);
    const auto copy = reinterpret_cast<sfh::ObjcId>(&attributed.copy);

    invoke_attributed_setter(input);
    SFH_REQUIRE(attributed.seen == input && attributed.reads == 0);
    fixture.gate.enable();
    for (unsigned count : {1u, 2u}) {
        invoke_attributed_setter(input);
        SFH_REQUIRE(attributed.seen == copy);
        SFH_REQUIRE(std::string_view(reinterpret_cast<const char*>(attributed.seen_value.plain)) ==
                    "\xe5\x8f\x96\xe6\xb6\x88");
        SFH_REQUIRE(attributed.seen_value.font == 17 && attributed.seen_value.color == 31 &&
                    attributed.seen_value.paragraph_style == 42);
        SFH_REQUIRE(attributed.original.plain == as_object(constant_cancel));
        SFH_REQUIRE(attributed.replaced_range.location == 0 && attributed.replaced_range.length == 6);
        SFH_REQUIRE(attributed.copies == count && attributed.replacements == count &&
                    attributed.releases == count && attributed.releases_at_forward == count - 1);
        SFH_REQUIRE(utf8_calls == 1 && retained_strings.size() == 1);
    }

    fixture.locale.set_mode(sfh::LocaleMode::en);
    invoke_attributed_setter(input);
    SFH_REQUIRE(attributed.seen == input && attributed.reads == 3 && attributed.copies == 2 && utf8_calls == 1);
    fixture.locale.set_mode(sfh::LocaleMode::zh);
    invoke_attributed_setter(nullptr);
    SFH_REQUIRE(attributed.seen == nullptr && attributed.reads == 3);
}

SFH_TEST(ui_text_attributed_uses_utf16_range_and_forwards_reentrant_setter) {
    UiTextHookFixture fixture;
    fixture.gate.enable();
    attributed.original = {as_object("A\xf0\x9f\x98\x80"), 1, 2, 3};
    const auto input = reinterpret_cast<sfh::ObjcId>(&attributed.original);
    attributed.reenter_on_read = true;
    invoke_attributed_setter(input);
    SFH_REQUIRE(attributed.nested_seen == input && attributed.forwards == 2);
    SFH_REQUIRE(attributed.reads == 1 && attributed.copies == 1 && attributed.releases == 1);
    SFH_REQUIRE(attributed.replaced_range.location == 0 && attributed.replaced_range.length == 3);
    SFH_REQUIRE(std::string_view(reinterpret_cast<const char*>(attributed.seen_value.plain)) ==
                "\xe6\xac\xa2\xe7\xac\x91");
}

SFH_TEST(ui_text_attributed_falls_back_when_copy_or_replacement_fails) {
    UiTextHookFixture fixture;
    fixture.gate.enable();
    attributed.original.plain = as_object("Cancel");
    const auto input = reinterpret_cast<sfh::ObjcId>(&attributed.original);

    attributed.fail_copy = true;
    invoke_attributed_setter(input);
    SFH_REQUIRE(attributed.seen == input && attributed.copies == 1);
    SFH_REQUIRE(attributed.replacements == 0 && attributed.releases == 0);

    attributed.fail_copy = false;
    methods[replace_characters].encoding = "v16@0:4II8";
    invoke_attributed_setter(input);
    SFH_REQUIRE(attributed.seen == input && attributed.copies == 2);
    SFH_REQUIRE(attributed.replacements == 0 && attributed.releases == 1 &&
                attributed.releases_at_forward == 1);

    methods[replace_characters].encoding = "v20@0:4{_NSRange=II}8@16";
    attributed.fail_replace = true;
    invoke_attributed_setter(input);
    SFH_REQUIRE(attributed.seen == input && attributed.copies == 3);
    SFH_REQUIRE(attributed.replacements == 1 && attributed.releases == 2 &&
                attributed.releases_at_forward == 2);
    SFH_REQUIRE(attributed.original.plain == as_object("Cancel") && attributed.forwards == 3);
}

SFH_TEST(ui_text_attributed_captures_visible_misses_once_and_forwards_original) {
    UiTextHookFixture fixture(true);
    fixture.gate.enable();
    attributed.original.plain = as_object("Unknown label");
    const auto input = reinterpret_cast<sfh::ObjcId>(&attributed.original);
    invoke_attributed_setter(input);
    invoke_attributed_setter(input);
    SFH_REQUIRE(attributed.seen == input && attributed.forwards == 2 && attributed.copies == 0);

    std::ifstream output(fixture.directory.root / L"ui-untranslated.txt");
    const std::string captured{std::istreambuf_iterator<char>{output}, {}};
    SFH_REQUIRE(captured == "Unknown label\n");
}

SFH_TEST(ui_text_live_views_switch_from_english_preserve_attributes_and_forget_dealloc) {
    {
        UiTextHookFixture fixture(false, dice_dictionary_tsv, true);
        fixture.gate.enable();
        auto& [label, rich_label, button_view] = live_views;
        using ButtonFn = void (*)(sfh::ObjcId, sfh::Selector, sfh::ObjcId, std::int32_t);
        using DeallocFn = void (*)(sfh::ObjcId, sfh::Selector);
        const auto set_title = std::bit_cast<ButtonFn>(methods[4].implementation);
        const auto title_command = fake_selector("setTitle:forState:");
        const auto dealloc_command = fake_selector("dealloc");
        const auto dealloc_label = std::bit_cast<DeallocFn>(methods[label_dealloc_method].implementation);
        const auto dealloc_button = std::bit_cast<DeallocFn>(methods[button_dealloc_method].implementation);
        SFH_REQUIRE(dealloc_label && methods[view_dealloc_method].implementation == imp(&original_dealloc));

        attributed.original = {as_object("Roll dice"), 17, 31, 42};
        invoke_setter(3, "Cancel", live_object(label));
        invoke_attributed_setter(reinterpret_cast<sfh::ObjcId>(&attributed.original), live_object(rich_label));
        set_title(live_object(button_view), title_command, as_object(" Cancel "), 0);
        set_title(live_object(button_view), title_command, as_object("Continue"), 1);
        SFH_REQUIRE(label.plain == "Cancel" && button_view.titles[0] == " Cancel " &&
                    button_view.titles[1] == "Continue");
        SFH_REQUIRE(object_string(attributed.seen_value.plain) == "Roll dice");

        reenter_live_setter = true;
        fixture.locale.set_mode(sfh::LocaleMode::zh);
        SFH_REQUIRE(label.plain == "Cancel" && label.layouts == 0);
        fixture.locale.poll_refresh_on_main_thread();
        SFH_REQUIRE(label.plain == "取消" && label.layouts == 1 && label.dirty == 1);
        SFH_REQUIRE(attributed.seen == nullptr || object_string(attributed.seen_value.plain) == "掷骰子");
        // Replay the rich label again with no nested setter, regardless of registry order.
        fixture.locale.set_mode(sfh::LocaleMode::en);
        fixture.locale.poll_refresh_on_main_thread();
        SFH_REQUIRE(label.plain == "Cancel" && object_string(attributed.seen_value.plain) == "Roll dice");
        fixture.locale.set_mode(sfh::LocaleMode::zh);
        fixture.locale.poll_refresh_on_main_thread();
        SFH_REQUIRE(object_string(attributed.seen_value.plain) == "掷骰子" && rich_label.layouts == 3);
        SFH_REQUIRE(attributed.seen_value.font == 17 && attributed.seen_value.color == 31 &&
                    attributed.seen_value.paragraph_style == 42);
        SFH_REQUIRE(button_view.titles[0] == " 取消 " && button_view.titles[1] == "继续");
        fixture.locale.poll_refresh_on_main_thread();
        SFH_REQUIRE(label.layouts == 3 && live_references == 0);

        const auto english = as_object("Abort");
        SFH_REQUIRE(object_string(sfh::localized_ui_title(english, sfh::LocaleMode::zh)) == "取消");
        SFH_REQUIRE(object_string(sfh::localized_ui_title(as_object("取消"), sfh::LocaleMode::en)) == "Cancel");
        const auto unknown = as_object("Unknown");
        SFH_REQUIRE(sfh::localized_ui_title(unknown, sfh::LocaleMode::en) == unknown);

        dealloc_label(live_object(rich_label), dealloc_command);
        dealloc_button(live_object(button_view), dealloc_command);
        SFH_REQUIRE(rich_label.destroyed && button_view.destroyed && super_dealloc_calls == 1);
        SFH_REQUIRE(attribute_references == 0 && copy_references == 0);
        fixture.locale.set_mode(sfh::LocaleMode::en);
        fixture.locale.poll_refresh_on_main_thread();
        SFH_REQUIRE(rich_label.layouts == 3 && button_view.layouts == 6 && label.plain == "Cancel");

        invoke_setter(3, nullptr, live_object(label));
        fixture.locale.set_mode(sfh::LocaleMode::zh);
        fixture.locale.poll_refresh_on_main_thread();
        SFH_REQUIRE(label.plain.empty() && label.layouts == 4);
    }
    SFH_REQUIRE(methods[view_dealloc_method].implementation == imp(&original_dealloc));
    SFH_REQUIRE(methods[button_dealloc_method].implementation == imp(&original_dealloc));
}

SFH_TEST(ui_text_live_views_skip_labels_without_dealloc_protection) {
    UiTextHookFixture fixture(false, dictionary_tsv, true, false);
    fixture.gate.enable();
    auto& label = live_views[0];
    invoke_setter(3, "Cancel", live_object(label));
    fixture.locale.set_mode(sfh::LocaleMode::zh);
    fixture.locale.poll_refresh_on_main_thread();
    SFH_REQUIRE(label.plain == "Cancel" && label.forwards == 1 && label.layouts == 0);
    SFH_REQUIRE(methods[view_dealloc_method].implementation == imp(&original_dealloc));
}

SFH_TEST(ui_text_translates_format_object_args_padded_buttons_tooltips_and_composers) {
    TempDirectory directory;
    directory.write_dictionary(
        "exact\tBrilliant boxing!\t精湛的拳法！\n"
        "exact\tTry Again\t重试\n"
        "exact\t Share\t分享\n"
        "exact\tA prayer to your spirit will heal you.\t向你的守灵祈祷可治愈伤势。\n"
        "exact\tClick your character to continue\t点击你的角色以继续\n"
        "exact\tRequires \t需要\n"
        "exact\tGodless\t无神庇佑\n"
        "exact\tThe round is yours!\t本回合你赢了！\n"
        "exact\t all four parts of \t全四部的\n"
        "format\t<br><i>%@ stamina lost. %@</i>\t<br><i>损失了%@点体力。%@</i>\n"
        "format\t (Game +%d)\t（新游戏+%d）\n"
        "format\t%2$@ %1$d\t%2$@ %1$d号\n");
    const auto api = fake_api();
    constant_fixture = true;
    extended_format_capture = true;
    sfh::RuntimeBridge bridge(api);
    sfh::HookGate gate;
    sfh::UiTextHookState hook(api, directory.root, false, nullptr);
    SFH_REQUIRE(hook.prepare(bridge, gate));
    sfh::HookTransaction transaction(api);
    SFH_REQUIRE(hook.stage(transaction));
    transaction.commit();
    gate.enable();

    // 1. Format string with NSNumber + translated NSString %@ arg (Brilliant boxing!)
    SFH_REQUIRE(invoke_format(2, nullptr, "<br><i>%@ stamina lost. %@</i>",
                              as_object(number_marker), as_object("Brilliant boxing!")) != nullptr);
    SFH_REQUIRE(seen_string() == "<br><i>损失了%@点体力。%@</i>");
    SFH_REQUIRE(seen_arg0 == as_object(number_marker));
    SFH_REQUIRE(std::string_view(reinterpret_cast<const char*>(seen_arg1)) == "精湛的拳法！");

    // 2. Positional format (%2$@ %1$d)
    SFH_REQUIRE(invoke_format(2, nullptr, "%2$@ %1$d", 3, as_object("Try Again")) != nullptr);
    SFH_REQUIRE(seen_number == 3);
    SFH_REQUIRE(std::string_view(reinterpret_cast<const char*>(seen_arg0)) == "重试");

    // 3. UI composition formats (" %@ " for roundRectButton, "%@ %@" for SpiritViewController)
    SFH_REQUIRE(invoke_format(2, nullptr, " %@ ", as_object("Try Again")) != nullptr);
    SFH_REQUIRE(seen_string() == " %@ ");
    SFH_REQUIRE(std::string_view(reinterpret_cast<const char*>(seen_arg0)) == "重试");

    SFH_REQUIRE(invoke_format(2, nullptr, "%@ %@",
                              as_object("A prayer to your spirit will heal you."),
                              as_object("Brilliant boxing!")) != nullptr);
    SFH_REQUIRE(std::string_view(reinterpret_cast<const char*>(seen_arg0)) == "向你的守灵祈祷可治愈伤势。");
    SFH_REQUIRE(std::string_view(reinterpret_cast<const char*>(seen_arg1)) == "精湛的拳法！");
    SFH_REQUIRE(invoke_format(2, nullptr, " %@  %@ ", as_object("Try Again"),
                              as_object(number_marker)) != nullptr);
    SFH_REQUIRE(seen_string() == " %@  %@ ");
    SFH_REQUIRE(std::string_view(reinterpret_cast<const char*>(seen_arg0)) == "重试");
    SFH_REQUIRE(seen_arg1 == as_object(number_marker));

    // 4. AP_Button space-padded fallback + exact spaced match (" Share")
    using ButtonFn = void (*)(sfh::ObjcId, sfh::Selector, sfh::ObjcId, std::int32_t);
    std::bit_cast<ButtonFn>(methods[4].implementation)(
        nullptr, fake_selector("setTitle:forState:"), as_object(" Try Again "), 0);
    SFH_REQUIRE(seen_string() == " 重试 ");
    std::bit_cast<ButtonFn>(methods[4].implementation)(
        nullptr, fake_selector("setTitle:forState:"), as_object(" Share"), 0);
    SFH_REQUIRE(seen_string() == "分享");

    // 5. TooltipView initWithString:hasDownWidget: & GSAttributedString / GSMutableAttributedString init
    using TooltipFn = sfh::ObjcId (*)(sfh::ObjcId, sfh::Selector, sfh::ObjcId, std::int32_t);
    std::bit_cast<TooltipFn>(methods[tooltip_init_method].implementation)(
        as_object("tip"), fake_selector("initWithString:hasDownWidget:"),
        as_object("Click your character to continue"), 1);
    SFH_REQUIRE(seen_string() == "点击你的角色以继续" && seen_number == 1);

    using AttrInitFn = sfh::ObjcId (*)(sfh::ObjcId, sfh::Selector, sfh::ObjcId, sfh::ObjcId);
    std::bit_cast<AttrInitFn>(methods[gsmut_attr_init_method].implementation)(
        as_object("attr"), fake_selector("initWithString:attributes:"), as_object("Requires "), nullptr);
    SFH_REQUIRE(seen_string() == "需要");

    // 6. GSMutableString appendFormat:
    using AppendFmtFn = void (*)(sfh::ObjcId, sfh::Selector, sfh::ObjcId, ...);
    appended_buffer.clear();
    std::bit_cast<AppendFmtFn>(methods[gsmut_append_fmt].implementation)(
        as_object("mutstr"), fake_selector("appendFormat:"), as_object(" (Game +%d)"), 2);
    SFH_REQUIRE(appended_buffer == "（新游戏+%d）" && seen_number == 2);
    const auto locale = as_object("format locale");
    append_during_format = true;
    appended_buffer.clear();
    SFH_REQUIRE(invoke_format(2, locale, "%d", 1) != nullptr);
    SFH_REQUIRE(appended_buffer == "（新游戏+%d）" && seen_number == 4 && seen_locale == locale);
    std::bit_cast<AppendFmtFn>(methods[gsmut_append_fmt].implementation)(
        as_object("mutstr"), fake_selector("appendFormat:"), as_object(" (Game +%d)"), 2);
    SFH_REQUIRE(seen_locale == nullptr);

    // 7. NSString stringByAppendingFormat: (UI format translates self; non-UI format leaves self alone)
    using AppendCopyFmtFn = sfh::ObjcId (*)(sfh::ObjcId, sfh::Selector, sfh::ObjcId, ...);
    std::bit_cast<AppendCopyFmtFn>(methods[ns_append_fmt].implementation)(
        as_object("Godless"), fake_selector("stringByAppendingFormat:"), as_object(" (Game +%d)"), 3);
    SFH_REQUIRE(std::string_view(reinterpret_cast<const char*>(seen_receiver)) == "无神庇佑");
    std::bit_cast<AppendCopyFmtFn>(methods[ns_append_fmt].implementation)(
        as_object("The round is yours!"), fake_selector("stringByAppendingFormat:"),
        as_object(" %@"), as_object("Brilliant boxing!"));
    SFH_REQUIRE(std::string_view(reinterpret_cast<const char*>(seen_receiver)) == "本回合你赢了！");
    SFH_REQUIRE(std::string_view(reinterpret_cast<const char*>(seen_arg0)) == "精湛的拳法！");
    std::bit_cast<AppendCopyFmtFn>(methods[ns_append_fmt].implementation)(
        as_object("Godless"), fake_selector("stringByAppendingFormat:"), as_object(".%@"), as_object("Try Again"));
    SFH_REQUIRE(std::string_view(reinterpret_cast<const char*>(seen_receiver)) == "Godless");

    // 8. Scoped NSMutableString appendString: (only active inside AdventureSheet initialSummaryText)
    using SetterFn = void (*)(sfh::ObjcId, sfh::Selector, sfh::ObjcId);
    appended_buffer.clear();
    std::bit_cast<SetterFn>(methods[mut_append_str_method].implementation)(
        as_object("mutstr"), fake_selector("appendString:"), as_object(" all four parts of "));
    SFH_REQUIRE(appended_buffer == " all four parts of ");

    appended_buffer.clear();
    using NoArgFn = sfh::ObjcId (*)(sfh::ObjcId, sfh::Selector);
    std::bit_cast<NoArgFn>(methods[adv_initial_summary_method].implementation)(
        as_object("sheet"), fake_selector("initialSummaryText"));
    SFH_REQUIRE(appended_buffer == "全四部的");

    gate.disable();
    SFH_REQUIRE(transaction.rollback());
    SFH_REQUIRE(gate.wait_idle(1000));
    hook.retire_after_rollback();
}

SFH_TEST(ui_text_tracks_nested_formats_and_alert_fields_from_both_starting_languages) {
    constexpr auto tsv =
        "exact\tBridge\t桥\n"
        "exact\tStart\t起点\n"
        "exact\tTitle\t题目\n"
        "format\tResult %@\t结果%@\n"
        "format\t / %@\t／%@\n";
    using AppendFormatFn = void (*)(sfh::ObjcId, sfh::Selector, sfh::ObjcId, ...);
    using AppendCopyFn = sfh::ObjcId (*)(sfh::ObjcId, sfh::Selector, sfh::ObjcId, ...);
    using ButtonFn = void (*)(sfh::ObjcId, sfh::Selector, sfh::ObjcId, std::int32_t);
    using DeallocFn = void (*)(sfh::ObjcId, sfh::Selector);
    for (const auto start : {sfh::LocaleMode::en, sfh::LocaleMode::zh}) {
        UiTextHookFixture fixture(false, tsv, true);
        render_bilingual_formats = true;
        fixture.locale.set_mode(start);
        fixture.gate.enable();

        sfh::remember_ui_pair("Harbour outside town", "城外港口");
        SFH_REQUIRE(object_string(sfh::localized_ui_title(as_object("Harbour outside town"), sfh::LocaleMode::zh)) == "城外港口");
        SFH_REQUIRE(object_string(sfh::localized_ui_title(as_object("城外港口"), sfh::LocaleMode::en)) == "Harbour outside town");

        const auto chinese = start == sfh::LocaleMode::zh;
        const auto locale_object = as_object("locale");
        const auto inner = invoke_format(2, locale_object, chinese ? "结果%@" : "Result %@",
                                         as_object(chinese ? "桥" : "Bridge"));
        SFH_REQUIRE(object_string(inner) == (chinese ? "结果桥" : "Result Bridge"));
        SFH_REQUIRE(seen_locale == locale_object);
        appended_buffer = chinese ? "起点" : "Start";
        std::bit_cast<AppendFormatFn>(methods[gsmut_append_fmt].implementation)(
            as_object("mutstr"), fake_selector("appendFormat:"), as_object(" %@"), inner);
        SFH_REQUIRE(appended_buffer == (chinese ? "起点 结果桥" : "Start Result Bridge"));
        const auto result = std::bit_cast<AppendCopyFn>(methods[ns_append_fmt].implementation)(
            as_object(chinese ? "题目" : "Title"), fake_selector("stringByAppendingFormat:"),
            as_object(chinese ? "／%@" : " / %@"), as_object(appended_buffer.c_str()));
        constexpr auto en = "Title / Start Result Bridge";
        constexpr auto zh = "题目／起点 结果桥";
        SFH_REQUIRE(object_string(result) == (chinese ? zh : en));

        auto& label_view = live_views[0];
        auto& alert_view = live_views[1];
        auto& button_view = live_views[2];
        alert_view.owner = "AP_AlertView";
        invoke_setter(3, reinterpret_cast<const char*>(result), live_object(label_view));
        std::bit_cast<ButtonFn>(methods[4].implementation)(
            live_object(button_view), fake_selector("setTitle:forState:"), result, 1);
        invoke_setter(5, reinterpret_cast<const char*>(result), live_object(alert_view));
        invoke_setter(6, chinese ? "城外港口" : "Harbour outside town", live_object(alert_view));

        fixture.locale.set_mode(chinese ? sfh::LocaleMode::en : sfh::LocaleMode::zh);
        fixture.locale.poll_refresh_on_main_thread();
        SFH_REQUIRE(label_view.plain == (chinese ? en : zh));
        SFH_REQUIRE(button_view.titles[1] == label_view.plain);
        SFH_REQUIRE(alert_view.forwards == 4 && alert_view.layouts == 2);
        SFH_REQUIRE(alert_view.plain == (chinese ? "Harbour outside town" : "城外港口"));

        std::bit_cast<DeallocFn>(methods[alert_dealloc_method].implementation)(
            live_object(alert_view), fake_selector("dealloc"));
        fixture.locale.set_mode(start);
        fixture.locale.poll_refresh_on_main_thread();
        SFH_REQUIRE(alert_view.destroyed && alert_view.forwards == 4);
        SFH_REQUIRE(label_view.plain == (chinese ? zh : en));
        SFH_REQUIRE(button_view.titles[1] == label_view.plain);
    }
}

SFH_TEST(ui_text_leaves_markup_fragments_and_story_children_to_the_story_hooks) {
    UiTextHookFixture fixture(false, dictionary_tsv, true);
    fixture.gate.enable();
    fixture.locale.set_mode(sfh::LocaleMode::zh);
    auto& view = live_views[0];
    auto& parent = live_views[1];
    for (const auto owner : {"ChunkView", "SimpleChunkView", "SimpleOptionButton"}) {
        view.parent = nullptr;
        invoke_setter(3, "Cancel", live_object(view));
        SFH_REQUIRE(view.plain == "取消");
        parent.owner = owner;
        view.parent = live_object(parent);
        invoke_setter(3, "Cancel", live_object(view));
        SFH_REQUIRE(view.plain == "Cancel");
        attributed.original.plain = as_object("Cancel");
        invoke_attributed_setter(reinterpret_cast<sfh::ObjcId>(&attributed.original), live_object(view));
        SFH_REQUIRE(attributed.seen == reinterpret_cast<sfh::ObjcId>(&attributed.original));
    }
    view.parent = nullptr;
    const auto forwards = view.forwards;
    fixture.locale.set_mode(sfh::LocaleMode::en);
    fixture.locale.poll_refresh_on_main_thread();
    SFH_REQUIRE(view.forwards == forwards && attributed.copies == 0);

    fixture.locale.set_mode(sfh::LocaleMode::zh);
    using MarkupFn = sfh::ObjcId (*)(sfh::ObjcId, sfh::Selector, sfh::ObjcId, sfh::ObjcId, sfh::ObjcId, std::uint32_t);
    using InitFn = sfh::ObjcId (*)(sfh::ObjcId, sfh::Selector, sfh::ObjcId, sfh::ObjcId);
    const auto parser = reinterpret_cast<sfh::ObjcId>(fake_class("INKMarkupParser"));
    const auto font = as_object("font");
    const auto styles = as_object("styles");
    std::bit_cast<MarkupFn>(methods[markup_method].implementation)(
        parser, fake_selector(methods[markup_method].selector.data()), as_object("Cancel"), font, styles, 7);
    SFH_REQUIRE(seen_string() == "Cancel" && seen_number == 7 && seen_arg0 == font && seen_locale == styles);
    std::bit_cast<InitFn>(methods[gs_attr_init_method].implementation)(
        as_object("attrs"), fake_selector("initWithString:attributes:"), as_object("Cancel"), styles);
    SFH_REQUIRE(seen_string() == "取消");
}

SFH_TEST(ui_text_reloads_open_secondary_views_and_retires_destroyed_owners) {
    UiTextHookFixture fixture(false, dictionary_tsv, true, true, true);
    fixture.gate.enable();
    resource_views[inventory_controller] = {"InventoryViewController", {nullptr, resource_object(inventory_visual),
        resource_object(inventory_button), resource_object(inventory_names)}};
    resource_views[inventory_visual] = {"InventoryView", {resource_object(inventory_button_list)}};
    resource_views[inventory_names] = {"ResourceList", {as_object("potions")}};
    resource_views[inventory_button_list] = {"ResourceList", {resource_object(inventory_button)}};
    resource_views[inventory_button].owner = "SecondaryView";
    resource_views[category_keys] = {"ResourceList", {as_object("potions")}};
    for (const auto resource : {inventory_root, categories_en, categories_zh, active_category_en, active_category_zh,
                                spell_data_en, spell_data_zh, spell_row_en, spell_row_zh, preface_root, preface_row})
        resource_views[resource].owner = "NSDictionary";
    resource_views[spell_controller] = {"SpellcastingViewController", {nullptr, resource_object(spell_visual)}};
    resource_views[spell_visual] = {"SpellDescriptionView", {live_object(live_views[0])}};
    resource_views[preface_pages] = {"ResourceList", {resource_object(preface_row)}};
    resource_views[preface_visual] = {"SpellBookPrefacePageView", {nullptr, live_object(live_views[1])}};
    resource_views[credits_visual].owner = "AP_WebView";
    live_views[2].button = false;
    resource_views[tooltip_visual] = {"TooltipView", {live_object(live_views[2])}};
    resource_views[rewind_visual] = {"TimeWidgetRewindButton", {live_object(live_views[2])}};

    call_resource<sfh::ObjcId>(inventory_controller, "initWithJsonIndexFilename:", as_object("inventory.json"));
    call_resource<sfh::ObjcId>(spell_controller, "spellbookContents");
    call_resource<sfh::ObjcId>(preface_visual, "initWithFrame:bodyText:", NativeFrame{}, as_object("Spellbook preface"));
    call_resource(credits_visual, "loadHtmlResource:", as_object("s1/credits.html"));
    call_resource<sfh::ObjcId>(tooltip_visual, "initWithString:hasDownWidget:", as_object("Cancel"), 1);

    secondary_chinese = true;
    fixture.locale.set_mode(sfh::LocaleMode::zh);
    fixture.locale.poll_refresh_on_main_thread();
    SFH_REQUIRE(inventory_loads == 2 && resource_views[inventory_controller].slots[0] == resource_object(categories_zh));
    SFH_REQUIRE(resource_views[inventory_controller].slots[4] == resource_object(active_category_zh));
    SFH_REQUIRE(resource_views[inventory_button].updates == 1 && resource_views[inventory_names].updates == 1);
    SFH_REQUIRE(resource_views[inventory_controller].updates == 2);
    SFH_REQUIRE(spell_loads == 2 && live_views[0].plain == "闪电");
    SFH_REQUIRE(preface_loads == 1 && live_views[1].plain == "卷首文");
    SFH_REQUIRE(resource_views[credits_visual].updates == 2);
    SFH_REQUIRE(live_views[2].plain == "取消" && live_views[2].layouts >= 2);

    call_resource(tooltip_visual, "dealloc");
    call_resource(rewind_visual, "setTitle:", as_object("取消"));
    call_resource(inventory_controller, "dealloc");
    call_resource(credits_visual, "dealloc");
    secondary_chinese = false;
    fixture.locale.set_mode(sfh::LocaleMode::en);
    fixture.locale.poll_refresh_on_main_thread();
    SFH_REQUIRE(resource_views[inventory_controller].destroyed && inventory_loads == 2);
    SFH_REQUIRE(resource_views[credits_visual].destroyed && resource_views[credits_visual].updates == 2);
    SFH_REQUIRE(resource_views[tooltip_visual].destroyed && live_views[2].plain == "Cancel");
    SFH_REQUIRE(resource_views[rewind_visual].updates == 1);
    SFH_REQUIRE(spell_loads == 3 && live_views[0].plain == "Lightning flash");
    SFH_REQUIRE(preface_loads == 1 && live_views[1].plain == "Spellbook preface");

    call_resource(preface_visual, "dealloc");
    call_resource(rewind_visual, "dealloc");
    has_spell_name = false;
    secondary_chinese = true;
    fixture.locale.set_mode(sfh::LocaleMode::zh);
    fixture.locale.poll_refresh_on_main_thread();
    SFH_REQUIRE(resource_views[preface_visual].destroyed && live_views[1].plain == "Spellbook preface");
    SFH_REQUIRE(resource_views[rewind_visual].destroyed && resource_views[rewind_visual].updates == 1);
    SFH_REQUIRE(spell_loads == 4 && nil_dictionary_keys == 0 && live_views[0].plain == "Lightning flash");
    call_resource(spell_controller, "dealloc");
    fixture.locale.set_mode(sfh::LocaleMode::en);
    fixture.locale.poll_refresh_on_main_thread();
    SFH_REQUIRE(resource_views[spell_controller].destroyed && spell_loads == 4);
}

SFH_TEST(ui_text_refreshes_native_alert_labels_when_the_game_has_no_alert_setters) {
    TempDirectory directory;
    directory.write_dictionary(dice_dictionary_tsv);
    const auto api = fake_api();
    secondary_runtime = constant_fixture = allow_local_dealloc = true;
    methods[5] = methods[6] = {};
    sfh::RuntimeBridge bridge(api);
    sfh::HookGate gate;
    sfh::LocaleState locale({.initial_mode = sfh::LocaleMode::en});
    sfh::UiTextHookState hook(api, directory.root, false, &locale);
    SFH_REQUIRE(hook.prepare(bridge, gate));
    sfh::HookTransaction transaction(api);
    SFH_REQUIRE(hook.stage(transaction));
    transaction.commit();
    gate.enable();

    resource_views[native_alert] = {"AP_AlertView", {live_object(live_views[0]), live_object(live_views[1])}};
    invoke_setter(3, "Cancel", live_object(live_views[0]));
    invoke_setter(3, "Continue", live_object(live_views[1]));
    call_resource(native_alert, "show");
    locale.set_mode(sfh::LocaleMode::zh);
    locale.poll_refresh_on_main_thread();
    SFH_REQUIRE(live_views[0].plain == "取消" && live_views[1].plain == "继续");
    SFH_REQUIRE(resource_views[native_alert].updates == 4);
    call_resource(native_alert, "dealloc");
    locale.set_mode(sfh::LocaleMode::en);
    locale.poll_refresh_on_main_thread();
    SFH_REQUIRE(resource_views[native_alert].destroyed && resource_views[native_alert].updates == 4);
    SFH_REQUIRE(live_views[0].plain == "取消" && live_views[1].plain == "继续");

    gate.disable();
    SFH_REQUIRE(transaction.rollback());
    SFH_REQUIRE(gate.wait_idle(1000));
    hook.retire_after_rollback();
}

SFH_TEST(ui_text_provenance_keeps_last_512_pairs_bidirectionally) {
    UiTextHookFixture fixture(false, dictionary_tsv, true);
    fixture.gate.enable();
    for (unsigned i = 0; i < 513; ++i)
        sfh::remember_ui_pair("Location " + std::to_string(i), "地点 " + std::to_string(i));
    const auto first = as_object("Location 0");
    SFH_REQUIRE(sfh::localized_ui_title(first, sfh::LocaleMode::zh) == first);
    for (unsigned i = 1; i < 513; ++i) {
        const auto english = "Location " + std::to_string(i);
        const auto chinese = "地点 " + std::to_string(i);
        SFH_REQUIRE(object_string(sfh::localized_ui_title(as_object(english.c_str()), sfh::LocaleMode::zh)) == chinese);
        SFH_REQUIRE(object_string(sfh::localized_ui_title(as_object(chinese.c_str()), sfh::LocaleMode::en)) == english);
    }
}

SFH_TEST(ui_text_reloads_dice_opponent_before_refreshing_live_dialogue) {
    UiTextHookFixture fixture(false, dice_dictionary_tsv, true, true, true);
    fixture.gate.enable();
    for (const auto id : {dice_parameters, opponent_en, opponent_zh}) resource_views[id].owner = "NSDictionary";
    resource_views[dice_game].owner = "DiceGame";
    resource_views[dice_info].owner = "DiceInfoBox";
    resource_views[dice_dialogue].owner = "DiceDialogueView";
    const sfh::ObjcId nil{};
    call_resource<sfh::ObjcId>(dice_game, "initWithState:story:parameters:",
                               resource_object(opponent_en), nil, resource_object(dice_parameters));
    call_resource<sfh::ObjcId>(dice_info, "initWithText:", as_object("Monk"));
    call_resource<sfh::ObjcId>(dice_dialogue, "initWithText:bid:thinkingText:", as_object("Monk"), nil, nil);
    for (const bool chinese : {true, false, true}) {
        secondary_chinese = chinese;
        fixture.locale.toggle();
        fixture.locale.poll_refresh_on_main_thread();
        SFH_REQUIRE(resource_views[dice_game].slots[0] == resource_object(chinese ? opponent_zh : opponent_en));
        for (const auto id : {dice_info, dice_dialogue})
            SFH_REQUIRE(object_string(resource_views[id].slots[0]) == (chinese ? "僧人" : "Monk"));
    }
    for (const auto id : {dice_game, dice_info, dice_dialogue}) call_resource(id, "dealloc");
    secondary_chinese = false;
    fixture.locale.toggle();
    fixture.locale.poll_refresh_on_main_thread();
    for (const auto id : {dice_game, dice_info, dice_dialogue})
        SFH_REQUIRE(resource_views[id].destroyed && resource_views[id].updates == 3);
}

SFH_TEST(ui_text_reverse_maps_dice_options_and_restores_each_dice_hook) {
    {
        UiTextHookFixture fixture(false, dice_dictionary_tsv);
        fixture.gate.enable();
        struct Choice { const char* text; const char* key; };
        constexpr Choice choices[]{
            {"掷骰子", "Roll dice"}, {"再次掷骰子", "Roll dice again"},
            {"叫点3个四点", "Bid"}, {"开盅！", "Call!"}, {"开盅看骰", "Reveal dice"}, {"继续", "Continue"},
        };
        for (const auto& choice : choices) {
            invoke_setter(dice_option_method, choice.text);
            SFH_REQUIRE(object_string(seen_text) == choice.key);
        }
        const auto* english = "Bid three fours";
        invoke_setter(dice_option_method, english);
        SFH_REQUIRE(seen_text == as_object(english));

        fixture.locale.set_mode(sfh::LocaleMode::en);
        invoke_setter(dice_option_method, choices[0].text);
        SFH_REQUIRE(object_string(seen_text) == "Roll dice");
    }
    SFH_REQUIRE(methods[dice_option_method].implementation == imp(&original_setter));
    SFH_REQUIRE(methods[alert_button_title_method].implementation == imp(&original_alert_button_title));
    SFH_REQUIRE(methods[dice_dialogue_method].implementation == imp(&original_dice_dialogue));
    SFH_REQUIRE(methods[dice_value_method].implementation == imp(&original_dice_value));
    SFH_REQUIRE(methods[dice_verb_method].implementation == imp(&original_dice_verb));
}

SFH_TEST(ui_text_reverse_maps_alert_button_title_using_first_tsv_row) {
    UiTextHookFixture fixture(false, dice_dictionary_tsv);
    fixture.gate.enable();
    using Fn = sfh::ObjcId (*)(sfh::ObjcId, sfh::Selector, std::int32_t);
    const auto title_at = std::bit_cast<Fn>(methods[alert_button_title_method].implementation);
    const auto selector = fake_selector("buttonTitleAtIndex:");
    const auto alert = as_object("alert");
    SFH_REQUIRE(object_string(title_at(alert, selector, 0)) == "Cancel" && seen_number == 0);
    SFH_REQUIRE(object_string(title_at(alert, selector, 1)) == "未知按钮" && seen_number == 1);
    fixture.locale.set_mode(sfh::LocaleMode::en);
    SFH_REQUIRE(object_string(title_at(alert, selector, 0)) == "Cancel" && seen_number == 0);
}

SFH_TEST(ui_text_extracts_and_appends_dice_dialogue_with_punctuation) {
    UiTextHookFixture fixture;
    fixture.gate.enable();
    using Fn = sfh::ObjcId (*)(sfh::ObjcId, sfh::Selector, sfh::ObjcId, std::int32_t, sfh::ObjcId);
    const auto process = std::bit_cast<Fn>(methods[dice_dialogue_method].implementation);
    const auto selector = fake_selector("processDiceDialogue:creatingDialogue:appending:");
    const auto dice = as_object("dice");
    const auto call = [&](const char* text, std::int32_t creating, const char* append) {
        return process(dice, selector, as_object(text), creating, as_object(append));
    };
    const auto* monk = "“我就是你眼前看到的这样，”僧人正色答道，“一介卑微的僧人罢了。”";
    SFH_REQUIRE(object_string(call(monk, 1, nullptr)) == "我就是你眼前看到的这样，一介卑微的僧人罢了。");
    SFH_REQUIRE(object_string(call("僧人说：'轮到我了,' 又说‘请开盅！’", 1, "")) == "轮到我了,请开盅！");
    SFH_REQUIRE(object_string(call("僧人移开骰盅。", 0, "叫点3个四点")) == "僧人移开骰盅。“叫点3个四点。”");
    SFH_REQUIRE(object_string(call("僧人说：'轮到我了,'", 0, "叫点3个四点")) == "僧人说：'轮到我了。叫点3个四点。'");
    SFH_REQUIRE(object_string(call("僧人说：“准备好了！”", 0, "开盅！")) == "僧人说：“准备好了！开盅！”");
    SFH_REQUIRE(call(monk, 0, nullptr) == as_object(monk));
    SFH_REQUIRE(call(monk, 0, "") == as_object(monk));

    const auto* english = "'My turn,' the monk said.";
    const auto* append = "Bid three fours";
    SFH_REQUIRE(call(english, 1, append) == dice);
    SFH_REQUIRE(seen_text == as_object(english) && seen_number == 1 && seen_arg0 == as_object(append));
    fixture.locale.set_mode(sfh::LocaleMode::en);
    SFH_REQUIRE(call(monk, 0, append) == dice);
    SFH_REQUIRE(seen_text == as_object(monk) && seen_number == 0 && seen_arg0 == as_object(append));
}

SFH_TEST(ui_text_localizes_dice_values_and_forwards_out_of_range_values) {
    UiTextHookFixture fixture;
    fixture.gate.enable();
    using Fn = sfh::ObjcId (*)(sfh::ObjcId, sfh::Selector, std::int32_t, std::int32_t);
    const auto value_string = std::bit_cast<Fn>(methods[dice_value_method].implementation);
    const auto selector = fake_selector("diceValueString:asPlural:");
    const auto dice = as_object("dice");
    constexpr const char* faces[]{"一点", "二点", "三点", "四点"};
    for (std::int32_t value = 1; value <= 4; ++value) {
        for (const auto plural : {0, 1}) {
            SFH_REQUIRE(object_string(value_string(dice, selector, value, plural)) == faces[value - 1]);
        }
    }
    for (const auto value : {0, 5}) {
        SFH_REQUIRE(value_string(dice, selector, value, 1) == dice && seen_number == value);
        SFH_REQUIRE(object_string(seen_arg0) == "plural");
    }
    fixture.locale.set_mode(sfh::LocaleMode::en);
    SFH_REQUIRE(value_string(dice, selector, 1, 0) == dice && seen_number == 1);
    SFH_REQUIRE(object_string(seen_arg0) == "singular");
}

SFH_TEST(ui_text_omits_dice_verb_in_chinese) {
    UiTextHookFixture fixture;
    fixture.gate.enable();
    using Fn = sfh::ObjcId (*)(sfh::ObjcId, sfh::Selector, std::int32_t);
    const auto verb = std::bit_cast<Fn>(methods[dice_verb_method].implementation);
    const auto selector = fake_selector("areOrIs:");
    const auto dice = as_object("dice");
    SFH_REQUIRE(object_string(verb(dice, selector, 1)).empty());
    SFH_REQUIRE(object_string(verb(dice, selector, 2)).empty());
    fixture.locale.set_mode(sfh::LocaleMode::en);
    SFH_REQUIRE(object_string(verb(dice, selector, 1)) == "is");
    SFH_REQUIRE(object_string(verb(dice, selector, 2)) == "are");
}

SFH_TEST(ui_text_renders_zero_stamina_loss_without_translating_no_as_boolean_and_keeps_bilingual_pair) {
    constexpr auto tsv =
        "exact\tNo\t否\n"
        "exact\tPerfect punch-up!\t漂亮的对拳！\n"
        "exact\tBrilliant boxing!\t精湛的拳法！\n"
        "format\t<br><i>%@ stamina lost. %@</i>\t<br><i>损失了%@点体力。%@</i>\n";
    for (const auto start : {sfh::LocaleMode::zh, sfh::LocaleMode::en}) {
        UiTextHookFixture fixture(false, tsv, true);
        render_bilingual_formats = true;
        fixture.locale.set_mode(start);
        fixture.gate.enable();

        const auto zero = invoke_format(2, nullptr, "<br><i>%@ stamina lost. %@</i>",
                                        as_object("No"), as_object("Perfect punch-up!"));
        constexpr auto zero_en = "<br><i>No stamina lost. Perfect punch-up!</i>";
        constexpr auto zero_zh = "<br><i>未损失体力。漂亮的对拳！</i>";
        SFH_REQUIRE(object_string(zero) == (start == sfh::LocaleMode::zh ? zero_zh : zero_en));
        SFH_REQUIRE(object_string(sfh::localized_ui_title(as_object(zero_en), sfh::LocaleMode::zh)) == zero_zh);
        SFH_REQUIRE(object_string(sfh::localized_ui_title(as_object(zero_zh), sfh::LocaleMode::en)) == zero_en);

        const auto lost = invoke_format(2, nullptr, "<br><i>%@ stamina lost. %@</i>",
                                        as_object("3"), as_object("Brilliant boxing!"));
        constexpr auto lost_en = "<br><i>3 stamina lost. Brilliant boxing!</i>";
        constexpr auto lost_zh = "<br><i>损失了3点体力。精湛的拳法！</i>";
        SFH_REQUIRE(object_string(lost) == (start == sfh::LocaleMode::zh ? lost_zh : lost_en));
        SFH_REQUIRE(object_string(sfh::localized_ui_title(as_object(lost_en), sfh::LocaleMode::zh)) == lost_zh);
        SFH_REQUIRE(object_string(sfh::localized_ui_title(as_object(lost_zh), sfh::LocaleMode::en)) == lost_en);

        // Standalone "No" must still translate to "否" for Yes/No prompts.
        auto& button = live_views[2];
        fixture.locale.set_mode(sfh::LocaleMode::zh);
        using ButtonFn = void (*)(sfh::ObjcId, sfh::Selector, sfh::ObjcId, std::int32_t);
        std::bit_cast<ButtonFn>(methods[4].implementation)(
            live_object(button), fake_selector("setTitle:forState:"), as_object("No"), 0);
        SFH_REQUIRE(button.titles[0] == "否");
    }
}

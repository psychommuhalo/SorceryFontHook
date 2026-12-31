#include "../runtime/src/pak_route_hook.h"
#include "sfh/ui_text_hook.h"
#include "native_test_paths.h"
#include "test_framework.h"

#include <Windows.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

namespace {

template <typename Pointer>
Pointer pointer_at(uintptr_t value) {
    return reinterpret_cast<Pointer>(value);
}

template <typename Function>
sfh::Imp as_imp(Function function) {
    static_assert(sizeof(Function) == sizeof(sfh::Imp));
    return std::bit_cast<sfh::Imp>(function);
}

using ObjectFn = sfh::ObjcId (*)(sfh::ObjcId, sfh::Selector, sfh::ObjcId);
using NoArgObjectFn = sfh::ObjcId (*)(sfh::ObjcId, sfh::Selector);
using DeallocFn = void (*)(sfh::ObjcId, sfh::Selector);

constexpr uintptr_t pak_class_value = 10;
constexpr uintptr_t pak_meta_value = 11;
constexpr uintptr_t search_class_value = 12;
constexpr uintptr_t search_meta_value = 13;
constexpr uintptr_t item_class_value = 14;
constexpr uintptr_t string_class_value = 15;
constexpr uintptr_t data_class_value = 16;
constexpr uintptr_t data_meta_value = 17;
constexpr uintptr_t factory_selector_value = 20;
constexpr uintptr_t item_selector_value = 21;
constexpr uintptr_t dealloc_selector_value = 22;
constexpr uintptr_t utf8_selector_value = 23;
constexpr uintptr_t data_selector_value = 24;
constexpr uintptr_t data_with_bytes_selector_value = 25;
constexpr uintptr_t no_copy_selector_value = 26;
constexpr uintptr_t retain_selector_value = 27;
constexpr uintptr_t release_selector_value = 28;
constexpr uintptr_t file_value = 30;
constexpr uintptr_t resource_value = 31;
constexpr uintptr_t pak_value = 32;
constexpr uintptr_t item_value = 33;
constexpr uintptr_t unknown_pak_value = 34;
constexpr uintptr_t unknown_item_value = 35;
constexpr uintptr_t name_value = 36;
constexpr uintptr_t original_data_value = 37;
constexpr uintptr_t external_data_value = 38;
constexpr uintptr_t mapped_data_value = 39;
constexpr uintptr_t parent_ivar_value = 40;
constexpr uintptr_t name_ivar_value = 41;
constexpr uintptr_t method_base_value = 100;

enum FakeMethod : std::size_t {
    knot_init = 10, knot_stitch, knot_block, knot_dealloc, parse_json, alloc_knot,
    clear_stitches, string_with_utf8,
    scene_start, scene_show, scene_content, scene_marker, scene_custom, scene_action, scene_sequence,
    scene_dealloc, scene_options_dealloc, scene_content_dealloc, scene_marker_dealloc,
    scene_allocate, scene_get, scene_process, scene_count, scene_at, scene_copy, scene_silent,
    scene_init, scene_button, scene_restyle, scene_title, scene_markup, scene_label,
    scene_number_of_chunks, scene_chunk_at_index, scene_append, scene_chunk_text, scene_invalidate,
    scene_remove, scene_show_array, scene_show_titles, scene_story_init, scene_story_json, scene_saved_chunk,
    scene_choice_index, scene_choice_event, scene_append_string, scene_is_kind, scene_option_at, scene_button_at,
    scene_map_name, scene_map_alternative, scene_member, scene_simple_init, scene_simple_alloc, scene_simple_dealloc, scene_alert,
    scene_clear, scene_write, scene_bool, scene_replace, scene_evaluate_block, scene_bytes, scene_length,
    method_count,
};
constexpr auto en_ink_value = 42;
constexpr auto filename_value = 43;
constexpr auto zh_dictionary_value = 44;
constexpr auto en_dictionary_value = 45;
constexpr auto knot_class_value = 46;
constexpr auto knot_meta_value = 47;
constexpr auto json_class_value = 48;
constexpr auto json_meta_value = 49;
constexpr auto string_meta_value = 50;
constexpr auto knot_ivar_base_value = 80;

struct FakeKnot {
    sfh::ObjcId blocks{};
    sfh::ObjcId content{};
    sfh::ObjcId ranges{};
    sfh::ObjcId filename{};
    sfh::ObjcId stitches{};
};

std::array<sfh::Imp, method_count> method_imps{};
std::array<const char*, method_count> method_encodings{};
FakeKnot live_knot;
FakeKnot temporary_knot;
bool knots_present{};
bool fail_json{};
const char* original_item_name{};
int json_calls{};
int clear_calls{};
int factory_calls{};
int item_calls{};
int dealloc_calls{};
int data_calls{};
int locale_load_calls{};
int copied_data_calls{};
int no_copy_calls{};
int retains{};
int releases{};
std::string copied_data;
std::string_view mapped_data;
int setter_calls{};
int failed_setter_calls{};
sfh::ObjcMethod failed_setter_method{};
bool parent_layout_valid{true};
bool name_layout_valid{true};
bool activate_factory_during_setter{};
bool activate_data_during_setter{};
sfh::ObjcId factory_activation_result{};
sfh::ObjcId data_activation_result{};
const char* file_utf8{"C:\\SteamLibrary\\steamapps\\common\\Sorcery!\\COMMON.OBB"};
const char* resource_utf8{"FightScenes/ogre.json"};
const char* name_utf8{"Sorcery1.json"};
sfh::ObjcId factory_result{};
sfh::ObjcId data_result{};
std::string loaded_resource;
std::string loaded_type;
std::string loaded_container;

sfh::ObjcClass pak_class() { return pointer_at<sfh::ObjcClass>(pak_class_value); }
sfh::ObjcClass pak_meta() { return pointer_at<sfh::ObjcClass>(pak_meta_value); }
sfh::ObjcClass search_class() { return pointer_at<sfh::ObjcClass>(search_class_value); }
sfh::ObjcClass search_meta() { return pointer_at<sfh::ObjcClass>(search_meta_value); }
sfh::ObjcClass item_class() { return pointer_at<sfh::ObjcClass>(item_class_value); }
sfh::ObjcClass string_class() { return pointer_at<sfh::ObjcClass>(string_class_value); }
sfh::ObjcClass data_class() { return pointer_at<sfh::ObjcClass>(data_class_value); }
sfh::ObjcClass data_meta() { return pointer_at<sfh::ObjcClass>(data_meta_value); }
sfh::Selector factory_selector() { return pointer_at<sfh::Selector>(factory_selector_value); }
sfh::Selector item_selector() { return pointer_at<sfh::Selector>(item_selector_value); }
sfh::Selector dealloc_selector() { return pointer_at<sfh::Selector>(dealloc_selector_value); }
sfh::Selector utf8_selector() { return pointer_at<sfh::Selector>(utf8_selector_value); }
sfh::Selector data_selector() { return pointer_at<sfh::Selector>(data_selector_value); }
sfh::Selector data_with_bytes_selector() {
    return pointer_at<sfh::Selector>(data_with_bytes_selector_value);
}
sfh::Selector no_copy_selector() { return pointer_at<sfh::Selector>(no_copy_selector_value); }
sfh::Selector retain_selector() { return pointer_at<sfh::Selector>(retain_selector_value); }
sfh::Selector release_selector() { return pointer_at<sfh::Selector>(release_selector_value); }
sfh::ObjcId file_object() { return pointer_at<sfh::ObjcId>(file_value); }
sfh::ObjcId resource_object() { return pointer_at<sfh::ObjcId>(resource_value); }
sfh::ObjcId pak_object() { return pointer_at<sfh::ObjcId>(pak_value); }
sfh::ObjcId item_object() { return pointer_at<sfh::ObjcId>(item_value); }
sfh::ObjcId unknown_pak_object() { return pointer_at<sfh::ObjcId>(unknown_pak_value); }
sfh::ObjcId unknown_item_object() { return pointer_at<sfh::ObjcId>(unknown_item_value); }
sfh::ObjcId name_object() { return pointer_at<sfh::ObjcId>(name_value); }
sfh::ObjcId original_data_object() { return pointer_at<sfh::ObjcId>(original_data_value); }
sfh::ObjcId external_data_object() { return pointer_at<sfh::ObjcId>(external_data_value); }
sfh::ObjcId mapped_data_object() { return pointer_at<sfh::ObjcId>(mapped_data_value); }
sfh::ObjcIvar parent_ivar() { return pointer_at<sfh::ObjcIvar>(parent_ivar_value); }
sfh::ObjcIvar name_ivar() { return pointer_at<sfh::ObjcIvar>(name_ivar_value); }
sfh::ObjcMethod method_at(std::size_t index) {
    return pointer_at<sfh::ObjcMethod>(method_base_value + index);
}
std::size_t method_index(sfh::ObjcMethod method) {
    return reinterpret_cast<uintptr_t>(method) - method_base_value;
}

sfh::ObjcId original_factory(sfh::ObjcId, sfh::Selector, sfh::ObjcId) {
    ++factory_calls;
    return factory_result;
}

sfh::ObjcId original_item(sfh::ObjcId, sfh::Selector, sfh::ObjcId) {
    ++item_calls;
    return item_object();
}

void original_dealloc(sfh::ObjcId, sfh::Selector) {
    ++dealloc_calls;
}

sfh::ObjcId original_data(sfh::ObjcId, sfh::Selector) {
    ++data_calls;
    if (knots_present && std::string_view{original_item_name ? original_item_name : name_utf8}.ends_with(".inkcontent"))
        return pointer_at<sfh::ObjcId>(en_ink_value);
    return data_result;
}

void init_knot(sfh::ObjcId self, sfh::Selector, sfh::ObjcId dictionary) {
    auto& knot = *reinterpret_cast<FakeKnot*>(self);
    const auto base = dictionary == pointer_at<sfh::ObjcId>(zh_dictionary_value) ? 200 : 210;
    knot = {pointer_at<sfh::ObjcId>(base), nullptr, pointer_at<sfh::ObjcId>(base + 1),
            pointer_at<sfh::ObjcId>(filename_value), pointer_at<sfh::ObjcId>(base + 2)};
}

sfh::ObjcId read_knot(sfh::ObjcId self, sfh::Selector, sfh::ObjcId) {
    auto& knot = *reinterpret_cast<FakeKnot*>(self);
    if (!knot.content) {
        name_utf8 = "Sorcery1.inkcontent";
        knot.content = std::bit_cast<NoArgObjectFn>(method_imps[5])(item_object(), data_selector());
    }
    return knot.blocks;
}

sfh::ObjcId parse_knot_json(sfh::ObjcId, sfh::Selector, sfh::ObjcId data, std::uint32_t, sfh::ObjcId*) {
    ++json_calls;
    if (fail_json) return nullptr;
    return pointer_at<sfh::ObjcId>(data == external_data_object() ? zh_dictionary_value : en_dictionary_value);
}

sfh::ObjcId allocate_knot(sfh::ObjcId, sfh::Selector) {
    temporary_knot = {};
    return reinterpret_cast<sfh::ObjcId>(&temporary_knot);
}

void clear_knot_stitches(sfh::ObjcId, sfh::Selector) { ++clear_calls; }

namespace scene {
std::deque<std::string> saved_strings;
std::string enemy_json;
std::string localized_enemy_json;
constexpr uintptr_t saved_base = 1500;
const char* data_bytes(sfh::ObjcId data, sfh::Selector) {
    return data == original_data_object() ? enemy_json.data() : copied_data.data();
}
unsigned data_length(sfh::ObjcId data, sfh::Selector) {
    return static_cast<unsigned>(data == original_data_object() ? enemy_json.size() : copied_data.size());
}
constexpr uintptr_t note_base = 850;
constexpr const char* notes[]{"isCombatOnlyChunk", "isDiceScratchChunk", "@[round1]Strike", "@[round1]出击",
    "@[round2]Parry", "@[round2]格挡", "@[round3]Unpaired", "@[round1]Strike@[round2]Parry",
    "@[round1]出击@[round2]格挡", "Spell", "Item", " \t\n",
    "@[round1]Dodge", "@[round2]Block", "@[round3]Riposte",
    "@[round1]闪避", "@[round2]防御", "@[round3]反击"};
}

sfh::ObjcId make_story_name(sfh::ObjcId, sfh::Selector, const char* name) {
    const auto text = std::string_view{name};
    for (std::size_t i = 0; i < std::size(scene::notes); ++i)
        if (text == scene::notes[i]) return pointer_at<sfh::ObjcId>(scene::note_base + i);
    if (text == "locations") return pointer_at<sfh::ObjcId>(810);
    if (text == "descriptiveName") return pointer_at<sfh::ObjcId>(813);
    if (text == "ancientDescriptiveName") return pointer_at<sfh::ObjcId>(814);
    if (text == "Tower" || text == "塔楼") return pointer_at<sfh::ObjcId>(text == "Tower" ? 825 : 826);
    if (text == "Old Tower" || text == "旧塔") return pointer_at<sfh::ObjcId>(text == "Old Tower" ? 827 : 828);
    if (text.empty()) return pointer_at<sfh::ObjcId>(831);
    if (text == "Fourth<br><br>Sequence" || text == "Fifth + tail" || text == "第五段 + tail")
        return pointer_at<sfh::ObjcId>(832);
    if (text == "Cross" || text == "渡河") return pointer_at<sfh::ObjcId>(text == "Cross" ? 513 : 512);
    if (!scene::enemy_json.empty() && !text.ends_with(".json") && !text.ends_with(".inkcontent")) {
        auto& strings = scene::saved_strings;
        const auto index = std::find(strings.begin(), strings.end(), text) - strings.begin();
        if (static_cast<std::size_t>(index) == strings.size()) strings.emplace_back(text);
        return pointer_at<sfh::ObjcId>(scene::saved_base + index);
    }
    original_item_name = name;
    return name_object();
}

sfh::ObjcId data_with_bytes(sfh::ObjcId, sfh::Selector, const void* bytes, std::uint32_t size) {
    ++copied_data_calls;
    copied_data.assign(static_cast<const char*>(bytes), size);
    return external_data_object();
}

sfh::ObjcId data_with_no_copy(sfh::ObjcId, sfh::Selector, const void* bytes,
                             std::uint32_t size, int free_when_done) {
    SFH_REQUIRE(free_when_done == 0);
    ++no_copy_calls;
    mapped_data = {static_cast<const char*>(bytes), size};
    return mapped_data_object();
}

sfh::ObjcId retain_data(sfh::ObjcId self, sfh::Selector) {
    ++retains;
    return self;
}

void release_data(sfh::ObjcId self, sfh::Selector) {
    ++releases;
    if (self == reinterpret_cast<sfh::ObjcId>(&temporary_knot))
        std::bit_cast<DeallocFn>(method_imps[knot_dealloc])(self, dealloc_selector());
}

namespace scene {
using Id = sfh::ObjcId;
using Sel = sfh::Selector;
constexpr const char* classes[]{"INKStory", "StoryOptionsView", "StoryContentView", "MapMarkerView",
    "INKCustomContentElement", "INKActionContentElement", "INKSequenceContentElement", "INKStoryChunk",
    "ChunkView", "StoryView", "IllustrationContent", "SimpleChunkView", "SimpleOptionButton", "MapLocation", "AP_AlertView"};
constexpr const char* selectors[]{"processNewChunkWithStitch:silently:", "createOptionViewsForChunk:width:",
    "createContentViewsFromContentArray:reusingChunkView:", "setTitle:", "evaluateInChunk:",
    "state", "currentLogicContext", "fullName", "latestChunk", "options", "optionViews", "linkPath", "title",
    "userInfo", "processResult", "count", "objectAtIndex:", "copyWithZone:", "setSilent:",
    "initWithStitchName:inLogicContext:parent:", "setOptionTitleAtIndex:to:", "setNeedsRestyle",
    "evaluatedContentObjects", "contentViews", "contentView",
    "attributedStringFromMarkedUpString:withFont:customStyles:options:", "setAttributedText:",
    "numberOfChunks", "chunkAtIndex:", "appendCustomContent:", "setContent:", "setNeedsLayout",
    "setNeedsTextLayout", "allowLayoutUpdate", "updateContentSize", "removeContentInRange:",
    "parent", "entryStitch", "logicContext", "initialLogicContext", "superview", "createOptionViews:width:",
    "createOptionViewsWithTitles:", "initFromStoryName:data:", "initFromStoryJson:data:",
    "initFromDictionary:usingInitialContext:story:", "choiceTransitionWithOptionIndex:newChunkContent:extraViewCreation:",
    "storyOptionIndexWasChosen:", "appendStringContent:", "isKindOfClass:", "optionAtIndex:", "customContentClassName",
    "storyOptionsView", "storyContentView", "optionViewAtIndex:", "titleView", "sizeToFit", "layoutSubviews", "lastChunkView",
    "descriptiveName", "alternativeDescription", "objectForKey:", "allKeys", "attributedText", "text", "setText:",
    "initWithFrame:forChunk:textColor:useOutOfMetaphorOptions:", "extraData", "boolValue", "removeAllContent",
    "appendString:asNewContentObject:", "replaceObjectAtIndex:withObject:", "evaluateBuildingBlock:", "bytes", "length"};
constexpr uintptr_t class_base = 300, selector_base = 400;
const Id story = pointer_at<Id>(500), state = pointer_at<Id>(501), logic = pointer_at<Id>(502),
         snapshot = pointer_at<Id>(503), copy = pointer_at<Id>(504), chunk = pointer_at<Id>(505),
         shadow = pointer_at<Id>(506), option = pointer_at<Id>(507), other = pointer_at<Id>(508),
         marker = pointer_at<Id>(509), view = pointer_at<Id>(510), path = pointer_at<Id>(511),
         zh = pointer_at<Id>(512), en = pointer_at<Id>(513);
bool active{}, silent{}, special{};
Id paragraph{};
int evaluations{}, actions{}, restyles{};
Id button_title{}, marker_title{}, option_title{}, shadow_context{};
constexpr int chunk_count = 5;
constexpr int p3_chunks = 3;
constexpr uintptr_t display_base = 540, second_display_base = 555, label_base = 570;
const Id story_view = pointer_at<Id>(515), second_story_view = pointer_at<Id>(516), options_view = pointer_at<Id>(517),
         parent_view = pointer_at<Id>(518), second_parent = pointer_at<Id>(519), initial_context = pointer_at<Id>(520),
         live_array = pointer_at<Id>(521), second_live_array = pointer_at<Id>(522), shadow_array = pointer_at<Id>(523),
         custom = pointer_at<Id>(524), sequence = pointer_at<Id>(525), next_path = pointer_at<Id>(526),
         option_label = pointer_at<Id>(527);
const Id simple_view = pointer_at<Id>(600), simple_shadow = pointer_at<Id>(601), simple_rich = pointer_at<Id>(602),
         simple_shadow_rich = pointer_at<Id>(603), simple_button = pointer_at<Id>(604), simple_shadow_button = pointer_at<Id>(605),
         simple_title = pointer_at<Id>(606), simple_shadow_title = pointer_at<Id>(607),
         map_location = pointer_at<Id>(824), map_en = pointer_at<Id>(825), map_zh = pointer_at<Id>(826),
         ancient_en = pointer_at<Id>(827), ancient_zh = pointer_at<Id>(828), no_view = pointer_at<Id>(829),
         trailing_text = pointer_at<Id>(830), joined_tail = pointer_at<Id>(832),
         copied_array = pointer_at<Id>(833);
const Id strike_en = pointer_at<Id>(852), strike_zh = pointer_at<Id>(853),
         parry_en = pointer_at<Id>(854), parry_zh = pointer_at<Id>(855), unpaired = pointer_at<Id>(856),
         rounds_en = pointer_at<Id>(857), rounds_zh = pointer_at<Id>(858), spell = pointer_at<Id>(859),
         item_note = pointer_at<Id>(860), blank = pointer_at<Id>(861);
struct SceneChunk {
    Id object{}, entry{}, context{}, source{}, view_array{}, second_view_array{}, choices{};
    std::vector<Id> content, views, second_views;
    bool combat{}, dice{}, start_entry{};
};
std::array<SceneChunk, chunk_count> chunks;
std::array<Id, chunk_count> evaluated_contexts;
std::vector<Id> live_views, second_live_views, shadow_text, destroyed, released;
std::array<Id, 10> body, second_body, titles;
std::array<Id, chunk_count> live_titles;
std::vector<int> evaluated_order;
int history_size{}, shadow_index{}, custom_calls{}, sequence_calls{}, parent_sizes{}, second_parent_sizes{};
int dead_messages{}, root_mismatches{}, chunk_setters{}, label_setters{}, layout_calls{};
bool multi{}, extended{}, private_sequence{}, fallback_entry{}, custom_boundary{}, longer_content{}, buttons_visible{};
Id clicked_title{}, simple_body_text{}, simple_option_text{}, simple_color{};
int simple_option_mode{};
std::vector<std::string_view> layout_order;
int option_invalidations{};
float option_title_width{};
int replacements{};
const std::vector<Id>* replay_override{};

uintptr_t key(Id object) { return reinterpret_cast<uintptr_t>(object); }
Id numbered(uintptr_t base, int index) { return pointer_at<Id>(base + index); }
bool english() { return live_knot.blocks == pointer_at<Id>(210); }
std::string_view selector_name(Sel selector) { return selectors[key(reinterpret_cast<Id>(selector)) - selector_base]; }
bool on_scene(Id object) {
    const auto value = key(object);
    return (value >= 500 && value < 590) || (value >= 600 && value <= 607) || (value >= 680 && value <= 844) ||
           (value >= note_base && value < note_base + std::size(notes)) ||
           (value >= saved_base && value < saved_base + saved_strings.size()) ||
           value == zh_dictionary_value || value == en_dictionary_value;
}
void release(Id object, Sel selector) {
    if (multi) released.push_back(object);
    release_data(object, selector);
}
Id advance(Id, Sel, Id name, int) {
    if (!multi) return chunk;
    if (history_size >= (extended ? chunk_count : p3_chunks) || chunks[history_size].entry != name) return nullptr;
    return chunks[history_size++].object;
}
void show(Id, Sel, Id, float) { buttons_visible = true; }
void show_titles(Id, Sel, Id title) { buttons_visible = true; button_title = title; }
void set_alert(Id, Sel, Id) {}
Id init_story(Id self, Sel, Id, Id) { return self; }
Id init_saved(Id self, Sel, Id, Id, Id) { return self; }
void transition(Id, Sel, int, Id, Id) {}
void choose(Id, Sel, int) { if (extended && history_size) clicked_title = live_titles[history_size - 1]; }
void append_string(Id, Sel, Id) {}
sfh::ObjcBool is_kind(Id self, Sel, sfh::ObjcClass cls) {
    const auto type = reinterpret_cast<uintptr_t>(cls);
    const auto id = key(self);
    if (type == class_base + 8) {
        return self == view || (id >= display_base && id < label_base && id != display_base + 4);
    }
    if (type == class_base + 10) return self == custom;
    if (type == class_base + 12) return self == simple_button || self == simple_shadow_button;
    return cls == string_class() && (self == en || self == zh || (id >= 770 && id < 789) || self == trailing_text ||
                                     (id >= saved_base && id < saved_base + saved_strings.size()) ||
                                     (id >= note_base && id < note_base + std::size(notes)));
}
Id display(Id self, Sel, Id array, Id) {
    if (!multi) return view;
    for (const auto& entry : chunks) {
        if (entry.source != array && !(array == copied_array && entry.object == chunks.back().object)) continue;
        const bool second = self == second_story_view;
        const auto& added = second ? entry.second_views : entry.views;
        auto& visible = second ? second_live_views : live_views;
        visible.insert(visible.end(), added.begin(), added.end());
        return second ? entry.second_view_array : entry.view_array;
    }
    return nullptr;
}
Id markup(Id, Sel, Id next, Id, Id, unsigned) { return next; }
void set_label(Id self, Sel, Id next) {
    if (self == simple_rich) { simple_body_text = next; return; }
    if (self == simple_title) { simple_option_text = next; return; }
    if (multi) {
        const auto index = key(self) - label_base;
        if (index < second_body.size()) second_body[index] = next;
        ++label_setters;
    } else paragraph = next;
}
void set_chunk_text(Id self, Sel, Id next) {
    body[key(self) - display_base] = next;
    ++chunk_setters;
}
void set_marker(Id, Sel, Id title) { marker_title = title; }
void set_title(Id self, Sel, Id title) {
    if (self == option) option_title = title;
    if (self == marker) set_marker(self, nullptr, title);
    const auto index = key(self) - display_base;
    if (multi && index < titles.size()) titles[index] = title;
    const auto option_index = key(self) - 750;
    if (extended && option_index < live_titles.size()) live_titles[option_index] = title;
}
void set_button(Id, Sel, int, Id title) { button_title = title; }
void restyle(Id, Sel) { ++restyles; }
void action(Id, Sel, Id) { ++actions; }
void custom_effect(Id, Sel, Id) { ++custom_calls; }
void sequence_effect(Id, Sel, Id self) {
    ++sequence_calls;
    private_sequence = private_sequence && self == shadow && key(shadow_context) >= 710;
    shadow_text.push_back(english() ? numbered(770, 5) : numbered(780, 5));
}
Id allocate(Id, Sel) { return shadow; }
Id duplicate(Id object, Sel, void*) {
    if (multi) {
        const auto index = key(object) - 700;
        if (index < 10 || (index >= 10 && index < 20)) return numbered(700, static_cast<int>(index) + 10);
        if (index >= 30 && index < 30 + chunk_count) return numbered(720, static_cast<int>(index - 30));
        if (object == initial_context) return numbered(720, 9);
        return nullptr;
    }
    return object == logic ? snapshot : object == snapshot ? copy : nullptr;
}
Id init(Id self, Sel, Id name, Id context, Id parent) {
    shadow_context = context;
    if (multi) {
        shadow_index = static_cast<int>(key(name) - 690);
        if (shadow_index < 0 || shadow_index >= chunk_count || parent != story) return nullptr;
        evaluated_contexts[shadow_index] = context;
        return self;
    }
    return name == path && parent == story ? self : nullptr;
}
void set_silent(Id, Sel, int value) { silent = value == 1; }
void clear_chunk(Id self, Sel) {
    for (auto& entry : chunks) if (entry.object == self) entry.content.clear();
}
void write_chunk(Id self, Sel, Id value, int) {
    for (auto& entry : chunks) if (entry.object == self) entry.content.push_back(value);
}
void evaluate_block(Id self, Sel, Id value) {
    for (auto& entry : chunks) if (entry.object == self) entry.content = {value};
}
void replace_item(Id array, Sel, unsigned index, Id value) {
    for (auto& entry : chunks) {
        if (entry.source != array) continue;
        entry.content.at(index) = value;
        ++replacements;
        return;
    }
    SFH_REQUIRE(false);
}
void process(Id self, Sel command) {
    if (multi) {
        if (self != shadow) {
            if (self == chunks[2].object) {
                std::bit_cast<decltype(&process)>(method_imps[scene_process])(chunks[3].object, command);
            } else if (self == chunks[3].object) {
                std::bit_cast<decltype(&evaluate_block)>(method_imps[scene_evaluate_block])(self, nullptr, numbered(780, 3));
                std::bit_cast<decltype(&write_chunk)>(method_imps[scene_write])(chunks[2].object, nullptr, custom, 1);
                std::bit_cast<void (*)(Id, Sel, Id)>(method_imps[scene_append])(self, nullptr, custom);
            }
            return;
        }
        if (silent && self == shadow) {
            ++evaluations;
            evaluated_order.push_back(shadow_index);
        }
        if ((live_knot.content == pointer_at<Id>(en_ink_value)) != english()) ++root_mismatches;
        shadow_text.clear();
        shadow_text.push_back(numbered(english() ? 770 : 780, shadow_index));
        std::bit_cast<void (*)(Id, Sel, Id)>(method_imps[scene_action])(sequence, command, self);
        if (shadow_index == 1) {
            std::bit_cast<void (*)(Id, Sel, Id)>(method_imps[scene_custom])(custom, command, self);
            if (!extended || english()) std::bit_cast<void (*)(Id, Sel, Id)>(method_imps[scene_sequence])(sequence, command, self);
        }
        if (extended && shadow_index == 3 && longer_content && english()) shadow_text.push_back(numbered(770, 5));
        if (replay_override) shadow_text = *replay_override;
        return;
    }
    if (silent && self == shadow && shadow_context == copy) ++evaluations;
    if (special) std::bit_cast<void (*)(Id, Sel, Id)>(method_imps[scene_action])(self, command, self);
}
void append_custom(Id self, Sel, Id value) {
    if (self != shadow) return write_chunk(self, nullptr, value, 1);
    custom_boundary = self == shadow && value == custom && shadow_text.size() == 1;
    shadow_text.push_back(value);
}
const std::vector<Id>* array_items(Id array) {
    if (array == live_array) return &live_views;
    if (array == second_live_array) return &second_live_views;
    if (array == shadow_array) return &shadow_text;
    if (array == copied_array) return &chunks.back().content;
    for (const auto& entry : chunks) {
        if (array == entry.source) return &entry.content;
        if (array == entry.view_array) return &entry.views;
        if (array == entry.second_view_array) return &entry.second_views;
    }
    return nullptr;
}
unsigned count(Id array, Sel) {
    const auto items = multi ? array_items(array) : nullptr;
    return items ? static_cast<unsigned>(items->size()) : 1u;
}
Id at(Id array, Sel, unsigned index) {
    const auto items = multi ? array_items(array) : nullptr;
    return items && index < items->size() ? (*items)[index] : array;
}
Id option_at(Id self, Sel, int) {
    if (!multi) return option;
    for (const auto& entry : chunks) if (entry.object == self) return entry.choices;
    return nullptr;
}
Id button_at(Id, Sel, int) { return view; }
Id map_name(Id, Sel) { return map_en; }
Id map_alternative(Id, Sel) { return ancient_zh; }
Id member(Id self, Sel, Id name) {
    const auto slot = key(name);
    if (slot >= saved_base && slot < saved_base + saved_strings.size()) {
        const auto& field = saved_strings[slot - saved_base];
        if (field == "combat" || field == "enemyData") return self;
        if (field == "ref") return make_story_name(nullptr, nullptr, "beggar_tutorial");
    }
    if (slot == note_base || slot == note_base + 1) {
        for (const auto& entry : chunks) {
            if (entry.object != self) continue;
            return (slot == note_base ? entry.combat : entry.dice) ? en : zh;
        }
    }
    if (slot == 810) return numbered(800, self == pointer_at<Id>(zh_dictionary_value) ? 1 : 0);
    if (slot == 812) return numbered(802, self == numbered(800, 1) ? 1 : 0);
    if (slot == 813) return self == numbered(802, 1) ? map_zh : map_en;
    if (slot == 814) return self == numbered(802, 1) ? ancient_zh : ancient_en;
    return nullptr;
}
int bool_value(Id self, Sel) { return self == en; }
struct SimpleFrame { float x, y, width, height; };
Id allocate_simple(Id, Sel) { return simple_shadow; }
Id init_simple(Id self, Sel, SimpleFrame, Id, Id color, int mode) {
    if (self == simple_shadow) { simple_color = color; simple_option_mode = mode; }
    return self;
}
int number_of_chunks(Id, Sel) { return multi ? history_size : 1; }
Id chunk_at(Id, Sel, int index) { return multi ? chunks[index].object : chunk; }
void invalidate(Id self, Sel selector) {
    const auto name = selector_name(selector);
    if (self == option_label && name == "setNeedsTextLayout") ++option_invalidations;
    // AP_Label::sizeToFit keeps the left edge and shrinks the centered label to its text.
    if (self == option_label && name == "sizeToFit") option_title_width = english() ? 146.0f : 60.0f;
    if (self == story_view || self == options_view || self == parent_view) layout_order.push_back(name);
    if (name == "updateContentSize") {
        if (self == parent_view) ++parent_sizes;
        if (self == second_parent) ++second_parent_sizes;
    } else if (name == "setNeedsLayout" && (self == parent_view || self == second_parent)) ++layout_calls;
}
struct SceneRange { unsigned location, length; };
void remove(Id self, Sel, SceneRange range) {
    auto& visible = self == second_story_view ? second_live_views : live_views;
    if (range.location <= visible.size() && range.length <= visible.size() - range.location) {
        const auto first = visible.begin() + range.location;
        visible.erase(first, first + range.length);
    }
}
Id get(Id self, Sel selector) {
    const auto name = selector_name(selector);
    if (name == "parent") return story;
    if (name == "customContentClassName") return self == custom ? numbered(780, 9) : nullptr;
    if (multi) {
        if (name == "allKeys") return numbered(812, 0);
        if (name == "attributedText" || name == "text") {
            if (self == simple_shadow_rich) return numbered(english() ? 770 : 780, shadow_index);
            if (self == simple_shadow_title) return english() ? en : zh;
        }
        if (name == "state" && self == story) return state;
        if (name == "initialLogicContext") return initial_context;
        if (name == "currentLogicContext") return numbered(700, history_size);
        if (name == "latestChunk") return history_size ? chunks[history_size - 1].object : nullptr;
        if (name == "fullName") return self;
        if (name == "contentViews") return self == second_story_view ? second_live_array : live_array;
        if (name == "superview") {
            if (self == second_story_view) return second_parent;
            if (self == story_view || self == options_view) return parent_view;
            return nullptr;
        }
        if (name == "storyContentView") return self == parent_view ? story_view : self == second_parent ? second_story_view : nullptr;
        if (name == "storyOptionsView") return self == parent_view ? options_view : nullptr;
        if (name == "lastChunkView") return live_views.empty() ? nullptr : live_views.back();
        if (name == "titleView") return self == view ? option_label : nullptr;
        if (name == "contentView" && key(self) >= display_base && key(self) < label_base) {
            return key(self) >= second_display_base ? numbered(label_base, static_cast<int>(key(self) - second_display_base)) : self;
        }
        if (name == "optionViews") return buttons_visible ? view : nullptr;
        if (name == "linkPath" && key(self) >= display_base && key(self) < label_base) {
            ++dead_messages;
            return nullptr;
        }
        if (name == "userInfo" || name == "linkPath") {
            if (extended && key(self) >= 750 && key(self) < 770) return numbered(840, static_cast<int>(key(self) % 10));
            return self == numbered(750, 0) || self == numbered(760, 0) ? next_path : path;
        }
        if (name == "title") {
            if (self == marker) return marker_title;
            if (self == view) return button_title;
            if (self == option) return option_title;
            const auto index = key(self) - display_base;
            if (index < titles.size()) return titles[index];
            if (extended && key(self) >= 750 && key(self) < 755) return live_titles[key(self) - 750];
            if (extended && key(self) >= 760 && key(self) < 765) return numbered(english() ? 770 : 780, static_cast<int>(key(self) - 760));
            if (key(self) >= 750 && key(self) < 760) return key(self) == 750 ? numbered(780, 7) : zh;
            if (key(self) >= 760 && key(self) < 770) return key(self) == 760 ?
                numbered(english() ? 770 : 780, 7) : english() ? en : zh;
        }
        if (self == shadow) {
            if (name == "evaluatedContentObjects") return shadow_array;
            if (name == "options") return numbered(760, shadow_index);
        }
        for (const auto& entry : chunks) {
            if (entry.object != self) continue;
            if (name == "extraData") return self;
            if (name == "evaluatedContentObjects") return entry.source;
            if (name == "entryStitch") return entry.entry;
            if (name == "logicContext") return entry.context;
            if (name == "options") return entry.choices;
        }
        return nullptr;
    }
    if (name == "state") return state;
    if (name == "currentLogicContext") return logic;
    if (name == "latestChunk") return chunk;
    if (name == "fullName" || name == "linkPath" || name == "userInfo") return path;
    if (name == "options") return self == shadow ? other : option;
    if (name == "optionViews") return view;
    if (name == "contentView" || name == "contentViews") return view;
    if (name == "evaluatedContentObjects")
        return self == shadow && live_knot.blocks == pointer_at<Id>(210) ? en : zh;
    if (name == "title") {
        if (self == marker) return marker_title;
        if (self == option) return option_title;
        return live_knot.blocks == pointer_at<Id>(210) ? en : zh;
    }
    return nullptr;
}

void setup(bool full_history = false, bool all_turns = false) {
    active = true;
    multi = full_history;
    extended = all_turns;
    longer_content = false;
    replacements = 0;
    replay_override = nullptr;
    buttons_visible = false;
    option_invalidations = 0;
    option_title_width = 280.0f;
    clicked_title = simple_body_text = simple_option_text = simple_color = nullptr;
    simple_option_mode = 0;
    silent = special = false;
    paragraph = zh;
    evaluations = actions = restyles = 0;
    option_title = button_title = zh;
    marker_title = shadow_context = nullptr;
    history_size = shadow_index = custom_calls = sequence_calls = parent_sizes = second_parent_sizes = 0;
    dead_messages = root_mismatches = chunk_setters = label_setters = layout_calls = 0;
    private_sequence = true;
    fallback_entry = custom_boundary = false;
    evaluated_order.clear();
    layout_order.clear();
    evaluated_contexts = {};
    live_views.clear();
    second_live_views.clear();
    shadow_text.clear();
    destroyed.clear();
    released.clear();
    body = second_body = titles = {};
    for (int i = 0; i < chunk_count; ++i) {
        chunks[i] = {numbered(680, i), numbered(690, i), numbered(730, i), numbered(740, i),
                     numbered(745, i), numbered(795, i), !extended && i == 2 ? option : numbered(750, i),
                     {numbered(780, i)}, {numbered(display_base, i)}, {numbered(second_display_base, i)}};
        if (i < p3_chunks || extended) {
            const auto index = i == 4 ? 6 : i;
            body[index] = second_body[index] = numbered(780, i);
        }
        live_titles[i] = numbered(780, i);
    }
    if (extended) chunks[4].views[0] = numbered(display_base, 6);
    chunks[1].content.insert(chunks[1].content.end(), {custom, numbered(780, 5)});
    chunks[1].views.insert(chunks[1].views.end(), {numbered(display_base, 4), numbered(display_base, 5)});
    chunks[1].second_views.push_back(numbered(second_display_base, 5));
    body[5] = second_body[5] = numbered(780, 5);
    titles[1] = numbered(780, 7);
    const sfh::Imp methods[]{as_imp(&advance), as_imp(&show), as_imp(&display), as_imp(&set_marker),
        as_imp(&custom_effect), as_imp(&action), as_imp(&sequence_effect), as_imp(&original_dealloc), as_imp(&original_dealloc),
        as_imp(&original_dealloc), as_imp(&original_dealloc), as_imp(&allocate), as_imp(&get), as_imp(&process),
        as_imp(&count), as_imp(&at), as_imp(&duplicate), as_imp(&set_silent), as_imp(&init), as_imp(&set_button),
        as_imp(&restyle), as_imp(&set_title), as_imp(&markup), as_imp(&set_label), as_imp(&number_of_chunks),
        as_imp(&chunk_at), as_imp(&append_custom), as_imp(&set_chunk_text), as_imp(&invalidate), as_imp(&remove),
        as_imp(&show), as_imp(&show_titles), as_imp(&init_story), as_imp(&init_story), as_imp(&init_saved),
        as_imp(&transition), as_imp(&choose), as_imp(&append_string), as_imp(&is_kind), as_imp(&option_at), as_imp(&button_at),
        as_imp(&map_name), as_imp(&map_alternative), as_imp(&member), as_imp(&init_simple), as_imp(&allocate_simple),
        as_imp(&original_dealloc), as_imp(&set_alert), as_imp(&clear_chunk), as_imp(&write_chunk),
        as_imp(&bool_value), as_imp(&replace_item), as_imp(&evaluate_block), as_imp(&data_bytes), as_imp(&data_length)};
    static_assert(std::size(methods) == method_count - scene_start);
    const char* encodings[]{"@16@0:4@8i12", "v16@0:4@8f12", "@16@0:4@8@12", "v12@0:4@8", "v12@0:4@8",
        "v12@0:4@8", "v12@0:4@8", "v8@0:4", "v8@0:4", "v8@0:4", "v8@0:4", "@8@0:4"};
    std::copy_n(methods, std::size(methods), method_imps.begin() + scene_start);
    std::copy_n(encodings, std::size(encodings), method_encodings.begin() + scene_start);
    const char* extra_encodings[]{"v16@0:4@8f12", "v12@0:4@8", "@16@0:4@8@12", "@16@0:4@8@12",
        "@20@0:4@8@12@16", "v20@0:4i8@12@?16", "v12@0:4i8", "v12@0:4@8"};
    std::copy_n(extra_encodings, std::size(extra_encodings), method_encodings.begin() + scene_show_array);
    method_encodings[scene_map_name] = method_encodings[scene_map_alternative] = method_encodings[scene_simple_alloc] = "@8@0:4";
    method_encodings[scene_simple_init] = "@36@0:4{CGRect={CGPoint=ff}{CGSize=ff}}8@24@28i32";
    method_encodings[scene_simple_dealloc] = "v8@0:4";
    method_encodings[scene_alert] = "v12@0:4@8";
    method_encodings[scene_process] = method_encodings[scene_clear] = "v8@0:4";
    method_encodings[scene_write] = "v16@0:4@8i12";
    method_encodings[scene_append] = "v12@0:4@8";
    method_encodings[scene_bool] = "i8@0:4";
    method_encodings[scene_replace] = "v16@0:4I8@12";
    method_encodings[scene_evaluate_block] = "v12@0:4@8";
    method_encodings[scene_remove] = "v16@0:4{_NSRange=II}8";
    method_imps[9] = as_imp(&release);
}
} // namespace scene

const char* utf8_string(sfh::ObjcId object, sfh::Selector) {
    constexpr const char* en_lines[]{"First", "Second", "Third", "Fourth", "Fifth", "Sequence", "", "Continue"};
    constexpr const char* zh_lines[]{"第一段", "第二段", "第三段", "第四段", "第五段", "序列", "", "继续"};
    constexpr const char* paths[]{"north", "east", "south", "west", "up"};
    const auto key = scene::key(object);
    if (key >= scene::saved_base && key < scene::saved_base + scene::saved_strings.size())
        return scene::saved_strings[key - scene::saved_base].c_str();
    if (key >= 690 && key < 690 + scene::chunk_count) return scene::chunks[key - 690].start_entry ? "start" : "story";
    if (key >= scene::note_base && key < scene::note_base + std::size(scene::notes))
        return scene::notes[key - scene::note_base];
    if (key >= 840 && key < 845) return paths[key - 840];
    if (object == scene::trailing_text) return " + tail";
    if (object == scene::map_en) return "Tower";
    if (object == scene::map_zh) return "塔楼";
    if (object == scene::ancient_en) return "Old Tower";
    if (object == scene::ancient_zh) return "旧塔";
    if (key == 789) return "IllustrationContent";
    if (key >= 770 && key < 778) return en_lines[key - 770];
    if (key >= 780 && key < 788) return zh_lines[key - 780];
    if (object == scene::next_path) return "next";
    if (object == scene::path) return "crossing";
    if (object == scene::en) return "Cross";
    if (object == scene::zh) return "渡河";
    if (object == file_object()) return file_utf8;
    if (object == resource_object()) return resource_utf8;
    if (object == name_object()) return name_utf8;
    if (object == pointer_at<sfh::ObjcId>(filename_value)) return "Sorcery1.inkcontent";
    return nullptr;
}

sfh::ResourceBytes load_locale(const void*, std::string_view resource,
                               std::string_view type, sfh::LocaleMode,
                               std::string_view container) noexcept {
    ++locale_load_calls;
    loaded_resource = resource;
    loaded_type = type;
    loaded_container = container;
    auto bytes = std::make_shared<std::vector<std::byte>>();
    bytes->push_back(std::byte{'z'});
    bytes->push_back(std::byte{'h'});
    return {std::move(bytes)};
}

sfh::ObjcClass fake_get_class(const char* name) {
    if (scene::active) {
        if (std::string_view{name} == "INKMarkupParser") return pointer_at<sfh::ObjcClass>(510);
        for (std::size_t i = 0; i < std::size(scene::classes); ++i)
            if (std::string_view{name} == scene::classes[i]) return pointer_at<sfh::ObjcClass>(scene::class_base + i);
    }
    if (std::string_view{name} == "PAK") return pak_class();
    if (std::string_view{name} == "PAK_Search") return search_class();
    if (std::string_view{name} == "PAK_Item") return item_class();
    if (std::string_view{name} == "NSString") return string_class();
    if (std::string_view{name} == "NSData") return data_class();
    if (knots_present && std::string_view{name} == "INKKnot") return pointer_at<sfh::ObjcClass>(knot_class_value);
    if (knots_present && std::string_view{name} == "NSJSONSerialization") return pointer_at<sfh::ObjcClass>(json_class_value);
    return nullptr;
}

sfh::Selector fake_selector(const char* name) {
    if (scene::active) {
        for (std::size_t i = 0; i < std::size(scene::selectors); ++i)
            if (std::string_view{name} == scene::selectors[i]) return pointer_at<sfh::Selector>(scene::selector_base + i);
    }
    if (std::string_view{name} == "pakWithMemoryMappedFile:") return factory_selector();
    if (std::string_view{name} == "item:") return item_selector();
    if (std::string_view{name} == "dealloc") return dealloc_selector();
    if (std::string_view{name} == "UTF8String") return utf8_selector();
    if (std::string_view{name} == "data") return data_selector();
    if (std::string_view{name} == "dataWithBytes:length:") return data_with_bytes_selector();
    if (std::string_view{name} == "dataWithBytesNoCopy:length:freeWhenDone:") return no_copy_selector();
    if (std::string_view{name} == "retain") return retain_selector();
    if (std::string_view{name} == "release") return release_selector();
    constexpr const char* knot_selectors[]{"commonInitWithDictionary:", "stitchNamed:",
        "buildingBlockWithName:", "", "JSONObjectWithData:options:error:", "alloc", "removeAllObjects", "stringWithUTF8String:"};
    for (std::size_t index = 0; index < std::size(knot_selectors); ++index) {
        if (std::string_view{name} == knot_selectors[index]) return pointer_at<sfh::Selector>(60 + index);
    }
    return nullptr;
}

sfh::ObjcClass fake_object_get_class(sfh::ObjcId object) {
    if (scene::active) {
        if (object == pointer_at<sfh::ObjcId>(scene::class_base + 11)) return pointer_at<sfh::ObjcClass>(315);
        if (object == scene::simple_view || object == scene::simple_shadow) return pointer_at<sfh::ObjcClass>(311);
        if (object == pointer_at<sfh::ObjcId>(scene::class_base + 7)) return pointer_at<sfh::ObjcClass>(308);
        if (scene::on_scene(object)) {
            if (std::find(scene::destroyed.begin(), scene::destroyed.end(), object) != scene::destroyed.end())
                ++scene::dead_messages;
            const auto key = scene::key(object);
            if (key >= scene::display_base && key < scene::second_display_base) return pointer_at<sfh::ObjcClass>(310);
            return pointer_at<sfh::ObjcClass>(309);
        }
    }
    if (object == reinterpret_cast<sfh::ObjcId>(pak_class())) return pak_meta();
    if (object == reinterpret_cast<sfh::ObjcId>(search_class())) return search_meta();
    if (object == reinterpret_cast<sfh::ObjcId>(data_class())) return data_meta();
    if (object == external_data_object() || object == mapped_data_object() || object == original_data_object() ||
        object == pointer_at<sfh::ObjcId>(en_ink_value) ||
        (knots_present && reinterpret_cast<std::uintptr_t>(object) >= 200 &&
         reinterpret_cast<std::uintptr_t>(object) <= 212)) return data_class();
    if (object == pointer_at<sfh::ObjcId>(filename_value)) return string_class();
    if (object == reinterpret_cast<sfh::ObjcId>(&live_knot) || object == reinterpret_cast<sfh::ObjcId>(&temporary_knot))
        return pointer_at<sfh::ObjcClass>(knot_class_value);
    if (object == pointer_at<sfh::ObjcId>(knot_class_value)) return pointer_at<sfh::ObjcClass>(knot_meta_value);
    if (object == pointer_at<sfh::ObjcId>(json_class_value)) return pointer_at<sfh::ObjcClass>(json_meta_value);
    if (object == reinterpret_cast<sfh::ObjcId>(string_class())) return pointer_at<sfh::ObjcClass>(string_meta_value);
    if (object == item_object() || object == unknown_item_object()) return item_class();
    if (object == file_object() || object == resource_object() || object == name_object()) {
        return string_class();
    }
    if (object == pak_object() || object == unknown_pak_object()) return pak_class();
    return nullptr;
}

sfh::ObjcMethod fake_get_instance_method(sfh::ObjcClass cls, sfh::Selector selector) {
    if (scene::active) {
        if (cls == data_class() && selector == fake_selector("bytes")) return method_at(scene_bytes);
        if (cls == data_class() && selector == fake_selector("length")) return method_at(scene_length);
        const auto type = reinterpret_cast<uintptr_t>(cls) - scene::class_base;
        const auto key = reinterpret_cast<uintptr_t>(selector) - scene::selector_base;
        if (type < 4 && selector == dealloc_selector()) return method_at(scene_dealloc + type);
        if (type < 7 && key == (std::min)(type, uintptr_t{4})) return method_at(scene_start + type);
        if (type == 8 && selector == fake_selector("alloc")) return method_at(scene_allocate);
        if (type == 2 && key == 35) return method_at(scene_remove);
        if (type == 1 && key == 41) return method_at(scene_show_array);
        if (type == 1 && key == 42) return method_at(scene_show_titles);
        if (type == 0 && key == 43) return method_at(scene_story_init);
        if (type == 0 && key == 44) return method_at(scene_story_json);
        if (type == 7 && key == 45) return method_at(scene_saved_chunk);
        if (type == 7 && key == 14) return method_at(scene_process);
        if (type == 7 && key == 29) return method_at(scene_append);
        if (type == 7 && key == 69) return method_at(scene_clear);
        if (type == 7 && key == 70) return method_at(scene_write);
        if (type == 7 && key == 72) return method_at(scene_evaluate_block);
        if (type == 9 && key == 46) return method_at(scene_choice_index);
        if (type == 9 && key == 47) return method_at(scene_choice_event);
        if (type == 2 && key == 48) return method_at(scene_append_string);
        if (type == 13 && key == 59) return method_at(scene_map_name);
        if (type == 13 && key == 60) return method_at(scene_map_alternative);
        if (type == 11 && key == 66) return method_at(scene_simple_init);
        if (type == 11 && selector == dealloc_selector()) return method_at(scene_simple_dealloc);
        if (type == 15 && selector == fake_selector("alloc")) return method_at(scene_simple_alloc);
        if (type == 14 && key == 3) return method_at(scene_alert);
        if (type == 9 || type == 10 || type == 11) {
            if (selector == retain_selector()) return method_at(8);
            if (selector == release_selector()) return method_at(9);
            if (selector == utf8_selector()) return method_at(4);
            if (key == 3) return method_at(scene_title);
            if (key >= 5 && key <= 13) return method_at(scene_get);
            if (key >= 14 && key <= 21) return method_at(scene_process + key - 14);
            if (key >= 22 && key <= 24) return method_at(scene_get);
            if (key == 25) return method_at(scene_markup);
            if (key == 26) return method_at(scene_label);
            if (key >= 27 && key <= 29) return method_at(scene_number_of_chunks + key - 27);
            if (type == 10 && key == 30) return method_at(scene_chunk_text);
            if (key >= 31 && key <= 34) return method_at(scene_invalidate);
            if (key >= 36 && key <= 40) return method_at(scene_get);
            if (key == 49) return method_at(scene_is_kind);
            if (key == 50) return method_at(scene_option_at);
            if (key >= 51 && key <= 53) return method_at(scene_get);
            if (key == 54) return method_at(scene_button_at);
            if (key == 55 || key == 58) return method_at(scene_get);
            if (key == 56 || key == 57) return method_at(scene_invalidate);
            if (key == 61) return method_at(scene_member);
            if (key >= 62 && key <= 64) return method_at(scene_get);
            if (key == 65) return method_at(scene_label);
            if (key == 67) return method_at(scene_get);
            if (key == 68) return method_at(scene_bool);
            if (key == 71) return method_at(scene_replace);
        }
    }
    if (cls == pak_meta() && selector == factory_selector()) return method_at(1);
    if (cls == search_meta() && selector == item_selector()) return method_at(2);
    if (cls == pak_class() && selector == dealloc_selector()) return method_at(3);
    if (cls == string_class() && selector == utf8_selector()) return method_at(4);
    if (cls == item_class() && selector == data_selector()) return method_at(5);
    if (cls == data_meta() && selector == data_with_bytes_selector()) return method_at(6);
    if (cls == data_meta() && selector == no_copy_selector()) return method_at(7);
    if (cls == data_class() && selector == retain_selector()) return method_at(8);
    if (cls == data_class() && selector == release_selector()) return method_at(9);
    if (knots_present) {
        if (cls == pointer_at<sfh::ObjcClass>(knot_class_value)) {
            if (selector == dealloc_selector()) return method_at(knot_dealloc);
            if (selector == release_selector()) return method_at(9);
            for (std::size_t index = knot_init; index <= knot_block; ++index) {
                if (selector == pointer_at<sfh::Selector>(60 + index - knot_init)) return method_at(index);
            }
        }
        if (cls == pointer_at<sfh::ObjcClass>(json_meta_value) && selector == fake_selector("JSONObjectWithData:options:error:"))
            return method_at(parse_json);
        if (cls == pointer_at<sfh::ObjcClass>(knot_meta_value) && selector == fake_selector("alloc")) return method_at(alloc_knot);
        if (cls == data_class() && selector == fake_selector("removeAllObjects")) return method_at(clear_stitches);
        if (cls == pointer_at<sfh::ObjcClass>(string_meta_value) && selector == fake_selector("stringWithUTF8String:"))
            return method_at(string_with_utf8);
    }
    return nullptr;
}

const char* fake_get_encoding(sfh::ObjcMethod method) {
    const auto index = method_index(method);
    return index < method_encodings.size() ? method_encodings[index] : nullptr;
}

sfh::Imp fake_get_implementation(sfh::ObjcMethod method) {
    const auto index = method_index(method);
    return index < method_imps.size() ? method_imps[index] : nullptr;
}

sfh::Imp fake_set_implementation(sfh::ObjcMethod method, sfh::Imp replacement) {
    ++setter_calls;
    const auto index = method_index(method);
    if (index >= method_imps.size()) return nullptr;
    if (failed_setter_calls != 0 && (!failed_setter_method || method == failed_setter_method)) {
        --failed_setter_calls;
        return nullptr;
    }
    const auto displaced = method_imps[index];
    method_imps[index] = replacement;
    if (activate_factory_during_setter && method == method_at(1)) {
        factory_activation_result = std::bit_cast<ObjectFn>(replacement)(
            reinterpret_cast<sfh::ObjcId>(pak_class()), factory_selector(), file_object());
    }
    if (activate_data_during_setter && method == method_at(5)) {
        data_activation_result = std::bit_cast<NoArgObjectFn>(replacement)(
            item_object(), data_selector());
    }
    return displaced;
}

sfh::ObjcIvar fake_get_ivar(sfh::ObjcClass cls, const char* name) {
    if (scene::active) {
        const auto field = std::string_view{name};
        if (cls == pointer_at<sfh::ObjcClass>(311) && field == "_contentLabel") return pointer_at<sfh::ObjcIvar>(91);
        if (cls == pointer_at<sfh::ObjcClass>(311) && field == "_options") return pointer_at<sfh::ObjcIvar>(92);
        if (cls == pointer_at<sfh::ObjcClass>(312) && field == "_linkPath") return pointer_at<sfh::ObjcIvar>(93);
        if (cls == pointer_at<sfh::ObjcClass>(312) && field == "_label") return pointer_at<sfh::ObjcIvar>(94);
    }
    if (scene::active && cls == pointer_at<sfh::ObjcClass>(scene::class_base + 7) &&
        std::string_view{name} == "_entryStitchFullName") return pointer_at<sfh::ObjcIvar>(90);
    if (cls == pointer_at<sfh::ObjcClass>(knot_class_value)) {
        constexpr const char* names[]{"_buildingBlocks", "_indexedContent", "_indexedStitchRanges",
                                      "_indexedContentFilename", "_stitches"};
        for (std::size_t index = 0; index < std::size(names); ++index) {
            if (std::string_view{name} == names[index]) return pointer_at<sfh::ObjcIvar>(knot_ivar_base_value + index);
        }
    }
    if (cls != item_class()) return nullptr;
    if (std::string_view{name} == "_parent") return parent_ivar();
    if (std::string_view{name} == "_name") return name_ivar();
    return nullptr;
}

std::ptrdiff_t fake_ivar_offset(sfh::ObjcIvar ivar) {
    if (ivar == parent_ivar()) return parent_layout_valid ? 8 : 24;
    if (ivar == name_ivar()) return name_layout_valid ? 12 : 24;
    const auto slot = reinterpret_cast<std::uintptr_t>(ivar);
    if (slot >= knot_ivar_base_value && slot < knot_ivar_base_value + 5)
        return static_cast<std::ptrdiff_t>((slot - knot_ivar_base_value) * sizeof(sfh::ObjcId));
    return 24;
}

std::size_t fake_instance_size(sfh::ObjcClass cls) {
    if (cls == pointer_at<sfh::ObjcClass>(knot_class_value)) return sizeof(FakeKnot);
    return cls == item_class() ? 20 : 24;
}

const char* fake_ivar_encoding(sfh::ObjcIvar) { return "@"; }
sfh::ObjcClass fake_superclass(sfh::ObjcClass) { return nullptr; }

sfh::ObjcId fake_object_get_ivar(sfh::ObjcId object, sfh::ObjcIvar ivar) {
    if (scene::extended) {
        if (ivar == pointer_at<sfh::ObjcIvar>(91)) return object == scene::simple_view ? scene::simple_rich : scene::simple_shadow_rich;
        if (ivar == pointer_at<sfh::ObjcIvar>(92)) return object == scene::simple_view ? scene::simple_button : scene::simple_shadow_button;
        if (ivar == pointer_at<sfh::ObjcIvar>(93)) return scene::path;
        if (ivar == pointer_at<sfh::ObjcIvar>(94)) return object == scene::simple_button ? scene::simple_title : scene::simple_shadow_title;
    }
    if (scene::multi && ivar == pointer_at<sfh::ObjcIvar>(90)) {
        for (const auto& chunk : scene::chunks) {
            if (chunk.object == object && (!scene::fallback_entry || object != scene::chunks[1].object))
                return chunk.entry;
        }
    }
    if (object == reinterpret_cast<sfh::ObjcId>(&live_knot) || object == reinterpret_cast<sfh::ObjcId>(&temporary_knot)) {
        const auto& knot = *reinterpret_cast<FakeKnot*>(object);
        if (ivar == pointer_at<sfh::ObjcIvar>(knot_ivar_base_value + 3)) return knot.filename;
        if (ivar == pointer_at<sfh::ObjcIvar>(knot_ivar_base_value + 4)) return knot.stitches;
    }
    if (ivar == parent_ivar()) {
        if (object == item_object()) return pak_object();
        if (object == unknown_item_object()) return unknown_pak_object();
    }
    if (ivar == name_ivar() && (object == item_object() || object == unknown_item_object())) {
        return name_object();
    }
    return nullptr;
}

sfh::Imp fake_lookup(sfh::ObjcId receiver, sfh::Selector selector) {
    return fake_get_implementation(fake_get_instance_method(fake_object_get_class(receiver), selector));
}

sfh::RuntimeApi fake_api() {
    sfh::RuntimeApi api{};
    api.objc_getClass = &fake_get_class;
    api.sel_registerName = &fake_selector;
    api.class_getInstanceMethod = &fake_get_instance_method;
    api.class_getSuperclass = &fake_superclass;
    api.method_getImplementation = &fake_get_implementation;
    api.method_getTypeEncoding = &fake_get_encoding;
    api.method_setImplementation = &fake_set_implementation;
    api.object_getClass = &fake_object_get_class;
    api.class_getInstanceVariable = &fake_get_ivar;
    api.ivar_getOffset = &fake_ivar_offset;
    api.ivar_getTypeEncoding = &fake_ivar_encoding;
    api.object_getIvar = &fake_object_get_ivar;
    api.class_getInstanceSize = &fake_instance_size;
    api.objc_msg_lookup = &fake_lookup;
    return api;
}

void reset_fake() {
    scene::active = scene::extended = false;
    method_imps = {nullptr, as_imp(&original_factory), as_imp(&original_item),
                   as_imp(&original_dealloc), as_imp(&utf8_string),
                   as_imp(&original_data), as_imp(&data_with_bytes),
                   as_imp(&data_with_no_copy), as_imp(&retain_data), as_imp(&release_data),
                   as_imp(&init_knot), as_imp(&read_knot), as_imp(&read_knot), as_imp(&original_dealloc),
                   as_imp(&parse_knot_json), as_imp(&allocate_knot), as_imp(&clear_knot_stitches), as_imp(&make_story_name)};
    method_encodings = {nullptr, "@12@0:4@8", "@12@0:4@8", "v8@0:4", "r*8@0:4",
                        "@8@0:4", "@16@0:4r^v8I12", "@20@0:4^v8I12i16",
                        "@8@0:4", "Vv8@0:4", "v12@0:4@8", "@12@0:4@8", "@12@0:4@8", "v8@0:4",
                        "@20@0:4@8I12^@16", "@8@0:4", "v8@0:4", "@12@0:4r*8"};
    live_knot = temporary_knot = {};
    knots_present = fail_json = false;
    original_item_name = nullptr;
    json_calls = clear_calls = 0;
    factory_calls = item_calls = dealloc_calls = data_calls = locale_load_calls = setter_calls = 0;
    failed_setter_calls = 0;
    failed_setter_method = nullptr;
    copied_data_calls = no_copy_calls = retains = releases = 0;
    copied_data.clear();
    mapped_data = {};
    parent_layout_valid = true;
    name_layout_valid = true;
    activate_factory_during_setter = false;
    activate_data_during_setter = false;
    factory_activation_result = nullptr;
    data_activation_result = nullptr;
    file_utf8 = "C:\\SteamLibrary\\steamapps\\common\\Sorcery!\\COMMON.OBB";
    resource_utf8 = "FightScenes/ogre.json";
    name_utf8 = "Sorcery1.json";
    factory_result = pak_object();
    data_result = original_data_object();
    loaded_resource.clear();
    loaded_type.clear();
    loaded_container.clear();
}

class TempLog {
public:
    TempLog() {
        std::array<wchar_t, MAX_PATH> path{};
        SFH_REQUIRE(GetTempPathW(static_cast<DWORD>(path.size()), path.data()) != 0);
        SFH_REQUIRE(GetTempFileNameW(path.data(), L"sfh", 0, path.data()) != 0);
        path_ = path.data();
    }

    ~TempLog() {
        std::error_code error;
        std::filesystem::remove(path_, error);
    }

    const std::filesystem::path& path() const noexcept { return path_; }

private:
    std::filesystem::path path_;
};

class TempPakDirectory {
public:
    TempPakDirectory() {
        SFH_REQUIRE(std::filesystem::remove(root_.path()));
        SFH_REQUIRE(std::filesystem::create_directories(localization));
    }

    ~TempPakDirectory() {
        std::error_code error;
        std::filesystem::remove_all(root_.path(), error);
    }

    const std::filesystem::path& root() const noexcept { return root_.path(); }

private:
    TempLog root_;

public:
    const std::filesystem::path localization = root_.path() / "localization";
};

std::string read_file(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary);
    return {std::istreambuf_iterator<char>{input}, std::istreambuf_iterator<char>{}};
}

struct PakFixtureEntry {
    std::string_view key;
    std::string_view stored;
    std::uint32_t size;
    std::uint32_t codec{};
};

void write_pak(const std::filesystem::path& path, std::initializer_list<PakFixtureEntry> entries) {
    std::string package = "SFHPAK01";
    package.resize(16 + 24 * entries.size());
    const auto write_u32 = [&](std::size_t offset, std::uint32_t value) {
        std::memcpy(package.data() + offset, &value, sizeof(value));
    };
    write_u32(8, static_cast<std::uint32_t>(entries.size()));
    std::size_t row = 16;
    for (const auto& entry : entries) {
        write_u32(row, static_cast<std::uint32_t>(package.size()));
        write_u32(row + 4, static_cast<std::uint32_t>(entry.key.size()));
        package.append(entry.key);
        row += 24;
    }
    package.resize((package.size() + 15) & ~std::size_t{15});
    write_u32(12, static_cast<std::uint32_t>(package.size()));
    row = 16;
    for (const auto& entry : entries) {
        package.resize((package.size() + 15) & ~std::size_t{15});
        write_u32(row + 8, static_cast<std::uint32_t>(package.size()));
        write_u32(row + 12, static_cast<std::uint32_t>(entry.stored.size()));
        write_u32(row + 16, entry.size);
        write_u32(row + 20, entry.codec);
        package.append(entry.stored);
        row += 24;
    }
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    SFH_REQUIRE(static_cast<bool>(output.write(package.data(), package.size())));
}

sfh::ObjcId invoke_factory() {
    return std::bit_cast<ObjectFn>(method_imps[1])(
        reinterpret_cast<sfh::ObjcId>(pak_class()), factory_selector(), file_object());
}

sfh::ObjcId invoke_item(sfh::ObjcId resource = resource_object()) {
    return std::bit_cast<ObjectFn>(method_imps[2])(
        reinterpret_cast<sfh::ObjcId>(search_class()), item_selector(), resource);
}

void invoke_dealloc() {
    std::bit_cast<DeallocFn>(method_imps[3])(pak_object(), dealloc_selector());
}

sfh::ObjcId invoke_data(sfh::ObjcId item = item_object()) {
    return std::bit_cast<NoArgObjectFn>(method_imps[5])(item, data_selector());
}

bool enter_isolated_case(const wchar_t* case_name, const wchar_t* filter) {
    std::array<wchar_t, 128> selected{};
    const auto selected_length = GetEnvironmentVariableW(
        L"SFH_PAK_ROUTE_CASE", selected.data(), static_cast<DWORD>(selected.size()));
    if (selected_length != 0) {
        SFH_REQUIRE(selected_length < selected.size());
        return std::wstring_view{selected.data(), selected_length} == case_name;
    }

    std::array<wchar_t, MAX_PATH> executable{};
    const auto executable_length = GetModuleFileNameW(
        nullptr, executable.data(), static_cast<DWORD>(executable.size()));
    SFH_REQUIRE(executable_length != 0 && executable_length < executable.size());
    std::wstring command = L"\"" + std::wstring(executable.data(), executable_length) +
        L"\" --filter " + filter;
    SFH_REQUIRE(SetEnvironmentVariableW(L"SFH_PAK_ROUTE_CASE", case_name) != 0);
    STARTUPINFOW startup{sizeof(startup)};
    PROCESS_INFORMATION process{};
    const auto created = CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE,
                                        CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process);
    SetEnvironmentVariableW(L"SFH_PAK_ROUTE_CASE", nullptr);
    SFH_REQUIRE(created != 0);
    const auto wait_result = WaitForSingleObject(process.hProcess, 2000);
    if (wait_result != WAIT_OBJECT_0) {
        TerminateProcess(process.hProcess, 1);
        WaitForSingleObject(process.hProcess, INFINITE);
    }
    SFH_REQUIRE(wait_result == WAIT_OBJECT_0);
    DWORD exit_code = 1;
    SFH_REQUIRE(GetExitCodeProcess(process.hProcess, &exit_code) != 0);
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    SFH_REQUIRE(exit_code == 0);
    return false;
}

}

SFH_TEST(pak_route_observer_rejects_invalid_contract_before_mutation) {
    for (const auto invalid_index : {1u, 3u}) {
        reset_fake();
        if (invalid_index == 3) parent_layout_valid = false;
        else method_encodings[invalid_index] = "invalid";
        const auto api = fake_api();
        sfh::RuntimeBridge bridge(api);
        sfh::HookGate gate;
        sfh::PakRouteObserver observer(api);
        SFH_REQUIRE(!observer.prepare(bridge, gate));
        SFH_REQUIRE(setter_calls == 0);
    }
}

SFH_TEST(pak_route_classifies_item_names_including_credits) {
    const auto story = sfh::normalize_locale_resource_request("Sorcery1.inkcontent");
    SFH_REQUIRE(story && story->resource == "Sorcery1" && story->type == "inkcontent");
    const auto credits = sfh::normalize_locale_resource_request("credits.html");
    SFH_REQUIRE(credits && credits->resource == "credits" && credits->type == "html");
    const auto fight = sfh::normalize_locale_resource_request("FightScenes/ogre.json");
    SFH_REQUIRE(fight && fight->resource == "FightScenes/ogre" && fight->type == "json");
    SFH_REQUIRE(!sfh::normalize_locale_resource_request("zh_Baskerville.ktx"));
    SFH_REQUIRE(!sfh::normalize_locale_resource_request(".json"));
}

SFH_TEST(pak_route_observer_releases_global_state_after_rollback) {
    if (!enter_isolated_case(
            L"retry", L"pak_route_observer_releases_global_state_after_rollback")) {
        return;
    }
    reset_fake();
    const auto api = fake_api();
    sfh::RuntimeBridge bridge(api);
    sfh::HookGate gate;
    sfh::PakRouteObserver first(api);
    SFH_REQUIRE(first.prepare(bridge, gate));
    sfh::HookTransaction first_transaction(api);
    SFH_REQUIRE(first.stage(first_transaction));
    first_transaction.commit();
    gate.disable();
    SFH_REQUIRE(first_transaction.rollback());
    SFH_REQUIRE(gate.wait_idle(1000));
    first.retire_after_rollback();

    sfh::PakRouteObserver second(api);
    SFH_REQUIRE(second.prepare(bridge, gate));
    sfh::HookTransaction second_transaction(api);
    SFH_REQUIRE(second.stage(second_transaction));
    second_transaction.commit();
    SFH_REQUIRE(second_transaction.rollback());
    SFH_REQUIRE(gate.wait_idle(1000));
    second.retire_after_rollback();
}

SFH_TEST(pak_route_observer_retries_a_failed_rollback_before_retirement) {
    if (!enter_isolated_case(
            L"rollback_retry", L"pak_route_observer_retries_a_failed_rollback_before_retirement")) {
        return;
    }
    reset_fake();
    const auto api = fake_api();
    sfh::RuntimeBridge bridge(api);
    sfh::HookGate gate;
    sfh::PakRouteObserver observer(api);
    SFH_REQUIRE(observer.prepare(bridge, gate));
    sfh::HookTransaction transaction(api);
    SFH_REQUIRE(observer.stage(transaction));
    transaction.commit();

    gate.disable();
    failed_setter_calls = 1;
    SFH_REQUIRE(!transaction.rollback());
    SFH_REQUIRE(method_imps[1] != as_imp(&original_factory) ||
                method_imps[2] != as_imp(&original_item) ||
                method_imps[3] != as_imp(&original_dealloc));
    SFH_REQUIRE(transaction.rollback());
    SFH_REQUIRE(gate.wait_idle(1000));
    observer.retire_after_rollback();
    SFH_REQUIRE(method_imps[1] == as_imp(&original_factory));
    SFH_REQUIRE(method_imps[2] == as_imp(&original_item));
}

SFH_TEST(pak_route_observer_stage_failure_preserves_prior_transaction_hooks) {
    reset_fake();
    const auto api = fake_api();
    sfh::RuntimeBridge bridge(api);
    sfh::HookGate gate;
    sfh::OriginalImpSlot earlier_original;
    sfh::HookTransaction transaction(api);
    SFH_REQUIRE(transaction.stage(method_at(8), "@8@0:4", as_imp(&original_data), earlier_original));
    const auto checkpoint = transaction.checkpoint();

    sfh::LocaleState locale({});
    sfh::PakRouteObserver observer(api, {nullptr, &load_locale}, &locale);
    SFH_REQUIRE(observer.prepare(bridge, gate));
    failed_setter_method = method_at(5);
    failed_setter_calls = 1;
    SFH_REQUIRE(!observer.stage(transaction));
    SFH_REQUIRE(transaction.checkpoint() == checkpoint);
    SFH_REQUIRE(method_imps[8] == as_imp(&original_data));
    SFH_REQUIRE(method_imps[1] == as_imp(&original_factory));
    SFH_REQUIRE(method_imps[5] == as_imp(&original_data));

    SFH_REQUIRE(transaction.rollback());
    SFH_REQUIRE(gate.wait_idle(1000));
    observer.retire_after_rollback();
    SFH_REQUIRE(method_imps[8] == as_imp(&retain_data));
}

SFH_TEST(pak_route_observer_delegates_factory_callback_activated_during_staging) {
    if (!enter_isolated_case(
            L"first_callback", L"pak_route_observer_delegates_factory_callback_activated_during_staging")) {
        return;
    }
    reset_fake();
    const auto api = fake_api();
    sfh::RuntimeBridge bridge(api);
    sfh::HookGate gate;
    sfh::PakRouteObserver observer(api);
    SFH_REQUIRE(observer.prepare(bridge, gate));
    activate_factory_during_setter = true;
    sfh::HookTransaction transaction(api);
    SFH_REQUIRE(observer.stage(transaction));
    transaction.commit();
    SFH_REQUIRE(factory_activation_result == pak_object());
    SFH_REQUIRE(factory_calls == 1);
    gate.disable();
    SFH_REQUIRE(transaction.rollback());
    SFH_REQUIRE(gate.wait_idle(1000));
    observer.retire_after_rollback();
}

SFH_TEST(pak_route_observer_logs_allowed_factory_lookup_mapping_and_dealloc_miss) {
    reset_fake();
    TempLog log_file;
    sfh::Logger logger;
    logger.set_min_level(sfh::LogSeverity::info);
    SFH_REQUIRE(logger.open(log_file.path().c_str()));
    const auto api = fake_api();
    sfh::RuntimeBridge bridge(api);
    sfh::HookGate gate;
    sfh::PakRouteObserver observer(api, &logger);
    SFH_REQUIRE(observer.prepare(bridge, gate));
    sfh::HookTransaction transaction(api);
    SFH_REQUIRE(observer.stage(transaction));
    transaction.commit();

    SFH_REQUIRE(invoke_factory() == pak_object());
    SFH_REQUIRE(invoke_item() == item_object());
    SFH_REQUIRE(factory_calls == 1);
    SFH_REQUIRE(item_calls == 1);

    file_utf8 = "C:\\SteamLibrary\\steamapps\\common\\Sorcery!\\unrelated.obb";
    SFH_REQUIRE(invoke_factory() == pak_object());
    SFH_REQUIRE(invoke_item() == item_object());
    SFH_REQUIRE(item_calls == 2);

    file_utf8 = "C:\\SteamLibrary\\steamapps\\common\\Sorcery!\\common.obb";
    SFH_REQUIRE(invoke_factory() == pak_object());
    invoke_dealloc();
    SFH_REQUIRE(dealloc_calls == 1);
    SFH_REQUIRE(invoke_item() == item_object());
    SFH_REQUIRE(item_calls == 3);

    for (uintptr_t index = 0; index < 9; ++index) {
        factory_result = pointer_at<sfh::ObjcId>(1000 + index);
        SFH_REQUIRE(invoke_factory() == factory_result);
    }

    gate.disable();
    SFH_REQUIRE(transaction.rollback());
    SFH_REQUIRE(gate.wait_idle(1000));
    observer.retire_after_rollback();
    logger.close();
    const auto log = read_file(log_file.path());
    SFH_REQUIRE(log.find("pak route factory") != std::string::npos);
    SFH_REQUIRE(log.find("container=common.obb") != std::string::npos);
    SFH_REQUIRE(log.find("pak route lookup") != std::string::npos);
    SFH_REQUIRE(log.find("pak route mapping") != std::string::npos);
    SFH_REQUIRE(log.find("pak route miss") != std::string::npos);
    SFH_REQUIRE(log.find("capacity") != std::string::npos);
    SFH_REQUIRE(method_imps[1] == as_imp(&original_factory));
    SFH_REQUIRE(method_imps[2] == as_imp(&original_item));
    SFH_REQUIRE(method_imps[3] == as_imp(&original_dealloc));
}

SFH_TEST(pak_route_observer_omits_dealloc_hook_when_abi_is_not_exact) {
    if (!enter_isolated_case(
            L"dealloc_optional", L"pak_route_observer_omits_dealloc_hook_when_abi_is_not_exact")) {
        return;
    }
    reset_fake();
    method_encodings[3] = "invalid";
    const auto api = fake_api();
    sfh::RuntimeBridge bridge(api);
    sfh::HookGate gate;
    sfh::PakRouteObserver observer(api);
    SFH_REQUIRE(observer.prepare(bridge, gate));
    sfh::HookTransaction transaction(api);
    SFH_REQUIRE(observer.stage(transaction));
    transaction.commit();
    SFH_REQUIRE(setter_calls == 1);
    gate.disable();
    SFH_REQUIRE(transaction.rollback());
    SFH_REQUIRE(gate.wait_idle(1000));
    observer.retire_after_rollback();
}

SFH_TEST(pak_route_observer_overrides_direct_pak_item_locale_data) {
    reset_fake();
    TempLog log_file;
    sfh::Logger logger;
    logger.set_min_level(sfh::LogSeverity::info);
    SFH_REQUIRE(logger.open(log_file.path().c_str()));
    const auto api = fake_api();
    sfh::RuntimeBridge bridge(api);
    sfh::HookGate gate;
    sfh::LocaleState locale({});
    const sfh::PakLocaleLoader loader{nullptr, &load_locale};
    sfh::PakRouteObserver observer(api, loader, &locale, &logger);
    SFH_REQUIRE(observer.prepare(bridge, gate));
    sfh::HookTransaction transaction(api);
    SFH_REQUIRE(observer.stage(transaction));
    transaction.commit();
    gate.enable();

    SFH_REQUIRE(invoke_factory() == pak_object());
    SFH_REQUIRE(invoke_data() == external_data_object());
    SFH_REQUIRE(data_calls == 0);
    SFH_REQUIRE(locale_load_calls == 1);
    SFH_REQUIRE(loaded_resource == "Sorcery1");
    SFH_REQUIRE(loaded_type == "json");
    SFH_REQUIRE(loaded_container == "common");

    gate.disable();
    SFH_REQUIRE(transaction.rollback());
    SFH_REQUIRE(gate.wait_idle(1000));
    observer.retire_after_rollback();
    logger.close();
    const auto log = read_file(log_file.path());
    SFH_REQUIRE(log.find("pak item locale override") != std::string::npos);
    SFH_REQUIRE(log.find("name=Sorcery1.json") != std::string::npos);
    SFH_REQUIRE(log.find("container=common") != std::string::npos);
}

SFH_TEST(pak_route_observer_falls_back_for_unknown_container_and_nonlocale_item) {
    reset_fake();
    const auto api = fake_api();
    sfh::RuntimeBridge bridge(api);
    sfh::HookGate gate;
    sfh::LocaleState locale({});
    const sfh::PakLocaleLoader loader{nullptr, &load_locale};
    sfh::PakRouteObserver observer(api, loader, &locale);
    SFH_REQUIRE(observer.prepare(bridge, gate));
    sfh::HookTransaction transaction(api);
    SFH_REQUIRE(observer.stage(transaction));
    transaction.commit();
    gate.enable();

    SFH_REQUIRE(invoke_data(unknown_item_object()) == original_data_object());
    SFH_REQUIRE(data_calls == 1);
    SFH_REQUIRE(locale_load_calls == 0);

    SFH_REQUIRE(invoke_factory() == pak_object());
    name_utf8 = "Textures/page.ktx";
    SFH_REQUIRE(invoke_data() == original_data_object());
    SFH_REQUIRE(data_calls == 2);
    SFH_REQUIRE(locale_load_calls == 0);

    gate.disable();
    SFH_REQUIRE(transaction.rollback());
    SFH_REQUIRE(gate.wait_idle(1000));
    observer.retire_after_rollback();
}

SFH_TEST(pak_route_observer_direct_data_hook_delegates_during_staging_and_rolls_back) {
    if (!enter_isolated_case(
            L"item_data_first_callback",
            L"pak_route_observer_direct_data_hook_delegates_during_staging_and_rolls_back")) {
        return;
    }
    reset_fake();
    const auto api = fake_api();
    sfh::RuntimeBridge bridge(api);
    sfh::HookGate gate;
    sfh::LocaleState locale({});
    const sfh::PakLocaleLoader loader{nullptr, &load_locale};
    sfh::PakRouteObserver observer(api, loader, &locale);
    SFH_REQUIRE(observer.prepare(bridge, gate));
    activate_data_during_setter = true;
    sfh::HookTransaction transaction(api);
    SFH_REQUIRE(observer.stage(transaction));
    transaction.commit();
    SFH_REQUIRE(data_activation_result == original_data_object());
    SFH_REQUIRE(data_calls == 1);

    activate_data_during_setter = false;
    gate.disable();
    SFH_REQUIRE(transaction.rollback());
    SFH_REQUIRE(gate.wait_idle(1000));
    observer.retire_after_rollback();
    SFH_REQUIRE(method_imps[5] == as_imp(&original_data));
    SFH_REQUIRE(invoke_data() == original_data_object());
    SFH_REQUIRE(data_calls == 2);
}

SFH_TEST(pak_route_overlay_supplies_ui_dictionary) {
    TempPakDirectory fixture;
    constexpr std::string_view tsv = "exact\tCancel\ttranslated\n";
    write_pak(fixture.localization / "locale.sfhpak", {
        {"ui-strings.json", "{}", 2},
        {"ui-strings.tsv", tsv, static_cast<std::uint32_t>(tsv.size())}});
    write_pak(fixture.localization / "locale-s1.sfhpak", {
        {"ui-strings.json", "[]", 2},
        {"ui-strings.tsv", "ignored", 7}});
    const auto pak = sfh::open_locale_pak(fixture.localization / "locale.sfhpak");
    const auto metadata = sfh::read_locale_pak_metadata(pak, "ui-strings.json");
    SFH_REQUIRE(metadata.bytes.size() == 2 && std::memcmp(metadata.bytes.data(), "{}", 2) == 0);
    const auto dictionary = sfh::read_locale_pak_metadata(pak, "ui-strings.tsv");
    SFH_REQUIRE(dictionary.bytes.size() == tsv.size());
    SFH_REQUIRE(std::memcmp(dictionary.bytes.data(), tsv.data(), tsv.size()) == 0);
    auto api = fake_api();
    api.objc_getClass = [](const char* name) {
        return std::string_view{name} == "AP_Label" ? item_class() : nullptr;
    };
    api.sel_registerName = [](const char* name) {
        return std::string_view{name} == "setText:" ? data_selector() : nullptr;
    };
    api.method_getTypeEncoding = [](sfh::ObjcMethod) { return "v12@0:4@8"; };
    sfh::RuntimeBridge bridge(api);
    sfh::HookGate gate;
    sfh::UiTextHookState hook(api, fixture.root(), false, nullptr);
    SFH_REQUIRE(hook.prepare(bridge, gate));
    hook.retire_after_rollback();
}

SFH_TEST(pak_route_overlay_caches_paired_story_and_keeps_mapped_bytes_alive) {
    reset_fake();
    TempLog fixture;
    write_pak(fixture.path(), {
        {"s1_stub/Sorcery1.inkcontent", "story bytes", 11},
        {"s1_stub/Sorcery1.json", "range table", 11},
        {"ui-strings.json", "dictionary", 10},
    });
    auto pak = sfh::open_locale_pak(fixture.path());
    SFH_REQUIRE(pak);
    SFH_REQUIRE(sfh::read_locale_pak_metadata(pak, "s1_stub/Sorcery1.json").bytes.empty());
    SFH_REQUIRE(sfh::read_locale_pak_metadata(pak, "missing").bytes.empty());
    {
        const auto api = fake_api();
        sfh::RuntimeBridge bridge(api);
        sfh::HookGate gate;
        sfh::LocaleState locale({});
        sfh::PakRouteObserver observer(api, {nullptr, &load_locale}, &locale, nullptr, std::move(pak));
        SFH_REQUIRE(observer.prepare(bridge, gate));
        sfh::HookTransaction transaction(api);
        SFH_REQUIRE(observer.stage(transaction));
        transaction.commit();
        gate.enable();
        file_utf8 = "s1_stub.obb";
        SFH_REQUIRE(invoke_factory() == pak_object());
        name_utf8 = "Sorcery1.inkcontent";
        SFH_REQUIRE(invoke_data() == mapped_data_object());
        SFH_REQUIRE(mapped_data == "story bytes");
        SFH_REQUIRE(reinterpret_cast<std::uintptr_t>(mapped_data.data()) % 16 == 0);
        SFH_REQUIRE(copied_data == "range table");
        name_utf8 = "Sorcery1.json";
        SFH_REQUIRE(invoke_data() == external_data_object());
        locale.set_mode(sfh::LocaleMode::en);
        name_utf8 = "Sorcery1.inkcontent";
        SFH_REQUIRE(invoke_data() == original_data_object());
        SFH_REQUIRE(invoke_data() == original_data_object());
        name_utf8 = "Sorcery1.json";
        SFH_REQUIRE(invoke_data() == original_data_object());
        SFH_REQUIRE(invoke_data() == original_data_object());
        locale.set_mode(sfh::LocaleMode::zh);
        SFH_REQUIRE(invoke_data() == external_data_object());
        name_utf8 = "Sorcery1.inkcontent";
        SFH_REQUIRE(invoke_data() == mapped_data_object());
        SFH_REQUIRE(copied_data_calls == 1 && no_copy_calls == 1 && retains == 4);
        SFH_REQUIRE(data_calls == 2 && locale_load_calls == 0);
        gate.disable();
        SFH_REQUIRE(transaction.rollback());
        SFH_REQUIRE(gate.wait_idle(1000));
        observer.retire_after_rollback();
    }
    SFH_REQUIRE(releases == 4);
    SFH_REQUIRE(mapped_data == "story bytes");
}

SFH_TEST(pak_route_replays_latest_turn_in_a_silent_context_and_updates_views) {
    reset_fake();
    knots_present = true;
    scene::setup();
    TempLog fixture;
    write_pak(fixture.path(), {
        {"s1_stub/Sorcery1.inkcontent", "zh ink", 6},
        {"s1_stub/Sorcery1.json", "zh JSON", 7},
    });
    const auto api = fake_api();
    sfh::RuntimeBridge bridge(api);
    sfh::HookGate gate;
    sfh::LocaleState locale({});
    sfh::PakRouteObserver observer(api, {}, &locale, nullptr, sfh::open_locale_pak(fixture.path()));
    SFH_REQUIRE(observer.prepare(bridge, gate));
    sfh::HookTransaction transaction(api);
    SFH_REQUIRE(observer.stage(transaction));
    transaction.commit();
    gate.enable();

    file_utf8 = "s1_stub.obb";
    SFH_REQUIRE(invoke_factory() == pak_object());
    name_utf8 = "Sorcery1.json";
    SFH_REQUIRE(invoke_data() == external_data_object());
    const auto object = reinterpret_cast<sfh::ObjcId>(&live_knot);
    using KnotInit = void (*)(sfh::ObjcId, sfh::Selector, sfh::ObjcId);
    std::bit_cast<KnotInit>(method_imps[knot_init])(object, fake_selector("commonInitWithDictionary:"),
                                                   pointer_at<sfh::ObjcId>(zh_dictionary_value));
    using namespace scene;
    std::bit_cast<decltype(&advance)>(method_imps[scene_start])(story, nullptr, path, 0);
    std::bit_cast<decltype(&display)>(method_imps[scene_content])(view, nullptr, zh, nullptr);
    std::bit_cast<decltype(&show)>(method_imps[scene_show])(view, nullptr, chunk, 300.0f);
    std::bit_cast<decltype(&set_marker)>(method_imps[scene_marker])(marker, nullptr, zh);
    SFH_REQUIRE(evaluations == 0);
    for (auto expected : {en, zh}) {
        locale.toggle();
        locale.poll_refresh_on_main_thread();
        SFH_REQUIRE(shadow_context == scene::copy && silent && actions == 0);
        SFH_REQUIRE(option_title == expected);
        SFH_REQUIRE(button_title == expected);
        SFH_REQUIRE(marker_title == expected);
        SFH_REQUIRE(paragraph == expected);
        special = true;
    }
    SFH_REQUIRE(evaluations == 2 && restyles == 2);
    for (const auto index : {0, 1, 2, 3}) {
        const auto self = index == 0 ? story : index == 3 ? marker : view;
        std::bit_cast<DeallocFn>(method_imps[scene_dealloc + index])(self, dealloc_selector());
    }
    locale.toggle();
    locale.poll_refresh_on_main_thread();
    SFH_REQUIRE(evaluations == 2 && restyles == 2);
    gate.disable();
    SFH_REQUIRE(transaction.rollback());
    observer.retire_after_rollback();
}

void run_history_scene(bool restored, bool content_first) {
    reset_fake();
    knots_present = true;
    scene::setup(true);
    TempLog fixture;
    write_pak(fixture.path(), {
        {"s1_stub/Sorcery1.inkcontent", "zh ink", 6},
        {"s1_stub/Sorcery1.json", "zh JSON", 7},
    });
    const auto api = fake_api();
    sfh::RuntimeBridge bridge(api);
    sfh::HookGate gate;
    sfh::LocaleState locale({});
    sfh::PakRouteObserver observer(api, {}, &locale, nullptr, sfh::open_locale_pak(fixture.path()));
    SFH_REQUIRE(observer.prepare(bridge, gate));
    sfh::HookTransaction transaction(api);
    SFH_REQUIRE(observer.stage(transaction));
    transaction.commit();
    gate.enable();
    SFH_REQUIRE(method_imps[scene_sequence] == as_imp(&scene::sequence_effect));

    file_utf8 = "s1_stub.obb";
    SFH_REQUIRE(invoke_factory() == pak_object());
    name_utf8 = "Sorcery1.json";
    SFH_REQUIRE(invoke_data() == external_data_object());
    using KnotInit = void (*)(sfh::ObjcId, sfh::Selector, sfh::ObjcId);
    std::bit_cast<KnotInit>(method_imps[knot_init])(reinterpret_cast<sfh::ObjcId>(&live_knot),
        fake_selector("commonInitWithDictionary:"), pointer_at<sfh::ObjcId>(zh_dictionary_value));

    using namespace scene;
    const auto show_latest = [&] {
        std::bit_cast<decltype(&show)>(method_imps[scene_show])(options_view, nullptr,
            chunks[history_size - 1].object, 300.0f);
    };
    if (restored) {
        history_size = p3_chunks;
        fallback_entry = true;
        if (!content_first) show_latest();
    }
    for (int i = 0; i < p3_chunks; ++i) {
        const auto& current = chunks[i];
        if (!restored) {
            const auto advance_hook = std::bit_cast<decltype(&advance)>(method_imps[scene_start]);
            SFH_REQUIRE(advance_hook(story, nullptr, current.entry, 0) == current.object);
        }
        const auto build = std::bit_cast<decltype(&display)>(method_imps[scene_content]);
        build(story_view, nullptr, current.source, i == 1 ? numbered(display_base, 1) : nullptr);
        build(second_story_view, nullptr, current.source, nullptr);
    }
    if (!restored || content_first) show_latest();
    std::bit_cast<decltype(&set_marker)>(method_imps[scene_marker])(marker, nullptr, zh);

    for (int switch_index = 0; switch_index < 3; ++switch_index) {
        locale.toggle();
        locale.poll_refresh_on_main_thread();
        const auto target = switch_index % 2 == 0 ? 770u : 780u;
        for (const int line : {0, 1, 2, 5}) {
            SFH_REQUIRE(body[line] == numbered(target, line));
            SFH_REQUIRE(second_body[line] == numbered(target, line));
        }
        SFH_REQUIRE(titles[1] == numbered(target, 7));
        SFH_REQUIRE(body[4] == nullptr);
        const auto expected = target == 770 ? en : zh;
        SFH_REQUIRE(option_title == expected && button_title == expected && marker_title == expected);
        SFH_REQUIRE(parent_sizes == switch_index + 1 && second_parent_sizes == switch_index + 1);
        SFH_REQUIRE(layout_calls == 2 * (switch_index + 1));
    }
    const std::vector<int> ordered{0, 1, 2, 0, 1, 2, 0, 1, 2};
    SFH_REQUIRE(evaluated_order == ordered);
    SFH_REQUIRE(evaluations == 9 && restyles == 3);
    SFH_REQUIRE(chunk_setters == 12 && label_setters == 12);
    SFH_REQUIRE(actions == 0 && custom_calls == 0 && sequence_calls == 3);
    SFH_REQUIRE(private_sequence && custom_boundary && root_mismatches == 0);
    const std::array expected_contexts = restored ? std::array{numbered(720, 9), numbered(720, 0), numbered(720, 1)}
                                                 : std::array{numbered(720, 0), numbered(720, 1), numbered(720, 2)};
    SFH_REQUIRE(std::equal(expected_contexts.begin(), expected_contexts.end(), evaluated_contexts.begin()));

    const auto remove_hook = std::bit_cast<decltype(&scene::remove)>(method_imps[scene_remove]);
    SFH_REQUIRE(method_imps[scene_remove] != as_imp(&scene::remove));
    remove_hook(story_view, nullptr, {0, 1});
    std::bit_cast<DeallocFn>(method_imps[scene_content_dealloc])(second_story_view, dealloc_selector());
    destroyed.push_back(second_story_view);
    destroyed.push_back(numbered(display_base, 0));
    if (!restored) {
        // The previous chunk stays available while its selected title is visible.
        SFH_REQUIRE(std::count(released.begin(), released.end(), chunks[0].object) == 0);
    }
    locale.toggle();
    locale.poll_refresh_on_main_thread();
    SFH_REQUIRE(body[0] == numbered(770, 0) && body[1] == numbered(780, 1));
    SFH_REQUIRE(second_body[1] == numbered(770, 1));
    SFH_REQUIRE(titles[1] == numbered(780, 7));
    SFH_REQUIRE(parent_sizes == 4 && second_parent_sizes == 3);

    remove_hook(story_view, nullptr, {0, 3});
    if (!restored) {
        SFH_REQUIRE(std::count(released.begin(), released.end(), chunks[0].object) == 1);
        SFH_REQUIRE(std::count(released.begin(), released.end(), chunks[1].object) == 0);
    }
    remove_hook(story_view, nullptr, {0, 1});
    if (!restored) {
        SFH_REQUIRE(std::count(released.begin(), released.end(), chunks[1].object) == 1);
        SFH_REQUIRE(std::count(released.begin(), released.end(), chunks[2].object) == 0);
    }
    std::bit_cast<DeallocFn>(method_imps[scene_content_dealloc])(story_view, dealloc_selector());
    std::bit_cast<DeallocFn>(method_imps[scene_options_dealloc])(options_view, dealloc_selector());
    std::bit_cast<DeallocFn>(method_imps[scene_marker_dealloc])(marker, dealloc_selector());
    std::bit_cast<DeallocFn>(method_imps[scene_dealloc])(story, dealloc_selector());
    destroyed.insert(destroyed.end(), {story_view, options_view, marker, story});
    const auto before = evaluations;
    locale.toggle();
    locale.poll_refresh_on_main_thread();
    SFH_REQUIRE(evaluations == before && dead_messages == 0);
    gate.disable();
    SFH_REQUIRE(transaction.rollback());
    SFH_REQUIRE(gate.wait_idle(1000));
    observer.retire_after_rollback();
}

SFH_TEST(pak_route_replays_three_live_chunks_and_releases_hidden_history) {
    run_history_scene(false, false);
}

SFH_TEST(pak_route_replays_saved_history_without_processing_a_live_turn) {
    run_history_scene(true, false);
}

SFH_TEST(pak_route_binds_content_created_before_a_saved_story_is_known) {
    run_history_scene(true, true);
}

void run_localized_scene(void (*exercise)(sfh::LocaleState&)) {
    reset_fake();
    knots_present = true;
    using namespace scene;
    scene::setup(true, true);
    TempPakDirectory fixture;
    const auto pack = fixture.localization / "locale.sfhpak";
    const std::string_view dice_titles = "exact\tCross\t渡河\nexact\tPerfect punch-up!\t漂亮的对拳！\n"
        "exact\t@[round1]Strike\t@[round1]出击\nexact\t@[round2]Parry\t@[round2]格挡\n";
    const std::string_view scene_json = localized_enemy_json.empty() ? "{}" : std::string_view{localized_enemy_json};
    write_pak(pack, {
        {"s1_stub/FightScenes/beggar_tutorial.json", scene_json, static_cast<std::uint32_t>(scene_json.size())},
        {"s1_stub/Sorcery1.inkcontent", "zh ink", 6},
        {"s1_stub/Sorcery1.json", "zh JSON", 7},
        {"s1_stub/map.json", "zh map", 6},
        {"ui-strings.tsv", dice_titles, static_cast<std::uint32_t>(dice_titles.size())},
    });
    const auto api = fake_api();
    sfh::RuntimeBridge bridge(api);
    sfh::HookGate gate;
    sfh::LocaleState locale({});
    sfh::PakRouteObserver observer(api, {}, &locale, nullptr, sfh::open_locale_pak(pack));
    sfh::UiTextHookState ui(api, fixture.root(), false, &locale);
    SFH_REQUIRE(observer.prepare(bridge, gate));
    SFH_REQUIRE(ui.prepare(bridge, gate));
    sfh::HookTransaction transaction(api);
    SFH_REQUIRE(observer.stage(transaction) && ui.stage(transaction));
    transaction.commit();
    gate.enable();
    file_utf8 = "s1_stub.obb";
    SFH_REQUIRE(invoke_factory() == pak_object());
    name_utf8 = "Sorcery1.json";
    SFH_REQUIRE(invoke_data() == external_data_object());
    using KnotInit = void (*)(Id, Sel, Id);
    std::bit_cast<KnotInit>(method_imps[knot_init])(reinterpret_cast<Id>(&live_knot),
        fake_selector("commonInitWithDictionary:"), pointer_at<Id>(zh_dictionary_value));

    const auto start = std::bit_cast<decltype(&init_story)>(method_imps[scene_story_json]);
    SFH_REQUIRE(start(story, nullptr, nullptr, nullptr) == story);
    exercise(locale);
    gate.disable();
    SFH_REQUIRE(transaction.rollback() && gate.wait_idle(1000));
    ui.retire_after_rollback();
    observer.retire_after_rollback();
    SFH_REQUIRE(sfh::localized_map_title(map_en, sfh::LocaleMode::zh) == map_en);
}

void five_turn_scene(sfh::LocaleState& locale) {
    using namespace scene;
    const auto build = std::bit_cast<decltype(&display)>(method_imps[scene_content]);
    const auto show_by_array = std::bit_cast<decltype(&show)>(method_imps[scene_show_array]);
    const auto run_turn = std::bit_cast<decltype(&advance)>(method_imps[scene_start]);
    const auto choice = std::bit_cast<decltype(&choose)>(method_imps[scene_choice_event]);
    const auto transition_hook = std::bit_cast<decltype(&transition)>(method_imps[scene_choice_index]);
    const auto map_name_hook = std::bit_cast<decltype(&map_name)>(method_imps[scene_map_name]);
    const auto map_alt_hook = std::bit_cast<decltype(&map_alternative)>(method_imps[scene_map_alternative]);
    const auto select_mode = [&](sfh::LocaleMode mode) {
        layout_order.clear();
        locale.set_mode(mode);
        locale.poll_refresh_on_main_thread();
    };
    SFH_REQUIRE(map_name_hook(map_location, nullptr) == map_zh);
    SFH_REQUIRE(map_alt_hook(map_location, nullptr) == ancient_zh);
    SFH_REQUIRE(sfh::localized_map_title(ancient_en, sfh::LocaleMode::zh) == ancient_zh);

    history_size = 2;
    chunks[1].content.insert(chunks[1].content.begin() + 2, no_view);
    titles[1] = numbered(780, 0);
    build(story_view, nullptr, chunks[0].source, nullptr);
    build(story_view, nullptr, chunks[1].source, chunks[1].views[0]);
    select_mode(sfh::LocaleMode::en);
    SFH_REQUIRE(body[0] == numbered(770, 0) && body[1] == numbered(770, 1));
    SFH_REQUIRE(titles[1] == numbered(770, 0) && live_titles[1] == numbered(780, 1));
    select_mode(sfh::LocaleMode::zh);
    show_by_array(options_view, nullptr, chunks[1].choices, 300.0f);
    select_mode(sfh::LocaleMode::en);
    SFH_REQUIRE(option_invalidations > 0);
    SFH_REQUIRE(option_title_width == 280.0f);
    SFH_REQUIRE(titles[1] == numbered(770, 0));
    SFH_REQUIRE(live_titles[1] == numbered(770, 1) && button_title == live_titles[1]);
    SFH_REQUIRE(map_alt_hook(map_location, nullptr) == ancient_en);
    SFH_REQUIRE(sfh::localized_map_title(map_zh, sfh::LocaleMode::en) == map_en);
    for (int i = 2; i < chunk_count; ++i) {
        const auto& next = chunks[i];
        choice(parent_view, nullptr, 0);
        SFH_REQUIRE(clicked_title == numbered(770, i - 1));
        SFH_REQUIRE(run_turn(story, nullptr, next.entry, 0) == next.object);
        transition_hook(parent_view, nullptr, 0, next.object, nullptr);
        build(story_view, nullptr, i == 4 ? copied_array : next.source, next.views[0]);
        show_by_array(options_view, nullptr, next.choices, 300.0f);
        select_mode(sfh::LocaleMode::zh);
        select_mode(sfh::LocaleMode::en);
        SFH_REQUIRE(live_titles[i] == numbered(770, i) && button_title == live_titles[i]);
    }
    longer_content = true;
    std::bit_cast<decltype(&append_string)>(method_imps[scene_append_string])(story_view, nullptr, trailing_text);
    const auto simple = std::bit_cast<decltype(&init_simple)>(method_imps[scene_simple_init]);
    SFH_REQUIRE(simple(simple_view, nullptr, {}, chunks[4].object, map_en, 1) == simple_view);
    const std::vector<std::string_view> expected_layout{"allowLayoutUpdate", "setNeedsLayout", "layoutSubviews",
        "setNeedsLayout", "layoutSubviews", "setNeedsLayout", "layoutSubviews", "updateContentSize"};
    for (const auto mode : {sfh::LocaleMode::zh, sfh::LocaleMode::en, sfh::LocaleMode::zh, sfh::LocaleMode::en}) {
        select_mode(mode);
        const auto target = mode == sfh::LocaleMode::en ? 770u : 780u;
        for (int i = 0; i < chunk_count; ++i) {
            if (i > 0) SFH_REQUIRE(titles[i == 4 ? 6 : i] == numbered(target, i - 1));
            if (i == 0 || i == 2) SFH_REQUIRE(body[i] == numbered(target, i));
        }
        SFH_REQUIRE(body[3] == (mode == sfh::LocaleMode::en ? joined_tail : numbered(target, 3)));
        // The shorter Chinese replay leaves both English lines intact.
        SFH_REQUIRE(body[1] == numbered(770, 1) && body[4] == nullptr && body[5] == numbered(770, 5));
        SFH_REQUIRE(body[6] == joined_tail);
        SFH_REQUIRE(layout_order == expected_layout);
        SFH_REQUIRE(option_title_width == 280.0f);
        SFH_REQUIRE(simple_body_text == numbered(target, 4));
        SFH_REQUIRE(simple_option_text == (mode == sfh::LocaleMode::en ? en : zh));
        SFH_REQUIRE(simple_color == map_en && simple_option_mode == 1);
    }
    const auto title_hook = std::bit_cast<decltype(&show_titles)>(method_imps[scene_show_titles]);
    title_hook(options_view, nullptr, en);
    select_mode(sfh::LocaleMode::zh);
    SFH_REQUIRE(option_title_width == 280.0f);
    SFH_REQUIRE(button_title == zh && live_titles[4] == numbered(770, 4));
    select_mode(sfh::LocaleMode::en);
    SFH_REQUIRE(button_title == en && live_titles[4] == numbered(770, 4));
    std::bit_cast<DeallocFn>(method_imps[scene_simple_dealloc])(simple_view, dealloc_selector());
    destroyed.push_back(simple_view);
    select_mode(sfh::LocaleMode::zh);
    SFH_REQUIRE(dead_messages == 0 && custom_calls == 0 && actions == 0);
}

SFH_TEST(pak_route_switches_five_turns_with_saved_and_live_choices_simple_views_and_map) {
    run_localized_scene(&five_turn_scene);
}

SFH_TEST(pak_route_restored_combat_switches_only_paired_notes_and_resumes_story_choices) {
    run_localized_scene([](sfh::LocaleState& locale) {
        using namespace scene;
        const auto restore = std::bit_cast<decltype(&init_saved)>(method_imps[scene_saved_chunk]);
        const auto build = std::bit_cast<decltype(&display)>(method_imps[scene_content]);
        history_size = chunk_count;
        auto& battle = chunks[1];
        battle.combat = true;
        battle.content = {strike_zh, custom, unpaired, parry_zh};
        battle.views.push_back(numbered(display_base, 7));
        body[1] = strike_zh;
        body[5] = unpaired;
        body[7] = parry_zh;
        titles[2] = live_titles[0];
        titles[3] = live_titles[2];
        chunks[4].dice = true;
        for (const auto& entry : chunks) {
            SFH_REQUIRE(restore(entry.object, nullptr, nullptr, initial_context, story) == entry.object);
            build(story_view, nullptr, entry.source, (&entry == &chunks[2] || &entry == &chunks[3]) ? entry.views[0] : nullptr);
        }
        for (int pass = 1; pass <= 2; ++pass) {
            evaluated_order.clear();
            locale.toggle();
            locale.poll_refresh_on_main_thread();
            const auto first = pass == 1 ? strike_en : strike_zh;
            const auto last = pass == 1 ? parry_en : parry_zh;
            const auto target = pass == 1 ? 770u : 780u;
            SFH_REQUIRE((evaluated_order == std::vector<int>{0, 2, 3}));
            SFH_REQUIRE(evaluated_contexts[2] == numbered(720, 1));
            SFH_REQUIRE(body[1] == first && body[5] == unpaired && body[7] == last);
            SFH_REQUIRE((battle.content == std::vector<Id>{first, custom, unpaired, last}));
            SFH_REQUIRE(replacements == 2 * pass && chunk_setters == 5 * pass);
            SFH_REQUIRE(titles[2] == numbered(780, 0) && titles[3] == numbered(target, 2));
            SFH_REQUIRE(body[2] == numbered(target, 2) && body[6] == numbered(780, 4));
            SFH_REQUIRE(parent_sizes == pass && custom_calls == 0 && actions == 0);
        }
    });
}

SFH_TEST(pak_route_saved_combat_recovers_rounds_without_runtime_pairs) {
    using namespace scene;
    enemy_json = R"({"name":"Beggar",
        "endText":{"victorious":"The Beggar falls."},
        "situationContent":{
            "opening":{"plays":{"playerLines":{"defend":[["You defend.<br>"]]},"monsterLines":{"defend":[[[{"tag":["The monster"]}," ",{"condition":"Draw","then":"blocks.","otherwise":"wins."}]]]}}},
            "monstersPlan":{"plays":{"monsterLines":{"strong":[[[{"sequence":["<t>Attack!</t>","<t>Defend!</t>"]}]]]}}}
        }})";
    localized_enemy_json = R"({"name":"乞丐",
        "endText":{"victorious":"乞丐倒下了。"},
        "situationContent":{
            "opening":{"plays":{"playerLines":{"defend":[["你防守。<br>"]]},"monsterLines":{"defend":[[[{"tag":["The monster"]},{"condition":"Draw","then":"格挡。","otherwise":"赢了。"}]]]}}},
            "monstersPlan":{"plays":{"monsterLines":{"strong":[[[{"sequence":["<t>进攻！</t>","<t>防守！</t>"]}]]]}}}
        }})";
    if (GetEnvironmentVariableW(L"SFH_SAVED_REPORT_SAMPLE", nullptr, 0)) {
        std::getline(std::cin, enemy_json, '\0');
        std::getline(std::cin, localized_enemy_json, '\0');
    }
    run_localized_scene([](sfh::LocaleState& locale) {
        std::array<std::string, 3> saved{"  你防守。<Br>  乞丐格挡。", "<T>防守！</t>",
            "乞丐倒下了。<Br><i>损失了否点体力。漂亮的对拳！</i>"};
        const bool sample = GetEnvironmentVariableW(L"SFH_SAVED_REPORT_SAMPLE", nullptr, 0) != 0;
        if (sample) {
            for (auto& line : saved) std::getline(std::cin, line, '\0');
        }
        history_size = 1;
        auto& battle = chunks[0];
        battle.combat = true;
        battle.content.clear();
        battle.views.clear();
        for (int i = 0; i < 3; ++i) {
            body[i] = make_story_name(nullptr, nullptr, saved[i].c_str());
            battle.content.push_back(body[i]);
            battle.views.push_back(numbered(display_base, i));
        }
        const auto source = battle.content;
        name_utf8 = "FightScenes/beggar_tutorial.json";
        std::bit_cast<decltype(&init_saved)>(method_imps[scene_saved_chunk])(battle.object, nullptr, nullptr, initial_context, story);
        std::bit_cast<decltype(&display)>(method_imps[scene_content])(story_view, nullptr, battle.source, nullptr);
        locale.toggle();
        locale.poll_refresh_on_main_thread();
        for (int i = 0; i < 3; ++i) {
            const std::string_view result{utf8_string(body[i], nullptr)};
            if (sample) std::cout << result << '\n';
            SFH_REQUIRE(body[i] == battle.content[i] && body[i] != source[i]);
            SFH_REQUIRE(result.find("乞丐") == result.npos);
        }
        if (sample) {
            SFH_REQUIRE(std::string_view{utf8_string(body[0], nullptr)}.find("The round is a stalemate.") != std::string_view::npos);
            SFH_REQUIRE(std::string_view{utf8_string(body[1], nullptr)}.find("Prepare to defend!") != std::string_view::npos);
            SFH_REQUIRE(std::string_view{utf8_string(body[2], nullptr)}.find("collapses into the dirt.") != std::string_view::npos);
        } else {
            SFH_REQUIRE(std::string_view{utf8_string(body[0], nullptr)} == "You defend.<br> The Beggar blocks.");
            SFH_REQUIRE(std::string_view{utf8_string(body[1], nullptr)} == "<t>Defend!</t>");
        }
        SFH_REQUIRE(std::string_view{utf8_string(body[2], nullptr)}.ends_with("<br><i>No stamina lost. Perfect punch-up!</i>"));
        locale.toggle();
        locale.poll_refresh_on_main_thread();
        SFH_REQUIRE(evaluations == 0 && replacements == 6 && chunk_setters == 6);
        SFH_REQUIRE(body[0] == source[0] && body[1] == source[1]);
        SFH_REQUIRE(std::string_view{utf8_string(body[2], nullptr)}.ends_with("<i>未损失体力。漂亮的对拳！</i>"));
        SFH_REQUIRE(std::equal(battle.content.begin(), battle.content.end(), body.begin()));
        const auto corrected = battle.content;
        for (int pass = 0; pass < 2; ++pass) {
            locale.toggle();
            locale.poll_refresh_on_main_thread();
            SFH_REQUIRE(std::equal(battle.content.begin(), battle.content.end(), body.begin()));
        }
        SFH_REQUIRE(battle.content == corrected && replacements == 12 && chunk_setters == 12);
    });
    saved_strings.clear();
    enemy_json.clear();
    localized_enemy_json.clear();
}

SFH_TEST(pak_route_remembered_rounds_sync_combat_before_and_after_binding_the_full_array) {
    run_localized_scene([](sfh::LocaleState& locale) {
        using namespace scene;
        const std::vector<Id> english_rounds{numbered(862, 0), numbered(862, 1), numbered(862, 2)};
        const std::vector<Id> chinese_rounds{numbered(865, 0), numbered(865, 1), numbered(865, 2)};
        for (std::size_t i = 0; i < english_rounds.size(); ++i) {
            sfh::remember_ui_pair(utf8_string(english_rounds[i], nullptr), utf8_string(chinese_rounds[i], nullptr));
        }
        const auto build = std::bit_cast<decltype(&display)>(method_imps[scene_content]);
        auto& battle = chunks[0];
        battle.combat = true;
        battle.content = chinese_rounds;
        battle.views = {numbered(display_base, 0), numbered(display_base, 7), numbered(display_base, 8)};
        std::bit_cast<decltype(&init_saved)>(method_imps[scene_saved_chunk])(battle.object, nullptr, nullptr, initial_context, story);
        history_size = 1;
        // The live rounds have independent one-element arrays outside story history.
        for (int i = 0; i < 2; ++i) {
            auto& round = chunks[2 + i];
            round.content = {chinese_rounds[i]};
            body[2 + i] = chinese_rounds[i];
            build(story_view, nullptr, round.source, nullptr);
        }
        for (int pass = 0; pass < 4; ++pass) {
            if (pass == 2) build(story_view, nullptr, battle.source, nullptr);
            locale.toggle();
            locale.poll_refresh_on_main_thread();
            const auto& expected = pass % 2 == 0 ? english_rounds : chinese_rounds;
            SFH_REQUIRE(battle.content == expected && replacements == 3 * (pass + 1));
            SFH_REQUIRE(body[2] == expected[0] && body[3] == expected[1]);
            SFH_REQUIRE(chunks[2].content.front() == chinese_rounds[0] && chunks[3].content.front() == chinese_rounds[1]);
            if (pass >= 2) SFH_REQUIRE(body[0] == expected[0] && body[7] == expected[1] && body[8] == expected[2]);
            SFH_REQUIRE(parent_sizes == pass + 1 && evaluations == 0);
        }
        SFH_REQUIRE(chunk_setters == 14);
    });
}

SFH_TEST(pak_route_live_combat_keeps_initial_and_appended_rounds_when_history_changes) {
    run_localized_scene([](sfh::LocaleState& locale) {
        using namespace scene;
        const auto run_turn = std::bit_cast<decltype(&advance)>(method_imps[scene_start]);
        const auto build = std::bit_cast<decltype(&display)>(method_imps[scene_content]);
        const auto append = std::bit_cast<decltype(&append_string)>(method_imps[scene_append_string]);
        auto& battle = chunks[0];
        SFH_REQUIRE(run_turn(story, nullptr, battle.entry, 0) == battle.object);
        battle.combat = true;
        battle.content = {strike_zh};
        build(story_view, nullptr, battle.source, nullptr);
        append(story_view, nullptr, parry_zh);
        battle.content = {rounds_zh};
        body[0] = rounds_zh;
        for (const auto expected : {rounds_en, rounds_zh}) {
            locale.toggle();
            locale.poll_refresh_on_main_thread();
            SFH_REQUIRE(body[0] == expected && evaluations == 0 && replacements == 0);
            SFH_REQUIRE(battle.content.front() == rounds_zh);
        }
        SFH_REQUIRE(chunk_setters == 2 && parent_sizes == 2);
    });
}

SFH_TEST(pak_route_preserves_hidden_dice_spells_custom_items_and_nested_evaluations) {
    run_localized_scene([](sfh::LocaleState& locale) {
        using namespace scene;
        const auto run_turn = std::bit_cast<decltype(&advance)>(method_imps[scene_start]);
        const auto build = std::bit_cast<decltype(&display)>(method_imps[scene_content]);
        const auto clear = std::bit_cast<decltype(&clear_chunk)>(method_imps[scene_clear]);
        const auto write = std::bit_cast<decltype(&write_chunk)>(method_imps[scene_write]);
        const auto custom_append = std::bit_cast<decltype(&append_custom)>(method_imps[scene_append]);
        const auto process_hook = std::bit_cast<decltype(&process)>(method_imps[scene_process]);
        const auto hide = std::bit_cast<decltype(&scene::remove)>(method_imps[scene_remove]);
        SFH_REQUIRE(method_imps[scene_clear] != as_imp(&clear_chunk));
        SFH_REQUIRE(run_turn(story, nullptr, chunks[0].entry, 0) == chunks[0].object);
        chunks[0].dice = true;
        clear(chunks[0].object, nullptr);
        write(chunks[0].object, nullptr, unpaired, 1);
        chunks[0].dice = false;
        body[0] = unpaired;
        build(story_view, nullptr, chunks[0].source, nullptr);
        hide(story_view, nullptr, {0, 1});
        for (int i = 1; i < chunk_count; ++i) {
            auto& entry = chunks[i];
            SFH_REQUIRE(run_turn(story, nullptr, entry.entry, 0) == entry.object);
            if (i == 1) {
                entry.content.clear();
                entry.views.resize(1);
                write(entry.object, nullptr, spell, 0);
                body[1] = spell;
                // Advance past the hidden dice chunk before any view retains it as a predecessor.
                continue;
            }
            if (i == 3) {
                entry.start_entry = true;
                process_hook(chunks[2].object, nullptr);
            }
            if (i == 4) {
                entry.content = {item_note};
                body[6] = item_note;
                custom_append(entry.object, nullptr, custom);
            }
            build(story_view, nullptr, entry.source, nullptr);
        }
        build(story_view, nullptr, chunks[0].source, nullptr);
        build(story_view, nullptr, chunks[1].source, nullptr);
        locale.toggle();
        locale.poll_refresh_on_main_thread();
        SFH_REQUIRE((evaluated_order == std::vector<int>{2, 3}));
        SFH_REQUIRE(evaluated_contexts[2] == numbered(720, 2));
        SFH_REQUIRE(body[0] == unpaired && body[1] == spell && body[6] == item_note);
        SFH_REQUIRE(chunk_setters == 2 && body[2] == numbered(770, 2) && body[3] == numbered(770, 3));
        SFH_REQUIRE(chunks[4].content.back() == custom && replacements == 0);
    });
}

SFH_TEST(pak_route_external_start_block_protects_inventory_and_only_combat_writes_back) {
    run_localized_scene([](sfh::LocaleState& locale) {
        using namespace scene;
        const auto evaluate = std::bit_cast<decltype(&evaluate_block)>(method_imps[scene_evaluate_block]);
        const auto build = std::bit_cast<decltype(&display)>(method_imps[scene_content]);
        history_size = 3;
        chunks[0].start_entry = true;
        evaluate(chunks[0].object, nullptr, strike_zh);
        chunks[1].dice = true;
        chunks[1].content = {parry_zh};
        chunks[1].views.resize(1);
        evaluate(chunks[2].object, nullptr, item_note);
        body[0] = strike_zh;
        body[1] = parry_zh;
        body[2] = item_note;
        for (int i = 0; i < history_size; ++i) build(story_view, nullptr, chunks[i].source, nullptr);
        locale.toggle();
        locale.poll_refresh_on_main_thread();
        SFH_REQUIRE((evaluated_order == std::vector<int>{2}));
        SFH_REQUIRE(body[0] == strike_en && body[1] == parry_en && body[2] == numbered(770, 2));
        SFH_REQUIRE(chunks[0].content.front() == strike_zh && chunks[1].content.front() == parry_zh);
        SFH_REQUIRE(chunks[2].content.front() == item_note && replacements == 0);
    });
}

SFH_TEST(pak_route_unbound_item_array_does_not_claim_the_latest_story_chunk) {
    run_localized_scene([](sfh::LocaleState& locale) {
        using namespace scene;
        const auto run_turn = std::bit_cast<decltype(&advance)>(method_imps[scene_start]);
        const auto build = std::bit_cast<decltype(&display)>(method_imps[scene_content]);
        SFH_REQUIRE(run_turn(story, nullptr, chunks[0].entry, 0) == chunks[0].object);
        chunks[4].content = {item_note, strike_zh};
        chunks[4].views.push_back(numbered(display_base, 7));
        body[6] = item_note;
        body[7] = strike_zh;
        build(story_view, nullptr, copied_array, nullptr);
        for (const auto expected : {strike_en, strike_zh}) {
            locale.toggle();
            locale.poll_refresh_on_main_thread();
            SFH_REQUIRE(body[6] == item_note && body[7] == expected);
        }
        SFH_REQUIRE(chunk_setters == 2 && parent_sizes == 2 && replacements == 0);
    });
}

SFH_TEST(pak_route_incomplete_or_blank_replay_keeps_the_entire_display) {
    run_localized_scene([](sfh::LocaleState& locale) {
        using namespace scene;
        history_size = 2;
        std::bit_cast<decltype(&display)>(method_imps[scene_content])(story_view, nullptr, chunks[1].source, nullptr);
        const auto original = body;
        const std::vector<Id> results[]{{}, {en}, {en, blank}, {numbered(770, 6), en}};
        for (const auto& result : results) {
            replay_override = &result;
            locale.toggle();
            locale.poll_refresh_on_main_thread();
            SFH_REQUIRE(body == original && chunk_setters == 0 && parent_sizes == 0);
        }
        replay_override = nullptr;
        SFH_REQUIRE(evaluations == 4);
    });
}

SFH_TEST(pak_route_refreshes_root_knot_before_ui_and_at_story_entry_points) {
    reset_fake();
    knots_present = true;
    TempLog fixture;
    write_pak(fixture.path(), {
        {"s1_stub/Sorcery1.inkcontent", "zh ink", 6},
        {"s1_stub/Sorcery1.json", "zh JSON", 7},
    });
    const auto api = fake_api();
    sfh::RuntimeBridge bridge(api);
    sfh::HookGate gate;
    sfh::LocaleState locale({});
    sfh::PakRouteObserver observer(api, {}, &locale, nullptr, sfh::open_locale_pak(fixture.path()));
    SFH_REQUIRE(observer.prepare(bridge, gate));
    sfh::ObjcId ui_ranges{};
    SFH_REQUIRE(locale.register_refresh_listener(&ui_ranges, [](void* context, sfh::LocaleMode) noexcept {
        *static_cast<sfh::ObjcId*>(context) = live_knot.ranges;
    }));
    sfh::HookTransaction transaction(api);
    SFH_REQUIRE(observer.stage(transaction));
    transaction.commit();
    gate.enable();

    file_utf8 = "s1_stub.obb";
    SFH_REQUIRE(invoke_factory() == pak_object());
    name_utf8 = "Sorcery1.json";
    SFH_REQUIRE(invoke_data() == external_data_object());
    const auto object = reinterpret_cast<sfh::ObjcId>(&live_knot);
    using KnotInit = void (*)(sfh::ObjcId, sfh::Selector, sfh::ObjcId);
    std::bit_cast<KnotInit>(method_imps[knot_init])(object, fake_selector("commonInitWithDictionary:"),
                                                   pointer_at<sfh::ObjcId>(zh_dictionary_value));
    const auto stitch = [&] {
        return std::bit_cast<ObjectFn>(method_imps[knot_stitch])(object, fake_selector("stitchNamed:"), name_object());
    };
    const auto block = [&] {
        return std::bit_cast<ObjectFn>(method_imps[knot_block])(object, fake_selector("buildingBlockWithName:"), name_object());
    };
    SFH_REQUIRE(stitch() == pointer_at<sfh::ObjcId>(200));
    SFH_REQUIRE(live_knot.content == mapped_data_object());

    locale.set_mode(sfh::LocaleMode::en);
    locale.poll_refresh_on_main_thread();
    SFH_REQUIRE(ui_ranges == pointer_at<sfh::ObjcId>(211));
    SFH_REQUIRE(live_knot.blocks == pointer_at<sfh::ObjcId>(210));
    SFH_REQUIRE(live_knot.content == pointer_at<sfh::ObjcId>(en_ink_value));
    SFH_REQUIRE(json_calls == 1 && clear_calls == 1 && data_calls == 2);

    locale.set_mode(sfh::LocaleMode::zh);
    SFH_REQUIRE(block() == pointer_at<sfh::ObjcId>(200));
    SFH_REQUIRE(live_knot.ranges == pointer_at<sfh::ObjcId>(201) && live_knot.content == mapped_data_object());
    locale.poll_refresh_on_main_thread();
    SFH_REQUIRE(ui_ranges == live_knot.ranges && json_calls == 1 && clear_calls == 2);

    locale.set_mode(sfh::LocaleMode::en);
    SFH_REQUIRE(stitch() == pointer_at<sfh::ObjcId>(210));
    SFH_REQUIRE(json_calls == 1 && clear_calls == 3 && data_calls == 2);
    std::bit_cast<DeallocFn>(method_imps[knot_dealloc])(object, dealloc_selector());
    locale.set_mode(sfh::LocaleMode::zh);
    locale.poll_refresh_on_main_thread();
    SFH_REQUIRE(clear_calls == 3 && dealloc_calls == 2);

    locale.unregister_refresh_listener(&ui_ranges);
    gate.disable();
    SFH_REQUIRE(transaction.rollback());
    SFH_REQUIRE(gate.wait_idle(1000));
    observer.retire_after_rollback();
}

SFH_TEST(pak_route_overlay_uses_original_pair_if_missing_or_abi_is_unavailable) {
    for (bool missing : {true, false}) {
        reset_fake();
        TempLog fixture;
        if (missing) {
            write_pak(fixture.path(), {{"s2_stub/Sorcery2.json", "only table", 10}});
        } else {
            write_pak(fixture.path(), {
                {"s2_stub/Sorcery2.inkcontent", "story bytes", 11},
                {"s2_stub/Sorcery2.json", "range table", 11},
            });
            method_encodings[7] = "@20@0:4^v8I12c16";
        }
        const auto pak = sfh::open_locale_pak(fixture.path());
        SFH_REQUIRE(pak);
        const auto api = fake_api();
        sfh::RuntimeBridge bridge(api);
        sfh::HookGate gate;
        sfh::LocaleState locale({});
        sfh::PakRouteObserver observer(api, {nullptr, &load_locale}, &locale, nullptr, pak);
        SFH_REQUIRE(observer.prepare(bridge, gate));
        sfh::HookTransaction transaction(api);
        SFH_REQUIRE(observer.stage(transaction));
        transaction.commit();
        gate.enable();
        file_utf8 = "s2_stub.obb";
        SFH_REQUIRE(invoke_factory() == pak_object());
        name_utf8 = "Sorcery2.json";
        SFH_REQUIRE(invoke_data() == original_data_object());
        name_utf8 = "Sorcery2.inkcontent";
        SFH_REQUIRE(invoke_data() == original_data_object());
        SFH_REQUIRE(data_calls == 2 && no_copy_calls == 0 && locale_load_calls == 0);
        gate.disable();
        SFH_REQUIRE(transaction.rollback());
        SFH_REQUIRE(gate.wait_idle(1000));
        observer.retire_after_rollback();
    }
}

SFH_TEST(pak_route_overlay_can_replace_an_open_pak) {
    TempLog installed;
    TempLog staged;
    write_pak(installed.path(), {{"combat-pronouns.tsv", "old", 3}});
    write_pak(staged.path(), {{"combat-pronouns.tsv", "new", 3}});
    const auto old_bytes = sfh::read_locale_pak_metadata(
        sfh::open_locale_pak(installed.path()), "combat-pronouns.tsv");
    SFH_REQUIRE(old_bytes.bytes.size() == 3);
    SFH_REQUIRE(MoveFileExW(staged.path().c_str(), installed.path().c_str(),
                            MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH));
    const auto new_bytes = sfh::read_locale_pak_metadata(
        sfh::open_locale_pak(installed.path()), "combat-pronouns.tsv");
    SFH_REQUIRE(new_bytes.bytes.size() == 3);
    SFH_REQUIRE(std::memcmp(old_bytes.bytes.data(), "old", 3) == 0);
    SFH_REQUIRE(std::memcmp(new_bytes.bytes.data(), "new", 3) == 0);
}

SFH_TEST(pak_route_overlay_prefers_updated_main_and_keeps_story_pairs_together) {
    TempPakDirectory fixture;
    const auto main = fixture.localization / "locale.sfhpak";
    write_pak(main, {
        {"s1_stub/Sorcery1.json", "main table", 10},
        {"s2/credits.html", "s2 main", 7},
        {"s4_stub/Sorcery4.json", "partial", 7},
    });
    write_pak(fixture.localization / "locale-s1.sfhpak", {
        {"s1_stub/Sorcery1.inkcontent", "split story", 11},
    });
    std::ofstream(fixture.localization / "locale-s2.sfhpak", std::ios::binary) << "invalid pak";
    write_pak(fixture.localization / "locale-s3.sfhpak", {
        {"s3/credits.html", "old credits", 11},
        {"s3/fallback.json", "split only", 10},
        {"s3_stub/Sorcery3.inkcontent", "old story", 9},
        {"s3_stub/Sorcery3.json", "old table", 9},
    });
    write_pak(fixture.localization / "locale-s4.sfhpak", {
        {"s3/fallback.json", "wrong book", 10},
        {"s4/credits.html", "s4 split", 8},
        {"s4_stub/Sorcery4.inkcontent", "s4 story", 8},
        {"s4_stub/Sorcery4.json", "s4 table", 8},
    });
    for (const bool upgraded : {false, true}) {
        if (upgraded) {
            const auto staged = fixture.localization / "update.sfhpak";
            write_pak(staged, {
                {"s1_stub/Sorcery1.json", "main table", 10},
                {"s2/credits.html", "s2 main", 7},
                {"s3/credits.html", "new credits", 11},
                {"s3_stub/Sorcery3.inkcontent", "new story", 9},
                {"s3_stub/Sorcery3.json", "new table", 9},
                {"s4_stub/Sorcery4.json", "partial", 7},
            });
            SFH_REQUIRE(MoveFileExW(staged.c_str(), main.c_str(),
                                    MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH));
        }
        reset_fake();
        auto pak = sfh::open_locale_pak(main);
        SFH_REQUIRE(pak);
        const auto api = fake_api();
        sfh::RuntimeBridge bridge(api);
        sfh::HookGate gate;
        sfh::LocaleState locale({});
        sfh::PakRouteObserver observer(api, {nullptr, &load_locale}, &locale, nullptr, std::move(pak));
        SFH_REQUIRE(observer.prepare(bridge, gate));
        sfh::HookTransaction transaction(api);
        SFH_REQUIRE(observer.stage(transaction));
        transaction.commit();
        gate.enable();

        file_utf8 = "s1_stub.obb";
        SFH_REQUIRE(invoke_factory() == pak_object());
        name_utf8 = "Sorcery1.json";
        SFH_REQUIRE(invoke_data() == original_data_object());
        name_utf8 = "Sorcery1.inkcontent";
        SFH_REQUIRE(invoke_data() == original_data_object());
        SFH_REQUIRE(no_copy_calls == 0 && copied_data_calls == 0);
        invoke_dealloc();

        name_utf8 = "credits.html";
        file_utf8 = "s2.obb";
        SFH_REQUIRE(invoke_factory() == pak_object());
        SFH_REQUIRE(invoke_data() == external_data_object() && copied_data == "s2 main");
        invoke_dealloc();

        file_utf8 = "C:/Sorcery! 3/S3.OBB";
        SFH_REQUIRE(invoke_factory() == pak_object());
        SFH_REQUIRE(invoke_data() == external_data_object());
        SFH_REQUIRE(copied_data == (upgraded ? "new credits" : "old credits"));
        SFH_REQUIRE(invoke_data() == external_data_object() && copied_data_calls == 2);
        name_utf8 = "fallback.json";
        SFH_REQUIRE(invoke_data() == external_data_object() && copied_data == "split only");
        invoke_dealloc();

        file_utf8 = "s3_stub.obb";
        SFH_REQUIRE(invoke_factory() == pak_object());
        name_utf8 = "Sorcery3.inkcontent";
        SFH_REQUIRE(invoke_data() == mapped_data_object());
        SFH_REQUIRE(mapped_data == (upgraded ? "new story" : "old story"));
        SFH_REQUIRE(copied_data == (upgraded ? "new table" : "old table"));
        name_utf8 = "Sorcery3.json";
        SFH_REQUIRE(invoke_data() == external_data_object() && no_copy_calls == 1);
        invoke_dealloc();

        file_utf8 = "C:/Sorcery! 4/S4.OBB";
        SFH_REQUIRE(invoke_factory() == pak_object());
        name_utf8 = "credits.html";
        SFH_REQUIRE(invoke_data() == external_data_object() && copied_data == "s4 split");
        invoke_dealloc();

        file_utf8 = "s4_stub.obb";
        SFH_REQUIRE(invoke_factory() == pak_object());
        name_utf8 = "Sorcery4.json";
        SFH_REQUIRE(invoke_data() == external_data_object());
        SFH_REQUIRE(mapped_data == "s4 story" && copied_data == "s4 table");
        SFH_REQUIRE(data_calls == 2 && locale_load_calls == 0);
        gate.disable();
        SFH_REQUIRE(transaction.rollback());
        SFH_REQUIRE(gate.wait_idle(1000));
        observer.retire_after_rollback();
    }
    SFH_REQUIRE(mapped_data == "s4 story");
}

SFH_TEST(pak_route_overlay_reads_compressed_metadata_if_game_zlib_exists) {
    const auto zlib_path = sfh::test::game_directory() / L"zlib1.dll";
    if (!std::filesystem::is_regular_file(zlib_path)) return;
    const auto unload = [](HMODULE module) { FreeLibrary(module); };
    const std::unique_ptr<std::remove_pointer_t<HMODULE>, decltype(unload)> zlib{
        LoadLibraryW(zlib_path.c_str()), unload};
    SFH_REQUIRE(zlib);
    TempLog fixture;
    write_pak(fixture.path(), {{"ui-strings.json", {"\x78\x9c\xab\xae\x05\x00\x01\x75\x00\xf9", 10}, 2, 1}});
    const auto metadata = sfh::read_locale_pak_metadata(
        sfh::open_locale_pak(fixture.path()), "ui-strings.json");
    SFH_REQUIRE(metadata.owner && metadata.bytes.size() == 2);
    SFH_REQUIRE(std::memcmp(metadata.bytes.data(), "{}", 2) == 0);
}

SFH_TEST(pak_route_overlay_caches_credits_and_uses_loose_files_for_unlisted_keys) {
    reset_fake();
    TempLog fixture;
    write_pak(fixture.path(), {{"s1/credits.html", "<p>credits</p>", 14}});
    const auto pak = sfh::open_locale_pak(fixture.path());
    SFH_REQUIRE(pak);
    const auto api = fake_api();
    sfh::RuntimeBridge bridge(api);
    sfh::HookGate gate;
    sfh::LocaleState locale({});
    sfh::PakRouteObserver observer(api, {nullptr, &load_locale}, &locale, nullptr, pak);
    SFH_REQUIRE(observer.prepare(bridge, gate));
    sfh::HookTransaction transaction(api);
    SFH_REQUIRE(observer.stage(transaction));
    transaction.commit();
    gate.enable();
    file_utf8 = "s1.obb";
    SFH_REQUIRE(invoke_factory() == pak_object());
    name_utf8 = "credits.html";
    SFH_REQUIRE(invoke_data() == external_data_object());
    SFH_REQUIRE(invoke_data() == external_data_object());
    SFH_REQUIRE(copied_data == "<p>credits</p>" && copied_data_calls == 1);
    name_utf8 = "FightScenes/ogre.json";
    SFH_REQUIRE(invoke_data() == external_data_object());
    SFH_REQUIRE(loaded_container == "s1" && locale_load_calls == 1);
    SFH_REQUIRE(data_calls == 0);
    gate.disable();
    SFH_REQUIRE(transaction.rollback());
    SFH_REQUIRE(gate.wait_idle(1000));
    observer.retire_after_rollback();
}

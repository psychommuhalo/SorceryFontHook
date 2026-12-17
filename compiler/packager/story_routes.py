from __future__ import annotations

from dataclasses import field
from typing import Mapping, Sequence


EXTRA_TRANSLATION_PATHS = (
    "Sorcery1/credits.csv.json",
    "Sorcery1/map.csv.json",
    "Sorcery2/DiceOpponents/beggarGirl.csv.json",
    "Sorcery2/DiceOpponents/creature.csv.json",
    "Sorcery2/DiceOpponents/flanker.csv.json",
    "Sorcery2/DiceOpponents/innkeeper.csv.json",
    "Sorcery2/DiceOpponents/oldMan.csv.json",
    "Sorcery2/DiceOpponents/redEye.csv.json",
    "Sorcery2/DiceOpponents/sailor.csv.json",
    "Sorcery2/credits.csv.json",
    "Sorcery2/map.csv.json",
    "Sorcery2/savesummary.csv.json",
    "Sorcery2/time_rewind.csv.json",
    "common/dice_help.csv.json",
    "common/dice_monk.csv.json",
)


AUTHORITATIVE_TRANSLATION_PATHS = tuple(sorted((
    "Sorcery1/FightScenes/assassin_extract.csv.json",
    "Sorcery1/FightScenes/boss-goblin_extract.csv.json",
    "Sorcery1/FightScenes/elvin_extract.csv.json",
    "Sorcery1/FightScenes/first-bandit_extract.csv.json",
    "Sorcery1/FightScenes/first-goblin_extract.csv.json",
    "Sorcery1/FightScenes/giant-bat_extract.csv.json",
    "Sorcery1/FightScenes/hill-giant_extract.csv.json",
    "Sorcery1/FightScenes/hilldweller1_extract.csv.json",
    "Sorcery1/FightScenes/hilldweller2_extract.csv.json",
    "Sorcery1/FightScenes/hilldweller3_extract.csv.json",
    "Sorcery1/FightScenes/innkeeper_extract.csv.json",
    "Sorcery1/FightScenes/manticore_extract.csv.json",
    "Sorcery1/FightScenes/ogre_extract.csv.json",
    "Sorcery1/FightScenes/ratbear_extract.csv.json",
    "Sorcery1/FightScenes/roach-pig_extract.csv.json",
    "Sorcery1/FightScenes/second-bandit_extract.csv.json",
    "Sorcery1/FightScenes/second-goblin_extract.csv.json",
    "Sorcery1/FightScenes/serpent_extract.csv.json",
    "Sorcery1/FightScenes/sightmaster-tutorial_extract.csv.json",
    "Sorcery1/FightScenes/sightmaster_extract.csv.json",
    "Sorcery1/FightScenes/skunkbear_extract.csv.json",
    "Sorcery1/FightScenes/third-goblin_extract.csv.json",
    "Sorcery1/FightScenes/troll-guard_extract.csv.json",
    "Sorcery1/FightScenes/werewolf_extract.csv.json",
    "Sorcery1/FightScenes/wolfhound-village_extract.csv.json",
    "Sorcery1/FightScenes/wolfhound_extract.csv.json",
    "Sorcery1/FightScenes/wood-golem_extract.csv.json",
    "Sorcery1/Sorcery1_Localization.csv.json",
    "Sorcery1/Sorcery1_trans.json.json",
    "Sorcery1/inventory_s1.csv.json",
    "Sorcery2/FightScenes/armoured_wolf_extract.csv.json",
    "Sorcery2/FightScenes/barbarian_extract.csv.json",
    "Sorcery2/FightScenes/beggar_tutorial_extract.csv.json",
    "Sorcery2/FightScenes/boat_werewolf_extract.csv.json",
    "Sorcery2/FightScenes/bristle_beast_extract.csv.json",
    "Sorcery2/FightScenes/council_guard_extract.csv.json",
    "Sorcery2/FightScenes/deathwraith_extract.csv.json",
    "Sorcery2/FightScenes/first_black_elf_extract.csv.json",
    "Sorcery2/FightScenes/first_dwarf_extract.csv.json",
    "Sorcery2/FightScenes/flayer_extract.csv.json",
    "Sorcery2/FightScenes/giant_bat_extract.csv.json",
    "Sorcery2/FightScenes/harpy1_extract.csv.json",
    "Sorcery2/FightScenes/harpy2_extract.csv.json",
    "Sorcery2/FightScenes/inn_dwarf_extract.csv.json",
    "Sorcery2/FightScenes/living_corpse_extract.csv.json",
    "Sorcery2/FightScenes/loopable_goblin_extract.csv.json",
    "Sorcery2/FightScenes/mantis_man_extract.csv.json",
    "Sorcery2/FightScenes/mountain_man_extract.csv.json",
    "Sorcery2/FightScenes/ogre_extract.csv.json",
    "Sorcery2/FightScenes/painted_you_extract.csv.json",
    "Sorcery2/FightScenes/poacher_extract.csv.json",
    "Sorcery2/FightScenes/ratbear_extract.csv.json",
    "Sorcery2/FightScenes/second_black_elf_extract.csv.json",
    "Sorcery2/FightScenes/second_dwarf_extract.csv.json",
    "Sorcery2/FightScenes/ship_slaver_extract.csv.json",
    "Sorcery2/FightScenes/slime_eater_extract.csv.json",
    "Sorcery2/FightScenes/slum_dweller_extract.csv.json",
    "Sorcery2/FightScenes/sprite_pixie_extract.csv.json",
    "Sorcery2/FightScenes/svinn_chainmaker_extract.csv.json",
    "Sorcery2/FightScenes/temple_snake_extract.csv.json",
    "Sorcery2/FightScenes/thug_extract.csv.json",
    "Sorcery2/FightScenes/vangorn_extract.csv.json",
    "Sorcery2/FightScenes/wolfhound_extract.csv.json",
    "Sorcery2/Sorcery2.csv.json",
    "Sorcery2/inventory_s2.csv.json",
    "common/spellbook.csv.json",
    "common/spirits.csv.json",
    *EXTRA_TRANSLATION_PATHS,
)))


def _body_review_route_for_candidate(
    candidate: object,
    relative_paths: Sequence[str],
) -> str | None:
    """Map one source-only body occurrence to its sole story review route.

    A fresh source occurrence cannot depend on a pre-existing synthetic root:
    that is precisely how a removed root left ``describe_book_one`` with only
    its old leaves.  The source owner plus the top-level namespace is the
    authoritative route split used by the review bridge.  There is no key,
    text, translation, or physical-neighbour fallback here.
    """

    def field(value: object, name: str) -> object:
        return value.get(name) if isinstance(value, Mapping) else getattr(value, name, None)

    owner = field(candidate, "owner")
    identity = field(candidate, "identity")
    pointer = field(identity, "source_pointer")
    if owner not in {"s1", "s2"} or not isinstance(pointer, str):
        return None
    if pointer.startswith("/buildingBlocks/"):
        suffix = "_trans.json.json"
    elif pointer.startswith("/stitches/"):
        suffix = "_Localization.csv.json"
    else:
        return None

    owner_prefix = f"Sorcery{owner[-1]}/"
    story_routes = tuple(
        path
        for path in relative_paths
        if isinstance(path, str)
        and path.startswith(owner_prefix)
        and "/FightScenes/" not in path
        and "/inventory_" not in path
        and path not in EXTRA_TRANSLATION_PATHS
    )
    preferred = tuple(path for path in story_routes if path.endswith(suffix))
    if len(preferred) == 1:
        return preferred[0]
    # Sorcery2 has one combined story route.  Its uniqueness is the route
    # proof for both stitches and BuildingBlocks.
    return story_routes[0] if len(story_routes) == 1 else None

#!/usr/bin/env python3
"""Applies researched priorities to the rotation files that make_rotation.py generated.

make_rotation.py ranks skills by where a guide first uses them. For the builds below, benchmark guides
(Snow Crows, MetaBattle, Hardstuck) publish real priority lists, and the wiki gives the mechanics. This script
rewrites the 'dynamic' block of those files accordingly. Run it after regenerating them:

    python3 tools/tune_builds.py rotations

Sources, read 2026-12-22:
  Dragonhunter  snowcrows.com/builds/raids/guardian/power-dragonhunter-radiance-longbow-greatsword
                metabattle.com/wiki/Build:Dragonhunter_-_Power_DPS, hardstuck.gg/gw2/builds/guardian/power-dragonhunter
  Spellbreaker  snowcrows.com/builds/raids/warrior/power-spellbreaker-hammer-dagger-mace
                metabattle.com/wiki/Build:Spellbreaker_-_Power_DPS
  Luminary      wiki.guildwars2.com (Radiant_Forge, Luminary, Radiant_Armaments),
                snowcrows.com heal-alacrity-luminary, metabattle.com Luminary_-_Alacrity_Support_Healer
"""
import json
import os
import re
import sys


def load(path):
    with open(path, encoding="utf-8") as handle:
        return json.load(handle)


def save(path, data):
    text = json.dumps(data, indent=2)
    text = re.sub(r"\{\n\s+(\"(?:name|skill)\"[^{}]*?)\n\s+\}", lambda m: "{ " + re.sub(r"\s*\n\s*", " ", m.group(1)) + " }", text)
    with open(path, "w", encoding="utf-8") as handle:
        handle.write(text + "\n")


def dragonhunter(rot):
    skills = rot["skills"]
    # Deflecting Shot is in every benchmark priority list; the GuildJen text never mentions it.
    skills.setdefault("longbow_3a", {"name": "Deflecting Shot", "slot": "w3", "set": "longbow", "dyn_cd": 10, "ids": [29630],
                                     "icon": "71415F58F7FF445672ADA1DA7BC12576E7FA557B/1012871.png"})
    # Sword of Justice is an ammunition skill: the API gives 20s per charge; three charges is the wiki's figure.
    skills["sword_of_justice"].update({"charges": 3, "charge_cd": 20, "use_gap": 1})
    skills["sword_of_justice"].pop("dyn_cd", None)
    skills["f1"]["reset_on_kill"] = True  # Renewed Justice (Radiance minor trait)
    # Zealous Blade (in this build): greatsword skills recharge 20% faster.
    for key, seconds in (("greatsword_2a", 6.4), ("greatsword_3a", 8), ("greatsword_4a", 9.6), ("greatsword_5a", 20)):
        skills[key].pop("cd", None)
        skills[key]["dyn_cd"] = seconds
    rot["dynamic"] = {
        "_help": [
            "Snow Crows / Hardstuck priority: Procession of Blades, Spear of Justice (F1), the symbol, the 2 skill, the 3 skill;",
            "fill with auto attacks and the remaining skills; weapon swap after the second symbol / second Leap of Faith.",
            "Not modelled: lining fillers up with Big Game Hunter and the relic buff, and Dragon's Maw for relic upkeep."
        ],
        "start": "longbow",
        "states": {
            "longbow": {
                "filler": "auto_longbow",
                "priority": [
                    {"skill": "procession_of_blades"},
                    {"skill": "f1"},
                    {"skill": "longbow_4a"},
                    {"skill": "longbow_2a"},
                    {"skill": "longbow_3a"},
                    {"skill": "swap", "min_stance_s": 9, "note": "After the second Symbol of Energy"},
                    {"skill": "sword_of_justice"},
                    {"skill": "longbow_5a", "note": "Let the cast finish"},
                ],
            },
            "greatsword": {
                "filler": "auto_greatsword",
                "priority": [
                    {"skill": "procession_of_blades"},
                    {"skill": "f1"},
                    {"skill": "greatsword_4a"},
                    {"skill": "greatsword_2a", "note": "Stand inside the target so the projectiles hit"},
                    {"skill": "greatsword_3a"},
                    {"skill": "swap", "min_stance_s": 9, "note": "After the second Leap of Faith"},
                    {"skill": "greatsword_5a"},
                    {"skill": "sword_of_justice"},
                ],
            },
        },
    }


def spellbreaker(rot):
    skills = rot["skills"]
    skills["hammer_5a"]["resets"] = ["hammer_2a"]  # Backbreaker recharges Fierce Blow (MetaBattle)
    rot["dynamic"] = {
        "_help": [
            "Snow Crows / MetaBattle (Hammer + Dagger/Mace): one burst (F1) per weapon visit. Hammer opens with Earthshaker,",
            "Staggering Blow whenever it is up and before Bull's Charge, Backbreaker then Fierce Blow again.",
            "Dagger/Mace: Crushing Blow, Tremor, Breaching Strike, Disrupting Stab, then auto attacks until the swap.",
            "Not modelled: adrenaline (F1 is offered by recharge alone) and Full Counter, which is reactive."
        ],
        "start": "hammer",
        "states": {
            "hammer": {
                "filler": "auto_hammer",
                "priority": [
                    {"skill": "f1_hammer"},
                    {"skill": "hammer_4a", "note": "Before Bull's Charge when both are up"},
                    {"skill": "bull_s_charge"},
                    {"skill": "hammer_3a"},
                    {"skill": "hammer_2a"},
                    {"skill": "hammer_5a", "note": "Recharges Fierce Blow"},
                    {"skill": "swap", "min_stance_s": 5},
                ],
            },
            "dagger": {
                "filler": "auto_dagger",
                "priority": [
                    {"skill": "dagger_4a"},
                    {"skill": "dagger_5a"},
                    {"skill": "f1_dagger"},
                    {"skill": "dagger_3a"},
                    {"skill": "swap", "min_stance_s": 6},
                    {"skill": "dagger_2a"},
                ],
            },
        },
    }


def heal_luminary(rot):
    skills = rot["skills"]
    # Radiant Forge facts from the wiki and API: the weapons keep their own recharge, and Enter Forge recharges
    # from the exit, 10s or 5s after a visit that used at most one radiant weapon.
    for key, group in (("forge_2a", "hammer"), ("forge_2b", "hammer"), ("forge_3a", "staff"), ("forge_3b", "staff"),
                       ("forge_4a", "sword"), ("forge_4b", "sword"), ("forge_5a", "shield"), ("forge_5b", "shield")):
        skills[key]["group"] = group
    skills["enter_forge"]["cd_short"] = 5
    rot["dynamic"] = {
        "_help": [
            "Support builds enter the Forge whenever it is ready: every radiant weapon equipped gives alacrity.",
            "Order is GuildJen's full combo, 2 2 > 3 3 > 4 4 > 5 5, using whatever has recharged. F1 off cooldown, before the Forge.",
            "Other guides end on the Staff for its healing bonus instead; move forge_3a / forge_3b last for that."
        ],
        "start": "hammer",
        "weave": ["f1"],
        "states": {
            "hammer": {
                "filler": "auto_hammer",
                "priority": [
                    {"skill": "enter_forge", "needs_ready": ["forge_2a"]},
                ],
            },
            "forge": {
                "priority": [
                    {"skill": "forge_2a"},
                    {"skill": "forge_2b", "after": "forge_2a", "within": 8, "chain": True},
                    {"skill": "forge_3a"},
                    {"skill": "forge_3b", "after": "forge_3a", "within": 8, "chain": True},
                    {"skill": "forge_4a"},
                    {"skill": "forge_4b", "after": "forge_4a", "within": 8, "chain": True},
                    {"skill": "forge_5a"},
                    {"skill": "forge_5b", "after": "forge_5a", "within": 8, "chain": True},
                    {"skill": "exit_forge"},
                ],
            },
        },
    }


def spear_luminary(base):
    """Power Luminary with spear and greatsword: the build Snow Crows benchmarks (about 42k). It shares the
    greatsword, Forge, virtue and utility skills with the greatsword / hammer file, so it is derived from that."""
    keep = ("gs", "forge", "enter", "exit", "swap", "f1", "f2", "f3", "effulgent", "piercing", "daring", "heal", "bane")
    skills = {k: dict(v) for k, v in base["skills"].items() if k.startswith(keep)}
    skills["enter"]["to"] = "forge_long"
    skills.update({
        "spear1": {"name": "Daybreaking Slash", "slot": "w1", "set": "spear", "cast": 0.6, "dedupe_ms": 300, "ids": [73055, 72923],
                   "icon": "9CE5430CF8490EAC2512AAC1C8362DD24A65D428/3379124.png"},
        "spear2": {"name": "Helio Rush", "slot": "w2", "set": "spear", "cast": 0.75, "charges": 2, "charge_cd": 8, "use_gap": 2, "ids": [72940],
                   "icon": "E1207948233A0CAC25B25F4B1240773719CC6838/3379125.png"},
        "spear3": {"name": "Gleaming Disc", "slot": "w3", "set": "spear", "cast": 0.75, "dyn_cd": 12, "dedupe_ms": 1500, "ids": [72978],
                   "icon": "0A7A6902DC73F1C8A50907DAAE080A3CA40BC44F/3379127.png"},
        "spear4": {"name": "Solar Storm", "slot": "w4", "set": "spear", "cast": 0.75, "dyn_cd": 15, "dedupe_ms": 4000, "ids": [73094],
                   "icon": "D026ABCF610D6E9615A2F7BDB8716EAFB99AAAFB/3379128.png"},
        "spear5": {"name": "Symbol of Luminance", "slot": "w5", "set": "spear", "cast": 0.5, "dyn_cd": 20, "dedupe_ms": 6000, "ids": [73132],
                   "icon": "0E1E2D69CBC3C0E36217506C6CCB710138035373/3379129.png"},
        "forge1": {"name": "Glaring Burst", "slot": "w1", "set": "forge", "cast": 0.5, "dedupe_ms": 300,
                   "ids": [76572, 76950, 76982, 77058, 78674, 78730], "icon": "7E68406FAAC4FFF878CDD307B257C9D6AECE2935/3680152.png"},
    })

    def steps(keys):
        out = []
        for key in keys:
            end = key.endswith("|")
            step = {"skill": key.rstrip("|")}
            if end:
                step["line_end"] = True
            out.append(step)
        return out

    greatsword = ["gs4", "gs2", "gs3", "enter", "forge2a", "forge2b", "exit", "gs5", "gs2", "gs4", "gs3", "swap|"]
    spear = ["spear3", "spear2", "enter", "forge3", "forge4a", "forge4b", "forge2a", "forge2b", "exit",
             "spear5", "spear2", "spear3", "spear4", "swap|"]
    return {
        "name": "Power Luminary Spear / Greatsword (Snow Crows)",
        "source": "https://snowcrows.com/builds/raids/guardian/power-luminary-spear-greatsword",
        "guide_modified": "Nov 24, 2026",
        "tags": ["Benchmark"],
        "profession": base["profession"],
        "specialization": base["specialization"],
        "weapons": ["spear", "gs"],
        "set_names": {"gs": "Greatsword", "spear": "Spear", "forge": "Radiant Forge"},
        "alerts": {"low_health": base["alerts"]["low_health"],
                   "breakbar": {"text": "BREAK BAR", "skills": ["bane", "gs5", "spear5", "forge2a", "piercing"]}},
        "_help": [
            "Snow Crows' benchmark build (about 42k on the golem), with MetaBattle's rules. Needs Janthir Wilds for the spear.",
            "Greatsword: symbol, Whirling Wrath, Leap, auto attacks, a one-second Forge dip for Dazzling Hammer + Shining Spin,",
            "then Binding Blade, Whirling Wrath, symbol, Leap, swap.",
            "Spear: Gleaming Disc, Helio Rush, then the long Forge visit: 3, 4 4, 2 2, exit;",
            "then Symbol of Luminance, Helio Rush, Gleaming Disc, Solar Storm, swap.",
            "Detonate a light aura (Piercing Stance, else F3) right before entering the Forge on greatsword.",
            "Differs from the benchmark: it opens the long visit on the hammer and fills with five Glaring Bursts. Those",
            "assume quickness (0.5s each); without it each takes over a second, so they are left out here.",
            "MetaBattle's rules, followed by position since the addon cannot see light auras:",
            "  - detonate before entering the Forge on greatsword: Piercing Stance, else F3 (shown on the Enter Forge tile);",
            "  - Piercing Stance after Luminous Staff in the long visit; F3 is otherwise kept back, it only detonates;",
            "  - F1, F2 and Effulgent Stance are held from leaving the Forge on spear until the first Leap of Faith on",
            "    greatsword, so the Leap's aura is not wasted;",
            "  - opener: press F1 and F2 and enter the Forge before the pull, then elite, Staff + Piercing Stance,",
            "    Dazzling Hammer, Shining Spin, exit onto spear. If you start on spear instead, the overlay follows.",
            "Helio Rush has two charges of 8s each (official API); the rotation uses one before and one after the Forge."
        ],
        "skills": skills,
        "dynamic": {
            "start": "prefight",
            "start_weapon": "spear",
            "kit_buff": 77142,
            "set_stance": {"forge": "forge_long"},
            "weave": ["effulgent", "f1", "f2"],
            "weave_hold": {"after_kit_onto": "spear", "until": "gs3"},
            "states": {
                "prefight": {
                    "ordered": True,
                    "priority": [
                        {"skill": "enter", "to": "forge_open", "note": "Before the pull: press F1 and F2, then enter the Forge. Or just start on spear."},
                    ],
                },
                "forge_open": {
                    "ordered": True,
                    "priority": [
                        {"skill": "daring"},
                        {"skill": "forge3", "with": ["piercing"]},
                        {"skill": "forge2a"}, {"skill": "forge2b", "after": "forge2a", "within": 8},
                        {"skill": "exit"},
                    ],
                },
                "spear": {
                    "filler": "spear1",
                    "priority": [
                        {"skill": "spear5", "after": "exit", "in_stance": True, "within": 60, "note": "First after leaving the Forge"},
                        {"skill": "spear3"},
                        {"skill": "spear2", "once": True, "note": "Hold the cursor over the UI to stay in place"},
                        {"skill": "spear4", "after": "exit", "in_stance": True, "within": 60},
                        {"skill": "swap", "after": "exit", "in_stance": True, "within": 60},
                        {"skill": "enter", "to": "forge_long", "needs_ready": ["forge2a"]},
                        {"skill": "swap", "min_stance_s": 14},
                    ],
                },
                "gs": {
                    "filler": "gs1",
                    "priority": [
                        {"skill": "gs5", "after": "exit", "in_stance": True, "within": 60},
                        {"skill": "gs4"},
                        {"skill": "gs2", "note": "Stand inside the target so the projectiles hit"},
                        {"skill": "gs3", "note": "Leap through the symbol for a light aura"},
                        {"skill": "swap", "after": "exit", "in_stance": True, "within": 60},
                        {"skill": "enter", "to": "forge_short", "needs_ready": ["forge2a"], "with_first": ["piercing", "f3"],
                         "note": "Detonate first: Piercing Stance, or F3"},
                        {"skill": "swap", "min_stance_s": 14},
                    ],
                },
                "forge_short": {
                    "priority": [
                        {"skill": "forge2a"},
                        {"skill": "forge2b", "after": "forge2a", "within": 8, "chain": True},
                        {"skill": "exit", "note": "One weapon only: the Forge is back in 5 seconds"},
                    ],
                },
                "forge_long": {
                    "ordered": True,
                    "priority": [
                        {"skill": "forge3", "with": ["piercing"], "note": "Symbol first, so the next skills combo"},
                        {"skill": "daring"},
                        {"skill": "forge4a"}, {"skill": "forge4b", "after": "forge4a", "within": 8},
                        {"skill": "forge2a"}, {"skill": "forge2b", "after": "forge2a", "within": 8, "note": "Always leave on the hammer"},
                        {"skill": "exit"},
                    ],
                },
            },
        },
        "opener": [],
        "loop": steps(greatsword + spear),
    }


def main():
    folder = sys.argv[1] if len(sys.argv) > 1 else "rotations"
    for name, tune in (("power_dragonhunter.json", dragonhunter), ("power_spellbreaker.json", spellbreaker), ("heal_luminary.json", heal_luminary)):
        path = os.path.join(folder, name)
        rot = load(path)
        tune(rot)
        save(path, rot)
        print("tuned", path)
    spear_path = os.path.join(folder, "power_luminary_spear.json")
    save(spear_path, spear_luminary(load(os.path.join(folder, "power_luminary.json"))))
    print("built", spear_path)


if __name__ == "__main__":
    main()

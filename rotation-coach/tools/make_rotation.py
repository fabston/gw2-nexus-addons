#!/usr/bin/env python3
"""Turn a build guide's rotation shorthand into a Rotation Coach rotation file.

Skill names, IDs, icons and recharge times come from the official Guild Wars 2 API.
The result is a starting point: load it in game and check it against the event log.

Example (the GuildJen Power Luminary build):

  python3 tools/make_rotation.py \\
    --name "Power Luminary DPS (GuildJen)" \\
    --source https://guildjen.com/power-luminary-dps-build/ \\
    --code "[&DQEqOhA+US8mDwMB/gAEAV0digBWHTYBZx03AQAAAAAAAAAAAAAAAAAAAAACMgAzAAA=]" \\
    --kit "Forge:enter=77073,exit=76616,1=76572,2=77339,3=76708,4=76924,5=77197" \\
    --rotation rotation.txt -o my_rotation.json

rotation.txt holds the guide's lines, for example:

  Greatsword 4 > 3 > 2 + Effulgent Stance + F1 + F2 > Daring Advance > 5 + F3 > Enter Forge
  Forge 3 > 44 > 22 > Exit > Greatsword 2 > 4 > Swap

What it understands:
  Greatsword 4        weapon name sets the weapon; the number is the skill slot
  Sword/Focus 4       main hand / off hand
  44, 111             the same slot again: the next skill in its chain, or its flip skill
  A + B + C           B and C are pressed during A
  F1 .. F5            profession skills
  Swap                weapon swap
  Enter Forge, Exit   a kit / shroud given with --kit NAME:enter=ID,exit=ID,1=ID,...,5=ID
  Any other text      a skill by name (heal, utility, elite or profession skill)
"""
import argparse
import base64
import json
import re
import struct
import sys
import urllib.request

API = "https://api.guildwars2.com/v2"
PROFESSIONS = {1: "Guardian", 2: "Warrior", 3: "Engineer", 4: "Ranger", 5: "Thief",
               6: "Elementalist", 7: "Mesmer", 8: "Necromancer", 9: "Revenant"}


def api(path):
    with urllib.request.urlopen(API + path, timeout=60) as response:
        return json.load(response)


def fetch_skills(ids, cache):
    missing = sorted(i for i in set(ids) if i and i not in cache)
    for start in range(0, len(missing), 150):
        chunk = missing[start:start + 150]
        for skill in api("/skills?v=latest&ids=" + ",".join(map(str, chunk))):
            cache[skill["id"]] = skill
    return cache


def decode_build(code):
    raw = base64.b64decode(code.strip().strip("[]&"))
    if raw[0] != 0x0D:
        sys.exit("That is not a build template chat code.")
    spec = raw[6]
    palette = [struct.unpack_from("<H", raw, 8 + i * 4)[0] for i in range(5)]
    return raw[1], spec, palette


def recharge(skill):
    for fact in skill.get("facts", []):
        if fact.get("type") == "Recharge":
            return fact.get("value", 0)
    return 0


class Builder:
    def __init__(self, args):
        prof_id, self.spec, palette = decode_build(args.code)
        if prof_id not in PROFESSIONS:
            sys.exit("Unknown profession in the build code.")
        if prof_id == 9:
            print("Note: Revenant utilities depend on the legend; check the heal/utility/elite skills by hand.", file=sys.stderr)
        self.prof_id = prof_id
        self.prof = api("/professions/%s?v=latest" % PROFESSIONS[prof_id])
        self.cache = {}
        by_palette = dict(self.prof.get("skills_by_palette", []))
        self.bar = [by_palette.get(p, 0) for p in palette]  # heal, util1-3, elite
        prof_ids = [s["id"] for s in self.prof.get("skills", [])]
        weapon_ids = [s["id"] for w in self.prof["weapons"].values() for s in w["skills"]]
        fetch_skills(prof_ids + weapon_ids + self.bar, self.cache)
        follow = [s.get(k) for s in list(self.cache.values()) for k in ("flip_skill", "next_chain")]
        fetch_skills([i for i in follow if i], self.cache)
        follow = [s.get(k) for s in list(self.cache.values()) for k in ("flip_skill", "next_chain")]
        fetch_skills([i for i in follow if i], self.cache)

        self.kits = {}
        for spec in args.kit or []:
            name, _, rest = spec.partition(":")
            kit = {k: int(v) for k, v in (pair.split("=") for pair in rest.split(","))}
            self.kits[name.strip().lower()] = kit
            fetch_skills(kit.values(), self.cache)
            fetch_skills([self.cache[i].get("flip_skill") for i in kit.values() if i in self.cache], self.cache)

        self.skills = {}      # key -> definition
        self.context = None   # ("weapon", "Greatsword") or ("kit", "forge")
        self.weapon = None    # last weapon context, to return to after a kit
        self.weapons = []
        self.last = {}        # (context, slot) -> skill id used last, for 44 / 111

    # ---- skill definitions -------------------------------------------------
    def define(self, key, skill_id, slot, group, detect=None, with_cd=False, alias=False):
        skill = self.cache[skill_id]
        ids = [skill_id]
        if group == "instant" or alias:  # the API lists some skills under two IDs
            ids += [s["id"] for s in self.cache.values()
                    if s["name"] == skill["name"] and s["id"] != skill_id and s.get("slot") == skill.get("slot")]
        entry = {"name": skill["name"], "slot": slot, "set": group}
        if with_cd and recharge(skill) >= (3 if slot.startswith("w") else 10):
            entry["cd"] = recharge(skill)
            if slot == "elite":
                entry["announce"] = True
        entry["ids"] = sorted(set(ids))
        if detect:
            entry["detect"] = detect
        entry["icon"] = skill["icon"].split("/file/")[1]
        self.skills.setdefault(key, entry)
        return key

    def weapon_skill(self, slot):
        kind, name = self.context
        index = int(slot)
        if kind == "kit":
            base = self.kits[name].get(str(index))
            group = name
        else:
            main, _, off = name.partition("/")
            weapon = off if (off and index >= 4) else main
            table = next((w for n, w in self.prof["weapons"].items() if n.lower() == weapon.lower()), None)
            if not table:
                sys.exit("This profession has no weapon called '%s'." % weapon)
            base = next((s["id"] for s in table["skills"] if s["slot"] == "Weapon_%d" % index), None)
            group = main.lower()
        if not base:
            sys.exit("No skill %s in %s." % (slot, name))

        # the same slot again right away means the next skill of its chain, or its flip skill
        previous = self.last.get((self.context, index))
        skill_id = base
        if previous:
            nxt = self.cache[previous].get("next_chain") or self.cache[previous].get("flip_skill")
            if nxt and nxt in self.cache:
                skill_id = nxt
        self.last = {(self.context, index): skill_id}
        step = sum(1 for k in self.skills if k.startswith("%s_%d" % (group, index)))
        key = next((k for k, v in self.skills.items() if v["ids"] == [skill_id] and v["set"] == group), None)
        # weapon recharge is tracked so recharging skills can be skipped; kit skills are left out (traits change them)
        return key or self.define("%s_%d%s" % (group, index, "abc"[step] if step < 3 else str(step)), skill_id, "w%d" % index, group, with_cd=(kind == "weapon"))

    def named_skill(self, text):
        wanted = text.strip().lower()
        m = re.fullmatch(r"f([1-7])", wanted)
        if m:
            slot = "Profession_" + m.group(1)
            options = [s for s in self.cache.values() if s.get("slot") == slot and "flip" not in s.get("flags", [])]
            options = [s for s in options if s.get("specialization") == self.spec] or [s for s in options if not s.get("specialization")]
            # some professions have one F skill per weapon (warrior bursts): take the one for the weapon in hand
            if self.context and self.context[0] == "weapon":
                main = self.context[1].partition("/")[0].lower()
                mine = [s for s in options if s.get("weapon_type", "None").lower() == main]
                if mine:
                    key = "f%s_%s" % (m.group(1), main)
                    mine.sort(key=lambda s: (0 if s.get("flip_skill") else 1, s["id"]))
                    return self.define(key, mine[0]["id"], "f" + m.group(1), main, "both", alias=True)
                options = [s for s in options if s.get("weapon_type", "None") == "None"] or options
            # the entry skill is the one that flips into another, not the result
            options.sort(key=lambda s: (0 if s.get("flip_skill") else 1, s["id"]))
            if not options:
                sys.exit("No profession skill for %s." % text)
            return self.define("f" + m.group(1), options[0]["id"], "f" + m.group(1), "instant", "both", True)

        bar_slots = ["heal", "util1", "util2", "util3", "elite"]
        for skill_id, slot in zip(self.bar, bar_slots):
            if skill_id and self.cache[skill_id]["name"].lower() == wanted:
                return self.define(re.sub(r"\W+", "_", wanted), skill_id, slot, "instant", "both", True)
        match = [s for s in self.cache.values() if s["name"].lower() == wanted]
        if match:
            slot = {"Heal": "heal", "Elite": "elite"}.get(match[0].get("slot", ""), "util1")
            print("Note: '%s' is not on the build's skill bar; check its key slot." % text, file=sys.stderr)
            return self.define(re.sub(r"\W+", "_", wanted), match[0]["id"], slot, "instant", "both", True)
        sys.exit("Could not find a skill called '%s'." % text)

    # ---- parsing ------------------------------------------------------------
    def set_weapon(self, name):
        self.context = ("weapon", name)
        self.weapon = name
        group = name.partition("/")[0].lower()
        if group not in self.weapons:
            self.weapons.append(group)

    def part(self, text):
        """One piece of a step (between > and +). Returns a list of skill keys."""
        text = text.strip()
        low = text.lower()
        if not text:
            return []
        if low in ("swap", "weapon swap", "swap weapon", "swap weapons"):
            self.skills.setdefault("swap", {"name": "Weapon Swap", "slot": "swap", "set": "swap", "ids": ["weapon_swap"], "detect": "both", "icon": ""})
            self.last = {}
            other = [w for w in self.weapon_names if w != self.weapon]
            if other:
                self.set_weapon(other[0])
            return ["swap"]

        m = re.fullmatch(r"(enter|exit)(?:\s+(.+))?", low)
        if m and (m.group(2) in self.kits or (m.group(1) == "exit" and not m.group(2))):
            name = m.group(2) or (self.context[1] if self.context and self.context[0] == "kit" else next(iter(self.kits), None))
            if name not in self.kits:
                sys.exit("'%s' needs a --kit definition." % text)
            kit = self.kits[name]
            self.last = {}
            if m.group(1) == "enter":
                self.context = ("kit", name)
                return [self.define("enter_" + name, kit["enter"], "f4", name, "both")]
            if self.weapon:
                self.context = ("weapon", self.weapon)
            return [self.define("exit_" + name, kit["exit"], "f4", name, "both")]

        # a full skill name wins over reading its first word as a weapon ("Sword of Justice")
        if any(sk["name"].lower() == low for sk in self.cache.values()):
            return [self.named_skill(text)]

        # "<weapon or kit> <rest>"
        first, _, rest = text.partition(" ")
        if first.lower() in self.kits:
            self.context = ("kit", first.lower())
            return self.part(rest)
        if any(first.partition("/")[0].lower() == n.lower() for n in self.prof["weapons"]):
            self.set_weapon(first)
            return self.part(rest)

        if re.fullmatch(r"[1-5]+", text):
            if not self.context:
                sys.exit("'%s' has no weapon in front of it." % text)
            return [self.weapon_skill(digit) for digit in text]
        return [self.named_skill(text)]

    def parse(self, lines):
        # weapons named anywhere in the text, so "Swap" knows where it goes
        names = []
        for word in re.findall(r"([A-Za-z]+(?:/[A-Za-z]+)?)\s+(?:[1-5]|F[1-7]\b)", " ".join(lines)):
            if any(word.partition("/")[0].lower() == n.lower() for n in self.prof["weapons"]) and word not in names:
                names.append(word)
        self.weapon_names = names

        steps = []
        for line in lines:
            for token in line.split(">"):
                pieces = token.split("+")
                keys = self.part(pieces[0])
                if not keys:
                    continue
                extras = [k for piece in pieces[1:] for k in self.part(piece)]
                for i, key in enumerate(keys):
                    step = {"skill": key}
                    if extras and i == len(keys) - 1:
                        step["with"] = extras
                    steps.append(step)
            if steps:
                steps[-1]["line_end"] = True  # rows in the addon's full-rotation view follow the guide's lines
        return steps


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--name", required=True, help="rotation name shown in the addon")
    parser.add_argument("--source", default="", help="link to the build guide")
    parser.add_argument("--code", required=True, help="the build's chat code, [&...]")
    parser.add_argument("--rotation", required=True, help="text file with the rotation lines (the opener; also the loop unless --loop is given)")
    parser.add_argument("--loop", help="text file with the lines that repeat after the opener")
    parser.add_argument("--tag", action="append", help="label shown in front of the name, e.g. Fractals")
    parser.add_argument("--kit", action="append", help="NAME:enter=ID,exit=ID,1=ID,...  (kits, shrouds, forges)")
    parser.add_argument("-o", "--output", required=True)
    args = parser.parse_args()

    lines = [l.strip() for l in open(args.rotation, encoding="utf-8") if l.strip() and not l.startswith("#")]
    builder = Builder(args)
    steps = builder.parse(lines)
    loop_steps = steps
    if args.loop:
        loop_lines = [l.strip() for l in open(args.loop, encoding="utf-8") if l.strip() and not l.startswith("#")]
        loop_steps = builder.parse(loop_lines)
        lines = lines + ["(then repeating)"] + loop_lines

    # Where the guide uses a skill again sooner than its base recharge allows, something (a trait, a reset)
    # shortens it. The base number would make the addon skip the second use, so it is not tracked there.
    for sequence in (steps, loop_steps + loop_steps):
        last_seen = {}
        for position, step in enumerate(sequence):
            key = step["skill"]
            cooldown = builder.skills[key].get("cd")
            if cooldown and key in last_seen and (position - last_seen[key]) < cooldown * 0.6:
                del builder.skills[key]["cd"]
                print("Note: %s is used again after %d steps; its %ss recharge is not tracked." %
                      (builder.skills[key]["name"], position - last_seen[key], cooldown), file=sys.stderr)
            last_seen[key] = position

    out = {
        "name": args.name,
        "source": args.source,
        "tags": args.tag or [],
        "profession": builder.prof_id,
        "specialization": builder.spec,
        "weapons": builder.weapons,
        "_generated_from": lines,
        "skills": builder.skills,
        "opener": steps,
        "loop": loop_steps,
    }
    heal = builder.bar[0]
    if heal:
        key = builder.define("heal", heal, "heal", "instant", "both", True)
        out["alerts"] = {"low_health": {"below": 40, "text": "LOW HEALTH", "skills": [key]}}

    text = json.dumps(out, indent=2)
    # one skill / step per line, like the hand-written files
    text = re.sub(r"\{\n\s+(\"(?:name|skill)\"[^{}]*?)\n\s+\}", lambda m: "{ " + re.sub(r"\s*\n\s*", " ", m.group(1)) + " }", text)
    open(args.output, "w", encoding="utf-8").write(text + "\n")
    print("Wrote %s: %d skills, %d steps." % (args.output, len(builder.skills), len(steps)))
    print("Next: copy it to <Guild Wars 2>/addons/RotationCoach/rotations/, press 'Reload rotation files',")
    print("then mark steps you do not always use with \"optional\": true and check casts in the event log.")


if __name__ == "__main__":
    main()

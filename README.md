# Fabston Rotation Coach (Guild Wars 2 / Nexus addon)

An overlay that shows which skill to press next and follows along as you cast.
Ships with four GuildJen fractal builds, shown with a `[Fractals]` label: Power Luminary DPS, Heal DPS Luminary Support,
Power Dragonhunter DPS and Power Spellbreaker DPS. It also ships Snow Crows' benchmark Power Luminary with spear and
greatsword, labelled `[Benchmark]`; pick it in the General tab if you play that weapon set. Only the Power Luminary one was written and reviewed by hand; the other
three were generated from the guide text and need checking in game.

It only displays information. It never presses keys or sends input to the game.

## Install

1. Install [Nexus](https://github.com/RaidcoreGG/Nexus).
2. Install **ArcDPS** and, from the Nexus addon library, **ArcDPS Integration**. This is how the addon learns what you cast.
   Recommended: the **RealTime API** addon (Nexus library). It reports the moment a cast starts, where ArcDPS only reports
   the first hit, plus out-of-range and obstructed casts and changes to your health.
3. Download `RotationCoach.dll` from the [latest release](https://github.com/fabston/gw2-nexus-addons/releases/latest) and copy it into `<Guild Wars 2>/addons/`.
4. In game, open Nexus, go to Addons and load **Fabston Rotation Coach**.

## Use

- Log in on a Luminary. The overlay appears; drag it where you want it, then tick **Lock position** in the addon options.
- The big icon is what to press now. Icons to the right are what comes next. Tiles joined by a `+` are instants to press during the skill before them.
- When a fight ends the rotation goes back to its first step, with a reminder to swap if you ended on the other weapon.
- A `?` on an icon means "only if it is ready" (for example the elite).
- Border colours: blue = Greatsword, orange = Hammer, yellow = Radiant Forge, purple = instants.
- Weapon swap is its own tile: two arrows on a fade from the weapon in hand to the next one, with that weapon's name underneath.
- The rotation restarts a few seconds after you leave combat.
- With more than one rotation for your elite spec, pick one in the General tab; the choice is remembered for that spec.
- Skill keys are read from your Guild Wars 2 key binds. Export them once in game: Options (F11) > Control Options > Export.
  The addon reads the newest export when it loads; **Read keys now** in the options re-reads it. You can also type keys by hand.
- The first pass through the rotation is GuildJen's four-line example exactly. After that it repeats, with the elite,
  Greatsword 5 and Forge 3 marked `?` because they are not always ready or needed.
- **Utility slots are worked out from your key presses.** The game does not tell addons which utility skill is in which slot,
  so the addon watches which utility key you press when a utility skill goes off or is due, and after a couple of times
  moves the skill to that slot (a message says so). The Skill keys tab shows the result and lets you set it by hand.
- **Dynamic mode** (General tab, on by default; all four shipped builds have priorities): the overlay no longer
  follows a fixed list. For the weapon or Forge you are in, it shows the highest-priority skill that is ready and predicts
  what follows. It adapts when you skip a skill or one is recharging, and shows auto attacks while everything recharges.
  Readiness is estimated from your own casts. Turn it off to follow the guide's fixed order step by step.
  The priorities come from research, not from computing damage: wiki and API mechanics, two Snow Crows benchmark logs,
  and the priority lists published by Snow Crows, MetaBattle and Hardstuck (see `rotation-coach/tools/tune_builds.py`
  and the `_help` notes in each rotation file). Things the addon cannot see are not modelled: light auras, boons,
  adrenaline, and real cooldowns.
- **Alacrity and quickness are read from the game** once a boon event on you has been seen: recharges and predicted
  cast times follow them, so estimates are right both alone and in a group.
- **A cast the game refuses** (out of range, obstructed; needs RealTime API) is taken back and shown as a short notice.
- **Break bar prompt:** when one of your hits takes points off a defiance bar, the overlay shows the crowd-control
  skills that are ready. The kind of enemy is remembered, and the next fight against one starts with a reminder.
- **The queue moves when you press the key** of the skill it asks for, and the hit that follows confirms it. A press that
  nothing follows is taken back. The steps shown ahead keep their order.
- **After a fight, the ArcDPS log is checked** (Smart help tab, on by default; ArcDPS must be saving logs, which it does
  for bosses and golems unless told to log everything). The live feed has had no cast starts or weapon swaps since
  September 2026; the log file has. The addon learns skill IDs it lacked, corrects recharges it estimated too long, and
  adds a line to the fight report. The file is only read on your computer.
- **Nexus bar icon:** click to show or hide the overlay; right-click for lock, dynamic mode, restart, the full rotation
  and the last report (Look tab to turn it off).
- **Skill keys are re-read** when the game's bind file changes, without reloading the addon.
- **Instants strip** (Look tab, on by default): every instant of the build has a fixed spot under the row and lights up
  when it is to be pressed, so the row itself never jumps to make room.
- **Timing bar** under the tile to press: it fills while the skill you just used is casting. When it is full, your next
  key press counts.
- **Recharge sweep** like the game's own skill bar, and an optional **large key** on each tile (Look tab).
- **Build by weapon:** where an elite spec has two builds (hammer or spear), three hits with the other build's weapon
  skills switch to it (General tab).
- **Your pace:** the preview learns how long you take from each skill to the next and plans with that.
- **Where it shows:** open world and cities, instances, or both (General tab); position and size can be kept per
  profession (Look tab).
- **Status** at the top of the General tab: green or red for build, ArcDPS, RealTime API, keys, dynamic mode and boons.
  The overlay itself says "fixed order" when dynamic mode is off.
- **Trend:** the fight report shows your in-order percentage over the last fights.
- **Mode per kind of map:** dynamic or fixed order, set separately for open world and for instances (General tab).
- **Instants stay lit until pressed** (up to 20s, while still ready), so there is time to find the key.
- **F4 and weapon swap wait:** when one of them is next and the skill you just pressed has not gone off, the tile is
  greyed with "Wait - let ... go off first". The fight report names skills you cut off this way.
- **As a fight starts**, a line lists long-recharge skills of the rotation that are not ready yet.
- **The fight report opens by itself only after a worse fight** than your recent average (Smart help tab).
- **Guide check:** once a day the build guide's page is loaded and its "last modified" date read; if the guide changed
  after the rotation was made, the status on the General tab says so. The request carries nothing about you. It can be
  switched off on the General tab.
- **What was learned** (Advanced tab): the recharges and your pace per skill, with a button to forget them.
- **In a full group inside an instance** (fractals, raids, strikes), alacrity is assumed until boons are read from the game.
- **Health:** the game does not report your health to addons. The addon watches the hits you take and warns on heavy damage
  in a few seconds. With the RealTime API addon installed and your full health entered (Smart help tab), it also keeps a
  running health estimate and warns when that is low.
- **Smart help** (options tab):
  - Cooldowns are estimated from when you cast. A step whose skill is still recharging is skipped (toggle in Smart help), and tiles show a countdown.
  - When your target dies the rotation restarts at once, on the weapon you are holding, without the skills still recharging.
  - Danger (heavy damage or low estimated health) makes the overlay flash red and suggests your heal. Being downed pauses the rotation.
  - The game does not give addons real cooldowns or enemy break bars, so cooldowns are estimates and there is no break bar prompt.
- **Open build guide** (General tab) opens the build page the rotation is based on.
- **After each fight** a report shows how many steps you hit in order, what you skipped, which instants you forgot,
  where you stalled, and any skill that was never detected (possibly not on your bar).
- **Practice mode** adds a streak counter with your best, and calls out each skipped step.
- **Sounds and screen flash:** beeps for low health, a chime when the elite is ready again, red screen edges while low.
- **Cooldowns learn from you:** when two of your casts are about one recharge apart, that gap replaces the assumed recharge.
  Learned times are kept between sessions. Once the game is seen to report a skill right after its key, only key plus report
  counts as a cast, so a press that did nothing (stunned, out of range) no longer starts a false cooldown. The game never
  reports cooldowns themselves, so these stay estimates.
- **Skill IDs learn from you:** if a cast with an unknown ID starts right after you press the expected skill's key twice,
  the Advanced tab offers to add it to the rotation file. Check the name first; it is a guess from timing.
- Nexus keybinds (unbound by default): toggle overlay, lock, restart rotation, skip step, step back.

## If a cast is not recognised

Open **Event log** (Advanced tab of the addon options) and cast the skill. Each row shows the skill ID the game reported.
If the Result column shows `-`, add that ID to the skill's `"ids"` list in
`<Guild Wars 2>/addons/RotationCoach/rotations/power_luminary.json` and press **Reload rotation files**.
The log also shows health updates, kills and downed state as the addon sees them.

## Change or add rotations

Every `.json` file in `addons/RotationCoach/rotations/` is a rotation. Copy `power_luminary.json`, edit the
`skills`, `opener` and `loop` lists, and set `profession` / `specialization` so it is picked automatically.
The `_help` block at the top of the file explains each field.

With several rotations for the same elite spec, add `"map_types": ["instance"]` (or `open`, `wvw`, `pvp`) or
`"maps": [1234]` to a file and it is picked automatically in those places.

### Generate a rotation from a build guide

`rotation-coach/tools/make_rotation.py` turns a guide's rotation shorthand plus the build's chat code into a rotation file,
looking up names, IDs, icons and recharge times in the official Guild Wars 2 API:

```
python3 tools/make_rotation.py --name "My build" --source <guide link> --code "[&...]" \
  --rotation rotation.txt -o my_build.json
```

The generated file also contains priorities for dynamic mode, derived from the order of the guide's lines.
For the shipped builds, `tools/tune_builds.py` then replaces those derived priorities with researched ones; run it after regenerating.
Run it with `--help` for the shorthand it understands and for `--kit` (shrouds, forges, kits). The output is a starting
point: copy it into the `rotations` folder, mark steps you do not always use as `"optional": true`, and check it in game.

## Build

```
brew install mingw-w64      # once (macOS). Linux: apt install g++-mingw-w64-x86-64 xxd
cd rotation-coach
make                        # -> build/RotationCoach.dll
make test                   # rotation engine tests, run natively
```

## Release an update

Nexus updates the addon from this repo's GitHub releases.

1. Raise the number in `rotation-coach/VERSION` (for example `0.2.0`).
2. Commit and push.
3. Run `make publish` in `rotation-coach/` (needs the GitHub CLI: `brew install gh && gh auth login`).

`make publish` rebuilds, runs the tests and creates the GitHub release `v0.2.0` with the DLL attached.
It stops if there are uncommitted or unpushed changes, or if that version was already released.
Add `NOTES="What changed"` for your own release notes, or `DRY_RUN=1` to check everything without publishing.

Nexus offers the update when the release tag is higher than the installed version.

Vendored libraries (all MIT): Nexus API, Mumble API, ArcDPS API, RealTime API headers, Dear ImGui 1.80, nlohmann/json.

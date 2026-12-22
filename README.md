# Fabston Rotation Coach (Guild Wars 2 / Nexus addon)

An overlay that shows which skill to press next and follows along as you cast.
Ships with one rotation: **Power Luminary DPS** from <https://guildjen.com/power-luminary-dps-build/>.

It only displays information. It never presses keys or sends input to the game.

## Install

1. Install [Nexus](https://github.com/RaidcoreGG/Nexus).
2. Install **ArcDPS** and, from the Nexus addon library, **ArcDPS Integration**. This is how the addon learns what you cast.
   Optional: the **RealTime API** addon gives a second source of cast events.
3. Download `RotationCoach.dll` from the [latest release](https://github.com/fabston/gw2-nexus-addons/releases/latest) and copy it into `<Guild Wars 2>/addons/`.
4. In game, open Nexus, go to Addons and load **Fabston Rotation Coach**.

## Use

- Log in on a Luminary. The overlay appears; drag it where you want it, then tick **Lock position** in the addon options.
- The big icon is what to press now. Icons to the right are what comes next. Small icons under a skill are instants to press during it.
- A `?` on an icon means "only if it is ready" (for example the elite).
- Border colours: blue = Greatsword, orange = Hammer, yellow = Radiant Forge, purple = instants.
- The rotation restarts a few seconds after you leave combat.
- Skill keys are read from your Guild Wars 2 key binds. Export them once in game: Options (F11) > Control Options > Export.
  The addon reads the newest export when it loads; **Read keys now** in the options re-reads it. You can also type keys by hand.
- The first pass through the rotation is GuildJen's four-line example exactly. After that it repeats, with the elite,
  Greatsword 5 and Forge 3 marked `?` because they are not always ready or needed.
- **Smart help** (options tab):
  - Cooldowns are estimated from when you cast. Optional steps drop out while their skill recharges, and instants show a countdown.
  - When your target dies the rotation restarts at once, on the weapon you are holding, without the skills still recharging.
  - Low health makes the overlay flash red and suggests your heal. Being downed pauses the rotation.
  - The game does not give addons real cooldowns or enemy break bars, so cooldowns are estimates and there is no break bar prompt.
- **Open build guide** (General tab) opens the build page the rotation is based on.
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

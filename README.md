# Rotation Coach (Guild Wars 2 / Nexus addon)

An overlay that shows which skill to press next and follows along as you cast.
Ships with one rotation: **Power Luminary DPS** from <https://guildjen.com/power-luminary-dps-build/>.

It only displays information. It never presses keys or sends input to the game.

## Install

1. Install [Nexus](https://github.com/RaidcoreGG/Nexus).
2. Install **ArcDPS** and, from the Nexus addon library, **ArcDPS Integration**. This is how the addon learns what you cast.
   Optional: the **RealTime API** addon gives a second source of cast events.
3. Copy `dist/RotationCoach.dll` into `<Guild Wars 2>/addons/`.
4. In game, open Nexus, go to Addons and load **Rotation Coach**.

## Use

- Log in on a Luminary. The overlay appears; drag it where you want it, then tick **Lock position** in the addon options.
- The big icon is what to press now. Icons to the right are what comes next. Small icons under a skill are instants to press during it.
- A `?` on an icon means "only if it is ready" (for example the elite).
- Border colours: blue = Greatsword, orange = Hammer, yellow = Radiant Forge, purple = instants.
- The rotation restarts a few seconds after you leave combat.
- Set your own skill keys in the options so the labels on the icons match your keyboard.
- Nexus keybinds (unbound by default): toggle overlay, lock, restart rotation, skip step, step back.

## If a cast is not recognised

Open **Event log** from the addon options and cast the skill. Each row shows the skill ID the game reported.
If the Result column shows `-`, add that ID to the skill's `"ids"` list in
`<Guild Wars 2>/addons/RotationCoach/rotations/power_luminary.json` and press **Reload rotation files**.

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
2. Run `make release` in `rotation-coach/`. It rebuilds, runs the tests and puts the DLL in `dist/`.
3. Commit and push, then publish a GitHub release tagged `v0.2.0` with `dist/RotationCoach.dll` attached.

Nexus offers the update when the release tag is higher than the installed version.

Vendored libraries (all MIT): Nexus API, Mumble API, ArcDPS API, RealTime API headers, Dear ImGui 1.80, nlohmann/json.

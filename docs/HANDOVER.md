# Continuing this project

A summary of the work up to 2026-12-26, for another person or another LLM to pick up.
Read `README.md`, `switch/README.md` (install, controls, performance) and `tools/advance/README.md` too.

> **For an LLM:** read this whole file before changing anything. Project documentation is in English.

## What it is

A native port, by static recompilation, of the romhack *FFVI SNES Advance v1.8 Regular* for Switch
consoles that run homebrew. It also runs on macOS, where almost everything is tested. It is built on the
`snesrecomp` and `recomp-ui` submodules; our changes to them are kept in `switch/patches/`.

**Status:** everything planned so far is done and approved on the console. Nothing is pending.

## Design decisions

- Scenery in voxels or with depth, **characters always in 2D**.
- Flat ground: grass, sand and floors are not voxels. Only things with volume are (mountains, trees, buildings).
- **The original look stays available**, with one option in the panel for each part.
- Battle scenery must not repeat like a kaleidoscope past the sides of the old screen.
- Dungeons: relief and edges, with the floor in 2D.
- Spells: **enhance the original**. The game's drawings stay; light, glow, particles and shake are added.
  Damage, timing and sound do not change.
- Characters, places, spells, items and monsters keep their original names; the rest may be translated.
- Battles and maps have to run well on the console.
- Way of working: one stage at a time, tested on a real console before the next one.

## What not to publish

The ROM, any `.nro`, `src/gen/`, saves, side art, graphics taken from the game, and text translated from
the game's script (`lang/ptbr`). The public repository has the code only; without the translation the game
runs in English. Some of these files may exist in the history of a private copy, so never push a private
branch to a public repository: copy the files into a clone of the public one and make a new commit.

## Where things are

| File | What it does |
| --- | --- |
| `src/qol_voxel.c`, `src/voxel_world.c` | voxel world map and the common base of the 3D views |
| `src/qol_field.inc`, `src/field_relief.c` | towns, castles and dungeons |
| `src/field_rock.inc`, `src/field_mouth.inc` | caves and mountains; doors and cave mouths |
| `src/qol_field_fixes.inc` | corrections per map (kind 9 keeps the original map) |
| `src/qol_battle.inc` | battles: capture, stage, and effects past the sides |
| `src/qol_battle_horizon.inc` | how each scenery goes on at the sides |
| `src/qol_battle_spell.inc` | enhanced spells |
| `src/qol_measure.inc` | measuring build (`VOX_MEASURE 1`) |
| `src/qol_menu.c`, `src/qol_play.c`, `src/qol_panels.c` | options panel, extra features and side art |
| `src/qol_lang.c`, `tools/lang/` | translation applied in memory |
| `switch/switch_main.c` | Switch entry point and clocks (`Ff6SwitchPower`) |

Options in `qol.ini`: `Voxel`, `Field3D`, `Battle3D`, `Spells3D`.

## Building

```bash
switch/setup.sh
```
```bash
tools/lang/regen.sh /path/to/rom.sfc
```

Only with the translation sources in `lang/ptbr`:

```bash
python3 tools/lang/build.py /path/to/rom.sfc lang/ptbr lang/ptbr.bin
```

Switch: `switch/build.sh`, then `switch/package.sh ROM`. macOS:

```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release && cmake --build build
```

After changing a submodule, write its patch again with
`git -C snesrecomp diff > switch/patches/snesrecomp-switch.patch` (likewise for `recomp-ui`).
Git showing both submodules as modified is normal.

## Testing on macOS

The scripts in `tools/visual/` play the game by themselves and save frames. They need the ROM and save
states, which are not in the repository: make your own save state inside a battle.

```bash
ROM=/path/to/rom.sfc python3 tools/visual/cast.py test battle.sav 39,43 540 700 4
```

- `cast.py` casts attacks by number and puts the frames on one sheet.
- `cap.sh` records any stretch. `walk.txt` and `original.txt` are the scripts used for comparisons.
- `same.sh` compares two recordings frame by frame. **With the 3D views off, the picture must be identical.**
- `FF6_VOXEL_LIGHT=1` uses the Switch's lighter drawing path. `SNESRECOMP_SCENE_SKIP` imitates skipped frames.
- `switch/test_raster.sh` checks drawing on several cores.

The Ryujinx emulator finds crashes, since it runs the real driver. **It does not measure speed.** The `.nro`
gets no arguments there, so to play a script make a test build whose `src/main.c` passes `--script`, and undo
it afterwards. Use a separate copy of the emulator's folder.

## Facts that took work to find

### Speed on the Switch
- The game simulates one frame per picture shown: slow drawing slows the whole game.
- The fast CPU mode (1785 MHz) holds the GPU at 76 MHz. The 3D world map uses the normal mode with the GPU at
  460 MHz. Battles need the fast CPU and ask for the GPU clock through `clkrst`.
- On cores 0 to 2, threads of equal priority do not take turns. Long jobs need a lower priority.
- The `gpu=` figure in the log covers the 3D scene only.
- While a 3D view is shown the hidden original picture is not painted, which saves a lot of time.

### Maps
- World map at WRAM `7F:0000` (256x256); blocks at `7E:6F50`; current map in `$1F64`.
- Changing `$1F64` alone does not reload the map: hold `$11F6` at 0 while leaving the menu.
- The tile priority bit (`0x2000`) marks the parts of roofs and furniture that cover people.
- BG1 turns between two tile maps (`0x4800` and `0x4C00`) when a door opens.
- The kind of dungeon comes from the property set in `$0524`.

### Battles
- BG2 is the scenery; BG1 and BG3 are spells and messages; OBJ are figures, cursors and numbers.
- The picture may be painted on other threads after the frame: process what was captured only at display time.
- Formation in `$11E0`; monster sizes in `$812F` and `$8130`.
- Magitek armour is a sprite of its own and must be matched to its rider by tile, not by distance.
- The scenery has 8 columns at the left that the game never shows.

### Spells
- Current attack in `$3410`; animations at `$6A2E`, 16 bytes each.
- Numbers: `00-35` spells, `36-50` summons, `55-5C` SwdTech, `5D-64` Blitz, `65-74` dances,
  `82` and up Magitek, Lore and enemies.
- ROM data at `C4:6AC0 + number * 14`: byte 0 target, 1 element, 4 (bit 0) heals, 6 power.
- The effect layer is valid in columns 8 to 247 only. Past them `BatEdge` continues the drawing: patterns over
  the whole height repeat, beams follow their slant, balls and small shapes close.
- Some attacks have a rule of their own by number (Siren `39`, Harvester `68`, Quasar `A0`, rains `A9` and `BE`).
- Odin, Raiden, S. Cross and `DC` use Mode 7 over the whole screen (`BatPlane`).

### Translation
- Tiles `EE`, `EF`, `FE` and `FF` of the small font must stay blank. An accented letter in `EF` showed up as
  letters inside Ultima.
- `ptbr.bin` is a separate file: a text fix needs it copied again, the `.nro` is not enough.
- A save state made inside a battle keeps the old font.

## Not checked

- A whole playthrough, from beginning to end, with the 3D views on.
- Every spell on every scenery and against every boss. Nearly all were seen, on a single scenery.
- Small flaws left: `D6` cuts skulls as they enter from the left, `C4` shows white dashes and `3F` cuts its tail
  as it enters.

## Ideas

- Check the spells on other battle sceneries.
- Translations into other languages: `tools/lang` is made for Portuguese, but the method is general.

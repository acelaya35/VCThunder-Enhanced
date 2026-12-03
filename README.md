# VCThunder Enhanced

*A fork of Mourix's excellent [mourix/VCThunder](https://github.com/mourix/VCThunder) that adds modern graphics to Hydro Thunder's GPU renderer: path-traced lighting, clear water, 3D jungle props, glowing lights, and an in-game menu to tune them. Everything below the [Enhancements](#enhancements) section is the upstream project's, and still applies.*


**VCThunder** is a Midway Quicksilver II Windows host for **Hydro Thunder** (1999) and **Offroad Thunder** (2000), and Midway Graphite host for **Arctic Thunder** (2001) and **Ultimate Arctic Thunder** (2004).

VCThunder is **not an emulator.** The original 32-bit x86 game code runs natively on your CPU, in-process, unmodified. What VCThunder replaces is everything *around* that code:
the Phar Lap ETS kernel becomes real Win32, the Glide 2.53 boundary becomes our own rasteriser, and the cabinet's I/O boards, audio hardware, timebase and NVRAM become host implementations.

This project was originally a personal challenge to see how far Claude Opus 5 could be leveraged to vibe code an application like this, and succeeded far beyond expectations. 
At this point there is a few hundred man hours into this project alongside a handful of testers. The result is these games being playable on a level never seen before.

## Enhancements

Everything here is **Hydro Thunder only**, and the graphics need the **GPU renderer**. They're all on by default except Path Tracing, which is demanding, and the bonus boats and tracks, which keep the arcade's selection until you set them to Always, and are changed in the launcher's graphics page (sliders under **Advanced**), in `vcthunder.ini`'s `[graphics]`, or live with the **F11** menu. [`docs/configuration.md`](docs/configuration.md) covers every key.

| Feature | Setting | What it does |
|---|---|---|
| **Path Tracing** | `traced_shadows` | The game's painted-on shading is replaced with traced light: soft sun shadows from the course, the boats and the props, sky light that tunnels, arches and overhangs block, and light bounced off nearby surfaces. A temporal denoiser (SVGF) keeps it steady. Cut-out textures, like the game's own palms, cast no square shadows. |
| **Enhanced Water** | `water_effects` | The rivers become clear water over a sand-and-boulder riverbed, with caustics, long swells that reflect the sky and the sun, and Fresnel reflections. It's placed in the world from the game's camera, so nothing seams or slides. Waterfalls get falling streaks and foam. Sliders: `water_red`, `water_green`, `water_blue`, and `water_opacity` (lower is more transparent). |
| **Props** | `prop_density` | 3D palm trees and bushes on the grass, ferns, broad-leaved plants and grass tufts as ground cover, boulders on the sand, and six kinds of twisting vine on the rock faces, all moving in a gusting wind. They're drawn out to 7500 units, fade in, cast shadows, and stay fixed to the ground. Palm trunks wear a bark texture the shader generates. Each group (trees, ground cover, boulders, vines) has its own scale and size-variation slider. |
| **Glowing lights** | `glowing_lights` | Boost flames and pickups, ramps, turn signs, checkpoint buoys, and lava geysers and wall cracks glow, and light up what's around them (up to 16 lights a frame). |
| **Your own props and shaders** | `props\`, `shaders\` | Any `.obj` model with a `.png` texture grows on the ground, courses and textures its `prop.txt` names ([`docs/props.md`](docs/props.md)). Any built-in shader can be replaced by your own `.hlsl` or `.cso` ([`docs/shaders.md`](docs/shaders.md)). |
| **Bonus boats** | `bonus_boats` | The four secret boats join the boat select without their codes, as a row along its foot, as on the PC and Dreamcast releases. The wheel, keys and D-pad go round all 13 boats. |
| **Bonus tracks** | `bonus_tracks` | **Catacomb** and **Castle Von Dandy**, the console releases' extra tracks, race in the arcade game, from your own copy of the **PC release's `Hydro.fsd`** (import it like a CHD, below). They join the track select with Hydro Speedway as a BONUS row, with their own pictures, music, loading banners and high-score tables. |
| **Material classes** | — | Each of Hydro's track textures is sorted into water, waterfall, grass, sand, rock or emissive, so the effects above know what they're drawing on. **F10** tints the picture by class, to check it. |

These sit alongside the GPU renderer's other effects: anti-aliasing, bloom, colour grading, ambient occlusion, sun shafts, material lighting, the CRT look, anisotropic filtering and a longer fog distance.

### In-game keys

| Key | Action |
|---|---|
| **F11** | Opens the enhancements menu over the picture. **Up/Down** choose a row, **Left/Right** change it, and each change shows at once. **Save to vcthunder.ini** writes the values; **Undo** puts back the saved ones. **F11** or **Escape** closes it. The game sees no keys while it's open. |
| **F12** | Turns every enhancement off, to compare with the game as it was; press again to turn them back on. The render scale, aspect and widescreen stay. |
| **F10** | Tints each surface by its material class. |
| **F9** | Pauses on the current picture, for screenshots. |

### Game files

The enhancements read what they need, such as the lights' textures, from your own copy of the game at run time. **No game data, CHDs or files pulled from CHDs are included in this repository**, and none may be committed: you must provide your own legally acquired copies.

The bonus tracks need the PC release of Hydro Thunder: press **Import bonus tracks from your PC Hydro.fsd...** on the launcher's Hydro Thunder card and choose its `Hydro.fsd` (or its install folder), or drop either onto `VCThunder.exe`. It is checked and copied into your own `data` folder, and read from there as the game runs; nothing of it is shared.

### Getting the enhanced build

The download link below is upstream's, and its releases don't have these features. Build this fork from source (see [Building from source](#building-from-source)), or use a release from [this fork's releases page](https://github.com/acelaya35/VCThunder-Enhanced/releases) if one has been published.

## Getting started

**Download the latest release** from <https://github.com/mourix/VCThunder/releases>, unzip it
somewhere you can write to (your Documents or Desktop, not Program Files), and run
`VCThunder.exe`. Nothing has to be installed and nothing has to be built.

**You supply the games**, as your own MAME CHDs: put the `.chd` files next to `VCThunder.exe`
and run it, and it imports each game that is not there yet. A `.chd` kept elsewhere: press
**Import...** on a game in the launcher and choose it, or drop it onto `VCThunder.exe`. VCThunder reads
the game straight out of the CHD, checks it is a build it supports (below) before writing
anything, and puts it in the folder beside it. A few seconds later **Play** lights up.

**Ultimate Arctic Thunder** comes from its update CD (`040503_1309.chd`, or its `.cue`/`.bin`),
which is laid over Arctic Thunder, so have Arctic Thunder's CHD too.

## Building from source

Nothing from the games is needed to build: the address tables are committed under `generated/`.
Build from **WSL** or from an **MSYS2 MINGW32** shell, **not from PowerShell or `cmd`**.

```sh
sudo apt install gcc-mingw-w64-i686 make python3   # WSL / Debian / Ubuntu
pacman -S mingw-w64-i686-toolchain make python     # MSYS2, from the MINGW32 shell
make setup                                         # fetch, build, stage run/vcthunder/
run/vcthunder/VCThunder.exe                        # then import your CHDs there
```

`make setup` fetches SDL3 and the two decompressors the CHD importer uses, each checked against
its pinned SHA-256, builds the host, and writes a pack into `run/vcthunder/`.

[`docs/building.md`](docs/building.md) is the long build doc, including the smoke test.  
[`docs/configuration.md`](docs/configuration.md) covers every ini key and the controls the pack ships with.  
[`docs/architecture.md`](docs/architecture.md) explains how the host is put together.

## Supported builds

Every address VCThunder patches is an offset into one exact executable. This host supports exactly four files:

| Title | Build | SHA-256 of the executable |
|---|---|---|
| Hydro Thunder | v01.01b, 1999-02-27 | `a421f5fd4ee0d90f57815975d4a47bb784f2b46d48085e42b422605a029f8e3f` |
| Offroad Thunder | 2000-02-25 | `fa739d0f1a80c6e429ca73fdee04c3d6d6325bb95848cb701114f74bf2a5e9bf` |
| Arctic Thunder | v1.002, 2000-12-18 | `de69623f143a200eee50bb0fde3a7c9d106ff659b55cd02ab67e4e7890763b28` |
| Ultimate Arctic Thunder | v1.9.5.0, 2004-05-03 | `e2ba002abb585079553df678fe8183bd3324598bf4045ad06479c4eafa4dd894` |

The import checks the executable inside a CHD against these before it writes anything, and says which build you have.

## State

**V0.5**, the fifth public release: fullscreen, a launcher for every screen size, tear-free presentation, and the GPU renderer under Wine and Proton.

**Hydro and Offroad playable**: gameplay, controls, audio, NVRAM, windowing, force feedback, and I/O, at a locked 60 fps.

| Title | Released | I/O board | State |
|---|---|---|---|
| **Hydro Thunder** | 1999 | Diego | Playable |
| **Offroad Thunder** | 2000 | MagicBus | Playable |
| **Arctic Thunder** | 2001 | Substitute MagicBus | Playable |
| **Ultimate Arctic Thunder** | 2004 | Substitute MagicBus | Playable |

Link play is an early beta: **only two instances on one machine have ever been linked.** That's it.

### Roadmap

The goal is a **replacement system for the original Quicksilver II / Graphite cabinets**.

Todo:
- **Link play between two machines**: both simulated and real cabinet.
- **Real cabinet IO**: the Diego and MagicBus I/O boards over RS232, and the security relay a real board originates.
- **Real cabinet video**: native 25 kHz to the cabinet's own monitor, at the game's own 512x384 coin-op timing.

## Licensing

Original VCThunder source and documentation are MIT-licensed. See [`LICENSE`](LICENSE).

Three pieces of other people's work are built in, none of them committed here: `make deps` downloads each pinned release and verifies its SHA-256.

- The renderer's GPU backend uses **SDL3**, under the [zlib license](https://github.com/libsdl-org/SDL/blob/main/LICENSE.txt) and © the SDL contributors; `SDL3.dll` ships beside the host binaries.
- The CHD importer uses **zlib**'s inflate, under the [zlib license](https://zlib.net/zlib_license.html), and **7-Zip**'s `LzmaDec.c`, which its author placed in the public domain.

A release's `THIRD-PARTY.txt` carries each notice.

Hydro Thunder, Offroad Thunder, Arctic Thunder, Midway and 3dfx marks belong to their respective owners. This project is unaffiliated with them and exists for preservation and for interoperability with hardware its users own.

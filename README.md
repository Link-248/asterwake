<p align="center"><img src="platform/android/images/asterwake-icon.png" alt="Asterwake's drone on a starfield" width="144"></p>

<h1 align="center">Asterwake</h1>

<p align="center">Play your own Switch and Switch 2 games on Android.<br>
Built and tested on the AYN Thor.</p>

<p align="center"><b><a href="https://github.com/Link-248/asterwake/releases/latest">Download Asterwake</a></b> ·
<a href="#install">Install</a> · <a href="#games">Games</a> · <a href="ASTERWAKE.md">Build</a> · <a href="https://github.com/Link-248/asterwake/releases">All releases</a></p>

<p align="center">
  <a href="https://ko-fi.com/dare_dev"><img src="docs/images/donate.svg" alt="Donate on Ko-fi"></a>
  &nbsp;
  <a href="https://discord.gg/BhS2X5UZ7n"><img src="docs/images/discord.svg" alt="Join Discord"></a><br>
  <sub>Tips go directly to the developer and are optional. They don’t buy builds, features, early access or support.</sub>
</p>

<p align="center"><img src="docs/images/app/home.jpg" alt="Asterwake's Home: recent games on the left, the chosen game with Play and Options on the right" width="560"></p>

> [!NOTE]
> Unofficial and experimental. Not affiliated with Nintendo. No game dumps, firmware, keys or complete translated
> shader libraries are included: use your own dump, made from your own console. [More](docs/players/about.md).

## What is Asterwake?

Asterwake is an Android app that plays the Switch and Switch 2 games you own. You add your own copy of a game, the app
gets it ready on your device, and from then on you start it from Home like any other app.

It isn't a classic emulator that imitates the whole console. The processors in Switch consoles and Android devices speak
the same language, so a game's own code runs directly on your device. Asterwake supplies what the console would
have provided around it: graphics, sound, controls, saves and system services.

## The goal: every game

**We want every Switch and Switch 2 game to work, without game profiles or special setup.** Asterwake is built around how
the consoles work, not around a list of games. When something breaks, we look for the shared cause, so that
one fix can help many games.

In theory, that means any game should work. In practice, each one has to be tested, and we have only tested a small number
so far. Some games won't start yet, or will have wrong graphics, run slowly or stop. A game that isn't on
[our list](#games) isn't blocked, it just hasn't been tested.

**You can help.** Try a game you own and [tell us how it went](https://github.com/Link-248/asterwake/issues/new/choose),
whether it worked or not.

## How it works

1. **Add your game.** Pick the file or folder of your own dump.
2. **Asterwake gets it ready.** It adapts the game's code for Android and translates its graphics programs (shaders) for
   your device's graphics chip, through Vulkan. This happens on your device.
3. **Play.** Anything that was missed is prepared in the background while you play.

## New in 2.0.0

- **A new look.** Home sorts your games into Recent, New, Getting ready and All games, and takes its colours from each
  game's cover. The game pages, settings and in-game menu match, with plainer names and short explanations.
- **You never need a game profile.** Add your game and Asterwake prepares it by itself, even a game or version it has
  never seen. A few games still use settings or small fixes that [come with the app](#games).
- **Prepared before you play.** Asterwake translates the shaders it finds in a game before the first start and builds
  their pipelines ahead where the graphics driver allows it. Anything missed is built in the background while you play.
- **Play while a game updates.** A prepared game stays playable on its old version until the new one is done.
- **Fast or Sharp.** Fast draws a smaller picture and scales it up. Sharp draws the full picture. Most Switch 2 games start
  on Fast and Switch 1 games on Sharp. Your choice for a game always wins.
- **More games draw.** Games that use Vulkan themselves now run, such as Super Mario Galaxy and Super Mario Galaxy 2.

## What you can do with it

- **Bring your games** as NUP, NSP, XCI, NSZ or XCZ files, or from a dump folder, with their updates and DLC.
  Encrypted files need your own console's keys ([details](ASTERWAKE.md#import-an-encrypted-switch-nsp)).
- **Make it yours.** Change picture, frame rate, controls and sound for every game or just one, many of them while you play.
- **Play together on one device.** In games with local co-op, each controller is its own player, and a handheld's built-in
  controls count as one. There is nothing to set up first ([details](wiki/Settings-Controls.md)).
- **Add mods, cheats and Miis.**
- **Use both screens.** On the Thor, the lower screen can show live stats, the game's cover, a companion or another app.
- **Get more from your device** with a choice of [graphics drivers](docs/guides/gpu-drivers.md), a RAM saver, and
  optional frame generation and NPU upscaling.

[See all features](docs/players/features.md)

<p align="center"><img src="docs/images/app/getting-ready.jpg" alt="Getting ready: three games in line, with Resume, Do this first and Only while charging" width="410">
<img src="docs/images/app/game-page.jpg" alt="A game's page with its Picture settings" width="410"></p>

**Experimental**

- **32-bit games.** Asterwake can prepare them, but no real 32-bit game has been tested yet. They may not start, look
  wrong or stop.
- **Ray tracing in Switch 2 games.** Off by default, under a game's **Advanced** settings. No game with ray tracing has been
  tested yet. The picture can be wrong and it can cost a lot of speed.

## Games

### Tested on the Thor

These results come from test builds made in December 2026, not from the final 2.0.0, on a 16 GB AYN Thor (Snapdragon 8 Gen 2,
Adreno 740). None needed its own profile. Most tests cover only the first areas, so later parts of a game may behave differently.

| Game | For | Speed | What was tested |
|---|---|---|---|
| Azure Striker Gunvolt Trilogy | Switch 1 | 60 fps | First stage of the first game. A few shaders were still missing. Saving is not tested |
| Burnout Paradise Remastered | Switch 1 | 60 fps | First areas, 8 minutes in one go |
| DRAGON BALL: Sparking! ZERO | Switch 1 | 60 fps | 30 minutes of battles in six arenas, with nine pauses of 0.1 to 0.2 seconds |
| EVERSPACE | Switch 1 | 30 fps | Two levels |
| Metroid Dread | Switch 1 | 60 fps | First areas, 10 minutes in one go |
| Pokémon Brilliant Diamond | Switch 1 | 30 fps | From the start to Twinleaf Town, saving and loading |
| Pokémon Legends: Z-A | Switch 1 | 30 fps | First areas, no battles yet |
| Pokémon Mystery Dungeon: Rescue Team DX | Switch 1 | 30 fps | First dungeon, 10 minutes in one go |
| STAR WARS: The Force Unleashed | Switch 1 | 60 fps | First level, 9 minutes in one go |
| Super Mario Galaxy and Super Mario Galaxy 2 | Switch 1 | about 60 fps | First areas. Pauses are not measured |
| Mario Kart World | Switch 2 | typically 47 fps, 38 in heavy moments | 30 minutes on eight or more tracks. Brief flashes can appear |
| Metroid Prime 4: Beyond | Switch 2 Edition | 60 fps | 8 minutes of play, saving and loading |
| Red Dead Redemption | Switch 2 | typically 46 fps | 8 minutes of play with a loaded save |
| The Legend of Zelda: Ocarina of Time | Switch 2 | typically 30 fps, 25 in heavy moments | 30 minutes of play. Castle Town is the slowest area. A save from 1.3.4 loads |
| Kirby Air Riders | Switch 2 | typically 27 fps in a race, 22 at the lowest | One race. The game aims for 60, so it runs well below full speed. Two players in split screen: 19 to 27 fps |
| Orbitals | Switch 2 | about 15 to 22 fps | First rooms. See the known problem below |
| PRAGMATA | Switch 2 | about 24 fps on Fast | First areas. See the known problem below |

Asterwake has also been tried on a Pixel 9 Pro, but speed was not measured there. Other devices are untested with 2.0.0
and may behave differently.

### Reported on other phones

Players and contributors reported these on earlier versions. They have not been tested again with 2.0.0.
Most of these games still use settings that come with the app, because we couldn't test them without those. You don't have to add anything.

| Game | Version | Reported result |
|---|---|---|
| Donkey Kong Bananza | update 458752 | 30 fps |
| Fast Fusion | update 262144 | Title, menus and races at about 60 fps |
| Fire Emblem Fortune's Weave | update 131072 | 30 fps |
| Hyrule Warriors: Age of Imprisonment | update 196608 | Menus, cutscenes and the first field at 52 to 56 fps |
| Mario Tennis Fever | update 327680 (1.1.1) | 60 fps with Turnip |
| Pokémon Pokopia | update 655360 (2.0.1) | About 60 fps |
| Splatoon Raiders | update 65536 | Starts, but too slow to play |
| Star Fox | update 131072 | Played from start to finish |
| Super Mario Bros. Wonder - Switch 2 Edition | update 327680 (1.2.1) | Reached a first course at 30 fps |

Your game isn't here? It may work, we just haven't tested it yet. Try it and
[tell us](https://github.com/Link-248/asterwake/issues/new/choose). [Notes for each known game](titles/README.md#games) ·
[Experimental games](docs/guides/experimental-games.md)

### Known problems

- **PRAGMATA** can freeze for up to a second and then continue.
- **Orbitals** is still slow on the Thor, about 15 fps in the first room and 22 further in. White flecks can show near the ceiling.
- **Kirby Air Riders** can be slow and uneven at the start of a race.
- **Local co-op** is slower than playing alone. In Kirby Air Riders it rarely freezes for about a second. Only player one can use the
  device's vibrator. Other players need a controller whose motors Android recognizes.
- **Short pauses** can happen the first time you reach a new area.
- **Snapdragon 8 Elite and Exynos 2400:** 2.0.0 includes changes meant to help with reported graphics
  failures. We don't have these devices, so they are untested.

## Install

**You need**

- Android 13 or newer on a 64-bit ARM device with Vulkan 1.3. Snapdragon (Adreno) devices are the best tested.
- Devices that run Android with 16 KB memory pages aren't supported yet. You don't have to look this up: Asterwake
  tells you before it prepares or starts a game.
- Your own dump of the game.

There is no memory minimum: every game may be prepared and started. RAM saver turns itself on for Switch 2 games on
devices with 12 GB or less. On phones with 8 GB, demanding games can stutter and may still close when memory runs out.

**Steps**

1. Install the [Asterwake APK](https://github.com/Link-248/asterwake/releases/latest).
2. Tap **Add game**, or **+** once you have games, and pick your game's file, or any file inside a dump folder. For a folder, the app asks for file access or
   offers to copy it.
3. Let the game get ready. If the app asks, tap **Prepare**. Large games can take a long time, so keep the device
   charging. You can leave the app or turn the screen off.
4. Tap **Play**.

### Updating from 1.3.4

1. Save and close your game, and let any preparation finish or pause it.
2. Update in the app, or install the new APK over the old one. Don't uninstall first: that deletes the app's saves
   and prepared games.
3. Asterwake then updates your prepared games in the background, which can take hours for large ones. You can keep
   playing them meanwhile. If a game starts with a black screen, wait for its update to finish.

If two versions of a game are prepared, Home shows the newer one. To go back, remove that card and add the older file again.

## Problems

- **Settings › Help › Can this phone run it?** shows what your device is missing and links to the fix.
- In 2.0.4, tap **Report a problem** in the game menu, on a crash notice or on the Prepare screen.
  You can also open **Settings › Help › Report a problem**. Review the details and tap **Send** to open
  a private issue without a GitHub account. Automatic crash reports are off by default.
- To open a [public issue](https://github.com/Link-248/asterwake/issues/new/choose), check the log for personal
  details before attaching it. See [Troubleshooting](docs/guides/troubleshooting.md).

> [!IMPORTANT]
> Download Asterwake only from its [release page](https://github.com/Link-248/asterwake/releases). Nobody from the
> project will ask you for money, keys or game files.

## Guides

[Getting started](docs/guides/getting-started.md) ·
[Storage access](docs/guides/storage-access.md) ·
[Saves](docs/guides/saves.md) ·
[Packs and app updates](docs/guides/packs-and-updates.md) ·
[GPU drivers](docs/guides/gpu-drivers.md) ·
[Troubleshooting](docs/guides/troubleshooting.md) ·
[Experimental games](docs/guides/experimental-games.md) ·
[Mods](wiki/Mods.md)

## Releases

- **[2.0.0](https://github.com/Link-248/asterwake/releases/tag/v2.0.0)** brings the new look, no game profiles to add,
  play during updates, and Fast or Sharp.
- **[1.3.4](https://github.com/Link-248/asterwake/releases/tag/v1.3.4)** improved RAM saver Strong and shader preparation,
  and added per-game GPU diagnostics.

Every earlier version is on the [release page](https://github.com/Link-248/asterwake/releases).

## Contributing

Each game's note says what is known and what is open ([games table](titles/README.md#games)). Working on the code:
[docs/agents](docs/agents/README.md), [platform/android/README.md](platform/android/README.md), and [ASTERWAKE.md](ASTERWAKE.md) for
building and maintaining Asterwake. Report problems and send pull requests on
[Asterwake's issues](https://github.com/Link-248/asterwake/issues).

## Licence and credits

The Android app is **GPL-3.0-or-later** as a whole; the full notices are in [platform/android/NOTICE.md](platform/android/NOTICE.md) and
[third_party](third_party/README.md), and the GPL text in [LICENSE](LICENSE). nxnative's own files keep their MIT
licence ([LICENSE-MIT](LICENSE-MIT)), and other
third-party code keeps its own. Each release's source is tagged with its version.

**Built on** [nxnative](https://github.com/seedds/nxnative) by seedds (MIT), through
[Banana Native](https://git.eden-emu.dev/moceure/BananaNative) and its contributors (listed below).

**Code from:** [Peanuts Native](https://github.com/igawa6/peanuts-native) and [Eden Duo](https://github.com/igawa6/eden-duo)
by igawa6 (with the [companion packages](https://github.com/igawa6/eden-duo-companions)),
[3decker-NX](https://github.com/3decker/3decker-NX) by 3decker,
[ocarina-native](https://github.com/steinpdh/ocarina-native) by steinpdh (the thread that frees graphics objects, written anew),
[Ryujinx](https://github.com/Ryujinx/Ryujinx), [d2r-mobile](https://github.com/jhaizhou-ops/d2r-mobile),
[lsfg-vk](https://lsfg-vk.dev), [Eglantine](https://github.com/djihads80/eglantine),
[switch2mac](https://github.com/azmasm/switch2mac), [Hokkaido](https://github.com/pavelgajdo/Hokkaido),
[Anka Native](https://github.com/EddizEge/AnkaNative), [Swap2-Native](https://github.com/mamcjr/Swap2-Native),
[MacNativeGames](https://github.com/ly05010419/MacNativeGames), [plumber-racer-2](https://github.com/cheemu21/plumber-racer-2),
[nx2android](https://github.com/shirai91/nx2android), [deko3d](https://github.com/devkitPro/deko3d),
[AstralChain-Dynamic-FPS](https://github.com/yogesh1239/AstralChain-Dynamic-FPS), SciresM and Kaphotics (DRPF),
[mkw-recomp](https://github.com/adriadam10/mkw-recomp), Hookshot by NotRexed,
[dkb-pc-recomp](https://github.com/Lucas-blip-png/dkb-pc-recomp), [Recompia](https://github.com/Dittobyte/Recompia),
Qualcomm's [Snapdragon GSR](https://github.com/SnapdragonStudios/snapdragon-gsr), AMD's
[FidelityFX](https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK) and [Mesa](https://gitlab.freedesktop.org/mesa/mesa)
(the bundled Turnip is Asterwake's own [build](platform/android/tools/thor-turnip/universal/build-universal.sh)).

**Bundled libraries:** CPython, Capstone, LZ4, Zstandard, SPIRV-Tools, the .NET runtime, libvpx, dav1d, stb, JSON for
Modern C++, unordered_dense, BC and ASTC decoders, Noto Sans, the Vulkan headers and the
[Bitcount](https://github.com/petrvanblokland/TYPETR-Bitcount) font.

**Findings and formats from:** [kartnative](https://github.com/pahorema/kartnative),
[NX2navi-Trainer](https://github.com/Miragui/NX2navi-Trainer), [Atmosphère](https://github.com/Atmosphere-NX/Atmosphere),
[zbic](https://github.com/kinnay/zbic), [nup](https://github.com/a55uka/nup), [NSP Box](https://github.com/smarkyie/NSP-Box),
[ard-tools](https://github.com/roccodev/ard-tools), [xc3_lib](https://github.com/ScanMountGoat/xc3_lib) and
[FPSLocker Warehouse](https://github.com/masagrator/FPSLocker-Warehouse).
The [nxnative contributors](https://github.com/seedds/nxnative/tree/f89d14ef6ea23aecca34471f5d67f0d0a3f7b006/dm/tools/tests)
and [shirai91](https://github.com/shirai91/nx2android/tree/5d0089634004202e909e46f44c8f9043c62f28c3/tests)
documented shader containers, split programs and their links. Their renderer tests also informed
the checks for attachment masks, texture views and late texture handles. Richard Geldreich's
[LZHAM encoder](https://github.com/richgel999/lzham_codec/tree/d379b1f9121e2197881c61cfc4713c78848bdfe7) supplied independent decoder checks.
The dirty tile layout follows [seedds](https://github.com/seedds/nxnative/blob/f89d14ef6ea23aecca34471f5d67f0d0a3f7b006/dm/gfx/nvn/hle_nvn.c#L6650-L6676),
[notsapinho](https://github.com/notsapinho/nx2native/blob/4d7d7601d84dd9103d620321976f16c7befcdd1e/engine/nvn/api/nvn_small.cpp#L279-L297),
[Dimitris Zervas in Lichii](https://github.com/zortos293/Lichii/blob/1328294732c0905fe72e8a6ee21fc9cb264fc421/src/video_core/nvn_direct/bananative/dm/gfx/nvn/hle_nvn.c#L2614-L2652)
and the [NVN2 trace recorded in swnative](https://github.com/dank33r/swnative/blob/47f2d1d5c8298a562190dd0493da8a4eb18e4626/docs/reference/nvn2.md#L1552).
[Alpine Dev](https://github.com/AlpineBuilds/alpine-releases/releases) pointed out the causes of the Orbitals picture faults: the order of texture IDs, the memory pools and the size of
3D textures.

**Pull requests in 2.0.0:** [Drik0](https://github.com/Drik0) wrote four fixes for how games are prepared and drawn
([94](https://github.com/Link-248/asterwake/pull/94), [99](https://github.com/Link-248/asterwake/pull/99),
[100](https://github.com/Link-248/asterwake/pull/100), [101](https://github.com/Link-248/asterwake/pull/101)).
[geeksville](https://github.com/geeksville) fixed how images move in graphics memory
([109](https://github.com/Link-248/asterwake/pull/109)) and added a test switch for Adreno 8xx phones
([106](https://github.com/Link-248/asterwake/pull/106)).

Thanks to all of them, and to everyone who reported issues or sent pull requests.

<details>
<summary>Upstream contributors</summary>

<!-- contributors:start -->
[1982tito](https://git.eden-emu.dev/1982tito), [aidankinzett](https://git.eden-emu.dev/aidankinzett), [Amost-](https://github.com/Amost-), [blasteryui](https://git.eden-emu.dev/blasteryui), [casual-goon](https://git.eden-emu.dev/casual-goon), [Cer0-D](https://github.com/Cer0-D), [cr1stian](https://git.eden-emu.dev/cr1stian), [dopper](https://git.eden-emu.dev/dopper), [drew2388](https://git.eden-emu.dev/drew2388), [endSly](https://git.eden-emu.dev/endSly), [FrenklinFish](https://git.eden-emu.dev/FrenklinFish), [huahuahuahuahuahuahuahua](https://github.com/huahuahuahuahuahuahuahua), [iH8Ecchi](https://git.eden-emu.dev/iH8Ecchi), [inazuma2k8](https://git.eden-emu.dev/inazuma2k8), [ishtiaq156](https://github.com/ishtiaq156), [ligne12](https://github.com/ligne12), [loganrennick](https://git.eden-emu.dev/loganrennick), [lsmsmx](https://github.com/lsmsmx), [miol7s.h](https://git.eden-emu.dev/miol7s.h), [mleo2003](https://github.com/mleo2003), [MOHAMM3DX](https://git.eden-emu.dev/MOHAMM3DX), [nebadasSwifty](https://git.eden-emu.dev/nebadasSwifty), [nevercholt](https://git.eden-emu.dev/nevercholt), [Omnicrash](https://git.eden-emu.dev/Omnicrash), [P1R4N351](https://git.eden-emu.dev/P1R4N351), [parsifal295](https://github.com/parsifal295), [pyrodonkey](https://git.eden-emu.dev/pyrodonkey), [racerx](https://git.eden-emu.dev/racerx), [Raphix91](https://github.com/Raphix91), [sabogalc](https://git.eden-emu.dev/sabogalc), [ts-miller](https://git.eden-emu.dev/ts-miller), [v0lumehi](https://github.com/v0lumehi), [vscunha](https://git.eden-emu.dev/vscunha), [Wick3dPhant0m](https://git.eden-emu.dev/Wick3dPhant0m), [wraphs](https://git.eden-emu.dev/wraphs)
<!-- contributors:end -->

</details>

Only use games you own. Don't ask for games, keys or dumps.

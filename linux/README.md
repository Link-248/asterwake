# Asterwake on aarch64 Linux (experimental, community / best effort)

Asterwake runs on Snapdragon handhelds with ARM64 (aarch64) Linux and glibc. Build the [host](#build) or the
[AppImage](#appimage) from source. Each game needs its own host, built from its profile in `dm/games/`.
For a supported game, you can reuse an Android pack with a complete shader library or
[prepare a pack on Linux](#preparing-a-pack-on-linux). Linux has no dedicated maintainer.

## Tested

| | |
|---|---|
| Version | 0.3.40 (Mario Kart World race, Mario Tennis Fever, every game's selftest); the other results below are from 0.3.26 |
| Device | AYN Odin 2 Pro (SM8550, Adreno 740, 12 GB RAM, no swap) |
| System | SteamOS-like Ubuntu 26.04 image, kernel 7.2.10, glibc 2.43, system SDL3, Plasma (Wayland) and Steam Game Mode (Gamescope, X11) |
| Driver | Mesa 26.2.7 Turnip (`VK_EXT_map_memory_placed` yes; no mesh shaders, no sparse residency) |
| Games | Mario Kart World 1.8.0 (picture, sound, controls, saves, full races; 30-35 fps average at 720p handheld, start grid 24-29, mid-race 38-53; on 0.3.40 a two-lap race had a median of 35.7 fps); Donkey Kong Bananza, update 458752, with its add-on (boots, intro and menus); Mario Tennis Fever (menus and intro at 60 fps, also on 0.3.40); Star Fox (a few minutes of play, median 58 fps at the game's own 3D resolution) |
| Does not fit yet | The Legend of Zelda: Ocarina of Time 2.0: menus and intros run, but its 3D world needs more memory than the Odin 2 has (no swap): GPU memory climbs past 3-4 GB and the kernel ends the game within minutes, in Game Mode and in Desktop Mode |

## What works and what is missing

Works: the Vulkan replay on Turnip, sound (SDL3 audio, PipeWire), gamepads, touch and rumble (SDL3), saves, `.nup` game
files and their add-ons, the replay's selftest (`--vk-selftest`).

Second screen: a game's companion package (the second-screen page the Android app shows on a two-screen handheld) on a
handheld whose compositor leases its second panel, see "Second screen" below.

Missing: H.264 / AAC (no AMediaCodec: `linux/shim/shim_media.c` is a stub; Mario Kart World's intros and cutscenes play
without it), motion sensors (SDL3 can read a pad's own gyro, but the Odin 2 Pro's built-in pad exposes none on this image), host
unit tests run on Linux, and the run-time shader layer's builds ("shaders are built while you play", `android/SHADERS.md`): the host
writes the layer's requests (`DM_VK_LAYER`), but on Android the app runs `dm/gfx/tools/shader_layer.py` for them while the game
plays, and nothing on Linux does that yet. So a game prepared on Linux gets the whole shader set, as before 0.3.40 (a pack made
without shaders draws nothing for the shaders it lacks).

## How it works

- The host's sources are compiled as they are, with `__ANDROID__` and `NX_LINUX=1` defined (`linux/host/CMakeLists.txt`),
  against stand-ins for the NDK headers in `linux/shim/include`. Their implementations are in `linux/shim/*.c`:
  - `shim_aaudio.c`: AAudio on SDL3 audio.
  - `shim_window.c`: `ANativeWindow` as a small record of the SDL window.
  - `shim_sys.c`: `__system_property_get`, `pthread_gettid_np`, `mallopt(M_PURGE)` (glibc: `malloc_trim`).
  - `shim_media.c`, `shim_sensor.c`: stubs.
- `linux/host/front_sdl.c` stands in for the Android launcher: SDL3 window, gamepads, touch, rumble, forwarded to the
  functions of `dm/host/android/input_android.h`. On X11 the Vulkan surface is an xcb one on its own connection (sharing
  SDL's Xlib connection with the presenting thread froze or crashed under Gamescope).
- `linux/host/tls_slot.c`: rewritten game code reads its thread slots through `[tpidr_el0 + 0x10]` (Bionic's
  `TLS_SLOT_APP`). With glibc that word is the first thread-local variable of the executable, so the host is an
  executable (not a shared library), this file is linked first, and `main_linux.c` checks the address at start. That is
  why Android packs run unchanged.
- `-Dmain=nx_host_main`: `dm/host/main.c`'s `main` is called by `nxhost_main`; the real `main` is in `main_linux.c`.
- Left out: `dm/host/android/jni_android.c`, libadrenotools (custom GPU drivers).
- Linked as on Android (`android/host/CMakeLists.txt`), as static libraries: the companion runtime (`aw_companion`, C++) and the NX
  container reader (`nxarchive`, `dm/host/nx_image.cpp`; CMake downloads its pinned nxformat source at configure time). A profile's
  `shader_edits.bin` is embedded the same way. The shared host for games without a profile (`nxhost_generic`) is not built.
- Changes to shared files, inside `#ifdef NX_LINUX` (an Android build compiles them out):
  `dm/gfx/vk_android/vka_dev.c` (instance extensions from the front end; display timing off unless asked, below),
  `dm/gfx/vk_android/vka_present.c` (the surface from the front end) and `dm/gfx/vk_android/vka.h`
  (`VKA_SYSTEM_LOADER`, the loader `vka_dev.c` and `vka_readiness.c` open: `libvulkan.so.1`, since a desktop Linux has
  `libvulkan.so` only with its `-dev` package; [rendering.md](../docs/reference/rendering.md), "The aarch64 Linux host
  finds no Vulkan loader on a distribution without the Vulkan -dev package").

## Build

    linux/build.sh <base game title ID>        # e.g. 0400C3F00006E000 → linux/build/<id>/nxhost_<id>

Build the ARM64 host with Docker on x86_64 or ARM64. The [AppImage packaging step](#appimage) runs on x86_64 Linux.
On first use, `linux/common.sh` builds the Ubuntu 24.04 image with clang, lld and the ARM64 libraries. With rootless
Docker or rootless Podman running as `docker`, the container runs as root so its output belongs to the calling user.
The build uses SDL3 from `linux/sysroot/{include/SDL3,lib/libSDL3.so}` if you copied it from the target system.
Otherwise `linux/build-sdl3.sh` builds SDL3 from source (git tag `release-3.4.2`). The first build takes a few minutes.

The handheld needs glibc 2.39 or newer, libSDL3, libxcb, libdrm, libwayland-client, libz and a Vulkan driver with
`VK_EXT_map_memory_placed` (Turnip).

## Run

    nxhost_<id> --vk-selftest [frames]         # the replay's own selftest; NX_HEADLESS=1 for no window
    cd <pack folder> && DM_ROMFS=<game.nup or RomFS folder> DM_SAVE=… DM_TEMP=… DM_ROOT=… DM_AOC_DIR=… \
        HOME=… TMPDIR=… nxhost_<id> <pack folder>

Game settings are the host's `DM_*` variables (`docs/env_switches.tsv`); what the Android launcher sets is in
`GameActivity.java` (720p: `DM_GRAPHICS_SCALE=2 DM_OPMODE=handheld`; RAM saver:
`DM_MEM_FILEBACK=1 DM_MEM_FILEBACK_KINDS=shader,texture`). Linux-only switches: `NX_WINDOW=<w>x<h>` (a window instead of
full screen), `NX_HEADLESS=1` (no window), `NX_NO_WINDOW_OK=1` (go on when no window can be made; by default the host
ends with a `[RED]` line naming the display variables), `NX_VK_DISPLAY_TIMING=1` (below). Quit: close the window, Shift+Esc, or hold Select + Start on a pad for 2 seconds (a handheld's desktop has no keyboard, and a
full-screen window no close button).

## Second screen

On the AYN Thor in Armada's Game Mode, Gamescope shows the game on the top screen and lets Asterwake use the lower
panel (`DSI-1`). After the first game frame, Asterwake opens the companion, fits its page to the panel, rotates it
to match the screen and sends touches to the corresponding points on the page. If the compositor offers no panel,
the game runs in one window and the companion stays closed.

1. Choose a `.dsmod.zip` for your game and build. Check `dualscreen/manifest.json`. If `requires_module` is true,
   the package needs a `linux-aarch64` entry in `module.libraries` and the corresponding native library.
   None of the 28 companion packages in the Asterwake 1.3.0 Android APK includes that library.
2. Unpack the companion manually. The AppImage looks for
   `~/Games/Asterwake/companions/<title ID>/dualscreen/manifest.json`. For a standalone host, set
   `NX_COMPANION` to the folder containing `dualscreen/`.
3. Start the game in Game Mode. The companion opens automatically when the panel is available.

The AppImage reads `~/.config/asterwake/settings.env` and per-game overrides in `~/.config/asterwake/<title ID>.env`.
The standalone host reads the same settings from the environment.

| Setting | Value |
|---|---|
| `NX_COMPANION` | Unpacked package folder |
| `NX_COMPANION_DATA` | Folder for the companion's state, by default `companion-data` beside the save folder |
| `NX_COMPANION_PANEL` | `auto` for the first panel offered (default), a connector such as `DSI-1`, or `0` to disable |
| `NX_COMPANION_TOUCH` | Touchscreen device name, by default `bottom_touchscreen` |

A Game Mode check with Metroid Dread 2.1.0 on the Thor (Armada 20261214, Gamescope 3.17.0, Adreno 740,
Mesa Turnip 26.3.1) covered panel leasing, rotation and simulated touches, including short taps. The game ran at 30 fps
and kept running when a Game Mode restart released the panel. The check did not verify the physical
display by eye or confirm live game data on the page.

Linux does not send companion haptics. The host supplies the first 16 bytes of the game's main build ID.
A native module can match a prefix, but a load plan requiring the full ID can fail to match.

The panel code in `linux/host/companion_panel.c` and `linux/host/drmlease.c` uses
[dslease](third_party/dslease/README.md) (MIT).

## Device notes (docs/reference)

- Gamescope's Vulkan layer and `VK_GOOGLE_display_timing`: [rendering.md](../docs/reference/rendering.md), "Present times
  through Gamescope's layer fault the GPU (Linux)". The host gives no present times unless `NX_VK_DISPLAY_TIMING=1`.
- No swap: [memory.md](../docs/reference/memory.md), "The measured image cache limit with no swap (Linux)". Run with
  `DM_VK_IMG_LIMIT_MB=2300` on a 12 GB device with no swap. A swap file is not a way out on Turnip: it corrupted the
  picture.
- With `DM_VK_PRUNE_MS=3` a texture cache prune does not hold one frame for a second
  ([memory.md](../docs/reference/memory.md), "A texture cache prune that holds one frame for a second").

## Preparing a pack on Linux

On x86_64 or ARM64 Linux, run `linux/tools/linux-pack.sh <game.nup or dump folder>` to rewrite the code and build
the Vulkan shader library with `scripts/pack_android.py`. For a paired NUP, `linux/tools/linux-pack.sh game.nup --program 1`
selects the second edition. Paired editions are experimental.

`linux/tools/linux-pack.sh setup` runs automatically on first use and installs its tools under
`~/.local/share/asterwake/packer` without root. These include a Python environment with Capstone 5, lz4 and zbic,
plus the .NET 10 runtime for the translator in `dm/gfx/tools/dmsh_xlate_bin`. The packer sets `XLATE` to the
`dmsh_xlate-linux` wrapper beside the DLLs. It needs `spirv-val` (SPIRV-Tools) on `PATH`. The launcher finds the
pack in `<title ID>-work/android-pack` beside the game file.

Checked on the Odin 2 with Mario Kart World 1.8.0 (`.nup`): the code modules equal the phone's pack byte
for byte except `sdk`, which carries the two `AddressRegionManager` cuts the 0.3.24 rewriter adds; the pack boots.

`linux/tools/linux-pack.sh lib` (optional, once per source tree) builds the translator as a shared library for this
machine (`libdmsh_xlate.so`, NativeAOT from the phone's project `dm/gfx/tools/dmsh_xlate_android`, `Program.cs`
unchanged) in `<env>/xlate/<source tree digest>/`, with the .NET 10 SDK (pinned below) and clang. Its NuGet packages
(the NativeAOT compiler, the runtime packs, the project's own) are restored into an empty folder first and each checked
against `linux/tools/xlate-nuget.sha512` before anything is built from them. With the library and SPIRV-Tools'
`libSPIRV-Tools-shared.so` a pack runs the shader build's Python half in one worker interpreter per core, up to 12
(`DMSH_VK_PROCS`, as the phone's Prepare does); without them, in one interpreter, whose threads share one core. Fedora
ships the SPIRV-Tools library in `spirv-tools-libs`; Debian and Ubuntu package only the programs, so build SPIRV-Tools
(the tag of the system's `spirv-val`) and name the library in `SPIRV_VAL`. The shader library is the same byte for byte.
Measured (2026-11-18): on x86_64 with 12 cores, Pokémon Pokopia's whole pack 5 min 28 s instead of 33 min 18 s; on an
Odin 2 (8 cores), Mario Kart World's library 141 s instead of 585 s ([packing.md](../docs/reference/packing.md), "The
Linux packer's shader build runs on about one core"). A new source tree needs `lib` again; until then the packer uses
the program, and its first line says which one it uses.

What setup downloads is pinned at the top of `linux-pack.sh`: the .NET runtime 10.0.15 (linux-arm64 or linux-x64, glibc
only: musl stops setup) and, without `ensurepip`, `get-pip.py` and the pip 26.3 wheel it installs with no index, each checked
against its sha512/sha256 before use; a mismatch stops setup with a `[RED]` line and installs nothing. The Python packages
(capstone 5.0.9, lz4 4.4.5, zbic 1.0.1.post1) are exact versions, wheels only, not hash-checked. An environment that
already has a .NET 10 runtime keeps it (it is not checked again). To bump a pin, change the version and its hash: pip's
from `https://pypi.org/pypi/pip/<version>/json` (and get-pip.py at the same tag of `pypa/get-pip`), .NET's from
`https://builds.dotnet.microsoft.com/dotnet/release-metadata/10.0/releases.json` (`lib`'s SDK 10.0.404 too: the SDK of the
runtime's release).

## AppImage

The releases carry no Linux build: build the AppImage yourself, as below. An AppImage published by anyone else is a
community build, not an official one.

### Building it, step by step

You need an **x86_64 PC running Linux** (the AppImage tool the script downloads is an x86_64 program; the result runs
on the aarch64 handheld) with several GB free and an internet connection.

1. Install the tools. Debian / Ubuntu:

       sudo apt install git curl docker.io librsvg2-bin python3 python3-venv

   Arch / CachyOS: `sudo pacman -S git curl docker librsvg python`. Then let your user run Docker without `sudo`
   and start it: `sudo usermod -aG docker $USER`, `sudo systemctl enable --now docker`, log out and back in.
   `docker run --rm hello-world` must work before you go on.

2. Get the source, on the branch `main` (the one the releases come from):

       git clone https://github.com/Link-248/asterwake.git
       cd asterwake

   For the 1.3.0 release, run `git checkout v1.3.0`.

3. Find the title ID of each game you want: the folder names under `dm/games/` are the game profiles (the first
   comment line of each `game.tsv` names the game). Tested on Linux:

   | Game | Title ID |
   |---|---|
   | Mario Kart World | `0400C3F00006E000` |
   | Donkey Kong Bananza | `040074A01BF12000` |
   | Mario Tennis Fever | `0400D4201C6EA000` |
   | Star Fox | `0400E88025B1A000` |

4. Build, with the title IDs of the games you want in it (one host program per game):

       linux/appimage/build-appimage.sh 0400C3F00006E000 040074A01BF12000

   The first run also builds the Docker image and SDL3, so it takes longer; later runs only rebuild what changed. With no title ID it builds the games already built in `linux/build/`, else Mario Kart World. The result is
   `linux/build/appimage/Asterwake-<version>-aarch64.AppImage`.

5. Copy it to the handheld (a USB stick, `scp`, ...), for example to `~/Games/Asterwake-aarch64.AppImage`, and make
   it executable: `chmod +x ~/Games/Asterwake-aarch64.AppImage`. Open it with a double-click: the game window shows
   each game whose `.nup` it finds in `~/Games` (its name must contain `[<title ID>]`) and offers
   **Prepare** to make its pack there (below). When it is ready, **Add to Steam** puts it in Steam's library for Game Mode
   (see "For Steam (Game Mode)" below).

The handheld needs the [host libraries](#build) and FUSE (`fusermount`). The AppImage includes SDL3.
Install Python 3 with PyQt6 for the game window or use the simpler `zenity` picker. Both can prepare a game.
**Prepare** also needs `curl` and `spirv-val` (Ubuntu / Debian: `spirv-tools`) and downloads, once, about 130 MB of
source plus the .NET 10 runtime into `~/.local/share/asterwake/packer`.

**Prepare** downloads the exact source the AppImage was built from (`<NX_SOURCE_URL>/archive/<commit>.tar.gz`), so the
commit you built must be public there. The default is this repository, which is right for a clone of `main` or a
release tag. If you build from your own commits, push them to your own fork (GitHub or a Forgejo) and build with
`NX_SOURCE_URL=https://github.com/<you>/asterwake linux/appimage/build-appimage.sh ...`; else Prepare stops
with a download error (an existing pack still plays).

A new release can change the shader chain (`DMSH_VK_CHAIN`). The host still plays a pack's library of another version
when its ABI (`DMSH_VK_ABI`) is the host's, but the launcher shows such a pack as **Needs preparing again**, unless
the two versions are a row of `dm/gfx/vk_android/vka_known_transitions.tsv` (an update upstream checked to change
nothing visible; [android/SHADERS.md](../android/SHADERS.md), "Known transitions"). The AppImage carries that table, and
the launcher then shows the pack as **Ready to play** ("Shaders: version …, kept for …"). It reads the library's header
for that: the version, the game and the ABI. Nothing in the pack is changed (the APK moves the library to the new
version; the launcher does not), so an older AppImage still plays it too. **Prepare again** makes the new version's
library.

### What the script does

`linux/appimage/build-appimage.sh [title ID ...]` builds `linux/build/appimage/Asterwake-<version>-aarch64.AppImage`
on an x86_64 PC. It includes one host per title ID in `usr/bin`, SDL3 from `build-sdl3.sh` for systems without
`libSDL3.so.0`, and the launcher `AppRun`. It downloads `appimagetool` 1.9.1 and the aarch64 runtime (type2-runtime
20251108) from the AppImage project's GitHub releases on first use, pinned at the top of the script with the sha256 their
release pages list (bump: the version and that hash); the cached files are checked on every run and a mismatch stops the
build. fontTools (for `nintendo_ext.ttf`) is an exact version, a wheel, not hash-checked. It needs `rsvg-convert`.

    Asterwake-aarch64.AppImage <pack folder> [game file (.nup)]
    Asterwake-aarch64.AppImage                    (no argument, from a desktop) a game picker
    Asterwake-aarch64.AppImage --games | --install | --list | --selftest [title ID]

Opened with no argument from a desktop (a double-click, no terminal), it shows the game window (`launcher.py`, PyQt6 from
the system): one card per game found (a pack, a `.nup` named `[<title ID>]`, or both) with what it needs next and the buttons
that apply: **Prepare** (makes the pack from the `.nup`, see below), **Play**, and **Options**, the options of that one game
(`<title ID>.env`). **Settings** holds the options of every game (`settings.env`). Both are lists of choices over the same
keys as `settings.env` (picture, frame rate cap, dynamic resolution and 3D resolution where the game's profile has them
(`drs_ctl`, `scene_arg`: Star Fox's arguments go to the host as `DM_GAME_ARGS_ADD`), frame
generation, overlay, window, RAM saver, CPU policy, Gamescope's layer); saving edits the file in place and keeps its other
lines; **Edit the file...** opens it. Without PyQt6, or with `NX_ZENITY=1`, it shows a picker (zenity) instead: the prepared packs
found under `~/Games` and removable media (`pack.tsv`, 5 levels down) and those added with **Add a pack folder...**
(`~/.config/asterwake/games.list`), and **Settings**, which opens `settings.env`. A game whose `.nup` is not found
asks for it once (`<title ID>.nup` remembers it). Errors show as a dialog there. `--games` prints what the picker
lists; `--install` writes menu entries to `~/.local/share/applications`: `Asterwake` (the picker) and one per game
with a host here, which Steam's **Add a Non-Steam Game** also lists (they carry the `PATH` below already).

Updating from an AppImage of the earlier name: its first start moves `~/.config/banananative`, `~/.local/share/banananative`
and `~/Games/BananaNative` to the `asterwake` names (settings, saves, the pack tools and packs as they are) and leaves a link
at each old place, so Steam shortcuts and an older AppImage still find them. It replaces the earlier menu entries with its own.
**Add to Steam** renames an earlier `<game> (BananaNative)` shortcut to `<game> (Asterwake)` and keeps its artwork and play
time. The governor helper of the earlier name keeps working until `install-governor-helper.sh` is run again, which removes it.

The launcher reads the title ID from the pack's `pack.tsv`, looks for the `.nup` beside the pack or in `~/Games` when
none is given, keeps saves, caches and logs in `~/.local/share/asterwake/<title ID>/` and reads settings from
`~/.config/asterwake/settings.env` and `<title ID>.env` (`KEY=VALUE`; a variable already in the environment wins).
Its defaults: handheld mode at graphics scale 2, the RAM saver, a fixed texture cache limit of 2300 MiB on a system
with no swap and 12 GB or less, texture cache evictions on a 3 ms budget a frame, and Gamescope's Vulkan layer off
(`NX_GAMESCOPE_WSI=1` keeps it).

On Linux handhelds running Armada's `fsr4npud` Hexagon NPU daemon, `DM_VK_NDSR=6` replaces agl's colour-only NDSR
upscaler with zero-copy dma-buf spatial SR (`<= 640x360 -> 1280x720` or `1920x1080` via 2× NPU + scaled unpack, and
`<= 960x540 -> 1920x1080`; `DM_VK_NDSR_NPU_MODEL` selects `balanced`, `hq`, `fast` or `light`, `DM_VK_NDSR_NPU_TONEMAP`
selects `0` direct sqrt default or `1`/`2` bounded HDR). If `fsr4npud` is not running, the Vulkan extensions are absent,
or the scene dimensions have no matching graph, the host allocates no NPU pipelines or worker thread and falls back
immediately to SGSR 1 (`DM_VK_NDSR=4`).

Memory: every game run writes a memory trace beside its log (`<log>.mem`, one line a second: free memory, the game's
memory and GPU memory, reads back from storage). A memory guard stops the game, and says why, when free memory (MemAvailable)
is below `NX_MEM_GUARD_MB` (default 300) **and** the game has drawn no frame for `NX_MEM_GUARD_STALL` seconds (default 20);
`NX_MEM_GUARD_MB=0` turns it off. Both are needed: Mario Kart World races normally with about 100 MiB free (its RAM saver
pages textures through storage) but keeps drawing, while Ocarina of Time's 3D world needed more memory than the Odin 2 has
and the device thrashed with no frame for minutes (once frozen until switched off, once ended by the kernel's OOM killer).

Gamescope's layer and display timing: the layer offers `VK_GOOGLE_display_timing`, and the host gives present times
through it wherever it is offered. On Turnip (Adreno 740 at its full 680 MHz clock; at a 475 MHz cap it worked) that
ended in a GPU fault at the 15th present (kernel: `a6xx_irq gpu fault`, `hangcheck recover`, task `vk-present`, once
a reboot of the device) or in the encoder thread hung inside the driver within seconds. With the same layer and no
present times: four clean runs, one a full race. So the Linux host does not use display timing unless
`NX_VK_DISPLAY_TIMING=1` (`vka_dev.c`), and with that the layer is safe to leave on; the launcher still turns it off by
default because that path has had far more hours and the layer gave no measurable frame rate here.
For Steam (Game Mode): press **Add to Steam** on a game's card in the game window (it is also offered when **Prepare**
ends), or run `Asterwake-aarch64.AppImage --steam [--close-steam] [title ID ...]` (every prepared game when no title ID
is given). It adds a non-Steam game named `<game> (Asterwake)` to Steam's `shortcuts.vdf` for every Steam user here,
with the launch options below already filled in; pressed again it updates that shortcut (after moving the AppImage or the
pack) and keeps its artwork. Steam must be closed while the file is written: the window offers to close it and starts it
again, and in Game Mode it asks you to switch to Desktop Mode. The file as it was is kept as
`shortcuts.vdf.bak-asterwake`. By hand: add the AppImage as a non-Steam game with the launch options
`PATH=/usr/local/bin:/usr/bin:/bin %command% "<pack folder>"`. The `PATH` part matters where Steam starts non-Steam
games without one (seen on a SteamOS-like Ubuntu image): the AppImage runtime then finds no `fusermount` and ends
before the launcher runs, with nothing on screen. The launcher writes each start and the reason it stopped to
`~/.local/share/asterwake/launcher.log`; a host that cannot open a window logs the display environment and ends
(`NX_NO_WINDOW_OK=1` runs on without a picture).

## CPU governor helper

With the `ondemand` governor a core's clock rises only past 95 % load. The host's replay thread waits for the rest of
the frame every frame, shows about 70 % load, and the clock settles near 70 % of its maximum.
`sudo sh linux/tools/install-governor-helper.sh` (also in the AppImage under `usr/share/asterwake/`) installs
`/usr/local/sbin/asterwake-governor` and a sudoers rule for its `on [schedutil|performance]` and `off` only. The
launcher then switches the CPU clusters while a game runs (`NX_GOVERNOR=schedutil`, the default, `performance` or `0`),
and a root watcher the helper leaves behind puts back what they had once no host runs (Steam's "Exit game" kills the
launcher with the game, so the launcher cannot).

Mario Kart World on an Odin 2, one scripted race each, calm scene / start grid with 24 karts: `ondemand` 37 / 24 fps,
`schedutil` 36 / 29, `performance` 45 / 30 from a cool device. `performance` wins for a few minutes; in real play with
the charger in, the hottest CPU sensor reached 95 °C and the frame rate was back near `ondemand`'s, so `schedutil` is
the default. These runs differ in device temperature by more than the governors differ, so treat the ranking as
provisional. `ondemand` with `up_threshold` 60 was no better (33 / 26). The GPU's governor is left alone
(`performance` there: no frame time, only heat). Pinning the replay thread to the fastest core: 2-4 % with `ondemand`,
nothing with `performance`. The kernel here has no `CONFIG_UCLAMP_TASK`, so a per-thread clock floor is not possible.

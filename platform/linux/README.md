# Asterwake on ARM64 Linux

Asterwake runs on Snapdragon handhelds with ARM64 (aarch64) Linux and glibc. Build the [host](#build) or the
[AppImage](#appimage) from source. Each game needs its own host, built from its profile in `titles/`.
For a supported game, you can reuse an Android pack with a complete shader library or
[prepare a pack on Linux](#preparing-a-pack-on-linux). Linux has no dedicated maintainer.

## What works and what is missing

Works: the Vulkan replay on Turnip, sound (SDL3 audio, PipeWire), gamepads, touch and rumble (SDL3), saves, `.nup` game
files and their add-ons, the replay's selftest (`--vk-selftest`).

Second screen: a game's companion package (the second-screen page the Android app shows on a two-screen handheld) on a
handheld whose compositor leases its second panel, see "Second screen" below.

Linux stubs out H.264, AAC and motion sensors in `platform/linux/shim/shim_media.c` and `platform/linux/shim/shim_sensor.c`. The host can record shader requests. Linux has no background service to build them, so prepare the library before playing.

## How it works

- The host's sources are compiled as they are, with `__ANDROID__` and `NX_LINUX=1` defined (`platform/linux/host/CMakeLists.txt`),
  against stand-ins for the NDK headers in `platform/linux/shim/include`. Their implementations are in `platform/linux/shim/*.c`:
  - `shim_aaudio.c`: AAudio on SDL3 audio.
  - `shim_window.c`: `ANativeWindow` as a small record of the SDL window.
  - `shim_sys.c`: `__system_property_get`, `pthread_gettid_np`, `mallopt(M_PURGE)` (glibc: `malloc_trim`).
  - `shim_media.c`, `shim_sensor.c`: stubs.
- `platform/linux/host/front_sdl.c` stands in for the Android launcher: SDL3 window, gamepads, touch, rumble, forwarded to the
  functions of `runtime/input/input_android.h`. On X11 the Vulkan surface is an xcb one on its own connection (sharing
  SDL's Xlib connection with the presenting thread froze or crashed under Gamescope).
- `platform/linux/host/tls_slot.c`: rewritten game code reads its thread slots through `[tpidr_el0 + 0x10]` (Bionic's
  `TLS_SLOT_APP`). With glibc that word is the first thread-local variable of the executable, so the host is an
  executable (not a shared library), this file is linked first, and `main_linux.c` checks the address at start. That is
  why Android packs run unchanged.
- `-Dmain=nx_host_main`: `runtime/shell/main.c`'s `main` is called by `nxhost_main`; the real `main` is in `main_linux.c`.
- Left out: `runtime/shell/jni_android.c`, libadrenotools (custom GPU drivers).
- Linked as on Android (`platform/android/host/CMakeLists.txt`), as static libraries: the companion runtime (`aw_companion`, C++) and the NX
  container reader (`nxarchive`, `runtime/files/nx_image.cpp`; CMake downloads its pinned nxformat source at configure time). A profile's
  `shader_edits.bin` is embedded the same way. The shared host for games without a profile (`nxhost_generic`) is not built.
- Changes to shared files, inside `#ifdef NX_LINUX` (an Android build compiles them out):
  `runtime/vulkan/vka_dev.c` (instance extensions from the front end; display timing off unless asked, below),
  `runtime/vulkan/vka_present.c` (the surface from the front end) and `runtime/vulkan/vka.h`
  (`VKA_SYSTEM_LOADER`, the loader `vka_dev.c` and `vka_readiness.c` open: `libvulkan.so.1`, since a desktop Linux has
  `libvulkan.so` only with its `-dev` package; [rendering.md](../../docs/reference/rendering.md), "The aarch64 Linux host
  finds no Vulkan loader on a distribution without the Vulkan -dev package").

## Build

    sh platform/linux/build.sh 0400C3F00006E000

Build the ARM64 host with Docker on x86_64 or ARM64. The [AppImage packaging step](#appimage) runs on x86_64 Linux.
On first use, `platform/linux/common.sh` builds the Ubuntu 24.04 image with clang, lld and the ARM64 libraries. With rootless
Docker or rootless Podman running as `docker`, the container runs as root so its output belongs to the calling user.
The build uses SDL3 from `platform/linux/sysroot/{include/SDL3,lib/libSDL3.so}` if you copied it from the target system.
Otherwise `platform/linux/build-sdl3.sh` builds SDL3 from source (git tag `release-3.4.2`). The first build takes a few minutes.

The handheld needs glibc 2.39 or newer, libSDL3, libxcb, libdrm, libwayland-client, libz and a Vulkan driver with
`VK_EXT_map_memory_placed` (Turnip).

## Run

For the self-test, run from the directory containing the host. For a game, set `HOST` to the executable and `PACK` to the pack folder. Use absolute paths for both and for the game file or RomFS directory, a test save, temporary files, work root and add-ons.

```sh
    ./nxhost_0400C3F00006E000 --vk-selftest
    cd "$PACK" && DM_ROMFS="$ROMFS" DM_SAVE="$SAVE" DM_TEMP="$TEMP_DIR" DM_ROOT="$ROOT_DIR" DM_AOC_DIR="$AOC" \
        "$HOST" "$PACK"
```

Game settings are the host's `DM_*` variables (`docs/env_switches.tsv`); what the Android launcher sets is in
`GameEnv.java` (720p: `DM_GRAPHICS_SCALE=2 DM_OPMODE=handheld`; RAM saver:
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

Linux does not send companion haptics. The host supplies the first 16 bytes of the game's main build ID.
A native module can match a prefix, but a load plan requiring the full ID can fail to match.

The panel code in `platform/linux/host/companion_panel.c` and `platform/linux/host/drmlease.c` uses
[dslease](third_party/dslease/README.md) (MIT).

## Device notes (docs/reference)

- Gamescope's Vulkan layer and `VK_GOOGLE_display_timing`: [rendering.md](../../docs/reference/rendering.md), "Present times
  through Gamescope's layer fault the GPU (Linux)". The host gives no present times unless `NX_VK_DISPLAY_TIMING=1`.
- No swap: [memory.md](../../docs/reference/memory.md), "The measured image cache limit with no swap (Linux)". Run with
  `DM_VK_IMG_LIMIT_MB=2300` on a 12 GB device with no swap. A swap file is not a way out on Turnip: it corrupted the
  picture.
- With `DM_VK_PRUNE_MS=3` a texture cache prune does not hold one frame for a second
  ([memory.md](../../docs/reference/memory.md), "A texture cache prune that holds one frame for a second").

## Preparing a pack on Linux

On x86_64 or ARM64 Linux, run `platform/linux/tools/linux-pack.sh <game.nup or dump folder>` to rewrite the code and build
the Vulkan shader library with `prepare/pack/pack_android.py`. For a paired NUP, `platform/linux/tools/linux-pack.sh game.nup --program 1`
selects the second edition. Paired editions are experimental.

`platform/linux/tools/linux-pack.sh setup` runs automatically on first use and installs its tools under
`~/.local/share/asterwake/packer` without root. These include a Python environment with Capstone 5, lz4 and zbic,
plus the .NET 10 runtime for the translator in `prepare/shaders/dmsh_xlate_bin`. The packer sets `XLATE` to the
`dmsh_xlate-linux` wrapper beside the DLLs. It needs `spirv-val` (SPIRV-Tools) on `PATH`. The launcher finds the
pack in `<title ID>-work/android-pack` beside the game file.

The optional `lib` command in `platform/linux/tools/linux-pack.sh` builds a NativeAOT translator. Worker interpreters also need the shared SPIRV-Tools library.

## AppImage

Build on x86-64 Linux with Docker, Git, curl, Python 3 with venv and `rsvg-convert`. From a full checkout, pass one base title ID per host.

```sh
sh platform/linux/appimage/build-appimage.sh 0400C3F00006E000 040074A01BF12000
```

The output is `platform/linux/build/appimage/Asterwake-<version>-aarch64.AppImage`. Without arguments the script uses the hosts under `platform/linux/build`, or Mario Kart World if there are none. The launcher needs access to the source commit recorded at build time to prepare games.

The host looks for `shaders/v-<DM_SHADERS_VERSION>/dmsh_vk.lib` in the pack. It can use an older shader library for the same game when `DM_LIBRARY_VERSION` matches. The AppImage launcher compares the shader path in `pack.tsv` with its own version and can ask you to **Prepare again**. See [Versions](../android/SHADERS.md#versions).

### Launcher

Open the AppImage to see the games found by `platform/linux/appimage/launcher.py`. The window uses PyQt6. For a supported game, choose its NUP, then **Prepare** and **Play**. The launcher reads the title ID from `pack.tsv`.

Use **Settings** for all games and **Options** for one title. **Add to Steam** creates or updates a shortcut. Close Steam before changing its shortcuts.

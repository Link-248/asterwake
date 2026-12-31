# Asterwake

Asterwake is an Android player fork of [Banana Native v0.3.51](https://git.eden-emu.dev/moceure/BananaNative). The default APK includes the Android game profiles listed in [gradle.properties](app/gradle.properties). Fresh setups of Ocarina of Time, Mario Kart World and Kirby Air Riders use the general settings. Older packs can keep their own profiles. The fork installs alongside upstream as `dev.asterwake.android` and keeps its own saves and caches.

[**Asterwake 1.3.4**](https://github.com/Link-248/asterwake/releases/tag/v1.3.4) is the signed Android release
`asterwake-1.3.4.apk` (version code 608), built from `v1.3.4`. The [manifest](https://github.com/Link-248/asterwake/releases/download/v1.3.4/asterwake-1.3.4-manifest.json)
identifies the source and records the signing certificate and checksums.

## First launch

Install the APK over your existing copy to preserve app data. Save and close your game first. Let preparation and save backups finish.
In 2.0.0, the app waits to install an update if a game, preparation or save operation is running. **Update not installed** says “A game, a preparation or a save backup is still running. Stop it or let it finish, then retry.” Tap **Retry** when it finishes, or **Cancel**.
Use Settings › **Help** › **Check for updates** to check the selected channel. Stable, Hotfix and Preview all
receive major releases. The [optional NPU 3 package](https://github.com/Link-248/asterwake/releases/tag/npu-3) is separate.

Tap **Add game** or **+** on Home and pick a supported game file or a file inside a dump folder. Android can grant access to a
single NUP in place. For a folder, allow All files access or copy the folder into app storage.
You never need to add a game profile. Preparation starts by itself or asks you to tap **Prepare**. Tap **Play** when ready.
See [Getting started](docs/guides/getting-started.md) and [Storage access](docs/guides/storage-access.md).

A game without an icon of its own gets one from the internet: Asterwake asks tinfoil.media, then api.nlib.cc, for the title ID’s icon (Ocarina of Time uses a fixed IGDB cover), with a fixed User-Agent and no cookies, and keeps it in app storage. A missing icon is looked for again when Home or the game’s page opens, at most every five minutes. Offline, no icon is shown.

### Import an encrypted Switch NSP

Open Settings › **Saves and files** › **Import prod.keys or title.keys** and select your own console’s `prod.keys`. Asterwake keeps a private copy on the device and reuses it for future imports, including after a restart. Use the same row to replace the file.

Tap **Add game** or **+** to select your encrypted game file and follow the import prompts. If a title key is missing,
the app may request your own `title.keys`. Imports write a separate NUP in app storage. For supported NSP, XCI,
NSZ or XCZ updates, the app reuses the original game when accessible or asks you to select the base file.
Allow room for the new NUP and its prepared pack.

### Play and prepare shaders

The game clock waits while the GPU compiles known pipelines. Compatible driver caches reduce the wait on
later launches. A driver update can require another compilation. Ocarina of Time has 5,596 starter recipes.
New combinations discovered during play can still cause slow frames. **Background pipelines** allows some
draws to appear late while their pipelines compile. Passes that write textures used later can still wait.

On the tested Thor, older Ocarina packs with the Adreno 740 Turnip profile use SGSR1, full vegetation and **Uncapped**
in the launcher. The game’s own ceiling is 60 fps.
Actual frame rates vary by scene. Per-game driver selections take priority. See [GPU drivers](docs/guides/gpu-drivers.md) and
[Thor results](README.md#tested-on-the-thor).

## Build

Follow the [Android build prerequisites](platform/android/README.md#build-the-apk). For a local test installation on a Mac,
run these commands from the repository root. Set `WORK` to the absolute path of a dedicated, disposable build
directory outside the checkout. The script deletes its `src`, `py`, `stage` and `build` subdirectories.

```sh
zsh platform/android/ondevice/build.sh "$WORK" all
cd app
./gradlew -PnxApp=local -PnxPackStage="$WORK/stage" apk
```

This produces `app/out/nxnative-android-local.apk` with its own app ID and data. It does not update
the signed app. For a test with the pinned Universal v3 driver, set `NX_THOR_DRIVER` to the ZIP built with
[build-universal.sh](platform/android/tools/thor-turnip/universal/build-universal.sh) before running Gradle.
Gradle verifies the driver digest. Games that draw with OpenGL need Mesa in the APK: set `NX_MESA_GL` (or
`-PnxMesaGl`) to the ZIP built with [mesa-gl/build.sh](platform/android/tools/mesa-gl/build.sh).
See [Mesa licensing](https://docs.mesa3d.org/license.html).

### Official release inputs

The 1.3.4 build uses `-PnxLive=true -PnxVersion=1.3.4 -PnxVersionCode=608 -PnxReleaseKind=major`,
the on-device stage, LSFG and the pinned Universal v3, backup and R3 archives (`-PnxThorDriver`,
`-PnxThorDriverOq` and `-PnxThorDriverR3`). Builds since OpenGL games need `-PnxMesaGl` too. NPU support also uses `-PnxHexagon`, `-PnxFsr4Files`,
`-PnxNpuSupport`, `-PnxNpuSupportUrl`, `-PnxNpuKit` and `-PnxMlfgArch=auto`. See the
[build configuration](app/build.gradle) and [Android notices](platform/android/NOTICE.md).

The release build requires `NX_SIGN_STORE`, `NX_SIGN_ALIAS` and `NX_SIGN_PASS` and checks the signing
certificate against SHA-256 `86c2e8eda842acc227dd09b954921f5f6fdd52f66935470636e8d0b2d280f6b0`.
Keep signing material outside the repository. Android uses the package and signer to identify in-place updates.

For a problem report, turn on Settings › **Advanced** › **Detailed logs** and use the game’s **Files and mods** › **Share a log** after
reproducing the issue. Crash and hang reports can include recent GPU work. See [Troubleshooting](docs/guides/troubleshooting.md).

## Maintain the fork

The original fork point is v0.3.43 (`af1ed5967cfdca16b6908bb738503c6d8b0d101f`). Asterwake 1.0.0 is built from the source tagged `v1.0.0`; Preview 9 from `v0.3.51-aw131`; Preview 8 from `v0.3.51-aw82`. Preview 7 incorporated upstream v0.3.51 (`ba6094da`); the frozen aw52 source is tagged `v0.3.51-aw52` at `ee801b3b50c1fb7fdf22928bdfc2fb080d93d0d6`. The APK is the previously tested signed build, whose embedded build base is `3b39ef63`; the tag preserves the available aw52 working source. This is not a claim that a clean rebuild is byte-for-byte identical. Integrate upstream updates on a separate branch and check the Android build, shader translator compatibility, cold import, and gameplay before updating the player branch. The bundled pipeline recipes describe observed draw states. Keep game dumps, saved games, translated shader libraries, device driver caches, and signing keys outside Git.

# Development

Run commands from the repository root. Use a complete checkout with the game profiles and version files. The examples use Donkey Kong Bananza. To choose another title, use its base title ID from the [games table](../titles/README.md#games).

```sh
export GAME=040074A01BF12000
export DM_GAME="$GAME"
```

## How it works

The Java launcher runs Python and native tools on the phone to prepare a pack. The game process runs the C host and translates NVN commands to Vulkan. The Linux host shares the host and renderer. A Mac can build the APK and run the tests below.

If a tool change alters its output, raise the matching number in `versions.h`. See [Versions](../platform/android/SHADERS.md#versions).


## Build the Android app

Use JDK 17, Gradle compatible with Android Gradle Plugin 8.13.2, Android SDK 36, NDK 28.2.13676358, CMake 3.22.1, Ninja, Python 3 and the .NET 10 SDK. Set `ANDROID_HOME` to the SDK. The NX converter needs Rust and Cargo. The first build downloads dependencies.

On macOS set `WORK` to an absolute path outside the checkout for this build alone. The stage build **deletes and recreates** `src`, `py`, `stage` and `build` inside it.

```sh
export ANDROID_NDK_HOME="$ANDROID_HOME/ndk/28.2.13676358"
rustup target add aarch64-linux-android
zsh platform/android/ondevice/build.sh "${WORK:?Set WORK to a disposable build directory}" all
(cd app && gradle -PnxGames="$GAME" -PnxPackStage="$WORK/stage" apk)
adb install -r app/out/nxnative-android.apk
```

Reuse the stage for launcher edits. Rebuild it when its native tools change. For screen tests only, use `-PnxPackEngine=fake` in place of the stage argument. The simulated packer cannot prepare a playable game.

Use the test app `dev.nxnative.android` and a copy of a save. Start with the [graphics self-test](../platform/android/TESTING.md#test-2-graphics-self-test), then [add a game](../platform/android/TESTING.md#5-add-the-game).

Releases are built on GitHub: [Releasing](releasing.md).

## Build the Linux host

Use Docker on x86-64 or ARM64. The build uses the image named by `NX_CROSS_IMAGE` or builds the default image on first use. Supply SDL3 in `platform/linux/sysroot` or let the build fetch and compile it.

```sh
sh platform/linux/build.sh "$GAME"
```

On the ARM64 Linux target with SDL3 and a Vulkan driver, run the executable from `platform/linux/build/$GAME`.

```sh
./nxhost_040074A01BF12000 --vk-selftest
```

See [Linux](../platform/linux/README.md#run) for paths, game data and window options.

## Tests

On an Apple silicon Mac, use the command line developer tools, Python 3.14 and a JDK with `java` and `javac` on PATH. Install the Python test dependencies in a virtual environment. Run each suite separately.

```sh
python3 -m pip install -r .github/requirements/coverage.txt
make -C runtime/tests GAME="$GAME" run
make -C runtime/vulkan/tests GAME="$GAME" run
python3 tools/run_tests.py
```

The host Makefile generates the profile header. The graphics tests use a renderer stub for NVN. The Python suite includes launcher tests on the JVM; `python3 tools/run_tests.py nup romfs` runs only the files with these words in their names. `./check` runs all of this, the lint and the rules of the architecture, `./check quick` everything but the tests. Check rendering on a device using the [Android test procedure](agents/06-dev-loop.md#checking-a-change-for-android).

## The packing script in detail

[Pack a game](../platform/android/README.md#pack-a-game) covers module keys and the pack layout. [NUP](../platform/android/NUP.md) explains how the host reads a game in place.


## Prewarm lists

See [selected shaders](../platform/android/SHADERS.md#selected-shaders) for translation and [GPU preparation](../platform/android/SHADERS.md#gpu-preparation-for-generated-imports) for the driver cache.

## Frame capture and replay

[Capture a frame on Android](../platform/android/TESTING.md#frame-capture-and-replay-on-the-phone) and compare its replay with the live picture.

## Power

Check [pause and background power](../platform/android/TESTING.md#pause-and-background-power) on the phone.

## IL2CPP method lookup

Use `tools/il2cpp_sym.py` with the matching module and metadata. See [debugging](agents/05-debugging.md#ghidra--objdump).


## Cheats

Check the main build ID before using a cheat. See the [cheat reference](reference/cheats.md).

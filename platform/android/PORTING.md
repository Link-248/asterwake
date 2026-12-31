# The Android host

The launcher loads the C host through the JNI shim in `app/src/main/cpp`. [Build the APK](README.md#build-the-apk) for a phone test. To build a standalone host for replay, set `BUILD` to an empty directory outside the checkout and `ANDROID_NDK_HOME` to the NDK.

```sh
cmake -S platform/android/host -B "$BUILD" -G Ninja \
  -DCMAKE_TOOLCHAIN_FILE="$ANDROID_NDK_HOME/build/cmake/android.toolchain.cmake" \
  -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-33 -DGAME=040074A01BF12000
cmake --build "$BUILD" --target nxreplay
```

## The platform layer

[`plat.h`](../../runtime/base/plat.h) declares the platform interface. [Android](../../runtime/base/plat_android.c) implements it on Bionic. `platform/android/host/macho_asm_to_elf.py` converts the shared assembly for the Android build.

## Thread slots

`prepare/rewrite/patch_nso.py --target android` rewrites guest uses of x18 and thread registers. Guest threads use a slot block reached through Bionic's `TLS_SLOT_APP` at `[tpidr_el0 + 0x10]`.

| Slot | Offset | Value |
|---|---|---|
| K18 | 0 | Guest x18 |
| KTLS | 8 | Guest thread pointer |
| KTLR | 16 | Guest read-only thread pointer |
| KGATE | 24 | Host gate for service calls and counter reads |

The loader checks `TARGET_ANDROID` in the fixups. If another library already owns the thread slot, check the startup log for `TLS_SLOT_APP`. Signal handlers use an alternate stack so a signal frame does not overwrite temporary values below the guest stack pointer.

## Executable memory and the address space

The loader maps rewritten modules, applies relocations and makes code executable. `plat_mem_reserve` reserves the guest address range. Check the logged base, heap, alias and stack ranges before diagnosing a failed Vulkan map.

## Stubs in this build

Look for `UNIMPL` and `[RED]` in the game log. Check which guest call reached the stub and whether the game uses its result. See [reading the log](../../docs/agents/03-bringup.md#reading-the-log).

## The software keyboard

`runtime/services/hle_swkbd.c` handles the keyboard applet. The launcher supplies the text input callback through the [JNI interface](README.md#the-hosts-launcher-interface).

## The NVN → Vulkan replay

The shared NVN code records commands in `runtime/nvn`. The Vulkan renderer in `runtime/vulkan` manages device memory, textures, pipelines, draws, compute and presentation. See [shader lookup](SHADERS.md#delta-updates) and [frame replay](TESTING.md#frame-capture-and-replay-on-the-phone).

## Audio, video and input on Android

- `runtime/media/hle_audio.c` sends audio to AAudio. The device callback can resample and downmix.
- `runtime/media/aac_android.c` and `runtime/media/movie_avc_android.c` use MediaCodec for AAC and H.264.
- `runtime/input/input_android.c` maps controllers, touch and motion. The launcher provides the screen layout and forwards lifecycle events.

## Tests

Run the [host and graphics tests](../../docs/development.md#tests). On the phone, check [Vulkan without a game](TESTING.md#test-2-graphics-self-test), then play with a copied save and check input, sound, pause and resume.

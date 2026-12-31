# Optional Asterwake NPU support

GPU play works without the companion. A game needs it only for NPU Lite or ML frame generation. DSP motion and the device access kit have separate jobs. Keep both generation and NPU off by default.

## Building the pair

Use the same Android SDK, Java 17, signing environment and staged Lite files as the launcher. From the repository root, run `python3 platform/android/npu/build.py "$STAGE" "$OUT/support.apk"` with a new output path. The stage contains `assets` and `jni/arm64-v8a`. The build uses Android 36, Build Tools 36.0.0 and NDK 28.2.13676358.

Pass `-PnxFsr4Files="$STAGE/assets" -PnxNpuSupport="$OUT/support.apk"` to the launcher build instead of `-PnxFsr4Jni`. Keep the existing device kit and generation flags for the features you intend to test. The default for this pair of flags is an offline installer. Adding `-PnxNpuSupportUrl="$URL"` omits the companion APK from the launcher and pins the HTTPS download to the local file's size and SHA-256. Both paths use Android's package installer and require user confirmation.

Use the same signing certificate on both apps. Increase the support manifest version code for each new payload or protocol. The launcher checks the signature, version and enabled service before binding. An older companion can be updated. A newer one is left alone. Use a matched pair when testing.

The game exchanges a socket with the service for each graph. Model loading takes place on a worker. Android hardware buffers are shared across the processes. The launcher keeps the GPU shaders and the companion runs inference. Neither the launcher nor the companion needs to read a game save to set up support.

## Check the pair

1. Start without the companion. Turn on NPU for a game using a regular upscaler. Select Lite and decline installation. Confirm playback on the GPU without a second prompt.
2. Open Asterwake NPU in the same game's settings. Complete Android installation, follow the device access steps if required, and launch without changing the saved choices.
3. Verify the service process, shared buffers and increasing consumed results in a supported scene. An installed APK or a selected option alone does not demonstrate acceleration.
4. Restore the previous game settings and compare the save and controller files. Test ML generation separately with eligible pre-HUD color, motion and depth.

For releases, the companion is the separate, optional [Asterwake NPU](https://github.com/Link-248/asterwake/releases/tag/npu-3) download and is not part of the app's release file. See [the Android notices](../NOTICE.md).

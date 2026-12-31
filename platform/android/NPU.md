# Android NPU setup, upscaling and motion

These options are experimental and take effect when starting a game. The test build runs on arm64 Android 13 or newer, subject to the existing [host and Vulkan requirements](README.md). The firmware, driver, accessible runtime and exact operation determine which workloads run. Device checks apply to the activation helper and DSP safety checks.

## Switching upscalers

Start the game with Lite selected to prepare it. You can then switch away and back during play. If Lite is marked **Next start**, the selection is saved for the next launch and the current upscaler keeps running. **Final screen scaling** can still change independently.

GPU-only builds include the Lite shaders and weights. They omit the NPU menu, NPU timing, runtime and graph packs. The GPU can cost more frame time than SGSR 1. Lite needs a compatible internal render pass. A lower screen resolution alone does not supply one.

## Home and built-in discovery

Open **Home → NPU** beside Settings. The shortcut shows the [chip identity reported by Android](https://developer.android.com/reference/android/os/Build#SOC_MODEL) on wide screens. On narrow screens, open the button for the full name. It does no probing while the library loads. With the game switch on, the same test is available under **Performance → Picture → NPU setup and test**. Open **Home → NPU → Helper apps** to choose a helper for all games. **Built-in only** leaves the app’s driver checks available and disables external handoff. **Other app…** lists installed providers and launcher activities.

- Asterwake queries [Android NNAPI device types](https://developer.android.com/ndk/reference/group/neural-networks) and tries each dedicated accelerator separately. It excludes CPU, GPU, unknown and mixed devices. A check mark means that the selected driver compiled and ran a quantized addition and returned all 256 expected values. A DSP can qualify. The test cannot identify the physical execution unit inside a vendor driver.
- When Android loads the FastRPC library `libcdsprpc.so`, the setup screen shows the direct Qualcomm path even if NNAPI lists no driver. The per-game switch shows what Asterwake will request at launch. Check the game to confirm which processor actually ran.
- On AYN, Asterwake pauses driver tests until it has evidence that the compute DSP is running. A running audio DSP alone is insufficient. **Home → NPU** opens the [setup guide](#ayn-thor-and-odin2-portal) when needed. On other devices, if no driver test passes, select **NPU setup and test** to choose a helper or retry.

Android [deprecated NNAPI in Android 15](https://developer.android.com/ndk/guides/neuralnetworks/migration-guide). A missing driver does not rule out a physical NPU. The driver check works across vendors. FSR 4.1 Lite on HTP and LSFG motion on Hexagon require compatible Qualcomm hardware and firmware.

## Per-game control

In builds with NPU graphics support, open a game's **Performance** tab and switch on **Use NPU for this game**. Builds without NPU graphics omit the Home shortcut and this switch. The three Lite overlay controls require the Lite files. If anything is missing, the switch opens the setup first: Asterwake NPU, then the helper on devices that need one. It stays off if you cancel. Once ready, a game with nothing for the NPU to do is offered FSR 4.1 Lite. New games start with the switch off. A previous choice of NPU upscaling or Hexagon motion keeps the game opted in. Turning the switch off skips activation and leaves GPU upscaling available. Turn it back on to restore your choices. **Reset to defaults** clears the switch and the game’s workload choices.

## Optional inference app

In [builds with a separate companion](npu/README.md), **Asterwake NPU** runs the models for Lite NPU upscaling and ML frame generation on the device. Install it once for all games when prompted. Android asks you to confirm. If you choose **Not now**, you can keep playing on the GPU and retry under **Performance → Picture → Asterwake NPU** with the feature selected.

The **Thor NPU Kit** enables access to the hardware on supported devices. You may need it even after installing Asterwake NPU. SGSR 1, GPU Lite and Hexagon motion do not require the inference app.

## First run

1. Use the separate `dev.nxnative.android.nputest` package. Start with LSFG off. Enable the performance overlay and its FSR 4.1 Lite status item. Measure the game with **Use NPU for this game** off first, then turn it on.
2. In a game's **Performance → Picture**, choose **FSR 4.1 Lite** as the game upscaler. Try **GPU** as the control, then **NPU · Auto**. Auto requests balanced power. **NPU · Burst** requests a higher power setting and may reduce sustained performance. Check the overlay after compilation. Only a displayed NPU time means the renderer recorded a frame using a completed tensor result. It measures inference, excluding the rest of the frame.
3. For a separate frame generation test, supply your own supported `Lossless.dll`. In **Settings → Frame generation**, enable LSFG, select Performance and 2×. Return to the game’s **Performance → Picture** tab and choose **LSFG motion estimation → Hexagon DSP**. The motion selector is hidden while frame generation is off, Quality is selected or FSR 4 ML is in use. The in-game panel identifies GPU or Hexagon motion while generation runs. The FPS overlay shows game FPS → presented FPS. **FG +0 fps** means no extra frames reached presentation in the last sample. A higher presented rate can look smoother even when the game runs more slowly.

### Testing frame generation

For a fixed 2× run use the existing settings `DM_LSFG_TARGET=0` and `DM_LSFG_MULT=2`. Keep the game resolution and frame cap fixed. Check game FPS, presented FPS, uneven gaps and HUD edges separately. Matching rates near the refresh limit are expected. If the log reports a stop during motion, exclude the run from performance comparisons.

FSR 4 ML frame generation is a separate opt-in 2× engine. Turn on frame generation and the per-game NPU switch. **FSR 4 ML** appears for games with a DLSS profile on chips with a bundled graph pair. It needs a 1920×1080 SDR frame with matching pre-HUD colour, depth and motion vectors, Vulkan shared buffers and a working HTP runtime. The DLL belongs to LSFG. FSR 4 ML uses the bundled graphs. While it runs, FSR Lite upscaling stays on the GPU so the image matches the motion and depth of that same frame. Turning off ML generation restores the saved Lite processor choice. Colour-only games such as Ocarina of Time cannot use this engine. Check for extra presented frames in the overlay.

### Comparing low-resolution FSR runs

A [Snapdragon 8 Elite Gen 5 report](https://github.com/Link-248/asterwake/issues/28#issuecomment-7656927093) gives FPS ranges for three scene heights at 1080p output. The report changes the amount of rendering work between runs. To measure the NPU contribution, compare processors at each fixed size.

1. In Ocarina of Time, open **Resolution → Custom** and set the window to **1920×1080**. The prepared scene choices can include **1280×720**, **900×506** and **600×338**. These are menu estimates. The game can round its actual texture sizes. The [profile](../../titles/0400486024DEC000/game.tsv) records 640×360 for the smallest of these scales on one run.
2. Turn off frame generation. Keep the same driver, FPS cap, power mode and game settings. With **FSR 4.1 Lite** selected, compare **GPU** and **NPU · Auto** at each size after restarting and warming up. Use the same route through the forest. Include SGSR 1 as a separate speed and image quality control.
3. The FSR overlay reports the processor and actual input and output dimensions. Exclude mixed, idle or changing-size runs from fixed-size comparisons.
4. Check game FPS, p95 frame time, moving edges and input response. An NPU inference time excludes the GPU passes and data transfers. No hardware gain is assumed at any size.

With the FSR 4.1 Lite NPU selected, the renderer chooses the smaller graph for colour-only input that fits an exact 1280×720 output when the matched 720p pack is present. Other targets keep the 1920×1080 working graph. This leaves the game resolution unchanged. Vulkan and HTP share tensors when the device supports import and ownership transfer. Only shared, colour-only 720p work skips the inference wait. A late result can still cost GPU work. Set `DM_VK_FSR4_720=0`, `DM_VK_FSR4_AHB=0` or `DM_VK_FSR4_ASYNC=0` before launch to disable each optimization for comparisons.


Colour-only FSR normally allows up to 12 ms for the first wait. The motion-aware path allows 2 ms. When the previous NPU job misses that wait, the renderer skips that result. It polls without waiting again, leaves the buffer alone until the worker finishes, then starts fresh history. A reported worker error or mismatched job number stops NPU inference for the session.

## Activation

**Use NPU for this game** requests hardware only for selected workloads. GPU-only launches skip activation. The Home driver check remains available independently.

With compatible motion estimation selected, unguarded devices request a Hexagon session before launch. A failed session disables DSP flow for this launch. A missing flow library has no bearing on QNN upscaling. FSR verifies its own graph. A visible transport, a helper returning or a successful wake test alone does not demonstrate faster gameplay.

**Automatic** also recognizes a single enabled, exported, preinstalled Android activity signed by the system that explicitly handles `dev.asterwake.action.REQUEST_NPU` with the default category. This is an optional Asterwake integration contract. No shipping OEM implementation was verified. The request contains no game data and is sent at most once per known boot. Asterwake rechecks access on return. An ambiguous match never launches. **Built-in only** disables external requests. A manually selected app takes precedence. On guarded hardware, no driver request is made until the compute DSP is known to be running or its hidden state is explicitly confirmed for this boot.

### AYN Thor and Odin2 Portal

The app recognizes **one additional signed helper for two models**. It follows the [Thor NPU Kit device checks](https://github.com/daniel-h-0/thor-npu-kit/blob/d79052e3d63c1874548b0ae1fd4367a62984eb78/app/java/thornpu/app/Device.java). It requires manufacturer `AYN` and model `AYN Thor` or `Odin2 Portal`. Thor Lite and other models are excluded. The separate Kit decides whether a particular firmware is eligible. Asterwake can present Android’s installer for a bundled copy. It sends no privileged commands and leaves security settings to the user.

1. Choose the desired workload. **Home → NPU → Helper apps → Automatic · Thor NPU Kit** is the default on these models with no previously selected helper. **Built-in only** disables external handoff. GPU-only upscaling skips activation when DSP motion is off.
2. When the compute DSP already reports running, Asterwake proceeds directly. Otherwise, **Home → NPU** and game launch share a guide. If the Kit is absent and bundled, choose **Install…**. Android may ask you to allow installs from Asterwake. Return to the guide for Android’s confirmation prompt. You can revoke that permission afterward. Without an included copy, **Get Kit** opens the [official releases](https://github.com/daniel-h-0/thor-npu-kit/releases/tag/v0.10.0). Asterwake never replaces an unverified installation. It checks package `io.github.daniel_h_0.thornpukit`, version code 30 or newer, launcher `thornpu.app.MainActivity` and the [release certificate](https://github.com/daniel-h-0/thor-npu-kit#releases) again before opening the Kit.
3. Save your work and review the [Kit’s prerequisites](https://github.com/daniel-h-0/thor-npu-kit#before-you-run-anything). It relies on privileged access and reduced system isolation. Activation is temporary and can reboot the device. Choose **Open Kit** only if you accept the risks. Stop if **Check** fails. The Kit handles **Switch on**, **Self-test** and **Check QNN**. Return to Asterwake when done.
4. Asterwake checks the DSP again on return. A readable stop blocks all NPU jobs and clears any confirmation. If Android hides the state, only confirm **NPU on** after verifying it in the same helper on this boot. If you independently verified activation, **Already enabled manually…** offers a separate confirmation. Both paths require a known, unchanged boot number. Confirmation allows testing and expires on reboot. It cannot start hardware.
5. **Cancel** in manual confirmation returns to setup. Dismissing the guide or choosing **Not now** at launch continues the game on CPU and GPU. The game switch stays unchanged. Check the overlay for completed work.

The [Kit manifest](https://github.com/daniel-h-0/thor-npu-kit/blob/d79052e3d63c1874548b0ae1fd4367a62984eb78/app/AndroidManifest.xml) exposes the launcher. There is no public silent switch action. All AYN variants skip the raw DSP session probe because asking a stopped DSP to start can cause a reboot. The app only reads the kernel’s [remote processor reports](https://www.kernel.org/doc/Documentation/ABI/testing/sysfs-class-remoteproc) when available. A readable stopped state blocks NPU use. A missing or unreadable entry cannot prove that hardware is available. On other AYN models, use a compatible provider for your own device and confirm only a known active DSP.

### Other providers

A working runtime needs no helper. To request activation through another installed app, choose **Home → NPU → Helper apps → Other app…** or open **Picture → NPU setup and test → Helper apps**. The choice applies to all games in this install. Asterwake pins the selected component, route and signing certificate and rechecks them at launch. It records one successful handoff per boot. Select the helper again if its signing identity changes.

| Integration | What the helper exposes |
| --- | --- |
| Android | A launcher activity. The Kit has a separate verified route on supported devices. |
| Android TV | A Leanback launcher activity |
| Intent | An exported default activity for `dev.asterwake.action.REQUEST_NPU` |
| URI | An exported browsable VIEW activity for `asterwake-npu://activate` |

**If the DSP session is denied** uses the optional Hexagon host's session probe for an enabled HTP or LSFG workload. The host's no-session response can also mean there is no DSP. Missing files, a missing transport or a rejected model do not trigger this route. **Before the first game** works without a Hexagon probe. The helper owns activation and any consent. Return to the game to continue. On AYN devices a custom helper always runs before any DSP access when activation is needed. Each workload must succeed independently. No activity result certifies hardware access.

An Android app can request an exposed accelerator or open a provider that can enable it. It cannot guarantee access to firmware-disabled hardware. This integration changes no boot images, security policy or system permissions. A working Hexagon vector session does not establish that a tensor model can run.

## What runs where

- **Game rendering** replaces eligible NDSR or DLSS evaluations based on [issue 28](https://github.com/Link-248/asterwake/issues/28). The network uses Qualcomm QNN HTP where available. Vulkan handles the surrounding work and can run the network itself. The Lite processor selects the 720p or 1080p graph on each dispatch and resets history on graph changes. The shared input range is 426×240 through 1920×1080. Passing this check only establishes size eligibility. The DLSS hook also needs the game's full scene textures, depth and motion, and an output at least 1920×1080. NDSR supplies colour only. It uses constant depth and zero motion and resets temporal accumulation each frame to avoid blending moving edges with unrelated pixels. Inspect moving edges carefully. A game that skips these passes cannot benefit from this hook.
- **Frame identity** uses two slots with sequence and completion checks. The HTP path can introduce one frame of latency. When an overlapping job misses its deadline, the GPU can process the saved colour for that frame while the next job runs. A full queue skips submission. An inference failure or sequence mismatch ends HTP use for the session. Shader compilation, GPU warmup and idle periods are distinct from an active NPU result. Graph caches are private and keyed by packaged inputs, firmware fingerprint and SoC.
- **LSFG** uses [lsfg-hexagon Tier 1](https://github.com/daniel-h-0/lsfg-hexagon/tree/87bfb7da742de4127ed155d93f0cc393045028a5). Vulkan builds seven flow inputs. The DSP estimates motion and Vulkan synthesizes the extra images. By default the renderer waits for readback and a worker response. Five consecutive post-warmup jobs taking over half the measured game interval disable the DSP path for that session.

With per-game NPU use and Hexagon motion enabled in Performance mode, set `DM_LSFG_NPU_ASYNC=1` before launch to test overlap. The worker waits for readback. When the chain holds a matching full-size image, the game can reuse its source while presentation waits for motion. A newer frame, a surface change or a missed deadline cancels the extra image. Five consecutive unusable jobs or five consecutive over-budget motion jobs stop the experiment for the session. The motion budget excludes the readback wait in this mode.

Add `DM_LSFG_NPU_SHARED=1` to try sharing the DSP buffer on compatible Vulkan drivers. Both switches default off. In `LSFG DSP async` logs, rising `released` counts confirm early source release. Rising `direct` counts confirm shared motion output. Compare `generated` submissions with game and presented FPS to check how many extras actually reach presentation.

## Build a private test package

Follow [the Android build instructions](README.md) for the packer stage and NX converter. The converter requires Rust, Cargo and the `aarch64-linux-android` target. In the repository root, use a new output folder and trusted local copies of the [FSR model release APK](https://github.com/pellaaa93/asterwake/releases/tag/v1.0.13-odin3-fsr4) and [QNN runtime AAR 2.52.0](https://repo.maven.apache.org/maven2/com/qualcomm/qti/qnn-runtime/2.52.0/). Recreate the staging directory when upgrading. The importer checks both archives by SHA-256. It reads only the shaders and model files from the APK. It takes the native libraries and notices from the AAR. No input APK is installed.

```sh
python3 platform/android/tools/stage_npu.py "$MODEL_APK" "$QNN_AAR" "$STAGE"
```

With `spirv-val` on the path, staging generates and validates the 720p Lite pack. Without it, staging keeps the 1080p pack alone.

For private ML frame generation, place each trusted pair of `mlfi_s1.bin` and `mlfi_s3.bin` under `$STAGE/assets/fsr4/v73`, `v79` or `v81` and the accompanying notices under `$STAGE/assets/notices/mlfg`. The build checks the exact graph hashes in [npu.gradle](../../app/npu.gradle) and packages every supplied pair by default. Use `-PnxMlfgArch=0` to omit them or choose one graph target for a smaller build. HTP v75 uses the v73 pair on the v75 runtime. Unknown chips stay disabled. Graphs and runtime are separate inputs.

For motion estimation, use the [v0.2.1 host and DSP release](https://github.com/daniel-h-0/lsfg-hexagon/releases/tag/v0.2.1). Set HEXAGON to the source root with the release DSP at `out/libthorflow_skel.so`. Gradle checks its hash. With absolute paths to these directories and the existing packer stage, build from the repository root.

```sh
cd app
gradle -PnxApp=nputest -PnxGames=040041E0212AE000,0400486024DEC000,040074A01BF12000 \
  -PnxPackStage="$PACK_STAGE" -PnxHexagon="$HEXAGON" \
  -PnxFsr4Files="$STAGE/assets" -PnxFsr4Jni="$STAGE/jni" apk
```

To include the separate installer in a private build, add `-PnxNpuKit=/absolute/path/to/thor-npu-0.10.0.apk` with the [official Kit 0.10.0 APK](https://github.com/daniel-h-0/thor-npu-kit/releases/tag/v0.10.0). The build and installation both verify SHA-256 `b062c93fc1c64ce4ec826ce3e051da9d400c4c15de5c616f62aaf0290671479c`. Omitting this property leaves the official release link and verification of an existing installation available.

The example includes the generic host and profiles for Fast Fusion, Ocarina of Time and Donkey Kong Bananza. Omit `nxHexagon` to exclude the motion backend and its session probe. Omit `nxFsr4Jni` for GPU-only FSR. Omit both FSR properties to hide FSR 4.1 Lite. NNAPI discovery works independently of the Qualcomm payload. See [the notices](NOTICE.md) before distributing any build.

The staged bundle contains SPIR-V passes 0000–0010 and 0013, a 27,392-byte weights file, S8 and I8 WPACK graphs and matching V68, V69, V73, V75, V79, V81 and V85 HTP stub/skeleton pairs. This is packaging coverage. Each generation still needs device testing.

## Device validation plan

1. Check GPU-only launch, missing Kit, wrong signer, cold boot, already enabled, no session, helper cancelled, return, second launch and reboot. Verify that an unreadable DSP prompts for confirmation and an explicitly stopped DSP never offers it. Check another vendor and a device with no accelerator. Record firmware, driver, backend and observed status. Try both system Vulkan and Turnip where supported.
2. Use a fixed save, camera path, power mode and frame cap. Alternate at least three warm runs for the stock path, GPU FSR and HTP FSR with LSFG off. Try docked Fast Fusion at 960×540 and Ocarina of Time at 1280×720 when those sizes are observed. Check cuts, camera pans, resizing, text, disocclusions, suspend and resume.
3. Compare LSFG off, GPU motion and DSP motion at fixed flow, then combined workloads. Track median and p95 **game** frame times, display FPS, latency, power and temperature. Keep an option enabled only if it provides a repeatable improvement at acceptable quality and latency.

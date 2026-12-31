# How it works

Back to the [main page](../../.github/README.md).

Asterwake works in the spirit of Wine: it reproduces no console hardware. The game's own ARM64 code runs directly
on the phone's CPU, as an Android process. Asterwake supplies its own implementation of the system interfaces that
code calls (Horizon's system calls and the SDK's services: threads, memory, files, input, audio, video), translates the
game's graphics API (NVN, including the Switch 2's task and mesh shaders) to Vulkan, and translates its shaders to
SPIR-V ahead of time.

```
 PC, Mac or phone, once per game                  Phone
 your dump ─▶ pack_android.py ─▶ pack ─copy─▶  launcher (APK, no game code)
              rewrites the code for Android        host: threads, memory, files, input, audio, video
              translates shaders to SPIR-V         NVN on Vulkan
```

- `prepare/rewrite/patch_nso.py --target android` rewrites a copy of the game's modules so they run as an Android process.
- `prepare/shaders` translates the shaders to SPIR-V ahead of time, with Ryujinx's shader translator.
- `runtime/vulkan` replays the game's NVN command buffers on Vulkan.
- `runtime` and `platform/android/host` implement the system services the game calls; `app` is the launcher.
- `prepare/pack/bananative.bat` (Windows) and `prepare/pack/bananative.command` (Mac) set up the tools and open the packer's
  window, `prepare/pack/pack_gui.py`, which runs `prepare/pack/pack_android.py`.

Asterwake grew from an Android port of [nxnative](https://github.com/seedds/nxnative) by seedds, which does the same on
the Mac, iPhone and iPad.

Building it yourself: [platform/android/README.md](../../platform/android/README.md). Working on the code: [AGENTS.md](../../AGENTS.md).

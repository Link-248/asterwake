# Asterwake: licence notice for the Android build

**[Asterwake 2.0.0](https://github.com/Link-248/asterwake/releases/tag/v2.0.0) is GPL-3.0-or-later as a whole.** See the [Android file index](#android-200-file-index) for licence locations and source.

Asterwake (the Android launcher in `app` and the host it builds, `libnxhost.so`) is a fork of [Banana Native](https://git.eden-emu.dev/moceure/BananaNative), which is based on [nxnative](https://github.com/seedds/nxnative) by seedds,
which is MIT-licensed ([LICENSE-MIT](../../LICENSE-MIT)).

**The Android build that includes LSFG is GPL-3.0-or-later.** By default the host links Lossless Scaling frame generation, a C port of
[Eden](https://git.eden-emu.dev/eden-emu/eden)'s implementation (itself based on [lsfg-vk](https://github.com/PancakeTAS/lsfg-vk)), in
[`runtime/vulkan/lsfg`](../../runtime/vulkan/lsfg/LICENSE.md), licensed GPL-3.0-or-later. An APK or `libnxhost.so` built with it is therefore distributed as a
whole under the GNU General Public License, version 3 or later ([COPYING](../../runtime/vulkan/lsfg/COPYING)); whoever passes such an APK on must offer its
complete corresponding source, including the matching external components and build scripts. The MIT files keep their MIT license on their own; the rest of nxnative (the Mac and iPhone
builds) stays MIT. `./gradlew apk -PnxLsfg=false` builds an APK without LSFG; it is still GPL-3.0-or-later as a whole when it carries the on-device packer, whose translator is GPL too (below).

**Android accelerator experiments.** The FSR 4.1 Lite renderer in [fsr4npu](../../runtime/vulkan/fsr4npu) and its integration adapt the [Winlator-NeuralScale](https://github.com/michaelisomer-cyber/Winlator-NeuralScale/tree/fbd2a01a044bbab3d866f79d72311931bd11d2fd) work by michaelisomer-cyber (omer), GameNative and the earlier BananaNative runtime ported by [pellaaa93](https://github.com/pellaaa93/asterwake) in [bfffb99f](https://github.com/pellaaa93/asterwake/commit/bfffb99f8e4a420d97f42255eb972bdf236eb0ed), [88b883b5](https://github.com/pellaaa93/asterwake/commit/88b883b51a4b2f328501ea71ad5d5ae08e2e5f37) and [8b78eb9b](https://github.com/pellaaa93/asterwake/commit/8b78eb9b310182d02f14472dc9854eea38e14840). The C99 command recording code is based on Vela’s Adreno LiteContext recorder. See the [GPL licence](../../runtime/vulkan/fsr4npu/LICENSE.GPL-3.0). The optional [lsfg-hexagon v0.2.1](https://github.com/daniel-h-0/lsfg-hexagon/tree/87bfb7da742de4127ed155d93f0cc393045028a5) host and DSP are GPL-3.0-or-later. Their notices are packaged in `assets/notices/lsfg-hexagon`.

**ML frame generation.** The frame generation passes and the [QNN interface](../../runtime/vulkan/vka_fsr4_qnn.c) adapt work by [A-XIANGQAQ in contribution 932](https://git.eden-emu.dev/Wick3dPhant0m/BananaNative/pulls/932). The model graphs and runtime have separate notices below.

**FSR 4.1.2 Lite shaders and weights.** [AMD FSR SDK 2.4.0](https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/blob/7539ae8b6568ad29ed78a753404351daf3b5cca7/docs/license.md) lists the Vulkan upscaler under the MIT terms below. See [Vela’s shader and weight credits](https://github.com/zrprod9-cmyk/vela/blob/v0.16.4/THIRD_PARTY_NOTICES.md), the [modified shader set and two graph packs](https://github.com/michaelisomer-cyber/Winlator-NeuralScale/tree/fbd2a01a044bbab3d866f79d72311931bd11d2fd/app/src/main/assets/fsr4/fsr412_lite) and [the model release](https://github.com/pellaaa93/asterwake/releases/tag/v1.0.13-odin3-fsr4). The latter removes the compute-derivative declarations from passes 0000 and 0010. Asterwake adapts the layout for 720p with [fsr4_lite_720.py](../../tools/fsr4_lite_720.py). The AMD grant covers AMD material. The upstream GPL terms continue to apply to the respective contributions.

Copyright (C) Advanced Micro Devices, Inc.

Permission is hereby granted, free of charge, to any person obtaining a copy of this software and associated documentation files (the “Software”), to deal in the Software without restriction, including without limitation the rights to use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software, and to permit persons to whom the Software is furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED “AS IS”, WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.

[Builds with NPU support](NPU.md) can take external FSR model and shader data and the separately licensed [Qualcomm QNN runtime 2.52.0](https://central.sonatype.com/artifact/com.qualcomm.qti/qnn-runtime/2.52.0). The staging tool copies the runtime licence and notices to `assets/notices/qnn`. An ML frame generation build with [Vela’s six graphs](https://github.com/zrprod9-cmyk/vela/blob/v0.16.4/THIRD_PARTY_NOTICES.md) also includes the graph provenance, package notice and FidelityFX SDK licence in `assets/notices/mlfg`. The repository does not supply the model archives, Qualcomm binaries or Lossless.dll. Check the terms of all external inputs and the complete source obligations before sharing a build.

**What ships in 2.0.0.** The launcher includes the Lite GPU passes, 720p variants and weights, the Hexagon host and DSP, and the Kit installer.
[Asterwake NPU 3](https://github.com/Link-248/asterwake/releases/tag/npu-3) is a separate download. Its QNN 2.52.0 runtime, graph packs and ML graphs have their own notices in that APK.
GPU play does not require this download.

**Optional activation helper.** This release and builds with `nxNpuKit` include the unmodified [Thor NPU Kit 0.10.0](https://github.com/daniel-h-0/thor-npu-kit/releases/tag/v0.10.0) by [daniel-h-0](https://github.com/daniel-h-0) as a separate APK (`assets/npu/helper.apk`) for user-approved installation. See its [source and license inventory](https://github.com/daniel-h-0/thor-npu-kit/tree/d79052e3d63c1874548b0ae1fd4367a62984eb78) and the bundled app’s Settings → Licences for component notices including QAIRT. Review the respective terms before distribution.

**The shader translator is GPL-3.0-or-later as a whole.** It translates Switch 2 task and mesh programs with
[`InstEmitAmpereMesh.cs`](../../third_party/ryujinx/src/Ryujinx.Graphics.Shader/Instructions/InstEmitAmpereMesh.cs), ported from
[switch2mac](https://github.com/azmasm/switch2mac)'s `nx2_lower` (from [Eglantine](https://github.com/djihads80/eglantine)), GPL-3.0-or-later
([COPYING.GPL-3.0](../../third_party/ryujinx/COPYING.GPL-3.0)). The on-phone translator `libdmsh_xlate.so` and the Mac `dmsh_xlate_bin` are built with it, so
they are combined works under the GPL (see [third_party/ryujinx/README.md](../../third_party/ryujinx/README.md)); the shader libraries they produce are the
games' own shaders translated, not part of this code. The MIT portions retain their licence. Separate source and runtime notices appear in the file index. Every APK that carries the on-device packer (`libdmsh_xlate.so`) is
therefore a GPL-3.0-or-later work whatever `nxLsfg` says, and the Mac and iPhone builds stay MIT only as apps: the committed translator `prepare/shaders/dmsh_xlate_bin` they run to
build shader libraries is the same GPL combined work.

**Mesh draws through compute are GPL-3.0-or-later.** On a device without `VK_EXT_mesh_shader` the host draws NVN2 task and mesh programs through compute with
[`runtime/vulkan/vka_memu.c`](../../runtime/vulkan/vka_memu.c), `vka_memu_spv.c`, `vka_drawmesh.c`, `vka_memu_abi.h` and the passes in `memu/`, after
[Hokkaido](https://github.com/pavelgajdo/Hokkaido)'s compute mesh emulation (GPL-3.0-or-later; its #569 and #642), so every `libnxhost.so` is a GPL-3.0-or-later work as a whole.

The APK includes the ooz archive decoder, Copyright (C) 2016 Powzix, under GPL-3.0-or-later.
Prepare loads `lib/arm64-v8a/libunoodle.so` in the decoder service to read compressed shader data.
The worker and its build definition are included with the decoder sources. [Source](../../third_party/ooz/README.md) · [License](../../third_party/ooz/COPYING)

File-backed memory pools (the launcher's per-game **RAM saver (uses storage)**, `DM_MEM_FILEBACK`) come from [Anka Native](https://github.com/EddizEge/AnkaNative)
v0.2.2 by EddizEge (MIT, "Copyright (c) 2026 EddizEge" with the MIT permission notice in [LICENSE-MIT](../../LICENSE-MIT)): `runtime/vulkan/vka_fileback.h` and its test
`runtime/tests/t_android_fileback.c` as they were there, the "File-backed pools" part of `runtime/vulkan/vka_mem.c` with its hook in `runtime/nvn/hle_nvn.c`, and the
"Shader-code pools" part of `runtime/nvn/hle_nvn.c` (`DM_VK_PLACE_SHADER_POOLS`, `DM_VK_SHPOOL_LOG`, `nvn_shader_code_readable`) with its hooks in the same file, fitted to
this host (here the default for every game on Android). Thanks to them.

Some fixes follow other projects' findings without copying their code: [kartnative](https://github.com/pahorema/kartnative) by pahorema (MIT) for
GPU-written sparse textures (`runtime/vulkan/vka_tex.c`) and the per-primitive header of mesh programs (`prepare/shaders/shader_program.py`), and
[switch2mac](https://github.com/azmasm/switch2mac) by azmasm (MIT outside `nx2_lower`) for the SPIR-V mesh entry points marked in the translator. The translator's handling of
atomics in `AstOptimizer.cs`, of else-ifs for SPIR-V and of TMML's negative LOD, and the Android gather bias, follow
[nx2android](https://github.com/shirai91/nx2android) by Tung Pham (MIT, as nxnative: "Copyright (c) 2026 seedds" and the MIT permission notice in
[LICENSE-MIT](../../LICENSE-MIT)), with the TMML finding from yuzu #10234 (no yuzu code); the changes are listed in
[third_party/ryujinx/README.md](../../third_party/ryujinx/README.md). Thanks to them.

The Legend of Zelda: Ocarina of Time's cheat file (`titles/0400486024DEC000/cheats/E0F3CCFAF50065AE.txt`) takes its list of game-data keys (which records hold the
rupees, the ammunition and the tokens) from [NX2navi-Trainer](https://github.com/Miragui/NX2navi-Trainer) by Miragui (MIT); no code of it is used: the pointer chain,
the record layout and the key function were found again in the game's code (the game note's "Cheats"). Thanks to them.

The launcher's gate on adb control commands (`AdbControl.java`, Settings › ADB control in `SettingsPage.java` and `Prefs.java`) is ported from
[Anka Native](https://github.com/EddizEge/AnkaNative) 0.2.2 by EddizEge (MIT: "Copyright (c) 2026 seedds", "Copyright (c) 2026 EddizEge" and the MIT permission notice
in [LICENSE-MIT](../../LICENSE-MIT)). Thanks to them.

The texture pool's read reports (`DM_VK_POOL_FB`: `vka_spv_pool_fb` in `runtime/vulkan/vka_spv_poolfb.c`, "Texture pool reads" in `vka_tex.c`) follow the design of
[Anka Native](https://github.com/EddizEge/AnkaNative) 0.2.2's texture-use feedback by EddizEge (MIT: "Copyright (c) 2026 seedds", "Copyright (c) 2026 EddizEge" and the MIT
permission notice in [LICENSE-MIT](../../LICENSE-MIT)): a bit per texture ID set before each read of the pool, the bitmap copied out and cleared at each submission's end. Written
anew for this host, which rewrites the modules at pipeline time instead of in the shader library. Thanks to them.

The NCZ importer links the bundled Zstandard 1.5.6 decoder under its [BSD licence](../../third_party/zstd/LICENSE).

The on-device packer's Python home (`assets/pack/python.zip`) carries, besides the [CPython](https://www.python.org/) Android build (PSF License),
[Capstone](https://www.capstone-engine.org/) 5.0.7 (BSD-3-Clause) and [python-lz4](https://github.com/python-lz4/python-lz4) 4.4.5 (BSD-3-Clause, with LZ4's BSD-2-Clause
sources). Since 0.2.2 the APK also carries `lib/arm64-v8a/libzbicdec.so`, which decodes the ZBIC segments of system 22.0.0+ modules for the packer's
`prepare/formats/nso.py`: [Zstandard](https://github.com/facebook/zstd) 1.5.7's decoder by Meta (BSD; zstd is BSD or GPL-2.0, the BSD terms are taken), unmodified, with
an independent reader of ZBIC's entropy tables and the ZBIC frame magic (MIT, Banana Native), written from a description of the format with no code from any other
ZBIC implementation ([third_party/zstd-zbic](../../third_party/zstd-zbic/README.md), zstd's licence in its `LICENSE`). Thanks to
[Atmosphère](https://github.com/Atmosphere-NX/Atmosphere) and Yannik Marchand's [zbic](https://github.com/kinnay/zbic) for discovering and documenting the format.
On a PC or Mac the packer may instead use the zbic package from PyPI (GPL-2.0), which the user installs (`platform/android/environment.yml` lists it); it is not in the APK.

The Upscaler choice **SGSR 1** (`DM_VK_NDSR=4`) runs Qualcomm's [Snapdragon Game Super Resolution 1](https://github.com/SnapdragonStudios/snapdragon-gsr),
ported to a compute shader in [`runtime/vulkan/sgsr/ndsr_sgsr.comp`](../../runtime/vulkan/sgsr/ndsr_sgsr.comp) and built into the host as SPIR-V
(`runtime/vulkan/vka_ndsr_sgsr.h`); the Screen scaling choice **SGSR 1** (`DM_VK_PRESENT_SCALE=sgsr1`) runs the same filter as the fragment shader
[`sgsr/present_sgsr.frag`](../../runtime/vulkan/sgsr/present_sgsr.frag) (`runtime/vulkan/vka_present_scale.h`). The filter is in `sgsr/sgsr1.h` and `sgsr/sgsr1_body.h`, which both include. Under the BSD 3-Clause License:

> Copyright (c) 2023, Qualcomm Innovation Center, Inc. All rights reserved.
>
> Redistribution and use in source and binary forms, with or without modification, are permitted provided that the following conditions are met:
>
> 1. Redistributions of source code must retain the above copyright notice, this list of conditions and the following disclaimer.
> 2. Redistributions in binary form must reproduce the above copyright notice, this list of conditions and the following disclaimer in the documentation
>    and/or other materials provided with the distribution.
> 3. Neither the name of the copyright holder nor the names of its contributors may be used to endorse or promote products derived from this software
>    without specific prior written permission.
>
> THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
> IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE
> LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE
> GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT
> LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.

The shader file itself carries Qualcomm's 2025 header of the file it was ported from (`sgsr1_shader_mobile_edge_direction.frag`, SPDX-License-Identifier: BSD-3-Clause). Thanks to them.

The Vulkan replay's stand-in for NVN2's DLSS (`runtime/vulkan/vka_dlss.c`) runs Qualcomm's [Snapdragon Game Super Resolution 2](https://github.com/SnapdragonStudios/snapdragon-gsr)
(GSR2) 3-pass shaders, adapted to compute passes in [`runtime/vulkan/gsr2`](../../runtime/vulkan/gsr2/LICENSE) and compiled into the host (`gsr2/vka_gsr2_spv.h`):
Copyright (c) 2023-2024, Qualcomm Innovation Center, Inc. All rights reserved, under the BSD-3-Clause license, whose full text, conditions and disclaimer are in
[`runtime/vulkan/gsr2/LICENSE`](../../runtime/vulkan/gsr2/LICENSE) and apply to the shaders in source and binary form. Its FSR 1 mode uses AMD's FidelityFX FSR 1
headers (MIT, [third_party/fidelityfx-fsr1](../../third_party/fidelityfx-fsr1/LICENSE.txt)), as the present's FSR 1 does. Its FSR 3.1 mode (`vka_fsr3.c`) runs AMD FidelityFX
Super Resolution 3.1's upscaler passes from the FidelityFX SDK 1.1.4, compiled to SPIR-V (`runtime/vulkan/fsr3/*.h`): Copyright (c) Advanced Micro Devices, Inc., under the MIT
license in [third_party/fidelityfx-fsr3](../../third_party/fidelityfx-fsr3/LICENSE.txt).

**OpenGL games.** For games that draw with OpenGL the APK carries Mesa's EGL and Zink, OpenGL on Vulkan by Mike Blumenkrantz, Erik Faye-Lund, Dave Airlie and the other
[Mesa](https://gitlab.freedesktop.org/mesa/mesa) contributors, at [commit 01638af](https://gitlab.freedesktop.org/mesa/mesa/-/commit/01638af585b5) with Asterwake's
[host-vulkan.patch](tools/mesa-gl/host-vulkan.patch), and [libdrm](https://gitlab.freedesktop.org/mesa/libdrm) 2.4.133 linked in. Both are MIT-licensed, with some Mesa files under the SGI Free
Software License B 2.0, the Boost Software License 1.0 or the Apache License 2.0: [the texts](tools/mesa-gl/LICENSE.txt), also in the archive in the APK (`assets/gl/mesa-gl.zip`).
[The build script](tools/mesa-gl/build.sh) makes it.

`Lossless.dll` belongs to Lossless Scaling (proprietary, sold separately). It is never in this repository or in an APK: the user supplies their own copy, which the
launcher finds on the phone or lets the user pick, and copies into the app's private files.

Asterwake bundles its own Turnip build of [Mesa commit c5ef4bd](https://gitlab.freedesktop.org/mesa/mesa/-/commit/c5ef4bdfabf2e1a76d5e41ab8e5d75ddbc121275) with the device-support patches of [StevenMXZ/Adreno-Tools-Drivers](https://github.com/StevenMXZ/Adreno-Tools-Drivers) (GPL-3.0; its credits are in `platform/android/tools/thor-turnip/universal/CREDITS.md`), two Adreno 740 changes after steinpdh's [ocarina-native](https://github.com/steinpdh/ocarina-native) (MIT) and Asterwake's own; the patches and build script are in `platform/android/tools/thor-turnip/universal`. Beside it are its earlier build of [Mesa commit 944ddb8](https://gitlab.freedesktop.org/mesa/mesa/-/commit/944ddb88a181fdc2b9545e17356b00854f2f2518) (`platform/android/tools/thor-turnip`), as a backup, and The412Banner’s [Turnip v27.0.0-20261117-r3](https://github.com/The412Banner/Banners-Turnip/releases/tag/v27.0.0-20261117-r3), built from [Mesa commit 01638af](https://gitlab.freedesktop.org/mesa/mesa/-/commit/01638af), for Kirby Air Riders. Mesa is under the [Mesa licensing terms](https://docs.mesa3d.org/license.html). The driver zips are external build inputs, not tracked repository binaries. The upstream project does not bundle a custom driver in its APK. The launcher's **Download…** (`DriverFetch.java`) fetches a driver zip only when the user
taps it, from the public GitHub release pages of [MrPurple666/purple-turnip](https://github.com/MrPurple666/purple-turnip),
[K11MCH1/AdrenoToolsDrivers](https://github.com/K11MCH1/AdrenoToolsDrivers), [whitebelyash/freedreno_turnip-CI](https://github.com/whitebelyash/freedreno_turnip-CI),
[Weab-chan/freedreno_turnip-CI](https://github.com/Weab-chan/freedreno_turnip-CI), [crueter/GameHub-8Elite-Drivers](https://github.com/crueter/GameHub-8Elite-Drivers)
and [StevenMXZ/Adreno-Tools-Drivers](https://github.com/StevenMXZ/Adreno-Tools-Drivers);
thanks to their authors. Each download keeps its own licence: Mesa's Turnip driver is MIT-licensed, Qualcomm's Adreno driver binaries are proprietary.

**The camera and 2D layer aspect for games made with sead (`runtime/extras/sead_wide.c`, its places found by `prepare/rewrite/sead_view.py`; first written for Mario Kart World) is GPL-3.0-or-later.**
The sites (the camera aspect stores, DrawInfo's projection getter calls and the rows read of 1.8.0) and the idea of widening a view's aspect where it is stored and keeping the 2D layer in the middle 16:9 come from adriadam10's [mkw-recomp](https://github.com/adriadam10/mkw-recomp) (MIT; `recomp/patches-mkw-180.txt`, `runtime/core/boot/patches.c`). The Android file re-expresses them as host callbacks on rewriter gates (the original instruction of a site is a branch in two cases, so the gates sit on the instruction before it), keeps the game's frame 16:9 and adds the vertical field-of-view correction for pictures narrower than 16:9. It lives under `runtime/` so the Mac and iPhone builds do not include it.

**The optional Ocarina of Time camera and 2D layer aspect (`runtime/extras/oot_wide.c`, with the eight gates in `titles/0400486024DEC000/patches.py`) is GPL-3.0-or-later.**
The camera, HUD, movie and save picture sites (the UI, movie and matrix sites are Ivan0xFF's, the save picture and the narrow-screen HUD Hookshot's own) and the idea of replacing the 16:9 ratio where the projection is read come from Jbuck7's GameBanana mod 737495 (Ocarina of Time 1.1.1 ultrawide), carried to the
NX2navi patch list `patches-v111.txt` by Ivan0xFF (MIT) and to [`nx2/oot_wide.py`](https://github.com/NotRexed/Hookshot) of Hookshot by NotRexed (GPL-3.0). The Android file re-expresses
them as host callbacks on rewriter gates and adds the vertical field-of-view correction for pictures narrower than 16:9. It lives under `runtime/` so the Mac and iPhone builds do not include it.

**The optional Donkey Kong Bananza camera and 2D layer aspect (`runtime/extras/dkb_wide.c`, with its gates in `titles/040074A01BF12000/patches.py`) is GPL-3.0-or-later.**
The idea of changing the scene camera's aspect and of scaling the UI projection where it is copied into the draw info (two of their four sites, `main+0x45f9dc` and `main+0x803c94`, are the layout projection setups gated here) come from the `dkbwide` patch set of Lucas-blip-png's
[dkb-pc-recomp](https://github.com/Lucas-blip-png/dkb-pc-recomp) (`recomp/patches-dkb458752.txt`, GPL-3.0). The Android file re-expresses them as host callbacks on rewriter gates, reads the camera's
values where the game uses them, squeezes the UI into the middle of the unchanged 16:9 frame instead of widening it, and adds the vertical field-of-view correction for pictures narrower than 16:9.
It lives under `runtime/` so the Mac and iPhone builds do not include it. The shared parts of both games' callbacks are in `runtime/extras/wide_shape.h`.

**The optional Mario Tennis Fever camera and 2D layer aspect (`runtime/extras/mtf_wide.c`, with its gates in `titles/0400D4201C6EA000/patches.py`) is GPL-3.0-or-later**, as it
builds on the shared `runtime/extras/wide_shape.h`. Its game sites (the display layout setter's aspect store, the camera's fovy loads and the layout projection setup) were found by
disassembly of the game's own `nro0` here. Its two nn::ui2d sites and the full-canvas pane rule are those of the Mario Kart World file above (the same SDK code), whose idea comes from
adriadam10's [mkw-recomp](https://github.com/adriadam10/mkw-recomp) (MIT). It lives under `runtime/` so the Mac and iPhone builds do not include it.

**The optional Pokopia world-camera correction is GPL-3.0-or-later.**
[`runtime/extras/pkp_aspect.c`](../../runtime/extras/pkp_aspect.c) adapts the camera/FOV handling in
[`runtime/games/pkp/render/pkp_aspect.cpp`](https://github.com/Dittobyte/Recompia/blob/75dae2f2ccdada74e6b8ba12ea7de30560a84221/runtime/games/pkp/render/pkp_aspect.cpp)
from Recompia revision `75dae2f2ccdada74e6b8ba12ea7de30560a84221`, whose file carries `SPDX-License-Identifier: GPL-3.0-or-later`.
The Android adaptation keeps the game's original aspect field and corrects its completed projection. The GPL implementation lives under
`runtime/` so the Mac and iPhone host builds do not include it; the MIT files retain their own license.

The Android host links the second-screen companion runtime.

| Component | Licence |
|---|---|
| DSMod runtime | [GPL-3.0-or-later](../../third_party/eden-duo-mods/COPYING) |
| Companion packages for 28 games, bundled (each with its native module; releases identified by the tags in [packages.tsv](../../third_party/eden-duo-mods/packages.tsv)) | [GPL-3.0](../../third_party/eden-duo-mods/COPYING) |
| JSON for Modern C++ | [MIT](../../third_party/nlohmann/LICENSE) and [Apache-2.0 portions](../../third_party/nlohmann/LICENSE.Apache-2.0) |
| Image loading, resizing and writing | [MIT or public domain](../../third_party/stb/LICENSE) |
| unordered_dense | [MIT](../../third_party/ankerl/LICENSE) |
| BC texture decoder | [MPL-2.0](../../third_party/bc_decoder/LICENSE) and [Apache-2.0 portions](../../third_party/bc_decoder/LICENSE.Apache-2.0) |
| ASTC texture decoder | [GPL-3.0-or-later, GPL-2.0-or-later header and Apache-2.0 portions](../../third_party/astc/COPYING) |

The launcher's wordmark font, [`app/src/main/res/font/bitcount_prop_single.ttf`](../../app/src/main/res/font/bitcount_prop_single.ttf), is Bitcount Prop Single by
The Bitcount Project Authors ([TYPETR-Bitcount](https://github.com/petrvanblokland/TYPETR-Bitcount)), under the
[SIL Open Font License 1.1](../../third_party/bitcount/OFL.txt).

Also in this build, each under its own licence (the files name it where code was taken):
[Peanuts Native](https://github.com/igawa6/peanuts-native) by igawa6 (host and renderer fixes, the frame clock, the Mii database, user pictures, the AES library and the companion host integration);
the companion runtime from [Eden Duo](https://github.com/igawa6/eden-duo) and the packages from [eden-duo-companions](https://github.com/igawa6/eden-duo-companions), both by igawa6 (GPL-3.0-or-later runtime, GPL-3.0 packages);
[3decker-NX](https://github.com/3decker/3decker-NX) by 3decker (GPL-3.0-or-later: the search for textures over a memory range in `vka_gpuranges.h`, the wait for free memory in `vka_sparse_room.h`, the present after a rejected submission in `vka_present.c`, clip distances of mesh programs in `shader_program.py`, kept address lookups in `vka_mem.c`, the held save name in `hle_fs.c`, the program copies in `hle_nvn.c`, the sync handles of a stopped decoder in `hle_codec_video.c`, first found by [Lichii](https://github.com/zortos293/Lichii), GPL-3.0-or-later, the game's own core mask in `hle_svc.c`, first in BananaNative dff7c0c5af22, MIT, the mouse by handle in `hle_hid.c`, first in Cherry Native 1.2.0, GPL-3.0, the priority of the graphics driver's kernel context on an Adreno 8xx in `vka_dev.c`, first in Cherry Native (pull request 50), GPL-3.0, the startup options of The Witcher 3 and the third Mii archive ID in `hle_fs.c` and NDVE files with two packs in `shader_nintendo.py`, the last two first in BananaNative dff7c0c5af22, MIT);
[Swap2-Native](https://github.com/mamcjr/Swap2-Native) by mamcjr (MIT: the occlusion queries in `vka_exec.c` and host code, `third_party/eden-duo-mods/LICENSE.host`);
plumber-racer-2 by seedds (MIT: the soft texture format in `vka_soft.h` and `vka_tex.c`);
[AstralChain-Dynamic-FPS](https://github.com/yogesh1239/AstralChain-Dynamic-FPS) by yogesh1239 (MIT, notice in `titles/01007300020FA000/patches.py`);
SciresM and Kaphotics (ISC, notice in `prepare/formats/drp.py`);
MacNativeGames' Super Mario Bros. Wonder frame clock (MIT, `third_party/macnativegames`);
[SPIRV-Tools](https://github.com/KhronosGroup/SPIRV-Tools) by The Khronos Group (Apache-2.0: `libSPIRV-Tools-shared.so`, the on-device packer's validator) and the .NET runtime (MIT) in `libdmsh_xlate.so`.
Thanks to them.

## Android 2.0.0 file index

This file is `assets/notices/NOTICE.md`. In the tables below, paths start at `assets/notices/` unless they start with `assets/`. **Here** means a text printed in this file.
An upstream version marked “snapshot” is the copy in the
[2.0.0 source](https://github.com/Link-248/asterwake/tree/v2.0.0), with no more precise upstream release recorded.
The [2.0.0 release page](https://github.com/Link-248/asterwake/releases/tag/v2.0.0) is the place to obtain matching source, including the MPL-covered files in
[`third_party/bc_decoder`](https://github.com/Link-248/asterwake/tree/v2.0.0/dm/third_party/bc_decoder). Those files remain available under MPL-2.0.

### Launcher, host and game preparation

| Part and source | Version or revision | Terms | Text |
|---|---|---|---|
| [Asterwake](https://github.com/Link-248/asterwake/tree/v2.0.0), launcher, `libnxlaunch.so`, `libnxhost.so`, `librewrite_scan.so`, `libnxpack.so` and game changes | 2.0.0 | GPL-3.0-or-later as a whole | `LICENSE` |
| [Banana Native](https://git.eden-emu.dev/moceure/BananaNative) and [nxnative](https://github.com/seedds/nxnative) base, including file, input, JIT and CRA reader code (`cra.py` with `libcra.so`), acceleration layouts and ZBIC reader | v0.3.51 base, later ports include b6dbb851 and 319ec4b | MIT portions | `LICENSE-MIT` |
| [d2r-mobile](https://github.com/jhaizhou-ops/d2r-mobile) generic rewriter and host via nxnative | snapshot | MIT | `base/d2r-mobile.txt` |
| [ARM32 to AArch64 translator](https://github.com/seedds/nxnative/tree/46ca2c91d8), `libnxarm32.so`, loader, host bridges, runner and service calls | 46ca2c91d8 with local integration | MIT | `third_party/nxnative/LICENSE` |
| [Anka Native](https://github.com/EddizEge/AnkaNative) pools and command gate, [Swap2-Native](https://github.com/mamcjr/Swap2-Native) queries and companion host, [plumber-racer-2](https://github.com/cheemu21/plumber-racer-2) texture adaptation | 0.2.2 / snapshot / snapshot | MIT | `LICENSE-MIT` |
| [MacNativeGames](https://github.com/ly05010419/MacNativeGames) frame clock and translator visibility counters | Wonder 1.2.1 / snapshot | MIT | `third_party/macnativegames/LICENSE` |
| [3decker-NX](https://github.com/3decker/3decker-NX) ports listed above, allocation alignment, SDK and format choices | snapshot including 390e7cea0, 12535ece6 and 3f1562d91 | GPL-3.0-or-later with earlier grants as credited | `LICENSE`, `LICENSE-MIT` |
| [Peanuts Native](https://github.com/igawa6/peanuts-native) ports listed above, including `libnxaes.so` and decoder worker | snapshot | GPL-3.0-or-later worker, other original terms unconfirmed | `LICENSE` for worker |
| [Pokopia camera](https://github.com/Dittobyte/Recompia/tree/75dae2f2ccdada74e6b8ba12ea7de30560a84221) and [4:3 layout and matrix port](../../runtime/extras/pkp_ui43.c) from kg175 | 75dae2f2 and kg175 for 2.0.1 | GPL-3.0-or-later locally, kg175 grant unconfirmed | `LICENSE` |
| [Ocarina shadow and foliage changes](../../runtime/extras/oot_shadow.c) and [Tennis size, glyph and speed changes](../../runtime/extras/mtf_glyph.c) | snapshot | MIT | `LICENSE-MIT` |
| [Wide-screen callbacks](../../runtime) and [resolution steps](../../runtime/shell/drs_steps.h) | snapshot | GPL-3.0-or-later | `LICENSE` |
| [AstralChain-Dynamic-FPS](https://github.com/yogesh1239/AstralChain-Dynamic-FPS/tree/79965b4df077f64b27b74456d0db88c6afac5bbe) timer and camera helpers | 1.1.1 | MIT | Here, timer notice |
| [DRPF reader](../../prepare/formats/drp.py) | 2021 code, snapshot adaptation | ISC | Here, DRPF notice |
| [Shield rewriter cuts](https://github.com/shirai91/nx2android) via a fork | Shield 1.3.2 | MIT | `LICENSE-MIT` |
| [ooz](https://github.com/powzix/ooz/tree/05038060aa) in `libunoodle.so`, arm64 changes, Mermaid bounds check and worker | 05038060aa | GPL-3.0-or-later | `LICENSE` |
| [libvpx](https://chromium.googlesource.com/webm/libvpx/+/v1.17.0/) VP8 and VP9 | 1.17.0 (6df3ec3) | BSD-3-Clause and patent grant | `third_party/libvpx/LICENSE`, `third_party/libvpx/PATENTS`, `third_party/libvpx/AUTHORS` |
| [libwebp worker](https://chromium.googlesource.com/webm/libwebp) adapted in [vpx_thread.c](../../third_party/libvpx/vpx_util/vpx_thread.c) | libvpx 1.17.0 snapshot | BSD-style header | `libwebp/COPYING` |
| [dav1d](https://code.videolan.org/videolan/dav1d/-/tree/1.5.4) AV1 | 1.5.4 (54706fc) | BSD-2-Clause | `third_party/dav1d/COPYING`, `third_party/dav1d/THANKS.md` |
| [stb_vorbis](https://github.com/nothings/stb/blob/1ee679c/stb_vorbis.c) with a multichannel residue fix | 1.22 (1ee679c) | MIT option | `third_party/stb_vorbis/LICENSE` |
| [Zstandard](https://github.com/facebook/zstd/tree/v1.5.6) in the renderer, reader and NCZ importer (`libnximport_zstd.so`), [Zstandard](https://github.com/facebook/zstd/tree/v1.5.7) in ZBIC (`libzbicdec.so`) and Rust, including their xxHash code | 1.5.6 / 1.5.7 | BSD-3-Clause option | `third_party/zstd/LICENSE` |
| [NXFormat](https://github.com/fab918/nxformat/tree/5945353a297884108240dd496ad00462961942a4) reader and Rust converter, `libnxarchive.so`, `libnxformat.so` and `libnxconvert_jni.so`, with [Android changes](host/nxformat-android.patch) and local restore code | 5945353a297884108240dd496ad00462961942a4 | MIT | `assets/licenses/nxformat.txt` and crate notices below |
| [Rust standard library](https://github.com/rust-lang/rust) in the converter | compiler revision unrecorded | MIT option, dependencies retain their terms | `rust/LICENSE-MIT`, `rust/COPYRIGHT` |
| [Android NDK](https://developer.android.com/ndk/downloads/older_releases) C++ and compiler runtime code | r28c (28.2.13676358) app, external builds to confirm | LLVM exceptions and component terms to confirm | `ndk/NOTICE` |

### On-device tools

| Part and source | Version or revision | Terms | Text |
|---|---|---|---|
| [CPython for Android](https://www.python.org/ftp/python/3.14.6/python-3.14.6-aarch64-linux-android.tar.gz) with `libpython3.14.so`, standard library and extension modules | 3.14.6 | PSF and historical and component licences | `python/LICENSE`, `python/included-software.rst` |
| [Capstone](https://pypi.org/project/capstone/5.0.7/) AArch64 library and bindings | 5.0.7 | BSD-3-Clause and included notices | `python/capstone.txt`, `python/capstone-llvm.txt` |
| [python-lz4](https://pypi.org/project/lz4/4.4.5/) block bindings and [LZ4](https://github.com/lz4/lz4) C sources | 4.4.5 including its lz4libs snapshot | BSD-3-Clause / BSD-2-Clause | `python/python-lz4.txt`, `python/lz4.txt` |
| [Shader, Common and Audio](https://github.com/Ryubing) translation code and effect and pitch tables | 1.3.2 subset, audio tables as vendored | MIT except as identified separately | `third_party/ryujinx/LICENSE.txt` |
| [Spv.Generator](../../third_party/ryujinx/src/Spv.Generator) and [Khronos](https://www.khronos.org/registry/) core, GLSL and OpenCL grammars | 1.3.2 subset, grammars generated 2021-01-06 | MIT and Khronos permission with standards warning | `third_party/ryujinx/src/Spv.Generator/LICENSE` and Here, grammar notices |
| [Runtime shader search and mesh changes](https://github.com/azmasm/switch2mac), including the port of `tools/find_runtime_shaders.py` | snapshot | MIT portions, Copyright (c) 2026 azmasm | That copyright with the MIT permission and disclaimer in `LICENSE-MIT` |
| [Task and mesh lowering](../../third_party/ryujinx/src/Ryujinx.Graphics.Shader/Instructions/InstEmitAmpereMesh.cs) and [NativeAOT translator](../../prepare/shaders/dmsh_xlate_android) | 2.0.0 snapshot | GPL-3.0-or-later | `LICENSE` |
| Modified [HexTable](https://www.codeproject.com/Articles/36747/Quick-and-Dirty-HexDump-of-a-Byte-Array) in Common source | article 36747, 1.3.2 subset | CPOL as marked, version unconfirmed | Named in the source file |
| [Bit packing and unpacking](https://gist.github.com/Alan-FGR/04938e93e2bffdf5802ceb218a37c195) in Common source | 1.3.2 subset | original grant unconfirmed | Named in the source file |
| [.NET runtime](https://github.com/dotnet/runtime/tree/release/10.0) in `libdmsh_xlate.so` | 10.0 linux-bionic-arm64, patch unrecorded | MIT and third-party terms | `dotnet/LICENSE.TXT`, `dotnet/THIRD-PARTY-NOTICES.TXT` |
| [SPIRV-Tools](https://github.com/KhronosGroup/SPIRV-Tools/tree/vulkan-sdk-1.4.363.0) validator | vulkan-sdk-1.4.363.0 (v2026.4) | Apache-2.0 | `third_party/nlohmann/LICENSE.Apache-2.0` |
| [SPIRV-Headers](https://github.com/KhronosGroup/SPIRV-Headers/tree/vulkan-sdk-1.4.363.0) for the validator | vulkan-sdk-1.4.363.0 | Khronos terms, per-file grants unconfirmed | `spirv-headers/LICENSE` |

Asterwake embeds the Android Python distribution without its test suite, IDLE, Tkinter, turtle demos, ensurepip, lib2to3 and test extensions.
It adds the libraries above, a native launcher and a separate archive of preparation tools. The validator changes number blocks for dominance queries,
read the module once, avoid repeated checks on types and built-ins and speed up ID and control-flow lookups. See the
[dominance](../../prepare/shaders/dmsh_xlate_android/spirv-tools-dominance.patch),
[instruction reading](../../prepare/shaders/dmsh_xlate_android/spirv-tools-one-reading.patch)
and [control flow](../../prepare/shaders/dmsh_xlate_android/spirv-tools-flow.patch) patches.

### Display, drivers and controls

| Part and source | Version or revision | Terms | Text |
|---|---|---|---|
| [NVN declarations](../../runtime/gpu/nvn.h) | 53.105 | MIT | Here, NVN interface notice |
| [deko3d](https://github.com/devkitPro/deko3d) image layout adapted in [nvn_tex.c](../../runtime/gpu/nvn_tex.c), [SDL](https://github.com/devkitPro/SDL) controller rotation adapted in [hle_hid.c](../../runtime/input/hle_hid.c) | snapshot, deko3d Copyright (C) 2018-2020 fincs | zlib | Here, zlib terms and credits |
| [Vulkan-Headers](https://github.com/KhronosGroup/Vulkan-Headers/tree/v1.4.363) including vk_video | 1.4.363 | Apache-2.0 option | `third_party/vulkan-headers/LICENSE.md` and `third_party/nlohmann/LICENSE.Apache-2.0` |
| [libadrenotools](https://github.com/bylaws/libadrenotools) loader and hooks (`libnxadreno.so`, `libhook_impl.so`, `libmain_hook.so`), with Binder compatibility stub, and [liblinkernsbypass](https://github.com/bylaws/liblinkernsbypass) | 8ba23b42d7 / aa3975893d | BSD-2-Clause | `third_party/libadrenotools/LICENSE` for both |
| [KGSL userspace interface](../../third_party/libadrenotools/src/hook/kgsl.h) | loader 8ba23b42d7 | GPL-2.0 WITH Linux-syscall-note | `third_party/astc/COPYING.GPL-2.0`, `kgsl/Linux-syscall-note` |
| [Turnip Universal](tools/thor-turnip/universal) with the A8xx and v40 patch selection, [OQ](tools/thor-turnip/build.sh) and [R3](https://github.com/The412Banner/Banners-Turnip/releases/tag/v27.0.0-20261117-r3) | c5ef4bd / 944ddb8 / 01638af | Mesa MIT baseline, Universal GPL-3.0 changes and MIT portions | `LICENSE`, `platform/android/tools/thor-turnip/universal/CREDITS.md`, Mesa terms below and `mesa/license.rst` and the texts beside it |
| [Mesa EGL and Zink](tools/mesa-gl/build.sh) and [libdrm](https://gitlab.freedesktop.org/mesa/libdrm) | 01638af585b5 / 2.4.133 | MIT, SGI-B-2.0, BSL-1.0, Apache-2.0 as applicable | `LICENSE.txt` inside `assets/gl/mesa-gl.zip`, `mesa/license.rst` and the texts beside it |
| [LSFG](../../runtime/vulkan/lsfg) and [compute mesh](https://github.com/pavelgajdo/Hokkaido) | C port snapshot and changes #569 and #642 | GPL-3.0-or-later | `LICENSE` |
| [Snapdragon SGSR 1 and GSR2](https://github.com/SnapdragonStudios/snapdragon-gsr/tree/d926f074) | d926f074 | BSD-3-Clause | Here for SGSR 1, `runtime/vulkan/gsr2/LICENSE` for GSR2 |
| [FidelityFX FSR 1](https://github.com/GPUOpen-Effects/FidelityFX-FSR/tree/v1.0.2) and [FSR 3.1.4](https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/tree/v1.1.4) | 1.0.2 / SDK 1.1.4 | MIT | `third_party/fidelityfx-fsr1/LICENSE.txt`, `third_party/fidelityfx-fsr3/LICENSE.txt` |
| [Lite renderer](../../runtime/vulkan/fsr4npu), shaders and weights | FSR 4.1.2 Lite, SDK 2.4.0 | GPL-3.0-or-later renderer, MIT for AMD material | `fsr4/LICENSE.GPL-3.0`, Here for AMD |
| [Accelerator probe](../../app/src/main/cpp/npu_device.c) in `libnxaccelerator.so` and [NPU service client](npu/client.c) | 2.0.0 | GPL-3.0-or-later, MIT architecture helper | `LICENSE`, `LICENSE-MIT` |
| [ML frame generation passes](../../runtime/vulkan/vka_fsr4_fg.c) | FSR 4.0.2, contribution 932 | MIT where marked | `LICENSE-MIT` |
| [Barlow Condensed](https://github.com/jpt/barlow) Bold, SemiBold and Black Italic | 2.0.0 resources | SIL OFL 1.1 | `assets/licenses/barlow-condensed.txt` |
| [Bitcount Prop Single](https://github.com/petrvanblokland/TYPETR-Bitcount) | 2.0.0 wordmark resource | SIL OFL 1.1 | `third_party/bitcount/OFL.txt` |
| [Noto Sans](https://github.com/notofonts/latin-greek-cyrillic/releases/tag/NotoSans-v2.015), [Sans Math](https://github.com/notofonts/math/releases/tag/NotoSansMath-v3.000) and [Sans Symbols 2](https://github.com/notofonts/symbols/releases/tag/NotoSansSymbols2-v2.008) | 2.015 / 3.000 / 2.008 | SIL OFL 1.1 | `assets/fonts/OFL.txt` |
| [Material Icons](https://github.com/google/material-design-icons) | 2.0.0 drawable set | Apache-2.0 | `third_party/nlohmann/LICENSE.Apache-2.0` |

The shared font combines subsets of the three Noto faces. Its letters also supply the generated controller symbols.
The launcher uses Android vector versions of the add, back, build, chevron, display, edit, exit, gamepad, more, pause, play, settings, speed, tune and wiki icons and applies its own colours.

### Companion runtime and packages

| Part and source | Version or revision | Terms | Text |
|---|---|---|---|
| [DSMod](https://github.com/igawa6/eden-duo/tree/v1.4.0) in `libaw_companion.so`, including the lifted headers and local [host interface](../../third_party/eden-duo-mods/PORT.md) | 1.4.0, runtime 25 | GPL-3.0-or-later, MIT host portions | `LICENSE`, `LICENSE-MIT` |
| [JSON for Modern C++](https://github.com/nlohmann/json/tree/v3.12.0) | 3.12.0 | MIT with Apache-2.0 portions | `third_party/nlohmann/LICENSE` and `third_party/nlohmann/LICENSE.Apache-2.0` |
| [unordered_dense](https://github.com/martinus/unordered_dense/tree/v4.8.1) | 4.8.1 | MIT | `third_party/ankerl/LICENSE` |
| [stb_image, stb_image_resize and stb_image_write](https://github.com/nothings/stb) | 2.28, 0.97 and 1.16 | MIT option | `third_party/stb_vorbis/LICENSE` (identical to stb/LICENSE) |
| [bc_decoder](../../third_party/bc_decoder) including [SwiftShader BCn](https://github.com/google/swiftshader/blob/d070309f7d154d6764cbd514b1a5c8bfcef61d06/src/Device/BC_Decoder.cpp) | snapshot, SwiftShader d070309f | MPL-2.0 and Apache-2.0 portions | `third_party/bc_decoder/LICENSE`, `third_party/nlohmann/LICENSE.Apache-2.0` |
| [ASTC decoder](../../third_party/astc/video_core/textures) and shim | snapshot | GPL-3.0-or-later, GPL-2.0-or-later header used under v3, Apache-2.0 portions and MIT shim | `LICENSE`, `third_party/astc/COPYING.GPL-2.0`, `third_party/nlohmann/LICENSE.Apache-2.0`, `LICENSE-MIT` |

The 4.8.1 map includes a reduced [wyhash implementation](https://github.com/wangyi-fudan/wyhash).
The 0.97 resizer credits [the sRGB conversion table](https://gist.github.com/rygorous/2203834).
The 1.16 writer draws on the [public-domain JPEG writer](http://www.jonolick.com/code.html).
The ASTC snapshot uses the [byte reversal expression](https://graphics.stanford.edu/~seander/bithacks.html#ReverseByteWith64Bits).
The table gives the terms of the containing files.

The [28 companion packages](../../third_party/eden-duo-mods/packages.tsv) in `assets/companions/` include their native modules.
The table links each pinned release. The recorded licence for each package and module is GPL-3.0, text in `assets/notices/LICENSE`.

| Title ID | Package and version |
|---|---|
| `0100000000010000` | [super-mario-odyssey-1.0.0](https://github.com/igawa6/eden-duo-companions/releases/tag/super-mario-odyssey-1.0.0) |
| `0100000011D90000` | [pokemon-luminescent-platinum-1.0.2](https://github.com/igawa6/eden-duo-companions/releases/tag/pokemon-luminescent-platinum-1.0.2) |
| `010015100B514000` | [super-mario-bros-wonder-1.0.2](https://github.com/igawa6/eden-duo-companions/releases/tag/super-mario-bros-wonder-1.0.2) |
| `0100152000022000` | [mario-kart-8-deluxe-1.0.1](https://github.com/igawa6/eden-duo-companions/releases/tag/mario-kart-8-deluxe-1.0.1) |
| `010018E011D92000` | [pokemon-shining-pearl-1.0.2](https://github.com/igawa6/eden-duo-companions/releases/tag/pokemon-shining-pearl-1.0.2) |
| `01001F5010DFA000` | [pokemon-legends-arceus-1.0.0](https://github.com/igawa6/eden-duo-companions/releases/tag/pokemon-legends-arceus-1.0.0) |
| `01002DA013484000` | [skyward-sword-hd-1.0.0](https://github.com/igawa6/eden-duo-companions/releases/tag/skyward-sword-hd-1.0.0) |
| `01002E7016C46000` | [cult-of-the-lamb-1.1.0](https://github.com/igawa6/eden-duo-companions/releases/tag/cult-of-the-lamb-1.1.0) |
| `01005270232F2000` | [octopath-traveler-0-1.0.0](https://github.com/igawa6/eden-duo-companions/releases/tag/octopath-traveler-0-1.0.0) |
| `010055D009F78000` | [fire-emblem-three-houses-1.0.3](https://github.com/igawa6/eden-duo-companions/releases/tag/fire-emblem-three-houses-1.0.3) |
| `01005CA01580E000` | [persona5royal-1.1.0](https://github.com/igawa6/eden-duo-companions/releases/tag/persona5royal-1.1.0) |
| `0100606026F12000` | [final-fantasy-resonance-1.0.2](https://github.com/igawa6/eden-duo-companions/releases/tag/final-fantasy-resonance-1.0.2) |
| `01006B601380E000` | [kirbys-return-to-dream-land-deluxe-1.0.0](https://github.com/igawa6/eden-duo-companions/releases/tag/kirbys-return-to-dream-land-deluxe-1.0.0) |
| `01006BB00C6F0000` | [links-awakening-1.0.0](https://github.com/igawa6/eden-duo-companions/releases/tag/links-awakening-1.0.0) |
| `01006F8002326000` | [animal-crossing-new-horizons-1.0.0](https://github.com/igawa6/eden-duo-companions/releases/tag/animal-crossing-new-horizons-1.0.0) |
| `01007EF00011E000` | [breath-of-the-wild-1.1.0](https://github.com/igawa6/eden-duo-companions/releases/tag/breath-of-the-wild-1.1.0) |
| `01008CF01BAAC000` | [echoes-of-wisdom-1.0.2](https://github.com/igawa6/eden-duo-companions/releases/tag/echoes-of-wisdom-1.0.2) |
| `010093801237C000` | [metroid-dread-1.0.0](https://github.com/igawa6/eden-duo-companions/releases/tag/metroid-dread-1.0.0) |
| `010099A00BC1E000` | [resident-evil-4-1.0.0](https://github.com/igawa6/eden-duo-companions/releases/tag/resident-evil-4-1.0.0) |
| `0100A0F00DA68000` | [monster-sanctuary-1.0.0](https://github.com/igawa6/eden-duo-companions/releases/tag/monster-sanctuary-1.0.0) |
| `0100A6301214E000` | [fire-emblem-engage-1.0.0](https://github.com/igawa6/eden-duo-companions/releases/tag/fire-emblem-engage-1.0.0) |
| `0100B63016916000` | [my-time-at-sandrock-1.0.0](https://github.com/igawa6/eden-duo-companions/releases/tag/my-time-at-sandrock-1.0.0) |
| `0100BA4026E94000` | [castlevania-belmonts-curse-1.0.0](https://github.com/igawa6/eden-duo-companions/releases/tag/castlevania-belmonts-curse-1.0.0) |
| `0100C2901153C000` | [yoru-tomosu-1.0.0](https://github.com/igawa6/eden-duo-companions/releases/tag/yoru-tomosu-1.0.0) |
| `0100C510166F0000` | [chained-echoes-1.0.0](https://github.com/igawa6/eden-duo-companions/releases/tag/chained-echoes-1.0.0) |
| `0100F2C0115B6000` | [tears-of-the-kingdom-1.0.0](https://github.com/igawa6/eden-duo-companions/releases/tag/tears-of-the-kingdom-1.0.0) |
| `0100F43008C44000` | [pokemon-legends-z-a-1.0.0](https://github.com/igawa6/eden-duo-companions/releases/tag/pokemon-legends-z-a-1.0.0) |
| `0100F9F00C696000` | [crash-team-racing-nitro-fueled-1.0.0](https://github.com/igawa6/eden-duo-companions/releases/tag/crash-team-racing-nitro-fueled-1.0.0) |

### Hexagon host and DSP

[lsfg-hexagon v0.2.1](https://github.com/daniel-h-0/lsfg-hexagon/tree/87bfb7da742de4127ed155d93f0cc393045028a5) is distributed under GPL-3.0-or-later.
See `assets/notices/lsfg-hexagon/LICENSE` and `assets/notices/lsfg-hexagon/THIRD_PARTY_NOTICES.md`.
The following links identify the dependency notices for that host and DSP revision.

| Component in v0.2.1 | Licence | File in the APK |
|---|---|---|
| [BacterIA](https://github.com/daniel-h-0/lsfg-hexagon/blob/87bfb7da742de4127ed155d93f0cc393045028a5/LICENSES/BacterIA-MIT.txt) | MIT | `assets/notices/lsfg-hexagon/LICENSES/BacterIA-MIT.txt` |
| [Halide](https://github.com/daniel-h-0/lsfg-hexagon/blob/87bfb7da742de4127ed155d93f0cc393045028a5/LICENSES/Halide-MIT.txt) | MIT | `assets/notices/lsfg-hexagon/LICENSES/Halide-MIT.txt` |
| [QHLHub](https://github.com/daniel-h-0/lsfg-hexagon/blob/87bfb7da742de4127ed155d93f0cc393045028a5/LICENSES/QHLHub-BSD-3-Clause-Clear.txt) | BSD-3-Clause-Clear | `assets/notices/lsfg-hexagon/LICENSES/QHLHub-BSD-3-Clause-Clear.txt` |
| [QcNode](https://github.com/daniel-h-0/lsfg-hexagon/blob/87bfb7da742de4127ed155d93f0cc393045028a5/LICENSES/QcNode-BSD-3-Clause-Clear.txt) | BSD-3-Clause-Clear | `assets/notices/lsfg-hexagon/LICENSES/QcNode-BSD-3-Clause-Clear.txt` |
| [fastrpc](https://github.com/daniel-h-0/lsfg-hexagon/blob/87bfb7da742de4127ed155d93f0cc393045028a5/LICENSES/fastrpc-BSD-3-Clause.txt) | BSD-3-Clause | `assets/notices/lsfg-hexagon/LICENSES/fastrpc-BSD-3-Clause.txt` |
| [hexagon-hypervisor](https://github.com/daniel-h-0/lsfg-hexagon/blob/87bfb7da742de4127ed155d93f0cc393045028a5/LICENSES/hexagon-hypervisor-BSD-3-Clause-Clear.txt) | BSD-3-Clause-Clear | `assets/notices/lsfg-hexagon/LICENSES/hexagon-hypervisor-BSD-3-Clause-Clear.txt` |
| [lightforge-hvx](https://github.com/daniel-h-0/lsfg-hexagon/blob/87bfb7da742de4127ed155d93f0cc393045028a5/LICENSES/lightforge-hvx-MIT.txt) | MIT | `assets/notices/lsfg-hexagon/LICENSES/lightforge-hvx-MIT.txt` |
| [tinygrad](https://github.com/daniel-h-0/lsfg-hexagon/blob/87bfb7da742de4127ed155d93f0cc393045028a5/LICENSES/tinygrad-MIT.txt) | MIT | `assets/notices/lsfg-hexagon/LICENSES/tinygrad-MIT.txt` |

### NXFormat converter packages

These are the packages recorded for the converter, including build dependencies. A package listing does not establish that all its code is linked.
For dual grants we use MIT. The texts are in [Converter licence texts](#converter-licence-texts) in this file (`assets/notices/NOTICE.md`). Identical notices are printed once.

| Package and address | Version | Offered terms | Selected text |
|---|---|---|---|
| [block-buffer](https://crates.io/crates/block-buffer/0.10.4) | 0.10.4 | MIT OR Apache-2.0 | MIT (block-buffer) |
| [cc](https://crates.io/crates/cc/1.11.0) | 1.11.0 | MIT OR Apache-2.0 | MIT (cc) |
| [cfg-if](https://crates.io/crates/cfg-if/1.0.5) | 1.0.5 | MIT OR Apache-2.0 | MIT (cc) |
| [cpufeatures](https://crates.io/crates/cpufeatures/0.2.17) | 0.2.17 | MIT OR Apache-2.0 | MIT (cpufeatures) |
| [crypto-common](https://crates.io/crates/crypto-common/0.1.7) | 0.1.7 | MIT OR Apache-2.0 | MIT (crypto-common) |
| [digest](https://crates.io/crates/digest/0.10.7) | 0.10.7 | MIT OR Apache-2.0 | MIT (digest) |
| [find-msvc-tools](https://crates.io/crates/find-msvc-tools/0.1.15) | 0.1.15 | MIT OR Apache-2.0 | MIT (cc) |
| [generic-array](https://crates.io/crates/generic-array/0.14.7) | 0.14.7 | MIT | MIT (generic-array) |
| [jobserver](https://crates.io/crates/jobserver/0.1.32) | 0.1.32 | MIT OR Apache-2.0 | MIT (cc) |
| [libc](https://crates.io/crates/libc/0.2.191) | 0.2.191 | MIT OR Apache-2.0 | MIT (libc) |
| [pkg-config](https://crates.io/crates/pkg-config/0.3.34) | 0.3.34 | MIT OR Apache-2.0 | MIT (cc) |
| [same-file](https://crates.io/crates/same-file/1.0.6) | 1.0.6 | Unlicense/MIT | MIT (same-file) |
| [sha2](https://crates.io/crates/sha2/0.10.9) | 0.10.9 | MIT OR Apache-2.0 | MIT (sha2) |
| [shlex](https://crates.io/crates/shlex/2.0.1) | 2.0.1 | MIT OR Apache-2.0 | MIT (shlex) |
| [typenum](https://crates.io/crates/typenum/1.20.1) | 1.20.1 | MIT OR Apache-2.0 | MIT (typenum) |
| [version_check](https://crates.io/crates/version_check/0.9.5) | 0.9.5 | MIT/Apache-2.0 | MIT (version_check) |
| [zstd](https://crates.io/crates/zstd/0.14.3) | 0.14.3 | BSD-3-Clause | BSD-3-Clause (zstd) |
| [zstd-safe](https://crates.io/crates/zstd-safe/8.2.0) | 8.2.0 | BSD-3-Clause | BSD-3-Clause (zstd) |
| [zstd-sys](https://crates.io/crates/zstd-sys/2.1.2+zstd.1.5.7) | 2.1.2+zstd.1.5.7 | BSD-3-Clause | BSD-3-Clause (zstd), BSD-3-Clause (zstd-sys bindings) |

### Additional copyright notices

The following notices accompany the respective licence texts listed above.

- LSFG C port — Copyright 2026 Eden Emulator Project. Copyright 2025 lsfg-vk.
- Compute mesh — Copyright 2026 Hokkaido contributors and Copyright 2026 Banana Native for the port.
- Task and mesh lowering — Copyright 2026 Eden Emulator Project, Copyright 2026 azmasm and Copyright 2026 seedds.
- Decoder worker — Copyright 2026 Peanuts Native contributors.
- DSMod and shims — Copyright 2026 Eden DSMod fork, Copyright 2026 igawa6 and Copyright 2025 Eden Emulator Project.
- BCn — Copyright © 2022 Skyline Team and Contributors. Copyright 2019 The SwiftShader Authors. All Rights Reserved.
- ASTC — Copyright 2026 Eden Emulator Project. Header Copyright 2018 yuzu Emulator Project. Apache portions © 2016 The University of North Carolina at Chapel Hill.
- Vulkan-Headers — Copyright 2014-2026 and 2015-2026 The Khronos Group Inc.
- Turnip mesh patch MIT portions — Copyright © 2026 MaxsTechReview.
- KGSL — Copyright (c) 2018-2021, The Linux Foundation. All rights reserved. Copyright (c) 2022 Qualcomm Innovation Center, Inc. All rights reserved.
- SGSR 1 — Copyright (c) 2025, Qualcomm Innovation Center, Inc. All rights reserved.
- GSR2 — Copyright (c) 2024, Qualcomm Innovation Center, Inc. All rights reserved.
- Zstandard xxHash — Copyright (c) Yann Collet - Meta Platforms, Inc

#### libvpx and dav1d file notices

**libvpx**

```text
Copyright (c) 2010 The WebM project authors. All Rights Reserved.
Copyright (c) 2011 The WebM project authors. All Rights Reserved.
Copyright (c) 2012 The WebM project authors. All Rights Reserved.
Copyright (c) 2013 The WebM project authors. All Rights Reserved.
Copyright (c) 2014 The WebM project authors. All Rights Reserved.
Copyright (c) 2015 The WebM project authors. All Rights Reserved.
Copyright (c) 2016 The WebM project authors. All Rights Reserved.
Copyright (c) 2017 The WebM project authors. All Rights Reserved.
Copyright (c) 2018 The WebM project authors. All Rights Reserved.
Copyright (c) 2019 The WebM project authors. All Rights Reserved.
Copyright (c) 2020 The WebM project authors. All Rights Reserved.
Copyright (c) 2023 The WebM project authors. All Rights Reserved.
Copyright 2013 Google Inc. All Rights Reserved.
Copyright 2014 Google Inc. All Rights Reserved.
Copyright 2024 Google Inc. All Rights Reserved.
```

**dav1d**

```text
Copyright © 2015 Janne Grunau
Copyright © 2015 Martin Storsjo
Copyright © 2018, Janne Grunau
Copyright © 2018, Martin Storsjo
Copyright © 2018, Niklas Haas
Copyright © 2018, Two Orioles, LLC
Copyright © 2018, VideoLAN and dav1d authors
Copyright © 2018-2019, Two Orioles, LLC
Copyright © 2018-2019, VideoLAN and dav1d authors
Copyright © 2018-2020, VideoLAN and dav1d authors
Copyright © 2018-2021, VideoLAN and dav1d authors
Copyright © 2018-2022, Two Orioles, LLC
Copyright © 2018-2022, VideoLAN and dav1d authors
Copyright © 2018-2023, Two Orioles, LLC
Copyright © 2018-2023, VideoLAN and dav1d authors
Copyright © 2019, Martin Storsjo
Copyright © 2019, Two Orioles, LLC
Copyright © 2019, VideoLAN and dav1d authors
Copyright © 2019-2024, VideoLAN and dav1d authors
Copyright © 2020, Martin Storsjo
Copyright © 2020, Two Orioles, LLC
Copyright © 2020, VideoLAN and dav1d authors
Copyright © 2021, Martin Storsjo
Copyright © 2021, Two Orioles, LLC
Copyright © 2021, VideoLAN and dav1d authors
Copyright © 2023, Two Orioles, LLC
Copyright © 2023, VideoLAN and dav1d authors
Copyright © 2024, Arm Limited
Copyright © 2024, Janne Grunau
Copyright © 2024, Martin Storsjo
Copyright © 2024, Two Orioles, LLC
Copyright © 2024, VideoLAN and dav1d authors
All rights reserved.
```

#### NVN interface notice

```text
Copyright (c) 2020 h1k421

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```

The adapted deko3d layout and SDL controller mapping use the following zlib terms. The source credits identify the adaptations.

#### Zlib terms

```text
This software is provided 'as-is', without any express or implied
warranty.  In no event will the authors be held liable for any damages
arising from the use of this software.

Permission is granted to anyone to use this software for any purpose,
including commercial applications, and to alter it and redistribute it
freely, subject to the following restrictions:

1. The origin of this software must not be misrepresented; you must not
   claim that you wrote the original software. If you use this software
   in a product, an acknowledgment in the product documentation would be
   appreciated but is not required.
2. Altered source versions must be plainly marked as such, and must not be
   misrepresented as being the original software.
3. This notice may not be removed or altered from any source distribution.
```

#### Timer notice

```text
MIT License
Copyright (c) 2026 yogesh1239
Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:
The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.
THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```

#### DRPF notice

```text
ISC License

Copyright (c) 2021, SciresM, Kaphotics

Permission to use, copy, modify, and/or distribute this software for any
purpose with or without fee is hereby granted, provided that the above
copyright notice and this permission notice appear in all copies.

THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES
WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF
MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR
ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN AN
ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF
OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
```

#### Khronos core grammar and spirv.cs

```text
Copyright (c) 2014-2020 The Khronos Group Inc.

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and/or associated documentation files (the "Materials"),
to deal in the Materials without restriction, including without limitation
the rights to use, copy, modify, merge, publish, distribute, sublicense,
and/or sell copies of the Materials, and to permit persons to whom the
Materials are furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in
all copies or substantial portions of the Materials.

MODIFICATIONS TO THIS FILE MAY MEAN IT NO LONGER ACCURATELY REFLECTS KHRONOS
STANDARDS. THE UNMODIFIED, NORMATIVE VERSIONS OF KHRONOS SPECIFICATIONS AND
HEADER INFORMATION ARE LOCATED AT https://www.khronos.org/registry/

THE MATERIALS ARE PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS
OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL
THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
FROM,OUT OF OR IN CONNECTION WITH THE MATERIALS OR THE USE OR OTHER DEALINGS
IN THE MATERIALS.
```

#### Khronos OpenCL and GLSL grammars

```text
Copyright (c) 2014-2016 The Khronos Group Inc.

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and/or associated documentation files (the "Materials"),
to deal in the Materials without restriction, including without limitation
the rights to use, copy, modify, merge, publish, distribute, sublicense,
and/or sell copies of the Materials, and to permit persons to whom the
Materials are furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in
all copies or substantial portions of the Materials.

MODIFICATIONS TO THIS FILE MAY MEAN IT NO LONGER ACCURATELY REFLECTS KHRONOS
STANDARDS. THE UNMODIFIED, NORMATIVE VERSIONS OF KHRONOS SPECIFICATIONS AND
HEADER INFORMATION ARE LOCATED AT https://www.khronos.org/registry/

THE MATERIALS ARE PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS
OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL
THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
FROM,OUT OF OR IN CONNECTION WITH THE MATERIALS OR THE USE OR OTHER DEALINGS
IN THE MATERIALS.
```

### Converter licence texts

#### Crate notice for block-buffer

```text
Copyright (c) 2018-2019 The RustCrypto Project Developers

Permission is hereby granted, free of charge, to any
person obtaining a copy of this software and associated
documentation files (the "Software"), to deal in the
Software without restriction, including without
limitation the rights to use, copy, modify, merge,
publish, distribute, sublicense, and/or sell copies of
the Software, and to permit persons to whom the Software
is furnished to do so, subject to the following
conditions:

The above copyright notice and this permission notice
shall be included in all copies or substantial portions
of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF
ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED
TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A
PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT
SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY
CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION
OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR
IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
DEALINGS IN THE SOFTWARE.
```

#### Crate notice for cc

Also applies to cfg-if, find-msvc-tools, jobserver, pkg-config.

```text
Copyright (c) 2014 Alex Crichton

Permission is hereby granted, free of charge, to any
person obtaining a copy of this software and associated
documentation files (the "Software"), to deal in the
Software without restriction, including without
limitation the rights to use, copy, modify, merge,
publish, distribute, sublicense, and/or sell copies of
the Software, and to permit persons to whom the Software
is furnished to do so, subject to the following
conditions:

The above copyright notice and this permission notice
shall be included in all copies or substantial portions
of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF
ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED
TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A
PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT
SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY
CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION
OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR
IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
DEALINGS IN THE SOFTWARE.
```

#### Crate notice for cpufeatures

```text
Copyright (c) 2020-2025 The RustCrypto Project Developers

Permission is hereby granted, free of charge, to any
person obtaining a copy of this software and associated
documentation files (the "Software"), to deal in the
Software without restriction, including without
limitation the rights to use, copy, modify, merge,
publish, distribute, sublicense, and/or sell copies of
the Software, and to permit persons to whom the Software
is furnished to do so, subject to the following
conditions:

The above copyright notice and this permission notice
shall be included in all copies or substantial portions
of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF
ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED
TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A
PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT
SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY
CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION
OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR
IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
DEALINGS IN THE SOFTWARE.
```

#### Crate notice for crypto-common

```text
Copyright (c) 2021 RustCrypto Developers

Permission is hereby granted, free of charge, to any
person obtaining a copy of this software and associated
documentation files (the "Software"), to deal in the
Software without restriction, including without
limitation the rights to use, copy, modify, merge,
publish, distribute, sublicense, and/or sell copies of
the Software, and to permit persons to whom the Software
is furnished to do so, subject to the following
conditions:

The above copyright notice and this permission notice
shall be included in all copies or substantial portions
of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF
ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED
TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A
PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT
SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY
CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION
OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR
IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
DEALINGS IN THE SOFTWARE.
```

#### Crate notice for digest

```text
Copyright (c) 2017 Artyom Pavlov

Permission is hereby granted, free of charge, to any
person obtaining a copy of this software and associated
documentation files (the "Software"), to deal in the
Software without restriction, including without
limitation the rights to use, copy, modify, merge,
publish, distribute, sublicense, and/or sell copies of
the Software, and to permit persons to whom the Software
is furnished to do so, subject to the following
conditions:

The above copyright notice and this permission notice
shall be included in all copies or substantial portions
of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF
ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED
TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A
PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT
SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY
CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION
OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR
IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
DEALINGS IN THE SOFTWARE.
```

#### Crate notice for generic-array

```text
The MIT License (MIT)

Copyright (c) 2015 Bartłomiej Kamiński

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```

#### Crate notice for libc

```text
Copyright (c) The Rust Project Developers

Permission is hereby granted, free of charge, to any
person obtaining a copy of this software and associated
documentation files (the "Software"), to deal in the
Software without restriction, including without
limitation the rights to use, copy, modify, merge,
publish, distribute, sublicense, and/or sell copies of
the Software, and to permit persons to whom the Software
is furnished to do so, subject to the following
conditions:

The above copyright notice and this permission notice
shall be included in all copies or substantial portions
of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF
ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED
TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A
PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT
SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY
CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION
OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR
IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
DEALINGS IN THE SOFTWARE.
```

#### Crate notice for same-file

```text
The MIT License (MIT)

Copyright (c) 2017 Andrew Gallant

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in
all copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
THE SOFTWARE.
```

#### Crate notice for sha2

```text
Copyright (c) 2006-2009 Graydon Hoare
Copyright (c) 2009-2013 Mozilla Foundation
Copyright (c) 2016 Artyom Pavlov

Permission is hereby granted, free of charge, to any
person obtaining a copy of this software and associated
documentation files (the "Software"), to deal in the
Software without restriction, including without
limitation the rights to use, copy, modify, merge,
publish, distribute, sublicense, and/or sell copies of
the Software, and to permit persons to whom the Software
is furnished to do so, subject to the following
conditions:

The above copyright notice and this permission notice
shall be included in all copies or substantial portions
of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF
ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED
TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A
PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT
SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY
CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION
OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR
IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
DEALINGS IN THE SOFTWARE.
```

#### Crate notice for shlex

```text
The MIT License (MIT)

Copyright (c) 2015 Nicholas Allegra (comex).

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in
all copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
THE SOFTWARE.
```

#### Crate notice for typenum

```text
The MIT License (MIT)

Copyright (c) 2014 Paho Lurie-Gregg

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```

#### Crate notice for version_check

```text
The MIT License (MIT)
Copyright (c) 2017-2018 Sergio Benitez

Permission is hereby granted, free of charge, to any person obtaining a copy of
this software and associated documentation files (the "Software"), to deal in
the Software without restriction, including without limitation the rights to
use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of
the Software, and to permit persons to whom the Software is furnished to do so,
subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS
FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR
COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER
IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN
CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
```

#### Crate notice for zstd

Also applies to zstd-safe, zstd-sys.

```text
BSD 3-Clause License

Copyright (c) 2026, Alexandre Bury

Redistribution and use in source and binary forms, with or without
modification, are permitted provided that the following conditions are met:

1. Redistributions of source code must retain the above copyright notice, this
   list of conditions and the following disclaimer.

2. Redistributions in binary form must reproduce the above copyright notice,
   this list of conditions and the following disclaimer in the documentation
   and/or other materials provided with the distribution.

3. Neither the name of the copyright holder nor the names of its
   contributors may be used to endorse or promote products derived from
   this software without specific prior written permission.

THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE
DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE LIABLE
FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR
SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER
CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY,
OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
```

#### Crate notice for zstd-sys bindings

```text
The auto-generated bindings are under the 3-clause BSD license:

BSD License

For Zstandard software

Copyright (c) Meta Platforms, Inc. and affiliates. All rights reserved.

Redistribution and use in source and binary forms, with or without modification,
are permitted provided that the following conditions are met:

 * Redistributions of source code must retain the above copyright notice, this
   list of conditions and the following disclaimer.

 * Redistributions in binary form must reproduce the above copyright notice,
   this list of conditions and the following disclaimer in the documentation
   and/or other materials provided with the distribution.

 * Neither the name Facebook, nor Meta, nor the names of its contributors may
   be used to endorse or promote products derived from this software without
   specific prior written permission.

THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS" AND
ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED
WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE
DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE LIABLE FOR
ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES
(INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES;
LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON
ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
(INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS
SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
```

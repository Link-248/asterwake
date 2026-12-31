# The game process

C code that loads a game's own ARM64 program, answers its calls to the console's system and draws its NVN commands with Vulkan. Android and Linux share it.

| Folder | What it does |
|---|---|
| `base/` | What every module needs: logging, the operating system (`plat.h`), the selected game's settings |
| `guest/` | Loads the game's modules, its threads, system calls and memory, and the translator for 32-bit games |
| `files/` | RomFS, saves and packed game files |
| `services/` | The console's services: accounts, applets, network, time and others |
| `input/`, `media/` | Controllers, touch and motion; sound and movies |
| `gpu/` | What NVN and Vulkan share: object layouts, texture layouts, the shader library's format |
| `nvn/` | Answers the game's NVN calls and records its commands |
| `vulkan/` | Replays the recorded commands with Vulkan, builds pipelines, upscales, generates frames and presents. Start with `vka_exec.c` for submissions, `vka_draw.c` for draws and `vka_present.c` for presentation |
| `extras/` | Optional: cheats, frame rate and picture shape per engine, second screen |
| `shell/` | Starts and stops the process and connects it to the launcher |
| `tests/` | Tests that run on a computer. `vulkan/tests` and `gpu/tests` hold their module's own |

`tools/modules.toml` says which module may use which, and `./check quick` tests it. Includes start here: `#include "gpu/nvn_obj.h"`.

Shaders are translated before the game runs: [prepare](../prepare/README.md), [versions and library format](../platform/android/SHADERS.md).

To build, see [Development](../docs/development.md). To check Vulkan on a device, use the [graphics self-test](../platform/android/TESTING.md#test-2-graphics-self-test) or [capture and replay](../platform/android/TESTING.md#frame-capture-and-replay-on-the-phone).

# Architecture

Asterwake is three programs. The **launcher** (Java) shows the library and prepares games. **Preparation** (Python and native tools, on the phone) turns a game into a pack: rewritten code and a library of translated shaders. The **runtime** (C) is the process a game runs in: it answers the console's calls and draws with Vulkan. Android and Linux share it.

Each program consists of modules. A module is a folder, and [`tools/modules.toml`](../tools/modules.toml) says what it is for and which others it may use. `./check quick` compares that with the real links in the code, so the maps below cannot drift from it.

## Where a change goes

1. **Find the module by its task**, not by the file you happen to be in. If none fits, the change needs a new module or a new line in one's description, not a corner of the nearest file.
2. **Links point down only.** A module may use what the table allows and nothing else. When a lower module needs something from a higher one, it offers a hook: in C a function with a weak stand-in beside the caller, in Java a callback handed in, in Python an argument. Do not add a line to `modules.toml` to get a link through.
3. **Fix the shared cause.** A fix belongs where every game passes. Code for a single title is the last resort. It goes to `runtime/extras`, its data to `titles/<id>`, and nowhere else: a title ID in other code fails the check. `tools/known_links.txt` lists the few older ones, and that list may only get shorter, in the same way.
4. **One responsibility per file.** Divide a file when it does two things that change for different reasons, not to reach a number. A new file stays under 800 lines and a new function under 60. `tools/large.txt` lists the older ones that are larger, each with its size, and that size may only go down. After making one smaller, run `tools/sizes.py --update`. Before making one larger, move something out. If growth is worth it all the same, `tools/sizes.py --raise "why"` writes the new size with its reason, and the check shows it.
5. **A family of C files shares one header.** `vka_tex.c`, `vka_texup.c` and the other `vka_tex*.c` share `vka_tex_parts.h`, which only they include. What other modules may use stands in the module's public header (`vka.h`, `nvn.h`, `dm.h`).
6. **Add by adding a file and one row**: a service is a file in `runtime/services`, an archive format a reader in `prepare/formats` or `prepare/shaders` and a row in `scan_files.py`, a setting one row in the launcher's list.
7. **Tests check behaviour.** They call the code, or include the small file or header that holds it. If a decision cannot be tested that way, give it a file of its own. A new test never cuts a function out of a source file as text and never looks for lines of source text: both break when the code around it changes. `tools/cut_tests.txt` lists the older ones that cut, and that list may only get shorter. Test what the change can break, once, and extend the test that is there before adding another.
8. **Experiments end.** A switch that decides between two ways is measured, then one way and the switch go.
9. **Versions are numbers.** Output that changes raises its number in `versions.h`. `tools/prepared.py` says which.

## Following a Vulkan draw

Start at `draw_body` in [vka_draw.c](../runtime/vulkan/vka_draw.c). The steps share a stack `draw_ctx` from [vka_draw_ctx.h](../runtime/vulkan/vka_draw_ctx.h). Each step initializes the fields it produces. A stopped draw takes the same cleanup path as a completed one. The original draw records stay available to the later list even when primitive assembly adjusts the count.

| Step | Where to look in `runtime/vulkan` |
|---|---|
| Records, mesh or vertex stages, transform feedback, primitive and indirect source | `vka_drawstages.c` |
| Layout and index gathering, `walk_all`, both `make_images` calls, pass hazards and `rp_begin` | `vka_drawpass.c` |
| Vertex inputs, instance runs, descriptor and vertex buffer binding | `vka_drawrun.c` |
| Pipeline key and lookup, viewports, scissors and other dynamic state | `vka_drawstate.c` |
| Texture probes, render-target and grid diagnostics | `vka_drawlog.c` |
| Index data, commands for each scissor part and accounting for the whole draw | `vka_drawcmd.c` |

The host tests include `vka_draw_rules.h`, `vka_draw_clip.h` and `vka_draw_samples.h` directly for the decisions that need no command buffer.

## The modules

The arrows show what a module may use. Where a path already leads over another module, the direct arrow is left out.

<!-- made by tools/arch.py --update -->

### Runtime

```mermaid
flowchart TD
  shell --> extras
  extras --> services
  services --> input
  services --> media
  media --> nvn
  input --> nvn
  nvn --> files
  nvn --> vulkan
  vulkan --> gpu
  files --> guest
  gpu --> guest
  guest --> base
```

| Module | What it is for | May use |
|---|---|---|
| `shell` | Starts the process, takes settings and live commands. The only module that may know all others | base, guest, gpu, files, vulkan, nvn, input, media, services, extras |
| `extras` | Cheats, frame rate, second screen, engine hooks and all code for single games | base, guest, gpu, files, vulkan, nvn, input, services |
| `services` | System services: accounts, time, keyboard, network, Miis, applets | base, guest, files, vulkan, nvn, input, media |
| `media` | Sound output, the audio renderer, and film and audio decoders | base, guest, gpu, files, vulkan, nvn |
| `input` | Controllers, touch, motion and rumble | base, guest, nvn |
| `nvn` | The graphics API: answers what a game calls and records it as commands | base, guest, gpu, files, vulkan |
| `vulkan` | The renderer: turns recorded commands into Vulkan (memory, textures, shaders, pipelines, draws, upscaling, display) | base, guest, gpu |
| `files` | Game files, containers and saves | base, guest |
| `gpu` | What the graphics API and the renderer both need: the command format, pools, programs, sparse memory, written pages | base, guest |
| `guest` | Loads the game's code, answers its kernel calls, runs its threads, bridges 32-bit games | base |
| `base` | Log, clock, memory calls, the list of taken-over functions and access to the system | nothing |

### Prepare

```mermaid
flowchart TD
  pack --> rewrite
  pack --> shaders
  shaders --> survey
  rewrite --> survey
  survey --> formats
```

| Module | What it is for | May use |
|---|---|---|
| `pack` | Runs the steps and puts the finished pack together | formats, survey, rewrite, shaders |
| `shaders` | Finds the shaders, translates and adjusts them, builds the library | formats, survey |
| `rewrite` | Changes the game's code so its console calls reach the game process | formats, survey |
| `survey` | What a game is and needs, from its profile or worked out from its files | formats |
| `formats` | One reader per file format: NSO, NUP, NSP, RomFS and the archives of game engines | nothing |

### Launcher

```mermaid
flowchart TD
  home --> play
  play --> options
  options --> prepare
  prepare --> updates
  updates --> devices
  updates --> controllers
  updates --> saves
  saves --> library
  controllers --> library
  devices --> library
  library --> settings
  settings --> formats
  settings --> ui
  ui --> base
  formats --> base
```

| Module | What it is for | May use |
|---|---|---|
| `home` | The library, game pages and covers, and starts from other apps | base, formats, ui, settings, library, devices, controllers, saves, updates, prepare, options, play |
| `play` | The game screen, its overlay, touch controls and the second screen | base, formats, ui, settings, library, devices, controllers, saves, updates, prepare, options |
| `options` | The pages that show and change settings | base, formats, ui, settings, library, devices, controllers, saves, updates, prepare |
| `prepare` | The preparation queue, its steps and its screen | base, formats, ui, settings, library, devices, controllers, saves, updates |
| `updates` | App updates, problem reports and exit records | base, formats, ui, settings, library, devices, controllers, saves |
| `saves` | Backups, users and Miis | base, formats, ui, settings, library |
| `controllers` | Button mapping, motion and rumble | base, formats, ui, settings, library |
| `devices` | Graphics drivers, the NPU and device checks | base, formats, ui, settings, library |
| `library` | Everything stored about games: packs, shader libraries, saves on disk. Knows no screens | base, formats, ui, settings |
| `settings` | The stored settings and what they mean, each defined once | base, formats, ui |
| `ui` | Colours, buttons, lists and focus | base |
| `formats` | Reads and writes game files. Knows nothing about the library | base |
| `base` | Texts, JSON, logs and the link to native code | nothing |
<!-- end -->

## Checks

| Command | What it holds |
|---|---|
| `tools/arch.py` | No link that `modules.toml` does not allow, no new code that names a single game, and this page shows the modules as they are |
| `tools/sizes.py` | No new file over 800 lines, no new function over 60, and no growth of the older ones |
| `tools/cut_tests.py` | No new test that cuts functions out of a source file as text |
| `--against` in each (`tools/ratchet.py`) | Compared with main, no list of accepted exceptions is longer or larger, and no module may use more, without a reason beside the entry. `./check` and GitHub do this by themselves, on pull requests and on pushes to main |
| `tools/names.py`, `tools/lint_python.py` | No Python name that nothing defines, no new finding of the Python lint |
| `tools/map/make.py` | Nothing: it shows the modules, their links and the health of the code on main as [a page](https://link-248.github.io/asterwake/), made again after every push |
| `./check quick` | All the checks above, and the whole Android game process compiles (under a minute) |
| `./check` | The same, then every C and Python test |

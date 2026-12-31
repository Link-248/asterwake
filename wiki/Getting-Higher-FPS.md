# Getting higher FPS

A ladder of changes for a game that runs too slowly, cheapest first: each rung says what it costs. Work down it one step at a time and watch the frame rate in the [overlay](Settings-Performance#stats-while-playing) after each change. Not every game has every row; the Ocarina of Time presets, Full vegetation and Skip hidden layers here are for older packs made with its own profile.

Honest limits: the numbers below were measured on a few phones (mainly a Snapdragon 8 Elite Gen 5 class phone) and a few games. Where a rung has no measurement for a game it says "not measured yet". Results on your phone can differ; the fastest choice also depends on whether the CPU or the GPU is the limit.

## Before you start

- If you changed the recommended settings, try **Use recommended** on the game’s **Options** page ([Settings overview](Settings-Overview#recommended-for-this-phone)).
- **Allow time for pipelines to compile.** The first launch after a driver change may take longer. For a fair comparison, revisit the same scene with each driver after compilation finishes.
- **Cool phone.** A warm phone clocks down. See [Heat and battery](Heat-and-Battery).

## The ladder

| Step | Change | What it costs | When it helps |
|---|---|---|---|
| 1 | **Frame rate** to 30 (or the game's lower choices) | the game looks less smooth | the game swings between rates; a steady 30 beats 25 to 40 |
| 2 | **Resolution** one step down (or the Performance preset) | a softer picture | the GPU is the limit |
| 3 | **Game image**: a cheaper one | sharpness | the game has a neural upscaler that the app replaces |
| 4 | **Dynamic resolution** (Donkey Kong Bananza) or a game's Graphics quality | sharpness in heavy scenes | heavy scenes drop frames |
| 5 | **Controls and sound** for Full vegetation and Skip hidden layers (experimental), **Advanced > All switches** for **Shadow range** | less foliage or a few layers; shadows end sooner | the game has the option; see [the Ocarina of Time page](Game-Zelda-Ocarina-of-Time) |
| 6 | **Graphics driver**: try the other | a new shader cache to build, and it can behave differently | the game runs better on one driver |
| 7 | **Frame generation** | needs a `Lossless.dll` you own; costs GPU; the picture is one game frame behind | you want more displayed frames from a game that already holds its rate |
| 8 | **Advanced** rows | see below | testers |

Each step's "what to expect" is on [Settings: Performance](Settings-Performance).

### 1. Frame rate
No quality cost. A cap makes the game stop trying for more than you ask. For a game that cannot hold 60 it can give a steadier 30. A game that follows its frame rate runs at a normal speed when its rate drops (**Full game speed**, on by default). Do not use 40 or 45: they are not offered because games that step their logic by their frame time run at the wrong speed there.

### 2. Resolution
Measured in Ocarina of Time's Kokiri Forest on an Adreno 840 with Qualcomm's driver (Quality, below 45 °C at start): the GPU took 42.7 ms a frame (22 fps); **Performance** took 39.0 ms (24.4 fps); **Max performance** 37.2 ms (25.6 fps); **Balanced** changed nothing. The gain from the scene size was small in that spot because most of the GPU time went to per-draw and per-query cost, not to the pixels. Other games and drivers: **not measured yet** here.

### 3. Game image
Where it applies (Donkey Kong Bananza and games with the DLSS stand-in), the choices from fastest to slowest are Nearest neighbor and Bilinear, then SGSR 1 and FSR 1, then Native (the game's own network, "sharpest, slowest"). On Qualcomm's driver FSR 1 can come out too bright in some games. For Ocarina of Time on Adreno 840 (Kokiri Forest), **Native** took 48.7 ms a frame against 42.7 ms for the default, and **Bilinear** changed nothing.

### 4. Dynamic resolution
Donkey Kong Bananza only. The default range is 40 % to 100 %. A lower floor lets heavy scenes render smaller. The cost is a softer picture in those scenes. Its effect in frames per second is **not measured yet** here.

### 5. Game options
Ocarina of Time, Kokiri Forest, same test as step 2: **Full vegetation off** took 41.0 ms against 42.7 ms. **Skip hidden layers** is experimental; its gain is **not measured yet**. The game's own switches (**Max resolution**, **Texture pool ×2**) cost GPU time and memory and are off. **Unlocked frame rate** does not raise fps ("Does not raise fps"). If walls vanish on Death Mountain Trail with Qualcomm's driver, **Keep cave walls (Qualcomm)** fixes it and costs GPU time on some phones.

### 6. GPU driver
The phone's own Qualcomm driver (**System**) or a custom driver such as **Turnip** ([GPU drivers](GPU-Drivers), how to install). What the project has seen:

| Game | System | Turnip |
|---|---|---|
| Donkey Kong Bananza (`040074A01BF12000`) | about 30 fps | about 30 fps |
| Pokémon Pokopia (`0400A3A01EE4C000`) | about 60 fps | about 60 fps |
| Mario Kart World (`0400C3F00006E000`) | not compared yet | not compared yet |
| Ocarina of Time (`0400486024DEC000`, experimental) | Faster in an earlier Kokiri Forest test on Adreno 840 | Universal v3 is the current default on supported Adreno devices. The earlier comparison used a different Turnip build. |
| Mario Tennis Fever (`0400D4201C6EA000`) | the GPU stalls for about a quarter of a second at times; dark patches in the player intros | the way to go: about 60 fps through a whole tournament (about 16 minutes, one phone) |
| Splatoon Raiders (`0400380020056000`, experimental) | a white scene was seen | try Turnip if you see it |

Source for the first three rows and the table's last rows: [Game guides](Games), `docs/guides/gpu-drivers.md`, `docs/guides/experimental-games.md`. If a driver's default does not hold, pick the other and say which you used when you report a problem ([Troubleshooting](Troubleshooting)).

To compare drivers, change the driver for that game under **Options** > **Speed** > **Graphics driver**. See [GPU drivers](GPU-Drivers).

### 7. Frame generation
Frame generation adds frames; it does not make the game itself faster. It needs the GPU to do extra work, so it helps most when the game already holds its own rate. **Motion estimation resolution** (25 to 100 %) is the speed dial; the default is 50 %. A phone's cost for it is **not measured yet** here. Mario Kart World's note records runs with it on.

### 8. Advanced rows
- **Background pipelines** (on): fewer freezes on a cold cache. In Donkey Kong Bananza's heaviest area with an empty cache the worst frame went from 8.1 s to 3.7 s (one measurement).
- **RAM saver**: for phones short of RAM; writes to storage.
- **Fast cores**: not measured yet; off by default.
- **Group repeated objects** and **Older drawing method**: Qualcomm-driver speed-ups, off by default. With either on, a tester lost the GPU on Adreno 830 with Turnip in 1 to 2 of 5 starts (open). Qualcomm's own driver, Ocarina of Time, Kokiri Forest: **no change** from Older drawing method, Group repeated objects or Background pipelines.
- **Graphics timing**: Per segment lets a game's dynamic resolution see the real GPU time.

## When it still does not run well

A game that is "GPU heavy" at 20 fps on one phone may simply be too much for it. [Games](Games) lists the state of each game, and the readiness check (Settings > Help) tells whether the phone can run your games at all ([Troubleshooting](Troubleshooting)). Open an issue with the log and the driver you used.

## Sources

`titles/0400486024DEC000/README.md` (Recommended settings on Qualcomm phones), `titles/0400486024DEC000/game.tsv` (recommend rows), `docs/guides/gpu-drivers.md`, `docs/guides/experimental-games.md`, `titles/040074A01BF12000/README.md`, `platform/android/README.md`, `GameSettings.java`, `Prefs.java`.

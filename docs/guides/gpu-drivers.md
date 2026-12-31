# GPU drivers

**System** uses the Vulkan driver that came with your device. **Turnip** is Mesa's open-source Vulkan driver for
Adreno GPUs. Asterwake has been tested with both on an AYN Thor (Adreno 740).
Back to the [guides](README.md).

## Which one to use

On supported Adreno 6xx, 7xx and 8xx devices, Asterwake defaults to **Universal v3**. Look for
**Turnip c5ef4bd · Asterwake, Adreno 6xx–8xx** in the driver list. Other devices default to **System**.

A driver you pick for a game takes priority. Otherwise, the game uses its recommended driver if it has one,
then the default from Settings. On supported Adreno devices, Ocarina of Time and Kirby Air Riders
use Universal v3. Changing the default in Settings alone
won't switch these games to a different driver.

| Game | Driver |
|---|---|
| Donkey Kong Bananza (`040074A01BF12000`) | both: about 30 fps on each |
| Mario Kart World (`0400C3F00006E000`) | not compared yet |
| Pokémon Pokopia (`0400A3A01EE4C000`) | both: about 60 fps on each |
| The Legend of Zelda: Ocarina of Time (`0400486024DEC000`, experimental) | **Universal v3** on supported Adreno devices |
| Splatoon Raiders (`0400380020056000`, experimental) | a white scene was seen on System: if you see it, try Turnip |

If a game draws wrongly or crashes on one driver, try the other one and say which you used when you report it
([Troubleshooting](troubleshooting.md)).

## Install Turnip

1. Settings › **All games** › **Graphics driver** › **Install…**
2. **Download…** lists Turnip releases to download (only when you tap it), or **Pick a zip…** takes a driver zip you
   already have (a zip with a `meta.json`, as other Android emulators use).
3. Asterwake selects the newly installed driver as the default in Settings.

## Pick a driver

- Choose **System** or an installed driver in Settings › **All games** › **Graphics driver** to change the default.
- For one game, open its **Options** › **Speed** › **Graphics driver**. Choose **System** or an installed driver.
  To undo your choice, select the first option. It shows the game's recommendation or the default from Settings.
  Changes take effect the next time you start the game.
- To remove drivers, open Settings › **All games** › **Graphics driver** › **Remove…**. Check one or more installed drivers and confirm
  the list. The picker stays open. If you remove the default driver, **System** becomes the default.
  Your original ZIP files stay where they are. Bundled drivers return the next time the app starts.

Settings › **Help** › **Can this phone run it?** tests the default driver. If a game uses a different driver, Asterwake checks that
driver when you start the game. For developer details, see
[platform/android/README.md, Custom GPU drivers](../../platform/android/README.md#custom-gpu-drivers).

## Visibility settings

Open the game's **Options** › **Controls and sound** to see the visibility options available for your GPU and driver.

On Adreno 740 with the bundled Universal v3 driver, the app turns **Skip graphics waits** on for every game without
recommended settings of its own. For older Ocarina of Time packs made with the game's own profile it also recommends **Skip occlusion counts** off once it has checked the GPU. Your saved choices still take priority.

**Skip graphics waits** keeps the game's occlusion counts. On supported Turnip drivers it lets the GPU finish a group of
queries together. Universal v3 waits before publishing results, before a global draw condition needs them and when
joining command streams. Some draws still need their own waits. If the game freezes, turn this setting off and
restart the game. Include the selected driver and the game log with a report.

**Skip occlusion counts** treats each query as visible. It can reveal hidden objects and makes the wait setting
inactive. The app keeps real counts on Turnip on Adreno 8xx even if you saved a choice on another driver. Supported
8xx devices can still use **Skip graphics waits**.

### Compare the two skip settings

Save your progress and replay the same scene with the same driver. Try **Skip graphics waits** alone, then
**Skip occlusion counts** alone. Restart the game after each change. On Adreno 8xx with Turnip, compare
**Skip graphics waits** on and off. Watch for stutter and missing or unexpected objects as well as FPS.
If you see glitches or freezes, turn both settings off.

### Reading a GPU failure report

The Android renderer keeps the latest submission information in memory. A caught fatal signal, watchdog report or
GPU hang can write a **GPU state** line. Compare **done** with **queued** to see whether work remained outstanding.
**last_recorded** describes the newest recorded submission. On a hang, match the first pending fence with a
**GPU hang visibility** entry to check the number of queries and which drawing paths ran. A path flag alone cannot
identify the stalled draw. A process killed by the system may leave no final line.

To check query ordering on the host, run
`python3 platform/android/tools/thor-turnip/universal/test-query-waits.py <patched-source-tree>`
after applying the driver build patches. The test uses a C++17 compiler and checks primary and secondary command
buffers, ordering before conditional draws, and the extra barrier on Adreno 8xx.

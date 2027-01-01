# Testing the launcher on a phone

Run the [graphics self-test](#test-2-graphics-self-test) first. Then check a game with a copy of a save. Use only the test app `dev.nxnative.android`. Connect a phone with USB debugging enabled.

Set `D` to the folder containing your game dump. The examples use Donkey Kong Bananza.

```sh
D=~/switch-dumps
W=$D/040074A01BF12000-work
```

## 1. Build what goes to the phone

Follow [Build the Android app](../../docs/development.md#build-the-android-app) through the Gradle step. The phone prepares the game.

## 2. Install the APK

```sh
adb install -r app/out/nxnative-android.apk
```

Or copy the APK to the phone and open it from Files (allow installs from that app when asked).

## 3. Copy the game folder and the pack

Copy the complete dump, including the base game and any updates and add-ons. For a first Prepare, leave the pack out.

```sh
adb shell mkdir -p /sdcard/SW2
adb push "$D/DonkeyKongBananza" /sdcard/SW2/
```

If testing a local pack, copy `$W/android-pack` to `/sdcard/SW2/040074A01BF12000-work/android-pack`. Otherwise select **Prepare** when prompted. A stopped job can be resumed from Home.

## 4. All files access

Open nxnative and tap **Grant All files access**, then turn on "Allow access to manage all files" for nxnative and go back. With adb:

```sh
adb shell appops set --uid dev.nxnative.android MANAGE_EXTERNAL_STORAGE allow
```

Without it, Add game offers **A .nup file (used where it is)**, read through the file picker's permission with nothing copied, and **A dump folder (copied into the app)** ([The launcher](README.md#the-launcher)): the copy lands in `Android/data/<app>/files/games/`; both run without All files access, and Back up saves then exports a `.zip` through the picker. To try that path on a phone that has it on, turn it off first (`adb shell appops set --uid dev.nxnative.android MANAGE_EXTERNAL_STORAGE default`) and back on afterwards.

### ADB control

The launcher's adb commands in this guide (`--es game`, `add_game`, `save`, `run`, `no_pause`, `ondevice_*`, `show_when_locked`, `gpu_driver_zip`, `gpu_driver`, `pack_*`, `release_page_sample` (the release page with a sample body, `--ez release_page_sample true`); the full list is `AdbControl.EXTRAS`) work in the test app `dev.nxnative.android` as they are. The play and release apps ignore them, with a toast and the logcat line `launcher intent from <referrer> with [<extras>] ignored: ADB control is off`, until **Settings › Help › ADB control (debug)** is on: their launcher is exported, as every launcher is, so any app on the phone could otherwise add a game, start Prepare or install a GPU driver through it. The switch is off by default, asks before it turns on and is shown only in those apps; turn it off again after testing. Starting a game from a frontend (the `.Launch` and `.Open` aliases, [FRONTENDS.md](FRONTENDS.md)) is not a command and is unchanged. Ported from Anka Native 0.2.2 (EddizEge, MIT). Tests: `python3 app/tests/test_android_adbcontrol.py` (every extra the handlers read is in the list; the gate's rule on the JVM).

## 5. Add the game

Tap **Add game** and select the dump under `SW2/DonkeyKongBananza`. Check the selected version and wait for preparation. Use [a test save](#saves).

With adb, adding and starting it in one step:

```sh
adb shell am start -n dev.nxnative.android/.MainActivity --es game /sdcard/SW2/DonkeyKongBananza --ez run true
# any app (files/saves/<id> by default): --es save <folder> names the save folder, as Folders does, so a test run never opens the user's save
adb shell am start -n dev.nxnative.android/.MainActivity --es add_game /sdcard/SW2   # Add game's own path for a picked folder or .nup: all its games, one summary
```

## 6. Start it and watch the log

Start logcat before tapping **Play**.

```sh
adb logcat -c && adb logcat -v time nxnative:V DEBUG:V libc:V '*:S' | tee nxnative-logcat.txt
```

Check that the game reaches its frame loop and draws the expected picture. Record the first error if it stays black. Stop the game from the in-game panel.

**On-screen controls.** With no gamepad connected, a semi-transparent Pro Controller is drawn over the game: the left stick high and the D-pad low on the left, A / B / X / Y high and the right stick (the camera) low on the right, ZL / L and R / ZR in the top corners with − and + next to them, and small L3 / R3 (stick clicks) beside the sticks. They sit in the black bars beside the 16:9 picture as far as they fit. Several fingers work at once; each press gives a short tick (when the phone's touch vibration is on). A touch that starts on a control drives only the control; touches elsewhere in the picture are the game's touchscreen. The small round button at the top centre hides or shows them (crossed out while hidden); hold it for the settings: opacity, size and the tick, kept for the next run. They hide by themselves when a gamepad connects and come back when the last one goes. The log says `[nxlaunch] on-screen controls: 15 in a 2420x1080 view …` and `[dm] input: on-screen controls: 15, the launcher's layout`.

**In-game panel with a controller.** Mid-game, press Home or hold − and + for half a second (Settings › Controller: in-game panel): the in-game menu slides in from the left with a yellow pill on its first row and the game stops getting the controller (a button or stick held while it opened is released, nothing stays pressed). Pick a section there with A (or right): its rows show to the right of the menu, in the same drawer. In the menu up / down move the pill; in a section the D-pad or the left stick moves a yellow frame (held: it repeats), moving changes no setting: A checks a choice, and on a slider A starts adjusting (left / right change it, A keeps, B undoes), L / R switch sections (Performance, Display, Controls, General), B goes back to the menu and from there to the game. By touch Back does the same (opens the menu, goes back from a section, closes), a tap beside the drawer closes it, and a swipe in from the right edge opens the drawer on the last section; a hint says so once per install.

## 7. Send the log back

Tap **Share log** in the game list (it sends the newest run's log), or pull every log:

```sh
adb pull /sdcard/Android/data/dev.nxnative.android/files/logs/
```

If the game crashed, also send `nxnative-logcat.txt` (it has the phone's own crash report, a `DEBUG` backtrace) or `adb logcat -d -b crash`.

To see what went wrong without reading the whole log, run `python3 tools/log_digest.py <log, folder of logs or zip>` (add `--logcat <file>` and `--exit <last-exit.txt>` when you have them): about 50-80 lines with the device and driver, the stage the run reached, one verdict in the words of the app's "The game stopped unexpectedly" notice, the crash, the `[RED]` lines grouped, the symptom entries they match and the frame rate. `--filter` prints the log itself without its routine lines (`tools/log_noise.tsv`), each line with its number. Both shorten app folders and leave out key-like lines; the rules are in `tools/log_rules.tsv`.

## What the log says at each stage

Each line below starts with `[nxlaunch]` (the launcher) or `[dm]` (the host). The first stage whose line is missing is where the run stopped; the last lines before that say why.

| Stage | Line | It means |
|---|---|---|
| 1 Launcher | `[nxlaunch] env DM_ROMFS=/storage/emulated/0/SW2/DonkeyKongBananza/updates/458752/romfs` and the other `env` / `arg` lines; `hooks: window yes, input yes, lifecycle yes` | the game process started and passed the folders |
| 2 Host started | `[nxlaunch] nxhost_main starts on its own thread (8 MiB stack)`, then `[dm] build: commit …, shaders version …, profile 040074A01BF12000` | `libnxhost.so` loaded and its crash handlers are in place behind ART's |
| 3 Thread slots | `[dm] thread slots: tpidr_el0 + 0x10 → K18 +0 KTLS +8 KTLR +0x10 KGATE +0x18` | the host's slot block sits in Bionic's `TLS_SLOT_APP`; `FATAL … TLS_SLOT_APP … another library uses the slot` or `thread slot layout mismatch` stops here |
| 4 Loader done | `[dm] main: gates … keys 0/1/2/3`, `[dm] sdk: gates …`, `[dm] main: base 0x… size …`, `reloc …`, `force: … entries hit`, `[dm] sdk: NintendoSDK nnSdk-…`, `[dm] stubs=…` | both modules mapped, relocated and their code made executable; `FATAL open …` names a file missing from the pack |
| 5 First guest code and SVCs | `[dm] >>> nnosInitialize`, then `[dm] guest AS 0x4000000000 +0x270000000  heap … alias … stack …` | the game's own code runs and its first memory SVC reserved the 9.75 GiB guest block at the expected address (`guest block: … was taken, reserved at …` is fine; `[RED] guest block` is not) |
| 6 SDK start-up | `[dm] >>> nninitInitializeSdkModule`, `[dm] >>> nninitStartup`, `[dm] >>> nnMain` | the SDK initialised and the game's `nnMain` runs: guest threads, the heap and file reads from the RomFS work |
| 7 First NVN call | `[dm] [nvn] device API …` | the game asked for NVN and initialises its device |
| 8 NVN up to the first frame | `[dm] [nvn] init 0: … functions … calls \| …`, then more `[dm] [nvn] frame …` lines (each early frame, then every 300th) | the game's NVN calls up to its first present, and its frame loop runs |

Inspect `[RED]` and `UNIMPL` lines. Compare them with a working run on the same driver.

A crash prints `[dm] CRASH sig=… pc=… lr=…` with module offsets (`main+0x…`), the registers, a backtrace, a stack scan and a dump of every thread, and then the phone's own report in logcat (`F libc : Fatal signal …`, `F DEBUG : backtrace:`). `FATAL …` is the host stopping on purpose with its reason.

## Saves

A game's save is in the app's own storage (`AppStorage`): `/sdcard/Android/data/<app>/files/saves/<title ID>/`, its device save `saves/<title ID>_device/` beside it. Each app (test `dev.nxnative.android`, play `dev.nxnative.android.play`, release `dev.asterwake.android`) has its own. A save folder picked in the game's ⋯ › Folders is used as it is instead. Android deletes the app's storage with the app; the manifest's `hasFragileUserData` makes uninstalling ask whether to keep it. **Back up saves** writes to shared storage (`/sdcard/Switch2/save-backups/<title ID>/`, below), which an uninstall never touches.

If the app cannot create the save folder it tries the private one under its lock. A folder already there that the app cannot list or write stops the start with a message naming it (`GameFile.saveLocked`). Check the chosen path and copy result in the log's `[nxlaunch] save:` line.

Each game has its own save folder, `DM_TEMP` (`files/temp/<title ID>`: pipeline cache, prewarm list), DLC links (`aoc/<title ID>` in internal app storage, `/data/user/0/<app>/files`: shared storage refuses links; the log's `[nxlaunch] DLC:` line names them) and logs (`files/logs/<title ID>-<time>.log`, 10 kept per game); `env.txt` applies to every game, `files/env-<title ID>.txt` (written and `chmod 666`ed like `env.txt`) to one.

**Test agents** start from the seed: give the run its own save folder (a copy of the seed: `--es save <folder>` on the launcher's intent, or `DM_SAVE=` in `env-<title ID>.txt`, below) rather than deleting anything; never delete or overwrite the user's save folders (`Switch2/saves*`, `save-backups`, the apps' `files/saves`). To test the one-time copy, copy the seed into `saves-test/<title ID>` beside a game folder or `.nup` of your own (a new folder, say `Switch2/apptest/`; a `.nup` copies on the phone in seconds) and add that game with `--es game`. Update the seed with `adb push <save folder> /sdcard/Switch2/save-seed/` (the folder is named by the title ID). Saves are private data: never commit them.

### Packs in app storage

Prepare normally writes the pack under `files/packs/<title ID>/`. Check the location in **Folders** before replacing a test pack. A pack can also live beside a dump under `<title ID>-work/android-pack`.

From a game's page, **Export pack…** writes `banana-pack-<title ID>-<version>.zip`. **Import pack…** accepts a zip or a pack folder. `PackZip` checks the code before replacing the installed pack and keeps the old folder until the replacement is in place. A code-only pack can use the shader layer or **Prepare shaders**. See [shader updates](SHADERS.md#delta-updates) for an older library. Stop the game before either operation.

Without the pickers (test app only): `adb shell am start -n dev.nxnative.android/.MainActivity --es pack_title <title ID> [--es pack_game <game folder or .nup>] --es pack_export <folder>` (or `--es pack_import <zip or pack folder>`) runs the same for the listed game of that path (else the first of that title). Tests: `python3 app/tests/test_android_packzip.py` (round trip, zip slip, wrong titles, damaged packs, the swap).

### Save backups

A game's page (tap its tile) has **Back up saves**, **Restore saves** and **Import save** (`SaveUi`, `SaveStore`). The selected account uses `DM_SAVE` for the first user or `<DM_SAVE>_user_<uid>` for another user. Games that import both `MountSaveData` and `MountDeviceSaveData` share one device save at `<DM_SAVE>_device` (`hle_fs.c` `h_fs_MountDeviceSave`; of the Switch 2 games here neither Donkey Kong Bananza's main nor Mario Kart World 1.8.0's imports `MountDeviceSaveData`, so both have the main save only). A backup holds both: `/sdcard/Switch2/save-backups/<title ID>/<yyyyMMdd-HHmmss>/main/` and `device/`, with a manifest `<name>.manifest.tsv` beside it (the layout, the source folder, then one line per file: SHA-256, size, path). The play and the test app share that folder; the list shows which save folder a backup came from. The app never deletes a finished backup (delete old ones with a file manager or `adb shell rm -r`).

- **The lock**: every backup, restore and recovery holds `<save>.lock` (`FileChannel.lock`). A game start takes it before the save is used and keeps it while its process lives (the kernel lets it go when the process ends, also after a crash), so **Back up** / **Restore** say "is running" exactly while that game runs, and a failed start (no host for the game, a save in use, any start error) ends its `:game` process at once instead of leaving it idle with a host loaded. Play on another game while one runs is answered by the running game ("stop it first"), one game at a time. The game's screen going for good (Stop, Back, its card swiped from Recents) ends the `:game` process with it; the app's icon while a game runs returns to the game and does not end it ([The game's task](README.md#the-launcher)). Check with `adb shell ps -A | grep :game` (nothing once the screen ended) and `adb shell dumpsys activity recents` (one Asterwake card while a game shows).
- A first-user restore must include the device save if the game has one. An older account-only backup for a second user leaves the shared device save alone. A supplied empty device folder clears it.
- **Back up**: the save (both parts) is copied into `.partial-<name>/`, each file synced; the copy is compared with the save file by file (path, size, SHA-256) and the save is scanned again (a save that changed during the copy fails); the manifest is written, then the folder gets its name. Cleanup runs after the new backup has its name. For leftovers older than a day, a `.partial-*` folder that matches the manifest beside it (stopped just before its rename) gets its name; other `.partial-*` folders and manifests without their folder are removed (never a finished backup). The save is only read.
- **Restore / Import** refuses the save itself, an overlapping folder and the save's working folders. It verifies any source manifest, makes and checks a `<time>-before-restore` backup of existing data and checks each staged `<part>.restore`. An import can supply `<folder>_device` beside its main folder. Before publication of the synced `.restore-set` the old save stays intact. Afterwards a game start, backup or restore completes every listed part under the game lock. Stage 1 removes obsolete entries while the set still guarantees that no file has moved out of a copy. An empty copy here is intentional. Only when every target has its usual `.pend2` does the set go. Stage 2 moves the files into place with atomic renames. The final comparison ignores case on shared storage.

- **The journal's rules** are the same in the launcher (`SaveStore.recover`) and the host (`plat_swap_recover`, at each mount): a legacy `<save>.old` comes back when the save is missing and stays untouched when it is there; an empty marker is dropped and the next one looked at; a marker naming anything but `<save>.new`, `<save>.re` or `<save>.restore` (same folder, by real path) is refused, and so is `.pend1` whose folder is gone (stage 1 would empty the save): the save and the marker are left as they are, the host logs `[RED] save swap journal …`, and the launcher refuses the start with the reason (move the marker away to use the save). Stage 2 runs only once `.pend1` is deleted and the folder synced (also when recovery finds both markers), so a second stop can never leave `.pend1` beside an emptied copy; such a `.pend1` from older builds (its folder holds no files while the save does) is dropped with its empty folder, the save staying as it is.
- Tests: `python3 app/tests/test_android_saves.py` runs `SaveStore` and `SaveMigrate` on the desktop JVM (`app/tests/java/library`): the one-time copy (copied and checked, never over an app save, the old folder unchanged, a failed copy leaving no save to play from and copied whole at the next start, an old save with a journal or in use left alone), backups (main and device), restores with their automatic backup, a damaged backup refused, swaps stopped after the set file, after `.pend1` and inside stage 2, each journal rule, the lock held by another process, refused sources, stale leftovers, canonical paths and the case-insensitive check; and it compiles the host's journal headers for the Mac and recovers the same stopped states with both, which must leave the same files.
- `python3 app/tests/test_android_save_stops.py` uses the JDK’s bundled ASM on the temporary desktop classes to halt the JVM after each file change and starts a new one on the same folders. It checks the live files, saved backups and migration result. Run individual groups such as `SaveStops.test_copy` by adding the group name to the command.
- On the phone: back up, play a little and save, restore the backup and check the game loads the older save; `ls /sdcard/Switch2/save-backups/<title ID>/` shows both backups.

## Pause and background power

Press Home with the game running, wait, open it again: the log has `[lifecycle] background: … since the last pause or resume …` and, coming back, `[lifecycle] foreground: … in <s>` with the threads' CPU over the whole background stay (it should be a few tens of milliseconds a minute; any thread named there with real time is a busy loop to look at), then `[lifecycle] foreground, paused: the game waits for a tap`. The screen shows "Paused"; a tap logs `[lifecycle] continued: …`. The in-game panel's **Pause the game** does the same without leaving. With `DM_WATCH_STALL` set, a long pause must not end in `[RED] watchdog`.

## Diagnostic switches

The test app reads `KEY=VALUE` lines from `env.txt` at startup. Save any existing file before testing and put it back afterwards. For a clean test app, use the first command to enable diagnostics and the second after the run.

```sh
adb shell 'f=/sdcard/Android/data/dev.nxnative.android/files/env.txt; printf "DM_SVC=1\nDM_THR=1\nDM_WATCH_STALL=20\n" > $f; chmod 666 $f'
adb shell rm /sdcard/Android/data/dev.nxnative.android/files/env.txt     # back to a normal run
```

**Paths stay the launcher's.** Lines of `env.txt`, `env-<title ID>.txt` or a game's own lines (Game settings) that set `DM_SAVE`, `DM_ROMFS`, `DM_TEMP`, `DM_ROOT`, `DM_AOC_DIR` or `HOME` are not taken: the game shows a message and the log has `[nxlaunch] [RED] env: not taken: …`. One exception, in the **test app only**: `DM_SAVE=<folder>` in `env-<title ID>.txt` (never `env.txt`, which every game reads) runs that game on that folder (a copied seed, for test runs that must not touch the app's own save), locked and recovered like any save, never migrated into or seeded; the log says `[nxlaunch] test app: DM_SAVE from env-<title ID>.txt: <folder>`. The play app ignores it with the same `[RED]` line.

The `chmod` is needed: a file `adb shell` writes there belongs to the shell user, readable only by its group, which the app is not in; without it the run goes on with no switches and the log says `[nxlaunch] [RED] env.txt: … exists but cannot be read`. The log lists each switch the host got as `[nxlaunch] env KEY=VALUE`.

`DM_SVC=1` logs the memory SVCs, `DM_THR=1` the thread SVCs, `DM_FS=1` file opens, `DM_NVN_LOG=1` NVN objects, `DM_WATCH_STALL=<s>` dumps every thread when the game stops making progress for that long ([03-bringup.md](../../docs/agents/03-bringup.md)).

Run `make -C runtime/tests GAME=010015100B514000 lockspin` for the ArbitrateLock tests on an Apple Silicon Mac or x86-64 Linux. To compare two game runs, set `DM_LOCK_SPIN=0` for the baseline and `DM_LOCK_SPIN=50` for a spin of up to 50 µs. Compare the calls, sleeps, spin outcomes and time spent spinning in the `[lockspin]` lines every 10 seconds.

On an Apple Silicon Mac, `make -C runtime/tests GAME=010015100B514000 stall-dump` checks the frame stall timer, its three-dump limit and rearming after resume.

**Stalls after standing still** (long frames with thousands of major page faults in `[longframe]`): the resident keeper is on by default and logs `[vk] resident keeper: … MiB of texture pools, … MiB of shader pools and … MiB of swapped guest memory were found not in memory …` every 5 s when it found any; `DM_MEM_KEEP=0` turns it off for an A/B run, `DM_MEM_KEEP_MB=<MiB>` (32 a second) and `DM_MEM_KEEP_FLOOR_MB=<MiB>` (4096 of MemAvailable) tune it ([memory.md](../../docs/reference/memory.md#evicted-pool-and-guest-pages-read-back-on-the-games-threads-android)).

**A test crash** (test app only): `DM_TEST_CRASH=java` throws an exception on the game's main thread 10 s after the start, `DM_TEST_CRASH=native` faults on a thread of its own; the game's screen goes and the launcher shows "The game stopped unexpectedly" with the cause and Share log ([README, When the game stops unexpectedly](README.md#the-launcher)). The log has `[RED] crash:` lines (java) or `CRASH sig=11` (native); `adb shell run-as dev.nxnative.android cat files/last-exit.txt` shows the record. Remove the line afterwards.

## A game without its profile

A profile and its own host library hold for the game versions its `game.tsv` lists. The app chooses the generic host by itself (`Profile.general`, kept as the file below) for any other version, for a Switch 2 Edition's program (the phone can't prepare one with a profile), for a game this device prepared before the app had its profile, and for the titles in `Profile.GENERAL`. A game with a pack made by its own host keeps that host, so an app update never takes a prepared game away. Once that pack is removed, the game is prepared for the generic host.

An empty file `<title ID>.no-profile` in the app's `no_backup/generated-profiles` leaves the game's hand-written profile out: the app then prepares and plays it as any new game. In a debuggable build:

```bash
adb shell run-as <package> mkdir -p no_backup/generated-profiles/<title ID>
adb shell run-as <package> touch no_backup/generated-profiles/<title ID>.no-profile no_backup/generated-profiles/<title ID>/title
```

The `title` file stands for a preparation: without it, a game with a pack made by its own host goes back to that host at the next start. Start the app again, open the game's file and prepare it. This version gets a pack, a temp folder and a work folder of its own (`<title ID>-<version>-<checksum>`), so the version with the profile stays as it is and comes back when the file is removed. Compare at fixed places, with everything built in both.

## Frame capture and replay on the phone

A graphics test that boots the game and plays into the first level takes 1–3 minutes. Instead: capture one level frame once, then replay it on the phone without the game, as often as needed, in about half a minute a run (a tenth of a second of it the frame itself). The replay runs the current build's NVN → Vulkan replay (`runtime/vulkan`) on the frame's recorded commands, pool memory and textures, and reports the CPU recording time, the GPU time and the picture.

- In the game, set `DM_NVN_CAPTURE=@<seconds>:1:<path>` or `DM_NVN_CAPTURE=<frame>:1:<path>` to record one frame. Allow several GB of free space. Keep the capture and its live image outside the repository.
- The standalone `nxreplay` program needs access to the capture and the same shader library. If the game used private storage, supply a readable copy with `DM_VK_SHLIB`.

### Capturing a level frame

Create a writable directory on shared storage. For example, use `DM_NVN_CAPTURE=@100:1:/sdcard/SW2/tunnel.nvncap` in the test app's `env.txt`. Start the game, reach the scene and wait for the capture completion line. Stop the game and restore the settings before replaying.

### Replaying it

Build [nxreplay](PORTING.md) for the same title. Set `BUILD` to that build directory.

```sh
adb shell mkdir -p /data/local/tmp/nxreplay
adb push "$BUILD/nxreplay" "$BUILD/libnxhost.so" /data/local/tmp/nxreplay/
adb shell 'cd /data/local/tmp/nxreplay && chmod +x nxreplay && LD_LIBRARY_PATH=. ./nxreplay /sdcard/SW2/tunnel.nvncap --warm 3'
```

| Option | What |
|---|---|
| `--warm n` | n replays in one process, each after the one before: the first builds images and pipelines, the later ones show the steady state (use these for timing) |
| `--repeat n` | n replays, each in a fresh process |
| `--sets <file>` | one line a replay, `<name> KEY=VALUE ...` or `<name> -`: live switches compared on the same frame in one process, in the order of the lines. The first line only warms up. A set is named in the output before it is used |
| `--png <path>`, `--no-png` | where the presented image goes (default `<capture>.replay<n>.png` beside the capture), or none |
| `--list` | the textures the frame's records name, with their images (serial, size, VkFormat, GPU-written) |
| `--dump <serial>,…` | PNGs of those textures' level 0 after the last replay (`<capture>.r<n>_<serial>.png`) |
| `--dump-rt` | PNGs of every colour image the GPU wrote among them |
| `--dump-gpu` | PNGs of every colour image the GPU wrote, also those no record names (a scene target before its upscaler): `<capture>.r<n>_g<serial>_<w>x<h>_f<VkFormat>.png` |
| `--max-pixels n` | a frame that differs from the live one in at most n pixels still counts as a match |
| `--check-pools` | require all captured 4 KiB pool hashes to match on every replay, including warm and fresh repeats |
| `--sync` | wait for the GPU after every submission (the default waits only where the capture took new state in between) |
| `--out <dir>`, `--no-flip` | another folder for the PNGs; no vertical flip for a lower-left origin |

The first replay includes pipeline creation. Compare later runs and check the image against the live capture. With `--check-pools`, mismatched pool hashes also count as a failure.

## Fast test runs

For a test run to the first level, save any existing `env.txt` before replacing it with these two settings.

```sh
adb shell 'f=/sdcard/Android/data/dev.nxnative.android/files/env.txt; printf "DM_WATCH_STALL=25\nDM_FASTBOOT=1\n" > $f; chmod 666 $f'
```

`DM_FASTBOOT=1` sets the switches of the profile's `fastboot_env` that `env.txt` does not set already (each is logged as `DM_FASTBOOT: KEY=VALUE`). For Donkey Kong Bananza:

- `DM_KEYS=f1:A~0.1*3000/12`: A every 12 presented frames from the first one, instead of fixed seconds: each screen that waits for A gets it within a fifth of a second.
- `DM_MARK_DRAWS=3000`: once 5 frames in a row have 3,000 draws or more (the title has 63, the loading screen 6-9, the first level 5,500 and more), the log says `[mark] frame <n>: <draws> draws (…), <s> s from process start, wall clock <epoch>`. Wait for that line instead of a fixed time: `adb shell grep -a -m1 '\[mark\]' <newest log>`.
- `DM_MARK_KEYS_STOP=1`: no presses after the mark, so the level is not played by the script.

## Live control

For unattended runs put `DM_UNATTENDED=1` in the test environment before launch, including idle routes and scripts that send presses through `ctl.txt`. This keeps game errors in the log without waiting for someone to close a dialog. The live settings panel also uses `DM_CTL`, so that alone leaves dialogs enabled. Nonempty `DM_KEYS` still suppresses them. Leave `DM_TEST_WINDOW` unset unless testing the windows themselves.

The launcher sets `DM_CTL` to the test app's `files/ctl.txt`. The host reads new lines while the game runs. From the checkout root use `platform/android/tools/nxctl.sh` to append a command and see its response.

```sh
sh platform/android/tools/nxctl.sh env DM_VK_DRAW=0          # draws off from the next frame; env DM_VK_DRAW= clears it again
sh platform/android/tools/nxctl.sh capture 30                # one line per frame: ms, draws, passes, barriers, clears / copies, submissions, recording ms, GPU ms
sh platform/android/tools/nxctl.sh screenshot shot.png       # the next game frame (the window texture, before the present scales it) → ./shot.png
sh platform/android/tools/nxctl.sh stats                     # the last 60 frames' averages, fps, placed memory, the switches set live
sh platform/android/tools/nxctl.sh switches pool            # every switch of a group (or all; "log", "tmp"): value now, default, kind (runtime/vulkan/vka_switches.h)
sh platform/android/tools/nxctl.sh logs pool on             # log group pool on: its always-on lines and its log switches ("off" again; "all"; "logs" lists the groups)
sh platform/android/tools/nxctl.sh fps 30                    # the frame rate cap, as the in-game panel sets it (0 = the game's own)
sh platform/android/tools/nxctl.sh A~0.2                     # any other DM_CTL line: a press, dump, ...
sh platform/android/tools/nxctl.sh log 40                    # the run's last log lines (nothing sent)
```

Each `capture` frame reports the combined count of skipped draws and compute dispatches. When work is skipped, a separate `ctl: skips frame` line groups it by operation and cause. `compiling` means the pipeline was still being built. `no-pipeline` means no pipeline was available and no asynchronous build was reported. `other` includes deliberate filtering. Counters are sampled at frame boundaries, so a replay worker that falls behind can move a skip to the next interval. Keep detailed GPU profiling separate from timing comparisons because it adds stalls.

`NX_SERIAL` picks the phone (default: adb's, `ANDROID_SERIAL` or the only phone), `NX_PKG` the app (default the test app `dev.nxnative.android`). Without the script: `adb shell 'f=/sdcard/Android/data/dev.nxnative.android/files/ctl.txt; echo "env DM_VK_STATS=0" >> $f; chmod 666 $f'` (the `chmod` as for `env.txt`). `DM_CTL=` in `env.txt` turns the reader off.

An `env KEY=VALUE` line is queued and applied at the next frame boundary: the first submission after the next present, under the host's submit lock, so no submission is half recorded with the old value. It sets the value for the replay's switches and in the process environment (host switches read at use see it too), then bumps a generation counter: each switch read through `VKA_ENV` (`runtime/vulkan/vka.h`) is read again at its next use. A default run on Android writes only errors (`[RED]`, FATAL, crashes) and the lines the launcher reads: every other line belongs to a log group (`runtime/base/dm.h` "Log groups") that is off until `DM_LOG=<group>[,...]` or `all` (env.txt, read at start) or `nxctl.sh logs <group> on` turns it on; lines behind their own switch (`DM_VK_TEX_PEEK`, ...) print when that switch is set. The launcher's own info lines in logcat follow `DM_LOG=launch`.

The log line says which kind the switch is (its line in `runtime/vulkan/vka_switches.h`, the table of every switch the replay reads; `nxctl.sh switches` lists them with their values now); for example:

| Kind | Switches |
|---|---|
| live: the next frame | `DM_VK_DRAW`, `DM_VK_STATS`, `DM_VK_HANG_S`, `DM_VK_HANG_EXIT`, `DM_VK_FRAME_RATE` (a change of the game's rate after it), `DM_VK_FRAME_RATE_HOLD` (the next rate change), `DM_VK_PCACHE_SAVE_S` (the next save), `DM_VK_GPL_PROBE`, `DM_VK_GPL_GIVEUP` (the next refused library), `DM_VK_TEX_TRACK` (textures made from then on), `DM_VK_PRETRANSFORM` (makes a new swapchain), `DM_VK_FSR`, `DM_VK_FSR_SHARP` (the next present), `DM_VK_CHUNK`, `DM_VK_PASS_CLEARS`, `DM_VK_PASS_KEEP`, `DM_VK_DYN_FILTER`, `DM_VK_PROF` (each from the next submission), `DM_VK_ROWS` (the next re-upload), `DM_VK_SYNCLOG` (the game's next wait), `DM_VK_UBWC` (images made from then on; earlier ones keep theirs), `DM_VK_IMG_UPGRADE` (`0`: a texture bound as a shader image without NVN's IMAGE flag is no longer remade with storage use; the next binding), `DM_VK_NANSCAN_DUMP` (read at use), `DM_VK_TEX_STATS`, `DM_VK_TEX_STATS_LINES`, `DM_VK_TEX_STATS_LEVELS`, `DM_VK_TEX_STATS_DRAWS`, `DM_VK_TEX_STATS_TABLE` (the next frame: a fragment shader's inputs, per-channel non-zero share and maximum), `DM_VK_RT_LOG`, `DM_VK_RT_LOG_LINES` (the next pass of that size: its draws' state), `DM_VK_MESH_EMU_COND` (the next look-ahead of mesh draws through compute: `0` stops it at every render condition, as before), `DM_LSFG`, `DM_LSFG_MULT`, `DM_LSFG_TARGET`, `DM_LSFG_FLOW` (as the in-game settings) |
| restart only (logged as such) | `DM_VK_VALIDATE`, `DM_VK_PLACED`, `DM_VK_PCACHE`, `DM_VK_SHLIB`, `DM_VK_SHLIB_CHECK`, `DM_VK_GS_CLAIM`, `DM_VK_SPV_OVERRIDE`, `DM_VK_ADPF`, `DM_VK_NANSCAN`, `DM_VK_NANSCAN_STEP`, `DM_VK_NANSCAN_DRAWS`, `DM_VK_NANSCAN_SERIAL`, `DM_VK_NANSCAN_FS` (the scan's buffers and probe are set up once), `DM_VK_WORKER`, `DM_VK_WORKER_FRAMES` (the replay thread starts once), `DM_VK_TEST_HANG`, `DM_LSFG_DLL`, `DM_FPS`, `DM_VK_PREWARM`, `DM_VK_PREWARM_MAX`, `DM_VK_PREWARM_FILE` (the prewarm threads start with the first pipeline), `DM_VK_PSO_ASYNC` (its threads start with the first pipeline), `DM_VK_PSO_ASYNC_BLEND` (read at the first draw; its thread starts at the first late blended draw's miss) |

A new `DM_VK_*` switch is live when it is read with `VKA_ENV("DM_VK_…", default)` (a number; `vka_env_str` for a string) instead of `getenv`, with one line in `vka_switches.h` (its default as the call site has it, kind, group, the value `logs <group> on` gives it, whether it is a hunt-only log); one that sizes a device object or a cache is marked `restart` there, or its change must also drop that cache. An `env` line naming a `DM_VK_*` switch without a line logs a warning, and a `VKA_ENV` call site whose default is not its line's logs one line at its first read. A `VKA_ENV` call site may run on the game's thread and the replay worker at once: its cache (`vka_envc`) holds an atomic value, and only one thread at a time refreshes it, and only to a newer generation, so neither a torn nor an older value is read as current.

The frame capture counts guest dispatches. The detailed GPU profile also counts the renderer's own GSR2, FSR 1, FSR 3 and scaling compute steps. Their labels start with `host`. Only guest keys appear in the compute shader breakdown.

Run `sh platform/android/tools/nxctl.sh env DM_VK_GPUPROF=50` to time one frame in 50. Look for `gpu prof:` lines. For a timeline of the next 200 waits, use `sh platform/android/tools/nxctl.sh env DM_VK_SYNCLOG=200`. For standalone replay, set variables in the shell that starts the executable, for example `DM_VK_WORKER=0 LD_LIBRARY_PATH=. ./nxreplay /sdcard/SW2/tunnel.nvncap`. This includes recording time in the submitting thread's CPU time.

### Cold and warm playability runs

Use a separate test pack and a copied save. Keep the driver, settings and route fixed. Run once with a fresh cache, then again with the same cache. Compare time to the first frame, pauses and steady frame times. Record any background preparation that overlapped a run.

### Which shader is it

`DM_VK_SHADER_STATS=1` logs the shader sets a scene spends its draws and vertices on; `DM_VK_BISECT=<stage>:<mask>:<value>` drops the draws whose shader of that stage matches, live, to halve your way to one shader; `DM_VK_SKIP_FS` drops one pixel shader's draws; `DM_VK_SPV_OVERRIDE=<original.spv>:<patched.spv>` swaps a hand-edited module in (matched by its bytes, restart), so a fix can be tried in the shader before the translator or the host is touched ([env switches](../../docs/env_switches.tsv)).

## Test 2: graphics self-test

Install the test APK and open **Settings › Help › Graphics self-test**. It exercises Vulkan, memory mapping, a draw, a compute dispatch and presentation without game files. Watch the log with

```sh
adb logcat -c && adb logcat -v time nxnative:V DEBUG:V libc:V '*:S' | tee nxnative-selftest.txt
```

The screen turns red with a white 128×128 square near the bottom-left corner and, in the middle, a triangle checkered magenta with see-through cells (the alpha test drops them) that turns once every 6 s, in a 16:9 picture (black bars on a wider panel), with the game's on-screen controls over it: try them here (presses light up and tick, the stick knobs follow the finger; they drive nothing), and hold the top-centre button for their settings. The square must stay near the bottom-left corner in both landscape orientations (turn the phone over while it runs). The background cycles red → yellow → green → cyan → blue → magenta, about every 6 s round, for 10 s (600 frames), and then the top of the screen shows **PASS (return code 0)** in green. **FAIL** in red shows the return code: the number of failed checks, or -1 when the host has no self-test. Back returns to the game list; **Share log** then sends `selftest-<time>.log`.

The log lines, in order:

1. `[nxlaunch] graphics selftest: nxnative … ; device …`, `[nxlaunch] graphics selftest: GPU driver: system` (or the driver picked on the main screen, then `[nxlaunch] env DM_VK_DRIVER=…`) and `nxhost_vk_selftest(0x…, 600)`;
2. `[vk] device Adreno (TM) 840, Vulkan 1.4.… ; placed maps yes …, update-after-bind yes, display timing yes …`;
3. `[vk] draw path: push descriptors yes (…), vertex input dynamic state yes, null descriptors yes, 8-bit indices …, geometry yes …; uniform alignment …, storage alignment …` (what the draws use: send this line back whatever it says);
4. `[vk] window 0x…`, `[vk] selftest: 64 MiB of guest memory at 0x…, placed Vulkan memory`, `[vk] selftest: shaders made; …`;
5. `[vk] swapchain 1080x2420, 3 images, format 37, FIFO, transform 0x2 (surface 0x2: pre-rotated), …` (the panel's own orientation: the picture is drawn turned, so the compositor does not rotate it; format 37 is R8G8B8A8_UNORM), and `[vk] window frame rate 60 fps`. Turning the phone over (the other landscape) logs `[vk] surface rotation 0x2 → 0x8: new swapchain`, and the picture stays upright. `DM_VK_PRETRANSFORM=0` in `env.txt` turns pre-rotation off for a game run (`transform 0x1 (surface 0x2: the compositor rotates)`);
6. `[vk] selftest: fence 1 done; texel (1200,650) ff0000ff (want ff0000ff), texel (100,100) ffffffff (want ffffffff), event 1 (want 1)`;
7. `[vk] selftest: draw: 1 drawn, 0 skipped; triangle centre texel (640,360) ffff00ff (want ffff00ff: a white texel times the tint), texel (685,360) ff0000ff (want ff0000ff: dropped by the alpha test)`: the draw path (shader modules from a library, pipeline, set 0, the texture and sampler pools, the uniform buffer, the c1 bytes, vertex attributes, the alpha test's specialization constant and reference);
8. `[vk] selftest: dispatch: 1 run; storage words 5 and 255: 4005, 4255 (want 4005, 4255)`: a compute dispatch with a storage buffer and the driver segment c0;
   `[vk] selftest: kept staging upload: texel (10,10) 11223344 (want 11223344, the kept bytes; deadbeef would be the reused guest bytes)`: a buffer → texture copy whose recording kept its source bytes ([CPU staging recycled before a texture upload](../../docs/reference/nvn-objects.md#cpu-staging-recycled-before-a-texture-upload-tex_copy_staging));
9. `[vk] selftest: 600 frames presented to the window; 1 graphics + 1 compute pipelines (0 failed), …; passed`, then `[nxlaunch] graphics selftest returned 0: PASS`.

The return code counts the failed groups of checks: placed memory, the clear / square / event read-backs, the draw, the dispatch, the kept upload. Any `[RED] vk:` line between 4 and 9 (a pipeline that failed, a shader refused, a layout) is the thing to send back; so is a crash in the driver (`DEBUG` lines naming `vulkan.adreno.so`).

On the Android emulator the device has no `VK_EXT_map_memory_placed`: the log says `placed maps no` and `NOT placed (no placed maps): a mapped Vulkan allocation instead, for the other checks`, every other check passes (the emulator has no push descriptors, vertex input dynamic state or null descriptors, so it runs the fallbacks of those) and the test ends with FAIL (return code 1) with the triangle on screen. That is expected there; on the phone, a missing `placed maps yes` or any other mismatch is the finding to send back. The emulator reports ROTATE_90 in landscape too, so it pre-rotates; `adb emu rotate` twice exercises ROTATE_270 and the swapchain recreation.

### The game's shader library on the device's compiler

Set `DM_VK_SHLIB_CHECK=1` in `env.txt` for a diagnostic run. Inspect the shader library check in the log for refused modules, missing layouts and failed compute pipelines.

## Emulator

An ARM64 Android virtual device can exercise the launcher. Check the reported Vulkan features before interpreting graphics results. Repeat the test on a physical device with the target driver.

## Overlay and frame generation (LSFG)

The overlay is on by default: the build tag at the top left (`Asterwake test · <branch>@<commit> · <time>`, the same as the log's first line `[nxlaunch] build …`) and at the top right the throttle dot with the frame rate (`<n> fps`; `-- fps` before the first frame and while nothing is presented), the frame time and GPU time, the CPU clock caps and the battery (README, Overlay: the dot's thresholds; each item has its own switch). Turn it off in the main screen or in the controls' settings (hold the top-centre button); `DM_OVERLAY=0` in `env.txt` hides it for a run.

Frame generation needs the user's own `Lossless.dll` (Lossless Scaling for Windows):

1. Copy it to the phone, e.g. `adb push Lossless.dll /sdcard/Documents/Emulation/bios/` (or `Switch2/`, or `Download/`); or pick it with **Frame generation (LSFG)… → Pick Lossless.dll**. The dialog then says where it was found.
2. Turn **Frame generation (LSFG)** on there (or in the game's settings), choose 2x / 3x / 4x or a target rate, and the motion estimation resolution (lower is faster).
3. Start the game. The overlay shows `<game> fps → <presented> fps (LSFG)` once the game's frame rate is steady (the pacer waits about a second, and generates nothing while the game runs under 10 fps). The log: `[nxlaunch] frame generation: on; Lossless.dll from …`, `[vk] frame generation: 48 shaders from … , with the quality set` (25 and `no quality set in this DLL` for a DLL without it), `[vk] lsfg: chain WxH, flow …`, `[vk] frame generation: first 1 generated frame(s) …`, and every 15 s `[vk] fps: … (frame generation on)`.

Without a DLL (or on a GPU without what the shaders need), turning it on leaves the game running as before; the overlay says `LSFG unavailable` and the log `[RED] vk: frame generation unavailable: no Lossless.dll …`. With `env.txt` alone: `DM_LSFG=1`, `DM_LSFG_MULT=2`, `DM_LSFG_TARGET=0`, `DM_LSFG_FLOW=75`, `DM_LSFG_QUALITY=0`, `DM_LSFG_DLL=<path>`.

<a id="oodle-games-packed-on-a-pc-without-a-mac-nxoodle"></a>

## Running the game's decoder on a phone

A PC can use an ARM64 phone to run a game's decoder. Configure the [standalone Android host](PORTING.md) for the game. Set `PACK` to the local pack with its rewritten modules and `BUILD` to the configured build directory.

```sh
cmake --build "$BUILD" --target nxoodle
python3 tools/oodle_adb.py push "$BUILD" "$PACK" test
```

For the split, point `DM_OODLE_HOST` to the executable `tools/oodle_adb.py`, `DM_OODLE_MODULES` to the local modules and `DM_OODLE_ADB_MODULES` to `/data/local/tmp/nxoodle/test`.

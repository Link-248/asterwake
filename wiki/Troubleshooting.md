# Troubleshooting

Start with **Can this phone run it?** in Settings > Help, try the other graphics driver, then share a log. This page lists the common problems and how to report one.

## Can this phone run it?

Settings > **Help** > **Can this phone run it?** checks Android, memory, file access, storage, the GPU and its driver, and each game's needs. An item that needs fixing has a button that opens the right place (for example **Allow file access**). **Run again** checks again; **Share** and **Copy report** give you the report for an issue.

## Share a log

Each game start writes a log.

- The game's **Options** > **Files and mods** > **Share a log**: that game's newest log.
- Settings > **Help** > **Share a log**: the newest log of any game.

A shared log lists the settings you changed from the defaults (the Advanced switches, and any lines of your own env.txt or Extra environment), so a helper sees them without asking. Folders and secrets are left out of that list. Nothing is sent unless you share.

Attach the log (a `.zip` is best) to your issue, with your phone model, the app version and the game's version. Do not send game files. Share the log from the run that went wrong, before you start the game again.

### Lines worth knowing in a log (0.3.40)

You do not need to read the log. These lines help us, and an issue is easier to answer when it contains them:

| Line starts with | What it says |
|---|---|
| `memory maps: N of M (vm.max_map_count ...` | how close the process is to Android's limit on memory areas. Games that crash after a while on some phones ran into this limit |
| `speculative pipeline compiles ... wait` | the app paused background shader work because the map count was high |
| `GPU hang: ... part P of Q started and did not finish` | the GPU stopped answering; names the part of the frame it was in. Run again with `DM_VK_PARTLOG=1` if we ask |
| `[shaders-missing] <key>` | a shader the pack does not have ([Updates](Live-Shader-Building)) |
| `language: the game has no <xx> ... ` | the game does not ship your phone's language, so it was given the nearest one |
| `fs GetFileSize: null file handle` or `fs open ... returned descriptor 0` | a file the game tried to open was not there; names the problem instead of failing silently |
| `audren: rendered N frames`, Opus and movie decoder lines | what the game's sound did, for sound reports |
| `zstd: the frame does not decode ... all zeros there` | a `.nup` that was copied incompletely or has holes |

## Common problems

| What you see | What to try |
|---|---|
| The game isn't on the list | Use **Add game** or **+**. Settings > **Help** lists built-in profiles. Other games can work too. |
| Not in this app version | Check for an app update. A pack made with a profile may still need it. |
| The version is untested | You can choose **Try anyway** if offered. The game may look wrong or stop. |
| Update not installed | If a game, preparation or save is still running, stop it or let it finish. Tap **Retry** or **Cancel**. |
| Could not prepare | Read the card and tap **Retry** if offered. Close other apps if memory ran out. Free space if storage is full. |
| Paused | If you paused setup, tap **Resume**. |
| Low battery. Plug in | Plug the phone in. Preparation waits below 20 % when unplugged. |
| Adapting game code or Finding graphics | These steps may take a while without a count. Check the notification for progress. |
| Some graphics failed to convert | Tap **Retry**. If it fails again, report it with the log. |
| The picture is wrong or the game crashes | Try the other GPU driver ([GPU drivers](GPU-Drivers)). |
| The phone gets hot and fps drops | Let it cool; a phone cooler helps ([Heat and battery](Heat-and-Battery)). |
| The frame rate stays low after a menu or a loading screen, while other starts of the same save run fine | Turn on **Keep the chip awake** (Options > Speed; applies at the next start). The phone runs warmer with it on ([Settings: Performance](Settings-Performance#keep-the-chip-awake)). |
| The first start is slow or black | Normal for some games while the GPU driver builds its cache ([Playing](Playing#first-starts-can-be-slow)). |
| "Game file gone" or "Save folder gone" | See [Saves and storage](Saves-and-Storage). |
| A `.nup` stops right after boot with a "cannot be used as a NUP package" error | Reported on v0.2.2 for games with DLC (add-on) mounts; update the app and report if it persists. |
| A game sees no DLC | Reported on Android with a `dlc/` folder in the dump; update the app and report with the log. |
| A `.nup` game shows white or missing textures, or the log has `all zeros there` | The package file is damaged or was copied incompletely. Copy it again and compare its size or hash with the original. The app's **Copy into the app** now refuses a copy whose size differs from what the file provider reported |
| Ocarina of Time crashes at the opening and your phone is set to a language the game lacks (for example Thai) | Fixed in 0.3.40: the game now gets the nearest language it has. Not yet confirmed on a phone ([#290](https://git.eden-emu.dev/moceure/BananaNative/issues/290)) |
| **Update queued**, **Updates after play** or **Tap to update** | **Getting ready** shows **Update queued** while an update waits and **Updating** with a percentage as it runs. If you see **You can play now**, you can use the prepared version. Setup resumes when you stop playing. For **Tap to update**, tap the status to start. See [Updates](Updates). |
| A frontend starts the game but Home opens instead | Something needs you (no pack, Prepare, shaders, All files access); fix it, start again ([Playing](Playing)). |

These entries come from the project's symptom index; a fix may already be in your version, so update first.

## Settings to try

When a game stops the way a row below says, the notice "The game stopped unexpectedly" (and its **What it means** page) shows a button **Try:** with the setting's name. A tap sets that row for this game only; it applies at the next start, and **Undo** puts it back to **Auto**. The button shows only while the row is still **Auto** for the game, and once per setting and game. You can set the same rows by hand ([Settings: Advanced](Settings-Advanced)).

<!-- fix-table:begin (tools/advanced_fix.py) -->
| What you see | Game setting | What it does |
|---|---|---|
| "The game stopped unexpectedly", likely cause: Android's low-memory killer ended the game: the phone ran out of memory | Options > Advanced > All switches > search for **Soft textures**: On | Keeps large textures without their finest level: less memory, textures look a little softer. |
| "The game stopped unexpectedly": Android closed it, the phone ran out of memory | Options > Advanced > All switches > search for **Soft textures**: On | Keeps large textures without their finest level: less memory, textures look a little softer. |
<!-- fix-table:end -->

## Opening an issue

Open an [issue](https://github.com/Link-248/asterwake/issues/new/choose) with the form. It asks for:

- what happened, and what you did just before;
- the phone, its chip and RAM, and the Android version;
- the GPU driver (Options > Speed > **Graphics driver**) and its version if it is custom;
- the game's title ID and version, and the Asterwake release;
- the result of **Can this phone run it?** (**Copy report**);
- the log (**Share a log**).

Screenshots or a short video help for a wrong picture. Questions and "it runs on my phone" reports are welcome as issues too ([Device reports](Device-Reports)). Please don't attach, offer or link game files, keys or firmware.

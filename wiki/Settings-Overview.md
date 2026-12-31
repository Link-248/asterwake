# Settings overview

Asterwake has settings in three places: the **Settings** page on the home screen, each game's own page (its **Options** button), and the **in-game panel** that slides over a running game. This page says which place holds what, and which value wins when the same setting is set in more than one.

<!-- TODO screenshot: Home screen with the Settings button and a game with its Options button -->

## The three places

| Place | How to open it | What it holds | When a change applies |
|---|---|---|---|
| **Settings** (home screen) | the settings button on Home | defaults for every game, plus app-wide items (GPU driver, folders, users, help) | at the next game start |
| **Game page** | **Options** beside Play on Home | that one game's values. Tabs: **Picture**, **Speed**, **Controls and sound**, **Saves**, **Files and mods**, **Advanced** | at the next game start (a few rows are marked as live) |
| **In-game panel** | swipe in from the right edge, the phone's Back, a long press on the on-screen controls' show / hide button, or a controller (Home, or hold - and +) | the settings that can change while the game runs | at once, and kept for the next start |

Details: [Settings: Performance](Settings-Performance) · [Settings: Game](Settings-Game) · [Settings: Controls](Settings-Controls) · [Settings: Advanced](Settings-Advanced) · [The in-game panel](Side-Panel-In-Game) · [Cheats](Cheats).

## Which value wins

For a setting that exists both globally and per game, the app looks in this order and takes the first value it finds:

1. The value you set for this game (game page or in-game panel).
2. The value the game's profile **recommends for your phone** (see below), when there is one.
3. The default you set in **Settings** on the home screen.
4. The built-in default.

A game page row that follows the lower levels says **Default** or **Recommended**.

An `env.txt` file or a game's own environment lines (Advanced > Extra environment) are for testers and win over all of the above. A player does not need them.

## Recommended for this phone

Some games recommend settings for your phone based on what the graphics driver reports. If you change them, **Use recommended** on the game’s **Options** page lets you restore them. The app asks first. Your other settings stay as they are. Older layouts show a **Recommended for this phone** card with **Recommended** and **Custom**.

Each row that has a recommendation shows a **Recommended** tag, or **Changed** with a line "Recommended: …" under the value. A game without a recommendation has a **Reset to defaults** button under **Advanced**. It makes the game follow the global settings again (the Extra environment lines are kept).

Which games recommend what is on each game's page in [Games](Games).

## What is on the Settings page

| Section | Row | What it is |
|---|---|---|
| Help | **Check for updates** | shows the version; see [Updates](Updates) |
| Help | **Discord** | opens Asterwake's [Discord server](https://discord.gg/BhS2X5UZ7n) for chat, help and feedback |
| Help | **Update channel** | **Stable** (default) offers major and critical updates. **Hotfix** adds small fixes. **Preview** also includes early builds. See [Updates](Updates#update-channels). |
| Saves and files | **Back up before updates** | on (default): before an in-app update installs, every changed save is copied to `save-backups/<title ID>/` next to your games, outside the app's storage; see [Updates](Updates#back-up-before-updates) |
| Help | **Asterwake on GitHub** | opens Asterwake's project page (releases, news and how to install) in the browser |
| Look | **Language** (the app's own language: Spanish, Turkish, Chinese (Simplified and Traditional), French, Arabic, Polish, Korean, Ukrainian, German, Italian, Brazilian Portuguese, Japanese, Russian, Indonesian, Vietnamese; machine translated, not yet reviewed; "System default" follows the phone), **Home layout** (Overhaul, sideways tiles, a grid with names or a list), **Menu sounds**, **My sound** | appearance and focus sounds. Older layouts also have **Theme**, **Background** and **Card style** under Appearance |
| Look | **Colours follow the game** | on: the app's colours follow the picture of the game you are on; off: Asterwake purple on every screen |
| Look | **Menu vibration** | on (default): a short buzz when you move between or press the app's own buttons; off: no buzz in the menus. Games' rumble is set apart under Controls |
| All games | **Volume** | the app's volume for every game, 0 to 100 % in 5 % steps (100 % by default); a game's page can set its own, and the in-game panel's **Volume** slider changes it while you play. The menus' own sounds follow it too |
| All games | **Play with other apps' sound** | off (default): a game takes the sound for itself, so a video or music in another app pauses while you play; on: the game plays beside them (a video in picture-in-picture, music). A phone call still silences the game either way |
| All games | **Stats while playing** | the text over the game: [Settings: Performance](Settings-Performance#stats-while-playing) |
| Advanced | **Startup log** | on: the boot log shows over the black screen until the game draws its first frame; off: one "starting" line instead. Crashes still show either way, and the log is always saved ([Troubleshooting](Troubleshooting)). Default off |
| Advanced | **Detailed logs** | on: every log group is written to the game's log (`DM_LOG=all`), as test runs do. Heavier: for testing, not for play. Applies from the next game start. Default off |
| Look | **Companion** (two-screen devices such as the AYN Thor) | the app carries the companions of 28 games and installs them itself (an imported package of the same or a newer version stays); **Import** adds another game's package (a `.dsmod.zip`): while that game runs, its lower screen shows the companion page, and touch there goes to the page while the controller stays with the game. A package with native code asks you to trust its source first. Games without a package keep the **Lower screen** choice |
| Controls | **Screen rotation** | [Settings: Controls](Settings-Controls) |
| Controls | **On-screen buttons**, **Show / hide button**, **Open the in-game panel**, **Rumble**, **Xbox button letters**, **Button layout** | [Settings: Controls](Settings-Controls) |
| All games | **Resolution**, **Frame rate**, **Fast cores**, **Game image**, **FSR sharpness**, **Dynamic resolution** | [Settings: Performance](Settings-Performance) |
| All games | **Frame generation** | [Settings: Performance](Settings-Performance) |
| All games | **Graphics driver** | [GPU drivers](GPU-Drivers) |
| All games | **Time of day** | [Settings: Game](Settings-Game#time-of-day) |
| Advanced | **All switches** | every switch with a search box: [Settings: Advanced](Settings-Advanced) |
| Advanced | **Processor cores used** | Auto shows how many workers the device can use now. It considers available CPU cores and memory. A number sets a lower ceiling. Each start or resume of shader preparation checks the limit again. |
| Saves and files | **Users** (also on Home with two or more users: **Player ID**, **Choose a picture**, **Use an icon instead**, **Miis**: a list where **Create Mii** adds one and **Import Miis** reads another emulator's Mii database or a ZIP holding it; games that ask for a Mii see these), **Folders**, **Free up space** (removes leftovers and old files, never saves), **Keep the screen on while preparing**, **Find missing names and pictures online** (for games whose own files have none; it sends only the game's title ID) | [Saves and storage](Saves-and-Storage), [First start and Prepare](First-Start-and-Prepare) |
| Saves and files | **Import prod.keys or title.keys** | picks your own key files for encrypted game files. Asterwake keeps a private copy on the device |
| All games | **Prepare only while charging** | off (default); on: getting a game ready waits until the phone is plugged in |
| Help | **Can this phone run it?**, **Test the graphics**, **Share a log** | [Troubleshooting](Troubleshooting) |
| Advanced | **Tester settings**, **Control by computer** (off by default: while on, adb and any other app on the phone can add games, start preparing and install a graphics driver without asking you) | [Troubleshooting](Troubleshooting) |
| Help | build tag, bundled profiles | games outside the list can also be prepared |

### Tester settings

**Settings > Advanced > Tester settings** is off by default. For a game that offers **Resolution** choices (such as an older Ocarina of Time pack with presets), it shows or hides the rows made for testing: **Advanced** resolution (window and 3D scene set apart), **Game image** and **Dynamic resolution**. Values you set while it was on keep applying while the rows are hidden.

## Sources

`GameSettings.java`, `SettingsPage.java`, `Prefs.java`, `Recommend.java`, `platform/android/README.md` (Recommended settings).

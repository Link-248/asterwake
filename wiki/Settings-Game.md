# Settings: Game

Open a game’s **Options**. Look under **Controls and sound** for game language, controls and game-specific switches, and **Files and mods** for cheats. See [Settings: Performance](Settings-Performance) for **Picture** and **Speed**, and [Settings: Controls](Settings-Controls) for controller settings.

<!-- TODO screenshot: a game page, Game tab, Game options and Controls sections -->

The rows depend on the game. While its settings are unavailable, you may see only **Saves** and **Files and mods**. Asterwake can prepare games outside the list in **Settings** > **Help**.

## Game data source

**Picture** shows an NX suggestion for a readable `.nup` with a matching pack for the original game. Paired NUPs and packs with separate data mounts for multiple programs are excluded. The check reads the active version's file index and leaves your selection alone. Large compressed files may load faster in small pieces. If the data is uncompressed, keep the original. The suggestion cannot predict frame rate or memory use.

Open **Files and mods** > **Game data source** to choose a matching NX archive or **Convert to NX on this device**. Keep Asterwake open. Allow at least the NUP's size (minimum 128 MiB) plus 1 GiB of free space. The converted file may need more.

The progress bar shows the share of expected file data processed. It can pause while the converter finishes writing. Asterwake then checks the archive. You can cancel before the switch and keep playing from the original.

**Converting a game copied into the app replaces the original file.** After verification, Asterwake deletes the NUP to save space and keeps NX with a small index. The prepared pack and saves stay. NX may stutter. **Convert back to NUP** rebuilds the game and removes NX after checking the result. The NUP can use different compression or layout. Keep a separate backup if you need the exact original file.

For a NUP opened in place, conversion makes an NX copy and switches to it. Keep the original available until **Keep only NX** finishes verification. Then you can move the NUP off the device yourself. To go back, put it back in place and select **Remove NX selection**. The app verifies the NUP before removing its NX copy.

Replacement and **Keep only NX** require one NUP containing the base game and a complete pack that passes the game's shader checks. Add-ons, separate updates, other companion archives or an active second-screen companion prevent the switch to NX alone. Restore the original before preparing again.

When both formats are available, **Original format** and **NX** select the next launch source. **Keep only NX** is available only for an app conversion selected for playback. A manually chosen `.nx` still needs the original game. **Manage NX archive…** lets you remove the selection without deleting a file you picked.

## Switch 2 Edition

- With both editions available, the phone can prepare the Switch 2 Edition first. If **Play** asks, choose an edition. To switch later, use **Picture** > **Switch 2 Edition**. They share a save and need [separate packs](First-Start-and-Prepare#preparing-on-a-pc-or-a-mac).
- Use a dump folder containing both programs or a paired `.nup` with matching base records for the original and the edition. **Paired NUP support is experimental.** Only synthetic files have been tested on a computer. On-device NX conversion is unavailable for a paired NUP.

## Shaders while playing
- Under **Advanced**, this lets supported games start with a writable shader cache before all shaders are built. Games the app sets up itself need to finish the shader scan first. See [Live shader building](Live-Shader-Building).
- **When to toggle:** off if you want the game to wait for a complete shader library (a Prepare of all shaders, or an imported library) before it starts.
- **Default:** on.

## Prepare the update
- If you added a newer version, tap **Prepare the update** on the game’s page. You can still play the old version. Preparation resumes when you stop.

## Game options

Look under **Controls and sound**. Ocarina of Time’s **Full vegetation**, **Skip hidden layers** and resolution presets are for older packs made with its own profile. A fresh setup uses general settings.

### Full vegetation
- **What it does:** Ocarina of Time (`0400486024DEC000`) only. **On:** all grass and foliage. **Off:** less grass and foliage, less GPU work.
- Turn it off if you prefer less foliage to reduce GPU work. Ocarina of Time recommends **Full vegetation** on.
- **Default:** on, unless the recommendation says otherwise.

### Skip hidden layers (Experimental)
- **What it does:** skips drawing layers that the picture covers anyway ("Skips layers drawn over later"). Off: "Draws every layer".
- **What to expect:** the layers were judged hidden by eye in a few places only; expect mistakes. Shown for Ocarina of Time.
- **Default:** off.

### Skip graphics waits

On supported Adreno 7xx and 8xx drivers, **Skip graphics waits** groups GPU waits while keeping real visibility results.
If the game freezes with this on, turn it off and restart the game. Include the selected driver and game log in your report.

**Skip occlusion counts** treats every object as visible. It can reveal hidden objects and makes **Skip graphics waits**
inactive. Turnip on Adreno 8xx keeps real counts to avoid picture errors.

For older Ocarina of Time packs with their own profile on Adreno 740 with the bundled Universal v3 driver, the app recommends **Skip graphics waits** on
and **Skip occlusion counts** off after the GPU check. On the same device and driver, every
game without a recommendation of its own starts with **Skip graphics waits** on. Your saved choices take priority.

### The game's own switches
Ocarina of Time has these, each with a line saying what it does. They apply at the next start. A row that needs the game's code patched shows "Needs Prepare again: patches the game's code (Files and mods > Prepare again)" until you run Prepare again.

| Row | What the app says | Notes |
|---|---|---|
| **Max resolution** | Keeps the 3D scene at full size: sharper, more GPU work. Best with Resolution > Quality | turns on Texture pool ×2 with it |
| **Texture pool ×2** | Twice the game's starting graphics memory. Max resolution needs it | |
| **Unlocked frame rate** | Game logic follows real time, so speed holds when fps changes. Does not raise fps | |
| **Keep cave walls (Qualcomm)** | Fixes walls and rocks that vanish on Death Mountain Trail with Qualcomm's driver. Costs GPU time on some phones, try it if you see holes. No effect on Turnip | |

Default for all: off. See the game's page in [Games](Games) for the current state.

### Cheats
Under **Files and mods**, every game has a **Cheats** switch (Experimental, off by default) and a **Cheat files** sheet, where you import Atmosphère-format `.txt` files for the game's build. Ocarina of Time and Fire Emblem: Fortune's Weave also come with a file of their own. See [Cheats](Cheats).

### Link Play
- Pokémon Pokopia (`0400A3A01EE4C000`) has a **Link Play** row: an opt-in way for the phone to join a world hosted on a PC (in Recompia). You enter the host's IPv4 address, and for Internet / Tailscale its room code. It applies at the next start; the choices are **Off**, **Join PC host** (shown as **Join PC host - same Wi-Fi** or **Join PC host - Internet / Tailscale**) and, experimental, **Host a world**, where this phone hosts and shows its address (see [Multiplayer](Multiplayer)). In the game you then use PC > Link Play > Local connection > Visit.

### Online events (Pokopia, experimental)
- **What it does:** Pokémon Pokopia (`0400A3A01EE4C000`) only. Tells the game it is online (the network clock too), so events that need a connection the first time, such as Apples to Applin (2026-11-16 to 2026-12-01), can start. Nothing is sent: no network is used.
- **What to expect:** some events start, not all (the game checks more than we answer). It shows only on the game's page, not in the in-game panel. Applies at the next start.
- **Default:** off.

### Mods (experimental)
- **What it does:** under **Files and mods** for every game. Imports a mod as a .zip or a folder: replacement data files (text, textures, a translation) apply at the next start; code mods (`exefs/`, `exefs_patches/` .ips) apply after **Build with mods**. See [Mods](Mods).
- **Default:** none installed.

### Fast or Sharp
- **What it does:** picks how large a picture the game draws. **Fast** draws a smaller picture and scales it up to reduce work for the graphics chip. **Sharp** draws the full picture, which looks clearer and is more work for the graphics chip. The in-game panel has the same choice.
- **Where:** **Options** > **Picture** for games with general settings. Other games can have **TV or handheld** or **Resolution** instead.
- **When to change it:** Sharp when the game runs well and you want a clearer picture; Fast when it runs too slowly. When a game had speed to spare on Fast, the row suggests Sharp.
- **Who changes it:** your choice for a game always wins. How fast the game runs never changes the picture by itself.
- **Default:** Most Switch 2 games with this setting start on Fast and Switch 1 games on Sharp. Some versions have their own defaults. If the app sees in play that a game's sizes do not fit this (its Fast picture is very small, or no lighter than Sharp), the game starts with the other one from the next start on, unless you have chosen.

### TV or handheld
- **What it does:** starts the game as on a docked console (**Docked**) or in the hand (**Handheld**), Switch 1 and Switch 2 games alike; a Switch 2 game's graphics scale follows the mode. In games whose **Resolution** sizes are the console's own docked and handheld outputs (Mario Tennis Fever, Splatoon Raiders and older packs with profiles for Mario Kart World or Ocarina of Time), Docked starts the game at its smallest docked size (2560x1440) and Handheld at its largest handheld size (1920x1080), whatever Resolution says; Resolution's quality presets keep their 3D scene. Fast Fusion has no TV or handheld row: its Resolution is already **Docked** or **Handheld**. Applies at the next start.
- **When to toggle:** Handheld for a lighter picture and a higher frame rate; Docked for the sharper picture (more GPU work), or for features a game offers only docked.
- **Who changes it:** only you. The app never switches the mode by itself.
- **Default:** the mode the game's Resolution starts it in, else its profile's: Docked, or Handheld where the profile says so (Ocarina's Resolution presets are all handheld).

### Hold full resolution
- **What it does:** some games shrink their 3D scene by themselves when the graphics chip is busy. On a phone that often makes the picture soft and gains little speed. This setting keeps the scene at its full size. Applies at the next start.
- **When to toggle:** **On** if a game looks soft or changes its sharpness while you play; **Off** if a game is too slow and you prefer a softer picture.
- **What to expect:** a game that does not change its scene size looks and runs the same.
- **Default:** **Automatic**: on in games where it works, except for a game that is only a little too slow, which gets its own scaling back. A game with its own profile keeps what the profile sets.

### Game language
- **What it does:** the language the game starts in. **Phone's language · …** (the default) follows the phone when the game offers that language, else English (US); or pick one of the game's own languages. The list is the game's own.
- **When to toggle:** if the game shows the wrong language, or you want it in another one.
- **Default:** the phone's language.

### Volume
- **What it does:** this game's sound volume, 0 to 100 % in 5 % steps. **Default** follows the **Volume** on the Settings page; the in-game panel's **Volume** slider changes it while you play and keeps it for this game.
- **When to change:** a game much louder or quieter than the others.
- **Default:** the Settings page's Volume (100 %).

### Cover picture
- **What it does:** **Files and mods** > **Cover picture** > **Set cover picture** lets you use your own picture as the game's tile on Home and on its page. Pick a picture, then move it under the square frame (drag, pinch to zoom; with a controller the D-pad or left stick moves, L1 / R1 zooms, A confirms, B cancels) and tap **Use this**. **Reset cover** goes back to the game's own picture.
- **Where it is kept:** a small copy (at most 1024 px) inside the app. Your picture file and the game's files are not changed.
- **Default:** the game's own picture.

### Time of day
- **What it does:** for a game whose day and night cycle follows its clock (Pokopia), **Pick a date and time…** gives the game that time at its next start, or **The phone's clock** (default). The phone's own clock is never changed. It is one setting for the app, in **Settings** > **All games** and under **Controls and sound** on the game’s page.

## Controls and sound

Rumble, Button layout, Motion aiming and Xbox button letters are described in [Settings: Controls](Settings-Controls).

## Sources

`GameSettings.java`, `CheatsUi.java`, `LinkPlay.java`, `GameLanguage.java`, `TimeOfDay.java`, `Edition.java`, `titles/0400486024DEC000/game.tsv` (`option` rows), `Profile.java`.

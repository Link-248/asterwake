# Playing

How to start a game, stop it, start it from a launcher or frontend, and where its settings are. The settings themselves are on their own pages ([Settings overview](Settings-Overview)).

## Start and stop

- With up to six games, Home shows **Your games**. With more, **All games** lists them all. **Recent** shows up to six ready games you’ve played, most recent first. **New** shows ready games you haven’t played. Empty tabs stay hidden.
- **Getting ready** lists games that need work. A playable game being updated keeps its usual place too. A progress card follows the covers in **Recent** and comes first in **New**. **Recent** may show fewer games to make room. In **Your games**, the card appears if the game would be out of view. The card says **Getting ready** or **You can play now**, with **Waiting: N** if more games are queued. There’s no separate progress card in **All games**. Tap the card to open that game in **Getting ready**.
- When you see **Ready to play**, tap **Play** on Home. If something is missing (pack, shaders, file access) the app says so before it starts, with the reason.
- Stop with the in-game panel > **Stop the game** ([Side panel in game](Side-Panel-In-Game)). Stop the game before you back up, restore or import a save.
- If you changed a recommended setting, **Use recommended** on the game's **Options** page lets you restore it.
- Game language follows the phone (Polish and Thai too, where the game has them) or can be set per game.

## Settings

- **Game menu**: press and hold a game on Home (on a controller, hold **X** on it). The menu has **Set cover picture**, **Rename game** and **Remove game…**. With a controller, a strip at the bottom of Home shows the buttons.
- In the older layouts, **Move** lifts the game: move it with the arrows (a grid also moves up and down) or drag it, **A** or a tap puts it down, **B** cancels. The order is kept.
- **Set cover picture** picks a picture from your phone and lets you pan and zoom it under a frame (touch, or D-pad to move and the triggers to zoom, **A** confirms). The game's own picture comes back with **Reset cover**. The picture is kept inside the app only.
- **Rename game** gives the game your own name on Home and on its page (up to 60 characters). **Reset name** (in the same menu once you renamed it) brings back the game's own name. The name stays when you add the same game again.
- **Remove game…** shows what it will delete and asks before removing the card and the game's data in app storage. That can include the pack, shaders, work files, logs, cover, copied or imported game and any NX conversion and recovery index. **An NX archive may be your only copy.** Keep a backup outside the app. Your saves and external game files stay.
- **Home layout**: Settings > **Look** > **Home layout** offers **Overhaul** (the default), **Sideways tiles**, **Grid with names** or **List**.
- **Card style**: In the older layouts, Settings > Appearance > **Card style** picks the shape of the game cards: **Square** (the default), **Portrait** (3:4, a box's shape) or **Wide** (16:9). The picture fills the card and is cropped to its shape, never stretched.
- With no game added, Home shows **Add your first game**. Tap **Add game**. Once you have games, use **+**.
- **App language**: Settings > Look > Language (the app's own text; the game's language is set per game).
- **Settings** (the sliders at the top of Home) holds the defaults for every game: overlay, on-screen controls, resolution, frame rate cap, frame generation, button mapping and more.
- A ready game’s **Options** override them. While it’s getting ready, look for **More** or, after a failure, **Details**. See [Settings overview](Settings-Overview).

## Controls

On-screen buttons with a layout editor, gamepad support, and phone motion are available; a text box appears for games that ask you to type. Fold-aware layouts switch live between the outer and inner screen of a foldable. Details: [Settings: controls](Settings-Controls).

## Starting from a frontend or home screen

Frontends can send Asterwake a game file or title ID. Opening a new file by path needs **All files access**. Without it, a frontend can launch a file you already picked, an app copy by title ID or a game kept only as NX by its original path.

- A game that is ready to play starts at once, with no launcher screen. When you stop it, the frontend comes back, or the home screen if you used a shortcut. A game you start in Asterwake ends in Asterwake.
- If something needs you (no pack, Prepare, shaders to update, file access), Home opens with the game; fix it, then start again from the frontend.
- On supported launchers, **Options** > **Files and mods** has **Add to home screen**, which pins a shortcut with its name and the game's picture: your own cover if you set one, else the game's own icon, else a plain tile with its first letter.
- Frontends need no change of their own, but until one ships Asterwake in its emulator list you add it once by hand with the component `dev.asterwake.android/dev.asterwake.android.Launch`. Examples for ES-DE are in the project's FRONTENDS note in the repository (`platform/android/FRONTENDS.md`).

## First starts can be slow

Some games build GPU pipelines the first time they see each shader, so the first start can sit on the loading screen and the first minutes can stutter. Ocarina of Time (`0400486024DEC000`) is the clearest case; later starts can reuse the cache. See [Games](Games) and [Getting higher FPS](Getting-Higher-FPS). A hot phone makes it slower ([Heat and battery](Heat-and-Battery)).

## Frame generation

Lossless Scaling's frame generation is built in (2x, 3x, 4x, or a target of 60 / 90 / 120 fps), with some added latency. It needs your own `Lossless.dll`, put in `Download/` or picked in Settings > All games > Frame generation. Not included and not provided by the project.

<!-- TODO screenshot: Home with a ready game card -->

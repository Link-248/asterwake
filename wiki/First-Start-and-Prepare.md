# First start and Prepare

Asterwake prepares a **pack** with the game’s code rewritten for Android and its shaders translated for Vulkan. You can prepare it on the phone, a Windows PC or a Mac.

## Phone only

The app normally prepares the graphics before you play. It can build some missing shaders [while you play](Live-Shader-Building).

1. **Copy your dump** to the phone, for example to `Switch2/DonkeyKongBananza`.
2. [Install the app](Installation) and allow **All files access** (or skip it, see [Saves and storage](Saves-and-Storage#storage-access)).
3. Tap **Add game** or **+** on Home and pick your `.nup` or a file inside the dump folder. If asked, allow **All files access** or choose **Copy its dump folder**. You can also pick an NSP, XCI, NSZ or XCZ file. For encrypted imports, supply your own `prod.keys` and, if asked, `title.keys`. For an [update](Games#add-a-game-update), the app reuses an accessible original or asks for the base game.
4. The app checks the game and starts preparing it. If it asks, tap **Prepare**.
5. When Home says it is ready, tap **Play** ([Playing](Playing)).

What to expect while it prepares:

- **Getting ready** on Home shows progress. **Queued** means a game is waiting. The next game is marked **Next**, the others **Waiting**. **Update queued** means a playable game has an update waiting. If you see **You can play now**, you can play the prepared version. **Resumes after play** means setup continues when you stop playing.
- Tap **Pause** to stop and **Resume** to continue. **Do this first** moves a waiting game to the front of the line. **Only while charging** at the top of **Getting ready** makes preparation wait for power. The card says **Plug in to continue**.
- If you allow notifications, the notification shows the game, percentage and status: **Preparing**, **Waiting**, **Paused** or **Failed**. Expand it for the step or reason, such as **You paused setup**. You can **Pause** while it runs or waits, **Resume** after a manual pause or **Retry** after a failure. When it finishes, the notification says **Ready**.
- Keep the phone on the charger. If the screen going off stops it, turn on Settings > **Saves and files** > **Keep the screen on while preparing**.
- Android manages temperature. See [Heat and battery](Heat-and-Battery). If the battery falls below 20 % while unplugged, plug the phone in to continue.
- **How long** depends on the game and the phone.
- Prepare is incremental: later runs reuse existing shaders and only rewrite code when its key changes.
- If it fails, the card says why and offers **Retry**. Close other apps if memory ran out; free space if storage is full.
- A computer is recommended for Mario Kart World (`0400C3F00006E000`).

## Preparing on a PC or a Mac

A Mac prepares Donkey Kong Bananza (`040074A01BF12000`) in about 10-15 minutes. The Mac packer is tested; the Windows one is new and not yet tested on a real PC, so please report how it goes.

1. Get the project's repository from the [official site](https://github.com/Link-248/asterwake) (clone or download). Double-click `prepare\pack\bananative.bat` (Windows) or `prepare/pack/bananative.command` (Mac).
2. The first time, it asks for a folder for its tools and installs them there (Python, the shader tools and the .NET runtime, about 400 MB).
3. In the window, pick the game (**.nup file...** or **Dump folder...**) and click **Prepare**. **Stop** ends it; the next run goes on from where it stopped.
4. The pack ends up in `<title ID>-work/android-pack` next to the game folder (about 250-400 MB). **Show pack** opens it.
5. Copy the game folder or `.nup` to the phone. With **All files access** on, put `<title ID>-work/android-pack` beside it, then add the game as above. You can also choose **Import pack…** > **A pack folder (with pack.tsv and shaders/)** at the Prepare prompt.

The window prepares the original game. For a [Switch 2 Edition](Settings-Game#switch-2-edition) with a bundled profile, make a second pack from the same dump. In the packer's environment, run `python3 prepare/pack/pack_android.py Game.nup --program 1`, replacing `Game.nup` with your NUP or dump folder path. Copy `<edition title ID>-work/android-pack` beside the game too. The phone can also prepare the edition and may prepare it first. Switch under **Options** > **Picture** > **Switch 2 Edition**.

If it fails, the window's log and tool check say what is missing; `prepare/pack/bananative.command check` (or `prepare\pack\bananative.bat check`) checks the tools again.

## Moving a pack between phones

Under the game’s **Options** > **Files and mods**, **Export pack…** writes a zip you can move to another phone. **Import pack…** takes a zip or a pack folder. Both need All files access. See [Updates](Updates#after-an-app-update) for what happens to the shaders after an app update.

## Version warnings

You don’t need to add a profile. Asterwake can prepare a game or version it doesn’t know. If it asks, choose **Try anyway**. Some games still use settings that come with the app. See [Games](Games).

<!-- TODO screenshot: the Prepare progress card -->

## Next

[Playing](Playing) · [Troubleshooting](Troubleshooting)

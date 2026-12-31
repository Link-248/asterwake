# Preparing a game on a PC or a Mac

Each game is prepared once: its code is rewritten for Android and its shaders are translated for Vulkan. The result is
the game's **pack**. A computer does this much faster than the phone: a Mac prepares Donkey Kong Bananza
(`040074A01BF12000`) in about 10-15 minutes. Back to the [guides](README.md).

## 1. Get the packer

Get this repository from [GitHub](https://github.com/Link-248/asterwake) (clone it, or download it). The packer is in its `scripts` folder:

- **Windows:** `prepare\pack\bananative.bat`. New and not yet tested on a real PC — please report how it goes.
- **Mac:** `prepare/pack/bananative.command`. Tested.

## 2. First start

Double-click the packer (or run it in a terminal). The first time, it asks for a folder for its tools and installs them
there by itself: Python, the shader tools and the .NET runtime, about 400 MB. The drive with your dumps is a good
place. If you already have a working environment, it uses that one. Later starts open the window right away.

## 3. Prepare the game

1. In the window, pick your game: **.nup file…** or **Dump folder…** (the folder with `base/`). The window shows what
   it found and checks its tools.
2. Click **Prepare**. The progress bar follows the code rewrite, the shader split and the shader build. **Stop** ends
   it; the next run goes on from where it stopped.
3. When it is done, the pack is in `<title ID>-work/android-pack` next to the game folder, for example
   `Switch2/040074A01BF12000-work/android-pack` (about 250-400 MB). **Show pack** opens it.

The same from the command line:

```sh
prepare/pack/bananative.command pack /path/to/Switch2/DonkeyKongBananza     # Mac
prepare\pack\bananative.bat pack D:\Switch2\DonkeyKongBananza               # Windows
```

The window prepares the original game. If your dump folder or [paired NUP](../../platform/android/NUP.md#choosing-an-edition)
also holds a Switch 2 Edition with a bundled profile, run the same pack command with `--program 1` after the game path.
For example, use `python3 prepare/pack/pack_android.py Game.nup --program 1` in the packer's environment. Keep both packs.
You can also let the phone prepare the edition. It may prepare it first. To switch, use **Options** › **Picture** › **Switch 2 Edition**.

## 4. Get the pack onto the phone

Copy the same game folder or `.nup` to the phone. Turn on [All files access](storage-access.md) for pack discovery
or import. When you tap **Add game**, pick the `.nup` or a file inside the dump folder.

- To have the app find the pack automatically, copy it beside the game before adding it, for example to
  `Switch2/040074A01BF12000-work/android-pack`. Only `android-pack` needs copying. For a Switch 2 Edition, put its
  separate pack at `<edition title ID>-work/android-pack` beside the game too.
- To import the original game's pack, copy `android-pack` anywhere on the phone. At **Prepare …?**, tap
  **Import pack…** › **A pack folder (with pack.tsv and shaders/)** and pick it. Once the import finishes, you can
  delete the transferred folder. **Use an existing pack…** uses the folder where it is, so keep it in place.

For a game already on the list, open the game's **Options** › **Files and mods** › **Import pack…**. You can also import a zip
made with **Export pack…** ([Packs and app updates](packs-and-updates.md)).

## Play from an NXFormat archive on Android

**Picture** and **Files and mods** show a suggestion for a readable `.nup` with a matching pack for the
original game. Paired NUPs and packs that mount separate RomFS data for multiple programs are excluded.
The app checks compression in the active version's file index without decoding assets.
When a compressed file expands to at least 64 MiB,
the default NUP reader can write it to a temporary file. NX may help with small reads from that file.
Original uncompressed data is already directly readable. The suggestion never converts a game or changes its source.
It does not measure load times, frame rate or RAM.

In the Overhaul look, such a game offers **Convert to NX on this device** on the first page of its options and on
the screen that says it is ready to play. The app asks before it converts. Other games show the assessment only under
**Files and mods**.

Switching tabs on the same game reuses the result. Asterwake remembers the assessment across restarts.
Reopening the game page checks the original archive header, pack version and build details. For on-disk
games it also checks neighboring archive names, sizes and modification times in case an update changed.
If those inputs change, Asterwake checks the index again. Playback still validates the selected files independently.

Open **Files and mods** › **Game data source** › **Convert to NX on this device**. Keep the app open.
Conversion needs free space for at least the size of the NUP (minimum 128 MiB) plus 1 GiB. The final archive
may need more. NX playback may stutter.

- **For a NUP in app storage, conversion replaces the NUP.** After verification, Asterwake deletes its NUP and
  keeps the NX archive, a recovery index, the prepared pack and saves. **Convert back to NUP** checks the rebuilt
  game files by hash before removing NX and the index. Compression and layout may change. Keep a backup of the original.
  A game with add-ons, a companion archive or an active second-screen companion keeps its NUP beside the NX copy.
- **For an external NUP**, conversion creates an NX copy and switches to it. Keep the original available until
  **Keep only NX** finishes verification. You can then move the NUP yourself. To return to it, put it back in
  place and select **Remove NX selection**. The app checks the NUP before deleting its NX copy.

Replacement and **Keep only NX** need a complete pack that passes the game's shader checks. The NUP must
contain the base game. Add-ons, companion archives (including separate updates) and active second-screen
companions block both options. **Keep only NX** applies only to an app conversion selected for playback.
Restore the NUP before preparing again.

When both formats are available, **Original format** and **NX** select the next launch source.

On a computer, convert the NUP with
[NXConvert](https://github.com/fab918/nxformat/releases):

```sh
nxconvert pack-nup Game.nup Game.nx --platform switch2 --no-trail
```

Use `--platform switch1` for a Switch game. The example above is for a Switch 2 game.

On the existing game card, open **Files and mods** › **Game data source** › **Choose NX archive…** and select the
converted file. Asterwake checks the version, module build IDs and any game-specific RomFS markers. The game reads
RomFS from NX while the pack, saves and linked add-ons keep their existing paths. Keep the original available for
playback and **Prepare again**. Archives need materialized RomFS and ExeFS paths, as made by `pack-nup` or `pack-tree`.

## Import an NXFormat archive

To use your own decrypted `.nx` archive, install the NXConvert CLI (1.0.4 or later) and put `nxconvert` on your PATH.
Keep enough free space for the extracted game. [NXConvert releases](https://github.com/fab918/nxformat/releases)

```sh
python3 prepare/pack/import_nx.py /path/to/Game.nx /path/to/Game
```

Use a new output folder. An archive with several applications produces one dump folder for each application under it.
Select the dump in the desktop packer, or copy it to the phone and pick a file inside it with **Add game**.

The command-line packer also takes the archive itself, for example `prepare/pack/bananative.command pack /path/to/Game.nx`
or `platform/linux/tools/linux-pack.sh /path/to/Game.nx`. It extracts the archive to `/path/to/Game` first, packs from there and
uses the same folder the next time. If the archive has several applications, it names their folders so you can pack one.

## If it fails

- The window's log and its tool check say what is missing. `prepare/pack/bananative.command check` (or
  `prepare\pack\bananative.bat check`) checks the tools again.
- Open an issue as described in [Troubleshooting](troubleshooting.md), with the packer's log.

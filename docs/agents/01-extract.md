# 01 — The dump folder

## Dump folder

- The console layout for a dump folder is described in [gamedump.py](../../prepare/formats/gamedump.py).

  ```
  <dump folder>/
    base/program/0/exefs/    main.npdm, main, sdk, rtld, subsdk* (NSO modules)
    base/program/0/romfs/    the base game's RomFS tree
    updates/<version>/program/0/exefs/   an update's code modules (optional; <version> is the title version in decimal, 458752 = 0x70000)
    updates/<version>/program/0/romfs/   the update's RomFS: the whole patched tree the game sees, not a patch
    updates/<version>/program/0/control/ title information
    updates/<version>/program/1/         a Switch 2 Edition's second program (exefs/, romfs/, control/): its own profile and pack
    dlc/<DLC title ID>/<version>/base/program/0/romfs/                     add-on content (optional; the DLC title ID in hex)
    dlc/<DLC title ID>/<version>/updates/<patch version>/program/0/romfs/  its data patch: the add-on with the patch applied
  ```

  - Program 0 is the game (`gamedump.package_root`, the launcher's `DumpLayout.root`). A Switch 2 Edition's `program/1/` is another program (its own `0400…` title, the application's ID with the index in its low byte), which no profile of the program-0 title runs: it has a profile of its own under that ID, `pack_android.py --program 1` packs it from the newest version that has it (`gamedump.program_dir`), and the launcher's game page switches the card between the two programs (`Edition.java`), one save for both, the card showing program 1's own icon and details then. It mounts program 0's RomFS through the indexed `MountRom` (`DM_ROMFS_PROGRAM_<n>`, `runtime/files/hle_fs.c`) and reads the application's add-ons. A [paired NUP](../../platform/android/NUP.md#choosing-an-edition) exposes program 1 when both base IDs and their executable metadata identify the two editions. When a program and a data content share an index, OunceCake puts them in `program/<index>/program/` and `.../data/`.
  - Of an add-on, the newest data patch's RomFS is used, else the base's: like an update's, it is the patched tree. Of several add-on versions, the highest is used, as the console keeps one installed (`gamedump.dlc_romfs`).
  - Each package's content meta record (`program/<index>/meta/*.cnmt`, read by [`prepare/formats/cnmt.py`](../../prepare/formats/cnmt.py); the Switch 2 writes switchbrew's Switch 1 layout) is checked when the dump has one: an add-on folder's record is that add-on, and its data patch's record names it (`DataId`) and is the one it names (`DataPatchId`). `pack_android.py` prints a `[RED]` line when the game version it packs is below an add-on's `RequiredApplicationVersion` (`gamedump.dlc_required_version`).
  - The flattened layout also works. Program 0 uses `base/exefs/` and `base/romfs/` or their counterparts under `updates/<version>/`. Other programs use `program<index>/`. A single version can have `exefs/` and `romfs/` at the root.

- A `.nup` file (one file holding base, updates and add-ons, [platform/android/NUP.md](../../platform/android/NUP.md)) stands for such a folder on Android and in `gamedump.py`.
- The title ID is the program ID in `main.npdm`. A dump in the console's layout has its control data, each version's `program/0/control/` (`<version>/control/` flattened): `control.nacp` and a JPEG icon per language, `icon_<Language>.dat`. The Android launcher shows the newest version's name (for a game without a profile), icon, display version and publisher (`DumpLayout.details`, `Nacp.java`; [`prepare/formats/nacp.py`](../../prepare/formats/nacp.py) reads the same).
- An update's RomFS is packed on its own, never laid over the base (Donkey Kong Bananza 458752 drops 42 base files). An update without code modules of its own runs the base game's (`gamedump.version_part`).

## ExeFS / RomFS

- ExeFS holds `main.npdm`, `rtld` (usually), `main`, `sdk` and sometimes `subsdk*` modules (NSO). D2R and Mario both had only `main` + `sdk` worth loading.
- Use the ExeFS for the build you are analysing. Keep the base and each update in their own folders.
- After an update, find every address the host or rewriter hard-codes for the old build (`CUTS` / `OBS` / `FRAME_STEP` in the profile's `patches.py` or `prepare/rewrite/sdk_patches.py`, `->base + 0x…` in the host) and carry it over with `python3 prepare/rewrite/nso_fnmap.py <old.orig.bin> <new.orig.bin> 0x…`: it matches functions with address bits masked and maps globals through their `adrp` references; check each result by disassembly (`sdis.py`). Also diff the imported SDK symbols: new imports that reach a system service need host implementations, or the real SDK aborts after connecting to `sm:`.
- Decompressed NSO images for analysis: `python3 prepare/formats/nso.py <nso> <out.bin>` (lz4; use a venv that has `lz4`). A tool that reads a module's code loads it through `nso.load` / `nso.read` there, never a copy of its own. `tools/nso2elf.py` makes an ELF for Ghidra / REA / objdump.

## Workspace layout

Keep dumps, extracted files, logs and scratch data outside the checkout. For a local pack the default output is `<title ID>-work/android-pack` beside the game. See [Pack a game](../../platform/android/README.md#pack-a-game).

## Compressed RomFS content

Use [NUP](../../platform/android/NUP.md) for container compression. Game archives inside RomFS use their own formats. Check the [shader readers](../reference/shaders.md#containers-by-engine) and the split log before treating a missing shader as a translation failure.

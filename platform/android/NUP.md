# NUP support

Play and prepare a game straight from one `.nup` file
without unpacking it. Play and Prepare read the dump and keep rewritten code in the pack.
[Converting to NX](../../docs/guides/pc-mac-packing.md#play-from-an-nxformat-archive-on-android) can replace an
app-owned NUP after verification. [`prepare/formats/nup_meta.py`](#setting-an-icon) edits metadata in place when requested.

## The format in one paragraph

Superblock (0x80) at 0, then the TOC (packages, dirs, files, children, string pool; SHA-256 in the superblock), then the
blob region. The readers take a TOC anywhere after the superblock that overlaps no file: some archives have a gap before it. A package is `base` (kind 0), `update` (1, one per version) or `addon` (2, own title ID); each has an
`exefs_dir` and a `romfs_dir` (0xFFFFFFFF = none). Each file is one extent, 16-byte aligned, codec 0 (raw) or 1 (one zstd
frame for the whole file, content size in the frame header). Equal files may share one extent. An update package holds a
full RomFS (as `updates/<version>/romfs` does in a folder dump): no layering is needed.

### LZ4B extension

The draft reserves codec 2. The readers also support a specific use of that number for nonempty files with zero codec
flags. The extent starts with `LZ4B` and three little-endian 32-bit fields giving the block shift (12 through 16), block
count (file size rounded up in blocks) and zero flags. The next count + 1 little-endian 64-bit offsets run from the
end of this table to the end of the extent, relative to the start of the extent. Each block takes one or more bytes.
Its stored length equals its logical length for a verbatim copy, or is smaller for an independent LZ4 block.
The final block can be partial. Its own logical length determines which case applies.

The readers check the entire index in bounded pieces and decode just the requested blocks. The file digest still
covers the logical bytes. For another use of codec 2, make a raw or zstd archive and retry. For a damaged index or
block, check the original archive and copy it again.

## Naming a package: `<file>.nup:<selector>`

Everywhere a path to a RomFS (or an ExeFS) is given, a `.nup` package is named as the file's path, a colon, and:

| selector | package |
|---|---|
| `base` | the original game in a pair, otherwise the single base |
| `program/<n>` | program n of the application: the Switch 2 Edition of a pair, a collection's other games |
| `update/<decimal version>` | the update of that NCM version, e.g. `update/458752` |
| `addon/<16 hex digits>` | the add-on of that title ID (lower case), e.g. `addon/040074a01bf13001` |

The path is split at the last `.nup:`. Without a selector (`game.nup`), the RomFS is the highest-version update's, or the
base's when there is none. A selector naming no package is an error.

A package stands where a package folder of a folder dump would (`base/`, `updates/<v>/`, `dlc/<tid>/<n>/`), and a path inside
it may follow the selector, as inside that folder: `game.nup:update/458752/romfs`, `game.nup:update/458752/exefs/main`,
`game.nup:addon/040074a01bf13001/romfs`. The selector's own form is fixed (`base`, `program/<n>`, `update/<digits>`, `addon/<16 hex>`), so
the rest after it is unambiguous. Tools take these wherever they take the matching folder path. The host's `DM_ROMFS` takes
`<file>.nup:<selector>/romfs` (also `<file>.nup:<selector>` and plain `<file>.nup`, both meaning that package's RomFS), and
`pack.tsv` writes the full `/romfs` form.

## Choosing an edition

**Experimental.** Paired NUP support has been tested with synthetic files on a computer. Both editions still need a
playback check on Android with a real paired file. NX conversion is unavailable for paired files.

When both editions are supported, the launcher shows one card. **Game files** lists the editions and their title IDs.
Unless you already chose an edition, the first **Play** asks which to start. Change the choice later with
**Switch 2 Edition** on the game page. Both editions use the original game's save. Each needs its own pack.
For a local pack of an edition with a bundled profile, run `python3 prepare/pack/pack_android.py game.nup --program 1` using
the same NUP. Put `<edition title ID>-work/android-pack` beside the NUP with All files access, or install the pack
in the app's `files/packs/<edition title ID>`. Without a bundled profile, the phone can prepare the edition for the generic host.

For two base records, the launcher, packer and host identify each program from its own `exefs/main.npdm`.
They require a Switch application (`0100…000`) and its matching Switch 2 program 1 (`0400…001`), each with
a nonempty `exefs/main`. Both records can name the application, or a package ID can be zero. A conflicting
title, duplicate program or unrelated pair stops import. Order and filename have no effect.

If a base or an update omits its RomFS index, the readers accept the `romfs` beside the `exefs` that the record names, in
the package's root or in its `program/<index>/`. The edition must have its own RomFS. Such a file is not converted to NX.
Updates in a pair must belong to the original application. Program 1 uses its own base code and
RomFS at version 0, plus the original game's latest RomFS and add-ons. The indexed mounts in `pack.tsv` keep the two
RomFS paths distinct. A single base keeps its usual meaning, even when that base is a standalone Switch 2 program.

## Programs

An application can hold more programs than the game: a collection's titles, or a part that the game starts itself. Program n has
the application's title ID with n in its low byte. The import writes each as one more base record with its own program ID and
version, so format 1 is unchanged, but app versions before this one refuse such a file. Program 0 is `base`, or only `update/<v>`
when the file holds an update alone. A duplicate or unrelated program ID stops the import. A program with no RomFS of its own, or
one that cannot be read, is left out and logged; the game is imported without it. The file grows by the size of the other programs.

Home shows one card. Prepare makes the game's pack, then the other programs' (not a Switch 2 Edition's, which waits until it is
chosen). When the game starts another program, the app [starts it in a new process](../../docs/reference/services.md#a-game-starts-another-of-its-programs).

## Host (runtime/files/hle_fs.c, runtime/files/nup_image.h)

- `DM_ROMFS` may be `<file>.nup` or `<file>.nup:<selector>`. The mount reads the TOC, checks it, and maps the chosen
  package's `romfs_dir` subtree onto the same in-memory index a RomFS image (DMROMFS1) uses, so lookups, listings and
  sizes are shared code.
- Raw files use `pread` at the file extent. LZ4B reads use at most two blocks of scratch space per request.
  The host decompresses a zstd file on first open. Files that expand to
  at least `DM_NUP_DISK_MB` (default 64 MiB, 0 disables it) can stream into an unlinked temporary file mapped
  read-only for the image's lifetime. In-memory buffers stay while open and then share a least-recently-used
  cache (`DM_NUP_CACHE_MB`, default 128 MiB).
- Android and the host reader tests use `DM_NUP_ZSTD` with the decoder in `third_party/zstd`.

- Run the host tests with `make -C runtime/tests GAME=<id> run`. For a real dump, build the comparison tool with `make -C runtime/tests GAME=<id> build/t_nup_dump`. Run `runtime/tests/build/t_nup_dump game.nup:base/romfs <base RomFS folder>` from the repository root to compare every file.

- `DM_AOC_DIR/<index>.nup` (a file or a symbolic link to the `.nup`): add-on content `<index>` is the addon package whose
  title ID's low 12 bits equal `<index>` (pack_android.py's index is `tid - app - 0x1000`, the same number). Checked
  before `<index>.img` and `<index>/`. The add-on list (`hle_misc.c` `aoc_load`) counts both `<index>.nup` and `<index>.img`.

## A .nup used where it is

Without All files access an Android app can open a file the user picked only through its provider, by a descriptor; no path
works (`/proc/self/fd/<n>` reopened by path is not reliable on every provider). So a `.nup` picked with the system file picker
(platform/android/README.md, "A .nup used where it is") is read by descriptor everywhere:

- Host: a spec's file part may be `fd:<n>/<name>` in place of a path (`nup_image.h` `nup_fd_spec`, `nup_open_file`): descriptor
  `<n>`, which the launcher opened (`PickedNup.detachedFd`) and keeps for the process's life; each image opens its own duplicate
  (`F_DUPFD_CLOEXEC`), reads with pread only (the position the duplicates share never matters) and closes it with the image; a
  descriptor that is not open is refused. `<name>` is for messages. `DM_ROMFS=fd:<n>/<name>:update/<v>/romfs`; the add-on link
  `DM_AOC_DIR/<index>.nup` is a symbolic link whose target is `fd:<n>/<name>` (nothing is there: `aoc_dir` reads it with
  readlink). Tests: t_fs "NUP container" (an update and a zstd file through the descriptor, its position unmoved, the add-on
  link, a closed descriptor refused).
- Tools: `DM_NUP_FD=<fd>:<path>` (`nup.py` `fd_of`, `open_fd`, `stat`): that path, compared after realpath, is read through a
  duplicate of `<fd>` whether or not anything is there, so `pack_android.py`, `gamedump.py` and `shader_split.py` take the
  stand-in path as any `.nup` path. The phone's packer sets it per run (`PackService`); empty means none. Tests: test_nup.py
  `Descriptor` (the trees, streams and mmap, gamedump.scan, and pack_android.py's pack equal to the file's own).
- Launcher: `Nup.Source` (a channel read by position, its size, its cache key) for every read; `Nup.opener` (`PickedNup`,
  installed by `NxApp` in every process) answers for the stand-in paths `files/picked/<key>/<name>`. Tests: NupJvmTest
  `picked` (the stand-in read through an opener, its DM_ROMFS and add-on link in the host's form, a lost file).

## Tools (Python: prepare/formats/nup.py and its users)

- `prepare/formats/nup.py`: reader. Checks a `.nup` per SPEC §6.1 (TOC SHA-256 before any TOC value is used, bounds, no overlapping
  extents but shared ones, sorted acyclic directories; unknown codec, kind, flags refused), lists packages, resolves selectors,
  and gives walk / list / stat / read and seekable streams. zstd: in memory up to 64 MiB (a read near the start decodes only that far), streamed above that, a temp file in
  `$DM_TEMP` only when a caller needs a descriptor for mmap. CLI: `packages`, `ls`, `cat`, `verify`.
- `prepare/formats/romfs.py` (`Path`, `open`, `os`, `mmap` for paths inside images) is the access layer: a path with `.nup:` goes to
  a NUP view, so `shader_split.py`, `romfs_image.py` and `gamedump.py` (scan, pack_version, pack_dlc) take `.nup` paths with
  no code of their own. `<file>.nup:` with an empty selector is the container root (folders `base`, `program/<n>`, `update/<v>`,
  `addon/<tid>`); a path naming a missing package is not found.
- The phone uses `compression.zstd` in CPython 3.14. Other Python builds can use
  `backports.zstd`. LZ4B uses `lz4.block` and keeps one decoded block per stream. Both modules load on demand.
- `rewriter_src` in `prepare/pack/pack_android.py` copies a NUP module to `.nup-src/<module>/` in the pack for `patch_nso.py`. The packer removes the temporary copies afterwards. The same module bytes give the same [rewrite key](README.md#pack-a-game) as a folder dump.

- In `pack.tsv`, `romfs` names `<name>.nup:update/<version>/romfs`, `:base/romfs` or `:program/<n>/romfs`.
  A program 1 pack also records the original and edition paths in `romfs_program` rows 0 and 1. Each `aoc` row
  names `<name>.nup:addon/<tid>/romfs`. Paths are relative to the NUP's folder. The pack goes to
  `<title ID>-work/android-pack` beside the file.
- A `.nup` has no `.listing` files (SPEC §6.3), so its file count differs from a folder dump's (DKB update: 77,342 against
  80,273); the shader split's output is the same.
- `prepare/formats/nup_pack.py`: a small clean-room writer, for test fixtures (a folder dump → `.nup`), not for users.
- Run the reader tests with `python3 tools/run_tests.py nup`.

## App (app)

- The extension is lower case: tools and host split at `.nup:`; the app refuses `.NUP` with "rename it to .nup".
- **Add game** opens the system file picker. Pick a `.nup` or a file inside a dump folder. With All files access
  the app resolves a storage path when possible. Otherwise it uses the [picked file](#a-nup-used-where-it-is)
  or offers to copy the dump folder. For adb, use `--es game <file.nup>` or `--es add_game <file.nup or folder>`.
  `PackFind` looks for packs beside the game and in `<title ID>-work/<any name>` up to three levels above it.
- `Nup.java` checks the superblock and TOC hash. It shares its LZ4 block decoder with `NcaSections.java`
  and hashes LZ4B files one block at a time. `Zstd.java` decodes zstd frames without dictionaries for
  `main.npdm`, NSO build IDs and the rewrite key check.
- `GameActivity` resolves `DM_ROMFS` from the pack selector and the current NUP path, so a renamed file still
  works. `Pack.romfsProgramPaths` resolves the indexed mounts of every program against the current NUP.
  `DM_AOC_DIR/<index>.nup` links each add-on to the archive holding it.
- `DumpLayout` accepts a base, a complete update or both. A version can use the base's ExeFS or RomFS when
  the update lacks it, also when the update is a file of its own beside the game's. `DumpCheck` checks the selected version's code, module build IDs and RomFS markers.
  For program n, `PackService` passes `--program n` to the packer and splits shaders using the edition's
  `exefs/main` and the original game's latest RomFS.
- Readiness: a "Game files" row per game (a `.nup` must open and pass its TOC hash).
- Tests: `NupJvmTest` (javac + java, no Gradle runner yet; see its header): 293 checks on a synthetic `.nup`, 30 on the
  real DKB one.

## A plaintext NSP, read where it is

NSP Box (github.com/smarkyie/NSP-Box) writes a game or a DLC as an NSP of unsigned, unencrypted NCAs (a PFS0; no keys). The app reads one where it is, as it reads a
`.nup`, with no copy and no unpacking: its files are byte ranges of the NSP (the NCAs' sections are stored plain), so each reader makes the TOC of a NUP file from
the NSP and goes on as for a `.nup`. Names are the same with `.nsp` (`game.nsp:update/131072/romfs`). The in-place reader
accepts complete plaintext game snapshots and DLC. [Encrypted imports](../../ASTERWAKE.md#import-an-encrypted-switch-nsp)
write a separate NUP in app storage. Supported NSP, XCI, NSZ and XCZ updates can reuse an accessible original
or prompt for the base file.

Add game goes by a file's first bytes, not its name (`GameInput`). A set split into parts (`00`, `01`, … in a folder, or names that count up) is read as one file, and a
missing part is named. An import takes the update and DLC lying beside the game into the same NUP; for a game already on the list they become a NUP of their own in app
storage, which `Nup.companions` also looks in. The space an import needs is checked before anything is written, and an import the end of the app cut off goes on by itself where it stopped (`ImportLine`; a member packed as one long stream is unpacked again from its start).

- Package of a game NSP: `update/<version>` (a base-less update, flag 1: the NSP is a whole snapshot of that version, the update already laid over the base) or
  `base` for version 0; of a DLC NSP: `addon/<title ID>`. Version and title ID come from the content meta record (CNMT), the program ID from `main.npdm`.
- **DLC and other versions are found by content, not by name or folder layout**: an NSP of the same game in the game's folder, beside an NSP or a `.nup` game (a DLC whose ID is the game's + 0x1000 +
  an index of 1 to 2000, or a game snapshot of the same program ID) is one of its companions, whatever it is called (`Nup.companions`, `gamedump.nup_scan`). Add game
  lists the newest game NSP of a folder only, and no NSP of a game that a `.nup` with a base package beside it stands for (the `.nup` finds it). A game with a base package also finds `.nup` files beside it that have none (an update, DLC: a split NUP; the tools write one file, so this is for files split by hand), and Add game does not list those; a `.nup` with a base package is a game of its own and is never taken as a part of another. `pack.tsv` rows name the file that holds each version and add-on (`other.nsp:update/<v>/romfs`); the host's
  `DM_AOC_DIR/<index>.nsp` links to the DLC's NSP. A picked file without All files access has no folder to look in: it is used alone.
- Readers: `prepare/formats/nsp.py` (`nup_toc`; `nup.py` takes a file starting with `PFS0` as a synthetic NUP: no TOC hash, any alignment), `runtime/files/nsp_toc.h` (the host:
  RomFS only), `Nsp.java` (the launcher: ExeFS and RomFS). NSP Box's own NCAs are checked by `nsp.py --verify` / `prepare/formats/nsp_extract.py` (SHA-256 of each NCA against
  its name and record); the in-place readers check structure and bounds, not content hashes (a damaged file is the user's to notice, as a `.nup` read by the host).
- Tests: `app/tests/test_nsp.py` (a writer of the layout written from nsp.py's header, the Python view, `gamedump.scan` with DLC and versions beside,
  `t_nup_dump` against the folder `nsp_extract.py` unpacks to, the launcher's `NspJvmTest`); NSP-Box's own writer's NSP was checked by hand against all three.

## Setting an icon

A `.nup` shows an icon, title and publisher on the game cards only if its package carries a meta block (the app reads it: `Nup.gameMeta`). Packs that
lack one can be given it in place, with no unpacking: `python3 prepare/formats/nup_meta.py <file.nup> --icon image.png [--title T] [--version V] [--publisher P]`
(`--show` lists what a file holds). The icon is a JPEG or PNG, 256x256. The new block goes to the end of the file; only the package record, the TOC SHA-256 and
the superblock's file size are rewritten (a few KiB), and the records the block already had are kept. The old block stays as dead bytes, and setting what is
already there changes nothing. An error part way restores the file; a killed run's leftover bytes are cut off by the next run.

Tests: `prepare/tests/test_nup_meta.py`.

## Test data

Keep test files with the dump outside the repository. Check free space before writing a NUP. It can take as much space as the original dump.

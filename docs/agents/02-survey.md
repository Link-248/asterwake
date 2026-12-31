# 02 — Surveying a new title

The Android packer uses `prepare/pack/android_profile.py` and `prepare/survey/profile_guess.py` for a game without a bundled profile. Check its choices against the game files before adding profile rows.

## Identity and versions

Record the base title ID, selected program, version, NSO build IDs and SDK version. Keep the code and data of each version together. See [dump layout](01-extract.md).

## Imports vs. host hooks

Set `EXEFS` to the selected program's code directory. Compare imports with the host. A missing import matters when the game calls it.

```sh
python3 prepare/formats/nso_syms.py runtime - "$EXEFS"
```

## SVCs and instructions to rewrite

```sh
python3 tools/insn_census.py "$EXEFS/main"
```

Check the service calls and register accesses against the rewrite log. Repeat for the SDK and other modules.

## NVN surface

```sh
python3 prepare/rewrite/loader_census.py "$EXEFS/main"
```

Check which entry points the game calls. A loader can fetch functions the game never uses. Look for NVN, Vulkan and EGL calls in the rendering path.

## Data containers that matter to the host

Check the RomFS for archives, movies, loadable modules and shader containers. See [graphics](04-graphics.md) and [NUP](../../platform/android/NUP.md).

## Ghidra and objdump

Set `WORK` to a folder outside the repository. Convert the original NSO to an ELF with module-relative addresses.

```sh
python3 tools/nso2elf.py "$EXEFS/main" "$WORK/main.elf"
```

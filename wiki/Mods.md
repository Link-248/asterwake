# Mods

Every game can load **mods**. The game's dump is never changed, and a mod you turn off or remove leaves the game as it was. Mods are experimental.

There are two kinds, and they apply differently:

| Kind | What is in the .zip | When it applies |
|---|---|---|
| **Data mod** (text, textures, a translation) | the game's data files, laid out as in its RomFS (often in a `romfs/` folder) | at the next start |
| **Code mod** | `exefs/` (replacement code modules) or `exefs_patches/<name>/*.ips` (patches named by the build ID) | after **Build with mods**, then **Play with mods** |

## Add a mod

1. Get the mod from its author, as a **.zip** or an unpacked folder. No mods come with the app.
2. Open the game's **Options** > **Files and mods**, row **Mods**.
3. Tap **Import mod (.zip)...** and pick the file. The app unpacks it into its own storage. A folder named after the zip or a version such as `2.0.1` can wrap the files. A `romfs/` folder can sit alone or beside a `README`, `README.txt` or `README.md`. Everything inside `romfs/` keeps its path, even when a folder has the same name as the zip. For an unpacked mod, tap **Import mod folder...** and pick its folder, or its `romfs`, `exefs` or `contents` folder. A code mod laid out as `atmosphere/contents/<title ID>/` works too.
4. The message after the import says what to do next:
   - "Applies at the next start": a data mod. Start the game.
   - "Choose Build with mods to apply the code changes": a code mod. Open the **Mods** row again, tap **Build with mods** and wait for it to finish (a notification shows progress), then tap **Play with mods**. **Play normal game** starts the game without them.

## Turn a mod off or remove it

Open the **Mods** row, tap the mod, and choose **Turn off** (it stays on this phone) or **Remove** (its files are deleted; the game's own files stay). A mod that is earlier in the list (by name) wins where two mods replace the same file. After you change a code mod, tap **Build with mods** again; until then **Play with mods** says "Build again with the selected mods before playing."

## Limits

- A mod that replaces files with shaders in them is not supported yet: the game would ask for shaders the library does not have.
- A code mod must match the game's build: "No matching code module for ..." means its module name or build ID is not one of this dump's.
- Link Play: this phone's mods are not checked against another player's; keep them the same on both sides.
- If nothing changes, the zip may have the wrong folder level: the files should sit where the game's own RomFS has them.

## Game updates are not mods

An update file (NSP, XCI, NSZ or XCZ) goes through **Add game**, not the Mods row. See [Add a game update](Games#add-a-game-update).

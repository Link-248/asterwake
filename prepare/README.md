# Preparation

Python that turns a player's own game into what the [game process](../runtime/README.md) runs. The phone runs the same files as a computer.

| Folder | What it does |
|---|---|
| `formats/` | Reads game files: NSO, NSP, NUP, RomFS and the archives of game engines |
| `survey/` | Finds out what a game needs and writes its settings |
| `rewrite/` | Changes the game's program so that it runs on a phone. Start with `patch_nso.py` |
| `shaders/` | Finds a game's shaders (`shader_split.py`) and translates them to SPIR-V (`vk_android_build.py`) |
| `pack/` | Runs all of it. Start with `pack_android.py` |
| `tests/` | Tests. They need no game files |

`import prepare` puts these folders on the module path. `tools/modules.toml` says which may use which.

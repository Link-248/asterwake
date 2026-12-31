# Games

Asterwake runs Switch and Switch 2 games from your own dumps. These are some of the games people have tried. You can add a game even if it isn’t listed.

## What the status means

| Status | Meaning |
|---|---|
| **Supported** | Played through real sessions on the author's test phones. Known problems are listed on its page. |
| **Experimental** | Starts, but it is little tested and has known problems; some of these are not playable yet. See [Troubleshooting](Troubleshooting) and open an issue with the log if something goes wrong. |

You don’t need to add a game profile. Some games use settings or fixes that come with the app. Asterwake can prepare other games and versions from their files. Fresh setups of Mario Kart World, Ocarina of Time, Kirby Air Riders and Switch 2 Editions use general settings. Older packs can keep their own profiles, including the Ocarina of Time presets and game options in the table.

## The games

<!-- games-table:begin (prepare/pack/wiki_games_table.py) -->
| Game | Title ID | Status | Update | Frame rate and notes | Game-specific settings |
|---|---|---|---|---|---|
| [Donkey Kong Bananza](Game-Donkey-Kong-Bananza) | `040074A01BF12000` | Supported | update 458752 | 30 fps | Aspect ratio |
| [Fire Emblem Fortune's Weave](Game-Fire-Emblem-Fortunes-Weave) | `04007EF01F8AE000` | Supported | update 131072 | 30 fps; native 4:3 option; on Adreno 740 pick Turnip | Native 4:3, Game image, Cheats |
| [Mario Kart World](Game-Mario-Kart-World) | `0400C3F00006E000` | Supported | 1.8.0 | a phone cooler is recommended | Aspect ratio |
| [Pokémon Pokopia](Game-Pokemon-Pokopia) | `0400A3A01EE4C000` | Supported | update 655360 (Ver. 2.0.1) | about 60 fps | Aspect ratio, Native 4:3, Link Play, Time of day, Game options |
| [Star Fox](Game-Star-Fox) | `0400E88025B1A000` | Supported | update 131072 | played from start to finish by a player, who reported no problems; frame rate and memory not measured | Game image, 3D scene |
| [Fast Fusion](Game-Fast-Fusion) | `040041E0212AE000` | Experimental | update 262144 | in bring-up: title, menus and races at about 60 fps on the system driver and Turnip on the tested phone; the game's own GRAPHICS modes have no effect yet | Game image |
| [Hyrule Warriors: Age of Imprisonment](Game-Hyrule-Warriors-Age-of-Imprisonment) | `04003F40232DE000` | Experimental | update 196608 | in bring-up: menus, opening movie, cutscenes and the first field at 52-56 fps on Turnip on the tested 16 GB handheld; battles and the system driver are not tested yet | common settings only |
| Kirby and the Forgotten Land - Nintendo Switch 2 Edition | `04004D300C5AE001` | not in the player table | v65536 |  | common settings only |
| [Mario Tennis Fever](Game-Mario-Tennis-Fever) | `0400D4201C6EA000` | Experimental | update 327680 (1.1.1) | plays at 60 fps on Turnip on the tested phone; Qualcomm's own driver stalls and shows dark patches on the player intros; a long first Prepare (35,045 shaders) | Aspect ratio |
| [Splatoon Raiders](Game-Splatoon-Raiders) | `0400380020056000` | Experimental | update 65536 | boots and runs, but not playable yet (very low frame rate) | common settings only |
| [Super Mario Bros. Wonder - Nintendo Switch 2 Edition](Game-Super-Mario-Bros-Wonder-Switch-2-Edition) | `040015100B514001` | Experimental | update 327680 (1.2.1), program 1 | reached a first course at 30 fps on Turnip on one phone; the system driver is not tested; needs a dump with the edition's own program | common settings only |
| [The Legend of Zelda: Ocarina of Time](Game-Zelda-Ocarina-of-Time) | `0400486024DEC000` | Experimental | 2.0 | plays on the system driver and Turnip, full foliage; about 30 fps in Kokiri Forest, 50 indoors | Resolution presets, Aspect ratio, Cheats, Game options |
<!-- games-table:end -->

Frame rates in the table are what the project's notes say for the tested phones. Your numbers depend on the phone, its temperature, power mode and [GPU driver](GPU-Drivers). Where nothing is stated the number is "not measured yet".

## Pages for each game

- [Donkey Kong Bananza](Game-Donkey-Kong-Bananza)
- [Fire Emblem: Fortune's Weave](Game-Fire-Emblem-Fortunes-Weave)
- [Mario Kart World](Game-Mario-Kart-World)
- [Pokémon Pokopia](Game-Pokemon-Pokopia)
- [The Legend of Zelda: Ocarina of Time](Game-Zelda-Ocarina-of-Time)
- [Mario Tennis Fever](Game-Mario-Tennis-Fever)
- [Star Fox](Game-Star-Fox)
- [Fast Fusion](Game-Fast-Fusion)
- [Splatoon Raiders](Game-Splatoon-Raiders)
- [Super Mario Bros. Wonder - Nintendo Switch 2 Edition](Game-Super-Mario-Bros-Wonder-Switch-2-Edition)

## Known problems

- **PRAGMATA** can stop for up to a second and then continue.
- **Kirby Air Riders** can be slow and uneven at the start of a race.

## Experimental features

- **32-bit games** are experimental. No real 32-bit game has been tested. Asterwake can prepare them, but they may not start, look wrong or stop.
- **Ray tracing** in Switch 2 games is experimental and off by default. No real game with ray tracing has been tested. See [Advanced settings](Settings-Advanced).

## Update versions

The “Update” column shows the version reported. Other versions may behave differently. See [First start and Prepare](First-Start-and-Prepare).

## Add a game update

An update file (NSP, XCI, NSZ or XCZ) is added like a game: **Add game**, then pick the update file.

1. The app reads it and, if it has not seen the base game yet, asks you to **Pick the base game**.
2. Pick the base game's file. The app combines the two into one NUP and the game is prepared again. Saves stay.
3. If the app can still read the base game, you only need to pick the update.

A dump folder with `base/` and `updates/` works too. Pick a file inside the folder.

## Reports

Phone-by-phone reports are collected in [Device reports](Device-Reports) and [Tested devices](Tested-Devices).

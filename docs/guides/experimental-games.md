# Experimental games

Some of these games are little tested or have known problems. Reports and help are welcome.
Back to the [guides](README.md).

## Known problems

- **PRAGMATA** can stop for up to a second and then continue.
- **Kirby Air Riders** can be slow and uneven at the start of a race.

## The Legend of Zelda: Ocarina of Time (`0400486024DEC000`)

- On supported Adreno devices, Ocarina of Time defaults to the bundled [Universal v3 driver](gpu-drivers.md).
  Fresh setups use general settings. Older packs made with the game’s own profile recommend **Performance** and **Full vegetation** on.
- On Adreno 740 with Turnip, that profile also recommends **SGSR 1**.
  With Universal v3, see the [visibility settings](gpu-drivers.md#visibility-settings) for the recommended query options.
- **Version:** only version 2.0 is tested. You can still try other versions.
- The game plays with full vegetation. Intermittent white flashes and road texture corruption remain under investigation.
- **Known problems:** Kokiri Forest runs at about 26-30 fps on Qualcomm's driver (indoors about 50); Castle Town on Turnip is slow on its first visits.
- The first start after a game or driver change can take longer. Let **Preparing graphics** finish to reduce
  stutter during play. If you choose **Skip**, the game may stutter while the driver finishes compiling.
- Details for contributors: [its game note](../../titles/0400486024DEC000/README.md).

## Mario Tennis Fever (`0400D4201C6EA000`)

- **State:** plays. On the author's phone it ran a whole tournament (about 16 minutes) at 60 fps on a Turnip driver.
- **First Prepare:** long. The game has 35,045 shaders; the archive unpack runs as native code on the phone, so the shader split takes minutes, but the translation still takes a while. Keep the phone charged and let it finish.
- **Known problems:** on Qualcomm's own driver the GPU stalls for about a quarter of a second at times and the player intros show dark patches. A Turnip driver is the way to go ([GPU drivers](gpu-drivers.md)).
- Details for contributors: [its game note](../../titles/0400D4201C6EA000/README.md).

## Super Mario Bros. Wonder - Nintendo Switch 2 Edition (`040015100B514001`)

- **State:** new. It reached a first course at 30 fps on one phone with a Turnip driver (about 9.5 minutes of play). The system driver and other phones are not tested.
- The Switch 2 Edition is program 1. Use a dump folder containing `updates/<version>/program/1/` or an [experimental paired NUP](../../platform/android/NUP.md#choosing-an-edition). Each edition needs its own pack. The phone can prepare the Switch 2 Edition first. Choose an edition if asked, or change it under **Options** › **Picture** › **Switch 2 Edition**. Both share a save.
- Details for contributors: [its game note](../../titles/040015100B514001/README.md).

## Splatoon Raiders (`0400380020056000`)

- **State:** not playable yet. It boots and runs, but at a very low frame rate. It ships so that people can test it and help.
- **Known problems:** the frame rate; little tested beyond that. A white scene was seen on the system driver.
- Details for contributors: [its game note](../../titles/0400380020056000/README.md).

## 32-bit games

- **State:** experimental. No real 32-bit game has been tested yet. Asterwake can prepare them, but they may not start, look wrong or stop.
- The app says so when such a game is ready and each time you start it.

## Ray tracing in Switch 2 games

- **State:** experimental and off by default. No game with ray tracing has been tested yet. The picture can be wrong and it can cost a lot of speed.
- Open the game’s **Options** › **Advanced** › **All switches**. Search for **Ray tracing (experimental)** or turn on **Experimental** to see it. Turn it on to try it. Prepare the game again if you prepared it with an older app.

## How to help

- **Play and report.** Open an issue ([Troubleshooting](troubleshooting.md#opening-an-issue)) with the log (**Share a
  log**), your phone model and the GPU driver you used, and where in the game it happened.
- **Reference screenshots.** A screenshot from the console of the same place, next to one from the phone, shows what
  is wrong in the picture.
- **Try the other driver** when something looks wrong, and say whether it changes.
- **Code.** Pull requests are welcome. Each game's note says what is known and what is open; the
  [games table](../../titles/README.md#games) lists them all, and [docs/agents](../agents/README.md) explains how to
  debug a game. Issues marked
  [help wanted](https://github.com/Link-248/asterwake/issues) are a
  good start.

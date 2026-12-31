# Getting started on the phone

This guide sets up a game with the phone alone. For a Windows PC or a Mac, see
[Preparing a game on a PC or a Mac](pc-mac-packing.md). Back to the [guides](README.md).

## What you need

- Android 13 or newer on a 64-bit ARM device with Vulkan 1.3. Custom drivers require a supported Adreno GPU.
  Asterwake defaults to [Universal v3](gpu-drivers.md) on supported Adreno 6xx, 7xx and 8xx devices.
- Devices that run Android with 16 KB memory pages aren't supported yet. You don't have to look this up: Asterwake tells you before it prepares or starts a game.
- There is no memory minimum: every game may be prepared and started. RAM saver helps devices with less memory. Switch 2 games start with it **On** at 12 GB and **Strong** at 8 GB, and you can change it for each game. A demanding game can still close if memory runs out.
- A phone cooler is recommended, strongly for Mario Kart World (`0400C3F00006E000`).
- Your own dump of the game, made from your own console, as a folder (or a `.nup` file of one). **Add game** (**+** once you have games) also
  accepts NSP, XCI, NSZ and XCZ files, whatever they are called, and files split into numbered parts (choose any part, or their folder).
  An update and DLC in the same folder are imported with the game. For [encrypted imports](../../ASTERWAKE.md#import-an-encrypted-switch-nsp),
  use your own console’s `prod.keys` and supply `title.keys` if prompted. A plain NSP that NSP Box wrote is read where it is, as a `.nup` is: Add game › the
  `.nsp` file. Keep a game's other NSPs (its DLC, other versions) in the same folder and the app finds them by what they hold, whatever they are called
  (only when the folder is read by its path, with All files access; a file picked without it is used alone). `prepare/formats/nsp_extract.py` unpacks
  one into a dump folder instead (no keys). Mario Kart World (`0400C3F00006E000`) 1.8.0 is a dump with `base/` only.
  ```
  Switch2/
    DonkeyKongBananza/
      base/program/0/                the game (exefs/, romfs/)
      updates/<version>/program/0/   its update (exefs/, romfs/), if any
      dlc/<title id>/<version>/      extra content (base/, and updates/ with its patch), if any
  ```
  This is the console's own layout, the folder OunceCake serves: copy it as it is. A flattened folder, with
  `exefs/` and `romfs/` directly in `base/` and `updates/<version>/`, works too.
- Leave space for the prepared pack and temporary files. The size varies by game. Copying a folder or importing
  an encrypted game also needs room for the game itself. See [Storage access](storage-access.md).
- Optional: your own `Lossless.dll` from Lossless Scaling for Windows, for frame generation (not included).

## Steps

1. **Copy your dump** to the phone, for example to `Switch2/DonkeyKongBananza`.
2. **Install the app.** Download `asterwake-2.0.0.apk` from the [2.0.0 release](https://github.com/Link-248/asterwake/releases/tag/v2.0.0).
   The separate NPU package is optional.
3. **Add the game.** Tap **Add game** or **+** on Home. In Android’s picker choose your game file or any file inside your dump folder.
   For a folder, grant **All files access** or choose **Copy its dump folder**. A single readable NUP can stay in place.
4. **Let it get ready.** Preparation starts by itself or asks you to tap **Prepare**. The app rewrites the game code and
   translates its shaders in the background. **Getting ready** shows progress. **Queued** means a game is waiting.
   **Update queued** means an update is waiting. Playing pauses setup until you stop playing.
   Use **Pause** and **Resume** to stop and continue. **Do this first** moves a waiting game to the front.
   **Only while charging** makes setup wait until you plug in. The notification shows the game, percentage and status.
   Expand it for the step or reason. You can pause, resume or retry from the notification.
   Android manages the device’s temperature. You can pause preparation at any time.
   Settings › **Advanced** › **Processor cores used** sets a limit. The app can use fewer cores when memory runs low.
5. **Play.** Tap **Play** when ready. Choose an edition if asked. Change it under **Options** › **Picture** › **Switch 2 Edition**.
   The editions share saves and use separate packs. See [preparing the second edition](pc-mac-packing.md).

A computer is recommended for Mario Kart World (`0400C3F00006E000`).

## Next

- Settings (the sliders at the top of Home) holds the defaults for every game: **Stats while playing**, **On-screen
  buttons**, **Resolution**, **Frame rate**, **Frame generation**, **Button layout** and more. A game's own settings
  (its **Options** button: **Picture**, **Speed**, **Controls and sound** and more) override them.
- Back up your saves now and then: [Saves](saves.md).
- Something wrong: [Troubleshooting](troubleshooting.md).

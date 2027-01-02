# Joy-Con through a driver app

Android has no motion for a Joy-Con 2, and on many phones none for the original ones either. A driver app can bring them in as gamepads. This is how Asterwake plays two of them as one player, with the buttons, stick, motion and rumble of each hand.

## What the driver does

1. **One gamepad per hand.** Each Joy-Con is an Android input device of its own, with the `GAMEPAD` or `JOYSTICK` source.
2. **Its name says the side:** it contains `Joy-Con`, and after that `(L)` or `(R)`. Examples: `Joy-Con 2 (L)`, `Joy-Con (R) Wireless Controller`. The vendor and product numbers are free, except those of the original Joy-Con (`057e:2006`, `2007`, `200e`): Asterwake expects Linux's `hid-nintendo` behind them. A name such as `Joy-Con (L/R)` has no side and stays one whole gamepad.
3. **Buttons and axes as on any gamepad.** Of the left one Asterwake reads the left stick (`X`, `Y`), the hat and the left trigger (`LTRIGGER`, `BRAKE`); of the right one the right stick (`Z`, `RZ` or `RX`, `RY`) and the right trigger (`RTRIGGER`, `GAS`). Other axes may be there and rest. Buttons count from either.
4. **Motion as sensors of that device** (`InputDevice.getSensorManager()`): an accelerometer and a gyroscope, both, as the DualSense has them. Axes as the DualSense's: with the Joy-Con flat, its triggers pointing away from the player, x is right, y is up out of the face, z is toward the player.
5. **Rumble** as the device's vibrator, if it has one.

The two are paired as soon as both are there, the longest connected first, when **Settings > Controls > Two Joy-Con as one player** is on, which it is by default. With it off, or while one is alone, each is a gamepad and a player of its own.

## How a driver knows that the app can do this

Asterwake's manifest has, in `<application>`:

```xml
<meta-data android:name="dev.asterwake.joycon_sides" android:value="1" />
```

Read it with `PackageManager.getApplicationInfo(package, GET_META_DATA)` for the app in front. An app without it gets one whole gamepad, as before. The driver needs a `<queries>` entry to see other apps. Other apps and builds can carry the same entry.

## Code

`JoyCons` (the sides, the pairs, each hand's axes), `PadKeys.joySide`, `GamePads` (`joinPair`, `halfGone`), `PadMotion`. Tests: `app/tests/test_android_joycons.py`. Not tried with a driver yet.

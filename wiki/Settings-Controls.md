# Settings: Controls

How you play: the on-screen controls, a controller, rumble, button mapping and motion aim. Global defaults are on **Settings > Controls**; per-game values are on **Options > Controls and sound** or in the in-game panel's **Controls** tab ([The in-game panel](Side-Panel-In-Game)).

<!-- TODO screenshot: Settings page, Controls card (On-screen buttons, Rumble, Button layout) -->

## On-screen buttons

- **What it does:** the touch buttons over the game. **Auto** (default) draws nothing while a gamepad is connected, **On** always draws them, **Off** never. For every game.
- **When to toggle:** Off if the controls get in the way and you play with a controller.
- **Show / hide button** (a switch): the small button at the top centre that hides the on-screen controls. Default on. A long press on it opens the in-game panel.
- In the in-game panel (Controls tab): **Opacity**, **Size** (60 to 150 %), **Vibrate on press**, **Show the log over the game**, **Show / hide button (top centre)**, **Reset the controls**, **Edit the controls layout…** (drag a group to move it; a second finger resizes it, 50 to 200 %; tap a single button, stick or D-pad to hide it, for example the L3 / R3 clicks or the shoulder buttons, and tap it again to bring it back, a hidden one shows faint with a stroke through it in the editor and is not drawn in play; the last visible control cannot be hidden, and **Reset the controls** shows them all; the layout and the hidden controls are kept per screen shape, so a foldable keeps one layout per screen) and **Position (this screen)** for the picture: Top, Centre, Bottom.

## Screen rotation
- **What it does:** **Landscape** (default) or **Automatic**, for the game screen.

## Controller panel: opening the in-game panel
- **What it does:** how a controller opens the in-game panel: **Home, or hold - and + (half a second)** (default), **Home button only**, **Hold - and + only (half a second)**, or **Off**. In the panel the D-pad or left stick moves the focus, A presses, B closes, L and R switch tabs.
- **What to expect:** while the panel is open no controller input reaches the game, and every button the game holds is released when it opens.

## Per game
**Rumble**, **On-screen buttons**, **Screen rotation** and **Open the in-game panel** are also in **Options > Controls and sound**. A game's row says "As in Settings: <value>" until you pick a value for that game; **Default (Settings: <value>)** at the top of its list clears the game's own value again.

## Players and controllers
Each connected gamepad is a player of its own; a left and a right Joy-Con can share one (below). The in-game panel's **Controllers > Player 1** (shown while a gamepad is connected) picks which one is player 1, or **Automatic**; the choice is kept for every game.

## Playing together on one device
- **What it does:** in a game with local co-op, each connected controller is a player, and a handheld's built-in controls count as one. There is nothing to set up first. The game decides how many players it takes.
- **To join:** if the game shows a controller screen, press L + R on each controller.
- **What to expect:** tried in Kirby Air Riders on a 16 GB AYN Thor: its own controls and an Xbox Wireless Controller, in split screen. The game ran slower than with one player, and rumble for both players came from the Thor, not from the second controller. Three or more players, and devices with less memory, have not been tried. With an Xbox controller, OK on the L + R screen is a different button than in the game.

## Two Joy-Con as one player
- **What it does:** a left and a right Joy-Con connected to the phone play together as one controller, in every game: buttons, sticks, motion and rumble of both. That includes Joy-Con 2 through a driver app that lists each one as its own gamepad. Settings > Controls.
- **When to toggle:** off if two people each play with one Joy-Con. Then each Joy-Con is a player of its own.
- **What to expect:** read when a game starts. If one Joy-Con disconnects, the other keeps the player; the game pauses when it is player 1's. Not tried with real Joy-Con yet.
- **Default:** on.

## Stick dead zone and Stick sensitivity
- **What they do:** the dead zone is how far a controller's stick moves before the game notices (0 to 50 %, default 10 %). The sensitivity makes the rest of the way count for more or less (50 to 200 %, default 100 %). Settings > Controls, and per game.
- **When to change them:** a higher dead zone for a stick that drifts, a lower one if small movements do nothing. A higher sensitivity if the character runs only with the stick right at its edge.
- **What to expect:** read when a game starts.

## Two touch buttons with one thumb
- **What it does:** hold one on-screen button and slide the thumb towards the next one: both are held until you slide back or lift it. For example, hold Y to run and roll onto B to jump. Settings > Controls.
- **When to toggle:** if you play with the on-screen controls and a game needs two buttons under one thumb. Leave it off if you get presses you did not want.
- **What to expect:** read when a game starts. Only buttons, not the D-pad or the sticks.
- **Default:** off.

## Left stick as D-pad
- **What it does:** the left stick of a controller also presses the D-pad, in eight directions and from half tilt on. The stick itself still moves. Settings > Controls, and per game.
- **When to toggle:** for games that only read the D-pad. Leave it off for games that use the stick and the D-pad for different things.
- **What to expect:** read when a game starts. The on-screen stick is not changed.
- **Default:** off.

## Rumble
- **What it does:** the game's vibration, on the controller or on the phone when there is no controller. Per game; Settings has the default.
- **When to toggle:** off if it is too much or drains the battery faster for you (battery effect not measured yet).
- **What to expect:** in the in-game panel it applies at once, including turning it on in a game that started with it off.
- **Default:** on.

## Button layout
- **What it does:** one row per Switch button with the controller button that presses it. Tap a row, then press a button on the controller; it swaps with the one it replaces. **Save** stores it, **Reset to default** drops it. The on-screen controls are not changed.
- **When to toggle:** when your controller's layout differs from the game's expectation.
- **What to expect:** applies at the next start (the host reads it once). Settings has the default for every game; a game's own mapping wins. With a controller connected, Settings asks whether the mapping is for **Every controller** or only for that one. One controller's own mapping wins over the one for every controller, and a game's own wins over both. To change it later, connect that controller again.

## Xbox button letters
- **What it does:** for Xbox-style layouts. **Off**, **Swap labels for X/Y and A/B** (the on-screen prompts are redrawn), or **Swap labels for X/Y, swap buttons A/B** (prompts for X/Y are redrawn and A and B are swapped by label).
- **Default:** Off. Per game with a **Default** choice that follows Settings.

## Motion aiming
- **What it does:** how far the phone's gyro turns the aim. Steps: 10, 20, 30, 40, 50, 60, 75, 100, 125, 150 %. 100 % is the real turn, as on a console. From the next start in Game settings; the in-game panel's slider applies at each step.
- **Default:** 50 %, because a held phone is heavier and less steady than a console.

## Sources

`SettingsPage.java`, `GameSettings.java`, `TouchControls.java`, `PadPanel.java`, `PadMapUi.java`, `PadOrder.java`, `Prefs.java`, `platform/android/README.md` (Controllers and players, In-game panel).

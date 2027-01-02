// What the Android launcher calls in libnxhost.so besides nxhost_main: input forwarding, touch, motion and rumble (the rest is in shell/launcher.h; platform/android/PORTING.md, "Launcher interface").
// Every function may be called from any thread, before or after nxhost_main has started. jni_android.c binds the same functions to the launcher's Kotlin class.
// device: Android's InputDevice id. The host gives each device a player (pad_slots.h: player 1 first, a device that comes back gets its player back).
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include "input_map.h"
#define NXHOST_API __attribute__((visibility("default")))

// ---- Gamepads ----
// A device is connected by its first event too; added only names it (for its player when it comes back) and says whether its face buttons carry Nintendo's labels in Android's names
NXHOST_API int nxhost_input_device_added(int device, const char *name, int labelled);   // the player (0..7), -1 with every player taken
NXHOST_API void nxhost_input_device_removed(int device);
NXHOST_API int nxhost_input_device_player(int device);   // -1 when the device has no player
// The device becomes player 1 (connected first if it was not; name as for added): player 1's holder moves to the device's old player (pad_slot_first). Both players' buttons
// and sticks are let go. 0, or -1 with every player taken
NXHOST_API int nxhost_input_device_first(int device, const char *name);
// The device is two separate Joy-Con, a left and a right one whose events the launcher sends under one device id (JoyCons.java): the game sees a Joy-Con pair when it takes one
// (dm_pad_pairs). Called after added, and with false when one of them goes. Buttons and sticks are let go
NXHOST_API void nxhost_input_device_pair(int device, bool on);
// The device's own button mapping, as DM_PAD_MAP's (input_map.h), in place of that one; empty or NULL: none. Called after added
NXHOST_API void nxhost_input_device_map(int device, const char *spec);
// KeyEvent from dispatchKeyEvent: keycode and down (ACTION_DOWN; repeats may be passed). True when it is a pad button: the launcher returns true and does not pass it on
NXHOST_API bool nxhost_input_key(int device, int keycode, bool down);
// MotionEvent from dispatchGenericMotionEvent (SOURCE_JOYSTICK / SOURCE_GAMEPAD): one axis (MotionEvent.AXIS_*), or every axis of one event at once (published once)
NXHOST_API bool nxhost_input_axis(int device, int axis, float value);
NXHOST_API bool nxhost_input_axes(int device, const int *axes, const float *values, int n);
NXHOST_API void nxhost_input_deadzone(float dz);   // radial stick dead zone, 0..0.9 (default 0.1, or DM_PAD_DEADZONE)
// A gamepad's own motion sensors (the launcher reads them with InputDevice.getSensorManager, PadMotion.java): one sample of the device's accelerometer (m/s², Android's specific force)
// and gyroscope (rad/s), x right, y to the triggers, z out of the face, as player n's six-axis sensor (dm_motion_set), a rest offset taken off the gyro (pad_motion.h). DM_MOTION_AXES turns
// them further, DM_MOTION_LOG=1 logs the result. False when controller motion is off (DM_MOTION=0 or DM_PAD_MOTION=0): the launcher then stops reading the sensors.
// A device without a player yet is dropped (true); the phone's own sensors (nxhost_motion_start) stay the fallback for player 1 while no controller motion arrives
NXHOST_API bool nxhost_input_motion(int device, const float acc_ms2[3], const float gyro_rads[3]);
NXHOST_API bool nxhost_input_motion_side(int device, int side, const float acc_ms2[3], const float gyro_rads[3]);   // side 1: the right Joy-Con of a pair; 0: its left one, or any other controller

// ---- Touch ----
// One pointer of a MotionEvent from the SurfaceView's onTouchEvent: action = getActionMasked(), id = getPointerId(i), x / y = the pointer's position divided by the view's width
// and height. ACTION_MOVE carries every pointer: call once per pointer. Touches on an on-screen control drive it; the rest inside the game's picture are touchscreen fingers
// A mouse the launcher has captured: its relative movement and MotionEvent.getButtonState(). False when the game reads no Joy-Con mouse (its clicks then stay touches)
NXHOST_API bool nxhost_input_mouse(float dx, float dy, int buttons);
// A keyboard's key: KeyEvent.getScanCode() (0: all are let go) and getMetaState(). False when the game reads no keyboard or it is no key of one
NXHOST_API bool nxhost_input_keyboard(int scancode, bool down, int meta);
NXHOST_API void nxhost_input_touch(int action, int id, float x, float y);
// The view's size in pixels and where the game's picture lies in it (normalized; 0, 0, 1, 1 when the picture fills the view)
NXHOST_API void nxhost_touch_layout(float view_w, float view_h, float pic_x, float pic_y, float pic_w, float pic_h);
NXHOST_API void nxhost_touch_controls_enable(bool on);   // on by default; off sends every touch to the game (a gamepad is in use, say)
// The on-screen controls to draw: their count, and each one's kind / buttons / centre / radius / label (input_map.h). pressed: what each holds now, stick: deflection (-1..1, y up)
NXHOST_API int nxhost_touch_controls(nxhost_touch_control *out, int max);
NXHOST_API void nxhost_touch_controls_state(uint64_t *pressed, int max, float stick[4]);
// The launcher's own layout (it draws the controls; the host still decides what each touch drives): n controls in the units above, at most NXT_MAX; n <= 0 or NULL brings
// the default layout back. Touches held on the old layout are let go. Returns the number of controls now
NXHOST_API int nxhost_touch_controls_set(const nxhost_touch_control *c, int n);

// ---- Motion ----
// The phone's gyro and accelerometer through ASensorManager, at 100 Hz, as player 1's six-axis sensor, and phone shakes as DM_BTN_SHAKE. Start in onResume, stop in onPause.
// DM_MOTION=0 or DM_PHONE_MOTION=0 leave the gyro off; DM_SHAKE_G sets the shake threshold (1.5 G)
NXHOST_API bool nxhost_motion_start(void);
NXHOST_API void nxhost_motion_stop(void);
NXHOST_API void nxhost_motion_sens(float factor);   // the in-game panel's Motion sensitivity, live (1 = the real turn)
NXHOST_API void nxhost_motion_rotation(int rotation);   // Display.getRotation() (Surface.ROTATION_0..3), on every configuration change

// ---- Rumble ----
// Optional. The host calls fn(ctx, player, intensity, sharpness) from its rumble thread whenever a player's vibration changes: intensity 0 stops it, otherwise 0..1, sharpness 0..1
// (low to high frequency). Set it before nxhost_main; route(player, 1) says that player has a vibrator (the phone for player 1, a controller's VibratorManager for the rest)
typedef void (*nxhost_rumble_fn)(void *ctx, int player, float intensity, float sharpness);
NXHOST_API void nxhost_rumble_callback(nxhost_rumble_fn fn, void *ctx);
NXHOST_API void nxhost_rumble_route(int player, bool available);
// A Joy-Con pair: route(player + 8, 1) says its right Joy-Con has a vibrator of its own. fn then gets the left motor as player and the right one as player + 8

// The controller applet's join screen (nn::hid::ShowControllerSupport, pad_join.h). The host calls fn(ctx, 1) from the guest thread when the screen opens and fn(ctx, 0) when
// it ends (a short call each: the launcher shows or hides its screen on its own thread). While it is open, the pad keys the launcher sends go to the screen, not the game:
// L and R held together join a controller, A on a joined one ends it once enough have joined, B cancels; sticks and touches are held. With no controller on player 1 the
// phone's on-screen controls are player 1's (the console's handheld controller), and they join by the screen's own button (NXHOST_CTRL_JOIN_TOUCH). The launcher reads the
// screen with nxhost_ctrl_state and presses its buttons with nxhost_ctrl_button (Back and a closed screen cancel). Without a callback the applet answers at once
typedef void (*nxhost_ctrl_fn)(void *ctx, int open);
NXHOST_API void nxhost_ctrl_callback(nxhost_ctrl_fn fn, void *ctx);
// The screen's state as text, one line each, fields by tabs: "open\t<min>\t<max>\t<single>\t<can end>\t<touch can join>" (or "closed"), then for each player up to max
// "<player>\t<device, -1 open, -2 the on-screen controls>\t<name>\t<colour RRGGBBAA or ->\t<the game's text>\t<OK key>\t<Cancel key>"; returns the length (cut to n - 1)
NXHOST_API int nxhost_ctrl_state(char *buf, int n);
enum { NXHOST_CTRL_CANCEL = 0, NXHOST_CTRL_OK = 1, NXHOST_CTRL_JOIN_TOUCH = 2 };
NXHOST_API void nxhost_ctrl_button(int what);
int android_controller_support(const void *arg, int *count);   // host-internal (front_android.c): -2 without a callback

// ---- For the host's own files (shell/) ----
void nxin_hold(int on);      // a dialog is over the game: held input is let go and none reaches the game until it ends
int nxin_native_wait(void);  // whether a guest thread that waits for a dialog counts as waiting outside the game (DM_UI_NATIVE_WAIT, on by default)
void nxin_release(void);     // the app leaves the screen: held input is let go

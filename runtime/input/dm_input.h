// Front end -> nn::hid input state. Button bits match nn::hid::NpadButton:
// A0 B1 X2 Y3 StickL4 StickR5 L6 R7 ZL8 ZR9 Plus10 Minus11 Left12 Up13 Right14 Down15; sticks ±32767.
#pragma once
#include <stdint.h>
// Button bits (= nn::hid::NpadButton bit order; the DM_KEYS key-name table in hle_hid.c is generated from here). Frontends always compose buttons from these names.
enum {
    DM_BTN_A = 1u << 0, DM_BTN_B = 1u << 1, DM_BTN_X = 1u << 2, DM_BTN_Y = 1u << 3,
    DM_BTN_LS = 1u << 4, DM_BTN_RS = 1u << 5, DM_BTN_L = 1u << 6, DM_BTN_R = 1u << 7,
    DM_BTN_ZL = 1u << 8, DM_BTN_ZR = 1u << 9, DM_BTN_PLUS = 1u << 10, DM_BTN_MINUS = 1u << 11,
    DM_BTN_LEFT = 1u << 12, DM_BTN_UP = 1u << 13, DM_BTN_RIGHT = 1u << 14, DM_BTN_DOWN = 1u << 15,
};
#define DM_BTN_SHAKE (1ull << 63)   // not an NpadButton: the controller is shaken while set (its six-axis sensor, hle_hid.c); never reaches the game's buttons
#define DM_STICK_MAX 32767
void dm_input_set(uint64_t buttons, int32_t lx, int32_t ly, int32_t rx, int32_t ry);
uint64_t dm_input_samples(void);   // Cumulative number of times the game has sampled the controller
// The cheat VM's key mask (hle_cheats.c): every input source's button bits (0..15 in the enum above) ORed and the
// merged axes' eight stick-direction bits (16..23), one flat bitset; no latches are consumed (the game's own reads
// keep them). The NpadButton SL / SR bits (24 / 25) never fire: no input source of this host reports them
uint64_t dm_cheats_keys(void);
// Physical controller path: stored separately from keyboard / touch and scripted input (DM_KEYS / DM_CTL); when the game reads player 1,
// buttons are ORed bitwise and each stick axis takes whichever source is deflected more. All 0 when no controller is connected.
// dm_pad_set is player 1's controller (DM_BTN_SHAKE counts there only); dm_pad_set_player sets player n + 1's, which the game reads on its own npad (hle_hid.c) while
// dm_pad_players has its bit set; a player whose npad the game does not support (SetSupportedNpadIdType) feeds player 1 instead, so a one-player game sees every controller
#define DM_PLAYERS 8   // npads No1..No8; player 1 is the Handheld npad in handheld mode (DM_OPMODE=0)
void dm_pad_set(uint64_t buttons, int32_t lx, int32_t ly, int32_t rx, int32_t ry);
void dm_pad_set_player(int player, uint64_t buttons, int32_t lx, int32_t ly, int32_t rx, int32_t ry);   // player 0..DM_PLAYERS-1 (player 1..8)
void dm_pad_players(uint32_t mask);   // bit p: player p + 1 has a controller; player 1 always counts as connected (the keyboard, the touch gamepad, DM_KEYS)
// bit p: player p + 1's controller is two separate Joy-Con. The game sees a Joy-Con pair (JoyDual) when it takes one, on No1 for player 1 in handheld mode too, as on a console with
// the Joy-Con off its sides, and each hand's sensor is its own Joy-Con's
void dm_pad_pairs(uint32_t mask);
uint32_t dm_pad_usable(void);   // bit p: the game reads player p + 1 (its npad is supported; every player in a one-player game), for pad_slot_fill
void dm_pad_usable_callback(void (*fn)(void));   // the front end's: called on a guest thread when the supported npads change and when the controller applet opens
// The game's assignments (hle_hid.c SwapNpadAssignment, DisconnectNpad), on a guest thread: DM_PAD_SWAP the controllers of players a and b trade places, DM_PAD_DISCONNECT
// player a's controller lets go of it until it presses a button again
enum { DM_PAD_SWAP = 0, DM_PAD_DISCONNECT = 1 };
void dm_pad_assign_callback(void (*fn)(int op, int a, int b));
// Live controller motion (hle_hid.c, motion_fusion.h): player 0..DM_PLAYERS-1's gyro and accelerometer as GameController reports them, acceleration in G (gravity direction,
// (0, 0, -1) face up) and rotation rate in rad/s, in Apple's controller frame. While samples keep coming the player's six-axis sensor follows the controller; dm_motion_clear stops it
void dm_motion_set(int player, const float acc[3], const float rot[3]);
void dm_motion_set_right(int player, const float acc[3], const float rot[3]);   // the right Joy-Con of a pair (dm_pad_pairs); dm_motion_set is then the left one's
void dm_motion_sens(float factor);   // the phone's rotation rates times this from now on (DM_MOTION_SENS sets the start value)
void dm_motion_set_switch(int player, const float acc[3], const float rot[3]);   // player 0 only: the phone's own sensors in the Switch frame, kept separate; DM_MOTION_AXES does not apply
void dm_motion_set_switch_at(int player, const float acc[3], const float rot[3], uint64_t sample_ns);   // the same with the sample's own time on the host clock (now_ns; 0: now), so samples read together keep their real spacing
void dm_motion_clear(int player);   // clears GameController motion; another fresh source can take over
// Passive controller HID, already in the Switch frame (G, rad/s). sample_ns is the sample's host now_ns() time, not the packet's arrival; stale / reordered samples are ignored.
// Kept separate from GameController and the phone; used while GameController supplies no fresh motion for that player. DM_MOTION_AXES / ACC_SIGN apply only to GameController.
void dm_motion_set_hid(int player, const float acc[3], const float rot[3], uint64_t sample_ns);
void dm_motion_clear_hid(int player);
void hid_script_line(char *line);   // one line of the live control file that is input (shell/devctl.c)
// The keyboard nn::hid reports, which only the modeless software keyboard types on (hle_swkbd.c): a character's key held, 0 connected with no key, -1 not connected.
// Returns 0 when a US keyboard has no key for the character (nothing changes)
int dm_kbd_press(int ch);
// A mouse on the host as player 1's right Joy-Con 2 lying on its side (hle_hid.c): movement since the last call in screen pixels, buttons 1 left (R) and 2 right (ZR). Any thread.
// In a game that reads only a plain mouse it is that one, with MotionEvent's five buttons.
// dm_mouse_wanted: the game has set up the mouse sensor or pointer; until then a front end keeps its mouse for touches
void dm_mouse(float dx, float dy, unsigned buttons);
int dm_mouse_wanted(void);
// A keyboard on the host as the one nn::hid reports: an evdev key code (0: every key is let go) and the locks that are on (KeyboardState's modifier bits 8 caps, 9 scroll, 10 num).
// 0: not a key of a USB keyboard. dm_keyboard_wanted: the game has read the keyboard
int dm_key(int code, int down, unsigned locks);
int dm_keyboard_wanted(void);
uint32_t dm_player_npad(int player);  // the npad id the game reads player p + 1 on: Handheld (0x20) or No1 (0) for player 1, No n (id n - 1) for player n

// Optional diagnostic DM_HID_RECEIPT_LOG=<writable JSONL path>: received samples of real GetNpadState returns.
// Fields read_start_ns/time_ns use the same host now_ns(); the front-end publish window must use the same helper, and a read interval that spans a publish must not be force-matched.
// State changes + at most one activity witness per second, limit_reached after 1024 entries; no file is written when the environment variable is not set.
// The actual return includes id/style/sampling/buttons/four axes/attributes/script_mask; front-end output is not treated as received.
// No new line does not prove that a blank touch point was read; a valid connection / sampling activity / evidence from the original UI and command packets is required; the log has IO overhead and is not used for timing.

// Private skill-aim-v1: takes only paired received samples of the right axis that GetNpad has actually returned, not values the front end has not yet had consumed.
void dm_input_sampled_right(int32_t *rx,int32_t *ry);

// Controller state injection point: called after GetNpadState has filled in the original state and before the pseudo-key override.
extern void (*dm_pad_hook)(uint64_t now, uint64_t *buttons, int32_t *lx, int32_t *ly, int32_t *rx, int32_t *ry);

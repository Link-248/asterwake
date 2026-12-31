// What any module may ask about the console the game believes it runs on. runtime/services answers; console.c holds the answers of a program without it
#pragma once
#include <stdint.h>

// Operation mode (0 handheld / 1 docked): owned by services/hle_oe.c, and the hid controller style follows it; the front end can switch it at runtime
int dm_opmode(void); int dm_sizemode(void);   // dm_sizemode: the mode the answers about sizes follow (hle_oe.c g_in_hand)
void dm_set_opmode(int m);          // On change, push notification 30 / 31 (and 300 when the graphics scale follows the mode) according to the switches the game has turned on
int dm_touch_undock(void);          // the player tapped the picture of a docked game: handheld mode on trial with the next frame; 1 = asked for (hle_oe.c)
// Library applet stand-ins (controller, keyboard, error, Mii, account, shop): on Horizon the applet takes the application's focus until it closes, and the Show call returns after
// that. DM_APPLET("name"); first in the stand-in's body holds the game out of focus until the body returns, notifying 15 on the way in and out (hle_oe.c). Not for stand-ins that
// report the applet could not start (RES_FAIL cuts): those never had an applet open
void dm_applet_enter(const char *name);
void dm_applet_leave(void);
static inline void dm_applet_leave_(const char *const *name) { (void)name; dm_applet_leave(); }
#define DM_APPLET(name) const char *const dm_applet_ __attribute__((cleanup(dm_applet_leave_))) = (name); dm_applet_enter(dm_applet_)
// A request to a service session as the kernel passes it on, for 32-bit games (hle_sf.c)
uint32_t sf_send_sync_request(uint32_t h, uint32_t *m, uint64_t size);

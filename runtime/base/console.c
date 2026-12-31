// The answers of a program without runtime/services: a docked console with no applets and no services
#include "console.h"
#define HOOK __attribute__((weak))
HOOK int dm_opmode(void) { return 1; }
HOOK int dm_sizemode(void) { return dm_opmode(); }
HOOK void dm_set_opmode(int m) { (void)m; }
HOOK int dm_touch_undock(void) { return 0; }
HOOK void dm_applet_enter(const char *name) { (void)name; }
HOOK void dm_applet_leave(void) {}
HOOK uint32_t sf_send_sync_request(uint32_t h, uint32_t *m, uint64_t size) { (void)h; (void)m; (void)size; return 0xF601; }   // "session closed"

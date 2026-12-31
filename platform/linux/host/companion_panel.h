// The companion page on a leased second panel, on Linux (companion_panel.c)
#ifndef NX_COMPANION_PANEL_H
#define NX_COMPANION_PANEL_H

#include <stdint.h>

struct dsl_touch_point;

// A thread of its own: leases the panel, opens the game's companion package (NX_COMPANION) once the game draws, then runs it and shows its page until the
// lease ends. No NX_COMPANION, or NX_COMPANION_PANEL=0: nothing is started
void companion_panel_start(void);
// The thread's work, on the caller's thread: -1 when nothing was leased or the package was refused, else the frames shown. max_ticks > 0 ends it after that
// many ticks (tests)
int companion_panel_run(const char *package, int max_ticks);
// The touchscreen thread's callback (dslease): a change of the finger, kept for the worker's next tick
void companion_panel_on_touch(const struct dsl_touch_point *point, void *data);
// The page (R, G, B, A bytes) fitted and centred into the upright picture (XRGB8888), black around it
void companion_panel_fit(const uint8_t *page, int w, int h, uint32_t *pic, int pw, int ph);

#endif

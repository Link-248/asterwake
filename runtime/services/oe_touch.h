// A docked game taken to handheld mode by taps on the picture (hle_oe.c dm_touch_undock, hle_hid.c dm_touch_tapped): the change is a trial. It stays only when the game then reads the
// touch screen and draws its picture as large as before; else the game is docked again and taps do nothing more. Pure, for t_oe. One caller: the thread that hands over the frames
#ifndef OE_TOUCH_H
#define OE_TOUCH_H
#include <string.h>
enum { OT_DOCKED, OT_TRIAL, OT_KEPT, OT_NEVER };             // st
enum { OT_NOTHING, OT_GO, OT_KEEP, OT_SMALLER, OT_UNUSED };  // what to do now: undock, leave it so, dock again (a smaller picture; the touch screen not read)
enum { OT_BUCKET_MS = 2000,   // the sizes before the change: the largest of the last two to four seconds
       OT_TRIAL_MS = 5000, OT_SMALL_MS = 400, OT_PCT = 90 };   // smaller: under OT_PCT of the pixels, that long without a break
typedef struct { int st; double t0, bucket, small; long was[2][2]; } oe_touch;   // was[newest, before][picture, 3D scene] in pixels
// A frame: the picture's and the largest 3D pass's pixels (0: none); asked: taps since the last frame; read: the game read the touch screen in handheld mode since the change
static inline int ot_frame(oe_touch *a, double now, long picture, long scene, int asked, int read) {
    long px[2] = {picture, scene};
    if (a->st == OT_DOCKED) {
        if (now - a->bucket >= OT_BUCKET_MS) { memcpy(a->was[1], a->was[0], sizeof a->was[1]); memset(a->was[0], 0, sizeof a->was[0]); a->bucket = now; }
        for (int i = 0; i < 2; i++) if (px[i] > a->was[0][i]) a->was[0][i] = px[i];
        if (!asked) return OT_NOTHING;
        for (int i = 0; i < 2; i++) if (a->was[1][i] > a->was[0][i]) a->was[0][i] = a->was[1][i];
        a->st = OT_TRIAL; a->t0 = now; a->small = 0; return OT_GO;
    }
    if (a->st != OT_TRIAL) return OT_NOTHING;
    int smaller = 0; for (int i = 0; i < 2; i++) smaller |= px[i] > 0 && (double)px[i] * 100 < (double)a->was[0][i] * OT_PCT;
    if (!smaller) a->small = 0; else if (!a->small) a->small = now; else if (now - a->small >= OT_SMALL_MS) { a->st = OT_NEVER; return OT_SMALLER; }
    if (now - a->t0 < OT_TRIAL_MS || a->small) return OT_NOTHING;
    a->st = read ? OT_KEPT : OT_NEVER; return read ? OT_KEEP : OT_UNUSED;
}
#endif

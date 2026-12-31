// The picture a game without a profile starts with (hle_oe.c, DM_AUTO_MODE): Fast (handheld at graphics scale 2, a 1280x720 window, which the game's upscaler or the present takes to
// the screen) or Sharp (docked, the full picture). Pure, for t_oe.
//
// Switch 2 games start Fast, Switch 1 games Sharp, and the player's pick wins: speed never changes it. In some games handheld is the larger scene (Kirby Air Riders: 1920x1080 against
// 1536x864), which only the running game shows. So a Fast scene outside what Fast is for is compared with Sharp in the first start itself, by the console's own change of mode: as soon as
// such a scene has shown for OA_SURE_MS, which is the title in most games; once somebody plays, only while no 3D scene shows (a loading screen). The one that draws less stays, a heavier
// Sharp is left at once, and after some play the choice is settled for good: every later start is the same. A scene too small at Fast is first tried at the console's own handheld scale
// (0 instead of 2: the same mode, a 1920x1080 picture), which some games draw by (Fire Emblem Fortune's Weave: 640x360, then 960x540); Sharp only where that leaves it small
#ifndef OE_AUTO_H
#define OE_AUTO_H
enum { OA_PLAY_MS = 5000,                        // the stick held over that long in all while a 3D scene shows: somebody plays
       OA_SETTLE_MS = 60000,                     // that much play at Fast without a scene that asks for the comparison: Fast for good
       OA_SURE_MS = 500, OA_SURE_N = 8,          // a scene's size counts once every scene frame of that long, and that many, had it at least
       OA_REACT_MS = 3000,                       // after a change of mode the old size does not count for that long: the game builds its targets anew
       OA_DARK_N = 3, OA_MOVES = 3,              // frames without a 3D scene that hide a change; changes in one start, then it stays as it is
       OA_SMALLER_PCT = 30,                      // Fast must draw this much less than Sharp
       OA_FLOOR = 960 * 540 * 12 / 10,           // a Sharp scene of at most about 960x540 is not made smaller
       OA_FULL = 1920 * 1080,                    // against a tiny Fast scene a Sharp one of at most this stays (Fast Fusion: 640x360 against 960x540 to 1920x1080)
       OA_TINY = 960 * 540 * 8 / 10, OA_BIG = 1280 * 720 * 11 / 10,   // a Fast scene outside these is compared with Sharp
       OA_ENOUGH = 60, OA_ROOM_PART = 60,        // windows of play (5 s) before Sharp is suggested, and at most one in OA_ROOM_PART without room for it
       OA_PX_PCT = 60, OA_RATIO_PCT = 256 };     // a guess: this part of a frame's GPU time grows with the scene's pixels (Ocarina of Time 22, PRAGMATA 44); Sharp's pixels against Fast's while not seen (Ocarina's)
typedef struct { long px[2]; int n, tight, set, hand; } oa_size;   // kept for the game: scene pixels [0] Sharp, [1] Fast (0: not seen); windows of play at Fast, those without room for Sharp; settled: 1 Sharp, 2 Fast; hand: 1 Fast is at the handheld scale, 2 tried and no larger
typedef struct { oa_size k; int fast; double t, played, w0, moved; long lo, was; int wn, dark, moves; } oe_auto;   // fast: the picture now; played: ms; w0, lo, wn: the window of scene frames; was: the size before a change
// The picture, 1 Fast. sw2: a Switch 2 game
static inline int oa_next(const oa_size *k, int sw2) {
    if (!sw2) return 0;
    if (k->set) return k->set == 2;
    return !k->px[0] || (k->px[0] > (k->px[1] && k->px[1] < OA_TINY ? OA_FULL : OA_FLOOR) && k->px[1] * 100 <= k->px[0] * (100 - OA_SMALLER_PCT));
}
static inline int oa_room(const oa_size *k) { return k->n >= OA_ENOUGH && k->tight * OA_ROOM_PART <= k->n; }   // the settings may suggest Sharp
// A shown frame: the largest 3D pass since the last one in pixels (0: none), whether the stick is held over, and whether the game may be changed now (a Switch 2 game that listens for
// the console's mode), can & 2 its scale. -1: nothing to do, else the picture to change to, 1 Fast (k.hand says at which scale)
static inline int oa_frame(oe_auto *a, double now_ms, long scene, int stick, int can) {
    oa_size *k = &a->k; double dt = a->t > 0 && now_ms > a->t ? now_ms - a->t : 0; a->t = now_ms; a->dark = scene > 0 ? 0 : a->dark + 1;
    if (scene > 0) {
        if (stick) a->played += dt > 100 ? 100 : dt;
        if (!a->wn++) { a->w0 = now_ms; a->lo = scene; } else if (scene < a->lo) a->lo = scene;
        if (now_ms - a->w0 >= OA_SURE_MS && a->wn >= OA_SURE_N) {
            long px = a->lo; a->wn = 0;
            if (px != a->was || now_ms - a->moved >= OA_REACT_MS) {
                if (px == a->was && k->hand == 1 && !k->px[1]) k->hand = 2;   // the game draws the same at both scales
                else if (px == a->was) k->set = 2;   // the game draws the same in both: Fast, as it started
                a->was = 0; if (px > k->px[a->fast]) k->px[a->fast] = px;   // (the largest one: a cut scene may draw a smaller one)
            }
        }
    }
    int fast = a->fast;
    if (can & 2 && fast && !k->set && !k->hand && !k->px[0] && !a->was && a->moves < OA_MOVES && k->px[1] && k->px[1] < OA_TINY && (a->played <= 0 || a->dark >= OA_DARK_N)) {
        a->was = k->px[1]; k->px[1] = 0; k->hand = 1; a->moved = now_ms; a->wn = 0; a->moves++; return 1;
    }
    if (!(can & 1)) return -1;
    int big = k->px[1] > OA_BIG || (k->px[1] && k->px[1] < OA_TINY);
    if (!k->set && a->played >= (k->px[0] && k->px[1] ? OA_PLAY_MS : OA_SETTLE_MS) && (k->px[0] ? k->px[1] && oa_next(k, 1) == fast : fast && !big)) k->set = 1 + fast;
    int want = k->set || k->px[0] ? oa_next(k, 1) : !big;
    if (want == fast || a->was || (!k->set && a->moves >= OA_MOVES)) return -1;
    if (fast && a->played > 0 && a->dark < OA_DARK_N) return -1;   // (Sharp may be the heavier one: in play behind a loading screen; back to Fast at once)
    a->was = k->px[fast]; a->moved = now_ms; a->wn = 0; a->moves++; return a->fast = want;
}
// The median GPU time over a window of a scene (vka_perf.c, 200 draws or more, the device not throttled) against the period the game asks for
static inline void oa_window(oe_auto *a, double gpu_ms, double asked_ms) {
    if (!a->fast || a->played < OA_PLAY_MS || gpu_ms <= 0 || asked_ms <= 0) return;
    oa_size *k = &a->k; double r = k->px[0] && k->px[1] ? (double)k->px[0] / k->px[1] : OA_RATIO_PCT / 100.0;
    k->n++; k->tight += gpu_ms * (r > 1 ? 1 + (r - 1) * OA_PX_PCT / 100 : 1) > asked_ms;
}
#endif

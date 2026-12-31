// SPDX-License-Identifier: GPL-3.0-or-later
// 3D cameras and 2D layouts that follow the picture's shape in any game made with Nintendo's engine libraries sead and nn::ui2d. No title, no build ID: the rewriter finds the places by
// their code (prepare/rewrite/sead_view.py) and puts gate OBS_SEAD_WIDE on them; the launcher offers the choice for a pack that has them (main.fixups.tsv, SEAD_LENS).
//
// The game draws a 16:9 frame whatever the screen; Game settings > Aspect ratio shows the frame at another shape (DM_VK_PICTURE_ASPECT=<w>:<h>, vka_present.c). See wide_shape.h.
// Gate frame (entry.S dm_gate): x0..x30 at r[0..30], q0..q31 at r[32 + 2 * n]; a write to a register takes effect when the gate returns.
//
// Camera (kind 4): right after a matrix computation loaded the tangent and the aspect of its sead::PerspectiveProjection. The parameter's bits 0-4 are the object's register, bits 8-12
// and 13-17 the s registers of the tangent and the aspect. A 16:9 lens, or an 8:9 one (half of a two-player split), gets its aspect times picture / (16/9); every other lens (shadows, a
// menu's own) stays. In a narrower picture the half angle's tangent grows by (16/9) / aspect as well (Vert+), with the angle, sine and cosine. The object is changed too, so that
// culling, which reads it, agrees. A lens is not converted twice, whichever fields the game writes again: tangents written here are remembered by their value (a game may copy a lens or
// read its angle back), converted objects by their address (a game may write a new angle and leave our aspect).
// Only the registers are changed, in a narrower picture, for a lens with sead's untouched defaults (near 1, far 10000, 45 degrees): layouts are drawn through such a lens, and
// nn::ui2d puts its 1080-high canvas at the distance that fills the view's height (540 / tangent). With a changed tangent the canvas would come nearer and spill past the sides.
//
// 2D layer: nn::ui2d draws in a 45 degree perspective projection on a 1920x1080 canvas (rows 1.358 0 0 0 / 0 2.414 0 0 / ...), DrawInfo's matrix at +0x10. One made through a lens above
// is in the middle 16:9 already; one that is still 16:9 (x and y unskewed) is brought there by scaling its x row (wider picture) or y row (narrower), in the DrawInfo itself, once: other
// readers than the gated ones place the menus' and the race HUD's text by it.
//   kinds 1, 2  before the draw's and the text setup's call of DrawInfo's projection getter (x0 the DrawInfo)
//   kind 3      after `ldp q0,q4,[x21,#0x10]`, the product made on the CPU: q0 (x row) or q4 (y row) is scaled
// A pane that covers the whole canvas (fades, blurred backdrops: size x global matrix >= 98% of 1920x1080) keeps the whole picture: kinds 1 and 2 point x0 at a thread-local
// DrawInfo stand-in holding the unscaled matrix.
// (Kind 0 was Mario Kart World's store of a camera's aspect, found by address; a pack that still has it passes through.)
//
// Credit: the idea and the 2D places are adriadam10's mkw-recomp (MIT; recomp/patches-mkw-180.txt, runtime/core/boot/patches.c host_aspect / host_ui_proj / host_ui_rows2),
// re-expressed as gates. See platform/android/NOTICE.md.
// Not done: a split screen's HUD is not moved to its half; no movie detection; a layout drawn through an orthographic projection keeps the frame's shape (Ocarina of Time's; its profile
// has its own rule, oot_wide.c); culling made from a game's own copy of the angle still cuts at 16:9.
#include "wide_shape.h"

#define K169 WS_K169
enum { P_NEAR = 0x98, P_FAR = 0x9c, P_FOVY = 0xa0, P_SIN = 0xa4, P_COS = 0xa8, P_TAN = 0xac, P_ASPECT = 0xb0 };

static ws_cfg_t g_cfg = WS_CFG_INIT;
static ws_seen_t g_ours, g_tan_at;                       // converted lenses: where, and the aspect and the tangent written
static float g_tans[32]; static unsigned g_ntan;         // the tangents written last, for a lens copied or read back elsewhere (under g_lens)
static _Atomic unsigned g_nview;
static _Atomic int g_ui_logged[4];
static _Thread_local _Alignas(16) unsigned char t_di[0x60];   // a DrawInfo stand-in: the getter reads +0x10..+0x4f only

static pthread_mutex_t g_lens = PTHREAD_MUTEX_INITIALIZER;   // two threads at one lens: converted once

// 0 = nothing to do: no shape chosen, or a pack's own modules for the shape (DM_PATCH_VARIANT) do it
static double aspect(void) { return getenv("DM_PATCH_VARIANT") ? 0 : ws_aspect_read(&g_cfg, "sead"); }

static int tan_ours(uint64_t p, float t) {   // the one written there, or one of the last anywhere, also after the game took the angle from it and the tangent again
    if (ws_seen_has(g_tan_at, p, t)) return 1;
    for (int k = 0; k < 32; k++) if (g_tans[k] > 0 && fabsf(t - g_tans[k]) <= 3e-7f * g_tans[k]) return 1;
    return 0;
}

static void lens(uint64_t *r, int reg, int st, int sa, double A) {
    uint64_t p = reg <= 28 ? r[reg] : 0;
    if (!p || (p & 3)) return;
    float nr = ws_rdf(p + P_NEAR), fr = ws_rdf(p + P_FAR), sn = ws_rdf(p + P_SIN), cs = ws_rdf(p + P_COS), tn = ws_rdf(p + P_TAN), in = ws_rdf(p + P_ASPECT);
    float *rt = (float *)(void *)&r[32 + 2 * st], *ra = (float *)(void *)&r[32 + 2 * sa];
    if (*rt != tn || *ra != in || !(nr > 0 && fr > nr && tn > 0.01f && tn < 20 && sn > 0 && cs > 0 && fabsf(sn - tn * cs) < 1e-3f)) return;   // not a lens
    int mine = ws_seen_has(g_ours, p, in), wide = !mine && ws_close_to(in < 1.2f ? 2 * in : in, K169, 0.01);   // (a picture near 8:9: a converted lens looks like half a split)
    if (!wide && !mine) return;
    float out = wide ? (float)(in * (A / K169)) : in, nt = tn;
    int deflt = nr == 1 && fr == 10000 && ws_close_to(tn, M_SQRT2 - 1, 1e-4);   // sead's defaults: a layouts' lens
    if (A < K169 && ((deflt && wide) || !tan_ours(p, tn))) {
        double half0 = atan(tn), half = ws_vertplus_half(tn, A);
        nt = (float)tan(half);
        if (deflt && wide) { *rt = nt; *ra = out; return; }
        ws_wrf(p + P_FOVY, (float)(ws_rdf(p + P_FOVY) * (half / half0)));
        ws_wrf(p + P_SIN, (float)sin(half)); ws_wrf(p + P_COS, (float)cos(half)); ws_wrf(p + P_TAN, nt);
        g_tans[g_ntan++ % 32] = nt; ws_seen_set(g_tan_at, p, nt);
    }
    if (wide) {
        ws_wrf(p + P_ASPECT, out); ws_seen_set(g_ours, p, out);
        if (atomic_load_explicit(&g_nview, memory_order_relaxed) < 16 && atomic_fetch_add_explicit(&g_nview, 1, memory_order_relaxed) < 16)
            LOGQ(misc, "sead wide: lens near %g far %g: aspect %.4f -> %.4f, half angle's tangent %.4f -> %.4f (%s)", nr, fr, in, out, tn, nt, A > K169 ? "Hor+" : "Vert+");
    }
    *rt = nt; *ra = out;
}

// x and y unskewed, aspect m[5] / m[0] within 0.008 of 16:9 (row-major, x row first)
static int is_16x9(const float *m) {
    if (m[1] || m[2] || m[4] || m[6] || m[8] || m[9] || m[12] || m[13]) return 0;
    float a = m[0] ? m[5] / m[0] : 0, d = (a < 0 ? -a : a) - (float)K169;
    return d < 0.008f && d > -0.008f;
}

static void ui_log(int kind, const char *what) {
    if (!atomic_exchange_explicit(&g_ui_logged[kind], 1, memory_order_relaxed)) LOGQ(misc, "sead wide: 2D layer (%s): %s row scaled into the middle 16:9", what, aspect() > K169 ? "x" : "y");
}

// A pane over the whole 1920x1080 canvas: mtx = its global matrix, size = its size, mtx - 0x20 when they belong together
static int full_screen_pane(uint64_t mtx, uint64_t size) {
    if (size != mtx - 0x20 || (mtx & 3) || mtx < 0x1000) return 0;
    const float *g = (const float *)(uintptr_t)mtx, *sz = (const float *)(uintptr_t)size;
    return fabsf(g[0] * sz[0]) > 1920 * 0.98f && fabsf(g[5] * sz[1]) > 1080 * 0.98f;
}

// A 16:9 projection squeezed here before: x and y unskewed, aspect m[5] / m[0] the picture's. A wider picture's layout camera (Hor+, distance kept) gives the same matrix.
static int is_squeezed(const float *m, double A) {
    if (m[1] || m[2] || m[4] || m[6] || m[8] || m[9] || m[12] || m[13]) return 0;
    float a = m[0] ? m[5] / m[0] : 0;
    return ws_close_to(a < 0 ? -a : a, A, 0.004);
}

// Squeezes the DrawInfo's own matrix (once: a squeezed one is no longer 16:9), so every reader of it sees the middle 16:9, those without a gate as well (the text of menus and
// of the race HUD). Returns 1 when m (a copy) holds the squeezed matrix, 0 for another projection.
static int squeeze_di(uint64_t di, float *m, double A) {
    memcpy(m, (void *)(di + 0x10), 16 * sizeof *m);
    if (!is_16x9(m)) return is_squeezed(m, A);
    float q = ws_squeeze(A);
    for (int k = 0; k < 4; k++) m[(A > K169 ? 0 : 4) + k] *= q;
    memcpy((void *)(di + 0x10), m, 16 * sizeof *m);
    return 1;
}

static void ui_getter(uint64_t *r, int text) {
    double A = aspect();
    uint64_t di = r[0];
    if (!A || !di || (di & 3)) return;
    float m[16];
    if (!squeeze_di(di, m, A)) return;
    ui_log(text ? 2 : 1, text ? "text setup" : "draw setup");
    if (!(text ? full_screen_pane(r[21] + 0x70, r[21] + 0x50) : full_screen_pane(r[23], r[22]))) return;
    float q = ws_squeeze(A);   // a pane over the whole canvas: the getter copies the unsqueezed matrix
    for (int k = 0; k < 4; k++) m[(A > K169 ? 0 : 4) + k] /= q;
    memcpy(t_di + 0x10, m, sizeof m);
    r[0] = (uint64_t)(uintptr_t)t_di;
}

static void ui_rows(uint64_t *r) {
    double A = aspect();
    uint64_t di = r[21];
    if (!A || !di || (di & 3)) return;
    float m[16];
    memcpy(m, (void *)(di + 0x10), sizeof m);
    if (!is_16x9(m)) return;   // already squeezed: q0 and q4 were loaded from the squeezed matrix
    float *row = (float *)(void *)&r[32 + (A > K169 ? 0 : 8)];   // q0 = x row, q4 = y row
    float q = ws_squeeze(A);
    for (int k = 0; k < 4; k++) row[k] *= q;
    squeeze_di(di, m, A);
    ui_log(3, "projection rows");
}

static void sead_wide_gate(uint64_t *r, int param) {
    if (param < 0) return;
    switch (param >> 5 & 7) {
    case 1: ui_getter(r, 0); break;
    case 2: ui_getter(r, 1); break;
    case 3: ui_rows(r); break;
    case 4: {
        double A = aspect(); if (!A) break;
        pthread_mutex_lock(&g_lens); lens(r, param & 31, param >> 8 & 31, param >> 13 & 31, A); pthread_mutex_unlock(&g_lens); break;
    }
    }
}

__attribute__((constructor)) static void sead_wide_attach(void) { gate_obs_set(OBS_SEAD_WIDE, sead_wide_gate); }

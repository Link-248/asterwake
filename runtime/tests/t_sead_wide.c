// The picture's shape in games made with sead (runtime/extras/sead_wide.c): the camera lens (16:9 and 8:9 lenses converted once, others kept, a wider picture shows more at the sides, a narrower
// one more above and below, the layouts' default lens kept), the 2D projection scaled once (full-canvas panes whole through a stand-in) and its CPU product. Every case runs in its own
// process (the shape is read once).
#include "extras/sead_wide.c"
#include <assert.h>
#include <sys/wait.h>
#include <unistd.h>

static module_t test_modules[1];
module_t *g_mod = test_modules;
int g_nmod;
static void (*callbacks[OBS_MAX])(uint64_t *, int);
void gate_obs_set(int id, void (*fn)(uint64_t *, int)) { assert(id > 0 && id < OBS_MAX); callbacks[id] = fn; }

static void setup(int which, double *A, int *on) {   // which: 0 unset, 1 16:9, 2 not a shape, 3 21:9, 4 1:1, 5 4:3, 6 8:9, 7 4:3 by a pack's own modules
    g_nmod = 1;
    strcpy(g_mod[0].name, "main");
    strcpy(g_mod[0].build_id, "00"); if (which == 7) setenv("DM_PATCH_VARIANT", "v", 1);
    if (which == 0) unsetenv("DM_VK_PICTURE_ASPECT");
    else setenv("DM_VK_PICTURE_ASPECT", which == 1 ? "16:9" : which == 2 ? "wide" : which == 3 ? "21:9" : which == 4 ? "1:1" : which == 6 ? "8:9" : "4:3", 1);
    *A = which == 4 ? 1.0 : which == 5 || which == 7 ? 4.0 / 3 : which == 6 ? 8.0 / 9 : 21.0 / 9;
    *on = which >= 3 && which < 7;
}

static void put_lens(uint64_t p, float nr, float fr, double half, float a) {
    ws_wrf(p + P_NEAR, nr); ws_wrf(p + P_FAR, fr); ws_wrf(p + P_FOVY, (float)(2 * half)); ws_wrf(p + P_SIN, (float)sin(half)); ws_wrf(p + P_COS, (float)cos(half)); ws_wrf(p + P_TAN, (float)tan(half));
    ws_wrf(p + P_ASPECT, a);
}
static void load_lens(uint64_t p, float *t, float *a) {   // ldp s3, s7, [x21, #0xac], then the gate
    uint64_t r[100] = {0}; r[21] = p;
    *(float *)&r[32 + 2 * 3] = ws_rdf(p + P_TAN); *(float *)&r[32 + 2 * 7] = ws_rdf(p + P_ASPECT);
    callbacks[OBS_SEAD_WIDE](r, 4 << 5 | 21 | 3 << 8 | 7 << 13);
    *t = *(float *)&r[32 + 2 * 3]; *a = *(float *)&r[32 + 2 * 7];
}
static void cam_case(int which) {
    double A; int on; setup(which, &A, &on);
    _Alignas(16) unsigned char buf[0x100] = {0}; uint64_t p = (uintptr_t)buf; float t, a;
    float views[] = {1280.0f / 720, 640.0f / 720, 1.0f, 2.4f};   // full, half of a split, a shadow's or a menu's own, another
    double half = 25 * M_PI / 180, want = A < K169 ? tan(half) * K169 / A : tan(half);
    _Alignas(16) static unsigned char four[4][0x100];
    for (int v = 0; v < 4; v++) {
        p = (uintptr_t)four[v];
        put_lens(p, 0.1f, 5000, half, views[v]);
        for (int again = 0; again < 3; again++) {   // the same lens three times: converted once
            load_lens(p, &t, &a);
            int yes = on && v < 2;
            assert(fabs(a - (yes ? views[v] * A / K169 : views[v])) < 1e-4 && fabs(t - (yes ? want : tan(half))) < 1e-4);
            assert(t == ws_rdf(p + P_TAN) && a == ws_rdf(p + P_ASPECT) && fabs(ws_rdf(p + P_SIN) - sin(atan(t))) < 1e-5 && fabs(ws_rdf(p + P_FOVY) - 2 * atan(t)) < 1e-5);
        }
    }
    p = (uintptr_t)buf;
    // the game writes only one of the two again: the aspect (a layer's update each frame), then the angle
    put_lens(p, 0.1f, 5000, half, (float)K169); load_lens(p, &t, &a);
    ws_wrf(p + P_ASPECT, (float)K169); load_lens(p, &t, &a);
    assert(fabs(a - (on ? A : K169)) < 1e-4 && fabs(t - (on ? want : tan(half))) < 1e-4);
    put_lens(p, 0.1f, 5000, 30 * M_PI / 180, ws_rdf(p + P_ASPECT)); load_lens(p, &t, &a);
    assert(fabs(a - (on ? A : K169)) < 1e-4 && fabs(t - tan(30 * M_PI / 180) * (on && A < K169 ? K169 / A : 1)) < 1e-4);
    // a zoom of another camera through many angles does not make a resting one convert again
    _Alignas(16) unsigned char rest[0x100] = {0}; uint64_t q = (uintptr_t)rest; float rt, ra;
    put_lens(q, 0.1f, 5000, half, (float)K169); load_lens(q, &rt, &ra);
    for (int k = 0; k < 100; k++) { put_lens(p, 0.1f, 5000, half + k * 0.003, (float)K169); load_lens(p, &t, &a); }
    load_lens(q, &t, &a); assert(t == rt && a == ra);
    // sead's defaults, a layouts' lens: a narrower picture leaves the object alone
    put_lens(p, 1, 10000, 22.5 * M_PI / 180, (float)K169);
    for (int again = 0; again < 2; again++) {
        load_lens(p, &t, &a); assert(fabs(a - (on ? A : K169)) < 1e-4);
        if (on && A < K169) assert(ws_rdf(p + P_ASPECT) == (float)K169 && fabs(ws_rdf(p + P_TAN) - tan(22.5 * M_PI / 180)) < 1e-6 && fabs(t * a - ws_rdf(p + P_TAN) * K169) < 1e-4);
    }
    // not a lens: far before near, a tangent that is not the angle's, no object
    unsigned char keep[sizeof buf];
    put_lens(p, 10, 1, half, (float)K169); memcpy(keep, buf, sizeof buf); load_lens(p, &t, &a); assert(!memcmp(keep, buf, sizeof buf));
    put_lens(p, 0.1f, 5000, half, (float)K169); ws_wrf(p + P_TAN, 3); memcpy(keep, buf, sizeof buf); load_lens(p, &t, &a); assert(!memcmp(keep, buf, sizeof buf) && t == 3);
    uint64_t r[100] = {0}; callbacks[OBS_SEAD_WIDE](r, 4 << 5 | 21); callbacks[OBS_SEAD_WIDE](r, 8);   // and an old pack's store gate: nothing
}

static void ui_case(int which) {
    double A; int on;
    setup(which, &A, &on);
    float proj[16] = {1.358f, 0, 0, 0, 0, 2.414f, 0, 0, 0, 0, -1.0002f, 1301.94f, 0, 0, -1, 1303.68f};
    _Alignas(16) unsigned char di[0x80];
    memset(di, 0, sizeof di);
    memcpy(di + 0x10, proj, sizeof proj);
    float keep[16]; memcpy(keep, proj, sizeof proj);
    // pane: global matrix (identity scale) and size, size = mtx - 0x20; small pane then full-canvas pane
    _Alignas(16) unsigned char pane[0x200];
    memset(pane, 0, sizeof pane);
    float *g = (float *)(pane + 0x70), *sz = (float *)(pane + 0x50);
    g[0] = g[5] = 1; sz[0] = 300; sz[1] = 200;
    float sq[16]; memcpy(sq, proj, sizeof proj);   // the squeezed matrix
    for (int k = 0; k < 4; k++) {
        if (A > K169) sq[k] *= (float)(K169 / A);
        if (A < K169) sq[4 + k] *= (float)(A / K169);
    }
    // each pass twice: the first squeezes the DrawInfo's own matrix, the second finds it squeezed and must not squeeze again
    for (int pass = 0; pass < 2; pass++) for (int text = 0; text < 2; text++) for (int fullpane = 0; fullpane < 2; fullpane++) {
        sz[0] = fullpane ? 1920 : 300; sz[1] = fullpane ? 1080 : 200;
        uint64_t r[100] = {0};
        r[0] = (uintptr_t)di;
        if (text) r[21] = (uintptr_t)pane; else { r[23] = (uintptr_t)pane + 0x70; r[22] = (uintptr_t)pane + 0x50; }
        callbacks[OBS_SEAD_WIDE](r, (text ? 2 : 1) << 5);
        const float *own = (const float *)(di + 0x10);
        for (int k = 0; k < 16; k++) assert(fabs(own[k] - (on ? sq[k] : keep[k])) < 1e-4);
        if (!on || !fullpane) { assert(r[0] == (uintptr_t)di); continue; }
        assert(r[0] != (uintptr_t)di);   // a full-canvas pane: a stand-in with the whole picture's matrix
        const float *o = (const float *)(uintptr_t)(r[0] + 0x10);
        for (int k = 0; k < 16; k++) assert(fabs(o[k] - keep[k]) < 1e-3);
    }
    // not a 16:9 projection (a menu's own): untouched
    float other[16]; memcpy(other, proj, sizeof proj); other[5] = 1.358f;
    memcpy(di + 0x10, other, sizeof other);
    sz[0] = 300; sz[1] = 200;
    uint64_t r[100] = {0}; r[0] = (uintptr_t)di; r[23] = (uintptr_t)pane + 0x70; r[22] = (uintptr_t)pane + 0x50;
    callbacks[OBS_SEAD_WIDE](r, 1 << 5);
    assert(r[0] == (uintptr_t)di);
    r[0] = 0; callbacks[OBS_SEAD_WIDE](r, 1 << 5);
    // rows site: q0 and q4 after the ldp
    memcpy(di + 0x10, proj, sizeof proj);
    memset(r, 0, sizeof r); r[21] = (uintptr_t)di;
    memcpy(&r[32], proj, 16); memcpy(&r[40], proj + 4, 16);
    callbacks[OBS_SEAD_WIDE](r, 3 << 5);
    float *q0 = (float *)&r[32], *q4 = (float *)&r[40];
    for (int k = 0; k < 4; k++) {
        float w0 = proj[k], w4 = proj[4 + k];
        if (on && A > K169) w0 *= (float)(K169 / A);
        if (on && A < K169) w4 *= (float)(A / K169);
        assert(fabs(q0[k] - w0) < 1e-4 && fabs(q4[k] - w4) < 1e-4);
    }
    // the DrawInfo is squeezed with them, and a later load of its rows is not scaled again
    for (int k = 0; k < 16; k++) assert(fabs(((const float *)(di + 0x10))[k] - (on ? sq[k] : keep[k])) < 1e-4);
    float again[8]; memcpy(again, &r[32], 16); memcpy(again + 4, &r[40], 16);
    memset(r, 0, sizeof r); r[21] = (uintptr_t)di;
    memcpy(&r[32], again, 16); memcpy(&r[40], again + 4, 16);
    callbacks[OBS_SEAD_WIDE](r, 3 << 5);
    assert(!memcmp(&r[32], again, 16) && !memcmp(&r[40], again + 4, 16));
}

int main(void) {
    for (int i = 0; i < 8; i++) {
        pid_t c = fork(); assert(c >= 0);
        if (!c) { cam_case(i); ui_case(i); _exit(0); }
        int st; assert(waitpid(c, &st, 0) == c);
        if (!WIFEXITED(st) || WEXITSTATUS(st)) { fprintf(stderr, "sead wide case %d failed\n", i); return 1; }
    }
    puts("sead wide: 8 shape cases (opt-in, not a shape, 21:9, 1:1, 4:3, 8:9, a pack's own modules) of camera, 2D layer and rows passed");
    return 0;
}

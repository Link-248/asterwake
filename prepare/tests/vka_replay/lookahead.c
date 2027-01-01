#include "fixture.h"
#include "vka_draw.c"
#include "state_host.inc"
#define NSLOT exec_slots
#define g_slot exec_slot
#define vka_memu_batch record_batch
#include "vka_drawargs.c"
qstate S;
int vka_memu_batch_cap(void) { return 128; }
int vka_memu_batch(int phase, const vka_dstate *d, const p_draw *w, const uint8_t *p, int i, int bars, int cond) { return 1; }

static const dmsh_vk_entry one = {.bind_count=1};
static const dmsh_vk_bind rw = {.kind=DMSH_VK_KIND_SBUF, .flags=DMSH_VK_BF_RW}, ro = {.kind=DMSH_VK_KIND_SBUF};
static vka_shader ws = {.e=&one, .b=&rw}, rs = {.e=&one, .b=&ro}, ms = {.e=&one, .b=&ro};
static prog_t w = {.serial=1}, r = {.serial=2};
int vka_prog_shaders(const prog_t *p, vka_progsh *ps) {
    *ps = (vka_progsh){.sh={[1]=p == &w ? &ws : &rs, [7]=&ms}};
    return 1;
}
unsigned vka_layer_gen(void) { return 1; }
void vka_layer_want(const prog_t *p) { abort(); }
uint64_t now_ns(void) { return 0; }

typedef struct { op_hdr h; union { p_bind_program prog; p_draw draw; p_render_cond cond; }; } rec;
#define PROG(p) {{OP_BIND_PROGRAM, .size=sizeof(rec)}, .prog={(p), NVN_SHADER_STAGE_FRAGMENT_BIT}}
#define DRAW(kind) {{OP_DRAW, .size=sizeof(rec)}, .draw={.prim=(kind)}}
#define BAR {{OP_BARRIER, .size=sizeof(rec)}}
#define COND(m) {{OP_RENDER_COND, .size=sizeof(rec)}, .cond={.mode=(m)}}
#define STOP {{OP_END, .size=sizeof(rec)}}
static int scan(const rec *r) { return g_memu_take = memu_walk((const uint8_t *)r, MEMU_ADD); }
int main(void) {
    vka_dstate_reset(&S.d);
    rec mesh_writes[] = {PROG(&w), DRAW(NVN_PRIM_MESH), DRAW(NVN_PRIM_MESH), BAR, PROG(&r), DRAW(NVN_PRIM_MESH), STOP};
    assert(scan(mesh_writes) == 2 && g_memu_stop[MEMU_STOP_WBAR] == 1 && !g_memu_short);   // the third would be dropped
    assert(memu_walk((const uint8_t *)mesh_writes, MEMU_MESH) == 2);                       // the later walks take the same draws
    rec plain_writes[] = {PROG(&r), DRAW(NVN_PRIM_MESH), PROG(&w), DRAW(0), BAR, PROG(&r), DRAW(NVN_PRIM_MESH), STOP};
    assert(scan(plain_writes) == 1);
    rec reads[] = {PROG(&r), DRAW(NVN_PRIM_MESH), DRAW(0), BAR, DRAW(NVN_PRIM_MESH), BAR, PROG(&w), DRAW(NVN_PRIM_MESH), STOP};
    assert(scan(reads) == 3);                                                              // a writer behind the barriers stops nothing
    rec skipped[] = {PROG(&w), COND(3), DRAW(0), COND(2), PROG(&r), DRAW(NVN_PRIM_MESH), BAR, DRAW(NVN_PRIM_MESH), STOP};
    assert(scan(skipped) == 2);                                                            // a draw known to be skipped writes nothing
    S.d.rast_discard = 1;
    assert(scan(mesh_writes) == 3);                                                        // no pixel shader runs
}
void vka_draw_words(vka_bstate *b, const p_draw *d, const p_draw_idx *di) {}
int vka_pass_keep(void) { return 0; }
int vka_rt_same(const p_set_rt *a, int ha, const p_set_rt *b, int hb) { abort(); }
int vka_tf_enabled(void) { return 0; }

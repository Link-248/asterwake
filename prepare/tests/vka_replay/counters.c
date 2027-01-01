#define DM_GENERIC_HOST 1
#include "fixture.h"
#include "vka_exec_parts.h"
#define rc_note texture_note
#include "vka_tex_parts.h"
#include "vka_draw_parts.h"

static int allow_scratch, source_reads, locks, gpu;
static uint64_t done;
static uint8_t scratch[VKA_GML_BYTES];
pthread_mutex_t g_tmu = PTHREAD_MUTEX_INITIALIZER;
#define vka_tbuf_wrote(...) ((void)0)
#define vka_addr(a,n,b,c,d) ((n) == 1 ? ++source_reads : 1)
#define vka_done() done
#define vka_rcg_enabled() gpu
#define vka_static(...) 0
#define vka_scratch(n,align,s) (*(s) = (vka_span){.ptr=scratch}, allow_scratch)
#define vka_draw_run_break() ((void)0)
int vka_tf_enabled(void) { return 0; }
int vka_grid_enabled;
void grid_copy(uint64_t a, uint64_t b, uint64_t n, int backed) { abort(); }
void vka_staging_gpu(uint64_t a, uint64_t n) {}
#define gettid() 1
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#include "vka_drawbind.c"
#include "vka_texgw.c"
#undef rc_note
static int counted_lock(pthread_mutex_t *mu) { locks++; return pthread_mutex_lock(mu); }
#define pthread_mutex_lock counted_lock
#include "vka_exec.c"
#undef pthread_mutex_lock
static void stamps(void) {
    uint32_t mem[12], expected[12];
    uint64_t a = (uintptr_t)(mem + 2), rec[2] = {0, UINT64_C(0x1020304050607080)};
    pop ops[3]; g_post = ops; g_npost = 3; g_n_sub = 1; g_rc_rec = 1;
    // Keep page history for a future predicate even before the first timestamp.
    vka_rc_transfer(a, 4);
    assert(locks == 0 && rc_touched(a));
    ops[0] = (pop){.addr = a, .q1 = rc_reserve(a)};
    ops[1] = (pop){.addr = a + 64, .q1 = rc_reserve(a + 64)};
    locks = 0;
    vka_rc_transfer(a - 4, 4);
    vka_rc_transfer(a + 80, 4);
    assert(locks == 0);
    vka_rc_transfer(a - 4, 8);
    vka_rc_transfer(a + 76, 8);
    assert(g_rc_slots[ops[0].q1 - 1].mask == 15 && g_rc_slots[ops[1].q1 - 1].mask == 0xf000);
    rc_store(ops, NULL);
    rc_store(ops + 1, NULL);
    ops[0].q1 = rc_reserve(a);
    locks = 0;
    vka_rc_transfer(a + 64, 4);
    assert(locks == 0);
    rc_store(ops, NULL);
    for (int start = 0; start < 12; start++) for (int stop = start + 1; stop <= 12; stop++) {
        g_ngw = 0;
        memset(mem, 0xa5, sizeof mem);
        memcpy(expected, mem, sizeof mem);
        memcpy(expected + 2, rec, 16);
        vka_tex_gw_fill(a, 8, 19);   // the timestamp supersedes this fill
        ops[0] = (pop){2, 0, 0, NVN_COUNTER_TYPE_TIMESTAMP, a, 0, rc_reserve(a)};
        ops[1] = (pop){2, 0, 1, NVN_COUNTER_TYPE_TIMESTAMP_TOP, a, 0, rc_reserve(a)};
        ops[2] = (pop){1, 0, 0, 0, a};
        rc_note(a, RCK_TS, 0, 0, 0);
        uint64_t dst = (uintptr_t)(mem + start), size = 4 * (stop - start);
        for (uint32_t x = 4; x <= 5; x++) {
            vka_tex_gw_fill(dst, size, x);
            for (int k = start; k < stop; k++) expected[k] = x;
        }
        assert(ops[0].q1 != ops[1].q1 && ops[2].q1 == 0);
        for (int i = 0; i < 2; i++) {
            uint64_t v = 0;
            if (i) memcpy(&v, mem + 6, 8);
            assert(vka_tex_counter_read(a + 16 * i, i ? 0 : rcm_find(a)->since, 0, &v));
            assert(!memcmp(&v, expected + 2 + 4 * i, 8));
        }
        for (int j = 0; j < 12; j++) assert(mem[j] == 0xa5a5a5a5u);
        for (int j = start; j < stop; j++) mem[j] = 5;
        rc_store(&ops[0], rec); rc_store(&ops[1], rec);
        assert(!memcmp(mem, expected, sizeof mem));
    }
    g_ngw = 0;
    uint64_t v = 0;
    vka_tex_gw_fill(a, 8, 23);
    assert(!vka_tex_counter_read(a, 0, 0, NULL));
    vka_tex_gw_opaque(a, 4);
    assert(!vka_tex_counter_read(a, 0, 0, &v));
    vka_tex_gw_fill(a, 4, 7);
    assert(vka_tex_counter_read(a, 0, 0, &v) && v == ((uint64_t)23 << 32 | 7));
    for (int j = 0; j < g_ngw; j++) g_gw[j].fence = 10;
    assert(vka_tex_counter_read(a, 0, 10, NULL));
    v = 12;
    assert(vka_tex_counter_read(a, 0, 10, &v) && v == 12);
    gml_log pending = {0}; g_gml_pending = &pending;
    assert(!vka_tex_counter_read(a, 0, 9, &v));
    // Delay completion across a copy, growth and a later report at the same address.
    pop held[129];
    for (int i = 0; i < 129; i++) {
        ops[0].q1 = rc_reserve(a);
        held[i] = ops[0];
    }
    g_n_sub++;
    vka_rc_transfer(a, 8);
    ops[0].q1 = rc_reserve(a);
    memset(mem + 2, 0x35, 8);
    for (int i = 128; i >= 0; i--) rc_store(&held[i], rec);
    assert(mem[2] == 0x35353535 && mem[3] == 0x35353535);
    rc_store(ops, rec);
    assert(!memcmp(mem + 2, rec, 16));
    assert(g_rc_used == 130);
    assert(!g_rc_live && rc_touched(a) && !rc_touched(a + 0x8000));
    ops[0].q1 = rc_reserve(a);
    rc_store(ops, NULL);
    assert(!g_rc_live);
    g_ngw = 0; g_gml_pending = NULL;
    vka_tex_gw_fill(a, 8, 5);
    rc_note(a, RCK_OQ, 17, 1, 0);
    assert(rcm_find(a)->q0 == 17);
    assert(vka_tex_counter_read(a, rcm_find(a)->since, 0, NULL));
    vka_tex_gw_fill(a, 4, 7);
    assert(!vka_tex_counter_read(a, rcm_find(a)->since, 0, NULL));
    g_ngw = 0;
    uint64_t src = UINT64_C(0x1122334455667788);
    ops[0].q1 = rc_reserve(a);
    rc_note(a, RCK_TS, 0, 0, 0);
    gw_add(GW_COPY, a + 1, 3, (uintptr_t)&src, 0, NULL);
    v = 0;
    assert(vka_tex_counter_read(a, rcm_find(a)->since, 0, &v) && v == 0x66778800);
    memcpy((char *)mem + 9, &src, 3);
    rc_store(ops, rec);
    assert(mem[2] == 0x66778800 && !mem[3]);
    vka_tex_gw_opaque((uintptr_t)&src, 1);
    assert(!vka_tex_counter_read(a, 0, 0, &v));
    vka_tex_gw_update(a, 8, &src);
    assert(vka_tex_counter_read(a, 0, 0, &v) && v == src);
    free(g_gw[g_ngw - 1].data);
    free(g_rc_slots); free(g_rcm); free(g_gw);
}
static int enable_tf, enable_stats;
static void report(uint64_t t, uint64_t ad) {
    int stats = enable_stats && t == NVN_COUNTER_TYPE_INPUT_VERTICES;
    rc_note(ad, vka_counter_kind(0, 0, 1, stats, enable_tf && tfc_type(t), 1), 0, 0, 0);
}
static void measured(void) {
    uint64_t pair[4] = {0};
    p_render_cond rc = {.addr=(uintptr_t)pair, .mode=1};
    enable_tf = enable_stats = gpu = 1; G.buf = (VkBuffer)1;
    g_rc_rec = 1;
    int types[] = {NVN_COUNTER_TYPE_INPUT_VERTICES, NVN_COUNTER_TYPE_TRANSFORM_FEEDBACK_PRIMITIVES_WRITTEN,
                   NVN_COUNTER_TYPE_PRIMITIVES_GENERATED};
    for (int i=0; i<3; i++) {
        unsigned sub = ++g_n_sub;
        report(types[i], rc.addr);
        assert(!rc_cond(&rc, NULL) && S.rc_cat == RCG_UNKNOWN);
        g_rc_subf[sub].sub = sub; g_rc_subf[sub].fence = ++done + 1; g_n_sub++;
        assert(!rc_cond(&rc, NULL) && S.rc_cat == RCG_UNKNOWN);
        pair[0] = pair[2] = i + 1; done++;
        assert(rc_cond(&rc, NULL) && S.rc_cat == RCG_CPU_SKIP);
        pair[2]++;
        assert(!rc_cond(&rc, NULL) && S.rc_cat == RCG_CPU_DRAW);
        enable_tf = enable_stats = 0;
        report(types[i], rc.addr);
        g_n_sub++;
        pair[0] = pair[2] = 0;
        assert(!rc_cond(&rc, NULL) && S.rc_cat == RCG_UNKNOWN);
        enable_tf = enable_stats = 1;
    }
}
static void depth(void) {
    uint64_t pair[4] = {0};
    p_render_cond rc = {.addr=(uintptr_t)pair, .mode=1};
    // Simulate a copied, pending query and an in-flight timestamp with known zero count.
    g_n_sub = g_rc_rec = 1;
    rc_note(rc.addr, RCK_OQ, 3, 1, 0);
    rc_note(rc.addr + 16, RCK_TS, 0, 0, 0);
    gpu = 1; G.buf = (VkBuffer)1;
    g_rcg_copied = g_oq_head = 4;
    op_hdr ops[] = {{OP_DRAW, .size = 8}, {OP_BARRIER, .size = 8}, {OP_RENDER_COND, .size = 8}};
    assert(!rc_cond(&rc, (const uint8_t *)ops) && S.rc_cat == RCG_GPU && S.rc_slot == 3);
    S.rc_gpu = 0;
    ops[1].op = OP_RESOLVE_DEPTH;
    assert(!memu_allowed(ops[1].op));
    assert(!rc_cond(&rc, (const uint8_t *)ops) && S.rc_cat == RCG_GPU && S.rc_gpu);
    assert(S.rc_slot == 3 && !S.rc_inv);
    op_hdr sub[] = {{OP_RESOLVE_DEPTH, .size = 8}, {OP_END, .size = 8}};
    struct { op_hdr call; const op_hdr *addr; op_hdr next; } list =
        {{OP_CALL, .size = 16}, sub, {OP_RENDER_COND, .size = 8}};
    rc.mode = 0;
    assert(!rc_cond(&rc, (const uint8_t *)&list) && S.rc_cat == RCG_GPU && S.rc_inv);
    unsigned reject[] = {OP_CLEAR_DS, OP_DISPATCH, OP_COPY_B2B, OP_SET_RT};
    for (int i = 0; i < 4; i++) {
        S.rc_gpu = 0;
        ops[1].op = reject[i];
        assert(!rc_cond(&rc, (const uint8_t *)ops) && S.rc_cat == RCG_UNKNOWN && !S.rc_gpu);
    }
    free(g_rcm);
}
static void unlogged(void) {
    uint64_t mem[516] = {0}, src = 7, a = (uintptr_t)mem;
    uint64_t *other = mem + 512; other[2] = 7;
    p_render_cond rc = {.addr=a, .mode=0};
    VkDescriptorBufferInfo bi;
    g_n_sub = g_rc_rec = 1;
    rc_note(a, RCK_TS, 0, 0, 0);
    gw_add(GW_COPY, a, 8, (uintptr_t)&src, 0, NULL);
    uint64_t table[3][4] = {{0}, {(uintptr_t)&src, (uintptr_t)&src + 8}, {a, a + sizeof mem}};
    assert(rc_cond(&rc, NULL) && source_reads == 8);
    allow_scratch = 1;
    assert(gmem_log(&bi, (uint8_t *)table, 2) && !g_gml_pending && g_gml_none == 1);
    source_reads = 0;
    assert(!rc_cond(&rc, NULL) && S.rc_cat == RCG_UNKNOWN && !source_reads);
    vka_tex_gw_fill(a, 8, 7);
    assert(!rc_cond(&rc, NULL) && S.rc_cat == RCG_UNKNOWN);
    g_rc_subf[1].sub = 1; g_rc_subf[1].fence = 9;
    g_n_sub++; done = 8;
    assert(!rc_cond(&rc, NULL) && S.rc_cat == RCG_UNKNOWN);
    // A new report without transfers bypasses the ordinary page filter.
    rc.addr = (uintptr_t)other;
    assert(!rc_touched(rc.addr) && !rc_touched(rc.addr + 23));
    rc_note(rc.addr, RCK_TS, 0, 0, 0);
    assert(!rc_cond(&rc, NULL) && S.rc_cat == RCG_UNKNOWN);
    done = 9;
    assert(rc_cond(&rc, NULL) && S.rc_cat == RCG_CPU_SKIP);
    gw_add(GW_COPY, rc.addr, 8, (uintptr_t)&src, 0, NULL);
    assert(!rc_cond(&rc, NULL) && S.rc_cat == RCG_CPU_DRAW && source_reads == 8);
    // When even scratch fails, the descriptor writer can still bind a sink or null log.
    allow_scratch = 0;
    assert(!gmem_log(&bi, (uint8_t *)table, 2));
    assert(!rc_cond(&rc, NULL) && S.rc_cat == RCG_UNKNOWN && source_reads == 8);
    // The next condition may arrive after the recorder has reused the fence slot.
    g_rc_subf[2].sub = 66; g_rc_subf[2].fence = 74;
    g_n_sub = 67; done = 73; g_ngw = 0;
    assert(rc_cond(&rc, NULL) && S.rc_cat == RCG_CPU_SKIP);
    free(g_rcm); free(g_gw);
}

int main(int argc, char **argv) {
    dm_generic_render_cond = 2;
    if (!strcmp(argv[1], "stamps")) stamps();
    else if (!strcmp(argv[1], "measured")) measured();
    else if (!strcmp(argv[1], "depth")) depth();
    else if (!strcmp(argv[1], "unlogged")) unlogged();
    else abort();
}

#include "fixture.h"
#include "gpu/nvn_sparse.c"
#include "hle_nvn_parts.h"
#include "hle_nvncmd.c"
#include "vka_exec_parts.h"
#include <sys/mman.h>
#include "pool_host.h"
_Atomic int g_shp_n, vka_hang_declared;
uint64_t dm_nvn_frame_count(void) { return 0; }

static int walks, aliases, placed;
static uint32_t storage[2048];
static uint8_t *const physical = (uint8_t *)storage;
#define vka_addr placed_word
static int placed_word(uint64_t a, uint64_t n, void *b, void *o, void *d) {
    return placed && a >= (uintptr_t)physical && a + n <= (uintptr_t)physical + sizeof storage;
}
static int alias(uint64_t a, uint64_t end) {
    aliases++;
    return nvn_sparse_alias(a, end);
}
static uint64_t walk(uint64_t a, uint64_t n, uint64_t *p) {
    assert(n == 4);
    walks++;
    return nvn_sparse_buffer_run(a, n, p);
}
#define nvn_sparse_alias alias
#define nvn_sparse_buffer_run walk
#include "post_host.h"

qs *event_queue(void);
qs_sub *submission(const void *list, int serial, int fence);
void queued_timeout(void);
static qs *scheduler;
static int ran;
static uint64_t zero(void *c) { return 0; }
static void complete(void) {
    post_run(g_post, g_npost);
    g_post = NULL;
    g_npost = g_postcap = 0;
}
typedef struct { op_hdr h; p_wait_event w; } cmd;
static cmd record(volatile uint32_t *w, int mode, uint32_t value) {
    cmd records[2];
    cmd_t c = {.cur=(uint8_t *)records, .end=(uint8_t *)(records + 2)};
    ev_t e = {.val=w};
    if (mode < 0) h_nvnCommandBufferReportValue((NVNcommandBuffer *)&c, value, (uintptr_t)w);
    else h_nvnCommandBufferSignalEvent((NVNcommandBuffer *)&c, (NVNevent *)&e, mode, 0, 0, value);
    assert(records[0].h.op == OP_SIGNAL_EVENT && records[0].h.size == sizeof(cmd));
    return records[0];
}
static int run(void *ctx, qs_sub *s) {
    const cmd *p = (const cmd *)s->h[0];
    for (; p->h.op != OP_END; p++) {
        if (p->h.op == OP_SIGNAL_EVENT) replay_event(&p->w);
        else assert(vka_wait_pass(p->h.op, &p->w, (const uint8_t *)p));
    }
    ran++;
    qs_commit(scheduler, s->fence, 1);
    return 0;
}
#define IS(name) (!strcmp(argv[1], name))
int main(int argc, char **argv) {
    uint8_t *base = mmap(NULL, 8192, PROT_NONE, MAP_PRIVATE | MAP_ANON, -1, 0);
    assert(base != MAP_FAILED);
    vpte *pt[] = {NULL};
    struct vpool pool = {.base=base, .len=8192, .size=8192, .pt=pt}, *vp = &pool;
    g_vp = &vp; g_nvp = 1;
    g_vp_lo = (uintptr_t)base; g_vp_hi = g_vp_lo + 8192;
    vpt_set(vp, 0, 4096, physical);
    int offset = IS("last") ? 4092 : 20;
    volatile uint32_t *va = (void *)(base + offset), *pa = (void *)(physical + offset);
    volatile uint32_t *hole = va + 1024;
    *pa = 3;
    if (IS("off")) set_number("DM_VK_EVENT_SPARSE", 0);
    scheduler = event_queue();
    scheduler->run = run;
    scheduler->now = scheduler->done = zero;
    cmd end = {{OP_END, .size = 8}}, sig[] = {record(va, 0, 42), end};
    cmd wait[] = {{{OP_WAIT_EVENT, .size = sizeof(cmd)}, {va, 0, 42}}, end};
    if (IS("signal") || IS("last") || IS("report") || IS("add")) {
        if (IS("report")) sig[0] = record(va, -1, 42);
        if (IS("add")) sig[0] = record(va, NVN_EVENT_SIGNAL_MODE_ADD, 39);
        replay_event(&sig->w);   // inline, without the scheduler: test the completion store itself
        assert(*pa == 3);
        vpt_set(vp, 0, 4096, physical + 4096);
        complete();
        assert(*pa == 42 && pa[1024] == 0 && walks == 1);
    } else if (IS("order")) {
        cmd list[] = {record(va, 1, 6), record(va, 0, 13), record(va, 1, 4), end};
        qs_submit(scheduler, submission(list, 1, 1));
        assert(*pa == 3 && qs_ev_value(scheduler, pa) == 17);
        complete();
        assert(*pa == 17 && walks == 3);
    } else if (IS("missing_signal")) {
        sig[0] = record(hole, 0, 42);
        qs_submit(scheduler, submission(sig, 1, 1));
        assert(!g_npost && !scheduler->nev && walks == 1 && *pa == 3);
    } else if (IS("missing_wait")) {
        wait[0].w.val = hole;
        qs_submit(scheduler, submission(wait, 1, 1));
        assert(ran == 1 && !scheduler->n_park && walks == 1);
    } else if (IS("backlog")) {
        uint32_t gate = 0;
        cmd first[] = {{{OP_WAIT_EVENT, .size = sizeof(cmd)}, {&gate, 0, 1}}, end};
        qs_submit(scheduler, submission(first, 1, 1));
        qs_submit(scheduler, submission(wait, 1, 2));
        assert(!ran && !walks);
        vpt_set(vp, 0, 4096, physical + 4096);
        gate = 1;
        assert(qs_poll(scheduler) == 1 && ran == 1 && scheduler->n_whole == 2);
        qs_submit(scheduler, submission(sig, 2, 3));
        assert(qs_poll(scheduler) == 1 && ran == 3 && !qs_parked(scheduler));
        complete();
        assert(*pa == 3 && pa[1024] == 42 && walks == 2);
    } else if (IS("later")) {
        cmd list[] = {record(pa, 0, 42), wait[0], end};
        qs_submit(scheduler, submission(list, 1, 1));
        assert(ran == 1 && scheduler->n_pass_queued == 1 && walks == 1);
    } else if (IS("ordinary") || IS("unplaced")) {
        placed = IS("ordinary");
        g_vp_lo = 0; g_vp_hi = UINTPTR_MAX;   // exercise both paths inside the broad candidate bounds
        cmd list[] = {record(pa, 1, 39), {{OP_WAIT_EVENT, .size = sizeof(cmd)}, {pa, 0, 42}}, end};
        qs_submit(scheduler, submission(list, 1, 1));
        complete();
        assert(*pa == 42 && !walks && (!placed || !aliases));
        qs_submit(scheduler, submission(wait, 2, 2));   // same word through its reservation
        assert(ran == 2 && scheduler->n_pass_queued == 2 && walks == 1);
    } else if (IS("off")) {
        replay_event(&sig->w);
        assert(g_npost == 1 && g_post[0].addr == (uintptr_t)va && !walks && !aliases);
    } else {
        if (IS("physical_wait")) wait[0].w.val = pa;
        if (IS("physical_signal")) sig[0] = record(pa, 0, 42);
        qs_sub *s = submission(wait, 1, 1);
        if (IS("remap")) { vpt_set(vp, 0, 4096, physical + 4096); pa += 1024; }
        qs_submit(scheduler, s);
        assert(!ran && scheduler->n_whole == 1 && s->word == pa);
        if (IS("queued")) queued_timeout();
        assert(!ran && !scheduler->n_force[QS_WHY_CPU_WAIT] && !scheduler->n_force[QS_WHY_TIMEOUT]);
        qs_submit(scheduler, submission(sig, 2, 2));
        assert(ran == 1 && *pa != 42 && qs_poll(scheduler) == 1);
        assert(ran == 2 && !qs_parked(scheduler) && scheduler->n_release == 1);
        complete();
        assert(*pa == 42 && walks == 2 - IS("physical_wait") - IS("physical_signal"));
    }
    qs_ev_free(scheduler); free(g_post); free(pt[0]);
    assert(!munmap(base, 8192));
}

"""Replay the event records on the host with an inaccessible Android-style reservation."""
import subprocess
import tempfile
import unittest
from pathlib import Path
from tools.parts import take, whole
INCLUDES = [f'-I{Path(__file__).resolve().parents[2] / d}' for d in ('runtime', '.')]   # where the C sources' includes start

VK = Path(__file__).resolve().parents[2] / 'runtime/vulkan'
NVN = Path(__file__).resolve().parents[2] / 'runtime/nvn'


def section(source, first, end):
    start = source.index(first)
    return source[start:source.index(end, start)]


def function(source, first):
    return section(source, first, "\n}") + "\n}\n"


def fixture():
    nvn = whole(NVN / "hle_nvn.c")
    sparse = (NVN.parent / "gpu/nvn_sparse.c").read_text()
    worker = (VK / "vka_worker.c").read_text()
    replay = whole(VK / "vka_exec.c")
    code = r"""
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <sys/mman.h>
#include "gpu/nvn_sparse.h"
#include "vulkan/vka_qsched.h"
#define die(...) abort()
#define VRED_ONCE(...) do { fprintf(stderr, "[RED] " __VA_ARGS__); fputc('\n', stderr); } while (0)
#define VKA_ENV(k,d) (getenv(k) ? atoi(getenv(k)) : (d))
_Atomic uintptr_t g_vp_lo, g_vp_hi;
"""
    code += section(sparse, "struct vpool **g_vp;", "int nvn_sparse_copies(")
    code += section(sparse, "static const vpte *vpt_get(", "int vpool_map(")
    code += function(sparse, "int nvn_sparse_alias(")
    code += function(sparse, "static struct vpool *vpool_at(")
    code += section(sparse, "uint64_t sparse_run(", "// Every run of consecutive mapped pages")
    code += r"""
static int walks, aliases, placed;
static uint32_t storage[2048];
static uint8_t *const physical = (uint8_t *)storage;
static int vka_addr(uint64_t a, uint64_t n, void *b, void *o, void *d) {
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
"""
    code += take('runtime/vulkan/vka_exec.c', 'rc_address vka_event_word')
    code += r"""
static qs g_qs;
static int t_worker = 1, ran;
static uint64_t zero(void *c) { return 0; }
#define qs_done_cb zero
static uint64_t clock_ns = 1, g_stuck_t;
static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
#define wns() clock_ns
#define vka_worker_cpu_blocked() 1
#define vka_qtrace_on() 1
#define VLOG(...) ((void)0)
#define vka_qtrace(kind,q,f,x,a,b,c,d,w) ((void)(c), (void)(d))
enum { QT_PARK, QT_PASS, QT_RELEASE };
"""
    code += section(worker, "static void qt_wait(", "static int g_npres;")
    code += section(worker, "enum { J_SUB", "static pthread_mutex_t g_mu =")
    code += section(worker, "enum { QS_STUCK_NS =", "uint64_t vka_worker_cpu_blocked(")
    code += section(worker, "static uint64_t qs_now_cb(", "static void qs_timeout_cb(")
    code += function(worker, "static void qs_step(")
    code += section(worker, "// Waits asked by the replay", "// A CPU thread blocks on fence")
    code += r"""
#define vka_as_note(...) ((void)0)
#define stg_copy(...) ((void)0)
static struct { int row, img; } g_stg_q[1];
"""
    code += function(worker, "static void fence_syncs(")
    code += take('runtime/vulkan/vka_exec.c', 'pop')
    code += "\nstatic pop *g_post; static int g_npost, g_postcap;\n"
    code += take('runtime/vulkan/vka_exec.c', 'post')
    code += r"""
static void complete(void) {
    pop *ops = g_post;
    for (int i = 0; i < g_npost; i++) {
"""
    code += section(replay, "        if (ops[i].kind == 1) { volatile", "        else {")
    code += r"""
    }
    g_npost = 0;
}
typedef struct { op_hdr h; p_wait_event w; } cmd;
#define NVN(name, ret, ...) static ret name(__VA_ARGS__)
#define cmd_alloc(c, n) ((uint8_t *)(c))
#define CB(c) (c)
#define shp_bind(...) ((void)0)
#define cs_op(...) ((void)0)
"""
    code += section(nvn, "static void put_hdr(", "\n") + "\n"
    code += take('runtime/nvn/hle_nvn.c', 'nvnCommandBufferSignalEvent')
    code += take('runtime/nvn/hle_nvn.c', 'nvnCommandBufferReportValue')
    code += r"""
static cmd signal_cmd(volatile uint32_t *w, int mode, uint32_t value) {
    cmd r;
    ev_t e = {.val = w};
    nvnCommandBufferSignalEvent((NVNcommandBuffer *)&r, (NVNevent *)&e, mode, 0, 0, value);
    return r;
}
static void replay_signal(const cmd *r) {
    const void *a = &r->w;
    switch (r->h.op) {
"""
    code += section(replay, "        case OP_SIGNAL_EVENT: {", "        case OP_WAIT_EVENT:")
    code += r"""
    default: abort();
    }
}
static int run(void *ctx, qs_sub *s) {
    const cmd *p = (const cmd *)s->h[0];
    for (; p->h.op != OP_END; p++) {
        if (p->h.op == OP_SIGNAL_EVENT) replay_signal(p);
        else assert(vka_wait_pass(p->h.op, &p->w, (const uint8_t *)p));
    }
    ran++;
    qs_commit(&g_qs, s->fence, 1);
    return 0;
}
static qs_sub *submission(cmd *list, int serial, int fence) {
    job_t j = {J_SUB};
    int cap = 0, sq = -1;
    fence_syncs((const uint8_t *)list, fence, 0, &j, &cap, &sq);
    qs_sub *q = calloc(1, sizeof *q);
    q->h = malloc(sizeof *q->h);
    q->h[0] = (const uint8_t *)list;
    q->serial = serial; q->fence = fence;
"""
    code += section(worker, "            q->w0kind = j.w0kind;", "            vka_qtrace(QT_SUB")
    return code + r"""
    return q;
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
    g_qs.run = run; g_qs.now = g_qs.done = zero; g_qs.note = qs_note_cb; g_evlog = 10;
    cmd end = {{OP_END, .size = 8}}, sig[] = {signal_cmd(va, 0, 42), end};
    cmd wait[] = {{{OP_WAIT_EVENT, .size = sizeof(cmd)}, {va, 0, 42}}, end};
    if (IS("signal") || IS("last") || IS("report") || IS("add")) {
        if (IS("report")) nvnCommandBufferReportValue((NVNcommandBuffer *)sig, 42, (uintptr_t)va);
        if (IS("add")) sig[0] = signal_cmd(va, NVN_EVENT_SIGNAL_MODE_ADD, 39);
        replay_signal(sig);   // inline, without the scheduler: test the completion store itself
        assert(*pa == 3);
        vpt_set(vp, 0, 4096, physical + 4096);
        complete();
        assert(*pa == 42 && pa[1024] == 0 && walks == 1);
    } else if (IS("order")) {
        cmd list[] = {signal_cmd(va, 1, 6), signal_cmd(va, 0, 13), signal_cmd(va, 1, 4), end};
        qs_submit(&g_qs, submission(list, 1, 1));
        assert(*pa == 3 && qs_ev_value(&g_qs, pa) == 17);
        complete();
        assert(*pa == 17 && walks == 3);
    } else if (IS("missing_signal")) {
        sig[0] = signal_cmd(hole, 0, 42);
        qs_submit(&g_qs, submission(sig, 1, 1));
        assert(!g_npost && !g_qs.nev && walks == 1 && *pa == 3);
    } else if (IS("missing_wait")) {
        wait[0].w.val = hole;
        qs_submit(&g_qs, submission(wait, 1, 1));
        assert(ran == 1 && !g_qs.n_park && walks == 1);
    } else if (IS("backlog")) {
        uint32_t gate = 0;
        cmd first[] = {{{OP_WAIT_EVENT, .size = sizeof(cmd)}, {&gate, 0, 1}}, end};
        qs_submit(&g_qs, submission(first, 1, 1));
        qs_submit(&g_qs, submission(wait, 1, 2));
        assert(!ran && !walks);
        vpt_set(vp, 0, 4096, physical + 4096);
        gate = 1;
        assert(qs_poll(&g_qs) == 1 && ran == 1 && g_qs.n_whole == 2);
        qs_submit(&g_qs, submission(sig, 2, 3));
        assert(qs_poll(&g_qs) == 1 && ran == 3 && !qs_parked(&g_qs));
        complete();
        assert(*pa == 3 && pa[1024] == 42 && walks == 2);
    } else if (IS("later")) {
        cmd list[] = {signal_cmd(pa, 0, 42), wait[0], end};
        qs_submit(&g_qs, submission(list, 1, 1));
        assert(ran == 1 && g_qs.n_pass_queued == 1 && walks == 1);
    } else if (IS("ordinary") || IS("unplaced")) {
        placed = IS("ordinary");
        g_vp_lo = 0; g_vp_hi = UINTPTR_MAX;   // exercise both paths inside the broad candidate bounds
        cmd list[] = {signal_cmd(pa, 1, 39), {{OP_WAIT_EVENT, .size = sizeof(cmd)}, {pa, 0, 42}}, end};
        qs_submit(&g_qs, submission(list, 1, 1));
        complete();
        assert(*pa == 42 && !walks && (!placed || !aliases));
        qs_submit(&g_qs, submission(wait, 2, 2));   // same word through its reservation
        assert(ran == 2 && g_qs.n_pass_queued == 2 && walks == 1);
    } else if (IS("off")) {
        replay_signal(sig);
        assert(g_npost == 1 && g_post[0].addr == (uintptr_t)va && !walks && !aliases);
    } else {
        if (IS("physical_wait")) wait[0].w.val = pa;
        if (IS("physical_signal")) sig[0] = signal_cmd(pa, 0, 42);
        qs_sub *s = submission(wait, 1, 1);
        if (IS("remap")) { vpt_set(vp, 0, 4096, physical + 4096); pa += 1024; }
        qs_submit(&g_qs, s);
        assert(!ran && g_qs.n_whole == 1 && s->word == pa);
        if (IS("queued")) {
            g_qs.now = qs_now_cb; g_qs.pending = qs_pending_cb; g_qs.park_ns = 200000000;
            qs_step(0);
            // Either a timed wait woke before the input was picked, or the worker picked it and polls before replay.
            g_qout = NJOB - 2; g_qin = NJOB + 1;
            g_q[NJOB - 2].kind = J_PRESENT; g_q[NJOB - 1].kind = J_WAIT;
            assert(!qs_pending_cb(NULL));
            g_q[0].kind = J_SUB; clock_ns += 300000000;
            qs_step(0); qs_step(1);
            assert(!ran && !g_qs.n_force[QS_WHY_CPU_WAIT] && !g_qs.n_force[QS_WHY_TIMEOUT]);
        }
        qs_submit(&g_qs, submission(sig, 2, 2));
        assert(ran == 1 && *pa != 42 && qs_poll(&g_qs) == 1);
        assert(ran == 2 && !qs_parked(&g_qs) && g_qs.n_release == 1);
        complete();
        assert(*pa == 42 && walks == 2 - IS("physical_wait") - IS("physical_signal"));
    }
    qs_ev_free(&g_qs); free(g_post); free(pt[0]);
    assert(!munmap(base, 8192));
}
"""


class SparseEvents(unittest.TestCase):
    def test_replay(self):
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / "events.c"
            src.write_text(fixture())
            exe = src.with_suffix("")
            for flags in (["-DDM_VK_GEOM_TRIAL=1"], ["-DDM_GENERIC_HOST=1"]):
                subprocess.run(["cc", "-std=gnu11", "-O2", "-Werror", "-fsanitize=address,undefined", *flags, *INCLUDES, "-I", VK,
                                "-I", NVN, "-I", Path(__file__).resolve().parents[2] / 'runtime/gpu', src, "-o", exe], check=True)
                for case in ("signal", "report", "add", "order", "virtual", "physical_wait", "physical_signal",
                             "queued", "later", "remap", "backlog", "missing_signal", "missing_wait", "last", "ordinary", "unplaced", "off"):
                    with self.subTest(flags=flags, case=case):
                        env = {"DM_VK_EVENT_SPARSE": "0"} if case == "off" else {}
                        result = subprocess.run([exe, case], env=env, capture_output=True, text=True)
                        self.assertEqual(result.returncode, 0, result.stderr)
                        self.assertEqual(result.stderr.count("[RED] "), int(case.startswith("missing_")))


if __name__ == "__main__":
    unittest.main()

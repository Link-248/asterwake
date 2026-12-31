"""Replay output, texture and command state with the host test driver."""
from pathlib import Path
import tempfile
import unittest

from tools.parts import take
from vka_replay import HERE, REPO, VKA, run_replay


def replay_source(source, *sources):
    with tempfile.TemporaryDirectory() as temp:
        path = Path(temp) / 'replay.c'
        path.write_text(source)
        run_replay(str(path.with_suffix('')), sources=sources)


def deferred_bind_fixture():
    recorder = take('runtime/nvn/hle_nvn.c', 'bind_handles nvnCommandBufferBindTexturesDeferred')
    return r"""
#include "fixture.h"
#include "vulkan/vka_draw.c"

static struct { op_hdr header; p_bind_handles bind; } record;
static struct { int tex_base, samp_base; } pools = {16, 8};
#define CB(c) (&pools)
static p_bind_handles *record_handles(int op, size_t bytes) {
    assert(bytes <= sizeof record.bind);
    record.header = (op_hdr){.op = op, .size = sizeof(op_hdr) + bytes};
    return &record.bind;
}
#define RECN(c, op, type, member, n) record_handles(op, offsetof(type, member) + sizeof(record.bind.member[0]) * (n))
#define NVN_NOPROTO(name, ret, ...) static ret h_##name(__VA_ARGS__)
#undef LOG
#define LOG(...) abort()
""" + recorder + r"""
// Other state commands use the pool registry. No pool is bound through it here.
pthread_mutex_t nvn_pl_mu = PTHREAD_MUTEX_INITIALIZER;
pthread_rwlock_t nvn_pl_use = PTHREAD_RWLOCK_INITIALIZER;
plive *nvn_pl;
uint32_t nvn_cpl;
int nvn_dpool_base(const void *pool, int tex) { abort(); }
uint64_t dm_guest_unmapped(uintptr_t addr, size_t len) { abort(); }
void late_host(int what, uint64_t id, uint64_t addr, uint64_t size) {
    assert(what == LH_BIND && addr == record.bind.src && size == 2 * sizeof(uint64_t));
}
void dm_fault_hook_register(int (*fn)(void *, int, void *)) {}
int plat_load_fault(void *addr, int write, void *context) { abort(); }
int plat_mem_read(uint64_t addr, void *out, size_t n) { abort(); }
int plat_load64(uint64_t *out, const uint64_t *src, uint64_t n) {
    memcpy(out, src, n * sizeof *src);
    return 0;
}
"""


class OutputBindings(unittest.TestCase):
    def test_aliases_share_storage_and_keep_their_own_views(self):
        run_replay('texture_aliases', sources=(
            HERE / 'sample_draw.c', VKA / 'vka_imgmem.c', VKA / 'vka_hostmem.c',
            REPO / 'runtime/gpu/nvn_tex.c', REPO / 'runtime/gpu/nvn_deswizzle.c',
        ))

    def test_sparse_fragment_outputs(self):
        # Use the pipeline-key loop from the draw itself, with the real fixed-function
        # conversions. No graphics device is needed to check the resulting write masks.
        draw = take('runtime/vulkan/vka_draw.c', 'draw_body')
        start = draw.index('    int src1_used = 0;')
        end = draw.index('    if (src1_used)', start)
        replay_source(r"""
#include "fixture.h"
#include "vulkan/vka_draw_parts.h"
#undef VRED
#define VRED(...) abort()
#include "vulkan/vka_fixed.c"

static void check(unsigned outputs, unsigned channels, unsigned components, unsigned expected) {
    struct r_state R = {.ncolor = 4};
    static vka_dstate state;
    vka_dstate *d = &state;
    dmsh_vk_entry entry = {.fout_mask = outputs};
    vka_shader shader = {.e = &entry}, *fs = &shader;
    vka_gkey k = {0};
    int variant = 0;
    d->chmask.mask = channels;
    d->color.blend_en = 15;
    for (unsigned i = 0; i < 4; i++) {
        R.cf[i] = VK_FORMAT_R8G8B8A8_UNORM;
        fs->fcomp[i] = (components >> (i * 4)) & 15;
        d->blend[i] = (blend_st){
            .src_rgb = NVN_BLEND_FUNC_ONE, .dst_rgb = NVN_BLEND_FUNC_ZERO,
            .src_a = NVN_BLEND_FUNC_ONE, .dst_a = NVN_BLEND_FUNC_ZERO,
            .eq_rgb = NVN_BLEND_EQUATION_ADD, .eq_a = NVN_BLEND_EQUATION_ADD,
        };
    }
""" + draw[start:end] + r"""
    for (unsigned i = 0; i < 4; i++) {
        assert(k.cfmt[i] == R.cf[i]);
        assert(k.att[i].mask == ((expected >> (4 * i)) & 15));
        assert(k.att[i].en == ((outputs >> i) & 1));
    }
}

int main(void) {
    check(5, 0xffff, 0xffff, 0x0f0f);  // targets 1 and 3 must keep every component
    check(5, 0xf7fd, 0xfefb, 0x0609);  // intersect per-target and per-shader masks
    check(10, 0xffff, 0xffff, 0xf0f0);
    check(15, 0xffff, 0xffff, 0xffff);
    check(0, 0xffff, 0xffff, 0);
    return 0;
}
""")

    def test_cpu_rewrites_a_handle_between_recording_and_replay(self):
        replay_source(deferred_bind_fixture() + r"""
static void replay(int base, int texture, int sampler) {
    static vka_dstate d;
    const int st = 1;
    dmsh_vk_entry entry = {.bind_count = 1};
    dmsh_vk_bind bind = {.kind = DMSH_VK_KIND_TEX, .skind = DMSH_VK_KIND_SAMP_TEX};
    vka_res out;
    d.inited = 1;
    d.b.tex_base = base;
    d.b.samp_base = base / 2;
    d.b.tex[st][2] = 91;
    vka_state_op(&d, record.header.op, &record.bind);
    assert(d.b.tex[st][1] == 0 && d.b.tex[st][2] == 91);
    assert(vka_walk(&d.b, st, &entry, &bind, 0, 0, NULL, NULL, &out, 1, NULL, NULL, 0) == 1);
    assert(out.what == VKA_R_TEX && out.tid == texture + base);
    assert(out.sid == (sampler ? sampler + base / 2 : 0));
}

int main(void) {
    NVNtextureHandle handles[] = {1 | (2u << 20), 9};
    h_nvnCommandBufferBindTexturesDeferred(NULL, 1, 0, 2, handles);
    assert(record.header.op == OP_BIND_TEX);
    assert(record.header.size == sizeof(op_hdr) + offsetof(p_bind_handles, h) + sizeof handles);
    assert(record.bind.defer && record.bind.src == (uintptr_t)handles);
    assert(record.bind.n == 2 && record.bind.first == 0);
    uint64_t saved = record.bind.h[0];
    handles[0] = (7ull << 32) | (5u << 20) | 3;
    handles[1] = 0;
    replay(64, 3, 5);
    handles[0] = 17;
    replay(128, 17, 0);
    handles[0] = (9u << 20) | 11;
    replay(0, 11, 9);
    assert(record.bind.h[0] == saved);

    handles[0] = 0;
    h_nvnCommandBufferBindTexturesDeferred(NULL, 1, 0, 2, handles);
    assert(!record.bind.h[0]);
    handles[0] = (6u << 20) | 14;
    replay(32, 14, 6);
    return 0;
}
""", VKA / 'vka_bind.c')


if __name__ == '__main__':
    unittest.main()

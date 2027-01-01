"""Programs can bind just one of their stages. Exercise the native pair cache and request writer."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest
from tools.parts import take, whole
INCLUDES = [f'-I{Path(__file__).resolve().parents[2] / d}' for d in ('runtime', '.')]   # where the C sources' includes start

VK = Path(__file__).resolve().parents[2] / 'runtime/vulkan'


@unittest.skipUnless(shutil.which("cc"), "C compiler required")
class LayerBind(unittest.TestCase):
    def test_ready_stage_of_incomplete_program(self):
        state = take(VK / "vka_draw.c", "vka_state_op")
        bind = state[state.index("case OP_BIND_PROGRAM:"):state.index("case OP_BIND_STATE:")]
        code = r"""
#include "gpu/nvn_obj.h"
#include <assert.h>
#define VKA_NSTAGE 8
typedef struct { int id; } vka_shader;
""" + take(VK / "vka.h", "vka_progsh VKA_BAD_MISSING") + r"""
typedef struct { const prog_t *bst[VKA_NSTAGE], *cprog; } state;
static void bind(state *d, const prog_t *program, int mask) {
    const p_bind_program *a = &(p_bind_program){program,mask};
    switch (OP_BIND_PROGRAM) {
""" + bind + r"""
    }
}
static unsigned generation=1, lookups, wanted;
static vka_shader vert, frag, other;
static unsigned vka_layer_gen(void) { return generation; }
static void vka_layer_want(const prog_t *p) { assert(p->serial==1 || p->serial==3); wanted++; }
static int vka_prog_shaders(const prog_t *p, vka_progsh *ps) {
    lookups++;
    *ps=(vka_progsh){0};
    if (p->serial==2) ps->sh[1]=&other;
    else if (p->serial==3) { ps->sh[1]=&other; ps->bad=VKA_BAD_MISSING; }
    else {
        ps->sh[0]=&vert; ps->layer_gen=generation;
        if (generation==1) ps->bad=VKA_BAD_MISSING;
        else if (generation==2) ps->bad=1u<<1;
        else ps->sh[1]=&frag;
    }
    return 1;
}
#define VKA_BAD_STAYS (VKA_BAD_MISSING<<1)
#define vks_stays_missing(...) 0
""" + take(VK / "vka_draw.c", "g_pm resolve") + r"""
static unsigned draw(state *d, vka_shader *expected) {
    unsigned bad=0;
    vka_shader *sh[5];
    for (int i=0;i<5;i++) assert(resolve(d->bst[i],i,&sh[i],&bad));
    assert(sh[0]==&vert && sh[1]==expected);
    return bad;
}
int main(void) {
    const prog_t p={.serial=1,.nstage=2}, q={.serial=2,.nstage=1};
    state d={0};
    bind(&d,&p,NVN_SHADER_STAGE_VERTEX_BIT | NVN_SHADER_STAGE_FRAGMENT_BIT);
    bind(&d,NULL,NVN_SHADER_STAGE_FRAGMENT_BIT);
    assert(!draw(&d,NULL));  // depth only, even while p's fragment is missing
    bind(&d,&q,NVN_SHADER_STAGE_FRAGMENT_BIT);
    assert(!draw(&d,&other) && lookups==2);
    bind(&d,&p,NVN_SHADER_STAGE_FRAGMENT_BIT);
    assert(draw(&d,NULL)==(VKA_BAD_MISSING|2) && wanted && lookups==2);
    generation++;
    assert(draw(&d,NULL)==2 && lookups==3);  // found but refused
    generation++;
    assert(!draw(&d,&frag) && lookups==4);
    const prog_t r={.serial=3,.nstage=2};
    bind(&d,&r,NVN_SHADER_STAGE_FRAGMENT_BIT);
    assert(!draw(&d,&other));  // r's vertex is missing, only its fragment was selected
    vka_shader *sh;
    unsigned bad=0;
    assert(resolve(&r,0,&sh,&bad) && !sh && bad==(VKA_BAD_MISSING|1));
    assert(resolve(&r,1,&sh,&bad) && sh==&other && bad==(VKA_BAD_MISSING|1));
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "program"
            subprocess.run(["cc", "-std=gnu11", "-Wall", "-Werror", "-fsanitize=address,undefined",
                            *INCLUDES, "-I", VK.parent / "gpu", "-x", "c", "-", "-o", exe], input=code,
                           text=True, check=True)
            subprocess.run([exe], check=True)

    def test_missing_vertex_program(self):
        parts = VK / "vka_draw_parts.h"
        code = r"""
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
typedef struct { unsigned serial, nstage, ready; } prog_t;
static int reads;
static int nvn_prog_key_ready(const prog_t *p, unsigned i, uint8_t *key) { reads++; return p->ready >> i & 1; }
#include "vulkan/vka_draw_skip.h"
#undef DRAW_COUNT_AS
#define DRAW_COUNT_AS(...) ((void)0)
#define VRED(...) printf(__VA_ARGS__), puts("")
""" + take(parts, "vertex_key_mask") + r"""
static void draw(prog_t *v, prog_t *f) { DRAW_SKIP_VERTEX(1, v, f); }
int main(void) {
    prog_t v = {22, 2, 1}, f = {33, 1, 1};
    draw(NULL, &f); draw(&v, &f); v.ready = 3; draw(&v, &v);
    draw(NULL, NULL); draw(&v, &f);
    return reads != 4;
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / 'vertex'
            subprocess.run(['cc', '-std=gnu11', *INCLUDES, '-x', 'c', '-', '-o', exe], input=code, text=True, check=True)
            lines = subprocess.check_output([exe], text=True).splitlines()
        self.assertEqual(len(lines), 4)
        self.assertIn('vertex program 0', lines[0])
        self.assertIn('vertex program 22, 2 slots, keys 0x1, fragment program 33', lines[1])
        self.assertIn('keys 0x3, fragment program 22', lines[2])

    def test_invalid_stage_is_not_a_short_bind(self):
        nvn = Path(__file__).resolve().parents[2] / 'runtime/nvn'
        source = whole(nvn / "hle_nvn.c")

        def function(name):
            start = source.index(name)
            return source[start:source.index("\n}", start) + 2]

        code = r"""
#include "gpu/nvn_obj.h"
#include <assert.h>
#define NVN(name, ret, ...) static ret name(__VA_ARGS__)
#define CB(c) ((cmd_t *)(c))
#define REC(c, op, type) ((type *)rec(c, op, sizeof(type)))
static int g_nvn2_calls = 1, count;
static uint32_t ops[3];
static union { p_bind_buf buf; p_bind_tex1 tex; } records[3];
static void *rec(NVNcommandBuffer *c, uint32_t op, size_t size) {
    assert(count < 3 && size <= sizeof records[0]);
    ops[count] = op;
    return &records[count++];
}
static void rec_packed_buf(NVNcommandBuffer *c, uint32_t op, unsigned arg, uint64_t addr, uint64_t size) { rec(c, op, 8); }
#define BUF_ARG(st, i, n) ((unsigned)(st) | (unsigned)(i) << 3)
""" + function("static void rec_ssbo(") + function("NVN(nvnCommandBufferBindTexture,") + r"""
int main(void) {
    NVNcommandBuffer c = {0};
    nvnCommandBufferBindTexture(&c, NVN_SHADER_STAGE_FRAGMENT, 3, 42);
    // These non-existent stages look like short records for the fragment stage.
    rec_ssbo(&c, BIND_SSBO_SMALL | NVN_SHADER_STAGE_FRAGMENT, 2, 0x4000, 64);
    nvnCommandBufferBindTexture(&c, BIND_TEX1_NVN2 | NVN_SHADER_STAGE_FRAGMENT, 3, 99);
    uint64_t texture = 0;
    for (int i = 0; i < count; i++) if (ops[i] == OP_BIND_TEX1) {
        p_bind_handles tmp;
        const p_bind_handles *b = bind_rec(ops[i], &records[i], &tmp);
        if (b->stage == NVN_SHADER_STAGE_FRAGMENT && b->first == 3) texture = b->h[0];
    }
    assert(texture == 42);
    assert(count == 1);
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "stages"
            subprocess.run(["cc", "-std=gnu11", "-Wall", "-Werror", *INCLUDES, "-I", nvn, "-I", Path(__file__).resolve().parents[2] / 'runtime/gpu',
                            "-x", "c", "-", "-o", exe], input=code, text=True, check=True)
            subprocess.run([exe], check=True)

    def test_bound_stages(self):
        code = (VK / "vka_shader.c").read_text()
        writer = code[code.index("static vka_keyset g_req;"):code.index("// The packer publishes")]
        retry = code[code.index("static void req_retry("):code.index("// Once a second (the present path)")]
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / "bind.c"
            src.write_text(PRE + writer + retry + RUN)
            subprocess.run(["cc", "-std=gnu11", "-pthread", *INCLUDES, "-I", VK, src, "-o", "bind"], cwd=tmp, check=True)
            subprocess.run(["./bind"], cwd=tmp, check=True)
            req = Path(tmp) / "layer/req"
            self.assertEqual(sorted(p.stem for p in req.glob("*.ctl")), [f"{i:016x}" for i in range(1, 10)])
            for f in req.glob("*.ctl"):
                k = int(f.stem, 16)
                self.assertEqual(f.read_bytes(), bytes([k]))
                self.assertEqual(f.with_suffix(".code").read_bytes(), bytes([k + 16]))
            self.assertEqual((req / "pairs.tsv").read_text().splitlines(), [
                f"{v:016x}\t{p:016x}" + ("\tlink" if repair else "")
                for v, p, repair in ((1, 2, 0), (3, 2, 0), (4, 5, 1), (6, 7, 0), (1, 2, 1), (9, 8, 1), (6, 7, 1))])


PRE = r"""
#include "vulkan/vka_layerreq.h"
#include "gpu/dmsh_abi_vk.h"
#include <stdatomic.h>
#include <assert.h>
#define VRED(...) ((void)0)
#define VRED_ONCE(...) ((void)0)
typedef struct { unsigned nstage; struct { uint64_t data; } sd[2]; uint64_t serial; } prog_t;
typedef struct { dmsh_vk_entry e[16]; } vka_shlib;
typedef struct { const vka_shlib *lib; const dmsh_vk_entry *e; uint64_t key, chash; uint32_t varyings; int bad; } vka_shader;
typedef struct { uint64_t key; vka_shader *sh; const vka_shlib *lib; uint64_t ch; } shent;
static shent table[8], *g_sh = table;
static size_t g_shcap = 8;
static const vka_shlib g_ly_tag;
static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static size_t hslot(uint64_t key, size_t cap) { return key & (cap - 1); }
static vka_shlib g_lib, map;
static vka_shader shader[16], replacement[16];
static vka_lylife g_ly = VKA_LYLIFE_INIT(NULL);
static _Atomic unsigned g_layer_gen = 1;
static int g_kept, off, keys, reads, probes, makes, fail;
static uint32_t locations[16];
static unsigned vka_layer_gen(void) { return g_layer_gen; }
static const char *layer_root(void) { return off ? NULL : "layer"; }
static const dmsh_vk_entry *vka_shlib_find(const vka_shlib *l, uint64_t k) {
    probes++; return l->e[k].key ? &l->e[k] : NULL;
}
static const dmsh_vk_entry *main_find(uint64_t k) { return vka_shlib_find(&g_lib, k); }
static const dmsh_vk_entry *main_visible(uint64_t k, const dmsh_vk_entry *e) { (void)k; return e; }
static uint64_t g_frame; static uint64_t vka_frame(void) { return g_frame; }
void vka_layer_want(const prog_t *p);
static vka_shader *vka_shader_make(const vka_shlib *l, uint64_t k) {
    assert(l == &g_lib); return &shader[k];
}
static uint64_t vka_shlib_entry_hash(const vka_shlib *l, const dmsh_vk_entry *e) { return e->mod; }
static vka_shader *layer_make(const vka_shlib *l, uint64_t k) {
    makes++; replacement[k] = (vka_shader){l, &l->e[k], k, l->e[k].mod, locations[k]};
    return &replacement[k];
}
static prog_t a = {2, {{9}, {1}}}, b = {2, {{2}, {8}}}, c = {1, {{3}}}, d = {2, {{4}, {5}}}, e = {2, {{6}, {7}}};
static int prog_key(const prog_t *p, unsigned i, uint8_t *md) {
    assert(p == &a || p == &b || p == &c || p == &d || p == &e);
    keys++; md[0] = p->sd[i].data; return 1;
}
static uint64_t vka_shlib_key(const uint8_t *md) { return md[0]; }
static const dmsh_vk_entry *program_entry(const prog_t *p, unsigned i, uint8_t *md, const vka_shlib *l) { (void)p; (void)i; (void)l; return main_find(md[0]); }
static const uint8_t *nvn_prog_ctl(const prog_t *p, unsigned i, uint32_t *size) {
    *size = 1; return (const uint8_t *)&p->sd[i].data;
}
static const char *miss_stage(const prog_t *p, unsigned i) { return i ? "pixel" : "vertex"; }
static void nvn_ctl_lens(const uint8_t *c, uint32_t *nc, uint32_t *nb) { *nc = *nb = 1; }
static int mem_read(uint64_t addr, void *ptr, uint32_t n) {
    assert(n == 1); reads++; if (addr == fail) { fail = 0; return 0; } *(uint8_t *)ptr = addr + 16; return 1;
}
"""

RUN = r"""
static void bind(prog_t *v, prog_t *f, int vi, int fi, int vo, int fo) {
    vka_shader *sh[5] = { &shader[vi], &shader[fi] };
    vka_layer_pair(v, f, sh);
    assert(sh[0] == (vo ? &replacement[vi] : &shader[vi]));
    assert(sh[1] == (fo ? &replacement[fi] : &shader[fi]));
}
// One whole frame's programs each WANT_EVERY_S, each once, in the order drawn, and of them only the shaders neither library has
static void wants(void) {
    a.serial = 11; b.serial = 12; map.e[2].key = 2;
    vka_layer_want(&a); g_frame++; vka_layer_want(&a);
    assert(!g_lrq.nwant);   // not due
    atomic_store(&g_want_due, 1);
    vka_layer_want(&b); assert(!g_lrq.nwant);   // the rest of this frame is not a whole one
    g_frame++; for (int i = 0; i < 3; i++) { vka_layer_want(&b); vka_layer_want(&a); }
    assert(g_lrq.nwant == 3 && g_lrq.want[0] == 8 && g_lrq.want[1] == 9 && g_lrq.want[2] == 1);
    g_frame++; vka_layer_want(&a); vka_layer_want(&b);
    assert(g_lrq.nwant == 3);
    map.e[2].key = 0; g_lrq.nwant = g_lrq.ntouched = 0; g_lrq.started = 0; probes = keys = 0;
}
int main(void) {
    for (int i = 1; i < 10; i++) shader[i] = (vka_shader){&g_lib, &g_lib.e[i], i, i};
    assert(vka_ly_set(&g_ly, &map));
    g_lrq.started = 1; wants();   // (no writer yet: the keys stay in the ring)
    bind(&a, &b, 1, 2, 0, 0);
    shader[2].lib = &map;
    map.e[2].key = 2; map.e[2].mod = 2;
    off = 1; bind(&a, &b, 1, 2, 0, 0); off = 0;
    assert(!probes && !keys && !g_lrq.started);
    bind(&a, &b, 1, 2, 0, 0);
    vka_lrq_drain(&g_lrq);
    assert(reads == 1 && keys == 2 && !makes);
    int prev = probes;
    for (int i = 0; i < 10000; i++) bind(&a, &b, 1, 2, 0, 0);
    assert(probes == prev && keys == 2);
    map.e[1].key = 1; map.e[1].mod = 10; layer_stale(0);
    bind(&a, &b, 1, 2, 1, 0);
    assert(makes == 1 && reads == 1);
    g_lrq.max_n = 0;
    bind(&c, &b, 3, 2, 0, 0);
    assert(g_req_refused && !vka_keyset_has(&g_req, 3));
    g_lrq.max_n = 256;
    req_retry(1);
    bind(&c, &b, 3, 2, 0, 0);
    vka_lrq_drain(&g_lrq);
    assert(!g_req_refused && vka_keyset_has(&g_req, 3) && reads == 3);
    g_lib.e[5].flags = DMSH_VK_F_MESH_PRIM;
    bind(&d, &d, 4, 5, 0, 0);
    vka_lrq_drain(&g_lrq);
    map.e[5].key = 5; map.e[5].mod = 15; layer_stale(0);
    bind(&d, &d, 4, 5, 0, 1);
    assert(makes == 2);
    layer_request(&e, &map, (const uint64_t[6]){6,7}, 3);
    vka_lrq_drain(&g_lrq);
    assert(reads == 7 && g_pairs.first.n == 4);
    // Promote a recorded pair. Recapture the pixel which the old layer already had, and
    // decline an older vertex replacement until the mapping actually covers this pixel.
    shader[1].varyings = 15; shader[2].varyings = 112;
    locations[1] = 15; layer_stale(0);
    bind(&a, &b, 1, 2, 0, 0); vka_lrq_drain(&g_lrq);
    assert(reads == 8 && g_pairs.first.n == 5);
    locations[1] = 127; map.e[1].mod++; layer_stale(0);
    bind(&a, &b, 1, 2, 1, 0);
    assert(reads == 8 && replacement[1].varyings == 127);
    // A GS supplies the outputs. Its binding cannot mask a later direct repair of the same stages.
    shader[9].varyings = 15; shader[8].varyings = 112;
    vka_shader *gs[5] = { &shader[9], &shader[8], &shader[3] };
    vka_layer_pair(&a, &b, gs);
    assert(reads == 8);
    fail = 8;
    bind(&a, &b, 9, 8, 0, 0); vka_lrq_drain(&g_lrq);
    assert(g_req_failed && reads == 10 && !vka_keyset_has(&g_req, 8) && g_pairs.first.n == 6);
    req_retry(2); req_retry(3);
    bind(&a, &b, 9, 8, 0, 0); vka_lrq_drain(&g_lrq);
    assert(!g_req_failed && reads == 11 && vka_keyset_has(&g_req, 8) && g_pairs.first.n == 6);
    // The same main-library program can also require padding. Fill the original index and
    // reject one push. Retrying must record exactly one promotion in the next page.
    for (unsigned i = 1; g_pairs.first.n < VKA_KEYSET_CAP; i++) vka_pairset_add(&g_pairs, i);
    shader[7].varyings = 1; g_lrq.max_n = 0;
    bind(&e, &e, 6, 7, 0, 0);
    assert(g_req_refused && !vka_pairset_has(&g_pairs, vka_lreq_edge_id(6, 7, 1)));
    g_lrq.max_n = 256; req_retry(4);
    bind(&e, &e, 6, 7, 0, 0); vka_lrq_drain(&g_lrq);
    assert(!g_req_refused && g_pairs.n == 1 && g_pairs.extra[0]->n == 1 && reads == 11);
    map.e[6].key = 6; map.e[6].mod = 16; locations[6] = 1;
    map.e[6].stage = 1; layer_stale(0);
    bind(&e, &e, 6, 7, 0, 0);
    map.e[6].stage = 0; layer_stale(0);
    bind(&e, &e, 6, 7, 1, 0);
    prev = probes;
    for (int i = 0; i < 10000; i++) bind(&e, &e, 6, 7, 1, 0);
    assert(probes == prev && reads == 11);
    // Replaying persisted link rows suppresses ordinary rows as well as repeated repairs.
    vka_lrq replay = {0};
    assert(!vka_lrq_read_pairs(&replay, "layer/req/pairs.tsv"));
    assert(replay.pseen.first.n == 7 && vka_pairset_has(&replay.pseen, vka_lreq_edge_id(9, 8, 1)));
    assert(!vka_pairset_has(&replay.pseen, vka_lreq_pair_id(9, 8)));
    // A sampled keep chose the new layer vertex at program resolution. An older pixel
    // absent from the repair still needs an output that only the prepared vertex has.
    g_lib.e[1].key = 1; g_lib.e[1].stage = map.e[1].stage = DMSH_VK_STAGE_VS;
    shader[1].varyings = 0x20f; shader[2].varyings = 0x208;
    replacement[1].varyings = 0x7f; layer_stale(0);
    for (int i = 0; i < 10001; i++) {
        vka_shader *prior[5] = { &replacement[1], &shader[2] };
        vka_layer_pair(&a, &b, prior);
        assert(prior[0] == &shader[1] && prior[1] == &shader[2]);
        if (!i) prev = probes;
        else assert(probes == prev && reads == 11);
    }
    shader[2].varyings = 0x270; layer_stale(0);
    vka_shader *insufficient[5] = { &replacement[1], &shader[2] };
    vka_layer_pair(&a, &b, insufficient);
    assert(insufficient[0] == &replacement[1]);
    locations[1] = 0x27f; map.e[1].mod++; layer_stale(0);
    vka_layer_pair(&a, &b, insufficient);
    assert(insufficient[0] == &replacement[1] && insufficient[0]->varyings == 0x27f);
    // An ordinary pixel supplied by the layer needs the prepared vertex. Never revert
    // to the mesh-only pixel before checking that combination.
    g_lib.e[5].stage = map.e[5].stage = DMSH_VK_STAGE_FS;
    g_lib.e[4].key = 4; shader[4].varyings = 0x20f;
    map.e[4].key = 4; map.e[4].mod = 44;
    locations[4] = 0x7f; locations[5] = 0x208;
    vka_shader *layer_v = layer_make(&map, 4);
    vka_shader *mesh[5] = { layer_v, &shader[5] };
    layer_stale(0); vka_layer_pair(&d, &d, mesh);
    assert(mesh[0] == &shader[4] && mesh[1] == &replacement[5]);
    // Conversely, a sampled layer can resolve a mesh-only pixel over a regular main one.
    g_lib.e[5].key = 5; g_lib.e[5].flags = 0; shader[5].varyings = 0x70;
    map.e[5].flags = DMSH_VK_F_MESH_PRIM;
    mesh[0] = layer_v; mesh[1] = &replacement[5];
    layer_stale(0); vka_layer_pair(&d, &d, mesh);
    assert(mesh[0] == layer_v && mesh[1] == &shader[5]);
    // A refreshed layer owns distinct shaders for the same key. Other keys and failed
    // entries in its probe chain must never replace the one used previously.
    vka_shader seen = *layer_v, rejected = *layer_v;
    seen.varyings = rejected.varyings = 0x27f; seen.chash = 4; rejected.bad = 1;
    g_lib.e[4].key = 0; shader[5].varyings = 0x208;
    table[4] = (shent){12, &seen, &g_ly_tag, 4};
    table[5] = (shent){4, &rejected, &g_ly_tag, 5};
    table[6] = (shent){4, &seen, &g_ly_tag, 4};
    layer_stale(0); vka_layer_pair(&d, &d, mesh);
    assert(mesh[0] == &seen && mesh[1] == &shader[5]);
    // Alternating between geometry and direct paths must not evict the other binding.
    for (int i = 0; i < 20002; i++) {
        vka_shader *mixed[5] = { layer_v, &shader[5], (i & 1) ? &shader[3] : NULL };
        vka_layer_pair(&d, &d, mixed);
        assert(mixed[0] == ((i & 1) ? layer_v : &seen) && mixed[1] == &shader[5]);
        if (i < 2) prev = probes;
        else assert(probes == prev);
    }
    vka_lrq_drain(&g_lrq);
    vka_ly_put(&g_ly, g_ly.cur);
    return 0;
}
"""

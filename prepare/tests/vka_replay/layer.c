#include "fixture.h"
static dmsh_vk_entry main_entries[16], entries[16];
static vka_shlib map = {.ent=entries};
static vka_shader shader[16], replacement[16];
static int keys, reads, probes, fail;
static uint64_t frame;
uint64_t vka_frame(void) { return frame; }
static const dmsh_vk_entry *find_entry(const vka_shlib *lib, uint64_t key) {
    probes++;
    assert(key < 16);
    return lib->ent[key].key ? &lib->ent[key] : NULL;
}
#define vka_shlib_find find_entry
#define vka_shlib_entry_hash(lib,e) ((uint64_t)(e)->mod)
// All requested modules are already in the device cache.
#define vka_shlib_module(...) (abort(), (const dmsh_vk_module *)0)
void plat_sha256(const void *p, size_t n, uint8_t out[32]) { abort(); }
#include "vka_shader.c"

static prog_t a = {.nstage=2, .sd={{9},{1}}}, b = {.nstage=2, .sd={{2},{8}}},
              c = {.nstage=1, .sd={{3}}}, d = {.nstage=2, .sd={{4},{5}}}, e = {.nstage=2, .sd={{6},{7}}};
int prog_key(const prog_t *p, unsigned i, uint8_t md[8]) {
    keys++;
    memset(md, 0, 8);
    md[7] = p->sd[i].data;
    return 1;
}
const uint8_t *nvn_prog_ctl(const prog_t *p, unsigned i, uint32_t *size) {
    static uint8_t control[16][0x800];
    uint8_t *ctl = control[p->sd[i].data];
    ctl[0] = p->sd[i].data;
    ctl[0x704] = 0x34;
    *size = 1;
    return ctl;
}
void nvn_ctl_lens(const void *c, uint32_t *nc, uint32_t *nb) { *nc = *nb = 1; }
int vka_addr(uint64_t a, uint64_t n, VkBuffer *b, VkDeviceSize *o, VkDeviceAddress *d) { return 0; }
int plat_mem_read(uint64_t addr, void *ptr, size_t n) {
    if (n == 4) {
        *(uint32_t *)ptr = addr < 0x30 ? 0x12345678u : (addr == 0x36 ? 1 : 5) << 10;
        return 0;
    }
    assert(n == 1);
    reads++;
    if (addr == fail) { fail = 0; return 1; }
    *(uint8_t *)ptr = addr + 16;
    return 0;
}
// Seed the shader cache as if the device had compiled this revision.
static void supply(unsigned key, unsigned varyings) {
    vka_shader *s = &replacement[key];
    *s = (vka_shader){.lib=&map, .e=&entries[key], .key=key, .chash=entries[key].mod, .varyings=varyings};
    sh_put(key, &g_ly_tag, s->chash, s);
}
static void pair(prog_t *v, prog_t *f, int vi, int fi, int vo, int fo) {
    vka_shader *sh[5] = { &shader[vi], &shader[fi] };
    vka_layer_pair(v, f, sh);
    assert(sh[0] == (vo ? &replacement[vi] : &shader[vi]));
    assert(sh[1] == (fo ? &replacement[fi] : &shader[fi]));
}
// One whole frame's programs each WANT_EVERY_S, each once, in the order drawn, and of them only the shaders neither library has
static void wants(void) {
    a.serial = 11; b.serial = 12; entries[2].key = 2;
    vka_layer_want(&a); frame++; vka_layer_want(&a);
    assert(!g_lrq.nwant);   // not due
    atomic_store(&g_want_due, 1);
    vka_layer_want(&b); assert(!g_lrq.nwant);   // the rest of this frame is not a whole one
    frame++; for (int i = 0; i < 3; i++) { vka_layer_want(&b); vka_layer_want(&a); }
    assert(g_lrq.nwant == 3 && g_lrq.want[0] == 8 && g_lrq.want[1] == 9 && g_lrq.want[2] == 1);
    frame++; vka_layer_want(&a); vka_layer_want(&b);
    assert(g_lrq.nwant == 3);
    entries[2].key = 0; g_lrq.nwant = g_lrq.ntouched = 0; g_lrq.started = 0; probes = keys = 0;
}
int main(int argc, char **argv) {
    static dmsh_vk_bind dummy;
    g_lib.ent = main_entries;
    g_lib.bind = &dummy;
    for (int i = 1; i < 10; i++) {
        shader[i] = (vka_shader){.lib=&g_lib, .e=&main_entries[i], .key=i, .chash=i};
        sh_put(i, &g_lib, 0, &shader[i]);
    }
    if (argc > 1) {
        shader[2].lib = &map;
        pair(&a, &b, 1, 2, 0, 0);
        assert(!probes && !keys && !g_lrq.started);
        return 0;
    }
    setenv("DM_VK_LAYER_DIR", "layer", 1);
    g_ly.drop = NULL;   // This mapping is static.
    assert(vka_ly_set(&g_ly, &map));
    g_lrq.started = 1; wants();   // (no writer yet: the keys stay in the ring)
    pair(&a, &b, 1, 2, 0, 0);
    shader[2].lib = &map;
    entries[2].key = 2; entries[2].mod = 2;
    assert(!probes && !keys && !g_lrq.started);
    pair(&a, &b, 1, 2, 0, 0);
    vka_lrq_drain(&g_lrq);
    assert(reads == 1 && keys == 2);
    int prev = probes;
    for (int i = 0; i < 10000; i++) pair(&a, &b, 1, 2, 0, 0);
    assert(probes == prev && keys == 2);
    entries[1].key = 1; entries[1].mod = 10; supply(1, 0); layer_stale(0);
    pair(&a, &b, 1, 2, 1, 0);
    assert(reads == 1);
    g_lrq.max_n = 0;
    pair(&c, &b, 3, 2, 0, 0);
    assert(g_req_refused && !vka_keyset_has(&g_req, 3));
    g_lrq.max_n = 256;
    req_retry(1);
    pair(&c, &b, 3, 2, 0, 0);
    vka_lrq_drain(&g_lrq);
    assert(!g_req_refused && vka_keyset_has(&g_req, 3) && reads == 3);
    main_entries[5].flags = DMSH_VK_F_MESH_PRIM;
    pair(&d, &d, 4, 5, 0, 0);
    vka_lrq_drain(&g_lrq);
    entries[5].key = 5; entries[5].mod = 15; supply(5, 0); layer_stale(0);
    pair(&d, &d, 4, 5, 0, 1);
    layer_request(&e, &map, (const uint64_t[6]){6,7}, 3);
    vka_lrq_drain(&g_lrq);
    assert(reads == 7 && g_pairs.first.n == 4);
    // Promote a recorded pair. Recapture the pixel which the old layer already had, and
    // decline an older vertex replacement until the mapping actually covers this pixel.
    shader[1].varyings = 15; shader[2].varyings = 112;
    supply(1, 15); layer_stale(0);
    pair(&a, &b, 1, 2, 0, 0); vka_lrq_drain(&g_lrq);
    assert(reads == 8 && g_pairs.first.n == 5);
    entries[1].mod++; supply(1, 127); layer_stale(0);
    pair(&a, &b, 1, 2, 1, 0);
    assert(reads == 8 && replacement[1].varyings == 127);
    // A GS supplies the outputs. Its binding cannot mask a later direct repair of the same stages.
    shader[9].varyings = 15; shader[8].varyings = 112;
    vka_shader *gs[5] = { &shader[9], &shader[8], &shader[3] };
    vka_layer_pair(&a, &b, gs);
    assert(reads == 8);
    fail = 8;
    pair(&a, &b, 9, 8, 0, 0); vka_lrq_drain(&g_lrq);
    assert(g_req_failed && reads == 10 && !vka_keyset_has(&g_req, 8) && g_pairs.first.n == 6);
    req_retry(2); req_retry(3);
    pair(&a, &b, 9, 8, 0, 0); vka_lrq_drain(&g_lrq);
    assert(!g_req_failed && reads == 11 && vka_keyset_has(&g_req, 8) && g_pairs.first.n == 6);
    // The same main-library program can also require padding. Fill the original index and
    // reject one push. Retrying must record exactly one promotion in the next page.
    for (unsigned i = 1; g_pairs.first.n < VKA_KEYSET_CAP; i++) vka_pairset_add(&g_pairs, i);
    shader[7].varyings = 1; g_lrq.max_n = 0;
    pair(&e, &e, 6, 7, 0, 0);
    assert(g_req_refused && !vka_pairset_has(&g_pairs, vka_lreq_edge_id(6, 7, 1)));
    g_lrq.max_n = 256; req_retry(4);
    pair(&e, &e, 6, 7, 0, 0); vka_lrq_drain(&g_lrq);
    assert(!g_req_refused && g_pairs.n == 1 && g_pairs.extra[0]->n == 1 && reads == 11);
    entries[6].key = 6; entries[6].mod = 16; supply(6, 1);
    entries[6].stage = 1; layer_stale(0);
    pair(&e, &e, 6, 7, 0, 0);
    entries[6].stage = 0; layer_stale(0);
    pair(&e, &e, 6, 7, 1, 0);
    prev = probes;
    for (int i = 0; i < 10000; i++) pair(&e, &e, 6, 7, 1, 0);
    assert(probes == prev && reads == 11);
    // Replaying persisted link rows suppresses ordinary rows as well as repeated repairs.
    vka_lrq replay = {0};
    assert(!vka_lrq_read_pairs(&replay, "layer/req/pairs.tsv"));
    assert(replay.pseen.first.n == 7 && vka_pairset_has(&replay.pseen, vka_lreq_edge_id(9, 8, 1)));
    assert(!vka_pairset_has(&replay.pseen, vka_lreq_pair_id(9, 8)));
    // A sampled keep chose the new layer vertex at program resolution. An older pixel
    // absent from the repair still needs an output that only the prepared vertex has.
    main_entries[1].key = 1; main_entries[1].stage = entries[1].stage = DMSH_VK_STAGE_VS;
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
    entries[1].mod++; supply(1, 0x27f); layer_stale(0);
    vka_layer_pair(&a, &b, insufficient);
    assert(insufficient[0] == &replacement[1] && insufficient[0]->varyings == 0x27f);
    // An ordinary pixel supplied by the layer needs the prepared vertex. Never revert
    // to the mesh-only pixel before checking that combination.
    main_entries[5].stage = entries[5].stage = DMSH_VK_STAGE_FS;
    main_entries[4].key = 4; shader[4].varyings = 0x20f;
    entries[4].key = 4; entries[4].mod = 44;
    supply(4, 0x7f); supply(5, 0x208);
    vka_shader *layer_v = layer_make(&map, 4);
    vka_shader *mesh[5] = { layer_v, &shader[5] };
    layer_stale(0); vka_layer_pair(&d, &d, mesh);
    assert(mesh[0] == &shader[4] && mesh[1] == &replacement[5]);
    // Conversely, a sampled layer can resolve a mesh-only pixel over a regular main one.
    main_entries[5].key = 5; main_entries[5].flags = 0; shader[5].varyings = 0x70;
    entries[5].flags = DMSH_VK_F_MESH_PRIM;
    mesh[0] = layer_v; mesh[1] = &replacement[5];
    layer_stale(0); vka_layer_pair(&d, &d, mesh);
    assert(mesh[0] == layer_v && mesh[1] == &shader[5]);
    // A refreshed layer owns distinct shaders for the same key. Other keys and failed
    // entries in its probe chain must never replace the one used previously.
    vka_shader seen = *layer_v, rejected = *layer_v;
    seen.varyings = rejected.varyings = 0x27f; seen.chash = 4; rejected.bad = 1;
    main_entries[4].key = 0; shader[5].varyings = 0x208;
    size_t slot = hslot(4, g_shcap);
    while (g_sh[slot].sh) slot = (slot + 1) % g_shcap;
    g_sh[slot] = (shent){12, &seen, &g_ly_tag, 4};
    g_sh[(slot+1) % g_shcap] = (shent){4, &rejected, &g_ly_tag, 5};
    g_sh[(slot+2) % g_shcap] = (shent){4, &seen, &g_ly_tag, 4};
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
uint32_t vka_mem_type(uint32_t bits, VkMemoryPropertyFlags want, VkMemoryPropertyFlags avoid) { abort(); }

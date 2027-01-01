#include "fixture.h"
#include "vka_cachefile.h"
#include "vka_memu.h"
_Atomic int vka_cache_full;
int vka_importing;
static int test_replace(const char *, const char *, size_t);
#define vka_cache_replace test_replace
#define vka_shlib_find(L,k) (&entries[k])
#define vka_shlib_entry_hash(...) 1
#define vka_shlib_close(...) abort()
#define vka_pso_crash_skip(...) 0
#define vka_memu_vs_words(...) (abort(), NULL)
#define vka_mem_type(...) 0
enum { NORMAL, DENSE, LIMITED, SLOW, REJECTED };
static int scenario;
static dmsh_vk_header header = {.entry_count = 108};
static dmsh_vk_entry entries[108];
// Shader 30 writes an image, 31 only samples a texture, 32 samples one it treats as a float: with V.tex_raw only the first can need a second version
static const dmsh_vk_bind binds[2] = {{.desc = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, .set = DMSH_VK_SET_DRAW, .flags = DMSH_VK_BF_RW}, {.desc = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .set = DMSH_VK_SET_DRAW}};
static int second[110];
// The mesh shader's two forms are 107 and 108, the task shader's one 109
static const uint64_t MESH = 0x1000;
static vka_shader shaders[107];
static pthread_t caller;
static int samples, stop, fail, saved, write_error;
static _Atomic int active, seen[110], started, big, beside;
uint64_t vka_fp_host(const char *who) { return 0; }
int vka_init(void) { return 1; }
void vka_compute_report_log(void) {}
uint64_t vka_compute_cache_id(int *ok) { *ok = 1; return 42; }
int vka_pso_prep_slots(int n) { return n; }
static int limit(void *unused) {
    assert(pthread_equal(caller, pthread_self()) && active == 0);
    samples++;
    if (stop && samples == 2) return 0;
    if (samples == 4) return 1;
    return scenario == LIMITED && samples > 4 ? 4 : 7;
}
int vka_pso_prep_heavy(uint64_t k) { return k == 20 ? 2 : (scenario == SLOW && k == 35); }   // (2: alone)
static int reads, unreadable;
uint32_t vka_vs_base, vka_large_last; uint32_t vka_shader_bind_base(const vka_shader *s) { return 0; }
uint32_t vka_shlib_vs_base(const vka_shlib *lib, const dmsh_vk_entry *e) { return 0; }
#define now_ns() 0
#define dm_module_dir() "."
#define vka_shlib_open(...) (abort(), 0)
#define vka_shlib_empty(...) (abort(), 0)
#define vka_shlib_find_same(...) abort()
#define vka_shlib_open_file(...) (abort(), 0)
#define vka_shlib_older_layer(...) (abort(), 0)
#define vka_shlib_str(...) abort()
#define vka_pso_save(...) abort()
int vka_wide_locked;
unsigned vka_tex_pfb_flags(void) { return 0; }
#include "vka_shader.c"

const dmsh_vk_module *vka_shlib_module(const vka_shlib *lib, const dmsh_vk_entry *e, int variant) {
    static dmsh_vk_module m;
    assert(lib == &g_lib && variant == DMSH_VK_MOD_BASE);
    m.size = e->key % (scenario == DENSE ? 9 : 15) == 3 ? 2 << 20 : 4096;
    m.off = e->key;
    return &m;
}
uint32_t *vka_shlib_spirv(const vka_shlib *lib, const dmsh_vk_entry *e, const dmsh_vk_module *m, size_t *nb, char *err, size_t n) {
    reads++;
    if (unreadable == m->off) return NULL;
    uint32_t *words = calloc(11, 4);
    words[5] = 6 << 16 | (m->off == 31 ? 339 : m->off == 35 ? 4432 : m->off == 49 ? 349 : 345);   // ballot, KHR read, sum, shuffle
    *nb = 44;
    return words;
}
int vka_pso_prep_skip(uint64_t k) { return k == 22; }
static int group;
void vka_pso_prep_begin(const uint64_t *keys, int n) {
    group = n;
    if (n && keys[0] == 21) {   // after the isolated job, key 22 skipped
        int end = scenario == LIMITED ? 52 : scenario == SLOW ? 76 : scenario == DENSE ? 84 : 100;
        assert(n == end - 21 && keys[n - 1] == (uint64_t)end);
    }
}
void vka_pso_prep_end(const uint64_t *keys, int n) {
    assert(active == 0);
    for (int i = 0; i < n; i++) {
        uint64_t k = keys[i];
        if (k == (MESH ^ vka_memu_tag(0))) k = 107;
        if (k == (MESH ^ vka_memu_tag(1))) k = 108;
        assert(k > 109 ? second[k ^ INT_KEY_XOR] : seen[k]);
    }
}
int vka_layout_of(vka_shader *const sh[VKA_NSTAGE], int cs, vka_layout *out) {
    assert(!active);
    if (scenario == REJECTED && sh[5]->key == 102) { out->refused = 1; return 0; }
    out->layout = (VkPipelineLayout)sh[5]->key;
    return 1;
}
static void destroy(VkDevice dev, VkPipeline p, const VkAllocationCallbacks *a) { assert(p); }
static VkResult compile(VkDevice dev, VkPipelineCache cache, uint32_t n, const VkComputePipelineCreateInfo *ci,
                        const VkAllocationCallbacks *a, VkPipeline *out) {
    uintptr_t mod = (uintptr_t)ci->stage.module;
    vka_shader *s = (vka_shader *)(mod & ~1ull);
    int umask = mod & 1;
    if (ci->flags & VK_PIPELINE_CREATE_DISABLE_OPTIMIZATION_BIT) return VK_ERROR_UNKNOWN;
    int k = s->key;
    if (umask) { assert(umask == 1 && seen[106] && !second[k]++); *out = (VkPipeline)1; return VK_SUCCESS; }
    if (k == 106) while (!seen[107]) {}   // the last group holds both kinds, in no order: here the mesh form always starts first
    assert(k == (uintptr_t)ci->layout && k != 22 && !atomic_exchange(&seen[k], 1));
    atomic_fetch_add(&active, 1);
    int large = k % (scenario == DENSE ? 9 : 15) == 3;
    if (large) {
        assert(atomic_fetch_add(&big, 1) == 0);   // one at a time ...
        for (int i = 0; i < 100 && group > 8; i++) { if (active > 1) beside = 1; usleep(100); }   // ... and small ones beside it
    }
    if (k <= 7) {
        atomic_fetch_add(&started, 1);
        while (started < 7) {}
    }
    if (k == 12 || k == 13 || k == 20) assert(active == 1 && group == 1);
    if (large) atomic_fetch_sub(&big, 1);
    atomic_fetch_sub(&active, 1);
    if (fail == k) return k == 105 ? VK_ERROR_DEVICE_LOST : VK_ERROR_OUT_OF_HOST_MEMORY;
    if (scenario == REJECTED && k == 39) return VK_ERROR_FEATURE_NOT_PRESENT;
    if (scenario == REJECTED && k == 40) return VK_ERROR_UNKNOWN;
    *out = (VkPipeline)1;
    return VK_SUCCESS;
}
int vka_prepare_mesh_pipeline(uint64_t key, int form) {
    int k = key == MESH ? 107 + form : 109;
    atomic_fetch_add(&active, 1);
    assert(k >= 107 && k <= 109 && !atomic_exchange(&seen[k], 1));
    atomic_fetch_sub(&active, 1);
    return k != 108;   // one that has no such form
}
int vka_pso_checkpoint(void) {
    assert(!active);
    saved = 0;
    for (int k = 1; k <= 109 && (seen[k] || k == 22 || (scenario == REJECTED && (k == 15 || k == 102))); k++) saved++;
    if (saved == 109 && second[30] && second[31]) saved = 112;
    if (write_error == ENOSPC) { errno = ENOSPC; vka_cache_io(-1); return 1; }   // delayed error closing a published snapshot
    return !write_error;
}
void vka_pso_logged_open(void) {}   // t_vk_nvn.c tests the real one
static int test_replace(const char *path, const char *data, size_t n) {
    unsigned done;
    if (strstr(path, ".lanes")) assert(n == 2 && !memcmp(data, "2\n", n));
    else if (!strstr(path, ".typed") && !strstr(path, ".left")) assert(sscanf(data, "1 %*x %u", &done) == 1 && done <= saved);
    FILE *f = fopen(path, "w");
    assert(f && fwrite(data, 1, n, f) == n);
    return fclose(f) == 0;
}
// What the pass wrote down as left out for good, each with its reason; the other skipped ones were not needed
static void left_out(const char *record, const char *expected) {
    vka_leftout l; vklo_open(&l, record, 0); assert(l.known && !strcmp(l.text ? l.text : "", expected)); vklo_close(&l);
}
int main(int argc, char **argv) {
    vk.vkCreateComputePipelines = compile;
    vk.vkDestroyPipeline = destroy;
    g_lib = (vka_shlib){.h=&header, .ent=entries, .bind=binds};
    g_lib_state = 1; g_shuffle_lds = 0;
    setenv("DM_VK_ONE_LANE", "22", 1);   // key 34
    caller = pthread_self();
    setenv("DM_VK_IMPORT_PROGRESS", argv[1], 1);
    for (int k = 1; k <= 106; k++) {
        shaders[k] = (vka_shader){.key=k, .lib=&g_lib, .e=&entries[k], .int_known=1, .int_all=k != 32, .b=binds};
        sh_put(k, &g_lib, 0, &shaders[k]);
        entries[k].key = k;
        entries[k].stage = DMSH_VK_STAGE_CS;
        entries[k].local[0] = 64; entries[k].local[1] = entries[k].local[2] = 1;
    }
    entries[12].flags = DMSH_VK_F_HMMA;
    entries[0] = (dmsh_vk_entry){.key = MESH, .stage = DMSH_VK_STAGE_MS, .flags = DMSH_VK_F_GL_DEPTH};
    entries[107] = (dmsh_vk_entry){.key = 109 ^ vka_memu_tag(0), .stage = DMSH_VK_STAGE_TS, .flags = DMSH_VK_F_GL_DEPTH};
    unsigned compute;
    assert(pass_items(NULL, &compute, vka_pass_typed(TYPED_ASK)) == 106 && compute == 106);   // mesh shaders of the driver: no compute forms
    V.memu = V.clip_ctl = 1; assert(pass_items(NULL, &compute, vka_pass_typed(TYPED_ASK)) == 108 && compute == 106);   // GL's depth range by the viewport
    V.clip_ctl = 0; assert(pass_items(NULL, &compute, vka_pass_typed(TYPED_ASK)) == 109 && compute == 106);
    unsigned skipped = 0; vka_compute_update old;
    stop = 1;
    assert(nxhost_vk_prepare_compute(limit, NULL) == 1 && saved == 11);   // up to the matrix kernel, 12
    stop = 0;
    scenario = atoi(argv[4]);
    fail = atoi(argv[2]);
    write_error = atoi(argv[3]);
    if (scenario == REJECTED) { shaders[15].bad = 1; entries[15].flags |= DMSH_VK_F_INTERLOCK; }
    if (fail == 101) shaders[101].bad = 1;
    int rc = nxhost_vk_prepare_compute(limit, NULL);
    unsigned cursor = compute_cursor_read(argv[1], 42, 109, 106, &skipped, &old);
    if (write_error) assert(rc == (write_error == ENOSPC ? -ENOSPC : -3) && cursor == 11 && saved == 100);
    else if (fail) assert(rc == -2 && cursor == 100);
    else if (scenario == REJECTED) {
        assert(rc == 0 && cursor == 109 && skipped == 6 && seen[39] && seen[40] && seen[41] && !seen[15] && seen[16]);
        left_out(argv[1], "000000000000000f -1 r\n0000000000000016 -1 c\n0000000000000027 -1 d\n0000000000000028 -1 d\n0000000000000066 -1 r\n");   // and 1 of the 6 not needed: a mesh shader without that form
        assert(!seen[102] && seen[103]);
        int before = samples;
        assert(nxhost_vk_prepare_compute(limit, NULL) == 0 && samples == before);
    }
    else {
        assert(rc == 0 && cursor == 109 && skipped == 2 && beside);
        left_out(argv[1], "0000000000000016 -1 c\n");
        compute_cursor_save(argv[1], 42, 106, 106, 1, (vka_compute_update){0});   // a record of before the mesh shaders' forms counted: only they are left
        assert(compute_cursor_read(argv[1], 42, 109, 106, &skipped, &old) == 106 && skipped == 1);
        for (int k = 107; k <= 109; k++) seen[k] = 0;
        assert(nxhost_vk_prepare_compute(limit, NULL) == 0 && seen[107] && seen[108] && seen[109]);
        // As in t_vk_nvn.c meshagain, old single-line records still cover the ordinary compute shaders.
        g_sg_one[DMSH_VK_STAGE_CS] = g_cs_lanes = 1;
        assert(!mesh_lanes_old(argv[1], 1) && !mesh_lanes_old(argv[1], 0));
        int rounds = samples;
        assert(nxhost_vk_prepare_compute(limit, NULL) == 0 && samples == rounds);
        char rule[1100]; snprintf(rule, sizeof rule, "%s.lanes", argv[1]);
        FILE *f = fopen(rule, "w"); assert(f && fprintf(f, "1\n") == 2 && !fclose(f));
        g_cs_lanes = 0; assert(compute_cursor_save(argv[1], 42, 109, 109, 1, (vka_compute_update){0}));
        g_cs_lanes = 1;
        for (int k = 107; k <= 109; k++) seen[k] = 0;
        assert(nxhost_vk_prepare_compute(limit, NULL) == 0 && seen[107] && seen[108] && seen[109] && !mesh_lanes_old(argv[1], 0));
        rounds = samples;
        assert(nxhost_vk_prepare_compute(limit, NULL) == 0 && samples == rounds);
        g_sg_one[DMSH_VK_STAGE_CS] = g_cs_lanes = 0;
        for (int k = 30; k <= 32; k++) { entries[k].bind = k > 30; entries[k].bind_count = 1; }   // the second versions, on a record of before them: the compute shaders stay
        assert(pass_items(NULL, &compute, vka_pass_typed(TYPED_ASK)) == 112 && compute == 106 && compute_cursor_read(argv[1], 42, 112, 106, &skipped, &old) == 106 && skipped <= 2);
        char typed[1100]; snprintf(typed, sizeof typed, "%s.typed", argv[1]); assert(!unlink(typed));   // (the first pass, of a new game, wrote it.) A game prepared before them: nothing until it is played
        assert(pass_items(NULL, &compute, vka_pass_typed(TYPED_ASK)) == 109 && !vka_pass_typed(TYPED_PASS) && nxhost_vk_prepare_compute(limit, NULL) == 0 && !second[30] && access(typed, F_OK));
        for (int k = 107; k <= 109; k++) seen[k] = 0;
        assert(!vka_pass_typed(TYPED_PLAY) && vka_pass_typed(TYPED_PLAY) && pass_items(NULL, &compute, vka_pass_typed(TYPED_ASK)) == 112);
        assert(nxhost_vk_prepare_compute(limit, NULL) == 0 && second[30] == 1 && second[31] == 1 && !second[32]);
        assert(compute_cursor_read(argv[1], 42, 112, 106, &skipped, &old) == 112);
        V.tex_raw = 1; assert(pass_items(NULL, &compute, vka_pass_typed(TYPED_ASK)) == 110);
        assert(compute_cursor_read(argv[1], 42, 110, 106, &skipped, &old) == 106);
        V.tex_raw = 0;
        g_cs_lanes = 1;
        int before = samples;
        assert(nxhost_vk_prepare_compute(limit, NULL) == 0 && samples == before && !reads);   // no subgroup programs
        entries[30].flags |= DMSH_VK_F_SUBGROUP;
        entries[31].flags |= DMSH_VK_F_SUBGROUP;   // only votes
        entries[32].flags |= DMSH_VK_F_SUBGROUP;   // the second version was already counted as skipped
        entries[33].flags |= DMSH_VK_F_SUBGROUP; entries[33].local[0] = 48;
        entries[34].flags |= DMSH_VK_F_SUBGROUP;   // forced one lane
        entries[35].flags |= DMSH_VK_F_SUBGROUP;   // only KHR reads, which the rewrite cannot handle
        entries[49].flags |= DMSH_VK_F_SUBGROUP;
        g_cs_lanes = 0;
        assert(compute_cursor_save(argv[1], 42, 112, 112, 3, (vka_compute_update){0}));   // old complete pass, including the three second versions
        g_cs_lanes = 1;
        unreadable = 49;
        assert(nxhost_vk_prepare_compute(limit, NULL) == -3 && samples == before);
        unreadable = 0;
        seen[30] = seen[32] = seen[49] = second[30] = 0;
        fail = 49;
        assert(nxhost_vk_prepare_compute(limit, NULL) == -2 && seen[30] && seen[32] && seen[49] && second[30]);
        seen[30] = seen[32] = seen[49] = second[30] = fail = 0;
        assert(nxhost_vk_prepare_compute(limit, NULL) == 0 && seen[30] && seen[32] && seen[49] && second[30] && !second[32]);
        assert(compute_cursor_read(argv[1], 42, 112, 106, &skipped, &old) == 112 && skipped == 3);
        left_out(argv[1], "0000000000000016 -1 c\n");   // (each once, however often a pass came by)
        before = samples; reads = 0;
        assert(nxhost_vk_prepare_compute(limit, NULL) == 0 && samples == before && !reads);
    }
}

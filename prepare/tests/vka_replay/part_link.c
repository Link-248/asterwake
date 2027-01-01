// Let a competing cache probe publish at the exact point the link waits for it.
#include "fixture.h"
#include "vka_pso_parts.h"

static int finish_probe(pthread_cond_t *cv, pthread_mutex_t *mutex);
#define pthread_cond_wait finish_probe
#define gettid() 1
#define vka_compiler_thread(...) 1
#define vka_shader_module_id(m) ((uintptr_t)(m))
#define crash_skip(...) 0
#define build_begin(...) 0
#define build_end(...) ((void)0)
#define spec_begin(...) ((void)0)
#define spec_end(...) ((void)0)
#define part_chain(...) ((void)0)
#define vka_classic_rp() 0
#define vka_bindless_layout(...) VK_NULL_HANDLE
#define vka_pfb_layout(...) VK_NULL_HANDLE
#include "vka_psolib.c"
#undef pthread_cond_wait
#define la_start() ((void)0)
#define pthread_once(...) ((void)0)
#define vka_shader_same(...) ((void)0)
#define vka_memu_fragment_slot(...) 0
#define pread(fd,b,n,off) (memset(b, 1, n), (ssize_t)(n))
#define uncompress(b,n,z,len) (memset(b, 0, *(n)), Z_OK)
#include "vka_psoparts.c"

pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
_Thread_local const void *t_known;
VkPipelineCache g_pc;
uint64_t g_nlinked_pub;
uint64_t now_ns(void) { return 1000000000; }
uint64_t crash_id(uint64_t h, const vka_shader *s) { return h; }
void km_put(kmap *m, const void *key, uint64_t h, void *val) {
    assert(!m->cap);
    m->cap = 2; m->e = calloc(m->cap, sizeof(ment));
    m->e[h & 1] = (ment){h, memcpy(malloc(m->klen), key, m->klen), val};
}
static void **busy;
static int waits, staged, tried, compiled, hit, mismatch, unstored;
static int finish_probe(pthread_cond_t *cv, pthread_mutex_t *mutex) {
    assert(cv == &g_lib_cv && mutex == &g_mu && *busy == LIB_BUSY && !waits);
    assert(staged == !unstored);   // only a stored shader needs the wait to move ahead of cache destruction
    waits++;
    *busy = hit ? (void *)7 : NULL;
    return 0;
}
static VkResult load(VkDevice dev, const VkPipelineCacheCreateInfo *ci, const VkAllocationCallbacks *a, VkPipelineCache *c) {
    assert(!staged); staged++;
    *c = (VkPipelineCache)3;
    return VK_SUCCESS;
}
static void drop(VkDevice dev, VkPipelineCache cache, const VkAllocationCallbacks *a) {
    assert(cache == (VkPipelineCache)3 && staged == 1); staged--;
}
VkResult pc_graphics(VkPipelineCache cache, const VkGraphicsPipelineCreateInfo *ci, VkPipeline *p) {
    if (ci->stageCount) {
        if (ci->flags & VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT) {
            assert(cache == (VkPipelineCache)3 && staged);
            tried++;
            if (mismatch) return VK_PIPELINE_COMPILE_REQUIRED;
        } else compiled++;
    }
    *p = (VkPipeline)5;
    return VK_SUCCESS;
}
int main(int argc, char **argv) {
    int fs = strcmp(argv[1], "vertex") != 0;
    hit = !strcmp(argv[1], "hit");
    mismatch = !strcmp(argv[1], "mismatch");
    unstored = !strcmp(argv[1], "unstored");
    set_number("DM_VK_PARTS", 1);
    vk.vkCreatePipelineCache = load; vk.vkDestroyPipelineCache = drop;
    dmsh_vk_entry e = {0};
    vka_shader vs = {.e=&e,.key=3,.chash=4}, ps = {.e=&e,.key=5,.chash=6};
    pstate p = {.sh={&vs,&ps}, .ns=2, .ss={{.stage=VK_SHADER_STAGE_VERTEX_BIT},{.stage=VK_SHADER_STAGE_FRAGMENT_BIT}}};
    vka_gkey k = {.samples=1};
    gpl_parts g;
    gpl_keys(&p, &k, &g);
    for (int i = 0; i < 2; i++) {
        kmap *m = &g_lib[i ? L_FS : L_PRE];
        const void *key = i ? (void *)&g.key.fs : (void *)&g.key.pre;
        uint64_t h = fnv(key, m->klen, 1469598103934665603ull);
        if (!i && unstored) continue;   // the vertex part is in the store, the busy pixel part is not
        km_put(m, key, h, i == fs ? LIB_BUSY : (void *)6);
        if (i == fs) busy = km_slot(m, key, h);
    }
    unsigned char b = 1;
    ptrec rec = {.id=pt_name(&p, &k, &g, fs && !unstored), .len=1, .raw=1, .sum=vka_pw_fnv(&b,1,VKA_PW_FNV0)};
    uint32_t index[4] = {0};
    g_pt = &rec; g_pt_n = 1; g_pt_slot = index; g_pt_cap = 4; *pt_find(rec.id) = 1;
    assert(!parts_load(&p, &k, &g, 1));   // a quick try on the frame never waits
    assert(!waits && !tried && !compiled && !staged);
    assert(gpl_link(&p, &k, NULL));
    assert(waits == 1 && !staged && !t_part_wait);
    assert(tried == !hit && compiled == (mismatch || unstored));
    assert(g_pt_absent == (mismatch || unstored) && gpl_ready(&g));
    return 0;
}

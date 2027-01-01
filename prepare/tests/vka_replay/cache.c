_Atomic int vka_hang_declared;
#include <unistd.h>
#include <stdarg.h>
#include <errno.h>
#include <signal.h>
#include <sys/resource.h>
static int fail_sync, lose_during_sync;
#define lost vka_hang_declared
static int snapshot_sync(int fd) {
    if (fail_sync) { errno = EIO; return -1; }
    if (lose_during_sync) lost = 1;
    return fsync(fd);
}
#define fsync snapshot_sync
#include "vulkan/vka_cachefile.h"
_Atomic int vka_cache_full;
#undef fsync
#include "pipeline.h"
#include "vka_pso_parts.h"
#undef VRED
#undef VLOG
#undef VLOGQ
static int schedule, snapshots, creates, reject;
_Atomic int g_prep;
enum scenario { HEALTHY, LOST_BEFORE, LOST_AFTER_SIZE, LOST_AFTER_COPY, DRIVER_LOST_SIZE,
                DRIVER_LOST_COPY, INCOMPLETE_ONCE, INCOMPLETE_ALWAYS, LOST_AFTER_INCOMPLETE,
                SAME_BYTES, EMPTY_SUCCESS, BAD_HEADER, BUSY_STAGE, STALE_STAGE, OVERSIZE_SUCCESS, RESERVE_FAIL, SYNC_FAIL, LOST_BEFORE_RENAME, NOT_GROWN };
static int fileback;
static size_t query_size(void) { return fileback ? VKA_CACHE_FILE_THRESHOLD : 36; }
static unsigned char good[36] = {32, 0, 0, 0, 1, [32] = 0x42};
static enum scenario mode;
static int reports, queries, copies, recipe_calls;
static uint64_t clock_ns;
static void note(const char *format, ...) { (void)format; }
#define VLOG note
#define VLOGQ(g, ...) note(__VA_ARGS__)
static char error[320];
static int errors;
static void failed(const char *format, ...) {
    va_list ap;
    va_start(ap, format);
    vsnprintf(error, sizeof error, format, ap);
    va_end(ap);
    errors++;
}
#define VRED failed

uint64_t now_ns(void) { return clock_ns; }
void plat_sem_signal(plat_sem_t *s) { abort(); }
int vka_tbuf_direct_on(void) { return 0; }
int vka_fp_guest(void) { return 0; }
void vka_device_lost(const char *why) {
    assert(!strcmp(why, "pipeline cache read"));
    reports++; lost = 1;
}
int pw_save(void) {
    if (schedule) { snapshots++; return 0; }
    recipe_calls++;
    int fails = fail_sync, loses = lose_during_sync; fail_sync = lose_during_sync = 0;   // (the fault under test is the driver cache's)
    assert(vka_cache_replace("cache.keys", "CPU", 3) == 1);
    fail_sync = fails; lose_during_sync = loses;
    return 1;
}
vka_pck_ent *vka_shader_made(size_t *count) { *count = 0; return NULL; }
static char *stamp(int lib, int dead, vka_pck_ent *prior, size_t nprior,
                            vka_pck_ent *run, size_t nrun, size_t *len) {
    (void)lib; (void)dead; (void)prior; (void)nprior; (void)run; (void)nrun;
    assert(!lost); *len = 3;
    char *out = malloc(3); assert(out); memcpy(out, "NEW", 3); return out;
}

#define vka_pck_format stamp
#define vka_shader_content(key) (key)
#define vka_shader_lib_id() 1
#define vka_driver_tag() "test"
#define pw_load() ((void)0)
#define pw_start(...) ((void)0)
#define vka_save_start(...) 0
#define unf_load() ((void)0)
#define vka_compute_report_log() ((void)0)
#define gettid() 1
#ifdef __APPLE__
#define pthread_rwlockattr_setkind_np(a,k) ((void)0)
#endif
#include "vka_psocache.c"
#include "vka_psocs.c"
#undef vka_compute_report_log
#define vka_tf_shader(...) 0
#define vka_shader_tex_range(...) 0
int vka_free_parts;
uint32_t vka_large_last;
#include "vka_pso.c"
#include "vka_psopad.c"
static VkResult driver_read(VkDevice device, VkPipelineCache cache, size_t *size, void *out) {
    assert(device == V.dev && cache == g_pc && !lost);
    if (!out) {
        queries++;
        if (mode == DRIVER_LOST_SIZE) return VK_ERROR_DEVICE_LOST;
        if (mode == LOST_AFTER_SIZE) lost = 1;
        *size = query_size();
        return VK_SUCCESS;
    }
    copies++;
    assert(*size == (copies == 1 ? query_size() : query_size() + query_size()/4));
    // The driver's output itself is shared with the staging file, before publication.
    if (fileback) {
        int fd = open("cache.snapshot", O_RDONLY);
        struct stat st;
        assert(fd >= 0 && !fstat(fd, &st) && (uint64_t)st.st_size == *size);
        ((unsigned char *)out)[*size-1] = 0x53;
        unsigned char observed;
        assert(pread(fd, &observed, 1, *size-1) == 1 && observed == 0x53);
        close(fd);
    } else assert(access("cache.snapshot", F_OK));
    if (mode == OVERSIZE_SUCCESS) { ++*size; return VK_SUCCESS; }
    if (mode == EMPTY_SUCCESS) { *size = 0; return VK_SUCCESS; }
    if (mode == DRIVER_LOST_COPY) return VK_ERROR_DEVICE_LOST;
    if (mode == LOST_AFTER_COPY) lost = 1;
    if ((mode == INCOMPLETE_ONCE && copies == 1) || mode == INCOMPLETE_ALWAYS || mode == LOST_AFTER_INCOMPLETE) {
        if (mode == LOST_AFTER_INCOMPLETE) lost = 1;
        *size = 2; memcpy(out, "NO", 2);
        return VK_INCOMPLETE;
    }
    *size = sizeof good; memcpy(out, good, *size);
    if (mode == BAD_HEADER) ((unsigned char *)out)[0] = 64;
    return VK_SUCCESS;
}
static int publication(int argc, char **argv) {
    vk.vkGetPipelineCacheData = driver_read;
    g_pc_lib = g_pc_persisted = g_saved_at = 1;
    g_made = 2;
    g_pc = (VkPipelineCache)1;
    strcpy(g_pc_path, "cache");
    assert(argc == 3); mode = (enum scenario)atoi(argv[1]); fileback = atoi(argv[2]);
    const void *old = mode == SAME_BYTES ? (void *)good : (void *)"PREVIOUS";
    size_t old_size = mode == SAME_BYTES ? sizeof good : 8;
    assert(vka_cache_replace("cache", old, old_size));
    int held = -1;
    if (mode == BUSY_STAGE || mode == STALE_STAGE) {
        assert(fileback);
        held = open("cache.snapshot", O_RDWR | O_CREAT, 0600);
        assert(held >= 0 && write(held, "KEEP", 4) == 4);
        if (mode == BUSY_STAGE) assert(!flock(held, LOCK_EX));
        else { close(held); held = -1; }
    }
    struct stat before, after;
    assert(!stat("cache", &before));
    assert(vka_cache_replace("cache.lib", "OLD", 3));
    assert(vka_cache_replace("cache.keys", "OLD", 3));
    if (mode == RESERVE_FAIL) {
        struct rlimit limit;
        assert(!getrlimit(RLIMIT_FSIZE, &limit));
        limit.rlim_cur = 4096;
        signal(SIGXFSZ, SIG_IGN);
        assert(!setrlimit(RLIMIT_FSIZE, &limit));
    }
    fail_sync = mode == SYNC_FAIL;
    lose_during_sync = mode == LOST_BEFORE_RENAME;
    lost = mode == LOST_BEFORE;
    // The driver reports the size it had when the file was read: the file is the cache, nothing is copied, the stamp is still brought up to date
    if (mode == NOT_GROWN) g_pc_size = query_size();
    int success = mode == HEALTHY || mode == INCOMPLETE_ONCE || mode == SAME_BYTES || mode == STALE_STAGE || mode == NOT_GROWN, wrote = success && mode != NOT_GROWN;
    assert(save_now() == success);
    if (mode == BUSY_STAGE || mode == RESERVE_FAIL) {
        assert(errors == 1 && !strstr(error, "vkGetPipelineCacheData"));
        assert(strstr(error, mode == BUSY_STAGE ? "lock" : "reserve") && strstr(error, "errno "));
        if (mode == BUSY_STAGE) {
            char expected[32];
            snprintf(expected, sizeof expected, "errno %d", EWOULDBLOCK);
            assert(strstr(error, expected));
        }
    }
    assert(g_pc_size == (success ? (mode == NOT_GROWN ? query_size() : sizeof good) : 0));   // the size a later save compares with
    assert(recipe_calls == 1 && vka_cache_equal("cache.keys", "CPU", 3));
    assert(vka_cache_equal("cache", wrote ? (void *)good : old, wrote ? sizeof good : old_size));
    assert(vka_cache_equal("cache.lib", success ? "NEW" : "OLD", 3));
    assert(g_saved_at == (success ? 2 : 1));
    assert(!stat("cache", &after));
    if (!wrote || mode == SAME_BYTES) assert(before.st_ino == after.st_ino);
    assert(reports == (mode == DRIVER_LOST_SIZE || mode == DRIVER_LOST_COPY));
    int expected_queries = mode == LOST_BEFORE ? 0 : mode == INCOMPLETE_ONCE ? 2 : mode == INCOMPLETE_ALWAYS ? 3 : 1;
    int expected_copies = mode == LOST_AFTER_SIZE || mode == DRIVER_LOST_SIZE || mode == BUSY_STAGE || mode == RESERVE_FAIL || mode == NOT_GROWN ? 0 : expected_queries;
    assert(queries == expected_queries && copies == expected_copies);
    if (held >= 0) {
        assert(vka_cache_equal("cache.snapshot", "KEEP", 4));
        close(held);
    } else assert(access("cache.snapshot", F_OK));
    return 0;
}
static size_t expect_size;
static int honour, asked;   // the patched Turnip (platform/android/tools/thor-turnip/pcache-ref.patch): keeps the initial data by reference when asked
static VkResult create(VkDevice d, const VkPipelineCacheCreateInfo *ci, const VkAllocationCallbacks *a, VkPipelineCache *p) {
    (void)d; (void)a;
    assert(ci->initialDataSize == expect_size);
    if (ci->pNext) {
        struct { VkStructureType sType; const void *pNext; uint32_t requested, honoured; } *r = (void *)ci->pNext;
        assert(r->sType == (VkStructureType)0x41575043 && r->requested && ci->initialDataSize);
        asked++; if (honour) r->honoured = 1;
    }
    if (expect_size) {
        assert(((const unsigned char *)ci->pInitialData)[32] == (expect_size == 36 ? 0 : 0x42));
        expect_size = 0;
    } else assert(!ci->pInitialData);
    creates++;
    if (reject && creates == 1) return VK_ERROR_INITIALIZATION_FAILED;
    *p = (VkPipelineCache)1;
    return VK_SUCCESS;
}
static VkResult size_query(VkDevice d, VkPipelineCache c, size_t *n, void *out) {
    (void)d; (void)c;
    if (out) { assert(*n >= 36); *n = expect_size = 36; memset(out, 0, *n); }
    else *n = 4096;
    return VK_SUCCESS;
}
static void destroy(VkDevice d, VkPipelineCache c, const VkAllocationCallbacks *a) { (void)d; (void)c; (void)a; }
static PFN_vkCreatePipelineCache dummy_create = create;
static int bindless, feedback, subgroup;
VkDescriptorSetLayout vka_bindless_layout(void) { return bindless ? (VkDescriptorSetLayout)2 : NULL; }
VkDescriptorSetLayout vka_pfb_layout(void) { return feedback ? (VkDescriptorSetLayout)3 : NULL; }
unsigned vka_tex_pfb_flags(void) { return feedback; }
uint32_t vka_shader_sg_pin(int stage) { assert(stage == DMSH_VK_STAGE_CS); return subgroup; }
static int observed;
static VkResult capture(VkDevice dev, const VkPipelineLayoutCreateInfo *info,
                        const VkAllocationCallbacks *alloc, VkPipelineLayout *out) {
    observed = info->setLayoutCount;
    for (int i = 0; i < observed; i++) assert(info->pSetLayouts[i] == (VkDescriptorSetLayout)(uintptr_t)(i + 1));
    *out = (VkPipelineLayout)1;
    return VK_SUCCESS;
}
static void identity(char **argv) {
    vk.vkCreateDescriptorSetLayout = make_DescriptorSetLayout;
    vk.vkCreatePipelineLayout = capture;
    vka_shader *sh[VKA_NSTAGE] = {0};
    vka_layout layout = {0};
    bindless = atoi(argv[1]); feedback = atoi(argv[2]); subgroup = atoi(argv[3]);
    pc_open();
    int accepted = 0;
    uint64_t legacy = fnv(V.props.pipelineCacheUUID, VK_UUID_SIZE, g_pc_lib);
    uint64_t offline = vka_compute_cache_id(&accepted);
    assert(accepted && offline != legacy);
    assert(vka_layout_of(sh, 1, &layout));
    assert(observed == 1 + bindless + feedback);
    assert(vka_layout_of(sh, 1, &layout) && g_nlayouts == 1);
    assert(observed == 1 + bindless + feedback && vka_compute_cache_id(&accepted) == offline);
    setenv("DM_VK_RAWLOAD", "1", 1);   // a pass made with other settings than the game's is another pass
    assert(vka_compute_cache_id(&accepted) != offline);
    unsetenv("DM_VK_RAWLOAD");
    g_pc_persisted = 0;
    assert(vka_compute_cache_id(&accepted) == offline && !accepted);
    printf("%llu\n", (unsigned long long)offline);
}

int main(int argc, char **argv) {
    V.dev = (VkDevice)1;
    if (argc == 3) return publication(argc, argv);
    schedule = 1;
    clock_ns = 100000000000ull;
    g_made = 1;
    assert(argc == 2 || argc == 4);
    int mode = argc == 4 ? 0 : atoi(argv[1]);
    setenv("DM_VK_PCACHE", "cache", 1);
    vk.vkCreatePipelineCache = dummy_create; vk.vkGetPipelineCacheData = size_query; vk.vkDestroyPipelineCache = destroy;
    if (mode == 9 || mode == 10) {
        unsetenv("DM_VK_PCACHE"); unsetenv("DM_VK_PREWARM_FILE"); setenv("DM_TEMP", ".", 1);
        V.sysmem_cache = mode == 10;
        pc_open_once();
        assert(!strcmp(g_pc_path, mode == 10 ? "./vk_pipelines-test-sysmem" VKA_PCACHE_GEN ".bin"
                                             : "./vk_pipelines-test" VKA_PCACHE_GEN ".bin"));
        assert(!strcmp(g_pw_path, "./vk_pipelines-test.keys"));
        return 0;
    }
    if (mode == 11 || mode == 12) {   // while an update is made: a start on another library than the cache's, then one on its own again
        unsigned char b[33] = {32, 0, 0, 0, VK_PIPELINE_CACHE_HEADER_VERSION_ONE, [32] = 0x42};
        const char *theirs = "0000000000000002\nkeep 1 dead 0 shaders 1\n000000000000000a 000000000000000b\n", *ours = "0000000000000001\n";
        assert(vka_cache_replace("cache", b, sizeof b) == 1 && vka_cache_replace("cache.lib", theirs, strlen(theirs)) == 1);
        if (mode == 12) assert(vka_cache_replace("cache.other", b, sizeof b) == 1 && vka_cache_replace("cache.other.lib", ours, strlen(ours)) == 1);
        expect_size = mode == 12 ? sizeof b : 0;
        pc_open_once();
        assert(creates == 1 && !access("cache.other", F_OK) && vka_cache_equal("cache.other.lib", theirs, strlen(theirs)));   // the other library's is kept, whole
        assert(mode == 12 ? g_pc_persisted && vka_cache_equal("cache.lib", ours, strlen(ours)) : access("cache", F_OK) != 0);
        return 0;
    }
    unsigned char b[33] = {0};
    uint32_t words[4] = {32, VK_PIPELINE_CACHE_HEADER_VERSION_ONE, 0, 0};
    memcpy(b, words, sizeof words); b[32] = 0x42;
    if (mode == 3) b[0] = 64; // Header larger than file.
    if (mode != 1) assert(vka_cache_replace("cache", b, sizeof b) == 1);
    const char *stamp = mode == 7 ? "0000000000000002\nkeep 1 dead 0 shaders 1\n000000000000000a 000000000000000a\n" :
                        mode == 8 ? "0000000000000002\n" : "0000000000000001\n";
    if (mode != 4) assert(vka_cache_replace("cache.lib", stamp, strlen(stamp)) == 1);
    expect_size = mode == 0 || mode == 2 || mode >= 5 ? sizeof b : 0; reject = mode == 2;
    if (mode >= 5) V.driver_id = VK_DRIVER_ID_MESA_TURNIP;   // 5: a Turnip that keeps the data by reference, 6: one that ignores the request
    honour = mode == 5;
    assert(vka_cache_replace("cache.hold.snapshot", "old", 3) == 1);
    if (argc == 4) { identity(argv); return 0; }
    pc_open_once();
    assert(access("cache.hold.snapshot", F_OK) != 0);
    g_sv_up = 0; // Exercise the synchronous saver on the test clock.
    assert(g_pc && creates == (reject ? 2 : 1));
    assert(g_pc_persisted == (mode == 0 || mode >= 5));
    assert(g_pc_size == (mode == 0 || mode >= 5 ? 4096 : 0));   // the driver's size of the cache it accepted: a later save skips one that has not grown
    assert(asked == (mode >= 5));   // asked only of Turnip, and only with data
    assert(!V.pc_merge);   // Android API 35 filters out maintenance8
    if (mode == 5) assert(!hc_game_reason() && creates == 1);   // mapped, no probe
    if (mode == 1) {
        V.driver_id = VK_DRIVER_ID_MESA_TURNIP; honour = 1;
        assert(!hc_game_reason() && creates == 3 && asked == 1);   // empty cache round trip
    }
    if (mode == 6) assert(strstr(hc_game_reason(), "ignored"));
    if (mode >= 5) { assert(mode == 5 ? g_pc_map && g_pc_map_len == sizeof b : !g_pc_map); return 0; }   // kept mapped only when the driver says so
    assert(!g_pc_map);
    vka_pso_save(0);
    if (mode != 0) { assert(snapshots == 1); return 0; } // Cold starts still checkpoint immediately.
    assert(!snapshots);
    clock_ns += 2999999999ull; vka_pso_save(2); assert(!snapshots);
    clock_ns++; vka_pso_save(2); assert(snapshots == 1); g_made++;
    clock_ns += 19999999999ull; vka_pso_save(0); assert(snapshots == 1);
    clock_ns++; vka_pso_save(0); assert(snapshots == 2);
    vka_pso_save(1); assert(snapshots == 3);
    return 0;
}

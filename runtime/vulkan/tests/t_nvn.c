// NVN null device unit tests: look up addresses from nvnBootstrapLoader the way the game does and go all the way to present; all expected values are hand-calculated, without calling the implementation under test.
// For build and run see runtime/vulkan/tests/Makefile (make -C runtime/vulkan/tests).
#include "nvn/hle_nvn.c"
#include "nvn/hle_nvnpool.c"
#include "nvn/hle_nvntex.c"
#include "nvn/hle_nvncmd.c"
#include "nvn/hle_nvnwindow.c"
#include "nvn/hle_nvnstate.c"
#include "nvn/hle_nvndlss.c"
#include "gpu/nvn_deswizzle.h"
// Placement, counted (test 10)
static int late_on, need_n, soon_n; static uint64_t need_a, need_len;
int vka_pool_late(uint64_t size) { return late_on && size >= 65536; }
void mtl_pool_need(const void *a, uint64_t n, const char *why) { (void)why; need_n++; need_a = (uintptr_t)a; need_len = n; }
void vka_pool_need_soon(const void *a, uint64_t n, const char *why) { (void)a; (void)n; (void)why; soon_n++; }
#include <time.h>
void crash_install(void);
void nvn_present_config(int hz, int display_mode);
#include <fcntl.h>
#include <errno.h>
#include <unistd.h>
#include <sys/wait.h>

static int g_fail, g_n;
#define EXPECT(name, want, got) do { long long w_ = (long long)(want), g_ = (long long)(got); g_n++;                 \
    printf("%-44s expected %-12lld → got %-12lld %s\n", name, w_, g_, w_ == g_ ? "✓" : "✗"); if (w_ != g_) g_fail++; } while (0)

#define P(name) ((NVNT_##name)proc(#name))
static PFNNVNDEVICEGETPROCADDRESSPROC gpa; static NVNdevice dev;
static void *proc(const char *n) { void *p = (void *)gpa(&dev, n); if (!p) { printf("address lookup failed %s\n", n); exit(1); } return p; }
// CRC-16 with the reflected polynomial 0xA001, from 0: the hash Super Mario Odyssey's sampler cache takes of a sampler's bytes 8 on (main+0x96e400)
static uint16_t crc16_a001(const uint8_t *p, size_t n) {
    uint16_t c = 0;
    while (n--) { c ^= *p++; for (int k = 0; k < 8; k++) c = c & 1 ? (uint16_t)((c >> 1) ^ 0xA001) : (uint16_t)(c >> 1); }
    return c;
}

// Command memory callback: hands out a new 256-byte memory segment each time (forces a multi-segment JUMP chain)
static uint8_t g_cmdmem[64 * 1024]; static size_t g_cmdoff; static int g_cb_calls; static NVNmemoryPool g_cmdpool;
static void mem_cb(NVNcommandBuffer *c, NVNcommandBufferMemoryEvent ev, size_t minsz, void *data) {
    (void)data; g_cb_calls++;
    if (ev != NVN_COMMAND_BUFFER_MEMORY_EVENT_OUT_OF_COMMAND_MEMORY) return;
    size_t n = minsz > 256 ? minsz : 256;
    P(nvnCommandBufferAddCommandMemory)(c, &g_cmdpool, (ptrdiff_t)g_cmdoff, n); g_cmdoff += n;
}

// Let a timed wait submit the work for a pending fence. Polls alone cannot complete it.
static NVNqueue *pending_queue;
static NVNcommandHandle pending_handle;
int mtl_wait(uint64_t f, uint64_t timeout_ns) {
    if (pending_queue && timeout_ns && f == mtl_last_fence() + 1) {
        NVNqueue *q = pending_queue; pending_queue = NULL;
        P(nvnQueueSubmitCommands)(q, 1, &pending_handle);
    }
    return f <= mtl_last_fence();
}

// Suspend unit test: do the submit on another thread
static _Atomic int g_sstarted, g_sdone; static pthread_mutex_t g_smu = PTHREAD_MUTEX_INITIALIZER; static pthread_cond_t g_scv = PTHREAD_COND_INITIALIZER;
static NVNqueue *g_sq; static NVNcommandHandle g_sh; static NVNT_nvnQueueSubmitCommands g_sub;
static void *susp_thr(void *a) { (void)a; pthread_mutex_lock(&g_smu); atomic_store(&g_sstarted, 1); pthread_cond_broadcast(&g_scv); pthread_mutex_unlock(&g_smu); g_sub(g_sq, 1, &g_sh); atomic_store(&g_sdone, 1); return NULL; }
static int wait_started(void) { struct timespec dl; clock_gettime(CLOCK_REALTIME, &dl); dl.tv_sec += 10; pthread_mutex_lock(&g_smu); while (!atomic_load(&g_sstarted) && pthread_cond_timedwait(&g_scv, &g_smu, &dl) == 0) {} int ok = atomic_load(&g_sstarted); pthread_mutex_unlock(&g_smu); return ok; }

static size_t tex_size3(int target, int fmt, int w, int h, int depth) {   // a layered or 3D texture's storage size
    NVNtextureBuilder tb;
    P(nvnTextureBuilderSetDevice)(&tb, &dev); P(nvnTextureBuilderSetDefaults)(&tb); P(nvnTextureBuilderSetTarget)(&tb, target);
    P(nvnTextureBuilderSetSize3D)(&tb, w, h, depth); P(nvnTextureBuilderSetFormat)(&tb, fmt);
    return P(nvnTextureBuilderGetStorageSize)(&tb);
}
static size_t tex_size(int fmt, int w, int h, int flags, size_t *align) {
    NVNtextureBuilder tb;
    P(nvnTextureBuilderSetDevice)(&tb, &dev); P(nvnTextureBuilderSetDefaults)(&tb);
    P(nvnTextureBuilderSetFlags)(&tb, flags); P(nvnTextureBuilderSetTarget)(&tb, NVN_TEXTURE_TARGET_2D);
    P(nvnTextureBuilderSetWidth)(&tb, w); P(nvnTextureBuilderSetHeight)(&tb, h); P(nvnTextureBuilderSetFormat)(&tb, fmt);
    if (align) *align = P(nvnTextureBuilderGetStorageAlignment)(&tb);
    return P(nvnTextureBuilderGetStorageSize)(&tb);
}

// NVN defaults, checked through the setters and getters, including the reset of state set before (nxnative fa2ed14d)
static void native_defaults(void) {
    NVNmemoryPoolBuilder pb = {0}; uint8_t storage[16];
    P(nvnMemoryPoolBuilderSetDevice)(&pb, &dev);
    P(nvnMemoryPoolBuilderSetStorage)(&pb, storage, sizeof storage);
    P(nvnMemoryPoolBuilderSetFlags)(&pb, NVN_MEMORY_POOL_FLAGS_CPU_CACHED | NVN_MEMORY_POOL_FLAGS_GPU_UNCACHED);
    P(nvnMemoryPoolBuilderSetDefaults)(&pb);
    EXPECT("pool defaults retain device", 1, P(nvnMemoryPoolBuilderGetDevice)(&pb) == &dev);
    EXPECT("pool defaults clear storage", 1, P(nvnMemoryPoolBuilderGetMemory)(&pb) == NULL && P(nvnMemoryPoolBuilderGetSize)(&pb) == 0);
    EXPECT("pool default flags CPU_NO_ACCESS/GPU_CACHED", 0x21, P(nvnMemoryPoolBuilderGetFlags)(&pb));
    NVNsamplerBuilder sb = {0};
    P(nvnSamplerBuilderSetDevice)(&sb, &dev);
    P(nvnSamplerBuilderSetMinMagFilter)(&sb, NVN_MIN_FILTER_NEAREST_MIPMAP_LINEAR, NVN_MAG_FILTER_NEAREST);
    P(nvnSamplerBuilderSetLodClamp)(&sb, -4.f, 8.f);
    P(nvnSamplerBuilderSetDefaults)(&sb);
    NVNminFilter min; NVNmagFilter mag; float lo, hi;
    P(nvnSamplerBuilderGetMinMagFilter)(&sb, &min, &mag);
    EXPECT("sampler default minification is linear", NVN_MIN_FILTER_LINEAR, min);
    EXPECT("sampler default magnification is linear", NVN_MAG_FILTER_LINEAR, mag);
    P(nvnSamplerBuilderGetLodClamp)(&sb, &lo, &hi);
    EXPECT("sampler default LOD clamp is [0,1000]", 1, lo == 0.f && hi == 1000.f);
    EXPECT("sampler builder reset retains device", 1, P(nvnSamplerBuilderGetDevice)(&sb) == &dev);
    NVNtextureBuilder tb = {0};
    P(nvnTextureBuilderSetDevice)(&tb, &dev);
    P(nvnTextureBuilderSetSize3D)(&tb, 7, 9, 11); P(nvnTextureBuilderSetLevels)(&tb, 4);
    P(nvnTextureBuilderSetDefaults)(&tb);
    EXPECT("texture default width is unset", 0, P(nvnTextureBuilderGetWidth)(&tb));
    EXPECT("texture default height is unset", 0, P(nvnTextureBuilderGetHeight)(&tb));
    EXPECT("texture default depth is unset", 0, P(nvnTextureBuilderGetDepth)(&tb));
    EXPECT("texture default has one level", 1, P(nvnTextureBuilderGetLevels)(&tb));
    EXPECT("texture builder reset retains device", 1, P(nvnTextureBuilderGetDevice)(&tb) == &dev);
    NVNmultisampleState ms = {0};
    P(nvnMultisampleStateSetAlphaToCoverageDither)(&ms, 0);
    P(nvnMultisampleStateSetDefaults)(&ms);
    EXPECT("default alpha-to-coverage dither enabled", 1, P(nvnMultisampleStateGetAlphaToCoverageDither)(&ms));
}
static void builder_queries(void) {   // builders keep whole pointers, sizes and offsets; no Initialize is needed to read a builder's storage back
    NVNdeviceBuilder db = {0}; NVNmemoryPool pool = {0}; uint8_t storage[16];
    const size_t size = 0x200000080ull; const ptrdiff_t offset = 0x100000028ll;
    P(nvnDeviceBuilderSetFlags)(&db, 0x40000002);
    EXPECT("device builder flags round trip", 0x40000002, P(nvnDeviceBuilderGetFlags)(&db));
    P(nvnDeviceBuilderSetDefaults)(&db);
    EXPECT("device builder reset clears flags", 0, P(nvnDeviceBuilderGetFlags)(&db));
    NVNmemoryPoolBuilder pb = {0};
    P(nvnMemoryPoolBuilderSetDevice)(&pb, &dev); P(nvnMemoryPoolBuilderSetDefaults)(&pb);
    P(nvnMemoryPoolBuilderSetStorage)(&pb, storage, size); P(nvnMemoryPoolBuilderSetFlags)(&pb, 0x24);
    EXPECT("pool builder storage pointer round trip", 1, P(nvnMemoryPoolBuilderGetMemory)(&pb) == storage);
    EXPECT("pool builder full 64-bit size", size, P(nvnMemoryPoolBuilderGetSize)(&pb));
    EXPECT("pool builder flags round trip", 0x24, P(nvnMemoryPoolBuilderGetFlags)(&pb));
    NVNbufferBuilder bb = {0};
    P(nvnBufferBuilderSetDevice)(&bb, &dev); P(nvnBufferBuilderSetDefaults)(&bb);
    P(nvnBufferBuilderSetStorage)(&bb, &pool, offset, size);
    EXPECT("buffer builder retains device", 1, P(nvnBufferBuilderGetDevice)(&bb) == &dev);
    EXPECT("buffer builder returns pool pointer", 1, P(nvnBufferBuilderGetMemoryPool)(&bb) == &pool);
    EXPECT("buffer builder full 64-bit offset", offset, P(nvnBufferBuilderGetMemoryOffset)(&bb));
    EXPECT("buffer builder full 64-bit size", size, P(nvnBufferBuilderGetSize)(&bb));
    NVNtextureBuilder tb = {0};
    P(nvnTextureBuilderSetDevice)(&tb, &dev); P(nvnTextureBuilderSetDefaults)(&tb);
    P(nvnTextureBuilderSetStorage)(&tb, &pool, offset); P(nvnTextureBuilderSetPackagedTextureData)(&tb, storage);
    EXPECT("texture builder returns pool pointer", 1, P(nvnTextureBuilderGetMemoryPool)(&tb) == &pool);
    EXPECT("texture builder full 64-bit offset", offset, P(nvnTextureBuilderGetMemoryOffset)(&tb));
    EXPECT("texture builder packaged-data pointer", 1, P(nvnTextureBuilderGetPackagedTextureData)(&tb) == storage);
    P(nvnTextureBuilderSetDefaults)(&tb);
    EXPECT("texture builder reset clears packaged data", 1, P(nvnTextureBuilderGetPackagedTextureData)(&tb) == NULL);
}
static void pool_access(void) {   // CPU mappings follow the pool's CPU access; a physical pool backs no buffer; a virtual range is no CPU mapping
    const size_t size = 65536; const ptrdiff_t offset = 4096;
    uint8_t *mem = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
    if (mem == MAP_FAILED) abort();
    const int flags[] = {NVN_MEMORY_POOL_FLAGS_CPU_NO_ACCESS, NVN_MEMORY_POOL_FLAGS_CPU_UNCACHED, NVN_MEMORY_POOL_FLAGS_CPU_CACHED};
    NVNmemoryPoolBuilder pb = {0}; P(nvnMemoryPoolBuilderSetDevice)(&pb, &dev); P(nvnMemoryPoolBuilderSetDefaults)(&pb);
    P(nvnMemoryPoolBuilderSetStorage)(&pb, mem, size);
    NVNbufferBuilder bb = {0}; P(nvnBufferBuilderSetDevice)(&bb, &dev); P(nvnBufferBuilderSetDefaults)(&bb);
    for (unsigned i = 0; i < 3; i++) {
        NVNmemoryPool pool = {0}; NVNbuffer buf = {0};
        P(nvnMemoryPoolBuilderSetFlags)(&pb, flags[i] | NVN_MEMORY_POOL_FLAGS_GPU_CACHED);
        EXPECT("mapping test pool initializes", 1, P(nvnMemoryPoolInitialize)(&pool, &pb));
        P(nvnBufferBuilderSetStorage)(&bb, &pool, offset, 512);
        EXPECT("mapping test buffer initializes", 1, P(nvnBufferInitialize)(&buf, &bb));
        EXPECT("pool map respects CPU access", 1, P(nvnMemoryPoolMap)(&pool) == (i ? mem : NULL));
        EXPECT("buffer map respects CPU access and offset", 1, P(nvnBufferMap)(&buf) == (i ? mem + offset : NULL));
        EXPECT("GPU address survives CPU_NO_ACCESS", (uintptr_t)mem + offset, P(nvnBufferGetAddress)(&buf));
        P(nvnBufferFinalize)(&buf); P(nvnMemoryPoolFinalize)(&pool);
    }
    NVNmemoryPool physical = {0}, virtual_pool = {0}; NVNbuffer buf;
    P(nvnMemoryPoolBuilderSetFlags)(&pb, NVN_MEMORY_POOL_FLAGS_PHYSICAL | NVN_MEMORY_POOL_FLAGS_CPU_CACHED | NVN_MEMORY_POOL_FLAGS_GPU_NO_ACCESS);
    EXPECT("physical backing pool initializes", 1, P(nvnMemoryPoolInitialize)(&physical, &pb));
    EXPECT("physical backing remains CPU-mappable", 1, P(nvnMemoryPoolMap)(&physical) == mem);
    P(nvnBufferBuilderSetStorage)(&bb, &physical, offset, 512); memset(&buf, 0xa5, sizeof buf);
    EXPECT("physical pool cannot directly back a buffer", 0, P(nvnBufferInitialize)(&buf, &bb));
    EXPECT("failed physical-buffer init clears object", 0, ((const buf_t *)&buf)->magic);
    P(nvnMemoryPoolBuilderSetFlags)(&pb, NVN_MEMORY_POOL_FLAGS_VIRTUAL | NVN_MEMORY_POOL_FLAGS_CPU_NO_ACCESS | NVN_MEMORY_POOL_FLAGS_GPU_CACHED);
    P(nvnMemoryPoolBuilderSetStorage)(&pb, NULL, size);
    EXPECT("virtual address pool initializes", 1, P(nvnMemoryPoolInitialize)(&virtual_pool, &pb));
    EXPECT("virtual address range is not a CPU mapping", 1, P(nvnMemoryPoolMap)(&virtual_pool) == NULL);
    P(nvnBufferBuilderSetStorage)(&bb, &virtual_pool, offset, 512);
    EXPECT("virtual pool can back a buffer", 1, P(nvnBufferInitialize)(&buf, &bb));
    EXPECT("unmapped virtual buffer has no CPU mapping", 1, P(nvnBufferMap)(&buf) == NULL);
    map_req map = {&physical, 0, 0, size, 0, 0};
    EXPECT("virtual pool maps physical backing", 1, P(nvnMemoryPoolMapVirtual)(&virtual_pool, 1, (const NVNmappingRequest *)&map));
    EXPECT("mapped virtual pool still has no CPU mapping", 1, P(nvnMemoryPoolMap)(&virtual_pool) == NULL);
    EXPECT("mapped virtual buffer still has no CPU mapping", 1, P(nvnBufferMap)(&buf) == NULL);
    EXPECT("virtual mapping does not hide physical CPU mapping", 1, P(nvnMemoryPoolMap)(&physical) == mem);
    P(nvnBufferFinalize)(&buf); P(nvnMemoryPoolFinalize)(&virtual_pool); P(nvnMemoryPoolFinalize)(&physical); munmap(mem, size);
}

// The caller can release its control bytes after SetShaders. The test code lives outside the shader pools.
static void program_controls(void) {
    NVNprogram program;
    const uint8_t code[] = {1, 2, 3, 4}, key1[] = {0x50, 0x7b, 0x9f, 0xd3, 0x2a, 0x7d, 0x97, 0x20};
    uint32_t maxwell[0x848 / 4] = {0x98761234, 1}, ampere[0xd8 / 4] = {0x98761234, 0xc9};
    maxwell[0x20 / 4] = sizeof maxwell; maxwell[0x704 / 4] = sizeof code;
    ((uint8_t *)maxwell)[0x746] = 0xa5;
    ampere[0x30 / 4] = sizeof ampere; ampere[0x44 / 4] = sizeof code;
    ((uint8_t *)ampere)[0xd7] = 0x37;
    NVNshaderData stages[] = {{(uintptr_t)code, maxwell}, {(uintptr_t)code, ampere}};
    prog_t *p = (prog_t *)&program;
    P(nvnProgramInitialize)(&program, &dev);
    EXPECT("SetShaders takes both controls", 1, P(nvnProgramSetShaders)(&program, 2, stages));
    uint32_t size;
    const uint8_t *c = nvn_prog_ctl(p, 1, &size);
    EXPECT("NVN2 request keeps every byte", 1, c && size == sizeof ampere && !memcmp(c, ampere, size));
    memset(maxwell, 0, sizeof maxwell);
    c = nvn_prog_ctl(p, 0, &size);
    EXPECT("Maxwell request owns the short control", 1, c && size == sizeof maxwell && c[0x746] == 0xa5);
    uint8_t key[8];
    EXPECT("Maxwell key after guest reuse", 1, prog_key(p, 0, key) && !memcmp(key, key1, sizeof key));
    P(nvnProgramSetShaders)(&program, 1, stages + 1);
    EXPECT("rebinding drops the trailing stage", 1, !nvn_prog_ctl(p, 1, &size) && !size);
    p->nstage = 2;   // the replay worker can still see the old stage count with the new table
    EXPECT("a stale stage count reads no stage (no wrapped size)", 1, !nvn_prog_ctl(p, 1, &size) && !size);
    p->nstage = 1;
    uint8_t keys[6][8] = {{0}};
    nvn_prog_keys_set(p, (const uint8_t (*)[8])keys, 1);
    EXPECT("key-only replay has no guest control", 1, !nvn_prog_ctl(p, 0, &size) && !size);
    P(nvnProgramFinalize)(&program);
}

// A BindProgram record names the host's copy, so what the game does to the program afterwards does not reach a record made before
static const prog_t *bound_by(NVNcommandBuffer *cb, NVNprogram *p) {
    P(nvnCommandBufferBeginRecording)(cb);
    P(nvnCommandBufferBindProgram)(cb, p, 3);
    const prog_t *r = ((const p_bind_program *)(CB(cb)->begin + sizeof(op_hdr)))->prog;
    P(nvnCommandBufferEndRecording)(cb);
    return r;
}
static void program_copies(void) {
    uint64_t copies = atomic_load(&nvn_prog_copies), compact = atomic_load(&nvn_prog_compact);
    static NVNprogram a, moved; NVNcommandBuffer cb;
    P(nvnCommandBufferInitialize)(&cb, &dev);
    static uint8_t cmd[8192] __attribute__((aligned(4096))); static NVNmemoryPool mp; ((pool_t *)&mp)->mem = cmd; ((pool_t *)&mp)->size = sizeof cmd;
    P(nvnCommandBufferAddCommandMemory)(&cb, &mp, 0, sizeof cmd);
    const uint8_t code1[] = {1, 2, 3, 4}, code2[] = {5, 6, 7, 8};
    uint32_t ampere[0xd8 / 4] = {0x98761234, 0xc9}; ampere[0x30 / 4] = sizeof ampere; ampere[0x44 / 4] = 4; ((uint8_t *)ampere)[0x56] = 5;
    NVNshaderData one = {(uintptr_t)code1, ampere}, two = {(uintptr_t)code2, ampere}; uint8_t k1[8], k2[8], got[8]; uint32_t size;
    P(nvnProgramInitialize)(&a, &dev);
    EXPECT("a program without shaders binds as none", 1, !bound_by(&cb, &a));
    P(nvnProgramSetShaders)(&a, 1, &one); prog_key((prog_t *)&a, 0, k1);
    const prog_t *r1 = bound_by(&cb, &a); uint64_t s1 = ((prog_t *)&a)->serial;
    EXPECT("the record names a copy, not the game's object", 1, r1 && (const void *)r1 != &a && r1->serial == s1 && r1->nstage == 1);
    EXPECT("another bind names the same copy", 1, bound_by(&cb, &a) == r1);
    EXPECT("the copy has the key and the control", 1, prog_key(r1, 0, got) && !memcmp(got, k1, 8) && nvn_prog_ctl(r1, 0, &size) && size == sizeof ampere);
    nvn_compute_tail tail = nvn_prog_compute_tail((prog_t *)&a), ctail = nvn_prog_compute_tail(r1);
    EXPECT("and the compute layout", 1, !memcmp(&tail, &ctail, sizeof tail));
    P(nvnProgramSetShaders)(&a, 1, &two); prog_key((prog_t *)&a, 0, k2);
    const prog_t *r2 = bound_by(&cb, &a);
    EXPECT("other shaders: another copy, the first record keeps its key", 1, r2 != r1 && memcmp(k1, k2, 8) && prog_key(r1, 0, got) && !memcmp(got, k1, 8) && r1->serial == s1);
    memcpy(&moved, &a, sizeof(prog_t));
    EXPECT("a program moved in memory binds as itself", 1, bound_by(&cb, &moved) == r2);
    P(nvnProgramFinalize)(&a); memset(&a, 0xa5, sizeof(prog_t)); memset(ampere, 0xa5, sizeof ampere);
    EXPECT("finalized and its memory reused: the record's program still resolves", 1, prog_key(r2, 0, got) && !memcmp(got, k2, 8) && r2->nstage == 1 && !nvn_prog_ctl(r2, 0, &size));
    ctail = nvn_prog_compute_tail(r2); EXPECT("with its compute layout", 1, !memcmp(&tail, &ctail, sizeof tail));
    memset(&a, 0, sizeof(prog_t)); EXPECT("a bind of the finalized object binds none", 1, !bound_by(&cb, &a));
    EXPECT("only first binds allocate a permanent copy", 2, atomic_load(&nvn_prog_copies) - copies);
    EXPECT("replacement and finalization keep compact keys", 2, atomic_load(&nvn_prog_compact) - compact);
}

// A list whose callback data is on the caller's stack gets the host's memory when it runs out, without the callback (which a game can leave half set up); any other list asks
static int g_asked; static uint8_t g_more[4096];
static void asks(NVNcommandBuffer *c, NVNcommandBufferMemoryEvent e, size_t n, void *data) { (void)e; (void)n; (void)data; g_asked++; cmd_new_segment(CB(c), g_more, sizeof g_more); }
static void scratch_lists(void) {
    static int elsewhere; int here = 0; _Alignas(8) uint8_t bytes[64];
    for (int k = 0; k < 2; k++) {
        NVNcommandBuffer cb; P(nvnCommandBufferInitialize)(&cb, &dev); g_asked = 0;
        P(nvnCommandBufferSetMemoryCallback)(&cb, asks); P(nvnCommandBufferSetMemoryCallbackData)(&cb, k ? &elsewhere : &here);
        cmd_new_segment(CB(&cb), bytes, sizeof bytes);
        P(nvnCommandBufferBeginRecording)(&cb);
        for (int i = 0; i < 40; i++) P(nvnCommandBufferSetCopyRowStride)(&cb, 64), P(nvnCommandBufferSetPointSize)(&cb, 2.0f + i);
        P(nvnCommandBufferEndRecording)(&cb);
        EXPECT(k ? "a full list asks the game" : "a full list on the stack is lent memory", k, g_asked > 0);
        P(nvnCommandBufferFinalize)(&cb);
    }
}

// Read values back through the application's proc lookup. Recording only
// needs a small local command segment. Nothing is submitted to the GPU.
static void stored_queries(void) {
    NVNcommandBuffer cb;
    P(nvnCommandBufferInitialize)(&cb, &dev);
    EXPECT("getter callback starts null", 1, P(nvnCommandBufferGetMemoryCallback)(&cb) == NULL);
    P(nvnCommandBufferSetMemoryCallback)(&cb, mem_cb);
    EXPECT("getter callback follows setter", 1, P(nvnCommandBufferGetMemoryCallback)(&cb) == mem_cb);
    P(nvnCommandBufferSetMemoryCallback)(&cb, NULL);
    EXPECT("getter callback cleared", 1, P(nvnCommandBufferGetMemoryCallback)(&cb) == NULL);
    EXPECT("getter row starts tightly packed", 0, P(nvnCommandBufferGetCopyRowStride)(&cb));
    EXPECT("getter image starts tightly packed", 0, P(nvnCommandBufferGetCopyImageStride)(&cb));
    uint8_t bytes[1024];
    cmd_new_segment(CB(&cb), bytes, sizeof bytes);
    P(nvnCommandBufferBeginRecording)(&cb);
    P(nvnCommandBufferSetCopyRowStride)(&cb, 64);
    P(nvnCommandBufferSetCopyImageStride)(&cb, 512);
    EXPECT("getter row independent of image", 64, P(nvnCommandBufferGetCopyRowStride)(&cb));
    EXPECT("getter image independent of row", 512, P(nvnCommandBufferGetCopyImageStride)(&cb));
    P(nvnCommandBufferSetCopyRowStride)(&cb, 0);
    EXPECT("getter reset row", 0, P(nvnCommandBufferGetCopyRowStride)(&cb));
    EXPECT("getter image after row reset", 512, P(nvnCommandBufferGetCopyImageStride)(&cb));
    P(nvnCommandBufferEndRecording)(&cb);
    P(nvnCommandBufferFinalize)(&cb);

    NVNwindowBuilder wb;
    NVNwindow win;
    int handle;
    P(nvnWindowBuilderSetDevice)(&wb, &dev);
    P(nvnWindowBuilderSetDefaults)(&wb);
    EXPECT("getter default native window", 1, P(nvnWindowBuilderGetNativeWindow)(&wb) == NULL);
    EXPECT("getter default interval", 1, P(nvnWindowBuilderGetPresentInterval)(&wb));
    P(nvnWindowBuilderSetNativeWindow)(&wb, &handle);
    P(nvnWindowBuilderSetPresentInterval)(&wb, 2);
    EXPECT("getter native window builder", 1, P(nvnWindowBuilderGetNativeWindow)(&wb) == &handle);
    EXPECT("getter changed interval", 2, P(nvnWindowBuilderGetPresentInterval)(&wb));
    EXPECT("getter window init", 1, P(nvnWindowInitialize)(&win, &wb));
    P(nvnWindowBuilderSetDefaults)(&wb);
    EXPECT("getter retained window handle", 1, P(nvnWindowGetNativeWindow)(&win) == &handle);
    EXPECT("getter cleared builder handle", 1, P(nvnWindowBuilderGetNativeWindow)(&wb) == NULL);
    EXPECT("getter restored interval", 1, P(nvnWindowBuilderGetPresentInterval)(&wb));
}

// NVN2 keeps the caller's list until initialization. Read back through the
// same dispatch table as the game so a missing getter cannot pass as a zero.
// Use guest offsets as the oracle. This also checks builders populated directly
// by SDK accessors, including padding that SetDefaults leaves untouched.
static void program_builder_state(void) {
    void (*defaults)(void *) = proc("nvnProgramBuilderSetDefaults");
    void (*set_device)(void *, NVNdevice *) = proc("nvnProgramBuilderSetDevice");
    void (*shaders)(void *, int, const NVNshaderData *) = proc("nvnProgramBuilderSetShaders");
    NVNdevice *(*device)(const void *) = proc("nvnProgramBuilderGetDevice");
    const NVNshaderData *(*stages)(const void *) = proc("nvnProgramBuilderGetShaders");
    int (*count)(const void *) = proc("nvnProgramBuilderGetShaderCount");
    void (*set_sample)(void *, int) = proc("nvnProgramBuilderSetSampleShading");
    int (*sample)(const void *) = proc("nvnProgramBuilderGetSampleShading");
    void (*set_hashes)(void *, int, const void *) = proc("nvnProgramBuilderSetDebugDataHashes");
    const void *(*hashes)(const void *) = proc("nvnProgramBuilderGetDebugDataHashes");
    void (*set_maps)(void *, int, const NVNsubroutineLinkageMapPtr *) = proc("nvnProgramBuilderSetSubroutineLinkage");
    const NVNsubroutineLinkageMapPtr *(*maps)(const void *) = proc("nvnProgramBuilderGetSubroutineLinkage");
    int (*map_count)(const void *) = proc("nvnProgramBuilderGetSubroutineLinkageCount");
    void (*set_rt)(void *, int, const void *) = proc("nvnProgramBuilderSetRayTracingModules");
    const void *(*rt)(const void *) = proc("nvnProgramBuilderGetRayTracingModuleData");
    int (*rt_count)(const void *) = proc("nvnProgramBuilderGetRayTracingModuleCount");
    void (*set_trace)(void *, int) = proc("nvnProgramBuilderSetMaxTraceRecursionDepth");
    int (*trace)(const void *) = proc("nvnProgramBuilderGetMaxTraceRecursionDepth");
    void (*set_call)(void *, int) = proc("nvnProgramBuilderSetMaxCallableRecursionDepth");
    int (*call)(const void *) = proc("nvnProgramBuilderGetMaxCallableRecursionDepth");
    void (*set_flags)(void *, uint32_t) = proc("nvnProgramBuilderSetProgramRayTracingFlags");
    uint32_t (*flags)(const void *) = proc("nvnProgramBuilderGetProgramRayTracingFlags");
    NVNboolean (*init)(NVNprogram *, const void *) = proc("nvnProgramInitializeFromBuilder");
    uint64_t b[14], copy[14], hashes_in[4] = {1, 2, 3, 4}, modules[8] = {0};
    NVNsubroutineLinkageMapPtr links[] = {hashes_in, modules};
    NVNshaderData sd[3] = {0};
    memset(b, 0xa5, sizeof b);
    set_device(b, &dev);
    defaults(b);
    const uint64_t fill = 0xa5a5a5a5a5a5a5a5ull;
    EXPECT("builder prefix, device and end guard", 1, b[0] == fill && b[1] == (uintptr_t)&dev && b[2] == fill &&
        b[12] == (fill << 32) && b[13] == fill);
    EXPECT("defaults preserve field padding", 1, b[5] == (fill << 32) && b[7] == (fill << 32) && b[9] == (fill << 32));
    EXPECT("defaults reset all lists", 1, !(b[3] | b[4] | b[6] | b[8] | b[10]));
    EXPECT("default recursion depths", 1, b[11] == 0x200000002ull && trace(b) == 2 && call(b) == 2);
    set_sample(b, 2); set_hashes(b, 2, hashes_in); shaders(b, 3, sd);
    set_rt(b, 3, modules); set_maps(b, 2, links);
    set_trace(b, 7); set_call(b, 4); set_flags(b, 0x80000021u);
    EXPECT("sample mode and hash count are neighbors", 1, sample(b) == 2 && b[3] == 0x200000002ull);
    EXPECT("borrow debug hashes", 1, hashes(b) == hashes_in && b[4] == (uintptr_t)hashes_in);
    EXPECT("shader array at SDK offset", 1, (uint32_t)b[5] == 3 && b[6] == (uintptr_t)sd);
    EXPECT("borrow module list", 1, rt_count(b) == 3 && rt(b) == modules && (uint32_t)b[7] == 3 && b[8] == (uintptr_t)modules);
    EXPECT("borrow subroutine maps", 1, map_count(b) == 2 && maps(b) == links && (uint32_t)b[9] == 2 && b[10] == (uintptr_t)links);
    EXPECT("distinct recursion fields", 1, trace(b) == 7 && call(b) == 4 && b[11] == 0x400000007ull);
    EXPECT("preserve all flag bits", 1, flags(b) == 0x80000021u && b[12] == ((fill << 32) | 0x80000021u));
    memcpy(copy, b, sizeof b);
    defaults(b);
    EXPECT("reset builder retains only device", 1, device(b) == &dev && !count(b) && !stages(b) && !sample(b) &&
        !map_count(b) && !maps(b) && !rt_count(b) && !rt(b) && !hashes(b) && !flags(b) && trace(b) == 2 && call(b) == 2);
    EXPECT("reset does not affect copied builder", 1, maps(copy) == links && rt(copy) == modules && sample(copy) == 2);
    copy[5] = 1; copy[6] = (uintptr_t)(sd+1);
    EXPECT("read SDK-populated shader fields", 1, count(copy) == 1 && stages(copy) == sd+1);
    set_maps(copy, 0, NULL); set_rt(copy, 0, NULL); set_hashes(copy, 0, NULL);
    EXPECT("clear lists independently of scalar fields", 1, !maps(copy) && !rt(copy) && !hashes(copy) && sample(copy) == 2 && call(copy) == 4);
    NVNprogram program = {0};
    set_rt(b, 1, modules);
    EXPECT("unavailable RT cannot initialize an empty program", 0, init(&program, b));
    if (((prog_t *)&program)->magic) P(nvnProgramFinalize)(&program);
    defaults(b);
    set_maps(b, 1, links);
    EXPECT("linkage cannot initialize without stages", 0, init(&program, b));
    if (((prog_t *)&program)->magic) P(nvnProgramFinalize)(&program);
    defaults(b);
    set_rt(b, 1, NULL);
    EXPECT("missing modules fail before initialization", 0, init(&program, b));
    set_rt(b, -1, NULL);
    EXPECT("negative module count rejected", 0, init(&program, b));
    set_rt(b, 0, modules);
    set_maps(b, 1, NULL);
    EXPECT("missing linkage fails before initialization", 0, init(&program, b));
    set_maps(b, -1, NULL);
    EXPECT("negative linkage count rejected", 0, init(&program, b));
    set_maps(b, 0, links);
    shaders(b, 1, NULL);
    EXPECT("missing stages rejected", 0, init(&program, b));
    shaders(b, 7, sd);
    EXPECT("oversized stage list rejected", 0, init(&program, b));
    shaders(b, -1, sd);
    EXPECT("negative stage count rejected", 0, init(&program, b));
    shaders(b, 0, NULL);
    set_sample(b, 2);
    memset(&program, 0xa5, sizeof program);
    EXPECT("zero counts ignore unused pointers", 1, init(&program, b));
    EXPECT("sample mode retained on builder", 2, sample(b));
    P(nvnProgramFinalize)(&program);
    uint8_t guard[sizeof program - sizeof(prog_t)];
    memset(guard, 0xa5, sizeof guard);
    EXPECT("keep program writes within the host record", 1,
           !memcmp((uint8_t *)&program + sizeof(prog_t), guard, sizeof guard));
}

static void program_builder_queries(void) {
    struct { uint64_t low; prog_builder_t b; uint64_t high; } box = { .low = 17, .high = 29 };
    prog_builder_t other = {0};
    void (*defaults)(void *) = proc("nvnProgramBuilderSetDefaults");
    void (*device)(void *, NVNdevice *) = proc("nvnProgramBuilderSetDevice");
    void (*shaders)(void *, int, const NVNshaderData *) = proc("nvnProgramBuilderSetShaders");
    NVNdevice *(*get_device)(const void *) = proc("nvnProgramBuilderGetDevice");
    int (*count)(const void *) = proc("nvnProgramBuilderGetShaderCount");
    const NVNshaderData *(*list)(const void *) = proc("nvnProgramBuilderGetShaders");
    NVNboolean (*init)(NVNprogram *, const void *) = proc("nvnProgramInitializeFromBuilder");
    uint32_t code[2] = {7, 11}, ctl[0xd8 / 4] = {0x98761234, 0xc9};
    ctl[0x30 / 4] = sizeof ctl; ctl[0x44 / 4] = sizeof code[0];
    NVNshaderData stages[] = {{(uintptr_t)code, ctl}, {(uintptr_t)(code + 1), ctl}};
    device(&box.b, &dev);
    defaults(&box.b); defaults(&other);
    EXPECT("program defaults retain device", 1, get_device(&box.b) == &dev);
    EXPECT("empty builder has no stages", 1, !count(&box.b) && !list(&box.b));
    shaders(&box.b, 2, stages);
    shaders(&other, 1, stages + 1);
    EXPECT("program shader count", 2, count(&box.b));
    EXPECT("program stage pointer borrowed", 1, list(&box.b) == stages);
    EXPECT("independent stage subrange", 1, count(&other) == 1 && list(&other) == stages + 1);
    stages[0].data = stages[1].data;
    shaders(&box.b, 1, stages);
    EXPECT("replacement list and count", 1, count(&box.b) == 1 && list(&box.b) == stages);
    NVNprogram program;
    EXPECT("initialize from current list", 1, init(&program, &box.b));
    defaults(&box.b);
    EXPECT("reset clears only this list", 1, !count(&box.b) && !list(&box.b) && list(&other) == stages + 1);
    EXPECT("program device survives second reset", 1, get_device(&box.b) == &dev);
    memset(stages, 0, sizeof stages);
    prog_t *p = (prog_t *)&program;
    EXPECT("program retained latest stage", 1, p->nstage == 1 && p->sd[0].data == (uintptr_t)(code + 1));
    EXPECT("builder guards", 1, box.low == 17 && box.high == 29);
    P(nvnProgramFinalize)(&program);
}

static void dlss_queries(void) {
    struct { uint64_t lo, data[24], hi; } builder, params;
    memset(&builder, 0xa5, sizeof builder);
    memset(&params, 0xa5, sizeof params);
    void *b = builder.data, *p = params.data;
    NVNtexturePool pool = {0};
    int ids[32], result[34], zero[32] = {0};
    char storage[8];
#define NET(name, ret, ...) ((ret (*)(__VA_ARGS__))proc("nvnDlssNetworkBuilder" #name))
#define PARAM(name, ret, ...) ((ret (*)(__VA_ARGS__))proc("nvnDlssParameters" #name))
    NET(SetDevice, void, void *, NVNdevice *)(b, &dev);
    NET(SetDefaults, void, void *)(b);
    EXPECT("network device retained", 1, NET(GetDevice, NVNdevice *, const void *)(b) == &dev);
    EXPECT("one evaluation entry by default", 1, NET(GetMaxEvaluationEntries, int, const void *)(b));
    for (int i = 0; i < 32; i++) ids[i] = 300 + 3 * i;
    NET(SetTextureIDs, void, void *, const NVNtexturePool *, const int *)(b, &pool, ids);
    memset(ids, 0, sizeof ids);
    memset(result, 0, sizeof result);
    NET(GetTextureIDs, void, const void *, int *)(b, result + 1);
    EXPECT("texture ID bounds", 1, !result[0] && !result[33]);
    int copied = 0;
    for (int i = 0; i < 32; i++) copied += result[i+1] == 300 + 3 * i;
    EXPECT("network owns all texture IDs", 32, copied);
    EXPECT("network borrows texture pool", 1, NET(GetTexturePool, const NVNtexturePool *, const void *)(b) == &pool);
    NET(SetStorage, void, void *, void *, size_t)(b, storage, 0x100000010ULL);
    NET(SetFlags, void, void *, uint32_t)(b, 0x80000002u);
    NET(SetMethod, void, void *, int)(b, 1);
    NET(SetPreset, void, void *, int)(b, 3);
    NET(SetMaxEvaluationEntries, void, void *, int)(b, 4);
    NET(SetOutputResolution, void, void *, int, int)(b, 1920, 1080);
    int x = -1, y = -1;
    NET(GetOutputResolution, void, const void *, int *, int *)(b, &x, &y);
    EXPECT("network output", 1, x == 1920 && y == 1080);
    EXPECT("network flags", 0x80000002u, NET(GetFlags, uint32_t, const void *)(b));
    EXPECT("network method", 1, NET(GetMethod, int, const void *)(b));
    EXPECT("network preset", 3, NET(GetPreset, int, const void *)(b));
    EXPECT("evaluation entries", 4, NET(GetMaxEvaluationEntries, int, const void *)(b));
    EXPECT("network memory", 1, NET(GetMemory, void *, const void *)(b) == storage);
    EXPECT("supplied network memory size", 0x100000010ULL, NET(GetMemorySize, size_t, const void *)(b));
    NET(SetDefaults, void, void *)(b);
    NET(GetTextureIDs, void, const void *, int *)(b, result + 1);
    EXPECT("reset clears texture IDs", 0, memcmp(result+1, zero, sizeof zero));
    EXPECT("reset clears borrowed pointers", 1, !NET(GetTexturePool, const NVNtexturePool *, const void *)(b) &&
           !NET(GetMemory, void *, const void *)(b) && !NET(GetMemorySize, size_t, const void *)(b));
    EXPECT("network reset retains device", 1, NET(GetDevice, NVNdevice *, const void *)(b) == &dev);

    PARAM(SetDefaults, void, void *)(p);
    const char *pairs[] = {"InputSubrectangleSize", "InputColorSubrectangleBase", "DepthSubrectangleBase",
        "MotionVectorSubrectangleBase", "OutputSubrectangleBase", "BiasCurrentColorSubrectangleBase"};
    for (int i = 0; i < 6; i++) {
        char name[96];
        snprintf(name, sizeof name, "nvnDlssParametersSet%s", pairs[i]);
        void (*set)(void *, int, int) = proc(name);
        set(p, i+10, i+20);
    }
    for (int i = 0; i < 6; i++) {
        char name[96];
        snprintf(name, sizeof name, "nvnDlssParametersGet%s", pairs[i]);
        void (*get)(const void *, int *, int *) = proc(name);
        get(p, &x, &y);
        EXPECT(pairs[i], 1, x == i+10 && y == i+20);
    }
    PARAM(GetInputSubrectangleSize, void, const void *, int *, int *)(p, &x, &x);
    EXPECT("height written last", 20, x);
    float a = 0, c = 0;
    PARAM(SetMotionVectorScale, void, void *, float, float)(p, -4, 8);
    PARAM(SetJitterOffset, void, void *, float, float)(p, 0.125f, -0.5f);
    PARAM(SetPreExposure, void, void *, float)(p, 0.75f);
    PARAM(SetEvaluationIndex, void, void *, int)(p, 3);
    PARAM(SetHistoryReset, void, void *, uint32_t)(p, 0x101);
    PARAM(GetMotionVectorScale, void, const void *, float *, float *)(p, &a, &c);
    EXPECT("motion vector scale", 1, a == -4 && c == 8);
    PARAM(GetJitterOffset, void, const void *, float *, float *)(p, &a, &c);
    EXPECT("jitter offset", 1, a == 0.125f && c == -0.5f);
    EXPECT("pre-exposure float result", 1, PARAM(GetPreExposure, float, const void *)(p) == 0.75f);
    EXPECT("evaluation index", 3, PARAM(GetEvaluationIndex, int, const void *)(p));
    EXPECT("reset byte set", 1, PARAM(GetHistoryReset, NVNboolean, const void *)(p));
    PARAM(SetHistoryReset, void, void *, uint32_t)(p, 0x100);
    EXPECT("reset ignores high bits", 0, PARAM(GetHistoryReset, NVNboolean, const void *)(p));
    PARAM(SetDefaults, void, void *)(p);
    PARAM(GetMotionVectorScale, void, const void *, float *, float *)(p, &a, &c);
    EXPECT("motion vector default", 1, a == 1 && c == 1);
    EXPECT("pre-exposure default", 1, PARAM(GetPreExposure, float, const void *)(p) == 1);
    EXPECT("evaluation index default", 0, PARAM(GetEvaluationIndex, int, const void *)(p));
    const uint64_t guard = 0xa5a5a5a5a5a5a5a5ULL;
    EXPECT("network and parameter bounds", 1, builder.lo == guard && builder.hi == guard && params.lo == guard && params.hi == guard);
#undef NET
#undef PARAM
}

static void device_handle_queries(void) {
    int (*flags)(const NVNdevice *) = proc("nvnDeviceGetFlags");
    uint64_t (*handle)(const NVNdevice *, NVNbufferAddress, size_t) = proc("nvnDeviceGetUniformBufferHandle");
    NVNdeviceBuilder builder;
    NVNdevice second;
    P(nvnDeviceBuilderSetDefaults)(&builder);
    P(nvnDeviceBuilderSetFlags)(&builder, 0x20010);
    EXPECT("second device", 1, P(nvnDeviceInitialize)(&second, &builder));
    P(nvnDeviceBuilderSetFlags)(&builder, 0);
    EXPECT("flags belong to initialized device", 0x20010, flags(&second));
    EXPECT("independent device flags", 0, flags(&dev));
    P(nvnDeviceFinalize)(&second);
    EXPECT("Switch 2 device with ray tracing", 1, !!device_wants_ray_tracing(0x220, 1));
    EXPECT("Ocarina of Time's flags: none", 0, !!device_wants_ray_tracing(0x20, 1));
    EXPECT("the bit on a Switch 1 device: none", 0, !!device_wants_ray_tracing(0x220, 0));
    EXPECT("Mario Kart World's flags: the Switch 2's tile order", 1, !!device_gob_switch2(0, 1));
    EXPECT("Metroid Prime 4's flags: the Switch 1's, its textures are the Switch version's", 0, !!device_gob_switch2(0x10000, 1));
    EXPECT("a Switch 1 device: the Switch 1's", 0, !!device_gob_switch2(0, 0));

    const NVNbufferAddress address = 0x123456789ab00ULL;
    EXPECT("empty range preserves address", 0x123456789ab0ULL, handle(&dev, address, 0));
    EXPECT("one byte takes one unit", 0x323456789ab0ULL, handle(&dev, address, 1));
    EXPECT("one aligned unit", 0x323456789ab0ULL, handle(&dev, address, 16));
    EXPECT("one byte past a unit", 0x523456789ab0ULL, handle(&dev, address, 17));
    EXPECT("64 KiB uniform block", 0x0200123456789ab0ULL, handle(&dev, address, 65536));
    EXPECT("last representable unit", 0xffffffffffffffffULL, handle(&dev, 0x1fffffffffff0ULL, 0x7ffff0));
    EXPECT("address discards low bits", 0x200000000001ULL, handle(&dev, 31, 1));
}

#include "gpu/nvn_capture.h"
typedef struct { uint64_t from, to, length; int hits; } push_reloc;
static int move_push(void *ctx, uint64_t *field, uint64_t len, int writable) {
    push_reloc *r = ctx;
    if (writable || r->from != *field || len != r->length) return 0;
    r->hits++;
    *field = r->to;
    return 1;
}
static void deferred_constants(void) {
    typedef void (*push_fn)(NVNcommandBuffer *, int, size_t, size_t, const void *);
    push_fn graphics = proc("nvnCommandBufferPushGraphicsConstantsDeferred");
    push_fn compute = proc("nvnCommandBufferPushComputeConstantsDeferred");
    push_fn immediate = proc("nvnCommandBufferPushGraphicsConstants");
    NVNcommandBuffer cb;
    uint64_t storage[128] = {0};
    P(nvnCommandBufferInitialize)(&cb, &dev);
    cmd_new_segment(CB(&cb), (uint8_t *)storage, sizeof storage);
    P(nvnCommandBufferBeginRecording)(&cb);
    uint32_t src[2] = {11, 12}, cs = 13, relocated[] = {44, 45};
    immediate(&cb, 5, 244, 8, src);
    graphics(&cb, 5, 248, 8, src);
    compute(&cb, 1, 252, 4, &cs);
    graphics(&cb, 5, 252, 8, src);
    graphics(&cb, 8, 0, 4, src);
    compute(&cb, 8, 0, 4, &cs);
    compute(&cb, 0, 0, 0, &cs);
    compute(&cb, 0, 0, 4, NULL);
    uint8_t *start = (uint8_t *)P(nvnCommandBufferEndRecording)(&cb);
    src[0] = 22; src[1] = 23; cs = 24;
    nvn_push values = {0};
    const cap_ops visitor = {.addr = move_push};
    push_reloc relocation = {(uintptr_t)src, (uintptr_t)relocated, 8, 0};
    int count = 0;
    uint8_t *cursor = start;
    for (; count < 4; count++) {
        op_hdr h; memcpy(&h, cursor, sizeof h);
        if (h.op != OP_PUSH_CONST || h.size != 24) break;
        p_push_const *r = (p_push_const *)(cursor + 8);
        EXPECT("push record applies", 1, nvn_push_write(&values, r->compute, r->offset, r->data, r->size));
        if (!count) EXPECT("inline push contains no pointer", 1,
            cap_rec_fields(h.op, cursor+8, h.size, &visitor, &relocation) && !relocation.hits);
        if (count == 1) {
            EXPECT("capture rejects truncated push pointer", 0, cap_rec_fields(h.op, cursor+8, 16, &visitor, &relocation));
            EXPECT("capture relocates exact read range", 1,
                cap_rec_fields(h.op, cursor+8, h.size, &visitor, &relocation) && relocation.hits == 1);
        }
        cursor += h.size;
    }
    EXPECT("three valid pushes, no invalid records", 3, count);
    op_hdr end; memcpy(&end, cursor, sizeof end);
    EXPECT("push recording terminates", OP_END, end.op);
    uint32_t g[3], c;
    memcpy(g, values.graphics + 5*256 + 244, sizeof g);
    memcpy(&c, values.compute + 256 + 252, sizeof c);
    EXPECT("immediate value survives overlapping write", 11, g[0]);
    EXPECT("graphics reads at replay", 1, g[1] == 22 && g[2] == 23);
    EXPECT("compute reads independently at replay", 24, c);
    if (count == 3) {
        cs = 35;
        for (int i = 1; i <= 2; i++) {
            p_push_const *r = (p_push_const *)(start + i*24 + 8);
            EXPECT("resubmit deferred push", 1, nvn_push_write(&values, r->compute, r->offset, r->data, r->size));
        }
        EXPECT("relocated source used", 0, memcmp(values.graphics+5*256+248, relocated, 8));
        EXPECT("resubmit rereads compute", 0, memcmp(values.compute+256+252, &cs, 4));
    }
    const char *layout = cap_layout(), *tail = strstr(layout, "p_push_const ");
    const char *origin = strstr(layout, "p_viewports 392 ");
    EXPECT("capture current push format", 1, tail && cap_layout_matches(layout, strlen(layout)));
    EXPECT("capture inline pushes", 1, tail && cap_layout_matches(layout, tail-layout));
    EXPECT("capture inline pushes before viewport origin", 1, origin && cap_layout_matches(layout, origin-layout));
    EXPECT("capture rejects a partial push layout", 0, cap_layout_matches(layout, strlen(layout)-1));
    struct { uint16_t compute, offset; uint32_t size; uint64_t src; } rec = {1, 252, 8 | NVN_PUSH_DEFERRED, (uintptr_t)src};
    EXPECT("capture rejects crossing a constant block", 0, cap_rec_fields(OP_PUSH_CONST, (uint8_t *)&rec, 24, &visitor, &relocation));
    rec.size = 4;
    EXPECT("capture rejects truncated inline bytes", 0, cap_rec_fields(OP_PUSH_CONST, (uint8_t *)&rec, 16, &visitor, &relocation));
    EXPECT("capture rejects a truncated header", 0, cap_rec_fields(OP_PUSH_CONST, (uint8_t *)&rec, 8, &visitor, &relocation));
    P(nvnCommandBufferFinalize)(&cb);
}

static void queue_builder_queries(void) {
    typedef NVNboolean (*query)(const NVNqueueBuilder *, uint32_t *);
    query get[] = {
        proc("nvnQueueBuilderGetCommandMemorySize"), proc("nvnQueueBuilderGetComputeMemorySize"),
        proc("nvnQueueBuilderGetControlMemorySize"), proc("nvnQueueBuilderGetCommandFlushThreshold"),
        proc("nvnQueueBuilderGetRayTracingMemorySize")
    };
    void (*set[])(NVNqueueBuilder *, size_t) = {
        P(nvnQueueBuilderSetCommandMemorySize), P(nvnQueueBuilderSetComputeMemorySize),
        P(nvnQueueBuilderSetControlMemorySize), P(nvnQueueBuilderSetCommandFlushThreshold)
    };
    void (*rt)(NVNqueueBuilder *, uint32_t) = proc("nvnQueueBuilderSetRayTracingMemorySize");
    NVNdevice *(*device)(const NVNqueueBuilder *) = proc("nvnQueueBuilderGetDevice");
    void (*set_priority)(NVNqueueBuilder *, int) = proc("nvnQueueBuilderSetQueuePriority");
    int (*priority)(const NVNqueueBuilder *) = proc("nvnQueueBuilderGetQueuePriority");
    int (*flags)(const NVNqueueBuilder *) = proc("nvnQueueBuilderGetFlags");
    void *(*memory)(const NVNqueueBuilder *) = proc("nvnQueueBuilderGetMemory");
    uint32_t (*size)(const NVNqueueBuilder *) = proc("nvnQueueBuilderGetMemorySize");
    struct { uint64_t left; NVNqueueBuilder b; uint64_t right; } box = {.left = 71, .right = 85};
    struct { uint32_t left, bytes, right; } out = {91, 0, 63};
    NVNqueueBuilder *b = &box.b;
    static uint8_t backing[64];
    P(nvnQueueBuilderSetDevice)(b, &dev);
    for (int pass = 0; pass < 2; pass++) {
        P(nvnQueueBuilderSetDefaults)(b);
        EXPECT("queue keeps device", 1, device(b) == &dev);
        EXPECT("queue priority default", 100, priority(b));
        EXPECT("queue flags reset", 0, flags(b));
        EXPECT("queue memory reset", 1, !memory(b) && !size(b));
        EXPECT("allocation includes default sizes", 0x54000, P(nvnQueueBuilderGetQueueMemorySize)(b));
        for (int i = 0; i < 5; i++) {
            out.bytes = UINT32_MAX;
            EXPECT("unset size query", 0, get[i](b, &out.bytes));
            EXPECT("unset size reads zero", 0, out.bytes);
            if (i < 4) set[i](b, 0); else rt(b, 0);
            out.bytes = UINT32_MAX;
            EXPECT("explicit zero size", 1, get[i](b, &out.bytes));
            EXPECT("zero size readback", 0, out.bytes);
            EXPECT("four byte size output", 1, out.left == 91 && out.right == 63);
        }
        EXPECT("no blocks requested", 0, P(nvnQueueBuilderGetQueueMemorySize)(b));
        set_priority(b, 47);
        P(nvnQueueBuilderSetFlags)(b, 5);
        P(nvnQueueBuilderSetQueueMemory)(b, backing, 0x100000040ull);
        for (int i = 0; i < 4; i++) set[i](b, 0x180000000ull + i);
        rt(b, 0x80000004u);
        for (int i = 0; i < 5; i++) {
            EXPECT("block present", 1, get[i](b, &out.bytes));
            EXPECT("block size low word", 0x80000000u + i, out.bytes);
        }
        EXPECT("wide allocation without ray backend", 0x180001000ull, P(nvnQueueBuilderGetQueueMemorySize)(b));
        EXPECT("priority retained", 47, priority(b));
        EXPECT("flags retained", 5, flags(b));
        EXPECT("queue backing retained", 1, memory(b) == backing && size(b) == sizeof backing);
        EXPECT("queue and size output guards", 1, box.left == 71 && box.right == 85 && out.left == 91 && out.right == 63);
    }
}

static void queue_primary(void) {
    void (*set)(NVNqueueBuilder *, NVNqueue *) = proc("nvnQueueBuilderSetPrimaryQueue");
    NVNqueue *(*get)(const NVNqueueBuilder *) = proc("nvnQueueBuilderGetPrimaryQueue");
    struct { NVNqueueBuilder b; uint64_t guard; } box = { .guard = 91 };
    NVNqueueBuilder *b = &box.b;
    _Alignas(8) NVNqueue a = {0}, other = {0};
    uint8_t backing[64];
    P(nvnQueueBuilderSetDevice)(b, &dev);
    P(nvnQueueBuilderSetDefaults)(b);
    EXPECT("no primary queue by default", 1, !get(b));
    set(b, &a);
    P(nvnQueueBuilderSetCommandMemorySize)(b, 0x10000);
    P(nvnQueueBuilderSetComputeMemorySize)(b, 0x20000);
    P(nvnQueueBuilderSetControlMemorySize)(b, 0x1000);
    P(nvnQueueBuilderSetCommandFlushThreshold)(b, 0x1234);
    P(nvnQueueBuilderSetQueueMemory)(b, backing, 0x31000);
    EXPECT("primary retained beside queue memory", 1, get(b) == &a);
    EXPECT("primary does not affect allocation", 0x31000, P(nvnQueueBuilderGetQueueMemorySize)(b));
    set(b, &other);
    EXPECT("replace primary queue", 1, get(b) == &other);
    EXPECT("queue storage independent", 1, QB(b)->mem == backing && QB(b)->mem_sz == 0x31000);
    EXPECT("queue flush independent", 0x1234, QB(b)->flush);
    set(b, NULL);
    EXPECT("detach primary queue", 1, !get(b));
    set(b, &a);
    P(nvnQueueBuilderSetDefaults)(b);
    EXPECT("defaults clear primary and preserve device", 1, !get(b) && QB(b)->dev == &dev);
    EXPECT("defaults clear backing", 1, !QB(b)->mem && !QB(b)->mem_sz && QB(b)->flush == 4096);
    EXPECT("queue builder guard", 91, box.guard);
    size_t (*used)(NVNqueue *) = proc("nvnQueueGetTotalRayTracingMemoryUsed");
    EXPECT("initialize two queues", 1, P(nvnQueueInitialize)(&a, b) && P(nvnQueueInitialize)(&other, b));
    // Distinguish per-queue accounting from the zero returned by an unimplemented slot.
    ((queue_t *)&a)->rt_used = 0x100000010ull;
    ((queue_t *)&other)->rt_used = 77;
    EXPECT("first queue usage", 0x100000010ull, used(&a));
    EXPECT("second queue usage", 77, used(&other));
    P(nvnQueueFinalize)(&a);
    EXPECT("reuse first queue", 1, P(nvnQueueInitialize)(&a, b));
    EXPECT("only reused queue resets usage", 1, !used(&a) && used(&other) == 77);
    P(nvnQueueFinalize)(&a);
    P(nvnQueueFinalize)(&other);
}

static void sample_queries(void) {
    void (*set)(NVNmultisampleState *, uint32_t) = proc("nvnMultisampleStateSetCoverageTruncationEnable");
    NVNboolean (*get)(const NVNmultisampleState *) = proc("nvnMultisampleStateGetCoverageTruncationEnable");
    void (*read_xy)(const NVNmultisampleState *, int, int, float *) = proc("nvnMultisampleStateGetSampleLocations");
    struct { uint8_t guard; NVNmultisampleState s; uint8_t end; } box;
    memset(&box, 0x6b, sizeof box);
    NVNmultisampleState *s = &box.s;
    P(nvnMultisampleStateSetDefaults)(s);
    float xy[32] = {0};
    read_xy(s, 0, 16, xy);
    int center = 0;
    for (int i = 0; i < 32; i++) center += xy[i] == 0.5f;
    EXPECT("all sample locations default to center", 32, center);
    EXPECT("coverage truncation disabled", 0, get(s));
    // All flags enabled together would also pass with swapped bit assignments.
    uint32_t mask;
#define MS_BIT(call, bit) do { \
        memset(s, 0, sizeof *s); call(s, 1); memcpy(&mask, s, sizeof mask); \
        EXPECT("multisample " #call, 1u << (bit), mask); \
    } while (0)
    MS_BIT(P(nvnMultisampleStateSetMultisampleEnable), 0);
    MS_BIT(P(nvnMultisampleStateSetAlphaToCoverageEnable), 1);
    MS_BIT(P(nvnMultisampleStateSetAlphaToCoverageDither), 2);
    MS_BIT(P(nvnMultisampleStateSetSampleLocationsEnable), 3);
    MS_BIT(P(nvnMultisampleStateSetSampleLocationsGridEnable), 4);
    MS_BIT(set, 5);
    MS_BIT(P(nvnMultisampleStateSetSamples), 8);
    MS_BIT(P(nvnMultisampleStateSetCoverageModulationMode), 13);
    MS_BIT(P(nvnMultisampleStateSetRasterSamples), 15);
    MS_BIT(P(nvnMultisampleStateSetCoverageToColorEnable), 20);
    MS_BIT(P(nvnMultisampleStateSetCoverageToColorOutput), 21);
#undef MS_BIT
    P(nvnMultisampleStateSetDefaults)(s);
    set(s, 0x101);
    EXPECT("coverage truncation low byte true", 1, get(s));
    set(s, 0x100);
    EXPECT("coverage truncation ignores upper bits", 0, get(s));
    set(s, 1);
    P(nvnMultisampleStateSetSamples)(s, 4);
    P(nvnMultisampleStateSetRasterSamples)(s, 16);
    P(nvnMultisampleStateSetCoverageModulationMode)(s, NVN_COVERAGE_MODULATION_MODE_ALPHA);
    P(nvnMultisampleStateSetCoverageToColorOutput)(s, 7);
    P(nvnMultisampleStateSetCoverageToColorEnable)(s, 1);
    P(nvnMultisampleStateSetAlphaToCoverageEnable)(s, 1);
    P(nvnMultisampleStateSetSampleLocationsGridEnable)(s, 1);
    P(nvnMultisampleStateSetSampleLocationsEnable)(s, 1);
    float values[] = {-0.1f, 1.5f, 0.03125f, 0.03124f, 0.27f, 0.84f};
    P(nvnMultisampleStateSetSampleLocations)(s, 13, 3, values);
    values[0] = 1.0f;
    uint32_t word; memcpy(&word, s, sizeof word);
    EXPECT("packed multisample controls", 0xf8443f, word);
    const uint8_t *raw = (const uint8_t *)s;
    EXPECT("packed sample nibbles", 1, raw[17]==0xf0 && raw[18]==0x01 && raw[19]==0xd4);
    EXPECT("truncation survives other changes", 1, get(s));
    EXPECT("sample count survives location write", 4, P(nvnMultisampleStateGetSamples)(s));
    EXPECT("raster sample count retained", 16, P(nvnMultisampleStateGetRasterSamples)(s));
    float out[10] = {-2, 0, 0, 0, 0, 0, 0, 0, 0, -3};
    read_xy(s, 12, 4, out+1);
    EXPECT("partial read protects both sides", 1, out[0]==-2 && out[9]==-3);
    EXPECT("first location untouched", 1, out[1]==0.5f && out[2]==0.5f);
    EXPECT("both axes clamp and copy", 1, out[3]==0 && out[4]==15/16.f);
    EXPECT("half step rounds upward", 1, out[5]==1/16.f && out[6]==0);
    EXPECT("last pair stored in XY order", 1, out[7]==4/16.f && out[8]==13/16.f);
    NVNmultisampleState saved = *s;
    P(nvnMultisampleStateSetSampleLocations)(s, -1, 1, values);
    P(nvnMultisampleStateSetSampleLocations)(s, 15, 2, values);
    P(nvnMultisampleStateSetSampleLocations)(s, 2, INT32_MAX, values);
    P(nvnMultisampleStateSetSampleLocations)(s, 0, 0, NULL);
    read_xy(s, 16, 1, out);
    read_xy(s, 1, -1, out);
    EXPECT("invalid ranges leave state and result", 1, !memcmp(&saved, s, sizeof saved) && out[0]==-2);
    NVNcommandBuffer cb;
    uint64_t storage[64] = {0};
    P(nvnCommandBufferInitialize)(&cb, &dev);
    cmd_new_segment(CB(&cb), (uint8_t *)storage, sizeof storage);
    P(nvnCommandBufferBeginRecording)(&cb);
    // Put distinct coordinates in the first eight positions that the replay takes.
    P(nvnMultisampleStateSetSampleLocations)(s, 5, 3, values);
    P(nvnCommandBufferBindMultisampleState)(&cb, s);
    P(nvnMultisampleStateSetSampleLocationsEnable)(s, 0);
    P(nvnCommandBufferBindMultisampleState)(&cb, s);
    uint8_t *start = (uint8_t *)P(nvnCommandBufferEndRecording)(&cb);
    P(nvnMultisampleStateSetDefaults)(s);
    op_hdr h; memcpy(&h, start, sizeof h);
    EXPECT("multisample bind with sample positions", 1, h.op == OP_BIND_STATE && h.size == 32);
    p_bind_state *record = (p_bind_state *)(start + 8);
    const ms_st expected = {1,4,1,1,16,2,1,7,1,1};
    EXPECT("multisample snapshot matches replay layout", 1, record->kind==3 && !memcmp(&expected, record->bytes, sizeof expected));
    const uint8_t pos[] = {0x88,0x88,0x88,0x88,0x88,0xff,0x01,0xd4};
    EXPECT("multisample snapshot keeps the first eight positions", 0, memcmp(record->bytes + sizeof expected, pos, sizeof pos));
    memcpy(&h, start + 32, sizeof h);
    EXPECT("multisample bind without sample positions", 1, h.op == OP_BIND_STATE && h.size == 24);
    P(nvnCommandBufferFinalize)(&cb);
    read_xy(s, 15, 1, out);
    EXPECT("reset clears truncation and positions", 1, !get(s) && out[0]==0.5f && out[1]==0.5f);
    EXPECT("multisample object guards", 1, box.guard==0x6b && box.end==0x6b);
}

static void nvn2_records(void) {
    uint64_t builder[33] = {0}, network[256] = {0}, params[32] = {0};
    void (*defaults)(void *) = proc("nvnDlssNetworkBuilderSetDefaults");
    void (*size)(void *, int, int) = proc("nvnDlssNetworkBuilderSetOutputResolution");
    void (*flags)(void *, uint32_t) = proc("nvnDlssNetworkBuilderSetFlags");
    NVNboolean (*init)(void *, const void *) = proc("nvnDlssNetworkInitialize");
    void (*finalize)(void *) = proc("nvnDlssNetworkFinalize");
    void (*clear)(void *) = proc("nvnDlssParametersSetDefaults");
    void (*input)(void *, int, int) = proc("nvnDlssParametersSetInputSubrectangleSize");
    void (*jitter)(void *, float, float) = proc("nvnDlssParametersSetJitterOffset");
    void (*color)(void *, const NVNtexture *, const NVNtextureView *) = proc("nvnDlssParametersSetInputColor");
    void (*exposure)(void *, float) = proc("nvnDlssParametersSetPreExposure");
    void (*reset)(void *, uint32_t) = proc("nvnDlssParametersSetHistoryReset");
    void (*eval)(NVNcommandBuffer *, const void *, const void *) = proc("nvnCommandBufferEvaluateDlss");
    void (*read_size)(const void *, int *, int *) = proc("nvnDlssNetworkBuilderGetOutputResolution");
    void (*read_jitter)(const void *, float *, float *) = proc("nvnDlssParametersGetJitterOffset");
    float (*read_exposure)(const void *) = proc("nvnDlssParametersGetPreExposure");
    defaults(builder);
    size(builder, 1440, 900); flags(builder, 5);
    int w = 0, h = 0;
    read_size(builder, &w, &h);
    EXPECT("network from configured builder", 1, init(network, builder));
    defaults(builder);
    tex_t texture = {.magic=MAGIC('T','E','X',0), .serial=57};
    clear(params);
    input(params, 960, 600); jitter(params, 0.25f, -0.375f); exposure(params, 0.5f);
    color(params, (const NVNtexture *)&texture, NULL);
    reset(params, 1);
    float x = 0, y = 0;
    read_jitter(params, &x, &y);
    float e = read_exposure(params);
    uint64_t memory[512] = {0};
    NVNcommandBuffer cb;
    P(nvnCommandBufferInitialize)(&cb, &dev);
    cmd_new_segment(CB(&cb), (uint8_t *)memory, sizeof memory);
    P(nvnCommandBufferBeginRecording)(&cb);
    eval(&cb, network, params);
    texture.serial = 89;
    clear(params);
    input(params, 720, 450);
    eval(&cb, network, params);
    finalize(network);
    size(builder, 1440, 900); flags(builder, 5);
    EXPECT("reuse the network address", 1, init(network, builder));
    eval(&cb, network, params);
    uint64_t first_id = 0;
    uint8_t *at = (uint8_t *)P(nvnCommandBufferEndRecording)(&cb);
    for (int i = 0; i < 3; i++) {
        op_hdr op; memcpy(&op, at, sizeof op);
        EXPECT("ordered evaluation records", OP_DLSS, op.op);
        if (op.op != OP_DLSS || op.size < 8 + sizeof(p_dlss)) break;
        const p_dlss *r = (const p_dlss *)(at + 8);
        EXPECT("network survives builder reset", 1, r->ow==1440 && r->oh==900 && r->flags==5 && r->net!=0);
        if (!i) first_id = r->net;
        EXPECT("new history only after initialize", i < 2, first_id == r->net);
        EXPECT("network output agrees with readback", 1, r->ow==w && r->oh==h);
        if (!i) {
            EXPECT("first evaluation snapshots texture", 1, r->tex[DLSS_COLOR] && r->tex[DLSS_COLOR]->serial==57);
            EXPECT("first evaluation retains inputs", 1, r->iw==960 && r->ih==600 && r->reset==1);
            EXPECT("jitter readback matches command", 1, x==0.25f && y==-0.375f && r->jitter[0]==x && r->jitter[1]==y);
            EXPECT("exposure readback matches command", 1, e==0.5f && r->pre_exposure==e);
        } else {
            EXPECT("second evaluation independent", 1, r->iw==720 && r->ih==450 && !r->tex[DLSS_COLOR] && !r->reset);
            EXPECT("second evaluation default inputs", 1, !r->jitter[0] && !r->jitter[1] && r->pre_exposure==1);
        }
        at += op.size;
    }
    P(nvnCommandBufferFinalize)(&cb);
    finalize(network);
}

#ifdef __ANDROID__
static void object_queries(void) {
    NVNcommandBuffer cb;
    EXPECT("query command buffer initialize", 1, P(nvnCommandBufferInitialize)(&cb, &dev));
    PFNNVNCOMMANDBUFFERGETMEMORYCALLBACKDATAPROC data = P(nvnCommandBufferGetMemoryCallbackData);
    EXPECT("callback data starts null", 1, data(&cb) == NULL);
    P(nvnCommandBufferSetMemoryCallbackData)(&cb, &dev);
    P(nvnCommandBufferSetMemoryCallback)(&cb, mem_cb);
    EXPECT("callback pointer survives function change", 1, data(&cb) == &dev);
    P(nvnCommandBufferSetMemoryCallbackData)(&cb, NULL);
    EXPECT("callback data cleared", 1, data(&cb) == NULL);
    P(nvnCommandBufferFinalize)(&cb);

    NVNmemoryPool *(*storage)(const NVNeventBuilder *, int64_t *) = proc("nvnEventBuilderGetStorage");
    NVNeventBuilder event;
    struct { int64_t pre, off, post; } range = { 8, -1, 19 };
    P(nvnEventBuilderSetDefaults)(&event);
    EXPECT("no event allocation", 1, storage(&event, &range.off) == NULL && range.off == 0);
    P(nvnEventBuilderSetStorage)(&event, &g_cmdpool, 0x1000000a4LL);
    EXPECT("event pool pointer", 1, storage(&event, &range.off) == &g_cmdpool);
    EXPECT("full event offset", 0x1000000a4LL, range.off);
    EXPECT("event offset guards", 1, range.pre == 8 && range.post == 19);

    NVNboolean (*layout)(const NVNtextureBuilder *, NVNpackagedTextureLayout *) = proc("nvnTextureBuilderGetPackagedTextureLayout");
    NVNtextureBuilder b;
    NVNpackagedTextureLayout in = {0}, out;
    P(nvnTextureBuilderSetDevice)(&b, &dev);
    P(nvnTextureBuilderSetDefaults)(&b);
    EXPECT("GL texture name defaults to zero", 0, P(nvnTextureBuilderGetGLTextureName)(&b));
    P(nvnTextureBuilderSetGLTextureName)(&b, 0x80000001u);
    P(nvnTextureBuilderSetSwizzle)(&b, 5, 4, 1, 0);
    NVNtextureBuilder saved = b;
    P(nvnTextureBuilderSetGLTextureName)(&b, 0xffffffffu);
    EXPECT("GL texture name full word", 0xffffffffu, P(nvnTextureBuilderGetGLTextureName)(&b));
    P(nvnTextureBuilderSetDefaults)(&b);
    EXPECT("GL texture name reset", 0, P(nvnTextureBuilderGetGLTextureName)(&b));
    EXPECT("texture builder device retained", 1, P(nvnTextureBuilderGetDevice)(&b) == &dev);
    EXPECT("copied GL name after swizzle", 0x80000001u, P(nvnTextureBuilderGetGLTextureName)(&saved));
    {
        int (*builder_raw)(const NVNtextureBuilder *) = proc("nvnTextureBuilderGetRawStorageClass");
        int (*texture_raw)(const NVNtexture *) = proc("nvnTextureGetRawStorageClass");
        NVNtextureBuilder local = b;
        tex_t live = {0};
        const struct { NVNformat format; int raw; } cases[] = {
            {NVN_FORMAT_NONE, 0}, {NVN_FORMAT_RGBA8, 2}, {NVN_FORMAT_DEPTH32F, 2},
            {NVN_FORMAT_STENCIL8, 3}, {NVN_FORMAT_DEPTH16, 3}, {NVN_FORMAT_DEPTH24, 4},
            {NVN_FORMAT_DEPTH24_STENCIL8, 4}, {NVN_FORMAT_DEPTH32F_STENCIL8, 5},
        };
        for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
            P(nvnTextureBuilderSetFormat)(&local, cases[i].format);
            live.d.format = cases[i].format;
            EXPECT("builder raw class", cases[i].raw, builder_raw(&local));
            EXPECT("texture raw class", cases[i].raw, texture_raw((const NVNtexture *)&live));
        }
        P(nvnTextureBuilderSetFlags)(&local, NVN_TEXTURE_FLAGS_LINEAR);
        live.d.flags = NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET;
        EXPECT("linear builder raw class", 1, builder_raw(&local));
        EXPECT("linear target raw class", 1, texture_raw((const NVNtexture *)&live));
        P(nvnTextureBuilderSetDefaults)(&local);
        EXPECT("reset raw class", 0, builder_raw(&local));
    }
    const uint32_t src[] = {0, 0, 0xabcdef51, 0xffffffff, 0};
    const uint32_t expected[] = {0, 0, 0xf51, 0xfff, 0};
    for (int i = 0; i < 5; i++) {
        memset(&out, 0xa5, sizeof out);
        memcpy(in.layout, &src[i], 4);
        if (i) P(nvnTextureBuilderSetPackagedTextureLayout)(&b, i == 4 ? NULL : &in);
        memset(&in, 0xcc, sizeof in);
        EXPECT("layout presence", i > 0 && i < 4, layout(&b, &out));
        uint32_t words[2]; memcpy(words, out.layout, sizeof words);
        EXPECT("three layout fields", expected[i], words[0]);
        EXPECT("untouched layout tail", 0xa5a5a5a5u, words[1]);
    }

    NVNmultisampleState ms;
    P(nvnMultisampleStateSetDefaults)(&ms);
    const int samples[] = {0, 1, 2, 4, 8, 16};
    const int grid[6][2] = {{1,1}, {1,1}, {2,4}, {2,2}, {1,2}, {1,1}};
    int w, h;
    for (int i = 0; i < 6; i++) for (int j = 0; j < 6; j++) {
        P(nvnMultisampleStateSetSamples)(&ms, samples[i]);
        P(nvnMultisampleStateSetRasterSamples)(&ms, samples[j]);
        w = h = -1;
        P(nvnMultisampleStateGetSampleLocationsGrid)(&ms, &w, &h);
        const int *pair = grid[i > j ? i : j];
        EXPECT("sample grid width and height", 1, w == pair[0] && h == pair[1]);
    }
    P(nvnMultisampleStateSetRasterSamples)(&ms, 17);
    w = 11; h = 13;
    P(nvnMultisampleStateGetSampleLocationsGrid)(&ms, &w, &h);
    EXPECT("unsupported sample grid", 1, w == 11 && h == 13);
}

static void program_queries(void) {
    typedef size_t (*compute_bytes_fn)(const NVNprogram *);
    typedef int (*subtile_fn)(const NVNprogram *);
    compute_bytes_fn bytes = (compute_bytes_fn)proc("nvnProgramGetDeviceComputeMemorySize");
    subtile_fn tile = (subtile_fn)proc("nvnProgramGetSubtileSize");
    NVNprogram program = {0};
    EXPECT("program query initialize", 1, P(nvnProgramInitialize)(&program, &dev));
    EXPECT("unconfigured compute", 0, bytes(&program));
    EXPECT("unconfigured subtile", 0, tile(&program));

    // Each row replaces the last program snapshot. Nonmatching controls carry
    // plausible fields so scanning the wrong stage cannot silently pass.
    static const struct stage_case {
        int version, stage, mode, payload, fragment, first, second, memory, width;
    } cases[] = {
        {0xc9, 5, 1,     0, 1,    0,    0,   512, 32},
        {0xc9, 5, 1,   208, 1,    1,    0,   512, 24},
        {0xc9, 5, 1,   209, 1,    0,    1,   768,  6},
        {0xc9, 5, 1,   464, 1, 0x80, 0xff,   768, 24},
        {0xc9, 5, 1,   465, 1,    0, 0x80,  1024,  6},
        {0xc9, 5, 1, 65535, 0,    1,    1, 66048,  0},
        {0xc9, 5, 0,   209, 1,    1,    1,     0, 24},
        {0xc9, 5, 2,   465, 0,    1,    0,     0,  0},
        {0xc9, 6, 1,   464, 7,    1,    1,     0,  0},
        {   1, 5, 1,   209, 1,    1,    1,     0,  0},
        {   0, 5, 1,   209, 1,    1,    1,     0,  0},
        {0xc9, 5, 1, 0x1234,1,    0,    0,  5120, 32},
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        const struct stage_case *row = &cases[i];
        uint32_t ctl[2][0x880/4] = {0};
        NVNshaderData stages[6] = {0};
        for (int j = 0; j < 2; j++) {
            ctl[j][0] = 0x98761234;
            ctl[j][1] = row->version;
            if (row->version == 1) ctl[j][0x20/4] = sizeof ctl[j];
            else ctl[j][0x30/4] = 0xd8;
            uint8_t *c = (uint8_t *)ctl[j];
            c[0x56] = j ? row->stage : row->fragment;
            c[0x5f] = j ? 1 : row->first;
            c[0x60] = j ? 1 : row->second;
            // Unrelated fields must not select the mode or supply the payload size.
            c[0x70] = row->mode == 1 ? 0 : 1;
            c[0xb2] = c[0xb3] = 0xff;
            c[0xa8] = j ? row->mode : 1;
            c[0xba] = j ? row->payload & 255 : 255;
            c[0xbb] = j ? row->payload >> 8 : 255;
            if (row->version) stages[4+j].control = ctl[j];
        }
        EXPECT("publish six program entries", 1, P(nvnProgramSetShaders)(&program, 6, stages));
        memset(stages, 0, sizeof stages);
        memset(ctl, 0, sizeof ctl);
        EXPECT("compute from saved control", row->memory, bytes(&program));
        EXPECT("subtile from saved control", row->width, tile(&program));
    }
    P(nvnProgramFinalize)(&program);
    EXPECT("release compute snapshot", 0, bytes(&program));
    EXPECT("release fragment snapshot", 0, tile(&program));
}

static void control_sizes(void) {
    // Explicitly short, normal, unspecified and extended NVN2 layouts use the same key.
    const uint32_t lengths[] = {0xd0, 0xd8, 0, 0x338};
    NVNprogram p;
    P(nvnProgramInitialize)(&p, &dev);
    uint32_t ctl[0xd8 / 4] = {0x98761234, 0xc9};
    uint8_t *c = (uint8_t *)ctl;
    NVNshaderData sd = {0, ctl};
    uint8_t original[8];
    size_t (*bytes)(const NVNprogram *) = proc("nvnProgramGetDeviceComputeMemorySize");
    for (int i = 0; i < 4; i++) {
        ctl[0x30 / 4] = lengths[i];
        c[0x56] = 5; c[0xa8] = 1; c[0xba] = 209; c[0xcf] = 0x51;
        memset(c + 0xd0, 0xa7, 8);
        EXPECT("stage with declared length", 1, P(nvnProgramSetShaders)(&p, 1, &sd));
        uint32_t n;
        const uint8_t *saved = nvn_prog_ctl((prog_t *)&p, 0, &n);
        EXPECT("fixed snapshot layout", 1, saved && n == 0xd8 && !memcmp(c, saved, 0xd0));
        const uint8_t zeros[8] = {0};
        EXPECT("last eight bytes", 1, saved && !memcmp(saved + 0xd0, i ? c + 0xd0 : zeros, 8));
        uint8_t key[8];
        EXPECT("late key", 1, prog_key((prog_t *)&p, 0, key));
        if (!i) memcpy(original, key, 8);
        EXPECT("identity independent of length", 1, !memcmp(original, key, 8));
        EXPECT("compute survives short layout", 768, bytes(&p));
    }
    EXPECT("drop stage list", 1, P(nvnProgramSetShaders)(&p, 0, &sd));
    EXPECT("cleared stage list", 0, bytes(&p));
    P(nvnProgramFinalize)(&p);
}
#endif

#ifdef __ANDROID__
static void message_buffer(void) {
    void (*defaults)(void *) = proc("nvnDeviceMessageBufferSetDefaults");
    void (*device)(void *, NVNdevice *) = proc("nvnDeviceMessageBufferSetDevice");
    void (*storage)(void *, const NVNmemoryPool *, int, uint32_t) = proc("nvnDeviceMessageBufferSetStorage");
    void (*reset)(void *) = proc("nvnDeviceMessageBufferReset");
    void (*begin)(void *) = proc("nvnDeviceMessageBufferBeginMessages");
    void (*end)(void *) = proc("nvnDeviceMessageBufferEndMessages");
    uint64_t obj[7];
    memset(obj, 0x4d, sizeof obj);
    device(obj, &dev);
    defaults(obj);
    EXPECT("message defaults preserve device", 1, obj[0]==(uintptr_t)&dev);
    EXPECT("message storage and cursor cleared", 0, obj[1] | obj[2] | obj[3] | obj[4] | obj[5]);
    uint8_t mem[128];
    memset(mem, 0x55, sizeof mem);
    pool_t pool = {.mem = mem, .size = sizeof mem, .flags = NVN_MEMORY_POOL_FLAGS_CPU_CACHED};
    nvn_pool_note(&pool);
    const NVNmemoryPool *backing = (const NVNmemoryPool *)&pool;
    storage(obj, backing, 17, 96);
    EXPECT("message storage tuple", 1, obj[1]==(uintptr_t)&pool && obj[2]==((96ull<<32)|17));
    reset(obj);
    uint32_t header[3];
    memcpy(header, mem+17, sizeof header);
    EXPECT("reset writes cursor capacity and zero", 1, header[0]==12 && header[1]==96 && !header[2]);
    EXPECT("only message header touched", 1, mem[16]==0x55 && mem[29]==0x55);
    begin(obj);
    EXPECT("empty message iteration", 1, obj[3]==(uintptr_t)(mem+17) && obj[4]==((12ull<<32)|12));
    end(obj);
    EXPECT("end drops cursor only", 1, !obj[3] && !obj[4] && obj[1]==(uintptr_t)&pool);
    header[0] = 72;
    memcpy(mem+17, header, sizeof header);
    begin(obj);
    EXPECT("message limit uses first word", 1, obj[4]==((72ull<<32)|12));
    header[2] = 40;
    memcpy(mem+17, header, sizeof header);
    EXPECT("begin snapshots cursor limit", 1, obj[4]==((72ull<<32)|12));
    end(obj);
    begin(obj);
    EXPECT("nonzero third word has priority", 1, obj[4]==((40ull<<32)|12));
    end(obj);
    pool.flags = NVN_MEMORY_POOL_FLAGS_CPU_NO_ACCESS;
    reset(obj);
    begin(obj);
    EXPECT("no CPU access leaves backing untouched", 1, !obj[3] && !obj[4] && !memcmp(mem+17, header, sizeof header));
    pool.flags = 0;
    storage(obj, backing, 17, 11); reset(obj);
    storage(obj, backing, 17, 112); reset(obj);
    storage(obj, backing, -1, 32); reset(obj);
    EXPECT("message bounds reject bad ranges", 0, memcmp(mem+17, header, sizeof header));
    storage(obj, backing, 17, 96);
    nvn_pl_del(&pool);
    reset(obj);
    begin(obj);
    EXPECT("finalized message storage unavailable", 1, !obj[3] && !obj[4] && !memcmp(mem+17, header, sizeof header));
    defaults(obj);
    reset(obj);
    EXPECT("message object guard", 0x4d4d4d4d4d4d4d4dull, obj[6]);
}

#endif

// Check the field positions independently of the getters, including both ends of the block.
static void dirty_tile_queries(void) {
    uint32_t storage[34], expected[34], snapshot[34];
    memset(storage, 0xa5, sizeof storage);
    memcpy(expected, storage, sizeof storage);
    uint32_t *p = storage + 2, *ref = expected + 2;
    memset(ref, 0, 116);
    ref[22] = 1;
    ref[23] = ref[24] = 16;
#define TILE(name, ...) ((void (*)(__VA_ARGS__))proc("nvnDirtyTileMapParameters" #name))
#define SAME(label) EXPECT(label, 0, memcmp(storage, expected, sizeof expected))
    TILE(SetDefaults, void *)(p);
    SAME("tile defaults and guards");
    memcpy(snapshot, expected, sizeof expected);

    NVNtexture tex = {0};
    NVNtextureView view = {0};
    NVNcopyRegion region = {-5, 6, 7, 103, 211, 5}, original = region;
    const NVNtexture *t = &tex;
    const NVNtextureView *v = &view;
    TILE(SetTexture, void *, const NVNtexture *, const NVNtextureView *, const NVNcopyRegion *)(p, t, v, &region);
    memcpy(ref, &t, 8); memcpy(ref+2, &v, 8); memcpy(ref+4, &region, 24);
    memset(&region, 0, sizeof region);
    SAME("tile borrowed handles and copied region");
    TILE(SetInputs, void *, uint32_t, uint32_t, uint32_t, uint32_t)(p, 0xfedcba98, 0x80000001, 0x1234, 0x9abc);
    ref[25]=0xfedcba98; ref[10]=0x80000001; ref[23]=0x1234; ref[24]=0x9abc;
    SAME("tile input offsets");
    TILE(SetOutputs, void *, uint64_t, uint32_t, uint32_t, uint64_t)(p, 0xfedcba9876543210ull, 3, 4, 0xa112233445566778ull);
    ref[12]=0x76543210; ref[13]=0xfedcba98; ref[14]=3; ref[15]=4; ref[16]=0x45566778; ref[17]=0xa1122334;
    SAME("tile output widths");
    TILE(SetConstantColorTable, void *, uint64_t, uint32_t, uint32_t, uint64_t)(p, 0x8000000100000002ull, 9, 10, 0x9000000300000004ull);
    ref[18]=2; ref[19]=0x80000001; ref[11]=9; ref[22]=10; ref[20]=4; ref[21]=0x90000003;
    SAME("tile color table offsets");
    TILE(SetDepthStencilMask, void *, uint32_t, uint32_t)(p, 0x89abcdef, 0xffffffff);
    ref[26]=0x89abcdef; ref[27]=0xffffffff;
    SAME("tile masks retain all bits");
    TILE(SetExpandFootprint, void *, uint32_t, uint32_t, uint32_t, uint32_t)(p, 0x107, 0xffa9, 0xffff0080, 0xffffffff);
    ref[28]=0xff80a907;
    SAME("tile footprint uses four low bytes");

    // Read from independently constructed bytes, after resetting the original object.
    TILE(SetDefaults, void *)(p);
    EXPECT("tile reset after all fields", 0, memcmp(storage, snapshot, sizeof storage));
    memcpy(snapshot, expected, sizeof expected);
    for (unsigned m=0; m<16; ++m) {
        uint32_t a=5,b=5,c=5,d=5;
        uint64_t first=5,last=5;
#define OUT(bit, var) ((m & (bit)) ? &(var) : NULL)
        TILE(GetInputs, const void *, uint32_t *, uint32_t *, uint32_t *, uint32_t *)(ref, OUT(1,a), OUT(2,b), OUT(4,c), OUT(8,d));
        EXPECT("tile optional inputs", 1, a==(m&1?0xfedcba98u:5u) && b==(m&2?0x80000001u:5u) && c==(m&4?0x1234u:5u) && d==(m&8?0x9abcu:5u));
        b=c=5;
        TILE(GetOutputs, const void *, uint64_t *, uint32_t *, uint32_t *, uint64_t *)(ref, OUT(1,first), OUT(2,b), OUT(4,c), OUT(8,last));
        EXPECT("tile optional outputs", 1, first==(m&1?0xfedcba9876543210ull:5) && b==(m&2?3u:5u) && c==(m&4?4u:5u) && last==(m&8?0xa112233445566778ull:5));
        first=last=b=c=5;
        TILE(GetConstantColorTable, const void *, uint64_t *, uint32_t *, uint32_t *, uint64_t *)(ref, OUT(1,first), OUT(2,b), OUT(4,c), OUT(8,last));
        EXPECT("tile optional colors", 1, first==(m&1?0x8000000100000002ull:5) && b==(m&2?9u:5u) && c==(m&4?10u:5u) && last==(m&8?0x9000000300000004ull:5));
        uint8_t pad[8] = {0,0,0,0,0,1,2,3};
        TILE(GetExpandFootprint, const void *, uint8_t *, uint8_t *, uint8_t *, uint8_t *)(ref, OUT(1,pad[1]), OUT(2,pad[2]), OUT(4,pad[3]), OUT(8,pad[4]));
        uint8_t want[8] = {0, m&1?7:0, m&2?0xa9:0, m&4?0x80:0, m&8?0xff:0, 1, 2, 3};
        EXPECT("tile footprint byte guards", 0, memcmp(pad, want, sizeof pad));
        if (m<8) {
            const NVNtexture *rt = NULL;
            const NVNtextureView *rv = NULL;
            NVNcopyRegion rr = {0}, blank = {0};
            TILE(GetTexture, const void *, const NVNtexture **, const NVNtextureView **, NVNcopyRegion *)(ref, OUT(1,rt), OUT(2,rv), OUT(4,rr));
            EXPECT("tile optional texture outputs", 1, rt==(m&1?t:NULL) && rv==(m&2?v:NULL) && !memcmp(&rr, m&4?&original:&blank, sizeof rr));
        }
        if (m<4) {
            a=b=5;
            TILE(GetDepthStencilMask, const void *, uint32_t *, uint32_t *)(ref, OUT(1,a), OUT(2,b));
            EXPECT("tile optional masks", 1, a==(m&1?0x89abcdefu:5u) && b==(m&2?0xffffffffu:5u));
        }
#undef OUT
    }
    EXPECT("tile queries preserve copied object", 0, memcmp(snapshot, expected, sizeof expected));
#undef SAME
#undef TILE
}

int main(void) {
    // Call counts are opt-in (the uncounted trampolines unless DM_NVN_COUNT=1, hle_nvn.c nvn_counting); the Barrier and
    // unimplemented-function counts below read them. nvn_counting caches its answer at its first call, which comes later.
    setenv("DM_NVN_COUNT", "1", 1);
    // An empty DM_NVN_TSV (set but empty, as an `env NAME=` line or env.txt can leave it) must count as off: no counting
    // trampolines. nvn_counting caches its answer at its first call, so read it in a forked child.
    { pid_t p = fork();
      if (!p) { unsetenv("DM_NVN_COUNT"); setenv("DM_NVN_TSV", "", 1); _exit(nvn_counting() == 0 ? 0 : 1); }
      int st = -1; if (p > 0) waitpid(p, &st, 0);
      EXPECT("empty DM_NVN_TSV: call counts off", 0, WIFEXITED(st) ? WEXITSTATUS(st) : -1); }
    // Engine-native limiters have no FPS state page. Their launcher cap must
    // still pace presents and select the display-link rate in display mode.
    { win_t w={.interval=1};nvn_present_config(60,1);dm_fps_state=NULL;
      setenv("DM_FPS_TARGET","30",1);nvn_present_cap=-1;
      EXPECT("native 30 cap: display interval",2,present_itv(&w));
      EXPECT("native 30 cap: period ns",33333333,present_period(&w));
      EXPECT("native 30 cap: display-link target",30,nvn_game_fps());
      EXPECT("native cap does not enable frame-step stubs",0,nvn_fstep_on());
      setenv("DM_FPS_TARGET","60",1);nvn_present_cap=-1;
      EXPECT("native 60 cap: period ns",16666666,present_period(&w));
      EXPECT("native 60 cap: display-link target",60,nvn_game_fps());
      setenv("DM_FPS_TARGET","0",1);nvn_present_cap=-1;w.interval=2;
      EXPECT("no cap preserves display pacing",1,present_itv(&w));nvn_present_config(60,0);
      EXPECT("no cap preserves game pacing",2,present_itv(&w));
      _Alignas(8) uint8_t state[64]={0};float cap=60;memcpy(state,&cap,4);dm_fps_state=state;
      EXPECT("stub state takes precedence over env",60,nvn_fps_present_cap());
      *(uint32_t *)(state+4)=1;
      EXPECT("the state page's movie flag is the host's copy, not read for the cap",60,nvn_fps_present_cap());
      dm_fps_state=NULL;unsetenv("DM_FPS_TARGET");nvn_present_cap=-1;nvn_present_config(0,0);
    }
    // No frame step page and no engine limiter the host writes (a main the profile's
    // stubs or limiter rows do not know): nothing makes the game follow the cap, so
    // presentation keeps the game's own interval (Tears of the Kingdom 1.4.2 at 2x).
    { win_t w={.interval=2};nvn_present_config(60,0);dm_fps_state=NULL;nvn_engine_stub=0;
      setenv("DM_FPS_TARGET","60",1);nvn_present_cap=-1;
      EXPECT("no limiter: the 60 cap is not applied",0,nvn_fps_present_cap());
      EXPECT("no limiter: the game's present interval stays",2,present_itv(&w));
      setenv("DM_FPS_TARGET","30",1);nvn_present_cap=-1;w.interval=1;
      EXPECT("no limiter: the 30 cap is not applied",1,present_itv(&w));
      _Alignas(8) uint8_t state[64]={0};float cap=60;memcpy(state,&cap,4);dm_fps_state=state;
      EXPECT("a frame step page needs no limiter",60,nvn_fps_present_cap());
      dm_fps_state=NULL;unsetenv("DM_FPS_TARGET");nvn_present_cap=-1;nvn_engine_stub=1;nvn_present_config(0,0);
    }
    crash_install();   // the same SIGSEGV / SIGBUS handling as production (the page-fault hook is dispatched from within it)
    // 1. Bootstrap address lookup: bootstrap gets GetProcAddress, then uses it to get all the names
    PFNNVNBOOTSTRAPLOADERPROC boot = (PFNNVNBOOTSTRAPLOADERPROC)h_nvnBootstrapLoader;
    gpa = (PFNNVNDEVICEGETPROCADDRESSPROC)boot("nvnDeviceGetProcAddress");
    EXPECT("bootstrap GetProcAddress is non-null", 1, gpa != NULL);
    int nonnull = 0; for (unsigned i = 0; i < NVN_NFUNC; i++) nonnull += gpa(NULL, nvn_names[i]) != NULL;
    EXPECT("every name in the name table resolves (NVN_NFUNC)", NVN_NFUNC, nonnull);   // used to be hard-coded 523 and kept failing once the name table grew to 536
    EXPECT("unknown name resolves to null", 0, gpa(NULL, "nvnNoSuchFunction") != NULL);

    // 2. Device
    NVNdeviceBuilder db; P(nvnDeviceBuilderSetDefaults)(&db); P(nvnDeviceBuilderSetFlags)(&db, 0);
    EXPECT("DeviceInitialize succeeds", 1, P(nvnDeviceInitialize)(&dev, &db));
    scratch_lists();
    stored_queries();
    nvn2_records();
    sample_queries();
    queue_primary();
    queue_builder_queries();
    deferred_constants();
    device_handle_queries();
    dlss_queries();
    program_builder_queries();
    program_builder_state();
#ifdef __ANDROID__
    object_queries(); program_queries(); control_sizes();
    message_buffer();
#endif
    dirty_tile_queries();
    native_defaults(); builder_queries(); pool_access(); program_controls(); program_copies();
    int v; P(nvnDeviceGetInteger)(&dev, NVN_DEVICE_INFO_UNIFORM_BUFFER_ALIGNMENT, &v);
    EXPECT("uniform buffer alignment (256 measured on X1)", 256, v);
    P(nvnDeviceGetInteger)(&dev, NVN_DEVICE_INFO_TEXTURE_DESCRIPTOR_SIZE, &v); EXPECT("texture descriptor size (32)", 32, v);
    P(nvnDeviceGetInteger)(&dev, NVN_DEVICE_INFO_QUEUE_COMMAND_MEMORY_MIN_SIZE, &v); EXPECT("queue command memory minimum (65536)", 65536, v);
    // Precompiled shaders need not match the linked SDK: ASTRAL CHAIN (SDK 6.4)
    // ships GPU code 1.15. Advertise the translator's supported range even with no SDK.
    P(nvnDeviceGetInteger)(&dev, (NVNdeviceInfo)0x2E, &v); EXPECT("newest GPU code major", 1, v);
    P(nvnDeviceGetInteger)(&dev, (NVNdeviceInfo)0x30, &v); EXPECT("newest GPU code minor", 16, v);
    P(nvnDeviceGetInteger)(&dev, (NVNdeviceInfo)0x2F, &v); EXPECT("oldest GPU code major", 1, v);
    P(nvnDeviceGetInteger)(&dev, (NVNdeviceInfo)0x31, &v); EXPECT("oldest GPU code minor", 5, v);
    // The X1 driver's own constants past the measured table (SDK 19.3's sdk): Frostpunk sizes a 32-slot binding table per stage to min(separate textures, separate samplers) and clears that
    // many slots every frame, so 4096 samplers ran it past its end; the rest answered 0 with a red line before
    P(nvnDeviceGetInteger)(&dev, NVN_DEVICE_INFO_SEPARATE_TEXTURE_BINDINGS_PER_STAGE, &v); EXPECT("separate texture bindings per stage (128 measured on X1)", 128, v);
    P(nvnDeviceGetInteger)(&dev, NVN_DEVICE_INFO_SEPARATE_SAMPLER_BINDINGS_PER_STAGE, &v); EXPECT("separate sampler bindings per stage (32, the driver's)", 32, v);
    P(nvnDeviceGetInteger)(&dev, (NVNdeviceInfo)0x60, &v); EXPECT("X1 item 0x60 (65535, the driver's)", 65535, v);
    P(nvnDeviceGetInteger)(&dev, (NVNdeviceInfo)0x67, &v); EXPECT("X1 item 0x67, shader code alignment (256)", 256, v);
    P(nvnDeviceGetInteger)(&dev, (NVNdeviceInfo)0x68, &v); EXPECT("X1 item 0x68 (16383, the driver's last)", 16383, v);
    P(nvnDeviceGetInteger)(&dev, (NVNdeviceInfo)0x62, &v); EXPECT("X1 item 0x62 (32: the driver's table, the device's value read at init)", 32, v);
    v = -1; P(nvnDeviceGetInteger)(&dev, (NVNdeviceInfo)0x69, &v); EXPECT("X1 items past 0x68 answer 0", 0, v);
    // The Switch 2 table (NVN2's own constants: the newest seen, SDK 21.4.4's, as an older sdk's own switch answers its older versions through dm_sdk_nvn2_item): its GPU code range and Ampere's limits, the host's 16 vertex slots, and the run-time items
    EXPECT("NVN2: API 231.39", 231 * 100 + 39, g_devinfo2[0] * 100 + g_devinfo2[1]);
    EXPECT("NVN2: GPU code 201.0 to 201.20", 1, g_devinfo2[0x2E] == 201 && g_devinfo2[0x30] == 20 && g_devinfo2[0x2F] == 201 && g_devinfo2[0x31] == 0);
    EXPECT("NVN2: 1,024 compute threads, an unbounded dispatch width", 1, g_devinfo2[0x1F] == 1024 && g_devinfo2[0x20] == 2147483647);
    EXPECT("NVN2: the host's 16 vertex bindings and attributes, not Ampere's 32", 1, g_devinfo2[0x06] == 16 && g_devinfo2[0x0E] == 16);
    EXPECT("NVN2: the memory pool page size is read at run time", DEVINFO_RT, g_devinfo2[NVN_DEVICE_INFO_MEMORY_POOL_PAGE_SIZE]);
    EXPECT("NVN2: items up to 0xA9", 0xAA, (int)(sizeof g_devinfo2 / sizeof *g_devinfo2));

    {   // #872: renderer setup reads its builder back through the exported NVN ABI.
        NVNsamplerBuilder builders[2] = {0};
        for (int i = 0; i < 2; i++) P(nvnSamplerBuilderSetDefaults)(&builders[i]);
        const float border[4] = {-0.25f, 0.5f, 0.75f, 1.f};
        P(nvnSamplerBuilderSetLodBias)(&builders[0], -2.25f);
        P(nvnSamplerBuilderSetCompare)(&builders[0], NVN_COMPARE_MODE_COMPARE_R_TO_TEXTURE, NVN_COMPARE_FUNC_GEQUAL);
        P(nvnSamplerBuilderSetBorderColor)(&builders[0], border);
        P(nvnSamplerBuilderSetMaxAnisotropy)(&builders[0], 8.f);
        P(nvnSamplerBuilderSetReductionFilter)(&builders[0], NVN_SAMPLER_REDUCTION_MAX);
        // Query a changed builder, an independent default builder, then the
        // changed one after SetDefaults. Expected values do not read host state.
        for (int i = 0; i < 3; i++) {
            if (i == 2) P(nvnSamplerBuilderSetDefaults)(&builders[0]);
            const NVNsamplerBuilder *b = &builders[i == 1];
            NVNcompareMode mode = NVN_COMPARE_MODE_LARGE;
            NVNcompareFunc func = NVN_COMPARE_FUNC_LARGE;
            float color[6] = {13.f, 17.f, 19.f, 23.f, 29.f, 31.f};
            const float want[6] = {13.f, i ? 0.f : -0.25f, i ? 0.f : 0.5f, i ? 0.f : 0.75f, i ? 0.f : 1.f, 31.f};
            EXPECT("builder LOD bias returned in float register", 1, P(nvnSamplerBuilderGetLodBias)(b) == (i ? 0.f : -2.25f));
            P(nvnSamplerBuilderGetCompare)(b, &mode, &func);
            EXPECT("builder compare mode written to caller", i ? NVN_COMPARE_MODE_NONE : NVN_COMPARE_MODE_COMPARE_R_TO_TEXTURE, mode);
            EXPECT("builder compare function written to caller", i ? NVN_COMPARE_FUNC_LESS : NVN_COMPARE_FUNC_GEQUAL, func);
            P(nvnSamplerBuilderGetBorderColor)(b, color + 1);
            int equal = 1; for (int j = 0; j < 6; j++) if (color[j] != want[j]) equal = 0;
            EXPECT("builder border writes exactly four floats", 1, equal);
            EXPECT("builder anisotropy returned in float register", 1, P(nvnSamplerBuilderGetMaxAnisotropy)(b) == (i ? 1.f : 8.f));
            EXPECT("builder reduction returned as enum", i ? NVN_SAMPLER_REDUCTION_AVERAGE : NVN_SAMPLER_REDUCTION_MAX, P(nvnSamplerBuilderGetReductionFilter)(b));
        }
    }

    NVNsamplerBuilder sb; NVNsampler sampler;
    P(nvnSamplerBuilderSetDefaults)(&sb);
    {
        NVNsamplerBuilder b = {0};
        NVNsampler first, second;
        P(nvnSamplerBuilderSetDevice)(&b, &dev);
        P(nvnSamplerBuilderSetDefaults)(&b);
        P(nvnSamplerBuilderSetLodSnap)(&b, 0.25f);
        NVNsamplerBuilder copied = b;
        P(nvnSamplerBuilderSetLodSnap)(&b, 0.375f);
        EXPECT("LOD snap copied with builder", 1, P(nvnSamplerBuilderGetLodSnap)(&copied) == 0.25f);
        EXPECT("LOD snap updated independently", 1, P(nvnSamplerBuilderGetLodSnap)(&b) == 0.375f);
        P(nvnSamplerBuilderSetDefaults)(&b);
        EXPECT("LOD snap reset", 1, P(nvnSamplerBuilderGetLodSnap)(&b) == 0.f && P(nvnSamplerBuilderGetDevice)(&b) == &dev);

        uint32_t ui[4] = {0, 0x1000000, UINT32_MAX, 1}, out[6] = {17, 0, 0, 0, 0, 29};
        P(nvnSamplerBuilderSetReductionFilter)(&b, NVN_SAMPLER_REDUCTION_MAX);
        P(nvnSamplerBuilderSetBorderColorui)(&b, ui);
        P(nvnSamplerBuilderGetBorderColorui)(&b, out + 1);
        EXPECT("unsigned builder border", 1, out[0] == 17 && !memcmp(ui, out + 1, sizeof ui) && out[5] == 29);
        P(nvnSamplerInitialize)(&first, &b);
        ui[1]++;
        P(nvnSamplerBuilderSetBorderColorui)(&b, ui);
        P(nvnSamplerInitialize)(&second, &b);
        EXPECT("adjacent unsigned borders stay distinct", 0, P(nvnSamplerCompare)(&first, &second));
        P(nvnSamplerBuilderSetDefaults)(&b);
        P(nvnSamplerGetBorderColorui)(&second, out + 1);
        EXPECT("unsigned sampler border", 1, out[0] == 17 && !memcmp(ui, out + 1, sizeof ui) && out[5] == 29);
        EXPECT("border retains reduction", NVN_SAMPLER_REDUCTION_MAX, P(nvnSamplerGetReductionFilter)(&second));
        float f[4];
        P(nvnSamplerGetBorderColor)(&second, f);
        EXPECT("unsigned integer border alpha is numeric", 1, f[0] == 0.f && f[3] == 1.f);
        P(nvnSamplerFinalize)(&first); P(nvnSamplerFinalize)(&second);

        const int si[4] = {1, INT32_MIN, 1, -0x1000001};
        int result[6] = {31, 0, 0, 0, 0, 37};
        P(nvnSamplerBuilderSetBorderColori)(&b, si);
        P(nvnSamplerBuilderSetReductionFilter)(&b, NVN_SAMPLER_REDUCTION_MIN);
        P(nvnSamplerBuilderGetBorderColori)(&b, result + 1);
        EXPECT("signed builder border", 1, result[0] == 31 && !memcmp(si, result + 1, sizeof si) && result[5] == 37);
        P(nvnSamplerInitialize)(&first, &b);
        const float replacement[4] = {-0.5f, 0.25f, 0.75f, 1.f};
        P(nvnSamplerBuilderSetBorderColor)(&b, replacement);
        P(nvnSamplerBuilderGetBorderColor)(&b, f);
        EXPECT("float replaces integer border", 1, !memcmp(f, replacement, sizeof f));
        result[4] = 0;
        P(nvnSamplerGetBorderColori)(&first, result + 1);
        EXPECT("signed sampler border", 1, result[0] == 31 && !memcmp(si, result + 1, sizeof si) && result[5] == 37);
        P(nvnSamplerGetBorderColor)(&first, f);
        EXPECT("signed integer border RGB is numeric", 1, f[0] == 1.f && f[1] < 0.f && f[2] == 1.f && f[3] < 0.f);
        P(nvnSamplerFinalize)(&first);
    }
    {   // Games tell samplers apart by their bytes from 8 on: Super Mario Odyssey's sampler cache keys entries by a CRC-16 (polynomial 0xA001) of them alone (nvn_obj.h samp_t)
        NVNsampler s2;
        #define SAMP_CRC(s) crc16_a001((const uint8_t *)&(s) + 8, sizeof(NVNsampler) - 8)
        P(nvnSamplerBuilderSetDefaults)(&sb);
        memset(&sampler, 0xA5, sizeof sampler); memset(&s2, 0x5A, sizeof s2);   // object memory with different old bytes
        P(nvnSamplerInitialize)(&sampler, &sb); P(nvnSamplerInitialize)(&s2, &sb);
        EXPECT("equal samplers: equal bytes from 8 on", 1, !memcmp((const uint8_t *)&sampler + 8, (const uint8_t *)&s2 + 8, sizeof sampler - 8));
        uint16_t base = SAMP_CRC(s2);   // the same object for the base and the changes, so only the state differs
        P(nvnSamplerBuilderSetMinMagFilter)(&sb, NVN_MIN_FILTER_NEAREST, NVN_MAG_FILTER_NEAREST); P(nvnSamplerInitialize)(&s2, &sb);
        EXPECT("filter alone changes the bytes from 8 on", 1, SAMP_CRC(s2) != base);
        P(nvnSamplerBuilderSetDefaults)(&sb); P(nvnSamplerBuilderSetWrapMode)(&sb, NVN_WRAP_MODE_CLAMP_TO_EDGE, NVN_WRAP_MODE_MIRRORED_REPEAT, NVN_WRAP_MODE_REPEAT);
        P(nvnSamplerInitialize)(&s2, &sb);
        EXPECT("wrap alone changes the bytes from 8 on", 1, SAMP_CRC(s2) != base);
        #undef SAMP_CRC
        P(nvnSamplerFinalize)(&sampler); P(nvnSamplerFinalize)(&s2);
    }

    // 3. Memory pool: GPU address = the storage address given by the game
    static uint8_t poolmem[1 << 20] __attribute__((aligned(4096)));
    NVNmemoryPoolBuilder pb; NVNmemoryPool pool;
    P(nvnMemoryPoolBuilderSetDevice)(&pb, &dev); P(nvnMemoryPoolBuilderSetDefaults)(&pb);
    P(nvnMemoryPoolBuilderSetStorage)(&pb, poolmem, sizeof poolmem); P(nvnMemoryPoolBuilderSetFlags)(&pb, 0x24);
    EXPECT("MemoryPoolInitialize succeeds", 1, P(nvnMemoryPoolInitialize)(&pool, &pb));
    EXPECT("pool GPU address = storage address", (long long)(uintptr_t)poolmem, P(nvnMemoryPoolGetBufferAddress)(&pool));

    // Engines may retarget a ring buffer with raw stores instead of SetStorage.
    // These SDK offsets come from the guest writes reported in issue #723;
    // deliberately do not use buf_t or its offsets to construct the writes.
    {
        NVNbufferBuilder bb = {0};
        struct { uint64_t before; NVNbuffer buffer; uint64_t after; } guarded = {
            .before = UINT64_C(0x1122334455667788), .after = UINT64_C(0x8877665544332211)
        };
        NVNbuffer *buffer = &guarded.buffer;
        P(nvnBufferBuilderSetDevice)(&bb, &dev); P(nvnBufferBuilderSetDefaults)(&bb);
        P(nvnBufferBuilderSetStorage)(&bb, &pool, 0x100, 0x200);
        EXPECT("ring buffer initializes", 1, P(nvnBufferInitialize)(buffer, &bb));
        EXPECT("initial buffer address", (uintptr_t)poolmem + 0x100, P(nvnBufferGetAddress)(buffer));
        EXPECT("initial buffer size", 0x200, P(nvnBufferGetSize)(buffer));
        uint64_t initial_offset, initial_size;
        memcpy(&initial_offset, (uint8_t *)buffer + 0x18, 8);
        memcpy(&initial_size, (uint8_t *)buffer + 0x20, 8);
        EXPECT("initialized guest offset field", 0x100, initial_offset);
        EXPECT("initialized guest size field", 0x200, initial_size);
        const struct { uint64_t offset, size; } allocations[] = {{0x4000, 0x100}, {0x8000, 0x300}, {0, 0}};
        for (unsigned i = 0; i < sizeof allocations / sizeof allocations[0]; i++) {
            memcpy((uint8_t *)buffer + 0x18, &allocations[i].offset, 8);
            memcpy((uint8_t *)buffer + 0x20, &allocations[i].size, 8);
            EXPECT("guest ring store changes address", (uintptr_t)poolmem + allocations[i].offset, P(nvnBufferGetAddress)(buffer));
            EXPECT("guest ring store changes map", (uintptr_t)poolmem + allocations[i].offset, (uintptr_t)P(nvnBufferMap)(buffer));
            EXPECT("guest ring store changes offset", allocations[i].offset, P(nvnBufferGetMemoryOffset)(buffer));
            EXPECT("guest ring store changes size", allocations[i].size, P(nvnBufferGetSize)(buffer));
            EXPECT("guest ring store preserves pool", (uintptr_t)&pool, (uintptr_t)P(nvnBufferGetMemoryPool)(buffer));
        }
        EXPECT("ring stores preserve builder offset", 0x100, P(nvnBufferBuilderGetMemoryOffset)(&bb));
        EXPECT("ring stores preserve builder size", 0x200, P(nvnBufferBuilderGetSize)(&bb));
        P(nvnBufferFinalize)(buffer);
        EXPECT("buffer leaves preceding object intact", UINT64_C(0x1122334455667788), guarded.before);
        EXPECT("buffer leaves following object intact", UINT64_C(0x8877665544332211), guarded.after);

        static uint8_t private_mem[4096] __attribute__((aligned(4096)));
        NVNmemoryPoolBuilder private_pb = {0}; NVNmemoryPool private_pool;
        P(nvnMemoryPoolBuilderSetDevice)(&private_pb, &dev); P(nvnMemoryPoolBuilderSetDefaults)(&private_pb);
        P(nvnMemoryPoolBuilderSetStorage)(&private_pb, private_mem, sizeof private_mem);
        P(nvnMemoryPoolBuilderSetFlags)(&private_pb, NVN_MEMORY_POOL_FLAGS_CPU_NO_ACCESS | NVN_MEMORY_POOL_FLAGS_GPU_CACHED);
        EXPECT("GPU-only pool initializes", 1, P(nvnMemoryPoolInitialize)(&private_pool, &private_pb));
        P(nvnBufferBuilderSetStorage)(&bb, &private_pool, 0x100, 0x200);
        EXPECT("GPU-only buffer initializes", 1, P(nvnBufferInitialize)(buffer, &bb));
        uint64_t offset = 0x400, size = 0x80;
        memcpy((uint8_t *)buffer + 0x18, &offset, 8); memcpy((uint8_t *)buffer + 0x20, &size, 8);
        EXPECT("GPU-only retargeted address", (uintptr_t)private_mem + 0x400, P(nvnBufferGetAddress)(buffer));
        EXPECT("GPU-only retargeted size", 0x80, P(nvnBufferGetSize)(buffer));
        EXPECT("GPU-only buffer stays unmappable", 0, (uintptr_t)P(nvnBufferMap)(buffer));
        P(nvnBufferFinalize)(buffer); P(nvnMemoryPoolFinalize)(&private_pool);
    }

    // 4. Texture storage size (block-linear: GOB = 64 B × 8 rows; block height from the GOB count of "height × 1.5": ≥16→16, ≥8→8 ...)
    //    256×256 RGBA8: 1024 B per row = 16 GOBs; height 256 rows = 32 GOB rows, block height 16 GOBs → 2 blocks; 16×2×(512×16) = 262144
    size_t al; EXPECT("256x256 RGBA8 size", 262144, tex_size(NVN_FORMAT_RGBA8, 256, 256, 0, &al));
    EXPECT("block-linear alignment", 512, al);
    //    100×100 RGBA8: 400 B → 7 GOBs wide; height 100 → 13 GOB rows, ×1.5 = 150 rows = 19 GOBs → block height 16 → 1 block; 7×1×8192 = 57344
    EXPECT("100x100 RGBA8 size", 57344, tex_size(NVN_FORMAT_RGBA8, 100, 100, 0, NULL));
    //    128×128 DXT1: 32×32 blocks, 8 B/block → 256 B = 4 GOBs wide; 32 rows → ×1.5 = 48 rows = 6 GOBs → block height 4 → 4 GOB rows = 1 block; 4×1×2048 = 8192
    EXPECT("128x128 DXT1 size", 8192, tex_size(NVN_FORMAT_RGBA_DXT1, 128, 128, 0, NULL));
    //    LINEAR 100×100 RGBA8: row pitch 400 aligned to 32 = 416; 416×100 = 41600, aligned to 32
    EXPECT("linear 100x100 RGBA8 size", 41600, tex_size(NVN_FORMAT_RGBA8, 100, 100, NVN_TEXTURE_FLAGS_LINEAR, &al));
    EXPECT("linear alignment", 32, al);
    // A cube array's depth counts layer-faces, as in OpenGL: 12 = two cubes, the size of a 12-layer 2D array (it used to be read as 12 cubes, six times the storage)
    EXPECT("64x64 RGBA8 cube array of depth 12 = 2D array of 12 layers", tex_size3(NVN_TEXTURE_TARGET_2D_ARRAY, NVN_FORMAT_RGBA8, 64, 64, 12),
           tex_size3(NVN_TEXTURE_TARGET_CUBEMAP_ARRAY, NVN_FORMAT_RGBA8, 64, 64, 12));

    {
        NVNtextureBuilder tb;
        P(nvnTextureBuilderSetDefaults)(&tb);
        P(nvnTextureBuilderSetTarget)(&tb, NVN_TEXTURE_TARGET_2D_ARRAY);
        P(nvnTextureBuilderSetSize3D)(&tb, 64, 64, 4);
        P(nvnTextureBuilderSetFormat)(&tb, NVN_FORMAT_RGBA8);
        P(nvnTextureBuilderSetLevels)(&tb, 3);
        NVNtextureView view, other;
        P(nvnTextureViewSetDefaults)(&view);
        P(nvnTextureViewSetDefaults)(&other);
        EXPECT("two default views compare equal", 1, P(nvnTextureViewCompare)(&view, &other));
        P(nvnTextureViewSetLevels)(&view, 1, 1);
        P(nvnTextureViewSetLayers)(&view, 2, 1);
        EXPECT("different subresources compare unequal", 0, P(nvnTextureViewCompare)(&view, &other));
        P(nvnTextureViewSetLayers)(&other, 2, 1);
        P(nvnTextureViewSetLevels)(&other, 1, 1);
        EXPECT("equal views set in different order", 1, P(nvnTextureViewCompare)(&view, &other));
        P(nvnTextureViewSetFormat)(&other, NVN_FORMAT_RGBA8);
        EXPECT("explicit view format differs from inherited format", 0, P(nvnTextureViewCompare)(&view, &other));
        ptrdiff_t (*offset)(const NVNtextureBuilder *, const NVNtextureView *) =
            (ptrdiff_t (*)(const NVNtextureBuilder *, const NVNtextureView *))gpa(&dev, "nvnTextureBuilderGetViewOffset");
        const nvn_texdesc *desc = &((const tex_builder_t *)&tb)->d;
        nvn_texlayout layout;
        nvn_tex_layout(desc, &layout);
        EXPECT("builder whole texture starts at zero", 0, offset(&tb, NULL));
        EXPECT("builder mip and layer offset", nvn_tex_level_offset(desc, 1) + 2 * layout.layer_size, offset(&tb, &view));
    }

    // A channel change on the same storage must survive the game's descriptor
    // deduplication. Exercise the public builder/init/compare API, including
    // default versus explicitly specified identity channel selection.
    {
        NVNtextureBuilder tb; NVNtexture original = {0}, replacement = {0};
        P(nvnTextureBuilderSetDevice)(&tb, &dev); P(nvnTextureBuilderSetDefaults)(&tb);
        NVNtextureSwizzle swz[4] = {0};
        P(nvnTextureBuilderGetSwizzle)(&tb, &swz[0], &swz[1], &swz[2], &swz[3]);
        EXPECT("TextureBuilderGetSwizzle default identity", 1, swz[0] == 2 && swz[1] == 3 && swz[2] == 4 && swz[3] == 5);
        P(nvnTextureBuilderSetSize2D)(&tb, 4, 4);
        P(nvnTextureBuilderSetFormat)(&tb, NVN_FORMAT_R8);
        P(nvnTextureBuilderSetStorage)(&tb, &pool, 0);
        P(nvnTextureInitialize)(&original, &tb);
        P(nvnTextureBuilderSetSwizzle)(&tb, 2, 3, 4, 5);
        P(nvnTextureInitialize)(&replacement, &tb);
        EXPECT("TextureCompare implicit/explicit identity", 1, P(nvnTextureCompare)(&original, &replacement));
        P(nvnTextureFinalize)(&replacement);
        P(nvnTextureBuilderSetSwizzle)(&tb, 1, 1, 1, 2);
        P(nvnTextureBuilderGetSwizzle)(&tb, &swz[0], &swz[1], &swz[2], &swz[3]);
        EXPECT("TextureBuilderGetSwizzle reads what was set", 1, swz[0] == 1 && swz[1] == 1 && swz[2] == 1 && swz[3] == 2);
        P(nvnTextureInitialize)(&replacement, &tb);
        EXPECT("TextureCompare A8 channel replacement", 0, P(nvnTextureCompare)(&original, &replacement));
        EXPECT("TextureCompare channel replacement symmetric", 0, P(nvnTextureCompare)(&replacement, &original));
        P(nvnTextureFinalize)(&original); P(nvnTextureFinalize)(&replacement);
        P(nvnTextureBuilderSetFormat)(&tb, NVN_FORMAT_RGB10A2);
        P(nvnTextureBuilderSetSwizzle)(&tb, 2, 3, 4, 0);
        P(nvnTextureInitialize)(&original, &tb);
        P(nvnTextureBuilderSetSwizzle)(&tb, 2, 3, 4, 1);
        P(nvnTextureInitialize)(&replacement, &tb);
        EXPECT("TextureCompare capture alpha zero/one", 0, P(nvnTextureCompare)(&original, &replacement));
        EXPECT("TextureCompare same capture descriptor", 1, P(nvnTextureCompare)(&replacement, &replacement));
        P(nvnTextureFinalize)(&original); P(nvnTextureFinalize)(&replacement);
    }

    // Flushed ranges (nvn_flushed): a texture's storage flushed before its first use is filled from memory (tex_init_fill). Spans merge when they overlap or touch, and go with their pool
    {
        P(nvnMemoryPoolFlushMappedRange)(&pool, 0x1000, 0x100);
        EXPECT("flushed: the flushed range", 1, nvn_flushed(poolmem + 0x1000, 0x100));
        EXPECT("flushed: its last byte", 1, nvn_flushed(poolmem + 0x10ff, 1));
        EXPECT("flushed: a range ending at its start", 0, nvn_flushed(poolmem + 0xf00, 0x100));
        EXPECT("flushed: a range starting at its end", 0, nvn_flushed(poolmem + 0x1100, 0x100));
        P(nvnMemoryPoolFlushMappedRange)(&pool, 0x1100, 0x100);
        EXPECT("flushed: a touching flush merges (1 span)", 1, (long long)nvn_nfl);
        P(nvnMemoryPoolFlushMappedRange)(&pool, 0x3000, 0x10);
        EXPECT("flushed: a separate flush (2 spans)", 2, (long long)nvn_nfl);
        EXPECT("flushed: the gap between them", 0, nvn_flushed(poolmem + 0x1200, 0x1e00));
        P(nvnMemoryPoolFlushMappedRange)(&pool, 0x1080, 0x40);
        EXPECT("flushed: a flush inside a span (still 2)", 2, (long long)nvn_nfl);
        P(nvnMemoryPoolFlushMappedRange)(&pool, 0, 0x4000);
        EXPECT("flushed: a flush over both (1 span)", 1, (long long)nvn_nfl);
        nvn_fl_drop(poolmem + 0x1000, 0x1000);   // a pool inside the span: split
        EXPECT("flushed: a pool dropped from inside a span (2 spans)", 2, (long long)nvn_nfl);
        EXPECT("flushed: the dropped part", 0, nvn_flushed(poolmem + 0x1000, 0x1000));
        EXPECT("flushed: before it", 1, nvn_flushed(poolmem + 0xfff, 1));
        EXPECT("flushed: after it", 1, nvn_flushed(poolmem + 0x2000, 1));
        static uint8_t smem[0x2000] __attribute__((aligned(4096))); NVNmemoryPool sp;
        P(nvnMemoryPoolBuilderSetStorage)(&pb, smem, sizeof smem);
        P(nvnMemoryPoolInitialize)(&sp, &pb);
        P(nvnMemoryPoolFlushMappedRange)(&sp, 0x800, 0x800);
        EXPECT("flushed: a second pool's flush", 1, nvn_flushed(smem + 0x800, 1));
        P(nvnMemoryPoolFinalize)(&sp);
        EXPECT("flushed: gone with its pool", 0, nvn_flushed(smem, sizeof smem));
        nvn_fl_drop(poolmem, sizeof poolmem);
        EXPECT("flushed: the first pool's spans dropped", 0, (long long)nvn_nfl);
        P(nvnMemoryPoolBuilderSetStorage)(&pb, poolmem, sizeof poolmem);
    }

    // 5. Command buffer: record uniform updates / events / counters / buffer copies / nested calls, with memory in 256 B segments to force multi-segment linking
    NVNcommandBuffer cb; P(nvnCommandBufferInitialize)(&cb, &dev);
    NVNmemoryPoolBuilder cpb; P(nvnMemoryPoolBuilderSetDefaults)(&cpb); P(nvnMemoryPoolBuilderSetStorage)(&cpb, g_cmdmem, sizeof g_cmdmem);
    P(nvnMemoryPoolInitialize)(&g_cmdpool, &cpb);
    P(nvnCommandBufferSetMemoryCallback)(&cb, mem_cb); P(nvnCommandBufferSetMemoryCallbackData)(&cb, NULL);
    NVNeventBuilder eb; NVNevent ev; P(nvnEventBuilderSetDefaults)(&eb); P(nvnEventBuilderSetStorage)(&eb, &pool, 0x1000);
    P(nvnEventInitialize)(&ev, &eb);
    EXPECT("EventGetMemoryPool: the storage pool", 1, ((NVNmemoryPool *(*)(const NVNevent *))proc("nvnEventGetMemoryPool"))(&ev) == &pool);
    EXPECT("EventGetMemoryOffset: the storage offset", 0x1000, ((int64_t (*)(const NVNevent *))proc("nvnEventGetMemoryOffset"))(&ev));
    uint8_t *ub = poolmem + 0x2000, *cnt = poolmem + 0x3000, *src = poolmem + 0x4000, *dst = poolmem + 0x5000;
    for (int i = 0; i < 64; i++) src[i] = (uint8_t)(i * 3 + 1);
    uint32_t data[16];

    P(nvnCommandBufferBeginRecording)(&cb);
    EXPECT("recording", 1, P(nvnCommandBufferIsRecording)(&cb));
    for (int k = 0; k < 20; k++) {                        // 20 updates to different offsets of the same buffer, 64 B of data each
        for (int i = 0; i < 16; i++) data[i] = k * 100 + i;
        P(nvnCommandBufferUpdateUniformBuffer)(&cb, (NVNbufferAddress)ub, 4096, k * 64, 64, data);
        memset(data, 0xEE, sizeof data);                  // modify the original data after recording: the submit must use the values copied in at record time
    }
    P(nvnCommandBufferSignalEvent)(&cb, &ev, NVN_EVENT_SIGNAL_MODE_WRITE, NVN_EVENT_SIGNAL_LOCATION_BOTTOM, 0, 7);
    P(nvnCommandBufferSignalEvent)(&cb, &ev, NVN_EVENT_SIGNAL_MODE_ADD, NVN_EVENT_SIGNAL_LOCATION_BOTTOM, 0, 5);
    P(nvnCommandBufferReportCounter)(&cb, NVN_COUNTER_TYPE_TIMESTAMP, (NVNbufferAddress)cnt);
    NVNcommandHandle h1 = P(nvnCommandBufferEndRecording)(&cb);
    EXPECT("not recording after EndRecording", 0, P(nvnCommandBufferIsRecording)(&cb));
    P(nvnCommandBufferBeginRecording)(&cb);
    P(nvnCommandBufferCopyBufferToBuffer)(&cb, (NVNbufferAddress)src, (NVNbufferAddress)dst, 64, 0);
    P(nvnCommandBufferCopyCommands)(&cb, 1, &h1);         // nested: execute h1 once more (event 7 → +5 → write 7 again → +5)
    NVNcommandHandle h2 = P(nvnCommandBufferEndRecording)(&cb);
    printf("(command memory callback called %d times, %zu B used)\n", g_cb_calls, g_cmdoff);
    EXPECT("command memory callback at least twice (multi-segment)", 1, g_cb_calls >= 2);
    EXPECT("event value still 0 before submit", 0, P(nvnEventGetValue)(&ev));

    NVNqueueBuilder qb; NVNqueue q; static uint8_t qmem[1 << 19];
    P(nvnQueueBuilderSetDevice)(&qb, &dev); P(nvnQueueBuilderSetDefaults)(&qb);
    size_t qsz = P(nvnQueueBuilderGetQueueMemorySize)(&qb);
    EXPECT("queue memory = 64K+256K+16K rounded to 4K", 65536 + 262144 + 16384, qsz);
    P(nvnQueueBuilderSetQueueMemory)(&qb, qmem, qsz);
    EXPECT("QueueInitialize succeeds", 1, P(nvnQueueInitialize)(&q, &qb));
    NVNcommandHandle hs[2] = {h1, h2};
    uint64_t counter_before = now_ns();
    P(nvnQueueSubmitCommands)(&q, 2, hs);
    NVNsync sf; P(nvnSyncInitialize)(&sf, &dev); P(nvnQueueFenceSync)(&q, &sf, NVN_SYNC_CONDITION_ALL_GPU_COMMANDS_COMPLETE, 0);
    int wr = P(nvnSyncWait)(&sf, 5000000000ull);
    uint64_t counter_after = now_ns();
    EXPECT("fence wait after submit succeeds (0 or 1)", 1, wr == 0 || wr == 1);
    {   // a queue's sync takes its own last submission's fence, not another queue's (Ocarina of Time's second queue, 2026-12-06)
        NVNqueue q2; static uint8_t qmem2[1 << 19]; P(nvnQueueBuilderSetQueueMemory)(&qb, qmem2, qsz); P(nvnQueueInitialize)(&q2, &qb);
        NVNsync s2; P(nvnSyncInitialize)(&s2, &dev); P(nvnQueueFenceSync)(&q2, &s2, NVN_SYNC_CONDITION_ALL_GPU_COMMANDS_COMPLETE, 0);
        EXPECT("sync on the queue that submitted: its submission's fence", 1, ((sync_t *)&sf)->fence == ((queue_t *)&q)->last_fence && ((queue_t *)&q)->last_fence > 0);
        EXPECT("sync on a queue that never submitted: fence 0, not the other queue's", 0, ((sync_t *)&s2)->fence);
        P(nvnQueueBuilderSetQueueMemory)(&qb, qmem, qsz);
    }
    int ub_ok = 1;
    for (int k = 0; k < 20; k++) for (int i = 0; i < 16; i++) { uint32_t w; memcpy(&w, ub + k * 64 + i * 4, 4); ub_ok &= w == (uint32_t)(k * 100 + i); }
    EXPECT("uniform buffer 20×16 words equal the recorded values", 1, ub_ok);
    EXPECT("event value: h1(7,+5), then h2 copies and runs h1(7,+5) again = 12", 12, P(nvnEventGetValue)(&ev));
    EXPECT("buffer copy 64 B identical", 0, memcmp(src, dst, 64));
    uint64_t ts[2]; memcpy(ts, cnt, 16);
    EXPECT("counter timestamp written (non-zero)", 1, ts[1] != 0);
    EXPECT("its counter field: the time, 0 with the profile's render_cond (as on the GPU)", DM_GAME_RENDER_COND ? 0 : ts[1], ts[0]);
    NVNcounterData fixed_counter = {0, 614400};
    EXPECT("614400 raw counter ticks = 1 ms", 1000000, P(nvnDeviceGetTimestampInNanoseconds)(&dev, &fixed_counter));
    NVNcounterData reported_counter; memcpy(&reported_counter, cnt, sizeof reported_counter);
    uint64_t counter_ns = P(nvnDeviceGetTimestampInNanoseconds)(&dev, &reported_counter);
    EXPECT("report converted to ns lies inside submit/wait", 1, counter_ns + 2 >= counter_before && counter_ns <= counter_after);

    // 5a. Command memory per recording, as GetCommandMemoryUsed reports it (games size prerecorded command blocks by it: Breath of the Wild records one scratch draw per mesh):
    //     no BEGIN record, a plain indexed draw without the indirect / multi-draw fields, and the handle is the first record; an indirect draw keeps its address
    {
        static uint8_t m[4096] __attribute__((aligned(4096))); NVNmemoryPoolBuilder mb; NVNmemoryPool mp; NVNcommandBuffer c2;
        P(nvnMemoryPoolBuilderSetDefaults)(&mb); P(nvnMemoryPoolBuilderSetStorage)(&mb, m, sizeof m); P(nvnMemoryPoolInitialize)(&mp, &mb);
        P(nvnCommandBufferInitialize)(&c2, &dev);
        // Control memory is unused by the host's command stream: a supplied
        // block has its full size available, even after recording commands.
        static uint8_t ctl[512];
        EXPECT("control free before AddControlMemory", 0, P(nvnCommandBufferGetControlMemoryFree)(&c2));
        P(nvnCommandBufferAddControlMemory)(&c2, ctl, sizeof ctl);
        EXPECT("control block size after grant", sizeof ctl, P(nvnCommandBufferGetControlMemorySize)(&c2));
        EXPECT("control block free after grant", sizeof ctl, P(nvnCommandBufferGetControlMemoryFree)(&c2));
        P(nvnCommandBufferAddCommandMemory)(&c2, &mp, 0, sizeof m); P(nvnCommandBufferBeginRecording)(&c2);
        P(nvnCommandBufferDrawElementsBaseVertex)(&c2, NVN_DRAW_PRIMITIVE_TRIANGLES, NVN_INDEX_TYPE_UNSIGNED_SHORT, 36, 0x10000, 5);
        NVNcommandHandle hd = P(nvnCommandBufferEndRecording)(&c2);
        EXPECT("indexed draw with a base vertex: 0x28 + END", 0x30, P(nvnCommandBufferGetCommandMemoryUsed)(&c2));
        EXPECT("recording uses no control memory", 0, P(nvnCommandBufferGetControlMemoryUsed)(&c2));
        EXPECT("control capacity remains available", sizeof ctl, P(nvnCommandBufferGetControlMemoryFree)(&c2));
        P(nvnCommandBufferAddControlMemory)(&c2, ctl, 128);
        EXPECT("new control block replaces capacity", 128, P(nvnCommandBufferGetControlMemoryFree)(&c2));
        op_hdr rh; memcpy(&rh, m, sizeof rh); p_draw_idx dt; const p_draw_idx *d = draw_idx_rec(m + 8, rh.size, &dt);
        EXPECT("its handle is the draw record", 1, (const uint8_t *)hd == m && rh.op == OP_DRAW_IDX);
        EXPECT("draw read back: count, base vertex, no indirect address", 1, d->count == 36 && d->base_vertex == 5 && d->ibuf == 0x10000 && !d->ind && !d->mdi_cnt);
        // No record of a common call may be longer than the driver's own command (its functions of SDK 21 run in an emulator): games size heaps by them
        {   struct { const char *what; size_t max; } own[11] = {{"DrawElements", 24}, {"DrawArrays", 16}, {"DrawArraysInstanced", 24}, {"DrawArraysInstanced with a base instance", 28}, {"DrawElementsInstanced", 44}, {"BindVertexStreamState of 4", 24}, {"BindTexture on a Switch 2", 16}, {"BindStorageBuffer", 16}, {"BindUniformBuffer", 16}, {"BindVertexBuffer", 16}, {"BindVertexAttribState of 3", 24}};
            uint32_t at3[3] = {0x11, 0x2200, 0x33000000}; NVNvertexStreamState vs4[4]; for (int i = 0; i < 4; i++) { P(nvnVertexStreamStateSetDefaults)(&vs4[i]); P(nvnVertexStreamStateSetStride)(&vs4[i], 12 + 4 * i); P(nvnVertexStreamStateSetDivisor)(&vs4[i], i == 3 ? 2 : 0); }
            for (int k = 0; k < 11; k++) {
                P(nvnCommandBufferAddCommandMemory)(&c2, &mp, 0, sizeof m); P(nvnCommandBufferBeginRecording)(&c2);
                int sw2 = g_nvn2_calls;
                switch (k) {
                case 0: P(nvnCommandBufferDrawElements)(&c2, NVN_DRAW_PRIMITIVE_TRIANGLES, NVN_INDEX_TYPE_UNSIGNED_INT, 36, 0x7f0000010000); break;
                case 1: P(nvnCommandBufferDrawArrays)(&c2, NVN_DRAW_PRIMITIVE_TRIANGLE_STRIP, 9, 70000); break;
                case 2: P(nvnCommandBufferDrawArraysInstanced)(&c2, NVN_DRAW_PRIMITIVE_TRIANGLES, 0, 3, 0, 7); break;
                case 3: P(nvnCommandBufferDrawArraysInstanced)(&c2, NVN_DRAW_PRIMITIVE_TRIANGLES, 1, 3, 100000, 7); break;
                case 4: P(nvnCommandBufferDrawElementsInstanced)(&c2, NVN_DRAW_PRIMITIVE_TRIANGLES, NVN_INDEX_TYPE_UNSIGNED_SHORT, 6, 0x10000, 0, 0, 2); break;
                case 5: P(nvnCommandBufferBindVertexStreamState)(&c2, 4, vs4); break;
                case 6: g_nvn2_calls = 1; P(nvnCommandBufferBindTexture)(&c2, NVN_SHADER_STAGE_FRAGMENT, 3, (NVNtextureHandle)(0x1ff00000u | 1234)); g_nvn2_calls = sw2; break;
                case 7: P(nvnCommandBufferBindStorageBuffer)(&c2, NVN_SHADER_STAGE_FRAGMENT, 5, 0x7f0000020000, 1 << 20); break;
                case 8: P(nvnCommandBufferBindUniformBuffer)(&c2, NVN_SHADER_STAGE_COMPUTE, 13, 0xffff12345600, 65536); break;
                case 9: P(nvnCommandBufferBindVertexBuffer)(&c2, 15, 0xfffffffffffc, (1u << 27) - 1); break;
                case 10: P(nvnCommandBufferBindVertexAttribState)(&c2, 3, (const NVNvertexAttribState *)at3); break;
                }
                size_t used = P(nvnCommandBufferGetCommandMemoryUsed)(&c2); P(nvnCommandBufferEndRecording)(&c2);
                printf("  %s: %zu bytes, at most %zu\n", own[k].what, used, own[k].max); EXPECT("record no longer than allowed", 1, used <= own[k].max);
                op_hdr h; memcpy(&h, m, sizeof h); const void *a = m + 8; int ok = 0; p_draw t1; p_draw_idx t2; p_bind_vstream t3; p_bind_handles t4; p_bind_buf t5;
                if (k == 0) { const p_draw_idx *r = draw_idx_rec(a, h.size, &t2); ok = r->prim == NVN_DRAW_PRIMITIVE_TRIANGLES && r->itype == NVN_INDEX_TYPE_UNSIGNED_INT && r->count == 36 && r->ibuf == 0x7f0000010000 && r->instances == 1 && !r->base_vertex && !r->base_instance && !r->ind && !r->mdi_cnt; }
                if (k == 1) { const p_draw *r = draw_rec(a, h.size, &t1); ok = r->prim == NVN_DRAW_PRIMITIVE_TRIANGLE_STRIP && r->first == 9 && r->count == 70000 && r->instances == 1 && !r->base_instance && !r->ind; }
                if (k == 2 || k == 3) { const p_draw *r = draw_rec(a, h.size, &t1); ok = r->first == k - 2 && r->count == 3 && r->instances == 7 && r->base_instance == (k == 3 ? 100000 : 0) && !r->ind && !r->mdi_cnt; }
                if (k == 4) { const p_draw_idx *r = draw_idx_rec(a, h.size, &t2); ok = r->count == 6 && r->instances == 2 && r->ibuf == 0x10000; }
                if (k == 5) { const p_bind_vstream *r = vstream_rec(a, &t3); ok = r->first == 0 && r->n == 4 && !memcmp(r->st, vs4, sizeof vs4); }
                if (k == 6) { uint32_t w = 0x1ff00000u | 1235; memcpy(m + 12, &w, 4); const p_bind_handles *r = bind_rec(h.op, a, &t4); ok = h.op == OP_BIND_TEX1 && r->first == 3 && r->n == 1 && r->stage == NVN_SHADER_STAGE_FRAGMENT && r->h[0] == w; }   // (patched where the driver keeps it)
                if (k == 7) { const p_bind_buf *r = bind_buf_rec(h.op, a, &t5); ok = h.op == OP_BIND_SSBO && r->stage == NVN_SHADER_STAGE_FRAGMENT && r->index == 5 && r->addr == 0x7f0000020000 && r->size == 1 << 20; }
                if (k == 8) { const p_bind_buf *r = bind_buf_rec(h.op, a, &t5); ok = h.op == OP_BIND_UBO_SMALL && r->stage == NVN_SHADER_STAGE_COMPUTE && r->index == 13 && r->addr == 0xffff12345600 && r->size == 65536; }
                if (k == 9) { p_bind_vbuf t6; const p_bind_vbuf *r = vbuf_rec(h.op, a, &t6); ok = h.op == OP_BIND_VBUF1 && r->first == 15 && r->n == 1 && r->r[0].address == 0xfffffffffffc && r->r[0].size == (1u << 27) - 1; }
                if (k == 10) { p_bind_vattr t7; const p_bind_vattr *r = vattr_rec(a, &t7); ok = h.op == OP_BIND_VATTR && r->first == 0 && r->n == 3 && !memcmp(r->st, at3, sizeof at3); }
                if (h.arg) {   // what a capture writes for it reads back the same
                    _Alignas(8) uint8_t w[CAP_WIDEN_MAX(64)], w2[64]; op_hdr l; cap_widen(w, m); memcpy(&l, w, sizeof l); memcpy(w2, m, h.size); ok &= !l.arg && l.op == h.op && l.size > h.size && l.size <= CAP_WIDEN_MAX(h.size);
                    if (k == 5) { p_bind_vstream x, y; ok &= !memcmp(vstream_rec(w + 8, &x)->st, vstream_rec(w2 + 8, &y)->st, sizeof vs4); }
                    if (k == 7 || k == 8) { p_bind_buf x, y; ok &= !memcmp(bind_buf_rec(l.op, w + 8, &x), bind_buf_rec(h.op, w2 + 8, &y), sizeof x); }
                    if (k == 9) { p_bind_vbuf x, y; ok &= !memcmp(vbuf_rec(l.op, w + 8, &x)->r, vbuf_rec(h.op, w2 + 8, &y)->r, sizeof *x.r); }
                    if (k == 10) ok &= !memcmp(((const p_bind_vattr *)(w + 8))->st, at3, sizeof at3) && ((const p_bind_vattr *)(w + 8))->n == 3;
                }
                EXPECT("record read back as it was given", 1, ok);
            }
            p_draw far = {.prim = 4, .first = 1 << 20, .count = 3, .instances = 1}; p_draw_small ds; EXPECT("a first vertex past 20 bits takes the long record", 0, draw_small(&far, &ds));
        }
        P(nvnCommandBufferAddCommandMemory)(&c2, &mp, 0, sizeof m); P(nvnCommandBufferBeginRecording)(&c2); NVNcommandHandle he = P(nvnCommandBufferEndRecording)(&c2);
        memcpy(&rh, m, sizeof rh);
        EXPECT("empty recording: its END only", 8, P(nvnCommandBufferGetCommandMemoryUsed)(&c2));
        EXPECT("empty recording's handle is its END", 1, (const uint8_t *)he == m && rh.op == OP_END);
        P(nvnCommandBufferAddCommandMemory)(&c2, &mp, 0, sizeof m); P(nvnCommandBufferBeginRecording)(&c2);
        P(nvnCommandBufferDrawElementsIndirect)(&c2, NVN_DRAW_PRIMITIVE_TRIANGLES, NVN_INDEX_TYPE_UNSIGNED_SHORT, 0x10000, 0x20000);
        P(nvnCommandBufferEndRecording)(&c2);
        memcpy(&rh, m, sizeof rh); d = draw_idx_rec(m + 8, rh.size, &dt);
        EXPECT("indirect draw keeps its address", 0x20000, d->ind);
        // An indirect-count multi-draw: one record per draw, each naming the whole multi-draw (its size and stride: the Vulkan replay makes it at its first record with the
        // count read by the GPU): each record is its 8-byte header and the whole 0x38-byte p_draw_idx, 0x40 bytes
        P(nvnCommandBufferAddCommandMemory)(&c2, &mp, 0, sizeof m); P(nvnCommandBufferBeginRecording)(&c2);
        P(nvnCommandBufferMultiDrawElementsIndirectCount)(&c2, NVN_DRAW_PRIMITIVE_TRIANGLES, NVN_INDEX_TYPE_UNSIGNED_SHORT, 0x10000, 0x20000, 0x30000, 3, 32);
        P(nvnCommandBufferEndRecording)(&c2);
        EXPECT("multi-draw of 3: three 0x40-byte records + END", 3 * (8 + sizeof(p_draw_idx)) + 8, P(nvnCommandBufferGetCommandMemoryUsed)(&c2));
        { int ok = 1; for (int i = 0; i < 3; i++) { const uint8_t *r = m + i * (8 + sizeof(p_draw_idx)); memcpy(&rh, r, sizeof rh); d = draw_idx_rec(r + 8, rh.size, &dt);
              ok &= rh.op == OP_DRAW_IDX && d->ind == 0x20000 + 32u * (unsigned)i && d->mdi_cnt == 0x30000 && d->mdi_i == i && d->mdi_n == 3 && d->mdi_stride == 32; }
          EXPECT("multi-draw records: record i at 0x20000 + 32 i, count address, index, size 3, stride 32", 1, ok); }
        // A single texture bind keeps its handle 16 bytes into the command, where a game that patches recorded commands writes a new one (Luigi's Mansion 3: base + GetCommandMemoryUsed + 0x10)
        P(nvnCommandBufferAddCommandMemory)(&c2, &mp, 0, sizeof m); P(nvnCommandBufferBeginRecording)(&c2);
        size_t at = P(nvnCommandBufferGetCommandMemoryUsed)(&c2);
        P(nvnCommandBufferBindTexture)(&c2, NVN_SHADER_STAGE_FRAGMENT, 3, (NVNtextureHandle)(0x1ff00000u | 1234));
        P(nvnCommandBufferEndRecording)(&c2);
        EXPECT("single texture bind recording, first pools: 0x18 + END", 0x20, P(nvnCommandBufferGetCommandMemoryUsed)(&c2));
        uint32_t patched = 0x1ff00000u | 1235; memcpy(m + at + 0x10, &patched, 4);
        memcpy(&rh, m, sizeof rh); p_bind_handles bt; const p_bind_handles *bh = bind_rec(rh.op, m + 8, &bt);
        EXPECT("the bind reads the handle patched at its start + 0x10: slot 3, texture 1235, sampler 511", 1, rh.op == OP_BIND_TEX1 && bh->n == 1 && bh->first == 3 && bh->stage == NVN_SHADER_STAGE_FRAGMENT && bh->h[0] == patched);
        // With another pool bound the record keeps the pool bases after the handle, and the read adds them
        P(nvnCommandBufferAddCommandMemory)(&c2, &mp, 0, sizeof m); P(nvnCommandBufferBeginRecording)(&c2);
        ((cmd_t *)&c2)->tex_base = 7; ((cmd_t *)&c2)->samp_base = 3;
        P(nvnCommandBufferBindTexture)(&c2, NVN_SHADER_STAGE_VERTEX, 2, (NVNtextureHandle)(5u << 20 | 1234));
        P(nvnCommandBufferEndRecording)(&c2); ((cmd_t *)&c2)->tex_base = ((cmd_t *)&c2)->samp_base = 0;
        EXPECT("single texture bind recording, other pools: 0x20 + END", 0x28, P(nvnCommandBufferGetCommandMemoryUsed)(&c2));
        memcpy(&rh, m, sizeof rh); bh = bind_rec(rh.op, m + 8, &bt);
        EXPECT("the bind adds the pool bases: stage, slot 2, texture 1241, sampler 8", 1, bh->stage == NVN_SHADER_STAGE_VERTEX && bh->first == 2 && bh->h[0] == (8u << 20 | 1241));
        // State binds carry only the state object's bytes: 16 bytes for a 4-byte state, 24 for an 8-byte one or the multisample state
        P(nvnCommandBufferAddCommandMemory)(&c2, &mp, 0, sizeof m); P(nvnCommandBufferBeginRecording)(&c2);
        NVNpolygonState ps; P(nvnPolygonStateSetDefaults)(&ps); P(nvnPolygonStateSetCullFace)(&ps, NVN_FACE_BACK); P(nvnCommandBufferBindPolygonState)(&c2, &ps);
        NVNdepthStencilState dss; P(nvnDepthStencilStateSetDefaults)(&dss); P(nvnDepthStencilStateSetDepthFunc)(&dss, NVN_DEPTH_FUNC_GREATER); P(nvnCommandBufferBindDepthStencilState)(&c2, &dss);
        NVNmultisampleState mss; P(nvnMultisampleStateSetDefaults)(&mss); P(nvnMultisampleStateSetSamples)(&mss, 4); P(nvnCommandBufferBindMultisampleState)(&c2, &mss);
        P(nvnCommandBufferEndRecording)(&c2);
        EXPECT("polygon, depth-stencil and multisample binds: 16 + 24 + 24 + END", 72, P(nvnCommandBufferGetCommandMemoryUsed)(&c2));
        {   op_hdr h1, h2, h3; memcpy(&h1, m, 8); memcpy(&h2, m + 16, 8); memcpy(&h3, m + 40, 8);
            const p_bind_state *s1 = (const p_bind_state *)(m + 8), *s2 = (const p_bind_state *)(m + 24), *s3 = (const p_bind_state *)(m + 48);
            poly_st pr; ds_st dr; ms_st mr; memcpy(&pr, s1->bytes, sizeof pr); memcpy(&dr, s2->bytes, sizeof dr); memcpy(&mr, s3->bytes, sizeof mr);
            EXPECT("the state records read back: kinds, cull, depth function, samples", 1, h1.op == OP_BIND_STATE && h1.size == 16 && s1->kind == 4 && pr.cull == NVN_FACE_BACK
                   && h2.op == OP_BIND_STATE && h2.size == 24 && s2->kind == 5 && dr.df == NVN_DEPTH_FUNC_GREATER && h3.op == OP_BIND_STATE && h3.size == 24 && s3->kind == 3 && mr.samples == 4); }
        P(nvnCommandBufferFinalize)(&c2); P(nvnMemoryPoolFinalize)(&mp);
    }
    // Uniform bindings are measured into resource budgets too. A bounded binding needs
    // 8 header bytes plus 16 payload bytes; keep the full record for larger ranges.
    {
        static uint8_t m[4096] __attribute__((aligned(4096))); NVNmemoryPoolBuilder mb; NVNmemoryPool mp; NVNcommandBuffer c2;
        P(nvnMemoryPoolBuilderSetDefaults)(&mb); P(nvnMemoryPoolBuilderSetStorage)(&mb, m, sizeof m); P(nvnMemoryPoolInitialize)(&mp, &mb);
        P(nvnCommandBufferInitialize)(&c2, &dev);
        P(nvnCommandBufferAddCommandMemory)(&c2, &mp, 0, sizeof m); P(nvnCommandBufferBeginRecording)(&c2);
        P(nvnCommandBufferBindUniformBuffer)(&c2, NVN_SHADER_STAGE_FRAGMENT, 13, UINT64_C(0x123456789abc0000), 65536);
        NVNcommandHandle first = P(nvnCommandBufferEndRecording)(&c2);
        size_t first_size = P(nvnCommandBufferGetCommandMemoryUsed)(&c2);
        EXPECT("maximum uniform range: 24-byte bind + END", 32, first_size);
        op_hdr rh; memcpy(&rh, m, sizeof rh);
        EXPECT("bounded uniform record is 24 bytes", 24, rh.size);
        p_bind_buf decoded; const p_bind_buf *b = bind_buf_rec(rh.op, m + 8, &decoded);
        EXPECT("bounded uniform decode keeps stage, index, address, size", 1,
               b->stage == NVN_SHADER_STAGE_FRAGMENT && b->index == 13 && b->addr == UINT64_C(0x123456789abc0000) && b->size == 65536);
        op_hdr end; memcpy(&end, m + rh.size, sizeof end);
        EXPECT("uniform bind preserves its adjacent END", 1, end.op == OP_END && end.size == 8 && (const uint8_t *)first == m);
        uint8_t saved[64]; memcpy(saved, m, first_size);
        P(nvnCommandBufferAddCommandMemory)(&c2, &mp, (ptrdiff_t)first_size, sizeof m - first_size); P(nvnCommandBufferBeginRecording)(&c2);
        NVNbufferRange ranges[] = {{UINT64_C(0xfedcba9876540000), 256}, {UINT64_C(0x1122334455660000), 0}};
        P(nvnCommandBufferBindUniformBuffers)(&c2, NVN_SHADER_STAGE_VERTEX, 2, 2, ranges);
        P(nvnCommandBufferEndRecording)(&c2);
        memset(ranges, 0, sizeof ranges);
        EXPECT("plural uniform binds: 2 x 24 + END", 56, P(nvnCommandBufferGetCommandMemoryUsed)(&c2));
        EXPECT("independent uniform recording preserves predecessor", 0, memcmp(saved, m, first_size));
        size_t pos = first_size;
        memcpy(&rh, m + pos, sizeof rh); b = bind_buf_rec(rh.op, m + pos + 8, &decoded);
        EXPECT("plural first uniform keeps copied range and slot", 1,
               b->stage == NVN_SHADER_STAGE_VERTEX && b->index == 2 && b->addr == UINT64_C(0xfedcba9876540000) && b->size == 256);
        pos += rh.size;
        memcpy(&rh, m + pos, sizeof rh); b = bind_buf_rec(rh.op, m + pos + 8, &decoded);
        EXPECT("plural second uniform preserves zero range and next slot", 1,
               b->stage == NVN_SHADER_STAGE_VERTEX && b->index == 3 && b->addr == UINT64_C(0x1122334455660000) && b->size == 0);
        memcpy(&end, m + pos + rh.size, sizeof end);
        EXPECT("plural uniform binds preserve their END", 1, end.op == OP_END && end.size == 8);
        P(nvnCommandBufferAddCommandMemory)(&c2, &mp, 512, sizeof m - 512); P(nvnCommandBufferBeginRecording)(&c2);
        P(nvnCommandBufferBindUniformBuffer)(&c2, NVN_SHADER_STAGE_COMPUTE, 3, UINT64_C(0xffff123456780000), UINT64_C(0x100000001));
        P(nvnCommandBufferEndRecording)(&c2);
        memcpy(&rh, m + 512, sizeof rh);
        EXPECT("wide uniform range keeps full record + END", 40, P(nvnCommandBufferGetCommandMemoryUsed)(&c2));
        EXPECT("wide uniform range keeps full opcode and size", 1, rh.op == OP_BIND_UBO && rh.size == 32);
        b = bind_buf_rec(rh.op, m + 520, &decoded);
        EXPECT("wide uniform decode preserves all 64 bits", 1,
               b->stage == NVN_SHADER_STAGE_COMPUTE && b->index == 3 && b->addr == UINT64_C(0xffff123456780000) && b->size == UINT64_C(0x100000001));
        P(nvnCommandBufferFinalize)(&c2); P(nvnMemoryPoolFinalize)(&mp);
    }
    // One vertex range needs 8 header bytes plus 16 payload bytes; arrays and
    // ranges wider than 32 bits retain the general representation.
    {
        static uint8_t m[4096] __attribute__((aligned(4096))); NVNmemoryPoolBuilder mb; NVNmemoryPool mp; NVNcommandBuffer c2;
        P(nvnMemoryPoolBuilderSetDefaults)(&mb); P(nvnMemoryPoolBuilderSetStorage)(&mb, m, sizeof m); P(nvnMemoryPoolInitialize)(&mp, &mb);
        P(nvnCommandBufferInitialize)(&c2, &dev);
        P(nvnCommandBufferAddCommandMemory)(&c2, &mp, 0, sizeof m); P(nvnCommandBufferBeginRecording)(&c2);
        P(nvnCommandBufferBindVertexBuffer)(&c2, 15, UINT64_C(0xfedcba9876540000), UINT32_MAX);
        P(nvnCommandBufferEndRecording)(&c2);
        EXPECT("single vertex buffer: 24-byte bind + END", 32, P(nvnCommandBufferGetCommandMemoryUsed)(&c2));
        op_hdr rh, end; memcpy(&rh, m, sizeof rh); memcpy(&end, m + rh.size, sizeof end);
        EXPECT("single vertex binding record is 24 bytes", 24, rh.size);
        EXPECT("single vertex binding preserves adjacent END", 1, end.op == OP_END && end.size == 8);
        p_bind_vbuf tmp; const p_bind_vbuf *b = vbuf_rec(rh.op, m + 8, &tmp);
        EXPECT("single vertex decode preserves slot, full address, maximum size", 1,
               b->first == 15 && b->n == 1 && b->r[0].address == UINT64_C(0xfedcba9876540000) && b->r[0].size == UINT32_MAX);
        NVNbufferRange ranges[] = {{UINT64_C(0x1122334455660000), 0}, {UINT64_C(0x9988776655440000), 256}};
        P(nvnCommandBufferAddCommandMemory)(&c2, &mp, 128, sizeof m - 128); P(nvnCommandBufferBeginRecording)(&c2);
        P(nvnCommandBufferBindVertexBuffers)(&c2, 3, 1, ranges); P(nvnCommandBufferEndRecording)(&c2);
        EXPECT("one-element vertex array: 24-byte bind + END", 32, P(nvnCommandBufferGetCommandMemoryUsed)(&c2));
        memcpy(&rh, m + 128, sizeof rh); b = vbuf_rec(rh.op, m + 136, &tmp);
        EXPECT("one-element vertex array decode preserves zero range", 1,
               b->first == 3 && b->n == 1 && b->r[0].address == UINT64_C(0x1122334455660000) && b->r[0].size == 0);
        P(nvnCommandBufferAddCommandMemory)(&c2, &mp, 256, sizeof m - 256); P(nvnCommandBufferBeginRecording)(&c2);
        P(nvnCommandBufferBindVertexBuffers)(&c2, 4, 2, ranges); P(nvnCommandBufferEndRecording)(&c2);
        memset(ranges, 0, sizeof ranges);
        EXPECT("two vertex ranges retain array record + END", 56, P(nvnCommandBufferGetCommandMemoryUsed)(&c2));
        memcpy(&rh, m + 256, sizeof rh);
        EXPECT("two vertex ranges retain array opcode", OP_BIND_VBUF, rh.op);
        b = vbuf_rec(rh.op, m + 264, &tmp);
        EXPECT("vertex array decode preserves both copied ranges", 1,
               b->first == 4 && b->n == 2 && b->r[0].address == UINT64_C(0x1122334455660000) && !b->r[0].size &&
               b->r[1].address == UINT64_C(0x9988776655440000) && b->r[1].size == 256);
        P(nvnCommandBufferAddCommandMemory)(&c2, &mp, 384, sizeof m - 384); P(nvnCommandBufferBeginRecording)(&c2);
        P(nvnCommandBufferBindVertexBuffer)(&c2, 7, UINT64_C(0xabcd123456780000), UINT64_C(0x100000001)); P(nvnCommandBufferEndRecording)(&c2);
        EXPECT("wide vertex range retains full record + END", 40, P(nvnCommandBufferGetCommandMemoryUsed)(&c2));
        memcpy(&rh, m + 384, sizeof rh);
        EXPECT("wide vertex range retains array opcode", OP_BIND_VBUF, rh.op);
        b = vbuf_rec(rh.op, m + 392, &tmp);
        EXPECT("wide vertex range decode preserves all 64 bits", 1,
               b->first == 7 && b->n == 1 && b->r[0].address == UINT64_C(0xabcd123456780000) && b->r[0].size == UINT64_C(0x100000001));
        P(nvnCommandBufferFinalize)(&c2); P(nvnMemoryPoolFinalize)(&mp);
    }
    // 5b'. Fixed slots sized by GetCommandMemoryUsed, as Tears of the Kingdom gives each model's prerecorded lists (GitHub issue #61): a list measured at S bytes is recorded
    //      into slot k = base + S × k with AddCommandMemory(max(S, 512)), and slot k + 1 is recorded right after it. The list here is an uniform update of n bytes and a
    //      uniform buffer bind (the last record before the END in the crash), the next slot's starts with a CALL. Walking slot 0 afterwards must reach its own END through
    //      its two records; with 24 bytes kept for a JUMP or an END, S = 496 put its END in a host segment and the JUMP at 488 had its target overwritten by that CALL
    {
        static uint8_t m[8192] __attribute__((aligned(4096))); NVNmemoryPoolBuilder mb; NVNmemoryPool mp; NVNcommandBuffer c3;
        P(nvnMemoryPoolBuilderSetDefaults)(&mb); P(nvnMemoryPoolBuilderSetStorage)(&mb, m, sizeof m); P(nvnMemoryPoolInitialize)(&mp, &mb);
        P(nvnCommandBufferInitialize)(&c3, &dev);
        static uint8_t ub[1024]; NVNcommandHandle other = (NVNcommandHandle)m;   // the CALL's target is never followed here
        int broken = 0, jumps_fit = 0, first_bad = -1;
        for (int n = 0; n <= 1000; n += 8) {
            P(nvnCommandBufferAddCommandMemory)(&c3, &mp, 0, sizeof m); P(nvnCommandBufferBeginRecording)(&c3);   // measure, in ample memory
            P(nvnCommandBufferUpdateUniformBuffer)(&c3, 0x10000, 0x1000, 0, (size_t)n, ub); P(nvnCommandBufferBindUniformBuffer)(&c3, NVN_SHADER_STAGE_FRAGMENT, 4, 0x20000, 0x100);
            P(nvnCommandBufferEndRecording)(&c3);
            size_t S = P(nvnCommandBufferGetCommandMemoryUsed)(&c3), give = S > 512 ? S : 512;
            memset(m, 0, sizeof m);
            P(nvnCommandBufferAddCommandMemory)(&c3, &mp, 0, give); P(nvnCommandBufferBeginRecording)(&c3);
            P(nvnCommandBufferUpdateUniformBuffer)(&c3, 0x10000, 0x1000, 0, (size_t)n, ub); P(nvnCommandBufferBindUniformBuffer)(&c3, NVN_SHADER_STAGE_FRAGMENT, 4, 0x20000, 0x100);
            const uint8_t *h0 = (const uint8_t *)P(nvnCommandBufferEndRecording)(&c3);
            P(nvnCommandBufferAddCommandMemory)(&c3, &mp, (ptrdiff_t)S, give); P(nvnCommandBufferBeginRecording)(&c3);   // the next slot, right behind
            P(nvnCommandBufferCallCommands)(&c3, 1, &other); P(nvnCommandBufferEndRecording)(&c3);
            // walk slot 0 as mtl_exec does: JUMP targets must be in the pool or a host segment
            const uint8_t *p = h0; int ops[4], k = 0, jumped = 0, ok = 1;
            for (int guard = 0; guard < 8; guard++) {
                op_hdr h; memcpy(&h, p, sizeof h);
                if (h.op == OP_JUMP) { const uint8_t *t; memcpy(&t, p + 8, 8); int in = t >= m && t < m + sizeof m;
                    for (int i = 0; i < g_nhostseg; i++) in |= t >= g_hostseg[i].mem && t < g_hostseg[i].mem + g_hostseg[i].n;
                    if (!in) { ok = 0; break; } jumped = 1; p = t; continue; }
                uint32_t op = h.op;
                if (op == OP_BIND_UBO || op == OP_BIND_UBO_SMALL) {
                    p_bind_buf tmp; const p_bind_buf *b = bind_buf_rec(op, p + 8, &tmp);
                    ok &= b->stage == NVN_SHADER_STAGE_FRAGMENT && b->index == 4 && b->addr == 0x20000 && b->size == 0x100;
                    op = OP_BIND_UBO;
                }
                if (k < 4) ops[k] = (int)op; k++;
                if (h.op == OP_END) break;
                p += h.size;
            }
            ok &= k == 3 && ops[0] == OP_UPDATE_UB && ops[1] == OP_BIND_UBO && ops[2] == OP_END;
            if (!ok) { broken++; if (first_bad < 0) first_bad = (int)S; }
            jumps_fit += !jumped && S <= 504;   // fits in its 512 bytes with a JUMP's room to spare after its last record: stays in its slot
        }
        printf("(first broken slot size %d)\n", first_bad);
        EXPECT("slotted lists replay whole after the next slot is recorded", 0, broken);
        EXPECT("lists of 48..504 bytes stay in their 512 (no host segment)", (504 - 48) / 8 + 1, jumps_fit);
        P(nvnCommandBufferFinalize)(&c3); P(nvnMemoryPoolFinalize)(&mp);
    }
    // 5b''. Host segment sizes (hostseg_size), as Super Mario Odyssey grants 512 bytes from an empty pool before recording: such a grant gets a HOSTSEG_SMALL segment; a recording
    //       that outgrows it with no callback JUMPs into a full one and replays whole through its first handle; a record larger than HOSTSEG_SZ gets a segment that holds it;
    //       a free small segment is not taken for a full one, and the cap counts every segment's bytes
    {
        NVNcommandBuffer c4, c5; P(nvnCommandBufferInitialize)(&c4, &dev); P(nvnCommandBufferInitialize)(&c5, &dev);
        EXPECT("empty pool, 512 bytes, outside a recording: a small segment", HOSTSEG_SMALL, hostseg_size(CB(&c4), 1, 512));
        EXPECT("empty pool, 0 bytes: a full segment", HOSTSEG_SZ, hostseg_size(CB(&c4), 1, 0));
        EXPECT("empty pool, more than HOSTSEG_SMALL: a full segment", HOSTSEG_SZ, hostseg_size(CB(&c4), 1, HOSTSEG_SMALL + 1));
        EXPECT("a record larger than HOSTSEG_SZ: a segment that holds it", 1, hostseg_size(CB(&c4), 0, HOSTSEG_SZ + 64) >= HOSTSEG_SZ + 64 + 16);
        P(nvnCommandBufferAddCommandMemory)(&c4, NULL, 0, 512);
        uint8_t *small = CB(&c4)->cur;
        EXPECT("the grant lends HOSTSEG_SMALL bytes", HOSTSEG_SMALL, CB(&c4)->end - small);
        P(nvnCommandBufferBeginRecording)(&c4);
        EXPECT("empty pool, 512 bytes, inside a recording: a full segment", HOSTSEG_SZ, hostseg_size(CB(&c4), 1, 512));
        static uint8_t dst[8192] __attribute__((aligned(4096))), d1[32], d2[HOSTSEG_SMALL + 256];
        memset(dst, 0, sizeof dst); memset(d1, 0x35, sizeof d1); memset(d2, 0x6A, sizeof d2);
        NVNmemoryPoolBuilder db; NVNmemoryPool dp; P(nvnMemoryPoolBuilderSetDefaults)(&db); P(nvnMemoryPoolBuilderSetStorage)(&db, dst, sizeof dst); P(nvnMemoryPoolInitialize)(&dp, &db);
        P(nvnCommandBufferUpdateUniformBuffer)(&c4, (uintptr_t)dst, sizeof dst, 0, sizeof d1, d1);
        P(nvnCommandBufferUpdateUniformBuffer)(&c4, (uintptr_t)dst, sizeof dst, 64, sizeof d2, d2);
        NVNcommandHandle h4 = P(nvnCommandBufferEndRecording)(&c4);
        op_hdr h0, h1; memcpy(&h0, small, sizeof h0); memcpy(&h1, small + h0.size, sizeof h1);
        EXPECT("the handle is the small segment's start", (uintptr_t)small, h4);
        EXPECT("the record that does not fit follows a JUMP", OP_JUMP, h1.op);
        P(nvnQueueSubmitCommands)(&q, 1, &h4); P(nvnQueueFinish)(&q);
        EXPECT("the first record replays", 0, memcmp(dst, d1, sizeof d1));
        EXPECT("the record past the JUMP replays", 0, memcmp(dst + 64, d2, sizeof d2));
        P(nvnCommandBufferBeginRecording)(&c4);
        uint8_t *big = cmd_alloc(CB(&c4), HOSTSEG_SZ + 64);
        EXPECT("a record larger than HOSTSEG_SZ fits its segment with OP_RESERVE after it", 1, CB(&c4)->end - big >= HOSTSEG_SZ + 64 + OP_RESERVE);
        P(nvnCommandBufferEndRecording)(&c4);
        pthread_mutex_lock(&g_hostseg_mu); int si = -1; for (int i = 0; i < g_nhostseg; i++) if (g_hostseg[i].mem == small) si = i; if (si >= 0) g_hostseg[si].busy = 0; pthread_mutex_unlock(&g_hostseg_mu);
        P(nvnCommandBufferAddCommandMemory)(&c5, NULL, 0, 0);
        EXPECT("a free small segment is not taken for a full one", 1, si >= 0 && CB(&c5)->cur != small && CB(&c5)->end - CB(&c5)->cur == HOSTSEG_SZ);
        P(nvnCommandBufferAddCommandMemory)(&c5, NULL, 0, 512);
        EXPECT("but is taken again for a small one", 1, CB(&c5)->cur == small);
        uint64_t sum = 0; for (int i = 0; i < g_nhostseg; i++) sum += g_hostseg[i].n;
        EXPECT("the cap counts every segment's bytes", sum, g_hostseg_bytes);
        P(nvnCommandBufferFinalize)(&c4); P(nvnCommandBufferFinalize)(&c5); P(nvnMemoryPoolFinalize)(&dp);
    }

    // 5b. A future fence times out on a poll. The timed wait submits its copy and sees it complete.
    {
        size_t big = 64u << 20;
        uint8_t *heap; posix_memalign((void **)&heap, 16384, 2 * big);
        uint8_t *bsrc = heap, *bdst = heap + big;
        memset(bsrc, 0x5A, big); memset(bdst, 0, big);
        NVNmemoryPoolBuilder hb; NVNmemoryPool hp; P(nvnMemoryPoolBuilderSetDefaults)(&hb); P(nvnMemoryPoolBuilderSetStorage)(&hb, heap, 2 * big);
        P(nvnMemoryPoolInitialize)(&hp, &hb);
        NVNsync sb, recorded; P(nvnSyncInitialize)(&sb, &dev); P(nvnSyncInitialize)(&recorded, &dev);
        P(nvnCommandBufferBeginRecording)(&cb);
        P(nvnCommandBufferCopyBufferToBuffer)(&cb, (NVNbufferAddress)bsrc, (NVNbufferAddress)bdst, big, 0);
        P(nvnCommandBufferFenceSync)(&cb, &recorded, NVN_SYNC_CONDITION_ALL_GPU_COMMANDS_COMPLETE, 0);
        pending_handle = P(nvnCommandBufferEndRecording)(&cb);
        pending_queue = &q;
        uint64_t next = mtl_last_fence() + 1;
        ((sync_t *)&sb)->fenced = 1; ((sync_t *)&sb)->fence = next;
        EXPECT("zero-timeout wait on a pending fence = timeout (2)", 2, P(nvnSyncWait)(&sb, 0));
        EXPECT("poll leaves the copy pending", 1, pending_queue == &q && !bdst[0]);
        EXPECT("long wait = condition satisfied (1)", 1, P(nvnSyncWait)(&sb, 10000000000ull));
        pending_queue = NULL;
        memset(bsrc, 0xC3, big);   // rewrite only after the wait is released
        size_t bad = 0; for (size_t i = 0; i < big; i += 4096) bad += bdst[i] != 0x5A;
        EXPECT("dst holds only the pre-rewrite value (16384 samples)", 0, bad);
        P(nvnQueueFenceSync)(&q, &sb, NVN_SYNC_CONDITION_ALL_GPU_COMMANDS_COMPLETE, 0);
        EXPECT("the queue fence covers the copy", next, ((sync_t *)&sb)->fence);
        EXPECT("the recorded fence belongs to the copy submission", next, ((sync_t *)&recorded)->fence);
        EXPECT("the submitted copy is already complete", 0, P(nvnSyncWait)(&recorded, 0));
        P(nvnMemoryPoolFinalize)(&hp); free(heap);
    }

    // 6. Sync / window / present
    NVNsync s1, s2; P(nvnSyncInitialize)(&s1, &dev); P(nvnSyncInitialize)(&s2, &dev);
    EXPECT("wait on a sync never fenced = failed (3), as the console's driver", 3, P(nvnSyncWait)(&s1, 0));
    P(nvnQueueFenceSync)(&q, &s1, NVN_SYNC_CONDITION_ALL_GPU_COMMANDS_COMPLETE, 0);
    EXPECT("wait after fence = already signaled (0)", 0, P(nvnSyncWait)(&s1, 0));
    NVNtexture sc[2]; NVNtextureBuilder tb; P(nvnTextureBuilderSetDevice)(&tb, &dev); P(nvnTextureBuilderSetDefaults)(&tb);
    P(nvnTextureBuilderSetWidth)(&tb, 1280); P(nvnTextureBuilderSetHeight)(&tb, 720); P(nvnTextureBuilderSetFormat)(&tb, NVN_FORMAT_RGBA8);
    P(nvnTextureBuilderSetStorage)(&tb, &pool, 0); P(nvnTextureInitialize)(&sc[0], &tb); P(nvnTextureInitialize)(&sc[1], &tb);
    EXPECT("texture width", 1280, P(nvnTextureGetWidth)(&sc[0]));
    NVNtexture *scp[2] = {&sc[0], &sc[1]};
    NVNwindowBuilder wb; NVNwindow win; P(nvnWindowBuilderSetDevice)(&wb, &dev); P(nvnWindowBuilderSetDefaults)(&wb);
    NVNtexture *missing_first[2] = {NULL, &sc[1]};
    P(nvnWindowBuilderSetTextures)(&wb, 2, missing_first);
    EXPECT("WindowInitialize with null first texture", 1, P(nvnWindowInitialize)(&win, &wb));
    P(nvnWindowBuilderSetTextures)(&wb, 2, scp); EXPECT("WindowInitialize succeeds", 1, P(nvnWindowInitialize)(&win, &wb));
    int idx[4]; uint64_t presented[2] = {0};
    for (int f = 0; f < 4; f++) {
        P(nvnWindowAcquireTexture)(&win, &s2, &idx[f]);
        EXPECT("acquire sync takes this image's last present fence", presented[f % 2], ((sync_t *)&s2)->fence);
        P(nvnCommandBufferBeginRecording)(&cb);
        for (int b = 0; b < 5; b++) P(nvnCommandBufferBarrier)(&cb, 0);
        NVNcommandHandle draw = P(nvnCommandBufferEndRecording)(&cb);
        P(nvnQueueSubmitCommands)(&q, 1, &draw);
        presented[f % 2] = mtl_last_fence();
        P(nvnQueuePresentTexture)(&q, &win, idx[f]);
    }
    EXPECT("swapchain rotates 0,1,0,1", 0x0101, idx[0] << 12 | idx[1] << 8 | idx[2] << 4 | idx[3]);
    EXPECT("sync signaled after acquire (0)", 0, P(nvnSyncWait)(&s2, 0));
    unsigned bi = 0; while (strcmp(nvn_names[bi], "nvnCommandBufferBarrier")) bi++;
    EXPECT("Barrier count = 4 frames × 5", 20, nvn_slot[bi].cnt);

    // 6b. Readback: pixel (x,y) = {x*16+y, y*16+x, 0x55, 0xAA} (expected values computed directly from the formula)
    {
        #define PX(x, y, c) ((uint8_t)((c) == 0 ? (x) * 16 + (y) : (c) == 1 ? (y) * 16 + (x) : (c) == 2 ? 0x55 : 0xAA))
        static uint8_t rb[256 << 10] __attribute__((aligned(16384)));
        NVNmemoryPoolBuilder rpb; NVNmemoryPool rp; P(nvnMemoryPoolBuilderSetDefaults)(&rpb); P(nvnMemoryPoolBuilderSetStorage)(&rpb, rb, sizeof rb);
        P(nvnMemoryPoolInitialize)(&rp, &rpb);
        uint8_t *stage = rb + 0x8000;
        for (int y = 0; y < 4; y++) for (int x = 0; x < 8; x++) for (int c = 0; c < 4; c++) stage[(y * 8 + x) * 4 + c] = PX(x, y, c);
        NVNtextureBuilder b; NVNtexture ta; P(nvnTextureBuilderSetDevice)(&b, &dev); P(nvnTextureBuilderSetDefaults)(&b);
        P(nvnTextureBuilderSetWidth)(&b, 8); P(nvnTextureBuilderSetHeight)(&b, 4); P(nvnTextureBuilderSetFormat)(&b, NVN_FORMAT_RGBA8);
        P(nvnTextureBuilderSetStorage)(&b, &rp, 0); P(nvnTextureInitialize)(&ta, &b);
        NVNcopyRegion all = {0, 0, 0, 8, 4, 1}, sub = {2, 1, 0, 5, 3, 1};
        // The 8-byte header and 64-byte copy payload precede a 128-byte snapshot. Keep both copies in one segment.
        NVNcommandBuffer copy; P(nvnCommandBufferInitialize)(&copy, &dev);
        P(nvnCommandBufferAddCommandMemory)(&copy, &rp, 0x20000, 4096);
        P(nvnCommandBufferBeginRecording)(&copy);
        P(nvnCommandBufferCopyBufferToTexture)(&copy, (uintptr_t)stage, &ta, NULL, &all, 0);
        P(nvnCommandBufferSetCopyRowStride)(&copy, 64);
        NVNcopyRegion cp = {1, 0, 0, 4, 2, 1};
        P(nvnCommandBufferCopyTextureToBuffer)(&copy, &ta, NULL, &cp, (uintptr_t)(rb + 0xc000), 0);
        const uint8_t *p = (const uint8_t *)P(nvnCommandBufferEndRecording)(&copy);
        op_hdr h; memcpy(&h, p, sizeof h);
        const p_copy_b2t *upload = (const p_copy_b2t *)(p + 8);
        EXPECT("buffer to texture records source, snapshot and region", 1, h.op == OP_COPY_B2T && h.size == 200 &&
               upload->src == (uintptr_t)stage && upload->tex == (const tex_t *)(p + 72) && upload->tex->serial == CTX(&ta)->serial && !memcmp(&upload->r, &all, sizeof all));
        p += 200; memcpy(&h, p, sizeof h);
        const p_copy_stride *stride = (const p_copy_stride *)(p + 8);
        EXPECT("copy row stride recorded before copy back", 1, h.op == OP_COPY_STRIDE && h.size == 24 && !stride->image && stride->stride == 64);
        p += 24; memcpy(&h, p, sizeof h);
        const p_copy_b2t *download = (const p_copy_b2t *)(p + 8);
        EXPECT("texture to buffer records destination, snapshot and region", 1, h.op == OP_COPY_T2B && h.size == 200 &&
               download->src == (uintptr_t)(rb + 0xc000) && download->tex == (const tex_t *)(p + 72) && download->tex->serial == CTX(&ta)->serial && !memcmp(&download->r, &cp, sizeof cp));
        P(nvnCommandBufferFinalize)(&copy);

        P(nvnTextureWriteTexels)(&ta, NULL, &all, stage);
        uint8_t got[5 * 3 * 4]; P(nvnTextureReadTexels)(&ta, NULL, &sub, got);
        int bad = 0; for (int y = 0; y < 3; y++) for (int x = 0; x < 5; x++) for (int c = 0; c < 4; c++) bad += got[(y * 5 + x) * 4 + c] != PX(x + 2, y + 1, c);
        EXPECT("ReadTexels 5x3 sub-region byte for byte (pool storage)", 0, bad);
        uint8_t gs[4 * 40]; memset(gs, 0xEE, sizeof gs); P(nvnTextureReadTexelsStrided)(&ta, NULL, &all, gs, 40, 0);
        bad = 0; for (int y = 0; y < 4; y++) { for (int x = 0; x < 8; x++) for (int c = 0; c < 4; c++) bad += gs[y * 40 + x * 4 + c] != PX(x, y, c); for (int k = 32; k < 40; k++) bad += gs[y * 40 + k] != 0xEE; }
        EXPECT("ReadTexelsStrided stride 40 (row padding untouched)", 0, bad);
        P(nvnTextureFinalize)(&ta);
        // Packaged texture: the pool memory is the ground truth (block-linear); ReadTexels deswizzles and reads it directly
        uint8_t lin[16 * 8 * 4]; for (int y = 0; y < 8; y++) for (int x = 0; x < 16; x++) for (int c = 0; c < 4; c++) lin[(y * 16 + x) * 4 + c] = PX(x, y, c);
        NVNtexture tb; NVNpackagedTextureLayout lay = {{1, 0, 0, 0, 7, 0, 1, 0}};
        P(nvnTextureBuilderSetDefaults)(&b); P(nvnTextureBuilderSetWidth)(&b, 16); P(nvnTextureBuilderSetHeight)(&b, 8); P(nvnTextureBuilderSetFormat)(&b, NVN_FORMAT_RGBA8);
        P(nvnTextureBuilderSetPackagedTextureLayout)(&b, &lay); P(nvnTextureBuilderSetStorage)(&b, &rp, 0x10000); P(nvnTextureInitialize)(&tb, &b);
        nvn_texdesc dd = ((tex_t *)&tb)->d;
        if (nvn_swizzle(&dd, 0, 0, lin, 64, rb + 0x10000)) { printf("nvn_swizzle failed\n"); g_fail++; }
        NVNcopyRegion s2 = {3, 2, 0, 9, 5, 1}; uint8_t g2[9 * 5 * 4];
        P(nvnTextureReadTexels)(&tb, NULL, &s2, g2);
        bad = 0; for (int y = 0; y < 5; y++) for (int x = 0; x < 9; x++) for (int c = 0; c < 4; c++) bad += g2[(y * 9 + x) * 4 + c] != PX(x + 3, y + 2, c);
        EXPECT("ReadTexels packaged texture 9x5 (block-linear pool memory read directly)", 0, bad);
        P(nvnTextureFinalize)(&tb); P(nvnMemoryPoolFinalize)(&rp);
    }

    // 6b2. MINIMAL_LAYOUT storage: two 320x320 two-byte textures back to back, as before the mesh data in Tears of the Kingdom's Depths (GitHub issue #183). Each takes 204,800 bytes;
    // WriteTexels of the first must leave the second, and the bytes after both, alone
    {
        enum { bytes = 320 * 320 * 2, guard = 65536 };
        static uint8_t ms[2 * bytes + guard] __attribute__((aligned(16384)));
        static uint8_t px[bytes], back[bytes];
        memset(ms, 0xa7, sizeof ms);
        for (int i = 0; i < bytes; i++) px[i] = (uint8_t)(i * 19 + (i >> 8));
        NVNmemoryPoolBuilder mpb; NVNmemoryPool mp; P(nvnMemoryPoolBuilderSetDefaults)(&mpb); P(nvnMemoryPoolBuilderSetStorage)(&mpb, ms, sizeof ms);
        P(nvnMemoryPoolInitialize)(&mp, &mpb);
        NVNtexture mt[2]; NVNtextureBuilder b;
        for (int k = 0; k < 2; k++) {
            P(nvnTextureBuilderSetDevice)(&b, &dev); P(nvnTextureBuilderSetDefaults)(&b);
            P(nvnTextureBuilderSetSize2D)(&b, 320, 320); P(nvnTextureBuilderSetFlags)(&b, NVN_TEXTURE_FLAGS_MINIMAL_LAYOUT);
            P(nvnTextureBuilderSetFormat)(&b, k ? NVN_FORMAT_RGB565 : NVN_FORMAT_RGB5A1);
            P(nvnTextureBuilderSetStorage)(&b, &mp, k * bytes); P(nvnTextureInitialize)(&mt[k], &b);
            EXPECT("MINIMAL_LAYOUT 320x320 two-byte texture takes 204,800 bytes", bytes, P(nvnTextureGetStorageSize)(&mt[k]));
            NVNcopyRegion all = {0, 0, 0, 320, 320, 1};
            P(nvnTextureWriteTexels)(&mt[k], NULL, &all, px);
            int bad = 0; for (int i = (k + 1) * bytes; i < (int)sizeof ms; i++) bad += ms[i] != 0xa7;
            EXPECT("MINIMAL_LAYOUT WriteTexels leaves the storage after the texture alone", 0, bad);
            P(nvnTextureReadTexels)(&mt[k], NULL, &all, back);
            EXPECT("MINIMAL_LAYOUT texels read back as written", 0, memcmp(px, back, bytes));
        }
        P(nvnTextureFinalize)(&mt[0]); P(nvnTextureFinalize)(&mt[1]); P(nvnMemoryPoolFinalize)(&mp);
    }

    // Packaged H/D/W nibbles describe physical pitch independently of API SPARSE.
    {
        NVNtextureBuilder b = {0}; NVNpackagedTextureLayout layout={{3,4,0,0,0,0,0,0}};
        P(nvnTextureBuilderSetDevice)(&b,&dev);
        P(nvnTextureBuilderSetDefaults)(&b); P(nvnTextureBuilderSetSize2D)(&b,2052,1026);
        P(nvnTextureBuilderSetFormat)(&b,NVN_FORMAT_RGBA_ASTC_6x6); P(nvnTextureBuilderSetFlags)(&b,NVN_TEXTURE_FLAGS_IMAGE);
        P(nvnTextureBuilderSetPackagedTextureLayout)(&b,&layout);
        EXPECT("packaged width nibble reaches description",0x404,((tex_builder_t*)&b)->d.pkg_layout);
        EXPECT("packaged full tiles use padded pitch",0x120000,P(nvnTextureBuilderGetStorageSize)(&b));
        EXPECT("packaged pitch leaves public flags unchanged",NVN_TEXTURE_FLAGS_IMAGE,P(nvnTextureBuilderGetFlags)(&b));
        NVNtextureSparseTileLayout sparse; P(nvnTextureBuilderGetSparseTileLayout)(&b,&sparse);
        EXPECT("packaged pitch does not advertise sparse tiles",0,sparse.numTiledLevels);
        layout.layout[1]=0; P(nvnTextureBuilderSetPackagedTextureLayout)(&b,&layout);
        EXPECT("ordinary packaged pitch remains unpadded",0x102000,P(nvnTextureBuilderGetStorageSize)(&b));
        P(nvnTextureBuilderSetPackagedTextureLayout)(&b,NULL);
        EXPECT("clearing packaged layout clears width too",0,((tex_builder_t*)&b)->d.pkg_layout);
    }

    // 6c. Protect registered pool pages directly, as the renderer does before reading them.
    {
        static uint8_t wb_[256 << 10] __attribute__((aligned(16384)));
        NVNmemoryPoolBuilder wpb; NVNmemoryPool wp; P(nvnMemoryPoolBuilderSetDefaults)(&wpb); P(nvnMemoryPoolBuilderSetStorage)(&wpb, wb_, sizeof wb_);
        P(nvnMemoryPoolInitialize)(&wp, &wpb);
        uint8_t *store = wb_ + 0x10000;
        uint8_t data[512]; memset(data, 0x5a, sizeof data);
        uint64_t fa0, pr0, fa, pr, stamp = nvn_dirty_now();
        nvn_dirty_stats(&fa0, &pr0);
        nvn_dirty_protect(store, sizeof data);
        EXPECT("pool starts clean", 0, nvn_dirty_since(store, sizeof data, stamp));
        memset(store, 0xa5, sizeof data);
        nvn_dirty_stats(&fa, &pr); EXPECT("game write triggers ≥ 1 page fault (caught by the hook, no crash)", 1, fa - fa0 >= 1);
        EXPECT("game write marks the page dirty", 1, nvn_dirty_since(store, sizeof data, stamp));
        stamp = nvn_dirty_now(); nvn_dirty_protect(store, sizeof data);
        uint64_t fa1 = fa;
        EXPECT("reprotected data stays readable", 0xa5, store[0]);
        EXPECT("unchanged page stays clean", 0, nvn_dirty_since(store, sizeof data, stamp));
        nvn_dirty_stats(&fa, &pr); EXPECT("unchanged contents: page faults +0", 0, fa - fa1);

        // A kernel write into a protected page gets EFAULT until the host prepares the range.
        char path[1024]; snprintf(path, sizeof path, "%s/t_nvn_rd_XXXXXX", getenv("TMPDIR") ? getenv("TMPDIR") : "."); int fd = mkstemp(path);
        EXPECT("write test data", sizeof data, write(fd, data, sizeof data));
        ssize_t r0 = pread(fd, store, sizeof data, 0); int e0 = errno;
        EXPECT("without prepare: read() into protected pages returns -1 with EFAULT", 1, r0 == -1 && e0 == EFAULT);
        dm_guest_write_prepare(store, sizeof data);
        ssize_t r1 = pread(fd, store, sizeof data, 0);
        EXPECT("read() succeeds after prepare", sizeof data, r1);
        close(fd); unlink(path);
        nvn_dirty_stats(&fa, &pr);
        EXPECT("prepare unprotects one page", 1, pr - pr0);
        EXPECT("host write marks the page dirty", 1, nvn_dirty_since(store, sizeof data, stamp));
        EXPECT("host write reaches the pool", 0, memcmp(store, data, sizeof data));
        // A write beside the data dirties their shared page each time it is protected again.
        for (int i = 0; i < 3; i++) {
            stamp = nvn_dirty_now(); nvn_dirty_protect(store, sizeof data);
            store[sizeof data + i] ^= 0x5a;
            EXPECT("neighbor write dirties the shared page", 1, nvn_dirty_since(store, sizeof data, stamp));
            EXPECT("neighbor write leaves the data alone", 0, memcmp(store, data, sizeof data));
        }
        P(nvnMemoryPoolFinalize)(&wp);
        EXPECT("finalized pool is no longer tracked", 0, nvn_dirty_tracked(store, sizeof data));
    }

    // 6b3. A region that does not fit the level (a 3D texture's slices, a column past the edge) leaves the storage as it is, and one that fits is written
    {
        static uint8_t vm[1 << 16] __attribute__((aligned(16384))), was[1 << 16], px[16 * 16 * 8 * 4], back[16 * 16 * 8 * 4];
        NVNmemoryPoolBuilder mpb; NVNmemoryPool mp; P(nvnMemoryPoolBuilderSetDefaults)(&mpb); P(nvnMemoryPoolBuilderSetStorage)(&mpb, vm, sizeof vm); P(nvnMemoryPoolInitialize)(&mp, &mpb);
        NVNtexture t; NVNtextureBuilder b; P(nvnTextureBuilderSetDevice)(&b, &dev); P(nvnTextureBuilderSetDefaults)(&b); P(nvnTextureBuilderSetTarget)(&b, NVN_TEXTURE_TARGET_3D);
        P(nvnTextureBuilderSetSize3D)(&b, 16, 16, 8); P(nvnTextureBuilderSetFormat)(&b, NVN_FORMAT_RGBA8); P(nvnTextureBuilderSetStorage)(&b, &mp, 0); P(nvnTextureInitialize)(&t, &b);
        for (unsigned i = 0; i < sizeof px; i++) px[i] = (uint8_t)(i * 7 + 1);
        const NVNcopyRegion out[] = {{0, 0, 4, 16, 16, 8}, {0, 0, 8, 16, 16, 1}, {8, 0, 0, 16, 4, 1}, {0, 12, 7, 16, 8, 1}, {-4, 0, 0, 4, 4, 1}, {0, 0, -1, 4, 4, 1}}, all = {0, 0, 0, 16, 16, 8};
        memset(vm, 0x5a, sizeof vm); memcpy(was, vm, sizeof vm);
        for (unsigned i = 0; i < sizeof out / sizeof out[0]; i++) P(nvnTextureWriteTexels)(&t, NULL, &out[i], px);
        EXPECT("WriteTexels outside a 3D texture leaves the storage alone", 0, memcmp(was, vm, sizeof vm));
        P(nvnTextureWriteTexels)(&t, NULL, &all, px); P(nvnTextureReadTexels)(&t, NULL, &all, back);
        EXPECT("WriteTexels of a whole 3D texture reads back as written", 0, memcmp(px, back, sizeof px));
        P(nvnTextureFinalize)(&t); P(nvnMemoryPoolFinalize)(&mp);
    }
    // 6c2. WriteTexels region writes: the result must be byte-identical to "decode the whole level → patch the region → re-encode" (Metroid Dread's minimap writes one texel at a time, which used to cost a whole-level round trip each).
    //      RGBA8 100×37 (width not a whole number of GOBs), BC1 64×64 (4×4 blocks, 8 bytes per block), RGBA16F 33×17 two-layer array; several regions each, including 1×1, a whole row, GOB-crossing and the whole level
    {
        static uint8_t wtmem[1 << 18] __attribute__((aligned(16384)));
        NVNmemoryPoolBuilder wb2; NVNmemoryPool wtp; P(nvnMemoryPoolBuilderSetDevice)(&wb2, &dev); P(nvnMemoryPoolBuilderSetDefaults)(&wb2);
        P(nvnMemoryPoolBuilderSetStorage)(&wb2, wtmem, sizeof wtmem); P(nvnMemoryPoolBuilderSetFlags)(&wb2, 0x24); P(nvnMemoryPoolInitialize)(&wtp, &wb2);
        struct { int fmt, w, h, layers; int rg[5][4]; } cs[] = {
            {NVN_FORMAT_RGBA8, 100, 37, 1, {{0, 0, 1, 1}, {99, 36, 1, 1}, {13, 5, 40, 9}, {0, 20, 100, 1}, {0, 0, 100, 37}}},
            {NVN_FORMAT_RGBA_DXT1, 64, 64, 1, {{0, 0, 4, 4}, {60, 60, 4, 4}, {16, 8, 32, 20}, {0, 32, 64, 4}, {0, 0, 64, 64}}},
            {NVN_FORMAT_RGBA16F, 33, 17, 2, {{32, 16, 1, 1}, {1, 2, 30, 13}, {0, 0, 33, 1}, {5, 9, 17, 8}, {0, 0, 33, 17}}},
        };
        int bad = 0, n = 0; uint32_t seed = 12345;
        for (unsigned c = 0; c < sizeof cs / sizeof cs[0]; c++) {
            NVNtextureBuilder b; NVNtexture t; P(nvnTextureBuilderSetDevice)(&b, &dev); P(nvnTextureBuilderSetDefaults)(&b);
            P(nvnTextureBuilderSetTarget)(&b, cs[c].layers > 1 ? NVN_TEXTURE_TARGET_2D_ARRAY : NVN_TEXTURE_TARGET_2D);
            P(nvnTextureBuilderSetSize3D)(&b, cs[c].w, cs[c].h, cs[c].layers); P(nvnTextureBuilderSetFormat)(&b, cs[c].fmt);
            P(nvnTextureBuilderSetStorage)(&b, &wtp, 0); P(nvnTextureInitialize)(&t, &b);
            const tex_t *tt = (const tex_t *)&t; int bw, bh, bpb = nvn_fmt_bpb(cs[c].fmt, &bw, &bh);
            size_t lp = (size_t)((cs[c].w + bw - 1) / bw) * bpb, lr = (size_t)(cs[c].h + bh - 1) / bh;
            for (int k = 0; k < 5; k++) {
                for (size_t i = 0; i < tt->L.size; i++) wtmem[i] = (uint8_t)(seed = seed * 1103515245u + 12345u) >> 3;   // random old content
                static uint8_t want[1 << 18], lin[1 << 16], src[1 << 16];
                int x = cs[c].rg[k][0], y = cs[c].rg[k][1], w = cs[c].rg[k][2], h = cs[c].rg[k][3], z = cs[c].layers - 1;
                size_t wbb = (size_t)((w + bw - 1) / bw) * bpb, hbb = (size_t)(h + bh - 1) / bh;
                for (size_t i = 0; i < wbb * hbb; i++) src[i] = (uint8_t)(seed = seed * 1103515245u + 12345u) >> 5;
                memcpy(want, wtmem, tt->L.size);   // expected: decode the whole level, patch, re-encode (only the last layer)
                nvn_deswizzle(&tt->d, 0, (unsigned)z, want, lin, lp);
                for (size_t r = 0; r < hbb; r++) memcpy(lin + ((size_t)y / bh + r) * lp + (size_t)(x / bw) * bpb, src + r * wbb, wbb);
                nvn_swizzle(&tt->d, 0, (unsigned)z, lin, lp, want); (void)lr;
                NVNtextureView vw; P(nvnTextureViewSetDefaults)(&vw); P(nvnTextureViewSetLayers)(&vw, z, 1);
                NVNcopyRegion rg = {x, y, 0, w, h, 1};
                write_texels(tt, cs[c].layers > 1 ? (const view_t *)&vw : NULL, &rg, src, 0, 0);
                n++; if (memcmp(want, wtmem, tt->L.size)) bad++;
            }
            P(nvnTextureFinalize)(&t);
        }
        EXPECT("WriteTexels region write byte-identical to a whole-level round trip (15 cases)", 0, bad); EXPECT("WriteTexels region case count", 15, n);
        P(nvnMemoryPoolFinalize)(&wtp);
    }

    // 6c3. GPU copies mirrored into the destination's storage (nvn_tex_mirror_t2t / nvn_tex_mirror_b2t, the streamer's level copies): a region of a level copied from a texture of other
    //      dimensions (another block height) and a whole level, byte-identical to "decode the source level → patch the destination level → re-encode", with the rest of the pool untouched;
    //      RGBA8 and BC1; the same regions from a linear buffer with a padded row stride
    {
        static uint8_t mmem[1 << 18] __attribute__((aligned(16384)));
        NVNmemoryPoolBuilder mb; NVNmemoryPool mp; P(nvnMemoryPoolBuilderSetDevice)(&mb, &dev); P(nvnMemoryPoolBuilderSetDefaults)(&mb);
        P(nvnMemoryPoolBuilderSetStorage)(&mb, mmem, sizeof mmem); P(nvnMemoryPoolBuilderSetFlags)(&mb, 0x24); P(nvnMemoryPoolInitialize)(&mp, &mb);
        struct { int fmt, sw, dw; int rg[2][6]; } cs[] = {   // source sw×sw with 3 levels, destination dw×dw with 4 levels at pool offset 0x20000; regions (sx, sy, dx, dy, w, h): level 0 → 1, then level 1 → 2
            {NVN_FORMAT_RGBA8, 32, 64, {{8, 4, 4, 8, 16, 12}, {0, 0, 0, 0, 16, 16}}},
            {NVN_FORMAT_RGBA_DXT1, 64, 128, {{8, 4, 4, 8, 16, 12}, {0, 0, 0, 0, 32, 32}}},
        };
        int bad = 0, n = 0; uint32_t seed = 777;
        for (unsigned c = 0; c < sizeof cs / sizeof cs[0]; c++) {
            NVNtextureBuilder b; NVNtexture s, d; P(nvnTextureBuilderSetDevice)(&b, &dev); P(nvnTextureBuilderSetDefaults)(&b); P(nvnTextureBuilderSetTarget)(&b, NVN_TEXTURE_TARGET_2D); P(nvnTextureBuilderSetFormat)(&b, cs[c].fmt);
            P(nvnTextureBuilderSetSize3D)(&b, cs[c].sw, cs[c].sw, 1); P(nvnTextureBuilderSetLevels)(&b, 3); P(nvnTextureBuilderSetStorage)(&b, &mp, 0); P(nvnTextureInitialize)(&s, &b);
            P(nvnTextureBuilderSetSize3D)(&b, cs[c].dw, cs[c].dw, 1); P(nvnTextureBuilderSetLevels)(&b, 4); P(nvnTextureBuilderSetStorage)(&b, &mp, 0x20000); P(nvnTextureInitialize)(&d, &b);
            const tex_t *ts = (const tex_t *)&s, *td = (const tex_t *)&d; int bw, bh, bpb = nvn_fmt_bpb(cs[c].fmt, &bw, &bh);
            for (int k = 0; k < 2; k++) {
                static uint8_t want[1 << 18], slin[1 << 16], dlin[1 << 16], src[1 << 16];
                unsigned sl = (unsigned)k, dl = (unsigned)k + 1; int sx = cs[c].rg[k][0], sy = cs[c].rg[k][1], dx = cs[c].rg[k][2], dy = cs[c].rg[k][3], w = cs[c].rg[k][4], h = cs[c].rg[k][5];
                size_t slp = (size_t)(((cs[c].sw >> sl) + bw - 1) / bw) * bpb, dlp = (size_t)(((cs[c].dw >> dl) + bw - 1) / bw) * bpb, wbb = (size_t)((w + bw - 1) / bw) * bpb, hbb = (size_t)(h + bh - 1) / bh;
                NVNcopyRegion sr = {sx, sy, 0, w, h, 1}, dr = {dx, dy, 0, w, h, 1};
                for (size_t i = 0; i < sizeof mmem; i++) mmem[i] = (uint8_t)(seed = seed * 1103515245u + 12345u) >> 3;
                memcpy(want, mmem, sizeof mmem);
                nvn_deswizzle(&ts->d, sl, 0, ts->mem, slin, slp); nvn_deswizzle(&td->d, dl, 0, td->mem, dlin, dlp);
                for (size_t r = 0; r < hbb; r++) memcpy(dlin + ((size_t)dy / bh + r) * dlp + (size_t)(dx / bw) * bpb, slin + ((size_t)sy / bh + r) * slp + (size_t)(sx / bw) * bpb, wbb);
                nvn_swizzle(&td->d, dl, 0, dlin, dlp, want + 0x20000);
                n++; if (nvn_tex_mirror_t2t(ts, sl, 0, &sr, td, dl, 0, &dr) || memcmp(want, mmem, sizeof mmem)) bad++;
                for (size_t i = 0; i < sizeof mmem; i++) mmem[i] = (uint8_t)(seed = seed * 1103515245u + 12345u) >> 3;
                memcpy(want, mmem, sizeof mmem);
                size_t row = wbb + 16; for (size_t i = 0; i < row * hbb; i++) src[i] = (uint8_t)(seed = seed * 1103515245u + 12345u) >> 5;
                nvn_deswizzle(&td->d, dl, 0, td->mem, dlin, dlp);
                for (size_t r = 0; r < hbb; r++) memcpy(dlin + ((size_t)dy / bh + r) * dlp + (size_t)(dx / bw) * bpb, src + r * row, wbb);
                nvn_swizzle(&td->d, dl, 0, dlin, dlp, want + 0x20000);
                n++; if (nvn_tex_mirror_b2t(td, dl, 0, &dr, src, row, row * hbb) || memcmp(want, mmem, sizeof mmem)) bad++;
            }
            P(nvnTextureFinalize)(&s); P(nvnTextureFinalize)(&d);
        }
        EXPECT("copies mirrored into the destination's storage, byte-identical to a level round trip (8 cases)", 0, bad); EXPECT("copy mirror case count", 8, n);
        P(nvnMemoryPoolFinalize)(&mp);
    }

    // 6d. Lifecycle: suspend drains submitted work and blocks new submissions until resume.
    {
        P(nvnCommandBufferBeginRecording)(&cb); P(nvnCommandBufferBarrier)(&cb, 0); NVNcommandHandle hsmall = P(nvnCommandBufferEndRecording)(&cb);
        P(nvnQueueSubmitCommands)(&q, 1, &hsmall);
        uint64_t f = mtl_last_fence();
        dm_gfx_suspend(1);
        EXPECT("submitted work complete when suspend returns", 1, mtl_wait(f, 0));
        g_sq = &q; g_sh = hsmall; g_sub = P(nvnQueueSubmitCommands); atomic_store(&g_sstarted, 0); atomic_store(&g_sdone, 0);
        pthread_t th; pthread_create(&th, NULL, susp_thr, NULL);
        int started = wait_started();
        EXPECT("during suspend another thread entered submit and has not returned", 1, started && !atomic_load(&g_sdone));
        dm_gfx_suspend(0);
        pthread_join(th, NULL);
        EXPECT("that submit is let through and returns after resume", 1, atomic_load(&g_sdone));
        EXPECT("the resumed submission advances the fence", f + 1, mtl_last_fence());
        P(nvnQueueFinish)(&q);
    }

    // 6e. A three-image swapchain wraps at the fourth acquire with pacing enabled.
    {
        nvn_present_config(60, 0);
        NVNwindowBuilder wb2; NVNwindow w2; P(nvnWindowBuilderSetDevice)(&wb2, &dev); P(nvnWindowBuilderSetDefaults)(&wb2);
        NVNtexture *sc3[3] = {&sc[0], &sc[1], &sc[0]};
        P(nvnWindowBuilderSetTextures)(&wb2, 3, sc3); P(nvnWindowInitialize)(&w2, &wb2); P(nvnWindowSetPresentInterval)(&w2, 1);
        int ix;
        for (int k = 0; k < 3; k++) {
            P(nvnWindowAcquireTexture)(&w2, NULL, &ix);
            P(nvnQueuePresentTexture)(&q, &w2, ix);
        }
        P(nvnWindowAcquireTexture)(&w2, NULL, &ix);
        EXPECT("4th acquire returns texture 0", 0, ix);
        P(nvnQueuePresentTexture)(&q, &w2, ix);
        P(nvnWindowAcquireTexture)(&w2, NULL, &ix);
        EXPECT("5th acquire returns texture 1", 1, ix);
        P(nvnWindowFinalize)(&w2);
        nvn_present_config(0, 0);
    }
    P(nvnWindowFinalize)(&win); P(nvnTextureFinalize)(&sc[0]); P(nvnTextureFinalize)(&sc[1]);

    // 7. Unimplemented functions: return 0, report a failure, report only once
    // Use whichever function is still unimplemented (a fixed name went stale twice: nvnBufferBuilderSetDefaults, then nvnBufferBuilderGetDevice, were implemented and crash on NULL)
    unsigned ui = 0; while (ui < NVN_NFUNC && nvn_slot[ui].fn != (void *)nvn_unimpl_entry) ui++;
    EXPECT("an unimplemented function is left to test", 1, ui < NVN_NFUNC);
    if (ui == NVN_NFUNC) ui = 0;   // (the checks below then fail instead of reading past nvn_names)
    printf("unimplemented function under test: %s\n", nvn_names[ui]);
    ((void (*)(void *))proc(nvn_names[ui]))(NULL); ((void (*)(void *))proc(nvn_names[ui]))(NULL);
    EXPECT("unimplemented function marked as reported ([RED]) after a call", 1, g_unimpl_seen[ui] > 0);
    EXPECT("unimplemented function count 2", 2, nvn_slot[ui].cnt);

    // 8. A texture buffer as 2D rows for wrapped 1D fetches (x & 0x3FFF, x >> 14): full rows back to back, one short row rounded to the alignment
    {
        uint32_t w, h, row;
        EXPECT("256 R32 elements: one row", 1, nvn_tbuf_rows(256, 4, 64, &w, &h, &row) && w == 256 && h == 1 && row == 1024);
        EXPECT("10 R32 elements: one row rounded up to the 64-byte alignment", 1, nvn_tbuf_rows(10, 4, 64, &w, &h, &row) && w == 10 && h == 1 && row == 64);
        EXPECT("16384 RGBA32F elements: exactly one full row", 1, nvn_tbuf_rows(16384, 16, 256, &w, &h, &row) && w == 16384 && h == 1 && row == 262144);
        EXPECT("16385 R32 elements: two rows of 16384", 1, nvn_tbuf_rows(16385, 4, 64, &w, &h, &row) && w == 16384 && h == 2 && row == 65536);
        EXPECT("1,048,576 R32 elements: 64 rows", 1, nvn_tbuf_rows(1048576, 4, 64, &w, &h, &row) && w == 16384 && h == 64 && row == 65536);
        EXPECT("no elements: no rows", 0, nvn_tbuf_rows(0, 4, 64, &w, &h, &row));
        EXPECT("several rows whose alignment would break the wrapped address: refused", 0, nvn_tbuf_rows(20000, 4, 3, &w, &h, &row));
    }

    // 9. Shader-code pools (nvn_pools.c "Shader-code pools", DM_VK_PLACE_SHADER_POOLS=0, the Android default): the table of live SHADER_CODE pools, which uses are program
    // addresses (not placed for) and which hand the GPU data (placed for). The stub does no placement.
    {
        g_shp_place = 0; g_shp_log = 0;
        static uint8_t shm[3][64 * 1024] __attribute__((aligned(4096)));
        NVNmemoryPoolBuilder sb2; NVNmemoryPool sp[3];
        for (int i = 0; i < 3; i++) {
            P(nvnMemoryPoolBuilderSetDevice)(&sb2, &dev); P(nvnMemoryPoolBuilderSetDefaults)(&sb2);
            P(nvnMemoryPoolBuilderSetStorage)(&sb2, shm[i], sizeof shm[i]); P(nvnMemoryPoolBuilderSetFlags)(&sb2, i == 2 ? 0x24 : 0x64);   // two SHADER_CODE pools, one not
            P(nvnMemoryPoolInitialize)(&sp[i], &sb2);
        }
        uint64_t a0 = (uint64_t)(uintptr_t)shm[0], a1 = (uint64_t)(uintptr_t)shm[1], a2 = (uint64_t)(uintptr_t)shm[2], lo = 0, n = 0;
        EXPECT("shader pools: two in the table", 2, atomic_load(&g_shp_n));
        EXPECT("shader pools: code inside one is readable", 1, nvn_shader_code_readable(a0 + 0x100, 0x200));
        EXPECT("shader pools: code past its end is not", 0, nvn_shader_code_readable(a0 + sizeof shm[0] - 0x10, 0x20));
        EXPECT("shader pools: a pool without SHADER_CODE is not", 0, nvn_shader_code_readable(a2 + 0x100, 0x10));
        EXPECT("shader pools: the pool's address is a program-address use", 1, shp_use(SHK_ADDR, a1, sizeof shm[1], NULL, NULL));
        EXPECT("shader pools: and is not placed for", 1, shp_skip(SHK_ADDR, a1, sizeof shm[1]));
        EXPECT("shader pools: a buffer object is not placed for", 1, shp_skip(SHK_BUFOBJ, a1 + 0x1000, 0x100));
        EXPECT("shader pools: a uniform buffer is a data use", 2, shp_use(SHK_UBO, a1 + 0x2000, 0x100, &lo, &n));
        EXPECT("shader pools: its range", 1, lo == a1 + 0x2000 && n == 0x100);
        EXPECT("shader pools: a size not known runs to the pool's end", 1, shp_use(SHK_COPY, a1 + 0x3000, 0, &lo, &n) == 2 && lo == a1 + 0x3000 && n == sizeof shm[1] - 0x3000);
        EXPECT("shader pools: an address in another pool is not theirs", 0, shp_use(SHK_UBO, a2 + 0x10, 0x10, NULL, NULL));
        EXPECT("shader pools: GetBufferAddress still answers the storage address", (long long)a0, P(nvnMemoryPoolGetBufferAddress)(&sp[0]));
        P(nvnMemoryPoolFinalize)(&sp[0]);
        EXPECT("shader pools: Finalize takes it out of the table", 1, atomic_load(&g_shp_n) == 1 && !nvn_shader_code_readable(a0 + 0x100, 0x10) && nvn_shader_code_readable(a1 + 0x100, 0x10));
        P(nvnMemoryPoolFinalize)(&sp[1]); P(nvnMemoryPoolFinalize)(&sp[2]);
        EXPECT("shader pools: none left", 0, atomic_load(&g_shp_n));
        g_shp_place = 1;
    }

    // 10. Pools only textures use (hle_nvnpool.c late_use): a large pool is not placed for its address alone, and whole at its first use by a buffer or a command
    {
        static uint8_t lm[3][128 * 1024] __attribute__((aligned(4096)));
        NVNmemoryPoolBuilder lb; NVNmemoryPool lp[3];
        late_on = 1;
        for (int i = 0; i < 3; i++) {
            P(nvnMemoryPoolBuilderSetDevice)(&lb, &dev); P(nvnMemoryPoolBuilderSetDefaults)(&lb);
            P(nvnMemoryPoolBuilderSetStorage)(&lb, lm[i], i == 2 ? 4096 : sizeof lm[i]); P(nvnMemoryPoolBuilderSetFlags)(&lb, 0x24);
            P(nvnMemoryPoolInitialize)(&lp[i], &lb);
        }
        EXPECT("late pools: the two large ones", 2, atomic_load(&g_latepool_n));
        need_n = soon_n = 0;
        EXPECT("late pools: the address is answered", (long long)(uintptr_t)lm[0], P(nvnMemoryPoolGetBufferAddress)(&lp[0]));
        EXPECT("late pools: and nothing placed for it", 0, need_n + soon_n);
        P(nvnMemoryPoolGetBufferAddress)(&lp[2]);
        EXPECT("late pools: a small one is placed at once", 1, soon_n);
        shp_bind(SHK_UBO, (uint64_t)(uintptr_t)lm[1] + 64, 64);
        EXPECT("late pools: a use of a pool never asked for its address takes it out only", 1, need_n == 0 && atomic_load(&g_latepool_n) == 1);
        P(nvnMemoryPoolGetBufferAddress)(&lp[1]);
        EXPECT("late pools: its address then places it as before", 2, soon_n);
        shp_bind(SHK_COPY, (uint64_t)(uintptr_t)lm[0] + sizeof lm[0] - 4, 0);
        EXPECT("late pools: a command places the whole pool", 1, need_n == 1 && need_a == (uint64_t)(uintptr_t)lm[0] && need_len == sizeof lm[0] && !atomic_load(&g_latepool_n));
        P(nvnMemoryPoolFinalize)(&lp[0]);
        P(nvnMemoryPoolBuilderSetStorage)(&lb, lm[0], sizeof lm[0]); P(nvnMemoryPoolInitialize)(&lp[0], &lb); P(nvnMemoryPoolGetBufferAddress)(&lp[0]);
        NVNbufferBuilder bb2; NVNbuffer bu; P(nvnBufferBuilderSetDevice)(&bb2, &dev); P(nvnBufferBuilderSetDefaults)(&bb2); P(nvnBufferBuilderSetStorage)(&bb2, &lp[0], 256, 256);
        P(nvnBufferInitialize)(&bu, &bb2);
        EXPECT("late pools: a buffer places the whole pool", 1, need_n == 2 && need_len == sizeof lm[0] && !atomic_load(&g_latepool_n));
        P(nvnMemoryPoolFinalize)(&lp[0]); P(nvnMemoryPoolInitialize)(&lp[0], &lb); P(nvnMemoryPoolFinalize)(&lp[0]);
        EXPECT("late pools: Finalize takes it out", 0, atomic_load(&g_latepool_n));
        P(nvnMemoryPoolFinalize)(&lp[1]); P(nvnMemoryPoolFinalize)(&lp[2]);
        late_on = 0;
    }

    printf("== %d checks, %d failed ==\n", g_n, g_fail);
    return g_fail != 0;
}

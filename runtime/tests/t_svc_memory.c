// Exercise the production dispatcher with real backing, including protection
// failures and concurrent operations. No alternate allocator implementation.
#include "base/dm.h"
#include <assert.h>
#include <errno.h>
#include <signal.h>
#include <stdatomic.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

static int memory_mprotect(void *addr, size_t size, int prot);
static void *memory_mmap(void *addr, size_t size, int prot, int flags, int fd, off_t offset);
static _Noreturn void memory_abort(void);
static int memory_getpagesize(void) {
#ifdef TEST_PAGE_16K
    assert(getpagesize() <= 0x4000);
    return 0x4000;
#else
    return getpagesize();
#endif
}
#define getpagesize memory_getpagesize
#define mprotect memory_mprotect
#define mmap memory_mmap
#define abort memory_abort
#define DM_TEST_ALIAS_HISTORY
static uint64_t test_total, test_avail;
#define RAM_READ(t, a) (*(t) = test_total, *(a) = test_avail)
#define POOL_RESERVE ((int64_t)1 << 20)
#include "guest/handle_table.h"
#include "guest/shared_memory.h"
#include "guest/hle_svc.c"
#undef abort
#undef mprotect
#undef mmap
#undef getpagesize

static module_t test_modules[2];
module_t *g_mod = test_modules;
int g_nmod;
struct dm_flags g_flag;
__thread dm_guest_local_memory dm_guest_local;
uint32_t sf_send_sync_request(uint32_t h, uint32_t *m, uint64_t size) { abort(); }
void hlecount_svc(int num) { (void)num; }
int svc_thread(int num, uint64_t *regs) { (void)num; (void)regs; return 0; }
void dm_backtrace(uint64_t fp) { (void)fp; }
void guest_clock_read_wait(void) {}
uint64_t guest_ns(void) { return 0; }
uint64_t now_ns(void) { return 0; }
uint64_t guest_ticks(void) { return 0x123456789a; }
uint64_t dm_entropy64(void) { return 0; }
int thr_limit_used(void) { return 0; }
void dm_thread_host_spawn(int on) { (void)on; }
int64_t dm_thread_ticks(uint32_t h, uint64_t core, uint32_t *res) { *res = h == 0xFFFF8000u && core == UINT64_MAX ? 0 : 0xE401; return 1920; }   // t_thread_answers has the real one
// This fixture calls the SVC dispatcher directly, without rewritten guest gates.
void gate_obs_set(int id, void (*fn)(uint64_t *, int)) { (void)id; (void)fn; }
void dm_fault_explain_register(void (*fn)(void *)) { (void)fn; }
module_t *module_of(const void *p) {
    uintptr_t a = (uintptr_t)p;
    for (int i = 0; i < g_nmod; ++i) {
        uintptr_t b = (uintptr_t)g_mod[i].base;
        if (a >= b && a - b < g_mod[i].size) return &g_mod[i];
        if (g_mod[i].patch_off < 0 && a >= b + g_mod[i].patch_off && a < b) return &g_mod[i];
    }
    return NULL;
}

#ifdef TEST_REAL_DIRTY
#include "gpu/nvn_dirty.h"
static void (*write_prepare)(void *, size_t);
static int (*fault_hook)(void *, int, void *);
void dm_fault_hook_register(int (*fn)(void *, int, void *)) { fault_hook = fn; }
void dm_guest_write_prep_register(void (*fn)(void *, size_t)) { write_prepare = fn; }
static void memory_fault(int sig, siginfo_t *info, void *ctx) {
    if (fault_hook && fault_hook(info->si_addr, 1, ctx)) return;
    _exit(128 + sig);
}
#endif
static _Atomic unsigned prepares, protects;
static uintptr_t readonly_base;
static size_t readonly_size;
void dm_guest_write_prepare(void *addr, size_t size) {
    atomic_fetch_add(&prepares, 1);
#ifdef TEST_REAL_DIRTY
    if (write_prepare) write_prepare(addr, size);
#endif
    if (readonly_size && (uintptr_t)addr < readonly_base + readonly_size && readonly_base < (uintptr_t)addr + size) {
        assert(!mprotect((void *)readonly_base, readonly_size, PROT_READ | PROT_WRITE));
        readonly_size = 0;
    }
}

static int fail_protect, fail_mmap;
static uint64_t *failure_regs, failure_input[3];
static int64_t failure_mapped;
static size_t failure_heap;
static int failure_nmap;
static unsigned failure_prepares;
static int memory_mprotect(void *addr, size_t size, int prot) {
    size_t pg = memory_getpagesize();
    assert(!((uintptr_t)addr & (pg - 1)) && !(size & (pg - 1)) && size);
    atomic_fetch_add(&protects, 1);
    if (fail_protect) { errno = EACCES; return -1; }
    return mprotect(addr, size, prot);
}
static void *memory_mmap(void *addr, size_t size, int prot, int flags, int fd, off_t offset) {
    if (fail_mmap == 2) { assert(!munmap(addr, size)); fail_mmap = 0; errno = ENOMEM; return MAP_FAILED; }
    if (fail_mmap) { errno = EACCES; return MAP_FAILED; }
    return mmap(addr, size, prot, flags, fd, offset);
}
static _Noreturn void memory_abort(void) {
    // Only the production fatal path reaches this wrapper; assertion failures
    // cannot pass these checks. No guest return or metadata publication allowed.
    if (!fail_protect || errno != EACCES || !failure_regs ||
        memcmp(failure_regs, failure_input, sizeof failure_input) ||
        g_alias_mapped != failure_mapped || g_heap_cur != failure_heap ||
        g_nmap != failure_nmap || prepares != failure_prepares) _exit(78);
    _exit(77);
}
enum { P = 0x1000, BAD = 0xd401, OOM = 0xd001, LIMIT = 0x10801 };
static uintptr_t alias, stack, heap;
static uint64_t call(unsigned svc, uint64_t x0, uint64_t x1, uint64_t x2) {
    uint64_t r[31] = {x0, x1, x2}; svc_dispatch(svc, r, 0); return r[0];
}
static uint64_t pages(int commit, uintptr_t a, size_t n) { return call(commit ? 0x2c : 0x2d, a, n, 0); }
static uint64_t resize(size_t n) { return call(1, 0, n, 0); }
static uint64_t map(uintptr_t d, uintptr_t s, size_t n) { return call(4, d, s, n); }
static uint64_t unmap(uintptr_t d, uintptr_t s, size_t n) { return call(5, d, s, n); }
static uint64_t info(unsigned id) {
    uint64_t r[31] = {0, id}; svc_dispatch(0x29, r, 0); assert(!r[0]); return r[1];
}
typedef struct { uint64_t base, size; uint32_t state, attr, perm, ipc, device, reserved; } memory_info;
static memory_info query(uintptr_t a) {
    uint8_t out[57]; memset(out, 0xa7, sizeof out);
    uint64_t r[31] = {(uintptr_t)(out + 1), 0, a}; svc_dispatch(6, r, 0);
    assert(!r[0] && !r[1] && out[0] == 0xa7);
    for (unsigned i = 41; i < sizeof out; ++i) assert(out[i] == 0xa7);
    memory_info m; memcpy(&m, out + 1, sizeof m);
    assert(!m.ipc && !m.device && !m.reserved && m.size && a >= m.base && a - m.base < m.size);
    return m;
}
static void expect(uintptr_t a, uintptr_t base, size_t size, unsigned state, unsigned attr, unsigned perm) {
    memory_info m = query(a);
    assert(m.base == base && m.size == size && m.state == state && m.attr == attr && m.perm == perm);
}
static void fatal(unsigned svc, uint64_t x0, uint64_t x1, uint64_t x2) {
    fflush(NULL); pid_t pid = fork(); assert(pid >= 0);
    if (!pid) {
        alarm(5);
        uint64_t r[31] = {x0, x1, x2}; failure_regs = r;
        memcpy(failure_input, r, sizeof failure_input);
        failure_mapped = g_alias_mapped; failure_heap = g_heap_cur;
        // Releases first replace the mapping, then fall back to mprotect. Both
        // must fail to exercise the fatal path without publishing metadata.
        failure_nmap = g_nmap; failure_prepares = prepares; fail_protect = fail_mmap = 1;
        svc_dispatch(svc, r, 0); _exit(79);
    }
    int status; assert(waitpid(pid, &status, 0) == pid);
    assert(WIFEXITED(status) && WEXITSTATUS(status) == 77);
}

static void alias_lifecycle(void) {
    assert(!pages(1, alias + 4 * P, 4 * P));
    memset((void *)(alias + 4 * P), 0x53, 4 * P);
    assert(!pages(1, alias + 6 * P, 4 * P));
    assert(g_alias_mapped == 6 * P);
    expect(alias + 7 * P, alias + 4 * P, 6 * P, 5, 0, 3);
    expect((uintptr_t)g_as, (uintptr_t)g_as, alias + 4 * P - (uintptr_t)g_as, 0, 0, 0);
    expect(alias + DM_GAME_MEM_ALIAS, alias + 10 * P, heap - alias - 10 * P, 0, 0, 0);
    for (size_t i = 0; i < 4 * P; ++i) assert(((uint8_t *)alias)[4 * P + i] == 0x53);
    for (size_t i = 8 * P; i < 10 * P; ++i) assert(((uint8_t *)alias)[i] == 0);
    unsigned before = protects;
    assert(!pages(1, alias + 4 * P, 6 * P) && protects == before);
    assert(!pages(0, alias + 5 * P, P));
    expect(alias + 5 * P, alias + 5 * P, P, 0, 0, 0);
    expect(alias + 6 * P, alias + 6 * P, 4 * P, 5, 0, 3);
    assert(*(uint8_t *)(alias + 4 * P) == 0x53 && *(uint8_t *)(alias + 6 * P) == 0x53);
    assert(!pages(1, alias + 5 * P, P));
    for (size_t i = 0; i < P; ++i) assert(((uint8_t *)alias)[5 * P + i] == 0);
    assert(*(uint8_t *)(alias + 4 * P) == 0x53);
    assert(!pages(0, alias, 16 * P) && !pages(0, alias, 16 * P) && !g_alias_mapped);
    // First commit of a logical sibling after its host page was writable must
    // clear retained bytes, even though that logical page was never committed.
    size_t pg = memory_getpagesize();
    assert(!pages(1, alias, P));
    if (pg > P) {
        memset((void *)(alias + P), 0xa9, P);
        assert(!pages(1, alias + P, P));
        for (size_t i = 0; i < P; ++i) assert(((uint8_t *)alias)[P + i] == 0);
    }
    assert(!pages(0, alias, pg));
    assert(pages(1, alias, 0) == 0xca01 && pages(1, alias + 1, P) == 0xcc01);
    assert(pages(1, alias, P + 1) == 0xca01 && pages(1, alias - P, P) == 0xdc01);
    assert(pages(1, UINTPTR_MAX - P + 1, 2 * P) == 0xdc01);
    assert(pages(1, alias + g_alias_cap - P, 2 * P) == 0xdc01);
}

static void ownership(void) {
    assert(!pages(1, alias, 16 * P));
    memset((void *)alias, 0x34, 16 * P);
    assert(!map(stack + 32 * P, alias + P, P)); assert(stack_room(stack + 32 * P) == stack + 16 * P);
    memset((void *)(stack + 16 * P), 0x51, 16 * P);   // a host function on a one-page stack: the room below it can be written, and is free to the game
    assert(!query(stack + 20 * P).state);
    assert(!map(stack + 28 * P, alias + 2 * P, P)); assert(stack_room(stack + 32 * P) == stack + 29 * P);
    assert(!unmap(stack + 28 * P, alias + 2 * P, P) && !unmap(stack + 32 * P, alias + P, P)); memset((void *)alias, 0x34, 16 * P);
    assert(!map(stack + P, alias + P, 2 * P));
    expect(alias + P, alias + P, 2 * P, 5, 1, 0);
    expect(alias, alias, P, 5, 0, 3);
    expect(alias + 3 * P, alias + 3 * P, 13 * P, 5, 0, 3);
    expect(stack + P, stack + P, 2 * P, 0xb, 0, 3);
    assert(map(stack + 8 * P, alias + 2 * P, P) == BAD);
    assert(map(stack + 2 * P, alias + 8 * P, P) == BAD);
    assert(pages(0, alias, 4 * P) == BAD);
    // SDK StandardAllocator extends committed windows across existing stacks.
    // Recommit must preserve the borrowed source and its authoritative copy.
    assert(!pages(1, alias, 4 * P));
    assert(!pages(0, alias, P));
    assert(!pages(1, alias, 4 * P)); // initializes a hole beside the borrowed source
    assert(!pages(1, alias + 15 * P, 2 * P));
    expect(alias + P, alias + P, 2 * P, 5, 1, 0);
    assert(*(uint8_t *)(alias + P) == 0x34);
    expect(UINTPTR_MAX, 1ull << 39, 0 - (1ull << 39), 0x10, 0, 0);
    assert(call(2, alias + P, P, 3) == BAD && call(3, alias + P, P, 0) == BAD);
    assert(unmap(stack + P, alias + P, P) == BAD);
    assert(unmap(stack + P, alias + 4 * P, 2 * P) == BAD);
    assert(!pages(0, alias, P) && !pages(1, alias, P));
    assert(*(uint8_t *)(alias + P) == 0x34);
    memset((void *)(stack + P), 0x76, 2 * P);
    readonly_base = alias; readonly_size = memory_getpagesize();
    assert(!mprotect((void *)readonly_base, readonly_size, PROT_READ));
    assert(!unmap(stack + P, alias + P, 2 * P) && !readonly_size);
    for (size_t i = P; i < 3 * P; ++i) assert(((uint8_t *)alias)[i] == 0x76);
    expect(alias + P, alias, 17 * P, 5, 0, 3);
    assert(!pages(0, alias, 17 * P));
    assert(map(stack, alias, P) == BAD);
    assert(map(stack + 1, alias, P) == 0xcc01 && map(stack, alias, 0) == 0xca01);
    assert(map(alias, alias, P) == 0xdc01 && map(stack, UINTPTR_MAX - P + 1, 2 * P) == BAD);
    assert(resize(0x1000) == 0xCA01 && resize(0x201000) == 0xCA01 && !g_heap_cur);   // the heap grows in 2 MB steps: ResultInvalidSize, not a failed mprotect
    assert(!resize(4 * 1024 * 1024));
    assert(!map(stack, heap + 3 * 1024 * 1024, P));
    assert(resize(2 * 1024 * 1024) == BAD && g_heap_cur == 4 * 1024 * 1024);
    assert(!resize(6 * 1024 * 1024));
    *(uint8_t *)stack = 0x91;
    assert(!unmap(stack, heap + 3 * 1024 * 1024, P));
    assert(*(uint8_t *)(heap + 3 * 1024 * 1024) == 0x91);
    assert(!resize(0));
}

// The loaded image on a 4 KiB host. Only the first page is executable.
static uint32_t transfer(uintptr_t addr, size_t bytes, unsigned perm, uint32_t want) {
    uint64_t r[31] = {0, addr, bytes, perm};
    svc_dispatch(0x15, r, 0);
    assert(r[0] == want);
    if (want) return 0;
    assert(r[1] <= UINT32_MAX && h_slot((uint32_t)r[1]));
    return (uint32_t)r[1];
}
static void small_module(void) {
    uint8_t *b = mmap(NULL, 0xc000, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    assert(b != MAP_FAILED);
    g_mod[0] = (module_t){.base=b, .size=0xc000, .text_end=0x1000, .text_rx_end=0x1000, .ro_off=0x1000, .data_off=0x2000,
        .patch_off=0x8000, .key_page_off=0x4000, .key_page_size=0x4000, .loaded=1};
    g_nmod = 1;
    expect((uintptr_t)b + 0x2000, (uintptr_t)b + 0x2000, 0x2000, 4, 0, 3);
    assert(!map(stack, (uintptr_t)b + 0x2000, P));
    assert(!unmap(stack, (uintptr_t)b + 0x2000, P));
    // A static buffer can be lent too, code cannot.
    assert(transfer((uintptr_t)b, 0x1000, 0, BAD) == 0);
    dm_object_release(dm_handle_take(transfer((uintptr_t)b + 0x3000, 0x1000, 0, 0), DM_TRANSFER_MEMORY));
    g_nmod = 0; memset(g_mod, 0, sizeof test_modules); assert(!munmap(b, 0xc000));
}

static void module_sources(void) {
    uint8_t *b = mmap(NULL, 0x20000, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    assert(b != MAP_FAILED);
    g_mod[0] = (module_t){.base=b, .size=0x20000, .text_end=0x2800, .text_rx_end=0x4000, .ro_off=0x2800,
        .data_off=0x3000, .patch_off=0x1e000, .key_page_off=0x8000, .key_page_size=0x4000, .loaded=1};
    g_nmod = 1;
    assert(!mprotect(b, 0x4000, PROT_READ));
    assert(!mprotect(b + 0x8000, 0x4000, PROT_READ));
    assert(!mprotect(b + 0x1c000, 0x4000, PROT_READ));
    assert(map(stack, (uintptr_t)b + 0x3000, P) == BAD);
    assert(map(stack, (uintptr_t)b + 0x7000, 2 * P) == BAD);
    assert(map(stack, (uintptr_t)b + 0x1b000, 2 * P) == BAD);
    assert(!map(stack, (uintptr_t)b + 0x4000, P));
    expect((uintptr_t)b + 0x4000, (uintptr_t)b + 0x4000, P, 4, 1, 0);
    expect((uintptr_t)b + 0x8000, (uintptr_t)b + 0x8000, 0x4000, 4, 0, 1);
    *(uint8_t *)stack = 0x62;
    assert(!unmap(stack, (uintptr_t)b + 0x4000, P) && b[0x4000] == 0x62);
    g_mod[0].nro = 1;
    assert(!map(stack, (uintptr_t)b + 0x4000, P));
    assert(!svc_nro_deactivate(&g_mod[0]) && g_mod[0].loaded);
    assert(!unmap(stack, (uintptr_t)b + 0x4000, P));
    assert(svc_nro_deactivate(&g_mod[0]) && !g_mod[0].loaded);
    assert(map(stack, (uintptr_t)b + 0x4000, P) == BAD);
    g_nmod = 0; memset(g_mod, 0, sizeof test_modules); assert(!munmap(b, 0x20000));
}

// A module with the patch area before the base and a second one after the image (patch_nso.py TWO, EA SPORTS FC 27's 185.6 MB of text): data and bss end at the back area,
// which is reported as CodeData+RX and is no mapping source, like a patch area after the image
static void module_back_patch(void) {
    uint8_t *a = mmap(NULL, 0x30000, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0), *b = a + 0x8000;
    assert(a != MAP_FAILED);
    g_mod[0] = (module_t){.base=b, .size=0x28000, .text_end=0x2800, .text_rx_end=0x4000, .ro_off=0x2800, .data_off=0x3000, .patch_off=-0x8000, .patch_len=0x4000, .image_size=0x28000,
        .file_image_len=0x4000, .key_page_off=0x10000, .key_page_size=0x4000, .back_off=0x20000, .back_len=0x8000, .loaded=1};
    g_nmod = 1;
    assert(!mprotect(b, 0x4000, PROT_READ));
    assert(!mprotect(b + 0x10000, 0x4000, PROT_READ));
    assert(!mprotect(b + 0x20000, 0x8000, PROT_READ));
    expect((uintptr_t)b - 0x8000, (uintptr_t)b - 0x8000, 0x4000, 4, 0, 5);
    expect((uintptr_t)b + 0x4000, (uintptr_t)b + 0x4000, 0xc000, 4, 0, 3);
    expect((uintptr_t)b + 0x14000, (uintptr_t)b + 0x14000, 0xc000, 4, 0, 3);
    expect((uintptr_t)b + 0x20000, (uintptr_t)b + 0x20000, 0x8000, 4, 0, 5);
    expect((uintptr_t)b + 0x27000, (uintptr_t)b + 0x20000, 0x8000, 4, 0, 5);
    assert(map(stack, (uintptr_t)b + 0x1f000, 2 * P) == BAD);
    assert(map(stack, (uintptr_t)b + 0x20000, P) == BAD);
    assert(!map(stack, (uintptr_t)b + 0x14000, P));
    assert(!unmap(stack, (uintptr_t)b + 0x14000, P));
    g_nmod = 0; memset(g_mod, 0, sizeof test_modules); assert(!munmap(a, 0x30000));
}

// Apple has no pthread_barrier. The gate makes races deterministic at entry,
// without assumptions about which operation wins the memory-state lock.
typedef struct { pthread_mutex_t mu; pthread_cond_t cv; unsigned waiting; } gate;
static void gate_wait(gate *g) {
    assert(!pthread_mutex_lock(&g->mu));
    if (++g->waiting == 2) assert(!pthread_cond_broadcast(&g->cv));
    else while (g->waiting < 2) assert(!pthread_cond_wait(&g->cv, &g->mu));
    assert(!pthread_mutex_unlock(&g->mu));
}
typedef struct { gate *start; unsigned svc; uint64_t a, b, c, result; } task;
static void *compete(void *arg) {
    task *t = arg; gate_wait(t->start); t->result = call(t->svc, t->a, t->b, t->c); return NULL;
}
static void race(task *a, task *b) {
    gate g = {PTHREAD_MUTEX_INITIALIZER, PTHREAD_COND_INITIALIZER, 0};
    a->start = b->start = &g; pthread_t ta, tb;
    assert(!pthread_create(&ta, NULL, compete, a) && !pthread_create(&tb, NULL, compete, b));
    assert(!pthread_join(ta, NULL) && !pthread_join(tb, NULL));
    assert(!pthread_cond_destroy(&g.cv) && !pthread_mutex_destroy(&g.mu));
}
static void concurrency(void) {
    for (unsigned i = 0; i < 40; ++i) {
        task h = {.svc=1, .b=8 * 1024 * 1024}, p = {.svc=0x2c, .a=alias, .b=8 * 1024 * 1024};
        race(&h, &p);
        if (DM_GAME_MEM_MAP_LIMIT) assert((!h.result && p.result == LIMIT) || (h.result == LIMIT && !p.result));
        else assert(!h.result && !p.result);
        assert(info(I_UsedMem) == DM_GAME_MEM_USED + g_heap_cur + (DM_GAME_MEM_MAP_LIMIT ? g_alias_mapped : 0));
        assert(!pages(0, alias, p.b) && !resize(0));
        assert(!pages(1, alias, P));
        task m = {.svc=4, .a=stack, .b=alias, .c=P}, d = {.svc=0x2d, .a=alias, .b=P};
        race(&m, &d);
        assert((!m.result && d.result == BAD) || (m.result == BAD && !d.result));
        if (!m.result) assert(!unmap(stack, alias, P));
        assert(!pages(0, alias, P));
        assert(!resize(4 * 1024 * 1024));
        m.b = heap + 3 * 1024 * 1024; h.b = 2 * 1024 * 1024;
        race(&m, &h);
        assert((!m.result && h.result == BAD) || (m.result == BAD && !h.result));
        if (!m.result) assert(!unmap(stack, m.b, P));
        assert(!resize(0));
        assert(!pages(1, alias, 2 * P));
        m.b = alias;
        task other = {.svc=4, .a=stack + 0x4000, .b=alias, .c=P};
        race(&m, &other);
        assert((!m.result && other.result == BAD) || (m.result == BAD && !other.result));
        assert(!unmap(m.result ? other.a : m.a, alias, P));
        other.a = stack; other.b = alias + P;
        race(&m, &other);
        assert((!m.result && other.result == BAD) || (m.result == BAD && !other.result));
        assert(!unmap(stack, m.result ? other.b : m.b, P));
        assert(!pages(0, alias, 2 * P));
    }
}
// UnmapMemory gives the destination's whole host pages back (guest_drop_pages): the source has the bytes, the pages of the destination inside the range read zero on Linux
// (MADV_DONTNEED), the host pages at its edges are untouched, and the range stays readable and writable. Elsewhere (Darwin: a hint that keeps the contents) nothing is dropped
static void unmap_gives_pages_back(void) {
    size_t pg = memory_getpagesize(), n = 8 * pg;
    uintptr_t sa = alias + 64 * pg;
    uintptr_t d = (stack + 0x80000 + pg - 1) / pg * pg + (pg > P ? P : 0);   // with host pages over 4 KiB the range starts 4 KiB into one and ends 4 KiB into another
    assert(!pages(1, sa, n));
    memset((void *)sa, 0x5a, n);
    assert(!map(d, sa, n));
    memset((void *)d, 0x77, n);   // the thread's stack in use
    if (pg > P) { memset((void *)(d - P), 0x33, P); memset((void *)(d + n), 0x44, P); }   // a neighbour's 4 KiB pages in the edge host pages
    assert(!unmap(d, sa, n));
    for (size_t i = 0; i < n; i++) assert(((uint8_t *)sa)[i] == 0x77);   // the contents moved back
    if (pg > P) assert(*(uint8_t *)(d - P) == 0x33 && *(uint8_t *)(d + n) == 0x44);
#ifdef __linux__
    uintptr_t lo = (d + pg - 1) / pg * pg, hi = (d + n) / pg * pg;
    assert(hi - lo >= 6 * pg);
    for (uintptr_t a = lo; a < hi; a++) assert(*(uint8_t *)a == 0);   // the host pages inside the range are zero again
    for (uintptr_t a = d; a < lo; a++) assert(*(uint8_t *)a == 0x77);   // an edge host page is kept whole
    for (uintptr_t a = hi; a < d + n; a++) assert(*(uint8_t *)a == 0x77);
#endif
    memset((void *)d, 0x11, n);   // still writable
    assert(!pages(0, sa, n));
}
static void fragmented_queries(void) {
    // Independent byte-sized model checks word boundaries and free runs across
    // the alias partition. Preserve every live page's marker on overlapping maps.
    enum { N = 160 };
    unsigned char live[N] = {0}; uint32_t rng = 0x13579b;
    for (unsigned step = 0; step < 1000; ++step) {
        rng = rng * 1664525 + 1013904223; unsigned first = rng % N;
        rng = rng * 1664525 + 1013904223; unsigned n = 1 + rng % (N - first);
        int commit = (rng >> 20) & 1;
        assert(!pages(commit, alias + first * P, n * P));
        for (unsigned i = first; i < first + n; ++i) {
            if (commit) {
                assert(*(uint8_t *)(alias + i * P) == (live[i] ? 0x57 : 0));
                *(uint8_t *)(alias + i * P) = 0x57;
            }
            live[i] = commit;
        }
        unsigned total = 0;
        for (unsigned i = 0; i < N; ++i) {
            total += live[i];
            unsigned lo = i, hi = i + 1;
            while (lo && live[lo - 1] == live[i]) --lo;
            while (hi < N && live[hi] == live[i]) ++hi;
            uintptr_t b = !live[i] && !lo ? (uintptr_t)g_as : alias + lo * P;
            uintptr_t e = !live[i] && hi == N ? heap : alias + hi * P;
            expect(alias + i * P, b, e - b, live[i] ? 5 : 0, 0, live[i] ? 3 : 0);
        }
        assert(g_alias_mapped == total * P);
    }
    assert(!pages(0, alias, N * P));
}
static void lazy_commit(void) {
    size_t n = DM_GAME_APP_POOL - DM_GAME_MEM_USED, pg = memory_getpagesize();
    char *resident = malloc(n / pg); assert(resident);
    assert(!pages(1, alias, n));
    assert(!mincore((void *)alias, n, resident));
    size_t count = 0;
    for (size_t i = 0; i < n / pg; ++i) count += !!(resident[i] & MINCORE_INCORE);
    assert(count < 32); // metadata scans must not fault the anonymous backing in
    ((uint8_t *)alias)[0] = 0x98;
    assert(!pages(0, alias, pg) && !pages(1, alias, pg));
    for (size_t i = 0; i < pg; ++i) assert(((uint8_t *)alias)[i] == 0);
    assert(!pages(0, alias, n)); free(resident);
}
static void metadata_limit(void) {
    assert(!pages(1, alias, (MAX_MAP + 1) * P));
    for (unsigned i = 0; i < MAX_MAP; ++i) assert(!map(stack + i * P, alias + i * P, P));
    unsigned before = protects;
    assert(map(stack + MAX_MAP * P, alias + MAX_MAP * P, P) == 0xce01);
    assert(protects == before && g_nmap == MAX_MAP);
    expect(alias + MAX_MAP * P, alias + MAX_MAP * P, P, 5, 0, 3);
    // Releasing one destination makes its metadata available again.
    assert(!unmap(stack + 123 * P, alias + 123 * P, P));
    assert(!map(stack + 123 * P, alias + MAX_MAP * P, P));
    assert(protects == before + 1);
    for (unsigned i = 0; i < MAX_MAP; ++i)
        assert(!unmap(stack + i * P, alias + (i == 123 ? MAX_MAP : i) * P, P));
    assert(!pages(0, alias, (MAX_MAP + 1) * P));
}
#ifdef TEST_REAL_DIRTY
static _Atomic int dirty_done;
static void *protect_worker(void *unused) {
    (void)unused;
    while (!atomic_load(&dirty_done)) nvn_dirty_protect((void *)alias, P);
    return NULL;
}
static void dirty_integration(void) {
    struct sigaction sa = {.sa_sigaction=memory_fault, .sa_flags=SA_SIGINFO};
    sigemptyset(&sa.sa_mask);
    assert(!sigaction(SIGBUS, &sa, NULL) && !sigaction(SIGSEGV, &sa, NULL));
    size_t pg = memory_getpagesize(); assert(pg > P);
    assert(!pages(1, alias, 2 * pg));
    nvn_dirty_add_range((void *)alias, P);
    nvn_dirty_add_range((void *)(alias + P), P);
    *(uint8_t *)alias = 0x29;
    for (unsigned i = 0; i < 20; ++i) {
        nvn_dirty_protect((void *)alias, P);
        nvn_dirty_protect((void *)(alias + P), P);
        uint64_t stamp = nvn_dirty_now();
        assert(!pages(0, alias + P, P) && !pages(1, alias + P, P));
        assert(nvn_dirty_since((void *)alias, P, stamp));
        assert(nvn_dirty_since((void *)(alias + P), P, stamp));
        assert(*(uint8_t *)alias == 0x29 && *(uint8_t *)(alias + P) == 0);
        assert(!map(stack, alias, P));
        *(uint8_t *)stack = 0x29;
        nvn_dirty_protect((void *)alias, P); stamp = nvn_dirty_now();
        assert(!unmap(stack, alias, P));
        assert(nvn_dirty_since((void *)alias, P, stamp));
    }
    pthread_t thread; assert(!pthread_create(&thread, NULL, protect_worker, NULL));
    for (unsigned i = 0; i < 1000; ++i) {
        assert(!pages(0, alias + P, P) && !pages(1, alias + P, P));
        assert(!map(stack, alias, P)); *(uint8_t *)stack = 0x29;
        assert(!unmap(stack, alias, P));
        assert(*(uint8_t *)alias == 0x29 && *(uint8_t *)(alias + P) == 0);
    }
    atomic_store(&dirty_done, 1); assert(!pthread_join(thread, NULL));
    nvn_dirty_remove_range((void *)alias); nvn_dirty_remove_range((void *)(alias + P));
    assert(!pages(0, alias, 2 * pg));
    puts("real GPU dirty tracking: shared-page recommit, copyback and concurrent protection passed");
}
#endif
static void failures(void) {
    fatal(0x2c, alias, 0x4000, 0);
    assert(!pages(1, alias, 0x4000));
    fatal(0x2d, alias, 0x4000, 0);
    fatal(4, stack, alias, P);
    assert(!pages(0, alias, 0x4000));
    fatal(1, 0, 0x200000, 0);
    assert(!resize(0x200000)); fatal(1, 0, 0, 0); assert(!resize(0));
}
static void release_fallback(void) {
    size_t pg = memory_getpagesize();
    assert(!pages(1, alias, pg));
    memset((void *)alias, 0x53, pg);
    fail_mmap = 1;
    assert(!pages(0, alias, pg));
    assert(!g_alias_mapped);
    expect(alias, (uintptr_t)g_as, heap - (uintptr_t)g_as, 0, 0, 0);
    fail_mmap = 0;
    // The fallback retained the old backing: recommit must still clear it.
    assert(!pages(1, alias, pg));
    for (size_t i = 0; i < pg; ++i) assert(((uint8_t *)alias)[i] == 0);
    assert(!pages(0, alias, pg));
    assert(!resize(0x200000));
    fail_mmap = 1;
    assert(!resize(0) && !g_heap_cur);
    fail_mmap = 0;
}
// Exercise the real host helper through SDK-shaped test entry points. Its stack
// allocation must reach MapMemory as guest backing and outlive SDK copyback.
#include "guest/hle_guestthread.c"
static void (*helper_entry)(void *);
static void *helper_arg, *helper_stack;
static size_t helper_size;
static int helper_started, helper_destroyed, helper_freed;
void dm_thread_mark_host(void) {}
uint32_t thr_cur_handle(void) { return 0x1001; }
static void *helper_malloc(size_t n) {
    assert(n < 0x200000); assert(!resize(0x200000));
    return (void *)(heap + 32); // unaligned allocation, like SDK malloc
}
static void helper_free(void *p) {
    assert(p == (void *)(heap + 32) && helper_destroyed);
    assert(*(uint8_t *)helper_stack == 0x87); // DestroyThread already copied back
    helper_freed = 1; assert(!resize(0));
}
static int helper_create(void *tt, void (*fn)(void *), void *arg, void *source, size_t n, int prio) {
    (void)tt; (void)prio; helper_entry = fn; helper_arg = arg; helper_stack = source; helper_size = n;
    return (int)map(stack, (uintptr_t)source, n);
}
static void helper_start(void *tt) { (void)tt; helper_entry(helper_arg); helper_started = 1; }
static void helper_wait(void *tt) { (void)tt; assert(helper_started); }
static void helper_destroy(void *tt) {
    (void)tt; assert(!unmap(stack, (uintptr_t)helper_stack, helper_size)); helper_destroyed = 1;
}
static int older_sdk;
void *guest_sym(const char *name) {
    if (!strcmp(name, "_ZN2nn7nlibsdk4heap14TlsHeapCentral8AllocPhyEPvm")) return older_sdk ? helper_malloc : NULL;
    if (!strcmp(name, "_ZN2nn7nlibsdk4heap14TlsHeapCentral9AllocPhy_EPvm")) return NULL;
    if (!strcmp(name, "malloc")) return helper_malloc;
    if (!strcmp(name, "free")) return helper_free;
    if (!strcmp(name, "_ZN2nn2os12CreateThreadEPNS0_10ThreadTypeEPFvPvES3_S3_mi")) return helper_create;
    if (!strcmp(name, "_ZN2nn2os11StartThreadEPNS0_10ThreadTypeE")) return helper_start;
    if (!strcmp(name, "_ZN2nn2os10WaitThreadEPNS0_10ThreadTypeE")) return helper_wait;
    if (!strcmp(name, "_ZN2nn2os13DestroyThreadEPNS0_10ThreadTypeE")) return helper_destroy;
    assert(0); return NULL;
}
static void helper_body(void *arg) { assert(arg == &helper_started); *(uint8_t *)stack = 0x87; }
static void guest_helper(void) {
    void *tt = dm_guest_thread_spawn(helper_body, &helper_started, 9, 0x10000);
    assert(helper_started && !helper_destroyed && !helper_freed);
    assert(resize(0) == BAD);
    dm_guest_thread_join(tt); assert(helper_freed && !g_nmap && !g_heap_cur);
}
static void *init_worker(void *arg) { *(uint64_t *)arg = info(I_AliasAddr); return NULL; }
// Host reads of guest storage (dm_guest_read_mapped, the Vulkan replay's uploads): a page whose bitmap bit still says mapped but that is already inaccessible (the guest unmapping
// it during the copy: Mario Kart World 1.8.0 docked, SEGV_ACCERR on vk-replay) reads as zeros without a fault, and after Unmap the pages read as zeros from the bitmap
static void read_mapped_race(void) {
    uintptr_t a = alias + 40 * P; int64_t before = g_alias_mapped; static uint8_t buf[8 * P];
    assert(!pages(1, a, 8 * P));
    memset((void *)a, 0x5a, 8 * P);
    memset(buf, 1, sizeof buf); assert(dm_guest_read_mapped(buf, a, 8 * P) == 0);
    for (size_t i = 0; i < 8 * P; ++i) assert(buf[i] == 0x5a);
    // the second half inaccessible while its bits are still set (real mprotect: the test's wrapper counts protections)
    assert(!mprotect((void *)(a + 4 * P), 4 * P, PROT_NONE));
    memset(buf, 1, sizeof buf); assert(dm_guest_read_mapped(buf, a + 0x800, 8 * P - 0x800) == 4);
    for (size_t i = 0; i < 4 * P - 0x800; ++i) assert(buf[i] == 0x5a);
    for (size_t i = 4 * P - 0x800; i < 8 * P - 0x800; ++i) assert(buf[i] == 0);
    assert(!mprotect((void *)(a + 4 * P), 4 * P, PROT_READ | PROT_WRITE));
    assert(!pages(0, a, 8 * P) && g_alias_mapped == before);
    memset(buf, 1, sizeof buf); assert(dm_guest_read_mapped(buf, a, 8 * P) == 8);
    for (size_t i = 0; i < 8 * P; ++i) assert(buf[i] == 0);
}
// A reported total below the pool (hle_svc.c reported_total: low_ram_app_pool_mb, DM_APP_POOL_MB): GetInfo's totals report it, the map limit stays the pool's, so a map past
// it succeeds; a memory read whose used memory, reported as is, comes within 64 MiB of it lifts it to the pool for the session. The profile's pool is small here, so any read lifts
static void reported_lower(void) {
    const size_t half = DM_GAME_APP_POOL / 2, past = half - DM_GAME_MEM_USED + P;
    assert(reported_total() == DM_GAME_APP_POOL);                                 // no key, no switch: the pool
    g_rep_total = half;
    assert(!pages(1, alias, past));                                              // past the reported total: not refused
    assert(g_rep_total == half);
    uint64_t used = info(I_UsedNonSys);                                          // the read past the total: lifted
    assert(used == half + P && g_rep_total == DM_GAME_APP_POOL);
    assert(info(I_AddressSpaceSize) == 1ull << 39 && !info(I_ShadowStackSize) && !info(I_TransferMemoryHint));
    assert(info(I_TotalMem) == DM_GAME_APP_POOL && info(I_TotalNonSys) == DM_GAME_APP_POOL && info(I_UsedMem) == used);
    assert(!pages(0, alias, g_alias_cap) && !g_alias_mapped);
}
// The SDK allocator's AllocPhy_ in small: maps; when that is refused, unmaps what was freed and still mapped, if anything, and maps once more
static uint64_t sdk_cached; static int sdk_calls;
static int sdk_alloc(void *heap, void *p, size_t n) {
    (void)heap; sdk_calls++;
    if (!pages(1, (uint64_t)p, n)) return 0;
    if (!sdk_cached) return 12;
    assert(!pages(0, alias + 0x1000000, sdk_cached)); sdk_cached = 0;
    return pages(1, (uint64_t)p, n) ? 12 : 0;
}
static void ask_back(void) {
    const uint64_t G = UINT64_C(1) << 30, S = 1000000000; const size_t n = 4 * P, c = 64 * P; uint64_t now = 100 * S; void *a = (void *)alias;
    assert(!ram_short(0, 0) && ram_short(11 * G, G) && !ram_short(11 * G, 2 * G) && !ram_short(15 * G, G) && ram_short(15 * G, G / 4));
#define ALLOC() (sdk_calls = 0, alloc_phy(sdk_alloc, NULL, a, n, now))
    test_total = 11 * G; test_avail = 4 * G; assert(!pages(1, alias + 0x1000000, c)); sdk_cached = c;
    assert(!ALLOC() && sdk_cached == c && g_alias_mapped == n + c);          // room: the freed pages stay mapped
    assert(!pages(0, alias, n)); test_avail = G; assert(!ALLOC() && sdk_cached == c);   // looked a moment ago
    assert(!pages(0, alias, n)); now += S; assert(!ALLOC() && !sdk_cached && sdk_calls == 1 && g_alias_mapped == n);   // short: given back, and the map went in
    assert(!pages(0, alias, n)); now += 10 * S; assert(!ALLOC() && sdk_calls == 1);      // it brought little: left alone for a minute
    assert(!pages(0, alias, n)); now += 60 * S; assert(!ALLOC() && sdk_calls == 2 && g_alias_mapped == n && !t_ask);   // nothing to give back: the game does not see a failure
    now += 100 * S; assert(!ALLOC() && sdk_calls == 1 && !t_ask);            // pages mapped already need no memory: no refusal
    // DM_MEM_PRETEND_MB: a 15 GB device that decides like one of 12 GB, with as much less free
    uint64_t mt = 15 * G, ma = 5 * G; mem_pretend_to(12 * G, &mt, &ma); assert(mt == 12 * G && ma == 2 * G && ram_tight(mt, ma));
    mem_pretend_to(16 * G, &mt, &ma); mem_pretend_to(0, &mt, &ma); assert(mt == 12 * G && ma == 2 * G);   // no larger than the device, and off
    mem_pretend_to(8 * G, &mt, &ma); assert(mt == 8 * G && ma == MEM_PRETEND_LEAST);                       // nothing left: never 0, which means not known
    mt = ma = 0; mem_pretend_to(12 * G, &mt, &ma); assert(!mt && !ma);
    // a quarter of RAM free, not yet short: only once per ASK_GROWN of growth, and only on a device of 12 GB or less
    assert(ram_tight(11 * G, 2 * G) && !ram_tight(11 * G, 3 * G) && !ram_tight(15 * G, G) && !ram_tight(0, 0));
    #define FRESH() (assert(!pages(0, alias, n)), now += 100 * S)
    uint64_t grown = atomic_load(&g_alias_mapped); test_avail = 2 * G;
    FRESH(); assert(!pages(1, alias + 0x1000000, c)); sdk_cached = c;
    atomic_store(&g_ask_base, grown); assert(!ALLOC() && sdk_cached == c);               // no growth: left alone
    FRESH(); atomic_store(&g_ask_base, g_alias_mapped - ASK_GROWN);                      // (the test's region is small: the mark moves instead of the mapped bytes; it wraps, as the sum does)
    test_avail = 4 * G; assert(!ALLOC() && sdk_cached == c);                             // room
    FRESH(); test_avail = 2 * G; assert(!ALLOC() && !sdk_cached && g_alias_mapped == n && atomic_load(&g_ask_base) == n);   // given back, the mark follows
    FRESH(); assert(!pages(1, alias + 0x1000000, c)); sdk_cached = c; assert(!ALLOC() && sdk_cached == c);   // and it is not asked again until it grew
    assert(!pages(0, alias + 0x1000000, c)); sdk_cached = 0; atomic_store(&g_ask_base, 0);
#undef FRESH
    assert(!pages(0, alias, n) && !g_alias_mapped); test_total = test_avail = 0;
#undef ALLOC
}
// A full pool: past it only after the SDK gave back what it had, by POOL_RESERVE at most, and not on a device short of memory
static void pool_reserve(void) {
    const uint64_t G = UINT64_C(1) << 30, now = 1, a = alias + 0x1800000, cache = alias + 0x1000000;
    const size_t n = 4 * P, c = 64 * P, all = DM_GAME_APP_POOL - DM_GAME_MEM_USED;
    test_total = 12 * G; test_avail = 6 * G; g_ask_next = UINT64_MAX;   // (no ask-back in between)
#define ALLOC(at, size) (sdk_calls = 0, alloc_phy(sdk_alloc, NULL, (void *)(at), size, now))
    assert(!pages(1, alias, all - c) && !pages(1, cache, c) && t_refused == 0);
    atomic_store(&g_phy_seen, 0);   // full, and AllocPhy_ never came through here: refused once, the same size asked again gets the reserve, another size does not
    assert(pages(1, a, n) == LIMIT && pages(1, a, P) == LIMIT && pages(1, a, n) == LIMIT && !pages(1, a, n) && g_alias_mapped == all + n);
    assert(!t_refused && !pages(0, a, n) && pages(1, a, n) == LIMIT); t_refused = 0;       // a map that went through ends the row
    sdk_cached = c; assert(!ALLOC(a, n) && sdk_calls == 1 && !sdk_cached && g_alias_mapped == all - c + n);   // given back: no reserve
    assert(!pages(0, a, n) && !pages(1, cache, c));
    test_avail = G; assert(ALLOC(a, n) && g_alias_mapped == all);        // a device short of memory
    test_avail = 6 * G; assert(!ALLOC(a, n) && sdk_calls == 2 && g_alias_mapped == all + n && !t_reserve);
    assert(info(I_UsedMem) == info(I_TotalMem));                                           // never more used than there is
    assert(ALLOC(a + n, POOL_RESERVE) && g_alias_mapped == all + n);                       // the reserve ends
    assert(!pages(1, a + n, P) && pages(1, a + 2 * n, POOL_RESERVE) == LIMIT && !pages(0, a + n, P));       // a map from elsewhere has no cache behind it: the reserve at once, no more than it
#undef ALLOC
    // an older SDK, which keeps nothing back: its plain maps get the reserve, under the same conditions
    assert(!pages(0, a, n) && g_alias_mapped == all); older_sdk = 1; atomic_store(&g_sdk_older, -1);
    test_avail = G; assert(pages(1, a, n) == LIMIT); test_avail = 6 * G;
    assert(!pages(1, a, n) && !pages(1, a + n, POOL_RESERVE - n) && pages(1, a + POOL_RESERVE, P) == LIMIT && info(I_UsedMem) == info(I_TotalMem));
    older_sdk = 0; atomic_store(&g_sdk_older, -1);
    assert(!pages(0, alias, g_alias_cap) && !g_alias_mapped); atomic_store(&g_ask_next, 0); test_total = test_avail = 0;
}
static void alias_mapping_history(void) {
    size_t pg = (size_t)memory_getpagesize();
    uint64_t before = atomic_load(&g_alias_history_seq);
    alias_change c;
    assert(!pages(1, alias, pg));
    assert(alias_history_read(before + 1, &c));
    assert(c.commit && c.lo == alias && c.hi == alias + pg && c.start_ns && c.end_ns >= c.start_ns);
    assert(!pages(1, alias, pg) && atomic_load(&g_alias_history_seq) == before + 1);
    assert(!pages(0, alias, pg));
    assert(alias_history_read(before + 2, &c));
    assert(!c.commit && c.lo == alias && c.hi == alias + pg && c.end_ns >= c.start_ns);

    for (unsigned i = 0; i < ALIAS_HISTORY_SIZE; i++) {
        assert(!pages(1, alias, pg) && !pages(0, alias, pg));
    }
    assert(!alias_history_read(before + 2, &c));
    assert(alias_history_read(atomic_load(&g_alias_history_seq), &c) && !c.commit);
}
// GetInfo(CoreMask): the cores the game's file names; cores 0 to 2 without a usable file or with DM_GAME_CORES=0. One answer for the whole run, so each case is a process
static void core_answers(void) {
    static const struct { const char *file, *on; uint64_t want; } k[] = {
        {NULL, NULL, 7}, {"0x3f", NULL, 0x3f}, {"0x7", NULL, 7}, {"0x3f", "0", 7}, {"0x3f", "1", 0x3f}, {"0x7", "1", 7}, {NULL, "1", 7}, {"", "1", 7}, {"0", "1", 7}, {"junk", "1", 7}, {"0x1ff", "1", 7}};
    for (unsigned i = 0; i < sizeof k / sizeof *k; i++) {
        pid_t c = fork(); int st = -1;
        if (!c) {
            if (k[i].file) setenv("DM_NPDM_CORES", k[i].file, 1); else unsetenv("DM_NPDM_CORES");
            if (k[i].on) setenv("DM_GAME_CORES", k[i].on, 1); else unsetenv("DM_GAME_CORES");
            uint64_t v = info(I_CoreMask); setenv("DM_GAME_CORES", "1", 1); setenv("DM_NPDM_CORES", "0x3f", 1);
            // a game picks a core for a thread so: each of its wanted cores alone must leave one, and one outside the file none
            for (unsigned c = 0; c < 8; c++) if (!!(v & 1u << c) != !!(k[i].want & 1u << c)) _exit(2);
            _exit(v == k[i].want && info(I_CoreMask) == v ? 0 : 1);
        }
        assert(c > 0 && waitpid(c, &st, 0) == c && WIFEXITED(st) && !WEXITSTATUS(st));
    }
}
// A call the host does not have: one [RED] line that names the call and the game, and the answer stays success
static void absent_call(void) {
    int err = dup(2), p[2]; assert(!pipe(p)); fflush(stderr); dup2(p[1], 2);
    uint64_t r[31] = {5, 6, 7};
    assert(!svc_dispatch(0x4B, r, 0) && !r[0]); r[0] = 9; assert(!svc_dispatch(0x4B, r, 0) && !r[0]);
    fflush(stderr); dup2(err, 2); close(err); close(p[1]);
    char s[1024]; ssize_t n = read(p[0], s, sizeof s - 1); close(p[0]); assert(n > 0); s[n] = 0;
    char *line = strstr(s, "[RED] svc"); char game[17]; snprintf(game, sizeof game, "%016llx", (unsigned long long)info(I_ProgramId));
    assert(line && strstr(line, "0x4b (CreateCodeMemory)") && strstr(line, game) && !strstr(line + 1, "[RED] svc"));
}
// GetInfo(PriorityMask): what the game's file allows, else nn::os's range; never 0. ThreadTickCount under both its numbers, and a handle that names no thread
static void priority_answers(void) {
    static const struct { const char *file; uint64_t want; } k[] = {
        {NULL, UINT64_C(0x0FFFFFFFF0000000)}, {"0xffffffff0000000", UINT64_C(0x0FFFFFFFF0000000)}, {"0xf00000000000", UINT64_C(0xf00000000000)}, {"0", UINT64_C(0x0FFFFFFFF0000000)}, {"junk", UINT64_C(0x0FFFFFFFF0000000)},
        {"0xfff", UINT64_C(0x0FFFFFFFF0000000)}};   // the kernel's own priorities: such a program does not start on a console
    for (unsigned i = 0; i < sizeof k / sizeof *k; i++) {
        if (k[i].file) setenv("DM_NPDM_PRIO", k[i].file, 1); else unsetenv("DM_NPDM_PRIO");
        assert(info(I_PriorityMask) == k[i].want);
    }
    unsetenv("DM_NPDM_PRIO");
    for (unsigned i = 0; i < 2; i++) {
        uint64_t id = i ? 0xF0000002 : I_ThreadTickCount, r[31] = {0, id, 0xFFFF8000u, UINT64_MAX}, bad[31] = {0, id, 0, UINT64_MAX};
        svc_dispatch(0x29, r, 0); assert(!r[0] && r[1] == 1920);
        svc_dispatch(0x29, bad, 0); assert(bad[0] == 0xE401);
    }
    uint64_t tick[31] = {7, 8}; svc_dispatch(0x1E, tick, 0); assert(tick[0] == 0x123456789a && tick[1] == 8);   // GetSystemTick has no result code: the count itself is in x0
    uint64_t p[31] = {0, 0xFFFF8001u}; svc_dispatch(0x24, p, 0); assert(!p[0] && p[1] > 0x50 && p[1] < 0x1000);   // GetProcessId
}
// QueryMemory from address 0 to the end, as a program that lists its memory does: ranges join up, each holds its address, the last is inaccessible and ends at 2^64
static void address_space_walk(void) {
    uint64_t a = 0; unsigned n = 0, seen = 0; memory_info m;
    do {
        m = query(a);
        assert(m.base <= a && m.size && (m.base + m.size > a || !(m.base + m.size)) && ++n < 4096);
        if (a >= (uintptr_t)g_as && a < (uintptr_t)g_as + g_reserve) seen = 1;
        assert(m.state != 0x10 || m.base + m.size == 0);
        a = m.base + m.size;
    } while (a);
    assert(seen && m.state == 0x10 && !m.perm);
    m = query(UINT64_MAX); assert(m.state == 0x10 && m.base + m.size == 0);
    m = query((uintptr_t)g_as - 1); assert(m.state == 0 && m.base + m.size == (uintptr_t)g_as && m.base < (uintptr_t)g_as - 0x1000);
}
// Map / UnmapPhysicalMemory name what is wrong with their arguments
static void physical_arguments(void) {
    const struct { uint64_t a, n, want; } k[] = {{alias + 1, 0x1000, 0xCC01}, {alias + 1, 0, 0xCC01}, {alias, 0, 0xCA01}, {alias, 0x1001, 0xCA01}, {alias - 0x1000, 0x1000, 0xDC01}, {alias, UINT64_MAX & ~0xfffull, 0xDC01}, {heap, 0x1000, 0xDC01}};
    for (unsigned i = 0; i < sizeof k / sizeof *k; i++) for (int s = 0x2C; s <= 0x2D; s++) { uint64_t r[31] = {k[i].a, k[i].n}; svc_dispatch(s, r, 0); assert(r[0] == k[i].want); }
}
static void permission_arguments(void) {   // SetMemoryPermission(address, size, permission) and SetMemoryAttribute(address, size, mask, value)
    const struct { int svc; uint64_t a, n, x, y, want; } k[] = {{2, alias, 0x1000, 3, 0, 0}, {2, alias, 0x1000, 0, 0, 0}, {2, alias + 1, 0, 3, 0, 0xCC01}, {2, alias, 0, 3, 0, 0xCA01}, {2, alias, 0x1001, 3, 0, 0xCA01},
        {2, alias, UINT64_MAX & ~0xfffull, 3, 0, 0xD401}, {2, alias, 0x1000, 2, 0, 0xD801}, {2, alias, 0x1000, 5, 0, 0xD801}, {3, alias, 0x1000, 8, 8, 0}, {3, alias, 0x1000, 8, 0, 0}, {3, alias, 0x1000, 0, 8, 0xE801}, {3, alias + 8, 0x1000, 8, 8, 0xCC01}};
    for (unsigned i = 0; i < sizeof k / sizeof *k; i++) { uint64_t r[31] = {k[i].a, k[i].n, k[i].x, k[i].y}; svc_dispatch(k[i].svc, r, 0); assert(r[0] == k[i].want); }
}
static void heap_permissions(void) {
    const size_t unit = 0x200000;
    assert(call(2, heap, P, 1) == BAD);
    assert(!resize(2 * unit));
    unsigned before = protects;
    assert(!call(2, heap, unit, 1));
    expect(heap, heap, unit, 5, 0, 1);
    expect(heap + unit, heap + unit, unit, 5, 0, 3);
    assert(!call(2, heap, unit, 3));
    expect(heap + unit, heap, 2 * unit, 5, 0, 3);

    // Guest pages are 4 KiB even when the host can protect only a group of them. Only the report changes.
    assert(!call(2, heap + P, 3 * P, 1) && !call(2, heap + 2 * P, P, 0));
    expect(heap, heap, P, 5, 0, 3);
    expect(heap + P, heap + P, P, 5, 0, 1);
    expect(heap + 3 * P - 1, heap + 2 * P, P, 5, 0, 0);
    expect(heap + 3 * P, heap + 3 * P, P, 5, 0, 1);
    expect(heap + 4 * P, heap + 4 * P, 2 * unit - 4 * P, 5, 0, 3);
    *(volatile uint8_t *)(heap + 2 * P) = 0x53;
    assert(*(volatile uint8_t *)(heap + 2 * P) == 0x53 && protects == before);
    assert(!call(2, heap + 2 * P, P, 1) && !call(2, heap, P, 1));
    expect(heap + P, heap, 4 * P, 5, 0, 1);
    assert(!call(2, heap + P, 4 * P, 3));
    expect(heap + P, heap + P, 2 * unit - P, 5, 0, 3);

    // Argument errors take precedence. A range partly outside the open heap must not change even the pages inside it.
    assert(call(2, heap - P, 2 * P, 3) == BAD && call(2, heap + 2 * unit - P, 2 * P, 1) == BAD);
    assert(call(2, outside_end(), P, 2) == 0xd801 && call(2, outside_end(), P, 1) == BAD);
    assert(call(2, UINT64_MAX - P + 1, P, 2) == BAD && call(2, heap + 2 * unit, P, 0) == BAD);
    expect(heap, heap, P, 5, 0, 1);
    expect(heap + 2 * unit - 1, heap + P, 2 * unit - P, 5, 0, 3);
    assert(!call(2, heap, 2 * unit, 3));

    // A mapped source stays as it is, and so does the whole range that touches it.
    assert(!map(stack, heap + unit, P));
    assert(call(2, heap + unit - P, 2 * P, 1) == BAD);
    expect(heap, heap, unit, 5, 0, 3);
    assert(!unmap(stack, heap + unit, P));

    // Fragment in reverse order, then erase all the internal boundaries at once.
    for (int i = 63; i >= 0; i--) assert(!call(2, heap + i * P, P, i & 1));
    for (int i = 0; i < 64; i++) expect(heap + i * P, heap + i * P, P, 5, 0, i & 1);
    assert(!call(2, heap, 64 * P, 3));
    expect(heap, heap, 2 * unit, 5, 0, 3);

    assert(!call(2, heap + unit - P, unit + P, 1));
    assert(!map(stack, heap + unit, P) && resize(unit) == BAD);
    expect(heap + unit + P, heap + unit + P, unit - P, 5, 0, 1);
    assert(!unmap(stack, heap + unit, P) && !resize(unit));
    expect(heap + unit - 1, heap + unit - P, P, 5, 0, 1);
    assert(!resize(2 * unit));
    expect(heap + unit, heap + unit, unit, 5, 0, 3);
    assert(!resize(0) && !resize(2 * unit));
    expect(heap, heap, 2 * unit, 5, 0, 3);
    assert(!resize(0));
}
static void transfer_memory(void) {
    assert(!resize(0x200000));
    uint32_t h = transfer(heap + P, 2 * P, 1, 0);
    expect(heap + P, heap + P, 2 * P, 5, 1, 1);
    uint8_t b = 5;
    assert(dm_guest_write_checked(heap + P, &b, 1) && !dm_guest_read_checked(heap + P, &b, 1));
    assert(map(stack, heap, 2 * P) == BAD && call(2, heap + P, P, 3) == BAD && resize(0) == BAD);
    transfer(heap + 2 * P, 2 * P, 0, BAD);
    transfer(heap + 1, P, 0, 0xcc01);
    transfer(heap, 0, 0, 0xca01);
    transfer(heap, P + 1, 0, 0xca01);
    transfer(heap, P, 2, 0xd801);
    transfer(heap + 0x200000 - P, 2 * P, 0, BAD);
    assert(!call(2, heap + 6 * P, P, 1));
    transfer(heap + 5 * P, 2 * P, 0, BAD);
    assert(!call(2, heap + 6 * P, P, 3));

    // A service holds the pages while the game's handle closes and the slot is reused.
    dm_transfer_memory *held = dm_handle_get(h, DM_TRANSFER_MEMORY);
    assert(held && held->addr == heap + P && held->size == 2 * P && !dm_handle_get(h, DM_SESSION));
    dm_object_release(dm_handle_take(h, DM_TRANSFER_MEMORY));
    uint32_t h2 = transfer(heap + 3 * P, P, 0, 0);
    assert(h != h2 && h_index(h) == h_index(h2) && !dm_handle_get(h, DM_TRANSFER_MEMORY));
    expect(heap + 3 * P, heap + 3 * P, P, 5, 1, 0);
    assert(dm_guest_read_checked(heap + 3 * P - 1, &b, 1) == 0);
    assert(dm_guest_read_checked(heap + 3 * P, &b, 1));
    assert(resize(0) == BAD);
    dm_object_release(held);
    expect(heap, heap, 3 * P, 5, 0, 3);
    dm_object_release(dm_handle_take(h2, DM_TRANSFER_MEMORY));
    assert(!resize(0));

    assert(!pages(1, alias + P, 2 * P));
    transfer(alias, 2 * P, 3, BAD);
    // Failure to publish a handle must undo the loan.
    for (int i = 1; i < MAX_H; i++) { assert(!g_h[i].type); g_h[i].type = O_RESERVED; }
    transfer(alias + P, P, 3, 0xd201);
    for (int i = 1; i < MAX_H; i++) h_free(i);
    expect(alias + P, alias + P, 2 * P, 5, 0, 3);
    h = transfer(alias + P, P, 3, 0);
    expect(alias + P, alias + P, P, 5, 1, 3);
    assert(!dm_guest_write_checked(alias + P, &b, 1));
    assert(pages(0, alias, 3 * P) == BAD);
    dm_object_release(dm_handle_take(h, DM_TRANSFER_MEMORY));
    assert(!pages(0, alias + P, 2 * P));
}
static uint64_t share(uint32_t h, uintptr_t addr, size_t size, uint32_t perm) {
    uint64_t r[31] = {h, addr, size, perm};
    svc_dispatch(0x13, r, 0);
    return r[0];
}
static void shared_memory(void) {
    const size_t size = 0x40000;
    uintptr_t a = info(I_AslrAddr) + size, b = a + size;
    assert(share(0x123456, a, size, 1) == 0xe401);
    assert(!dm_shared_memory_create(0) && !dm_shared_memory_create(size - 1));
    dm_shared_memory *mem = dm_shared_memory_create(size);
    assert(mem);
    int fd = mem->fd;
    uint32_t h = dm_handle_publish(&mem->object);
    assert(h && !dm_handle_get(h, DM_TRANSFER_MEMORY));
    assert(share(h, a + 1, size, 1) == 0xcc01 && share(h, a, size - P, 1) == 0xca01);
    assert(share(h, a, size, 3) == 0xd801 && share(h, a, size, 0) == 0xd801);
    assert(share(h, 0, size, 1) == 0xdc01 && share(h, UINT64_MAX - P + 1, size, 1) == BAD);
    assert(share(h, alias - size / 2, size, 1) == 0xdc01 && share(h, heap, size, 1) == 0xdc01);
    if (memory_getpagesize() > P) assert(share(h, a + P, size, 1) == BAD);

    // A range can begin in free space and end in a live stack or its extra room.
    assert(!resize(0x200000));
    uintptr_t s = stack + size * 2;
    assert(!map(s, heap, P));
    *(uint32_t *)s = 0xdecaf;
    *(uint32_t *)(s - P) = 0xfeed;
    assert(share(h, s - size / 2, size, 1) == BAD && share(h, s - size, size, 1) == BAD);
    assert(*(uint32_t *)s == 0xdecaf && *(uint32_t *)(s - P) == 0xfeed);
    assert(!unmap(s, heap, P) && !resize(0));
    fail_mmap = 1;
    assert(share(h, a, size, 1) == MEM_RESOURCE && !g_nmap);
    fail_mmap = 2;
    assert(share(h, a, size, 1) == MEM_RESOURCE && !g_nmap);
    assert(!mprotect((void *)a, size, PROT_NONE));
    assert(!share(h, a, size, 1) && !share(h, b, size, 1));
    assert(share(h, a, size, 1) == BAD && share(h, a - size / 2, size, 1) == BAD);
    expect(a + P, a, size, 6, 0, 1);
    assert(call(2, a, size, 3) == BAD && unmap(a, a, size) != 0);
    uint8_t data = 7, readback = 0;
    assert(dm_guest_write_checked(a, &data, 1) && !*(uint8_t *)a);
    assert(pwrite(fd, &data, 1, 0) == 1 && *(uint8_t *)a == data);
    assert(!dm_guest_read_checked(b, &readback, 1) && readback == data);

    dm_object_retain(&mem->object);
    uint32_t copy = dm_handle_publish(&mem->object);
    dm_object_release(dm_handle_take(h, DM_SHARED_MEMORY));
    dm_shared_memory *other = dm_shared_memory_create(size);
    assert(other);
    uint32_t h2 = dm_handle_publish(&other->object);
    assert(h2 != h && h_index(h2) == h_index(h));
    assert(call(0x14, h, b, size) == 0xe401 && call(0x14, h2, b, size) == BAD);
    assert(call(0x14, copy, b - size / 2, size) == BAD);
    fail_mmap = 1;
    assert(call(0x14, copy, b, size) == MEM_RESOURCE);
    fail_mmap = 2;
    assert(call(0x14, copy, b, size) == MEM_RESOURCE);
    assert(*(uint8_t *)b == data && !call(0x14, copy, b, size));
    assert(dm_guest_read_checked(b, &readback, 1) && !query(b).state);
    assert(call(0x14, copy, b, size) == BAD && !call(0x14, copy, a, size));
    dm_object_release(dm_handle_take(h2, DM_SHARED_MEMORY));
    dm_object_release(dm_handle_take(copy, DM_SHARED_MEMORY));
    assert(!g_nmap && fcntl(fd, F_GETFD) == -1 && errno == EBADF);
}
int main(int argc, char **argv) {
    if (argc == 2 && !strcmp(argv[1], "--heap-probe")) {
        mem_init();
        assert(resize(g_heap_cap + 0x200000) == (g_heap_cap >= 8ull << 30 ? OOM : LIMIT));   // past this host's region, within a console's 8 GB: over the limit
        g_nmod = 1; g_mod[0].size = 0xa00000;   // modules larger than mem_used: the pool less the used memory reported still fits, 2 MB more does not
        assert(!resize(DM_GAME_APP_POOL - DM_GAME_MEM_USED) && !resize(0));
        assert(resize(DM_GAME_APP_POOL - DM_GAME_MEM_USED + 0x200000) == LIMIT);
        { size_t cap = g_heap_cap; g_heap_cap = 11ull << 30; assert(resize((8ull << 30) + 0x200000) == OOM); g_heap_cap = cap; }   // a phone's larger heap region: still past the console's
        return 0;
    }
    if (argc == 2 && !strcmp(argv[1], "--pool-switches")) {   // the pool ends 1 MiB early and has no reserve, also for an older SDK; the total stays
        setenv("DM_MEM_POOL_LESS_MB", "1", 1); setenv("DM_MEM_POOL_RESERVE_MB", "0", 1);
        mem_init(); alias = info(I_AliasAddr); older_sdk = 1; test_total = UINT64_C(12) << 30; test_avail = test_total / 2;
        const size_t all = DM_GAME_APP_POOL - DM_GAME_MEM_USED - (1 << 20);
        assert(!pages(1, alias, all) && pages(1, alias + all, P) == LIMIT && info(I_TotalMem) == DM_GAME_APP_POOL);
        assert(!pages(0, alias + all - P, P));   // the highest end and live bytes now differ
        alias_fault_explain((void *)0x20);
        alias_fault_explain((void *)0x1000);   // outside the null page
        call(0x26, 0x80000000u, 0, 0);   // the Makefile looks for the line that names the refused map
        return 0;
    }
    core_answers(); priority_answers(); absent_call();
    pthread_t threads[8]; uint64_t addresses[8];
    for (unsigned i = 0; i < 8; ++i) assert(!pthread_create(&threads[i], NULL, init_worker, &addresses[i]));
    for (unsigned i = 0; i < 8; ++i) { assert(!pthread_join(threads[i], NULL)); assert(addresses[i] == addresses[0]); }
    alias = addresses[0]; stack = info(I_StackAddr); heap = info(I_HeapAddr);
    assert(heap == alias + DM_GAME_MEM_ALIAS + DM_GAME_MEM_STACK && info(I_HeapSize) == RESERVE - 0x10000000 - DM_GAME_MEM_ALIAS - DM_GAME_MEM_STACK);   // wherever the stacks are
    assert(STACK_REGION ? stack == heap + info(I_HeapSize) && info(I_StackSize) == STACK_REGION && info(I_AslrSize) == RESERVE + STACK_REGION
                        : stack == alias + DM_GAME_MEM_ALIAS && info(I_StackSize) == DM_GAME_MEM_STACK && info(I_AslrSize) == RESERVE);
    lazy_commit(); alias_lifecycle(); ownership(); unmap_gives_pages_back(); small_module(); module_sources(); module_back_patch(); failures(); release_fallback(); concurrency(); fragmented_queries();
    guest_helper(); read_mapped_race(); address_space_walk(); physical_arguments(); permission_arguments(); heap_permissions(); transfer_memory();
    shared_memory();
    if (!DM_GAME_MEM_MAP_LIMIT) metadata_limit();
    else reported_lower();
    ask_back();
    if (DM_GAME_MEM_MAP_LIMIT) pool_reserve();
#ifdef TEST_REAL_DIRTY
    dirty_integration();
#endif
    alias_mapping_history();
    assert(!g_nmap && !g_alias_mapped && !g_heap_cur);
    assert(info(I_UsedMem) == DM_GAME_MEM_USED);
    // Offline NRO copies are not extra guest memory: the game allocates their buffers in its heap. Ordinary modules' large bss still counts.
    g_nmod = 2;
    g_mod[0] = (module_t){.size=0x10000000, .file_image_len=0x100000, .patch_off=-0x2000000};
    g_mod[1] = (module_t){.size=0x160000000, .file_image_len=0x100000, .patch_off=-0x2000000, .nro=1};
    assert(info(I_UsedMem) == DM_GAME_MEM_USED + 0xff00000);
    assert(info(I_UsedNonSys) == DM_GAME_MEM_USED + 0xff00000);
    g_mod[0].back_len = 0x40000;   // a back patch area (patch_nso.py TWO) is code from the file, not bss
    assert(info(I_UsedMem) == DM_GAME_MEM_USED + 0xfec0000);
    g_mod[0].back_len = 0;
    // SetHeapSize charges the used memory GetInfo reports, not the size of the rewritten modules (patch areas and key pages): a heap of total − used fits however large the host's copies
    // are (a game whose modules exceed mem_used was refused the heap nninitStartup asks for, then aborted). 2 MB more, the SDK's heap granularity, is ResultLimitReached
    g_nmod = 1; g_mod[0] = (module_t){.size=4 * DM_GAME_APP_POOL, .patch_off=0x100000};
    assert(info(I_UsedMem) == DM_GAME_MEM_USED && info(I_UsedNonSys) == DM_GAME_MEM_USED);
    size_t room = DM_GAME_APP_POOL - info(I_UsedMem);
    assert(room <= g_heap_cap && !resize(room) && info(I_UsedMem) == DM_GAME_MEM_USED + room && !resize(0));
    assert(resize(room + 0x200000) == LIMIT && !g_heap_cur && info(I_UsedMem) == DM_GAME_MEM_USED);
    g_nmod = 0; memset(g_mod, 0, sizeof test_modules);
    free(g_alias_bits); free(g_alias_exposed); assert(!munmap(g_as, g_reserve));
    printf("memory SVCs passed (map limit=%d, host page=%d)\n", DM_GAME_MEM_MAP_LIMIT, memory_getpagesize());
    return 0;
}

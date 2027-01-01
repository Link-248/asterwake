// The GPU driver's compiler takes its large blocks from one memory map (vka_blockarena.h; docs/reference/memory.md "One map for the blocks of the driver's compiler").
// The libraries that compile (Turnip's driver, Qualcomm's libllvm-*) get their malloc, calloc, realloc and operator new from here, by their own import slots, as ioctl does in
// vka_dev.c (kg_filter). A block can be freed by another library of the driver or inside the C++ library, so first every pointer to free, realloc and malloc_usable_size in all
// of those goes to a version that knows both kinds. If one of them cannot be changed, nothing is taken from here. DM_VK_DRIVER_HEAP=0 (restart) leaves the driver alone
#if defined(__ANDROID__)
#include "vka.h"
#include "vka_blockarena.h"
#include "vka_dlinfo.h"
#include <malloc.h>
#include <stdlib.h>
#include <sys/prctl.h>
#include <unistd.h>

static vkba g_ba = {.mu = PTHREAD_MUTEX_INITIALIZER};
static _Atomic int g_on;          // blocks are handed out
static uintptr_t g_entry;         // an address inside the driver's library
static _Atomic unsigned long long g_adds;
static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static unsigned g_freed, g_taken, g_missed;   // slots changed, and libraries that could not be
static void *(*g_new)(size_t), *(*g_new_nt)(size_t, const void *);

// acquire: a thread that gets a block here also sees every release pointer changed before g_on was set
static void *big(size_t n, int zero) { return n >= VKBA_MIN && atomic_load_explicit(&g_on, memory_order_acquire) ? vkba_alloc(&g_ba, n, zero) : NULL; }
static void dh_free(void *p) {
    if (!vkba_has(&g_ba, p)) free(p);
    else if (!vkba_free(&g_ba, p)) { VRED("driver heap: free of %p, which is no live block", p); abort(); }   // (as the system's allocator ends it)
}
static size_t dh_usable(const void *p) { return vkba_has(&g_ba, p) ? vkba_size(&g_ba, p) : malloc_usable_size(p); }
static void *dh_malloc(size_t n) { void *p = big(n, 0); return p ? p : malloc(n); }
static void *dh_calloc(size_t n, size_t each) {
    size_t all; void *p = __builtin_mul_overflow(n, each, &all) ? NULL : big(all, 1);
    return p ? p : calloc(n, each);
}
static void *dh_realloc(void *p, size_t n) {
    if (!vkba_has(&g_ba, p)) return realloc(p, n);
    if (!n) { dh_free(p); return NULL; }
    size_t had = vkba_size(&g_ba, p);
    if (n <= had) return p;
    void *q = dh_malloc(n);
    if (q) { memcpy(q, p, had); dh_free(p); }
    return q;
}
static void *dh_realloc_take(void *p, size_t n) {   // the compiler's own: a block that grows large moves here
    if (!p) return dh_malloc(n);
    void *q = vkba_has(&g_ba, p) ? NULL : big(n, 0);
    if (!q) return dh_realloc(p, n);
    size_t had = malloc_usable_size(p);
    memcpy(q, p, had < n ? had : n); free(p);
    return q;
}
static void *dh_new(size_t n) { void *p = big(n, 0); if (p) return p; __attribute__((musttail)) return g_new(n); }   // (musttail: it may throw, past no frame of C)
static void *dh_new_nt(size_t n, const void *t) { void *p = big(n, 0); return p ? p : g_new_nt(n, t); }

static const char *base_name(const struct kg_info *in) { const char *n = in->name ? in->name : "", *b = strrchr(n, '/'); return b ? b + 1 : n; }
static int holds(const struct kg_info *in, uintptr_t at) {
    for (int i = 0; i < in->phnum; i++) if (in->phdr[i].type == 1 && at - (in->addr + in->phdr[i].vaddr) < in->phdr[i].memsz) return 1;
    return 0;
}
static int compiles(const struct kg_info *in) { return V.driver_id == VK_DRIVER_ID_MESA_TURNIP ? holds(in, g_entry) : strstr(base_name(in), "llvm") != NULL; }
static int may_free(const struct kg_info *in) {
    static const char *const part[] = {"adreno", "gsl", "llvm", "vulkan", "freedreno", "turnip", "libc++"};
    if (holds(in, (uintptr_t)dh_free)) return 0;   // (never the host's own: these functions call the real ones)
    for (unsigned i = 0; i < sizeof part / sizeof *part; i++) if (strstr(base_name(in), part[i])) return 1;
    return holds(in, g_entry);
}
// The page of a pointer the loader has made read-only again (RELRO), writable for one change. 0: it cannot be (a page that also holds code, or the kernel refuses)
static int page_open(const struct kg_info *in, uintptr_t page, size_t pg, int *ro) {
    *ro = 0;
    for (int i = 0; i < in->phnum; i++) {
        const struct kg_phdr *h = &in->phdr[i]; uintptr_t lo = (in->addr + h->vaddr) & ~(pg - 1), hi = (in->addr + h->vaddr + h->memsz + pg - 1) & ~(pg - 1);
        if (page < lo || page >= hi) continue;
        if (h->type == 1 && h->flags & 1) return 0;
        if (h->type == 0x6474e552) *ro = 1;
    }
    return !*ro || !mprotect((void *)page, pg, PROT_READ | PROT_WRITE);
}
static int free_cb(struct kg_info *in, size_t sz, void *u) {
    (void)sz; (void)u;
    if (!may_free(in)) return 0;
    void *const from[] = {(void *)free, (void *)realloc, (void *)malloc_usable_size}, *const to[] = {(void *)dh_free, (void *)dh_realloc, (void *)dh_usable};
    const size_t pg = (size_t)getpagesize();
    for (int i = 0; i < in->phnum; i++) {
        const struct kg_phdr *h = &in->phdr[i];
        if (h->type != 1 || !(h->flags & 2)) continue;   // PT_LOAD, writable
        uintptr_t at = (in->addr + h->vaddr + 7) & ~(uintptr_t)7, end = (in->addr + h->vaddr + h->memsz) & ~(uintptr_t)7;   // (with .bss: a table of functions filled at the library's start)
        for (uintptr_t next; at < end; at = next) {
            next = (at & ~(pg - 1)) + pg; if (next > end) next = end;
            int hit = 0, ro;
            for (const uintptr_t *w = (const uintptr_t *)at; !hit && w < (const uintptr_t *)next; w++) for (int k = 0; k < 3; k++) hit |= *w == (uintptr_t)from[k];
            if (!hit) continue;
            uintptr_t page = at & ~(pg - 1);
            if (!page_open(in, page, pg, &ro)) { g_missed++; VRED("driver heap: the imports of %s stay as they are", base_name(in)); return 0; }
            g_freed += vkba_swap((uintptr_t *)at, next - at, from, to, 3);
            if (ro) mprotect((void *)page, pg, PROT_READ);
        }
    }
    return 0;
}
static int take_cb(struct kg_info *in, size_t sz, void *u) {   // by name: operator new is another function in each copy of the C++ library. A slot missed here does no harm
    (void)sz; (void)u;
    if (!compiles(in)) return 0;
    const struct kg_dyn *dyn = NULL; uintptr_t b = in->addr; uint64_t tag[24] = {0};
    for (int i = 0; i < in->phnum; i++) if (in->phdr[i].type == 2) dyn = (const struct kg_dyn *)(b + in->phdr[i].vaddr);
    for (const struct kg_dyn *d = dyn; d && d->tag; d++) if (d->tag > 0 && d->tag < 24) tag[d->tag] = d->val;
    if (!tag[5] || !tag[6]) return 0;   // DT_STRTAB, DT_SYMTAB
    const char *str = (const char *)(b + tag[5]); const struct kg_sym *sym = (const struct kg_sym *)(b + tag[6]);
    static const struct { const char *name; void *to; } want[] = {{"malloc", (void *)dh_malloc}, {"calloc", (void *)dh_calloc}, {"realloc", (void *)dh_realloc_take},
        {"_Znwm", (void *)dh_new}, {"_Znam", (void *)dh_new}, {"_ZnwmRKSt9nothrow_t", (void *)dh_new_nt}, {"_ZnamRKSt9nothrow_t", (void *)dh_new_nt}};
    const size_t pg = (size_t)getpagesize();
    for (int pass = 0; pass < 2; pass++) {
        const uint64_t at = tag[pass ? 7 : 23], n = at ? tag[pass ? 8 : 2] / sizeof(struct kg_rela) : 0; const struct kg_rela *r = (const struct kg_rela *)(b + at);   // DT_RELA, DT_JMPREL
        for (uint64_t i = 0; i < n; i++) {
            unsigned type = (unsigned)r[i].info, s = (unsigned)(r[i].info >> 32);
            if (!s || (type != 1026 && type != 1025 && type != 257)) continue;   // JUMP_SLOT, GLOB_DAT, ABS64
            for (unsigned k = 0; k < sizeof want / sizeof *want; k++) {
                if (strcmp(str + sym[s].name, want[k].name)) continue;
                void **slot = (void **)(b + r[i].off), *was = *slot; int ro; uintptr_t page = (uintptr_t)slot & ~(pg - 1);
                if (was == want[k].to || !was || !page_open(in, page, pg, &ro)) break;
                if (want[k].to == (void *)dh_new && !g_new) g_new = (void *(*)(size_t))was;
                if (want[k].to == (void *)dh_new_nt && !g_new_nt) g_new_nt = (void *(*)(size_t, const void *))was;
                __atomic_store_n(slot, want[k].to, __ATOMIC_RELEASE); g_taken++;
                if (ro) mprotect((void *)page, pg, PROT_READ);
                break;
            }
        }
    }
    return 0;
}
static int adds_cb(struct kg_info *in, size_t sz, void *u) { if (sz >= sizeof *in) *(unsigned long long *)u = in->adds; return 1; }
// Before a build: the libraries loaded since the last look
void vka_driverheap_libs(void) {
    unsigned long long adds = 0;
    if (!g_entry) return;
    dl_iterate_phdr(adds_cb, &adds);
    if (adds == atomic_load(&g_adds)) return;
    pthread_mutex_lock(&g_mu);
    if (adds != atomic_load(&g_adds)) {
        unsigned had = g_taken;
        dl_iterate_phdr(free_cb, NULL);
        if (g_missed) atomic_store(&g_on, 0);   // (blocks handed out before are still known to every library changed)
        else { dl_iterate_phdr(take_cb, NULL); atomic_store(&g_on, g_taken > 0); }
        if (g_taken != had) VLOG("driver heap: the compiler's blocks of 32 KiB and more come from one memory map (%u requests and %u releases redirected; DM_VK_DRIVER_HEAP=0: off)", g_taken, g_freed);
        atomic_store(&g_adds, adds);
    }
    pthread_mutex_unlock(&g_mu);
}
void vka_driverheap_start(void) {
    if (g_entry || !VKA_ENV("DM_VK_DRIVER_HEAP", 1) || (V.driver_id != VK_DRIVER_ID_MESA_TURNIP && V.driver_id != VK_DRIVER_ID_QUALCOMM_PROPRIETARY)) return;
    if (!vkba_init(&g_ba, VKBA_UNITS)) { VRED("driver heap: no room for its addresses (%d): the compiler's blocks stay with the system's allocator", errno); return; }
    prctl(0x53564d41, 0, g_ba.base, (size_t)VKBA_UNITS * VKBA_UNIT, "libc_malloc:driver");   // PR_SET_VMA_ANON_NAME: counted with the heap by dumpsys meminfo and vka_rsslog.h
    g_entry = (uintptr_t)vk.vkCreateComputePipelines;
    vka_driverheap_libs();
}
void vka_driverheap_log(void) {
    if (g_taken) VLOGQ(mem, "driver heap: %llu blocks of the compiler, %.1f MiB; at most %llu, %.1f MiB; %llu did not fit", (unsigned long long)g_ba.live, g_ba.live_units * (VKBA_UNIT / 1048576.0),
                       (unsigned long long)g_ba.peak, g_ba.peak_units * (VKBA_UNIT / 1048576.0), (unsigned long long)g_ba.full);
}
#endif

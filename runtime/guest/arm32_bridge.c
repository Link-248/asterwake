// 32-bit games: calls into the host. Each imported host function has an address of its own in [ARM32_HLE_BASE, ARM32_HLE_END); a jump there ends in arm32_hle_dispatch(), which runs
// the function's thunk. Idea and first shape: seedds/nxnative runtime/hle_arm32.c (MIT, third_party/nxnative/LICENSE).
#include "arm32_bridge.h"
#include <stdatomic.h>
#include <sys/mman.h>

// ---- Tokens: what the game holds for a host pointer or 64-bit handle ----
#define TOKEN_STEP 16u
#define TOKENS ((ARM32_TOKEN_END - ARM32_TOKEN_START) / TOKEN_STEP)
static _Atomic uint64_t g_token[TOKENS];   // slot 0 stays free
static uint32_t g_token_next = 1, g_token_free[TOKENS], g_token_nfree, g_token_index[TOKENS * 2];   // under g_token_mu; index: open addressing by value, slot + 1, UINT32_MAX = deleted
static pthread_mutex_t g_token_mu = PTHREAD_MUTEX_INITIALIZER;
static uint32_t token_hash(uint64_t v) { return (uint32_t)((v * 0x9E3779B97F4A7C15ull) >> 43) % (TOKENS * 2); }
static int in_window(uint64_t v) { return v - (uint64_t)(uintptr_t)g_guest32_base < 0x100000000ull; }
static uint32_t callback_address(uint64_t v);
static uint32_t twin_of(const void *host);

uint32_t arm32_out(uint64_t v) {
    if (!v) return 0;
    if (in_window(v)) return (uint32_t)(v - (uint64_t)(uintptr_t)g_guest32_base);
    uint32_t f = callback_address(v); if (!f) f = twin_of((const void *)(uintptr_t)v);
    if (f) return f;
    pthread_mutex_lock(&g_token_mu);
    uint32_t i = token_hash(v), hole = UINT32_MAX, slot;
    for (; g_token_index[i]; i = (i + 1) % (TOKENS * 2)) {
        if (g_token_index[i] == UINT32_MAX) { if (hole == UINT32_MAX) hole = i; continue; }
        slot = g_token_index[i] - 1;
        if (atomic_load_explicit(&g_token[slot], memory_order_relaxed) == v) { pthread_mutex_unlock(&g_token_mu); return ARM32_TOKEN_START + slot * TOKEN_STEP; }
    }
    slot = g_token_nfree ? g_token_free[--g_token_nfree] : g_token_next < TOKENS ? g_token_next++ : 0;
    if (!slot) die("arm32: more than %u host pointers and handles held by the game", TOKENS);
    atomic_store(&g_token[slot], v); g_token_index[hole == UINT32_MAX ? i : hole] = slot + 1;
    pthread_mutex_unlock(&g_token_mu);
    return ARM32_TOKEN_START + slot * TOKEN_STEP;
}
uint64_t arm32_handle(uint32_t v) {
    uint32_t k = v - ARM32_TOKEN_START;
    uint64_t t = k < ARM32_TOKEN_END - ARM32_TOKEN_START && !(k % TOKEN_STEP) ? atomic_load(&g_token[k / TOKEN_STEP]) : 0;
    return t ? t : (uint64_t)(uintptr_t)arm32_ptr(v);
}
void arm32_handle_free(uint32_t v) {
    uint32_t k = v - ARM32_TOKEN_START, slot = k / TOKEN_STEP;
    if (k >= ARM32_TOKEN_END - ARM32_TOKEN_START || k % TOKEN_STEP) return;
    pthread_mutex_lock(&g_token_mu);
    uint64_t t = atomic_exchange(&g_token[slot], 0);
    if (t) {
        uint32_t i = token_hash(t); while (g_token_index[i] != slot + 1) i = (i + 1) % (TOKENS * 2);
        g_token_index[i] = g_token_index[(i + 1) % (TOKENS * 2)] ? UINT32_MAX : 0; g_token_free[g_token_nfree++] = slot;
    }
    pthread_mutex_unlock(&g_token_mu);
}

void **arm32_array(void **to, uint32_t from, uint32_t n) {
    if (!from) return NULL;
    if ((int32_t)n > ARM32_ARRAY) die("arm32: an array of %u pointers in one call", n);
    for (int32_t i = 0; i < (int32_t)n; i++) to[i] = arm32_in(((const uint32_t *)arm32_ptr(from))[i]);
    return to;
}

void *arm32_ranges(uint64_t (*to)[2], uint32_t from, uint32_t n) {
    if (!from) return NULL;
    if ((int32_t)n > ARM32_ARRAY) die("arm32: %u buffer ranges in one call", n);
    if ((int32_t)n > 0) memcpy(to, arm32_ptr(from), n * sizeof *to);
    for (int32_t i = 0; i < (int32_t)n; i++) to[i][1] &= 0xffffffff;
    return to;
}

// ---- Functions of the game's that the host calls ----
#define CALLBACKS 64
static _Atomic uint32_t g_callback[CALLBACKS];
static uint64_t callback_run(int k, uint64_t a, uint64_t b, uint64_t c, uint64_t d) {
    return arm32_from_host(arm32_ptr(atomic_load(&g_callback[k])), a, b, c, d);
}
#define CB1(n) static uint64_t cb_##n(uint64_t a, uint64_t b, uint64_t c, uint64_t d) { return callback_run(0##n - 0100, a, b, c, d); }
#define CB8(n) CB1(n##0) CB1(n##1) CB1(n##2) CB1(n##3) CB1(n##4) CB1(n##5) CB1(n##6) CB1(n##7)
CB8(10) CB8(11) CB8(12) CB8(13) CB8(14) CB8(15) CB8(16) CB8(17)
#define NAME8(n) cb_##n##0, cb_##n##1, cb_##n##2, cb_##n##3, cb_##n##4, cb_##n##5, cb_##n##6, cb_##n##7
static uint64_t (*const g_callback_host[CALLBACKS])(uint64_t, uint64_t, uint64_t, uint64_t) = {NAME8(10), NAME8(11), NAME8(12), NAME8(13), NAME8(14), NAME8(15), NAME8(16), NAME8(17)};
static uint32_t callback_address(uint64_t v) {
    for (int k = 0; k < CALLBACKS; k++) if ((uint64_t)(uintptr_t)g_callback_host[k] == v) return atomic_load(&g_callback[k]);
    return 0;
}
void *arm32_callback(uint32_t fn) {
    if (!fn) return NULL;
    for (int k = 0; k < CALLBACKS; k++) {
        uint32_t had = 0;
        if (atomic_compare_exchange_strong(&g_callback[k], &had, fn) || had == fn) return (void *)(uintptr_t)g_callback_host[k];
    }
    die("arm32: more than %d functions for the host to call", CALLBACKS);
}

// ---- Host memory the game reads (shared fonts, the host's own events): a copy in the window that stands for it from then on ----
static struct twin { struct twin *next; const void *host; uint32_t at; } *_Atomic g_twin;   // ponytail: a list; a game has a few dozen
static uint32_t twin_of(const void *host) {
    for (struct twin *t = atomic_load(&g_twin); t; t = t->next) if (t->host == host) return t->at;
    return 0;
}
uint32_t arm32_mirror(const void *host, size_t size) {
    if (!host || !size) return 0;
    if (in_window((uint64_t)(uintptr_t)host)) return arm32_addr(host);
    static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
    pthread_mutex_lock(&mu);
    uint32_t at = twin_of(host);
    if (!at) {
        struct twin *t = malloc(sizeof *t); if (!t) die("arm32: twin");
        at = arm32_alloc_aux(size, 16); memcpy(arm32_ptr(at), host, size);
        *t = (struct twin){atomic_load(&g_twin), host, at}; atomic_store(&g_twin, t);
    }
    pthread_mutex_unlock(&mu);
    return at;
}

// ---- The host calls the game's code ----
static uint32_t narrow(uint64_t v) { return v >> 32 ? arm32_out(v) : (uint32_t)v; }   // no host pointer lies below 4 GiB
uint64_t arm32_from_host(void *fn, uint64_t a, uint64_t b, uint64_t c, uint64_t d) { return arm32_call(arm32_addr(fn), narrow(a), narrow(b), narrow(c), narrow(d)); }
const char *arm32_text(const char *s) { return arm32_ptr(arm32_dup_str(s)); }
static void entry_thunk(arm32_ctx_t *c, void *fn) { void *arg = arm32_in(c->r[0]); arm32_handle_free(c->r[0]); ((void (*)(void *))fn)(arg); }   // the argument's token was made for this one call

// ---- Objects with another layout on the host ----
#define OBJECT_WORDS 16
typedef struct object { uint32_t at; uint64_t host[OBJECT_WORDS]; struct object *next; } object;
static object *g_object[1024];
static pthread_mutex_t g_object_mu = PTHREAD_MUTEX_INITIALIZER;
static object *object_at(uint32_t at) {
    pthread_mutex_lock(&g_object_mu);
    object **head = &g_object[(at >> 2) % 1024], *o = *head;
    while (o && o->at != at) o = o->next;
    if (!o) { if (!(o = calloc(1, sizeof *o))) die("arm32: object"); o->at = at; o->next = *head; *head = o; }
    pthread_mutex_unlock(&g_object_mu);
    return o;
}
static void object_copy(object *o, const arm32_layout *l, int back) {
    uint8_t *g = arm32_ptr(o->at), *h = (uint8_t *)o->host;
    if (!g) die("arm32: no guest memory for object at %#x", o->at);
    for (const char *f = l->fields; *f; f++) {
        size_t hn = *f == 'w' ? 4 : 8, gn = *f == 'l' ? 8 : 4;
        // Advance by each layout's padding within the object.
        h += -(uintptr_t)h & (hn - 1); g += -(uintptr_t)g & (gn - 1);
        uint64_t wide = 0; uint32_t narrow = 0;
        if (hn == gn) { if (back) memcpy(g, h, gn); else memcpy(h, g, gn); }
        else if (back) { memcpy(&wide, h, 8); narrow = *f == 'p' ? arm32_out(wide) : (uint32_t)wide; memcpy(g, &narrow, 4); }
        else { memcpy(&narrow, g, 4); wide = *f == 'p' ? (uint64_t)(uintptr_t)arm32_in(narrow) : narrow; memcpy(h, &wide, 8); }
        h += hn; g += gn;
    }
}
uint64_t *arm32_words(uint32_t at) { return object_at(at)->host; }
void *arm32_object(uint32_t at, const arm32_layout *l) { if (!at) return NULL; object *o = object_at(at); object_copy(o, l, 0); return o->host; }
void arm32_object_back(uint32_t at, const arm32_layout *l) { if (at) object_copy(object_at(at), l, 1); }
uint32_t arm32_object_address(const void *host) { return host ? ((const object *)((const uint8_t *)host - offsetof(object, host)))->at : 0; }

// ---- Names ----
#ifndef ARM32_THUNKS
#define ARM32_THUNKS "arm32_thunks.h"   // generated
#endif
#include "arm32_custom.h"
#include ARM32_THUNKS

void *arm32_host_function(const char *name, int *force) {
    unsigned long n = 0;
    const hle_force_ent *f = plat_table("swforce", &n);
    for (n /= sizeof *f; f && n--; f++) if (f->fn && !strcmp(f->name, name)) { if (force) *force = 1; return f->fn; }
    const hle_ent *e = plat_table("swhle", &n);
    for (n /= sizeof *e; e && n--; e++) if (e->fn && !strcmp(e->name, name)) return e->fn;
    if (!strncmp(name, "nvn", 3) && strcmp(name, "nvnBootstrapLoader")) {
        void *(*boot)(const char *) = (void *(*)(const char *))arm32_host_function("nvnBootstrapLoader", NULL);
        void *(*get)(const void *, const char *) = boot ? (void *(*)(const void *, const char *))boot("nvnDeviceGetProcAddress") : NULL;
        return get ? get(NULL, name) : NULL;
    }
    return NULL;
}
static const arm32_bridge *bridge_of(const char *name) {
    size_t lo = 0, hi = sizeof g_bridges / sizeof *g_bridges;
    while (lo < hi) { size_t mid = (lo + hi) / 2; int c = strcmp(g_bridges[mid].name, name); if (!c) return &g_bridges[mid]; if (c < 0) lo = mid + 1; else hi = mid; }
    return NULL;
}
static const char *host_name(const arm32_bridge *b) { return b->host ? b->host : b->name; }
const char *arm32_hle_alias(const char *name) { const arm32_bridge *b = bridge_of(name); return b && b->force == 2 ? b->host : NULL; }
int arm32_hle_is_forced(const char *name) { const arm32_bridge *b = bridge_of(name); return b && b->force == 1 && arm32_host_function(host_name(b), NULL); }
int arm32_hle_implements(const char *name) { const arm32_bridge *b = bridge_of(name); return b && b->call && arm32_host_function(host_name(b), NULL); }

typedef struct { const char *name; arm32_thunk call; void *fn; _Atomic int told; } slot;
static slot g_slot[ARM32_HLE_MAX_SLOTS];
static uint32_t g_slot_index[ARM32_HLE_MAX_SLOTS * 2];   // open addressing over the names, slot + 1
static _Atomic uint32_t g_nslot;
static pthread_mutex_t g_slot_mu = PTHREAD_MUTEX_INITIALIZER;
static uint32_t slot_of(const char *name, arm32_thunk call, void *fn) {
    uint32_t h = 2166136261u; for (const char *c = name; *c; c++) h = (h ^ (uint8_t)*c) * 16777619u;
    pthread_mutex_lock(&g_slot_mu);
    uint32_t i = h % (ARM32_HLE_MAX_SLOTS * 2), n = atomic_load(&g_nslot);
    while (g_slot_index[i] && strcmp(g_slot[g_slot_index[i] - 1].name, name)) i = (i + 1) % (ARM32_HLE_MAX_SLOTS * 2);
    if (!g_slot_index[i]) {
        if (n == ARM32_HLE_MAX_SLOTS) die("arm32: more than %u imported functions", ARM32_HLE_MAX_SLOTS);
        const arm32_bridge *b = call ? NULL : bridge_of(name);
        g_slot[n].name = strdup(name); g_slot[n].call = call; g_slot[n].fn = fn;
        if (b && b->call) { g_slot[n].fn = arm32_host_function(host_name(b), NULL); g_slot[n].call = g_slot[n].fn ? b->call : NULL; }
        g_slot_index[i] = n + 1; atomic_store(&g_nslot, n + 1);
    }
    uint32_t at = ARM32_HLE_BASE + (g_slot_index[i] - 1) * 4;
    pthread_mutex_unlock(&g_slot_mu);
    return at;
}
uint32_t arm32_hle_register(const char *name) { return slot_of(name, NULL, NULL); }
uint32_t arm32_host_entry(const char *name, void (*fn)(void *)) { return slot_of(name, entry_thunk, (void *)fn); }
void arm32_hle_dispatch(uint32_t k, arm32_ctx_t *c) {
    if (k >= atomic_load(&g_nslot)) die("arm32: jump to an unused host address (slot %u)", k);
    slot *s = &g_slot[k];
    if (s->call) { s->call(c, s->fn); return; }
    // As for a 64-bit game (hle.c unimpl_c): a function nobody has answers 0, said once
    if (!atomic_exchange(&s->told, 1)) { uint32_t off; const char *m = arm32_pc_desc(c->r[14], &off); LOG("[RED] arm32: %s has no host function, answered 0 (called from %s+%#x)", s->name, m, off); }
    c->r[0] = 0;
}

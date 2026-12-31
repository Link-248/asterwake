// A shader's modules only while a pipeline is built (runtime/vulkan/vka_modhold.h; vka_shader.c vka_shader_pin / vka_shader_unpin, vka_pso.c pstate_fill /
// pstate_free): the slot's answers, and builds on several threads sharing one shader, none of which may meet a module another thread's unpin destroyed (Kirby Air
// Riders' start: 10,819 modules of 3,283 MiB kept after their pipelines)
#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include "vulkan/vka_modhold.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

// A driver that knows which modules are alive
enum { NMOD = 1 << 20 };   // (more than the test makes: a handle is its index)
static _Atomic unsigned char g_alive[NMOD];
static _Atomic uint64_t g_next = 1, g_made, g_freed, g_dead_use, g_double_free;
static uint64_t drv_make(void) { uint64_t h = atomic_fetch_add(&g_next, 1); atomic_store(&g_alive[h % NMOD], 1); atomic_fetch_add(&g_made, 1); return h; }
static void drv_destroy(uint64_t h) { if (!atomic_exchange(&g_alive[h % NMOD], 0)) atomic_fetch_add(&g_double_free, 1); atomic_fetch_add(&g_freed, 1); }
static void drv_use(uint64_t h) { if (!atomic_load(&g_alive[h % NMOD])) atomic_fetch_add(&g_dead_use, 1); }

// A shader as vka_shader.c keeps it: a base module (0: make it) and one rewritten module in a slot, under one lock
typedef struct { pthread_mutex_t mu; int pins; uint64_t base; vka_mh retyped; int retyped_known, refuse; } shader;
static void pin(shader *s) { pthread_mutex_lock(&s->mu); vka_mh_pin(&s->pins); pthread_mutex_unlock(&s->mu); }
static void unpin(shader *s) {
    pthread_mutex_lock(&s->mu);
    if (vka_mh_unpin(&s->pins)) {
        if (s->base) { drv_destroy(s->base); s->base = 0; }
        uint64_t h = vka_mh_take(&s->retyped); if (h) drv_destroy(h);
    }
    pthread_mutex_unlock(&s->mu);
}
static uint64_t base_module(shader *s) {   // vka_shader_module: made outside the lock, the first one stored wins
    pthread_mutex_lock(&s->mu); uint64_t h = s->base; pthread_mutex_unlock(&s->mu);
    if (h) return h;
    uint64_t m = drv_make();
    pthread_mutex_lock(&s->mu);
    if (s->base) { h = s->base; pthread_mutex_unlock(&s->mu); drv_destroy(m); return h; }
    s->base = m; pthread_mutex_unlock(&s->mu);
    return m;
}
static uint64_t retyped_module(shader *s) {   // vka_shader_vin_module: the rewritten module, or the base one when the rewrite refuses
    uint64_t mod = 0, drop = 0;
    pthread_mutex_lock(&s->mu); int have = s->retyped_known && vka_mh_get(&s->retyped, &mod); pthread_mutex_unlock(&s->mu);   // (retyped_known: its list node exists)
    if (!have) {
        mod = s->refuse ? 0 : drv_make();
        pthread_mutex_lock(&s->mu); s->retyped_known = 1; mod = vka_mh_put(&s->retyped, mod, &drop); pthread_mutex_unlock(&s->mu);
        if (drop) drv_destroy(drop);
    }
    return mod ? mod : base_module(s);
}

static shader g_sh[3] = {{.mu = PTHREAD_MUTEX_INITIALIZER}, {.mu = PTHREAD_MUTEX_INITIALIZER}, {.mu = PTHREAD_MUTEX_INITIALIZER, .refuse = 1}};
static void *builder(void *a) {
    unsigned seed = (unsigned)(uintptr_t)a;
    for (int i = 0; i < 20000; i++) {
        seed = seed * 1103515245u + 12345u;
        shader *v = &g_sh[seed >> 16 & 1], *f = &g_sh[1 + (seed >> 17 & 1)];   // a pair that shares shaders with the other threads' pairs
        pin(v); if (f != v) pin(f);
        uint64_t m[3] = {base_module(v), retyped_module(f), seed >> 18 & 1 ? retyped_module(v) : base_module(f)};
        for (int k = 0; k < 3; k++) drv_use(m[k]);          // the pipeline is made from them
        if (seed >> 19 & 1) sched_yield();
        for (int k = 0; k < 3; k++) drv_use(m[k]);
        unpin(v); if (f != v) unpin(f);
    }
    return NULL;
}

int main(void) {
    // A slot never made: the caller makes it; a refused rewrite is remembered as "none" and not tried again
    vka_mh a = {0}; uint64_t out = 9, drop = 9;
    CHECK(vka_mh_get(&a, &out) == 1 && out == 0 && !vka_mh_has(&a), "an empty slot answers none (its node was just made by the caller)");
    CHECK(vka_mh_put(&a, 0, &drop) == 0 && !drop && vka_mh_get(&a, &out) == 1 && out == 0 && !vka_mh_has(&a), "a refused rewrite stays none");
    // Made, held, given back, made again
    vka_mh b = {0};
    CHECK(vka_mh_put(&b, 41, &drop) == 41 && !drop && vka_mh_has(&b), "the first module is the slot's");
    CHECK(vka_mh_put(&b, 42, &drop) == 41 && drop == 42, "a second thread's module loses and is the caller's to destroy");
    CHECK(vka_mh_put(&b, 41, &drop) == 41 && drop == 41, "a second creation with the same driver handle still needs a destroy");
    CHECK(vka_mh_get(&b, &out) == 1 && out == 41, "held: answered with the module");
    CHECK(vka_mh_take(&b) == 41 && vka_mh_take(&b) == 0, "taken once for destroying");
    CHECK(vka_mh_get(&b, &out) == 0 && out == 0 && vka_mh_has(&b), "given back: make it again, and it still counts as a module of its own");
    CHECK(vka_mh_put(&b, 43, &drop) == 43 && !drop && vka_mh_get(&b, &out) == 1 && out == 43 && !b.gone, "made again into the same slot");
    CHECK(vka_mh_take(&b) == 43 && vka_mh_put(&b, 0, &drop) == 0 && vka_mh_get(&b, &out) == 1 && out == 0, "a remake that failed answers none from then on");
    // Pins: only the last unpin lets the modules go
    int pins = 0; vka_mh_pin(&pins); vka_mh_pin(&pins);
    CHECK(!vka_mh_unpin(&pins) && vka_mh_unpin(&pins) && pins == 0, "the last unpin");

    // Builds on four threads over shared shaders: no module used after its destruction, none destroyed twice, none left when no build runs
    pthread_t th[4];
    for (uintptr_t i = 0; i < 4; i++) pthread_create(&th[i], NULL, builder, (void *)(i * 7919 + 1));
    for (int i = 0; i < 4; i++) pthread_join(th[i], NULL);
    uint64_t made = atomic_load(&g_made), freed = atomic_load(&g_freed);
    CHECK(!atomic_load(&g_dead_use), "%llu uses of a destroyed module", (unsigned long long)atomic_load(&g_dead_use));
    CHECK(!atomic_load(&g_double_free), "%llu modules destroyed twice", (unsigned long long)atomic_load(&g_double_free));
    CHECK(atomic_load(&g_next) < NMOD, "the driver ran out of handles");
    CHECK(made == freed && made > 1000, "%llu made, %llu destroyed: every module is given back, and they were made again many times", (unsigned long long)made, (unsigned long long)freed);
    for (int i = 0; i < 3; i++) CHECK(!g_sh[i].pins && !g_sh[i].base && !g_sh[i].retyped.mod, "shader %d holds nothing after its builds", i);
    CHECK(vka_mh_has(&g_sh[0].retyped) && !vka_mh_has(&g_sh[2].retyped), "the rewritten module is remembered, the refused one is not one");

    if (fails) { printf("t_android_modhold: %d FAILED\n", fails); return 1; }
    puts("t_android_modhold: ok");
    return 0;
}

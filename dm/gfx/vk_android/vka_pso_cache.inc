// Lock-free recording-thread L2 caches for graphics PSOs, compute PSOs, and pipeline layouts.
// Uses portable WyHash v4 64-bit block hashing over active key bytes and an atomic generation
// counter so background compilers (vk-psopt, vk-psoasync, prewarm) never contend with the replay
// thread's steady-state lookup path on vka_pso.c:g_mu.
#ifndef VKA_PSO_CACHE_INC
#define VKA_PSO_CACHE_INC

#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

// ---------- WyHash v4 64-bit block hash (portable, zero-UB) ----------
static inline uint64_t vka_wy_r8(const uint8_t *p) { uint64_t v; memcpy(&v, p, 8); return v; }
static inline uint64_t vka_wy_r4(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static inline uint64_t vka_wy_r3(const uint8_t *p, size_t k) {
    return ((uint64_t)p[0] << 16) | ((uint64_t)p[k >> 1] << 8) | p[k - 1];
}
static inline uint64_t vka_wy_mix(uint64_t a, uint64_t b) {
    __uint128_t r = (__uint128_t)a * (__uint128_t)b;
    return (uint64_t)r ^ (uint64_t)(r >> 64);
}
static inline uint64_t vka_wyhash(const void *key, size_t len) {
    static const uint64_t s0 = 0xa0761d6478bd642full;
    static const uint64_t s1 = 0xe7037ed1a0b428dbull;
    static const uint64_t s2 = 0x8ebc6af09c88c6e3ull;
    static const uint64_t s3 = 0x589965cc75374cc3ull;
    const uint8_t *p = (const uint8_t *)key;
    uint64_t seed = 0x2d358dccaa6c78a5ull ^ vka_wy_mix(0x2d358dccaa6c78a5ull ^ s0, s1);
    uint64_t a, b;
    if (__builtin_expect(len <= 16, 0)) {
        if (len >= 4) {
            a = (vka_wy_r4(p) << 32) | vka_wy_r4(p + ((len >> 3) << 2));
            b = (vka_wy_r4(p + len - 4) << 32) | vka_wy_r4(p + len - 4 - ((len >> 3) << 2));
        } else if (len > 0) {
            a = vka_wy_r3(p, len); b = 0;
        } else {
            a = 0; b = 0;
        }
    } else {
        size_t i = len;
        if (__builtin_expect(i > 48, 1)) {
            uint64_t see1 = seed, see2 = seed;
            do {
                seed = vka_wy_mix(vka_wy_r8(p) ^ s1, vka_wy_r8(p + 8) ^ seed);
                see1 = vka_wy_mix(vka_wy_r8(p + 16) ^ s2, vka_wy_r8(p + 24) ^ see1);
                see2 = vka_wy_mix(vka_wy_r8(p + 32) ^ s3, vka_wy_r8(p + 40) ^ see2);
                p += 48;
                i -= 48;
            } while (i > 48);
            seed ^= see1 ^ see2;
        }
        while (i > 16) {
            seed = vka_wy_mix(vka_wy_r8(p) ^ s1, vka_wy_r8(p + 8) ^ seed);
            i -= 16;
            p += 16;
        }
        a = vka_wy_r8(p + i - 16);
        b = vka_wy_r8(p + i - 8);
    }
    a ^= s1;
    b ^= seed;
    __uint128_t r = (__uint128_t)a * (__uint128_t)b;
    uint64_t h = vka_wy_mix((uint64_t)r ^ s0 ^ (uint64_t)len, (uint64_t)(r >> 64) ^ s1);
    return h | 1ull;   // 0 is strictly reserved as the empty-slot sentinel
}

// Specialized fast paths for fixed-size 32 B compute keys and 72 B layout keys.
static inline uint64_t vka_wyhash32(const void *key) {
    static const uint64_t s0 = 0xa0761d6478bd642full;
    static const uint64_t s1 = 0xe7037ed1a0b428dbull;
    const uint8_t *p = (const uint8_t *)key;
    uint64_t seed = 0x5c2b9384a1f64d09ull;
    seed = vka_wy_mix(vka_wy_r8(p) ^ s1, vka_wy_r8(p + 8) ^ seed);
    uint64_t a = vka_wy_r8(p + 16) ^ s1;
    uint64_t b = vka_wy_r8(p + 24) ^ seed;
    __uint128_t r = (__uint128_t)a * (__uint128_t)b;
    return vka_wy_mix((uint64_t)r ^ s0 ^ 32ull, (uint64_t)(r >> 64) ^ s1) | 1ull;
}

static inline uint64_t vka_wyhash72(const void *key) {
    static const uint64_t s0 = 0xa0761d6478bd642full;
    static const uint64_t s1 = 0xe7037ed1a0b428dbull;
    static const uint64_t s2 = 0x8ebc6af09c88c6e3ull;
    static const uint64_t s3 = 0x589965cc75374cc3ull;
    const uint8_t *p = (const uint8_t *)key;
    uint64_t seed = 0x5c2b9384a1f64d09ull;
    uint64_t see0 = vka_wy_mix(vka_wy_r8(p) ^ s1, vka_wy_r8(p + 8) ^ seed);
    uint64_t see1 = vka_wy_mix(vka_wy_r8(p + 16) ^ s2, vka_wy_r8(p + 24) ^ seed);
    uint64_t see2 = vka_wy_mix(vka_wy_r8(p + 32) ^ s3, vka_wy_r8(p + 40) ^ seed);
    seed = see0 ^ see1 ^ see2;
    seed = vka_wy_mix(vka_wy_r8(p + 48) ^ s1, vka_wy_r8(p + 56) ^ seed);
    uint64_t a = vka_wy_r8(p + 56) ^ s1;
    uint64_t b = vka_wy_r8(p + 64) ^ seed;
    __uint128_t r = (__uint128_t)a * (__uint128_t)b;
    return vka_wy_mix((uint64_t)r ^ s0 ^ 72ull, (uint64_t)(r >> 64) ^ s1) | 1ull;
}

// ---------- Recording-thread ownership & atomic invalidation generation ----------
// Only the active replay recording thread touches the L2 tables (zero locks, zero races).
// Background threads (prewarm, vk-psoasync, vk-psopt, vka_parts, vka_csahead) see
// vka_pso_is_rec() == 0 and bypass directly to g_mu.
static _Atomic uint64_t g_pso_rec_owner;
static _Atomic uint32_t g_pso_gen;
static _Thread_local uint64_t t_pso_tid;
static uint64_t g_pso_l2_owner;

static inline uint64_t vka_pso_cur_tid(void) {
    uint64_t id = t_pso_tid;
    if (__builtin_expect(!id, 0)) {
        id = ((uint64_t)(uintptr_t)pthread_self()) | 1ull;
        t_pso_tid = id;
    }
    return id;
}

static inline int vka_pso_is_rec(void) {
    return atomic_load_explicit(&g_pso_rec_owner, memory_order_relaxed) == vka_pso_cur_tid();
}

static inline void vka_pso_gen_bump(void) {
    atomic_fetch_add_explicit(&g_pso_gen, 1, memory_order_release);
}

static inline uint32_t vka_pso_gen_load(void) {
    return atomic_load_explicit(&g_pso_gen, memory_order_acquire);
}

// ---------- 8-way set-associative L2 caches (1 cache line per tag set) ----------
enum {
    VKA_L2_WAYS          = 8,
    VKA_L2_GFX_SETS      = 128,   // 128 * 8 = 1,024 graphics PSO entries
    VKA_L2_GFX_CAP       = VKA_L2_GFX_SETS * VKA_L2_WAYS,
    VKA_L2_GFX_SHORT_MAX = 320,   // covers offsetof(gkey_full, k.va) == 284 B with headroom
    VKA_L2_LAY_SETS      = 32,    // 32 * 8 = 256 layout entries
    VKA_L2_LAY_CAP       = VKA_L2_LAY_SETS * VKA_L2_WAYS,
    VKA_L2_LAY_KEY_BYTES = 72,    // sizeof(skey) = 8 pointers + uint64_t compute
    VKA_L2_CS_SETS       = 32,    // 32 * 8 = 256 compute PSO entries
    VKA_L2_CS_CAP        = VKA_L2_CS_SETS * VKA_L2_WAYS,
    VKA_L2_CS_KEY_BYTES  = 32,    // sizeof(ckey) = cs + layout + umask + smask
};

typedef struct { _Alignas(64) uint64_t h[VKA_L2_WAYS]; } vka_l2_tagset;

// Graphics PSO L2 cache
typedef struct {
    void      *g;          // gval * in vka_pso.c:g_gfx (lifetime = process)
    VkPipeline p;          // cached pipeline handle
    uint32_t   gen;        // g_pso_gen snapshot when p/finalized were verified
    uint16_t   klen;       // active key byte length (284 or 1064)
    uint8_t    finalized;  // 1 = !busy && !linked (monolithic or permanently refused)
    uint8_t    pad;
} vka_l2_gfx_ent;

static struct {
    vka_l2_tagset  tags[VKA_L2_GFX_SETS];
    vka_l2_gfx_ent ent[VKA_L2_GFX_CAP];
    uint8_t        short_keys[VKA_L2_GFX_CAP][VKA_L2_GFX_SHORT_MAX];
    uint8_t       *full_keys;    // lazily allocated only when klen > VKA_L2_GFX_SHORT_MAX
    size_t         full_stride;
    uint8_t        rr[VKA_L2_GFX_SETS];
    uint64_t       last_h;
    uint32_t       last_idx;
} g_l2_gfx;

static inline uint8_t *vka_l2_gfx_keyptr(uint32_t idx, size_t klen) {
    if (__builtin_expect(klen <= VKA_L2_GFX_SHORT_MAX, 1)) return g_l2_gfx.short_keys[idx];
    return g_l2_gfx.full_keys ? g_l2_gfx.full_keys + (size_t)idx * g_l2_gfx.full_stride : NULL;
}

static inline vka_l2_gfx_ent *vka_l2_gfx_lookup(const void *key, size_t klen, uint64_t *out_h) {
    uint64_t h = vka_wyhash(key, klen);
    *out_h = h;
    // 1-entry L1 hot hint: consecutive identical draws match on the first check
    if (__builtin_expect(g_l2_gfx.last_h == h, 0)) {
        uint32_t idx = g_l2_gfx.last_idx;
        if (g_l2_gfx.ent[idx].klen == klen) {
            const uint8_t *kp = vka_l2_gfx_keyptr(idx, klen);
            if (kp && memcmp(kp, key, klen) == 0) return &g_l2_gfx.ent[idx];
        }
    }
    uint32_t set = (uint32_t)((h >> 1) & (VKA_L2_GFX_SETS - 1));
    const uint64_t *th = g_l2_gfx.tags[set].h;
    uint32_t base = set * VKA_L2_WAYS;
    for (uint32_t w = 0; w < VKA_L2_WAYS; w++) {
        if (__builtin_expect(th[w] == h, 0)) {
            uint32_t idx = base + w;
            if (g_l2_gfx.ent[idx].klen == klen) {
                const uint8_t *kp = vka_l2_gfx_keyptr(idx, klen);
                if (kp && memcmp(kp, key, klen) == 0) {
                    g_l2_gfx.last_h = h;
                    g_l2_gfx.last_idx = idx;
                    return &g_l2_gfx.ent[idx];
                }
            }
        }
    }
    return NULL;
}

static void vka_l2_gfx_insert(const void *key, size_t klen, uint64_t h, void *g, VkPipeline p,
                              uint32_t gen, uint8_t finalized) {
    if (klen > VKA_L2_GFX_SHORT_MAX) {
        if (!g_l2_gfx.full_keys || klen > g_l2_gfx.full_stride) {
            size_t stride = (klen + 15u) & ~15u;
            uint8_t *buf = (uint8_t *)calloc(VKA_L2_GFX_CAP, stride);
            if (!buf) return;
            free(g_l2_gfx.full_keys);
            g_l2_gfx.full_keys = buf;
            g_l2_gfx.full_stride = stride;
            // Clear any prior long-key tags if stride grew
            memset(g_l2_gfx.tags, 0, sizeof g_l2_gfx.tags);
            g_l2_gfx.last_h = 0;
        }
    }
    uint32_t set = (uint32_t)((h >> 1) & (VKA_L2_GFX_SETS - 1));
    uint64_t *th = g_l2_gfx.tags[set].h;
    uint32_t base = set * VKA_L2_WAYS;
    uint32_t way = VKA_L2_WAYS;
    // Update existing key in place if present, else pick first empty slot
    for (uint32_t w = 0; w < VKA_L2_WAYS; w++) {
        if (th[w] == h) {
            uint32_t idx = base + w;
            const uint8_t *kp = vka_l2_gfx_keyptr(idx, klen);
            if (g_l2_gfx.ent[idx].klen == klen && kp && memcmp(kp, key, klen) == 0) { way = w; break; }
        } else if (!th[w] && way == VKA_L2_WAYS) {
            way = w;
        }
    }
    if (way == VKA_L2_WAYS) way = (g_l2_gfx.rr[set]++) & (VKA_L2_WAYS - 1);
    uint32_t idx = base + way;
    uint8_t *dst = vka_l2_gfx_keyptr(idx, klen);
    if (!dst) return;
    memcpy(dst, key, klen);
    g_l2_gfx.ent[idx] = (vka_l2_gfx_ent){
        .g = g, .p = p, .gen = gen, .klen = (uint16_t)klen, .finalized = finalized, .pad = 0
    };
    th[way] = h;
    g_l2_gfx.last_h = h;
    g_l2_gfx.last_idx = idx;
}

// Pipeline Layout L2 cache (256 entries)
static struct {
    vka_l2_tagset tags[VKA_L2_LAY_SETS];
    uint8_t       keys[VKA_L2_LAY_CAP][VKA_L2_LAY_KEY_BYTES];
    vka_layout    vals[VKA_L2_LAY_CAP];
    uint8_t       rr[VKA_L2_LAY_SETS];
    uint64_t      last_h;
    uint32_t      last_idx;
} g_l2_lay;

static inline int vka_l2_lay_lookup(const void *key72, uint64_t *out_h, vka_layout *out) {
    uint64_t h = vka_wyhash72(key72);
    *out_h = h;
    if (__builtin_expect(g_l2_lay.last_h == h, 0)) {
        uint32_t idx = g_l2_lay.last_idx;
        if (memcmp(g_l2_lay.keys[idx], key72, VKA_L2_LAY_KEY_BYTES) == 0) {
            *out = g_l2_lay.vals[idx];
            return 1;
        }
    }
    uint32_t set = (uint32_t)((h >> 1) & (VKA_L2_LAY_SETS - 1));
    const uint64_t *th = g_l2_lay.tags[set].h;
    uint32_t base = set * VKA_L2_WAYS;
    for (uint32_t w = 0; w < VKA_L2_WAYS; w++) {
        if (__builtin_expect(th[w] == h, 0)) {
            uint32_t idx = base + w;
            if (memcmp(g_l2_lay.keys[idx], key72, VKA_L2_LAY_KEY_BYTES) == 0) {
                g_l2_lay.last_h = h;
                g_l2_lay.last_idx = idx;
                *out = g_l2_lay.vals[idx];
                return 1;
            }
        }
    }
    return 0;
}

static void vka_l2_lay_insert(const void *key72, uint64_t h, const vka_layout *val) {
    uint32_t set = (uint32_t)((h >> 1) & (VKA_L2_LAY_SETS - 1));
    uint64_t *th = g_l2_lay.tags[set].h;
    uint32_t base = set * VKA_L2_WAYS;
    uint32_t way = VKA_L2_WAYS;
    for (uint32_t w = 0; w < VKA_L2_WAYS; w++) {
        if (th[w] == h && memcmp(g_l2_lay.keys[base + w], key72, VKA_L2_LAY_KEY_BYTES) == 0) {
            way = w; break;
        }
        if (!th[w] && way == VKA_L2_WAYS) way = w;
    }
    if (way == VKA_L2_WAYS) way = (g_l2_lay.rr[set]++) & (VKA_L2_WAYS - 1);
    uint32_t idx = base + way;
    memcpy(g_l2_lay.keys[idx], key72, VKA_L2_LAY_KEY_BYTES);
    g_l2_lay.vals[idx] = *val;
    th[way] = h;
    g_l2_lay.last_h = h;
    g_l2_lay.last_idx = idx;
}

// Compute PSO L2 cache (256 entries)
typedef struct {
    void      *g;
    VkPipeline p;
    uint32_t   gen;
    uint32_t   pad;
} vka_l2_cs_ent;

static struct {
    vka_l2_tagset tags[VKA_L2_CS_SETS];
    uint8_t       keys[VKA_L2_CS_CAP][VKA_L2_CS_KEY_BYTES];
    vka_l2_cs_ent ent[VKA_L2_CS_CAP];
    uint8_t       rr[VKA_L2_CS_SETS];
    uint64_t      last_h;
    uint32_t      last_idx;
} g_l2_cs;

static inline vka_l2_cs_ent *vka_l2_cs_lookup(const void *key32, uint64_t *out_h) {
    uint64_t h = vka_wyhash32(key32);
    *out_h = h;
    if (__builtin_expect(g_l2_cs.last_h == h, 0)) {
        uint32_t idx = g_l2_cs.last_idx;
        if (memcmp(g_l2_cs.keys[idx], key32, VKA_L2_CS_KEY_BYTES) == 0) return &g_l2_cs.ent[idx];
    }
    uint32_t set = (uint32_t)((h >> 1) & (VKA_L2_CS_SETS - 1));
    const uint64_t *th = g_l2_cs.tags[set].h;
    uint32_t base = set * VKA_L2_WAYS;
    for (uint32_t w = 0; w < VKA_L2_WAYS; w++) {
        if (__builtin_expect(th[w] == h, 0)) {
            uint32_t idx = base + w;
            if (memcmp(g_l2_cs.keys[idx], key32, VKA_L2_CS_KEY_BYTES) == 0) {
                g_l2_cs.last_h = h;
                g_l2_cs.last_idx = idx;
                return &g_l2_cs.ent[idx];
            }
        }
    }
    return NULL;
}

static void vka_l2_cs_insert(const void *key32, uint64_t h, void *g, VkPipeline p, uint32_t gen) {
    uint32_t set = (uint32_t)((h >> 1) & (VKA_L2_CS_SETS - 1));
    uint64_t *th = g_l2_cs.tags[set].h;
    uint32_t base = set * VKA_L2_WAYS;
    uint32_t way = VKA_L2_WAYS;
    for (uint32_t w = 0; w < VKA_L2_WAYS; w++) {
        if (th[w] == h && memcmp(g_l2_cs.keys[base + w], key32, VKA_L2_CS_KEY_BYTES) == 0) {
            way = w; break;
        }
        if (!th[w] && way == VKA_L2_WAYS) way = w;
    }
    if (way == VKA_L2_WAYS) way = (g_l2_cs.rr[set]++) & (VKA_L2_WAYS - 1);
    uint32_t idx = base + way;
    memcpy(g_l2_cs.keys[idx], key32, VKA_L2_CS_KEY_BYTES);
    g_l2_cs.ent[idx] = (vka_l2_cs_ent){.g = g, .p = p, .gen = gen, .pad = 0};
    th[way] = h;
    g_l2_cs.last_h = h;
    g_l2_cs.last_idx = idx;
}

static void vka_pso_l2_reset(void) {
    memset(g_l2_gfx.tags, 0, sizeof g_l2_gfx.tags);
    memset(g_l2_gfx.rr, 0, sizeof g_l2_gfx.rr);
    g_l2_gfx.last_h = 0;
    memset(g_l2_lay.tags, 0, sizeof g_l2_lay.tags);
    memset(g_l2_lay.rr, 0, sizeof g_l2_lay.rr);
    g_l2_lay.last_h = 0;
    memset(g_l2_cs.tags, 0, sizeof g_l2_cs.tags);
    memset(g_l2_cs.rr, 0, sizeof g_l2_cs.rr);
    g_l2_cs.last_h = 0;
}

// Register the active replay recording thread (called from vka_draw_sub_begin).
void vka_pso_rec_thread(void) {
    uint64_t me = vka_pso_cur_tid();
    if (__builtin_expect(g_pso_l2_owner != me, 0)) {
        // Clear owner first so no stale thread can claim ownership during reset
        atomic_store_explicit(&g_pso_rec_owner, 0, memory_order_release);
        vka_pso_l2_reset();
        g_pso_l2_owner = me;
        atomic_store_explicit(&g_pso_rec_owner, me, memory_order_release);
    }
}

#endif // VKA_PSO_CACHE_INC

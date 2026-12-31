// The texture cache's serial -> image map and the set of serials the CPU wrote early (vka_tex.c "Images by serial"): open addressing with tombstones.
// Before (until 2026-11-12) put stopped at the first tombstone of a probe chain and wrote there without looking further, so a serial whose live entry sat behind a tombstone
// was stored twice, and the delete that followed (map_del) left the second copy: a later get found an image that had been let go. The count of entries only went up (a put
// into a tombstone counted too, a delete never took one off), so the table doubled with the serials ever registered and map_del_im's scan of it grew with the session.
// Now: a probe runs past tombstones to the key or an empty slot; a new key goes into the first tombstone seen only after the chain proved it absent; live entries and tombstones
// are counted apart; the table is made again at the same size when tombstones filled it, and grows only when live entries need it.
// The includer defines VKA_SMAP_IM as the image type (with a uint32_t smap_n field, zero at first: its entries in the map; and a uint64_t serial, the one it is most likely under). Not thread-safe: the includer's lock (g_tmu). Tested by runtime/tests/t_android_smap.c
#ifndef VKA_SMAP_H
#define VKA_SMAP_H
#include <stddef.h>
#include <stdint.h>
#include <stdatomic.h>
#include <stdlib.h>

#define VKSM_TOMB (~0ull)   // never a valid serial
typedef struct { uint64_t serial; VKA_SMAP_IM *im; } smap_ent;   // serial 0 = empty, im NULL with a serial = a texture that has no image (format refused)
// Every deletion of a serial expires the views kept by it (epochs, may be NULL): a view found through a serial stands exactly while that serial's entry does, whichever
// path takes the entry out. Bucket collisions cost a fresh lookup.
enum { VKSM_EPOCH_COUNT = 256 };   // 1 KiB of counters for the sequential texture serials
typedef _Atomic uint32_t vksm_epochs[VKSM_EPOCH_COUNT];
typedef struct { smap_ent *e; size_t cap, live, tomb; _Atomic uint32_t *epochs; } vksm;   // cap: a power of two or 0; live + tomb < cap always, so a probe meets an empty slot

static size_t vksm_hslot(uint64_t s, size_t cap) { return (size_t)((s * 0x9E3779B97F4A7C15ull) >> 20) & (cap - 1); }
static smap_ent *vksm_get(const vksm *m, uint64_t s) {
    if (!m->cap) return NULL;
    for (size_t i = vksm_hslot(s, m->cap);; i = (i + 1) & (m->cap - 1)) { if (m->e[i].serial == s) return &m->e[i]; if (!m->e[i].serial) return NULL; }
}
// The live entries again in a table of cap slots (no tombstones). 0: no memory (the table stays as it was)
static int vksm_rebuild(vksm *m, size_t cap) {
    smap_ent *n = calloc(cap, sizeof *n);
    if (!n) return 0;
    for (size_t i = 0; i < m->cap; i++) if (m->e[i].serial && m->e[i].serial != VKSM_TOMB) {
        size_t j = vksm_hslot(m->e[i].serial, cap); while (n[j].serial) j = (j + 1) & (cap - 1);
        n[j] = m->e[i];
    }
    free(m->e); m->e = n; m->cap = cap; m->tomb = 0; return 1;
}
// s -> im. 0: the table could not take a new key (no memory): s is not in it
static int vksm_put(vksm *m, uint64_t s, VKA_SMAP_IM *im) {
    smap_ent *e = vksm_get(m, s);
    if (e) { if (e->im) e->im->smap_n--; if (im) im->smap_n++; e->im = im; return 1; }   // (the images' entry counts: vksm_del_im)
    if ((m->live + m->tomb + 1) * 2 > m->cap) {   // full of live entries and tombstones: grown when live entries are the cause (room for a quarter of the table before the next), else only cleaned
        size_t c = m->cap ? m->cap : 1024; while ((m->live + 1) * 4 > c) c *= 2;
        if (!vksm_rebuild(m, c) && m->live + m->tomb + 1 >= m->cap) return 0;   // (without memory the old table serves while it keeps an empty slot)
    }
    size_t i = vksm_hslot(s, m->cap);
    while (m->e[i].serial && m->e[i].serial != VKSM_TOMB) i = (i + 1) & (m->cap - 1);   // (s is absent: the first free slot, a tombstone or the empty one)
    if (m->e[i].serial == VKSM_TOMB) m->tomb--;
    m->e[i] = (smap_ent){s, im}; m->live++; if (im) im->smap_n++; return 1;
}
typedef struct { unsigned bucket; uint32_t value; } vksm_stamp;
static inline unsigned vksm_epoch_bucket(uint64_t serial) { return (unsigned)serial % VKSM_EPOCH_COUNT; }
static void vksm_del_ent(vksm *m, smap_ent *e) { if (m->epochs) atomic_fetch_add_explicit(&m->epochs[vksm_epoch_bucket(e->serial)], 1, memory_order_release); if (e->im) e->im->smap_n--; e->serial = VKSM_TOMB; e->im = NULL; m->live--; m->tomb++; }
static int vksm_del(vksm *m, uint64_t s) { smap_ent *e = vksm_get(m, s); if (e) vksm_del_ent(m, e); return e != NULL; }
static inline vksm_stamp vksm_stamp_of(const vksm_epochs epochs, uint64_t serial) {
    unsigned bucket = vksm_epoch_bucket(serial);
    return (vksm_stamp){bucket, atomic_load_explicit(&epochs[bucket], memory_order_relaxed)};
}
static inline int vksm_stamp_valid(const vksm_epochs epochs, vksm_stamp stamp) {
    return stamp.value == atomic_load_explicit(&epochs[stamp.bucket], memory_order_acquire);
}
// Every entry of im out; how many.
// The image counts its entries (smap_n, a field of VKA_SMAP_IM kept by put and del; an image is in one map with a non-NULL entry), so an image with none costs nothing
// and the scan ends at its last entry; nearly every image has one entry, under its own serial, found without a scan. Before, every image let go scanned the whole table under the includer's lock: a game streaming terrain textures (a fork,
// AYN Thor, a 30 s profile) spent 3.2 s of CPU here in nvnTextureFinalize on the game's threads while the replay thread waited 5.5 s for the lock (stalls of 50-140 ms)
static int vksm_del_im(vksm *m, VKA_SMAP_IM *im) {
    int n = 0; uint32_t want = im->smap_n;
    smap_ent *own = want ? vksm_get(m, im->serial) : NULL;
    if (own && own->im == im) { vksm_del_ent(m, own); n++; }
    for (size_t i = 0; n < (int)want && i < m->cap; i++) if (m->e[i].serial && m->e[i].serial != VKSM_TOMB && m->e[i].im == im) { vksm_del_ent(m, &m->e[i]); n++; }
    return n;
}
// Each mapped serial owns one image reference. The presentation queue, pending writes,
// and mip children can retain others after a pool or a cache entry has gone away.
// (from the image's count: a walk of the whole map here, and one more in vksm_del_im, made each eviction cost 0.04-0.1 ms on an Adreno 740 device, Ocarina of Time: 821
// images let go at once held one frame for 62 ms, all of it the replay thread's own CPU; Dev 813, 2026-12-25)
static int vksm_cache_only(const VKA_SMAP_IM *im, int refs) { return refs == (int)im->smap_n; }
static void vksm_release_image(vksm *m, VKA_SMAP_IM *im, void (*release)(VKA_SMAP_IM *)) {
    int n = vksm_del_im(m, im);
    while (n-- > 0) release(im);
}
static size_t vksm_release_pool(vksm *m, const void *pool, void (*release)(VKA_SMAP_IM *)) {
    size_t removed = 0;
    for (size_t i = 0; i < m->cap; i++) {
        VKA_SMAP_IM *im = m->e[i].im;
        if (im && im->pool == pool) {
            vksm_del_ent(m, &m->e[i]);
            release(im);
            removed++;
        }
    }
    return removed;
}
#endif

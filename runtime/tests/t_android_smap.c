// The texture cache's serial -> image map and its set of early CPU writes (runtime/vulkan/vka_smap.h; vka_tex.c "Images by serial"): against a plain array, through
// serials that collide into one probe chain with tombstones in it (a put of a live key behind a tombstone must not store it twice: the delete would leave a copy), the live count,
// the entries of an image going together, and the table staying small under a churn of many short-lived serials
#include <stdio.h>
#include <stdint.h>
#include <string.h>
typedef struct img { int id, refs; const void *pool; uint32_t smap_n; uint64_t serial; } img;   // smap_n: the image's entries, serial: the one tried first (vka_smap.h)
#define VKA_SMAP_IM img
#include "vulkan/vka_smap.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { if (fails++ < 20) { printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } } while (0)
static uint64_t rng = 88172645463325252ull;
static uint64_t rnd(void) { rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17; return rng; }

static int destroyed;
static img *owned_image(const void *pool, int refs) {
    img *im = calloc(1, sizeof *im);
    im->pool = pool;
    im->refs = refs;
    return im;
}
static void drop_image(img *im) {
    CHECK(im->refs > 0, "released an unowned image");
    if (--im->refs == 0) { destroyed++; free(im); }
}
static void pool_ownership(void) {
    int a = 0, b = 0;
    vksm m = {0};
    // Two texture aliases, one held presentation source and one queued region write.
    img *shared = owned_image(&a, 4);
    img *only_mapped = owned_image(&a, 1);
    img *other = owned_image(&b, 1);
    vksm_put(&m, 1, shared); vksm_put(&m, 2, shared);
    vksm_put(&m, 3, only_mapped); vksm_put(&m, 4, other);
    CHECK(!vksm_cache_only(shared, shared->refs), "cache eviction accepted two active consumers");
    vksm_release_pool(&m, &a, drop_image);
    CHECK(!vksm_get(&m, 1) && !vksm_get(&m, 2) && !vksm_get(&m, 3), "finalized pool kept a serial");
    CHECK(m.live == 1 && vksm_get(&m, 4)->im == other, "another pool lost its image");
    CHECK(destroyed == 1 && shared->refs == 2, "two retained uses must survive pool teardown");
    drop_image(shared);
    CHECK(destroyed == 1 && shared->refs == 1, "the queued write must survive the present's release");
    drop_image(shared);
    CHECK(destroyed == 2, "last owner must free the retired image");
    CHECK(vksm_cache_only(other, other->refs), "cache-only image could not be evicted");
    vksm_release_image(&m, other, drop_image);
    CHECK(destroyed == 3 && !m.live, "cache eviction must drop its final reference");
    free(m.e);
}
static size_t count_key(const vksm *m, uint64_t s) { size_t n = 0; for (size_t i = 0; i < m->cap; i++) n += m->e[i].serial == s; return n; }
static void check_counts(const vksm *m) {
    size_t l = 0, t = 0; for (size_t i = 0; i < m->cap; i++) { if (m->e[i].serial == VKSM_TOMB) t++; else if (m->e[i].serial) l++; }
    CHECK(l == m->live && t == m->tomb, "counts live %zu/%zu tomb %zu/%zu", l, m->live, t, m->tomb);
    CHECK(!m->cap || m->live + m->tomb < m->cap, "no empty slot: %zu + %zu of %zu", m->live, m->tomb, m->cap);
}

int main(void) {
    pool_ownership();
    img ims[8]; for (int i = 0; i < 8; i++) ims[i] = (img){ .id = i };
    // 1. a chain with a tombstone before a live key: re-put must overwrite, delete must remove it for good
    {   vksm m = {0}; uint64_t k[3]; int n = 0; CHECK(vksm_put(&m, 1, &ims[0]), "put");   // (cap 1024 now)
        size_t home = vksm_hslot(1, m.cap);
        for (uint64_t s = 2; n < 3 && s < 1000000; s++) if (vksm_hslot(s, m.cap) == home) k[n++] = s;
        CHECK(n == 3, "no collisions found");
        vksm_put(&m, k[0], &ims[1]); vksm_put(&m, k[1], &ims[2]);   // chain: 1, k0, k1
        CHECK(vksm_del(&m, 1), "del head"); CHECK(vksm_del(&m, k[0]), "del mid");   // tombstones before k1
        CHECK(vksm_put(&m, k[1], &ims[3]), "re-put");
        CHECK(count_key(&m, k[1]) == 1, "k1 stored %zu times", count_key(&m, k[1]));
        CHECK(vksm_get(&m, k[1]) && vksm_get(&m, k[1])->im == &ims[3], "k1 image");
        CHECK(m.live == 1 && m.tomb == 2, "live %zu tomb %zu", m.live, m.tomb);
        CHECK(vksm_del(&m, k[1]), "del k1"); CHECK(!vksm_get(&m, k[1]), "k1 still found after delete: a stale copy");
        vksm_put(&m, k[2], &ims[4]); CHECK(m.tomb == 2, "a new key takes the first tombstone: tomb %zu", m.tomb);
        check_counts(&m); free(m.e); }
    // 2. random operations against a reference
    {   enum { K = 3000 }; static img *ref[K]; static int has[K]; vksm m = {0};
        for (int i = 0; i < 8; i++) ims[i].smap_n = 0;   // a new map (the one before was freed with its entries)
        for (int it = 0; it < 400000; it++) {
            int k = (int)(rnd() % K); uint64_t s = (uint64_t)k * 4096 + 7;
            if (rnd() % 3 < 2) { img *im = &ims[rnd() % 8]; if (rnd() % 16 == 0) im = NULL; CHECK(vksm_put(&m, s, im), "put"); ref[k] = im; has[k] = 1; }
            else { int r = vksm_del(&m, s); CHECK(r == has[k], "del said %d, had %d", r, has[k]); has[k] = 0; }
            if (it % 5000 == 0) { check_counts(&m);
                for (int j = 0; j < K; j++) { uint64_t t = (uint64_t)j * 4096 + 7; smap_ent *e = vksm_get(&m, t); size_t c = count_key(&m, t);
                    CHECK(has[j] ? e && e->im == ref[j] && c == 1 : !e && c == 0, "key %d: has %d found %d copies %zu", j, has[j], e != NULL, c); } }
        }
        // an image's entries go together
        int want = 0; for (int j = 0; j < K; j++) if (has[j] && ref[j] == &ims[1]) { has[j] = 0; want++; }
        for (int q = 0; q < 8; q++) {   // each image counts its entries (image 1's are out of has[] already: want)
            uint32_t c = 0; for (int j = 0; j < K; j++) c += has[j] && ref[j] == &ims[q];
            CHECK(ims[q].smap_n == (q == 1 ? (uint32_t)want : c), "image %d counts %u entries, has %u", q, ims[q].smap_n, q == 1 ? (uint32_t)want : c); }
        for (int q = 1; q < 8; q++) {   // refs that only the map holds, by a walk of it: vksm_cache_only's answer
            int c = 0; for (size_t i = 0; i < m.cap; i++) c += m.e[i].im == &ims[q];
            CHECK(vksm_cache_only(&ims[q], c) && !vksm_cache_only(&ims[q], c + 1), "image %d: %d entries in the table", q, c); }
        // the one under its own serial goes first, once; a serial of its own that is another image's by now is left alone
        for (int j = 0; j < K; j++) if (vksm_get(&m, (uint64_t)j * 4096 + 7) && vksm_get(&m, (uint64_t)j * 4096 + 7)->im == &ims[1]) ims[1].serial = (uint64_t)j * 4096 + 7;
        ims[2].serial = ims[1].serial; int two = (int)ims[2].smap_n;
        CHECK(vksm_del_im(&m, &ims[2]) == two && vksm_get(&m, ims[1].serial) && vksm_get(&m, ims[1].serial)->im == &ims[1], "del_im took another image's entry");
        for (int j = 0; j < K; j++) if (ref[j] == &ims[2]) has[j] = 0;
        CHECK(vksm_del_im(&m, &ims[1]) == want && want > 0, "del_im %d", want);
        CHECK(ims[1].smap_n == 0 && vksm_del_im(&m, &ims[1]) == 0, "an image without entries: nothing to scan for");
        for (size_t i = 0; i < m.cap; i++) CHECK(!(m.e[i].serial && m.e[i].serial != VKSM_TOMB && m.e[i].im == &ims[1]), "image left an entry");
        check_counts(&m); CHECK(m.cap <= 16384, "cap %zu after random ops on %d keys", m.cap, K); free(m.e); }
    // 3. churn: a million short-lived serials, a few live at a time: the table does not grow
    for (int i = 0; i < 8; i++) ims[i].smap_n = 0;   // a new map
    {   vksm m = {0}; for (uint64_t s = 1; s <= 1000000; s++) { vksm_put(&m, s, &ims[s & 7]); if (s > 40) CHECK(vksm_del(&m, s - 40), "del"); }
        CHECK(m.live == 40, "live %zu", m.live); CHECK(m.cap == 1024, "cap grew to %zu", m.cap); check_counts(&m);
        for (uint64_t s = 1; s <= 1000000 - 40; s += 9973) CHECK(!vksm_get(&m, s), "stale %llu", (unsigned long long)s);
        // many live entries do grow it, and keep them all
        for (uint64_t s = 2000000; s < 2000000 + 5000; s++) vksm_put(&m, s, &ims[1]);
        CHECK(m.live == 5040 && m.cap >= 8192 && m.cap <= 32768, "live %zu cap %zu", m.live, m.cap);
        for (uint64_t s = 2000000; s < 2000000 + 5000; s++) CHECK(vksm_get(&m, s), "lost %llu", (unsigned long long)s);
        check_counts(&m); free(m.e); }
    // 4. the set (cpuw): add twice, remove once
    {   vksm m = {0}; vksm_put(&m, 5, NULL); vksm_put(&m, 5, NULL); CHECK(m.live == 1, "set live %zu", m.live);
        CHECK(vksm_del(&m, 5) && !vksm_del(&m, 5) && !vksm_get(&m, 5), "set remove"); free(m.e); }
    {
        static vksm_epochs epochs;
        vksm m = {.epochs = epochs};
        img im = {0};
        uint64_t colliding_serial = 1 + VKSM_EPOCH_COUNT;
        CHECK(vksm_put(&m, 1, &im) && vksm_put(&m, 2, &im) && vksm_put(&m, colliding_serial, &im), "map aliases");
        vksm_stamp removed = vksm_stamp_of(epochs, 1);
        vksm_stamp other = vksm_stamp_of(epochs, 2);
        vksm_stamp collision = vksm_stamp_of(epochs, colliding_serial);
        CHECK(!vksm_del(&m, colliding_serial + VKSM_EPOCH_COUNT), "deleted a serial that is not there");
        CHECK(vksm_stamp_valid(epochs, removed), "a missing serial leaves its bucket alone");
        CHECK(vksm_del(&m, 1), "del");
        CHECK(!vksm_get(&m, 1) && !vksm_stamp_valid(epochs, removed), "removed mapping and stamp expire");
        CHECK(vksm_get(&m, colliding_serial) && !vksm_stamp_valid(epochs, collision), "colliding stamp expires conservatively");
        CHECK(vksm_get(&m, 2) && vksm_stamp_valid(epochs, other), "unrelated alias remains valid");
        // The other ways out of the map: an image let go with its entries, an eviction, a finalized pool. Each expires the serials it takes and no other one's
        img a = {.refs = 9, .pool = &a}, b = {.refs = 9, .pool = &b}, c = {.refs = 9, .pool = &c}; vksm_stamp s[6];
        CHECK(vksm_put(&m, 11, &a) && vksm_put(&m, 12, &a) && vksm_put(&m, 13, &b) && vksm_put(&m, 14, &c), "put");
        #define TAKE() for (int i = 1; i < 5; i++) s[i] = vksm_stamp_of(epochs, 10 + (uint64_t)i)
        #define IS(w1, w2, w3, w4) (vksm_stamp_valid(epochs, s[1]) == w1 && vksm_stamp_valid(epochs, s[2]) == w2 && vksm_stamp_valid(epochs, s[3]) == w3 && vksm_stamp_valid(epochs, s[4]) == w4)
        TAKE(); CHECK(vksm_del_im(&m, &b) == 1 && IS(1, 1, 0, 1), "del_im expires its image's serial alone");
        TAKE(); vksm_release_pool(&m, &a, drop_image); CHECK(IS(0, 0, 1, 1), "a finalized pool expires its images' serials alone");
        TAKE(); vksm_release_image(&m, &c, drop_image); CHECK(IS(1, 1, 1, 0), "an eviction expires its image's serial alone");
        TAKE(); CHECK(vksm_put(&m, 15, &a) && vksm_rebuild(&m, m.cap * 2) && IS(1, 1, 1, 1), "a new serial or a table made again expires nothing");
        free(m.e);
    }
    printf(fails ? "t_android_smap: %d FAILED\n" : "t_android_smap: OK\n", fails); return fails != 0;
}

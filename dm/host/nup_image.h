// A NUP container (github.com/a55uka/nup, SPEC.md 1.0-draft; android/NUP.md) as a RomFS image: one package's RomFS subtree is turned into the
// in-memory index a DMROMFS1 image has (romfs_image.h), so hle_fs.c's lookups, listings and sizes are the same code for both.
//
// Naming: "<file>.nup", "<file>.nup:<selector>" or "<file>.nup:<selector>/romfs", the selector being base, program/1, update/<decimal version> or
// addon/<16 hex digits>; with none, the highest-version update's RomFS, else the base's. The host's own add-on mounts use "aoc/<index>": the addon
// package whose title ID's low 12 bits are the index (pack_android.py's index, tid - application - 0x1000).
//
// Files: a raw file (codec 0) is an image entry like a DMROMFS1 file (a = its extent's offset in the .nup, b = its size) and is read with pread.
// An LZ4B file (codec 2) has IMG_ENT_LZ4B set. A read unpacks just the blocks it touches, with no whole-file cache.
// A zstd file (codec 1, one frame for the whole file) has IMG_ENT_ZSTD set, a = its index in the image's nup_z table; it is decompressed whole
// into memory when the game opens it and kept while it is open, then in a small least-recently-used cache (DM_NUP_CACHE_MB, default 128: memory is tight on the phone, MKW runs with under 700 MB free, and a file decompresses again in milliseconds).
// The largest compressed file in Donkey Kong Bananza is 53 MiB and only 8 are over 16 MiB, so whole-file buffers stay small; a cache on disk
// would have given back what compression saved (5.6 GiB of compressed files that shrink by 13 %).
// A large file (DM_NUP_DISK_MB, default 64 MiB and more; 0 = none) is decompressed by streaming into an unlinked temporary file ($TMPDIR, the app's
// cache folder on Android) and mapped read-only: its pages are the file's (clean page cache the kernel reclaims under pressure, read in again when
// touched), not anonymous memory, and it is decompressed once for the image's life. Pokemon Pokopia's 0x38f972af.fdata is 2.38 GiB: decompressed
// into memory it took 2.38 GiB of anonymous memory for as long as it was open, and the extent's 2.4 GiB buffer beside it while it was decompressed
// (12.5 GB resident at boot with the placed pools, killed by the low-memory killer). Without a temporary file it falls back to memory, as before.
#pragma once
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "romfs_image.h"
#include "lz4_block.h"
#include "nsp_toc.h"
#include "plat/plat.h"

// zstd's decompressor (dm/third_party/zstd/zstddeclib.c): DM_NUP_ZSTD is defined where it is linked (the Android host, android/host/CMakeLists.txt,
// and the unit tests). Without it (the Mac and iOS hosts) a zstd file fails to open with a red line (nup_z_get). Raw and LZ4B files still read.
#ifdef DM_NUP_ZSTD
size_t ZSTD_decompress(void *dst, size_t dst_cap, const void *src, size_t src_size);
unsigned ZSTD_isError(size_t code);
const char *ZSTD_getErrorName(size_t code);
typedef struct ZSTD_DCtx_s ZSTD_DStream;
typedef struct ZSTD_inBuffer_s { const void *src; size_t size; size_t pos; } ZSTD_inBuffer;
typedef struct ZSTD_outBuffer_s { void *dst; size_t size; size_t pos; } ZSTD_outBuffer;
ZSTD_DStream *ZSTD_createDStream(void);
size_t ZSTD_freeDStream(ZSTD_DStream *zds);
size_t ZSTD_decompressStream(ZSTD_DStream *zds, ZSTD_outBuffer *output, ZSTD_inBuffer *input);
#endif
#include <sys/mman.h>
#include <time.h>
static inline uint64_t dm_now_ns_nup(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }

#define IMG_ENT_ZSTD 4   // in memory only (a NUP image): a = index in nup_z
#define IMG_ENT_LZ4B 8   // in memory only (a NUP image): a = index in blocks
#define NUP_NONE 0xFFFFFFFFu

typedef struct {
    uint64_t off, stored, size;
    uint32_t block;
    uint64_t id;   // unique non-zero file identity for the LZ4B block cache (0 = standalone uncached read)
} nup_lz4b;

typedef struct {
    uint64_t off, stored, size;
    uint8_t *buf;          // the decompressed file, or NULL
    uint8_t mapped;        // buf is a read-only map of a temporary file (a large file): kept for the image's life, not in the cache's budget
    uint32_t refs;         // opens holding buf
    uint8_t loading;       // a thread is decompressing it (the others wait on nup_aux.cv)
    uint64_t used;         // LRU stamp
} nup_z;
typedef struct {
    pthread_mutex_t lock; pthread_cond_t cv;
    uint64_t nz, nb, held, budget, clock, disk_min, ndec;   // disk_min: files of this size and more go to a temporary file (0: none); ndec: decompressions
    nup_z *z;
    nup_lz4b *blocks;
    char what[160];        // "<file> package <selector>", for messages
} nup_aux;

static void nup_aux_free(void *p) {
    nup_aux *a = p; if (!a) return;
    for (uint64_t i = 0; i < a->nz; i++) { if (a->z[i].mapped) munmap(a->z[i].buf, a->z[i].size ? (size_t)a->z[i].size : 1); else free(a->z[i].buf); }
    free(a->z); free(a->blocks); pthread_mutex_destroy(&a->lock); pthread_cond_destroy(&a->cv); free(a);
}

// "<file>.nup[:<selector>[/romfs]]" → the file's path in file (NUL-terminated) and the selector in sel ("" for none, "/romfs" dropped). 0 for a
// spec that does not name a .nup.
static int nup_split(const char *spec, char *file, size_t fn, char *sel, size_t sn) {
    const char *c = NULL;
    for (const char *p = spec; *p; p++) if (!strncmp(p, ".nup:", 5) || !strncmp(p, ".nsp:", 5)) c = p;   // a plaintext NSP is read as a NUP file (nsp_toc.h)
    size_t L = strlen(spec);
    if (!c) {
        if (L < 4 || (strcmp(spec + L - 4, ".nup") && strcmp(spec + L - 4, ".nsp"))) return 0;
        if (L >= fn) return 0;
        memcpy(file, spec, L + 1); if (sn) sel[0] = 0; return 1;
    }
    size_t flen = (size_t)(c - spec) + 4;
    if (flen >= fn || strlen(c + 5) >= sn) return 0;
    memcpy(file, spec, flen); file[flen] = 0;
    strlcpy(sel, c + 5, sn);
    size_t s = strlen(sel);
    while (s && sel[s - 1] == '/') sel[--s] = 0;
    if (s >= 6 && !strcmp(sel + s - 6, "/romfs")) sel[s - 6] = 0;
    return 1;
}
static int nup_is_spec(const char *spec) { char file[1100], sel[128]; return spec && nup_split(spec, file, sizeof file, sel, sizeof sel); }

// A .nup's file part may be "fd:<n>/<name>" in place of a path: descriptor n, which the launcher opened for a .nup picked with Android's file picker (an app may open
// such a document only through its provider, by no path; android/NUP.md "A .nup used where it is"). <name> is only for messages. Each image opens its own duplicate
// (reads are pread only, so the shared file position never matters) and closes it with the image; the launcher's descriptor stays open for the process's life.
// 1 and *fd for that form, 0 for a path; -1 (errno EBADF) for the form with a descriptor that is not open
static int nup_fd_spec(const char *file, int *fd) {
    if (strncmp(file, "fd:", 3) || file[3] < '0' || file[3] > '9') return 0;
    char *end; long n = strtol(file + 3, &end, 10);
    if ((*end != '/' && *end) || n < 0 || n > INT_MAX) return 0;
    if (fcntl((int)n, F_GETFD) < 0) { errno = EBADF; return -1; }
    *fd = (int)n; return 1;
}
// A read descriptor of the .nup a spec's file part names (its path, or a duplicate of fd:<n>); -1 with errno
static int nup_open_file(const char *file) {
    int fd = -1, k = nup_fd_spec(file, &fd);
    if (k < 0) return -1;
    if (k) return fcntl(fd, F_DUPFD_CLOEXEC, 0);
    return open(file, O_RDONLY | O_CLOEXEC);
}

static uint32_t nup_u32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static uint64_t nup_u64(const uint8_t *p) { uint64_t v; memcpy(&v, p, 8); return v; }

// 1: LZ4B, 0: damaged, -1: some other codec 2. The extent is already bounded by the file.
// Validate the full index without keeping it resident. All offsets are relative to the extent.
static int nup_lz4b_index(int fd, nup_lz4b *f) {
    uint8_t h[24];
    if (f->stored < 4) return -1;
    if (!romfs_image_read(fd, h, f->stored < sizeof h ? (size_t)f->stored : sizeof h, (off_t)f->off)) return 0;
    if (memcmp(h, "LZ4B", 4)) return -1;
    if (f->stored < sizeof h || !f->size) return 0;
    uint32_t shift = nup_u32(h + 4);
    uint64_t count = nup_u32(h + 8), prev = nup_u64(h + 16);
    if (shift < 12 || shift > 16 || nup_u32(h + 12) || count != ((f->size - 1) >> shift) + 1) return 0;
    if (prev != 16 + 8 * (count + 1) || f->stored < prev + count || f->stored > prev + f->size) return 0;
    f->block = 1u << shift;
    uint64_t page[512];
    for (uint64_t i = 0; i < count; ) {
        size_t n = count - i < 512 ? (size_t)(count - i) : 512;
        if (!romfs_image_read(fd, page, n * 8, (off_t)(f->off + 24 + 8 * i))) return 0;
        for (size_t j = 0; j < n; j++, i++) {
            uint64_t end = page[j];
            if (end <= prev || end > f->stored || end - prev > f->block || end - prev > f->size - i * f->block) return 0;
            prev = end;
        }
    }
    return prev == f->stored;
}

// Thread-safe 2-way 64-slot x 64 KiB (4 MiB) lazily-allocated decompressed block cache + reusable scratch pool.
// Sequential sub-block reads (e.g. 16 x 4 KiB reads across a 64 KiB block) hit RAM cache with zero malloc/free,
// zero pread syscalls, and zero redundant LZ4 decodes; I/O and decompression run outside the per-set lock and
// commit via zero-copy pointer swap.
enum { NUP_LZ4B_MAX_BLK = 65536, NUP_LZ4B_SETS = 32, NUP_LZ4B_WAYS = 2, NUP_LZ4B_POOL_CAP = 16 };
typedef struct {
    uint64_t fid, blk;
    uint32_t valid_n;
    uint8_t *data;
} nup_lz4b_way;
typedef struct {
    pthread_mutex_t mu;
    uint8_t lru;
    nup_lz4b_way w[NUP_LZ4B_WAYS];
} nup_lz4b_set;
static nup_lz4b_set g_lz4b_cache[NUP_LZ4B_SETS];
static struct {
    pthread_mutex_t mu;
    uint8_t *buf[NUP_LZ4B_POOL_CAP];
    int n;
} g_lz4b_pool = { .mu = PTHREAD_MUTEX_INITIALIZER };
static pthread_once_t g_lz4b_once = PTHREAD_ONCE_INIT;
static uint64_t g_lz4b_next_id;

static void nup_lz4b_cache_init(void) {
    for (int i = 0; i < NUP_LZ4B_SETS; i++) pthread_mutex_init(&g_lz4b_cache[i].mu, NULL);
}
static uint8_t *nup_lz4b_buf_get(void) {
    uint8_t *p = NULL;
    pthread_mutex_lock(&g_lz4b_pool.mu);
    if (g_lz4b_pool.n > 0) p = g_lz4b_pool.buf[--g_lz4b_pool.n];
    pthread_mutex_unlock(&g_lz4b_pool.mu);
    return p ? p : (uint8_t *)malloc(NUP_LZ4B_MAX_BLK);
}
static void nup_lz4b_buf_put(uint8_t *p) {
    if (!p) return;
    pthread_mutex_lock(&g_lz4b_pool.mu);
    if (g_lz4b_pool.n < NUP_LZ4B_POOL_CAP) { g_lz4b_pool.buf[g_lz4b_pool.n++] = p; p = NULL; }
    pthread_mutex_unlock(&g_lz4b_pool.mu);
    free(p);
}

// Block-cached zero-malloc LZ4B reader. Rechecks on-disk offsets on miss; hits never syscall or decompress.
static int nup_lz4b_read(int fd, const nup_lz4b *f, uint64_t pos, void *buf, size_t len) {
    if (!f->block || f->block > NUP_LZ4B_MAX_BLK || pos > f->size || len > f->size - pos) return 0;
    if (!len) return 1;
    pthread_once(&g_lz4b_once, nup_lz4b_cache_init);
    uint64_t first = 16 + 8 * ((f->size - 1) / f->block + 2);
    uint8_t *dst = (uint8_t *)buf;
    uint8_t *src_buf = NULL, *dec_buf = NULL;
    uint64_t fid = f->id;
    uint64_t fid_hash = fid * 0x9E3779B97F4A7C15ull >> 32;
    while (len) {
        uint64_t i = pos / f->block, left = f->size - i * f->block;
        size_t size = left < f->block ? (size_t)left : f->block, at = (size_t)(pos % f->block);
        size_t take = len < size - at ? len : size - at;

        // 1. Check 2-way per-set block cache (consecutive blocks xor into distinct sets for zero conflict misses).
        nup_lz4b_set *set = fid ? &g_lz4b_cache[(fid_hash ^ i) & (NUP_LZ4B_SETS - 1)] : NULL;
        if (set) {
            int hit = 0;
            pthread_mutex_lock(&set->mu);
            for (int w = 0; w < NUP_LZ4B_WAYS; w++) {
                if (set->w[w].fid == fid && set->w[w].blk == i && set->w[w].valid_n == size && set->w[w].data) {
                    memcpy(dst, set->w[w].data + at, take);
                    set->lru = (uint8_t)(w ^ 1);
                    hit = 1;
                    break;
                }
            }
            pthread_mutex_unlock(&set->mu);
            if (hit) { dst += take; pos += take; len -= take; continue; }
        }

        // 2. Cache miss: read offsets and payload from disk unlocked using pooled 64 KiB scratch buffers.
        uint64_t pair[2];
        if (!romfs_image_read(fd, pair, 16, (off_t)(f->off + 16 + 8 * i))) break;
        if (pair[0] < first || pair[1] <= pair[0] || pair[1] > f->stored || pair[1] - pair[0] > size) break;
        size_t stored = (size_t)(pair[1] - pair[0]);
        off_t start = (off_t)(f->off + pair[0]);
        if (!set && stored == size) {
            // Standalone uncached raw block (e.g. sparse extent read): read only the requested slice.
            if (!romfs_image_read(fd, dst, take, start + (off_t)at)) break;
            dst += take; pos += take; len -= take;
            continue;
        }
        if (!dec_buf && !(dec_buf = nup_lz4b_buf_get())) break;
        if (stored == size) {
            if (!romfs_image_read(fd, dec_buf, size, start)) break;
        } else {
            if (!src_buf && !(src_buf = nup_lz4b_buf_get())) break;
            if (!romfs_image_read(fd, src_buf, stored, start) || lz4_block_decode(src_buf, stored, dec_buf, size, 1)) break;
        }
        memcpy(dst, dec_buf + at, take);

        // 3. Insert decoded block into cache via zero-copy pointer swap (recycle evicted buffer into dec_buf).
        if (set) {
            pthread_mutex_lock(&set->mu);
            int dup = -1, empty = -1;
            for (int w = 0; w < NUP_LZ4B_WAYS; w++) {
                if (set->w[w].fid == fid && set->w[w].blk == i) { dup = w; break; }
                if (!set->w[w].fid && empty < 0) empty = w;
            }
            if (dup >= 0) {
                set->lru = (uint8_t)(dup ^ 1);
            } else {
                int slot = empty >= 0 ? empty : (int)set->lru;
                uint8_t *old = set->w[slot].data;
                set->w[slot].data = dec_buf;
                set->w[slot].fid = fid;
                set->w[slot].blk = i;
                set->w[slot].valid_n = (uint32_t)size;
                set->lru = (uint8_t)(slot ^ 1);
                dec_buf = old;
            }
            pthread_mutex_unlock(&set->mu);
        }
        dst += take; pos += take; len -= take;
    }
    nup_lz4b_buf_put(src_buf);
    nup_lz4b_buf_put(dec_buf);
    return len == 0;
}

static int nup_lz4b_entry(const romfs_img *m, const img_ent *e, uint64_t pos, void *buf, size_t len) {
    const nup_aux *a = m->aux;
    return nup_lz4b_read(m->fd, &a->blocks[e->a], pos, buf, len);
}

// A paired NUP can label both records with the same application ID. Resolve the two programs before selecting a RomFS.
typedef struct {
    const uint8_t *dirs, *files, *kids, *pool;
    uint64_t nd, nf, nkids, pool_size, blob, fsize;
} nup_tables;

static uint32_t nup_child(const nup_tables *t, uint32_t dir, const char *name) {
    if (dir >= t->nd) return NUP_NONE;
    const uint8_t *d = t->dirs + 0x18ull * dir;
    uint64_t lo = nup_u32(d + 8), hi = lo + nup_u32(d + 12);
    if (hi > t->nkids) return NUP_NONE;
    size_t len = strlen(name);
    while (lo < hi) {
        uint64_t mid = (lo + hi) / 2;
        uint32_t id = nup_u32(t->kids + 4 * mid);
        if (id >= t->nd + t->nf) return NUP_NONE;
        const uint8_t *r = id < t->nd ? t->dirs + 0x18ull * id : t->files + 0x50ull * (id - t->nd);
        uint64_t off = nup_u32(r), n = nup_u32(r + 4);
        if (off + n > t->pool_size) return NUP_NONE;
        int cmp = memcmp(t->pool + off, name, n < len ? n : len);
        if (!cmp && n == len) return id;
        if (cmp < 0 || (!cmp && n < len)) lo = mid + 1;
        else hi = mid;
    }
    return NUP_NONE;
}

static uint64_t nup_program_id(const nup_tables *t, int fd, uint32_t exe) {
    uint32_t main = nup_child(t, exe, "main"), meta = nup_child(t, exe, "main.npdm");
    if (main < t->nd || main == NUP_NONE || meta < t->nd || meta == NUP_NONE) return 0;
    if (!nup_u64(t->files + 0x50 * (main - t->nd) + 8)) return 0;
    const uint8_t *r = t->files + 0x50 * (meta - t->nd);
    uint64_t size = nup_u64(r + 8), off = nup_u64(r + 0x10), stored = nup_u64(r + 0x18);
    uint8_t codec = r[0x40];
    if (size < 0x80 || size > (4u << 20) || !stored || stored > (4u << 20) || off < t->blob || off % 16 ||
            off > t->fsize || stored > t->fsize - off || codec > 2 || r[0x41] || (!codec && size != stored)) return 0;
    uint64_t pid = 0;
    uint8_t *data = malloc(size + (codec == 1 ? stored : 0)), hash[32];
    if (!data) return 0;
    if (codec == 2) {
        nup_lz4b f = {off, stored, size, 0, 0};
        if (nup_lz4b_index(fd, &f) != 1 || !nup_lz4b_read(fd, &f, 0, data, size)) goto done;
    } else if (!romfs_image_read(fd, data + (codec ? size : 0), stored, (off_t)off)) goto done;
    if (codec == 1) {
#ifdef DM_NUP_ZSTD
        if (ZSTD_decompress(data, size, data + size, stored) != size) goto done;
#else
        goto done;
#endif
    }
    plat_sha256(data, size, hash);
    if (!memcmp(hash, r + 0x20, 32) && !memcmp(data, "META", 4)) {
        uint64_t aci = nup_u32(data + 0x70), len = nup_u32(data + 0x74);
        if (aci >= 0x80 && len >= 0x18 && aci + len <= size && !memcmp(data + aci, "ACI0", 4))
            pid = nup_u64(data + aci + 0x10);
    }
done:
    free(data);
    return pid;
}

// Normalize only the private TOC copy, keeping every selector tied to its own physical package. An NSP's TOC has no ExeFS: its records carry the program IDs
static int nup_resolve_base(const nup_tables *t, int fd, int nsp, uint8_t *p) {
    if (nsp) return 1;
    uint32_t exe = nup_u32(p + 0xc);
    uint64_t label = nup_u64(p), pid = nup_program_id(t, fd, exe);
    if (!pid || (label && ((label ^ pid) & 0x00ffffffffffff00ull))) return 0;
    memcpy(p, &pid, 8);
    if (nup_u32(p + 0x10) == NUP_NONE) {
        uint32_t programs = nup_child(t, nup_u32(p + 8), "program");
        char index[4]; snprintf(index, sizeof index, "%u", (unsigned)(pid & 0xff));
        uint32_t root = nup_child(t, programs, index);
        uint32_t rom = nup_child(t, root, "romfs");
        if (rom < t->nd && nup_child(t, root, "exefs") == exe) memcpy(p + 0x10, &rom, 4);
    }
    return !(pid & 0xff) || nup_u32(p + 0x10) < t->nd;
}

// Opens spec as an image; NULL with errno set (EINVAL for a file that is not a valid NUP or a selector naming no package) and a reason in why.
static romfs_img *nup_image_open(const char *spec, char *why, size_t wn) {
    char file[1100], sel[128]; uint8_t sb[0x80]; uint8_t *toc = NULL; romfs_img *m = NULL; nup_aux *aux = NULL; uint32_t *queue = NULL; uint8_t *seen = NULL;
    int fd = -1, e = EINVAL; struct stat st;
#define NUP_BAD(...) do { snprintf(why, wn, __VA_ARGS__); goto bad; } while (0)
    if (!nup_split(spec, file, sizeof file, sel, sizeof sel)) NUP_BAD("not a .nup path");
    if ((fd = nup_open_file(file)) < 0) { e = errno; NUP_BAD("cannot open %s", file); }
    if (fstat(fd, &st) || !S_ISREG(st.st_mode) || !romfs_image_read(fd, sb, sizeof sb, 0)) { e = errno ? errno : EINVAL; NUP_BAD("cannot read the superblock (not a file?)"); }
    e = EINVAL;
    int nsp = !memcmp(sb, "PFS0", 4);   // a plaintext NSP: its TOC is made from it, its files are extents of it at any alignment (nsp_toc.h)
    if (!nsp && memcmp(sb, "NUP\x01", 4)) NUP_BAD("not a NUP file (magic)");
    uint16_t hsize; memcpy(&hsize, sb + 4, 2);
    uint64_t toc_off = nup_u64(sb + 8), toc_size = nup_u64(sb + 0x10), blob = nup_u64(sb + 0x38), fsize = nup_u64(sb + 0x40);
    uint32_t npk = nup_u32(sb + 0x48), sflags = nup_u32(sb + 0x4C);
    if (nsp) {
        if (!nsp_toc_build(fd, (uint64_t)st.st_size, &toc, &toc_size, &npk, why, wn)) { e = EINVAL; goto bad; }
        blob = 0; fsize = (uint64_t)st.st_size;
    } else {
    if (hsize < 0x80 || toc_off != hsize || blob % 16 || toc_size < 0x30 || toc_size > (1ull << 31) || blob < toc_off + toc_size || fsize != (uint64_t)st.st_size)
        NUP_BAD("superblock sizes do not match the file (copied in part?)");
    if (sflags) NUP_BAD("unknown superblock flags %#x", sflags);
    if (!npk) NUP_BAD("no packages");
    if (!(toc = malloc((size_t)toc_size))) { e = ENOMEM; NUP_BAD("out of memory for the TOC"); }
    if (!romfs_image_read(fd, toc, (size_t)toc_size, (off_t)toc_off)) { e = errno ? errno : EINVAL; NUP_BAD("cannot read the TOC"); }
    e = EINVAL;
    { uint8_t h[32]; plat_sha256(toc, (size_t)toc_size, h); if (memcmp(h, sb + 0x18, 32)) NUP_BAD("the TOC's SHA-256 does not match (a damaged file)"); }
    }
    if (memcmp(toc, "TOC\x01", 4) || nup_u32(toc + 4) != npk) NUP_BAD("bad TOC header");
    uint64_t nd = nup_u64(toc + 8), nf = nup_u64(toc + 0x10), pool_off = nup_u64(toc + 0x18), pool_size = nup_u64(toc + 0x20);
    uint64_t o_pk = 0x30, o_dir = o_pk + 0x40ull * npk;
    if (nd > toc_size / 0x18 || nf > toc_size / 0x50 || nd + nf > UINT32_MAX) NUP_BAD("bad TOC counts");
    uint64_t o_file = o_dir + 0x18 * nd, o_kids = o_file + 0x50 * nf;
    if (o_kids > toc_size || pool_off < o_kids || pool_off > toc_size || pool_size > toc_size - pool_off) NUP_BAD("TOC regions out of bounds");
    uint64_t nkids = (pool_off - o_kids) / 4;   // the children array runs up to the string pool (SPEC §3: the pool comes after it)
    const uint8_t *pool = toc + pool_off;

    // An application's programs are base packages: program n's ID has n in the low byte. Program 0 may be only in an update; program n alone, with none, is the base
    // (Nup.classifyBases and nup.py _classify_bases read a file the same way)
    uint32_t bases = 0; uint64_t app = 0, low = 0;
    for (uint32_t i = 0; i < npk; i++) { const uint8_t *p = toc + o_pk + 0x40ull * i; if (p[0x18] == 0) { bases++; low = nup_u64(p) & 0xff; } }
    nup_tables t = {toc + o_dir, toc + o_file, toc + o_kids, pool, nd, nf, nkids, pool_size, blob, fsize};
    int several = bases > 1;
    if (several || low) for (uint32_t i = 0; i < npk; i++) {
        const uint8_t *p = toc + o_pk + 0x40ull * i;
        uint64_t id = p[0x18] != 1 ? 0 : nsp ? nup_u64(p) & ~0x800ull : nup_u32(p + 0xc) < nd ? nup_program_id(&t, fd, nup_u32(p + 0xc)) : 0;
        if (id && !(id & 0xfff)) { app = id; several = 1; }
    }
    if (several) {
        for (uint32_t i = 0; i < npk; i++) {
            uint8_t *p = toc + o_pk + 0x40ull * i;
            if (p[0x18] != 0) continue;
            if (!nup_resolve_base(&t, fd, nsp, p)) NUP_BAD("invalid program or missing data in base package %u", i + 1);
            if (!(nup_u64(p) & 0xfff)) app = nup_u64(p);
        }
        for (uint32_t i = 0; i < npk; i++) {
            const uint8_t *p = toc + o_pk + 0x40ull * i; uint64_t id = nup_u64(p);
            if (p[0x18] != 0) continue;
            if (id != app && !nsp_program_of(id, app)) NUP_BAD("base packages of unrelated programs");
            for (uint32_t j = 0; j < i; j++) if (toc[o_pk + 0x40ull * j + 0x18] == 0 && nup_u64(toc + o_pk + 0x40ull * j) == id) NUP_BAD("two base packages of program %016llX", (unsigned long long)id);
        }
    }
    uint32_t program = !strncmp(sel, "program/", 8) && sel[8] >= '1' && sel[8] <= '9' && strspn(sel + 8, "0123456789") == strlen(sel + 8) ? (uint32_t)strtoul(sel + 8, NULL, 10) : 0;
    if (program && !several) NUP_BAD("no program %u", program);
    int64_t pick = -1; uint32_t best_ver = 0; int want_kind = -1; uint64_t want_tid = 0; uint32_t want_ver = 0; int aoc = -1;
    if (!sel[0]) want_kind = -2;   // the highest-version update, else the base
    else if (!strcmp(sel, "base") || program) want_kind = 0;
    else if (!strncmp(sel, "update/", 7) && sel[7] && strspn(sel + 7, "0123456789") == strlen(sel + 7)) { want_kind = 1; want_ver = (uint32_t)strtoul(sel + 7, NULL, 10); }
    else if (!strncmp(sel, "addon/", 6) && strlen(sel + 6) == 16 && strspn(sel + 6, "0123456789abcdefABCDEF") == 16) { want_kind = 2; want_tid = strtoull(sel + 6, NULL, 16); }
    else if (!strncmp(sel, "aoc/", 4) && sel[4] && strspn(sel + 4, "0123456789") == strlen(sel + 4)) { want_kind = 2; aoc = atoi(sel + 4); }
    else NUP_BAD("unknown selector \"%s\" (base, program/<n>, update/<version> or addon/<title ID>)", sel);
    for (uint32_t i = 0; i < npk; i++) {
        const uint8_t *p = toc + o_pk + 0x40ull * i; uint8_t kind = p[0x18];
        if (kind >= 5) NUP_BAD("package %u: unknown kind %u", i, kind);
        uint64_t tid = nup_u64(p); uint32_t ver = nup_u32(p + 0x14);
        if (several && kind == 0 && (tid & 0xff) != program) continue;
        if (several && kind == 1 && tid != app && tid != (app | 0x800)) NUP_BAD("update does not belong to the application");
        if (nup_u32(p + 0x10) == NUP_NONE || (pick >= 0 && want_kind != -2)) continue;
        if (want_kind == -2) { if (kind == 1 && (pick < 0 || toc[o_pk + 0x40 * pick + 0x18] != 1 || ver > best_ver)) { pick = i; best_ver = ver; }
                               else if (kind == 0 && pick < 0) pick = i; }
        else if (kind == want_kind && (want_kind == 0 || (want_kind == 1 && ver == want_ver) || (want_kind == 2 && (aoc >= 0 ? (int)(tid & 0xfff) == aoc : tid == want_tid)))) { pick = i; if (!several) break; }
    }
    if (pick < 0) NUP_BAD("no package %s with a RomFS", sel[0] ? sel : "(update or base)");
    uint32_t root = nup_u32(toc + o_pk + 0x40 * pick + 0x10);
    if (root >= nd) NUP_BAD("package romfs_dir out of range");

    // Breadth-first walk from the RomFS root: entry 0 is the root, each directory's children are one run of entries (romfs_image_open's shape)
    uint64_t n = 1, names = 0, nz = 0, nb = 0;
    if (!(queue = malloc(sizeof *queue * (size_t)(nd + 1))) || !(seen = calloc((size_t)nd, 1))) { e = ENOMEM; NUP_BAD("out of memory"); }
    // pass 1: count entries, name bytes and compressed files, and check the tree
    { uint64_t qh = 0, qt = 0; queue[qt++] = root; seen[root] = 1;
      while (qh < qt) {
          const uint8_t *d = toc + o_dir + 0x18ull * queue[qh++];
          uint64_t first = nup_u32(d + 8), cnt = nup_u32(d + 12);
          if (first > nkids || cnt > nkids - first) NUP_BAD("a directory's children are out of range");
          const uint8_t *prev = NULL; uint32_t plen = 0;
          for (uint64_t j = 0; j < cnt; j++) {
              uint32_t id = nup_u32(toc + o_kids + 4 * (first + j));
              if (id >= nd + nf) NUP_BAD("a child node id is out of range");
              const uint8_t *r = id < nd ? toc + o_dir + 0x18ull * id : toc + o_file + 0x50ull * (id - nd);
              uint32_t no = nup_u32(r), nl = nup_u32(r + 4);
              if ((uint64_t)no + nl > pool_size || !nl || nl > 0x300) NUP_BAD("a name is out of range");
              const uint8_t *nm = pool + no;
              if (memchr(nm, 0, nl) || memchr(nm, '/', nl) || (nl == 1 && nm[0] == '.') || (nl == 2 && !memcmp(nm, "..", 2))) NUP_BAD("a name is not a plain file name");
              if (prev) { int c = memcmp(prev, nm, plen < nl ? plen : nl); if (c > 0 || (!c && plen >= nl)) NUP_BAD("children are not sorted by name (or repeat a name)"); }
              prev = nm; plen = nl;
              if (id < nd) { if (seen[id]) NUP_BAD("a directory is reached twice"); seen[id] = 1; queue[qt++] = id; }
              else {
                  uint64_t size = nup_u64(r + 8), xo = nup_u64(r + 0x10), xs = nup_u64(r + 0x18); uint8_t codec = r[0x40];
                  if (codec > 2) NUP_BAD("unknown codec %u", codec);
                  if (r[0x41]) NUP_BAD("unknown codec flags, remake the .nup as raw or Zstandard and retry");
                  if (!size && codec) NUP_BAD("an empty file must be raw");
                  if (size && (xo < blob || (xo % 16 && !nsp) || xo > fsize || xs > fsize - xo)) NUP_BAD("a file's extent is out of bounds");
                  if (!codec && xs != size) NUP_BAD("a raw file's extent is not its size");
                  if (codec == 1) { if (!xs) NUP_BAD("an empty zstd extent"); nz++; }
                  if (codec == 2) nb++;
              }
              n++; names += nl;
          }
      }
    }
    if (n > UINT32_MAX) NUP_BAD("too many entries");
    // pass 2: the entries, in the same order
    size_t isz = (size_t)n * sizeof(img_ent) + (size_t)names;
    if (!(m = calloc(1, sizeof *m))) { e = ENOMEM; NUP_BAD("out of memory"); }
    m->fd = fd; fd = -1;
    if (!(m->e = malloc(isz ? isz : 1)) || !(aux = calloc(1, sizeof *aux))) { e = ENOMEM; NUP_BAD("out of memory"); }
    pthread_mutex_init(&aux->lock, NULL); pthread_cond_init(&aux->cv, NULL);
    if (nz && !(aux->z = calloc((size_t)nz, sizeof *aux->z))) { e = ENOMEM; NUP_BAD("out of memory"); }
    if (nb && !(aux->blocks = calloc((size_t)nb, sizeof *aux->blocks))) { e = ENOMEM; NUP_BAD("out of memory"); }
    m->n = n; m->names = (const char *)m->e + n * sizeof(img_ent); aux->nz = nz; aux->nb = nb;
    { const char *mb = getenv("DM_NUP_CACHE_MB"); aux->budget = (uint64_t)(mb && *mb ? atoll(mb) : 128) << 20; }
    { const char *mb = getenv("DM_NUP_DISK_MB"); aux->disk_min = (uint64_t)((mb && *mb ? strtod(mb, NULL) : 64) * 1048576.0); }   // (a fraction of a MiB: the unit test)
    { const char *b = strrchr(file, '/'); snprintf(aux->what, sizeof aux->what, "%s package %s", b ? b + 1 : file, sel[0] ? sel : "(newest)"); }
    m->aux = aux; m->aux_free = nup_aux_free;
    { char *np = (char *)m->names; uint64_t at = 0, k = 1, zi = 0, bi = 0, qh = 0, qt = 0;
      memset(&m->e[0], 0, sizeof m->e[0]); queue[qt++] = root;
      // entry k of a directory is dequeued in entry order: the queue holds NUP dir ids and, in step, the image entries they became (entry 0, then each directory child in turn)
      uint64_t *ent_of = malloc(sizeof *ent_of * (size_t)(nd + 1)); if (!ent_of) { e = ENOMEM; NUP_BAD("out of memory"); }
      ent_of[0] = 0;
      while (qh < qt) {
          uint64_t me = ent_of[qh]; const uint8_t *d = toc + o_dir + 0x18ull * queue[qh++];
          uint64_t first = nup_u32(d + 8), cnt = nup_u32(d + 12);
          m->e[me].a = k; m->e[me].b = cnt;
          for (uint64_t j = 0; j < cnt; j++, k++) {
              uint32_t id = nup_u32(toc + o_kids + 4 * (first + j));
              const uint8_t *r = id < nd ? toc + o_dir + 0x18ull * id : toc + o_file + 0x50ull * (id - nd);
              uint32_t no = nup_u32(r), nl = nup_u32(r + 4);
              img_ent *x = &m->e[k]; memset(x, 0, sizeof *x);
              x->name = (uint32_t)at; x->nlen = (uint16_t)nl; memcpy(np + at, pool + no, nl); at += nl;
              if (id < nd) { ent_of[qt] = k; queue[qt++] = id; }
              else {
                  x->type = 1; x->b = nup_u64(r + 8);
                  if (r[0x40] == 1) { nup_z *z = &aux->z[zi]; z->off = nup_u64(r + 0x10); z->stored = nup_u64(r + 0x18); z->size = x->b; x->a = zi++; x->flags = IMG_ENT_ZSTD; }
                  else if (r[0x40] == 2) {
                      nup_lz4b *f = &aux->blocks[bi];
                      *f = (nup_lz4b){nup_u64(r + 0x10), nup_u64(r + 0x18), x->b, 0, __atomic_add_fetch(&g_lz4b_next_id, 1, __ATOMIC_RELAXED)};
                      int ok = nup_lz4b_index(m->fd, f);
                      if (ok <= 0) {
                          free(ent_of);
                          if (ok < 0) NUP_BAD("unsupported codec 2, remake the .nup as raw or Zstandard and retry");
                          NUP_BAD("damaged LZ4B index, copy the .nup again or remake it and retry");
                      }
                      x->a = bi++; x->flags = IMG_ENT_LZ4B;
                  } else x->a = nup_u64(r + 0x10);
              }
          }
      }
      free(ent_of);
    }
    free(queue); free(seen); free(toc);
    return m;
bad:
    if (m) { m->aux = NULL; romfs_image_close(m); m = NULL; } else if (fd >= 0) close(fd);
    nup_aux_free(aux); free(queue); free(seen); free(toc);
    errno = e; return NULL;
#undef NUP_BAD
}

// Frees cached buffers no open holds, oldest first, until the cache fits its budget (or only held ones are left). Called with a->lock held
static void nup_z_trim(nup_aux *a) {
    while (a->held > a->budget) {
        nup_z *old = NULL;
        for (uint64_t i = 0; i < a->nz; i++) { nup_z *z = &a->z[i]; if (z->buf && !z->mapped && !z->refs && !z->loading && (!old || z->used < old->used)) old = z; }
        if (!old) return;
        free(old->buf); old->buf = NULL; a->held -= old->size;
    }
}
#ifdef DM_NUP_ZSTD
// A large file: its frame decompressed by streaming (8 MiB at a time) into an unlinked temporary file, mapped read-only. NULL when there is no
// temporary file (the caller falls back to memory) or the frame is bad (*bad set, the reason in why)
static uint8_t *nup_z_disk(int fd, const nup_z *z, int *bad, char *why, size_t wn) {
    const char *td = getenv("TMPDIR"); char path[512];
    snprintf(path, sizeof path, "%s/nup-XXXXXX", td && *td ? td : "/tmp");
    int t = mkstemp(path); if (t < 0) { LOG("[RED] fs NUP: no temporary file in %s (errno %d): a %llu MiB compressed file is decompressed into memory", td && *td ? td : "/tmp", errno, (unsigned long long)(z->size >> 20)); return NULL; }
    unlink(path);
    enum { CH = 8 << 20 };
    uint8_t *in = malloc(CH), *outb = malloc(CH); ZSTD_DStream *ds = ZSTD_createDStream(); uint64_t done = 0, rd = 0; int e = 0; size_t last = 0;
    if (!in || !outb || !ds) e = ENOMEM;
    while (!e && rd < z->stored) {
        size_t n = z->stored - rd < CH ? (size_t)(z->stored - rd) : CH;
        if (!romfs_image_read(fd, in, n, (off_t)(z->off + rd))) { e = errno ? errno : EIO; snprintf(why, wn, "cannot read the extent (errno %d)", e); *bad = 1; break; }
        rd += n;
        ZSTD_inBuffer ib = {in, n, 0};
        // Until this chunk is consumed, and at the extent's end until the decoder has given out all it holds (a full output buffer may leave decoded bytes inside it)
        for (int more = 1; !e && more;) {
            ZSTD_outBuffer ob = {outb, CH, 0};
            size_t r = ZSTD_decompressStream(ds, &ob, &ib); last = r;
            if (ZSTD_isError(r)) { LOG("[RED] fs NUP: streaming zstd refused a %llu MiB file (%s): decompressed into memory", (unsigned long long)(z->size >> 20), ZSTD_getErrorName(r)); e = EIO; break; }   // (e.g. a frame window beyond the streaming limit: the one-shot decoder has none)
            more = ib.pos < ib.size || (rd == z->stored && r != 0 && ob.pos == ob.size);
            if (done + ob.pos > z->size) { snprintf(why, wn, "zstd: the frame is longer than the file's %llu bytes", (unsigned long long)z->size); e = EIO; *bad = 1; break; }
            for (size_t w = 0; w < ob.pos;) { ssize_t k = pwrite(t, outb + w, ob.pos - w, (off_t)(done + w)); if (k <= 0) { e = errno ? errno : EIO; break; } w += (size_t)k; }
            done += ob.pos;
        }
    }
    if (!e && done != z->size) { snprintf(why, wn, "zstd: short frame (%llu of %llu bytes; %llu of %llu stored bytes read, the decoder %s)", (unsigned long long)done, (unsigned long long)z->size, (unsigned long long)rd, (unsigned long long)z->stored, last ? "still wanted input: the extent is cut short" : "ended its frame there"); e = EIO; *bad = 1; }
    free(in); free(outb); if (ds) ZSTD_freeDStream(ds);
    void *p = MAP_FAILED;
    if (!e) p = mmap(NULL, z->size ? (size_t)z->size : 1, PROT_READ, MAP_SHARED, t, 0);
    close(t);   // (the map keeps the file; unlinked, it goes with the map)
    if (p == MAP_FAILED) { if (!*bad && e != EIO) LOG("[RED] fs NUP: no temporary file for a %llu MiB compressed file in %s (errno %d): decompressed into memory", (unsigned long long)(z->size >> 20), td && *td ? td : "/tmp", e ? e : errno); return NULL; }
    return p;
}
#endif
// The decompressed bytes of compressed file zi, held for the caller (one reference: nup_z_put gives it back). NULL with errno set on failure, the
// reason in why. A file being decompressed by another thread is waited for, not decompressed twice
static const uint8_t *nup_z_get(romfs_img *m, uint64_t zi, char *why, size_t wn) {
    nup_aux *a = m->aux; nup_z *z = &a->z[zi];
    pthread_mutex_lock(&a->lock);
    while (z->loading) pthread_cond_wait(&a->cv, &a->lock);
    if (z->buf) { z->refs++; z->used = ++a->clock; pthread_mutex_unlock(&a->lock); return z->buf; }
    z->loading = 1; pthread_mutex_unlock(&a->lock);
    uint8_t *out = NULL, *src = NULL; int e = 0;
#ifndef DM_NUP_ZSTD
    snprintf(why, wn, "this host is built without a zstd decompressor (DM_NUP_ZSTD)"); e = ENOTSUP;
#else
    int bad = 0; uint8_t mapped = 0;
    if (a->disk_min && z->size >= a->disk_min) {
        uint64_t t0 = dm_now_ns_nup();
        if ((out = nup_z_disk(m->fd, z, &bad, why, wn))) { mapped = 1; LOGQ(fs, "fs NUP: a %.0f MiB compressed file of %s decompressed into a temporary file (%.1f s), mapped read-only", z->size / 1048576.0, a->what, (dm_now_ns_nup() - t0) / 1e9); }
        else if (bad) e = EIO;
    }
    if (mapped || e) {}
    else if (!(out = malloc(z->size ? (size_t)z->size : 1)) || !(src = malloc((size_t)z->stored))) { snprintf(why, wn, "out of memory for %llu bytes", (unsigned long long)z->size); e = ENOMEM; }
    else if (!romfs_image_read(m->fd, src, (size_t)z->stored, (off_t)z->off)) { e = errno ? errno : EIO; snprintf(why, wn, "cannot read the extent (errno %d)", e); }
    else {
        size_t r = ZSTD_decompress(out, (size_t)z->size, src, (size_t)z->stored);
        if (ZSTD_isError(r) || r != z->size) {
            // The decoder's error strings are stripped (dm/third_party/zstd), so name what the extent holds: a package copy that has zeros where a file was (a
            // cut or sparse copy) or other wrong bytes shows in the extent's start, and says the file must be copied again, not that the reader is wrong
            size_t nz4 = z->stored < 4096 ? (size_t)z->stored : 4096, nzero = 0; while (nzero < nz4 && !src[nzero]) nzero++;
            snprintf(why, wn, "zstd: %s (%zu of %llu bytes decoded); the stored extent (%llu bytes at 0x%llx of the .nup) begins %02x %02x %02x %02x%s",
                     ZSTD_isError(r) ? "the frame does not decode" : "short frame", ZSTD_isError(r) ? 0 : r, (unsigned long long)z->size, (unsigned long long)z->stored, (unsigned long long)z->off,
                     src[0], z->stored > 1 ? src[1] : 0, z->stored > 2 ? src[2] : 0, z->stored > 3 ? src[3] : 0,
                     nzero == nz4 ? " and is all zeros there: the package file is damaged or was copied incompletely; copy it again and check it against its hashes" : "");
            e = EIO;
        }
    }
#endif
    free(src);
    pthread_mutex_lock(&a->lock);
    z->loading = 0;
#ifdef DM_NUP_ZSTD
    if (e) { if (!mapped) free(out); out = NULL; }
    else {
        z->buf = out; z->mapped = mapped; z->refs++; z->used = ++a->clock; a->ndec++; if (!mapped) a->held += z->size; nup_z_trim(a);
        if (!(a->ndec & 255)) LOGQ(fs, "fs NUP: %llu decompressions of the %llu zstd files of %s so far (a file the cache gave up is decompressed again at its next open)", (unsigned long long)a->ndec, (unsigned long long)a->nz, a->what);
    }
#else
    if (e) { free(out); out = NULL; }
    else { z->buf = out; z->refs++; z->used = ++a->clock; a->held += z->size; nup_z_trim(a); }
#endif
    pthread_cond_broadcast(&a->cv); pthread_mutex_unlock(&a->lock);
    if (e) errno = e;
    return out;
}
static void nup_z_put(romfs_img *m, uint64_t zi) {
    nup_aux *a = m->aux; pthread_mutex_lock(&a->lock);
    if (a->z[zi].refs) a->z[zi].refs--;
    nup_z_trim(a); pthread_mutex_unlock(&a->lock);
}

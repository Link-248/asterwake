/* Native multi-threaded C11 accelerator for Asterwake's on-device Prepare pipeline:
 *   1. ARM64 shape scanners (exclusive_order, store_load, flag_store, ring, fill, odd_sp candidates)
 *   2. ARM64 direct bitmask instruction scanner (x18 classification, svc/tpidr/cnt/ctr/sp_align, spin back-edges, branch_entries)
 *   3. ARM64 spin_region CFG & liveness analyzer (eliminates ~99.8% of candidates in parallel without Capstone)
 *   4. Hardened LZ4 block (with optional dictionary) and LZ4 frame decoder (thread-safe & Python 3.14 sub-interpreter-safe)
 *   5. Multi-threaded SIMD-friendly magic-signature scanner for shader_split.py
 *
 * Zero external dependencies beyond libc + libpthread. Loaded via ctypes from dm/tools/nxfastprep.py
 * with transparent fallback to pure Python when absent.
 */

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>

static inline uint32_t rd32(const uint8_t *p) {
    uint32_t w;
    memcpy(&w, p, 4);
    return w;
}

static inline int32_t sext(uint32_t v, unsigned bits) {
    uint32_t sign = 1u << (bits - 1u);
    return (int32_t)((v ^ sign) - sign);
}

static inline uint32_t clamp_workers(unsigned w, size_t items, size_t min_per_worker) {
    if (w < 1) w = 1;
    if (w > 32) w = 32;
    if (items < min_per_worker * 2) return 1;
    size_t max_w = items / min_per_worker;
    if (max_w < 1) max_w = 1;
    return (uint32_t)(w < max_w ? w : max_w);
}

void nx_free(void *p) {
    free(p);
}

/* =========================================================================
 * Dynamic growable arrays (simple, fast, zero-bloat)
 * ========================================================================= */
typedef struct {
    uint32_t *data;
    size_t len, cap;
} VecU32;

static bool vec_u32_push(VecU32 *v, uint32_t x) {
    if (v->len == v->cap) {
        size_t nc = v->cap ? v->cap * 2 : 64;
        uint32_t *nd = (uint32_t *)realloc(v->data, nc * sizeof(uint32_t));
        if (!nd) return false;
        v->data = nd;
        v->cap = nc;
    }
    v->data[v->len++] = x;
    return true;
}

typedef struct {
    uint64_t *data;
    size_t len, cap;
} VecU64;

static bool vec_u64_push(VecU64 *v, uint64_t x) {
    if (v->len == v->cap) {
        size_t nc = v->cap ? v->cap * 2 : 64;
        uint64_t *nd = (uint64_t *)realloc(v->data, nc * sizeof(uint64_t));
        if (!nd) return false;
        v->data = nd;
        v->cap = nc;
    }
    v->data[v->len++] = x;
    return true;
}

static int cmp_u32(const void *a, const void *b) {
    uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    return (x > y) - (x < y);
}

static int cmp_u64(const void *a, const void *b) {
    uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return (x > y) - (x < y);
}

static size_t sort_dedup_u32(uint32_t *a, size_t n) {
    if (n <= 1) return n;
    qsort(a, n, sizeof(uint32_t), cmp_u32);
    size_t w = 1;
    for (size_t i = 1; i < n; i++) {
        if (a[i] != a[w - 1]) a[w++] = a[i];
    }
    return w;
}

typedef struct {
    uint32_t off;
    uint32_t val;
} PairU32;

typedef struct {
    PairU32 *data;
    size_t len, cap;
} VecPair;

static bool vec_pair_push(VecPair *v, uint32_t off, uint32_t val) {
    if (v->len == v->cap) {
        size_t nc = v->cap ? v->cap * 2 : 64;
        PairU32 *nd = (PairU32 *)realloc(v->data, nc * sizeof(PairU32));
        if (!nd) return false;
        v->data = nd;
        v->cap = nc;
    }
    v->data[v->len++] = (PairU32){off, val};
    return true;
}

static int cmp_pair_off(const void *a, const void *b) {
    const PairU32 *x = (const PairU32 *)a, *y = (const PairU32 *)b;
    if (x->off != y->off) return (x->off > y->off) - (x->off < y->off);
    return 0;
}

/* Deduplicate pairs by off, keeping the LAST value written (matches Python dict assignment out[p] = w). */
static size_t sort_dedup_pairs_last(PairU32 *a, size_t n) {
    if (n <= 1) return n;
    /* Preserve original order for equal offsets by packing (off, idx) */
    uint64_t *idx = (uint64_t *)malloc(n * sizeof(uint64_t));
    PairU32 *tmp = (PairU32 *)malloc(n * sizeof(PairU32));
    if (!idx || !tmp) {
        free(idx); free(tmp);
        qsort(a, n, sizeof(PairU32), cmp_pair_off);
        size_t w = 0;
        for (size_t i = 0; i < n; i++) {
            if (w && a[w - 1].off == a[i].off) a[w - 1].val = a[i].val;
            else a[w++] = a[i];
        }
        return w;
    }
    for (size_t i = 0; i < n; i++) idx[i] = ((uint64_t)a[i].off << 32) | (uint32_t)i;
    qsort(idx, n, sizeof(uint64_t), cmp_u64);
    size_t w = 0;
    for (size_t i = 0; i < n; i++) {
        PairU32 cur = a[(uint32_t)idx[i]];
        if (w && tmp[w - 1].off == cur.off) tmp[w - 1].val = cur.val;
        else tmp[w++] = cur;
    }
    memcpy(a, tmp, w * sizeof(PairU32));
    free(idx); free(tmp);
    return w;
}

/* =========================================================================
 * 1. Multi-threaded ARM64 shape scanners (patch_nso.py)
 * ========================================================================= */
typedef struct {
    const uint8_t *img;
    const uint32_t *ranges; /* pairs (s, e) */
    size_t n_ranges;
    size_t total_words;
    size_t word_start, word_end;
    int mode; /* 0=excl, 1=store_load, 2=flag_store, 3=ring, 4=fill, 5=odd_sp */
    VecU32 u32_out;
    VecPair pair_out;
    int err;
} ShapeJob;

static inline bool is_call_or_jump(uint32_t w) {
    return (w & 0xFC000000u) == 0x94000000u || (w & 0xFC000000u) == 0x14000000u || (w & 0xFE000000u) == 0xD6000000u;
}

static inline bool is_ring_ordered(uint32_t w) {
    return (w & 0xFFFFF0FFu) == 0xD50330BFu || (w & 0x3FFFFC00u) == 0x089FFC00u || (w & 0x3FFFFC00u) == 0x08DFFC00u;
}

static bool flag_is_constant(const uint8_t *img, uint32_t rt, uint32_t o, uint32_t s) {
    int64_t lo = (int64_t)o - 48;
    if (lo < (int64_t)s) lo = (int64_t)s;
    for (int64_t q = (int64_t)o - 4; q >= lo; q -= 4) {
        uint32_t v = rd32(img + (uint32_t)q);
        if ((v & 0x7F80001Fu) == (0x52800000u | rt) || (v & 0x7F8003FFu) == (0x320003E0u | rt)) return true;
        if (((v & 31u) == rt && (v & 0x3B000000u) != 0x39000000u && (v & 0x3B000000u) != 0x38000000u) ||
            (((v & 0x3B400000u) == 0x39400000u || (v & 0x3B400000u) == 0x38400000u) && (v & 31u) == rt))
            return false;
    }
    return false;
}

typedef struct { uint32_t base; int32_t off; uint32_t reg; } RingLoad;

static int ring_loads(uint32_t w, RingLoad out[2]) {
    uint32_t n = (w >> 5) & 31u;
    if ((w & 0xFFC00000u) == 0xB9400000u) {
        out[0] = (RingLoad){n, (int32_t)(((w >> 10) & 0xFFFu) * 4u), w & 31u};
        return 1;
    }
    if ((w & 0xFFC00000u) == 0x29400000u) {
        int32_t at = (int32_t)((((w >> 15) & 127u) ^ 64u) - 64u);
        out[0] = (RingLoad){n, at * 4, w & 31u};
        out[1] = (RingLoad){n, at * 4 + 4, (w >> 10) & 31u};
        return 2;
    }
    return 0;
}

static bool fill_leaves(const uint8_t *img, uint32_t o, uint32_t lo, uint32_t hi) {
    uint32_t w = rd32(img + o);
    if ((w & 0xFE000000u) == 0xD6000000u || (w & 0xFC000000u) == 0x94000000u || (w & 0xFF000000u) == 0xD4000000u) return true;
    int32_t d;
    if ((w & 0xFC000000u) == 0x14000000u) d = sext(w & 0x3FFFFFFu, 26);
    else if ((w & 0x7E000000u) == 0x34000000u || (w & 0xFF000010u) == 0x54000000u) d = sext((w >> 5) & 0x7FFFFu, 19);
    else if ((w & 0x7E000000u) == 0x36000000u) d = sext((w >> 5) & 0x3FFFu, 14);
    else return false;
    int64_t tgt = (int64_t)o + (int64_t)d * 4;
    return !(tgt > (int64_t)lo && tgt <= (int64_t)hi);
}

static void shape_scan_range(ShapeJob *j, uint32_t s, uint32_t e, uint32_t scan_s, uint32_t scan_e) {
    const uint8_t *img = j->img;
    if (e < 4u || scan_e <= scan_s) return;
    if (scan_s < s) scan_s = s;
    if (scan_e > e) scan_e = e;
    scan_s = (scan_s + 3u) & ~3u;
    for (uint32_t o = scan_s; o + 4 <= scan_e; o += 4) {
        uint32_t w = rd32(img + o);
        switch (j->mode) {
        case 0: /* exclusive_order_sites */
            if ((w & 0x3F000000u) == 0x08000000u) {
                if ((w & 0x3FFFFC00u) == 0x085F7C00u || (w & 0xBFFF8000u) == 0x887F0000u ||
                    (w & 0x3FE0FC00u) == 0x08007C00u || (w & 0xBFE08000u) == 0x88200000u) {
                    if (!vec_u32_push(&j->u32_out, o)) { j->err = 1; return; }
                }
            }
            break;
        case 1: /* store_load_sites */
            if ((w & 0x3FFFFC00u) == 0x089FFC00u) {
                uint32_t lim = o + 36;
                if (lim > e - 3) lim = e - 3;
                for (uint32_t p = o + 4; p < lim; p += 4) {
                    uint32_t wp = rd32(img + p);
                    if ((wp & 0x7C000000u) == 0x14000000u || (wp & 0xFE000000u) == 0xD6000000u) break;
                    if ((wp & 0xFFFFF3FFu) == 0xD50333BFu || (wp & 0x3FFFFC00u) == 0x08DFFC00u || (wp & 0x3FFFFC00u) == 0x085FFC00u) break;
                    if ((wp & 0x3FFFFC00u) == 0x39400000u) {
                        if (!vec_pair_push(&j->pair_out, p, (wp & 0xC00003FFu) | 0x08DFFC00u)) { j->err = 1; return; }
                        break;
                    }
                }
            }
            break;
        case 2: /* flag_store_sites */
            if ((w & 0x3FFFFC00u) == 0x08DFFC00u) {
                uint32_t lim = o + 20;
                if (lim > e - 3) lim = e - 3;
                bool has_excl = false, has_test = false;
                uint32_t test0 = 0;
                for (uint32_t p = o + 4; p < lim; p += 4) {
                    uint32_t v = rd32(img + p);
                    if ((v & 0x3FFF7C00u) == 0x085F7C00u) { has_excl = true; break; }
                    if (!has_test && ((v & 0x7C000000u) == 0x34000000u || (v & 0xFF000010u) == 0x54000000u)) {
                        has_test = true; test0 = v;
                    }
                }
                if (has_excl || !has_test) break;
                if ((w >> 30) == 0 && (test0 & 0xFEF80000u) == 0x36000000u) break;
                int64_t lo = (int64_t)o - 40;
                if (lo < (int64_t)s) lo = (int64_t)s;
                for (int64_t p = (int64_t)o - 4; p >= lo; p -= 4) {
                    uint32_t wp = rd32(img + (uint32_t)p);
                    if ((wp & 0x7C000000u) == 0x14000000u || (wp & 0xFE000000u) == 0xD6000000u) break;
                    if ((wp & 0xFFFFF3FFu) == 0xD50333BFu || (wp & 0x3FFFFC00u) == 0x08DFFC00u) break;
                    if ((wp & 0x3FFFFC00u) == 0x089FFC00u) break;
                    if (((wp & 0x3FC00000u) == 0x39000000u || (wp & 0x3FE00C00u) == 0x38000000u)) {
                        uint32_t rn = (wp >> 5) & 31u;
                        uint32_t rt = wp & 31u;
                        if (rn != 29u && rn != 31u && (rt == 31u || flag_is_constant(img, rt, (uint32_t)p, s))) {
                            if (!vec_u32_push(&j->u32_out, (uint32_t)p)) { j->err = 1; return; }
                            break;
                        }
                    }
                }
            }
            break;
        case 3: /* ring_sites */
            if ((w >> 24) == 0xF8u) {
                uint32_t b1 = (w >> 8) & 0xFFu;
                uint32_t b2 = (w >> 16) & 0xFFu;
                if (((b2 >= 0x20u && b2 <= 0x3Fu) || (b2 >= 0x60u && b2 <= 0x7Fu)) &&
                    ((b1 >= 0x58u && b1 <= 0x5Bu) || (b1 >= 0x78u && b1 <= 0x7Bu))) {
                    uint32_t idx_reg = (w >> 16) & 31u;
                    /* masked(idx_reg, o, s) */
                    int64_t mlo = (int64_t)o - 24;
                    if (mlo < (int64_t)s) mlo = (int64_t)s;
                    bool got_mask = false;
                    uint32_t mask_q = 0, mask_src = 0;
                    for (int64_t q = (int64_t)o - 4; q >= mlo; q -= 4) {
                        uint32_t wq = rd32(img + (uint32_t)q);
                        if (is_call_or_jump(wq)) break;
                        uint32_t hi16 = wq & 0xFFFF0000u;
                        uint32_t imms = (wq >> 10) & 63u;
                        if ((wq & 31u) == idx_reg &&
                            (hi16 == 0x12000000u || hi16 == 0x92400000u || hi16 == 0x53000000u || hi16 == 0xD3400000u) &&
                            imms >= 1u && imms <= 23u) {
                            got_mask = true; mask_q = (uint32_t)q; mask_src = (wq >> 5) & 31u;
                            break;
                        }
                    }
                    if (!got_mask) break;
                    if ((w & 0x400000u) == 0) {
                        /* push */
                        uint32_t plim = o + 28;
                        if (plim > e - 3) plim = e - 3;
                        for (uint32_t p = o + 4; p < plim; p += 4) {
                            uint32_t wp = rd32(img + p);
                            if (is_call_or_jump(wp) || is_ring_ordered(wp)) break;
                            if ((wp & 0xFFC00000u) != 0xB9000000u) continue;
                            uint32_t st_rt = wp & 31u, st_rn = (wp >> 5) & 31u;
                            int32_t st_off = (int32_t)(((wp >> 10) & 0xFFFu) * 4u);
                            int64_t blo = (int64_t)p - 64;
                            if (blo < (int64_t)s) blo = (int64_t)s;
                            bool has_add1 = false, has_ld = false;
                            int idx_b = 0;
                            for (int64_t q = (int64_t)p - 4; q >= blo; q -= 4, idx_b++) {
                                uint32_t v = rd32(img + (uint32_t)q);
                                if (idx_b < 8 && (v & 0xFFFFFC1Fu) == (0x11000400u | st_rt)) has_add1 = true;
                                RingLoad lds[2];
                                int nl = ring_loads(v, lds);
                                for (int li = 0; li < nl; li++) {
                                    if (lds[li].base == st_rn && lds[li].off == st_off) has_ld = true;
                                }
                            }
                            if (has_add1 && has_ld) {
                                if (!vec_u32_push(&j->u32_out, o)) { j->err = 1; return; }
                            }
                            break;
                        }
                    } else {
                        /* pop */
                        int64_t hlo = (int64_t)mask_q - 48;
                        if (hlo < (int64_t)s) hlo = (int64_t)s;
                        bool has_head = false;
                        RingLoad head = {0, 0, 0};
                        for (int64_t q = (int64_t)mask_q - 4; q >= hlo && !has_head; q -= 4) {
                            RingLoad lds[2];
                            int nl = ring_loads(rd32(img + (uint32_t)q), lds);
                            for (int li = 0; li < nl; li++) {
                                if (lds[li].reg == mask_src) { head = lds[li]; has_head = true; break; }
                            }
                        }
                        if (!has_head) break;
                        bool tested = false;
                        int64_t qlo = (int64_t)o - 80;
                        if (qlo < (int64_t)s) qlo = (int64_t)s;
                        for (int64_t q = (int64_t)o - 4; q >= qlo; q -= 4) {
                            uint32_t wq = rd32(img + (uint32_t)q);
                            bool branch = (wq & 0x7C000000u) == 0x34000000u || (wq & 0xFF000010u) == 0x54000000u;
                            if (is_call_or_jump(wq) || is_ring_ordered(wq)) break;
                            tested = tested || branch;
                            RingLoad lds[2];
                            int nl = ring_loads(wq, lds);
                            bool adj = false;
                            for (int li = 0; li < nl; li++) {
                                int32_t diff = lds[li].off - head.off;
                                if (lds[li].base == head.base && (diff == 4 || diff == -4)) adj = true;
                            }
                            if (adj) {
                                if (tested) {
                                    if (!vec_u32_push(&j->u32_out, (uint32_t)q)) { j->err = 1; return; }
                                }
                                break;
                            }
                            if ((wq & 31u) == head.base && !branch) break;
                        }
                    }
                }
            }
            break;
        case 4: /* fill_sites */
            if ((w & 0xFFFFFFE0u) == 0x12B00800u) {
                uint32_t r = w & 31u;
                uint32_t o_hi = o + 64;
                if (o_hi > e - 4) o_hi = e - 4;
                int64_t o_lo = (int64_t)o - 252;
                if (o_lo < (int64_t)s) o_lo = (int64_t)s;
                for (int64_t oi = (int64_t)o_hi; oi >= o_lo; oi -= 4) {
                    uint32_t co = (uint32_t)oi;
                    uint32_t wc = rd32(img + co);
                    if ((wc & 0xFF800000u) != 0x35000000u) continue;
                    uint32_t end = co + 4u * ((wc >> 5) & 0x7FFFFu);
                    uint32_t max_oc = co > o ? co : o;
                    uint32_t max_end = co + 512u;
                    if (max_end > e) max_end = e;
                    if (!(end > max_oc && end <= max_end)) continue;
                    /* ldrb w, [n, #imm] within 8 instructions before co */
                    int64_t llo = (int64_t)co - 32;
                    if (llo < (int64_t)s) llo = (int64_t)s;
                    bool has_ldrb = false;
                    uint32_t want_ldrb = 0x39400000u | (wc & 31u);
                    for (int64_t q = (int64_t)co - 4; q >= llo; q -= 4) {
                        if ((rd32(img + (uint32_t)q) & 0xFFC0001Fu) == want_ldrb) { has_ldrb = true; break; }
                    }
                    if (!has_ldrb) continue;
                    bool ok_span = true, has_fill = false;
                    for (uint32_t q = co + 4; q < end; q += 4) {
                        uint32_t wq = rd32(img + q);
                        if (fill_leaves(img, q, co, end) ||
                            ((wq & 0x0A000000u) == 0x08000000u && !(wq & 0x400000u) && ((wq >> 5) & 31u) == 31u)) {
                            ok_span = false; break;
                        }
                        if ((wq & 0xFFFFFFE0u) == (0x4E040C00u | (r << 5)) ||
                            (wq & 0xFF80001Fu) == (0xB9000000u | r) ||
                            (wq & 0xFFE0001Fu) == (0xB8000000u | r)) {
                            has_fill = true;
                        }
                    }
                    if (ok_span && has_fill) {
                        if (!vec_pair_push(&j->pair_out, co, 0x14000000u | ((end - co) >> 2))) { j->err = 1; return; }
                        break;
                    }
                }
            }
            break;
        case 5: /* odd_sp_frames candidate sub sp, sp, #imm with matching add within 64 insns */
            if ((w & 0xFFC003FFu) == 0xD10003FFu && ((w >> 10) & 15u) != 0) {
                uint32_t size = (w >> 10) & 0xFFFu;
                uint32_t add = 0x910003FFu | (size << 10);
                uint32_t qlim = o + 4u + 4u * 64u;
                if (qlim > e) qlim = e;
                for (uint32_t q = o + 4; q + 4 <= qlim; q += 4) {
                    if (rd32(img + q) == add) {
                        if (!vec_u32_push(&j->u32_out, o)) { j->err = 1; return; }
                        break;
                    }
                }
            }
            break;
        }
    }
}

static void *shape_worker(void *arg) {
    ShapeJob *j = (ShapeJob *)arg;
    size_t cur = 0;
    for (size_t r = 0; r < j->n_ranges; r++) {
        uint32_t s = j->ranges[2 * r], e = j->ranges[2 * r + 1];
        size_t nw = (e > s) ? (size_t)(e - s) / 4 : 0;
        size_t next = cur + nw;
        if (next > j->word_start && cur < j->word_end) {
            size_t lo_w = cur < j->word_start ? j->word_start - cur : 0;
            size_t hi_w = next > j->word_end ? j->word_end - cur : nw;
            shape_scan_range(j, s, e, s + (uint32_t)(lo_w * 4), s + (uint32_t)(hi_w * 4));
            if (j->err) return NULL;
        }
        cur = next;
    }
    return NULL;
}

static int run_shape_jobs(const uint8_t *img, const uint32_t *ranges, size_t n_ranges, unsigned workers, int mode,
                          uint32_t **out_u32, PairU32 **out_pairs, size_t *out_count) {
    size_t total = 0;
    for (size_t r = 0; r < n_ranges; r++) {
        if (ranges[2 * r + 1] > ranges[2 * r]) total += (ranges[2 * r + 1] - ranges[2 * r]) / 4;
    }
    if (total == 0) {
        if (out_u32) *out_u32 = NULL;
        if (out_pairs) *out_pairs = NULL;
        *out_count = 0;
        return 0;
    }
    uint32_t nw = clamp_workers(workers, total, 16384);
    ShapeJob *jobs = (ShapeJob *)calloc(nw, sizeof(ShapeJob));
    pthread_t *ths = (pthread_t *)calloc(nw, sizeof(pthread_t));
    if (!jobs || !ths) { free(jobs); free(ths); return -1; }
    uint32_t started = 0;
    for (uint32_t i = 0; i < nw; i++) {
        jobs[i].img = img; jobs[i].ranges = ranges; jobs[i].n_ranges = n_ranges;
        jobs[i].total_words = total;
        jobs[i].word_start = total * i / nw;
        jobs[i].word_end = total * (i + 1) / nw;
        jobs[i].mode = mode;
        if (i + 1 == nw) shape_worker(&jobs[i]);
        else if (pthread_create(&ths[started], NULL, shape_worker, &jobs[i]) == 0) started++;
        else shape_worker(&jobs[i]);
    }
    for (uint32_t i = 0; i < started; i++) pthread_join(ths[i], NULL);
    int err = 0;
    size_t sum = 0;
    for (uint32_t i = 0; i < nw; i++) {
        if (jobs[i].err) err = 1;
        sum += out_pairs ? jobs[i].pair_out.len : jobs[i].u32_out.len;
    }
    if (err) {
        for (uint32_t i = 0; i < nw; i++) { free(jobs[i].u32_out.data); free(jobs[i].pair_out.data); }
        free(jobs); free(ths);
        return -1;
    }
    if (out_pairs) {
        PairU32 *res = sum ? (PairU32 *)malloc(sum * sizeof(PairU32)) : NULL;
        size_t pos = 0;
        for (uint32_t i = 0; i < nw; i++) {
            if (jobs[i].pair_out.len) {
                memcpy(res + pos, jobs[i].pair_out.data, jobs[i].pair_out.len * sizeof(PairU32));
                pos += jobs[i].pair_out.len;
            }
            free(jobs[i].pair_out.data);
        }
        *out_count = sort_dedup_pairs_last(res, pos);
        *out_pairs = res;
    } else {
        uint32_t *res = sum ? (uint32_t *)malloc(sum * sizeof(uint32_t)) : NULL;
        size_t pos = 0;
        for (uint32_t i = 0; i < nw; i++) {
            if (jobs[i].u32_out.len) {
                memcpy(res + pos, jobs[i].u32_out.data, jobs[i].u32_out.len * sizeof(uint32_t));
                pos += jobs[i].u32_out.len;
            }
            free(jobs[i].u32_out.data);
        }
        *out_count = sort_dedup_u32(res, pos);
        *out_u32 = res;
    }
    free(jobs); free(ths);
    return 0;
}

int nx_exclusive_order_sites(const uint8_t *img, const uint32_t *ranges, size_t n_ranges, unsigned workers, uint32_t **out_offs, size_t *out_count) {
    return run_shape_jobs(img, ranges, n_ranges, workers, 0, out_offs, NULL, out_count);
}
int nx_store_load_sites(const uint8_t *img, const uint32_t *ranges, size_t n_ranges, unsigned workers, uint32_t **out_pairs, size_t *out_count) {
    return run_shape_jobs(img, ranges, n_ranges, workers, 1, NULL, (PairU32 **)out_pairs, out_count);
}
int nx_flag_store_sites(const uint8_t *img, const uint32_t *ranges, size_t n_ranges, unsigned workers, uint32_t **out_offs, size_t *out_count) {
    return run_shape_jobs(img, ranges, n_ranges, workers, 2, out_offs, NULL, out_count);
}
int nx_ring_sites(const uint8_t *img, const uint32_t *ranges, size_t n_ranges, unsigned workers, uint32_t **out_offs, size_t *out_count) {
    return run_shape_jobs(img, ranges, n_ranges, workers, 3, out_offs, NULL, out_count);
}
int nx_fill_sites(const uint8_t *img, const uint32_t *ranges, size_t n_ranges, unsigned workers, uint32_t **out_pairs, size_t *out_count) {
    return run_shape_jobs(img, ranges, n_ranges, workers, 4, NULL, (PairU32 **)out_pairs, out_count);
}
int nx_odd_sp_cands(const uint8_t *img, const uint32_t *ranges, size_t n_ranges, unsigned workers, uint32_t **out_offs, size_t *out_count) {
    return run_shape_jobs(img, ranges, n_ranges, workers, 5, out_offs, NULL, out_count);
}

/* =========================================================================
 * 2. ARM64 fast bitmask instruction scanner & x18 classifier + branch_entries
 * =========================================================================
 * Returns:
 *   0 = provably valid base A64 instruction, definitely NO x18/w18 operand
 *   1 = provably valid base A64 instruction, definitely HAS x18/w18 operand
 *   2 = unallocated / rare / complex encoding -> caller falls back to Capstone
 */
uint8_t nx_arm64_x18_classify(uint32_t w) {
    unsigned rd = w & 31u;
    unsigned rn = (w >> 5) & 31u;
    unsigned rt2 = (w >> 10) & 31u;
    unsigned rm = (w >> 16) & 31u;
    unsigned op0 = (w >> 25) & 15u;

    /* 101x: Branches, Exception Generating and System */
    if ((op0 & 0xEu) == 0xAu) {
        /* Unconditional branch imm: B / BL */
        if ((w & 0x7C000000u) == 0x14000000u) return 0;
        /* Conditional branch imm: B.cond (bit 4 == 0, bit 24 == 0) */
        if ((w & 0xFF000010u) == 0x54000000u) return 0;
        /* Compare and branch imm: CBZ / CBNZ */
        if ((w & 0x7E000000u) == 0x34000000u) return rd == 18u ? 1 : 0;
        /* Test and branch imm: TBZ / TBNZ */
        if ((w & 0x7E000000u) == 0x36000000u) return rd == 18u ? 1 : 0;
        /* Unconditional branch reg: BR / BLR / RET (standard forms) */
        if ((w & 0xFFFFFC1Fu) == 0xD61F0000u || (w & 0xFFFFFC1Fu) == 0xD63F0000u || (w & 0xFFFFFC1Fu) == 0xD65F0000u)
            return rn == 18u ? 1 : 0;
        /* NOP / YIELD / WFE / WFI / SEV / SEVL / HINT / DMB / DSB / ISB / CLREX */
        if ((w & 0xFFFFF01Fu) == 0xD503201Fu) return 0;
        if ((w & 0xFFFFF0FFu) == 0xD50330BFu || (w & 0xFFFFF0FFu) == 0xD503309Fu ||
            (w & 0xFFFFF0FFu) == 0xD50330DFu || (w & 0xFFFFF0FFu) == 0xD503305Fu) return 0;
        /* Exception generation: SVC / HVC / SMC / BRK / HLT */
        if ((w & 0xFFE0001Fu) == 0xD4000001u || (w & 0xFFE0001Fu) == 0xD4200000u || (w & 0xFFE0001Fu) == 0xD4400000u)
            return 0;
        /* MRS / MSR (general system register) - fallback to Capstone to validate sysreg encoding */
        return 2;
    }

    /* UDF #imm16 (0x00000000..0x0000FFFF): permanent unallocated, never touches x18 */
    if ((w & 0xFFFF0000u) == 0u) return 0;

    /* 100x: Data Processing -- Immediate */
    if ((op0 & 0xEu) == 0x8u) {
        /* PC-rel: ADR / ADRP */
        if ((w & 0x1F000000u) == 0x10000000u) return rd == 18u ? 1 : 0;
        /* Add/Sub imm: shift 00 or 01 (bits 23:22 == 0x or 01, i.e., bit 23 == 0) */
        if ((w & 0x1F800000u) == 0x11000000u) return (rd == 18u || rn == 18u) ? 1 : 0;
        /* Move wide imm: MOVN (00), MOVZ (10), MOVK (11); opc != 01; hw[1] == 0 when sf == 0 */
        if ((w & 0x1F800000u) == 0x12800000u) {
            unsigned opc = (w >> 29) & 3u;
            unsigned sf = (w >> 31) & 1u;
            unsigned hw = (w >> 21) & 3u;
            if (opc == 1u || (sf == 0u && hw >= 2u)) return 2;
            return rd == 18u ? 1 : 0;
        }
        /* Logical imm: AND/ORR/EOR/ANDS - validate N/imms bitmask non-trivial -> only fast-classify when valid! */
        if ((w & 0x1F800000u) == 0x12000000u) {
            unsigned sf = (w >> 31) & 1u;
            unsigned N = (w >> 22) & 1u;
            unsigned imms = (w >> 10) & 63u;
            if (sf == 0u && N == 1u) return 2;
            /* Check DecodeBitMasks validity: len = highest_set_bit(N:not(imms)) >= 1, and (imms & ones) != ones */
            unsigned v = (N << 6) | ((~imms) & 63u);
            if (v < 2u) return 2;
            unsigned len = 0;
            for (unsigned b = 6; b >= 1; b--) { if (v & (1u << b)) { len = b; break; } }
            unsigned levels = (1u << len) - 1u;
            if ((imms & levels) == levels) return 2;
            return (rd == 18u || rn == 18u) ? 1 : 0;
        }
        /* Bitfield: SBFM(00), BFM(01), UBFM(10); opc != 11; N == sf; if sf==0 immr,imms < 32 */
        if ((w & 0x1F800000u) == 0x13000000u) {
            unsigned opc = (w >> 29) & 3u;
            unsigned sf = (w >> 31) & 1u;
            unsigned N = (w >> 22) & 1u;
            if (opc == 3u || N != sf) return 2;
            if (sf == 0u && (((w >> 16) & 32u) || ((w >> 10) & 32u))) return 2;
            return (rd == 18u || rn == 18u) ? 1 : 0;
        }
        /* Extract: EXTR (opc=00, o0=0, N==sf, if sf==0 imms < 32) */
        if ((w & 0x7FA00000u) == 0x13800000u) {
            unsigned sf = (w >> 31) & 1u;
            unsigned N = (w >> 22) & 1u;
            if (N != sf || (sf == 0u && ((w >> 10) & 32u))) return 2;
            return (rd == 18u || rn == 18u || rm == 18u) ? 1 : 0;
        }
        return 2;
    }

    /* x101: Data Processing -- Register */
    if ((op0 & 0x7u) == 0x5u) {
        /* Logical shifted register: (w & 0x1F000000) == 0x0A000000; if sf==0 imm6 < 32 */
        if ((w & 0x1F000000u) == 0x0A000000u) {
            unsigned sf = (w >> 31) & 1u;
            if (sf == 0u && ((w >> 10) & 32u)) return 2;
            return (rd == 18u || rn == 18u || rm == 18u) ? 1 : 0;
        }
        /* Add/Sub shifted register: (w & 0x1F200000) == 0x0B000000; shift != 11; if sf==0 imm6 < 32 */
        if ((w & 0x1F200000u) == 0x0B000000u) {
            unsigned shift = (w >> 22) & 3u;
            unsigned sf = (w >> 31) & 1u;
            if (shift == 3u || (sf == 0u && ((w >> 10) & 32u))) return 2;
            return (rd == 18u || rn == 18u || rm == 18u) ? 1 : 0;
        }
        /* Add/Sub extended register: (w & 0x1FE00000) == 0x0B200000; imm3 <= 4 */
        if ((w & 0x1FE00000u) == 0x0B200000u) {
            if (((w >> 10) & 7u) > 4u) return 2;
            return (rd == 18u || rn == 18u || rm == 18u) ? 1 : 0;
        }
        /* Add/Sub with carry: ADC/ADCS/SBC/SBCS */
        if ((w & 0x1FE0FC00u) == 0x1A000000u) {
            return (rd == 18u || rn == 18u || rm == 18u) ? 1 : 0;
        }
        /* Conditional compare (reg/imm): CCMP/CCMN (bit 4 == 0, bit 10 == 0, bit 29 == 1) */
        if ((w & 0x3FE00410u) == 0x3A400000u) {
            unsigned is_imm = (w >> 11) & 1u;
            if (is_imm) return rn == 18u ? 1 : 0;
            return (rn == 18u || rm == 18u) ? 1 : 0;
        }
        /* Conditional select: CSEL/CSINC/CSINV/CSNEG (op2 bits 11:10 in {00, 01}) */
        if ((w & 0x1FE00800u) == 0x1A800000u && ((w >> 29) & 1u) == 0u) {
            return (rd == 18u || rn == 18u || rm == 18u) ? 1 : 0;
        }
        /* Data-processing 3-source: MADD/MSUB/SMADDL/SMSUBL/UMADDL/UMSUBL/SMULH/UMULH */
        if ((w & 0x1F000000u) == 0x1B000000u) {
            unsigned op54 = (w >> 29) & 3u;
            unsigned op31 = (w >> 21) & 7u;
            unsigned o0 = (w >> 15) & 1u;
            unsigned sf = (w >> 31) & 1u;
            if (op54 != 0u) return 2;
            bool ok = (op31 == 0u) ||
                      (sf == 1u && (op31 == 1u || op31 == 5u)) ||
                      (sf == 1u && o0 == 0u && (op31 == 2u || op31 == 6u));
            if (!ok) return 2;
            unsigned ra = (w >> 10) & 31u;
            if (op31 == 2u || op31 == 6u) return (rd == 18u || rn == 18u || rm == 18u) ? 1 : 0;
            return (rd == 18u || rn == 18u || rm == 18u || ra == 18u) ? 1 : 0;
        }
        /* Data-processing 2-source: UDIV(2), SDIV(3), LSLV(8), LSRV(9), ASRV(10), RORV(11) */
        if ((w & 0x7FE00000u) == 0x1AC00000u) {
            unsigned opcode = (w >> 10) & 63u;
            if (opcode == 2u || opcode == 3u || (opcode >= 8u && opcode <= 11u))
                return (rd == 18u || rn == 18u || rm == 18u) ? 1 : 0;
            return 2;
        }
        /* Data-processing 1-source: RBIT(0), REV16(1), REV32(2), REV(3), CLZ(4), CLS(5) */
        if ((w & 0x7FFFF000u) == 0x5AC00000u) {
            unsigned opcode = (w >> 10) & 63u;
            unsigned sf = (w >> 31) & 1u;
            if (opcode <= 5u && !(sf == 0u && opcode == 3u))
                return (rd == 18u || rn == 18u) ? 1 : 0;
            return 2;
        }
        return 2;
    }

    /* x1x0: Loads and Stores */
    if ((op0 & 0x5u) == 0x4u) {
        /* Load/store unsigned immediate (integer): (w & 0x3F000000) == 0x39000000 */
        if ((w & 0x3F000000u) == 0x39000000u) {
            unsigned size = (w >> 30) & 3u;
            unsigned opc = (w >> 22) & 3u;
            if (size == 3u && opc == 3u) return 2; /* unallocated */
            if (size == 3u && opc == 2u) return rn == 18u ? 1 : 0; /* PRFM */
            if (size == 2u && opc == 3u) return 2; /* unallocated */
            return (rd == 18u || rn == 18u) ? 1 : 0;
        }
        /* Load/store unsigned immediate (FP/SIMD): (w & 0x3F000000) == 0x3D000000 -> only Rn is GPR! */
        if ((w & 0x3F000000u) == 0x3D000000u) {
            unsigned size = (w >> 30) & 3u;
            unsigned opc = (w >> 22) & 3u;
            if (size != 0u && opc >= 2u) return 2;
            return rn == 18u ? 1 : 0;
        }
        /* Load/store unscaled/pre/post imm (integer): (w & 0x3F200000) == 0x38000000 */
        if ((w & 0x3F200000u) == 0x38000000u) {
            unsigned size = (w >> 30) & 3u;
            unsigned opc = (w >> 22) & 3u;
            unsigned idx_mode = (w >> 10) & 3u;
            if (idx_mode == 2u) return 2; /* LDTR/STTR etc., rare */
            if (size == 3u && opc == 3u) return 2;
            if (size == 2u && opc == 3u) return 2;
            if (size == 3u && opc == 2u) {
                if (idx_mode != 0u) return 2; /* PRFUM only */
                return rn == 18u ? 1 : 0;
            }
            if (idx_mode != 0u && rn != 31u && rn == rd) return 2; /* constrained unpredictable writeback */
            return (rd == 18u || rn == 18u) ? 1 : 0;
        }
        /* Load/store unscaled/pre/post imm (FP/SIMD): (w & 0x3F200000) == 0x3C000000 -> only Rn is GPR! */
        if ((w & 0x3F200000u) == 0x3C000000u) {
            unsigned size = (w >> 30) & 3u;
            unsigned opc = (w >> 22) & 3u;
            unsigned idx_mode = (w >> 10) & 3u;
            if (idx_mode == 2u || (size != 0u && opc >= 2u)) return 2;
            return rn == 18u ? 1 : 0;
        }
        /* Load/store register offset (integer): (w & 0x3F200C00) == 0x38200800 */
        if ((w & 0x3F200C00u) == 0x38200800u) {
            unsigned size = (w >> 30) & 3u;
            unsigned opc = (w >> 22) & 3u;
            unsigned opt = (w >> 13) & 7u;
            if (opt != 2u && opt != 3u && opt != 6u && opt != 7u) return 2;
            if ((size == 3u && opc == 3u) || (size == 2u && opc == 3u)) return 2;
            if (size == 3u && opc == 2u) return (rn == 18u || rm == 18u) ? 1 : 0; /* PRFM reg */
            return (rd == 18u || rn == 18u || rm == 18u) ? 1 : 0;
        }
        /* Load/store register offset (FP/SIMD): (w & 0x3F200C00) == 0x3C200800 */
        if ((w & 0x3F200C00u) == 0x3C200800u) {
            unsigned size = (w >> 30) & 3u;
            unsigned opc = (w >> 22) & 3u;
            unsigned opt = (w >> 13) & 7u;
            if ((opt != 2u && opt != 3u && opt != 6u && opt != 7u) || (size != 0u && opc >= 2u)) return 2;
            return (rn == 18u || rm == 18u) ? 1 : 0;
        }
        /* Load/store pair (integer): STP/LDP/STNP/LDNP/LDPSW */
        if ((w & 0x3E000000u) == 0x28000000u) {
            unsigned opc = (w >> 30) & 3u;
            unsigned L = (w >> 22) & 1u;
            unsigned type = (w >> 23) & 7u; /* 0=np, 1=post, 2=off, 3=pre */
            if (opc == 3u || type > 3u) return 2;
            if (opc == 1u && (L == 0u || type == 0u)) return 2; /* STGP / unallocated */
            if (L != 0u && rd == rt2) return 2; /* constrained unpredictable LDP Rt==Rt2 */
            if ((type == 1u || type == 3u) && rn != 31u && (rn == rd || rn == rt2)) return 2;
            return (rd == 18u || rn == 18u || rt2 == 18u) ? 1 : 0;
        }
        /* Load/store pair (FP/SIMD): only Rn is GPR! */
        if ((w & 0x3E000000u) == 0x2C000000u) {
            unsigned opc = (w >> 30) & 3u;
            unsigned L = (w >> 22) & 1u;
            unsigned type = (w >> 23) & 7u;
            if (opc == 3u || type > 3u) return 2;
            if (L != 0u && rd == rt2) return 2;
            return rn == 18u ? 1 : 0;
        }
        /* Load register literal (integer): LDR Wt/Xt, LDRSW Xt, PRFM */
        if ((w & 0x3F000000u) == 0x18000000u) {
            unsigned opc = (w >> 30) & 3u;
            if (opc == 3u) return 0; /* PRFM literal */
            return rd == 18u ? 1 : 0;
        }
        /* Load register literal (FP/SIMD): LDR St/Dt/Qt -> no GPR! */
        if ((w & 0x3F000000u) == 0x1C000000u) {
            if (((w >> 30) & 3u) == 3u) return 2;
            return 0;
        }
        return 2;
    }

    /* x111: Data Processing -- Scalar/Vector FP & SIMD:
     * Most pure FP/SIMD ALU ops touch ONLY v0..v31 (NEVER GPR x18!), EXCEPT int<->fp conversions / fmov GPR / dup GPR / ins GPR / umov / smov.
     * Be 100% safe: only fast-classify well-known pure FP/SIMD families with zero GPRs! */
    if ((op0 & 0x7u) == 0x7u) {
        /* Scalar FP 2-source: FMUL/FDIV/FADD/FSUB/FMAX/FMIN/FMAXNM/FMINNM (bits 31:29=000, 28..24=11110, 23..22=00/01, 21=1, 11..10=10) */
        if ((w & 0xFF200C00u) == 0x1E200800u && ((w >> 22) & 3u) <= 1u) {
            unsigned op = (w >> 12) & 15u;
            if (op <= 8u) return 0;
        }
        /* Scalar FP 3-source: FMADD/FMSUB/FNMADD/FNMSUB */
        if ((w & 0xFF000000u) == 0x1F000000u && ((w >> 22) & 3u) <= 1u) return 0;
        /* Scalar FP compare: FCMP/FCMPE (zero or reg) */
        if ((w & 0xFF20FC07u) == 0x1E202000u && ((w >> 22) & 3u) <= 1u) return 0;
        /* Scalar FP conditional select: FCSEL */
        if ((w & 0xFF200C00u) == 0x1E200C00u && ((w >> 22) & 3u) <= 1u) return 0;
        /* Scalar FP 1-source: FMOV/FABS/FNEG/FSQRT/FRINT* */
        if ((w & 0xFF207C00u) == 0x1E204000u && ((w >> 22) & 3u) <= 1u) {
            unsigned opc = (w >> 15) & 63u;
            if (opc <= 3u || (opc >= 8u && opc <= 12u) || opc == 14u || opc == 15u) return 0;
        }
        return 2;
    }

    return 2;
}

/* Full scan output item */
typedef struct {
    uint32_t off;
    uint16_t kind; /* 1=x18, 2=svc, 3=tpidr_r, 4=tpidr_w, 5=tpidrro_r, 6=cntpct, 7=cntvct, 8=ctr, 9=sp_align */
    uint16_t arg;
} ScanSite;

typedef struct {
    uint32_t target;
    uint32_t branch_off;
} SpinEdge;

typedef struct {
    ScanSite *data;
    size_t len, cap;
} VecSite;

static bool vec_site_push(VecSite *v, uint32_t off, uint16_t kind, uint16_t arg) {
    if (v->len == v->cap) {
        size_t nc = v->cap ? v->cap * 2 : 128;
        ScanSite *nd = (ScanSite *)realloc(v->data, nc * sizeof(ScanSite));
        if (!nd) return false;
        v->data = nd;
        v->cap = nc;
    }
    v->data[v->len++] = (ScanSite){off, kind, arg};
    return true;
}

typedef struct {
    SpinEdge *data;
    size_t len, cap;
} VecEdge;

static bool vec_edge_push(VecEdge *v, uint32_t target, uint32_t branch_off) {
    if (v->len == v->cap) {
        size_t nc = v->cap ? v->cap * 2 : 128;
        SpinEdge *nd = (SpinEdge *)realloc(v->data, nc * sizeof(SpinEdge));
        if (!nd) return false;
        v->data = nd;
        v->cap = nc;
    }
    v->data[v->len++] = (SpinEdge){target, branch_off};
    return true;
}

typedef struct {
    const uint8_t *img;
    const uint32_t *ranges;
    size_t n_ranges;
    size_t word_start, word_end;
    int do_x18; /* 1 = classify x18 and collect ambig; 0 = skip x18 (librewrite_scan already did it) */
    VecSite sites;
    VecEdge edges;
    VecU32 ambig;
    int err;
} ArmScanJob;

static void arm_scan_slice(ArmScanJob *j, uint32_t scan_s, uint32_t scan_e) {
    const uint8_t *img = j->img;
    for (uint32_t o = scan_s; o + 4 <= scan_e; o += 4) {
        uint32_t w = rd32(img + o);
        uint32_t t = w >> 24;
        /* Backward spin branch candidates (-512 <= d <= 0) */
        if (t == 0x16u || t == 0x17u || t == 0x54u || (t & 0x7Eu) == 0x34u || (t & 0x7Eu) == 0x36u) {
            int32_t d = 4;
            if (t == 0x16u || t == 0x17u) d = ((int32_t)(w & 0x3FFFFFFu) - (1 << 26)) * 4;
            else if ((t & 0x7Eu) == 0x36u) d = (w & 0x40000u) ? ((int32_t)((w >> 5) & 0x3FFFu) - (1 << 14)) * 4 : 4;
            else if (t == 0x54u) d = ((w & 0x800000u) && !(w & 0x10u)) ? ((int32_t)((w >> 5) & 0x7FFFFu) - (1 << 19)) * 4 : 4;
            else d = (w & 0x800000u) ? ((int32_t)((w >> 5) & 0x7FFFFu) - (1 << 19)) * 4 : 4;
            if (d >= -512 && d <= 0) {
                if (!vec_edge_push(&j->edges, (uint32_t)((int64_t)o + d), o)) { j->err = 1; return; }
            }
        }
        /* Non-x18 fixed sites (exact match to patch_nso.py) */
        if ((w & 0xFFE0001Fu) == 0xD4000001u) { if (!vec_site_push(&j->sites, o, 2, (uint16_t)((w >> 5) & 0xFFFFu))) { j->err = 1; return; } continue; }
        if ((w & 0xFFFFFFE0u) == 0xD53BD040u) { if (!vec_site_push(&j->sites, o, 3, 0)) { j->err = 1; return; } continue; }
        if ((w & 0xFFFFFFE0u) == 0xD51BD040u) { if (!vec_site_push(&j->sites, o, 4, 0)) { j->err = 1; return; } continue; }
        if ((w & 0xFFFFFFE0u) == 0xD53BD060u) { if (!vec_site_push(&j->sites, o, 5, 0)) { j->err = 1; return; } continue; }
        if ((w & 0xFFFFFFE0u) == 0xD53BE020u) { if (!vec_site_push(&j->sites, o, 6, (uint16_t)(w & 31u))) { j->err = 1; return; } continue; }
        if ((w & 0xFFFFFFE0u) == 0xD53BE040u) { if (!vec_site_push(&j->sites, o, 7, (uint16_t)(w & 31u))) { j->err = 1; return; } continue; }
        if ((w & 0xFFFFFFE0u) == 0xD53B0020u) { if (!vec_site_push(&j->sites, o, 8, (uint16_t)(w & 31u))) { j->err = 1; return; } continue; }
        if ((w & 0xFFE0FFFFu) == 0xCB2063FFu && ((w >> 16) & 31u) != 18u) {
            if (!vec_site_push(&j->sites, o, 9, (uint16_t)((w >> 16) & 31u))) { j->err = 1; return; }
            continue;
        }
        if (j->do_x18) {
            uint8_t cls = nx_arm64_x18_classify(w);
            if (cls == 1) { if (!vec_site_push(&j->sites, o, 1, 0)) { j->err = 1; return; } }
            else if (cls == 2) { if (!vec_u32_push(&j->ambig, o)) { j->err = 1; return; } }
        }
    }
}

static void *arm_scan_worker(void *arg) {
    ArmScanJob *j = (ArmScanJob *)arg;
    size_t cur = 0;
    for (size_t r = 0; r < j->n_ranges; r++) {
        uint32_t s = j->ranges[2 * r], e = j->ranges[2 * r + 1];
        size_t nw = (e > s) ? (size_t)(e - s) / 4 : 0;
        size_t next = cur + nw;
        if (next > j->word_start && cur < j->word_end) {
            size_t lo_w = cur < j->word_start ? j->word_start - cur : 0;
            size_t hi_w = next > j->word_end ? j->word_end - cur : nw;
            arm_scan_slice(j, s + (uint32_t)(lo_w * 4), s + (uint32_t)(hi_w * 4));
            if (j->err) return NULL;
        }
        cur = next;
    }
    return NULL;
}

/* Fast parallel filter for nso_code.data_blocks: returns ONLY offsets in [start, end)
 * that nx_arm64_x18_classify could not prove valid (status == 2). Every other word is
 * 100% guaranteed valid AArch64 in Capstone 5, avoiding 97%+ of Capstone disasm_lite calls! */
typedef struct {
    const uint8_t *img;
    uint32_t lo, hi;
    VecU32 ambig;
    int err;
} UndecJob;

static void *undec_worker(void *arg) {
    UndecJob *j = (UndecJob *)arg;
    const uint8_t *img = j->img;
    for (uint32_t o = j->lo; o + 4u <= j->hi; o += 4u) {
        uint32_t w = rd32(img + o);
        if (nx_arm64_x18_classify(w) == 2) {
            if (!vec_u32_push(&j->ambig, o)) { j->err = 1; return NULL; }
        }
    }
    return NULL;
}

int nx_arm64_undec_cands(const uint8_t *img, uint32_t start, uint32_t end, unsigned workers,
                         uint32_t **out_offs, size_t *out_count) {
    *out_offs = NULL; *out_count = 0;
    if (end <= start + 3u) return 0;
    size_t total = (size_t)(end - start) / 4u;
    uint32_t nw = clamp_workers(workers, total, 16384);
    UndecJob *jobs = (UndecJob *)calloc(nw, sizeof(UndecJob));
    pthread_t *ths = (pthread_t *)calloc(nw, sizeof(pthread_t));
    if (!jobs || !ths) { free(jobs); free(ths); return -1; }
    uint32_t started = 0;
    for (uint32_t i = 0; i < nw; i++) {
        jobs[i].img = img;
        jobs[i].lo = start + (uint32_t)((total * i / nw) * 4u);
        jobs[i].hi = start + (uint32_t)((total * (i + 1) / nw) * 4u);
        if (i + 1 == nw) undec_worker(&jobs[i]);
        else if (pthread_create(&ths[started], NULL, undec_worker, &jobs[i]) == 0) started++;
        else undec_worker(&jobs[i]);
    }
    for (uint32_t i = 0; i < started; i++) pthread_join(ths[i], NULL);
    int err = 0; size_t sum = 0;
    for (uint32_t i = 0; i < nw; i++) { if (jobs[i].err) err = 1; sum += jobs[i].ambig.len; }
    if (err) {
        for (uint32_t i = 0; i < nw; i++) free(jobs[i].ambig.data);
        free(jobs); free(ths); return -1;
    }
    uint32_t *res = sum ? (uint32_t *)malloc(sum * sizeof(uint32_t)) : NULL;
    size_t pos = 0;
    for (uint32_t i = 0; i < nw; i++) {
        if (jobs[i].ambig.len) {
            memcpy(res + pos, jobs[i].ambig.data, jobs[i].ambig.len * sizeof(uint32_t));
            pos += jobs[i].ambig.len;
        }
        free(jobs[i].ambig.data);
    }
    free(jobs); free(ths);
    *out_offs = res; *out_count = pos;
    return 0;
}

int nx_arm64_scan(const uint8_t *img, const uint32_t *ranges, size_t n_ranges, unsigned workers, int do_x18,
                  ScanSite **out_sites, size_t *out_nsites,
                  SpinEdge **out_edges, size_t *out_nedges,
                  uint32_t **out_ambig, size_t *out_nambig) {
    size_t total = 0;
    for (size_t r = 0; r < n_ranges; r++) {
        if (ranges[2 * r + 1] > ranges[2 * r]) total += (ranges[2 * r + 1] - ranges[2 * r]) / 4;
    }
    *out_sites = NULL; *out_nsites = 0;
    *out_edges = NULL; *out_nedges = 0;
    *out_ambig = NULL; *out_nambig = 0;
    if (total == 0) return 0;

    uint32_t nw = clamp_workers(workers, total, 16384);
    ArmScanJob *jobs = (ArmScanJob *)calloc(nw, sizeof(ArmScanJob));
    pthread_t *ths = (pthread_t *)calloc(nw, sizeof(pthread_t));
    if (!jobs || !ths) { free(jobs); free(ths); return -1; }
    uint32_t started = 0;
    for (uint32_t i = 0; i < nw; i++) {
        jobs[i].img = img; jobs[i].ranges = ranges; jobs[i].n_ranges = n_ranges;
        jobs[i].word_start = total * i / nw; jobs[i].word_end = total * (i + 1) / nw;
        jobs[i].do_x18 = do_x18;
        if (i + 1 == nw) arm_scan_worker(&jobs[i]);
        else if (pthread_create(&ths[started], NULL, arm_scan_worker, &jobs[i]) == 0) started++;
        else arm_scan_worker(&jobs[i]);
    }
    for (uint32_t i = 0; i < started; i++) pthread_join(ths[i], NULL);

    int err = 0;
    size_t ns = 0, ne = 0, na = 0;
    for (uint32_t i = 0; i < nw; i++) {
        if (jobs[i].err) err = 1;
        ns += jobs[i].sites.len;
        ne += jobs[i].edges.len;
        na += jobs[i].ambig.len;
    }
    if (!err) {
        if (ns) {
            *out_sites = (ScanSite *)malloc(ns * sizeof(ScanSite));
            if (!*out_sites) err = 1;
        }
        if (!err && ne) {
            *out_edges = (SpinEdge *)malloc(ne * sizeof(SpinEdge));
            if (!*out_edges) err = 1;
        }
        if (!err && na) {
            *out_ambig = (uint32_t *)malloc(na * sizeof(uint32_t));
            if (!*out_ambig) err = 1;
        }
    }
    if (err) {
        free(*out_sites); free(*out_edges); free(*out_ambig);
        *out_sites = NULL; *out_edges = NULL; *out_ambig = NULL;
        for (uint32_t i = 0; i < nw; i++) {
            free(jobs[i].sites.data); free(jobs[i].edges.data); free(jobs[i].ambig.data);
        }
        free(jobs); free(ths);
        return -1;
    }
    size_t ps = 0, pe = 0, pa = 0;
    for (uint32_t i = 0; i < nw; i++) {
        if (jobs[i].sites.len) { memcpy(*out_sites + ps, jobs[i].sites.data, jobs[i].sites.len * sizeof(ScanSite)); ps += jobs[i].sites.len; }
        if (jobs[i].edges.len) { memcpy(*out_edges + pe, jobs[i].edges.data, jobs[i].edges.len * sizeof(SpinEdge)); pe += jobs[i].edges.len; }
        if (jobs[i].ambig.len) { memcpy(*out_ambig + pa, jobs[i].ambig.data, jobs[i].ambig.len * sizeof(uint32_t)); pa += jobs[i].ambig.len; }
        free(jobs[i].sites.data); free(jobs[i].edges.data); free(jobs[i].ambig.data);
    }
    *out_nsites = ps; *out_nedges = pe; *out_nambig = pa;
    free(jobs); free(ths);
    return 0;
}

/* Multi-threaded branch_entries (patch_nso.py) */
typedef struct {
    const uint8_t *img;
    const uint32_t *code_ranges; size_t n_code;
    const uint32_t *fn_ranges; size_t n_fn; /* sorted non-overlapping [a, b) */
    size_t word_start, word_end;
    VecU64 hits; /* (fn_idx << 32) | dest */
    int err;
} BranchEntJob;

static inline int32_t find_fn_range(const uint32_t *fn_ranges, size_t n_fn, uint32_t addr) {
    size_t lo = 0, hi = n_fn;
    while (lo < hi) {
        size_t mid = (lo + hi) >> 1;
        if (fn_ranges[2 * mid] <= addr) lo = mid + 1;
        else hi = mid;
    }
    if (lo == 0) return -1;
    size_t k = lo - 1;
    return (addr < fn_ranges[2 * k + 1]) ? (int32_t)k : -1;
}

static void *branch_ent_worker(void *arg) {
    BranchEntJob *j = (BranchEntJob *)arg;
    const uint8_t *img = j->img;
    size_t cur = 0;
    for (size_t r = 0; r < j->n_code; r++) {
        uint32_t s = j->code_ranges[2 * r], e = j->code_ranges[2 * r + 1];
        size_t nw = (e > s) ? (size_t)(e - s) / 4 : 0;
        size_t next = cur + nw;
        if (next > j->word_start && cur < j->word_end) {
            uint32_t lo = s + (uint32_t)((cur < j->word_start ? j->word_start - cur : 0) * 4);
            uint32_t hi = s + (uint32_t)((next > j->word_end ? j->word_end - cur : nw) * 4);
            for (uint32_t at = lo; at + 4 <= hi; at += 4) {
                uint32_t w = rd32(img + at);
                uint32_t t = w >> 24;
                int32_t d;
                if ((t & 0x7Cu) == 0x14u) {
                    d = sext(w & 0x3FFFFFFu, 26);
                } else if (t == 0x54u || (t & 0x7Eu) == 0x34u) {
                    if (t == 0x54u && (w & 0x10u)) continue;
                    d = sext((w >> 5) & 0x7FFFFu, 19);
                } else if ((t & 0x7Eu) == 0x36u) {
                    d = sext((w >> 5) & 0x3FFFu, 14);
                } else {
                    continue;
                }
                int64_t dest64 = (int64_t)at + (int64_t)d * 4;
                if (dest64 < 0 || dest64 > 0xFFFFFFFFLL) continue;
                uint32_t dest = (uint32_t)dest64;
                int32_t k = find_fn_range(j->fn_ranges, j->n_fn, dest);
                if (k >= 0 && !(at >= j->fn_ranges[2 * k] && at < j->fn_ranges[2 * k + 1])) {
                    if (!vec_u64_push(&j->hits, ((uint64_t)(uint32_t)k << 32) | dest)) { j->err = 1; return NULL; }
                }
            }
        }
        cur = next;
    }
    return NULL;
}

int nx_branch_entries(const uint8_t *img, const uint32_t *code_ranges, size_t n_code,
                      const uint32_t *fn_ranges, size_t n_fn, unsigned workers,
                      uint64_t **out_hits, size_t *out_count) {
    *out_hits = NULL; *out_count = 0;
    if (n_fn == 0 || n_code == 0) return 0;
    size_t total = 0;
    for (size_t r = 0; r < n_code; r++) {
        if (code_ranges[2 * r + 1] > code_ranges[2 * r]) total += (code_ranges[2 * r + 1] - code_ranges[2 * r]) / 4;
    }
    if (total == 0) return 0;
    uint32_t nw = clamp_workers(workers, total, 16384);
    BranchEntJob *jobs = (BranchEntJob *)calloc(nw, sizeof(BranchEntJob));
    pthread_t *ths = (pthread_t *)calloc(nw, sizeof(pthread_t));
    if (!jobs || !ths) { free(jobs); free(ths); return -1; }
    uint32_t started = 0;
    for (uint32_t i = 0; i < nw; i++) {
        jobs[i].img = img; jobs[i].code_ranges = code_ranges; jobs[i].n_code = n_code;
        jobs[i].fn_ranges = fn_ranges; jobs[i].n_fn = n_fn;
        jobs[i].word_start = total * i / nw; jobs[i].word_end = total * (i + 1) / nw;
        if (i + 1 == nw) branch_ent_worker(&jobs[i]);
        else if (pthread_create(&ths[started], NULL, branch_ent_worker, &jobs[i]) == 0) started++;
        else branch_ent_worker(&jobs[i]);
    }
    for (uint32_t i = 0; i < started; i++) pthread_join(ths[i], NULL);
    int err = 0; size_t sum = 0;
    for (uint32_t i = 0; i < nw; i++) { if (jobs[i].err) err = 1; sum += jobs[i].hits.len; }
    if (err) {
        for (uint32_t i = 0; i < nw; i++) free(jobs[i].hits.data);
        free(jobs); free(ths); return -1;
    }
    uint64_t *res = sum ? (uint64_t *)malloc(sum * sizeof(uint64_t)) : NULL;
    size_t pos = 0;
    for (uint32_t i = 0; i < nw; i++) {
        if (jobs[i].hits.len) { memcpy(res + pos, jobs[i].hits.data, jobs[i].hits.len * sizeof(uint64_t)); pos += jobs[i].hits.len; }
        free(jobs[i].hits.data);
    }
    if (pos > 1) {
        qsort(res, pos, sizeof(uint64_t), cmp_u64);
        size_t w = 1;
        for (size_t i = 1; i < pos; i++) if (res[i] != res[w - 1]) res[w++] = res[i];
        pos = w;
    }
    *out_hits = res; *out_count = pos;
    free(jobs); free(ths);
    return 0;
}

/* =========================================================================
 * 3. Multi-threaded pure-C ARM64 spin_region CFG & liveness analyzer
 * ========================================================================= */
#define SPIN_WIN 512
#define SPIN_MAX_NODES 129
#define SPIN_PATHS_MAX 256
#define SPIN_STEPS_MAX 4096
#define SPIN_STORES_MAX 4

/* Normalized register bitset: bits 0..30 = x0..x30, bit 31 = sp, bits 32..63 = v0..v31, plus nzcv flag */
typedef struct {
    uint64_t rv;
    uint8_t nzcv;
} RegMask;

static inline RegMask rm_empty(void) { return (RegMask){0, 0}; }
static inline uint64_t bit_x(unsigned r) { return r < 31u ? (1ULL << r) : 0ULL; } /* 31 = zr -> 0 */
static inline uint64_t bit_xsp(unsigned r) { return 1ULL << r; }                  /* 31 = sp -> bit 31 */
static inline uint64_t bit_v(unsigned r) { return 1ULL << (32u + (r & 31u)); }
static inline RegMask rm_or(RegMask a, RegMask b) { return (RegMask){a.rv | b.rv, (uint8_t)(a.nzcv | b.nzcv)}; }
static inline RegMask rm_sub(RegMask a, RegMask b) { return (RegMask){a.rv & ~b.rv, (uint8_t)(a.nzcv & ~b.nzcv)}; }
static inline bool rm_intersects(RegMask a, RegMask b) { return ((a.rv & b.rv) != 0) || ((a.nzcv & b.nzcv) != 0); }
static inline bool rm_eq(RegMask a, RegMask b) { return a.rv == b.rv && a.nzcv == b.nzcv; }

enum {
    SK_BAD = 0,
    SK_OK = 1,
    SK_BR = 2,
    SK_PC = 3,
    SK_STC = 4,
    SK_RMW = 5,
    SK_ACQ = 6,
    SK_REL = 7,
    SK_TST = 8,
    SK_UNKNOWN = 9
};

typedef struct {
    uint8_t kind;
    uint8_t is_uncond_b;
    uint8_t is_load; /* mnemonic starts with 'ld' */
    int32_t br_target;
    RegMask uses;
    RegMask defs;
    int8_t st_val;   /* for SK_STC: -1 if zr, else 0..30 */
    uint8_t st_base; /* for SK_STC: 0..31 */
} SpinInstInfo;

/* Exact C equivalent of spin_kind + spin_rw + spin_store for a single ARM64 instruction word.
 * Any unrecognized/complex encoding returns SK_UNKNOWN so Python+Capstone handles that head! */
static SpinInstInfo spin_decode_one(uint32_t w, uint32_t addr) {
    SpinInstInfo r;
    memset(&r, 0, sizeof(r));
    unsigned rd = w & 31u;
    unsigned rn = (w >> 5) & 31u;
    unsigned rt2 = (w >> 10) & 31u;
    unsigned rm = (w >> 16) & 31u;
    unsigned op0 = (w >> 25) & 15u;

    /* 101x: Branches, Exception Generating, System */
    if ((op0 & 0xEu) == 0xAu) {
        /* B / BL */
        if ((w & 0xFC000000u) == 0x14000000u) {
            r.kind = SK_BR; r.is_uncond_b = 1;
            r.br_target = (int32_t)addr + sext(w & 0x3FFFFFFu, 26) * 4;
            return r;
        }
        if ((w & 0xFC000000u) == 0x94000000u) { r.kind = SK_BAD; return r; } /* BL */
        /* B.cond */
        if ((w & 0xFF000010u) == 0x54000000u) {
            r.kind = SK_BR; r.uses.nzcv = 1;
            r.br_target = (int32_t)addr + sext((w >> 5) & 0x7FFFFu, 19) * 4;
            return r;
        }
        /* CBZ / CBNZ */
        if ((w & 0x7E000000u) == 0x34000000u) {
            r.kind = SK_BR; r.uses.rv = bit_x(rd);
            r.br_target = (int32_t)addr + sext((w >> 5) & 0x7FFFFu, 19) * 4;
            return r;
        }
        /* TBZ / TBNZ */
        if ((w & 0x7E000000u) == 0x36000000u) {
            r.kind = SK_BR; r.uses.rv = bit_x(rd);
            r.br_target = (int32_t)addr + sext((w >> 5) & 0x3FFFu, 14) * 4;
            return r;
        }
        /* BR / BLR / RET / ERET / DRPS / PAC branches */
        if ((w & 0xFE000000u) == 0xD6000000u) { r.kind = SK_BAD; return r; }
        /* SVC / HVC / SMC / BRK / HLT / DCPS */
        if ((w & 0xFF000000u) == 0xD4000000u) { r.kind = SK_BAD; return r; }
        /* System instructions: 0xD5... */
        if ((w & 0xFF000000u) == 0xD5000000u) {
            /* NOP(0), YIELD(1) are ok; WFE(2), WFI(3), SEV(4), SEVL(5) are SPIN_BAD */
            if (w == 0xD503201Fu || w == 0xD503203Fu) { r.kind = SK_OK; return r; }
            if (w == 0xD503205Fu || w == 0xD503207Fu || w == 0xD503209Fu || w == 0xD50320BFu) { r.kind = SK_BAD; return r; }
            /* DSB(9), DMB(B), ISB(D) are ok; CLREX(5) is SPIN_BAD */
            if ((w & 0xFFFFF0FFu) == 0xD50330BFu || (w & 0xFFFFF0FFu) == 0xD503309Fu || (w & 0xFFFFF0FFu) == 0xD50330DFu) {
                r.kind = SK_OK; return r;
            }
            if ((w & 0xFFFFF0FFu) == 0xD503305Fu) { r.kind = SK_BAD; return r; } /* CLREX */
            /* MRS / MSR / SYS / SYSL / DC / IC / AT / TLBI -> all SPIN_BAD! */
            if ((w & 0xFFC00000u) == 0xD5000000u || (w & 0xFFC00000u) == 0xD5400000u) {
                /* Check specifically SYS/MSR/MRS/SYSL (bit 21..19): 000=MSR imm/HINT/BARRIER, 001=SYS, 010=MSR, 011=MRS, 101=SYSL */
                unsigned L = (w >> 21) & 1u;
                unsigned op1_hi = (w >> 19) & 3u;
                if (op1_hi >= 1u || L == 1u) { r.kind = SK_BAD; return r; }
            }
            r.kind = SK_UNKNOWN; return r;
        }
        r.kind = SK_UNKNOWN; return r;
    }

    /* UDF #imm16 -> unallocated/trap: rejected in spin_region */
    if ((w & 0xFFFF0000u) == 0u) { r.kind = SK_BAD; return r; }

    /* 100x: Data Processing -- Immediate */
    if ((op0 & 0xEu) == 0x8u) {
        /* ADR / ADRP */
        if ((w & 0x1F000000u) == 0x10000000u) {
            r.kind = SK_PC; r.defs.rv = bit_x(rd);
            return r;
        }
        /* ADD/ADDS/SUB/SUBS immediate (shift 00 or 01) */
        if ((w & 0x1F800000u) == 0x11000000u) {
            unsigned S = (w >> 29) & 1u;
            r.kind = SK_OK;
            r.uses.rv = bit_xsp(rn);
            if (S) {
                r.defs.nzcv = 1;
                r.defs.rv = bit_x(rd); /* Rd==31 is wzr/xzr -> CMP/CMN (no GPR def) */
            } else {
                r.defs.rv = bit_xsp(rd); /* Rd==31 is sp */
            }
            return r;
        }
        /* Logical immediate: AND/ORR/EOR/ANDS */
        if ((w & 0x1F800000u) == 0x12000000u) {
            unsigned sf = (w >> 31) & 1u, opc = (w >> 29) & 3u, N = (w >> 22) & 1u, imms = (w >> 10) & 63u;
            if (sf == 0u && N == 1u) { r.kind = SK_UNKNOWN; return r; }
            unsigned v = (N << 6) | ((~imms) & 63u);
            if (v < 2u) { r.kind = SK_UNKNOWN; return r; }
            unsigned len = 0;
            for (unsigned b = 6; b >= 1; b--) { if (v & (1u << b)) { len = b; break; } }
            unsigned levels = (1u << len) - 1u;
            if ((imms & levels) == levels) { r.kind = SK_UNKNOWN; return r; }
            r.kind = SK_OK;
            r.uses.rv = bit_x(rn);
            if (opc == 3u) { r.defs.nzcv = 1; r.defs.rv = bit_x(rd); } /* ANDS / TST */
            else { r.defs.rv = bit_xsp(rd); }
            return r;
        }
        /* Move wide immediate: MOVN(00), MOVZ(10), MOVK(11) */
        if ((w & 0x1F800000u) == 0x12800000u) {
            unsigned opc = (w >> 29) & 3u, sf = (w >> 31) & 1u, hw = (w >> 21) & 3u;
            if (opc == 1u || (sf == 0u && hw >= 2u)) { r.kind = SK_UNKNOWN; return r; }
            r.kind = SK_OK;
            r.defs.rv = bit_x(rd);
            if (opc == 3u) r.uses.rv = bit_x(rd); /* MOVK reads & writes Rd! */
            return r;
        }
        /* Bitfield: SBFM(00), BFM(01), UBFM(10) */
        if ((w & 0x1F800000u) == 0x13000000u) {
            unsigned opc = (w >> 29) & 3u, sf = (w >> 31) & 1u, N = (w >> 22) & 1u;
            if (opc == 3u || N != sf) { r.kind = SK_UNKNOWN; return r; }
            if (sf == 0u && (((w >> 16) & 32u) || ((w >> 10) & 32u))) { r.kind = SK_UNKNOWN; return r; }
            r.kind = SK_OK;
            r.uses.rv = bit_x(rn);
            if (opc == 1u) r.uses.rv |= bit_x(rd); /* BFM / BFI / BFXIL reads Rd too! */
            r.defs.rv = bit_x(rd);
            return r;
        }
        /* Extract: EXTR */
        if ((w & 0x7FA00000u) == 0x13800000u) {
            unsigned sf = (w >> 31) & 1u, N = (w >> 22) & 1u;
            if (N != sf || (sf == 0u && ((w >> 10) & 32u))) { r.kind = SK_UNKNOWN; return r; }
            r.kind = SK_OK;
            r.uses.rv = bit_x(rn) | bit_x(rm);
            r.defs.rv = bit_x(rd);
            return r;
        }
        r.kind = SK_UNKNOWN; return r;
    }

    /* x101: Data Processing -- Register */
    if ((op0 & 0x7u) == 0x5u) {
        /* Logical shifted register */
        if ((w & 0x1F000000u) == 0x0A000000u) {
            unsigned sf = (w >> 31) & 1u, opc = (w >> 29) & 3u;
            if (sf == 0u && ((w >> 10) & 32u)) { r.kind = SK_UNKNOWN; return r; }
            r.kind = SK_OK;
            r.uses.rv = bit_x(rn) | bit_x(rm);
            r.defs.rv = bit_x(rd);
            if (opc == 3u) r.defs.nzcv = 1;
            return r;
        }
        /* Add/Sub shifted register */
        if ((w & 0x1F200000u) == 0x0B000000u) {
            unsigned shift = (w >> 22) & 3u, sf = (w >> 31) & 1u, S = (w >> 29) & 1u;
            if (shift == 3u || (sf == 0u && ((w >> 10) & 32u))) { r.kind = SK_UNKNOWN; return r; }
            r.kind = SK_OK;
            r.uses.rv = bit_x(rn) | bit_x(rm);
            r.defs.rv = bit_x(rd);
            if (S) r.defs.nzcv = 1;
            return r;
        }
        /* Add/Sub extended register */
        if ((w & 0x1FE00000u) == 0x0B200000u) {
            if (((w >> 10) & 7u) > 4u) { r.kind = SK_UNKNOWN; return r; }
            unsigned S = (w >> 29) & 1u;
            r.kind = SK_OK;
            r.uses.rv = bit_xsp(rn) | bit_x(rm);
            if (S) { r.defs.nzcv = 1; r.defs.rv = bit_x(rd); }
            else { r.defs.rv = bit_xsp(rd); }
            return r;
        }
        /* Add/Sub with carry: ADC/ADCS/SBC/SBCS */
        if ((w & 0x1FE0FC00u) == 0x1A000000u) {
            unsigned S = (w >> 29) & 1u;
            r.kind = SK_OK;
            r.uses.rv = bit_x(rn) | bit_x(rm); r.uses.nzcv = 1;
            r.defs.rv = bit_x(rd);
            if (S) r.defs.nzcv = 1;
            return r;
        }
        /* Conditional compare: CCMP / CCMN */
        if ((w & 0x3FE00410u) == 0x3A400000u) {
            unsigned is_imm = (w >> 11) & 1u;
            r.kind = SK_OK;
            r.uses.rv = bit_x(rn) | (is_imm ? 0ULL : bit_x(rm));
            r.uses.nzcv = 1; r.defs.nzcv = 1;
            return r;
        }
        /* Conditional select: CSEL/CSINC/CSINV/CSNEG */
        if ((w & 0x1FE00800u) == 0x1A800000u && ((w >> 29) & 1u) == 0u) {
            r.kind = SK_OK;
            r.uses.rv = bit_x(rn) | bit_x(rm);
            r.uses.nzcv = 1;
            r.defs.rv = bit_x(rd);
            return r;
        }
        /* 3-source: MADD/MSUB/SMADDL/SMSUBL/UMADDL/UMSUBL/SMULH/UMULH */
        if ((w & 0x1F000000u) == 0x1B000000u) {
            unsigned op54 = (w >> 29) & 3u, op31 = (w >> 21) & 7u, o0 = (w >> 15) & 1u, sf = (w >> 31) & 1u;
            if (op54 != 0u) { r.kind = SK_UNKNOWN; return r; }
            bool ok = (op31 == 0u) || (sf == 1u && (op31 == 1u || op31 == 5u)) ||
                      (sf == 1u && o0 == 0u && (op31 == 2u || op31 == 6u));
            if (!ok) { r.kind = SK_UNKNOWN; return r; }
            unsigned ra = (w >> 10) & 31u;
            r.kind = SK_OK;
            r.uses.rv = bit_x(rn) | bit_x(rm) | ((op31 == 2u || op31 == 6u) ? 0ULL : bit_x(ra));
            r.defs.rv = bit_x(rd);
            return r;
        }
        /* 2-source: UDIV/SDIV/LSLV/LSRV/ASRV/RORV */
        if ((w & 0x7FE00000u) == 0x1AC00000u) {
            unsigned opcode = (w >> 10) & 63u;
            if (opcode == 2u || opcode == 3u || (opcode >= 8u && opcode <= 11u)) {
                r.kind = SK_OK;
                r.uses.rv = bit_x(rn) | bit_x(rm);
                r.defs.rv = bit_x(rd);
                return r;
            }
            r.kind = SK_UNKNOWN; return r;
        }
        /* 1-source: RBIT/REV16/REV32/REV/CLZ/CLS */
        if ((w & 0x7FFFF000u) == 0x5AC00000u) {
            unsigned opcode = (w >> 10) & 63u, sf = (w >> 31) & 1u;
            if (opcode <= 5u && !(sf == 0u && opcode == 3u)) {
                r.kind = SK_OK;
                r.uses.rv = bit_x(rn);
                r.defs.rv = bit_x(rd);
                return r;
            }
            r.kind = SK_UNKNOWN; return r;
        }
        r.kind = SK_UNKNOWN; return r;
    }

    /* x1x0: Loads and Stores */
    if ((op0 & 0x5u) == 0x4u) {
        /* Literal loads: PC-relative -> spin_kind returns None (SK_BAD) */
        if ((w & 0x3F000000u) == 0x18000000u || (w & 0x3F000000u) == 0x1C000000u) {
            r.kind = SK_BAD; return r;
        }
        /* Unsigned immediate (integer) */
        if ((w & 0x3F000000u) == 0x39000000u) {
            unsigned size = (w >> 30) & 3u, opc = (w >> 22) & 3u;
            if ((size == 3u && opc == 3u) || (size == 2u && opc == 3u)) { r.kind = SK_UNKNOWN; return r; }
            if (size == 3u && opc == 2u) { /* PRFM */
                r.kind = SK_OK; r.uses.rv = bit_xsp(rn); return r;
            }
            if (opc == 0u) { /* STR / STRB / STRH */
                if (size < 3u || rd == 31u) {
                    r.kind = SK_STC;
                    r.st_val = (rd == 31u) ? -1 : (int8_t)rd;
                    r.st_base = (uint8_t)rn;
                    r.uses.rv = bit_xsp(rn) | bit_x(rd);
                    return r;
                }
                r.kind = SK_BAD; return r;
            }
            /* LDR / LDRB / LDRH / LDRSB / LDRSH / LDRSW */
            r.kind = SK_OK; r.is_load = 1;
            r.uses.rv = bit_xsp(rn);
            r.defs.rv = bit_x(rd);
            return r;
        }
        /* Unsigned immediate (FP/SIMD) */
        if ((w & 0x3F000000u) == 0x3D000000u) {
            unsigned size = (w >> 30) & 3u, opc = (w >> 22) & 3u;
            if (size != 0u && opc >= 2u) { r.kind = SK_UNKNOWN; return r; }
            if ((opc & 1u) == 0u) { r.kind = SK_BAD; return r; } /* STR vector */
            r.kind = SK_OK; r.is_load = 1;
            r.uses.rv = bit_xsp(rn);
            r.defs.rv = bit_v(rd);
            return r;
        }
        /* Unscaled / pre / post immediate (integer) */
        if ((w & 0x3F200000u) == 0x38000000u) {
            unsigned size = (w >> 30) & 3u, opc = (w >> 22) & 3u, idx_mode = (w >> 10) & 3u;
            if (idx_mode == 2u || (size == 3u && opc == 3u) || (size == 2u && opc == 3u)) { r.kind = SK_UNKNOWN; return r; }
            if (size == 3u && opc == 2u) {
                if (idx_mode != 0u) { r.kind = SK_UNKNOWN; return r; }
                r.kind = SK_OK; r.uses.rv = bit_xsp(rn); return r; /* PRFUM */
            }
            if (idx_mode != 0u && rn != 31u && rn == rd) { r.kind = SK_UNKNOWN; return r; }
            if (opc == 0u) { /* STUR / STR pre / post */
                if (idx_mode == 0u && (size < 3u || rd == 31u)) {
                    r.kind = SK_STC;
                    r.st_val = (rd == 31u) ? -1 : (int8_t)rd;
                    r.st_base = (uint8_t)rn;
                    r.uses.rv = bit_xsp(rn) | bit_x(rd);
                    return r;
                }
                r.kind = SK_BAD; return r;
            }
            /* LDUR / LDR pre / post */
            r.kind = SK_OK; r.is_load = 1;
            r.uses.rv = bit_xsp(rn);
            r.defs.rv = bit_x(rd) | (idx_mode != 0u ? bit_xsp(rn) : 0ULL);
            return r;
        }
        /* Unscaled / pre / post immediate (FP/SIMD) */
        if ((w & 0x3F200000u) == 0x3C000000u) {
            unsigned size = (w >> 30) & 3u, opc = (w >> 22) & 3u, idx_mode = (w >> 10) & 3u;
            if (idx_mode == 2u || (size != 0u && opc >= 2u)) { r.kind = SK_UNKNOWN; return r; }
            if ((opc & 1u) == 0u) { r.kind = SK_BAD; return r; }
            r.kind = SK_OK; r.is_load = 1;
            r.uses.rv = bit_xsp(rn);
            r.defs.rv = bit_v(rd) | (idx_mode != 0u ? bit_xsp(rn) : 0ULL);
            return r;
        }
        /* Register offset (integer) */
        if ((w & 0x3F200C00u) == 0x38200800u) {
            unsigned size = (w >> 30) & 3u, opc = (w >> 22) & 3u, opt = (w >> 13) & 7u;
            if ((opt != 2u && opt != 3u && opt != 6u && opt != 7u) || (size == 3u && opc == 3u) || (size == 2u && opc == 3u)) {
                r.kind = SK_UNKNOWN; return r;
            }
            if (size == 3u && opc == 2u) { r.kind = SK_OK; r.uses.rv = bit_xsp(rn) | bit_x(rm); return r; }
            if (opc == 0u) { r.kind = SK_BAD; return r; } /* STR [xN, xM] has index -> spin_store rejects */
            r.kind = SK_OK; r.is_load = 1;
            r.uses.rv = bit_xsp(rn) | bit_x(rm);
            r.defs.rv = bit_x(rd);
            return r;
        }
        /* Register offset (FP/SIMD) */
        if ((w & 0x3F200C00u) == 0x3C200800u) {
            unsigned size = (w >> 30) & 3u, opc = (w >> 22) & 3u, opt = (w >> 13) & 7u;
            if ((opt != 2u && opt != 3u && opt != 6u && opt != 7u) || (size != 0u && opc >= 2u)) {
                r.kind = SK_UNKNOWN; return r;
            }
            if ((opc & 1u) == 0u) { r.kind = SK_BAD; return r; }
            r.kind = SK_OK; r.is_load = 1;
            r.uses.rv = bit_xsp(rn) | bit_x(rm);
            r.defs.rv = bit_v(rd);
            return r;
        }
        /* Load/Store pair (integer) */
        if ((w & 0x3E000000u) == 0x28000000u) {
            unsigned opc = (w >> 30) & 3u, L = (w >> 22) & 1u, type = (w >> 23) & 7u;
            if (opc == 3u || type > 3u || (opc == 1u && (L == 0u || type == 0u))) { r.kind = SK_UNKNOWN; return r; }
            if ((L != 0u && rd == rt2) || ((type == 1u || type == 3u) && rn != 31u && (rn == rd || rn == rt2))) { r.kind = SK_UNKNOWN; return r; }
            if (L == 0u) { r.kind = SK_BAD; return r; } /* STP / STNP */
            r.kind = SK_OK; r.is_load = 1;
            r.uses.rv = bit_xsp(rn);
            r.defs.rv = bit_x(rd) | bit_x(rt2) | ((type == 1u || type == 3u) ? bit_xsp(rn) : 0ULL);
            return r;
        }
        /* Load/Store pair (FP/SIMD) */
        if ((w & 0x3E000000u) == 0x2C000000u) {
            unsigned opc = (w >> 30) & 3u, L = (w >> 22) & 1u, type = (w >> 23) & 7u;
            if (opc == 3u || type > 3u || (L != 0u && rd == rt2)) { r.kind = SK_UNKNOWN; return r; }
            if (L == 0u) { r.kind = SK_BAD; return r; }
            r.kind = SK_OK; r.is_load = 1;
            r.uses.rv = bit_xsp(rn);
            r.defs.rv = bit_v(rd) | bit_v(rt2) | ((type == 1u || type == 3u) ? bit_xsp(rn) : 0ULL);
            return r;
        }
        /* Load/Store Exclusive & Ordered (0x08 / 0x48 / 0x88 / 0xC8) */
        if ((w & 0x3F000000u) == 0x08000000u) {
            /* LDAR* / LDXR* / LDAXR* */
            if ((w & 0x3FFF7C00u) == 0x085F7C00u || (w & 0x3FFFFC00u) == 0x08DFFC00u) {
                r.kind = SK_OK; r.is_load = 1;
                r.uses.rv = bit_xsp(rn);
                r.defs.rv = bit_x(rd);
                return r;
            }
            /* LDXP / LDAXP */
            if ((w & 0xBFFF0000u) == 0x887F0000u) {
                r.kind = SK_OK; r.is_load = 1;
                r.uses.rv = bit_xsp(rn);
                r.defs.rv = bit_x(rd) | bit_x(rt2);
                return r;
            }
            /* STLR* / STXR* / STLXR* / STXP / STLXP / CAS* / CASP* -> SK_BAD (when not matched by spin_rmw/spin_lock) */
            if ((w & 0x3FFFFC00u) == 0x089FFC00u || (w & 0x3FE07C00u) == 0x08007C00u ||
                (w & 0xBFE00000u) == 0x88200000u || (w & 0x3FA07C00u) == 0x08A07C00u ||
                (w & 0xBFA07C00u) == 0x08207C00u) {
                r.kind = SK_BAD; return r;
            }
            r.kind = SK_UNKNOWN; return r;
        }
        /* LSE atomics (LDADD/LDCLR/LDEOR/LDSET/LDSMAX/LDSMIN/LDUMAX/LDUMIN/SWP/STADD...) -> all SK_BAD! */
        if ((w & 0x3F200C00u) == 0x38200000u) { r.kind = SK_BAD; return r; }
        r.kind = SK_UNKNOWN; return r;
    }

    /* x111: Scalar FP ops common in spin/poll loops */
    if ((op0 & 0x7u) == 0x7u) {
        if ((w & 0xDF200C00u) == 0x1E200800u && ((w >> 22) & 3u) <= 1u && ((w >> 12) & 15u) <= 8u) {
            r.kind = SK_OK; r.uses.rv = bit_v(rn) | bit_v(rm); r.defs.rv = bit_v(rd); return r;
        }
        if ((w & 0xDF000000u) == 0x1F000000u && ((w >> 22) & 3u) <= 1u) {
            unsigned ra = (w >> 10) & 31u;
            r.kind = SK_OK; r.uses.rv = bit_v(rn) | bit_v(rm) | bit_v(ra); r.defs.rv = bit_v(rd); return r;
        }
        if ((w & 0xDF20FC07u) == 0x1E202000u && ((w >> 22) & 3u) <= 1u) { /* FCMP / FCMPE */
            unsigned is_zero = (w >> 3) & 1u;
            r.kind = SK_OK; r.uses.rv = bit_v(rn) | (is_zero ? 0ULL : bit_v(rm)); r.defs.nzcv = 1; return r;
        }
        if ((w & 0xDF200C00u) == 0x1E200C00u && ((w >> 22) & 3u) <= 1u) { /* FCSEL */
            r.kind = SK_OK; r.uses.rv = bit_v(rn) | bit_v(rm); r.uses.nzcv = 1; r.defs.rv = bit_v(rd); return r;
        }
        if ((w & 0xDF207C00u) == 0x1E204000u && ((w >> 22) & 3u) <= 1u) {
            unsigned opc = (w >> 15) & 63u;
            if (opc <= 3u || (opc >= 8u && opc <= 12u) || opc == 14u || opc == 15u) {
                r.kind = SK_OK; r.uses.rv = bit_v(rn); r.defs.rv = bit_v(rd); return r;
            }
        }
        r.kind = SK_UNKNOWN; return r;
    }

    r.kind = SK_UNKNOWN;
    return r;
}

/* Match spin_rmw(a) in pure C: returns 1 if matched, 0 otherwise */
static bool spin_match_rmw(const uint8_t *img, uint32_t a, uint32_t hi,
                           uint8_t *out_base, int32_t *out_k, RegMask *out_defs) {
    if (a + 12u > hi) return false;
    uint32_t w0 = rd32(img + a);
    /* ldxr / ldaxr (32-bit or 64-bit, not b/h) */
    if ((w0 & 0xBFFF7C00u) != 0x885F7C00u) return false;
    unsigned sf = (w0 >> 30) & 1u;
    unsigned rt = w0 & 31u, rn = (w0 >> 5) & 31u;
    if (rt == 31u) return false;
    uint32_t w1 = rd32(img + a + 4);
    /* add/sub imm (no shift, no S), same sf */
    if ((w1 & 0x3FC00000u) != 0x11000000u || ((w1 >> 31) & 1u) != sf) return false;
    unsigned rd1 = w1 & 31u, rn1 = (w1 >> 5) & 31u;
    if (rn1 != rt || rd1 == 31u) return false;
    uint32_t w2 = rd32(img + a + 8);
    /* stxr / stlxr, same sf */
    if ((w2 & 0xBFE07C00u) != 0x88007C00u || ((w2 >> 30) & 1u) != sf) return false;
    unsigned rs2 = (w2 >> 16) & 31u, rn2 = (w2 >> 5) & 31u, rt2 = w2 & 31u;
    if (rn2 != rn || rt2 != rd1) return false;
    uint32_t w3 = rd32(img + a + 12);
    /* cbnz wS, a (offset = -12 -> imm19 = -3 = 0x7FFFD) */
    if ((w3 & 0xFF000000u) != 0x35000000u) return false;
    if ((w3 & 31u) != rs2 || ((w3 >> 5) & 0x7FFFFu) != 0x7FFFDu) return false;
    int32_t imm = (int32_t)((w1 >> 10) & 0xFFFu);
    *out_base = (uint8_t)rn;
    *out_k = (w1 & 0x40000000u) ? -imm : imm;
    *out_defs = (RegMask){bit_x(rt) | bit_x(rd1) | bit_x(rs2), 0};
    return true;
}

typedef struct {
    uint8_t kind; /* SK_ACQ, SK_REL, SK_TST, or 0 */
    uint8_t base;
    int8_t k;
    uint8_t pre;
    uint8_t after;
    uint8_t total;
    RegMask uses;
    RegMask defs;
} SpinLockMatch;

static SpinLockMatch spin_match_lock(const uint8_t *img, size_t img_len, uint32_t a) {
    SpinLockMatch m;
    memset(&m, 0, sizeof(m));
    if (a + 4u > img_len) return m;
    uint32_t w0 = rd32(img + a);

    /* stlr wzr/xzr, [xN] */
    if ((w0 & 0xBFFFFC1Fu) == 0x889FFC1Fu) {
        uint8_t bn = (uint8_t)((w0 >> 5) & 31u);
        m.kind = SK_REL; m.base = bn; m.k = -1; m.pre = 0; m.after = 1; m.total = 1;
        m.uses.rv = bit_xsp(bn);
        return m;
    }

    /* ldxr / ldaxr wA, [xN] (32-bit only: wA starts with 'w') */
    if ((w0 & 0xFFFF7C00u) == 0x885F7C00u) {
        unsigned wa = w0 & 31u, bn = (w0 >> 5) & 31u;
        if (wa < 31u && a + 16u <= img_len) {
            uint32_t w1 = rd32(img + a + 4), w2 = rd32(img + a + 8), w3 = rd32(img + a + 12);
            /* acq 4-word: ldxr wA,[xN]; cbnz wA, a; stxr wS,wK,[xN]; cbnz wS, a */
            if ((w1 & 0xFF000000u) == 0x35000000u && (w1 & 31u) == wa && ((w1 >> 5) & 0x7FFFFu) == 0x7FFFFu &&
                (w2 & 0xFFE07C00u) == 0x88007C00u && ((w2 >> 5) & 31u) == bn && (w2 & 31u) != 31u &&
                (w3 & 0xFF000000u) == 0x35000000u && (w3 & 31u) == ((w2 >> 16) & 31u) && ((w3 >> 5) & 0x7FFFFu) == 0x7FFFDu) {
                unsigned ws = (w2 >> 16) & 31u, wk = w2 & 31u;
                m.kind = SK_ACQ; m.base = (uint8_t)bn; m.k = 1; m.pre = 0; m.after = 4; m.total = 4;
                m.uses.rv = bit_xsp(bn) | bit_x(wk);
                m.defs.rv = bit_x(wa) | bit_x(ws);
                return m;
            }
            if (a + 20u <= img_len) {
                uint32_t w4 = rd32(img + a + 16);
                /* rel 5-word: ldxr wA,[xN]; cmp wA,#k; b.ne a; stxr wS,wzr,[xN]; cbnz wS, a */
                if ((w1 & 0xFF80001Fu) == 0x7100001Fu && ((w1 >> 5) & 31u) == wa &&
                    w2 == (0x54000001u | (0x7FFFEu << 5)) &&
                    (w3 & 0xFFE07C1Fu) == 0x88007C1Fu && ((w3 >> 5) & 31u) == bn &&
                    (w4 & 0xFF000000u) == 0x35000000u && (w4 & 31u) == ((w3 >> 16) & 31u) && ((w4 >> 5) & 0x7FFFFu) == 0x7FFFCu) {
                    unsigned ws = (w3 >> 16) & 31u;
                    m.kind = SK_REL; m.base = (uint8_t)bn; m.k = -1; m.pre = 0; m.after = 5; m.total = 5;
                    m.uses.rv = bit_xsp(bn);
                    m.defs.rv = bit_x(wa) | bit_x(ws); m.defs.nzcv = 1;
                    return m;
                }
                /* rel 6-word with clrex at a-4 */
                if (a >= 4u && (rd32(img + a - 4) & 0xFFFFF0FFu) == 0xD503305Fu &&
                    (w1 & 0xFF80001Fu) == 0x7100001Fu && ((w1 >> 5) & 31u) == wa &&
                    w2 == (0x54000001u | (0x7FFFDu << 5)) &&
                    (w3 & 0xFFE07C1Fu) == 0x88007C1Fu && ((w3 >> 5) & 31u) == bn &&
                    (w4 & 0xFF000000u) == 0x35000000u && (w4 & 31u) == ((w3 >> 16) & 31u) && ((w4 >> 5) & 0x7FFFFu) == 0x7FFFCu) {
                    unsigned ws = (w3 >> 16) & 31u;
                    m.kind = SK_REL; m.base = (uint8_t)bn; m.k = -1; m.pre = 1; m.after = 5; m.total = 6;
                    m.uses.rv = bit_xsp(bn);
                    m.defs.rv = bit_x(wa) | bit_x(ws); m.defs.nzcv = 1;
                    return m;
                }
            }
            if (a + 24u <= img_len) {
                uint32_t w4 = rd32(img + a + 16), w5 = rd32(img + a + 20);
                /* acq 6-word: ldxr wA,[xN]; cbz wA,+12(a+16); clrex; b a; stxr wS,wK,[xN]; cbnz wS,a */
                if ((w1 & 0xFF000000u) == 0x34000000u && (w1 & 31u) == wa && ((w1 >> 5) & 0x7FFFFu) == 3u &&
                    (w2 & 0xFFFFF0FFu) == 0xD503305Fu &&
                    w3 == (0x14000000u | 0x3FFFFFDu) &&
                    (w4 & 0xFFE07C00u) == 0x88007C00u && ((w4 >> 5) & 31u) == bn && (w4 & 31u) != 31u &&
                    (w5 & 0xFF000000u) == 0x35000000u && (w5 & 31u) == ((w4 >> 16) & 31u) && ((w5 >> 5) & 0x7FFFFu) == 0x7FFFBu) {
                    unsigned ws = (w4 >> 16) & 31u, wk = w4 & 31u;
                    m.kind = SK_ACQ; m.base = (uint8_t)bn; m.k = 1; m.pre = 0; m.after = 6; m.total = 6;
                    m.uses.rv = bit_xsp(bn) | bit_x(wk);
                    m.defs.rv = bit_x(wa) | bit_x(ws);
                    return m;
                }
            }
        }
        return m;
    }

    /* tst 3-word: ldr|ldrb|ldrh wA,[xN{,#imm}] (unsigned imm, no wb, no index); cmp wA,#k; b.eq|b.ne a */
    if (((w0 & 0xFFC00000u) == 0xB9400000u || (w0 & 0xFFC00000u) == 0x39400000u || (w0 & 0xFFC00000u) == 0x79400000u) &&
        a + 12u <= img_len) {
        unsigned wa = w0 & 31u, bn = (w0 >> 5) & 31u;
        if (wa < 31u) {
            uint32_t w1 = rd32(img + a + 4), w2 = rd32(img + a + 8);
            if ((w1 & 0xFF80001Fu) == 0x7100001Fu && ((w1 >> 5) & 31u) == wa &&
                (w2 == (0x54000000u | (0x7FFFEu << 5)) || w2 == (0x54000001u | (0x7FFFEu << 5)))) {
                m.kind = SK_TST; m.base = (uint8_t)bn; m.k = 0; m.pre = 0; m.after = 3; m.total = 3;
                m.uses.rv = bit_xsp(bn);
                m.defs.rv = bit_x(wa); m.defs.nzcv = 1;
                return m;
            }
        }
    }
    return m;
}

typedef struct {
    uint8_t kind;
    uint8_t is_load;
    uint8_t base;
    int32_t k;
    uint8_t pre;
    uint8_t total;
    RegMask uses;
    RegMask defs;
    uint8_t nsucc;
    int32_t succ[2];
} SpinNode;

static const uint32_t SPIN_STOP_PAIRS[12][2] = {
    {0xFC000000u, 0x94000000u}, {0xFE000000u, 0xD6000000u}, {0xFF000000u, 0xD4000000u},
    {0x3FC00000u, 0x39000000u}, {0x3FC00000u, 0x3D000000u}, {0x3FC00000u, 0x3D800000u},
    {0x3FE00000u, 0x38000000u}, {0x3FE00C00u, 0x38200800u}, {0x3FE00000u, 0x3C000000u},
    {0x3FE00000u, 0x3C800000u}, {0x3A400000u, 0x28000000u}, {0x3F200C00u, 0x38200000u},
};

static bool spin_quick_c(const uint8_t *img, uint32_t T, uint32_t hi) {
    if (hi < T || hi - T > SPIN_WIN) return false;
    int last = (int)((hi - T) >> 2);
    uint8_t seen[SPIN_MAX_NODES];
    int todo[SPIN_MAX_NODES];
    memset(seen, 0, (size_t)(last + 1));
    int top = 0;
    todo[top++] = 0;
    seen[0] = 1;
    while (top > 0) {
        int i = todo[--top];
        uint32_t w = rd32(img + T + (uint32_t)i * 4u);
        uint32_t t = w >> 24;
        int s0 = -1, s1 = -1;
        if (t >= 0x14u && t <= 0x17u) {
            s0 = i + sext(w & 0x3FFFFFFu, 26);
        } else if (t == 0x54u || (t & 0x7Eu) == 0x34u) {
            s0 = i + sext((w >> 5) & 0x7FFFFu, 19);
            s1 = i + 1;
        } else if ((t & 0x7Eu) == 0x36u) {
            s0 = i + sext((w >> 5) & 0x3FFFu, 14);
            s1 = i + 1;
        } else {
            uint32_t u = w & 0xBFC00000u, s = w & 0xBFE00C00u;
            bool maybe_store = (u == 0xB9000000u || u == 0x39000000u || u == 0x79000000u ||
                                s == 0xB8000000u || s == 0x38000000u || s == 0x78000000u);
            bool stopped = false;
            if (!maybe_store) {
                for (int k = 0; k < 12; k++) {
                    if ((w & SPIN_STOP_PAIRS[k][0]) == SPIN_STOP_PAIRS[k][1]) { stopped = true; break; }
                }
            }
            if (!stopped) s0 = i + 1;
        }
        if (s0 == 0 || s1 == 0) return true;
        if (s0 > 0 && s0 <= last && !seen[s0]) { seen[s0] = 1; todo[top++] = s0; }
        if (s1 > 0 && s1 <= last && !seen[s1]) { seen[s1] = 1; todo[top++] = s1; }
    }
    return false;
}

static inline bool is_touched(const uint32_t *touched, size_t ntouched, uint32_t addr) {
    size_t lo = 0, hi = ntouched;
    while (lo < hi) {
        size_t mid = (lo + hi) >> 1;
        if (touched[mid] < addr) lo = mid + 1;
        else hi = mid;
    }
    return lo < ntouched && touched[lo] == addr;
}

static inline bool overlaps_data(const uint32_t *dblocks, size_t ndb, uint32_t T, uint32_t hi_end) {
    /* Any (s, e) with s < hi_end && T < e. dblocks sorted by s. */
    size_t lo = 0, hi = ndb;
    while (lo < hi) {
        size_t mid = (lo + hi) >> 1;
        if (dblocks[2 * mid + 1] <= T) lo = mid + 1;
        else hi = mid;
    }
    return lo < ndb && dblocks[2 * lo] < hi_end;
}

/* Walk state for spin_region1 */
typedef struct {
    uint8_t is_lock;
    uint8_t base;
    uint16_t ver;
    int32_t val;
} DeltaEnt;

typedef struct {
    const SpinNode *nodes;
    const uint8_t *in_R;
    uint32_t T;
    int last;
    uint8_t bad_back[SPIN_MAX_NODES];
    int paths;
    int steps;
    bool aborted;
} WalkCtx;

static void spin_walk(WalkCtx *ctx, int i, uint64_t onpath[3], const uint16_t ver_in[32],
                      const DeltaEnt *delta_in, int ndelta_in) {
    if (ctx->aborted) return;
    if (++ctx->steps > SPIN_STEPS_MAX) { ctx->aborted = true; return; }
    const SpinNode *n = &ctx->nodes[i];
    DeltaEnt delta[32];
    int ndelta = ndelta_in;
    if (ndelta > 0) memcpy(delta, delta_in, (size_t)ndelta * sizeof(DeltaEnt));

    if (n->kind == SK_RMW || n->kind == SK_ACQ || n->kind == SK_REL) {
        uint8_t is_lk = (n->kind != SK_RMW) ? 1u : 0u;
        uint8_t b = n->base;
        uint16_t v = ver_in[b];
        int found = -1;
        for (int d = 0; d < ndelta; d++) {
            if (delta[d].is_lock == is_lk && delta[d].base == b && delta[d].ver == v) { found = d; break; }
        }
        if (found < 0) {
            if (ndelta >= 32) { ctx->aborted = true; return; }
            found = ndelta++;
            delta[found] = (DeltaEnt){is_lk, b, v, 0};
        }
        delta[found].val += n->k;
        if (is_lk && (delta[found].val < 0 || delta[found].val > 1)) { ctx->aborted = true; return; }
    }

    uint16_t ver[32];
    const uint16_t *ver_next = ver_in;
    uint32_t gpr_defs = (uint32_t)(n->defs.rv & 0xFFFFFFFFULL);
    if (gpr_defs) {
        memcpy(ver, ver_in, sizeof(ver));
        while (gpr_defs) {
            unsigned r = (unsigned)__builtin_ctz(gpr_defs);
            ver[r]++;
            gpr_defs &= gpr_defs - 1u;
        }
        ver_next = ver;
    }

    for (uint8_t si = 0; si < n->nsucc; si++) {
        int32_t s = n->succ[si];
        if ((uint32_t)s == ctx->T) {
            if (++ctx->paths > SPIN_PATHS_MAX) { ctx->aborted = true; return; }
            for (int d = 0; d < ndelta; d++) {
                if (delta[d].val != 0) { ctx->bad_back[i] = 1; break; }
            }
        } else if (s > (int32_t)ctx->T && (uint32_t)(s - (int32_t)ctx->T) <= (uint32_t)ctx->last * 4u) {
            int j = (s - (int32_t)ctx->T) >> 2;
            if (ctx->in_R[j]) {
                if ((onpath[j >> 6] >> (j & 63)) & 1ULL) { ctx->aborted = true; return; }
                onpath[j >> 6] |= 1ULL << (j & 63);
                spin_walk(ctx, j, onpath, ver_next, delta, ndelta);
                onpath[j >> 6] &= ~(1ULL << (j & 63));
                if (ctx->aborted) return;
            }
        }
    }
}

/* Result codes for spin_region1_c: 0=None, 1=OK, 2=VARY (vary_out set), 3=FALLBACK */
static int spin_region1_c(const uint8_t *img, size_t img_len, uint32_t T, uint32_t hi,
                          const uint32_t *touched, size_t ntouched,
                          const uint8_t ban[SPIN_MAX_NODES], bool allow_stores, bool head_mode,
                          bool *used_store, uint8_t vary_out[SPIN_MAX_NODES], uint8_t valid_out[SPIN_MAX_NODES]) {
    int last = (int)((hi - T) >> 2);
    SpinNode nodes[SPIN_MAX_NODES];
    uint8_t state[SPIN_MAX_NODES]; /* 0=unvisited, 1=node, 2=bad */
    uint8_t back[SPIN_MAX_NODES];
    uint8_t inner_in[SPIN_MAX_NODES];
    uint32_t inner_extra[8];
    int n_inner_extra = 0;

    memset(state, 0, (size_t)(last + 1));
    memset(back, 0, (size_t)(last + 1));
    memset(inner_in, 0, (size_t)(last + 1));

    int todo[SPIN_MAX_NODES];
    int top = 0;
    todo[top++] = 0;
    bool has_back = false;

    while (top > 0) {
        int i = todo[--top];
        if (state[i] != 0) continue;
        if (ban[i]) { state[i] = 2; continue; }
        uint32_t a = T + (uint32_t)i * 4u;
        SpinNode n;
        memset(&n, 0, sizeof(n));
        uint32_t w0 = rd32(img + a);
        uint8_t rmw_base = 0; int32_t rmw_k = 0; RegMask rmw_defs = rm_empty();
        bool is_rmw = ((w0 & 0x3FE00000u) == 0x08400000u) && spin_match_rmw(img, a, hi, &rmw_base, &rmw_k, &rmw_defs);
        SpinLockMatch lk;
        memset(&lk, 0, sizeof(lk));
        if (!is_rmw) {
            lk = spin_match_lock(img, img_len, a);
            if (lk.kind != 0 && i == 0 && (lk.kind == SK_TST || !head_mode)) lk.kind = 0;
        }
        if (is_rmw) {
            n.kind = SK_RMW; n.base = rmw_base; n.k = rmw_k; n.pre = 0; n.total = 4;
            n.uses.rv = bit_xsp(rmw_base); n.defs = rmw_defs;
            n.nsucc = 1; n.succ[0] = (int32_t)(a + 16u);
        } else if (lk.kind != 0) {
            n.kind = lk.kind; n.base = lk.base; n.k = lk.k; n.pre = lk.pre; n.total = lk.total;
            n.uses = lk.uses; n.defs = lk.defs;
            n.nsucc = 1; n.succ[0] = (int32_t)(a + 4u * lk.after);
        } else {
            SpinInstInfo info = spin_decode_one(w0, a);
            if (info.kind == SK_UNKNOWN) return 3; /* fallback to Python+Capstone */
            if (info.kind == SK_STC) {
                if (allow_stores) {
                    if (used_store) *used_store = true;
                    n.kind = SK_STC; n.total = 1; n.uses = info.uses; n.defs = rm_empty();
                    n.nsucc = 1; n.succ[0] = (int32_t)(a + 4u);
                } else {
                    state[i] = 2; continue;
                }
            } else if (info.kind == SK_BAD) {
                state[i] = 2; continue;
            } else if (info.kind == SK_BR) {
                n.kind = SK_BR; n.total = 1; n.uses = info.uses; n.defs = info.defs;
                if (info.is_uncond_b) { n.nsucc = 1; n.succ[0] = info.br_target; }
                else { n.nsucc = 2; n.succ[0] = info.br_target; n.succ[1] = (int32_t)(a + 4u); }
            } else {
                n.kind = info.kind; n.is_load = info.is_load; n.total = 1;
                n.uses = info.uses; n.defs = info.defs;
                n.nsucc = 1; n.succ[0] = (int32_t)(a + 4u);
            }
        }
        /* Check spin_touched */
        bool hit_touched = false;
        for (int k = 0; k < n.total; k++) {
            uint32_t off = (uint32_t)((int64_t)a + (int64_t)(k - (int)n.pre) * 4);
            if (is_touched(touched, ntouched, off)) { hit_touched = true; break; }
        }
        if (hit_touched) { state[i] = 2; continue; }

        nodes[i] = n;
        state[i] = 1;
        if (n.kind == SK_RMW || n.kind == SK_ACQ || n.kind == SK_REL || n.kind == SK_TST) {
            for (int k = 0; k < n.total; k++) {
                int64_t ia = (int64_t)a + (int64_t)(k - (int)n.pre) * 4;
                if (ia == (int64_t)a) continue;
                if (ia >= (int64_t)T && ia <= (int64_t)hi) {
                    inner_in[(ia - (int64_t)T) >> 2] = 1;
                } else if (n_inner_extra < 8) {
                    inner_extra[n_inner_extra++] = (uint32_t)ia;
                }
            }
        }
        for (uint8_t si = 0; si < n.nsucc; si++) {
            int32_t s = n.succ[si];
            if ((uint32_t)s == T) { back[i] = 1; has_back = true; }
            else if (s > (int32_t)T && (uint32_t)s <= hi) {
                int j = (int)(((uint32_t)s - T) >> 2);
                if (state[j] == 0) todo[top++] = j;
            }
        }
    }

    if (!has_back) return 0;
    /* inner & nodes or any succ in inner */
    for (int i = 0; i <= last; i++) {
        if (state[i] != 1) continue;
        if (inner_in[i]) return 0;
        for (uint8_t si = 0; si < nodes[i].nsucc; si++) {
            int32_t s = nodes[i].succ[si];
            if (s >= (int32_t)T && (uint32_t)s <= hi && inner_in[((uint32_t)s - T) >> 2]) return 0;
            for (int e = 0; e < n_inner_extra; e++) if ((uint32_t)s == inner_extra[e]) return 0;
        }
    }

    /* Build reverse edges (parents) for prune() */
    uint8_t par_cnt[SPIN_MAX_NODES];
    uint8_t par_list[SPIN_MAX_NODES][SPIN_MAX_NODES]; /* only need parent indices; max small */
    memset(par_cnt, 0, (size_t)(last + 1));
    for (int i = 0; i <= last; i++) {
        if (state[i] != 1) continue;
        for (uint8_t si = 0; si < nodes[i].nsucc; si++) {
            int32_t s = nodes[i].succ[si];
            if (s > (int32_t)T && (uint32_t)s <= hi) {
                int j = (int)(((uint32_t)s - T) >> 2);
                if (state[j] == 1 && par_cnt[j] < SPIN_MAX_NODES) par_list[j][par_cnt[j]++] = (uint8_t)i;
            }
        }
    }

    uint8_t in_R[SPIN_MAX_NODES];
    memset(in_R, 0, (size_t)(last + 1));
    top = 0;
    for (int i = 0; i <= last; i++) { if (back[i]) { in_R[i] = 1; todo[top++] = i; } }
    while (top > 0) {
        int j = todo[--top];
        for (uint8_t p = 0; p < par_cnt[j]; p++) {
            int pi = par_list[j][p];
            if (!in_R[pi]) { in_R[pi] = 1; todo[top++] = pi; }
        }
    }

    /* Path walk */
    WalkCtx wctx;
    memset(&wctx, 0, sizeof(wctx));
    wctx.nodes = nodes; wctx.in_R = in_R; wctx.T = T; wctx.last = last;
    uint64_t onpath[3] = {1ULL, 0ULL, 0ULL};
    uint16_t ver0[32];
    memset(ver0, 0, sizeof(ver0));
    spin_walk(&wctx, 0, onpath, ver0, NULL, 0);
    if (wctx.aborted) return 0;

    uint8_t valid[SPIN_MAX_NODES];
    bool any_valid = false;
    for (int i = 0; i <= last; i++) {
        valid[i] = (back[i] && !wctx.bad_back[i]) ? 1u : 0u;
        if (valid[i]) any_valid = true;
    }
    if (!any_valid) return 0;

    /* Prune to valid back-edges */
    memset(in_R, 0, (size_t)(last + 1));
    top = 0;
    for (int i = 0; i <= last; i++) { if (valid[i]) { in_R[i] = 1; todo[top++] = i; } }
    while (top > 0) {
        int j = todo[--top];
        for (uint8_t p = 0; p < par_cnt[j]; p++) {
            int pi = par_list[j][p];
            if (!in_R[pi]) { in_R[pi] = 1; todo[top++] = pi; }
        }
    }

    /* Backward liveness fixed point */
    RegMask live[SPIN_MAX_NODES];
    memset(live, 0, (size_t)(last + 1) * sizeof(RegMask));
    bool more = true;
    while (more) {
        more = false;
        for (int i = last; i >= 0; i--) {
            if (!in_R[i]) continue;
            RegMask out = rm_empty();
            for (uint8_t si = 0; si < nodes[i].nsucc; si++) {
                int32_t s = nodes[i].succ[si];
                if ((uint32_t)s == T) {
                    if (valid[i]) out = rm_or(out, live[0]);
                } else if (s > (int32_t)T && (uint32_t)s <= hi) {
                    int j = (int)(((uint32_t)s - T) >> 2);
                    if (in_R[j]) out = rm_or(out, live[j]);
                }
            }
            RegMask nw = rm_or(nodes[i].uses, rm_sub(out, nodes[i].defs));
            if (!rm_eq(nw, live[i])) { live[i] = nw; more = true; }
        }
    }

    RegMask all_defs = rm_empty();
    int stc_cnt = 0;
    bool has_poll = false;
    for (int i = 0; i <= last; i++) {
        if (!in_R[i]) continue;
        all_defs = rm_or(all_defs, nodes[i].defs);
        if (nodes[i].kind == SK_STC) stc_cnt++;
        if (nodes[i].kind == SK_RMW || nodes[i].kind == SK_ACQ || nodes[i].kind == SK_REL ||
            nodes[i].kind == SK_TST || nodes[i].is_load) has_poll = true;
    }
    if (stc_cnt > 0 && !has_poll) return 0;

    bool any_vary = false;
    memset(vary_out, 0, (size_t)(last + 1));
    for (int i = 0; i <= last; i++) {
        if (in_R[i] && nodes[i].kind == SK_STC && rm_intersects(nodes[i].uses, all_defs)) {
            vary_out[i] = 1; any_vary = true;
        }
    }
    if (any_vary) return 2;
    if (stc_cnt > SPIN_STORES_MAX) return 0;
    if (rm_intersects(live[0], all_defs)) return 0;
    memcpy(valid_out, valid, (size_t)(last + 1));
    return 1;
}

static uint8_t spin_region_c(const uint8_t *img, size_t img_len, uint32_t T, uint32_t hi,
                             const uint32_t *touched, size_t ntouched,
                             const uint32_t *dblocks, size_t ndb) {
    if (hi < T || hi - T > SPIN_WIN || (size_t)hi + 4u > img_len) return 0;
    if (overlaps_data(dblocks, ndb, T, hi + 4u)) return 0;
    if (!spin_quick_c(img, T, hi)) return 0;

    SpinLockMatch lk0 = spin_match_lock(img, img_len, T);
    int n_modes = (lk0.kind == SK_ACQ || lk0.kind == SK_REL) ? 2 : 1;
    int last = (int)((hi - T) >> 2);

    for (int mi = 0; mi < n_modes; mi++) {
        bool head_mode = (mi == 0);
        uint8_t ban[SPIN_MAX_NODES], vary[SPIN_MAX_NODES], g_valid[SPIN_MAX_NODES], o_valid[SPIN_MAX_NODES];
        memset(ban, 0, sizeof(ban));
        bool used_store = false;
        int g_rc = 0;
        for (int iter = 0; iter < 8; iter++) {
            g_rc = spin_region1_c(img, img_len, T, hi, touched, ntouched, ban, true, head_mode, &used_store, vary, g_valid);
            if (g_rc == 3) return 2; /* fallback to Python */
            if (g_rc != 2) break;
            for (int i = 0; i <= last; i++) ban[i] |= vary[i];
        }
        int final_rc = g_rc;
        if (used_store) {
            uint8_t empty_ban[SPIN_MAX_NODES];
            memset(empty_ban, 0, sizeof(empty_ban));
            int o_rc = spin_region1_c(img, img_len, T, hi, touched, ntouched, empty_ban, false, head_mode, NULL, vary, o_valid);
            if (o_rc == 3) return 2;
            bool g_covers_o = true;
            if (g_rc == 1 && o_rc == 1) {
                for (int i = 0; i <= last; i++) if (o_valid[i] && !g_valid[i]) { g_covers_o = false; break; }
            }
            final_rc = (g_rc == 1 && (o_rc != 1 || g_covers_o)) ? 1 : (o_rc == 1 ? 1 : 0);
        }
        if (final_rc == 1) return 1;
    }
    return 0;
}

typedef struct {
    const uint8_t *img;
    size_t img_len;
    const uint32_t *heads_hi; /* pairs (T, hi) */
    size_t first, end;
    const uint32_t *touched; size_t ntouched;
    const uint32_t *dblocks; size_t ndb;
    uint8_t *status; /* 0=rejected, 1=accepted, 2=fallback */
} SpinJob;

static void *spin_worker(void *arg) {
    SpinJob *j = (SpinJob *)arg;
    for (size_t i = j->first; i < j->end; i++) {
        j->status[i] = spin_region_c(j->img, j->img_len, j->heads_hi[2 * i], j->heads_hi[2 * i + 1],
                                     j->touched, j->ntouched, j->dblocks, j->ndb);
    }
    return NULL;
}

int nx_spin_analyze(const uint8_t *img, size_t img_len,
                    const uint32_t *heads_hi, size_t n_heads,
                    const uint32_t *touched, size_t ntouched,
                    const uint32_t *dblocks, size_t ndb,
                    unsigned workers, uint8_t *out_status) {
    if (n_heads == 0) return 0;
    uint32_t nw = clamp_workers(workers, n_heads, 64);
    SpinJob *jobs = (SpinJob *)calloc(nw, sizeof(SpinJob));
    pthread_t *ths = (pthread_t *)calloc(nw, sizeof(pthread_t));
    if (!jobs || !ths) { free(jobs); free(ths); return -1; }
    uint32_t started = 0;
    for (uint32_t i = 0; i < nw; i++) {
        jobs[i] = (SpinJob){img, img_len, heads_hi, n_heads * i / nw, n_heads * (i + 1) / nw,
                            touched, ntouched, dblocks, ndb, out_status};
        if (i + 1 == nw) spin_worker(&jobs[i]);
        else if (pthread_create(&ths[started], NULL, spin_worker, &jobs[i]) == 0) started++;
        else spin_worker(&jobs[i]);
    }
    for (uint32_t i = 0; i < started; i++) pthread_join(ths[i], NULL);
    free(jobs); free(ths);
    return 0;
}

/* =========================================================================
 * 4. Hardened pure-C LZ4 block (with optional dictionary) & frame decoder
 * ========================================================================= */
int64_t nx_lz4_decompress_block(const uint8_t *src, size_t src_len,
                                uint8_t *dst, size_t dst_cap,
                                const uint8_t *dict, size_t dict_len) {
    const uint8_t *ip = src;
    const uint8_t *iend = src + src_len;
    uint8_t *op = dst;
    uint8_t *oend = dst + dst_cap;

    if (dict && dict_len > 65536u) {
        dict += dict_len - 65536u;
        dict_len = 65536u;
    }

    while (ip < iend) {
        uint8_t token = *ip++;
        size_t lit_len = (size_t)(token >> 4);
        if (lit_len == 15u) {
            uint8_t s;
            do {
                if (ip >= iend) return -1;
                s = *ip++;
                lit_len += s;
            } while (s == 255u);
        }
        if (lit_len > (size_t)(iend - ip)) return -1;
        if (lit_len > (size_t)(oend - op)) return -2;
        if (lit_len) {
            memcpy(op, ip, lit_len);
            ip += lit_len;
            op += lit_len;
        }
        if (ip >= iend) break; /* valid end of block */

        if ((size_t)(iend - ip) < 2u) return -1;
        size_t offset = (size_t)ip[0] | ((size_t)ip[1] << 8);
        ip += 2;
        if (offset == 0u) return -1;

        size_t match_len = (size_t)(token & 0x0Fu) + 4u;
        if ((token & 0x0Fu) == 15u) {
            uint8_t s;
            do {
                if (ip >= iend) return -1;
                s = *ip++;
                match_len += s;
            } while (s == 255u);
        }
        if (match_len > (size_t)(oend - op)) return -2;

        size_t produced = (size_t)(op - dst);
        if (offset <= produced) {
            const uint8_t *match = op - offset;
            if (offset >= match_len) {
                memcpy(op, match, match_len);
                op += match_len;
            } else if (offset == 1u) {
                memset(op, *match, match_len);
                op += match_len;
            } else {
                while (match_len--) *op++ = *match++;
            }
        } else {
            size_t from_dict = offset - produced;
            if (!dict || from_dict > dict_len) return -1;
            const uint8_t *dp = dict + (dict_len - from_dict);
            size_t take_dict = from_dict < match_len ? from_dict : match_len;
            memcpy(op, dp, take_dict);
            op += take_dict;
            size_t rem = match_len - take_dict;
            if (rem) {
                const uint8_t *match = dst;
                while (rem--) *op++ = *match++;
            }
        }
    }
    return (int64_t)(op - dst);
}

int nx_lz4_decompress_frame(const uint8_t *src, size_t src_len,
                            uint8_t **out_buf, size_t *out_len,
                            size_t *out_consumed,
                            size_t limit, size_t budget) {
    *out_buf = NULL; *out_len = 0;
    if (out_consumed) *out_consumed = 0;
    if (src_len < 7u) return -1;
    if (rd32(src) != 0x184D2204u) return -1;
    uint8_t flg = src[4], bd = src[5];
    if ((flg >> 6) != 1u) return -1;
    bool linked = (flg & 0x20u) == 0;
    bool b_cksum = (flg & 0x10u) != 0;
    bool has_size = (flg & 0x08u) != 0;
    bool c_cksum = (flg & 0x04u) != 0;
    bool has_dict = (flg & 0x01u) != 0;
    unsigned bmax_code = (bd >> 4) & 7u;
    size_t bmax = 0;
    if (bmax_code == 4u) bmax = 64u << 10;
    else if (bmax_code == 5u) bmax = 256u << 10;
    else if (bmax_code == 6u) bmax = 1u << 20;
    else if (bmax_code == 7u) bmax = 4u << 20;
    else return -1;

    size_t pos = 6u + (has_size ? 8u : 0u) + (has_dict ? 4u : 0u) + 1u;
    if (pos > src_len) return -1;
    uint64_t expected_size = 0;
    if (has_size) {
        memcpy(&expected_size, src + 6, 8);
        if (budget && expected_size > budget) return -3;
    }

    size_t cap = (has_size && expected_size > 0 && expected_size <= (64u << 20)) ? (size_t)expected_size : (bmax < (256u << 10) ? bmax : (256u << 10));
    if (limit && cap > limit + bmax) cap = limit + bmax;
    uint8_t *buf = (uint8_t *)malloc(cap ? cap : 1);
    if (!buf) return -4;
    size_t len = 0;

    while (pos + 4u <= src_len) {
        uint32_t raw_sz = rd32(src + pos);
        pos += 4u;
        if (raw_sz == 0u) {
            /* EndMark */
            if (c_cksum) pos += 4u;
            if (limit && pos > src_len) { free(buf); return -1; }
            *out_buf = buf; *out_len = len;
            if (out_consumed) *out_consumed = pos;
            return 0;
        }
        bool uncomp = (raw_sz & 0x80000000u) != 0;
        size_t csz = (size_t)(raw_sz & 0x7FFFFFFFu);
        if (csz > bmax || pos + csz > src_len) { free(buf); return -1; }
        size_t need = len + (uncomp ? csz : bmax);
        if (budget && uncomp && len + csz > budget) { free(buf); return -3; }
        if (need > cap) {
            size_t nc = cap ? cap * 2 : bmax;
            while (nc < need) nc *= 2;
            uint8_t *nb = (uint8_t *)realloc(buf, nc);
            if (!nb) { free(buf); return -4; }
            buf = nb; cap = nc;
        }
        if (uncomp) {
            memcpy(buf + len, src + pos, csz);
            len += csz;
        } else {
            const uint8_t *dict = (linked && len > 0) ? buf : NULL;
            size_t dlen = (linked && len > 0) ? len : 0;
            size_t room = bmax;
            if (budget && len + room > budget) room = budget > len ? budget - len : 0;
            int64_t dec = nx_lz4_decompress_block(src + pos, csz, buf + len, room, dict, dlen);
            if (dec < 0) { free(buf); return (dec == -2 && budget) ? -3 : -1; }
            len += (size_t)dec;
        }
        pos += csz + (b_cksum ? 4u : 0u);
        if (limit && len > limit) {
            *out_buf = buf; *out_len = limit;
            if (out_consumed) *out_consumed = 0;
            return 1; /* truncated at limit */
        }
    }
    free(buf);
    return -1;
}

/* =========================================================================
 * 5. Multi-threaded SIMD-friendly magic-signature scanner (shader_split.py)
 * ========================================================================= */
typedef struct {
    const uint8_t *buf;
    size_t buf_end;
    const uint8_t *needle;
    size_t nlen;
    size_t lo, hi; /* match starts in [lo, hi) */
    int first_only;
    int64_t first_hit;
    VecU64 hits;
    int err;
} MagicJob;

static void *magic_worker(void *arg) {
    MagicJob *j = (MagicJob *)arg;
    const uint8_t *buf = j->buf;
    const uint8_t *needle = j->needle;
    size_t nlen = j->nlen;
    uint8_t first_byte = needle[0];
    uint32_t needle4 = (nlen >= 4u) ? rd32(needle) : 0u;
    size_t pos = j->lo;
    size_t hi = j->hi;
    size_t max_start = j->buf_end >= nlen ? j->buf_end - nlen + 1u : 0u;
    if (hi > max_start) hi = max_start;

    j->first_hit = -1;
    while (pos < hi) {
        const uint8_t *p = (const uint8_t *)memchr(buf + pos, first_byte, hi - pos);
        if (!p) break;
        size_t at = (size_t)(p - buf);
        bool match = false;
        if (nlen == 4u) {
            match = (rd32(p) == needle4);
        } else if (nlen == 1u) {
            match = true;
        } else if (nlen >= 4u) {
            match = (rd32(p) == needle4) && (memcmp(p + 4, needle + 4, nlen - 4u) == 0);
        } else {
            match = (memcmp(p, needle, nlen) == 0);
        }
        if (match) {
            if (j->first_only) { j->first_hit = (int64_t)at; return NULL; }
            if (!vec_u64_push(&j->hits, (uint64_t)at)) { j->err = 1; return NULL; }
            pos = at + nlen; /* non-overlapping, matching re.finditer */
        } else {
            pos = at + 1u;
        }
    }
    return NULL;
}

int nx_scan_magic(const uint8_t *buf, size_t buf_len,
                  const uint8_t *needle, size_t nlen,
                  size_t start, size_t end, unsigned workers,
                  uint64_t **out_offs, size_t *out_count) {
    *out_offs = NULL; *out_count = 0;
    if (!buf || !needle || nlen == 0) return 0;
    if (end > buf_len) end = buf_len;
    if (start >= end || end - start < nlen) return 0;

    size_t span = end - start;
    uint32_t nw = clamp_workers(workers, span, 1u << 20);
    MagicJob *jobs = (MagicJob *)calloc(nw, sizeof(MagicJob));
    pthread_t *ths = (pthread_t *)calloc(nw, sizeof(pthread_t));
    if (!jobs || !ths) { free(jobs); free(ths); return -1; }
    uint32_t started = 0;
    for (uint32_t i = 0; i < nw; i++) {
        jobs[i].buf = buf; jobs[i].buf_end = end;
        jobs[i].needle = needle; jobs[i].nlen = nlen;
        jobs[i].lo = start + span * i / nw;
        jobs[i].hi = start + span * (i + 1) / nw;
        jobs[i].first_only = 0;
        if (i + 1 == nw) magic_worker(&jobs[i]);
        else if (pthread_create(&ths[started], NULL, magic_worker, &jobs[i]) == 0) started++;
        else magic_worker(&jobs[i]);
    }
    for (uint32_t i = 0; i < started; i++) pthread_join(ths[i], NULL);

    int err = 0; size_t sum = 0;
    for (uint32_t i = 0; i < nw; i++) { if (jobs[i].err) err = 1; sum += jobs[i].hits.len; }
    if (err) {
        for (uint32_t i = 0; i < nw; i++) free(jobs[i].hits.data);
        free(jobs); free(ths); return -1;
    }
    uint64_t *res = sum ? (uint64_t *)malloc(sum * sizeof(uint64_t)) : NULL;
    size_t pos = 0;
    uint64_t last_end = 0;
    for (uint32_t i = 0; i < nw; i++) {
        for (size_t k = 0; k < jobs[i].hits.len; k++) {
            uint64_t off = jobs[i].hits.data[k];
            if (pos == 0 || off >= last_end) {
                res[pos++] = off;
                last_end = off + nlen;
            }
        }
        free(jobs[i].hits.data);
    }
    *out_offs = res; *out_count = pos;
    free(jobs); free(ths);
    return 0;
}

int64_t nx_find_magic(const uint8_t *buf, size_t buf_len,
                      const uint8_t *needle, size_t nlen,
                      size_t start, size_t end, unsigned workers) {
    if (!buf || !needle || nlen == 0) return -1;
    if (end > buf_len) end = buf_len;
    if (start >= end || end - start < nlen) return -1;
    size_t span = end - start;
    uint32_t nw = clamp_workers(workers, span, 2u << 20);
    if (nw == 1) {
        MagicJob j = {buf, end, needle, nlen, start, end, 1, -1, {NULL, 0, 0}, 0};
        magic_worker(&j);
        return j.first_hit;
    }
    MagicJob *jobs = (MagicJob *)calloc(nw, sizeof(MagicJob));
    pthread_t *ths = (pthread_t *)calloc(nw, sizeof(pthread_t));
    if (!jobs || !ths) { free(jobs); free(ths); return -1; }
    uint32_t started = 0;
    for (uint32_t i = 0; i < nw; i++) {
        jobs[i].buf = buf; jobs[i].buf_end = end;
        jobs[i].needle = needle; jobs[i].nlen = nlen;
        jobs[i].lo = start + span * i / nw;
        jobs[i].hi = start + span * (i + 1) / nw;
        jobs[i].first_only = 1;
        if (i + 1 == nw) magic_worker(&jobs[i]);
        else if (pthread_create(&ths[started], NULL, magic_worker, &jobs[i]) == 0) started++;
        else magic_worker(&jobs[i]);
    }
    for (uint32_t i = 0; i < started; i++) pthread_join(ths[i], NULL);
    int64_t best = -1;
    for (uint32_t i = 0; i < nw; i++) {
        if (jobs[i].first_hit >= 0) { best = jobs[i].first_hit; break; }
    }
    free(jobs); free(ths);
    return best;
}

/* ============================================================================
 * Fast Yaz0 Decompressor (BotW / Mario 3D World / Nintendo SARC/BFRES .s* files)
 * Exact semantics matching shader_split.py yaz0():
 *   rc == 0: success (*out_buf malloc'd of size *out_len)
 *   rc == -1: truncated input (*out_err_pos = src_len, *out_err_val = decoded_so_far)
 *   rc == -2: back-reference before start (*out_err_pos = si, *out_err_val = dist - oi)
 *   rc == -3: invalid header / OOM
 * ============================================================================ */
int nx_yaz0_decompress(const uint8_t *src, size_t src_len,
                       uint8_t **out_buf, size_t *out_len,
                       size_t *out_err_pos, size_t *out_err_val) {
    *out_buf = NULL; *out_len = 0;
    if (out_err_pos) *out_err_pos = 0;
    if (out_err_val) *out_err_val = 0;
    if (!src || src_len < 16 || src[0] != 'Y' || src[1] != 'a' || src[2] != 'z' || src[3] != '0')
        return -3;
    uint32_t n = ((uint32_t)src[4] << 24) | ((uint32_t)src[5] << 16) |
                 ((uint32_t)src[6] << 8)  |  (uint32_t)src[7];
    uint8_t *dst = (uint8_t *)malloc(n ? (size_t)n : 1);
    if (!dst) return -3;

    size_t si = 16, oi = 0;
    while (oi < (size_t)n) {
        if (si >= src_len) {
            free(dst);
            if (out_err_pos) *out_err_pos = src_len;
            if (out_err_val) *out_err_val = oi;
            return -1;
        }
        uint8_t h = src[si++];
        if (h == 0xFF && si + 8 <= src_len && oi + 8 <= (size_t)n) {
            memcpy(dst + oi, src + si, 8);
            si += 8; oi += 8;
            continue;
        }
        for (int bit = 0; bit < 8 && oi < (size_t)n; bit++) {
            if (h & 0x80) {
                if (si >= src_len) {
                    free(dst);
                    if (out_err_pos) *out_err_pos = src_len;
                    if (out_err_val) *out_err_val = oi;
                    return -1;
                }
                dst[oi++] = src[si++];
            } else {
                if (si + 2 > src_len) {
                    free(dst);
                    if (out_err_pos) *out_err_pos = src_len;
                    if (out_err_val) *out_err_val = oi;
                    return -1;
                }
                uint8_t b1 = src[si], b2 = src[si + 1];
                si += 2;
                size_t dist = (size_t)(((b1 & 0x0Fu) << 8) | b2) + 1;
                size_t ln = (size_t)(b1 >> 4);
                if (ln) {
                    ln += 2;
                } else {
                    if (si >= src_len) {
                        free(dst);
                        if (out_err_pos) *out_err_pos = src_len;
                        if (out_err_val) *out_err_val = oi;
                        return -1;
                    }
                    ln = (size_t)src[si++] + 0x12;
                }
                if (dist > oi) {
                    free(dst);
                    if (out_err_pos) *out_err_pos = si;
                    if (out_err_val) *out_err_val = dist - oi;
                    return -2;
                }
                size_t rem = (size_t)n - oi;
                size_t cp = ln < rem ? ln : rem;
                if (dist >= cp) {
                    memcpy(dst + oi, dst + oi - dist, cp);
                } else if (dist == 1) {
                    memset(dst + oi, dst[oi - 1], cp);
                } else {
                    uint8_t *d = dst + oi;
                    const uint8_t *s = d - dist;
                    for (size_t k = 0; k < cp; k++) d[k] = s[k];
                }
                oi += cp;
            }
            h <<= 1;
        }
    }
    *out_buf = dst;
    *out_len = (size_t)n;
    return 0;
}

/* ============================================================================
 * Single-pass GEN_STREAMS scanner (zstd, LZ4 frame, zlib, gzip) with RFC-exact
 * zero-false-negative header pre-filtering to eliminate ~50-87% of false-positive
 * Python zlib/gzip/LZ4 exception churn on multi-GB texture archives.
 * ============================================================================ */
#if defined(__aarch64__)
#include <arm_neon.h>
#endif

int nx_scan_gen_streams(const uint8_t *buf, size_t buf_len,
                        size_t start, size_t end,
                        uint64_t **out_offs, size_t *out_count) {
    *out_offs = NULL; *out_count = 0;
    if (!buf || start >= end) return 0;
    if (end > buf_len) end = buf_len;
    VecU64 hits = {NULL, 0, 0};
    size_t i = start;
#if defined(__aarch64__)
    const uint8x16_t m78 = vdupq_n_u8(0x78);
    const uint8x16_t m28 = vdupq_n_u8(0x28);
    const uint8x16_t m04 = vdupq_n_u8(0x04);
    const uint8x16_t m1f = vdupq_n_u8(0x1F);
#endif
    while (i < end) {
#if defined(__aarch64__)
        while (i + 16 <= end) {
            uint8x16_t v = vld1q_u8(buf + i);
            uint8x16_t hit = vorrq_u8(vorrq_u8(vceqq_u8(v, m78), vceqq_u8(v, m28)),
                                      vorrq_u8(vceqq_u8(v, m04), vceqq_u8(v, m1f)));
            if (vmaxvq_u8(hit) == 0) { i += 16; continue; }
            break;
        }
        size_t chunk_end = (i + 16 <= end) ? (i + 16) : end;
#else
        size_t chunk_end = end;
#endif
        for (; i < chunk_end; i++) {
            uint8_t b0 = buf[i];
            if (b0 == 0x78) {
                if (i + 2 <= buf_len) {
                    uint8_t b1 = buf[i + 1];
                    if (b1 == 0x01 || b1 == 0x5E || b1 == 0x9C || b1 == 0xDA) {
                        /* RFC 1950/1951: FDICT=0 on all 4 headers, deflate starts at i+2. */
                        if (i + 3 <= buf_len) {
                            uint8_t b2 = buf[i + 2];
                            unsigned btype = (b2 >> 1) & 3u;
                            if (btype == 3u) continue;   /* reserved deflate block type: always zlib.error */
                            if (btype == 0u && i + 7 <= buf_len) {
                                uint16_t len  = (uint16_t)buf[i + 3] | ((uint16_t)buf[i + 4] << 8);
                                uint16_t nlen = (uint16_t)buf[i + 5] | ((uint16_t)buf[i + 6] << 8);
                                if ((uint16_t)(len ^ nlen) != 0xFFFFu) continue;   /* invalid stored block */
                            }
                        }
                        if (!vec_u64_push(&hits, (uint64_t)i)) { free(hits.data); return -1; }
                    }
                }
            } else if (b0 == 0x28) {
                if (i + 4 <= buf_len && buf[i + 1] == 0xB5 && buf[i + 2] == 0x2F && buf[i + 3] == 0xFD) {
                    if (!vec_u64_push(&hits, (uint64_t)i)) { free(hits.data); return -1; }
                }
            } else if (b0 == 0x04) {
                if (i + 4 <= buf_len && buf[i + 1] == 0x22 && buf[i + 2] == 0x4D && buf[i + 3] == 0x18) {
                    if (i + 5 <= buf_len && (buf[i + 4] & 0xC0u) != 0x40u) continue;   /* invalid LZ4 frame version */
                    if (!vec_u64_push(&hits, (uint64_t)i)) { free(hits.data); return -1; }
                }
            } else if (b0 == 0x1F) {
                if (i + 3 <= buf_len && buf[i + 1] == 0x8B && buf[i + 2] == 0x08) {
                    if (i + 4 <= buf_len && (buf[i + 3] & 0xE0u) != 0u) continue;   /* RFC 1952 reserved FLG bits */
                    if (!vec_u64_push(&hits, (uint64_t)i)) { free(hits.data); return -1; }
                }
            }
        }
    }
    *out_offs = hits.data;
    *out_count = hits.len;
    return 0;
}

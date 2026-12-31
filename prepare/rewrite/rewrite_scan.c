/* Read-only filters for patch_nso. The original site and region builders consume the
 * survivors in address order. Each invocation covers a bounded batch so Python
 * regains control between batches for SIGTERM and the packer's async interrupt. */
#include <ctype.h>
#include <errno.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    void *(*alloc)(size_t);
    void (*release)(void *, size_t);
    bool (*decode)(size_t, const uint8_t **, size_t *, uint64_t *, void *);
    int (*error)(size_t);
} Decoder;

static uint32_t word(const uint8_t *p) {
    uint32_t w;
    memcpy(&w, p, sizeof(w));   /* Android arm64 and the desktop build are little endian */
    return w;
}

static bool identifier(char c) { return isalnum((unsigned char)c) || c == '_'; }

static bool names18(const char *op) {
    for (const char *p = op; (p = strpbrk(p, "xw")); p++)
        if (p[1] == '1' && p[2] == '8' && !identifier(p[3]) &&
            (p == op || !identifier(p[-1]))) return true;
    return false;
}

/* Always-decodable base ISA words with no GPR operand numbered 18. All
 * remaining words use Capstone, including the reserved/unallocated forms. */
static bool ordinary(uint32_t w) {
    unsigned d = w & 31, n = w >> 5 & 31;
    if ((w & 0x7c000000) == 0x14000000 || (w & 0xff000010) == 0x54000000) return true;
    if ((w & 0x7c000000) == 0x34000000 || (w & 0x1f000000) == 0x10000000) return d != 18;
    if ((w & 0x1f800000) == 0x11000000 || (w & 0xbf800000) == 0xb9000000) return n != 18 && d != 18;
    if ((w & 0x7fe0ffe0) == 0x2a0003e0) return d != 18 && (w >> 16 & 31) != 18;
    return false;
}

/* A superset of the non-x18 words inspected by the Python scan. */
static bool scan_word(uint32_t w) {
    unsigned t = w >> 24;
    if (t == 0x16 || t == 0x17) return (w & 0x3ffffff) >= 0x4000000 - 128;
    if ((t & 0x7e) == 0x36) return (w >> 5 & 0x3fff) >= 0x4000 - 128;
    if ((t & 0x7e) == 0x34 || t == 0x54) return (w >> 5 & 0x7ffff) >= 0x80000 - 128;
    return t == 0xd4 || t == 0xd5 || (w & 0xffe0ffff) == 0xcb2063ff;
}

/* With no exclusive load, br x18 or possible x18 csel, a function has no
 * windows, register selects, dispatches or retries for the Python loop to find. */
bool rewrite_function(const uint8_t *p, const uint8_t *flags, size_t n, size_t select_bytes) {
    int window = 0;
    for (size_t i = 0; i + 4 <= n; i += 4) {
        unsigned flag = flags[i/4];
        if (flag == 128) return true;  /* unscanned data inside an unwind range */
        if (flag & 4) continue;       /* disasm_fn skips undecodable words */
        uint32_t w = word(p+i);
        if ((w & 0x3f400000) == 0x08400000) window = 17; /* EXCL_LD through optional cbz after the store */
        if ((flag & 1) && (window || (w & 0xfe000000) == 0xd6000000 ||
                          (i < select_bytes && (w & 0x7fe00c00) == 0x1a800000))) return true;
        if (window) window--;
    }
    return false;
}

typedef struct {
    const uint8_t *img;
    const int64_t *heads; /* pairs of (head, last back-edge), or NULL for an instruction scan */
    const uint32_t *stops; /* mask,value pairs from SPIN_STOP */
    size_t nstops, first, end, base, handle, operands;
    uint8_t *flags;
    const Decoder *cs;
    int error;
} Job;

static int displacement(uint32_t n, uint32_t sign) { return (int)(n ^ sign) - (int)sign; }

/* Any accepted region must execute its straight-line prefix. A GPR read
 * before its first definition there is live on entry. If the prefix also
 * writes it, spin_region1's live[T] & defs must reject the entire region.
 * Stop at other encodings or control flow; never use this to accept a head. */
static bool carried_prefix(const uint8_t *p, int words) {
    uint32_t defined = 0, live = 0;
    for (int i = 0; i < words; i++) {
        uint32_t w = word(p + 4*i);
        uint32_t d = 1u << (w & 31), n = 1u << (w >> 5 & 31), m = 1u << (w >> 16 & 31);
        uint32_t reads, writes;
        if ((w & 0x1f800000) == 0x11000000 || (w & 0x1f800000) == 0x12000000) {
            reads = n; writes = d;  /* add/sub immediate, and/or/eor immediate */
        } else if ((w & 0x1f000000) == 0x0b000000 || (w & 0x1f000000) == 0x0a000000) {
            reads = n | m; writes = d;  /* add/sub and logical register */
        } else if ((w & 0x1f800000) == 0x12800000 || (w & 0x1f000000) == 0x10000000) {
            reads = 0; writes = d;  /* move wide or adr/p; movk's additional read is unnecessary */
        } else if ((w & 0x3f000000) == 0x39000000 || (w & 0x3f200000) == 0x38000000) {
            unsigned opc = w >> 22 & 3;
            if ((w >> 30) == 3 && opc >= 2) break; /* prefetch */
            reads = n | (opc ? 0 : d);
            writes = opc ? d : 0;
            if ((w & 0x01000400) == 0x400) {
                /* Pre/post-index: model a possible base definition. The exact
                 * regs_access for this encoding decides whether it is written. */
                defined |= n;
            }
        } else break;
        live |= reads & ~defined;
        if (live & writes & 0x7fffffff) return true; /* exclude sp / zr */
        defined |= writes;
    }
    return false;
}

/* spin_quick's reachability over up to 129 words. Mark on enqueue, so the
 * stack has at most one entry per instruction even with crossing branches. */
static uint8_t spin_quick(const Job *j, int64_t head, int64_t hi) {
    /* 0 rejects, 1 passed the quick check, 2 needs the Python quick check. */
    if (head < 0 || hi > INT32_MAX || hi < head || hi - head > 512) return 2;
    if (carried_prefix(j->img + head, (hi-head)/4 + 1)) return false;
    unsigned char todo[129] = {0}, seen[129] = {1};
    int last = (hi - head) / 4, count = 1;
    while (count) {
        int i = todo[--count], next = i + 1;
        uint32_t w = word(j->img + (size_t)head + 4 * i), t = w >> 24;
        int branch = 0;
        if (t >= 0x14 && t <= 0x17) { branch = displacement(w & 0x3ffffff, 0x2000000); next = -1; }
        else if (t == 0x54 || (t & 0x7e) == 0x34) branch = displacement(w >> 5 & 0x7ffff, 0x40000);
        else if ((t & 0x7e) == 0x36) branch = displacement(w >> 5 & 0x3fff, 0x2000);
        else {
            uint32_t u = w & 0xbfc00000, s = w & 0xbfe00c00;
            if (!(u == 0xb9000000 || u == 0x39000000 || u == 0x79000000 ||
                  s == 0xb8000000 || s == 0x38000000 || s == 0x78000000)) {
                for (size_t k = 0; k < j->nstops; k++)
                    if ((w & j->stops[2*k]) == j->stops[2*k+1]) { next = -1; break; }
            }
            goto fallthrough;
        }
        int dest = i + branch;
        if (!dest) return true;
        if (dest > 0 && dest <= last && !seen[dest]) { seen[dest] = 1; todo[count++] = dest; }
fallthrough:
        if (next >= 0 && next <= last && !seen[next]) { seen[next] = 1; todo[count++] = next; }
    }
    return false;
}

static void *scan(void *arg) {
    Job *j = arg;
    if (j->heads) {
        for (size_t i = j->first; i < j->end; i++)
            j->flags[i] = spin_quick(j, j->heads[2*i], j->heads[2*i+1]);
        return NULL;
    }
    void *insn = j->cs->alloc(j->handle);
    if (!insn) { j->error = ENOMEM; return NULL; }
    for (size_t i = j->first; i < j->end; i++) {
        uint64_t address = j->base + 4*i;
        const uint8_t *p = j->img + address;
        uint32_t w = word(p);
        size_t len = 4;
        uint8_t flags = scan_word(w) ? 2 : 0;
        if (!ordinary(w)) {
            if (!j->cs->decode(j->handle, &p, &len, &address, insn)) {
                if (j->cs->error(j->handle)) { j->error = EIO; break; }
                flags |= 4;
            }
            else if (j->operands && names18((char *)insn + j->operands)) flags |= 1;
        }
        j->flags[i] = flags;
    }
    j->cs->release(insn, 1);
    return NULL;
}

int rewrite_scan(const uint8_t *img, size_t base, size_t count, uint8_t *flags,
                 const int64_t *heads, const uint32_t *stops, size_t nstops,
                 unsigned workers, const size_t *handles, const Decoder *cs, size_t operands) {
    Job *jobs = calloc(workers, sizeof(*jobs));
    pthread_t *threads = calloc(workers, sizeof(*threads));
    int error = 0;
    if (!jobs || !threads) { error = ENOMEM; goto finish; }
    unsigned started = 0;
    for (unsigned i = 0; i < workers; i++) {
        jobs[i] = (Job){img, heads, stops, nstops, count*i/workers, count*(i+1)/workers,
                        base, handles[i], operands, flags, cs, 0};
        if (i + 1 == workers) scan(&jobs[i]); /* calling thread is a worker */
        else if ((error = pthread_create(&threads[started], NULL, scan, &jobs[i]))) break;
        else started++;
    }
    for (unsigned i = 0; i < started; i++) pthread_join(threads[i], NULL);
    for (unsigned i = 0; i < workers; i++) if (jobs[i].error) error = jobs[i].error;
finish:
    free(threads);
    free(jobs);
    return error;
}

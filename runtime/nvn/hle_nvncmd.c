// NVN, one part: command buffers and the commands recorded into them
#include "hle_nvn_parts.h"

// Keep the page walk and its stack frame off the ordinary indexed draw path.
static __attribute__((noinline)) void sparse_buffer_need(uint64_t, uint64_t);
extern void vka_pool_need_virtual(const void *addr, uint64_t len, const char *why);   // vka_mem.c
// Room kept at the segment end after every record but the END: one JUMP. The END needs none (nothing follows it), and every other record is at least 16 bytes, so a JUMP
// only ever stands where a record was to go: linking never writes past the bytes the recording takes in one piece, which is what GetCommandMemoryUsed reports and games size
// command memory by. Tears of the Kingdom (GitHub issue #61) gives each model's prerecorded lists fixed slots of the size a recording of that list measured, slot k at
// base + size × k, and passes AddCommandMemory max(size, 512) (main+0xbb120). With 24 bytes kept for "a JUMP or an END", a 496-byte list's END did not fit in 512,
// went to a host segment, and the 16-byte JUMP at 488 reached 8 bytes into the next slot; recording that slot wrote its first record over the JUMP's target, and the
// replay jumped to 0x1000000003 (that CALL record's header) after 8 to 30 minutes of play
#define OP_RESERVE 16

NVN(nvnCommandBufferInitialize, NVNboolean, NVNcommandBuffer *c, NVNdevice *d) {
    memset(c, 0, sizeof(cmd_t)); CB(c)->magic = MAGIC('C', 'M', 'D', 'B'); CB(c)->dev = d; return 1;
}
NVN(nvnCommandBufferFinalize, void, NVNcommandBuffer *c) { CB(c)->magic = 0; }
NVN(nvnCommandBufferSetMemoryCallback, void, NVNcommandBuffer *c, PFNNVNCOMMANDBUFFERMEMORYCALLBACKPROC cb) { CB(c)->cb = cb; }
NVN(nvnCommandBufferGetMemoryCallback, PFNNVNCOMMANDBUFFERMEMORYCALLBACKPROC, const NVNcommandBuffer *c) { return ((const cmd_t *)c)->cb; }
NVN(nvnCommandBufferSetMemoryCallbackData, void, NVNcommandBuffer *c, void *d) { CB(c)->cb_data = d; }
NVN(nvnCommandBufferGetMemoryCallbackData, void *, const NVNcommandBuffer *c) { return ((const cmd_t *)c)->cb_data; }
static uint8_t *align8(uint8_t *p) { return (uint8_t *)(((uintptr_t)p + 7) & ~(uintptr_t)7); }
// Diagnostic DM_NVN_CMDSTAT=1: every 300 frames log one line of command recording usage -- how many bytes / records were recorded per frame, how large a command memory segment the game gives each time, how many out-of-memory callbacks per frame, how many host-supplied segments,
// and the count and bytes of each command type (to find "how much larger our records are than real-device commands"). Counts only; does not change recording / replay
static struct { int on; uint64_t bytes, recs, grants, grant_bytes, grant_min, grant_max, cbs, hostseg, op_n[OP_COUNT_], op_b[OP_COUNT_], frame0, waste; } g_cs = { .on = -1 };
static pthread_mutex_t g_cs_mu = PTHREAD_MUTEX_INITIALIZER;
static int cs_on(void) { if (g_cs.on < 0) g_cs.on = getenv("DM_NVN_CMDSTAT") != NULL; return g_cs.on; }
static void cs_op(uint32_t op, uint32_t size) { if (!cs_on() || op >= OP_COUNT_) return; pthread_mutex_lock(&g_cs_mu); g_cs.op_n[op]++; g_cs.op_b[op] += size; pthread_mutex_unlock(&g_cs_mu); }
void cs_dump(void) {   // Called once per frame (at present)
    if (!cs_on()) return; uint64_t f = dm_nvn_frame_count(); if (f - g_cs.frame0 < 300) return;
    pthread_mutex_lock(&g_cs_mu); double n = (double)(f - g_cs.frame0); char top[700]; int k = 0; uint8_t used[OP_COUNT_] = {0};
    for (int r = 0; r < 8; r++) { int bi = -1; for (int i = 0; i < OP_COUNT_; i++) if (!used[i] && g_cs.op_b[i] && (bi < 0 || g_cs.op_b[i] > g_cs.op_b[bi])) bi = i; if (bi < 0) break; used[bi] = 1;
        k += snprintf(top + k, sizeof top - k, " op %d: %.0f × %.0f bytes = %.1f KB;", bi, g_cs.op_n[bi] / n, (double)g_cs.op_b[bi] / (double)g_cs.op_n[bi], g_cs.op_b[bi] / n / 1024.0); }
    LOG("[nvn] command memory up to frame %llu: recorded per frame %.1f KB / %.0f records; segments from the game per frame %.2f, mean %.1f KB each (min %.1f / max %.1f); out-of-memory callbacks per frame %.2f; host-lent segments per frame %.3f; segment tails dropped on a switch per frame %.1f KB | per frame%s",
        (unsigned long long)f, g_cs.bytes / n / 1024.0, g_cs.recs / n, g_cs.grants / n, g_cs.grants ? g_cs.grant_bytes / (double)g_cs.grants / 1024.0 : 0, g_cs.grant_min / 1024.0, g_cs.grant_max / 1024.0, g_cs.cbs / n, g_cs.hostseg / n, g_cs.waste / n / 1024.0, top);
    int on = g_cs.on; memset(&g_cs, 0, sizeof g_cs); g_cs.on = on; g_cs.frame0 = f; pthread_mutex_unlock(&g_cs_mu);
}
static void put_hdr(uint8_t *p, uint32_t op, uint32_t size) { op_hdr h = {(uint16_t)op, 0, size}; memcpy(p, &h, sizeof h); if (op) cs_op(op, size); }
// New segment: if the recording in progress has records, write a JUMP at the end of the old segment to link it. A recording with none yet starts in the new segment
// (its first record is its handle), and the bytes at the old write position are not its own: after an END that took the last bytes there is no room there at all
static void cmd_new_segment(cmd_t *o, uint8_t *mem, size_t n) {
    uint8_t *start = align8(mem), *end = mem + n;
    if (o->recording == 1 && o->cur) { if (cs_on() && o->end > o->cur) { pthread_mutex_lock(&g_cs_mu); g_cs.waste += (uint64_t)(o->end - o->cur); pthread_mutex_unlock(&g_cs_mu); } put_hdr(o->cur, OP_JUMP, 16); memcpy(o->cur + 8, &start, 8);
        o->used += 16; }   // the JUMP also occupies guest memory of this recording: count it in used, so the game packing the next recording right behind by used does not overwrite it
    o->cur = start; o->end = end;
}
// Host-supplied segment when the game's own command memory runs out: when the game's out-of-memory callback cannot allocate from its command memory pool, it calls AddCommandMemory with an empty pool (p = NULL, n = 0)
// (opening the advanced stats page on the level 88 sorceress save: many list items in one frame, and the original implementation segfaulted here reading NULL+8). Our records are larger than real-device NVN commands, so the budget the game reserved for real-device usage is not necessarily enough,
// so this is not an error state of the game but something we must catch: provide a segment of host memory to keep recording. The segment is replayed in place at submit and reclaimed after being kept for 8 frames (submit is in the same frame as recording or the next one).
// (Do not use the whole game chunk as the range: SMBW sub-allocates many recordings out of one big chunk, and a later grant inside that chunk freed segments still in use.)
// Reclaim follows the game's command memory chunks, not a frame count: the game caches recorded command handles and CALLs them every frame until it re-records them itself (SMBW's object setup handles);
// once a handle was recorded into a host segment, the old "reclaim 8 frames after lending" rewrote the segment while the game still CALLed it (with overflow forced on the Mac, the replay read garbage commands: RGBA16F used as a depth format for a pipeline).
// A segment hangs off one recording through the JUMP at the end of its guest part: that recording occupies [BEGIN, end of JUMP) in guest memory, and the game only gives those bytes out again once they are dead
// (when it re-records that material in place; packing the next recording right behind by used never touches them, since used includes the JUMP). So a segment remembers that guest range and is reclaimed when the game gives out memory
// overlapping it; segments overflowing from a host segment keep the same range.
// The segment pool grows on demand (SMBW opening course: many small command buffers each overflow once per frame, and the old fixed 64 segments × 1 MB ran out within 8 frames); abort only beyond HOSTSEG_CAP in total.
// A segment is HOSTSEG_SZ, with two exceptions (hostseg_size): an empty pool with a length of at most HOSTSEG_SMALL outside a recording gets that much rounded up to HOSTSEG_SMALL
// (Super Mario Odyssey hands out many such 512-byte grants before recording; at 256 KB each, and with no recording to reclaim them by, they reached the cap entering the Wooded
// Kingdom), and a record larger than HOSTSEG_SZ gets a segment that holds it. A free segment is taken again only for a request of its own size; the cap counts every segment's bytes.
// An empty-pool grant outside a recording means the game's own allocator for command memory came back empty. On hardware a null pool cannot be written to, so a game only gets here
// when the host's records outgrew what it measured for them (Odyssey's "DisplayList" heap: docs/reference/memory.md, "Model heaps sized by the host's command record sizes").
// Those segments have no guest range to be reclaimed by, so they are not reclaimed; the cap's abort names the state, and the fix belongs in the record sizes
#define HOSTSEG_SZ (256u << 10)
#define HOSTSEG_SMALL (4u << 10)
#define HOSTSEG_CAP (1u << 30)
typedef struct { uint8_t *mem; size_t n; uint64_t frame; int busy; uintptr_t org_lo, org_hi; } hostseg_t;   // org: the guest range of the recording it hangs off (0 = unknown, never reclaimed)
static hostseg_t *g_hostseg;
static int g_nhostseg, g_caphostseg;
static uint64_t g_hostseg_bytes;
static pthread_mutex_t g_hostseg_mu = PTHREAD_MUTEX_INITIALIZER;
static size_t hostseg_size(const cmd_t *o, int empty_pool, size_t want) {
    if (empty_pool) return want && want <= HOSTSEG_SMALL && !o->recording ? HOSTSEG_SMALL : HOSTSEG_SZ;
    return want + 16 > HOSTSEG_SZ ? (want + 16 + 0xfff) & ~(size_t)0xfff : HOSTSEG_SZ;   // 16: room for the next JUMP (want holds OP_RESERVE already, this is slack for the alignment)
}
// Take a segment of n bytes: origin = the current recording's guest bytes [BEGIN, end of JUMP); if the write pointer is already in a host segment (overflowing again), keep that segment's origin
static uint8_t *hostseg_take(const cmd_t *o, size_t n) {
    static unsigned total; uint64_t f = dm_nvn_frame_count(); uint8_t *m = NULL;
    uintptr_t lo = 0, hi = 0, cur = o ? (uintptr_t)o->cur : 0;
    pthread_mutex_lock(&g_hostseg_mu);
    int in_seg = 0;   // by the segment's end too: a small segment can end where another one starts
    for (int i = 0; i < g_nhostseg && cur; i++) if (cur >= (uintptr_t)g_hostseg[i].mem && o->end == g_hostseg[i].mem + g_hostseg[i].n) { lo = g_hostseg[i].org_lo; hi = g_hostseg[i].org_hi; in_seg = 1; break; }
    if (!in_seg && o && o->recording && o->cur) { lo = o->recording == 1 && o->begin && (uintptr_t)o->begin <= cur ? (uintptr_t)o->begin : cur; hi = cur + 16; }
    for (int i = 0; i < g_nhostseg && !m; i++)
        if (!g_hostseg[i].busy && g_hostseg[i].n == n) { g_hostseg[i] = (hostseg_t){ g_hostseg[i].mem, n, f, 1, lo, hi }; m = g_hostseg[i].mem; }
    if (!m && g_hostseg_bytes + n <= HOSTSEG_CAP && (m = malloc(n))) {
        if (g_nhostseg == g_caphostseg) { g_caphostseg = g_caphostseg ? g_caphostseg * 2 : 64; g_hostseg = realloc(g_hostseg, sizeof *g_hostseg * (size_t)g_caphostseg); }
        g_hostseg[g_nhostseg++] = (hostseg_t){ m, n, f, 1, lo, hi }; g_hostseg_bytes += n;
    }
    unsigned t = ++total; int ns = g_nhostseg; uint64_t bytes = g_hostseg_bytes;
    pthread_mutex_unlock(&g_hostseg_mu);
    if (!m) die("NVN command memory: the game's pool is empty and host-lent segments reached %u MB without being reclaimed by the game's blocks", HOSTSEG_CAP >> 20);
    if (t == 1 || t % 1024 == 0) LOGQ(nvn, "[nvn] the game's command memory ran short, the host lends a segment of %zu KB (%u times so far, frame %llu, segment pool %d segments, %llu KB)", n >> 10, t, (unsigned long long)f, ns, (unsigned long long)(bytes >> 10));
    return m;
}
// Source bytes a recording keeps for a CPU staging upload (copy_keep, profile key tex_copy_staging). They have the lifetime of the record: like a host segment, each block remembers
// the guest range of the command memory its record is in (that segment's origin when the record is in a host segment) and dies when the game gives that range out again. A dead
// block is freed KEEP_GRACE frames later, as the encoder can still be replaying the last submission that used it. KEEP_CAP bounds the live bytes (blocks whose origin is unknown
// are never released); past it the copy reads the guest memory as before
#define KEEP_CAP (256u << 20)
#define KEEP_GRACE 3
typedef struct { uint8_t *mem; size_t n; uintptr_t lo, hi; uint64_t dead; } keep_t;   // dead: the frame it was released in + 1 (0 = live)
static keep_t *g_keepbuf;
static int g_nkeep, g_capkeep;
static uint64_t g_keep_bytes;
static void keep_sweep(uint64_t f) {   // caller holds g_hostseg_mu
    int k = 0;
    for (int i = 0; i < g_nkeep; i++) {
        if (g_keepbuf[i].dead && f >= g_keepbuf[i].dead + KEEP_GRACE) { free(g_keepbuf[i].mem); g_keep_bytes -= g_keepbuf[i].n; continue; }
        g_keepbuf[k++] = g_keepbuf[i];
    }
    g_nkeep = k;
}
// The guest range a record at [p, p + n) hangs off: its own bytes in the game's command memory, or the origin of the host segment it is in
static void keep_origin(const uint8_t *p, size_t n, uintptr_t *lo, uintptr_t *hi) {   // caller holds g_hostseg_mu
    *lo = (uintptr_t)p; *hi = (uintptr_t)p + n;
    for (int i = 0; i < g_nhostseg; i++)
        if (p >= g_hostseg[i].mem && p < g_hostseg[i].mem + g_hostseg[i].n) { *lo = g_hostseg[i].org_lo; *hi = g_hostseg[i].org_hi; return; }
}
// A block of n bytes kept for the record at [rec, rec + rec_n); NULL past KEEP_CAP
static uint8_t *keep_take(const uint8_t *rec, size_t rec_n, size_t n) {
    uint64_t f = dm_nvn_frame_count(); uint8_t *m = NULL; static int full;
    pthread_mutex_lock(&g_hostseg_mu);
    keep_sweep(f);
    if (g_keep_bytes + n <= KEEP_CAP && (m = malloc(n))) {
        if (g_nkeep == g_capkeep) { g_capkeep = g_capkeep ? g_capkeep * 2 : 64; g_keepbuf = realloc(g_keepbuf, sizeof *g_keepbuf * (size_t)g_capkeep); }
        uintptr_t lo, hi; keep_origin(rec, rec_n, &lo, &hi);
        g_keepbuf[g_nkeep++] = (keep_t){ m, n, lo, hi, 0 }; g_keep_bytes += n;
    }
    uint64_t live = g_keep_bytes; int nk = g_nkeep;
    pthread_mutex_unlock(&g_hostseg_mu);
    if (!m && !full++) LOG("[RED] NVN staging upload: the kept source bytes reached %llu MB in %d blocks without the game giving their command memory out again; this copy reads the guest memory, which the game may have reused", (unsigned long long)(live >> 20), nk);
    return m;
}
// The game gives out [lo, hi): segments whose recording's guest bytes overlap it are dead, reclaim them, and the kept bytes of records in that range
void hostseg_release(uintptr_t lo, uintptr_t hi) {
    uint64_t f = dm_nvn_frame_count();
    pthread_mutex_lock(&g_hostseg_mu);
    for (int i = 0; i < g_nhostseg; i++) if (g_hostseg[i].busy && g_hostseg[i].org_hi > lo && g_hostseg[i].org_lo < hi) g_hostseg[i].busy = 0;
    for (int i = 0; i < g_nkeep; i++) if (!g_keepbuf[i].dead && g_keepbuf[i].hi > lo && g_keepbuf[i].lo < hi) g_keepbuf[i].dead = f + 1;
    if (g_nkeep) keep_sweep(f);
    pthread_mutex_unlock(&g_hostseg_mu);
}
NVN(nvnCommandBufferAddCommandMemory, void, NVNcommandBuffer *c, const NVNmemoryPool *p, ptrdiff_t off, size_t n) {
    const pool_t *pl = (const pool_t *)p;
    // Real grants may be only 40/56 bytes (Borderlands 3). Keep their guest storage, so a recording that overflows has a guest origin for hostseg_release to reclaim its
    // segment by. The floor: once a recording has a record, a later segment change writes a 16-byte JUMP at the write position, after up to 7 bytes of alignment;
    // cmd_alloc_keep checks whether each full record fits (nxnative bf93977b takes a record header, 8 bytes: its segment chain is not written into the guest memory)
    if (!pl || n < 24) { if (cs_on()) { pthread_mutex_lock(&g_cs_mu); g_cs.hostseg++; pthread_mutex_unlock(&g_cs_mu); } size_t sz = hostseg_size(CB(c), !pl, n); cmd_new_segment(CB(c), hostseg_take(CB(c), sz), sz); return; }
    if (!pl->mem) { LOG("[RED] AddCommandMemory: pool has no CPU storage"); return; }
    hostseg_release((uintptr_t)(pl->mem + off), (uintptr_t)(pl->mem + off + n));
    dm_guest_write_prepare(pl->mem + off, n);
    if (cs_on()) { pthread_mutex_lock(&g_cs_mu); g_cs.grants++; g_cs.grant_bytes += n; if (!g_cs.grant_min || n < g_cs.grant_min) g_cs.grant_min = n; if (n > g_cs.grant_max) g_cs.grant_max = n; pthread_mutex_unlock(&g_cs_mu); }
    { static int cblog = -1; if (cblog < 0) cblog = getenv("DM_NVN_CBLOG") != NULL; static uint64_t ng; if (cblog && (++ng <= 60 || ng % 500 == 0)) LOG("[nvn] AddCommandMemory #%llu cmd=%p pool %p +%#lx length %#zx (recording %d)", (unsigned long long)ng, (void *)c, (const void *)pl, (long)off, n, CB(c)->recording); }
    cmd_new_segment(CB(c), pl->mem + off, n);
    CB(c)->used = 0;   // GetCommandMemoryUsed counts from the start of the memory the game last added, across recordings (see there)
}
NVN(nvnCommandBufferAddControlMemory, void, NVNcommandBuffer *c, void *m, size_t n) {
    cmd_t *o = CB(c);
    if (o->recording && o->ctl_link && o->ctl_base && m && o->ctl_size - o->ctl_used >= 16) {
        // The previous block keeps a link in its last reserved record.
        uint8_t *link = o->ctl_base + o->ctl_used;
        uint64_t next = (uintptr_t)m;
        dm_guest_write_prepare(link, 16);
        link[0] = 4;
        memcpy(link + 8, &next, 8);
    }
    o->ctl_link = 0;
    o->ctl_base = m;
    o->ctl_used = 0;
    CB(c)->ctl_size = n;
}

// Control records never consume the guest's command bytes. When refilling,
// leave room for a link and re-read the grant after the guest callback.
static uint8_t *control_record(cmd_t *o, size_t bytes) {
    if (!o->ctl_disabled && o->cb && (!o->ctl_base || o->ctl_size - o->ctl_used < bytes + 16))
        o->cb((NVNcommandBuffer *)o, NVN_COMMAND_BUFFER_MEMORY_EVENT_OUT_OF_CONTROL_MEMORY,
              256, o->cb_data);
    if (!o->ctl_base || o->ctl_size - o->ctl_used < bytes + (o->ctl_disabled ? 0 : 16)) return NULL;
    uint8_t *p = o->ctl_base + o->ctl_used;
    dm_guest_write_prepare(p, bytes);
    o->ctl_used += bytes;
    o->ctl_link = 1;
    return p;
}

// Keep the tracked write and its register saves off the default path.
// Vulkan manages per-invocation shader storage. Expose the requested range
// in the control record without borrowing the pool object for replay.
static __attribute__((noinline)) void record_shader_scratch(NVNcommandBuffer *c, const NVNmemoryPool *pool, ptrdiff_t off, size_t n) {
    uint8_t *p = control_record(CB(c), 16);
    if (!p) return;
    uint64_t addr = pool ? (uint64_t)(uintptr_t)((const pool_t *)pool)->mem + (uint64_t)off : 0;
    uint32_t bytes = (uint32_t)n;
    p[0] = 17;
    memcpy(p + 4, &bytes, 4);
    memcpy(p + 8, &addr, 8);
}
NVN(nvnCommandBufferSetShaderScratchMemory, void, NVNcommandBuffer *c, const NVNmemoryPool *pool, ptrdiff_t off, size_t n) {
    if (atomic_load_explicit(&g_control_records, memory_order_relaxed))
        record_shader_scratch(c, pool, off, n);
}

// A compute scheduling hint occupies a control record even when the host
// runs all submits on one queue. Keep the full value and the padding bytes.
// This does not change the Vulkan queue priority or insert a barrier.
static __attribute__((noinline)) void record_compute_priority(NVNcommandBuffer *c, uint32_t priority) {
    uint8_t *p = control_record(CB(c), 8);
    if (!p) return;
    p[0] = 107;
    memcpy(p + 4, &priority, 4);
}
NVN_NOPROTO(nvnCommandBufferSetComputeWorkloadPriority, void, NVNcommandBuffer *c, uint32_t priority) {
    if (atomic_load_explicit(&g_control_records, memory_order_relaxed))
        record_compute_priority(c, priority);
}

// Model the full six-TPC device. Multiply in single precision and match
// saturating FCVTZU. This hint only occupies guest control memory.
static __attribute__((noinline)) void record_resource_occupancy(NVNcommandBuffer *c, uint32_t target, float fraction) {
    float scaled = fraction * 6.0f;
    uint32_t count = !(scaled > 0) ? 0 : scaled >= 0x1p32f ? UINT32_MAX : (uint32_t)scaled;
    uint32_t word = 108 | (target << 8);
    uint8_t *p = control_record(CB(c), 8);
    if (!p) return;
    memcpy(p, &word, 4);
    memcpy(p + 4, &count, 4);
}
NVN_NOPROTO(nvnCommandBufferSetResourceOccupancy, void, NVNcommandBuffer *c, uint32_t target, float fraction) {
    if (target <= 1 && atomic_load_explicit(&g_control_records, memory_order_relaxed))
        record_resource_occupancy(c, target, fraction);
}
// A throwaway list whose allocator's data lies on the calling thread's stack is sized for NVN's own commands: on the console it never runs out, and the game leaves the function its
// callback would call empty (Super Smash Bros. Ultimate's Spirits). It gets the host's memory without being asked
static int scratch_list(const cmd_t *o) {
    uintptr_t here = (uintptr_t)__builtin_frame_address(0), data = (uintptr_t)o->cb_data;
    return o->cur && data > here && data - here < (64u << 10);
}
// Get space for one record and keep `keep` bytes after it (OP_RESERVE, 0 for the END); if not enough, call back into the game per the NVN convention to add command memory
static uint8_t *cmd_alloc_keep(cmd_t *o, uint32_t size, uint32_t keep) {
    size = (size + 7) & ~7u;
    for (int tries = 0; !o->cur || (size_t)(o->end - o->cur) < (size_t)size + keep; tries++) {
        // The game's callback cannot supply enough (newer-SDK games hand out small chunks sized for real-device commands, or disable the callback and manage memory themselves): continue recording in a host segment instead of aborting
        int use_host = !o->cb || tries == 2;
        int scratch = scratch_list(o); use_host |= o->cmd_disabled | scratch;
        if (use_host) {
            static int once; if (!once++) LOGQ(nvn, "[nvn] command memory: the game's callback did not add enough (cb=%p, need %u bytes), using a host-lent segment", (void *)o->cb, size + keep);
            size_t sz = scratch && size + keep + 16 <= HOSTSEG_SMALL ? HOSTSEG_SMALL : hostseg_size(o, 0, size + keep); cmd_new_segment(o, hostseg_take(o, sz), sz); break;
        }
        if (cs_on()) { pthread_mutex_lock(&g_cs_mu); g_cs.cbs++; pthread_mutex_unlock(&g_cs_mu); }
        { static int cblog = -1; if (cblog < 0) cblog = getenv("DM_NVN_CBLOG") != NULL; static uint64_t ncb;
          if (cblog && (++ncb <= 40 || ncb % 1000 == 0)) LOG("[nvn] command memory callback #%llu cmd=%p need %u (used in this segment %ld)", (unsigned long long)ncb, (void *)o, size + keep, o->cur && o->end ? (long)(o->cur - (o->end - 1)) : -1L); }
        o->cb((NVNcommandBuffer *)o, NVN_COMMAND_BUFFER_MEMORY_EVENT_OUT_OF_COMMAND_MEMORY, size + keep, o->cb_data);
    }
    if (cs_on()) { pthread_mutex_lock(&g_cs_mu); g_cs.bytes += size; g_cs.recs++; pthread_mutex_unlock(&g_cs_mu); }
    uint8_t *p = o->cur; o->cur += size; o->used += size; put_hdr(p, 0, size);
    if (o->recording == 2) { o->begin = p; o->recording = 1; }   // The recording's first record is its handle
    return p;
}
static uint8_t *cmd_alloc(cmd_t *o, uint32_t size) { return cmd_alloc_keep(o, size, OP_RESERVE); }
// A recording starts with its first command, as in NVN: no BEGIN record, so an empty recording takes only its END. Games size command memory by GetCommandMemoryUsed
// (nvn_obj.h draw_rec): Breath of the Wild sums one scratch recording per mesh and per shape and render pass into each model's prerecorded commands, and with an
// 8-byte BEGIN on each of several hundred recordings a model came out a 4 KB page over its resource size table entry
// A game that begins again without an end: what the first recording held belongs to no handle, so it is never drawn. Said once for a recording with commands and once for an empty one
// (one game does it every frame, and a line each time pushed the rest out of its log)
static void begin_again(const cmd_t *o) {
    static _Atomic int said[2];
    int lost = o->recording == 1;
    if (atomic_fetch_add(&said[lost], 1)) return;
    if (!lost) { LOGQ(nvn, "[nvn] BeginRecording re-entered with nothing recorded yet: nothing is lost"); return; }
    op_hdr h; memcpy(&h, o->begin, sizeof h);
    LOG("[RED] BeginRecording re-entered without EndRecording: the commands before it are not drawn (the first: op %u, %u bytes; %u bytes since AddCommandMemory; cmd=%p)", h.op, h.size, (unsigned)o->used, (const void *)o);
}
NVN(nvnCommandBufferBeginRecording, void, NVNcommandBuffer *c) {
    cmd_t *o = CB(c);
    if (o->recording) begin_again(o);
    o->line_width = 0;
    o->ctl_link = 0;
    o->recording = 2;   // 2: recording, no command yet (cmd_alloc sets begin)
}
NVN(nvnCommandBufferEndRecording, NVNcommandHandle, NVNcommandBuffer *c) {
    cmd_t *o = CB(c);
    uint8_t *p = cmd_alloc_keep(o, 8, 0); put_hdr(p, OP_END, 8);   // nothing follows: the END may take the segment's last bytes
    o->recording = 0;
    return (NVNcommandHandle)o->begin;
}
NVN(nvnCommandBufferIsRecording, NVNboolean, const NVNcommandBuffer *c) { return ((const cmd_t *)c)->recording != 0; }
NVN(nvnCommandBufferCopyCommands, void, NVNcommandBuffer *c, int n, const NVNcommandHandle *h) {
    if (n > 0) CB(c)->line_width = 0;   // A called list can change the queue's width.
    for (int i = 0; i < n; i++) { uint8_t *p = cmd_alloc(CB(c), 16); put_hdr(p, OP_CALL, 16); memcpy(p + 8, &h[i], 8); }
}
NVN(nvnCommandBufferSignalEvent, void, NVNcommandBuffer *c, const NVNevent *e, NVNeventSignalMode m, NVNeventSignalLocation loc, int flags, uint32_t v) {
    (void)loc; (void)flags;
    uint8_t *p = cmd_alloc(CB(c), 24); put_hdr(p, OP_SIGNAL_EVENT, 24);
    const ev_t *ev = (const ev_t *)e; volatile uint32_t *val = ev->val; uint32_t mm = m;
    memcpy(p + 8, &val, 8); memcpy(p + 16, &mm, 4); memcpy(p + 20, &v, 4);
}
// A fence recorded in a command buffer: the replay fences the sync with the submission that reaches this point (OP_FENCE_SYNC). Unreal Engine's NVN RHI fences its command buffers this way (Octopath Traveler 0); Pokémon Legends: Z-A fences once a frame this way and waits on it
NVN(nvnCommandBufferFenceSync, void, NVNcommandBuffer *c, NVNsync *s, NVNsyncCondition cond, int flags) {
    (void)cond; (void)flags;
    uint8_t *p = cmd_alloc(CB(c), 16); put_hdr(p, OP_FENCE_SYNC, 16); memcpy(p + 8, &s, 8);
}
// Type 17 (NVN2, not in this header): samples passed, counted while the GPU draws tile by tile. The driver resets it with the samples-passed register (sdk+0xc94dd4) and reports the
// tiled count of it, which is the same number here
static uint64_t counter_type(NVNcounterType t) { return (uint32_t)t == 17 ? NVN_COUNTER_TYPE_SAMPLES_PASSED : (uint64_t)t; }
NVN(nvnCommandBufferResetCounter, void, NVNcommandBuffer *c, NVNcounterType t) {
    uint8_t *p = cmd_alloc(CB(c), 16); put_hdr(p, OP_RESET_COUNTER, 16); uint64_t tt = counter_type(t); memcpy(p + 8, &tt, 8);
}
NVN(nvnCommandBufferReportCounter, void, NVNcommandBuffer *c, NVNcounterType t, NVNbufferAddress a) {
    shp_bind(SHK_REPORT, a, 16);
    uint8_t *p = cmd_alloc(CB(c), 24); put_hdr(p, OP_REPORT_COUNTER, 24); uint64_t tt = counter_type(t); memcpy(p + 8, &tt, 8); memcpy(p + 16, &a, 8);
}
NVN(nvnCommandBufferCopyBufferToBuffer, void, NVNcommandBuffer *c, NVNbufferAddress src, NVNbufferAddress dst, size_t n, int flags) {
    (void)flags; shp_bind(SHK_COPY, src, n); shp_bind(SHK_COPY, dst, n);
    uint8_t *p = cmd_alloc(CB(c), 32); put_hdr(p, OP_COPY_B2B, 32); uint64_t nn = n;
    memcpy(p + 8, &src, 8); memcpy(p + 16, &dst, 8); memcpy(p + 24, &nn, 8);
}
// uniform update: the data is copied into command memory at record time (NVN semantics: the caller may modify the original data after recording) and written into the buffer at submit
NVN(nvnCommandBufferUpdateUniformBuffer, void, NVNcommandBuffer *c, NVNbufferAddress buf, size_t bufsz, ptrdiff_t off, size_t n, const void *data) {
    (void)bufsz; shp_bind(SHK_UPDATE, buf + off, n);
    uint32_t sz = (uint32_t)(24 + n);
    uint8_t *p = cmd_alloc(CB(c), sz); put_hdr(p, OP_UPDATE_UB, (sz + 7) & ~7u);
    uint64_t dst = buf + off, nn = n; memcpy(p + 8, &dst, 8); memcpy(p + 16, &nn, 8); memcpy(p + 24, data, n);
}

// ---------- Render commands: parameters are recorded into command memory in the payload format of nvn_obj.h; for replay see vka_exec.c ----------
void *rec(NVNcommandBuffer *c, uint32_t op, size_t payload) {
    uint32_t sz = (uint32_t)((8 + payload + 7) & ~(size_t)7);
    uint8_t *p = cmd_alloc(CB(c), sz); put_hdr(p, op, sz);
    memset(p + 8, 0, sz - 8);
    return p + 8;
}
// A packed record (nvn_obj.h op_hdr): arg in its header, n bytes behind it
static void rec_packed(NVNcommandBuffer *c, uint32_t op, unsigned arg, const void *a, size_t n) {
    uint8_t *r = rec(c, op, n); uint16_t g = (uint16_t)(REC_PACKED | arg);
    memcpy(r - sizeof(op_hdr) + offsetof(op_hdr, arg), &g, 2); memcpy(r, a, n);
}
static void rec_packed_buf(NVNcommandBuffer *c, uint32_t op, unsigned arg, uint64_t addr, uint64_t size) { uint64_t w = addr | size << 48; rec_packed(c, op, arg, &w, 8); }
// Draws carry the indirect / multi-draw fields (ind onwards) only when they use them: a plain indexed draw record is 0x28 bytes instead of 0x40 (nvn_obj.h draw_rec)
// Consecutive multi-draw records share one count and one span. Place both at the first record.
static inline void bind_indirect(uint64_t ind, uint64_t cnt, int i, int n, int stride, int size) {
    if (n && stride == size) {
        if (i) return;
        size *= n;
    }
    shp_bind(SHK_IND, ind, size);
    if (!i) shp_bind(SHK_IND, cnt, 4);
}
static void rec_draw(NVNcommandBuffer *c, p_draw d) {
    bind_indirect(d.ind, d.mdi_cnt, d.mdi_i, d.mdi_n, d.mdi_stride, 16);
    p_draw_small s; size_t n = draw_small(&d, &s); if (n) { memcpy(rec(c, OP_DRAW, n), &s, n); return; }
    n = d.ind || d.mdi_cnt ? sizeof d : offsetof(p_draw, ind); memcpy(rec(c, OP_DRAW, n), &d, n);
}
static void sparse_index_need(uint64_t);
static int sparse_geometry_backed(uint64_t, uint64_t);
#if defined(DM_VK_GEOM_TRIAL) && DM_VK_GEOM_TRIAL
#if defined(DM_VK_SPARSE_GEOMETRY) && DM_VK_SPARSE_GEOMETRY
static int sparse_view_need(uint64_t, uint64_t);
#endif
#endif
static void rec_draw_idx(NVNcommandBuffer *c, p_draw_idx d) {
#if defined(DM_VK_GEOM_TRIAL) && DM_VK_GEOM_TRIAL
    if (d.ind && !d.mdi_i && (unsigned)d.itype <= 2) sparse_index_need(d.ibuf);
#endif
    shp_bind(SHK_IBUF, d.ibuf, d.ind || d.count <= 0 ? 0 : (uint64_t)d.count << (d.itype == 0 ? 0 : d.itype == 1 ? 1 : 2));
    p_draw_idx_small s; if (draw_idx_small(&d, &s)) { memcpy(rec(c, OP_DRAW_IDX, sizeof s), &s, sizeof s); return; }
    size_t n = offsetof(p_draw_idx, ind);
    if (d.ind || d.mdi_cnt) {
        bind_indirect(d.ind, d.mdi_cnt, d.mdi_i, d.mdi_n, d.mdi_stride, 20);
        n = sizeof d;
    }
    memcpy(rec(c, OP_DRAW_IDX, n), &d, n);
}
// NVN2 mesh draw: count task workgroups (or mesh workgroups when the program has no task shader) from first, with the bound program's task and mesh shaders. A draw like the
// others (it opens and joins render passes the same way); the Vulkan replay draws it with vkCmdDrawMeshTasksEXT (vka_draw.c). The signature is the game's calls' (switch2mac
// hle_nvn.c, MIT: x1 = 0, x2 = workgroups in Mario Kart World). Indirect draw: arguments (groupCountX, Y, Z) read from ind by GPU.
NVN_NOPROTO(nvnCommandBufferDrawMeshTasks, void, NVNcommandBuffer *c, int first, int count) { rec_draw(c, (p_draw){NVN_PRIM_MESH, first, count, 1, 0, 0}); }
NVN_NOPROTO(nvnCommandBufferDrawMeshTasksIndirect, void, NVNcommandBuffer *c, NVNbufferAddress ind) { rec_draw(c, (p_draw){NVN_PRIM_MESH, 0, 0, 1, 0, ind}); }
// Several of them: (records, draws, stride) and (records, address of the GPU's draw count, most draws, stride), a stride below 1 meaning records without a gap, 8 bytes each (the
// driver's code, sdk+0x6816e0, +0x6817e0, +0x680e20). Each is recorded as indirect draws; the count is applied on the GPU by the mesh emulation's setup pass, else on the CPU
static void rec_mesh_multi(NVNcommandBuffer *c, uint64_t ind, uint64_t cnt, int n, int stride, int d3) {
    enum { MESH_MULTI_MAX = 1024, MESH_RECORD = 8, MESH_RECORD_3D = 12 };
    if (stride < 1) stride = d3 ? MESH_RECORD_3D : MESH_RECORD;
    if (!ind || (ind | (unsigned)stride | cnt) & 3 || stride > 0xFFFF) { ONCE_LOG("[RED] mesh multi-draw of %d records at %#llx, stride %d, count at %#llx: not drawn", n, (unsigned long long)ind, stride, (unsigned long long)cnt); return; }
    if (n > MESH_MULTI_MAX) { ONCE_LOG("[RED] mesh multi-draw of up to %d draws: only the first %d are made", n, MESH_MULTI_MAX); n = MESH_MULTI_MAX; }
    for (int i = 0; i < n; i++) rec_draw(c, (p_draw){NVN_PRIM_MESH, 0, 0, d3 ? NVN_MESH_3D_IND : 1, 0, ind + (uint64_t)i * (uint64_t)stride, cnt, i, cnt ? (uint16_t)n : 0, cnt ? (uint16_t)stride : 0});
}
NVN_NOPROTO(nvnCommandBufferMultiDrawMeshTasksIndirect, void, NVNcommandBuffer *c, NVNbufferAddress ind, int n, ptrdiff_t stride) { rec_mesh_multi(c, ind, 0, n, (int)stride, 0); }
NVN_NOPROTO(nvnCommandBufferMultiDrawMeshTasksIndirectCount, void, NVNcommandBuffer *c, NVNbufferAddress ind, NVNbufferAddress cnt, int max, ptrdiff_t stride) { rec_mesh_multi(c, ind, cnt, max, (int)stride, 0); }
// In three dimensions x * y * z workgroups run, numbered from 0 in one row; the shaders find the three with the counts the driver leaves in c0 + DMSH_C0_MESH_GROUPS (its
// draw macro at sdk+0xc94734). Indirect records are {x, y, z}, 12 bytes
NVN_NOPROTO(nvnCommandBufferDrawMeshTasks3D, void, NVNcommandBuffer *c, int x, int y, int z) {
    enum { MESH_SIDE_MAX = 0x7FFF };   // (kept in 16 bits; the hardware's limit is below it)
    if (x <= 0 || y <= 0 || z <= 0) return;
    if (y > MESH_SIDE_MAX || z > MESH_SIDE_MAX || (int64_t)y * z > INT32_MAX / x) { ONCE_LOG("[RED] DrawMeshTasks3D of %d x %d x %d workgroups: too many, not drawn", x, y, z); return; }
    rec_draw(c, (p_draw){NVN_PRIM_MESH, 0, x * y * z, y | z << 16, 0, 0});
}
NVN_NOPROTO(nvnCommandBufferDrawMeshTasks3DIndirect, void, NVNcommandBuffer *c, NVNbufferAddress ind) { rec_draw(c, (p_draw){NVN_PRIM_MESH, 0, 0, NVN_MESH_3D_IND, 0, ind}); }
NVN_NOPROTO(nvnCommandBufferMultiDrawMeshTasks3DIndirect, void, NVNcommandBuffer *c, NVNbufferAddress ind, int n, ptrdiff_t stride) { rec_mesh_multi(c, ind, 0, n, (int)stride, 1); }
NVN_NOPROTO(nvnCommandBufferMultiDrawMeshTasks3DIndirectCount, void, NVNcommandBuffer *c, NVNbufferAddress ind, NVNbufferAddress cnt, int max, ptrdiff_t stride) { rec_mesh_multi(c, ind, cnt, max, (int)stride, 1); }
static void copy_view(view_t *dst, uint8_t *has, const NVNtextureView *v) { *has = v != NULL; if (v) *dst = *(const view_t *)v; }
const tex_t *tex_snap(void *rec_, size_t off, int k, const NVNtexture *t, uint64_t ra) {
    if (!t) return NULL;
    tex_t *s = (tex_t *)((uint8_t *)rec_ + off) + k;
    memcpy(s, t, sizeof *s);
    // The object is invalid at record time (Unity finalizes and re-initializes the same render target object between recording and submitting): keep the object pointer as before and read it at submit, when it is usually valid again; replay still checks the magic
    if (s->magic != MAGIC('T', 'E', 'X', 0)) {
        static int red;
        if (red++ < 4) {   // the first 4 log the call site and the start of the object, to tell what the game passed
            module_t *m = module_of((void *)ra); const uint64_t *q = (const uint64_t *)t;
            LOG("[RED] texture object invalid while recording (uninitialized or already finalized): %p index %d, call site %s+%#llx, object start %llx %llx %llx %llx %llx %llx; read again at submit", (const void *)t, k,
                m ? m->name : "?", m ? (unsigned long long)(ra - (uint64_t)m->base) : (unsigned long long)ra,
                (unsigned long long)q[0], (unsigned long long)q[1], (unsigned long long)q[2], (unsigned long long)q[3], (unsigned long long)q[4], (unsigned long long)q[5]);
        }
        return (const tex_t *)t;
    }
    return s;
}
NVN(nvnCommandBufferSetRenderTargets, void, NVNcommandBuffer *c, int n, const NVNtexture *const *ct, const NVNtextureView *const *cv,
    const NVNtexture *dt, const NVNtextureView *dv) {
    if (n < 0 || n > 8) { LOG("[RED] SetRenderTargets count %d", n); n = n < 0 ? 0 : 8; }
    p_set_rt *r = REC_SNAP(c, OP_SET_RT, p_set_rt, n + 1); r->n = n;
    for (int i = 0; i < n; i++) { r->color[i] = ct ? tex_snap(r, SNAP_OFF(p_set_rt), i, ct[i], (uint64_t)__builtin_return_address(0)) : NULL; copy_view(&r->cview[i], &r->has_cview[i], cv ? cv[i] : NULL); }
    r->depth = tex_snap(r, SNAP_OFF(p_set_rt), n, dt, (uint64_t)__builtin_return_address(0)); copy_view(&r->dview, &r->has_dview, dv);
}
NVN(nvnCommandBufferClearColor, void, NVNcommandBuffer *c, int index, const float *rgba, int mask) {
    p_clear_color *r = REC(c, OP_CLEAR_COLOR, p_clear_color); r->index = index; r->mask = mask; memcpy(r->rgba, rgba, 16);
}
// Keep integer IDs and sentinels exact without growing the command stream.
static void clear_integer(NVNcommandBuffer *c, int index, const void *rgba, int mask, int sint) {
    if (atomic_load_explicit(&g_integer_clears, memory_order_relaxed)) {
        p_clear_color *r = rec(c, sint ? OP_CLEAR_COLOR_I : OP_CLEAR_COLOR_UI, sizeof *r);
        r->index = index; r->mask = mask;
        memcpy(r->rgba, rgba, sizeof r->rgba);
        return;
    }
    float f[4];
    for (int i = 0; i < 4; i++) f[i] = sint ? (float)((const int *)rgba)[i] : (float)((const uint32_t *)rgba)[i];
    p_clear_color *r = rec(c, OP_CLEAR_COLOR, sizeof *r);
    r->index = index; r->mask = mask; memcpy(r->rgba, f, sizeof f);
}
NVN(nvnCommandBufferClearColori, void, NVNcommandBuffer *c, int index, const int *rgba, int mask) {
    clear_integer(c, index, rgba, mask, 1);
}
NVN(nvnCommandBufferClearColorui, void, NVNcommandBuffer *c, int index, const uint32_t *rgba, int mask) {
    clear_integer(c, index, rgba, mask, 0);
}
NVN(nvnCommandBufferClearDepthStencil, void, NVNcommandBuffer *c, float depth, uint32_t dmask, int stencil, int smask) {
    p_clear_ds *r = REC(c, OP_CLEAR_DS, p_clear_ds); *r = (p_clear_ds){depth, (int)B(dmask), stencil, smask};
}
NVN(nvnCommandBufferSetViewports, void, NVNcommandBuffer *c, int first, int n, const float *v) {
    if ((unsigned)first > 16 || (unsigned)n > 16u - (unsigned)first) { LOG("[RED] SetViewports first=%d n=%d", first, n); return; }
    p_viewports *r = REC(c, OP_VIEWPORTS, p_viewports); r->first = first; r->n = n;
    for (int i = 0; i < n; i++) memcpy(r->v[i], v + 4 * i, 16);
    r->origin = (int32_t)((dev_t_ *)CB(c)->dev)->origin + 1;   // the window origin the viewport was set for, not the device's when the queue replays it
}
NVN(nvnCommandBufferSetScissor, void, NVNcommandBuffer *c, int x, int y, int w, int h) { *REC(c, OP_SCISSOR, p_scissor) = (p_scissor){x, y, w, h}; }
NVN(nvnCommandBufferSetDepthRange, void, NVNcommandBuffer *c, float n, float f) { *REC(c, OP_DEPTH_RANGE, p_depth_range) = (p_depth_range){n, f}; }
__attribute__((weak)) void mtl_prog_bound(const prog_t *p) { (void)p; }
NVN(nvnCommandBufferBindProgram, void, NVNcommandBuffer *c, const NVNprogram *p, int stages) {
    enum { COMPUTE_TASK_MESH = 0xe0 };   // (the stage bits, as vka_draw.c reads them)
    if (p && stages & COMPUTE_TASK_MESH) mtl_prog_bound((const prog_t *)p);
    *REC(c, OP_BIND_PROGRAM, p_bind_program) = (p_bind_program){prog_copy_get((const prog_t *)p), stages};   // a copy: the game may finalize p before the replay reads the record
}
// Only reserve the state's own bytes (nvn_obj.h p_bind_state).
static uint8_t *new_bind_state(NVNcommandBuffer *c, int kind, size_t n) {
    p_bind_state *r = rec(c, OP_BIND_STATE, offsetof(p_bind_state, bytes) + n);
    r->kind = kind;
    return r->bytes;
}
static void bind_state(NVNcommandBuffer *c, int kind, const void *st, size_t n) {
    memcpy(new_bind_state(c, kind, n), st, n);
}
NVN(nvnCommandBufferBindBlendState, void, NVNcommandBuffer *c, const NVNblendState *st) { bind_state(c, 0, st, sizeof(blend_st)); }
NVN(nvnCommandBufferBindColorState, void, NVNcommandBuffer *c, const NVNcolorState *st) { bind_state(c, 1, st, sizeof(color_st)); }
NVN(nvnCommandBufferBindChannelMaskState, void, NVNcommandBuffer *c, const NVNchannelMaskState *st) { bind_state(c, 2, st, sizeof(chmask_st)); }
_Static_assert(offsetof(ms_obj, locations) == 4, "sample location offset");
NVN(nvnCommandBufferBindMultisampleState, void, NVNcommandBuffer *c, const NVNmultisampleState *st) {
    const ms_obj *m = (const ms_obj *)st;
    if (m->sl_en && m->sl_grid) ONCE_LOG("[RED] multisample state with sample positions that differ from pixel to pixel: not applied, the driver's standard positions are used");
    size_t size = m->sl_en ? sizeof(ms_pos_st) : sizeof(ms_st);
    if (m->raster_samples > (m->samples ? m->samples : 1)) ONCE_LOG("[RED] multisample state with %d raster samples for %d colour samples: drawn with the colour samples alone", m->raster_samples, m->samples);
    ms_st *r = (ms_st *)new_bind_state(c, 3, size);
    *r = (ms_st){m->enable, m->samples, m->a2c, m->a2c_dither, m->raster_samples,
                 m->cov_mod, m->cov2color_en, m->cov2color_out, m->sl_en, m->sl_grid};
    if (size > sizeof(ms_st)) memcpy(((ms_pos_st *)r)->pos, m->locations, NVN_SAMPLE_POS);
}
NVN(nvnCommandBufferBindPolygonState, void, NVNcommandBuffer *c, const NVNpolygonState *st) { bind_state(c, 4, st, sizeof(poly_st)); }
NVN(nvnCommandBufferBindDepthStencilState, void, NVNcommandBuffer *c, const NVNdepthStencilState *st) { bind_state(c, 5, st, sizeof(ds_st)); }
NVN(nvnCommandBufferBindVertexAttribState, void, NVNcommandBuffer *c, int n, const NVNvertexAttribState *st) {
    // NVN2 has 32 attributes (the X1 16): Fast Fusion binds all 32 with every state; dropping the bind left its draws with no vertex formats (a black frame on Vulkan)
    if (n < 0 || n > 32) { LOG("[RED] BindVertexAttribState n=%d", n); return; }
    rec_packed(c, OP_BIND_VATTR, (unsigned)n, st, 4 * (size_t)n);
}
NVN(nvnCommandBufferBindVertexStreamState, void, NVNcommandBuffer *c, int n, const NVNvertexStreamState *st) {
    if (n < 0 || n > 16) { LOG("[RED] BindVertexStreamState n=%d", n); return; }
    const vs_st *v = (const vs_st *)st; int small = 1; for (int i = 0; i < n; i++) if (v[i].stride > UINT16_MAX || v[i].divisor > UINT16_MAX) small = 0;
    if (small) {
        uint16_t e[32]; for (int i = 0; i < n; i++) { e[2 * i] = (uint16_t)v[i].stride; e[2 * i + 1] = (uint16_t)v[i].divisor; }
        rec_packed(c, OP_BIND_VSTREAM, (unsigned)n, e, 4 * (size_t)n);
        return;
    }
    p_bind_vstream *r = RECN(c, OP_BIND_VSTREAM, p_bind_vstream, st, n); r->first = 0; r->n = n; memcpy(r->st, st, 8 * n);
}
NVN(nvnCommandBufferBindVertexBuffers, void, NVNcommandBuffer *c, int first, int n, const NVNbufferRange *rg) {
    // NVN has 16 streams. Mario Tennis Fever clears 32 before each model (first = 16 to 31 with a null range, thousands of times a run): nothing can read those, so only a real range past the limit is wrong
    if (first >= 16 && n == 1 && !rg[0].address && !rg[0].size) return;
    if (n < 0 || first + n > 16) { static int red; if (red++ < 8) LOG("[RED] BindVertexBuffers first=%d n=%d", first, n); return; }
    for (int i = 0; i < n; i++) shp_bind(SHK_VBUF, rg[i].address, rg[i].size);
#if defined(DM_VK_GEOM_TRIAL) && DM_VK_GEOM_TRIAL
    // Vertex fetch can use a complete bounded split. Do not request isolated pages.
    for (int i = 0; i < n; i++) {
        uint64_t a = rg[i].address, bytes = rg[i].size;
        if (!a || !bytes || a > UINT64_MAX - bytes ||
            a < atomic_load_explicit(&g_vp_lo, memory_order_relaxed) ||
            a >= atomic_load_explicit(&g_vp_hi, memory_order_relaxed)) continue;
        uint64_t pages = sparse_gen(), fin = pool_fin();
#if defined(DM_VK_SPARSE_GEOMETRY) && DM_VK_SPARSE_GEOMETRY
        if (bytes > NVN_INDEX_GATHER_BYTES && sparse_view_need(a, bytes)) continue;
#endif
        if (bytes <= nvn_sparse_index_remaining(a) && sparse_geometry_backed(a, bytes) &&
            pages == sparse_gen() && fin == pool_fin()) sparse_buffer_need(a, bytes);
    }
#endif
    if (n == 1 && (unsigned)first < 16 && rec_packs(rg[0].address, rg[0].size, VBUF1_SIZE_BITS)) {
        rec_packed_buf(c, OP_BIND_VBUF1, (unsigned)first | (unsigned)(rg[0].size >> 16) << 4, rg[0].address, rg[0].size); return;
    }
    if (n == 1 && (unsigned)first < 16 && rg[0].size <= UINT32_MAX) {
        *REC(c, OP_BIND_VBUF1, p_bind_vbuf1) = (p_bind_vbuf1){(uint32_t)first, (uint32_t)rg[0].size, rg[0].address}; return;
    }
    p_bind_vbuf *r = RECN(c, OP_BIND_VBUF, p_bind_vbuf, r, n); r->first = first; r->n = n; memcpy(r->r, rg, sizeof *rg * n);
}
#define BUF_ARG(st, i, n) ((unsigned)(st) | (unsigned)(i) << 3 | (unsigned)((n) >> 16) << 7)
NVN(nvnCommandBufferBindUniformBuffer, void, NVNcommandBuffer *c, NVNshaderStage st, int i, NVNbufferAddress a, size_t n) {
    shp_bind(SHK_UBO, a, n);
    if ((unsigned)st < 6 && (unsigned)i < 16 && rec_packs(a, n, BUF_SIZE_BITS)) { rec_packed_buf(c, OP_BIND_UBO_SMALL, BUF_ARG(st, i, n), a, n); return; }
    if ((unsigned)st < 6 && (unsigned)i < 16 && n <= UINT32_MAX) {
        *REC(c, OP_BIND_UBO_SMALL, p_bind_ubo_small) = (p_bind_ubo_small){(uint16_t)st, (uint16_t)i, (uint32_t)n, a}; return;
    }
    *REC(c, OP_BIND_UBO, p_bind_buf) = (p_bind_buf){st, i, a, n};
}
NVN(nvnCommandBufferBindUniformBuffers, void, NVNcommandBuffer *c, NVNshaderStage st, int first, int n, const NVNbufferRange *rg) {
    for (int i = 0; i < n; i++) h_nvnCommandBufferBindUniformBuffer(c, st, first + i, rg[i].address, rg[i].size);
}
static void rec_ssbo(NVNcommandBuffer *c, int st, int i, uint64_t a, uint64_t n) {
    if ((unsigned)st > 7) return;   // no such stage: the replay binds nothing there, and its bits would read as a short record's mark
    if ((unsigned)st < 6 && (unsigned)i < 16 && rec_packs(a, n, BUF_SIZE_BITS)) { rec_packed_buf(c, OP_BIND_SSBO, BUF_ARG(st, i, n), a, n); return; }
    if ((unsigned)st < 6 && (unsigned)i < 16 && n <= UINT32_MAX) *(p_bind_ubo_small *)rec(c, OP_BIND_SSBO, sizeof(p_bind_ubo_small)) = (p_bind_ubo_small){(uint16_t)(st | BIND_SSBO_SMALL), (uint16_t)i, (uint32_t)n, a};
    else *REC(c, OP_BIND_SSBO, p_bind_buf) = (p_bind_buf){st, i, a, n};
}
static void ssbo_slot_check(int st, int i) {   // the replay keeps 16 storage buffer slots a stage (NVN's limit); a higher one is not bound
    if (i >= 16) { static int n; if (n++ < 8) LOG("[RED] storage buffer bound at slot %d of stage %d: the host keeps 16 a stage, the bind is dropped", i, st); }
}
NVN(nvnCommandBufferBindStorageBuffer, void, NVNcommandBuffer *c, NVNshaderStage st, int i, NVNbufferAddress a, size_t n) {
    ssbo_slot_check(st, i); shp_bind(SHK_SSBO, a, n);
    rec_ssbo(c, st, i, a, n);
}
NVN(nvnCommandBufferBindStorageBuffers, void, NVNcommandBuffer *c, NVNshaderStage st, int first, int n, const NVNbufferRange *rg) {
    for (int i = 0; i < n; i++) { ssbo_slot_check(st, first + i); shp_bind(SHK_SSBO, rg[i].address, rg[i].size); rec_ssbo(c, st, first + i, rg[i].address, rg[i].size); }
}
static void record_deferred_ranges(NVNcommandBuffer *c, NVNshaderStage st, int first, int n, const NVNbufferRange *src, int storage) {
    if (!src || (unsigned)st >= VKA_NSTAGE || n <= 0 || n > 16 || first < 0 || first > 16 - n) return;
    p_deferred_ranges *r = RECN(c, OP_BIND_RANGES, p_deferred_ranges, range, n);
    r->stage = st; r->first = first; r->n = n; r->storage = storage;
    r->src = (uintptr_t)src;
    memset(r->range, 0, n * sizeof r->range[0]);
}
NVN_NOPROTO(nvnCommandBufferBindUniformBuffersDeferred, void, NVNcommandBuffer *c, NVNshaderStage st, int first, int n, const NVNbufferRange *src) {
    record_deferred_ranges(c, st, first, n, src, 0);
}
NVN_NOPROTO(nvnCommandBufferBindStorageBuffersDeferred, void, NVNcommandBuffer *c, NVNshaderStage st, int first, int n, const NVNbufferRange *src) {
    record_deferred_ranges(c, st, first, n, src, 1);
}
static p_bind_handles *bind_handles(NVNcommandBuffer *c, int op, int st, int first, int n, const uint64_t *h) {
    if (n < 0 || n > 128) { LOG("[RED] bind handle count %d", n); return NULL; }
    for (; n > 32; first += 32, h += 32, n -= 32) bind_handles(c, op, st, first, 32, h);   // (a record holds 32)
    p_bind_handles *r = RECN(c, op, p_bind_handles, h, n); r->stage = st; r->first = first; r->n = n; r->defer = 0; r->src = 0;
    // The driver writes each handle into the c2 table as a 32-bit word (texture ID in bits 0-19, sampler ID in bits 20-31), so the GPU never sees the upper half of the 64-bit handle.
    // EA SPORTS FC 27 binds separate textures with bit 32 set (0x1000001d1): read whole, its sampler ID was 4096, beyond any pool, where the GPU reads sampler 0
    int tb = CB(c)->tex_base, sb = CB(c)->samp_base;
    r->stage |= VKA_LOCAL_STAGE;
    for (int i = 0; i < n; i++) {
        uint32_t local = (uint32_t)h[i];
        uint64_t word = local;
        if (tb || sb) {
            uint64_t tid = local & 0xfffff, sid = local >> 20;
            if (op == OP_BIND_SAMP) { if (sid) word = (sid + sb) << 20; }
            else { if (tid) tid += tb; if (sid && op == OP_BIND_TEX) sid += sb; word = tid | sid << 20; }
        }
        word = vka_direct_handle(local, (uint32_t)word);
        r->h[i] = word;
    }
    return r;
}
_Static_assert(sizeof(NVNimageHandle) == 8 && sizeof(NVNseparateTextureHandle) == 8 &&
               sizeof(NVNseparateSamplerHandle) == 8, "deferred descriptors use eight-byte entries");
// The descriptor array remains caller-owned through replay. Record its address
// without reading it, including when a guest builds a table after recording.
static void record_deferred_handles(NVNcommandBuffer *c, int op, int stage, int first, int n, const void *src) {
    int slots = op == OP_BIND_IMG ? 32 : DMSH_C2_SEP_SLOTS;
    if (!src || (unsigned)stage >= VKA_NSTAGE || first < 0 || n <= 0 || n > slots || first > slots - n) return;
    if (op == OP_BIND_TEX) first += NVN_SEPTEX_SLOT0;
    stage |= VKA_LOCAL_STAGE;
    for (int i = 0; i < n; i += 32) {
        int count = n - i < 32 ? n - i : 32;
        p_bind_handles *r = RECN(c, op, p_bind_handles, h, count);
        r->stage = stage; r->first = first + i; r->n = count; r->defer = 1;
        r->src = (uintptr_t)src + i * sizeof r->h[0];
        memset(r->h, 0, count * sizeof r->h[0]);
    }
}
NVN_NOPROTO(nvnCommandBufferBindImagesDeferred, void, NVNcommandBuffer *c, NVNshaderStage st, int first, int n, const NVNimageHandle *src) {
    record_deferred_handles(c, OP_BIND_IMG, st, first, n, src);
}
NVN_NOPROTO(nvnCommandBufferBindSeparateTexturesDeferred, void, NVNcommandBuffer *c, NVNshaderStage st, int first, int n, const NVNseparateTextureHandle *src) {
    record_deferred_handles(c, OP_BIND_TEX, st, first, n, src);
}
NVN_NOPROTO(nvnCommandBufferBindSeparateSamplersDeferred, void, NVNcommandBuffer *c, NVNshaderStage st, int first, int n, const NVNseparateSamplerHandle *src) {
    record_deferred_handles(c, OP_BIND_SAMP, st, first, n, src);
}
// Image (writable texture): handle = texture pool index (GetImageHandle returns it as-is; RegisterImage writes the same table as RegisterTexture)
NVN(nvnCommandBufferBindImages, void, NVNcommandBuffer *c, NVNshaderStage st, int first, int n, const NVNimageHandle *h) {
    bind_handles(c, OP_BIND_IMG, st, first, n, (const uint64_t *)h);
}
// Separate texture binds: on hardware they fill their own handle table (c2 0x168 + 8 slot), apart from BindTexture's, so they go to slots 128 + n (NVN_SEPTEX_SLOT0)
NVN(nvnCommandBufferBindSeparateTextures, void, NVNcommandBuffer *c, NVNshaderStage st, int first, int n, const NVNseparateTextureHandle *h) {
    bind_handles(c, OP_BIND_TEX, st, NVN_SEPTEX_SLOT0 + first, n, (const uint64_t *)h);
}
NVN(nvnCommandBufferBindSeparateTexture, void, NVNcommandBuffer *c, NVNshaderStage st, int i, NVNseparateTextureHandle h) { uint64_t v; memcpy(&v, &h, 8); bind_handles(c, OP_BIND_TEX, st, NVN_SEPTEX_SLOT0 + i, 1, &v); }   // single (Engage): as the plural version
NVN(nvnCommandBufferBindSeparateSamplers, void, NVNcommandBuffer *c, NVNshaderStage st, int first, int n, const NVNseparateSamplerHandle *h) {
    bind_handles(c, OP_BIND_SAMP, st, first, n, (const uint64_t *)h);
}
NVN(nvnCommandBufferBindSeparateSampler, void, NVNcommandBuffer *c, NVNshaderStage st, int i, NVNseparateSamplerHandle h) {
    bind_handles(c, OP_BIND_SAMP, st, i, 1, &h.value);
}
NVN(nvnCommandBufferSetStencilValueMask, void, NVNcommandBuffer *c, NVNface f, int m) { *REC(c, OP_STENCIL, p_stencil) = (p_stencil){f, m, 0, 0, 0}; }
NVN(nvnCommandBufferSetStencilMask, void, NVNcommandBuffer *c, NVNface f, int m) { *REC(c, OP_STENCIL, p_stencil) = (p_stencil){f, 0, m, 0, 1}; }
NVN(nvnCommandBufferSetStencilRef, void, NVNcommandBuffer *c, NVNface f, int v) { *REC(c, OP_STENCIL, p_stencil) = (p_stencil){f, 0, 0, v, 2}; }
NVN(nvnCommandBufferSetPolygonOffsetClamp, void, NVNcommandBuffer *c, float fa, float un, float cl) {
    *REC(c, OP_POLY_OFFSET, p_poly_offset) = (p_poly_offset){fa, un, cl};
}
NVN(nvnCommandBufferDrawArrays, void, NVNcommandBuffer *c, NVNdrawPrimitive pr, int first, int n) { rec_draw(c, (p_draw){pr, first, n, 1, 0, 0}); }
// Indirect: the {count, instances, first, base instance} record at ind is usually written by the GPU earlier in the frame (Hyrule Warriors: Age of Calamity's first battle), so the replay
// issues an indirect draw from the pool buffer instead of reading it at record or replay time
NVN(nvnCommandBufferDrawArraysIndirect, void, NVNcommandBuffer *c, NVNdrawPrimitive pr, NVNbufferAddress ind) { rec_draw(c, (p_draw){pr, 0, 0, 1, 0, ind}); }
NVN(nvnCommandBufferDrawElementsInstanced, void, NVNcommandBuffer *c, NVNdrawPrimitive pr, NVNindexType it, int n, NVNbufferAddress ib,
    int bv, int bi, int inst) {
    if (!inst) return;
    rec_draw_idx(c, (p_draw_idx){pr, it, n, bv, bi, inst, ib});
}
NVN(nvnCommandBufferDispatchCompute, void, NVNcommandBuffer *c, int x, int y, int z) {
    // The thunk is a tail jump (br), so the return address here is the call site in the game
    *REC(c, OP_DISPATCH, p_dispatch) = (p_dispatch){x, y, z, (uint64_t)__builtin_return_address(0)};
}
// Indirect: the three group counts at ind are read by the GPU when the dispatch runs
NVN(nvnCommandBufferDispatchComputeIndirect, void, NVNcommandBuffer *c, NVNbufferAddress ind) {
    shp_bind(SHK_IND, ind, 12);
    *REC(c, OP_DISPATCH, p_dispatch) = (p_dispatch){0, 0, 0, (uint64_t)__builtin_return_address(0), ind};
}
NVN(nvnCommandBufferResolveDepthBuffer, void, NVNcommandBuffer *c) {
    rec(c, OP_RESOLVE_DEPTH, 0);
}
NVN(nvnCommandBufferBarrier, void, NVNcommandBuffer *c, int bits) { *(int32_t *)rec(c, OP_BARRIER, 8) = bits; }
NVN(nvnCommandBufferSetTexturePool, void, NVNcommandBuffer *c, const NVNtexturePool *p) { REC(c, OP_SET_TEX_POOL, p_set_pool)->pool = (const dpool_t *)p; CB(c)->tex_base = dpool_base(&nvn_tpt, p); }
NVN(nvnCommandBufferSetSamplerPool, void, NVNcommandBuffer *c, const NVNsamplerPool *p) { REC(c, OP_SET_SAMP_POOL, p_set_pool)->pool = (const dpool_t *)p; CB(c)->samp_base = dpool_base(&nvn_spt, p); }

// CPU staging uploads (profile key tex_copy_staging): NVN reads a copy's source when the GPU runs it, but a game may put the source block back on its free list as soon as the call
// returns. Catherine: Full Body's resource loader does (1.0.1a, the upload helper's call at main+0x32bd74): the next texture's bytes replaced a queued upload's before the replay
// reached it, and the Night 2 landing sampled corrupt lighting textures. Only the verified call site keeps its bytes, since a buffer-to-texture copy may also read what the GPU
// wrote earlier in the same submission, which recording-time bytes would miss
static int copy_staging_site(uintptr_t ra) {
    if (!DM_GAME_TEX_COPY_STAGING_PC) return 0;
    const module_t *m = module_of((const void *)ra);
    return m && !strcmp(m->name, "main") && ra - (uintptr_t)m->base == (uintptr_t)DM_GAME_TEX_COPY_STAGING_PC && !strcmp(m->build_id, DM_GAME_TEX_COPY_STAGING_BUILD);
}
// Lazy placement can wait on the GPU. Request backing at record time, and remember
// holes for MapVirtual. Replay resolves the current runs, never a saved physical pointer.
static inline void copy_buffer_need(const cmd_t *cb, const p_copy_b2t *o) {
    uint64_t a = o->src;
    if (!sparse_copies() || a < atomic_load_explicit(&g_vp_lo, memory_order_relaxed) ||
        a >= atomic_load_explicit(&g_vp_hi, memory_order_relaxed)) return;
    int64_t row, img;
    size_t n = copy_span(o->tex, &o->r, cb->copy_row, cb->copy_img, &row, &img);
    if (n && n <= UINT64_MAX - a) sparse_buffer_need(a, n);
}
// Keep the source bytes of the copy record o (DM_COPY_KEPT): the record was allocated with room for its p_copy_kept after the texture snapshot
static void copy_keep(const cmd_t *cb, p_copy_b2t *o, uintptr_t ra) {
    static _Atomic unsigned kept, refused;
    int64_t row = 0, img = 0; size_t n = o->tex ? copy_span(o->tex, &o->r, cb->copy_row, cb->copy_img, &row, &img) : 0;
    void *b; uint64_t bo;
    if (!n || n > (64u << 20) || !mtl_addr(o->src, n, &b, &bo)) {
        if (atomic_fetch_add(&refused, 1) < 4) LOG("[RED] NVN staging upload at main+%#llx: source %#llx (%zu bytes) is not sizable or not in guest RAM; the copy reads the guest memory at replay", (unsigned long long)DM_GAME_TEX_COPY_STAGING_PC, (unsigned long long)o->src, n);
        return;
    }
    size_t rec_n = (8 + SNAP_OFF(p_copy_b2t) + sizeof(tex_t) + sizeof(p_copy_kept) + 7) & ~(size_t)7;
    uint8_t *m = keep_take((const uint8_t *)o - 8, rec_n, n);
    if (!m) return;
    memcpy(m, (const void *)(uintptr_t)o->src, n);
    p_copy_kept *k = (p_copy_kept *)((uint8_t *)o + SNAP_OFF(p_copy_b2t) + sizeof(tex_t));
    *k = (p_copy_kept){ m, n, row, img };
    o->flags |= DM_COPY_KEPT;
    unsigned nk = atomic_fetch_add(&kept, 1) + 1;
    if (nk == 1 || nk % 1000 == 0) LOGQ(nvn, "[nvn] staging upload at main+%#llx: the recording keeps the source bytes (%u uploads so far, this one %zu bytes, texture format %#x)", (unsigned long long)(ra - (uintptr_t)module_of((const void *)ra)->base), nk, n, o->tex->d.format);
}
NVN(nvnCommandBufferCopyBufferToTexture, void, NVNcommandBuffer *c, NVNbufferAddress src, const NVNtexture *t, const NVNtextureView *v,
    const NVNcopyRegion *r, int flags) {
    shp_bind(SHK_COPY, src, 0);
    uintptr_t ra = (uintptr_t)__builtin_return_address(0); int keep = copy_staging_site(ra);
    p_copy_b2t *o = (p_copy_b2t *)rec(c, OP_COPY_B2T, SNAP_OFF(p_copy_b2t) + sizeof(tex_t) + (keep ? sizeof(p_copy_kept) : 0));
    o->src = src; o->tex = tex_snap(o, SNAP_OFF(p_copy_b2t), 0, t, ra); copy_view(&o->view, &o->has_view, v); o->r = *r; o->flags = flags & ~DM_COPY_KEPT;
    if (keep) copy_keep(CB(c), o, ra);
    if (!(o->flags & DM_COPY_KEPT)) copy_buffer_need(CB(c), o);
}
NVN(nvnCommandBufferCopyTextureToBuffer, void, NVNcommandBuffer *c, const NVNtexture *t, const NVNtextureView *v, const NVNcopyRegion *r,
    NVNbufferAddress dst, int flags) {
    shp_bind(SHK_COPY, dst, 0);
    p_copy_b2t *o = REC_SNAP(c, OP_COPY_T2B, p_copy_b2t, 1); o->src = dst; o->tex = tex_snap(o, SNAP_OFF(p_copy_b2t), 0, t, (uint64_t)__builtin_return_address(0)); copy_view(&o->view, &o->has_view, v); o->r = *r; o->flags = flags;
    copy_buffer_need(CB(c), o);
}
static void record_texture_clear(NVNcommandBuffer *c, const NVNtexture *t, const NVNtextureView *v, const NVNcopyRegion *r,
                                 const void *rgba, int mask, uint8_t kind, uint64_t ra) {
    p_clear_tex *o = REC_SNAP(c, OP_CLEAR_TEX, p_clear_tex, 1);
    o->tex = tex_snap(o, SNAP_OFF(p_clear_tex), 0, t, ra);
    copy_view(&o->view, &o->has_view, v);
    o->r = *r; o->mask = mask; o->is_uint = kind;
    memcpy(&o->c, rgba, sizeof o->c);
}
NVN(nvnCommandBufferClearTexture, void, NVNcommandBuffer *c, const NVNtexture *t, const NVNtextureView *v, const NVNcopyRegion *r, const float *rgba, int mask) {
    record_texture_clear(c, t, v, r, rgba, mask, 0, (uint64_t)__builtin_return_address(0));
}
NVN(nvnCommandBufferClearTextureui, void, NVNcommandBuffer *c, const NVNtexture *t, const NVNtextureView *v, const NVNcopyRegion *r, const uint32_t *rgba, int mask) {
    record_texture_clear(c, t, v, r, rgba, mask, 1, (uint64_t)__builtin_return_address(0));
}
NVN(nvnCommandBufferClearTexturei, void, NVNcommandBuffer *c, const NVNtexture *t, const NVNtextureView *v, const NVNcopyRegion *r, const int *rgba, int mask) {
    if (!atomic_load_explicit(&g_integer_clears, memory_order_relaxed)) {
        static _Atomic int warned;
        if (!atomic_exchange(&warned, 1)) LOG("[RED] nvnCommandBufferClearTexturei skipped (DM_VK_INTEGER_CLEARS off)");
        return;
    }
    record_texture_clear(c, t, v, r, rgba, mask, 2, (uint64_t)__builtin_return_address(0));
}
NVN(nvnCommandBufferCopyTextureToTexture, void, NVNcommandBuffer *c, const NVNtexture *s, const NVNtextureView *sv, const NVNcopyRegion *sr,
    const NVNtexture *d, const NVNtextureView *dv, const NVNcopyRegion *dr, int flags) {
    p_copy_t2t *o = REC_SNAP(c, OP_COPY_T2T, p_copy_t2t, 2); o->src = tex_snap(o, SNAP_OFF(p_copy_t2t), 0, s, (uint64_t)__builtin_return_address(0)); o->dst = tex_snap(o, SNAP_OFF(p_copy_t2t), 1, d, (uint64_t)__builtin_return_address(0));
    copy_view(&o->sv, &o->has_sv, sv); copy_view(&o->dv, &o->has_dv, dv); o->sr = *sr; o->dr = *dr; o->flags = flags;
}
// A textured rectangle into the bound colour targets, replayed as draw_tex (vka_exec.c). The handle's IDs are moved to the pools this command buffer bound, as bind_handles does:
// Streets of Rage 4 draws its movie frames into its scene target this way, from a second texture pool. Only the handle's lower 32 bits reach the GPU (bind_handles)
NVN(nvnCommandBufferDrawTexture, void, NVNcommandBuffer *c, NVNtextureHandle h, const NVNdrawTextureRegion *d, const NVNdrawTextureRegion *s) {
    uint64_t tid = (uint32_t)h & 0xfffff, sid = (uint32_t)h >> 20;
    if (tid) tid += (uint64_t)CB(c)->tex_base;
    if (sid) sid += (uint64_t)CB(c)->samp_base;
    *REC(c, OP_DRAW_TEX, p_draw_tex) = (p_draw_tex){tid | sid << 20, *d, *s};
}
NVN(nvnCommandBufferSetCopyRowStride, void, NVNcommandBuffer *c, ptrdiff_t st) { p_copy_stride *o = REC(c, OP_COPY_STRIDE, p_copy_stride); o->stride = st; o->image = 0; CB(c)->copy_row = st; }
NVN(nvnCommandBufferSetCopyImageStride, void, NVNcommandBuffer *c, ptrdiff_t st) { p_copy_stride *o = REC(c, OP_COPY_STRIDE, p_copy_stride); o->stride = st; o->image = 1; CB(c)->copy_img = st; }   // Link's Awakening
NVN(nvnCommandBufferGetCopyRowStride, ptrdiff_t, const NVNcommandBuffer *c) { return ((const cmd_t *)c)->copy_row; }
NVN(nvnCommandBufferGetCopyImageStride, ptrdiff_t, const NVNcommandBuffer *c) { return ((const cmd_t *)c)->copy_img; }
NVN(nvnCommandBufferSetBlendColor, void, NVNcommandBuffer *c, const float *v) { memcpy(REC(c, OP_BLEND_COLOR, p_blend_color)->rgba, v, 16); }
// Whether late frames may raise the hold above the cap's vsyncs (profile fps_hold, DM_FPS_HOLD=on / off). Off for a game whose updates do not wait for the presents and step
// by the cap whatever the hold (Age of Calamity): holding frames there only paces the screen, and the device lowered the GPU clock to the longer hold, so frames got slower and
// the hold never came back (battle GPU 10 → 41 ms at the same draws, 20 fps at thermal state 0); off, each frame is shown as soon as it is ready
__attribute__((weak)) int dm_fps_hold60(void);   // hle_fpslock.c (weak: the gfx tests link no host): the Android launcher's Hold 60 fps (DM_FPS_HOLD60, live from the in-game panel)
// ---------- Commands used by newer-SDK games (SMBW): most map onto existing record formats, the replay layer is unchanged ----------
// Singular / combined forms → plural / separate forms; state the replay layer does not have yet (conditional render, depth bounds, ...) is logged once and drawing continues (better to over-draw than to drop).

NVN(nvnCommandBufferCallCommands, void, NVNcommandBuffer *c, int n, const NVNcommandHandle *h) { h_nvnCommandBufferCopyCommands(c, n, h); }   // the replay layer treats CALL and COPY alike
// Combined texture handle (texture id | sampler id << 20) is recorded into the texture slot as is: the replay layer takes the texture from the low 20 bits and the sampler from the high bits
// One combined handle: recorded as the hardware lays the command out, the handle 16 bytes in, where Luigi's Mansion 3 patches it after recording (nvn_obj.h p_bind_tex1)
NVN(nvnCommandBufferBindTexture, void, NVNcommandBuffer *c, NVNshaderStage st, int i, NVNtextureHandle h) {
    if ((unsigned)st > 7) return;   // no such stage (rec_ssbo)
    int32_t tb = CB(c)->tex_base, sb = CB(c)->samp_base;
    if (tb || sb) { *REC(c, OP_BIND_TEX1, p_bind_tex1) = (p_bind_tex1){st, i, (uint64_t)h, tb, sb}; return; }
    if (g_nvn2_calls && (unsigned)i < 0x8000) { p_bind_tex1 *s = rec(c, OP_BIND_TEX1, offsetof(p_bind_tex1, h)); s->stage = st | BIND_TEX1_NOBASE | BIND_TEX1_NVN2 | i << 16; s->slot = (int32_t)(uint32_t)h; return; }
    p_bind_tex1 *r = rec(c, OP_BIND_TEX1, offsetof(p_bind_tex1, tbase)); r->stage = st | BIND_TEX1_NOBASE; r->slot = i; r->h = (uint64_t)h;   // no bases: the record ends after h
}
_Static_assert(offsetof(p_bind_tex1, h) == 8, "a single texture bind keeps its handle 16 bytes into the record (8 of header)");
NVN(nvnCommandBufferBindTextures, void, NVNcommandBuffer *c, NVNshaderStage st, int first, int n, const NVNtextureHandle *h) { bind_handles(c, OP_BIND_TEX, st, first, n, (const uint64_t *)h); }
// "Deferred" binding: the GPU reads the handles h points to when it executes this command, not at recording. The per-texture binding of The Legend of Zelda: Breath of the Wild's engine (main+0xec2e64) always uses it,
//   passing the address of the handle field in the texture sampler object with a count of 1; command blocks are recorded once and submitted repeatedly, and the handle is written / replaced afterwards. The host used to copy the handles at recording (mostly 0),
//   so every texture of the deferred lighting composite became the dummy texture 0 and the whole 3D picture was black. The address is recorded and the replay layer reads it when it reads the record (bh_fresh)
NVN_NOPROTO(nvnCommandBufferBindTexturesDeferred, void, NVNcommandBuffer *c, NVNshaderStage st, int first, int n, const NVNtextureHandle *h) {
    for (; n > 32; first += 32, h += 32, n -= 32) h_nvnCommandBufferBindTexturesDeferred(c, st, first, 32, h);
    p_bind_handles *r = bind_handles(c, OP_BIND_TEX, st, first, n, (const uint64_t *)h);
    if (r && h) { r->defer = 1; r->src = (uint64_t)(uintptr_t)h; }
}
NVN(nvnCommandBufferBindImage, void, NVNcommandBuffer *c, NVNshaderStage st, int i, NVNimageHandle h) { uint64_t v = (uint64_t)h; bind_handles(c, OP_BIND_IMG, st, i, 1, &v); }
NVN(nvnCommandBufferBindVertexBuffer, void, NVNcommandBuffer *c, int i, NVNbufferAddress a, size_t n) { NVNbufferRange r = {a, n}; h_nvnCommandBufferBindVertexBuffers(c, i, 1, &r); }

// Draws
NVN(nvnCommandBufferDrawElements, void, NVNcommandBuffer *c, NVNdrawPrimitive pr, NVNindexType it, int n, NVNbufferAddress ib) { h_nvnCommandBufferDrawElementsInstanced(c, pr, it, n, ib, 0, 0, 1); }
NVN(nvnCommandBufferDrawElementsBaseVertex, void, NVNcommandBuffer *c, NVNdrawPrimitive pr, NVNindexType it, int n, NVNbufferAddress ib, int bv) { h_nvnCommandBufferDrawElementsInstanced(c, pr, it, n, ib, bv, 0, 1); }
NVN(nvnCommandBufferDrawArraysInstanced, void, NVNcommandBuffer *c, NVNdrawPrimitive pr, int first, int n, int bi, int inst) {
    if (!inst) return;
    rec_draw(c, (p_draw){pr, first, n, inst, bi});
}
// Indirect, as DrawArraysIndirect: the record at ind is read by the GPU
// Indirect-count multi-draws (Monster Hunter Rise's GPU-driven scene: compute culling writes the draw records and a u32 count, then up to max draws are made from them; 1–49 per call,
// stride 20, the records and counts in its sparse virtual pool). Each multi-draw becomes max ordinary indirect draws that carry the count's address
// and their index; the replay masks their records on the GPU, zeros past the count. Both used to be empty, and the whole scene stayed undrawn. Each record also carries
// the multi-draw's size and stride: the Vulkan replay makes the whole multi-draw at its first record with the count read by the GPU (vkCmdDraw*IndirectCount, vka_draw.c)
enum { MDI_MAX = 1024 };
NVN(nvnCommandBufferMultiDrawElementsIndirectCount, void, NVNcommandBuffer *c, NVNdrawPrimitive pr, NVNindexType it, NVNbufferAddress ib, NVNbufferAddress ind, NVNbufferAddress cnt, int max, ptrdiff_t stride) {
    if (max > MDI_MAX) { ONCE_LOG("[RED] indirect-count multi-draw of up to %d draws: only the first %d are made", max, MDI_MAX); max = MDI_MAX; }
    uint16_t st = stride > 0 && stride <= 0xFFFF ? (uint16_t)stride : 0;   // (each record names the whole multi-draw: the Vulkan replay makes it at its first record, the count read by the GPU)
    for (int i = 0; i < max; i++) rec_draw_idx(c, (p_draw_idx){pr, it, 0, 0, 0, 1, ib, ind + (uint64_t)i * (uint64_t)stride, cnt, i, (uint16_t)max, st});
}
NVN(nvnCommandBufferMultiDrawArraysIndirectCount, void, NVNcommandBuffer *c, NVNdrawPrimitive pr, NVNbufferAddress ind, NVNbufferAddress cnt, int max, ptrdiff_t stride) {
    if (max > MDI_MAX) { ONCE_LOG("[RED] indirect-count multi-draw of up to %d draws: only the first %d are made", max, MDI_MAX); max = MDI_MAX; }
    uint16_t st = stride > 0 && stride <= 0xFFFF ? (uint16_t)stride : 0;
    for (int i = 0; i < max; i++) rec_draw(c, (p_draw){pr, 0, 0, 1, 0, ind + (uint64_t)i * (uint64_t)stride, cnt, i, (uint16_t)max, st});
}
#if defined(DM_VK_GEOM_TRIAL) && DM_VK_GEOM_TRIAL
#if defined(DM_VK_SPARSE_GEOMETRY) && DM_VK_SPARSE_GEOMETRY
extern int vka_geometry_capable(void);
static int sparse_view_need(uint64_t a, uint64_t n) {
    if (!vka_geometry_capable() || !a || !n || a > UINT64_MAX - n || a + n > UINT64_MAX - 4095) return 0;
    uint64_t lo = a & ~4095ull, hi = (a + n + 4095) & ~4095ull;
    uint64_t epoch = atomic_load(&g_vp_gen), fin = pool_fin();
    typedef struct { uint64_t lo, hi, epoch, fin; int ok; } demand;
    static __thread demand history[16];
    static __thread unsigned cursor;
    for (unsigned i = 0; i < 16; i++) {
        const demand *d = &history[i];
        if (d->epoch == epoch && d->fin == fin && d->lo <= lo && d->hi >= hi &&
            (d->ok || (lo == d->lo && hi == d->hi))) return d->ok;
    }
    uint64_t mapped;
    int ok = nvn_geometry_walk(lo, hi - lo, NULL, 4096, &mapped) >= 0;
    if (epoch != atomic_load(&g_vp_gen) || fin != pool_fin()) return 0;
    // Mark the holes too, so later MapVirtual operations request placement.
    if (ok) sparse_buffer_need(lo, hi - lo);
    history[cursor++ & 15] = (demand){lo, hi, epoch, fin, ok};
    return ok;
}
#endif
// Demand the full tail or nothing. Only small tails can use the split replay path.
static int sparse_geometry_backed(uint64_t a, uint64_t n) {
    unsigned runs = 0;
    for (uint64_t pos = 0; pos < n;) {
        uint64_t p;
        if (runs++ == NVN_INDEX_GATHER_RUNS) return 0;
        uint64_t k = sparse_buffer_run(a + pos, n - pos, &p);
        if (!k || !p || (k != n && n > NVN_INDEX_GATHER_BYTES)) return 0;
        pos += k;
    }
    return 1;
}
static void sparse_index_need(uint64_t a) {
    if (!a || a < atomic_load_explicit(&g_vp_lo, memory_order_relaxed) ||
        a >= atomic_load_explicit(&g_vp_hi, memory_order_relaxed)) return;
    uint64_t epoch = atomic_load(&g_vp_gen), fin = pool_fin();
    typedef struct { uint64_t addr, epoch, fin; } rejected_tail;
    static __thread rejected_tail last[8];
    rejected_tail *r = &last[((a >> 12) ^ (a >> 4)) & 7];
    if (r->addr == a && r->epoch == epoch && r->fin == fin) return;
    uint64_t n = nvn_sparse_index_remaining(a);
#if defined(DM_VK_SPARSE_GEOMETRY) && DM_VK_SPARSE_GEOMETRY
    if (n && sparse_view_need(a, n)) return;
#endif
    if (!n || n > (32ull << 20) || a > UINT64_MAX - n) return;
    if (!sparse_geometry_backed(a, n)) {
        *r = (rejected_tail){a, epoch, fin};
        return;
    }
    if (epoch != atomic_load(&g_vp_gen) || fin != pool_fin() ||
        nvn_sparse_index_remaining(a) != n) return;
    sparse_buffer_need(a, n);
}
#endif
// Placement may wait for GPU work. Keep it outside the page table lock and off the replay thread.
void sparse_buffer_place(uint64_t a, uint64_t n, int record) {
    while (n) {
        uint64_t p, k = sparse_run(a, n, &p, record ? BUF_RECORD : BUF_REMAP);
        if (!k) break;
        if (p) vka_pool_need_virtual((const void *)(uintptr_t)p, k, "a buffer in a virtual pool");
        a += k; n -= k;
    }
}
// A buffer in a virtual pool, as mtl_pool_need for one in an ordinary pool: a shader can follow its address with no
// command naming the pages, and a store to pages not placed is lost (PRAGMATA fills its material buffer that way).
// The demand outlives mappings (MapVirtual places new backing), so each thread asks once until a pool goes away.
void sparse_buffer_address(uint64_t a, uint64_t n) {
    static __thread struct { uint64_t a, n, fin; } asked[64];
    uint64_t fin = pool_fin();
    unsigned i = (a >> 8 ^ a >> 14 ^ a >> 20) & 63;
    if (!n || (asked[i].a == a && asked[i].n == n && asked[i].fin == fin)) return;
    sparse_buffer_need(a, n);
    asked[i].a = a; asked[i].n = n; asked[i].fin = fin;
}
NVN(nvnCommandBufferDrawElementsIndirect, void, NVNcommandBuffer *c, NVNdrawPrimitive pr, NVNindexType it, NVNbufferAddress ib, NVNbufferAddress ind) {
    rec_draw_idx(c, (p_draw_idx){pr, it, 0, 0, 0, 1, ib, ind});
}

// Viewport / scissor / depth range: single and multiple forms
NVN(nvnCommandBufferSetViewport, void, NVNcommandBuffer *c, int x, int y, int w, int h) { float v[4] = {(float)x, (float)y, (float)w, (float)h}; h_nvnCommandBufferSetViewports(c, 0, 1, v); }
NVN(nvnCommandBufferSetScissors, void, NVNcommandBuffer *c, int first, int n, const int *r) {
    if ((unsigned)first > 16 || (unsigned)n > 16u - (unsigned)first) { LOG("[RED] SetScissors first=%d n=%d", first, n); return; }
    if (first == 0 && n >= 1) h_nvnCommandBufferSetScissor(c, r[0], r[1], r[2], r[3]);
    int s = first == 0; if (n <= s) return;
    p_vp_array *a = RECN(c, OP_VP_ARRAY, p_vp_array, v, n - s); a->first = first + s; a->n = n - s; a->depth = 0; a->pad = 0;
    for (int i = s; i < n; i++) memcpy(&a->v[i - s].sc, r + 4 * i, 16);
}
NVN(nvnCommandBufferSetDepthRanges, void, NVNcommandBuffer *c, int first, int n, const float *r) {
    if ((unsigned)first > 16 || (unsigned)n > 16u - (unsigned)first) { LOG("[RED] SetDepthRanges first=%d n=%d", first, n); return; }
    if (first == 0 && n >= 1) h_nvnCommandBufferSetDepthRange(c, r[0], r[1]);
    int s = first == 0; if (n <= s) return;
    p_vp_array *a = RECN(c, OP_VP_ARRAY, p_vp_array, v, n - s); a->first = first + s; a->n = n - s; a->depth = 1; a->pad = 0;
    for (int i = s; i < n; i++) a->v[i - s].sc = (p_scissor){0}, a->v[i - s].dr = (p_depth_range){r[2 * i], r[2 * i + 1]};
}

// GPU waits: the commands after one run once the event holds the value (EQUAL, or GEQUAL_WRAP: (uint32_t)(event - value) < 0x80000000) or the sync is reached. Recorded; the
// Android replay parks the waiting queue's work until the producer on another queue has been replayed (vka_qsched.h).
// Before 2026-11-09 both were empty implementations: Ocarina of Time's ambient-cache pass (queue 5) waits for its SH lighting producer (queue 1), which it submits later
NVN(nvnCommandBufferWaitEvent, void, NVNcommandBuffer *c, const NVNevent *e, NVNeventWaitMode m, uint32_t v) {
    *REC(c, OP_WAIT_EVENT, p_wait_event) = (p_wait_event){((const ev_t *)e)->val, (uint32_t)m, v};
}
NVN(nvnCommandBufferWaitSync, void, NVNcommandBuffer *c, const NVNsync *s) { *REC(c, OP_WAIT_SYNC, p_wait_sync) = (p_wait_sync){(const sync_t *)s}; }
// GPU value write: ReportValue = write a 32-bit value to the address when this point is reached (the replay layer's event write, applied on completion)
NVN(nvnCommandBufferReportValue, void, NVNcommandBuffer *c, uint32_t v, NVNbufferAddress a) {
    shp_bind(SHK_REPORT, a, 4);
    uint8_t *p = cmd_alloc(CB(c), 24); put_hdr(p, OP_SIGNAL_EVENT, 24);
    volatile uint32_t *val = (volatile uint32_t *)(uintptr_t)a; uint32_t mm = NVN_EVENT_SIGNAL_MODE_WRITE;
    memcpy(p + 8, &val, 8); memcpy(p + 16, &mm, 4); memcpy(p + 20, &v, 4);
}
// Clear a buffer to a 32-bit value: one OP_CLEAR_BUF record, filled in order within the submission at replay (fillBuffer when all bytes match, otherwise copied from a pattern buffer)
NVN(nvnCommandBufferClearBuffer, void, NVNcommandBuffer *c, NVNbufferAddress a, size_t n, uint32_t v) { shp_bind(SHK_CLEAR, a, n); *REC(c, OP_CLEAR_BUF, p_clear_buf) = (p_clear_buf){a, n, v, 0}; }

// State the replay layer does not have yet: logged once (conditional rendering is treated as "always draw")
// Render enable (profile render_cond, see OP_RENDER_COND in vka_exec.c): recorded and evaluated at replay; without the key everything draws, as before
NVN(nvnCommandBufferSetRenderEnable, void, NVNcommandBuffer *c, uint32_t en) {
    if (DM_GAME_RENDER_COND) *REC(c, OP_RENDER_COND, p_render_cond) = (p_render_cond){(en & 0xff) ? 2 : 3, 0, 0};
    else if (!(en & 0xff)) ONCE_LOG("[RED] SetRenderEnable(false): the host draws anyway for now");
}
NVN(nvnCommandBufferSetRenderEnableConditional, void, NVNcommandBuffer *c, NVNconditionalRenderMode m, NVNbufferAddress a) {
    shp_bind(SHK_COND, a, 0);
    if (DM_GAME_RENDER_COND) *REC(c, OP_RENDER_COND, p_render_cond) = (p_render_cond){(int)m & 1, 0, a};
    else ONCE_LOG("[RED] SetRenderEnableConditional: the host draws anyway for now");
}
// NVN2 has an enable for each engine. Its driver writes SetRenderEnable to the 3D engine only, SetComputeEnable to compute and SetCopyEnable to the copy engines (Ocarina of Time's
// sdk, SDK 21, read statically: sdk+0x698090, +0x689d70, +0x650d50), with the arguments of SetRenderEnable and SetRenderEnableConditional. The replay decides in vka_exec.c OP_ENGINE_COND
static void rec_engine_cond(NVNcommandBuffer *c, int engine, int mode, uint64_t a) {
    if (a) shp_bind(SHK_COND, a, 0);
    *REC(c, OP_ENGINE_COND, p_render_cond) = (p_render_cond){mode, engine, a};
}
NVN_NOPROTO(nvnCommandBufferSetComputeEnable, void, NVNcommandBuffer *c, uint32_t en) { rec_engine_cond(c, NVN_COND_COMPUTE, (en & 0xff) ? 2 : 3, 0); }
NVN_NOPROTO(nvnCommandBufferSetCopyEnable, void, NVNcommandBuffer *c, uint32_t en) { rec_engine_cond(c, NVN_COND_COPY, (en & 0xff) ? 2 : 3, 0); }
NVN_NOPROTO(nvnCommandBufferSetComputeEnableConditional, void, NVNcommandBuffer *c, NVNconditionalRenderMode m, NVNbufferAddress a) { rec_engine_cond(c, NVN_COND_COMPUTE, (int)m & 1, a); }
NVN_NOPROTO(nvnCommandBufferSetCopyEnableConditional, void, NVNcommandBuffer *c, NVNconditionalRenderMode m, NVNbufferAddress a) { rec_engine_cond(c, NVN_COND_COPY, (int)m & 1, a); }
// Fire Emblem: Three Houses turns depth clamp on for its scenes; ignored, the ground right under its close-up battle cameras was clipped away and the lighting pass painted the sky's fog colour there
NVN(nvnCommandBufferSetDepthClamp, void, NVNcommandBuffer *c, uint32_t en) { REC(c, OP_DEPTH_CLAMP, p_depth_clamp)->on = (en & 0xff) != 0; }
// The depth bounds test: a fragment passes when the depth already stored at its sample lies in [lo, hi]. It was a no-op here (g_nops), so a draw meant to touch only a
// depth range drew everywhere. Breath of the Wild, Tears of the Kingdom and Pokémon Scarlet call it 23 to 67 times a frame, always off with (0, 1) on the routes upstream
// measured. The Vulkan replay applies it where the device has depthBounds (vka_draw.c)
NVN(nvnCommandBufferSetDepthBounds, void, NVNcommandBuffer *c, uint32_t en, float lo, float hi) { *REC(c, OP_DEPTH_BOUNDS, p_depth_bounds) = (p_depth_bounds){(en & 0xff) != 0, lo, hi}; }
// Absolum (FNA3D's NVN driver) keeps the lower-left window origin and sets viewport 0's swizzle every frame (NEGATIVE_Y: clip y negated, how a GL-heritage renderer flips its picture).
// Ignored, its whole picture came out upside down. The replay applies it to the viewport (vka_draw.c)
NVN(nvnCommandBufferSetViewportSwizzles, void, NVNcommandBuffer *c, int first, int n, const NVNviewportSwizzle *s) {
    if (n < 0 || first < 0 || first + n > 16) { LOG("[RED] SetViewportSwizzles first=%d n=%d", first, n); return; }
    p_vp_swizzle *r = REC(c, OP_VP_SWIZZLE, p_vp_swizzle); r->first = first; r->n = n;
    for (int i = 0; i < n; i++) for (int k = 0; k < 4; k++) r->sw[i][k] = (uint8_t)((s[4 * i + k] ^ 2 * k) & 7);
}
NVN(nvnCommandBufferSetAlphaRef, void, NVNcommandBuffer *c, float r) { REC(c, OP_ALPHA_REF, p_alpha_ref)->ref = r; }
NVN(nvnCommandBufferSetLineWidth, void, NVNcommandBuffer *c, float w) {
    // Always record the first setting, even 1. A list can follow a wide line on any queue.
    if (!(w > 0) || !__builtin_isfinite(w) || CB(c)->line_width == w) return;
    memcpy(new_bind_state(c, 6, sizeof w), &w, sizeof w);
    CB(c)->line_width = w;
}
NVN(nvnCommandBufferSetPointSize, void, NVNcommandBuffer *c, float s) {   // the size of points whose vertex shader writes none
    if (s > 0 && __builtin_isfinite(s)) memcpy(new_bind_state(c, BIND_POINT_SIZE, sizeof s), &s, sizeof s);
}
NVN(nvnCommandBufferSetPrimitiveRestart, void, NVNcommandBuffer *c, uint32_t en, int idx) { *REC(c, OP_PRIM_RESTART, p_prim_restart) = (p_prim_restart){(en & 0xff) != 0, (uint32_t)idx}; }
static uint32_t exclusive_axis(int start, int extent) {
    int64_t lo = start < 0 ? 0 : start, hi = (int64_t)start + extent;
    if (hi > 65535) hi = 65535;
    return hi > lo ? (uint32_t)lo | ((uint32_t)hi << 16) : 0;
}
NVN_NOPROTO(nvnCommandBufferEnableExclusiveScissor, void, NVNcommandBuffer *c, NVNboolean on) {
    p_exclusive box = {16, (uint8_t)on != 0, 0};
    bind_state(c, 8, &box, sizeof box);
}
NVN_NOPROTO(nvnCommandBufferSetExclusiveScissors, void, NVNcommandBuffer *c, int first, int count, const int *boxes) {
    if (!boxes || (unsigned)first >= 16 || (unsigned)count > 16u - (unsigned)first) return;
    for (int i = 0; i < count; i++, boxes += 4) {
        p_exclusive box = {
            (uint32_t)(first + i), exclusive_axis(boxes[0], boxes[2]), exclusive_axis(boxes[1], boxes[3])};
        bind_state(c, 8, &box, sizeof box);
    }
}
NVN_NOPROTO(nvnCommandBufferSetExclusiveScissor, void, NVNcommandBuffer *c, int x, int y, int w, int h) {
    const int box[4] = {x, y, w, h};
    h_nvnCommandBufferSetExclusiveScissors(c, 0, 1, box);
}
NVN_NOPROTO(nvnCommandBufferSetProvokingVertexMode, void, NVNcommandBuffer *c, uint32_t mode) {
    uint32_t last = mode & 1;
    bind_state(c, 7, &last, sizeof last);
}
NVN(nvnCommandBufferSetPatchSize, void, NVNcommandBuffer *c, int size) { REC(c, OP_PATCH_SIZE, p_patch_size)->size = size; }
NVN(nvnCommandBufferSetInnerTessellationLevels, void, NVNcommandBuffer *c, const float *levels) {
    if (!levels) return;
    p_tess_inner value;
    memcpy(&value, levels, sizeof value);
    memcpy(REC(c, OP_TESS_INNER, p_tess_inner), &value, sizeof value);
}
NVN(nvnCommandBufferSetOuterTessellationLevels, void, NVNcommandBuffer *c, const float *levels) {
    if (!levels) return;
    p_tess_outer value;
    memcpy(&value, levels, sizeof value);
    memcpy(REC(c, OP_TESS_OUTER, p_tess_outer), &value, sizeof value);
}
// Rasterizer discard: draws run their vertex stage only (with transform feedback, the capture); recorded, and at replay such a draw rasterizes nothing
NVN(nvnCommandBufferSetRasterizerDiscard, void, NVNcommandBuffer *c, uint32_t en) { REC(c, OP_RAST_DISCARD, p_rast_discard)->on = (en & 0xff) != 0; }
NVN(nvnCommandBufferSetSampleMask, void, NVNcommandBuffer *c, int m) {
    // Even an all-ones reset may follow a masked draw in another list.
    uint32_t mask = (uint32_t)m & 0xffffu;
    bind_state(c, 9, &mask, sizeof mask);
}
NVN(nvnCommandBufferSetConservativeRasterEnable, void, NVNcommandBuffer *c, uint32_t en) {
    uint32_t on = (en & 255) != 0;
    bind_state(c, BIND_CONS_ENABLE, &on, sizeof on);
}
NVN(nvnCommandBufferSetConservativeRasterDilate, void, NVNcommandBuffer *c, float pixels) {
    // Round outward in quarter pixels and saturate before any integer conversion.
    uint32_t quarters = (pixels > 0) + (pixels > 0.25f) + (pixels > 0.5f);
    bind_state(c, BIND_CONS_DILATE, &quarters, sizeof quarters);
}
NVN_NOPROTO(nvnCommandBufferSetConservativeRasterMode, void, NVNcommandBuffer *c, uint32_t mode, uint32_t precision) {
    uint32_t policy = ((precision & 15) << 2) | (mode == 0 ? 0 : mode == 2 ? 2 : 1);
    bind_state(c, BIND_CONS_MODE, &policy, sizeof policy);
}
// Coarse shading (nvn_obj.h shading_st): no palette turns it off for the viewport
NVN_NOPROTO(nvnCommandBufferShadingRateImagePalette, void, NVNcommandBuffer *c, int view, int n, const uint32_t *entry) {
    if ((unsigned)view > 15 || (entry && (unsigned)n > 16)) { ONCE_LOG("[RED] ShadingRateImagePalette viewport %d, %d entries: ignored", view, n); return; }
    p_rate_palette p = {(uint32_t)view, entry != NULL, {0x55555555, 0x55555555}};
    if (entry) for (int i = 0; i < n; i++) p.rate[i >> 3] = (p.rate[i >> 3] & ~(15u << 4 * (i & 7))) | (entry[i] & 15) << 4 * (i & 7);
    bind_state(c, BIND_RATE_PALETTE, &p, sizeof p);
}
NVN_NOPROTO(nvnCommandBufferSetShadingRatePaletteMode, void, NVNcommandBuffer *c, uint32_t mode) { bind_state(c, BIND_RATE_MODE, &mode, sizeof mode); }
NVN_NOPROTO(nvnCommandBufferBindShadingRateImage, void, NVNcommandBuffer *c, const NVNtexture *t, const NVNtextureView *v) {
    (void)v; p_rate_image p = {t != NULL, 0, t};
    static int log = -1; if (log < 0) { const char *e = getenv("DM_VK_RATE_LOG"); log = e && atoi(e) > 0; }
    bind_state(c, BIND_RATE_IMAGE, &p, log ? sizeof p : sizeof p.on);
}
NVN_NOPROTO(nvnCommandBufferSetRepresentativeFragmentTest, void, NVNcommandBuffer *c, uint32_t enable) {
    uint32_t on = (enable & 255) != 0;
    bind_state(c, BIND_REPRESENTATIVE, &on, sizeof on);
}
NVN(nvnCommandBufferSetTiledCacheAction, void, NVNcommandBuffer *c, NVNtiledCacheAction a) { (void)c; (void)a; }        // Tegra tiled cache hint
// A bound target's contents may be discarded: they are undefined afterwards, so keeping them is correct (The Great Ace Attorney Chronicles discards colour target 0)
NVN(nvnCommandBufferDiscardColor, void, NVNcommandBuffer *c, int i) { (void)c; (void)i; }
NVN(nvnCommandBufferDiscardDepthStencil, void, NVNcommandBuffer *c) { (void)c; }
NVN(nvnCommandBufferSetTiledCacheTileSize, void, NVNcommandBuffer *c, int w, int h) { (void)c; (void)w; (void)h; }
NVN_NOPROTO(nvnCommandBufferSetColorReductionEnable, void, NVNcommandBuffer *c, uint32_t en) { (void)c; (void)en; }   // color compression hints
NVN_NOPROTO(nvnCommandBufferSetColorReductionThresholds, void, NVNcommandBuffer *c, int cls, const int *t) { (void)c; (void)cls; (void)t; }
// Resolve a multisample texture into a single-sample one (whole texture): recorded as a texture copy with DM_COPY_RESOLVE (vka_exec.c copy_t2t)
static void rec_downsample(NVNcommandBuffer *c, const NVNtexture *s, const NVNtextureView *sv, const NVNtexture *d, const NVNtextureView *dv, uint64_t ra) {
    p_copy_t2t *o = REC_SNAP(c, OP_COPY_T2T, p_copy_t2t, 2);
    o->src = tex_snap(o, SNAP_OFF(p_copy_t2t), 0, s, ra); o->dst = tex_snap(o, SNAP_OFF(p_copy_t2t), 1, d, ra);
    copy_view(&o->sv, &o->has_sv, sv); copy_view(&o->dv, &o->has_dv, dv);
    if (o->src) o->sr = (NVNcopyRegion){0, 0, 0, (int)o->src->d.width, (int)o->src->d.height, 1};
    if (o->dst) o->dr = (NVNcopyRegion){0, 0, 0, (int)o->dst->d.width, (int)o->dst->d.height, 1};
    o->flags = DM_COPY_RESOLVE;
}
NVN(nvnCommandBufferDownsample, void, NVNcommandBuffer *c, const NVNtexture *s, const NVNtexture *d) { rec_downsample(c, s, NULL, d, NULL, (uint64_t)__builtin_return_address(0)); }
NVN(nvnCommandBufferDownsampleTextureView, void, NVNcommandBuffer *c, const NVNtexture *s, const NVNtextureView *sv, const NVNtexture *d, const NVNtextureView *dv) {
    rec_downsample(c, s, sv, d, dv, (uint64_t)__builtin_return_address(0));
}
// Tiled resolves differ in Tegra cache scheduling, not the destination pixels. The host already treats the tiled-cache actions as hints; both forms keep the ordinary resolve ordering and snapshots.
NVN(nvnCommandBufferTiledDownsample, void, NVNcommandBuffer *c, const NVNtexture *s, const NVNtexture *d) { rec_downsample(c, s, NULL, d, NULL, (uint64_t)__builtin_return_address(0)); }
NVN(nvnCommandBufferTiledDownsampleTextureView, void, NVNcommandBuffer *c, const NVNtexture *s, const NVNtextureView *sv, const NVNtexture *d, const NVNtextureView *dv) {
    rec_downsample(c, s, sv, d, dv, (uint64_t)__builtin_return_address(0));
}

// CPU texture write (NVN WriteTexels): texture storage lives in pool memory in Tegra block-linear layout; decode the whole level → patch the region → re-encode.
// Write protection is lifted and the range marked dirty first, so the replay layer re-uploads it the next time it is used
// Non-3D textures: only the bytes inside the region are written, by block-linear address, without decoding the whole level. Metroid Dread's minimap (main+0x160e80) calls WriteTexels once per texel (a 1×1 region);
// previously every call decoded, patched and re-encoded the whole level, and after a few minutes the main thread spent whole frames there (frames stopped from 175 s). Returns −1 when the region is out of range or the format unsupported, falling back to the whole-level path
static int write_region_bl(const tex_t *t, unsigned level, unsigned layer, const NVNcopyRegion *r, const uint8_t *src, size_t row, int bw, int bh, int bpb) {
    uint32_t row_bytes, rows, slices, gbpb; uint64_t base; unsigned th, td;
    if (nvn_deswizzle_geom(&t->d, level, layer, &row_bytes, &rows, &slices, &base, &th, &td, &gbpb) || (int)gbpb != bpb || r->xoffset < 0 || r->yoffset < 0) return -1;
    uint32_t x0 = (uint32_t)(r->xoffset / bw) * (uint32_t)bpb, y0 = (uint32_t)(r->yoffset / bh);
    size_t wb = (size_t)((r->width + bw - 1) / bw) * (size_t)bpb, hb = (size_t)((r->height + bh - 1) / bh);
    if (x0 + wb > row_bytes || y0 + hb > rows) return -1;
    uint32_t lb = nvn_tex_level_gobs(&t->d, level) * 64; if (lb < row_bytes) lb = row_bytes;   // the row as laid out (padded in the tiled levels of a sparse texture or a packaged layout with width alignment)
    for (size_t y = 0; y < hb; y++)
        for (size_t x = 0; x < wb;) {   // 16-byte runs are contiguous within a GOB
            uint32_t bx = x0 + (uint32_t)x; size_t n = 16 - bx % 16; if (n > wb - x) n = wb - x;
            memcpy(t->mem + base + nvn_bl_offset(bx, y0 + (uint32_t)y, 0, lb, rows, th, td), src + y * row + x, n); x += n;
        }
    return 0;
}
static void write_texels(const tex_t *t, const view_t *v, const NVNcopyRegion *r, const uint8_t *src, size_t row, size_t img) {
    if (!t->mem) { LOG("[RED] WriteTexels: texture has no storage"); return; }
    int bw, bh, bpb = nvn_fmt_bpb(t->d.format, &bw, &bh);
    if (!bpb) { ONCE_LOG("[RED] WriteTexels: unknown format %#x", t->d.format); return; }
    unsigned level = v && v->set_levels ? (unsigned)v->base_level : 0, layer0 = v && v->set_layers ? (unsigned)v->min_layer : 0;
    int is3d = t->d.target == NVN_TEXTURE_TARGET_3D, nz = r->depth ? r->depth : 1;
    if (t->d.flags & (NVN_TEXTURE_FLAGS_LINEAR | NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET)) {
        // Linear storage has only one subresource. Its pitch and the caller's source pitch are independent.
        if (!src || is3d || level || layer0 || r->zoffset || nz != 1 || (t->pool && (t->pool->flags & NVN_MEMORY_POOL_FLAGS_VIRTUAL))) return;
        if (r->width <= 0 || r->height <= 0 || r->xoffset < 0 || r->yoffset < 0 || r->xoffset % bw || r->yoffset % bh ||
            (uint64_t)r->xoffset + r->width > t->d.width || (uint64_t)r->yoffset + r->height > t->d.height) return;
        size_t pitch = nvn_linear_pitch(t), x = (size_t)(r->xoffset / bw) * bpb, y = r->yoffset / bh;
        size_t wb = ((size_t)r->width + bw - 1) / bw * bpb, hb = ((size_t)r->height + bh - 1) / bh;
        if (!row) row = wb;
        if (row < wb || row > PTRDIFF_MAX / hb || x + wb > pitch) return;
        size_t off = y * pitch + x, span = (hb - 1) * pitch + wb;
        if (off > t->L.size || span > t->L.size - off) return;
        if (t->pool && (t->off < 0 || (uint64_t)t->off > t->pool->size || off + span > t->pool->size - t->off)) return;
        uint8_t *dst = t->mem + off;
        dm_guest_write_prepare(dst, span);
        if (pitch == wb && row == wb) memcpy(dst, src, span);
        else for (size_t i = 0; i < hb; i++) memcpy(dst + i * pitch, src + i * row, wb);
        mtl_tex_write_region(t, level, layer0, r, src, row, img ? img : row * hb);
        return;
    }
    if (!is3d) {
        size_t wb0 = (size_t)((r->width + bw - 1) / bw) * bpb, row0 = row ? row : wb0, img0 = img ? img : row0 * (size_t)((r->height + bh - 1) / bh);
        uint64_t lo = nvn_tex_level_offset(&t->d, level), hi = level + 1 < t->d.levels ? nvn_tex_level_offset(&t->d, level + 1) : t->L.layer_size;
        for (int z = 0; z < nz; z++) {
            unsigned ly = layer0 + (unsigned)(r->zoffset + z);
            if (hi > lo && (uint64_t)ly * t->L.layer_size + hi <= t->L.size)
                dm_guest_write_prepare(t->mem + (uint64_t)ly * t->L.layer_size + lo, hi - lo);
            else { dm_guest_write_prepare(t->mem, t->L.size); break; }   // a range not worked out: prepare all of it, as before
        }
        int ok = 1;
        for (int z = 0; z < nz && ok; z++) ok = !write_region_bl(t, level, layer0 + (unsigned)(r->zoffset + z), r, src + (size_t)z * img0, row0, bw, bh, bpb);
        if (ok) { mtl_tex_write_region(t, level, layer0, r, src, row0, img0); return; }
    }
    uint32_t lw = t->d.width >> level ? t->d.width >> level : 1, lh = t->d.height >> level ? t->d.height >> level : 1, lz = is3d ? (t->d.depth >> level ? t->d.depth >> level : 1) : 1;
    size_t lp = (size_t)((lw + bw - 1) / bw) * bpb, lr = (lh + bh - 1) / bh;
    size_t wb = (size_t)((r->width + bw - 1) / bw) * bpb, hb = (size_t)(r->height + bh - 1) / bh;
    // a region past the level would be written past the decoded copy
    if (r->xoffset < 0 || r->yoffset < 0 || r->zoffset < 0 || r->width < 0 || r->height < 0 || nz < 0 || (uint64_t)(r->xoffset / bw) * bpb + wb > lp || (uint64_t)(r->yoffset / bh) + hb > lr ||
        (is3d && (uint64_t)r->zoffset + nz > lz)) {
        ONCE_LOG("[RED] WriteTexels: region %d,%d,%d %dx%dx%d does not fit level %u (%ux%ux%u): left out", r->xoffset, r->yoffset, r->zoffset, r->width, r->height, nz, level, lw, lh, lz);
        return;
    }
    if (!row) row = wb;
    if (!img) img = row * hb;
    uint8_t *lin = malloc(lp * lr * lz); if (!lin) die("WriteTexels allocation failed");
    dm_guest_write_prepare(t->mem, t->L.size);
    // when the region is exactly the whole level (2D) every texel is overwritten, so the old content need not be decoded first (movies write whole frames; saves one deswizzle per 1080p frame)
    int whole = !is3d && !r->xoffset && !r->yoffset && (uint32_t)r->width == lw && (uint32_t)r->height == lh;
    for (int z = 0; z < nz; z++) {
        unsigned layer = is3d ? 0 : layer0 + (unsigned)(r->zoffset + z);
        if (((is3d && z == 0) || !is3d) && !whole) if (nvn_deswizzle(&t->d, level, layer, t->mem, lin, lp)) { ONCE_LOG("[RED] WriteTexels deswizzle failed (format %#x target %d)", t->d.format, t->d.target); free(lin); return; }
        uint8_t *dst = lin + (is3d ? (size_t)(r->zoffset + z) * lp * lr : 0) + (size_t)(r->yoffset / bh) * lp + (size_t)(r->xoffset / bw) * bpb;
        for (size_t y = 0; y < hb; y++) memcpy(dst + y * lp, src + (size_t)z * img + y * row, wb);
        if (!is3d || z == nz - 1) nvn_swizzle(&t->d, level, layer, lin, lp, t->mem);
    }
    free(lin);
    // A volume can have GPU-only neighbors that are absent from the re-swizzled storage.
    if (is3d) { mtl_tex_write_region(t, level, layer0, r, src, row, img); return; }
    mtl_tex_cpu_written(t);
}
NVN(nvnTextureWriteTexels, void, const NVNtexture *t, const NVNtextureView *v, const NVNcopyRegion *r, const void *src) { write_texels(CTX(t), (const view_t *)v, r, src, 0, 0); }
// with the source's row and image strides in bytes (0 = tightly packed, as WriteTexels)
NVN(nvnTextureWriteTexelsStrided, void, const NVNtexture *t, const NVNtextureView *v, const NVNcopyRegion *r, const void *src, ptrdiff_t row, ptrdiff_t img) {
    write_texels(CTX(t), (const view_t *)v, r, src, (size_t)row, (size_t)img);
}
// GPU copies into a texture the host uploads from its storage (tex_mtl_'s packaged textures: a packaged layout, CPU-written, or registered by tex_flush_upload / tex_dirty_upload and not
// resolved yet): the hardware's copy writes the storage, so the host writes the copied bytes there as well, and an upload from the storage later
// carries them. Yoshi's Crafted World's texture streamer re-creates a texture with more levels, copies the resident levels from the old texture on the GPU (Unreal's
// RHIAsyncReallocateTexture2D: nvnCommandBufferCopyTextureToTexture, a level at a time) and writes the new, finer levels from the CPU; uploaded from the storage, the copied levels held
// what the pool had there before (another texture's data, zeros), and the Yoshis' felt sampled speckles from the moment a level streamed in. −1 when the copy cannot be mirrored (3D,
// a format mismatch, a region out of range): the GPU copy alone then stands until the next upload
static int mirror_prepare(const tex_t *t, unsigned level, unsigned layer) {   // unprotect (and mark written) the storage of one level of one layer
    uint64_t lo = nvn_tex_level_offset(&t->d, level), hi = level + 1 < t->d.levels ? nvn_tex_level_offset(&t->d, level + 1) : t->L.layer_size;
    if (hi <= lo || hi > t->L.layer_size || (uint64_t)layer * t->L.layer_size + hi > t->L.size) return -1;
    dm_guest_write_prepare(t->mem + (uint64_t)layer * t->L.layer_size + lo, hi - lo);
    return 0;
}
int nvn_tex_mirror_b2t(const tex_t *t, unsigned level, unsigned layer0, const NVNcopyRegion *r, const uint8_t *src, size_t row, size_t img) {
    int bw, bh, bpb = nvn_fmt_bpb(t->d.format, &bw, &bh);
    if (!t->mem || !bpb || t->d.target == NVN_TEXTURE_TARGET_3D || level >= t->d.levels) return -1;
    int nz = r->depth ? r->depth : 1;
    for (int z = 0; z < nz; z++) {
        unsigned layer = layer0 + (unsigned)(r->zoffset + z);
        if (mirror_prepare(t, level, layer) || write_region_bl(t, level, layer, r, src + (size_t)z * img, row, bw, bh, bpb)) return -1;
    }
    return 0;
}
int nvn_tex_mirror_t2t(const tex_t *s, unsigned sl, unsigned ss, const NVNcopyRegion *sr, const tex_t *d, unsigned dl, unsigned ds, const NVNcopyRegion *dr) {
    int bw, bh, bpb = nvn_fmt_bpb(s->d.format, &bw, &bh), dbw, dbh, dbpb = nvn_fmt_bpb(d->d.format, &dbw, &dbh);
    if (!s->mem || !d->mem || !bpb || bpb != dbpb || bw != dbw || bh != dbh || s->d.target == NVN_TEXTURE_TARGET_3D || d->d.target == NVN_TEXTURE_TARGET_3D) return -1;
    if (sl >= s->d.levels || dl >= d->d.levels || sr->width != dr->width || sr->height != dr->height || sr->xoffset < 0 || sr->yoffset < 0) return -1;
    uint32_t lw = s->d.width >> sl ? s->d.width >> sl : 1, lh = s->d.height >> sl ? s->d.height >> sl : 1;
    size_t lp = (size_t)((lw + bw - 1) / bw) * bpb, lr = (lh + bh - 1) / bh, x0 = (size_t)(sr->xoffset / bw) * bpb, y0 = (size_t)(sr->yoffset / bh);
    if (x0 + (size_t)((sr->width + bw - 1) / bw) * bpb > lp || y0 + (size_t)((sr->height + bh - 1) / bh) > lr) return -1;
    uint8_t *lin = malloc(lp * lr); if (!lin) return -1;
    int nz = sr->depth ? sr->depth : 1, ok = 1;
    for (int z = 0; z < nz && ok; z++) {
        unsigned layer = ds + (unsigned)(dr->zoffset + z);
        ok = !nvn_deswizzle(&s->d, sl, ss + (unsigned)(sr->zoffset + z), s->mem, lin, lp) && !mirror_prepare(d, dl, layer) && !write_region_bl(d, dl, layer, dr, lin + y0 * lp + x0, lp, bw, bh, bpb);
    }
    free(lin);
    return ok ? 0 : -1;
}
// The movie decoder's native-texture output (DecoderMode 2, hle_movie.c): a whole frame into level 0 of the client texture, as WriteTexels does; returns the texture format, or −1 when the object is not a texture
int nvn_host_write_texture(const void *nvntex, const void *src, int w, int h, size_t row, int *tw, int *th) {
    const tex_t *t = nvntex;
    uint32_t mg = 0;   // the value the client gives is not necessarily a pointer: test-read first
    if (!t || (uintptr_t)t & 7 || plat_mem_read((uint64_t)(uintptr_t)t, &mg, 4)) return -1;
    if (t->magic != MAGIC('T', 'E', 'X', 0)) return -1;
    if (tw) *tw = (int)t->d.width;
    if (th) *th = (int)t->d.height;
    if (src) { NVNcopyRegion r = {0, 0, 0, w, h, 1}; write_texels(t, NULL, &r, src, row, 0); }
    return (int)t->d.format;
}
// work the host finished on the CPU: the sync object counts as signalled at once (fence 0 is always complete)
int nvn_host_signal_sync(void *nvnsync) {
    sync_t *o = nvnsync;
    if (!o || o->magic != MAGIC('S', 'Y', 'N', 'C')) return -1;
    o->fence = 0; o->fenced = 1; return 0;
}
NVN(nvnTextureFlushTexels, void, const NVNtexture *t, const NVNtextureView *v, const NVNcopyRegion *r) { (void)t; (void)v; (void)r; }   // unified memory + dirty page tracking: nothing to flush

// Advanced blend destination normalization is observable via the object. Vulkan blending still uses its existing subset.
NVN(nvnBlendStateSetAdvancedNormalizedDst, void, NVNblendState *s, uint32_t normalized) { ST(blend_st, s)->adv_unnormalized = !B(normalized); }
NVN(nvnBlendStateGetAdvancedNormalizedDst, NVNboolean, const NVNblendState *s) { return !((const blend_st *)s)->adv_unnormalized; }

// Store the opaque GL name in the builder only. No external image is imported.
NVN(nvnTextureBuilderSetGLTextureName, void, NVNtextureBuilder *b, uint32_t name) { TB(b)->gl_name = name; }
NVN(nvnTextureBuilderGetGLTextureName, uint32_t, const NVNtextureBuilder *b) { return ((const tex_builder_t *)b)->gl_name; }

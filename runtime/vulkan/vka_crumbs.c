// Replay, one part: marks the GPU leaves while it works, so a lost device tells which command it was in
#if defined(__ANDROID__)
#include "vka_exec_parts.h"
// ---------- GPU breadcrumbs ----------
// Mario Kart World 1.8.0 on Turnip V39 lost the device loading into the race with GPU waits on; the driver has no VK_EXT_device_fault, and the GPU-wait trace shows the
// scheduler right to the end, so which command faulted was not known. DM_VK_CRUMBS (restart; default 0 = off): at every part's start and end of a submission (1), and
// before every dispatch and after every render pass (2), the GPU writes the next number into a host-visible ring (a full barrier before the fill: everything recorded
// before it has finished when it lands; a barrier to the host after it); the CPU keeps what each number stands for (the submission, its queue, the part, the dispatch's
// shader key, the pass's size). When a GPU hang is declared the ring is read straight from memory (no driver call: the device is lost) and the last number the GPU wrote
// and the ones recorded after it are printed (vka_exec_hang_report): the fault lies in what was recorded between the last one written and the next. Level 2 costs two
// barriers a dispatch and a pass (timing changes; the barriers order nothing the game needs)
enum { CRUMB_N = 4096 };
// Level 3 only. The recorder owns both rings, paired by the pre-dispatch marker.
static vka_dispatch_note g_dispatch_notes[CRUMB_N];
static crumb_source g_dispatch_sources[CRUMB_N];

typedef struct { uint64_t fence, q, key, frame; uint32_t kind, part; } crumb_t;
static crumb_t g_crumb[CRUMB_N];
static uint32_t g_crumb_id;
uint64_t g_crumb_fence;
vka_span g_crumb_buf;
int g_crumb_lv = -1;   // g_crumb_fence: the fence of the submission being committed (sub_commit clears g_cur_fence first)
static dispatch_watch *g_watch;
const uint8_t *g_watch_next;
uint64_t vka_mem_gen(void);
// Level 5 also records two-buffer, one-group kernels across list boundaries.
// Bounded descriptor prefixes can contain counts on either side of a 64-byte
// alignment boundary. No command lookahead or host read is needed for them.
enum { PREFIX_WORDS = 26, PREFIX_TAPS = 4, PREFIX_STRIDE = 4 * PREFIX_WORDS + PREFIX_TAPS };
typedef struct { uint32_t binding, offset, mask; } prefix_tap;
static prefix_tap g_taps[PREFIX_TAPS];
static unsigned g_ntaps;
static void prefix_parse(const char *s) {
    g_ntaps = 0;
    const char *p = strchr(s, ',');
    while (p && g_ntaps < PREFIX_TAPS) {
        uint32_t v[3];
        for (unsigned i = 0; i < 3; i++) {
            if (p[0] != (i ? ':' : ',') || p[1] < '0' || p[1] > '9') goto bad;
            char *end;
            unsigned long long x = strtoull(p + 1, &end, 10);
            if (x > UINT32_MAX || end == p + 1) goto bad;
            v[i] = (uint32_t)x;
            p = end;
        }
        if ((v[1] & 3) || !v[2]) goto bad;
        g_taps[g_ntaps++] = (prefix_tap){v[0], v[1], v[2]};
        if (!*p) return;
    }
    if (!p) return;
bad:
    g_ntaps = 0;
}
static unsigned prefix_words(const crumb_range *r) {
    if (!r->buf || r->buf == g_crumb_buf.buf || (r->off & 3) || r->size == UINT64_MAX ||
        r->size > UINT64_MAX - r->off) return 0;
    return r->size / 4 < PREFIX_WORDS ? (unsigned)(r->size / 4) : PREFIX_WORDS;
}
// Level 6 only. Keep every indirect sample. Fill spare slots with the
// first three words of writable ranges, excluding already captured pairs.
static void watch_starts(dispatch_watch *w, const crumb_source *s) {
    for (unsigned i = 0; i < s->n; ++i) {
        const crumb_range *r = &s->range[i];
        if (r->intent != 2 || prefix_words(r) < 3) continue;
        unsigned j = 0;
        for (; j < w->count; ++j) {
            const watch_record *a = &w->records[j];
            if (s->range[a->range].buf == r->buf && a->off == r->off) break;
        }
        if (j < w->count) continue;
        if (j >= WATCH_COUNT) { w->clipped = 1; return; }
        w->records[w->count++] = (watch_record){i, r->off};
    }
}
static int prefix_pair(unsigned k) {
    const vka_dispatch_note *n = &g_dispatch_notes[k];
    return g_crumb_lv >= 5 && !n->indirect && n->groups[0] == 1 && n->groups[1] == 1 && n->groups[2] == 1 &&
           n->storage == 2 && g_dispatch_sources[k].n == 2;
}
static VkDeviceSize prefix_start(unsigned k) {
    return CRUMB_N * (4 + WATCH_WORDS) + k * PREFIX_STRIDE;
}
static void prefix_copy(VkCommandBuffer cb, unsigned k, int after) {
    VkDeviceSize dst = g_crumb_buf.off + 4 * prefix_start(k);
    for (unsigned i = 0; i < 2; i++) {
        const crumb_range *r = &g_dispatch_sources[k].range[i];
        unsigned len = prefix_words(r);
        if (!len) continue;
        VkBufferCopy c = {r->off, dst + 4 * PREFIX_WORDS * (2 * i + after), len * 4};
        vk.vkCmdCopyBuffer(cb, r->buf, g_crumb_buf.buf, 1, &c);
    }
}
static void prefix_uniforms(VkCommandBuffer cb, unsigned k, const VkWriteDescriptorSet *writes, uint32_t count,
                            VkBuffer sink, VkDeviceSize sink_off) {
    dispatch_watch *w = &g_watch[k];
    w->tapped = 0;
    for (unsigned j = 0; j < g_ntaps; j++) {
        prefix_tap t = g_taps[j];
        for (uint32_t i = 0; i < count; i++) {
            if (writes[i].descriptorType != VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER || writes[i].dstBinding != t.binding) continue;
            const VkDescriptorBufferInfo *b = writes[i].pBufferInfo;
            if (!b || !b->buffer || b->buffer == g_crumb_buf.buf || (b->buffer == sink && b->offset == sink_off) ||
                (b->offset & 3) || b->range == UINT64_MAX || b->range > UINT64_MAX - b->offset ||
                t.offset >= b->range || b->range - t.offset < 4) break;
            VkBufferCopy c = {b->offset + t.offset, g_crumb_buf.off + 4 * (prefix_start(k) + 4 * PREFIX_WORDS + j), 4};
            vk.vkCmdCopyBuffer(cb, b->buffer, g_crumb_buf.buf, 1, &c);
            w->tapped |= 1u << j;
            break;
        }
    }
}
// Level 5. Keep recent buffer operations on the recorder only. The next
// marker bounds the recording interval, not the point of GPU completion.
typedef struct {
    VkBuffer buf;
    VkDeviceSize off, bytes;
    uint64_t pages, segments;
    uint32_t next;
    const char *op;
} prefix_transfer;
static prefix_transfer *g_transfers;
static unsigned g_transfer_at, g_transfer_n;
__attribute__((visibility("hidden"))) void prefix_transfer_note(VkBuffer b, VkDeviceSize off, VkDeviceSize bytes, const char *op) {
    if (!g_transfers || !b || bytes < 4 || off > UINT64_MAX - bytes || g_crumb_id == UINT32_MAX) return;
    g_transfers[g_transfer_at++ % CRUMB_N] =
        (prefix_transfer){b, off, bytes, nvn_sparse_gen(), vka_mem_gen(), g_crumb_id + 1, op};
    if (g_transfer_n < CRUMB_N) g_transfer_n++;
}

// Missing runs have no guaranteed Vulkan destination. Compare the skipped
// suffix in guest coordinates only. Even equal generation samples cannot
// prove allocation identity, completion or the contents of either range.
enum { PREFIX_DROP_N = 256 };
typedef struct {
    uint64_t dst, bytes, pages, segments;
    uint32_t next, missing;
    const char *op;
} prefix_drop;
static struct {
    uint64_t guest[CRUMB_N][2];
    prefix_drop ring[PREFIX_DROP_N];
    unsigned at, n;
} *g_drops;
void prefix_dropped(uint64_t dst, uint64_t bytes, const char *op, unsigned missing) {
    if (!g_drops || !dst || !bytes || dst > UINT64_MAX - bytes || g_crumb_id == UINT32_MAX) return;
    g_drops->ring[g_drops->at++ % PREFIX_DROP_N] =
        (prefix_drop){dst, bytes, nvn_sparse_gen(), vka_mem_gen(), g_crumb_id + 1, missing, op};
    if (g_drops->n < PREFIX_DROP_N) g_drops->n++;
}
// Only an actual abandonment belongs here. A failed staging allocation
// may still emit the entire update through vkCmdUpdateBuffer.
__attribute__((visibility("hidden"))) void prefix_update_drop(uint64_t dst, uint64_t n, uint64_t issued, const char *op) {
    if (g_crumb_lv == 6 && dst && issued < n && dst <= UINT64_MAX - n)
        prefix_dropped(dst + issued, n - issued, op, 2);
}
static void prefix_dropped_history(uint32_t id, unsigned which, unsigned origin, unsigned byte,
                                   const volatile uint32_t *m) {
    if (!g_drops || which >= 2 || !id || id > g_crumb_id) return;
    unsigned k = id % CRUMB_N;
    uint64_t base = g_drops->guest[k][which], rel = (uint64_t)origin + byte;
    const dispatch_watch *w = &g_watch[k];
    const crumb_range *r = &g_dispatch_sources[k].range[which];
    if (!base || r->size < 4 || rel > r->size - 4 || base > UINT64_MAX - r->size) return;
    uint64_t word = base + rel;
    unsigned found = 0, changed = 0;
    for (unsigned i = 0; i < g_drops->n; i++) {
        const prefix_drop *d = &g_drops->ring[(g_drops->at - 1 - i) % PREFIX_DROP_N];
        if (d->next > id || g_crumb_id - d->next >= CRUMB_N - 1 - (g_crumb_id == UINT32_MAX) ||
            m[d->next % CRUMB_N] != d->next || d->dst >= word + 4 || word >= d->dst + d->bytes) continue;
        uint64_t lo = word > d->dst ? word : d->dst, hi = word + 4 < d->dst + d->bytes ? word + 4 : d->dst + d->bytes;
        int different = d->pages != w->pages || d->segments != w->segments;
        changed += different;
        if (++found <= 4)
            VRED("dispatch input %u byte %u droppedGuestOnly %s missing %s beforeMarker %u skippedBytes %llu overlap %u globalGenerationDiff %d",
                 id, byte, d->op, d->missing == 1 ? "src" : d->missing == 2 ? "dst" : "both", d->next,
                 (unsigned long long)d->bytes, (unsigned)(hi - lo), different);
    }
    VRED("dispatch input %u byte %u skippedGuestMatches %u globalGenerationDiff %u retainedDrops %u",
         id, byte, found, changed, g_drops->n);
}

static void prefix_binding(unsigned id, unsigned i, uint32_t binding) {
    const uint64_t *p = g_watch[id % CRUMB_N].meta[i];
    VRED("dispatch input %u binding %u captured %u kind %u ok %u translated %u changed %u requested %llu actual %llu pageBefore %llu pageAfter %llu",
         id, binding, (unsigned)!!p[0], (unsigned)(p[0] >> 8) & 255, (unsigned)p[0] & 1, (unsigned)(p[0] >> 1) & 1,
         (unsigned)(p[0] >> 4) & 1, (unsigned long long)p[1], (unsigned long long)p[2],
         (unsigned long long)p[3], (unsigned long long)p[4]);
    if (p[5]) VRED("dispatch storage history %u binding %u exact prior writable fallback %s at %u shader %016llx binding %u page %llu %s",
                   id, binding, ((p[7] >> 32) & 15) == 4 ? "null" : "sink", (unsigned)p[5], (unsigned long long)p[6],
                   (unsigned)p[7], (unsigned long long)p[3], (p[7] >> 36) ? "indirect-unknown" : "direct");
}

// Read only the existing captures. An overlap is a candidate, not a
// write. A changed mapping or a missing end marker weakens the evidence.
static void prefix_history(uint32_t id, unsigned which, unsigned origin, const volatile uint32_t *m,
                           unsigned byte, uint32_t value) {
    unsigned k = id % CRUMB_N;
    const crumb_range *r = &g_dispatch_sources[k].range[which];
    const dispatch_watch *now = &g_watch[k];
    VkDeviceSize off = r->off + origin + byte;
    prefix_dropped_history(id, which, origin, byte, m);
    unsigned active = 0, unstable = 0, sampled = 0, changes = 0, omitted = 0, transfers = 0, shown[2][5] = {0};
    unsigned starts[2][3] = {0}, related = 0, writes = 0, observed = 0;
    for (unsigned i = 0; i < g_transfer_n; i++) {
        const prefix_transfer *t = &g_transfers[(g_transfer_at - 1 - i) % CRUMB_N];
        if (t->buf != r->buf || off < t->off || off - t->off > t->bytes - 4 ||
            t->next > id || g_crumb_id - t->next >= CRUMB_N - 1 || m[t->next % CRUMB_N] != t->next) continue;
        if (++transfers <= 4)
            VRED("dispatch input %u byte %u transfer %s beforeMarker %u relative %llu bytes %llu generationEqual %d",
                 id, byte, t->op, t->next, (unsigned long long)(off - t->off), (unsigned long long)t->bytes,
                 t->pages == now->pages && t->segments == now->segments);
    }
    const uint32_t *lim = V.props.limits.maxComputeWorkGroupCount;
    for (uint32_t back = 2; back < CRUMB_N && back < id; back++) {
        uint32_t prev = id - back, slot = prev % CRUMB_N, end = (prev + 1) % CRUMB_N;
        if (g_crumb_id - prev >= CRUMB_N - 1 - (g_crumb_id == UINT32_MAX) || m[slot] != prev ||
            g_crumb[slot].kind != CR_DISPATCH || m[end] != prev + 1 || g_crumb[end].kind != CR_DISPATCH_END ||
            g_crumb[slot].key != g_crumb[end].key) continue;
        const crumb_source *s = &g_dispatch_sources[slot];
        const vka_dispatch_note *n = &g_dispatch_notes[slot];
        if (n->indirect > 2 || (n->indirect && !s->buf)) continue;
        const volatile uint32_t *g = n->indirect ? m + CRUMB_N + slot * 3 : n->groups;
        int empty = !g[0] || !g[1] || !g[2];
        if ((empty && (g_crumb_lv < 6 || byte)) || g[0] > lim[0] || g[1] > lim[1] || g[2] > lim[2] ||
            (!n->indirect && (g[0] > INT32_MAX || g[1] > INT32_MAX || g[2] > INT32_MAX))) continue;
        omitted += s->omitted;
        const dispatch_watch *w = &g_watch[slot];
        int same = w->pages == now->pages && w->segments == now->segments;
        for (unsigned i = 0; i < s->n; i++) {
            const crumb_range *a = &s->range[i];
            if (a->buf != r->buf || off < a->off || a->size < 4 || off - a->off > a->size - 4) continue;
            VkDeviceSize rel = off - a->off;
            const volatile uint32_t *p = NULL;
            unsigned step = 0;
            if (prefix_pair(slot) && !(rel & 3) && rel / 4 < prefix_words(a)) {
                p = m + prefix_start(slot) + 2 * i * PREFIX_WORDS + rel / 4;
                step = PREFIX_WORDS;
            }
            for (unsigned j = 0; !p && j < w->count; j++) {
                watch_record rec = w->records[j];
                if (s->range[rec.range].buf != a->buf || off < rec.off || off - rec.off > 8 || ((off - rec.off) & 3)) continue;
                p = m + CRUMB_N * 4 + slot * WATCH_WORDS + 6 * j + (off - rec.off) / 4;
                step = 3;
            }
            uint32_t before = p ? p[0] : 0, after = p ? p[step] : 0;
            int changed = before != after;
            if (g_crumb_lv >= 6 && !byte) {
                if (!rel && a->intent <= 2 && ++starts[empty][a->intent] <= 12)
                    VRED("dispatch origin %u prior %u shader %016llx binding %u intent %u empty %d groups %u,%u,%u indirect %u size %llu fallback %u first %u generationEqual %d sampled %d before %u after %u",
                         id, prev, (unsigned long long)g_crumb[slot].key, a->binding, a->intent, empty,
                         g[0], g[1], g[2], n->indirect, (unsigned long long)a->size, n->fallback, n->first,
                         same, p != NULL, before, after);
                if (rel && a->intent == 2 && ++related <= 8)
                    VRED("dispatch origin %u broad %u shader %016llx binding %u relative %llu size %llu empty %d generationEqual %d",
                         id, prev, (unsigned long long)g_crumb[slot].key, a->binding, (unsigned long long)rel,
                         (unsigned long long)a->size, empty, same);
                if (a->intent == 2 && !empty) { ++writes; observed += p != NULL; }
            }
            if (empty) continue;
            active++;
            unstable += !same;
            sampled += p != NULL;
            changes += changed;
            if (++shown[same][p ? 1 + changed + 2 * (after == value) : 0] > (same ? 4 : 1)) continue;
            VRED("dispatch input %u byte %u prior %u shader %016llx binding %u relative %llu groups %u,%u,%u generationEqual %d sampled %d changed %d afterMatches %d",
                 id, byte, prev, (unsigned long long)g_crumb[slot].key, a->binding, (unsigned long long)rel,
                 g[0], g[1], g[2], same, p != NULL, changed, p && after == value);
            if (p) VRED("dispatch input %u byte %u prior %u before %u after %u", id, byte, prev, before, after);
        }
    }
    if (g_crumb_lv >= 6 && !byte)
        VRED("dispatch origin %u exact unknown %u read %u writable %u emptyUnknown %u emptyRead %u emptyWritable %u broadWritable %u activeWritable %u sampledWritable %u",
             id, starts[0][0], starts[0][1], starts[0][2], starts[1][0], starts[1][1], starts[1][2], related, writes, observed);
    VRED("dispatch input %u byte %u activeRanges %u sampled %u changed %u differentGeneration %u omitted %u transfers %u retained %u",
         id, byte, active, sampled, changes, unstable, omitted, transfers, g_transfer_n);
}

// Compare earlier completed uses of the same shader and pair of bindings.
// The shader may still use a different mode or backing allocation.
static void prefix_neighbors(uint32_t id, unsigned which, unsigned output, const volatile uint32_t *m) {
    if (g_ntaps < 2 || g_taps[1].mask >= PREFIX_WORDS * 4) return;
    unsigned k = id % CRUMB_N, count = 0, high = 0, over = 0, zeros = 0, examples[2] = {0};
    if (!(g_watch[k].tapped & 2) || (m[prefix_start(k) + 4 * PREFIX_WORDS + 1] & g_taps[1].mask) != output) return;
    const crumb_source *cur = &g_dispatch_sources[k];
    for (uint32_t back = 2; back < CRUMB_N && back < id; back++) {
        uint32_t prev = id - back, slot = prev % CRUMB_N, end = (prev + 1) % CRUMB_N;
        if (g_crumb_id - prev >= CRUMB_N - 1 - (g_crumb_id == UINT32_MAX) || m[slot] != prev ||
            g_crumb[slot].kind != CR_DISPATCH || m[end] != prev + 1 || g_crumb[end].kind != CR_DISPATCH_END ||
            g_crumb[slot].key != g_crumb[end].key || g_crumb[slot].key != g_crumb[k].key ||
            !prefix_pair(slot) || (g_watch[slot].tapped & 3) != 3) continue;
        const crumb_range *a = &g_dispatch_sources[slot].range[which], *b = &g_dispatch_sources[slot].range[1-which];
        if (cur->range[which].binding != a->binding || cur->range[1-which].binding != b->binding) continue;
        const volatile uint32_t *p = m + prefix_start(slot);
        unsigned x = p[4 * PREFIX_WORDS] & g_taps[0].mask, y = p[4 * PREFIX_WORDS + 1] & g_taps[1].mask;
        if (((x | y) & 3) || x/4 >= prefix_words(a) || y/4 + 2 >= prefix_words(b)) continue;
        if (a->buf == b->buf && a->off + x < b->off + y + 12 && b->off + y < a->off + x + 4) continue;
        uint32_t n = p[2 * which * PREFIX_WORDS + x/4];
        const volatile uint32_t *xyz = p + (3 - 2 * which) * PREFIX_WORDS + y/4;
        if (xyz[1] != 1 || xyz[2] != 1) continue;
        unsigned large = xyz[0] > V.props.limits.maxComputeWorkGroupCount[0];
        count++;
        high += n >> 31;
        over += large;
        zeros += !xyz[0];
        if (++examples[large] <= 2)
            VRED("dispatch input %u comparison %u origin %u first %u outputX %u", id, prev, x, n, xyz[0]);
    }
    VRED("dispatch input %u comparable %u topBit %u overLimit %u zero %u", id, count, high, over, zeros);
}

// Only report a completed interval around a storage prefix covering the
// failed argument. An unchanged word cannot rule out a same-value store.
static void prefix_report(uint32_t prev, unsigned k, const crumb_source *target,
                          const volatile uint32_t *m, const volatile uint32_t *groups,
                          int stable, unsigned shown_by_kind[2][2]) {
    const crumb_source *s = &g_dispatch_sources[k];
    const volatile uint32_t *base = m + prefix_start(k);
    for (unsigned i = 0; i < 2; i++) {
        const crumb_range *r = &s->range[i];
        unsigned len = prefix_words(r);
        if (len < 3 || r->buf != target->buf || r->off > target->off) continue;
        VkDeviceSize d = target->off - r->off;
        if ((d & 3) || d / 4 > len - 3) continue;
        const volatile uint32_t *a = base + 2 * i * PREFIX_WORDS + d / 4, *b = a + PREFIX_WORDS;
        int diff = a[0] != b[0] || a[1] != b[1] || a[2] != b[2];
        int match = b[0] == groups[0] && b[1] == groups[1] && b[2] == groups[2];
        // A recent reuse of the range must not bury an older stable match.
        if (++shown_by_kind[stable && match][diff] > 4) continue;
        VRED("dispatch prefix %u shader %016llx binding %u relative %u changed %d afterMatches %d generationEqual %d before %u,%u,%u after %u,%u,%u",
             prev, (unsigned long long)g_crumb[k].key, r->binding, (unsigned)d, diff, match, stable,
             a[0], a[1], a[2], b[0], b[1], b[2]);
        const crumb_range *peer = &s->range[1-i];
        if (!match || !stable) continue;
        for (unsigned j = 0; j < g_ntaps; j++) if (g_watch[k].tapped & (1u << j))
            VRED("dispatch prefix %u uniform %u byte %u mask %u value %u", prev, g_taps[j].binding,
                 g_taps[j].offset, g_taps[j].mask, base[4 * PREFIX_WORDS + j] & g_taps[j].mask);
        unsigned words = prefix_words(peer);
        if (!words || (r->buf == peer->buf && r->off < peer->off + 4 * words && peer->off < r->off + 4 * len)) continue;
        const volatile uint32_t *p = base + 2 * (1-i) * PREFIX_WORDS;
        // A small masked byte offset selected by the first probe can
        // identify the counter origin even when the counter stays intact.
        if ((g_watch[k].tapped & 1) && g_taps[0].mask < 4 * PREFIX_WORDS) {
            uint32_t origin = base[4 * PREFIX_WORDS] & g_taps[0].mask;
            unsigned j = origin / 4;
            int history = diff;
            if (history && !(origin & 3) && j < words) {
                prefix_binding(prev, i, r->binding);
                prefix_binding(prev, 1-i, peer->binding);
                prefix_history(prev, 1-i, origin, m, 0, p[j]);
                if (j + 10 < words) prefix_history(prev, 1-i, origin, m, 40, p[j+10]);
                prefix_neighbors(prev, 1-i, (unsigned)d, m);
            }
            if (!(origin & 3) && j + 10 < words)
                VRED("dispatch prefix %u peer %u counterOrigin %u first %u second %u byte40 %u",
                     prev, peer->binding, origin, p[j], p[j+1], p[j+10]);
            else if (!(origin & 3) && j + 1 < words)
                VRED("dispatch prefix %u peer %u counterOrigin %u first %u second %u",
                     prev, peer->binding, origin, p[j], p[j+1]);
        }
        if (!diff && !(g_watch[k].tapped & 1)) continue;
        unsigned shown = 0;
        for (unsigned j = 0; j < words && shown < 6; j++) {
            if (!p[j] || p[j + PREFIX_WORDS]) continue;
            VRED("dispatch prefix %u peer %u byte %u cleared %u", prev, peer->binding, j * 4, p[j]);
            shown++;
        }
        // Identify counter candidates including unmodified values. Report
        // arithmetic matches only, across power-of-two workload sizes.
        for (unsigned j = 0, n = 0; j < words && n < 4; j++) {
            uint32_t x = p[j];
            for (unsigned shift = 0; x && shift <= 10; shift++) {
                if (1 + ((x - 1) >> shift) != groups[0]) continue;
                VRED("dispatch prefix %u peer %u byte %u value %u roundedBy %u", prev, peer->binding, j * 4, x, 1u << shift);
                n++;
                break;
            }
        }
    }
}

static void watch_copy(VkCommandBuffer cb, unsigned slot, int after) {
    const dispatch_watch *w = &g_watch[slot];
    int pair = prefix_pair(slot);
    if (!w->count && !pair) return;
    VkMemoryBarrier b = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT,
                         .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT};
    vk.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &b, 0, NULL, 0, NULL);
    if (pair) prefix_copy(cb, slot, after);
    VkDeviceSize base = g_crumb_buf.off + CRUMB_N * 16 + slot * WATCH_WORDS * 4;
    for (unsigned j = 0; j < w->count; j++) {
        watch_record rec = w->records[j];
        VkBuffer buf = g_dispatch_sources[slot].range[rec.range].buf;
        VkBufferCopy region = {rec.off, base + j * 24 + after * 12, 12};
        vk.vkCmdCopyBuffer(cb, buf, g_crumb_buf.buf, 1, &region);
    }
}
// An identical before/after sample can also mean a same-value store.
// Map versions are global. A change downgrades evidence even for a harmless remap.
static void watch_report(uint32_t id, const volatile uint32_t *m, const volatile uint32_t *groups) {
    const crumb_source *target = &g_dispatch_sources[id % CRUMB_N];
    const dispatch_watch *now = &g_watch[id % CRUMB_N];
    unsigned sampled = 0, changed = 0, equal = 0, unstable = 0, clipped = 0, unchanged = 0, prefix_shown[2][2] = {0};
    for (uint32_t back = 2; back < CRUMB_N && back < id; back++) {
        uint32_t prev = id - back, k = prev % CRUMB_N, end = (prev + 1) % CRUMB_N;
        if (g_crumb_id - prev >= CRUMB_N - 1 - (g_crumb_id == UINT32_MAX) || m[k] != prev || g_crumb[k].kind != CR_DISPATCH ||
            m[end] != prev + 1 || g_crumb[end].kind != CR_DISPATCH_END || g_crumb[k].key != g_crumb[end].key) continue;
        const dispatch_watch *w = &g_watch[k];
        if (prefix_pair(k))
            prefix_report(prev, k, target, m, groups, w->pages == now->pages && w->segments == now->segments,
                          prefix_shown);
        clipped += w->clipped;
        for (unsigned j = 0; j < w->count; j++) {
            watch_record rec = w->records[j];
            const crumb_range *r = &g_dispatch_sources[k].range[rec.range];
            if (r->buf != target->buf || rec.off != target->off) continue;
            const volatile uint32_t *a = m + CRUMB_N * 4 + k * WATCH_WORDS + 6 * j;
            int diff = a[0] != a[3] || a[1] != a[4] || a[2] != a[5];
            int match = a[3] == groups[0] && a[4] == groups[1] && a[5] == groups[2];
            int stable = w->pages == now->pages && w->segments == now->segments;
            sampled++;
            changed += diff;
            equal += match;
            unstable += !stable;
            if ((diff && changed <= 8) || (!diff && unchanged++ < 2))
                VRED("dispatch watch %u shader %016llx binding %u relative %llu changed %d afterMatches %d generationEqual %d before %u,%u,%u after %u,%u,%u",
                    prev, (unsigned long long)g_crumb[k].key, r->binding, (unsigned long long)(rec.off - r->off),
                    diff, match, stable, a[0], a[1], a[2], a[3], a[4], a[5]);
        }
    }
    VRED("dispatch watched %u sampled %u changed %u afterMatches %u generationChanges %u clippedScans %u",
        id, sampled, changed, equal, unstable, clipped);
}

int vka_crumbs_level(void) {
    if (g_crumb_lv < 0) {
        const char *e = getenv("DM_VK_CRUMBS"); int lv = e && *e ? atoi(e) : 0;
        if (lv >= 5) prefix_parse(e);
        if (lv >= 4) {
            g_watch = calloc(CRUMB_N, sizeof *g_watch);
            if (!g_watch || !vka_static(CRUMB_N * (16 + WATCH_WORDS * 4 + (lv >= 5 ? PREFIX_STRIDE * 4 : 0)
                )
                , 4, &g_crumb_buf)) {
                free(g_watch);
                g_watch = NULL;
                VLOG("GPU dispatch watch unavailable, using level 3");
                lv = 3;
            }
        }
        if (lv >= 5) {
            g_transfers = calloc(CRUMB_N, sizeof *g_transfers);
            g_drops = calloc(1, sizeof *g_drops);
        }
        if (lv > 0 && lv < 4 && !vka_static(CRUMB_N * (lv >= 3 ? 16 : 4), 4, &g_crumb_buf)) {
            VLOG("GPU breadcrumbs: allocation failed (DM_VK_CRUMBS=%d)", lv);
            lv = 0;
        }
        if (lv > 0) { memset(g_crumb_buf.ptr, 0, CRUMB_N * 4); VLOG("GPU breadcrumbs: level %d (%s; DM_VK_CRUMBS)", lv, lv >= 2 ? "each part, dispatch and render pass" : "each part of a submission"); }
        g_crumb_lv = lv;
    }
    return g_crumb_lv;
}
// On proprietary Adreno a fill shorter than 64 KiB can leave every word stale at
// a nonzero 64 KiB boundary. Write the first word inline and fill the disjoint tail.
void fill_range(VkCommandBuffer cb, VkBuffer b, VkDeviceSize o, VkDeviceSize n, uint32_t value) {
    if (V.driver_id == VK_DRIVER_ID_QUALCOMM_PROPRIETARY && o && !(o & 65535) && n < 65536) {
        vk.vkCmdUpdateBuffer(cb, b, o, sizeof value, &value);
        o += sizeof value;
        n -= sizeof value;
    }
    if (n) vk.vkCmdFillBuffer(cb, b, o, n, value);
}
void vka_crumb(VkCommandBuffer cb, int kind, uint64_t key) {   // outside a render pass (a fill may not be in one)
    if (!cb || vka_hung() || vka_crumbs_level() < (kind == CR_DISPATCH || kind == CR_PASS_END ? 2 : 1)) return;
    if (g_crumb_lv >= 4 && kind == CR_DISPATCH_END && g_crumb[g_crumb_id % CRUMB_N].kind == CR_DISPATCH &&
        g_crumb[g_crumb_id % CRUMB_N].key == key)
        watch_copy(cb, g_crumb_id % CRUMB_N, 1);
    uint32_t id = ++g_crumb_id;
    if (!id) {
        if (g_drops) g_drops->n = 0;
        id = ++g_crumb_id;
    }
    unsigned k = (g_slot_i - 1) % NSLOT;
    g_crumb[id % CRUMB_N] = (crumb_t){g_cur_fence ? g_cur_fence : g_crumb_fence, S.serial, key, g_job_frame_set ? g_job_frame : g_frame, (uint32_t)kind, g_slot_parts[k]};
    VkMemoryBarrier b0 = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT, .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT};
    vk.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &b0, 0, NULL, 0, NULL);
    fill_range(cb, g_crumb_buf.buf, g_crumb_buf.off + (VkDeviceSize)(id % CRUMB_N) * 4, 4, id);
    VkMemoryBarrier b1 = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .dstAccessMask = VK_ACCESS_HOST_READ_BIT};
    // Level 3 orders the next commands after the marker too. This changes timing.
    vk.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT |
                            (g_crumb_lv >= 3 ? VK_PIPELINE_STAGE_ALL_COMMANDS_BIT : 0), 0, 1, &b1, 0, NULL, 0, NULL);
}
void vka_dispatch_crumb(VkCommandBuffer cb, uint64_t key, VkBuffer ib, VkDeviceSize io, vka_dispatch_note note, const VkWriteDescriptorSet *writes, uint32_t count, VkBuffer sink, VkDeviceSize sink_off) {
    if (!cb || vka_hung() || g_crumb_lv < 3) return;
    uint32_t id = g_crumb_id + 1;
    if (!id) id = 1;
    unsigned slot = id % CRUMB_N;
    crumb_source *src = &g_dispatch_sources[slot];
    src->buf = ib;
    src->off = io;
    src->n = src->omitted = 0;
    for (uint32_t i = 0; i < count; i++) {
        const VkWriteDescriptorSet *w = &writes[i];
        if (w->descriptorType != VK_DESCRIPTOR_TYPE_STORAGE_BUFFER) continue;
        const VkDescriptorBufferInfo *b = w->pBufferInfo;
        note.storage++;
        if (!b || !b->buffer || (b->buffer == sink && b->offset == sink_off)) {
            if (!note.fallback++) note.first = w->dstBinding + 1;
        } else {
            if (src->n < CRUMB_RANGES) {
                extern unsigned vka_cs_intent(const VkWriteDescriptorSet *, uint32_t);
                unsigned intent = g_crumb_lv >= 6 ? vka_cs_intent(w, i) : 0;
                src->range[src->n++] = (crumb_range){b->buffer, b->offset, b->range, w->dstBinding, intent};
            } else src->omitted++;
            if (b->range && b->range <= UINT32_MAX && (!note.smallest || b->range < note.smallest))
                note.smallest = (uint32_t)b->range;
        }
    }
    g_dispatch_notes[slot] = note;
    if (g_crumb_lv >= 4) {
        dispatch_watch *w = &g_watch[slot];
        watch_collect(w, src);
        if (g_crumb_lv >= 6 && !prefix_pair(slot)) watch_starts(w, src);
        if (w->count && (w->pages != nvn_sparse_gen() || w->segments != vka_mem_gen())) {
            w->count = 0;
            w->clipped = 1;
        }
        watch_copy(cb, slot, 0);
        if (prefix_pair(slot)) {
            extern int vka_compute_ssbo_meta(uint32_t, uint64_t [8], uint64_t *);
            for (unsigned j = 0; j < 2; j++)
                vka_compute_ssbo_meta(src->range[j].binding, w->meta[j], g_drops ? &g_drops->guest[slot][j] : NULL);
            prefix_uniforms(cb, slot, writes, count, sink, sink_off);
        }
    }
    if (note.indirect) {
        // Read the actual GPU argument source, including a gathered record. The
        // following marker orders this copy before its fill, then both to host.
        VkMemoryBarrier b = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT,
                             .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT};
        vk.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &b, 0, NULL, 0, NULL);
        VkBufferCopy region = {io, g_crumb_buf.off + CRUMB_N * 4 + slot * 12, 12};
        vk.vkCmdCopyBuffer(cb, ib, g_crumb_buf.buf, 1, &region);
    }
    if (g_crumb_lv >= 5 && note.fallback &&
        (note.indirect || ((int32_t)note.groups[0] > 0 && (int32_t)note.groups[1] > 0 && (int32_t)note.groups[2] > 0))) {
        extern void vka_cs_missing_record(uint64_t, uint32_t, uint32_t);
        vka_cs_missing_record(key, id, note.indirect);
    }
    vka_crumb(cb, CR_DISPATCH, key);
}
// A descriptor covering the record does not establish a write. Only match
// the same buffer, and report relative offsets, never handles or addresses.
static void crumb_sources(uint32_t id, const volatile uint32_t *m, const volatile uint32_t *groups) {
    const uint32_t *lim = V.props.limits.maxComputeWorkGroupCount;
    const crumb_source *target = &g_dispatch_sources[id % CRUMB_N];
    int gathered = g_dispatch_notes[id % CRUMB_N].indirect == 2;
    enum { NONZERO, UNKNOWN, ZERO_WORK, SAME, SHOW = 8, OLDER = 4, RECENT = 128 };
    struct hit { uint32_t id, binding, xyz, rank; uint64_t key, delta; } top[SHOW], history[OLDER];
    // On an invalid count also look beyond recent overlaps. Buffers often
    // include unrelated records. Keep a few earlier active ranges closest
    // to the argument at their start, without displacing recent results.
    int exceeds = groups[0] > lim[0] || groups[1] > lim[1] || groups[2] > lim[2];
    uint32_t window = exceeds ? CRUMB_N : RECENT;
    unsigned older_seen = 0, older_omitted = 0, older_active = 0, kept = 0;
    unsigned seen = 0, matches = 0, omitted = 0, shown = 0, counts[4] = {0};
    for (uint32_t back = 0; !gathered && back < window && back < id; back++) {
        uint32_t prev = id - back, slot = prev % CRUMB_N;
        if (g_crumb_id - prev >= CRUMB_N - 1 - (g_crumb_id == UINT32_MAX) || m[slot] != prev || g_crumb[slot].kind != CR_DISPATCH) continue;
        const crumb_source *s = &g_dispatch_sources[slot];
        int older = back >= RECENT;
        if (older) { older_omitted += s->omitted; older_seen++; }
        else { omitted += s->omitted; seen++; }
        // Only a reached indirect marker has a GPU copy. Direct groups live in
        // the CPU note. Out-of-limit counts are not evidence of launchable work.
        const vka_dispatch_note *n = &g_dispatch_notes[slot];
        unsigned rank = back ? UNKNOWN : SAME;
        if (back && s->n && (!n->indirect || (n->indirect <= 2 && s->buf))) {
            const volatile uint32_t *g = n->indirect ? m + CRUMB_N + slot * 3 : n->groups;
            uint32_t x = g[0], y = g[1], z = g[2];
            if (!x || !y || !z) rank = ZERO_WORK;
            else if (x <= lim[0] && y <= lim[1] && z <= lim[2] &&
                     (n->indirect || (x <= INT32_MAX && y <= INT32_MAX && z <= INT32_MAX))) rank = NONZERO;
        }
        for (unsigned i = 0; i < s->n; i++) {
            const crumb_range *r = &s->range[i];
            if (r->buf != target->buf || r->off > target->off) continue;
            VkDeviceSize delta = target->off - r->off;
            if (delta >= r->size || r->size - delta < 4) continue;
            if (older) {
                if (rank != NONZERO) continue;
                older_active++;
                unsigned pos = kept;
                while (pos && history[pos - 1].delta > delta) {
                    if (pos < OLDER) history[pos] = history[pos - 1];
                    pos--;
                }
                if (pos < OLDER) {
                    history[pos] = (struct hit){prev, r->binding, r->size - delta >= 12, rank, g_crumb[slot].key, delta};
                    if (kept < OLDER) kept++;
                }
                continue;
            }
            matches++;
            counts[rank]++;
            // Stable for equal ranks, retaining newest markers first.
            unsigned pos = shown;
            while (pos && top[pos - 1].rank > rank) {
                if (pos < SHOW) top[pos] = top[pos - 1];
                pos--;
            }
            if (pos < SHOW) {
                top[pos] = (struct hit){prev, r->binding, r->size - delta >= 12, rank, g_crumb[slot].key, delta};
                if (shown < SHOW) shown++;
            }
        }
    }
    for (unsigned i = 0; i < shown; i++) {
        const struct hit *h = &top[i];
        VRED("dispatch range candidate %u %s shader %016llx binding %u relative %llu coversXYZ %u work %s",
             h->id, h->id == id ? "same" : "earlier", (unsigned long long)h->key, h->binding,
             (unsigned long long)h->delta, h->xyz, h->rank == NONZERO ? "nonzero" :
             h->rank == UNKNOWN ? "unknown" : h->rank == ZERO_WORK ? "zero" : "same");
    }
    if (exceeds && !gathered) {
        if (g_crumb_lv >= 4) watch_report(id, m, groups);
        for (unsigned i = 0; i < kept; i++) {
            const struct hit *h = &history[i];
            VRED("dispatch older %u shader %016llx binding %u relative %llu coversXYZ %u",
                 h->id, (unsigned long long)h->key, h->binding, (unsigned long long)h->delta, h->xyz);
        }
        VRED("dispatch history %u olderMarkers %u olderOmitted %u olderActive %u", id, older_seen, older_omitted, older_active);
    }
    VRED("dispatch source %u %s limits %u,%u,%u exceeds %u markers %u rangesOmitted %u matches %u same %u zero %u unknown %u earlierNonzero %u",
         id, gathered ? "gathered" : "single", lim[0], lim[1], lim[2],
         (unsigned)exceeds, seen, omitted, matches,
         counts[SAME], counts[ZERO_WORK], counts[UNKNOWN], counts[NONZERO]);
}
static void crumb_line(const char *what, uint32_t id) {
    static const char *const kn[] = {"?", "part start", "part end", "before a dispatch of", "after a render pass of", "past the GPU wait for the CPU of gate", "after a dispatch of"};
    const crumb_t *c = &g_crumb[id % CRUMB_N]; char k[48] = "";
    if (c->kind == CR_DISPATCH || c->kind == CR_DISPATCH_END) snprintf(k, sizeof k, " %016llx", (unsigned long long)c->key);
    else if (c->kind == CR_PASS_END) snprintf(k, sizeof k, " %ux%u", (unsigned)(c->key >> 32), (unsigned)c->key);
    else if (c->kind == CR_GATE) snprintf(k, sizeof k, " %llu", (unsigned long long)c->key);
    VRED("GPU hang: breadcrumb %u (%s): %s%s, submission %llu (queue serial %llu, frame %llu), part %u", id, what, c->kind < 7 ? kn[c->kind] : "?", k,
         (unsigned long long)c->fence, (unsigned long long)c->q, (unsigned long long)c->frame, c->part);
    if (g_crumb_lv >= 3 && c->kind == CR_DISPATCH) {
        unsigned slot = id % CRUMB_N;
        const vka_dispatch_note *n = &g_dispatch_notes[slot];
        const volatile uint32_t *m = (const volatile uint32_t *)g_crumb_buf.ptr;
        if (m[slot] != id) return;  // no evidence the copy completed
        const volatile uint32_t *g = n->indirect ? m + CRUMB_N + slot * 3 : n->groups;
        VRED("GPU dispatch crumb %u %s groups %u,%u,%u spill %u storage %u fallback %u firstBindingPlusOne %u minBoundBytes %u",
             id, n->indirect ? "indirect" : "direct", g[0], g[1], g[2], n->spill, n->storage, n->fallback, n->first, n->smallest);
        if (n->indirect) crumb_sources(id, m, g);
    }
}
void vka_crumbs_dump(void) {
    if (g_crumb_lv <= 0 || !g_crumb_id) return;
    const volatile uint32_t *m = (const volatile uint32_t *)g_crumb_buf.ptr; uint32_t last = 0, lo = g_crumb_id >= CRUMB_N ? g_crumb_id - CRUMB_N + 2 : 1;
    // A fault can interrupt the next marker between staging its metadata and publishing its ID.
    if (g_crumb_id == UINT32_MAX) lo++;
    for (uint32_t i = 0; i < CRUMB_N; i++) { uint32_t v = m[i]; if (v >= lo && v <= g_crumb_id && v > last) last = v; }
    VRED("GPU hang: breadcrumbs (DM_VK_CRUMBS=%d): the GPU wrote up to %u of %u recorded; the fault lies after the last one written", g_crumb_lv, last, g_crumb_id);
    for (uint32_t i = last > 4 ? last - 4 : 1; i && i <= last && last; i++) if (i >= lo) crumb_line(i == last ? "the last written" : "written", i);
    for (uint32_t i = last + 1, n = 0; i && i <= g_crumb_id && n < 24; i++, n++) crumb_line(m[i % CRUMB_N] == i ? "written out of order" : "not reached", i);
}
#endif

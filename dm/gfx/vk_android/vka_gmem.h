// Raw global memory's pool table (dmsh_abi.h DMSH_GMEM_MAP_*), the parts that need no device (vka_draw.c gmem_map, vka_mem.c vka_mem_sink; t_android_gmem):
// - the lookup hints: the translator's helper (GlobalToStorage.cs TryGenerateRawStorageOp) reads word 6 of entry (chunk & (entries - 1)) for the address's 2 MiB chunk
//   (DMSH_GMEM_HINT_SHIFT); a hint names the entry holding the whole chunk, tagged with the chunk (chunk << 13 | entry), 0 = none, so a missing or colliding one searches.
//   Entry 0's words 6 and 7 are the sink (vk_android_spv.py gmem_sink, the device address where an access in no pool goes), so the chunks that map to entry 0
//   (c = 8192, 16384, ...) get no hint: written there, a hint overwrote the sink's low word;
// - the 2-level O(1) page table behind the entries (DM_VK_RAWPAGE, vka_spv_rawpage.inc):
//   - L1 directory: 2^19 words (2 MiB) covering guest addresses [0, 2^40) in 2 MiB chunks; each entry is a word offset into the L2 node array
//     (0 = Node 0, all-unmapped zero page; VKA_GMEM_FALLBACK_NODE = Node 1, all-fallback to GMEM_MAP; >= 2 * VKA_GMEM_NODE = allocated L2 node).
//   - L2 nodes: 512 entries of 2 uint32 words each (4 KiB per active 2 MiB chunk), one per 4 KiB guest page:
//       word 0: 4 KiB-aligned low 32 bits of the device address (zero page when unmapped or fallback)
//       word 1: bit 31 = fallback flag (call original GMEM_MAP helper), bits 30..18 = GMEM_MAP entry index (1..8191; 0 = unmapped), bits 17..0 = high 18 bits of 50-bit device address.
//   Any address >= 2^40, page-straddling access, unaligned/partial page, BDA >= 2^50, overlapping segment, or chunk past VKA_GMEM_MAX_NODES falls back cleanly to GMEM_MAP.
// - the sink's address: 8 KiB aligned, so its low word, read as a hint for those chunks, names entry 0 (its low 13 bits are 0), which the helper takes as no hint
#ifndef VKA_GMEM_H
#define VKA_GMEM_H
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include "../nvn/dmsh_abi.h"

#define VKA_GMEM_INDEX_BITS 13   // log2 DMSH_GMEM_MAP_ENTRIES (GlobalToStorage.GmemMapLog2)
#define VKA_GMEM_HINT_WORD 6
#define VKA_GMEM_CHUNK_BITS DMSH_GMEM_HINT_SHIFT   // 21 (2 MiB chunks)
#define VKA_GMEM_DIR (1u << (40 - VKA_GMEM_CHUNK_BITS))   // 524,288 words (2 MiB)
#define VKA_GMEM_NODE_PAGES (1u << (VKA_GMEM_CHUNK_BITS - 12))   // 512 pages per 2 MiB chunk
#define VKA_GMEM_PAGE_WORDS 2u   // {dev_lo, (fb << 31) | (entry << 18) | dev_hi}
#define VKA_GMEM_NODE (VKA_GMEM_NODE_PAGES * VKA_GMEM_PAGE_WORDS)   // 1,024 words (4 KiB per L2 node)
#define VKA_GMEM_DIR_AT (DMSH_GMEM_MAP_ENTRIES * DMSH_GMEM_MAP_ENTRY / 4u)   // word offset of L1 directory (65,536)
#define VKA_GMEM_PAGES_AT (VKA_GMEM_DIR_AT + VKA_GMEM_DIR)   // word offset of L2 nodes (589,824)
#define VKA_GMEM_ZERO_NODE 0u
#define VKA_GMEM_FALLBACK_NODE VKA_GMEM_NODE   // Node 1: all-fallback (word offset 1,024)
#define VKA_GMEM_PT_FALLBACK 0x80000000u
#define VKA_GMEM_PT_ENTRY_SHIFT 18u
#define VKA_GMEM_PT_ENTRY_MASK 0x1FFFu
#define VKA_GMEM_PT_HI_MASK 0x3FFFFu
#define VKA_GMEM_BDA_LIMIT (1ull << 50)
#define VKA_GMEM_VA_LIMIT (1ull << 40)
#define VKA_GMEM_MAX_NODES 4096u   // 16 MiB max L2 (18.25 MiB total table; covers up to ~8 GiB active guest RAM)
#define VKA_GMEM_SINK_ALIGN (1u << VKA_GMEM_INDEX_BITS)   // a sink address whose index bits are 0 is never a hint

_Static_assert(DMSH_GMEM_MAP_ENTRIES == 1 << VKA_GMEM_INDEX_BITS, "the hint's index bits are the table's");
_Static_assert((VKA_GMEM_PT_ENTRY_MASK << VKA_GMEM_PT_ENTRY_SHIFT) == 0x7FFC0000u, "entry bits sit cleanly between hi and fallback");
_Static_assert((VKA_GMEM_PT_ENTRY_MASK << VKA_GMEM_PT_ENTRY_SHIFT) & VKA_GMEM_PT_HI_MASK ? 0 : 1, "entry and hi bits are disjoint");

// Maximum L2 node count allowed by the device's maxStorageBufferRange (0 = page table cannot fit; sb_range 0 = unbounded by device)
static inline uint32_t vka_gmem_max_nodes(uint64_t sb_range) {
    uint64_t min_bytes = ((uint64_t)VKA_GMEM_PAGES_AT + 2ull * VKA_GMEM_NODE) * 4ull;
    if (sb_range && sb_range < min_bytes) return 0;
    if (!sb_range) return VKA_GMEM_MAX_NODES;
    uint64_t cap = (sb_range / 4ull - VKA_GMEM_PAGES_AT) / VKA_GMEM_NODE;
    return cap > VKA_GMEM_MAX_NODES ? VKA_GMEM_MAX_NODES : (uint32_t)cap;
}

static inline size_t vka_gmem_table_bytes(uint32_t nodes) {
    return ((size_t)VKA_GMEM_PAGES_AT + (size_t)nodes * VKA_GMEM_NODE) * 4u;
}

// The entry whose word 6 holds chunk c's hint; 0 for the chunks whose entry is entry 0 (the sink's): they get none
static inline uint32_t vka_gmem_hint_entry(uint64_t c) { return (uint32_t)(c & (DMSH_GMEM_MAP_ENTRIES - 1)); }

// The hints of a table whose entries 1..k hold the pools [lo, hi) by address (entry i + 1 = pool i): every 2 MiB chunk a pool holds whole, whose tag fits (chunks below
// 2^19, the helper's addrHigh < 256), at its entry unless that is entry 0. A later pool's chunk at the same entry replaces an earlier one's (the tag tells them apart)
// Every other entry's hint word is 0 first: an unused entry is all ones (start ~0), whose word 6 would read as entry 8191 tagged with chunk 2^19 - 1
static inline void vka_gmem_hints(uint8_t *table, const uint64_t *lo, const uint64_t *hi, int k) {
    for (uint32_t e = 1; e < DMSH_GMEM_MAP_ENTRIES; e++) memset(table + (size_t)e * DMSH_GMEM_MAP_ENTRY + VKA_GMEM_HINT_WORD * 4, 0, 4);
    for (int i = 0; i < k && i + 1 < DMSH_GMEM_MAP_ENTRIES; i++) {
        uint64_t size = 1ull << DMSH_GMEM_HINT_SHIFT, first = (lo[i] + size - 1) >> DMSH_GMEM_HINT_SHIFT, last = hi[i] >> DMSH_GMEM_HINT_SHIFT;
        for (uint64_t c = first; c < last && c < (1ull << (32 - VKA_GMEM_INDEX_BITS)); c++) {
            uint32_t e = vka_gmem_hint_entry(c);
            if (!e) continue;   // entry 0: the sink
            uint32_t hint = (uint32_t)(c << VKA_GMEM_INDEX_BITS | (unsigned)(i + 1));
            memcpy(table + (size_t)e * DMSH_GMEM_MAP_ENTRY + VKA_GMEM_HINT_WORD * 4, &hint, sizeof hint);
        }
    }
}

// Build or size the 2-level O(1) page table for pools [lo, hi) at device addresses bda (pool i = GMEM_MAP entry i + 1).
// dir and nodes NULL: counting pass only (returns exact L2 node count needed, capped at max_nodes, >= 2).
// dir and nodes non-NULL: dir (VKA_GMEM_DIR words) must be zeroed by caller; writes L1 directory and L2 nodes (Node 0 = all-unmapped zero page, Node 1 = all-fallback).
// zero: 4 KiB-aligned device address < 2^50 of the all-zero page. max_nodes: node budget (>= 2; e.g. vka_gmem_max_nodes(V.sb_range)).
// *left (if non-NULL): count of 4 KiB guest pages routed through GMEM_MAP fallback (>= 2^40, partial/unaligned pages, BDA >= 2^50, overlapping pools, or past max_nodes).
// Returns total L2 nodes used (including Node 0 and Node 1), or 0 if zero is invalid.
static inline uint32_t vka_gmem_pages(uint32_t *dir, uint32_t *nodes, const uint64_t *lo, const uint64_t *hi, const uint64_t *bda,
                                      int k, uint64_t zero, uint32_t max_nodes, uint64_t *left) {
    if (left) *left = 0;
    if ((zero & 4095ull) || zero >= VKA_GMEM_BDA_LIMIT) return 0;
    if (max_nodes < 2u) max_nodes = 2u;
    if (k < 0) k = 0;
    if (k > DMSH_GMEM_MAP_ENTRIES - 1) k = DMSH_GMEM_MAP_ENTRIES - 1;
    uint32_t z_lo = (uint32_t)zero, z_hi = (uint32_t)(zero >> 32) & VKA_GMEM_PT_HI_MASK, fb_hi = VKA_GMEM_PT_FALLBACK | z_hi;
    if (nodes) {
        for (uint32_t j = 0; j < VKA_GMEM_NODE_PAGES; j++) {
            nodes[j * 2u] = z_lo; nodes[j * 2u + 1u] = z_hi;
            nodes[VKA_GMEM_FALLBACK_NODE + j * 2u] = z_lo; nodes[VKA_GMEM_FALLBACK_NODE + j * 2u + 1u] = fb_hi;
        }
    }
    int bad_order = 0; uint64_t prev_lo = 0;
    for (int i = 0; i < k; i++) {
        if (lo[i] >= hi[i]) continue;
        if (lo[i] < prev_lo) { bad_order = 1; break; }
        prev_lo = lo[i];
    }
    if (bad_order) {
        for (int i = 0; i < k; i++) {
            if (lo[i] >= hi[i]) continue;
            if (left) *left += ((hi[i] - lo[i] - 1ull) >> 12) + 1ull;
            if (!dir || lo[i] >= VKA_GMEM_VA_LIMIT) continue;
            uint64_t end_va = hi[i] < VKA_GMEM_VA_LIMIT ? hi[i] : VKA_GMEM_VA_LIMIT;
            uint64_t c0 = lo[i] >> VKA_GMEM_CHUNK_BITS, c1 = ((end_va - 1ull) >> VKA_GMEM_CHUNK_BITS) + 1ull;
            for (uint64_t c = c0; c < c1; c++) dir[c] = VKA_GMEM_FALLBACK_NODE;
        }
        return 2u;
    }
    uint32_t n = 2u, at_off = 0; uint64_t at = 0, max_hi = 0;
    for (int i = 0; i < k; i++) {
        if (lo[i] >= hi[i]) continue;
        int overlap = lo[i] < max_hi;
        if (!overlap) for (int j = i + 1; j < k; j++) if (lo[j] < hi[j]) { overlap = lo[j] < hi[i]; break; }
        if (hi[i] > max_hi) max_hi = hi[i];
        if (lo[i] >= VKA_GMEM_VA_LIMIT) { if (left) *left += ((hi[i] - lo[i] - 1ull) >> 12) + 1ull; continue; }
        uint64_t end_va = hi[i] < VKA_GMEM_VA_LIMIT ? hi[i] : VKA_GMEM_VA_LIMIT;
        if (hi[i] > VKA_GMEM_VA_LIMIT && left) *left += ((hi[i] - VKA_GMEM_VA_LIMIT - 1ull) >> 12) + 1ull;
        uint64_t span = end_va - lo[i];
        int bad_bda = overlap || (((bda[i] - lo[i]) & 4095ull) != 0) || bda[i] >= VKA_GMEM_BDA_LIMIT || span > VKA_GMEM_BDA_LIMIT - bda[i];
        uint64_t p_lo = lo[i] & ~4095ull, p_hi = (end_va + 4095ull) & ~4095ull;
        uint64_t f_lo = (lo[i] + 4095ull) & ~4095ull, f_hi = end_va & ~4095ull;
        uint32_t entry_bits = (uint32_t)(i + 1) << VKA_GMEM_PT_ENTRY_SHIFT;
        for (uint64_t a = p_lo; a < p_hi;) {
            uint64_t c = a >> VKA_GMEM_CHUNK_BITS, cend = (c + 1ull) << VKA_GMEM_CHUNK_BITS;
            if (cend > p_hi) cend = p_hi;
            if (c + 1ull < at) {   // nested inside an earlier overlapping chunk already routed to fallback
                if (dir) dir[c] = VKA_GMEM_FALLBACK_NODE;
                if (left) *left += (cend - a) >> 12;
                a = cend; continue;
            }
            if (c + 1ull != at) {
                at = c + 1ull;
                if (bad_bda || n >= max_nodes) {
                    at_off = VKA_GMEM_FALLBACK_NODE;
                    if (dir) dir[c] = VKA_GMEM_FALLBACK_NODE;
                } else {
                    at_off = n * VKA_GMEM_NODE;
                    if (dir) dir[c] = at_off;
                    if (nodes) {
                        uint32_t *p = nodes + at_off;
                        for (uint32_t j = 0; j < VKA_GMEM_NODE_PAGES; j++) { p[j * 2u] = z_lo; p[j * 2u + 1u] = z_hi; }
                    }
                    n++;
                }
            }
            if (at_off == VKA_GMEM_FALLBACK_NODE) {
                if (left) *left += (cend - a) >> 12;
            } else {
                uint32_t *p = nodes ? nodes + at_off : NULL;
                for (uint64_t pg = a; pg < cend; pg += 4096ull) {
                    uint32_t slot = (uint32_t)((pg >> 12) & (VKA_GMEM_NODE_PAGES - 1u)) * VKA_GMEM_PAGE_WORDS;
                    if (bad_bda || pg < f_lo || pg >= f_hi) {
                        if (left) (*left)++;
                        if (p) { p[slot] = z_lo; p[slot + 1u] = fb_hi; }
                    } else if (p) {
                        uint64_t dev = (pg - lo[i]) + bda[i];
                        p[slot] = (uint32_t)dev;
                        p[slot + 1u] = entry_bits | ((uint32_t)(dev >> 32) & VKA_GMEM_PT_HI_MASK);
                    }
                }
            }
            a = cend;
        }
    }
    return n;
}

// The sink's address in a buffer at device address raw of at least 2 * VKA_GMEM_SINK_ALIGN bytes
static inline uint64_t vka_gmem_sink_at(uint64_t raw) { return (raw + VKA_GMEM_SINK_ALIGN - 1) & ~(uint64_t)(VKA_GMEM_SINK_ALIGN - 1); }
#endif

// NVN memory pools as placed Vulkan memory (platform/android/PORTING.md "NVN → Vulkan replay", Guest memory).
// Guest RAM stays anonymous memory, committed when touched. Only what the GPU can reach becomes Vulkan memory: when the GPU is first given an address in a memory pool (mtl_pool_need; see Pools
// below), its pages are swapped for one VkDeviceMemory of the guest type (DEVICE_LOCAL | HOST_VISIBLE | HOST_COHERENT | HOST_CACHED on the Adreno 840) mapped with VK_EXT_map_memory_placed at the pool's
// own address, with the bytes the pages held; finalizing the pool (mtl_pool_del) swaps anonymous memory back in, with the bytes and the protection. Driver memory is committed
// when it is allocated, so placing the whole 9 GiB heap of Donkey Kong Bananza (the earlier design: 1 GiB chunks of every opened region) made the low-memory killer end the game.
// Each placed range is a segment: one VkDeviceMemory, one VkBuffer over it, its device address. A pool is normally one segment; parts of a pool another pool's segment already covers
// are shared (counted), and a pool the driver cannot allocate in one piece is split at maxMemoryAllocationSize. Lookups (vka_addr, vka_addr_run) answer for one segment.
// The swap. A pool's pages may hold data (the game fills storage before it makes the pool) and other threads may touch them meanwhile, so neither copy may lose a write or show
// a reader zeros: placing, the range is made read-only, the new memory is mapped where the driver likes and filled from the range, unmapped, then mapped placed over the range in one
// mmap (readers see the old pages or the new ones, both with the bytes); giving back, the bytes go to fresh anonymous pages elsewhere (zero pages skipped, so they stay uncommitted)
// and those are moved over the range with mremap. A thread that writes during a swap faults, waits in the fault hook (or, for the host's own writes, in the pre-write hook) and retries
// Locks. g_pl (a mutex) is held by whoever changes the segment table: placing (mtl_pool_need, or mtl_pool_add under DM_VK_PLACE_LAZY=0), dropping references (mtl_pool_del, vka_mem_release); one placement at a time.
// g_rw (a reader-writer lock) guards the table against the lookups (vka_addr, vka_addr_run, vka_mem_chunks: the replay thread and the game's NVN calls); its write side is
// taken only for the table's own edits (an insert, a reference count, a removal), never across the work of a placement. A placement's Vulkan allocation, copy, placed map
// and prefault take about 0.7 ms a MiB on the Adreno 840, and they ran under the write lock: every lookup that missed its cache meanwhile waited (DKB's level load places
// pools of 100-500 MiB; the replay thread stood 300-500 ms in one submission, the game waited that long on its GPU fences with 3-4 ms of GPU work, and its render thread
// that long in its own NVN calls). A lookup misses no segment by this: a pool's range is not in the table until its placement ends, and no command can use the pool before
// mtl_pool_need returns. DM_VK_MEM_LOCK_WHOLE=1 holds the write lock across a placement as before (diagnostic A/B)
#if defined(__ANDROID__)
#include "vka_mem_parts.h"
seg_t *g_sg;
int g_nsg, g_sgcap;   // sorted by lo, disjoint
// Bumped (under g_rw for writing) whenever a segment comes or goes: the replay's per-thread lookup cache (vka_addr, vka_addr_run) holds while it stands
static _Atomic uint64_t g_sg_gen = 1;
uint64_t vka_mem_gen(void) { return atomic_load_explicit(&g_sg_gen, memory_order_acquire); }   // (vka_draw.c gmem_map: the table is kept while it stands)
pthread_rwlock_t g_rw = PTHREAD_RWLOCK_INITIALIZER;
pthread_mutex_t g_pl = PTHREAD_MUTEX_INITIALIZER;   // table changes and placements, one at a time (see Locks above)
static int lock_whole(void) { static int v = -1; if (v < 0) { v = VKA_ENV("DM_VK_MEM_LOCK_WHOLE", 0) != 0; if (v) VLOG("DM_VK_MEM_LOCK_WHOLE=1: placements hold the segment table's write lock (lookups wait for them)"); } return v; }
// Attribution ([longframe], vka_perf.c): time in placements and give-backs (any thread), and lookups that waited for the table's lock (the replay thread's and the others')
static _Atomic uint64_t g_place_ns, g_place_bytes, g_place_n, g_give_ns, g_lkw_rec_ns, g_lkw_oth_ns;
void vka_mem_waits(uint64_t *place_ns, uint64_t *place_bytes, uint64_t *place_n, uint64_t *give_ns, uint64_t *wait_rec_ns, uint64_t *wait_other_ns) {
    *place_ns = atomic_load(&g_place_ns); *place_bytes = atomic_load(&g_place_bytes); *place_n = atomic_load(&g_place_n); *give_ns = atomic_load(&g_give_ns);
    *wait_rec_ns = atomic_load(&g_lkw_rec_ns); *wait_other_ns = atomic_load(&g_lkw_oth_ns);
}
static _Atomic uint64_t g_placed_bytes;
static uint64_t g_placed_peak, g_placed_logged;
static vkplace g_pfail;   // placements made and failed (vka_placefail.h; under g_pl: place() runs with it held)
_Atomic int g_maps_n = -1, g_maps_max;   // the process's memory maps at the last count (maps_tick, below) and vm.max_map_count

static int placed_on(void) { static int v = -1; if (v < 0) { const char *e = getenv("DM_VK_PLACED"); v = !(e && !strcmp(e, "0")); if (!v) VLOG("DM_VK_PLACED=0: memory pools stay anonymous memory (the GPU sees none)"); } return v; }

int sg_find(uintptr_t a) {   // the last segment with lo <= a, or -1; caller holds g_rw
    int lo = 0, hi = g_nsg - 1, hit = -1;
    while (lo <= hi) { int m = (lo + hi) / 2; if (g_sg[m].lo <= a) { hit = m; lo = m + 1; } else hi = m - 1; }
    return hit;
}
static void sg_insert(const seg_t *s) {   // caller holds g_rw for writing
    uint64_t serial = atomic_fetch_add(&g_sg_gen, 1) + 1; (void)serial;
    if (g_nsg == g_sgcap) { g_sgcap = g_sgcap ? g_sgcap * 2 : 64; g_sg = realloc(g_sg, (size_t)g_sgcap * sizeof *g_sg); }
    int i = sg_find(s->lo) + 1; memmove(&g_sg[i + 1], &g_sg[i], (size_t)(g_nsg - i) * sizeof *g_sg); g_sg[i] = *s; g_nsg++;
#if defined(DM_VK_SPARSE_GEOMETRY) && DM_VK_SPARSE_GEOMETRY
    g_sg[i].serial = serial;
#endif
}

// ---------- Placing and giving back ----------
static VkBuffer seg_buffer(VkDeviceSize n) {
    VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = n,
        .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                 VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT |
                 VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_TEXEL_BUFFER_BIT | (V.bda ? VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT : 0) |
                 (V.ray ? VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR : 0)};
    VkBuffer b = VK_NULL_HANDLE; VkResult r = vk.vkCreateBuffer(V.dev, &bi, NULL, &b);
    return r ? VK_NULL_HANDLE : b;
}
// Diagnostic for the maps outside the guest block (issue #265: on Qualcomm's driver its /dev/kgsl maps there grew to 16,700, about what placed memory holds in bytes,
// several times its segments in count): whether the driver keeps the CPU map of a memory (the one a placement or a join copies through, made where the driver likes)
// after vkUnmapMemory. Its first page still mapped (msync answers 0, ENOMEM when nothing is mapped there) counts as kept. Counted, never changed: a map the driver keeps
// is the driver's to reuse. Reported in the maps thread's line ("CPU maps kept after vkUnmapMemory K of N")
_Atomic uint64_t g_um_n, g_um_kept;
static void unmap_note(const void *p) { if (!p) return; atomic_fetch_add(&g_um_n, 1); if (!msync((void *)((uintptr_t)p & ~(uintptr_t)4095), 4096, MS_ASYNC)) atomic_fetch_add(&g_um_kept, 1); }
static uint64_t copy_readable(uint8_t *to, uintptr_t lo, const prun *r, int n, int pm) {   // the readable runs of [lo, ...) into to; the rest zero. pm >= 0: pages never touched are not read (vkfb_copy_touched); returns their bytes
    uint64_t skipped = 0;
    for (int i = 0; i < n; i++) { uint8_t *d = to + (r[i].lo - lo); size_t k = r[i].hi - r[i].lo; if (r[i].prot < 0 || !(r[i].prot & PROT_READ)) memset(d, 0, k); else if (pm >= 0) skipped += vkfb_copy_touched(pm, d, r[i].lo, k); else memcpy(d, (const void *)r[i].lo, k); }
    return skipped;
}
// /proc/self/pagemap when the copy of [lo, hi) may skip pages never touched, else -1. A large pool is mostly such pages when it is placed, and reading them faulted each one in
// (Ocarina of Time: 306 MiB, 78,000 faults, 139 ms on the drawing thread). Only for private anonymous memory: a file's or the driver's pages may hold data and look untouched
enum { PLACE_TOUCHED_MIN = 8 << 20 };   // below it the read of /proc/self/maps costs more than the faults
static int place_pagemap(uintptr_t lo, uintptr_t hi) {   // caller holds g_pl; before the swap (it reads the text)
    static int pm = -2;
    if (hi - lo < PLACE_TOUCHED_MIN || !VKA_ENV("DM_VK_PLACE_TOUCHED", 1)) return -1;
    if (pm == -2) pm = sysconf(_SC_PAGESIZE) == VKFB_PG ? open("/proc/self/pagemap", O_RDONLY | O_CLOEXEC) : -1;
    if (pm < 0) return -1;
    FILE *f = fopen("/proc/self/maps", "re"); if (!f) return -1;
    char ln[512]; int err = 0; uintptr_t at = lo; prun m;
    while (at < hi && maps_line(f, ln, sizeof ln, &err)) {
        if (!maps_range(ln, &m) || m.hi <= at) continue;
        if (m.lo > at || !vkfb_line_anon(ln)) break;
        at = m.hi;
    }
    fclose(f);
    return at >= hi && !err ? pm : -1;
}

// Every page of a new placed map is faulted in at once, while the map is still one mapping. The Adreno 840's kernel driver (kgsl) fills a page of its mapping on the first
// touch, and in a mapping that mprotect has split it takes the page at the touch's distance from the start of that piece, not from the start of the allocation: after the dirty
// tracker had write-protected a texture's pages (nvn_dirty.c; each protection splits the mapping), the first touch of a page past such a split read and wrote the allocation's
// first pages instead of its own. The game's writes went to the wrong memory, the GPU read zeros where the CPU had written, and the CPU read another texture's bytes: Donkey Kong
// Bananza's textures uploaded with blocks of other textures (ASTC 5x4 storage holding 8x8 blocks, which the Adreno decodes to NaN: black cores with white bloom on lamps, rocks
// and signs; magenta and wrong colours elsewhere). A page already in the page table keeps its page through any split, so none is left to be filled later (measured with
// DM_VK_NANSCAN's placed memory test, vka_tex.c ptest). The driver's memory is committed when allocated, so this commits nothing more
// No log line here: it runs inside the swap, with the dirty tracker held (nvn_dirty_hold), and a log line takes stderr's lock, which another thread may hold while it waits
// for the tracker: the game thread's frame statistics hold it while their arguments are read (the texture counts wait for the replay's texture lock), and the replay thread
// holds that lock while it waits for the tracker (nvn_dirty_protect). Pokemon Pokopia stopped there, every thread and the log with it. prefault_line logs after the swap
static uint64_t g_pf_ns, g_pf_bytes;
static int g_pf_nlog, g_pf_refused;
static void prefault_line(void) {
    static int nr; if (g_pf_refused && !nr++) VLOGQ(mem, "placed memory: MADV_POPULATE_READ refused (errno %d): pages touched one by one", g_pf_refused);
    if (g_pf_nlog < 4 || !(g_pf_nlog & 255)) VLOGQ(mem, "placed memory: %.1f MiB faulted in so far, %.1f ms", g_pf_bytes / 1048576.0, g_pf_ns / 1e6); }   // (caller holds g_pl)
void prefault(uintptr_t lo, uintptr_t hi) {
    uint64_t t0 = mono_ns();
#ifndef MADV_POPULATE_READ
#define MADV_POPULATE_READ 22
#endif
    if (madvise((void *)lo, hi - lo, MADV_POPULATE_READ)) { g_pf_refused = errno ? errno : -1;
        for (uintptr_t a = lo; a < hi; a += 4096) (void)*(volatile const uint8_t *)a; }
    g_pf_ns += mono_ns() - t0; g_pf_bytes += hi - lo; g_pf_nlog++;
}

// The exported alias's GPU coherence, once at the first exported-alias placement (logged): vka_fd_probe checks only that the CPU sees the same bytes through the driver's
// map and the host's alias. Here the GPU fills a 64 KiB exported buffer and the CPU reads it through an alias, then the CPU writes through the alias and the GPU copies
// it into a host-visible buffer of the guest kind. A count under 16384 on either side means the alias does not see the GPU's writes (or the GPU the CPU's) without more:
// Kirby and the Forgotten Land on the Adreno 740's system driver never builds its title background (954 pipelines and 11 compute on Turnip at the title, 140 and 0
// there), as if a value the GPU writes and the game polls for never arrives (2026-11-13; open)
static void fd_alias_gpu_probe(void) {
    static int done; if (done) return; done = 1;
    const size_t n = 65536, nw = n / 4; vka_fd_memory ex; VkResult r = vka_fd_create(&vk, V.pd, V.dev, &V.memp, n, V.bda | V.ray << 1, V.fd_alias, &ex);
    if (r) { VLOG("exported alias GPU probe: no allocation (%d)", r); return; }
    volatile uint32_t *al = mmap(NULL, n, PROT_READ | PROT_WRITE, MAP_SHARED, ex.fd, 0);
    VkBuffer sb = VK_NULL_HANDLE; VkDeviceMemory sm = VK_NULL_HANDLE; volatile uint32_t *sp = NULL; VkCommandPool cp = VK_NULL_HANDLE; VkCommandBuffer cb = VK_NULL_HANDLE; VkFence fe = VK_NULL_HANDLE;
    int gpu_seen = -1, drv_seen = -1, cpu_seen = -1;
    if (al == MAP_FAILED) { VLOG("exported alias GPU probe: alias mmap failed (errno %d)", errno); vka_fd_destroy(&vk, V.dev, &ex); return; }
    VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = n, .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT};
    r = vk.vkCreateBuffer(V.dev, &bi, NULL, &sb);
    VkMemoryRequirements mr = {0}; if (!r) vk.vkGetBufferMemoryRequirements(V.dev, sb, &mr);
    uint32_t t = vka_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 0);
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size, .memoryTypeIndex = t};
    if (!r && t == UINT32_MAX) r = VK_ERROR_FEATURE_NOT_PRESENT;
    if (!r) r = vk.vkAllocateMemory(V.dev, &ai, NULL, &sm);
    if (!r) r = vk.vkBindBufferMemory(V.dev, sb, sm, 0);
    void *spv = NULL; if (!r) r = vk.vkMapMemory(V.dev, sm, 0, VK_WHOLE_SIZE, 0, &spv); sp = spv;
    VkCommandPoolCreateInfo pi = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, .queueFamilyIndex = V.qf};
    if (!r) r = vk.vkCreateCommandPool(V.dev, &pi, NULL, &cp);
    VkCommandBufferAllocateInfo ca = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = cp, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1};
    if (!r) r = vk.vkAllocateCommandBuffers(V.dev, &ca, &cb);
    VkFenceCreateInfo fi = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    if (!r) r = vk.vkCreateFence(V.dev, &fi, NULL, &fe);
    for (int pass = 0; pass < 2 && !r; pass++) {   // 0: the GPU fills, the CPU reads through the alias; 1: the CPU writes through the alias, the GPU copies
        if (pass == 0) for (size_t i = 0; i < nw; i++) al[i] = 0;
        else for (size_t i = 0; i < nw; i++) { al[i] = (uint32_t)i ^ 0x3c3c5a5au; sp[i] = 0; }
        VkCommandBufferBeginInfo cbi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
        vk.vkResetCommandBuffer(cb, 0); vk.vkBeginCommandBuffer(cb, &cbi);
        if (pass == 0) vk.vkCmdFillBuffer(cb, ex.buf, 0, n, 0xa5a5a5a5u);
        else { VkBufferCopy c = {0, 0, n}; vk.vkCmdCopyBuffer(cb, ex.buf, sb, 1, &c); }
        VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .dstAccessMask = VK_ACCESS_HOST_READ_BIT};
        vk.vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
        vk.vkEndCommandBuffer(cb);
        VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cb};
        vk.vkResetFences(V.dev, 1, &fe);
        pthread_mutex_lock(&V.qmu); r = vk.vkQueueSubmit(V.q, 1, &si, fe); pthread_mutex_unlock(&V.qmu);
        if (!r) r = vk.vkWaitForFences(V.dev, 1, &fe, VK_TRUE, 2000000000ull);
        if (r) break;
        if (pass == 0) { gpu_seen = drv_seen = 0; const volatile uint32_t *dm = ex.mapped; for (size_t i = 0; i < nw; i++) { gpu_seen += al[i] == 0xa5a5a5a5u; drv_seen += dm[i] == 0xa5a5a5a5u; } }
        else { cpu_seen = 0; for (size_t i = 0; i < nw; i++) cpu_seen += sp[i] == ((uint32_t)i ^ 0x3c3c5a5au); }
    }
    if (r) VLOG("exported alias GPU probe: failed (%d)", r);
    else if (gpu_seen == (int)nw && cpu_seen == (int)nw) VLOGQ(mem, "exported alias GPU probe: coherent both ways (the GPU's writes seen through the alias, the CPU's through the alias seen by the GPU; %zu words)", nw);
    else VRED("exported alias GPU probe: NOT coherent: the GPU's writes seen through the alias in %d of %zu words (through the driver's own map %d), the CPU's writes through the alias seen by the GPU in %d",
              gpu_seen, nw, drv_seen, cpu_seen);
    if (fe) vk.vkDestroyFence(V.dev, fe, NULL);
    if (sb) vk.vkDestroyBuffer(V.dev, sb, NULL);
    if (sm) vk.vkFreeMemory(V.dev, sm, NULL);
    munmap((void *)al, n); vka_fd_destroy(&vk, V.dev, &ex);   // (the pool and its command buffer stay: one of each for the run)
}
// Place [lo, hi) (no segment overlaps it; caller holds g_pl, and g_rw for writing only under DM_VK_MEM_LOCK_WHOLE). 1 = placed, 0 = failed with the range as it was; *grow = the size the driver wants when it is larger than the range
// Where a placement's time goes (logged every 256 placements): buffer and allocation, the protections read, the copy, the maps, the prefault, the protections put back
static uint64_t g_ph[6], g_ph_n, g_ph_skip;
static __thread uint64_t t_place_bytes, t_pend_ns;   // this thread's bytes placed and time in pend_wait (mtl_pool_add's attribution: other threads place while it waits)
// Offset zero is all the normal alias probe covers. Check the exact offset and length on the new
// allocation before touching guest memory. The placement copy overwrites both probe words.
static int alias_tail_ok(const vka_fd_memory *ex, uint32_t head, size_t n) {
    size_t page = (size_t)getpagesize();
    if (n < 3 * page || ((head | n) & (page - 1))) return 0;
    void *at = mmap(NULL, n, PROT_NONE, MAP_ANONYMOUS | MAP_PRIVATE, -1, 0);
    if (at == MAP_FAILED) return 0;
    volatile uint32_t *tail = mmap(at, n, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED, ex->fd, head);
    if (tail == MAP_FAILED) { munmap(at, n); return 0; }
    volatile uint32_t *p = (volatile uint32_t *)((uint8_t *)ex->mapped + head);
    size_t last = n / sizeof *p - 1;
    p[0] = 0x16d57c39; p[last] = 0x701b35ac;
    int ok = tail[0] == p[0] && tail[last] == p[last];
    if (ok) {
        tail[0] = 0x97be637a;
        ok = p[0] == 0x97be637a && !mprotect((uint8_t *)at + page, page, PROT_READ) && tail[last] == p[last];
    }
    munmap((void *)tail, n);
    return ok;
}
// Which memory a placement gets where the device has both kinds (vka_dev.c). Exported: its give-back runs in the background. Ordinary: a sparse buffer can bind it, so the
// pages behind a virtual pool's buffers (stitched) take it, or no view of a range over several pieces could be made (vka_geometry_view)
static int place_exported(int stitched) { return V.fd_alias && !(stitched && V.placed); }
static int place(uintptr_t lo, uintptr_t hi, VkDeviceSize *grow, uint32_t head, int stitched) {
    // A 4 KiB physical span can cross at most one segment start (vka_spv_rawpages.c).
    if (hi <= lo || hi - lo < 4096) return 0;
    VkDeviceSize n = hi - lo; seg_t s = {lo, hi, .refs = 1}; VkResult r; uint64_t p0 = mono_ns(), p1, p2, p3, p4, p5;
    vka_fd_memory exported = {.fd = -1};
    if (place_exported(stitched)) {
        if (V.fd_alias == VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT) fd_alias_gpu_probe();   // the other probes already exchanged data with the GPU
        r = vka_fd_create(&vk, V.pd, V.dev, &V.memp, n + head, V.bda | V.ray << 1, V.fd_alias, &exported);
        if (head && (r || !alias_tail_ok(&exported, head, n))) {
            if (!r) vka_fd_destroy(&vk, V.dev, &exported);
            VLOGQ(mem, "pool join: ordinary placement (combined allocation %d or offset alias unavailable)", r);
            head = 0;
            r = vka_fd_create(&vk, V.pd, V.dev, &V.memp, n, V.bda | V.ray << 1, V.fd_alias, &exported);
        }
        if (r) { VRED("pool memory %#lx+%#llx: exported allocation %d", (unsigned long)lo, (unsigned long long)n, r); return 0; }
        s.buf = exported.buf; s.mem = exported.mem; s.fd_alias = 1;
    } else {
        if (!(s.buf = seg_buffer(n))) { VRED("pool memory %#lx+%#llx: vkCreateBuffer failed", (unsigned long)lo, (unsigned long long)n); return 0; }
        VkMemoryRequirements mr; vk.vkGetBufferMemoryRequirements(V.dev, s.buf, &mr);
        if (V.guest_type == UINT32_MAX || !(mr.memoryTypeBits >> V.guest_type & 1)) {
            VRED("pool memory %#lx+%#llx: the buffer takes types %#x, not the guest type %u", (unsigned long)lo, (unsigned long long)n, mr.memoryTypeBits, V.guest_type);
            vk.vkDestroyBuffer(V.dev, s.buf, NULL); return 0;
        }
        if (mr.size > n && !V.placed_range) { if (grow) *grow = mr.size; vk.vkDestroyBuffer(V.dev, s.buf, NULL); return 0; }   // a whole-memory map would cover bytes past the range
        VkMemoryAllocateFlagsInfo af = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO, .flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT};
        VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .pNext = V.bda ? &af : NULL, .allocationSize = mr.size, .memoryTypeIndex = V.guest_type};
        if ((r = vk.vkAllocateMemory(V.dev, &ai, NULL, &s.mem))) {
            if (n <= V.max_alloc || !V.max_alloc) VRED("pool memory %#lx+%#llx: vkAllocateMemory %d (%.2f GiB placed so far)", (unsigned long)lo, (unsigned long long)n, r, g_placed_bytes / 1073741824.0);
            vk.vkDestroyBuffer(V.dev, s.buf, NULL); return 0;
        }
#if defined(DM_VK_SPARSE_GEOMETRY) && DM_VK_SPARSE_GEOMETRY
        if (vk.vkBindBufferMemory(V.dev, s.buf, s.mem, 0)) {
        VRED_ONCE("guest buffer memory bind failed");
        vk.vkDestroyBuffer(V.dev, s.buf, NULL); vk.vkFreeMemory(V.dev, s.mem, NULL); return 0;
    }
    s.allocation = mr.size;
#else
        vk.vkBindBufferMemory(V.dev, s.buf, s.mem, 0);
#endif
    }
    p1 = mono_ns(); g_ph[0] += p1 - p0;
    prot_warm(lo, hi);
    nvn_dirty_hold((const void *)lo, n);   // (see the note above prot_known; released after swap_end)
    prun pr[MAXRUN]; int npr = prot_runs(lo, hi, pr, MAXRUN), exact = prot_known(pr, &npr, lo, hi);
    int pm = place_pagemap(lo, hi);
    p2 = mono_ns(); g_ph[1] += p2 - p1; p1 = p2;
    void *p = NULL, *q_placed = NULL; int ok = 0, replaced = 0;   // (q_placed: where the driver says it mapped, for the log: p is the plain map taken down before it)
    swap_begin(lo, hi);
    prot_readonly(pr, npr);   // writers wait in the fault hook from here
    if ((s.fd_alias ? (p = (uint8_t *)exported.mapped + head, 0) : vk.vkMapMemory(V.dev, s.mem, 0, VK_WHOLE_SIZE, 0, &p)) == 0 && p) {
        g_ph_skip += copy_readable(p, lo, pr, npr, pm);
        p3 = mono_ns(); g_ph[2] += p3 - p2; p2 = p3;
        replaced = 1;   // (from here the range's pages are replaced: the placed map, or anonymous pages with the bytes after a failed one)
        if (s.fd_alias) {
            void *q = (void *)syscall(__NR_mmap, lo, (size_t)n, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED, exported.fd, head);
            ok = q == (void *)lo; r = ok ? VK_SUCCESS : VK_ERROR_MEMORY_MAP_FAILED;
            if (!ok) { sw_hole_check(lo, n, 0, "exported pool memory"); if (sw_mmap_fixed(lo, n) != MAP_FAILED) memcpy((void *)lo, p, n); }
        } else {
            vk.vkUnmapMemory(V.dev, s.mem); unmap_note(p);
            VkMemoryMapPlacedInfoEXT pi = {VK_STRUCTURE_TYPE_MEMORY_MAP_PLACED_INFO_EXT, .pPlacedAddress = (void *)lo};
            VkMemoryMapInfoKHR mi = {VK_STRUCTURE_TYPE_MEMORY_MAP_INFO_KHR, .pNext = &pi, .flags = VK_MEMORY_MAP_PLACED_BIT_EXT, .memory = s.mem, .offset = 0, .size = V.placed_range ? n : VK_WHOLE_SIZE};
            void *q = NULL;
            r = vk.vkMapMemory2KHR(V.dev, &mi, &q); q_placed = q;
            if (!r && q == (void *)lo) ok = 1;   // (the driver's own mmap: not marked, see swap_end_ok below)
            else {   // the range may be gone now: put anonymous pages back with the bytes, which the memory still holds
                if (!r) unmap_placed(s.mem);
                sw_hole_check(lo, n, 0, "pool memory");
                void *a = sw_mmap_fixed(lo, n);
                if (a != MAP_FAILED && !vk.vkMapMemory(V.dev, s.mem, 0, VK_WHOLE_SIZE, 0, &p)) { memcpy((void *)lo, p, n); vk.vkUnmapMemory(V.dev, s.mem); }
            }
        }
    }
    if (ok && head) { s.head = head; s.join_fd = exported.fd; s.join_map = exported.mapped; }
    else if (exported.fd >= 0) close(exported.fd);
    static int pf = -1; if (pf < 0) { const char *e = getenv("DM_VK_PREFAULT"); pf = !(e && !strcmp(e, "0")); if (!pf) VLOG("DM_VK_PREFAULT=0: placed maps are not faulted in (a diagnostic: DM_VK_NANSCAN's placed memory test shows whether the driver needs it)"); }
    p3 = mono_ns();
    if (ok && pf) prefault(lo, hi);   // before any mprotect splits the mapping (see prefault)
    p4 = mono_ns();
    if (!ok) { for (int i = 0; i < npr; i++) if (pr[i].prot >= 0) sw_mprotect(pr[i].lo, pr[i].hi - pr[i].lo, pr[i].prot); }
    else prot_apply(pr, npr);   // the placed map is read-write: the protections the range had
    swap_end_ok(ok && exact);   // (marked if it failed, a call failed, the runs were not all known or a snapshot was read meanwhile)
    swap_end();
    nvn_dirty_unhold();
    if (ok && pf) prefault_line();
    if (replaced) fb_placed(lo, hi);   // (a file-backed piece under it: its pages were replaced with its bytes; its file range is punched)
    p5 = mono_ns();
    g_ph[3] += p3 - p2; g_ph[4] += p4 - p3; g_ph[5] += p5 - p4;
    if (!(++g_ph_n & 255)) VLOGQ(mem, "placed memory: %llu placements: allocation %.0f ms, protections read %.0f ms (%.0f lines of /proc/self/maps a read), copy %.0f ms (%.0f MiB never touched, not read), maps %.0f ms, prefault %.0f ms, protections back %.0f ms; %d memory maps of %d at the last count",
                               (unsigned long long)g_ph_n, g_ph[0] / 1e6, g_ph[1] / 1e6, (double)g_maps_lines / g_ph_n, g_ph[2] / 1e6, g_ph_skip / 1048576.0, g_ph[3] / 1e6, g_ph[4] / 1e6, g_ph[5] / 1e6, atomic_load(&g_maps_n), atomic_load(&g_maps_max));
    if (vkplace_note(&g_pfail, ok, ok ? 0 : r))
        VRED("placed maps do not work on this driver: %u placements failed in a row (the last: %d%s), none has worked, so the GPU sees none of the game's memory and nothing is drawn; the extension is advertised, a map is refused. Another GPU driver (Settings > GPU driver) may map it (docs/reference/memory.md \"A driver that advertises placed maps and refuses them\")",
             g_pfail.row, g_pfail.result, g_pfail.result == VK_ERROR_MEMORY_MAP_FAILED ? ", VK_ERROR_MEMORY_MAP_FAILED" : "");
    if (!ok) { VRED("pool memory %#lx+%#llx: placed map %d, the driver mapped it at %p", (unsigned long)lo, (unsigned long long)n, r, s.fd_alias ? p : q_placed); if (s.fd_alias) vk.vkUnmapMemory(V.dev, s.mem); vk.vkDestroyBuffer(V.dev, s.buf, NULL); vk.vkFreeMemory(V.dev, s.mem, NULL); return 0; }
    if (V.bda) { VkBufferDeviceAddressInfo bai = {VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO, .buffer = s.buf}; s.bda = vk.vkGetBufferDeviceAddress(V.dev, &bai); }
    if (s.bda) s.bda += s.head;
    if (!lock_whole()) pthread_rwlock_wrlock(&g_rw);
    sg_insert(&s);
    uint64_t placed = (g_placed_bytes += n + s.head);
    if (placed > g_placed_peak) g_placed_peak = placed;
    t_place_bytes += n;
    if (!lock_whole()) pthread_rwlock_unlock(&g_rw);
    vka_mem_grew(n + s.head);   // (its log line outside the table's lock: no log line under a lock another logging thread may wait for)
    return 1;
}
// Ranges detached and not yet given back (unplace_all runs without g_pl). A placement over one of them (a pool sharing an alignment granule with a finalized one, the
// grow path) would put new memory there that the pending give-back then copies from, unmaps and frees (the free takes the new placed range down). cover waits until the
// give-backs over its range end (pend_wait). It drops g_pl while it waits (a give-back waits for fences: other placements must not stall behind it) and cover looks at
// the table again afterwards. Lock order g_pl, g_rw, g_pendmu
static struct { uintptr_t lo, hi; } *g_pend;
static int g_npend, g_pendcap;
pthread_mutex_t g_pendmu = PTHREAD_MUTEX_INITIALIZER;
pthread_cond_t g_pendcv = PTHREAD_COND_INITIALIZER;
int pend_overlaps(uintptr_t lo, uintptr_t hi) { for (int i = 0; i < g_npend; i++) if (g_pend[i].lo < hi && lo < g_pend[i].hi) return 1; return 0; }   // under g_pendmu
static vkps g_ps = VKPS_INIT;
static __thread int t_ps;   // "Pools placed beside the game" below; t_ps: this is its thread
// Caller holds g_pl (and g_rw for writing under DM_VK_MEM_LOCK_WHOLE); 1 = it waited, with both dropped meanwhile and taken again: the table may have changed
static int pend_wait(uintptr_t lo, uintptr_t hi) {
    pthread_mutex_lock(&g_pendmu); int busy = pend_overlaps(lo, hi); pthread_mutex_unlock(&g_pendmu);
    if (!busy) return 0;
    uint64_t t0 = mono_ns();
    if (lock_whole()) pthread_rwlock_unlock(&g_rw);
    pthread_mutex_unlock(&g_pl);
    if (t_ps) vkps_stuck(&g_ps, 1);
    pthread_mutex_lock(&g_pendmu);
    if (give_async()) give_pend_wait(lo, hi);
    else { while (pend_overlaps(lo, hi)) pthread_cond_wait(&g_pendcv, &g_pendmu); pthread_mutex_unlock(&g_pendmu); }
    if (t_ps) vkps_stuck(&g_ps, 0);
    pthread_mutex_lock(&g_pl);
    if (lock_whole()) pthread_rwlock_wrlock(&g_rw);
    uint64_t dt = mono_ns() - t0; t_pend_ns += dt;
    static int nl; if (nl++ < 8) VLOGQ(mem, "pool memory %#lx+%#lx: waited %.1f ms for the give-back of an overlapping segment before placing", (unsigned long)lo, (unsigned long)(hi - lo), dt / 1e6);
    return 1;
}
void pend_done(uintptr_t lo, uintptr_t hi) {
    pthread_mutex_lock(&g_pendmu);
    for (int i = 0; i < g_npend; i++) if (g_pend[i].lo == lo && g_pend[i].hi == hi) { g_pend[i] = g_pend[--g_npend]; break; }
    pthread_cond_broadcast(&g_pendcv); pthread_mutex_unlock(&g_pendmu);
}
static void detach(int i, segvec *v) {   // caller holds g_pl, and g_rw for writing
    pthread_mutex_lock(&g_pendmu);
    if (g_npend == g_pendcap) { g_pendcap = g_pendcap ? 2 * g_pendcap : 16; g_pend = realloc(g_pend, (size_t)g_pendcap * sizeof *g_pend); }
    g_pend[g_npend].lo = g_sg[i].lo; g_pend[g_npend++].hi = g_sg[i].hi;
    pthread_mutex_unlock(&g_pendmu);
    if (v->n == v->cap) { v->cap = v->cap ? v->cap * 2 : 8; v->s = realloc(v->s, (size_t)v->cap * sizeof *v->s); }
    v->s[v->n++] = g_sg[i];
    atomic_fetch_add(&g_sg_gen, 1);
    memmove(&g_sg[i], &g_sg[i + 1], (size_t)(g_nsg - i - 1) * sizeof *g_sg); g_nsg--;
}
// Give a detached segment back: anonymous memory with its bytes and protection over its range. Called without g_rw (a submission being recorded may hold it while its fence
// is reserved). The Vulkan memory is freed before the anonymous pages move in: the Adreno driver's vkFreeMemory takes the placed range down even after an unmap with
// VK_MEMORY_UNMAP_RESERVE_BIT_EXT, so freeing it later (once the GPU was past it) unmapped the game's heap pages there and the next access faulted (DKB, after its
// accessibility screen). So the GPU is waited for first; the game finalizes a pool only once its GPU work is done, so the wait is short. It comes before the range turns
// read-only: the completion thread writes events and counter reports into pools, and one that faults on this range would wait for the swap while the swap waits for it.
// Memory the GPU is not known to be done with (the wait ran into the hang time, or a GPU hang was declared) is never freed: it stays allocated (leaked) behind the anonymous pages,
// since a free under work the GPU still runs faults the GPU (freed anyway after 2 s before, on the way to a system restart on the phone)
_Atomic uint32_t vka_seg_gen;   // bumped whenever a segment's buffer is destroyed: views made over segment buffers (vka_tbuf.c) are made again
static void seg_free(const seg_t *s, int waited, uint64_t fence) {
    if (s->head) close(s->join_fd);   // retired before promotion, or part of a different join
    atomic_fetch_add(&vka_seg_gen, 1);
    if (waited) { if (s->fd_alias) vk.vkUnmapMemory(V.dev, s->mem); vk.vkDestroyBuffer(V.dev, s->buf, NULL); vk.vkFreeMemory(V.dev, s->mem, NULL); return; }
    static _Atomic int nk; if (atomic_fetch_add(&nk, 1) < 8) VRED("giving back pool memory %#lx+%#zx: the GPU is not known to be done with it (fence %llu%s): its Vulkan memory is kept, not freed",
                                                               (unsigned long)s->lo, (size_t)(s->hi - s->lo), (unsigned long long)fence, vka_hung() ? ", GPU hang" : " not reached in the hang time");
}
// Detached pools stay charged through the fence wait and copy, and indefinitely if the wait fails.
// A join takes over the same charge and retires its old parts with seg_free directly.
void unplace_free(const seg_t *s, int waited, uint64_t fence) {
    seg_free(s, waited, fence);
    if (waited) g_placed_bytes -= s->hi - s->lo + s->head;
}
void unplace_after(const seg_t *sp, uint64_t fence, int waited, int worker) {
    seg_t s = *sp; size_t n = s.hi - s.lo;
    // A new lazy pool can start tracking this range after the finalizer returns.
    // Keep its protections stable until the swap ends, as in give_restore.
    if (worker) prot_warm(s.lo, s.hi);
    int untracked = worker ? nvn_dirty_give_hold((void *)s.lo, n) : 0;
    int sparse = VKA_ENV("DM_VK_UNPLACE_SPARSE", 0);
    size_t pages = ((n - 1) >> 12) + 1, words = (pages + 63) >> 6, copied = 0;
    prun local_runs[MAXRUN], *pr = local_runs;
    int npr = prot_runs(s.lo, s.hi, pr, MAXRUN);
    if (sparse && !npr) {
        // A fragmented segment may exceed MAXRUN. Only replace a mapping whose protections we can restore.
        if (pages > MAXRUN && pages <= INT_MAX) {
            pr = calloc(pages, sizeof *pr);
            if (pr) npr = prot_runs_text(s.lo, s.hi, pr, (int)pages);
        }
    }
    uint8_t *t = MAP_FAILED;
    if (sparse) {
        if (npr) t = mmap(NULL, n, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (t == MAP_FAILED) {
            if (pr != local_runs) free(pr);
            if (worker) nvn_dirty_give_unhold(untracked);
            atomic_fetch_add(&vka_seg_gen, 1);
            if (s.head) close(s.join_fd);
            VRED_ONCE("giving back pool memory %#lx+%#zx: %s unavailable, keeping the mapping", (unsigned long)s.lo, n, npr ? "staging memory" : "protections");
            return;
        }
    }
    int exact = prot_known(pr, &npr, s.lo, s.hi);
    uint64_t local[128], *bits = NULL, start = 0;
    if (sparse) {
        start = mono_ns();
        if (words <= 128) { bits = local; memset(bits, 0, words * sizeof *bits); }
        else bits = calloc(words, sizeof *bits);
    }
    swap_begin(s.lo, s.hi);
    prot_readonly(pr, npr);
    if (!sparse) t = mmap(NULL, n, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (t != MAP_FAILED)
        for (int k = 0; k < npr; k++) {
            if (pr[k].prot < 0 || !(pr[k].prot & PROT_READ)) continue;
            if (bits) {
                for (uintptr_t a = pr[k].lo; a < pr[k].hi; a += 4096) {
                    uint64_t page[512];
                    size_t len = pr[k].hi - a < sizeof page ? pr[k].hi - a : sizeof page;
                    if (len & 7) page[len / 8] = 0;
                    memcpy(page, (const void *)a, len);
                    for (size_t j = 0; j < (len + 7) / 8; j++) if (page[j]) {
                        size_t i = (a - s.lo) >> 12;
                        memcpy(t + (a - s.lo), page, len);
                        bits[i >> 6] |= UINT64_C(1) << (i & 63);
                        copied++;
                        break;
                    }
                }
                continue;
            }
            if (sparse) {   // bitmap allocation failed: keep every readable byte
                memcpy(t + (pr[k].lo - s.lo), (const void *)pr[k].lo, pr[k].hi - pr[k].lo);
                continue;
            }
            for (uintptr_t a = pr[k].lo; a < pr[k].hi; a += 4096) {   // zero pages stay untouched (uncommitted)
                const uint64_t *w = (const uint64_t *)a; uint64_t o = 0; for (int j = 0; j < 512 && !o; j++) o |= w[j];
                if (o) memcpy(t + (a - s.lo), (const void *)a, 4096);
            }
        }
    if (!s.fd_alias) unmap_placed(s.mem);   // the exported alias is replaced below before its independent driver map is freed
    // DM_VK_UNPLACE_REMAP=1 (experiment, off): map the memory again where the driver likes, so that the address the driver keeps is outside the guest range, then move the
    // pages in before the free (no hole, if the driver's free takes down only its last map). Checked after the free: a range the free took down anyway is [RED]
    void *elsewhere = NULL;
    int restored = 0;
    if (!s.fd_alias && waited && t != MAP_FAILED && VKA_ENV("DM_VK_UNPLACE_REMAP", 0) && (vk.vkMapMemory(V.dev, s.mem, 0, VK_WHOLE_SIZE, 0, &elsewhere) || !elsewhere)) elsewhere = NULL;
    if (!s.fd_alias && !elsewhere) unplace_free(&s, waited, fence);
    // Open: from the driver's vkFreeMemory, which takes the range down (above), to this mremap the guest range has a hole, and another thread's mmap(NULL) (the driver's,
    // libc's malloc: calls this library does not see) could be given part of it. The window is the few microseconds between the two calls, and it cannot be closed here:
    // anything mapped into the range before the free (a reservation, these pages) is taken down by the free, and the free cannot wait until after (the bug above). What
    // is done: sw_hole_check reserves the range and says so ([RED]) when another mapping took part of it, which the mremap then replaces. A driver that keeps the range
    // reserved after an unmap with VK_MEMORY_UNMAP_RESERVE_BIT_EXT, as the extension specifies (the application owns the range from the unmap on), has no hole: the
    // mremap replaces that reservation. DM_VK_UNPLACE_REMAP is the experiment for a driver that does not (not yet tried on the phone)
    if (!s.fd_alias && t != MAP_FAILED) sw_hole_check(s.lo, n, waited && !elsewhere, "giving back pool memory");
    if (t == MAP_FAILED) {
        VRED_ONCE("giving back pool memory %#lx+%#zx: no anonymous pages with its bytes: they are lost", (unsigned long)s.lo, n);
        sw_mmap_fixed(s.lo, n);
    } else {
        void *dst = sw_mmap_fixed(s.lo, n);
        restored = dst != MAP_FAILED;
        if (!restored) {
            VRED_ONCE("giving back pool memory %#lx+%#zx: fixed map failed (errno %d)", (unsigned long)s.lo, n, errno);
        } else if (bits && copied < pages) {
            for (size_t w = 0; w < words; w++) {
                for (uint64_t b = bits[w]; b; b &= b - 1) {
                    size_t off = (64 * w + __builtin_ctzll(b)) << 12;
                    memcpy((uint8_t *)dst + off, t + off, n - off < 4096 ? n - off : 4096);
                }
            }
        } else {
            memcpy(dst, t, n);
        }
        munmap(t, n);
    }
    if (s.fd_alias) unplace_free(&s, waited, fence);
    if (elsewhere) {
        vk.vkUnmapMemory(V.dev, s.mem); unplace_free(&s, waited, fence);
        if (msync((void *)s.lo, n, MS_ASYNC)) {   // the free took the range down after all: the bytes are lost
            static int nr; if (nr++ < 4) VRED("DM_VK_UNPLACE_REMAP: the driver's vkFreeMemory took down pool memory %#lx+%#zx after the anonymous pages moved in: the experiment fails on this driver (the bytes are lost)", (unsigned long)s.lo, n);
            restored = 0;
            sw_mmap_fixed(s.lo, n);
        } else { static int nl; if (!nl++) VLOG("DM_VK_UNPLACE_REMAP: pool memory %#lx+%#zx freed after the anonymous pages moved in, and the range stayed mapped", (unsigned long)s.lo, n); }
    }
    for (int k = 0; k < npr; k++) if (pr[k].prot >= 0 && pr[k].prot != (PROT_READ | PROT_WRITE)) sw_mprotect(pr[k].lo, pr[k].hi - pr[k].lo, pr[k].prot);
    swap_end_ok(t != MAP_FAILED && exact);   // (marked as well when a call failed, e.g. the mremap and its fallback map)
    swap_end();
    if (worker) nvn_dirty_give_unhold(untracked);
    if (pr != local_runs) free(pr);
    if (bits) {
        static _Atomic unsigned logs;
        if (restored && atomic_load(&logs) < 4 && atomic_fetch_add(&logs, 1) < 4)
            VLOGQ(mem, "pool give-back took %.1f ms, skipped %zu of %zu pages", (mono_ns() - start) / 1e6, pages - copied, pages);
        if (bits != local) free(bits);
    }
    uint64_t left = vka_mem_placed_bytes(NULL);
    static _Atomic unsigned nlog;
    if (atomic_load(&nlog) < 4 && atomic_fetch_add(&nlog, 1) < 4)
        VLOGQ(mem, "pool memory %#lx+%#zx given back as anonymous memory (%.2f GiB placed)", (unsigned long)s.lo, n, left / 1073741824.0);
}
static void unplace(const seg_t *s) {
    uint64_t fence = vka_fence_last();
    unplace_after(s, fence, vka_wait_done(fence, vka_hang_ns()) && !vka_hung(), 0);
}
static void unplace_all(segvec *v) { for (int i = 0; i < v->n; i++) { unplace(&v->s[i]); pend_done(v->s[i].lo, v->s[i].hi); } free(v->s); *v = (segvec){0}; }
const seg_t *g_give_ready;   // under g_pendmu
_Atomic int g_give_visible;
struct give_region_state g_give_region[2];   // heap and alias, set during guest address-space initialization

void dm_gfx_guest_region(void *base, size_t len, const char *name) {
    int i = !strcmp(name, "alias");
    g_give_region[i].lo = (uintptr_t)base; g_give_region[i].hi = (uintptr_t)base + len;
}

static int give_overlap(uintptr_t lo, uintptr_t hi) {   // under g_pendmu
    const seg_t *s = g_give_ready;
    return s && s->lo < hi && lo < s->hi;
}
static int give_wait(uintptr_t lo, uintptr_t hi) {
    if (!atomic_load(&g_give_visible) || hi <= lo) return 0;
    pthread_mutex_lock(&g_pendmu);
    int busy = give_overlap(lo, hi);
    while (give_overlap(lo, hi)) pthread_cond_wait(&g_pendcv, &g_pendmu);
    pthread_mutex_unlock(&g_pendmu);
    return busy;
}
void give_prep(void *addr, size_t len) {
    uintptr_t lo = (uintptr_t)addr;
    give_wait(lo, lo + len);
    swap_prep(addr, len);
}
static void sl_add(seglist *l, uintptr_t lo) { if (l->n == l->cap) { l->cap = l->cap ? l->cap * 2 : 2; l->lo = realloc(l->lo, (size_t)l->cap * sizeof *l->lo); } l->lo[l->n++] = lo; }
static int sl_has(const seglist *l, uintptr_t lo) { for (int i = 0; i < l->n; i++) if (l->lo[i] == lo) return 1; return 0; }
// A placement can drop g_pl in pend_wait after growing its list. Keep the current list visible
// to joins until publication, including the window between table removal and uncover on deletion.
// Register and unregister under g_pmu. Only touch the entries under g_pl while registered.
typedef struct sl_work { seglist *list; struct sl_work *next; } sl_work;
static sl_work *g_sl_work;
static void sl_begin(sl_work *w, seglist *l) {
    *w = (sl_work){l, g_sl_work};
    g_sl_work = w;
}
static void sl_end(sl_work *w) {
    sl_work **p = &g_sl_work;
    while (*p != w) p = &(*p)->next;
    *p = w->next;
}
static int place_ref(uintptr_t lo, uintptr_t hi, VkDeviceSize *grow, seglist *l, int stitched) { if (!place(lo, hi, grow, 0, stitched)) return 0; sl_add(l, lo); return 1; }
// Make [lo, hi) GPU-visible: segments over what no segment covers yet, references on the ones that do, all listed in l. 0 = some part is not placed. Caller holds g_pl
// (so the table changes under no one else here: it is read without g_rw, and written under it), except while pend_wait waits: then the step starts again at a.
// A segment l lists already (a pool placed by parts holds its earlier parts there) takes no second reference
static int cover(uintptr_t lo, uintptr_t hi, seglist *l, int stitched) {
    int ok = 1;
    for (uintptr_t a = lo; a < hi;) {
        int k = sg_find(a);
        if (k >= 0 && a < g_sg[k].hi) {
            if (!sl_has(l, g_sg[k].lo)) { if (!lock_whole()) pthread_rwlock_wrlock(&g_rw); g_sg[k].refs++; if (!lock_whole()) pthread_rwlock_unlock(&g_rw); sl_add(l, g_sg[k].lo); }
            a = g_sg[k].hi; continue;
        }
        uintptr_t e = k + 1 < g_nsg && g_sg[k + 1].lo < hi ? g_sg[k + 1].lo : hi;   // the gap up to the next segment
        VkDeviceSize grow = 0;
        if (pend_wait(a, e)) continue;
        if (place_ref(a, e, &grow, l, stitched)) { a = e; continue; }
        if (grow) {   // the driver wants more than the gap: take the bytes after it too, when nothing placed is there
            uintptr_t g = a + ((grow + pg_align() - 1) & ~(VkDeviceSize)(pg_align() - 1));
            if (k + 1 >= g_nsg || g_sg[k + 1].lo >= g) { if (pend_wait(a, g)) continue; if (place_ref(a, g, NULL, l, stitched)) { a = g; continue; } }
            VRED("pool memory %#lx+%#lx: the driver wants %llu bytes, which would overlap placed memory: not placed", (unsigned long)a, (unsigned long)(e - a), (unsigned long long)grow);
            ok = 0; a = e; continue;
        }
        uintptr_t piece = V.max_alloc ? (uintptr_t)V.max_alloc & ~(pg_align() - 1) : 0;
        if (piece && e - a > piece) {   // larger than one allocation can be: pieces of maxMemoryAllocationSize (a lookup answers within one piece)
            VLOGQ(mem, "pool memory %#lx+%#lx is larger than one allocation: placed in pieces of %lu MiB", (unsigned long)a, (unsigned long)(e - a), (unsigned long)(piece >> 20));
            for (uintptr_t b = a; b < e; b += piece) ok &= place_ref(b, b + piece < e ? b + piece : e, NULL, l, stitched);
            a = e; continue;
        }
        ok = 0; a = e;
    }
    return ok;
}
// Drop a pool's references; segments no pool needs any more are given back. Caller holds g_pl and g_rw for writing
static void uncover(seglist *l, segvec *v) {
    for (int j = 0; j < l->n; j++) { int k = sg_find(l->lo[j]); if (k >= 0 && g_sg[k].lo == l->lo[j] && --g_sg[k].refs <= 0) detach(k, v); }
    free(l->lo); *l = (seglist){0};
}

// Without placed maps (an emulator's driver), host memory the GPU sees: one allocation of the guest type mapped wherever the driver maps it, entered as a segment at that address.
// For the selftest and vka_later.c (a game's pools must sit at their own addresses); it stays for the process's life
void *vka_mem_mapped(size_t n) {
    if (!n || !vka_init()) return NULL;
    if (n < 4096) n = 4096;   // keep the minimum segment length even on an unaligned map
    seg_t s = {.refs = 1 << 30}; void *p = NULL; VkMemoryRequirements mr;
    if (!(s.buf = seg_buffer(n))) return NULL;
    vk.vkGetBufferMemoryRequirements(V.dev, s.buf, &mr);
    VkMemoryAllocateFlagsInfo af = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO, .flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT};
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .pNext = V.bda ? &af : NULL, .allocationSize = mr.size, .memoryTypeIndex = V.guest_type};
    if (V.guest_type == UINT32_MAX || !(mr.memoryTypeBits >> V.guest_type & 1) || vk.vkAllocateMemory(V.dev, &ai, NULL, &s.mem) || vk.vkBindBufferMemory(V.dev, s.buf, s.mem, 0)
        || vk.vkMapMemory(V.dev, s.mem, 0, VK_WHOLE_SIZE, 0, &p)) { vk.vkDestroyBuffer(V.dev, s.buf, NULL); if (s.mem) vk.vkFreeMemory(V.dev, s.mem, NULL); return NULL; }
    memset(p, 0, n);
    s.lo = (uintptr_t)p; s.hi = s.lo + n;
    if (V.bda) { VkBufferDeviceAddressInfo bdi = {VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO, .buffer = s.buf}; s.bda = vk.vkGetBufferDeviceAddress(V.dev, &bdi); }
    pthread_mutex_lock(&g_pl); pthread_rwlock_wrlock(&g_rw); sg_insert(&s); pthread_rwlock_unlock(&g_rw); pthread_mutex_unlock(&g_pl);
    return p;
}

// The host gives [lo, hi) back (heap shrink, UnmapPhysicalMemory). Pools live there are a game error: their segments are given back first (logged), then the host's own release runs
static void lazy_release_note(uintptr_t lo, uintptr_t hi);
int vka_mem_release(uintptr_t lo, uintptr_t hi) {
    if (!vka_ok() || hi <= lo) return 0;
    segvec v = {0};
    pthread_mutex_lock(&g_pl);
    if (give_async()) give_map_wait(lo, hi, 1);
    pthread_rwlock_wrlock(&g_rw);
    int k = sg_find(lo); if (k < 0 || g_sg[k].hi <= lo) k++;
    while (k < g_nsg && g_sg[k].lo < hi) {
        static _Atomic int nred; if (atomic_fetch_add(&nred, 1) < 8) VRED("guest memory %#lx+%#lx is given back under live pool memory %#lx+%#lx: that memory leaves the GPU", (unsigned long)lo, (unsigned long)(hi - lo), (unsigned long)g_sg[k].lo, (unsigned long)(g_sg[k].hi - g_sg[k].lo));
        detach(k, &v);
    }
    pthread_rwlock_unlock(&g_rw); pthread_mutex_unlock(&g_pl);
    unplace_all(&v);
    lazy_release_note(lo, hi);   // pools not placed yet (DM_VK_PLACE_LAZY) over the range: their storage leaves the guest too
    fb_gone(lo, hi, 0);          // file-backed pieces there: dropped (the host maps fresh pages over the range next)
    return 0;
}

// The segments this thread found, by address block (the draws look up their vertex and uniform buffers, ~10 lookups a draw): valid while g_sg_gen stands.
// A segment is unplaced only after the last fence reserved has completed (unplace), so one still in a cache that the generation has not caught yet is not freed under
// a submission that uses it
enum { NLC = 1024 };   // direct-mapped by 64 KiB block of the address: the level's ~8,000 draws read buffers in ~1,000 segments
// Keep ownership and mapping state out of the hot lookup cache. bda already points at the first visible byte.
typedef struct { uintptr_t lo, hi; VkBuffer buf; VkDeviceAddress bda; uint32_t head; } seg_view;
// A slot also keeps the gap around the last address it missed: no segment lies in [lo, hi) of it. An address in no segment (a virtual pool's, most of all) took g_rw and the
// search at every lookup. After 3decker-NX a66cece1b (GPL-3.0-or-later)
typedef struct { uint64_t gen; seg_view s[NLC]; uintptr_t gap[NLC][2]; } lcache;
_Static_assert(NLC == 1 << (64 - 54), "the slot is the top 10 bits of a hash");
static __thread lcache *t_lc;
static pthread_key_t g_lc_key;   // frees a thread's cache (56 KB) at its exit: a game that starts loader threads for every level left one behind for each
static void lc_free(void *c) { t_lc = NULL; free(c); }
static void lc_key_init(void) { if (pthread_key_create(&g_lc_key, lc_free)) die("cannot create the key for a thread's segment cache"); }
static lcache *lc_new(void) {
    static pthread_once_t once = PTHREAD_ONCE_INIT; pthread_once(&once, lc_key_init);
    lcache *c = calloc(1, sizeof *c); if (c) pthread_setspecific(g_lc_key, c);
    return c;
}
// The recording thread's cache outside TLS: a __thread variable of a dlopen'ed library is reached through the dynamic TLS descriptor resolver at every access, and the
// lookups run ~10 times a draw (profile p2: the lookup 8 % of the replay thread, the resolver in it). The first thread that records a submission (vka_mem_rec_thread) owns it
// for the life of the process; any other thread keeps its own TLS cache, so the global one is only ever touched by its owner (DM_VK_LC_GLOBAL=0: TLS for every thread)
static lcache g_rlc;
static _Atomic(void *) g_rlc_tp;
// DM_VK_LOOKUP_KEEP (live, default 1, read at each submission): what a lookup found is kept for more cases, the gaps below and the virtual pools' runs in vka_buffer_run.
// Counted by the recording thread for the "address searches" line (vka_perf.c): lookups that took g_rw, and walks of a virtual pool's page table
static _Atomic int g_lk_keep = 1;
static _Atomic uint64_t g_lk_search, g_lk_walk;
void vka_mem_lookup_counts(uint64_t *search, uint64_t *walk) { *search = atomic_load(&g_lk_search); *walk = atomic_load(&g_lk_walk); }
static int lookup_keep(void) { return atomic_load_explicit(&g_lk_keep, memory_order_relaxed); }
void vka_mem_rec_thread(void) {
    atomic_store_explicit(&g_lk_keep, VKA_ENV("DM_VK_LOOKUP_KEEP", 1) != 0, memory_order_relaxed);
    void *tp = __builtin_thread_pointer(), *none = NULL;
    if (!atomic_load_explicit(&g_rlc_tp, memory_order_relaxed) && VKA_ENV("DM_VK_LC_GLOBAL", 1)) atomic_compare_exchange_strong(&g_rlc_tp, &none, tp);
}
static const seg_view *lookup(uintptr_t a, seg_view *tmp) {   // the segment holding a, or NULL
    lcache *c;
    if (__builtin_thread_pointer() == atomic_load_explicit(&g_rlc_tp, memory_order_relaxed)) c = &g_rlc;
    else { c = t_lc; if (!c) c = t_lc = lc_new(); }
    uint64_t gen = atomic_load_explicit(&g_sg_gen, memory_order_acquire);
    int keep = lookup_keep();   // hashed: the plain mask puts ranges 64 MiB apart in one slot
    unsigned li = keep ? (unsigned)((uint64_t)(a >> 16) * 0x9E3779B97F4A7C15ull >> 54) : (unsigned)(a >> 16) & (NLC - 1);
    seg_view *e = c ? &c->s[li] : NULL;
    if (e && c->gen == gen) {
        if (a >= e->lo && a < e->hi) return e;
        if (keep && a >= c->gap[li][0] && a < c->gap[li][1]) return NULL;
    }
    if (c == &g_rlc) atomic_fetch_add_explicit(&g_lk_search, 1, memory_order_relaxed);
    if (pthread_rwlock_tryrdlock(&g_rw)) {   // contended: a table edit (or, under DM_VK_MEM_LOCK_WHOLE, a placement) holds it
        uint64_t t0 = mono_ns(); pthread_rwlock_rdlock(&g_rw);
        atomic_fetch_add_explicit(c == &g_rlc ? &g_lkw_rec_ns : &g_lkw_oth_ns, mono_ns() - t0, memory_order_relaxed);
    }
    gen = atomic_load_explicit(&g_sg_gen, memory_order_relaxed);   // (it moves only under the write lock: it names the table searched here)
    if (c && c->gen != gen) { memset(c->s, 0, sizeof c->s); memset(c->gap, 0, sizeof c->gap); c->gen = gen; }
    int i = sg_find(a); const seg_view *r = NULL;
    if (i >= 0 && a < g_sg[i].hi) {
        const seg_t *s = &g_sg[i];
        *tmp = (seg_view){s->lo, s->hi, s->buf, s->bda, s->head}; r = tmp;
        if (c) *e = *tmp;
    } else if (c) {   // from the segment before it to the one after it
        c->gap[li][0] = i >= 0 ? g_sg[i].hi : 0; c->gap[li][1] = i + 1 < g_nsg ? g_sg[i + 1].lo : UINTPTR_MAX;
    }
    pthread_rwlock_unlock(&g_rw);
    return r;
}
int vka_addr(uint64_t addr, uint64_t len, VkBuffer *buf, VkDeviceSize *off, VkDeviceAddress *bda) {
    seg_view tmp; const seg_view *g = lookup((uintptr_t)addr, &tmp);
    int ok = g && addr + len <= g->hi;
    if (ok) { if (buf) *buf = g->buf; if (off) *off = addr - g->lo + g->head; if (bda) *bda = g->bda ? g->bda + (addr - g->lo) : 0; }
    return ok;
}

// Diagnostics (DM_VK_NANSCAN): the segment holding addr and its neighbours
void vka_mem_describe(uint64_t addr, char *out, size_t n) {
    pthread_rwlock_rdlock(&g_rw);
    int i = sg_find((uintptr_t)addr); size_t o = 0;
    o += (size_t)snprintf(out + o, n - o, "%d segments; ", g_nsg);
    for (int k = i - 1; k <= i + 1 && o < n; k++) if (k >= 0 && k < g_nsg)
        o += (size_t)snprintf(out + o, n - o, "%s[%#lx-%#lx refs %d mem %#llx] ", k == i ? "*" : "", (unsigned long)g_sg[k].lo, (unsigned long)g_sg[k].hi, g_sg[k].refs, (unsigned long long)(uintptr_t)g_sg[k].mem);
    pthread_rwlock_unlock(&g_rw);
}
uint64_t vka_addr_run(uint64_t addr, uint64_t len, VkBuffer *buf, VkDeviceSize *off) {
    seg_view tmp; const seg_view *g = lookup((uintptr_t)addr, &tmp); uint64_t n = 0;
    if (g) { n = g->hi - addr; if (n > len) n = len; *buf = g->buf; *off = addr - g->lo + g->head; }
    return n;
}

// GPU-only operands may name a sparse reservation. Keep CPU-visible lookups strict: success there
// also authorizes a direct load from the original address. Both the mapping and VkBuffer must cover the run.
uint64_t vka_buffer_run(uint64_t addr, uint64_t len, VkBuffer *buf, VkDeviceSize *off, uint64_t *physical) {
    // A run in a virtual pool, kept on the recording thread while the segments and every virtual pool's pages stand: the same few ranges are bound draw after draw, and each
    // took the pools' lock and a walk of the page table. The generations are read first, so a change during the walk leaves a key that never matches. After 3decker-NX
    // 3f2142f2d (GPL-3.0-or-later)
    typedef struct { uint64_t addr, len, segments, pages, p, n; VkBuffer buf; VkDeviceSize off; } kept_run;
    static kept_run kept[1024];
    uint64_t p = addr, n = vka_addr_run(addr, len, buf, off);
    if (!n && len) {
        int rec = __builtin_thread_pointer() == atomic_load_explicit(&g_rlc_tp, memory_order_relaxed);
        kept_run *k = rec && lookup_keep() ? &kept[(addr ^ (len << 32 | len >> 32)) * 0x9E3779B97F4A7C15ull >> 54] : NULL;
        uint64_t segments = vka_mem_gen(), pages = nvn_sparse_gen();
        if (k && k->n && k->addr == addr && k->len == len && k->segments == segments && k->pages == pages) {
            *buf = k->buf; *off = k->off; p = k->p; n = k->n;
        } else {
            if (rec) atomic_fetch_add_explicit(&g_lk_walk, 1, memory_order_relaxed);
            n = nvn_sparse_buffer_run(addr, len, &p);
            if (n) n = vka_addr_run(p, n, buf, off);
            if (n && k) *k = (kept_run){addr, len, segments, pages, p, n, *buf, *off};
        }
    }
    if (physical) *physical = p;
    return n;
}
#if defined(DM_VK_SPARSE_GEOMETRY) && DM_VK_SPARSE_GEOMETRY
// A storage buffer whose pages lie in separate physical pieces. Bound as its first piece alone, a store past the page break is dropped and a load reads 0.
// Windows of the reservation, two descriptor ranges long and one range apart: every address in one has a full range behind it, so buffers near each other share a view.
// Returns the bytes bound (at most n), or 0 when there is no view. Stores through it and through the pieces' own buffers are ordered by vka_barrier's full barrier
// (Turnip flushes its shader cache between aliases while sparseResidencyAliased is enabled).
uint64_t vka_storage_view(uint64_t a, uint64_t n, VkBuffer *buf, VkDeviceSize *off) {
    uint64_t lo, hi, w = V.sb_range & ~4095ull;
    if (!w || w > (512ull << 20)) w = 512ull << 20;   // (a view is at most 1 GiB: geo_create)
    if (!n || !nvn_sparse_extent(a, &lo, &hi)) return 0;
    lo += (a - lo) / w * w;
    if (hi - lo > 2 * w) hi = lo + 2 * w;
    if (n > hi - a) n = hi - a;
    if (!vka_geometry_view(lo, hi - lo, 1, GEO_STORAGE, buf, off)) return 0;
    *off += a - lo;
    return n;
}
#endif

// Raw global memory's sink (dmsh_abi.h DMSH_GMEM_MAP_*, entry 0's words 6 and 7; spv_gmem.py gmem_sink): the device address of a buffer of its own that the library's
// branchless helpers load from and store to when an address lies in no pool, so such an access touches no guest memory (the translator's helpers skipped it in a branch).
// The buffer is 16 KiB, the sink the 8 KiB-aligned address in it. Made once; 0 without buffer device addresses or when it could not be made (logged)
uint64_t vka_mem_sink(void) {
    static uint64_t bda; static int tried;
    if (tried || !V.bda) return bda;
    tried = 1;
    VkBuffer b; VkDeviceMemory mem; VkMemoryRequirements mr;
    VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = 2 * VKA_GMEM_SINK_ALIGN, .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT};
    if (vk.vkCreateBuffer(V.dev, &bi, NULL, &b)) { VRED("raw global memory sink: vkCreateBuffer failed"); return 0; }
    vk.vkGetBufferMemoryRequirements(V.dev, b, &mr);
    uint32_t t = vka_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0);
    if (t == UINT32_MAX) t = vka_mem_type(mr.memoryTypeBits, 0, 0);
    VkMemoryAllocateFlagsInfo af = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO, .flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT};
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .pNext = &af, .allocationSize = mr.size, .memoryTypeIndex = t};
    if (t == UINT32_MAX || vk.vkAllocateMemory(V.dev, &ai, NULL, &mem)) { VRED("raw global memory sink: no memory"); vk.vkDestroyBuffer(V.dev, b, NULL); return 0; }
    vk.vkBindBufferMemory(V.dev, b, mem, 0);
    VkBufferDeviceAddressInfo bdi = {VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO, .buffer = b};
    bda = vka_gmem_sink_at(vk.vkGetBufferDeviceAddress(V.dev, &bdi));   // 8 KiB aligned inside the buffer: its low word never reads as a hint (vka_gmem.h)
    return bda;   // (kept for the process's life)
}

// What a raw guest pointer can reach, in address order (raw global memory's table, vka_draw.c gmem_map): the placed segments, and the mapped pages of the sparse virtual
// pools through the segments that hold their physical memory. At most max, the count returned; the placed segments come first when there is no room for all
int vka_mem_chunks(uint64_t *lo, uint64_t *hi, uint64_t *bda, int max) {
    static uint64_t rows[DMSH_GMEM_MAP_ENTRIES][3];   // (the replay thread's)
    static uint64_t walked; static int runs; uint64_t gen = nvn_sparse_gen();   // (read before the walk: a mapping that comes meanwhile moves it, and the next table walks again)
    if (walked != gen + 1) { runs = nvn_sparse_runs(rows, DMSH_GMEM_MAP_ENTRIES); walked = gen + 1; }   // before g_rw: the page table's lock never nests in it
    int nr = runs, over = nr > DMSH_GMEM_MAP_ENTRIES;
    if (over) nr = DMSH_GMEM_MAP_ENTRIES;
    pthread_rwlock_rdlock(&g_rw);
    int placed = 0, n = 0, i = 0; for (int k = 0; k < g_nsg; k++) placed += g_sg[k].bda != 0;
    int room = max > placed ? max - placed : 0;
    for (int r = 0; r <= nr; r++) {
        uint64_t at = r < nr ? rows[r][0] : UINT64_MAX;
        for (; i < g_nsg && g_sg[i].lo < at; i++) if (g_sg[i].bda && n < max) { lo[n] = g_sg[i].lo; hi[n] = g_sg[i].hi; bda[n] = g_sg[i].bda; n++; }
        if (r == nr) break;
        for (uint64_t p = rows[r][1], end = p + rows[r][2]; p < end;) {
            int k = sg_find(p);
            if (k < 0 || p >= g_sg[k].hi) { if (k + 1 >= g_nsg) break; p = g_sg[k + 1].lo; continue; }   // not placed yet: vka_mem_gen moves when it is
            uint64_t stop = g_sg[k].hi < end ? g_sg[k].hi : end;
            if (g_sg[k].bda) {
                if (!room) { over = 1; break; }
                lo[n] = at + (p - rows[r][1]); hi[n] = lo[n] + (stop - p); bda[n] = g_sg[k].bda + (p - g_sg[k].lo); n++; room--;
            }
            p = stop;
        }
    }
    pthread_rwlock_unlock(&g_rw);
    if (placed > max) VRED_ONCE("more than %d placed segments: raw global memory sees the first %d", max, max);
    if (over) VRED_ONCE("more virtual page runs than raw global memory's table holds (%d entries, %d placed segments): some pointers read 0", max, placed);
    return n;
}
pool_ent *g_pool;
int g_npool, g_poolcap;
#if defined(DM_VK_GEOM_TRIAL) && DM_VK_GEOM_TRIAL
// Pool bounds are immutable between registration and removal. These events
// can change ownership without inserting or detaching a Vulkan segment.
static _Atomic uint64_t g_pool_epoch = 1;
#endif
pthread_mutex_t g_pmu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_lzcv = PTHREAD_COND_INITIALIZER;   // g_lzcv: a placement by mtl_pool_need ended
static _Atomic int g_nlazy;
static uint64_t g_lazy_bytes, g_pool_id;   // pools not (wholly) placed yet and their bytes not placed (g_lazy_bytes, g_pool_id under g_pmu)
static _Atomic uint64_t g_lzgen = 1;   // bumped when a pool not placed yet comes (mtl_pool_add): mtl_pool_need's per-thread record of ranges with nothing left to place holds while it stands
static int lazy_on(void) { static int v = -1; if (v < 0) { v = VKA_ENV("DM_VK_PLACE_LAZY", 1) != 0; if (!v) VLOG("DM_VK_PLACE_LAZY=0: every memory pool is placed when it is made"); } return v; }
// The default is 1024, or the profile's low_ram_place_part_mb on a low-RAM device (vka_lowram.h)
static uint64_t part_min(void) {
    static int64_t v = -1;
    if (v < 0) {
        int lr = vka_low_ram_place_part_mb();
        v = (int64_t)VKA_ENV("DM_VK_PLACE_PART_MB", lr ? lr : 1024) << 20; if (v < 0) v = 0;
        if (!v) VLOG("DM_VK_PLACE_PART_MB=0: every memory pool is placed whole");
        else if (lr && v == (int64_t)lr << 20) VLOGQ(mem, "memory pools of %d MiB or more are placed by parts (the profile's low_ram_place_part_mb on a low-RAM device)", lr);
    }
    return (uint64_t)v;
}
// For a pool of this size now: part_min, or less while the device is short of memory (vklr_pool_part_mb), unless the player set DM_VK_PLACE_PART_MB
static uint64_t part_min_now(uint64_t size) {
    uint64_t def = part_min(); if (def != 1024ull << 20 || size >= def || size < VKLR_TIGHT_PLACE_PART_MB * VKTL_MIB || !isnan(VKA_ENVF("DM_VK_PLACE_PART_MB", NAN))) return def;
    uint64_t total, avail; vka_ram_now(&total, &avail);
    uint64_t v = (uint64_t)vklr_pool_part_mb(1024, size, total, avail) << 20;
    if (v != def) VLOGQ(mem, "memory pool of %.0f MiB placed by parts: %.0f of %.0f MiB free", size / 1048576.0, avail / 1048576.0, total / 1048576.0);
    return v;
}
uint64_t part_gran(void) {
    static int64_t v = -1;
    if (v < 0) { int64_t m = VKA_ENV("DM_VK_PLACE_GRANULE_MB", 16); if (m < 1) m = 1; v = m << 20; uintptr_t al = pg_align(); v = (v + (int64_t)al - 1) & ~(int64_t)(al - 1); }
    return (uint64_t)v;
}
static int can_place(uint64_t size) { return size && vka_ok() && placed_on() && (V.placed || V.fd_alias); }
// Place [mem, mem+size) (page aligned out): its segments into *l (which may list some already: they take no second reference). Caller holds g_pl. *lg: the placed total
// crossed a 256 MiB step since the last line (*tot). *mine: the bytes this call placed
static int place_pool(uintptr_t mem, uint64_t size, seglist *l, int *lg, uint64_t *tot, uint64_t *mine_out, uint32_t head, int stitched) {
    uintptr_t al = pg_align(), lo = mem & ~(al - 1), hi = (mem + size + al - 1) & ~(al - 1);
    if (lock_whole()) pthread_rwlock_wrlock(&g_rw);
    // The placement's own time and bytes: from here (not the wait for another placement), less the time cover waited for give-backs (pend_wait, which lets other
    // placements run: their bytes are theirs)
    uint64_t b0 = t_place_bytes, tw = mono_ns(); t_pend_ns = 0;
    int placed;
    if (head) { placed = place(lo, hi, NULL, head, stitched); if (placed) sl_add(l, lo); }
    else placed = cover(lo, hi, l, stitched);
    *tot = g_placed_bytes;
    uint64_t mine = t_place_bytes - b0, waitns = t_pend_ns;
    if (*tot >= g_placed_logged + (256ull << 20) || *tot + (256ull << 20) <= g_placed_logged) { g_placed_logged = *tot; *lg = 1; }
    if (lock_whole()) pthread_rwlock_unlock(&g_rw);
    if (mine) { atomic_fetch_add(&g_place_bytes, mine); atomic_fetch_add(&g_place_n, 1); }
    atomic_fetch_add(&g_place_ns, mono_ns() - tw - waitns);
    if (mine_out) *mine_out = mine;
    return placed;
}
static void placed_line(uint64_t tot) {
    pthread_mutex_lock(&g_pmu); int n = g_npool, nl = atomic_load(&g_nlazy), np = 0; uint64_t lb = g_lazy_bytes;
    for (int i = 0; i < g_npool; i++) if (g_pool[i].lazy && g_pool[i].pbytes) np++;
    pthread_mutex_unlock(&g_pmu);
    VLOGQ(mem, "%.2f GiB of memory pools is placed Vulkan memory (%d pools whole, %d by parts; %d pools, %.2f GiB not placed: no GPU address taken in them yet)", tot / 1073741824.0, n - nl, np, nl, lb / 1073741824.0);
}
void mtl_pool_add(const void *mem, uint64_t size) {
    vka_init(); swap_hooks(); maps_start(); rss_start();
    int placed = 0, lg = 0, lazy = 0, part = 0; uint64_t t0 = mono_ns(), tot = 0; seglist l = {0};
    sl_work work = {0};
    if (can_place(size) && lazy_on()) { lazy = 1; part = vkp_by_parts(size, part_min_now(size), part_gran()); }
    else if (can_place(size)) {
        pthread_mutex_lock(&g_pmu); sl_begin(&work, &l); pthread_mutex_unlock(&g_pmu);
        pthread_mutex_lock(&g_pl); placed = place_pool((uintptr_t)mem, size, &l, &lg, &tot, NULL, 0, 0); pthread_mutex_unlock(&g_pl);
    }
    else placed = vka_addr((uintptr_t)mem, size, NULL, NULL, NULL);   // the selftest's mapped allocation
    pthread_mutex_lock(&g_pmu);
    if (work.list) sl_end(&work);
    if (g_npool == g_poolcap) { g_poolcap = g_poolcap ? g_poolcap * 2 : 64; g_pool = realloc(g_pool, (size_t)g_poolcap * sizeof *g_pool); }
    g_pool[g_npool++] = (pool_ent){(uintptr_t)mem, size, l, lazy, part, ++g_pool_id, 0, 0, 0, part ? calloc((size_t)(size / part_gran() / 64 + 1), 8) : NULL};
#if defined(DM_VK_GEOM_TRIAL) && DM_VK_GEOM_TRIAL
    atomic_fetch_add_explicit(&g_pool_epoch, 1, memory_order_release);
#endif
    if (lazy) { atomic_fetch_add(&g_nlazy, 1); g_lazy_bytes += size; atomic_fetch_add(&g_lzgen, 1); }
    static int nlog; int first = nlog++ < 8;
    pthread_mutex_unlock(&g_pmu);
    if (lazy) {
        static _Atomic int once, oncep;
        if (!atomic_exchange(&once, 1)) VLOGQ(mem, "memory pool %p+%#llx: placed when the GPU is first given an address in it (DM_VK_PLACE_LAZY)", mem, (unsigned long long)size);
        if (part && !atomic_exchange(&oncep, 1)) VLOGQ(mem, "memory pool %p+%#llx: placed by parts of %llu MiB, those the GPU is given an address in (pools of %llu MiB and more; DM_VK_PLACE_PART_MB, DM_VK_PLACE_GRANULE_MB)",
                                                      mem, (unsigned long long)size, (unsigned long long)(part_gran() >> 20), (unsigned long long)(part_min() >> 20));
        return;
    }
    VkDeviceAddress bda = 0; vka_addr((uintptr_t)mem, 1, NULL, NULL, &bda);
    if (!placed) { static _Atomic int nred; if (size && atomic_fetch_add(&nred, 1) < 8) VRED("memory pool %p+%#llx is not in placed memory: the GPU does not see it", mem, (unsigned long long)size); }
    else if (first) VLOGQ(mem, "memory pool %p+%#llx placed at device address %#llx (%.1f ms)", mem, (unsigned long long)size, (unsigned long long)bda, (mono_ns() - t0) / 1e6);
    if (lg) placed_line(tot);
}
// The GPU is given [addr, addr+len) (why: by what): every pool not placed yet that overlaps it is placed now, whole (its other addresses follow from this one), or, for a
// pool placed by parts, the granules [addr, addr+len) touches. Returns once they are placed, also when another thread is placing one of them
// Ranges a thread asked for with nothing left to place (no pool not placed yet overlaps them, or the parts they touch are placed), while g_lzgen stands (direct-mapped by
// 64 KiB block): the asks that keep missing one placed segment (a buffer past its pool's end, one across two segments, a buffer of a sparse virtual pool) skip the scan of every pool
enum { NNEG = 64, NDONE = 8 };
// [a, e) of pool p (placed by parts) lies in granules all placed already: nothing to place, and no wait for a placement of another part (caller holds g_pmu)
int parts_placed(const pool_ent *p, uintptr_t a, uintptr_t e) {
    if (!p->gmap) return 0;
    uint64_t g = part_gran(), s = a > p->mem ? a - p->mem : 0, t = (e < p->mem + p->size ? e : p->mem + p->size) - p->mem;
    if (t <= s) return 1;
    for (uint64_t k = s / g; k <= (t - 1) / g; k++) if (!(p->gmap[k >> 6] >> (k & 63) & 1)) return 0;
    return 1;
}
static void parts_mark(pool_ent *p, uintptr_t lo, uintptr_t hi) {   // caller holds g_pmu
    if (!p->gmap || hi <= lo) return;
    uint64_t g = part_gran();
    for (uint64_t k = (lo - p->mem) / g; k <= (hi - 1 - p->mem) / g; k++) p->gmap[k >> 6] |= 1ull << (k & 63);
}
// Joining parts. A range the GPU is given across a part placed earlier and one placed now lies in two segments (two VkDeviceMemory, two VkBuffers, device addresses
// that do not follow on), and lookups that need it in one piece fail: an index buffer or indirect arguments skip the draw, a storage buffer is cut at the first
// segment's end. Pokemon Pokopia's 3.4 GiB pool met it about once a run, and four draws a frame skipped for an index buffer in it 168 s in were a Pokemon with missing
// textures (v0.2.6). So the ask that makes such a range (mtl_pool_need) queues its segments to be joined: one new allocation over all of them, mapped placed over their
// range with their bytes, and the old ones freed. The join cannot be made where the ask is: the GPU may still read or write the old memory (a write after the copy
// would be lost, a CPU write after the swap unseen by work recorded before it), and the replay thread may be recording commands that name the old buffers. So it is
// made on the replay thread at the start of a submission (vka_mem_join_due from vka_rp_sub_begin), where nothing recorded is held back (every part, submission and
// upload batch was handed to the queue: commits are synchronous, the upload batch is flushed first) and the queue is waited idle. The game reaches the new range
// only by the buffer it just made, and its commands that name it come in a later submission, which begins with the join. Every cache of segment handles or device
// addresses (the lookup caches, raw global memory's table, the descriptor memo) is keyed by the table's generation, which the join bumps.
// Not taken: VK_EXT_map_memory_placed maps one allocation at one address, so a segment cannot grow in place; a sparse buffer over the whole pool (one VkBuffer, its
// parts bound granule by granule) needs sparseResidencyBuffer and queue binds ordered with the replay, which the drivers in use do not all have; copying the range into
// scratch for each draw would need render passes broken for the copy and still leave storage buffers written across the parts.
// Cost: a wait for the queue once per submission that has joins to make (they are rare: the parts are 16 MiB granules and most buffers are small), and for a moment the
// joined bytes twice (the new allocation before the old ones are freed): at most DM_VK_PLACE_JOIN_MB (256) a join; a larger run stays in parts ([RED], as before;
// 0 = no joins). Only segments the pool alone holds are joined (a segment shared with another pool keeps its own memory). Pools placed whole after parts are not
// joined either (a whole-pool ask: every range across the parts' ends; their bytes would be the whole pool twice)
enum { NJOIN = 32 };
static struct { uint64_t id; uintptr_t a, e; const char *why; } g_join[NJOIN];   // the asks across parts, by pool (under g_pmu)
static int g_njoin;
static _Atomic int g_join_n;   // (g_join_n: the count, read without the lock by vka_mem_join_due)
static uint64_t join_cap(void) { static int64_t v = -1; if (v < 0) { v = (int64_t)VKA_ENV("DM_VK_PLACE_JOIN_MB", 256) << 20; if (v < 0) v = 0; if (!v) VLOG("DM_VK_PLACE_JOIN_MB=0: parts of a pool that a range given to the GPU lies across are not joined"); } return (uint64_t)v; }
static int join_queue(uint64_t id, uintptr_t a, uintptr_t e, const char *why) {   // caller holds g_pmu; 0 = not queued
    for (int j = 0; j < g_njoin; j++) if (g_join[j].id == id && g_join[j].a == a && g_join[j].e == e) return 1;   // (queued already)
    if (!join_cap() || g_njoin == NJOIN) return 0;
    g_join[g_njoin++] = (typeof(g_join[0])){id, a, e, why}; atomic_store(&g_join_n, g_njoin);
    return 1;
}
// A failed part leaves the pool lazy. Give the next matching request one more
// chance before suppressing it like a normal negative hit. Per thread and slot,
// valid only for the original range and lazy-pool generation.
typedef struct { uint64_t gen; uintptr_t a, e; unsigned retry; } negent;
static __thread negent t_neg[NNEG];
// [a, e) lies in parts of pool *p that were all placed by earlier asks (a buffer made over two parts that two other buffers placed): no placement, but it may lie across
// two of them as well. Called without the locks
static void join_placed(const pool_ent *p, uintptr_t a, uintptr_t e, const char *why) {
    uintptr_t sa = a > p->mem ? a : p->mem, se = e < p->mem + p->size ? e : p->mem + p->size;
    if (se <= sa || vka_addr(sa, se - sa, NULL, NULL, NULL)) return;
    pthread_mutex_lock(&g_pmu); int q = join_queue(p->id, sa, se, why); pthread_mutex_unlock(&g_pmu);
    static _Atomic int n; int k = atomic_fetch_add(&n, 1);
    if (q && (k < 4 || !(k & 63))) VLOGQ(mem, "memory pool %#lx+%#llx (placed by parts): the GPU is given %#lx+%#lx (%s) across parts placed earlier: they are joined into one at the replay's next submission",
                                        (unsigned long)p->mem, (unsigned long long)p->size, (unsigned long)a, (unsigned long)(e - a), why);
    else if (!q && k < 8) VRED("memory pool %#lx+%#llx (placed by parts): the GPU is given %#lx+%#lx (%s) across parts placed earlier, which are not joined (%s): lookups over the whole range fail (draws that need it in one piece are skipped)",
                               (unsigned long)p->mem, (unsigned long long)p->size, (unsigned long)a, (unsigned long)(e - a), why, join_cap() ? "more than 32 joins waiting" : "DM_VK_PLACE_JOIN_MB=0");
}
// A queued join already spans two private parts. A new buffer starts in the second and needs
// the untouched tail to the end of the pool. Place that tail in its final allocation now, without
// changing either live part until replay reaches queue idle. No speculative granules. Caller holds
// g_pl and owns the pool's placement (lazy 2), so the earlier request cannot be consumed here.
static uint32_t join_head(const pool_ent *p, const seglist *l, uintptr_t a, uintptr_t e, uintptr_t end) {
    // Reserve the prefix early only on Strong. If replay cancels the join, it stays reserved until release.
    if (!V.fd_alias || !vklr_strong(VKA_ENV("DM_VK_RAM_SAVER", 0)) || !p->part || l->n != 2 ||
        !p->pbytes || p->pbytes > UINT32_MAX ||
        end != p->mem + p->size || p->size <= 2 * p->pbytes || p->size > join_cap() ||
        (V.max_alloc && p->size > V.max_alloc) || ((p->mem | end) & (pg_align() - 1))) return 0;
    int k = sg_find(a);
    if (k < 1) return 0;
    const seg_t *x = &g_sg[k - 1], *y = &g_sg[k];
    if (x->lo != p->mem || x->hi != y->lo || y->hi != p->mem + p->pbytes || a >= y->hi || e <= y->hi ||
        !x->fd_alias || !y->fd_alias || x->head || y->head || x->refs != 1 || y->refs != 1 ||
        !sl_has(l, x->lo) || !sl_has(l, y->lo) || (k + 1 < g_nsg && g_sg[k + 1].lo < end)) return 0;
    pthread_mutex_lock(&g_pendmu); int busy = pend_overlaps(y->hi, end); pthread_mutex_unlock(&g_pendmu);
    if (busy) return 0;
    pthread_mutex_lock(&g_pmu);
    int queued = g_njoin == 1 && g_join[0].id == p->id && g_join[0].a >= x->lo &&
                 g_join[0].a < x->hi && g_join[0].e > y->lo && g_join[0].e <= y->hi;
    pthread_mutex_unlock(&g_pmu);
    return queued ? (uint32_t)p->pbytes : 0;
}
static void pool_need(const void *addr, uint64_t len, const char *why, int stitched) {
    if (!atomic_load_explicit(&g_nlazy, memory_order_relaxed)) return;
    uintptr_t a = (uintptr_t)addr, e = a + (len ? len : 1);
    if (e < a) e = UINTPTR_MAX;
    if (vka_addr(a, e - a, NULL, NULL, NULL)) return;   // placed already (the common case: one lookup, cached per thread)
    negent *ng = &t_neg[(a >> 16) & (NNEG - 1)];
    uint64_t gen = atomic_load_explicit(&g_lzgen, memory_order_acquire);
    int retrying = ng->gen == gen && a >= ng->a && e <= ng->e;
    if (retrying) {
        if (!ng->retry) return;
        ng->retry = 0;   // consume before work, even if this request is shorter or exits early
    }
    unsigned failed_part = 0;
    uint64_t done[NDONE]; int ndone = 0;   // pools placed by parts this call has placed its part of (each is still not wholly placed: the scan skips it)
    for (;;) {
        pthread_mutex_lock(&g_pmu);
        int k = -1, busy = 0; pool_ent cp = {0};   // cp: a pool whose parts [a, e) lies in are all placed (one segment, or a join to queue)
        for (int i = 0; i < g_npool; i++) if (g_pool[i].lazy && g_pool[i].mem < e && a < g_pool[i].mem + (g_pool[i].size ? g_pool[i].size : 1)) {
            int skip = 0; for (int j = 0; j < ndone; j++) if (done[j] == g_pool[i].id) skip = 1;
            if (skip) continue;
            if (parts_placed(&g_pool[i], a, e)) { if (!cp.id && g_pool[i].lazy == 1) cp = g_pool[i]; continue; }
            if (g_pool[i].lazy == 2) busy = 1; else { k = i; break; }
        }
        if (k < 0 && busy) {
            if (t_ps) vkps_stuck(&g_ps, 1);
            pthread_cond_wait(&g_lzcv, &g_pmu); pthread_mutex_unlock(&g_pmu);
            if (t_ps) vkps_stuck(&g_ps, 0);
            continue;
        }
        if (k < 0) {
            // Keep the original extent on retry so alternating shorter and longer
            // requests cannot keep rearming a failed placement. A pool added
            // during either scan has already advanced the generation.
            if (!retrying) *ng = (negent){gen, a, e, failed_part};
            pthread_mutex_unlock(&g_pmu);
            if (cp.id) join_placed(&cp, a, e, why);
            return;
        }
        if (ndone == NDONE) { pthread_mutex_unlock(&g_pmu); static _Atomic int nr; if (!atomic_fetch_add(&nr, 1)) VRED("the GPU is given %#lx+%#lx across more than %d memory pools placed by parts: the rest is not placed", (unsigned long)a, (unsigned long)(e - a), NDONE); return; }
        pool_ent pe = g_pool[k]; g_pool[k].lazy = 2;
        sl_work work;
        seglist l = pe.segs;
        g_pool[k].segs = (seglist){0};
        sl_begin(&work, &l);
        pthread_mutex_unlock(&g_pmu);
        uint64_t plo = pe.mem, phi = pe.mem + pe.size;
        int whole = !(pe.part && vkp_part(pe.mem, pe.size, a, e, part_gran(), &plo, &phi));
        int lg = 0, span = 0, joinq = 0; uint64_t tot = 0, t0 = mono_ns(), mine = 0;   // (l: the parts it holds already)
        uintptr_t sa = a > pe.mem ? a : pe.mem, se = e < pe.mem + pe.size ? e : pe.mem + pe.size;   // the ask in the pool
        if (whole && pe.part) VLOGQ(mem, "memory pool %#lx+%#llx (placed by parts): placing the rest of it whole (%.0f MiB) for %#lx+%#lx (%s)", (unsigned long)pe.mem, (unsigned long long)pe.size,
                                   (pe.size - pe.pbytes) / 1048576.0, (unsigned long)a, (unsigned long)(e - a), why);   // (before: it takes seconds for a pool of GiB)
        pthread_mutex_lock(&g_pl);
        uint32_t head = !whole && atomic_load(&g_join_n) ? join_head(&pe, &l, sa, se, phi) : 0;
        uintptr_t start = head ? pe.mem + head : plo;
        int placed = place_pool(start, phi - start, &l, &lg, &tot, &mine, head, stitched);
        if (placed && !whole) span = !vka_addr(sa, se - sa, NULL, NULL, NULL);
        pthread_mutex_unlock(&g_pl);
        pthread_mutex_lock(&g_pmu);   // (mtl_pool_del waits while the pool is being placed: it is still in the table)
        sl_end(&work);
        uint32_t nparts = 0, nspan = 0;
        for (int i = 0; i < g_npool; i++) if (g_pool[i].id == pe.id) {
            pool_ent *p = &g_pool[i]; p->segs = l;
            if (whole && (placed || !pe.part)) { g_lazy_bytes -= pe.size - (pe.pbytes < pe.size ? pe.pbytes : pe.size); p->lazy = 0; atomic_fetch_sub(&g_nlazy, 1); }
            else {   // a part, or a whole placement of a pool placed by parts that failed: it stays not wholly placed, what was placed counted
                uint64_t m = mine < pe.size - p->pbytes ? mine : pe.size - p->pbytes; p->pbytes += m; g_lazy_bytes -= m; p->lazy = 1;
                if (placed && !whole) parts_mark(p, plo, phi);
            }
            if (mine) p->nparts++;
            if (span) { p->nspan++; joinq = join_queue(pe.id, sa, se, why); }
            nparts = p->nparts; nspan = span ? p->nspan : 0;
            break;
        }
        if (!placed && !whole) failed_part = 1;
        if ((!whole || pe.part) && ndone < NDONE) done[ndone++] = pe.id;
        pthread_cond_broadcast(&g_lzcv);
        static int nlog; int first = nlog++ < 8 || (whole && (pe.pbytes || pe.part));   // (a pool placed by parts placed whole: always said, with the ask that did it)
        pthread_mutex_unlock(&g_pmu);
        if (!placed) { static _Atomic int nred; if (atomic_fetch_add(&nred, 1) < 8) VRED("memory pool %#lx+%#llx is not in placed memory: the GPU does not see it", (unsigned long)pe.mem, (unsigned long long)pe.size); }
        else if (whole && pe.pbytes) VLOGQ(mem, "memory pool %#lx+%#llx placed whole after %u parts (%.0f MiB) when the GPU was given %#lx+%#lx (%s; %.1f ms): ranges across the parts' ends lie in two segments",
                                         (unsigned long)pe.mem, (unsigned long long)pe.size, nparts, pe.pbytes / 1048576.0, (unsigned long)a, (unsigned long)(e - a), why, (mono_ns() - t0) / 1e6);
        else if (whole && first) VLOGQ(mem, "memory pool %#lx+%#llx placed when the GPU was given %#lx+%#lx (%s; %.1f ms)", (unsigned long)pe.mem, (unsigned long long)pe.size, (unsigned long)a, (unsigned long)(e - a), why, (mono_ns() - t0) / 1e6);
        else if (!whole && mine && (nparts <= 8 || !(nparts & 63)))
            VLOGQ(mem, "memory pool %#lx+%#llx: part %u, %#llx+%#llx (%.0f MiB), placed when the GPU was given %#lx+%#lx (%s; %.1f ms; %.0f MiB of the pool placed)", (unsigned long)pe.mem, (unsigned long long)pe.size, nparts,
                 (unsigned long long)plo, (unsigned long long)(phi - plo), mine / 1048576.0, (unsigned long)a, (unsigned long)(e - a), why, (mono_ns() - t0) / 1e6, (pe.pbytes + mine) / 1048576.0);
        if (span && joinq && (nspan <= 4 || !(nspan & 63))) VLOGQ(mem, "memory pool %#lx+%#llx (placed by parts): the GPU is given %#lx+%#lx (%s) across two of its parts: they are joined into one at the replay's next submission (%u so far)",
                                                               (unsigned long)pe.mem, (unsigned long long)pe.size, (unsigned long)a, (unsigned long)(e - a), why, nspan);
        else if (span && !joinq) { static _Atomic int nr; if (atomic_fetch_add(&nr, 1) < 8) VRED("memory pool %#lx+%#llx (placed by parts): the GPU is given %#lx+%#lx (%s) across two of its parts, which are not joined (%s): lookups over the whole range fail (draws that need it in one piece are skipped)",
                                     (unsigned long)pe.mem, (unsigned long long)pe.size, (unsigned long)a, (unsigned long)(e - a), why, join_cap() ? "more than 32 joins waiting" : "DM_VK_PLACE_JOIN_MB=0"); }
        if (lg) placed_line(tot);
    }
}
void mtl_pool_need(const void *addr, uint64_t len, const char *why) { pool_need(addr, len, why, 0); }
void vka_pool_need_virtual(const void *addr, uint64_t len, const char *why) { pool_need(addr, len, why, 1); }   // pages mapped into a virtual pool (hle_nvn.c)
// ---------- Pools placed beside the game (DM_VK_PLACE_SOON) ----------
// The address the game takes is the guest's own, known before the placement, so the thread that takes it need not wait for one: only who looks the memory up as Vulkan memory must.
// Sparking! Zero makes 15 pools at once (55 MiB, 16 to 22 ms on its thread, a stop at 60 fps), EVERSPACE pools of 100 MiB (50 ms each). vk-place makes the same mtl_pool_need call;
// a write of the game meanwhile waits in the swap's hooks, as one of any other thread always did. Who waits: the replay at the start of a submission, for the asks made before
// the submit (vka_place_seq in its job; never later than the game itself would have been there), and the game side's own lookups (mtl_addr). An ask made twice, a pool gone
// again and one another ask placed meanwhile all find nothing left to do in pool_need
static _Atomic uint64_t g_ps_wait_ns, g_ps_wait_max, g_ps_waits;
static int g_ps_up;
static void *ps_main(void *unused) {
    (void)unused; t_ps = 1; pthread_setname_np(pthread_self(), "vk-place"); setpriority(PRIO_PROCESS, 0, -8);   // (the replay's priority: it or a writing game thread may be waiting)
    for (;;) {
        vkps_ask k = vkps_next(&g_ps); if (k.e) pool_need((const void *)k.a, k.e - k.a, k.why, 0); vkps_done(&g_ps);
        uint64_t n = atomic_load(&g_ps.out);
        if (!(n & 255) || n == 1 || n == 16) VLOGQ(mem, "pools placed beside the game: %llu asks; waits for them %llu, %.1f ms in all, longest %.1f ms (DM_VK_PLACE_SOON)",
                              (unsigned long long)n, (unsigned long long)atomic_load(&g_ps_waits), atomic_load(&g_ps_wait_ns) / 1e6, atomic_load(&g_ps_wait_max) / 1e6);
    }
    return NULL;
}
static void ps_start(void) { pthread_t th; if (!pthread_create(&th, NULL, ps_main, NULL)) { pthread_detach(th); g_ps_up = 1; } }
void vka_pool_need_soon(const void *addr, uint64_t len, const char *why) {
    uintptr_t a = (uintptr_t)addr, e = a + (len ? len : 1), p0 = 0, p1 = 0; int one = 0;
    if (!atomic_load_explicit(&g_nlazy, memory_order_relaxed)) return;
    if (e > a && VKA_ENV("DM_VK_PLACE_SOON", 0)) {
        if (vka_addr(a, e - a, NULL, NULL, NULL)) return;
        pthread_mutex_lock(&g_pmu);   // one pool placed whole, and nothing else: parts, joins and ranges over several pools stay with the asking thread
        for (int i = 0; i < g_npool; i++) if (g_pool[i].mem < e && a < g_pool[i].mem + g_pool[i].size) { one = one || g_pool[i].lazy != 1 || g_pool[i].part ? 2 : 1; p0 = g_pool[i].mem; p1 = p0 + g_pool[i].size; }
        pthread_mutex_unlock(&g_pmu);
        // A range still being given back waits for the GPU to finish submissions the replay may have parked: the replay must not wait for the helper there
        uintptr_t al = pg_align(); static pthread_once_t once = PTHREAD_ONCE_INIT;
        if (one == 1) pthread_once(&once, ps_start);
        pthread_mutex_lock(&g_pendmu);   // (the ask is the whole pool's, which is what is placed: a lookup anywhere in it waits)
        int soon = one == 1 && g_ps_up && !pend_overlaps(p0 & ~(al - 1), (p1 + al - 1) & ~(al - 1)) && vkps_push(&g_ps, p0, p1, why);
        pthread_mutex_unlock(&g_pendmu);
        if (soon) return;
    }
    pool_need(addr, len, why, 0);
}
uint64_t vka_place_seq(void) { return vkps_seq(&g_ps); }
static void ps_gone(uintptr_t lo, uintptr_t hi) {   // a pool goes: its asks too, and those of pools beside it that share its granule are placed before its give-back begins (they would wait for it)
    if (vkps_idle(&g_ps)) return;
    uintptr_t al = pg_align(); vkps_cancel(&g_ps, lo, hi); vkps_wait(&g_ps, vkps_seq(&g_ps), lo & ~(al - 1), (hi + al - 1) & ~(al - 1), 5);
}
static void ps_wait(uint64_t seq, uintptr_t a, uintptr_t e) {
    enum { SECS = 5 };
    uint64_t t0 = mono_ns(); int ok = vkps_wait(&g_ps, seq, a, e, SECS); uint64_t t = mono_ns() - t0;
    if (!ok) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 8) VRED("a memory pool is not placed after %.0f ms: going on without it (DM_VK_PLACE_SOON=0 places on the game's thread)", t / 1e6); }
    if (t < 20000) return;
    atomic_fetch_add(&g_ps_waits, 1); atomic_fetch_add(&g_ps_wait_ns, t);
    uint64_t m = atomic_load(&g_ps_wait_max); while (t > m && !atomic_compare_exchange_weak(&g_ps_wait_max, &m, t)) ;
}
void vka_place_wait(uint64_t seq) { if (atomic_load_explicit(&g_ps.out, memory_order_acquire) < seq) ps_wait(seq, 0, 0); }
static void lazy_release_note(uintptr_t lo, uintptr_t hi) {
    pthread_mutex_lock(&g_pmu);   // pools not placed yet (DM_VK_PLACE_LAZY) over the range: their storage leaves the guest too
    for (int i = 0; i < g_npool; i++) if (g_pool[i].lazy && g_pool[i].mem < hi && lo < g_pool[i].mem + g_pool[i].size) {
        static _Atomic int nred; if (atomic_fetch_add(&nred, 1) < 8) VRED("guest memory %#lx+%#lx is given back under live pool memory %#lx+%#llx (not placed): its textures read zeros there", (unsigned long)lo, (unsigned long)(hi - lo), (unsigned long)g_pool[i].mem, (unsigned long long)g_pool[i].size);
    }
    pthread_mutex_unlock(&g_pmu);
}
void mtl_pool_del(const void *mem) {
    pool_ent e = {0}; sl_work work = {0}; uintptr_t end = 0;
    if (!vkps_idle(&g_ps)) {
        pthread_mutex_lock(&g_pmu); for (int i = 0; i < g_npool; i++) if (g_pool[i].mem == (uintptr_t)mem) end = g_pool[i].mem + g_pool[i].size; pthread_mutex_unlock(&g_pmu);
        if (end) ps_gone((uintptr_t)mem, end);
    }
    pthread_mutex_lock(&g_pmu);
    for (int i = 0; i < g_npool; i++) if (g_pool[i].mem == (uintptr_t)mem) {
        if (g_pool[i].lazy == 2) { pthread_cond_wait(&g_lzcv, &g_pmu); i = -1; continue; }   // being placed (mtl_pool_need): its segments are given back below once it is
        e = g_pool[i]; g_pool[i] = g_pool[--g_npool];
#if defined(DM_VK_GEOM_TRIAL) && DM_VK_GEOM_TRIAL
        atomic_fetch_add_explicit(&g_pool_epoch, 1, memory_order_release);
#endif
        if (e.segs.n) sl_begin(&work, &e.segs);
        if (e.lazy == 1) { atomic_fetch_sub(&g_nlazy, 1); g_lazy_bytes -= e.size - (e.pbytes < e.size ? e.pbytes : e.size); }   // (a pool placed by parts: its parts are in segs)
        break;
    }
    pthread_mutex_unlock(&g_pmu);
    // An anonymous reuse leaves no file pieces for fb_gone to inspect.
    // A whole placement clears lazy. For parts, pbytes counts new allocations
    // while the bitmap also includes granules shared with another pool.
    int full = work.list && (!e.lazy || e.pbytes >= e.size || parts_placed(&e, e.mem, e.mem + e.size));
    if (e.size && !full) fb_forget(e.mem, e.mem + e.size);
    free(e.gmap);
    if (!work.list) { free(e.segs.lo); fb_gone((uintptr_t)mem, (uintptr_t)mem + e.size, 1); return; }
    segvec v = {0}; uint64_t t0 = mono_ns();
    pthread_mutex_lock(&g_pl);
    pthread_mutex_lock(&g_pmu); sl_end(&work); pthread_mutex_unlock(&g_pmu);
    pthread_rwlock_wrlock(&g_rw); uncover(&e.segs, &v); pthread_rwlock_unlock(&g_rw); pthread_mutex_unlock(&g_pl);
    if (v.n && give_async()) give_all(&v, t0); else unplace_all(&v);
    atomic_fetch_add(&g_give_ns, mono_ns() - t0);
    fb_gone((uintptr_t)mem, (uintptr_t)mem + e.size, 1);
}
// Joining parts (see above). Segments k0..k1 (end to end) into one: a new allocation of the guest type mapped placed over their range with
// their bytes. Caller holds g_pl, on the replay thread at a submission's start with the queue idle (vka_mem_join_due). 1 = joined, 0 = not (the parts as they were)
static void join_finish(seg_t *sp, seg_t *old, int cnt);
static int join(int k0, int k1) {
    uintptr_t lo = g_sg[k0].lo, hi = g_sg[k1].hi; size_t n = hi - lo; int cnt = k1 - k0 + 1;
    seg_t s = {lo, hi, .refs = 1}; VkMemoryRequirements mr; VkResult r; void *p = NULL;
    if (!(s.buf = seg_buffer(n))) return 0;
    vk.vkGetBufferMemoryRequirements(V.dev, s.buf, &mr);
    VkMemoryAllocateFlagsInfo af = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO, .flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT};
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .pNext = V.bda ? &af : NULL, .allocationSize = mr.size, .memoryTypeIndex = V.guest_type};
    if (V.guest_type == UINT32_MAX || !(mr.memoryTypeBits >> V.guest_type & 1) || (mr.size > n && !V.placed_range) || (r = vk.vkAllocateMemory(V.dev, &ai, NULL, &s.mem))) {
        VRED("joining pool memory %#lx+%#zx: no allocation for it (%.2f GiB placed): its %d parts stay apart", (unsigned long)lo, n, g_placed_bytes / 1073741824.0, cnt);
        vk.vkDestroyBuffer(V.dev, s.buf, NULL); return 0;
    }
#if defined(DM_VK_SPARSE_GEOMETRY) && DM_VK_SPARSE_GEOMETRY
    if (vk.vkBindBufferMemory(V.dev, s.buf, s.mem, 0)) {
        VRED_ONCE("guest buffer memory bind failed");
        vk.vkDestroyBuffer(V.dev, s.buf, NULL); vk.vkFreeMemory(V.dev, s.mem, NULL); return 0;
    }
    s.allocation = mr.size;
#else
    vk.vkBindBufferMemory(V.dev, s.buf, s.mem, 0);
#endif
    if (vk.vkMapMemory(V.dev, s.mem, 0, VK_WHOLE_SIZE, 0, &p) || !p) { VRED("joining pool memory %#lx+%#zx: vkMapMemory failed", (unsigned long)lo, n); vk.vkDestroyBuffer(V.dev, s.buf, NULL); vk.vkFreeMemory(V.dev, s.mem, NULL); return 0; }
    seg_t *old = malloc((size_t)cnt * sizeof *old); if (!old) { vk.vkUnmapMemory(V.dev, s.mem); vk.vkDestroyBuffer(V.dev, s.buf, NULL); vk.vkFreeMemory(V.dev, s.mem, NULL); return 0; }
    memcpy(old, &g_sg[k0], (size_t)cnt * sizeof *old);
    prot_warm(lo, hi);
    nvn_dirty_hold((const void *)lo, n);   // (as place: no protection of the tracker's in the range until the swap ends)
    prun pr[MAXRUN]; int npr = prot_runs(lo, hi, pr, MAXRUN);
    if (!prot_known(pr, &npr, lo, hi)) {   // every page is placed memory, so every run is mapped: runs not known are not copied blind (a page with no access would fault here)
        nvn_dirty_unhold(); free(old); vk.vkUnmapMemory(V.dev, s.mem); vk.vkDestroyBuffer(V.dev, s.buf, NULL); vk.vkFreeMemory(V.dev, s.mem, NULL);
        VRED("joining pool memory %#lx+%#zx: its protections could not be read: its %d parts stay apart", (unsigned long)lo, n, cnt); return 0;
    }
    // Out of the table first: a lookup meanwhile misses (and a CPU access waits in the swap's fault hook) rather than taking a buffer about to be freed
    pthread_rwlock_wrlock(&g_rw);
    atomic_fetch_add(&g_sg_gen, 1);
    memmove(&g_sg[k0], &g_sg[k1 + 1], (size_t)(g_nsg - k1 - 1) * sizeof *g_sg); g_nsg -= cnt;
    pthread_rwlock_unlock(&g_rw);
    swap_begin(lo, hi);
    prot_readonly(pr, npr);   // writers wait in the fault hook from here
    for (int i = 0; i < npr; i++) if (!(pr[i].prot & PROT_READ)) sw_mprotect(pr[i].lo, pr[i].hi - pr[i].lo, PROT_READ);   // (a page with no access: its bytes are the GPU's too)
    memcpy(p, (const void *)lo, n);
    vk.vkUnmapMemory(V.dev, s.mem); unmap_note(p);
    // The old memory freed before the new is mapped over its range: the Adreno driver's vkFreeMemory takes the placed range down even after an unmap with
    // VK_MEMORY_UNMAP_RESERVE_BIT_EXT (unplace), so freed later it would take the new map down. The queue is idle: nothing on the GPU uses it
    atomic_fetch_add(&vka_seg_gen, 1);   // (views over the old buffers are made again, vka_tbuf.c)
    for (int i = 0; i < cnt; i++) { unmap_placed(old[i].mem); vk.vkDestroyBuffer(V.dev, old[i].buf, NULL); vk.vkFreeMemory(V.dev, old[i].mem, NULL); }
    sw_hole_check(lo, n, 1, "joining pool memory");
    int ok = 0;
    for (int t = 0; t < 2 && !ok; t++) {
        VkMemoryMapPlacedInfoEXT pi = {VK_STRUCTURE_TYPE_MEMORY_MAP_PLACED_INFO_EXT, .pPlacedAddress = (void *)lo};
        VkMemoryMapInfoKHR mi = {VK_STRUCTURE_TYPE_MEMORY_MAP_INFO_KHR, .pNext = &pi, .flags = VK_MEMORY_MAP_PLACED_BIT_EXT, .memory = s.mem, .offset = 0, .size = V.placed_range ? n : VK_WHOLE_SIZE};
        void *q = NULL;
        if (!(r = vk.vkMapMemory2KHR(V.dev, &mi, &q)) && q == (void *)lo) ok = 1;
        else if (!r) unmap_placed(s.mem);
    }
    // The parts are freed and the bytes are only in the new memory: without its map the CPU would lose them (as compact)
    if (!ok) die("joining pool memory %#lx+%#zx: the placed map failed (%d) after its parts were freed", (unsigned long)lo, n, r);
    prefault(lo, hi);   // before any protection splits it (see prefault)
    prot_apply(pr, npr);
    swap_end_ok(0);   // (the read-only pass over pages with no access is not in a snapshot: marked)
    swap_end();
    nvn_dirty_unhold();
    prefault_line();
    join_finish(&s, old, cnt);
    return 1;
}
// The table and the pools' lists after a join: the new segment in, every pool that referenced a part referencing it instead (caller holds g_pl; frees old)
static void join_finish(seg_t *sp, seg_t *old, int cnt) {
    seg_t s = *sp; uintptr_t lo = s.lo;
    if (V.bda) { VkBufferDeviceAddressInfo bai = {VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO, .buffer = s.buf}; s.bda = vk.vkGetBufferDeviceAddress(V.dev, &bai); }
    pthread_mutex_lock(&g_pmu);
    int nrefs = 0;
    sl_work *wip = g_sl_work;
    for (int p = 0; p < g_npool || wip; p++) {
        seglist *sl;
        if (p < g_npool) sl = &g_pool[p].segs;
        else { sl = wip->list; wip = wip->next; }
        int hit = 0, w = 0;
        for (int j = 0; j < sl->n; j++) {
            int gone = 0;
            for (int i = 0; i < cnt; i++) if (sl->lo[j] == old[i].lo) { gone = 1; hit = 1; break; }
            if (!gone) sl->lo[w++] = sl->lo[j];
        }
        sl->n = w;
        if (hit) { sl_add(sl, lo); nrefs++; }
    }
    pthread_mutex_unlock(&g_pmu);
    s.refs = nrefs > 0 ? nrefs : 1;
    pthread_rwlock_wrlock(&g_rw);
    for (int i = 0; i < cnt; i++) g_placed_bytes -= old[i].head;   // prefix no longer allocated twice
    sg_insert(&s);
    pthread_rwlock_unlock(&g_rw);
    free(old);
}
// Joining parts on a driver without placed maps (the exported alias, vka_fd_alias.h: the host maps the memory's fd at the guest address itself): one new exported
// allocation over the range, the bytes copied into its driver map, its fd mapped over the range (MAP_FIXED replaces the parts' own maps), then the parts freed (their
// driver maps live elsewhere, so freeing them takes nothing in the guest range down). The swap as in join. Before this, a range the GPU is given across two parts of a
// pool placed by parts stayed apart on such a driver: Kirby and the Forgotten Land on the Adreno 740's system driver skipped the draws of textures in its 1.4 GiB pool
// that lie across a 16 MiB part's end (missing background textures; `which are not joined (a part is an exported alias)`, 2026-11-13)
static int join_alias(int k0, int k1) {
    uintptr_t lo = g_sg[k0].lo, hi = g_sg[k1].hi; size_t n = hi - lo; int cnt = k1 - k0 + 1;
    const seg_t *tail = &g_sg[k1];
    int reuse = tail->head && tail->lo - lo == tail->head;
    size_t copy = reuse ? tail->head : n;
    vka_fd_memory ex; VkResult r = VK_SUCCESS;
    if (reuse) ex = (vka_fd_memory){.mem = tail->mem, .buf = tail->buf, .mapped = tail->join_map, .fd = tail->join_fd};
    else r = vka_fd_create(&vk, V.pd, V.dev, &V.memp, n, V.bda | V.ray << 1, V.fd_alias, &ex);
    if (r) { VRED("joining pool memory %#lx+%#zx (exported alias): no allocation for it (%d; %.2f GiB placed): its %d parts stay apart", (unsigned long)lo, n, r, g_placed_bytes / 1073741824.0, cnt); return 0; }
    seg_t s = {lo, hi, .mem = ex.mem, .buf = ex.buf, .refs = 1, .fd_alias = 1};
    seg_t *old = malloc((size_t)cnt * sizeof *old); if (!old) { if (!reuse) vka_fd_destroy(&vk, V.dev, &ex); return 0; }
    memcpy(old, &g_sg[k0], (size_t)cnt * sizeof *old);
    prot_warm(lo, hi);
    nvn_dirty_hold((const void *)lo, n);
    prun pr[MAXRUN]; int npr = prot_runs(lo, hi, pr, MAXRUN);
    if (!prot_known(pr, &npr, lo, hi)) {
        nvn_dirty_unhold(); free(old); if (!reuse) vka_fd_destroy(&vk, V.dev, &ex);
        VRED("joining pool memory %#lx+%#zx (exported alias): its protections could not be read: its %d parts stay apart", (unsigned long)lo, n, cnt); return 0;
    }
    pthread_rwlock_wrlock(&g_rw);
    atomic_fetch_add(&g_sg_gen, 1);
    memmove(&g_sg[k0], &g_sg[k1 + 1], (size_t)(g_nsg - k1 - 1) * sizeof *g_sg); g_nsg -= cnt;
    pthread_rwlock_unlock(&g_rw);
    swap_begin(lo, hi);
    prot_readonly(pr, npr);   // writers wait in the fault hook from here
    for (int i = 0; i < npr; i++) if (!(pr[i].prot & PROT_READ)) sw_mprotect(pr[i].lo, pr[i].hi - pr[i].lo, PROT_READ);
    // The live tail already aliases ex at its final offset, including writes since placement.
    memcpy(ex.mapped, (const void *)lo, copy);
    void *q = (void *)syscall(__NR_mmap, lo, n, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED, ex.fd, 0);
    // A failed MAP_FIXED may have taken the parts' maps down already, and the bytes are in the new memory only: as join, the host stops rather than lose them
    if (q != (void *)lo) die("joining pool memory %#lx+%#zx (exported alias): the map of the new memory over the range failed (errno %d)", (unsigned long)lo, n, errno);
    close(ex.fd);
    for (int i = 0; i < cnt - reuse; i++) seg_free(&old[i], 1, 0);   // (the queue is idle: vka_mem_join_due)
    prefault(lo, hi);
    prot_apply(pr, npr);
    swap_end_ok(0);
    swap_end();
    nvn_dirty_unhold();
    prefault_line();
    join_finish(&s, old, cnt);
    if (reuse) VLOGQ(mem, "pool join: reused %.1f MiB tail, copied %.1f MiB prefix", (n - copy) / 1048576.0, copy / 1048576.0);
    return 1;
}
// Contiguous segments are joined only under memory-map pressure: the process's maps at the last count (maps_tick) at DM_VK_COALESCE_PCT (default 40, the share where
// the dirty tracker starts coarsening) of vm.max_map_count or more; 0 = always, as before. A join saves one map a segment and costs a copy of all its bytes on the
// replay thread with the queue idle: Kirby and the Forgotten Land places its 1.4 GiB pool in 16 MiB parts as the player walks, and joining them (up to 256 MiB, 32 a
// submission) held the frame 100-700 ms at the same two spots of the first path at 7 % of the limit (130,000-770,000 page faults on the replay thread, 2026-11-13).
// Ocarina of Time's thousands of small pools, which the joins are for, pass the share long before the 75 % budget. Not counted yet (the first count, DM_VK_MAPS=0): no joins
static int coalesce_pressure(void) {
    int pct = VKA_ENV("DM_VK_COALESCE_PCT", 40); if (pct <= 0) return 1;
    int n = atomic_load(&g_maps_n), mx = atomic_load(&g_maps_max);
    return n > 0 && mx > 0 && (int64_t)n * 100 >= (int64_t)mx * pct;
}
static int contig(int k0, int k1) {   // segment k1 follows k1 - 1 without a gap, and k0..k1 may be one allocation
    uintptr_t n = g_sg[k1].hi - g_sg[k0].lo;
    if (g_sg[k0].refs >= 1 << 30 || g_sg[k1].refs >= 1 << 30) return 0;   // (vka_mem_mapped's stay where the driver put them: outside the game's range, and perhaps on a driver without placed maps)
    return g_sg[k1 - 1].hi == g_sg[k1].lo && !g_sg[k1 - 1].fd_alias && !g_sg[k1].fd_alias && n <= join_cap() && (!V.max_alloc || n <= V.max_alloc);
}
static uint64_t g_contig_failed;   // the table's generation at which such a join failed: not tried again (the queue idle each time) before the table changes
static int contiguous_segs_due(void) {
    if (!coalesce_pressure() || g_contig_failed == atomic_load(&g_sg_gen)) return 0;
    pthread_rwlock_rdlock(&g_rw);
    int due = 0;
    for (int i = 0; i < g_nsg - 1 && !due; i++) due = contig(i, i + 1);
    pthread_rwlock_unlock(&g_rw);
    return due;
}
// The time vka_mem_join_due waited for the queue (the upload batch's flush and vka_queue_idle; cumulative ns, the replay thread's): the pace cost line puts it apart
// from the joins' scan and work (vka_exec_begin_parts times the whole call)
static uint64_t g_join_idle_ns;
void vka_mem_join_stats(uint64_t *idle_ns) { *idle_ns = g_join_idle_ns; }
// At the start of a submission (vka_rp_sub_begin, the replay thread; nothing recorded is held back there): the joins the asks queued (Joining parts). The queue is
// waited idle once for all of them. A pool being placed (lazy 2) keeps its joins for the next submission; one finalized or placed whole since drops them
void vka_mem_join_due(void) {
    int has_join = atomic_load_explicit(&g_join_n, memory_order_relaxed);
    int has_contig = contiguous_segs_due();
    if (!has_join && !has_contig) return;
    if (has_join) {
        pthread_mutex_lock(&g_pmu);
        int any = 0;
        for (int j = 0; j < g_njoin && !any; j++) for (int i = 0; i < g_npool; i++) if (g_pool[i].id == g_join[j].id && g_pool[i].lazy == 1) { any = 1; break; }
        if (!any) {   // all for pools gone, placed whole, or being placed: drop the first two kinds
            int w = 0; for (int j = 0; j < g_njoin; j++) { int keep = 0; for (int i = 0; i < g_npool; i++) if (g_pool[i].id == g_join[j].id && g_pool[i].lazy == 2) keep = 1; if (keep) g_join[w++] = g_join[j]; }
            g_njoin = w; atomic_store(&g_join_n, w);
            pthread_mutex_unlock(&g_pmu);
            if (!has_contig) return;
        } else {
            pthread_mutex_unlock(&g_pmu);
        }
    }
    uint64_t t0 = mono_ns();
    vka_up_flush();   // an open upload batch to the queue: it may name a part's buffer
    int idle = vka_queue_idle(); g_join_idle_ns += mono_ns() - t0;
    if (!idle) return;   // (a GPU hang, or not idle in the hang time: tried again at the next submission)
    uint64_t t1 = mono_ns();
    for (;;) {
        pthread_mutex_lock(&g_pmu);
        int r = -1, pi = -1;
        for (int j = 0; j < g_njoin && r < 0;) {
            int k = -1; for (int i = 0; i < g_npool; i++) if (g_pool[i].id == g_join[j].id) { k = i; break; }
            if (k < 0 || !g_pool[k].lazy) { g_join[j] = g_join[--g_njoin]; continue; }   // finalized, or placed whole since
            if (g_pool[k].lazy == 1) { r = j; pi = k; } else j++;
        }
        if (r < 0) { atomic_store(&g_join_n, g_njoin); pthread_mutex_unlock(&g_pmu); break; }
        typeof(g_join[0]) q = g_join[r]; g_join[r] = g_join[--g_njoin]; atomic_store(&g_join_n, g_njoin);
        // Peek without consuming the next request. A failed combined allocation still leaves both original joins possible.
        typeof(q) next = r < g_njoin ? g_join[r] : q;
        pool_ent pe = g_pool[pi]; g_pool[pi].lazy = 2;   // (as a placement: mtl_pool_need and mtl_pool_del wait for it)
        pthread_mutex_unlock(&g_pmu);
        uintptr_t jlo = 0, jhi = 0; int k0 = 0, k1 = 0, c, done = 0, shared = 0, across = 0, alias = 0; uint64_t tj = mono_ns();
        pthread_mutex_lock(&g_pl);
        _Static_assert(sizeof(uintptr_t) == 8 && offsetof(seg_t, lo) == 0 && offsetof(seg_t, hi) == 8, "vkp_join reads a segment's bounds as two uint64_t");
        c = vkp_join(g_sg, sizeof *g_sg, g_nsg, q.a, q.e, &k0, &k1);
        // Two buffers can straddle opposite ends of the same part. Joining them separately would allocate and copy the
        // first run twice. Only combine private placed parts when the second request needs that same segment too.
        if (c > 1 && next.id == q.id && next.e > g_sg[k1].hi && next.a >= g_sg[k1].lo && next.a < g_sg[k1].hi) {
            int a, b;
            if (vkp_join(g_sg, sizeof *g_sg, g_nsg, next.a, next.e, &a, &b) > 1 && a == k1) {
                uintptr_t lo = g_sg[k0].lo, hi = g_sg[b].hi;
                int own = hi - lo <= join_cap() && (!V.max_alloc || hi - lo <= V.max_alloc);
                for (int k = k0; own && k <= b; k++)
                    own = g_sg[k].fd_alias == g_sg[k0].fd_alias && g_sg[k].refs == 1 && sl_has(&pe.segs, g_sg[k].lo);
                if (own && (g_sg[k0].fd_alias ? join_alias(k0, b) : join(k0, b))) {
                    done = 1; c = b - k0 + 1; jlo = lo; jhi = hi;
                }
            }
        }
        if (c > 1 && !done) {
            jlo = g_sg[k0].lo; jhi = g_sg[k1].hi;
            int nalias = 0; for (int k = k0; k <= k1; k++) { nalias += g_sg[k].fd_alias; if (g_sg[k].refs != 1 || !sl_has(&pe.segs, g_sg[k].lo)) shared = 1; }
            alias = nalias && nalias != c;   // (placed and exported-alias parts mixed: not joined)
            int fits = jhi - jlo <= join_cap() && (!V.max_alloc || jhi - jlo <= V.max_alloc);
            // A part shared with another pool is joined as the contiguous joins do (every pool that references the parts takes the new segment),
            // since the range is one the GPU is given now. These were left to the contiguous joins at each submission's start, which ran whatever the memory-map count
            // and are now kept for map pressure (DM_VK_COALESCE_PCT): without this, Kirby and the Forgotten Land's textures in a shader-code pool that lie across a
            // part shared with another pool were skipped (missing textures, `which are not joined (a part is shared with another pool)`, 2026-11-13)
            if (!alias && fits) { done = nalias ? join_alias(k0, k1) : join(k0, k1); across = done && shared; }
        }
        pthread_mutex_unlock(&g_pl);
        pthread_mutex_lock(&g_pmu);
        // join_finish updated this pool too. The snapshot shares its storage and still has the old length.
        for (int i = 0; i < g_npool; i++) if (g_pool[i].id == pe.id) { g_pool[i].lazy = 1; break; }
        pthread_cond_broadcast(&g_lzcv);
        pthread_mutex_unlock(&g_pmu);
        static uint64_t nj; static _Atomic int nred;
        if (done) { if (++nj <= 16 || !(nj & 63)) VLOGQ(mem, "memory pool %#lx+%#llx: %d parts joined into one%s, %#lx+%#lx, for %#lx+%#lx (%s; queue idle %.1f ms, join %.1f ms; %llu joins)", (unsigned long)pe.mem, (unsigned long long)pe.size, c,
                                                      across ? " with the other pools that share them" : "", (unsigned long)jlo, (unsigned long)(jhi - jlo), (unsigned long)q.a, (unsigned long)(q.e - q.a), q.why, (t1 - t0) / 1e6, (mono_ns() - tj) / 1e6, (unsigned long long)nj); }
        else if (c > 1 && atomic_fetch_add(&nred, 1) < 8)
            VRED("memory pool %#lx+%#llx: %#lx+%#lx (%s) lies across %d of its parts, %#lx+%#lx, which are not joined (%s): lookups over the whole range fail (draws that need it in one piece are skipped)",
                 (unsigned long)pe.mem, (unsigned long long)pe.size, (unsigned long)q.a, (unsigned long)(q.e - q.a), q.why, c, (unsigned long)jlo, (unsigned long)(jhi - jlo),
                 alias ? "placed and exported-alias parts mixed" : jhi - jlo > join_cap() ? "more than DM_VK_PLACE_JOIN_MB" : (V.max_alloc && jhi - jlo > V.max_alloc) ? "more than one allocation can be" : "the join failed");
    }
    if (contiguous_segs_due()) {
        pthread_mutex_lock(&g_pl);
        for (int it = 0; it < 32 && g_nsg > 1; it++) {
            int k0 = -1, k1 = -1;
            for (int i = 0; i < g_nsg - 1; i++) {
                if (contig(i, i + 1)) {
                    k0 = i; k1 = i + 1;
                    while (k1 + 1 < g_nsg && contig(k0, k1 + 1) && k1 + 1 - k0 < 32) k1++;
                    break;
                }
            }
            if (k0 < 0) break;
            uintptr_t clo = g_sg[k0].lo, chi = g_sg[k1].hi; int ccnt = k1 - k0 + 1;
            if (!join(k0, k1)) { g_contig_failed = atomic_load(&g_sg_gen); break; }
            static uint64_t n_cjoin;
            if (++n_cjoin <= 16 || !(n_cjoin & 63))
                VLOGQ(mem, "placed memory coalesced: %d contiguous segments joined into one %#lx+%#lx (total: %llu)", ccnt, (unsigned long)clo, (unsigned long)(chi - clo), (unsigned long long)n_cjoin);
        }
        pthread_mutex_unlock(&g_pl);
    }
}
// First placed run intersecting [*start, end). Skip holes without reading
// guest bytes or causing a lazy pool to be placed for the capture.
uint64_t vka_capture_run(uint64_t *start, uint64_t end) {
    uint64_t n = 0;
    pthread_rwlock_rdlock(&g_rw);
    int i = sg_find(*start);
    if (i < 0 || g_sg[i].hi <= *start) i++;
    if (i < g_nsg && g_sg[i].lo < end && *start < end) {
        if (*start < g_sg[i].lo) *start = g_sg[i].lo;
        n = (end < g_sg[i].hi ? end : g_sg[i].hi) - *start;
    }
    pthread_rwlock_unlock(&g_rw);
    return n;
}
#if defined(DM_VK_GEOM_TRIAL) && DM_VK_GEOM_TRIAL
// For GPU-written indirect arguments the base alone must identify one live
// pool. Two owners can imply different bounds, even with the same placement.
uint64_t vka_pool_remaining(uint64_t a) {
    // Cache only a bound for this exact base. Resolve placements and copy
    // current bytes at every use, including after deferred GPU writes.
    static __thread uint64_t last_epoch, last_addr, last_size;
    uint64_t epoch = atomic_load_explicit(&g_pool_epoch, memory_order_acquire);
    if (epoch == last_epoch && a == last_addr) return last_size;
    uint64_t n = 0;
    pthread_mutex_lock(&g_pmu);
    for (int i = 0; i < g_npool; i++) {
        const pool_ent *p = &g_pool[i];
        if (a < p->mem || a - p->mem >= p->size) continue;
        if (n) { n = 0; break; }
        n = p->size - (a - p->mem);
    }
    pthread_mutex_unlock(&g_pmu);
    last_epoch = epoch; last_addr = a; last_size = n;
    return n;
}
// A range across two adjacent placements may belong to two unrelated pools.
int vka_pool_covers(uint64_t a, uint64_t n) {
    if (!n || n > UINT64_MAX - a) return 0;
    int found = 0;
    pthread_mutex_lock(&g_pmu);
    for (int i = 0; i < g_npool; i++) {
        const pool_ent *p = &g_pool[i];
        if (a >= p->mem && n <= p->size && a - p->mem <= p->size - n) { found = 1; break; }
    }
    pthread_mutex_unlock(&g_pmu);
    return found;
}
#endif
// The live memory pools (the frame capture's regions, vka_capture.c): at most max of them, the count returned
int vka_pools(uint64_t *lo, uint64_t *size, int max) {
    pthread_mutex_lock(&g_pmu);
    int n = g_npool; for (int i = 0; i < n && i < max; i++) { lo[i] = g_pool[i].mem; size[i] = g_pool[i].size; }
    pthread_mutex_unlock(&g_pmu);
    return n;
}
int vka_pool_bda(uint64_t addr, VkDeviceAddress *bda) { VkDeviceAddress b = 0; if (!vka_addr(addr, 1, NULL, NULL, &b) || !b) return 0; *bda = b; return 1; }
void mtl_alias_drop_pool(const void *pool) { vka_tex_drop_pool(pool); }
int mtl_addr(uint64_t addr, uint64_t len, void **buf, uint64_t *off) {
    VkBuffer b; VkDeviceSize o;
    int ok = vka_addr(addr, len, &b, &o, NULL);
    if (!ok && !vkps_idle(&g_ps)) { ps_wait(vkps_seq(&g_ps), addr, addr + (len ? len : 1)); ok = vka_addr(addr, len, &b, &o, NULL); }   // (its pool may be on its way: vka_pool_need_soon)
    if (!ok) { if (off) *off = 0; return 0; }
    if (buf) *buf = (void *)b; if (off) *off = o; return 1;
}
uint64_t vka_mem_placed_nolock(void) { return g_placed_bytes; }
uint64_t vka_mem_placed_bytes(uint64_t *peak) { pthread_rwlock_rdlock(&g_rw); uint64_t n = g_placed_bytes; if (peak) *peak = g_placed_peak; pthread_rwlock_unlock(&g_rw); return n; }
#endif

// What the parts of the guest memory layer share: vka_mem.c (placing, looking up, pools), vka_memswap.c, vka_memgive.c, vka_memgeo.c, vka_memmaps.c, vka_memfile.c, vka_memkeep.c. Only these include it
#pragma once
#if defined(__ANDROID__)
#include "vka.h"
#include "gpu/nvn_mtl.h"
#include "gpu/nvn_pools.h"
#include "gpu/nvn_sparse.h"
#include "gpu/nvn_dirty.h"
#include "vka_place.h"
#include "vka_placesoon.h"
#include "vka_gmem.h"
#include "vka_lowram.h"
#include "game_profile.h"
#include "base/dm.h"
#include <errno.h>
#include <limits.h>
#include <malloc.h>
#include <stddef.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/statvfs.h>
#include <sys/syscall.h>
#include <stdarg.h>
#include <unistd.h>
#include <time.h>
#include <fcntl.h>
#include "vka_mapbudget.h"
#include "vka_rsslog.h"
#include "vka_fd_alias.h"
#include "vka_placefail.h"
#include "vka_fileback.h"
#include "vka_giveback.h"
#include "vka_reskeep.h"
#include <sys/resource.h>
#include "base/plat_guestmap.h"
#include <dlfcn.h>
#include <sys/resource.h>
#pragma GCC visibility push(hidden)
void fb_placed(uintptr_t lo, uintptr_t hi);           // File-backed pools (below): a placement took [lo, hi) from the file
void fb_gone(uintptr_t lo, uintptr_t hi, int back);   // a pool's range finalized (back 1: its pieces go back to anonymous memory) or released (0: dropped)
void fb_forget(uintptr_t lo, uintptr_t hi);
int rk_on(void);
void rk_start(void);          // Resident keeper (below, DM_MEM_KEEP)
extern uint64_t g_ram_avail;   // MemAvailable at the image cache's last limit update (vka_tex.c)
static inline int64_t rk_avail_mb(void);
typedef struct { uintptr_t lo, hi; VkDeviceMemory mem; VkBuffer buf; VkDeviceAddress bda; int refs, fd_alias;
    // A tail placed straight in the pending join's buffer. Only [lo, hi) is visible, at byte offset head.
    uint32_t head; int join_fd; void *join_map;
#if defined(DM_VK_SPARSE_GEOMETRY) && DM_VK_SPARSE_GEOMETRY
    VkDeviceSize allocation;
    uint64_t serial;   // names this placement for good (sg_insert): handles and addresses are used again
#endif
} seg_t;
extern seg_t *g_sg;
extern int g_nsg, g_sgcap;
uint64_t vka_mem_gen(void);
extern pthread_rwlock_t g_rw;
extern pthread_mutex_t g_pl;
extern _Atomic int g_maps_n, g_maps_max;
static inline uintptr_t pg_align(void) { return V.placed_align > 4096 ? (uintptr_t)V.placed_align : 4096; }
int sg_find(uintptr_t a);
extern _Atomic uintptr_t g_sw_lo, g_sw_hi;
static inline uint64_t mono_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }
static inline int in_swap(uintptr_t a, uintptr_t b) { uintptr_t lo = atomic_load(&g_sw_lo), hi = atomic_load(&g_sw_hi); return lo < hi && a < hi && b > lo; }
void swap_prep(void *addr, size_t len);
int give_async(void);
void give_prep(void *addr, size_t len);
void swap_hooks(void);
__attribute__((noinline)) void swap_begin(uintptr_t lo, uintptr_t hi);
void swap_end_ok(int exact);
void swap_end(void);
// The protection of [lo, hi) page by page as /proc/self/maps has it: runs of one protection, -1 for unmapped. 0 = could not read it.
// The text is generated from the first mapping on, and the process has thousands (the dirty tracker's write protections split the pools' mappings): one read took
// 1-5 ms, which was 75 % of all placement time on the phone (2026-11-03, `placed memory: 2048 placements: … protections read 7525 ms (5691 lines … a read)`), and the
// game's loading threads place hundreds of small pools in one go (231 pools of 7.9 MB took 1,281 ms on DKB's StageScene threads while its main thread waited: a 1.7 s
// frame). The kernel's PROCMAP_QUERY ioctl would answer per address, but SELinux refuses it to apps (EACCES).
// So the text is read once into a snapshot of the guest address space's runs, and a read answers from it while no protection in its range changed since. Changes are
// seen where they are made: this library's mmap, munmap, mprotect and mremap (defined below over the system calls, so every caller in the host binds to them) mark the
// 64 KiB blocks (PBLK_SHIFT) they touch with a new generation after the call. A range any of whose blocks changed after the snapshot began is read again (the whole text,
// once). Nothing else maps into the guest block (it is one reservation the kernel never places other mappings in). A swap (place / unplace) is the one exception: its calls
// and the Vulkan driver's placed map (made and taken down by the driver's own mmap, which this library does not see) leave the range with the protections it had, so the swap
// makes them through sw_* (the system calls, unmarked) and marks its range at its end only when the end state may differ from what a snapshot holds (swap_end_ok).
// Hits (answers from a snapshot that was not read again for them) are checked against the text: the first 16, then every 1,024th; a difference turns the snapshot off for
// the run ([RED], with the range and the first run that differs). DM_VK_MAPS_CACHE=0: the text each time
typedef struct { uintptr_t lo, hi; int prot; } prun;
enum { MAXRUN = 64, MAXRUN_ = MAXRUN, PBLK_SHIFT = 16, PSUB_SHIFT = 12, PSUB_BITS = 16, PSUB_MASK = 0xffff };
long sw_mprotect(uintptr_t a, size_t n, int prot);
void *sw_mmap_fixed(uintptr_t a, size_t n);
int prot_runs_text(uintptr_t lo, uintptr_t hi, prun *out, int max);
// Before a swap maps its range again where the driver may have taken it down (unplace; place after a failed placed map): the range is reserved with MAP_FIXED_NOREPLACE,
// which the caller's fixed map then replaces. A free range takes the reservation. An occupied one (EEXIST):
// - freed = the Vulkan memory was freed (unplace): only the driver's reservation may be there, all of the range and PROT_NONE (a driver that keeps the range after an unmap
//   with VK_MEMORY_UNMAP_RESERVE_BIT_EXT). Anything else (a mapping with access, a part unmapped: another thread's mmap(NULL), the driver's or libc's, which this library
//   does not see, given all or part of the hole) is [RED]. The text read costs 1-5 ms, under g_swmu, and a driver that keeps its reservations (Turnip) answers EEXIST
//   on every give-back (some 200 pools at a level's end: up to a second). So the driver is learned (g_resv): when the first RESV_LEARN freed give-backs all find the
//   whole range PROT_NONE, the driver keeps its reservations, no hole can open, and the rest of the run takes the msync shortcut below; a probe that finds the range
//   free (the driver took it down: the Adreno driver), or a [RED] after a free while learning, keeps the text check for the run. Decided once, logged with the reservation's line of the text. The check does not
//   look at the line's name (whether Turnip's reservation is unnamed is not known here; the logged line shows it), so another PROT_NONE mapping filling the whole hole
//   (a scudo or ART reservation) would pass
// - not freed (place's failure path, the remap experiment): the range may still hold the old pages or the driver's map; all of it mapped (msync answers ENOMEM for any
//   unmapped page) is taken as that, a part unmapped is [RED].
// The fixed map then replaces what is there (the guest's range), but not silently. (The window itself stays open, see unplace)
int maps_line(FILE *f, char *ln, int n, int *err);
void sw_hole_check(uintptr_t lo, size_t n, int freed, const char *what);
void dm_prot_known(uintptr_t a, size_t n, int prot);
extern uint64_t g_maps_lines;
int maps_range(const char *line, prun *range);
int prot_runs(uintptr_t lo, uintptr_t hi, prun *out, int max);
void prot_warm(uintptr_t lo, uintptr_t hi);
// The swap's protection changes (sw_mprotect: unmarked, failures noted). A swap maps its whole range read-write, so it leaves the range as a snapshot has it only when every
// run was mapped (no -1 run, which the new map fills) and the runs were read at all (prot_known)
static inline void prot_apply(const prun *r, int n) { for (int i = 0; i < n; i++) if (r[i].prot >= 0 && r[i].prot != (PROT_READ | PROT_WRITE)) sw_mprotect(r[i].lo, r[i].hi - r[i].lo, r[i].prot); }
static inline void prot_readonly(const prun *r, int n) { for (int i = 0; i < n; i++) if (r[i].prot >= 0 && (r[i].prot & PROT_WRITE)) sw_mprotect(r[i].lo, r[i].hi - r[i].lo, r[i].prot & ~PROT_WRITE); }
// Place and unplace read the runs before swap_begin and put them back at the end, so a protection the dirty tracker (nvn_dirty.c) changed in the range in between would be
// undone (a page it unprotected made read-only again: state NONE, read-only, a writer spins; one it protected made writable: its writes missed). Placing, the tracker is
// held over the range (nvn_dirty_hold: its protected pages released, none protected until the swap ends), since a pool is placed when the GPU first gets an address in it
// (mtl_pool_need), and its textures may be tracked by then. Unplace swaps only segments no pool references, and hle_nvn.c removes a pool's tracked range before
// mtl_pool_del (unplace waits for fences, so it may not hold the tracker: the replay thread protects pages). Open (narrow): vka_mem_release over a live pool (a game
// error, [RED] there) and the guest's permission SVCs on pool memory
static inline int prot_known(prun *r, int *n, uintptr_t lo, uintptr_t hi) {   // 1 = the runs were read and all are mapped; with none read, [lo, hi) read-write is assumed (0)
    if (!*n) { r[0] = (prun){lo, hi, PROT_READ | PROT_WRITE}; *n = 1; return 0; }
    for (int i = 0; i < *n; i++) if (r[i].prot < 0) return 0;
    return 1;
}
static inline void unmap_placed(VkDeviceMemory m) { VkMemoryUnmapInfoKHR ui = {VK_STRUCTURE_TYPE_MEMORY_UNMAP_INFO_KHR, .flags = V.unmap_reserve ? VK_MEMORY_UNMAP_RESERVE_BIT_EXT : 0, .memory = m}; vk.vkUnmapMemory2KHR(V.dev, &ui); }
extern _Atomic uint64_t g_um_n, g_um_kept;
void prefault(uintptr_t lo, uintptr_t hi);
// Segments taken out of the table, to be given back once the lock is dropped
typedef struct { seg_t *s; int n, cap; } segvec;
extern pthread_mutex_t g_pendmu;
extern pthread_cond_t g_pendcv;
int pend_overlaps(uintptr_t lo, uintptr_t hi);
void give_pend_wait(uintptr_t lo, uintptr_t hi);   // enters with g_pendmu held, returns with it released
void pend_done(uintptr_t lo, uintptr_t hi);
void unplace_free(const seg_t *s, int waited, uint64_t fence);
void unplace_after(const seg_t *sp, uint64_t fence, int waited, int worker);
extern const seg_t *g_give_ready;
extern _Atomic int g_give_visible;
extern struct give_region_state { uintptr_t lo, hi; } g_give_region[2];
void give_map_wait(uintptr_t lo, uintptr_t hi, int release);
void give_all(segvec *v, uint64_t start);
// The segments one pool holds references on (by start)
typedef struct { uintptr_t *lo; int n, cap; } seglist;
int vka_mem_release(uintptr_t lo, uintptr_t hi);
#if defined(DM_VK_SPARSE_GEOMETRY) && DM_VK_SPARSE_GEOMETRY
enum { GEO_STORAGE = 2, GEO_KINDS };   // the `index` argument below: 0 vertex, 1 index, 2 storage
int vka_geometry_view(uint64_t a, uint64_t n, unsigned width, int index, VkBuffer *buf, VkDeviceSize *off);
#endif
// ---------- Pools ----------
// A pool becomes placed memory when the GPU is first given an address in it (mtl_pool_need: a buffer made on it, its buffer address, a texture's address, a linear texture,
// whose GPU content is copied back into the storage), not when the game makes it. Until then it stays anonymous guest memory, committed page by page as the CPU writes it:
// the replay reads textures from guest memory on the CPU (uploads into images of their own), and NVN hands the GPU no other address of a pool. Mario Kart World 1.8.0 makes
// 4,641 MiB of pools before its first frame, of which 765 MiB hold anything that is not zero: a 2.37 GiB texture heap that holds 349 MiB of textures and no buffer,
// 1,183 MiB of physical pools (GPU_NO_ACCESS) that only back virtual pools, 371 MiB of CPU_NO_ACCESS texture pools; placed at Initialize, all of it was committed
// (docs/reference/memory.md "Placed pools commit what the game only reserved"). DM_VK_PLACE_LAZY=0 places every pool at Initialize, as before.
// Large pools are placed by parts (vka_place.h): a pool of at least DM_VK_PLACE_PART_MB (1024; 0 = whole pools, as before) becomes placed memory granule by granule
// (DM_VK_PLACE_GRANULE_MB, 16, counted from the pool's start): the granules the GPU is given an address in, not the whole pool. Pokemon Pokopia makes a 3.4 GiB pool
// before its first frame and gives the GPU a buffer 38 MiB into it: placed whole, its 3.4 GiB of driver memory (committed when allocated) and the rest made the low-memory
// killer end the game before its first frame. NVN gives the GPU an address only by a buffer, a texture or the pool's own address (which places the rest of the pool),
// so a granule no buffer or texture lies in is one the GPU is never sent to. A range given to the GPU across a granule placed earlier and one placed now lies in two
// segments, and lookups over the whole range would fail there (vka_addr: index buffers, indirect arguments, storage buffers): the segments are joined into one at the
// replay's next submission (Joining parts, below)
typedef struct { uintptr_t mem; uint64_t size; seglist segs; int lazy, part; uint64_t id, pbytes; uint32_t nparts, nspan; uint64_t *gmap; } pool_ent;   // gmap: a pool placed by parts, one bit a granule placed (under g_pmu)   // lazy: 1 not (wholly) placed yet, 2 being placed (mtl_pool_need); part: placed by parts (pbytes placed so far, in nparts placements); id: unique (two pools may share a start)
extern pool_ent *g_pool;
extern int g_npool, g_poolcap;
extern pthread_mutex_t g_pmu;
uint64_t part_gran(void);
void maps_start(void);
void rss_start(void);
int parts_placed(const pool_ent *p, uintptr_t a, uintptr_t e);
extern _Atomic uint64_t fresh_committed, fresh_calls, fresh_wait, fresh_failed;
extern pthread_mutex_t g_fbmu;
extern vkfb_tab g_fb;
extern vkfb_tab g_fbk;
extern int g_fb_fd, g_fb_pm, g_fb_err;
extern uint64_t g_ram_avail;   // MemAvailable at the image cache's last limit update (vka_tex.c)
static inline int64_t rk_avail_mb(void) { uint64_t total, avail; vka_ram_now(&total, &avail); return avail ? (int64_t)(avail >> 20) : -1; }
#pragma GCC visibility pop
#endif

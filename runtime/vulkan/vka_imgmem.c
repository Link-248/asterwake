// Image memory: small images share blocks instead of a VkDeviceMemory each (platform/android/PORTING.md, NVN → Vulkan replay, Textures).
// Every image had a dedicated allocation of its own. Beside the placed pool segments (vka_mem.c) that runs into the device's maxMemoryAllocationCount: Mario Kart World's
// image allocations all failed from about 2,300 images on (beside 1,732 segments, "-2; 262 MiB in images", small images too), and Donkey Kong Bananza keeps about 7,200.
// The count problem is thousands of small images, so only an image smaller than its block and under VKA_IMEM_MAX (4 MiB) whose memory requirements neither require nor prefer a dedicated allocation
// (VkMemoryDedicatedRequirements) takes space in a block of its memory type: exactly the 256-byte units its size needs, at its alignment, first fit (vka_extents.h). Larger
// images (but see "Block space for larger images"), the ones the driver wants dedicated, every image with DM_VK_IMGMEM=0, and an image whose block could not be allocated keep a dedicated allocation as before.
// Only optimal-tiling images live in the blocks, so bufferImageGranularity (which separates linear from optimal resources) does not apply between them.
// Memory overhead: block space no image uses is committed memory too (the "free in blocks" of the stats line), which matters to a game near the low-memory killer (Donkey Kong
// Bananza: 8.07 GB RSS, killed at about 9.2 GB); an earlier version rounded every image up to a power of two (a third more for mipped textures, up to half for 8-16 MiB ones).
// Lifetime: as before, an image's memory is given back in img_destroy, which runs once the GPU is done with the image (vka_after), after vkDestroyImage. A block with no image
// left is freed, except one empty block a memory type keeps for the next images. The block vkAllocateMemory runs outside the lock (other threads' allocations and frees go on).
// Placement (2026-12-08): an image takes the fullest block it fits (DM_VK_IMGMEM_FIT=1). Newest block first, as before, spread each area's images over every block, so
// one long-lived image kept each block and none was ever freed: Ocarina of Time's blocks only grew over a route (9 → 34, 0 freed), 650-1,100 MiB of them free space,
// which pushed the host's heap into swap. Filling the fullest blocks first lets the blocks of an area's images drain and be freed once the area is left.
// DM_VK_IMGMEM_BLOCK_MB (restart): the block size, 4 to 64 MiB (powers of two, see vksp_block_default): a smaller block empties sooner, at more allocations
// Two block lists (2026-12-11, DM_VK_IMGMEM_SPLIT, live; default: with RAM saver on): a block holds either images made from the game's storage (textures, which an area change
// lets go together) or images whose content is the GPU's (render targets, which the game keeps for as long as it likes), never both, so one kept target no longer holds a
// block of textures that have gone. An empty block serves either. No allocation more: the same blocks, the same sizes (an allocation costs by its size, 0.65-0.72 ms a MiB
// with a 12 GB device's memory, and an area's first frame fills the blocks' free space without one; images given memory of their own from 512 KiB would lose that)
// A freed large image's memory may be kept for the next one ("Spare image memory")
// Large never-written GPU-content images instead alias one zeroed allocation per create info (vka_imem_bind_zero; vka_tex.c "Zero-shared images")
// Block made ahead (DM_VK_IMGMEM_READY, live; default: on without RAM saver): allocating a 64 MiB block takes 8-19 ms on Turnip, which an area load paid on the replay thread
// for each of its 2-5 blocks. Once a type's last empty block is in use a helper thread (vk-imgmem) allocates the next. It is an ordinary empty block of the list, so it costs
// at most the one empty block a type may keep anyway. Under memory pressure it is freed, and none is made for READY_PAUSE_NS
#if defined(__ANDROID__)
#include "vka.h"
#include "vk_android.h"
#include "vka_rsslog.h"
#include <math.h>
#include "vka_extents.h"
#include "vka_imgspare.h"
#include "vka_bigahead.h"
#include "vka_lowram.h"
#include "vka_zshare.h"
#include <stdlib.h>

#define UNIT 256ull
static uint64_t g_block;   // the block size in bytes (block_bytes; read once)
static uint64_t block_bytes(void) {
    uint64_t b = __atomic_load_n(&g_block, __ATOMIC_RELAXED);
    if (!b) {
        int mb = vksp_block_default(VKA_ENV("DM_VK_RAM_SAVER", 0), V.props.limits.maxMemoryAllocationCount);
        b = vksp_block_bytes(VKA_ENV("DM_VK_IMGMEM_BLOCK_MB", mb));
        __atomic_store_n(&g_block, b, __ATOMIC_RELAXED);
    }
    return b;
}
#define BLOCK block_bytes()
typedef struct iblock { struct iblock *next; VkDeviceMemory dm; uint32_t type, runs; int kind, draining; uint64_t failed; vke_list free; } iblock;   // runs: the images in it; kind: vksp_blk_takes
static iblock *g_blocks[VK_MAX_MEMORY_TYPES];
static uint64_t g_layout[VK_MAX_MEMORY_TYPES];   // changes to committed runs only, under g_imu
static pthread_mutex_t g_imu = PTHREAD_MUTEX_INITIALIZER;
// Stats (under g_imu): blocks, images in blocks (count, units' bytes, the images' own sizes), dedicated allocations (count, bytes), blocks freed, block allocations that failed
static struct { uint64_t blocks, runs, run_bytes, req_bytes, ded, ded_bytes, freed, fail, returned, packed, idle, ahead, holes, hole_bytes; } S;
// Allocations made since start (the long-frame line, vka_imem_made): dedicated ones (count, bytes, vkAllocateMemory time) and shared blocks (count, time)
static _Atomic uint64_t g_ded_n, g_ded_b, g_ded_ns, g_blk_n, g_blk_ns;
void vka_imem_made(uint64_t out[5]) {
    out[0] = atomic_load_explicit(&g_ded_n, memory_order_relaxed); out[1] = atomic_load_explicit(&g_ded_b, memory_order_relaxed); out[2] = atomic_load_explicit(&g_ded_ns, memory_order_relaxed);
    out[3] = atomic_load_explicit(&g_blk_n, memory_order_relaxed); out[4] = atomic_load_explicit(&g_blk_ns, memory_order_relaxed);
}

VkResult vka_imem_bind_kind(VkImage img, uint32_t type, const VkMemoryRequirements *mr, int kind, vka_imem *m);
static int wants_dedicated(VkImage img) {   // the driver requires or prefers a dedicated allocation for the image (or cannot be asked)
    if (!vk.vkGetImageMemoryRequirements2) return 1;
    VkMemoryDedicatedRequirements dr = {VK_STRUCTURE_TYPE_MEMORY_DEDICATED_REQUIREMENTS};
    VkMemoryRequirements2 r2 = {VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2, &dr};
    VkImageMemoryRequirementsInfo2 ri = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_REQUIREMENTS_INFO_2, NULL, img};
    vk.vkGetImageMemoryRequirements2(V.dev, &ri, &r2);
    return dr.prefersDedicatedAllocation || dr.requiresDedicatedAllocation;
}
// Shared memory for the image (it fits a block): 1, or 0 (a dedicated allocation)
static int sharable(VkImage img, uint32_t type, const VkMemoryRequirements *mr) {
    if (!VKA_ENV("DM_VK_IMGMEM", 1) || !vksp_block_fits(mr->size, mr->alignment, BLOCK) || type >= VK_MAX_MEMORY_TYPES || BLOCK > V.max_alloc) return 0;
    return !wants_dedicated(img);
}
// No spare or block could serve the request. Only the actual Vulkan allocation
// size and a fresh reading can authorize releasing other idle allocations here.
static _Atomic uint64_t g_sp_room = UINT64_MAX;
static void spare_check(uint64_t size) {
    if (size < VKLR_STRONG_ROOM_MIN || size <= atomic_load_explicit(&g_sp_room, memory_order_relaxed)) return;
    uint64_t total, avail;
    vka_ram_now(&total, &avail);
    if (avail && vktl_sub(avail, size) < VKLR_STRONG_TIGHT_ON)
        vka_imem_spare_tick(1, UINT64_MAX);
}
// With RAM saver on a 12 GB device, the bundled driver (platform/android/tools/thor-turnip/anon-pages.patch) makes image memory of the app's own pages: a 12 GB Snapdragon 8 Gen 2 keeps 4 GB
// of its RAM for those, where no GPU memory goes otherwise, and a game ran out of the rest with gigabytes free (docs/reference/memory.md). Only Turnip is given the hint (one without the patch skips
// it); the patched one sets made. The CPU never maps this memory. DM_VK_IMG_ANON (live, for new allocations): 1 on, 0 off, -1 by vklr_own_pages
static VkResult image_allocate(VkImage dedicated, uint32_t type, VkDeviceSize size, VkDeviceMemory *out) {
    spare_check(size);
    // The driver can fall back for an individual request. Each retry also needs a fresh result.
    int made = 0;
    vka_anon_hint hint = {VKA_ANON_HINT, NULL, &made};
    int ask = V.driver_id == VK_DRIVER_ID_MESA_TURNIP && vklr_own_pages(VKA_ENV("DM_VK_IMG_ANON", -1), VKA_ENV("DM_VK_RAM_SAVER", 0), vka_mem_total());
    const void *next = ask ? &hint : NULL;
    VkMemoryDedicatedAllocateInfo dai = {VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO, .pNext = next, .image = dedicated};
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .pNext = dedicated ? &dai : next, .allocationSize = size, .memoryTypeIndex = type};
    return vk.vkAllocateMemory(V.dev, &ai, NULL, out);
}
// Spare image memory: the allocation of a freed large image is kept for the next image of about its size, unless the driver wants that image dedicated (a dedicated allocation
// names one image). A game frees an area's large images and makes the next area's seconds later: Ocarina of Time's 12288x12288 sun shadow map (299 MiB) is made again at most area
// loads, 60-90 ms of allocation in one frame on a 16 GB phone, and with memory short such a frame's 500 MiB of images took 400-700 ms. The new image's first use clears or
// uploads it, as for one in a block's reused space. DM_VK_IMG_SPARE_MB (live): the most kept, 320 MiB by default
// (with 512 Ocarina of Time was killed at an area load, with a 12 GB device's memory); 0 none. Freed after DM_VK_IMG_SPARE_S seconds, or at once under memory pressure (vka_imem_spare_tick)
// Small spares (2026-12-11): a second list for dedicated allocations from 4 MiB up to those. A game that streams textures into the same storage frees and makes images of
// a few sizes all through play (Ocarina of Time: 16, 13.5, 12 and 7.4 MiB ones, two thirds of the bytes of all images made are of textures made more than once), and an
// allocation costs by its size: 0.53 ms a MiB with image memory of the app's own pages, 0.15-0.21 with the driver's, half of all new-image time in long frames. A freed one
// waits here for the next of its size (vksp_take: at most an eighth larger). DM_VK_IMG_SPARE_SMALL_MB (live): the most kept, 96 MiB by default, 0 none;
// DM_VK_IMG_SPARE_SMALL_S (live, 10): how long. Both lists go at once under memory pressure. An image evicted in the prune before a new image is made hands its memory on the
// same way, once the GPU is done with it
static vksp_tab g_sp, g_sps;   // the large list and the small one (under g_imu)
static uint64_t g_sp_hit, g_sp_hit_b, g_sps_hit, g_sps_hit_b, g_sps_miss;
#define SPARE_MIN (128ull << 20)   // the images the large list is kept for
static vksp_tab *spare_tab(uint64_t size) { return vksp_class(size, VKA_IMEM_MAX, SPARE_MIN) > 0 ? &g_sp : &g_sps; }
static uint64_t spare_cap_of(uint64_t size) {   // the most its list keeps (0: none)
    int big = vksp_class(size, VKA_IMEM_MAX, SPARE_MIN), mb = big > 0 ? VKA_ENV("DM_VK_IMG_SPARE_MB", 320) : big == 0 ? VKA_ENV("DM_VK_IMG_SPARE_SMALL_MB", 96) : 0;
    return (uint64_t)(mb > 0 ? mb : 0) << 20;
}
static uint64_t spare_age(const vksp_tab *s, int drop) {
    if (drop) return 0;
    if (s == &g_sp) return (uint64_t)VKA_ENV("DM_VK_IMG_SPARE_S", 30) * 1000000000ull;
    double age = VKA_ENVF("DM_VK_IMG_SPARE_SMALL_S", NAN);
    // Smaller upload batches on 8 GB Normal do not change the lifetime of reusable images.
    if (isnan(age)) age = vka_load_staging() && vklr_strong(VKA_ENV("DM_VK_RAM_SAVER", 0)) ? 0 : 10;
    return (uint64_t)(int)age * 1000000000ull;
}
static int spare_free_tab(vksp_tab *s, int drop) {
    for (int n = 0; ; n++) {
        pthread_mutex_lock(&g_imu);
        // A slow free can straddle the end of a load. Recheck before taking the next entry.
        uint64_t age = spare_age(s, drop);
        vksp_ent e = vksp_old(s, now_ns(), age);
        pthread_mutex_unlock(&g_imu);
        if (!e.mem) return n;
        vk.vkFreeMemory(V.dev, (VkDeviceMemory)(uintptr_t)e.mem, NULL);
    }
}
static int ready_drop(void);
static int ready_held(void);
static int ready_on(void);
// Memory of very large textures ahead (DM_VK_BIG_AHEAD; vka_tex.c big_ahead_ask): a texture of 64 MiB or more got its memory at its first draw, on the thread that records the drawing, 0.25 ms a
// MiB (Metroid Prime 4: five 3D textures of 189 MiB in one frame, 256 of its 499 ms). The game creates it earlier, so a helper asks for the memory then. The first draw takes the memory got for
// its texture when it is ready and of its type and size, waits when it is being made, and otherwise asks itself. It only changes when the memory is asked for, except for a texture that is never drawn: so at most
// DM_VK_BIG_AHEAD_MB at a time, none that would leave less than BA_KEEP_MB available, none with RAM saver on, and what is not taken goes with its texture, after BA_AGE_NS, or at once under
// memory pressure
#define BA_KEEP_MB 2048ull
#define BA_AGE_NS 60000000000ull
static vkba_tab g_ba; static pthread_cond_t g_bacv = PTHREAD_COND_INITIALIZER;   // under g_imu
static int ahead_free(uint64_t serial, uint64_t age) {
    for (int n = 0; ; n++) {
        pthread_mutex_lock(&g_imu); vkba_ent e = vkba_drop(&g_ba, serial, now_ns(), age); pthread_mutex_unlock(&g_imu);
        if (!e.mem) return n;
        vk.vkFreeMemory(V.dev, (VkDeviceMemory)(uintptr_t)e.mem, NULL);
        VLOGQ(mem, "large texture ahead: %.0f MiB for serial %llu given back unused (%s)", e.size / 1048576.0, (unsigned long long)e.serial, serial ? "the texture is gone" : age ? "not drawn for a minute" : "memory is short");
    }
}
void vka_imem_ahead_gone(uint64_t serial) { ahead_free(serial, 0); }
int vka_imem_ahead_age(void) { ahead_free(0, BA_AGE_NS); pthread_mutex_lock(&g_imu); int n = g_ba.n; pthread_mutex_unlock(&g_imu); return n; }   // the entries left
void vka_imem_ahead_want(uint64_t serial, VkImage img, uint32_t type, const VkMemoryRequirements *mr) {
    if (type >= VK_MAX_MEMORY_TYPES || wants_dedicated(img)) return;
    int mb = VKA_ENV("DM_VK_BIG_AHEAD_MB", 1536);
    pthread_mutex_lock(&g_imu); vkba_want(&g_ba, serial, type, mr->size, (uint64_t)(mb > 0 ? mb : 0) << 20); pthread_mutex_unlock(&g_imu);
}
int vka_imem_ahead_make(void) {   // the helper: the next one wanted; 0 = none
    pthread_mutex_lock(&g_imu); vkba_ent *next = vkba_next(&g_ba), e = next ? *next : (vkba_ent){0}; pthread_mutex_unlock(&g_imu);
    if (!next) return 0;
    uint64_t total, avail, t0 = now_ns(); vka_ram_now(&total, &avail);
    VkDeviceMemory dm = VK_NULL_HANDLE; int room = avail >= e.size + (BA_KEEP_MB << 20);
    if (room && image_allocate(VK_NULL_HANDLE, e.type, e.size, &dm)) dm = VK_NULL_HANDLE;
    uint64_t t1 = now_ns();
    pthread_mutex_lock(&g_imu); int kept = vkba_made(&g_ba, (uint64_t)(uintptr_t)dm, t1); pthread_cond_broadcast(&g_bacv); pthread_mutex_unlock(&g_imu);
    if (dm && !kept) vk.vkFreeMemory(V.dev, dm, NULL);
    static _Atomic int n; if (atomic_fetch_add(&n, 1) < 64)
        VLOGQ(mem, "large texture ahead: %.0f MiB for serial %llu %s in %.1f ms (%.0f MiB available before)", e.size / 1048576.0, (unsigned long long)e.serial,
              kept ? "ready" : dm ? "not wanted any more" : room ? "refused" : "left out, too little memory", (t1 - t0) / 1e6, avail / 1048576.0);
    return 1;
}
_Thread_local uint64_t vka_imem_ahead_for;   // the texture whose image is being made (vka_tex.c img_create_)
static VkDeviceMemory ahead_take(uint32_t type, uint64_t size) {
    vkba_ent e = {0}; int r; uint64_t t0 = now_ns();
    pthread_mutex_lock(&g_imu);
    while ((r = vkba_take(&g_ba, vka_imem_ahead_for, type, size, &e)) < 0) pthread_cond_wait(&g_bacv, &g_imu);
    pthread_mutex_unlock(&g_imu);
    uint64_t t1 = now_ns();
    if (r) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 64)
        VLOGQ(mem, "large texture ahead: %.0f MiB made for serial %llu taken %.0f ms after it was ready, waited %.1f ms", size / 1048576.0, (unsigned long long)e.serial, (t1 - e.t) / 1e6, (t1 - t0) / 1e6); }
    return (VkDeviceMemory)(uintptr_t)e.mem;
}
enum spare_action { SPARE_AGE, SPARE_PRESSURE, SPARE_OOM };
static int spare_free(enum spare_action action) {
    int n = 0, drop = action != SPARE_AGE;
    // A type keeps one empty block even without the helper. Only an allocation failure needs that last block.
    if (drop && (action == SPARE_OOM || ready_on())) n += ready_drop();
    if (drop) n += ahead_free(0, 0);
    return n + spare_free_tab(&g_sp, drop) + spare_free_tab(&g_sps, drop);
}
// Pressure can arrive during a slow driver free. Either this worker sees the
// request before it goes idle, or the requester starts the next worker.
enum { SP_WORKER = 1, SP_DROP = 2 };
static _Atomic int g_sp_freeing;
static void *spare_free_main(void *arg) {
    for (;;) {
        int flags = atomic_exchange(&g_sp_freeing, SP_WORKER);
        spare_free(flags & SP_DROP ? SPARE_PRESSURE : SPARE_AGE);
        int busy = SP_WORKER;
        if (atomic_compare_exchange_strong(&g_sp_freeing, &busy, 0)) return NULL;
    }
}
static void spare_schedule(int drop) {
    pthread_t th;
    if (atomic_fetch_or(&g_sp_freeing, SP_WORKER | (drop ? SP_DROP : 0))) return;
    if (pthread_create(&th, NULL, spare_free_main, NULL)) atomic_store(&g_sp_freeing, 0);   // (tried again at the next prune)
    else pthread_detach(th);
}
// Called at each prune. drop: the system is short of memory. Freed on a thread of its own: giving back hundreds of MiB takes tens of ms
void vka_imem_spare_tick(int drop, uint64_t room) {
    uint64_t now = now_ns();
    pthread_mutex_lock(&g_imu);
    int due = (g_sp.n && now - g_sp.e[0].t >= spare_age(&g_sp, drop)) || (g_sps.n && now - g_sps.e[0].t >= spare_age(&g_sps, drop));
    if (drop) due |= ready_held() || g_ba.n;
    atomic_store_explicit(&g_sp_room, !drop && (g_sp.n || g_sps.n) ? room : UINT64_MAX, memory_order_relaxed);
    pthread_mutex_unlock(&g_imu);
    if (due) spare_schedule(drop);
}
// Include completed allocations made ahead of a draw. Outstanding requests own no memory yet.
static uint64_t spare_bytes_locked(uint64_t *count) {
    uint64_t bytes = g_sp.bytes + g_sps.bytes, n = (uint64_t)g_sp.n + (uint64_t)g_sps.n;
    for (int i = 0; i < g_ba.n; i++) if (g_ba.e[i].mem) { bytes += g_ba.e[i].size; n++; }
    if (count) *count = n;
    return bytes;
}
uint64_t vka_imem_spare_bytes(void) { pthread_mutex_lock(&g_imu); uint64_t b = spare_bytes_locked(NULL); pthread_mutex_unlock(&g_imu); return b; }
// Block space for larger images (2026-12-25): without a spare of its size, an image of 4 MiB up to DM_VK_IMGMEM_HOLE_MB (live, 16; 0 off) takes free space of a block that is there anyway
// (Ocarina of Time: 280-480 MiB of it all through play), and only then an allocation. With the phone short of memory the kernel took 14-41 ms for one of 4 to 18 MiB on the
// recording thread, 4 of the 17 frames of 50 ms or more in a run. At most a quarter of a block, so never with RAM saver's small ones. No block is made for such an image
static int hole(uint32_t type, int kind, const VkMemoryRequirements *mr, vka_imem *m);
static vksp_ent spare_take(uint32_t type, uint64_t size) {   // mem 0: none
    vksp_tab *s = spare_tab(size);
    pthread_mutex_lock(&g_imu);
    vksp_ent e = vksp_take(s, type, size);
    if (s == &g_sp) { if (e.mem) { g_sp_hit++; g_sp_hit_b += e.size; } } else if (e.mem) { g_sps_hit++; g_sps_hit_b += e.size; } else g_sps_miss++;
    pthread_mutex_unlock(&g_imu);
    return e;
}
static VkResult dedicated(VkImage img, uint32_t type, int kind, const VkMemoryRequirements *mr, vka_imem *m) {   // one allocation for the image, or space in a block after all (hole)
    VkResult r = VK_SUCCESS; vksp_ent e = {0};
    int named = wants_dedicated(img), spare = mr->size <= spare_cap_of(mr->size) && !named;
    if (!named) m->dm = ahead_take(type, mr->size);
    if (spare && !m->dm) {
        e = spare_take(type, mr->size);
        m->dm = (VkDeviceMemory)(uintptr_t)e.mem;
        if (!m->dm && hole(type, kind, mr, m)) {
            if ((r = vk.vkBindImageMemory(V.dev, img, m->dm, m->off))) vka_imem_free(m);
            return r;
        }
    }
    if (!m->dm) {
        uint64_t t0 = now_ns();
        VkImage target = spare ? VK_NULL_HANDLE : img;   // a spare may hold another image later
        r = image_allocate(target, type, mr->size, &m->dm);
        if ((r == VK_ERROR_OUT_OF_DEVICE_MEMORY || r == VK_ERROR_OUT_OF_HOST_MEMORY) && spare_free(SPARE_OOM))
            r = image_allocate(target, type, mr->size, &m->dm);
        atomic_fetch_add_explicit(&g_ded_ns, now_ns() - t0, memory_order_relaxed);
        if (r) { m->dm = VK_NULL_HANDLE; return r; }
        atomic_fetch_add_explicit(&g_ded_n, 1, memory_order_relaxed); atomic_fetch_add_explicit(&g_ded_b, mr->size, memory_order_relaxed);
    }
    if ((r = vk.vkBindImageMemory(V.dev, img, m->dm, 0))) { vk.vkFreeMemory(V.dev, m->dm, NULL); m->dm = VK_NULL_HANDLE; return r; }
    m->size = e.mem ? e.size : mr->size; m->spare = spare ? type + 1 : 0;
    pthread_mutex_lock(&g_imu); S.ded++; S.ded_bytes += m->size; pthread_mutex_unlock(&g_imu);
    return VK_SUCCESS;
}
static void spare_put(const vka_imem *m) {   // kept as a spare, for which the oldest ones make room, or freed
    uint64_t cap = m->spare ? spare_cap_of(m->size) : 0;
    vksp_tab *s = spare_tab(m->size);
    vksp_ent e = {.mem = (uint64_t)(uintptr_t)m->dm, .size = m->size, .t = now_ns(), .type = m->spare - 1}, old = {0};
    int kept = 0;
    if (m->size && m->size <= cap) do {
        pthread_mutex_lock(&g_imu); kept = vksp_put(s, e, cap); if (!kept) old = vksp_pop(s, 0); pthread_mutex_unlock(&g_imu);
        if (!kept) vk.vkFreeMemory(V.dev, (VkDeviceMemory)(uintptr_t)old.mem, NULL);
    } while (!kept && old.mem);
    if (!kept) vk.vkFreeMemory(V.dev, m->dm, NULL);
}
static void dedicated_free(const vka_imem *m) {
    spare_put(m);
    if (m->size) { pthread_mutex_lock(&g_imu); S.ded--; S.ded_bytes -= m->size; pthread_mutex_unlock(&g_imu); }   // (size 0: an allocation made elsewhere, vka_framegen.c)
}
static int take(iblock *b, int kind, uint32_t n, uint32_t al, const VkMemoryRequirements *mr, vka_imem *m) {   // n units of b (caller holds g_imu): 1, or 0 when they do not fit
    int was_empty = vke_empty(&b->free);
    int64_t u = vke_alloc(&b->free, n, al);
    if (u < 0) return 0;
    if (was_empty) b->kind = kind > 0;   // (an empty block is the kind of its first image)
    S.runs++; S.run_bytes += n * UNIT; S.req_bytes += mr->size; b->runs++;
    m->dm = b->dm; m->off = (uint64_t)u * UNIT; m->blk = b; m->units = n; m->align_units = al; m->size = mr->size;
    return 1;
}
// Blocks a move pass is emptying (vka_tex.c img_drain_blocks, vka_imem_avoid; under g_imu): place() takes none of them, so an image moved out does not land in one
enum { NAVOID = 64 };
static const void *g_avoid[NAVOID]; static int g_navoid;
static int avoided(const iblock *b) { if (b->draining) return 1; for (int i = 0; i < g_navoid; i++) if (g_avoid[i] == b) return 1; return 0; }
void vka_imem_avoid(const void *const *blks, int n) { pthread_mutex_lock(&g_imu); g_navoid = 0; for (int i = 0; i < n && i < NAVOID; i++) g_avoid[g_navoid++] = blks[i]; pthread_mutex_unlock(&g_imu); }
static int by_used(const void *a, const void *b) {   // fullest first
    uint32_t x = (*(iblock *const *)a)->free.used, y = (*(iblock *const *)b)->free.used;
    return x < y ? 1 : x > y ? -1 : 0;
}
// n units in a block of the memory type (caller holds g_imu): the fullest block they fit (DM_VK_IMGMEM_FIT=1, default), or the newest first (0, before 2026-12-08). 1, or 0
static int split_kind(int kind) { int v = VKA_ENV("DM_VK_IMGMEM_SPLIT", -1); return (v < 0 ? VKA_ENV("DM_VK_RAM_SAVER", 0) > 0 : v > 0) ? kind > 0 : -1; }   // -1: one list
static int place(const iblock *src, uint32_t type, int kind, uint32_t n, uint32_t al, const VkMemoryRequirements *mr, vka_imem *m) {
    static int fit = -1;
    if (fit < 0) fit = VKA_ENV("DM_VK_IMGMEM_FIT", 1);
    if (!fit && !src) { for (iblock *b = g_blocks[type]; b; b = b->next) if (!avoided(b) && vksp_blk_takes(b->kind, vke_empty(&b->free), kind) && take(b, kind, n, al, mr, m)) return 1; return 0; }
    enum { MAXB = 1024 }; iblock *o[MAXB]; int k = 0;   // ponytail: past 1,024 blocks with room the rest are not tried (a new block instead)
    for (iblock *b = g_blocks[type]; b && k < MAXB; b = b->next) if ((!src || b->free.used >= src->free.used) && b->free.units - b->free.used >= n && !avoided(b) && vksp_blk_takes(b->kind, vke_empty(&b->free), kind)) o[k++] = b;
    qsort(o, (size_t)k, sizeof *o, by_used);
    for (int i = 0; i < k; i++) if (take(o[i], kind, n, al, mr, m)) return 1;
    return 0;
}

// Recheck the driver's requirements against the reserved run before binding.
int vka_imem_bind_move(VkImage img, const vka_imem *dst) {
    const iblock *b = dst->blk;
    VkMemoryRequirements mr;
    vk.vkGetImageMemoryRequirements(V.dev, img, &mr);
    if (mr.size != dst->size || dst->off % mr.alignment || !(mr.memoryTypeBits & (1u << b->type)) || wants_dedicated(img)) return 0;   // (whatever its size: it may have come by hole())
    return !vk.vkBindImageMemory(V.dev, img, dst->dm, dst->off);
}

// "Block made ahead"
#define READY_PAUSE_NS 10000000000ull
static pthread_cond_t g_rdcv = PTHREAD_COND_INITIALIZER;
static uint32_t g_making;      // the memory type + 1 the helper allocates a block of, 0 none (under g_imu, as g_ready_after)
static uint64_t g_ready_after;   // no block is made ahead before this time
static int ready_on(void) { return VKA_ENV("DM_VK_IMGMEM_READY", VKA_ENV("DM_VK_RAM_SAVER", 0) <= 0) > 0; }
static iblock *block_new(uint32_t type) {   // not in the list yet; NULL: no memory
    iblock *b = calloc(1, sizeof *b);
    if (!b) return NULL;
    b->type = type;
    if (!vke_init(&b->free, (uint32_t)(BLOCK / UNIT))) { free(b); return NULL; }
    if (image_allocate(VK_NULL_HANDLE, type, BLOCK, &b->dm)) { vke_fini(&b->free); free(b); return NULL; }
    return b;
}
static void block_add(iblock *b) { b->next = g_blocks[b->type]; g_blocks[b->type] = b; S.blocks++; }   // under g_imu
static void *ready_main(void *a) {
    uint32_t type = (uint32_t)(uintptr_t)a;
    pthread_setname_np(pthread_self(), "vk-imgmem");
    uint64_t t0 = now_ns();
    iblock *b = block_new(type);
    double ms = (now_ns() - t0) / 1e6;
    pthread_mutex_lock(&g_imu);
    if (b) { block_add(b); S.ahead++; } else g_ready_after = now_ns() + READY_PAUSE_NS;
    int log = b && S.ahead <= 6;
    g_making = 0;
    pthread_cond_broadcast(&g_rdcv);
    pthread_mutex_unlock(&g_imu);
    if (log) VLOGQ(mem, "image memory: a block of %llu MiB made ahead in %.1f ms", (unsigned long long)(BLOCK >> 20), ms);
    return NULL;
}
static void ready_ask(const iblock *used) {   // under g_imu, after an image took space in used
    if (g_making || used->free.used < used->free.units / 4 || !ready_on()) return;   // (a type with a few small images needs no second block)
    for (const iblock *b = g_blocks[used->type]; b; b = b->next) if (vke_empty(&b->free)) return;
    if (now_ns() < g_ready_after) return;
    pthread_t th;
    if (pthread_create(&th, NULL, ready_main, (void *)(uintptr_t)used->type)) { g_ready_after = now_ns() + READY_PAUSE_NS; return; }
    g_making = used->type + 1;   // (the helper clears it under g_imu, so after this)
    pthread_detach(th);
}
static int hole(uint32_t type, int kind, const VkMemoryRequirements *mr, vka_imem *m) {   // 1: space for the image in a block (not bound yet)
    int mb = VKA_ENV("DM_VK_IMGMEM_HOLE_MB", 16); uint64_t al = mr->alignment > UNIT ? mr->alignment / UNIT : 1;
    if (mb <= 0 || !VKA_ENV("DM_VK_IMGMEM", 1) || type >= VK_MAX_MEMORY_TYPES || mr->size > (uint64_t)mb << 20 || mr->size > BLOCK / 4 || mr->alignment > BLOCK / 4 || (al & (al - 1))) return 0;
    pthread_mutex_lock(&g_imu);
    int got = place(NULL, type, kind, (uint32_t)((mr->size + UNIT - 1) / UNIT), (uint32_t)al, mr, m);
    if (got) { g_layout[type]++; S.holes++; S.hole_bytes += mr->size; ready_ask(m->blk); }
    pthread_mutex_unlock(&g_imu);
    return got;
}
static int ready_held(void) {   // under g_imu, memory is short: whether an empty block can go; none is made for a while
    if (!ready_on()) return 0;   // (the one empty block a type keeps stays, as without this)
    g_ready_after = now_ns() + READY_PAUSE_NS;
    for (int t = 0; t < VK_MAX_MEMORY_TYPES; t++) for (const iblock *b = g_blocks[t]; b; b = b->next) if (vke_empty(&b->free)) return 1;
    return 0;
}

// The image's memory (type: the memory type the caller picked from mr's memoryTypeBits): space in a block, or a dedicated allocation as before; bound to the image.
// VK_SUCCESS, or the Vulkan error with nothing allocated. kind: 0 an image made from the game's storage, 1 one whose content is the GPU's ("Two block lists")
VkResult vka_imem_bind(VkImage img, uint32_t type, const VkMemoryRequirements *mr, vka_imem *m) { return vka_imem_bind_kind(img, type, mr, 1, m); }   // (the replay's own targets)
VkResult vka_imem_bind_kind(VkImage img, uint32_t type, const VkMemoryRequirements *mr, int kind, vka_imem *m) {
    memset(m, 0, sizeof *m); kind = split_kind(kind);
    if (!sharable(img, type, mr)) return dedicated(img, type, kind, mr, m);
    uint32_t n = (uint32_t)((mr->size + UNIT - 1) / UNIT), al = mr->alignment > UNIT ? (uint32_t)(mr->alignment / UNIT) : 1;
    if (al & (al - 1)) return dedicated(img, type, kind, mr, m);   // (Vulkan alignments are powers of two)
    pthread_mutex_lock(&g_imu);
    int got = place(NULL, type, kind, n, al, mr, m);
    if (!got && g_making == type + 1) {   // the helper is at it: no slower than a second allocation from here
        uint64_t t0 = now_ns();
        while (g_making == type + 1) pthread_cond_wait(&g_rdcv, &g_imu);
        atomic_fetch_add_explicit(&g_blk_ns, now_ns() - t0, memory_order_relaxed);
        got = place(NULL, type, kind, n, al, mr, m);
    }
    if (got) { g_layout[type]++; ready_ask(m->blk); }
    pthread_mutex_unlock(&g_imu);
    if (!got) {   // a new block, allocated without the lock; another thread may have added one meanwhile, which is tried first
        uint64_t t0 = now_ns();
        iblock *nb = block_new(type); int ok = nb != NULL;
        atomic_fetch_add_explicit(&g_blk_ns, now_ns() - t0, memory_order_relaxed); if (ok) atomic_fetch_add_explicit(&g_blk_n, 1, memory_order_relaxed);
        pthread_mutex_lock(&g_imu);
        got = place(NULL, type, kind, n, al, mr, m);
        if (!got && ok) { block_add(nb); got = take(nb, kind, n, al, mr, m); nb = NULL; }
        if (got) { g_layout[type]++; ready_ask(m->blk); }
        if (!ok) S.fail++;
        pthread_mutex_unlock(&g_imu);
        if (nb) { vk.vkFreeMemory(V.dev, nb->dm, NULL); vke_fini(&nb->free); free(nb); }   // not needed (another thread's block had room)
        if (!got) return dedicated(img, type, kind, mr, m);   // the block could not be allocated: this image as before
    }
    VkResult r;
    if ((r = vk.vkBindImageMemory(V.dev, img, m->dm, m->off))) { vka_imem_free(m); return r; }
    return VK_SUCCESS;
}

// Zero-shared memory (vka_zshare.h; vka_tex.c "Zero-shared images"): the image is bound at offset 0 of the allocation its key names, made (size mr->size, type) at the key's
// first image. *fresh: 1 when this call made it (the caller counts its bytes once). VK_SUCCESS, or the Vulkan error with nothing bound (the caller binds the image as before).
// An image the driver requires a dedicated allocation for is refused (VK_ERROR_FEATURE_NOT_PRESENT): a dedicated allocation names one image.
// The allocation comes from the spares when one fits, and goes back to them with its last image: a game that changes its scene size makes its targets again each time, and every
// one took a fresh allocation here that its first write gave up in the same frame. A spare's old content does no harm: each image's first use clears it
static vkz_tab Z;
static void zero_release(const vka_imem *m) {
    pthread_mutex_lock(&g_imu);
    int last = vkz_unref(&Z, (uint64_t)(uintptr_t)m->dm);
    pthread_mutex_unlock(&g_imu);
    if (last < 0) VRED_ONCE("zero-shared image memory given back twice or never taken (left as it is)");
    if (last == 1) spare_put(m);
}
VkResult vka_imem_bind_zero(VkImage img, uint32_t type, const VkMemoryRequirements *mr, const void *key, uint32_t klen, vka_imem *m, int *fresh) {
    memset(m, 0, sizeof *m); *fresh = 0;
    if (klen > VKZ_KEY) return VK_ERROR_FEATURE_NOT_PRESENT;
    if (vk.vkGetImageMemoryRequirements2) {
        VkMemoryDedicatedRequirements dr = {VK_STRUCTURE_TYPE_MEMORY_DEDICATED_REQUIREMENTS};
        VkMemoryRequirements2 r2 = {VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2, &dr};
        VkImageMemoryRequirementsInfo2 ri = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_REQUIREMENTS_INFO_2, NULL, img};
        vk.vkGetImageMemoryRequirements2(V.dev, &ri, &r2);
        if (dr.requiresDedicatedAllocation) return VK_ERROR_FEATURE_NOT_PRESENT;
    }
    pthread_mutex_lock(&g_imu);
    int i = vkz_ref(&Z, key, klen);
    VkDeviceMemory dm = i >= 0 ? (VkDeviceMemory)(uintptr_t)Z.e[i].h : VK_NULL_HANDLE;
    uint64_t size = i >= 0 ? Z.e[i].size : mr->size;   // (a spare may be larger than the image)
    pthread_mutex_unlock(&g_imu);
    VkResult r;
    if (i < 0) {   // the key's first image: its allocation (callers hold vka_tex.c's table lock, so no other image of the key comes meanwhile)
        vksp_ent e = mr->size <= spare_cap_of(mr->size) ? spare_take(type, mr->size) : (vksp_ent){0};
        if (e.mem) { dm = (VkDeviceMemory)(uintptr_t)e.mem; size = e.size; }
        else {
            uint64_t t0 = now_ns();
            r = image_allocate(VK_NULL_HANDLE, type, mr->size, &dm);
            atomic_fetch_add_explicit(&g_ded_ns, now_ns() - t0, memory_order_relaxed);
            if (r) return r;
            atomic_fetch_add_explicit(&g_ded_n, 1, memory_order_relaxed); atomic_fetch_add_explicit(&g_ded_b, mr->size, memory_order_relaxed);
        }
        if ((r = vk.vkBindImageMemory(V.dev, img, dm, 0))) { vk.vkFreeMemory(V.dev, dm, NULL); return r; }
        pthread_mutex_lock(&g_imu); int k = vkz_add(&Z, key, klen, (uint64_t)(uintptr_t)dm, size); pthread_mutex_unlock(&g_imu);
        if (k < 0) { m->dm = dm; return VK_SUCCESS; }   // no room in the table: the allocation is this image's own (size 0: freed outside the stats)
        *fresh = 1;
    } else if ((r = vk.vkBindImageMemory(V.dev, img, dm, 0))) {
        // Completion may have retired every other image while the driver was binding this one.
        zero_release(&(vka_imem){.dm = dm, .size = size, .spare = type + 1});
        return r;
    }
    m->dm = dm; m->size = size; m->spare = type + 1; m->z = 1;
    return VK_SUCCESS;
}
uint64_t vka_imem_zbytes(void) { uint64_t b; pthread_mutex_lock(&g_imu); vkz_stats(&Z, NULL, NULL, &b, NULL); pthread_mutex_unlock(&g_imu); return b; }
uint64_t vka_imem_zbytes_nolock(void) { uint64_t b = 0; for (int i = 0; i < Z.n; i++) b += Z.e[i].size; return b; }   // (a log line's value, read without the lock)
void vka_imem_zowned(void) { pthread_mutex_lock(&g_imu); vkz_note_own(&Z); pthread_mutex_unlock(&g_imu); }

// Detach under g_imu, free outside it and count only completed frees.
static void block_release(iblock *b) {
    vk.vkFreeMemory(V.dev, b->dm, NULL);
    pthread_mutex_lock(&g_imu);
    if (b->draining == VKA_PACK_IDLE) S.idle += BLOCK;
    else if (b->draining) S.packed += BLOCK;
    S.returned += BLOCK;
    pthread_mutex_unlock(&g_imu);
    vke_fini(&b->free);
    free(b);
}
uint64_t vka_imem_returns(uint64_t *packed, uint64_t *idle) {
    pthread_mutex_lock(&g_imu);
    uint64_t returned = S.returned;
    if (packed) *packed = S.packed;
    if (idle) *idle = S.idle;
    pthread_mutex_unlock(&g_imu);
    return returned;
}

// Return a run under g_imu. The caller releases any detached block after unlocking.
static iblock *give_run(const vka_imem *m) {
    iblock *b = m->blk;
    int fr = vke_free(&b->free, (uint32_t)(m->off / UNIT), m->units);
    if (fr == -2) VRED_ONCE("image memory block: units %llu+%u given back twice or never given (left as they are)", (unsigned long long)(m->off / UNIT), m->units);
    else if (fr) { VRED_ONCE("image memory block: free extent list not grown, %u units lost to reuse until the block empties", m->units); b->free.used -= m->units; }   // still counted free: the block can be released
    if (fr != -2) { S.runs--; S.run_bytes -= m->units * UNIT; S.req_bytes -= m->size; b->runs--; }   // a bad free was never a run
    if (vke_empty(&b->free)) {   // freed unless it is the memory type's only empty block
        int empties = 0; for (iblock *x = g_blocks[b->type]; x; x = x->next) empties += vke_empty(&x->free);
        if (empties > 1) {
            for (iblock **p = &g_blocks[b->type]; *p; p = &(*p)->next) if (*p == b) { *p = b->next; break; }
            S.blocks--; S.freed++; return b;
        }
        b->draining = 0;   // reuse the one spare even if a move emptied it
    }
    return NULL;
}

// Try the entire block against the real extent lists before making any images.
// Keep a successful plan reserved, so a racing allocation cannot steal its holes.
// Seal the source until retirement. Earlier destinations have extra runs and fail
// the count check. A failed fit changes neither the layout nor its generation.
int vka_imem_plan(const vka_imem *const *src, vka_imem *dst, uint32_t runs) {
    iblock *b = src[0]->blk;
    pthread_mutex_lock(&g_imu);
    uint64_t generation = g_layout[b->type] + 1;
    if (b->draining || b->runs != runs || b->failed == generation) { pthread_mutex_unlock(&g_imu); return -1; }
    b->draining = 1;
    int kind = split_kind(b->kind);
    for (uint32_t i = 0; i < runs; i++) {
        const vka_imem *m = src[i];
        VkMemoryRequirements mr = {.size = m->size};
        if (place(b, b->type, kind, m->units, m->align_units, &mr, &dst[i])) continue;
        // Only nonempty destinations at least as full as b were eligible.
        while (i) give_run(&dst[--i]);
        b->draining = 0; b->failed = generation;
        pthread_mutex_unlock(&g_imu);
        return 0;
    }
    pthread_mutex_unlock(&g_imu);
    return 1;
}
void vka_imem_finish(const vka_imem *src, const vka_imem *dst, uint32_t runs, int commit) {
    iblock *b = src->blk, *gone = NULL;
    pthread_mutex_lock(&g_imu);
    if (commit) { b->draining = commit; g_layout[b->type]++; }
    else {
        // Another thread may have retired the destination's last other image.
        while (runs) {
            iblock *x = give_run(&dst[--runs]);
            if (x) { x->next = gone; gone = x; }
        }
        b->draining = 0; b->failed = g_layout[b->type] + 1;
    }
    pthread_mutex_unlock(&g_imu);
    while (gone) { iblock *x = gone; gone = x->next; block_release(x); }
}

// The memory back (after vkDestroyImage of the image bound to it, once the GPU is done with it)
void vka_imem_free(vka_imem *m) {
    if (!m->dm) return;
    if (m->z) {   // a zero-shared allocation: a spare again, or freed, with its last image
        zero_release(m);
        memset(m, 0, sizeof *m); return;
    }
    if (!m->blk) {
        dedicated_free(m);
        memset(m, 0, sizeof *m); return;
    }
    iblock *b = m->blk, *gone = NULL;
    pthread_mutex_lock(&g_imu);
    g_layout[b->type]++;
    gone = give_run(m);
    pthread_mutex_unlock(&g_imu);
    if (gone) block_release(gone);
    memset(m, 0, sizeof *m);
}

// For the stats line: the blocks, the bytes the images in them take, what rounding to units and the blocks' free space leave unused, the dedicated allocations
void vka_imem_stats(char *o, size_t n) {
    pthread_mutex_lock(&g_imu);
    uint64_t lo = 0, lo_img = 0;   // blocks under a quarter used, and the images that keep them
    for (int t = 0; t < VK_MAX_MEMORY_TYPES; t++) for (iblock *b = g_blocks[t]; b; b = b->next) if ((uint64_t)b->free.used * 4 < b->free.units) lo++, lo_img += b->runs;
    snprintf(o, n, "image memory: %llu blocks (%.0f MiB, %llu freed), used %.1f MiB by %llu images (wasted %.2f MiB rounding to units, %.1f MiB free in blocks), %llu dedicated (%.0f MiB)",
             (unsigned long long)S.blocks, S.blocks * (double)BLOCK / 1048576.0, (unsigned long long)S.freed, S.req_bytes / 1048576.0, (unsigned long long)S.runs,
             (S.run_bytes - S.req_bytes) / 1048576.0, (S.blocks * (double)BLOCK - S.run_bytes) / 1048576.0, (unsigned long long)S.ded, S.ded_bytes / 1048576.0);
    { size_t l = strlen(o); snprintf(o + l, n - l, "; blocks of %llu MiB, %llu under a quarter used (%llu images in them), %s", (unsigned long long)(BLOCK >> 20),
                                     (unsigned long long)lo, (unsigned long long)lo_img, VKA_ENV("DM_VK_IMGMEM_FIT", 1) ? "fullest first" : "newest first"); }
    if (split_kind(0) >= 0) { uint64_t nb[2] = {0}, ub[2] = {0};
        for (int t = 0; t < VK_MAX_MEMORY_TYPES; t++) for (iblock *b = g_blocks[t]; b; b = b->next) if (!vke_empty(&b->free)) nb[b->kind > 0]++, ub[b->kind > 0] += (uint64_t)b->free.used * UNIT;
        size_t l = strlen(o); snprintf(o + l, n - l, "; apart: %llu texture blocks (%.0f MiB used), %llu target blocks (%.0f)", (unsigned long long)nb[0], ub[0] / 1048576.0, (unsigned long long)nb[1], ub[1] / 1048576.0); }
    if (g_sps.n || g_sps_hit || g_sps_miss) { size_t l = strlen(o); snprintf(o + l, n - l, "; small spares: %d (%.0f MiB), %llu taken (%.0f MiB), %llu misses, %llu of them put into blocks (%.0f MiB)", g_sps.n, g_sps.bytes / 1048576.0, (unsigned long long)g_sps_hit, g_sps_hit_b / 1048576.0, (unsigned long long)g_sps_miss, (unsigned long long)S.holes, S.hole_bytes / 1048576.0); }
    if (g_sp.n || g_sp_hit) { size_t l = strlen(o); snprintf(o + l, n - l, "; %d spare (%.0f MiB), spares taken %llu times (%.0f MiB)", g_sp.n, g_sp.bytes / 1048576.0, (unsigned long long)g_sp_hit, g_sp_hit_b / 1048576.0); }
    uint64_t own = vka_imem_own_bytes();
    if (own) { size_t l = strlen(o); snprintf(o + l, n - l, "; %.0f MiB in the app's own pages", own / 1048576.0); }
    if (S.ahead) { size_t l = strlen(o); snprintf(o + l, n - l, "; %llu blocks made ahead", (unsigned long long)S.ahead); }
    if (S.fail) { size_t l = strlen(o); snprintf(o + l, n - l, "; %llu block allocations failed (those images dedicated)", (unsigned long long)S.fail); }
    if (Z.made) { uint64_t zi, za, zb, zs; vkz_stats(&Z, &zi, &za, &zb, &zs); size_t l = strlen(o);
        snprintf(o + l, n - l, "; zero-shared: %llu images in %llu allocations (%.0f MiB, %.0f MiB saved), %llu made their own", (unsigned long long)zi, (unsigned long long)za, zb / 1048576.0, zs / 1048576.0, (unsigned long long)Z.owned); }
    pthread_mutex_unlock(&g_imu);
}
static int ready_drop(void) {   // frees the empty blocks
    iblock *gone = NULL; int n = 0;
    pthread_mutex_lock(&g_imu);
    g_ready_after = now_ns() + READY_PAUSE_NS;
    for (int t = 0; t < VK_MAX_MEMORY_TYPES; t++) for (iblock **p = &g_blocks[t]; *p;) {
        iblock *b = *p;
        if (!vke_empty(&b->free)) { p = &b->next; continue; }
        *p = b->next; b->next = gone; gone = b; S.blocks--; S.freed++; n++;
    }
    pthread_mutex_unlock(&g_imu);
    while (gone) { iblock *b = gone; gone = b->next; block_release(b); }
    return n;
}
// The block an image's memory is in (vka_tex.c's block drain): its images, the bytes they use and leave free, its memory type, and whether the type keeps another empty block
// (spare 1: emptied, this one is freed; 0: it would be the type's kept empty block, vka_imem_free). 0 = not in a block (dedicated, zero-shared, no memory)
int vka_imem_blk_info(const vka_imem *m, vka_imem_blkinfo *o) {
    memset(o, 0, sizeof *o);
    if (!m->blk || m->z) return 0;
    pthread_mutex_lock(&g_imu);
    const iblock *b = m->blk;
    o->runs = b->runs; o->type = b->type; o->used = (uint64_t)b->free.used * UNIT; o->room = (uint64_t)(b->free.units - b->free.used) * UNIT;
    for (const iblock *x = g_blocks[b->type]; x && !o->spare; x = x->next) o->spare = x != b && vke_empty(&x->free);
    pthread_mutex_unlock(&g_imu);
    return 1;
}
uint64_t vka_imem_slack(void) { pthread_mutex_lock(&g_imu); uint64_t s = S.blocks * BLOCK - S.run_bytes; pthread_mutex_unlock(&g_imu); return s; }   // the blocks' free space
static uint64_t cache_bytes_locked(uint64_t block, uint64_t *slack, uint64_t *spares) {
    uint64_t blocks = S.blocks * block, zero;
    vkz_stats(&Z, NULL, NULL, &zero, NULL);
    uint64_t spare = spare_bytes_locked(NULL);
    uint64_t bytes = blocks + S.ded_bytes + zero + spare;
    *slack = blocks - S.run_bytes + spare;
    if (spares) *spares = spare;
    return bytes;
}
uint64_t vka_imem_cache_bytes(uint64_t *slack, uint64_t *spares) {
    pthread_mutex_lock(&g_imu);
    uint64_t bytes = cache_bytes_locked(BLOCK, slack, spares);
    pthread_mutex_unlock(&g_imu);
    return bytes;
}
// Only the launcher's memory worker samples these. Before device selection
// BLOCK would freeze the default block size using uninitialised device limits.
void nxhost_vk_memory_owners(char *buf, int n) {
    int64_t cache = -1, holes = -1, spares = -1;
    if (!pthread_mutex_trylock(&g_imu)) {
        uint64_t slack, spare;
        cache = cache_bytes_locked(__atomic_load_n(&g_block, __ATOMIC_RELAXED), &slack, &spare);
        holes = slack - spare;
        spares = spare;
        pthread_mutex_unlock(&g_imu);
    }
    char a[24], b[24], c[24], d[24], e[24], f[24];
    snprintf(buf, n, " vkMiB placed=%s scratch=%s tiles=%s cache=%s holes=%s spare=%s",
             vkrs_amount(a, vka_mem_placed_nolock(), ""), vkrs_amount(b, vka_scratch_bytes(NULL), ""),
             vkrs_amount(c, vks_bytes_nolock(), ""), vkrs_amount(d, cache, ""),
             vkrs_amount(e, holes, ""), vkrs_amount(f, spares, ""));
}
uint64_t vka_imem_allocations(void) {
    pthread_mutex_lock(&g_imu);
    uint64_t spares;
    spare_bytes_locked(&spares);
    uint64_t c = S.blocks + S.ded + (uint64_t)Z.n + spares;
    pthread_mutex_unlock(&g_imu);
    return c;
}
#endif

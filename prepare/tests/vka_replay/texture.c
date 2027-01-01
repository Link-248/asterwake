// Include the entire unit to exercise its private state transitions as well
// as its public entry points. The device, memory pools and clock belong to the test.
#include "fixture.h"
#ifdef __APPLE__
#define RUSAGE_THREAD RUSAGE_SELF
#endif
static int dirty_upload;
#undef DM_GAME_TEX_DIRTY_UPLOAD
#define DM_GAME_TEX_DIRTY_UPLOAD dirty_upload
#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>
static int available_mb = 1200;
static int total_mb = 8192, meminfo_reads;
static const char *proc_status;
static FILE *proc_fopen(const char *path, const char *mode) {
    if (!strstr(path, "/sys/class/kgsl/")) return fopen(path, mode);
    if (!proc_status) return NULL;
    FILE *f = tmpfile();
    assert(f && fputs("0\n", f) >= 0);
    rewind(f);
    return f;
}
static int proc_open(const char *path, int flags, ...) {
    int status = !strcmp(path, "/proc/self/status") && proc_status;
    if (!status && strcmp(path, "/proc/meminfo")) return -1;
    int fd[2];
    assert(!pipe(fd));
    if (status) assert(dprintf(fd[1], "%s", proc_status) > 0);
    else {
        meminfo_reads++;
        assert(dprintf(fd[1], "MemTotal: %d kB\nMemAvailable:", total_mb * 1024) > 0);
        if (available_mb >= 0) assert(dprintf(fd[1], " %d kB\n", available_mb * 1024) > 0);
    }
    close(fd[1]);
    return fd[0];
}
#include "gpu/nvn_deswizzle.h"
static _Atomic int visits[8];
static int fail_rows;
static vka_img *array_cur;
static int layer_rows(const nvn_texdesc *, uint32_t, uint32_t, const uint8_t *, uint8_t *, size_t, uint32_t, uint32_t);
static int layer_block_rows(const nvn_texdesc *, uint32_t);
static int upload_rows(const nvn_texdesc *desc, unsigned level, unsigned layer, const void *source,
                       void *dest, size_t pitch, uint32_t y0, uint32_t y1) {
    if (array_cur) return layer_rows(desc, level, layer, source, dest, pitch, y0, y1);
    if (desc) return nvn_deswizzle_rows(desc, level, layer, source, dest, pitch, y0, y1) || fail_rows;
    assert(y0 < 8);
    visits[y0]++;
    return 0;
}
#define nvn_deswizzle_rows upload_rows
// Count only reads of the selected guest allocation. The race case changes
// its first byte just after that word has been copied into the hash.
static uintptr_t watch_lo, watch_hi, dirty_at;
static size_t hashed, block_size;
static int hash_race, protect_race, protections, uses;
static uint64_t generation = 1;
static void wrote(uintptr_t p) {
    dirty_at = p & ~(block_size - 1);
    generation++;
}
static void *watch_copy(void *dest, const void *source, size_t n) {
    void *out = memcpy(dest, source, n);
    uintptr_t a = (uintptr_t)source;
    if (a >= watch_lo && a < watch_hi) {
        hashed += n;
        if (hash_race && a == watch_lo) {
            (*(uint8_t *)watch_lo)++;
            wrote(watch_lo);
        }
    }
    return out;
}
#undef memcpy
#define memcpy watch_copy
#define open proc_open
#define fopen proc_fopen
static int fail_room_allocation, fail_nth_growth;
static void *grow(void *old, size_t n) {
    if (fail_room_allocation || (fail_nth_growth && !--fail_nth_growth)) return NULL;
    return realloc(old, n);
}
#define realloc grow
static int count_scratch;
static size_t scratch_bytes;
static size_t refuse_scratch;
static void *track_scratch(size_t n) {
    if (refuse_scratch && n == refuse_scratch) return NULL;
    if (count_scratch) {
        scratch_bytes += n;
        if (n > (16u << 20)) return NULL;
    }
    return malloc(n);
}
#define malloc track_scratch
static int refuse_image;
#define calloc(n, size) (refuse_image && (size) == sizeof(vka_img) ? NULL : calloc(n, size))
// The renderer passes const image pointers to two cache helpers.
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wincompatible-pointer-types-discards-qualifiers"
static int renderer_errors;
#undef VRED
#define VRED(...) (void)(renderer_errors++)
static _Thread_local unsigned walks;
static uint64_t counted_offset(const nvn_texdesc *d, unsigned level) {
    walks++;
    return nvn_tex_level_offset(d, level);
}
#define nvn_tex_level_offset counted_offset
static int no_reservation;
#define mmap(...) (no_reservation ? MAP_FAILED : mmap(__VA_ARGS__))
#include "vulkan/vka_tex.c"
#include "vulkan/vka_texfmt.c"
#include "vulkan/vka_texgw.c"
#define nvn_deswizzle_block_rows(d,l) (array_cur ? layer_block_rows(d,l) : nvn_deswizzle_block_rows(d,l))
#define nvn_deswizzle(d,l,k,s,p,w) (array_cur ? layer_rows(d,l,k,s,p,w,0,layer_block_rows(d,l)) : nvn_deswizzle(d,l,k,s,p,w))
#include "vulkan/vka_texup.c"
#undef nvn_deswizzle
#undef nvn_deswizzle_block_rows
#include "vulkan/vka_texsparse.c"
#undef nvn_tex_level_offset
#include "vulkan/vka_texmem.c"
#include "vulkan/vka_texover.c"
#include "vulkan/vka_texdrawn.c"
#include "view_host.inc"
#define image_view record_view
#include "vulkan/vka_texpool.c"
#undef image_view
#define grid_bound(im) (inspect_views ? (void)(grid_image = (im)) : grid_bound(im))
#include "vulkan/vka_texdraw.c"
#undef grid_bound
#include "vulkan/vka_texkeep.c"
#include "vulkan/vka_texread.c"
#include "vulkan/vka_texgrid.c"
#pragma clang diagnostic pop
#undef malloc
#undef calloc
#undef realloc
#undef open
#undef fopen
#undef memcpy
#undef nvn_deswizzle_rows
#undef mmap

// The texture cache also has a private type called rc_stats.
#define rc_stats replay_rc_stats
#include "vulkan/vka_copy.c"
#undef rc_stats
qstate S;
VkCommandBuffer g_cb;
uint64_t g_frame, g_n_sub, g_stat_ops, g_n_pclear;
int g_rcl;

static int nvn2, flushed, test_dirty, tracked = 1, unmapped;
static uint64_t frame = 42, fence = 100, test_time = 20;
static uint64_t physical, split, finish_on_read;
static const uint64_t alias = 0x810ffc;
static int runs, copies, reading_uniforms;
static uint8_t *landing;
static uint64_t done, pool_generation = 1;
static int done_queries;
uint64_t vka_done(void) {
    if (landing) { memcpy(landing, &g_gw[0].value, 4); landing = NULL; done = 2; }
    done_queries++;
    return done;
}
size_t nvn_dirty_block_bytes(void) { return block_size; }
uint64_t nvn_dirty_now(void) { return generation; }
int nvn_dirty_since_span(const void *span, const void *p, size_t len, uint64_t stamp) { return nvn_dirty_since(p, len, stamp); }
static int log_buffers, enable_logs, map_buffers, enable_maps;
int vka_static(VkDeviceSize n, VkDeviceSize align, vka_span *out) {
    if (enable_maps) {
        assert(n == DMSH_GMEM_MAP_ENTRIES * DMSH_GMEM_MAP_ENTRY && map_buffers < 4);
        out->ptr = malloc(n);
        assert(out->ptr);
        out->buf = (VkBuffer)(uintptr_t)(2 + map_buffers++);   // scratch has handle 1
        return 1;
    }
    if (!enable_logs) return 0;
    assert(n == VKA_GML_BYTES);
    out->ptr = calloc(1, n);
    assert(out->ptr);
    out->buf = (VkBuffer)out->ptr;
    log_buffers++;
    return 1;
}
uint64_t vka_frame(void) { return frame; }
static unsigned fence_calls;
uint64_t vka_rp_fence(void) { fence_calls++; return fence; }
static unsigned test_pool_flags;
static int sparse_device, dense_pool, transient, reserved;
static VkDeviceSize actual = 65536;
int dm_sdk_ounce(void) { return nvn2; }
uint64_t now_ns(void) { return test_time; }
uint64_t vka_mem_placed_nolock(void) { return 0; }
uint64_t vka_fileback_bytes(void) { return 0; }
void vka_scratch_pressure(int pressed, uint64_t quiet_frame) {}
uint64_t vka_fp_host(const char *who) { return 0; }
void nvn_dirty_protect(const void *p, size_t len) { protections++; if (protect_race) generation++; }
static uintptr_t gap_start;
static size_t gap_bytes, row_bytes;
uint64_t dm_guest_unmapped(uintptr_t addr, size_t len) {
    return unmapped || (gap_start && addr < gap_start + getpagesize() && addr + len > gap_start);
}
static const void *published_range;
static VkImageView buffer_view;
VkImageView vka_tbuf_pool_view(int id, VkCommandBuffer cb, uint64_t prep, uint64_t last_read) { (void)id; (void)cb; (void)prep; (void)last_read; return buffer_view; }
int vka_tbuf_is_direct(int id) { return 0; }
int vka_tbuf_direct_on(void) { return 0; }
uint32_t vka_tbuf_list_word(int id) { return VKA_NO_LIST; }
int vka_tbuf_direct_moved(int *ids, int max) { return 0; }
int nvn_flushed(const void *p, uint64_t size) { return flushed || (published_range && p == published_range); }
static uint64_t finalized, placed = UINT64_MAX, guest_base;
static int pool_checks, reads;
static vka_img *reregister;
uint64_t nvn_pool_fin(void) { return finalized; }
uint64_t nvn_pool_live(const void *pool, unsigned *flags, int *sparse) {
    pool_checks++;
    // Simulate re-registration while write_tex has dropped the lock to take a view.
    if (reregister && reregister->holds) g_tdflag[1] = 1;
    if (flags) *flags = test_pool_flags;
    if (sparse) *sparse = sparse_device && !dense_pool;
    return pool_generation;
}
const void *nvn_dirty_span(const void *p, size_t size) { return tracked ? p : NULL; }
static int track_writes;
int nvn_dirty_since(const void *addr, size_t len, uint64_t stamp) {
    if (watch_hi) {
        uintptr_t a = (uintptr_t)addr;
        return generation > stamp && a < dirty_at + block_size && dirty_at < a + len;
    }
    return track_writes ? generation > stamp : test_dirty;
}
uint64_t dm_guest_read_mapped(void *dst, uintptr_t addr, size_t len) {
    reads++;
    if (gap_start && !dm_guest_unmapped(addr, len)) gap_bytes += len;
    if (gap_start && dm_guest_unmapped(addr, len)) {
        size_t first = addr < gap_start ? gap_start - addr : 0;
        uintptr_t next = gap_start + getpagesize();
        size_t last = addr + len > next ? addr + len - next : 0;
        memcpy(dst, (const void *)addr, first);
        memset((uint8_t *)dst + first, 0, len - first - last);
        if (last) memcpy((uint8_t *)dst + len - last, (const void *)next, last);
        gap_bytes += first + last;
        return 1;
    }
    if (finish_on_read) { done = finish_on_read; finish_on_read = 0; }
    if (unmapped || addr + len > placed) { memset(dst, 0, len); return (len + 4095) / 4096; }
    memcpy(dst, (const void *)addr, len);
    return 0;
}
static void barrier(VkCommandBuffer cb, VkPipelineStageFlags src, VkPipelineStageFlags dst,
                    VkDependencyFlags flags, uint32_t n, const VkMemoryBarrier *mem,
                    uint32_t nb, const VkBufferMemoryBarrier *buf,
                    uint32_t ni, const VkImageMemoryBarrier *img) {
    assert(cb && (n || nb || ni));
}
static VkResult format_dense(VkPhysicalDevice pd, VkFormat fmt, VkImageType type,
                             VkImageTiling tiling, VkImageUsageFlags usage,
                             VkImageCreateFlags flags, VkImageFormatProperties *out) {
    *out = (VkImageFormatProperties){
        .maxResourceSize = UINT64_MAX, .maxArrayLayers = 256, .maxMipLevels = 16,
        .maxExtent = {16384, 16384, 1}, .sampleCounts = VK_SAMPLE_COUNT_1_BIT,
    };
    return VK_SUCCESS;
}
#include "recording.inc"
#include "vulkan/vka_draw_parts.h"
#undef vka_walk
#undef SKIP
#include "arrays.inc"
#include "texture_host.inc"
#include "cpu.inc"
#include "wide.inc"
#include "history.inc"
#include "mip.inc"
#include "sampling.inc"
#include "edges.inc"
#include "slots.inc"
#include "publish.inc"
#include "room.inc"
#include "refresh.inc"
#include "paired.inc"
#include "paint.inc"
#include "sparse.inc"
#include "copies.inc"
#include "retry.inc"
#include "readback.inc"
#include "views.inc"
#include "integer.inc"
#include "uniforms.inc"
#include "rotating.inc"
#include "raw.inc"
#include "partial.inc"

int main(int argc, char **argv) {
    assert(argc >= 2);
    vk.vkCmdPipelineBarrier = barrier;
    vk.vkGetPhysicalDeviceFormatProperties = format_properties;
    vk.vkGetPhysicalDeviceImageFormatProperties = format_dense;
    if (!strcmp(argv[1], "storage")) { assert(argc == 3); storage_test(atoi(argv[2])); }
    else if (!strcmp(argv[1], "sparse_policy")) sparse_policy();
    else if (!strcmp(argv[1], "region_order")) region_order();
    else if (!strcmp(argv[1], "partial")) partial_pages(argc > 2);
    else if (!strcmp(argv[1], "restore")) restore_cpu(argv[2]);
    else if (!strcmp(argv[1], "raw")) raw_logs();
    else if (!strcmp(argv[1], "kept_maps")) kept_maps();
    else if (!strcmp(argv[1], "views")) views();
    else if (!strcmp(argv[1], "flush")) flush_test();
    else if (!strcmp(argv[1], "wide")) { assert(argc == 3); wide_test(argv[2]); }
    else if (!strcmp(argv[1], "saver_returns")) saver_returns();
    else if (!strcmp(argv[1], "memory_note")) { assert(argc == 4); memory_note(argv[2], argv[3]); }
    else if (!strcmp(argv[1], "live_saver")) live_saver(argc > 2);
    else if (!strcmp(argv[1], "atlas_load")) atlas_load();
    else if (!strcmp(argv[1], "parked_slot")) parked_slot();
    else if (!strcmp(argv[1], "gpu_regret")) gpu_regret();
    else if (!strcmp(argv[1], "keep_windows")) keep_windows();
    else if (!strcmp(argv[1], "automatic_detail")) automatic_detail();
    else if (!strcmp(argv[1], "loading_detail")) loading_detail();
    else if (!strcmp(argv[1], "saver_detail")) saver_detail();
    else if (!strcmp(argv[1], "batch_claims")) batch_claims();
    else if (!strcmp(argv[1], "mip_bitmap")) mip_bitmap();
    else if (!strcmp(argv[1], "restore_current")) restore_current();
    else if (!strcmp(argv[1], "sampler_startup")) sampler_startup(atoi(argv[2]));
    else if (!strcmp(argv[1], "dirty_edges")) dirty_edges();
    else if (!strcmp(argv[1], "late_skip_matrix")) late_skip_matrix();
    else if (!strcmp(argv[1], "mip_exclusive")) mip_exclusive();
    else if (!strcmp(argv[1], "park_contents")) park_contents();
    else if (!strcmp(argv[1], "placed_update")) placed_update();
    else if (!strcmp(argv[1], "later_space")) { extern void later_space(int); later_space(atoi(argv[2])); }
    else if (!strcmp(argv[1], "screen_reuse")) screen_reuse(argc > 2 ? atoi(argv[2]) : 0);
    else if (!strcmp(argv[1], "buffer_log")) buffer_log();
    else if (!strcmp(argv[1], "buffer_expired")) buffer_expired(atoi(argv[2]));
    else if (!strcmp(argv[1], "pending_ids")) pending_ids();
    else if (!strcmp(argv[1], "replace_slot")) replace_slot(argv[2]);
    else if (!strcmp(argv[1], "destroyed_slots")) destroyed_slots();
    else if (!strcmp(argv[1], "bound_alias")) bound_alias();
    else if (!strcmp(argv[1], "publish_draw")) publish_draw();
    else if (!strcmp(argv[1], "mip_copy")) mip_copy();
    else if (!strcmp(argv[1], "refresh_views")) refresh_views(atoi(argv[2]), argc > 3);
    else if (!strcmp(argv[1], "soft_copy")) soft_copy();
    else if (!strcmp(argv[1], "soft_cpu")) soft_cpu();
    else if (!strcmp(argv[1], "soft_arrays")) soft_arrays();
    else if (!strcmp(argv[1], "region_writes")) region_writes();
    else if (!strcmp(argv[1], "reject_published")) reject_published();
    else if (!strcmp(argv[1], "sparse_usage")) sparse_usage();
    else if (!strcmp(argv[1], "load_staging")) load_staging();
    else if (!strcmp(argv[1], "sparse_floor")) sparse_floor();
    else if (!strcmp(argv[1], "pooled_views")) pooled_views(argv[2]);
    else if (!strcmp(argv[1], "image_room")) image_room(argv[2]);
    else if (!strcmp(argv[1], "sparse_retry")) sparse_retry(atoi(argv[2]));
    else if (!strcmp(argv[1], "volume")) sparse_volume();
    else if (!strcmp(argv[1], "linear_read")) linear_read();
    else if (!strcmp(argv[1], "sparse_read")) sparse_read();
    else if (!strcmp(argv[1], "paired")) paired();
    else if (!strcmp(argv[1], "repeated_colour")) colour_targets(draw_repeated_colour);
    else if (!strcmp(argv[1], "clear_order")) colour_targets(draw_clear_order);
    else if (!strcmp(argv[1], "sample_then_clear")) colour_targets(sample_then_clear);
    else if (!strcmp(argv[1], "takeover")) takeover(atoi(argv[2]));
    else if (!strcmp(argv[1], "layers")) layers();
    else if (!strcmp(argv[1], "rotating")) rotating(argc > 2);
    else if (!strcmp(argv[1], "integer_views")) integer_views();
    else if (!strcmp(argv[1], "uniforms")) uniforms(argv[2]);
    else abort();
}

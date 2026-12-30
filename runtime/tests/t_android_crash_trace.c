// Drive the production trace with deterministic timestamp availability and queue returns.
// A reused query, an unavailable marker and an error with garbage output must never be
// reported as a completed pass. No device or Android runtime required.
#include <assert.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <vulkan/vulkan_core.h>

enum { NSLOT = 2 };
static struct { VkPhysicalDevice pd; VkDevice dev; } V;
static struct { PFN_vkGetPhysicalDeviceFeatures2 vkGetPhysicalDeviceFeatures2; PFN_vkGetDeviceProcAddr vkGetDeviceProcAddr; } vk;
static struct { PFN_vkCreateQueryPool create; PFN_vkCmdWriteTimestamp write; PFN_vkGetQueryPoolResults get; } qf;
static struct { uint64_t serial; } S;
static int g_ts_ok = 1, g_job_frame_set = 1, g_nx;
static unsigned g_slot_i = 1;
static uint64_t g_job_frame = 12, g_frame = 13, g_n_sub = 8;
static VkCommandBuffer g_cb;
static int lost, queries, writes, resets;
static char logbuf[4096];
static void logline(const char *fmt, ...) {
    size_t used = strlen(logbuf); va_list ap; va_start(ap, fmt);
    vsnprintf(logbuf + used, sizeof logbuf - used, fmt, ap); va_end(ap);
    strncat(logbuf, "\n", sizeof logbuf - strlen(logbuf) - 1);
}
#define VRED logline
#define VLOG logline
#define pthread_setname_np(thread, name) ((void)0)
static int vka_hung(void) { return lost; }
static void vka_device_lost(const char *why) { (void)why; lost = 1; }
static int crash_requested(void) { return 0; }
static int vka_enc_call(void (*fn)(const void *), const void *data, size_t n) { (void)fn; (void)data; (void)n; return 0; }
#define VKA_EXEC_PARTS_H
#define __ANDROID__ 1
#include "vulkan/vka_crashtrace.c"
#undef __ANDROID__

static uint64_t available[CR_N * NSLOT];
static VkResult query_result = VK_NOT_READY;
static VKAPI_ATTR VkResult VKAPI_CALL get(VkDevice dev, VkQueryPool pool, uint32_t q, uint32_t n,
                                         size_t size, void *data, VkDeviceSize stride, VkQueryResultFlags flags) {
    (void)dev; (void)pool; assert(!lost && size >= n * stride && (flags & VK_QUERY_RESULT_WITH_AVAILABILITY_BIT));
    queries++;
    for (unsigned i = 0; i < n; i++) {
        uint64_t *out = (void *)((char *)data + i * stride);
        out[0] = 0; out[1] = query_result == VK_ERROR_DEVICE_LOST ? UINT64_MAX : available[q + i];
    }
    return query_result;
}
static VKAPI_ATTR void VKAPI_CALL write_mark(VkCommandBuffer cb, VkPipelineStageFlagBits stage, VkQueryPool pool, uint32_t q) {
    (void)pool; assert(cb == g_cb && stage == VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT && !available[q]); writes++;
}
static VKAPI_ATTR void VKAPI_CALL reset(VkDevice dev, VkQueryPool pool, uint32_t q, uint32_t n) {
    (void)dev; (void)pool; memset(available + q, 0, n * sizeof *available); resets++;
}
int main(void) {
    crash_begin(0); assert(!vka_crash_active && !cr_slots);  // normal startup
    cr_slots = calloc(NSLOT, sizeof *cr_slots); assert(cr_slots);
    for (int i = 0; i < NSLOT; i++) pthread_mutex_init(&cr_slots[i].reader, NULL);
    cr_reset = reset; qf.get = get; qf.write = write_mark; vka_crash_active = 1;
    crash_begin(0); assert(resets == 1);
    g_cb = (VkCommandBuffer)(uintptr_t)1;
    vka_crash_mark("render", 45, 9, 0xab, 0xcd);
    assert(cr_sample(0) == VK_SUCCESS && !queries); // recorded work is never polled
    vka_crash_submit(g_cb, VK_SUCCESS, 1); available[0] = 1;
    assert(cr_sample(0) == VK_SUCCESS && cr_last.id == 1); // GPU finished during vkQueueSubmit
    vka_crash_submit(g_cb, VK_SUCCESS, 0);
    crash_begin(0); assert(resets == 2 && !available[0] && cr_last.pass == 45);
    vka_crash_mark("compute", 0, 0, 0x123, 0);
    vka_crash_submit(g_cb, VK_SUCCESS, 1); vka_crash_submit(g_cb, VK_SUCCESS, 0);
    assert(cr_sample(0) == VK_NOT_READY && cr_last.id == 1); // previous generation was reset
    crash_begin(0); assert(resets == 2 && !cr_record); // pending query stays intact
    vka_crash_mark("render", 46, 1, 9, 0); assert(cr_dropped == 1);
    g_slot_i = 2; g_cb = (VkCommandBuffer)(uintptr_t)2; crash_begin(1);
    vka_crash_mark("compute", 0, 0, 0x124, 0); vka_crash_submit(g_cb, VK_SUCCESS, 1);
    vka_crash_submit(g_cb, VK_ERROR_DEVICE_LOST, 0); assert(cr_stop);
    int before = queries; crash_report();
    assert(queries == before && strstr(logbuf, "last GPU-confirmed #1 frame 12"));
    assert(strstr(logbuf, "submitted, completion unobserved #2") && strstr(logbuf, "submit failed, acceptance unknown #3"));
    assert(strstr(logbuf, "0000000000000124") && writes == 3);
    cr_stop = 0; query_result = VK_ERROR_DEVICE_LOST;
    VkResult r = cr_sample(0); assert(r == VK_ERROR_DEVICE_LOST && cr_last.id == 1);
    cr_error(r); before = queries;
    assert(cr_sample(0) == VK_SUCCESS && queries == before);
    free(cr_slots);
    puts("Android GPU crash trace passed");
}

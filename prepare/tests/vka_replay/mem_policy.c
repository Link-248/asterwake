#include "memory_host.h"
int plat_maps_count(int *max);
void plat_mem_name_guest(void *p, size_t n);
#include "vka_mem_parts.h"

static int pressed, saver, step = -1, calls, queries;
static uint64_t now = 1;
static char msg[512];
static struct mallinfo heap;
#undef VKA_ENV
#undef VLOGQ
#define VKA_ENV(k,d) (!strcmp(k, "DM_VK_RAM_SAVER") ? saver : step < 0 ? (d) : step)
#define VLOGQ(g,...) snprintf(msg, sizeof msg, __VA_ARGS__)
#define vka_strong_pressed() pressed
#define mono_ns() now
#define M_PURGE 42
#define mallinfo() (++queries, heap)
static int mallopt(int op, int v) { assert(op == M_PURGE && !v); return ++calls; }
#define vkrs_status(a,w) (*(a) = (100 - calls) * VKTL_MIB, *(w) = 50 * VKTL_MIB, 1)
#include "vka_memmaps.c"

static void pressure(void) {
    heap.fordblks = 77 * VKTL_MIB;
    saver = 2; heap_pressure(); pressed = 1; saver = 1; heap_pressure();
    saver = 2; step = 0; heap_pressure(); assert(!queries && !calls);
    step = -1; heap.fordblks = 64 * VKTL_MIB - 1;
    heap_pressure(); assert(queries == 1 && !calls);
    heap.fordblks++; heap_pressure(); assert(calls == 1 && strstr(msg, "100.0 -> 99.0"));
    heap.fordblks = 175 * VKTL_MIB; now += 29999999999ull;
    heap_pressure(); assert(calls == 1);
    now++; heap_pressure(); assert(calls == 2);
    now += 60000000000ull; heap_pressure(); assert(calls == 2);   // same free memory
    heap.fordblks = 5 * VKTL_MIB; heap_pressure();
    heap.fordblks += 64 * VKTL_MIB - 1; heap_pressure(); assert(calls == 2);
    heap.fordblks++; heap_pressure(); assert(calls == 3);
    step = 32; now += 30000000000ull;
    heap.fordblks += 32 * VKTL_MIB; heap_pressure(); assert(calls == 4);
}

#undef VKA_ENV
#define VKA_ENV(k,d) (d)
#include "vka_memfile.c"
static unsigned reads;
static int fail;
int plat_mem_read(uint64_t p, void *dst, size_t bytes) {
    reads++;
    if (fail) return -1;
    memcpy(dst, (const void *)p, bytes);
    return 0;
}
int main(int argc, char **argv) {
    if (argc > 1) { pressure(); return 0; }
    static unsigned char src[GRID_CPU_BYTES], dst[GRID_CPU_BYTES];
    unsetenv("DM_MEM_FILEBACK_FRESH");
    unsetenv("DM_VK_GRID_TRACE");
    assert(dm_gfx_guest_memcpy() == (void *)fresh_memcpy);
    setenv("DM_VK_GRID_TRACE", "0", 1);
    assert(dm_gfx_guest_memcpy() == (void *)fresh_memcpy);
    setenv("DM_VK_GRID_TRACE", "2", 1);
    assert(dm_gfx_guest_memcpy() == (void *)grid_cpu_memcpy);
    src[sizeof src-1] = 73;
    grid_cpu_memcpy(dst, src, sizeof src-1);
    assert(!reads && !dst[sizeof dst-1]);
    grid_cpu_memcpy(dst, src, sizeof src);
    assert(reads == 2 && !memcmp(src, dst, sizeof src));
    fail = 1;
    src[0] = 94;
    grid_cpu_memcpy(dst, src, sizeof src);
    assert(reads == 4 && !memcmp(src, dst, sizeof src));
    assert(grid_cpu_sample(src).nz == -1);
    setenv("DM_MEM_FILEBACK_FRESH", "0", 1);
    assert(!dm_gfx_guest_memcpy());
}

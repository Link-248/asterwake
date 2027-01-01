#pragma once
// The memory dispatcher owns the map and the heap. Its permission changes and
// transfer memory loans both split the ranges that QueryMemory can return.
// SetMemoryPermission changes only QueryMemory's account of the heap. Host access and the protections of borrowed pages stay as they are.
// Under g_map_lock, keep just the addresses where the answer changes, in order. Before the first change and after the last the heap is RW.
enum { MEM_STATE = 0xD401, MEM_RESOURCE = 0xCE01 };   // svc::ResultInvalidCurrentMemory, ResultOutOfResource
typedef struct { uint64_t addr; uint32_t perm; } heap_change;
static heap_change *g_heap_changes;
static size_t g_heap_count, g_heap_capacity;
static size_t heap_after(uint64_t addr) {
    size_t l = 0, r = g_heap_count;
    while (l < r) {
        size_t m = (l + r) / 2;
        if (g_heap_changes[m].addr <= addr) l = m + 1; else r = m;
    }
    return l;
}
static uint32_t heap_change_perm(uint64_t lo, uint64_t hi, uint32_t perm) {
    // Replace all changes in [lo, hi], putting back an edge only where the new answer differs from the neighbour.
    size_t i = heap_after(lo - 1), j = heap_after(hi);
    uint32_t left = i ? g_heap_changes[i - 1].perm : 3, right = j ? g_heap_changes[j - 1].perm : 3;
    size_t tail = i + (left != perm) + (right != perm), n = tail + (g_heap_count - j);
    if (!n) {
        free(g_heap_changes); g_heap_changes = NULL; g_heap_count = g_heap_capacity = 0;
        return 0;
    }
    if (n > g_heap_capacity) {
        size_t cap = g_heap_capacity ? g_heap_capacity * 2 : 8;
        heap_change *p = realloc(g_heap_changes, cap * sizeof *p);
        if (!p) return MEM_RESOURCE;
        g_heap_changes = p; g_heap_capacity = cap;
    }
    if (tail != j) memmove(g_heap_changes + tail, g_heap_changes + j, (g_heap_count - j) * sizeof *g_heap_changes);
    if (left != perm) g_heap_changes[i++] = (heap_change){lo, perm};
    if (right != perm) g_heap_changes[i] = (heap_change){hi, right};
    g_heap_count = n;
    return 0;
}
static uint32_t set_permission(uint64_t addr, uint64_t size, uint32_t perm) {
    uint64_t end = addr + size, heap = (uintptr_t)g_heap;
    if (g_is_arm32) {
        if (!memory_contains((uintptr_t)g_guest32_base, 1ull << 32, addr, size)) return MEM_STATE;
    } else if (!addr || (end > (uintptr_t)g_as + g_reserve && end > outside_end())) return MEM_STATE;
    if (map_source_busy(addr, size)) return MEM_STATE;
    if (end <= heap || addr >= heap + g_heap_cap) return 0;   // keep the existing answer outside the heap
    if (!memory_contains(heap, g_heap_cur, addr, size)) return MEM_STATE;
    return heap_change_perm(addr, end, perm);
}
static uint32_t set_memory_rights(int num, const uint64_t *regs) {
    uint64_t addr = regs[0], size = regs[1]; uint32_t w2 = (uint32_t)regs[2], w3 = (uint32_t)regs[3];
    // Arguments in the kernel's order (Atmosphère kern_svc_memory.cpp). Unknown attribute bits pass: a Switch 2 may define more
    uint32_t bad = addr & 0xfff ? 0xCC01 : !size || size & 0xfff ? 0xCA01 : size > UINT64_MAX - addr ? 0xD401
                 : num == 0x02 ? (w2 == 0 || w2 == 1 || w2 == 3 ? 0 : 0xD801) : (w2 | w3) != w2 ? 0xE801 : 0;
    if (bad) { static _Atomic int nl; if (atomic_fetch_add(&nl, 1) < 8) LOG("SetMemory%s refused as Horizon does (%#x): %#llx +%#llx, %#x %#x", num == 2 ? "Permission" : "Attribute", bad, (unsigned long long)addr, (unsigned long long)size, w2, w3); return bad; }
    pthread_mutex_lock(&g_map_lock);
    if (num == 0x02) bad = set_permission(addr, size, w2);
    else bad = map_source_busy(addr, size) ? MEM_STATE : 0;
    pthread_mutex_unlock(&g_map_lock);
    return bad;
}

// A transfer keeps the original pages in place. Its service and the owner
// share the backing, even if the owner closes the handle after sending it.
static void transfer_destroy(void *p) {
    dm_transfer_memory *t = p;
    pthread_mutex_lock(&g_map_lock);
    int k = map_find(t->addr, t->size);
    if (k && g_map[k-1].state == 5 && g_map[k-1].src == t->addr && g_map[k-1].base == t->addr && g_map[k-1].size == t->size) map_del(k - 1);
    pthread_mutex_unlock(&g_map_lock);
    free(t);
}
static int transfer_backed(uint64_t a, uint64_t n) {
    if (memory_contains((uintptr_t)g_heap, g_heap_cur, a, n)) {
        size_t i = heap_after(a);
        return (!i || g_heap_changes[i-1].perm == 3) && (i == g_heap_count || g_heap_changes[i].addr >= a + n);
    }
    return map_source_backed(a, n);   // also a module's own writable data: the kernel lends static buffers too
}
static uint32_t create_transfer(uint64_t *regs) {
    uint64_t a = regs[1], n = regs[2];
    uint32_t perm = (uint32_t)regs[3];
    if (a & 0xfff) return 0xCC01;
    if (!n || (n & 0xfff)) return 0xCA01;
    if (n > UINT64_MAX - a) return MEM_STATE;
    if (perm != 0 && perm != 1 && perm != 3) return 0xD801;
    dm_transfer_memory *t = malloc(sizeof *t);
    if (!t) return MEM_RESOURCE;
    dm_object_init(&t->object, DM_TRANSFER_MEMORY, transfer_destroy);
    t->addr = a; t->size = n;
    pthread_mutex_lock(&g_map_lock);
    uint32_t result = 0;
    if (!transfer_backed(a, n) || map_source_busy(a, n)) result = MEM_STATE;
    else if (g_nmap == MAX_MAP) result = MEM_RESOURCE;
    else {
        map_add(a, n, a, 5);   // remains Normal memory in the owner
        g_map[g_nmap - 1].src_perm = perm;
    }
    pthread_mutex_unlock(&g_map_lock);
    if (result) { free(t); return result; }
    uint32_t h = dm_handle_publish(&t->object);
    if (!h) { dm_object_release(t); return 0xD201; }   // OutOfHandles
    regs[1] = h;
    return 0;
}
static void transfer_memory_svc(uint64_t *regs) {
    uint64_t addr = regs[1];
    regs[0] = create_transfer(regs);
    if (regs[0] || g_flag.svc) LOG("svc: CreateTransferMemory(%#llx, %#llx, %#x) → %#x handle %#x", (unsigned long long)addr, (unsigned long long)regs[2], (uint32_t)regs[3], (uint32_t)regs[0], regs[0] ? 0 : (uint32_t)regs[1]);
}

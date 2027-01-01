// MapSharedMemory and UnmapSharedMemory. The guest can ask for any address.
// Only replace whole, unused host pages inside our own ASLR reservation.
#pragma once

// A failed fixed mmap can have removed its predecessor on Linux. Keep
// the old view or reservation, including when the caller sees a failure.
static uint32_t shared_rollback(uint64_t addr, uint64_t size, int previous_fd) {
    int prot = previous_fd < 0 ? PROT_NONE : PROT_READ;
    if (mprotect((void *)addr, size, prot)) {
        int flags = previous_fd < 0 ? PLAT_GUEST_MAP : MAP_SHARED;
        if (mmap((void *)addr, size, prot, flags | MAP_FIXED, previous_fd, 0) == MAP_FAILED)
            die("cannot restore shared memory mapping %#llx+%#llx errno=%d", (unsigned long long)addr, (unsigned long long)size, errno);
        if (previous_fd < 0) plat_mem_name_guest((void *)addr, size);
    }
    return MEM_RESOURCE;
}
static uint32_t shared_map_locked(dm_shared_memory *mem, uint64_t addr, uint64_t size) {
    if (map_find(addr, size)) return MEM_STATE;
    // The host uses extra stack space below a guest stack. QueryMemory
    // calls it free, so also check the nearest stack above this range.
    for (int i = 0; i < g_nmap; i++) {
        uint64_t b = g_map[i].base;
        if (g_map[i].state == 0x0B && b >= addr + size && b - (addr + size) < STACK_ROOM &&
            addr + size > stack_room(b)) return MEM_STATE;
    }
    if (g_nmap == MAX_MAP) return MEM_RESOURCE;
    if (mmap((void *)addr, size, PROT_READ, MAP_SHARED | MAP_FIXED, mem->fd, 0) == MAP_FAILED) return shared_rollback(addr, size, -1);
    dm_object_retain(&mem->object);
    map_add(addr, size, addr, 6);   // Shared, read-only in the client
    g_map[g_nmap - 1].src_perm = 1;
    g_map[g_nmap - 1].shared = mem;
    return 0;
}

static uint32_t shared_unmap_locked(dm_shared_memory *mem, uint64_t addr, uint64_t size) {
    int k = map_find(addr, size);
    if (!k || g_map[k-1].base != addr || g_map[k-1].size != size || g_map[k-1].shared != mem) return MEM_STATE;
    if (mmap((void *)addr, size, PROT_NONE, PLAT_GUEST_MAP | MAP_FIXED, -1, 0) == MAP_FAILED) return shared_rollback(addr, size, mem->fd);
    plat_mem_name_guest((void *)addr, size);
    map_del(k - 1);
    return 0;
}

static uint32_t shared_memory_change(int map, uint32_t h, uint64_t addr, uint64_t size, uint32_t perm) {
    if (addr & 0xfff) return 0xCC01;
    if (!size || (size & 0xfff)) return 0xCA01;
    if (size > UINT64_MAX - addr) return MEM_STATE;
    if (map && perm != 1 && perm != 3) return 0xD801;
    uint64_t heap = (uintptr_t)g_heap, alias = (uintptr_t)g_alias;
    if (!memory_contains((uintptr_t)g_as, g_reserve, addr, size) ||
        (addr < heap + g_heap_cap && heap < addr + size) ||
        (addr < alias + g_alias_cap && alias < addr + size)) return 0xDC01;

    dm_shared_memory *mem = dm_handle_get(h, DM_SHARED_MEMORY);
    if (!mem) return 0xE401;
    uint32_t result;
    if (size != mem->size) result = 0xCA01;
    else if (map && perm != 1) result = 0xD801;
    else if ((addr | size) & (getpagesize() - 1)) result = MEM_STATE;
    else {
        pthread_mutex_lock(&g_map_lock);
        result = map ? shared_map_locked(mem, addr, size) : shared_unmap_locked(mem, addr, size);
        pthread_mutex_unlock(&g_map_lock);
        if (!map && !result) dm_object_release(mem);
    }
    dm_object_release(mem);
    return result;
}

static uint32_t shared_memory_svc(int num, const uint64_t *regs) {
    uint32_t h = regs[0], perm = num == 0x13 ? (uint32_t)regs[3] : 0;
    uint32_t result = shared_memory_change(num == 0x13, h, regs[1], regs[2], perm);
    if (result) DM_SERVICE_NOTE(1, result, "%sSharedMemory(handle=%#x, addr=%#llx, size=%#llx, perm=%#x)",
        num == 0x13 ? "Map" : "Unmap", h, (unsigned long long)regs[1], (unsigned long long)regs[2], perm);
    return result;
}

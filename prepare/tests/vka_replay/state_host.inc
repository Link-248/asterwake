static uint64_t deferred_address;
// Other state commands use the pool registry. No pool is bound through it here.
pthread_mutex_t nvn_pl_mu = PTHREAD_MUTEX_INITIALIZER;
pthread_rwlock_t nvn_pl_use = PTHREAD_RWLOCK_INITIALIZER;
plive *nvn_pl;
uint32_t nvn_cpl;
int nvn_dpool_base(const void *pool, int tex) { abort(); }
uint64_t dm_guest_unmapped(uintptr_t addr, size_t len) { abort(); }
void late_host(int what, uint64_t id, uint64_t addr, uint64_t size) {
    if (deferred_address) assert(what == LH_BIND && addr == deferred_address && size == 2 * sizeof(uint64_t));
}
void dm_fault_hook_register(int (*fn)(void *, int, void *)) {}
int plat_load_fault(void *addr, int write, void *context) { abort(); }
static int loads, failed, use_pipe, fds[2];
int plat_mem_read(uint64_t addr, void *dst, size_t n) {
    if (!use_pipe) return -1;
    loads++;
    ssize_t got = write(fds[1], (const void *)(uintptr_t)addr, n);
    if (got > 0) assert(read(fds[0], dst, got) == got);
    return got == (ssize_t)n ? 0 : -1;
}
int plat_load64(uint64_t *dst, const uint64_t *src, uint64_t n) {
    if (use_pipe) return -1;
    loads++;
    memcpy(dst, src, failed ? 8 : 8 * n);
    return failed;
}

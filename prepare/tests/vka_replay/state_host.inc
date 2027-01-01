static uint64_t deferred_address;
// Other state commands use the pool registry. No pool is bound through it here.
pthread_mutex_t nvn_pl_mu = PTHREAD_MUTEX_INITIALIZER;
pthread_rwlock_t nvn_pl_use = PTHREAD_RWLOCK_INITIALIZER;
plive *nvn_pl;
uint32_t nvn_cpl;
int nvn_dpool_base(const void *pool, int tex) { abort(); }
uint64_t dm_guest_unmapped(uintptr_t addr, size_t len) { abort(); }
void late_host(int what, uint64_t id, uint64_t addr, uint64_t size) {
    assert(what == LH_BIND && addr == deferred_address && size == 2 * sizeof(uint64_t));
}
void dm_fault_hook_register(int (*fn)(void *, int, void *)) {}
int plat_load_fault(void *addr, int write, void *context) { abort(); }
int plat_mem_read(uint64_t addr, void *out, size_t n) { abort(); }
int plat_load64(uint64_t *out, const uint64_t *src, uint64_t n) {
    memcpy(out, src, n * sizeof *src);
    return 0;
}

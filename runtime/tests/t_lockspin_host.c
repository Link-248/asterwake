// Linux x86-64 host services for the thread SVC tests. The guest entries are C functions.
#include <sys/uio.h>
#include <unistd.h>

// These tests never pause guest code or read guest thread slots.
#undef PLAT_UC_X
#undef PLAT_UC_FP
#undef PLAT_UC_LR
#undef PLAT_UC_SP
#undef PLAT_UC_PC
#undef PLAT_UC_CPSR
#undef PLAT_UC_V
#undef PLAT_UC_FPSR
#undef PLAT_UC_FPCR
#undef dm_slot_get
static __uint128_t no_vectors[32];
#define PLAT_UC_X(uc, i) 0
#define PLAT_UC_FP(uc) 0
#define PLAT_UC_LR(uc) 0
#define PLAT_UC_SP(uc) ((uc)->uc_mcontext.gregs[REG_RSP])
#define PLAT_UC_PC(uc) ((uc)->uc_mcontext.gregs[REG_RIP])
#define PLAT_UC_CPSR(uc) 0
#define PLAT_UC_V(uc) no_vectors
#define PLAT_UC_FPSR(uc) 0
#define PLAT_UC_FPCR(uc) 0
#define dm_slot_get(s) NULL

struct dm_flags g_flag;
uint64_t g_t0_ns;
__thread _Atomic int dm_host_work;
void crash_thread_init(void) {}
void guest_thread_init(void) {}
void guest_thread_set_handle(uint32_t handle) {}
void guest_gate_stack(int own_stack) {}
void *guest_sym(const char *name) { return NULL; }
module_t *module_of(const void *p) { return NULL; }
uint64_t now_ns(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000ull + t.tv_nsec;
}
uint64_t guest_ns(void) { return now_ns(); }
int dm_sdk_ounce(void) { return 0; }
int dm_detclock_enabled(void) { return 0; }
int plat_mem_read(uint64_t addr, void *out, size_t len) {
    struct iovec local = {out, len}, remote = {(void *)(uintptr_t)addr, len};
    return process_vm_readv(getpid(), &local, 1, &remote, 1, 0) == (ssize_t)len ? 0 : -1;
}
plat_thread_t plat_thread_of(pthread_t t) { return 0; }
plat_thread_t plat_thread_self(void) { return 0; }
void plat_thread_set_name(const char *name) {}
int plat_thread_suspend(plat_thread_t t) { return -1; }
int plat_thread_get_regs(plat_thread_t t, plat_regs_t *r) { return -1; }
void plat_thread_resume(plat_thread_t t) {}
int plat_thread_run_state(plat_thread_t t) { return -1; }
int64_t plat_thread_cpu_us(plat_thread_t t) { return 0; }
int plat_threads(plat_thread_t **list, unsigned *n) { return -1; }
void plat_threads_release(plat_thread_t *list, unsigned n) {}
int plat_qos_set_self(plat_qos_t q) { return 0; }
plat_qos_t plat_qos_of(pthread_t t) { return PLAT_QOS_USER_INITIATED; }
void *plat_qos_override_start(pthread_t t, plat_qos_t q, int ahead) { (void)ahead; return NULL; }
void plat_qos_override_end(void *ov) {}
size_t plat_page_size(void) { return 4096; }

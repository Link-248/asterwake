// The host services hle_thread.c takes from other files, for t_wake_order.c on an Android device (the Mac takes them from t_condvar_stub.c)
#include <sched.h>
#include <sys/resource.h>
struct dm_flags g_flag;
uint64_t g_t0_ns;
void crash_thread_init(void) {}
void guest_thread_init(void) {}
void guest_thread_set_handle(uint32_t handle) { (void)handle; }
void guest_gate_stack(int own_stack) { (void)own_stack; }
void dm_thread_enter(uint64_t entry, uint64_t arg, uint64_t sp) { (void)entry; (void)arg; (void)sp; abort(); }
void *guest_sym(const char *name) { (void)name; return NULL; }
module_t *module_of(const void *p) { (void)p; return NULL; }
uint64_t now_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }
uint64_t guest_ns(void) { return now_ns(); }
int dm_sdk_ounce(void) { return 0; }
int dm_detclock_enabled(void) { return 0; }
__thread _Atomic int dm_host_work;
pthread_key_t g_key18;

// Stub for t_fs: strong implementation of the front end's save-failure notification (a separate compilation unit that replaces the weak implementation in hle_fs.c at link time)
int g_nfail, g_lasterr;
void front_save_failed(int err) { g_nfail++; g_lasterr = err; }

// the loader's module table (dm.h): the unit test has no modules, so the table is empty
#include "base/dm.h"
module_t *g_mod;
int g_nmod;
// the loader's symbol lookup (loader.c): no modules, so no SDK, unless a test sets its own lookup
void *(*t_guest_sym)(const char *);
void *guest_sym(const char *name) { return t_guest_sym ? t_guest_sym(name) : NULL; }
// the guest address space (hle_svc.c): the unit test has none, so every stack is a host stack and the big-stack takeovers run on it directly (hle_bigstack.c)
#include <stdint.h>
int dm_guest_as_contains(uintptr_t a) { (void)a; return 0; }
// main's imports (loader.c) and the MiiModel stand-in (hle_mii.c): no main module, no system data
int dm_game_imports(const char *prefix) { (void)prefix; return 0; }
int dm_mii_standin(const char *dir) { (void)dir; return 0; }
// the console's users (hle_account.c): one, as hle_fs.c's weak form says; t_fs sets more to check Unmount
int g_test_users = 1;
int dm_account_users(void) { return g_test_users; }
int dm_account_save_dir(const void *uid, const char *base, char *out, size_t cap) {
    int second = g_test_users == 2 && uid && *(const uint8_t *)uid == 2;
    snprintf(out, cap, "%s%s", base, second ? "_user_00000000000000000000000000000002" : "");
    return !second;
}
// the guest scheduler (hle_thread.c): no guest threads, so no handoff to leave
void dm_thread_service_request(void) {}
module_t *module_of(const void *p) { (void)p; return 0; }   // call chains in DM_FS lines: no guest modules in the unit test
__attribute__((weak)) int dm_sdk_ounce(void) { return 0; }

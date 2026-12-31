// error applet unit test: what the player is shown for each form of nn::err's Show calls. Expected codes are hand-written.
#include "services/hle_err.c"
#include <assert.h>
static int shown, waiting; static char title[64], text[5000];
int t_err_front(const char *t, const char *x);
int t_err_front(const char *t, const char *x) { assert(waiting == 1); shown++; snprintf(title, sizeof title, "%s", t); snprintf(text, sizeof text, "%s", x); return 1; }
void dm_thread_native_wait(int entering) { waiting += entering ? 1 : -1; }
void dm_applet_enter(const char *name) { (void)name; }
void dm_applet_leave(void) {}
static uint64_t arg_code(const void *arg) { return *(const uint64_t *)arg; }
void *guest_sym(const char *n) { return strstr(n, "SystemErrorArg") ? (void *)arg_code : NULL; }
static void expect(int n, const char *t, const char *x) { assert(!waiting); if (shown != n || strcmp(title, t) || strcmp(text, x)) { printf("FAIL %d '%s' '%s', expected %d '%s' '%s'\n", shown, title, text, n, t, x); exit(1); } }
int main(void) {
    unsetenv("DM_KEYS"); unsetenv("DM_CTL"); unsetenv("DM_UNATTENDED"); unsetenv("DM_TEST_WINDOW");
    h_err_ShowError(0x7d402); expect(1, "2002-1002", "");   // module 2, description 1002
    h_err_ShowCode(2162 | 5ull << 32); expect(2, "2162-0005", "");
    h_err_ShowCode(1 | 5ull << 32); expect(3, "2999-9999", "");
    h_err_ShowVar((uint32_t[]){1, 0x7d402, 0}); expect(4, "2002-1002", "");
    h_err_ShowVar((uint32_t[]){2, 2123, 11}); expect(5, "2123-0011", "");
    h_err_ShowVar((uint32_t[]){0, 0, 0}); expect(5, "2123-0011", "");
    h_err_AppVer(); expect(6, "2162-0100", ""); h_err_AocVer(); expect(7, "2162-0101", ""); h_err_AocUpgVer(); expect(8, "2162-0102", "");
    static uint8_t arg[0x1014]; uint32_t number = 42; arg[0] = 2; memcpy(arg + 8, &number, 4);
    h_err_ShowApp(arg); expect(9, "42", "");
    strcpy((char *)arg + 0x14, "100% broken %s"); h_err_ShowApp(arg); expect(10, "42", "100% broken %s");
    strcpy((char *)arg + 0x814, "More"); h_err_ShowApp(arg); expect(11, "42", "100% broken %s\n\nMore");
    memset(arg + 0x14, 'a', 0x1000); h_err_ShowApp(arg); assert(shown == 12 && strlen(text) == 0x800);   // no terminating 0 anywhere: cut at the fields' ends, and shown once
    arg[0] = 9; h_err_ShowApp(arg); expect(13, "", "");
    h_err_ShowSystem((uint64_t[]){2162 | 5ull << 32}); expect(14, "2162-0005", ""); h_err_Record(0x7d402, NULL, NULL); expect(15, "2002-1002", "");
    setenv("DM_KEYS", "x", 1); h_err_ShowError(0x7d402); expect(15, "2002-1002", "");
    unsetenv("DM_KEYS"); setenv("DM_CTL", "ctl.txt", 1);   // ordinary launch with the live settings panel
    h_err_AocVer(); expect(16, "2162-0101", "");
    setenv("DM_UNATTENDED", "1", 1); h_err_ShowError(0x7d402); expect(16, "2162-0101", "");
    unsetenv("DM_CTL"); h_err_AppVer(); expect(16, "2162-0101", "");
    setenv("DM_TEST_WINDOW", "code", 1); h_err_ShowError(0x7d402); expect(17, "2002-1002", "");
    unsetenv("DM_TEST_WINDOW"); setenv("DM_UNATTENDED", "0", 1); h_err_AppVer(); expect(18, "2162-0100", "");
    puts("PASS: error applet"); return 0;
}

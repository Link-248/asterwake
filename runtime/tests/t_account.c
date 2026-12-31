// account::GetUserId copies the Uid of any handle, as the SDK's accessor does: the host's own handles and handles a game built itself, whatever their third word.
#include "services/hle_account.c"
#include <assert.h>
#include <stdio.h>
#include <string.h>

int dm_guest_as_contains(uintptr_t a) { (void)a; return 0; }
void hle_signal_system_event(void *g) { (void)g; }
void dm_applet_enter(const char *name) { (void)name; }
void dm_applet_leave(void) {}

static void check_images(void) {
    uint8_t image[sizeof k_profile_jpeg];
    uint64_t n = 0;
    unsetenv("DM_USER_IMAGES");
    assert(h_acc_LoadImage(&n, image, sizeof image, &k_uid) == RES_OK);
    assert(n == sizeof k_profile_jpeg - 1 && !memcmp(image, k_profile_jpeg, n));

    char dir[] = "/tmp/dm-account.XXXXXX";
    assert(mkdtemp(dir));
    assert(!setenv("DM_USER_IMAGES", dir, 1));
    char uid[33], path[128];
    uid_hex(&k_uid, uid);
    snprintf(path, sizeof path, "%s/%s.jpg", dir, uid);
    FILE *f = fopen(path, "wb");
    assert(f);
    // Distinguish the custom JPEG from the built-in one by inserting a JPEG comment.
    static const uint8_t prefix[] = {0xff, 0xd8, 0xff, 0xfe, 0x00, 0x03, 'A'};
    assert(fwrite(prefix, 1, sizeof prefix, f) == sizeof prefix);
    assert(fwrite(k_profile_jpeg + 2, 1, sizeof k_profile_jpeg - 3, f) == sizeof k_profile_jpeg - 3);
    assert(!fclose(f));
    memset(image, 0, sizeof image);
    assert(h_acc_LoadImage(&n, image, sizeof prefix, &k_uid) == RES_OK);
    assert(n == sizeof k_profile_jpeg - 3 + sizeof prefix);
    assert(!memcmp(image, prefix, sizeof prefix) && image[sizeof prefix] == 0);
    assert(h_acc_LoadImage(&n, NULL, 0, &k_uid) == RES_OK && n > sizeof k_profile_jpeg);
    Uid absent = {{1, 2}};
    assert(h_acc_LoadImage(&n, image, sizeof image, &absent) == RES_OK && n == sizeof k_profile_jpeg - 1);
    assert(!truncate(path, USER_IMAGE_MAX + 1));
    assert(h_acc_LoadImage(&n, image, sizeof image, &k_uid) == RES_OK && n == sizeof k_profile_jpeg - 1);
    f = fopen(path, "wb");
    assert(f && fwrite(prefix, 1, sizeof prefix, f) == sizeof prefix && !fclose(f));
    assert(h_acc_LoadImage(&n, image, sizeof image, &k_uid) == RES_OK && n == sizeof k_profile_jpeg - 1);
    assert(!unlink(path));
    assert(h_acc_LoadImage(&n, image, sizeof image, &k_uid) == RES_OK && n == sizeof k_profile_jpeg - 1);
    assert(!rmdir(dir));
    unsetenv("DM_USER_IMAGES");
}

int main(void) {
    unsetenv("DM_USERS");
    unsetenv("DM_USER");
    check_images();
    UserHandle h; Uid out;
    assert(h_acc_TryOpenPre(&h));
    assert(h_acc_GetUserId(&out, &h) == RES_OK);
    assert(!memcmp(&out, &k_uid, sizeof out));
    // A handle the game built: EA SPORTS FC 27's second controller passes third word 0x2, the FC 26 patch reports 8
    const uint64_t third[] = {2, 8, 0, UINT64_MAX};
    for (unsigned i = 0; i < sizeof third / sizeof third[0]; i++) {
        h = (UserHandle){{0x7012222b20, 0x400000001, third[i]}};
        assert(h_acc_GetUserId(&out, &h) == RES_OK);
        assert(out.v[0] == 0x7012222b20 && out.v[1] == 0x400000001);
        assert(h.v[2] == third[i]);
        h.v[0] = h.v[1] = 0;
        assert(h_acc_GetUserId(&out, &h) == RES_OK);
        assert(out.v[0] == 0 && out.v[1] == 0);
    }
    // The network service account check of a local account is the account applet's cancellation, ResultCancelledByUser (2124-0001)
    assert(h_acc_TryOpenPre(&h) && h_acc_EnsureNsa(&h) == 0x27c);
    { Uid only = {{7, 7}}; int all = g_nusers; assert(h_acc_TrySelect(&only, NULL) == (all == 1) && uid_eq(&only, all == 1 ? &g_users[0].uid : &(Uid){0}));   // the only user, or none of several
      g_nusers = 1; assert(h_acc_TrySelectFor(&only, 0, NULL) && uid_eq(&only, &g_users[0].uid)); g_nusers = 2; assert(!h_acc_TrySelect(&only, NULL) && uid_eq(&only, &(Uid){0})); g_nusers = all; }
    // The next program takes the users this one pushed, once, and only users the front end still has
    assert(!*dm_account_pushed_users());
    int n = -1; UserHandle got[2];
    unsetenv("DM_OPEN_USERS"); h_acc_PopOpen(&n, got, 2); assert(n == 0);
    assert(h_acc_OpenUser(&h, &k_uid) == RES_OK); h_acc_CloseUser(&h); h_acc_PushOpen(); assert(!*dm_account_pushed_users());
    assert(h_acc_OpenUser(&h, &k_uid) == RES_OK); h_acc_PushOpen(); h_acc_CloseUser(&h);
    char want[33], env[80]; uid_hex(&k_uid, want);
    assert(!strcmp(dm_account_pushed_users(), want));
    snprintf(env, sizeof env, "00000000000000010000000000000002,%s", want); setenv("DM_OPEN_USERS", env, 1);
    h_acc_PopOpen(&n, got, 2); assert(n == 1 && !memcmp(&got[0], &k_uid, sizeof k_uid) && got[0].v[2] == HANDLE_MAGIC);
    h_acc_PopOpen(&n, got, 2); assert(n == 0);
    // Open users: the ones open now
    Uid open[2]; g_open = 0; g_open_known = 0;
    assert(h_acc_ListOpen(&n, open, 2) == RES_OK && n == 1 && uid_eq(&open[0], &k_uid));   // before the game opened one
    assert(h_acc_OpenUser(&h, &k_uid) == RES_OK && h_acc_ListOpen(&n, open, 2) == RES_OK && n == 1);
    assert(h_acc_ListOpen(&n, open, 0) == RES_OK && n == 0);
    h_acc_CloseUser(&h); assert(h_acc_ListOpen(&n, open, 2) == RES_OK && n == 0);
    puts("t_account: OK");
    return 0;
}

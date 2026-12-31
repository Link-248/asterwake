// A typed sync folder, with the Android save paths and the Mac test host's file operations.
#include "base/dm.h"
#include <sys/wait.h>
#undef PLAT_ANDROID
#define PLAT_ANDROID 1
static int no_exchange(const char *, const char *);
#define plat_rename_swap no_exchange
static int stop;
static int move_file(const char *a, const char *b) {
    if (stop && !strcmp(b, "local_device/a")) { errno = EIO; return -1; }
    return rename(a, b);
}
#define rename move_file
#include "files/hle_fs.c"
#undef rename
struct dm_flags g_flag; uint64_t g_t0_ns;
uint64_t now_ns(void) { return 0; }
void dm_guest_write_prepare(void *a, size_t n) { (void)a; (void)n; }
static int no_exchange(const char *a, const char *b) { return swap_stage1(a, b, sync_one) || swap_stage2(a, b, sync_one); }
// Keep the standalone sender's weak defaults separate from the host definitions above.
int sync_clone(const char *, const char *);
static void put(const char *, const char *);
static int played;
static FILE *open_sync(const char *path, const char *mode) {
    // The game or an external editor changed this device after the first scan.
    if (played && strstr(path, "/in.dmsync")) { put("local/a", "played"); played = 0; }
    return fopen(path, mode);
}
#define dm_fs_clone_committed sync_clone
#define dm_save_log_on sync_log
#define rm_tree sync_rm_tree
#define fopen open_sync
#include "files/save_sync.c"
#undef fopen

static void put(const char *p, const char *v) {
    FILE *f = fopen(p, "w"); if (!f || fputs(v, f) < 0 || fclose(f)) abort();
}
static int same(const char *p, const char *v) {
    char b[64] = ""; FILE *f = fopen(p, "r"); if (!f) return 0;
    size_t n = fread(b, 1, sizeof b, f); fclose(f);
    return n == strlen(v) && !memcmp(b, v, n);
}
static int checks, failed;
#define CHECK(expr) do { checks++; if (!(expr)) { failed++; fprintf(stderr, "FAIL: %s\n", #expr); } } while (0)

#define BUNDLE "cloud/TEST/save.dmsync"
#define OTHER "local_user_00000000000000000000000000000002"
static void pull_case(const char *name, int had_device, int has_device, int interrupt) {
    if (mkdir(name, 0700) || chdir(name)) abort();
    CHECK(!mkdirs("cloud/TEST") && !mkdirs("local") && !mkdirs("remote") && !mkdirs(OTHER));
    put("remote/a", "next"); put("local/a", "current"); put(OTHER "/a", "second player");
    if (had_device) { CHECK(!mkdirs("local_device")); put("local_device/a", "other"); }
    if (has_device) { CHECK(!mkdirs("remote_device")); put("remote_device/a", "second"); }
    CHECK(!mkdirs("local.sync-tmp"));
    put("local.sync-tmp/keep", "note");
    for (int i = 0; i < KEEP_BACKUPS; i++) {
        char path[128]; snprintf(path, sizeof path, "local-backups/2000-01-01 00.00.%02d local", i);
        CHECK(!mkdirs(path));
        strcat(path, "/manual"); put(path, "hand copy");
    }
    ss_meta m, before, after;
    CHECK(!ss_scan("local", &before) && !ss_pack("remote", "test", BUNDLE, &after));
    write_base("local", before.hash);
    // A fresh process mounts each save once. Unpack and publish via the actual first-mount path.
    pid_t pid = fork();
    if (!pid) {
        stop = interrupt;
        save_sync_mount("local", "test");
        if (interrupt && (!commit_pending || access("local.commit-move", F_OK) || atomic_load(&g_on)
                || mount_ex("save", "local", 0, 1, 0) != RES_FAIL || save_sync_after_exit("local", "test"))) _exit(1);
        _exit(0);
    }
    int status;
    CHECK(pid > 0 && waitpid(pid, &status, 0) == pid && WIFEXITED(status) && !WEXITSTATUS(status));
    if (interrupt) CHECK(!save_sync_after_exit("local", "test"));
    CHECK(!save_set_mount() && !save_set_mount());
    CHECK(same("local/a", "next") && (has_device ? same("local_device/a", "second") : access("local_device/a", F_OK)));
    CHECK(!ss_scan("local", &m) && !strcmp(m.hash, after.hash));
    CHECK(!ss_read(BUNDLE, NULL, &m) && !strcmp(m.hash, after.hash));
    CHECK(same(OTHER "/a", "second player"));
    CHECK(same("local.sync-tmp/keep", "note"));
    CHECK(same("local-backups/2000-01-01 00.00.00 local/manual", "hand copy"));
    char **v; size_t n; int found = 0;
    if (!names_of("local-backups", &v, &n)) {
        for (size_t i = 0; i < n; i++) {
            char old[PATH_MAX]; snprintf(old, sizeof old, "local-backups/%s/save", v[i]);
            if (!ss_scan(old, &m) && !strcmp(m.hash, before.hash)) found++;
        }
        free_names(v, n);
    }
    CHECK(found == 1);
    if (chdir("..")) abort();
}

static void empty_case(const char *name, int change) {
    if (mkdir(name, 0700) || chdir(name)) abort();
    CHECK(!mkdirs("cloud/TEST") && !mkdirs("local") && !mkdirs("remote") && !mkdirs("remote_device"));
    put("remote/a", "incoming"); put("remote_device/a", "shared");
    ss_meta next, check;
    CHECK(!ss_pack("remote", "test", BUNDLE, &next));
    pid_t pid = fork();
    if (!pid) {
        played = change;
        save_sync_mount("local", "test");
        _exit(played || atomic_load(&g_on) != !change);
    }
    int status;
    CHECK(pid > 0 && waitpid(pid, &status, 0) == pid && WIFEXITED(status) && !WEXITSTATUS(status));
    CHECK(!save_set_mount());
    if (change) CHECK(same("local/a", "played") && access("local_device/a", F_OK));
    else CHECK(!ss_scan("local", &check) && !strcmp(check.hash, next.hash));
    CHECK(!ss_read(BUNDLE, NULL, &check) && !strcmp(check.hash, next.hash));
    if (chdir("..")) abort();
}

int main(void) {
    char t[PATH_MAX]; snprintf(t, sizeof t, "%s/sync-XXXXXX", getenv("TMPDIR") ?: "/tmp");
    if (!mkdtemp(t) || chdir(t)) return 2;
    setenv("DM_SAVE", "local", 1); setenv("DM_SAVE_SYNC", "cloud", 1);
    pull_case("single", 0, 0, 0);
    pull_case("pair", 1, 1, 0);
    pull_case("added", 0, 1, 0);
    pull_case("cleared", 1, 0, 0);
    pull_case("failure", 1, 1, 1);
    empty_case("empty", 0);
    empty_case("played", 1);

    CHECK(!mkdirs("local") && !mkdirs("local_device"));
    put("local/a", "mine"); put("local_device/a", "ours");
    put("local.sync", "mine");
    CHECK(!save_sync_after_exit("local", "test") && same("local.sync", "mine"));
    unlink("local.sync"); unlink(BUNDLE);
    put("local.sync.tmp", "my note");
    CHECK(save_sync_after_exit("local", "test") && !access(BUNDLE, F_OK));
    ss_meta m, mine;
    CHECK(!ss_scan("local", &mine) && !ss_read(BUNDLE, NULL, &m) && !strcmp(m.hash, mine.hash));
    CHECK(same("local.sync.tmp", "my note"));
    put(BUNDLE, "hand copy"); put("local/a", "later");
    CHECK(!save_sync_after_exit("local", "test") && same(BUNDLE, "hand copy"));
    CHECK(!ss_pack("local", "other", BUNDLE, &m));
    put("local/a", "later still");
    CHECK(!save_sync_after_exit("local", "test") && !ss_read(BUNDLE, NULL, &m) && !strcmp(m.title, "OTHER"));
    if (chdir("..") || rm_tree(t)) return 2;
    printf("Android sync: %d checks, %d failed\n", checks, failed);
    return failed != 0;
}

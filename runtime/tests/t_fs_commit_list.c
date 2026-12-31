// Exercise the exact mount-list Commit ABI with synthetic files, no guest SDK.
#include <sys/types.h>
static int fake_access(const char *p, int mode);
static int fake_fsync(int fd);
static int fake_rename(const char *from, const char *to);
static ssize_t fake_pwrite(int fd, const void *buf, size_t n, off_t off);
static int fake_ftruncate(int fd, off_t size);
#define pwrite fake_pwrite
#define ftruncate fake_ftruncate
#define access fake_access
#define fsync fake_fsync
#define rename fake_rename
#define dm_game_imports list_imports
#include "files/hle_fs.c"
#undef dm_game_imports
#undef rename
#undef access
#undef fsync
#undef pwrite
#undef ftruncate
#include <mach-o/getsect.h>
ssize_t pwrite(int, const void *, size_t, off_t);
int ftruncate(int, off_t);
int access(const char *, int);
static const char *unreadable;
static int fake_access(const char *p, int mode) {
    if (unreadable && !strcmp(p, unreadable)) { unreadable = NULL; errno = EIO; return -1; }
    return access(p, mode);
}
int fsync(int);
int rename(const char *, const char *);
int list_imports(const char *prefix) { return !strcmp(prefix, "_ZN2nn2fs13MountSaveData"); }
static const char *stop_before;
static int fake_rename(const char *from, const char *to) {
    if (stop_before && !strcmp(to, stop_before)) { errno = EIO; return -1; }
    return rename(from, to);
}

// Each of these saves holds just one file. Fill the disk on the second file, after the first sync succeeded.
static int file_syncs, full_at, folder_error, dir_syncs, dir_error_at;
static int fake_fsync(int fd) {
    struct stat st;
    if (fstat(fd, &st)) return -1;
    if (S_ISREG(st.st_mode) && ++file_syncs == full_at) { errno = ENOSPC; return -1; }
    if (S_ISDIR(st.st_mode) && ++dir_syncs == dir_error_at) { errno = EIO; return -1; }
    if (folder_error && S_ISDIR(st.st_mode)) { errno = folder_error; return -1; }
    return fsync(fd);
}

struct dm_flags g_flag; uint64_t g_t0_ns;
uint64_t now_ns(void) { return clock_gettime_nsec_np(CLOCK_MONOTONIC); }
void dm_prof_add(int id, uint64_t ns, uint64_t b) { (void)id; (void)ns; (void)b; }
void dm_guest_write_prepare(void *a, size_t n) { (void)a; (void)n; }
extern int g_nfail;
static int fail_write, write_calls;
static pthread_mutex_t io_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t io_cond = PTHREAD_COND_INITIALIZER;
static int block_fd = -1, block_op, block_entered, block_release;
static int blocked_io(int fd, int op) {
    pthread_mutex_lock(&io_lock);
    int blocked = fd == block_fd && op == block_op;
    if (blocked) {
        block_entered = 1; pthread_cond_broadcast(&io_cond);
        while (!block_release) pthread_cond_wait(&io_cond, &io_lock);
    }
    pthread_mutex_unlock(&io_lock);
    return blocked;
}
static ssize_t fake_pwrite(int fd, const void *buf, size_t n, off_t off) {
    if (blocked_io(fd, 1)) return 0;
    if (fail_write) { if (++write_calls > 10) { fputs("FAIL: retrying a zero-byte write\n", stderr); exit(1); } return 0; }
    return pwrite(fd, buf, n, off);
}
static int fake_ftruncate(int fd, off_t size) {
    if (blocked_io(fd, 2)) { errno = ENOSPC; return -1; }
    return ftruncate(fd, size);
}
static int checks, fails;
#define CHECK(c, msg) do { checks++; if (!(c)) { fails++; fprintf(stderr, "FAIL: %s\n", msg); } } while (0)
static void put(const char *path, const char *s) {
    FILE *f = fopen(path, "w"); if (!f) { perror(path); exit(2); } fputs(s, f); fclose(f);
}
static int same(const char *path, const char *s) {
    char b[64] = {0}; FILE *f = fopen(path, "r"); if (!f) return 0;
    size_t n = fread(b, 1, sizeof b - 1, f); fclose(f);
    return n == strlen(s) && !memcmp(b, s, n);
}
static Result write_save(const char *path, const char *s) {
    uint64_t h; Result r = h_fs_OpenFile(&h, path, MODE_WRITE); if (r) return r;
    r = h_fs_SetFileSize(h, (int64_t)strlen(s));
    if (!r) r = h_fs_WriteFile(h, 0, s, strlen(s), NULL);
    h_fs_CloseFile(h); return r;
}
static int read_save(const char *path, char *out, size_t n) {
    uint64_t h; size_t got = 0; if (h_fs_OpenFile(&h, path, MODE_READ)) return 0;
    Result r = h_fs_ReadFile(&got, h, 0, out, n - 1); h_fs_CloseFile(h); out[got] = 0; return !r;
}
static void read_only_save(const char *save) {
    char path[1200], got[64];
    uint64_t h = 0;
    snprintf(path, sizeof path, "%s/a", save);
    put(path, "original");
    g_nmnt = 0;
    CHECK(!h_fs_MountSaveRO("view", 0, NULL) && read_save("view:/a", got, sizeof got) && !strcmp(got, "original"),
          "read the account through a read-only name");
    setenv("DM_SAVE_NAME_HELD", "0", 1);
    CHECK(h_fs_MountSave("view", NULL) == RES_MOUNT_NAME_EXISTS, "a duplicate mount cannot change access while the name is held");
    unsetenv("DM_SAVE_NAME_HELD");
    CHECK(!h_fs_MountSave("edit", NULL) && !write_save("edit:/a", "pending"), "the writable alias stages progress");
    const char *names[] = {"edit", "view"};
    CHECK(h_fs_Commit("view") && same(path, "original"), "the read-only name cannot publish pending writes");
    CHECK(h_fs_CommitList(names, 2) && same(path, "original"), "validate read-only aliases before committing the list");
    CHECK(h_fs_OpenFile(&h, "view:/a", MODE_WRITE) == RES_BAD_OPEN_MODE, "no write-open through a read-only save");
    if (h) h_fs_CloseFile(h);
    CHECK(h_fs_CreateFile("view:/new", 0) == RES_ROM_WRITE && h_fs_CreateDirectory("view:/dir") == RES_ROM_WRITE,
          "no creation through a read-only save");
    CHECK(!h_fs_CreateFile("edit:/name.zs", 0) && !write_save("edit:/name.zs", "plain") &&
          read_save("view:/name.zs", got, sizeof got) && !strcmp(got, "plain"), "see new save files as stored through either name");
    CHECK(h_fs_RenameFile("edit:/name.zs", "view:/renamed") == RES_ROM_WRITE, "no rename into a read-only alias");
    CHECK(h_fs_DeleteFile("view:/name.zs") == RES_ROM_WRITE, "no delete through a read-only save");
    CHECK(!h_fs_Commit("edit") && same(path, "pending"), "a refused read-only operation leaves writable progress intact");
    h_fs_Unmount("view");
    CHECK(!h_fs_MountSave("view", NULL) && !write_save("view:/a", "next"), "a released name can come back writable");
    h_fs_Unmount("view");
    h = 0;
    CHECK(!h_fs_MountSaveRO("view", 0, NULL) && h_fs_OpenFile(&h, "view:/a", MODE_WRITE) == RES_BAD_OPEN_MODE,
          "the same name can come back read-only");
    if (h) h_fs_CloseFile(h);
    h_fs_Unmount("view");
    CHECK(!h_fs_MountDeviceSave("view"), "temporarily use the name for a different save");
    h_fs_Unmount("view");
    CHECK(!h_fs_MountSave("view", NULL) && !h_fs_Commit("view") && same(path, "next"), "restore the account with its new access mode");
    g_nmnt = 0;
    setenv("DM_TEST_FS_FAILAT", "mountclone:1", 1);
    CHECK(!h_fs_MountSave("view", NULL) && g_mnt[0].ro, "failed clone mounts the live folder read-only");
    unsetenv("DM_TEST_FS_FAILAT");
    h_fs_Unmount("view");
    CHECK(!h_fs_MountSave("view", NULL) && write_save("view:/a", "bad") == RES_BAD_OPEN_MODE && h_fs_Commit("view") && same(path, "next"),
          "reusing the name must never make a fallback writable");
}
static pthread_mutex_t first_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t first_cond = PTHREAD_COND_INITIALIZER;
static int first_ready, first_go;
typedef struct { uint64_t h; Result result; } first_io;
static void *first_save_write(void *arg) {
    first_io *io = arg;
    pthread_mutex_lock(&first_lock);
    first_ready++; pthread_cond_broadcast(&first_cond);
    while (!first_go) pthread_cond_wait(&first_cond, &first_lock);
    pthread_mutex_unlock(&first_lock);
    io->result = h_fs_WriteFile(io->h, 0, "new", 3, NULL);
    return NULL;
}
typedef struct { uint64_t h; Result write_result, size_result; } failed_io;
static void *fail_save_io(void *arg) {
    failed_io *io = arg;
    io->write_result = h_fs_WriteFile(io->h, 0, "bad", 3, NULL);
    io->size_result = h_fs_SetFileSize(io->h, INT64_MAX);
    return NULL;
}
typedef struct { uint64_t h; int op; Result result; } pending_io;
static void *blocked_save_io(void *arg) {
    pending_io *io = arg;
    io->result = io->op == 1 ? h_fs_WriteFile(io->h, 0, "bad", 3, NULL) : h_fs_SetFileSize(io->h, 0);
    return NULL;
}
typedef struct { int list, started, done; Result result; } pending_commit;
static void *commit_during_io(void *arg) {
    pending_commit *commit = arg;
    pthread_mutex_lock(&io_lock);
    commit->started = 1; pthread_cond_broadcast(&io_cond);
    pthread_mutex_unlock(&io_lock);
    const char *aliases[] = {"save", "alias"};
    Result r = commit->list ? h_fs_CommitList(aliases, 2) : h_fs_Commit("save");
    pthread_mutex_lock(&io_lock);
    commit->result = r; commit->done = 1; pthread_cond_broadcast(&io_cond);
    pthread_mutex_unlock(&io_lock);
    return NULL;
}
extern const struct mach_header_64 _mh_execute_header;
static Result (*list_hook(void))(const char *const *, int) {
    unsigned long bytes = 0;
    const hle_force_ent *e = (const hle_force_ent *)getsectiondata(&_mh_execute_header, "__DATA", "swforce", &bytes);
    for (size_t i = 0; e && i < bytes / sizeof *e; i++)
        if (!strcmp(e[i].name, "_ZN2nn2fs6CommitEPKPKci")) return e[i].fn;
    return NULL;
}
int main(void) {
    unsetenv("DM_TEST_FS_FAIL"); unsetenv("DM_TEST_FS_FAILAT");
    Result (*commit)(const char *const *, int) = list_hook();
    CHECK(commit != NULL, "exact mount-list Commit symbol is registered");
    if (!commit) return 1;
    const char *one[] = {"save"};
    char root[1024], save[1100], other[1100], path[1200], bpath[1200];
    snprintf(root, sizeof root, "%s/list-commit.XXXXXX", getenv("TMPDIR") ?: "/private/tmp");
    if (!mkdtemp(root)) return 2;
    snprintf(save, sizeof save, "%s/save", root); mkdir(save, 0755);
    snprintf(path, sizeof path, "%s/a", save); put(path, "old"); setenv("DM_SAVE", save, 1);
    // The launcher can stop after removing a slot but before both parts have their own markers.
    {
        extern int g_test_users;
        uint8_t uid[16] = {2};
        char user[1200], set[1300], rows[5000];
        snprintf(set, sizeof set, "%s.restore-set", save);
        snprintf(rows, sizeof rows, "clear\t2\n%s\t%s.restore\n%s_device\t%s_device.restore\n", save, save, save, save);
        put(set, rows);
        CHECK(h_fs_MountDeviceSave("device") == RES_FAIL, "do not mount one half of an unfinished undo");
        CHECK(h_fs_MountSave("account", NULL) == RES_FAIL && !g_nmnt, "no native save until the launcher finishes both parts");
        CHECK(same(path, "old") && !unlink(set), "keep the old slot and the launcher's decision");
        g_test_users = 2;
        user_save_dir(uid, user, sizeof user);
        snprintf(set, sizeof set, "%s.restore-set", user);
        snprintf(rows, sizeof rows, "1\n%s\t%s.restore\n", user, user);
        mkdir(user, 0755); put(set, rows);
        CHECK(h_fs_MountSave("profile", uid) == RES_FAIL, "the other user's own unfinished restore");
        CHECK(h_fs_MountSaveRO("ro", 0, uid) == RES_FAIL, "no partial read of another user's save");
        CHECK(!unlink(set) && !rmdir(user), "leave the user's folder and marker for recovery");
        g_test_users = 1; g_nmnt = 0;
    }
    CHECK(h_fs_MountSave("save", NULL) == RES_OK, "mount transactional output");
    // Start the process's first writes together: the save injection settings
    // must be initialized safely even though writes share a read lock.
    first_io first[8] = {0}; pthread_t first_threads[8];
    for (int i = 0; i < 8; i++) {
        CHECK(h_fs_OpenFile(&first[i].h, "save:/a", MODE_WRITE) == RES_OK, "open a concurrent writer");
        if (pthread_create(&first_threads[i], NULL, first_save_write, &first[i])) return 2;
    }
    pthread_mutex_lock(&first_lock);
    while (first_ready < 8) pthread_cond_wait(&first_cond, &first_lock);
    first_go = 1; pthread_cond_broadcast(&first_cond);
    pthread_mutex_unlock(&first_lock);
    for (int i = 0; i < 8; i++) {
        if (pthread_join(first_threads[i], NULL)) return 2;
        CHECK(first[i].result == RES_OK, "concurrent first write succeeds");
        h_fs_CloseFile(first[i].h);
    }
    CHECK(same(path, "old"), "writes remain uncommitted");
    uint64_t n = dm_fs_commit_count();
    CHECK(commit(one, 1) == RES_OK && same(path, "new"), "one-element list commits actual file bytes");
    CHECK(file_syncs == 1, "a single save still syncs just its data file");
    CHECK(dm_fs_commit_count() == n + 1, "one transaction");
    g_nmnt = 0; // Simulate a fresh mount after process restart.
    CHECK(h_fs_MountSave("save", NULL) == RES_OK, "remount committed data");
    char got[64]; CHECK(read_save("save:/a", got, sizeof got) && !strcmp(got, "new"), "committed bytes survive remount");
    fail_write = 1; write_calls = 0;
    CHECK(write_save("save:/a", "bad") == RES_NO_SPACE, "inject a failed write"); fail_write = 0;
    n = dm_fs_commit_count(); int nf = g_nfail;
    CHECK(commit(one, 1) != RES_OK && same(path, "new"), "poisoned list commit fails without publishing bad bytes");
    CHECK(dm_fs_commit_count() == n && g_nfail == nf + 1, "refused transaction not counted; front end notified");
    CHECK(write_save("save:/a", "good") == RES_OK && commit(one, 1) == RES_OK && same(path, "good"), "next clean transaction succeeds");
    CHECK(write_save("save:/a", "pending0") == RES_OK, "stage a write before the alias is mounted");
    CHECK(h_fs_MountSave("alias", NULL) == RES_OK, "mount an alias of the same host transaction");
    CHECK(read_save("alias:/a", got, sizeof got) && !strcmp(got, "pending0") && same(path, "good"), "the alias shares the pending write instead of recloning over it");
    const char *aliases[] = {"save", "alias", "save"};
    CHECK(write_save("alias:/a", "alias-new") == RES_OK, "write through alias"); n = dm_fs_commit_count();
    CHECK(commit(aliases, 3) == RES_OK && same(path, "alias-new"), "aliases sharing one backing transaction commit together");
    CHECK(dm_fs_commit_count() == n + 1, "duplicates do not commit twice");
    fail_write = 1; write_calls = 0;
    CHECK(write_save("alias:/a", "alias-bad") == RES_NO_SPACE, "failed write through an alias poisons its backing transaction");
    fail_write = 0;
    CHECK(h_fs_Commit("save") != RES_OK && same(path, "alias-new"), "committing through the primary name observes the alias failure");
    CHECK(write_save("save:/a", "post-alias") == RES_OK && h_fs_Commit("alias") == RES_OK && same(path, "post-alias"), "the clean transaction after alias recovery commits normally");
    CHECK(write_save("save:/a", "pending") == RES_OK, "stage bytes before validation tests"); n = dm_fs_commit_count();
    const char *unknown[] = {"save", "absent"}, *null_name[] = {"save", NULL};
    CHECK(commit(unknown, 2) != RES_OK && same(path, "post-alias"), "unknown name rejects the whole request before any commit");
    CHECK(commit(null_name, 2) != RES_OK, "null name rejected");
    CHECK(commit(NULL, 1) != RES_OK && commit(one, -1) != RES_OK && commit(one, MAX_MOUNT + 1) != RES_OK, "invalid pointer/count combinations rejected");
    CHECK(commit(NULL, 0) == RES_OK, "empty list is a no-op");
    CHECK(mount("rom", root, 1) == RES_OK, "mount non-save input"); const char *non_save[] = {"save", "rom"};
    CHECK(commit(non_save, 2) != RES_OK && same(path, "post-alias"), "read-only mount cannot produce partial success");
    CHECK(dm_fs_commit_count() == n, "rejected/empty lists do not publish");
    if (geteuid() != 0) {
        CHECK(chmod(root, 0500) == 0, "refuse creation of commit snapshot");
        Result denied = commit(one, 1); chmod(root, 0700);
        CHECK(denied != RES_OK && same(path, "post-alias") && dm_fs_commit_count() == n, "clone failure propagates; committed data unchanged");
        CHECK(commit(one, 1) == RES_OK && same(path, "pending"), "retry after snapshot failure commits the same staged bytes");
    } else puts("SKIP permission failure injection when running as root");
    snprintf(bpath, sizeof bpath, "%s/temp", root); setenv("DM_TEMP", bpath, 1);
    CHECK(h_fs_MountCache("cache", 0) == RES_OK, "mount cache storage (writable, no host transaction)");
    const char *with_cache[] = {"save", "cache"}, *cache_only[] = {"cache"};
    CHECK(write_save("save:/a", "with-cache") == RES_OK, "stage bytes beside cache storage"); n = dm_fs_commit_count();
    CHECK(commit(with_cache, 2) == RES_OK && same(path, "with-cache") && dm_fs_commit_count() == n + 1, "save + cache storage commits the save once");
    CHECK(commit(cache_only, 1) == RES_OK && dm_fs_commit_count() == n + 1, "cache storage alone is a no-op, as the single-name Commit");
    // Use the independent device transaction's real location, keeping DM_SAVE fixed even if the device mounts first on restart.
    snprintf(other, sizeof other, "%s_device", save); mkdir(other, 0755);
    snprintf(bpath, sizeof bpath, "%s/a", other); put(bpath, "old-B");
    CHECK(h_fs_MountDeviceSave("other") == RES_OK, "mount independent transaction");

    // A failed write truncates A's working file first. Committing B must not
    // consume A's failure state, regardless of which independent save commits first.
    fail_write = 1; write_calls = 0;
    CHECK(write_save("save:/a", "bad") == RES_NO_SPACE, "inject a failed write after truncating save A");
    fail_write = 0;
    CHECK(write_save("other:/a", "clean-B") == RES_OK, "write save B cleanly after A fails");
    n = dm_fs_commit_count(); nf = g_nfail;
    CHECK(h_fs_Commit("other") == RES_OK && same(bpath, "clean-B") && same(path, "with-cache"), "B commits independently while A is poisoned");
    CHECK(dm_fs_commit_count() == n + 1 && g_nfail == nf, "B commit is counted without reporting A's failure");
    CHECK(h_fs_Commit("save") != RES_OK && same(path, "with-cache") && same(bpath, "clean-B"), "A commit is refused and its old committed bytes survive");
    CHECK(dm_fs_commit_count() == n + 1 && g_nfail == nf + 1, "only A's failed commit is refused and reported");

    fail_write = 1; write_calls = 0;
    CHECK(write_save("other:/a", "bad") == RES_NO_SPACE, "inject a failed write after truncating save B");
    fail_write = 0;
    CHECK(write_save("save:/a", "clean-A") == RES_OK, "write save A cleanly after B fails");
    n = dm_fs_commit_count(); nf = g_nfail;
    CHECK(h_fs_Commit("save") == RES_OK && same(path, "clean-A") && same(bpath, "clean-B"), "A commits independently while B is poisoned");
    CHECK(dm_fs_commit_count() == n + 1 && g_nfail == nf, "A commit does not consume B's failure state");
    CHECK(h_fs_Commit("other") != RES_OK && same(path, "clean-A") && same(bpath, "clean-B"), "B commit is refused and preserves its old committed bytes");
    CHECK(dm_fs_commit_count() == n + 1 && g_nfail == nf + 1, "only B's failed commit is refused and reported");

    CHECK(h_fs_CreateFile("other:/rename-source", 0) == RES_OK, "create a file for save-B rename failure coverage");
    setenv("DM_TEST_FS_FAILAT", "guestname:1,renameback:1", 1);
    CHECK(h_fs_RenameFile("other:/rename-source", "other:/rename-target") != RES_OK, "inject metadata and rollback failures while renaming in save B");
    unsetenv("DM_TEST_FS_FAILAT");
    n = dm_fs_commit_count(); nf = g_nfail;
    CHECK(h_fs_Commit("save") == RES_OK && same(path, "clean-A"), "rename failure in B does not poison save A");
    CHECK(h_fs_Commit("other") != RES_OK && same(bpath, "clean-B"), "rename failure poisons the affected save B");
    CHECK(dm_fs_commit_count() == n + 1 && g_nfail == nf + 1, "only B's rename-damaged transaction is refused");

    const char *multi[] = {"save", "other"}; n = dm_fs_commit_count();
    CHECK(write_save("save:/a", "both-A") == RES_OK && write_save("other:/a", "both-B") == RES_OK, "write two independent saves");
    const char *bad_list[] = {"save", "missing"}, *twice[] = {"save", "other", "save"};
    CHECK(commit(bad_list, 2) != RES_OK && same(path, "clean-A") && dm_fs_commit_count() == n, "an unknown name refuses the list before anything is published");
    file_syncs = 0; full_at = 2; nf = g_nfail;
    CHECK(commit(twice, 3) != RES_OK && file_syncs == 2 && g_nfail == nf + 1, "second sync fails and reports the full disk");
    CHECK(same(path, "clean-A") && same(bpath, "clean-B") && dm_fs_commit_count() == n, "a failed second sync publishes neither save");
    file_syncs = 0; full_at = 3;
    CHECK(commit(multi, 2) != RES_OK && file_syncs == 3 && same(path, "clean-A") && same(bpath, "clean-B") && dm_fs_commit_count() == n,
          "the record itself must sync before either save changes");
    full_at = 0;
    CHECK(commit(twice, 3) == RES_OK && same(path, "both-A") && same(bpath, "both-B") && dm_fs_commit_count() == n + 2, "both saves are committed, each once");
    CHECK(write_save("save:/a", "new-A") == RES_OK, "write A cleanly");
    fail_write = 1; write_calls = 0; CHECK(write_save("other:/a", "bad") == RES_NO_SPACE, "fail a write in B"); fail_write = 0; nf = g_nfail;
    CHECK(commit(multi, 2) != RES_OK && same(path, "both-A") && same(bpath, "both-B") && g_nfail == nf + 1, "B's failed write keeps both old saves, though A stands first");
    CHECK(commit(multi, 2) == RES_OK && same(path, "new-A") && same(bpath, "both-B"), "the next commit of both goes through");
    CHECK(write_save("save:/a", "clean-A") == RES_OK && write_save("other:/a", "clean-B") == RES_OK && commit(multi, 2) == RES_OK, "back to the earlier contents");
    CHECK(write_save("save:/a", "sync-A") == RES_OK && write_save("other:/a", "sync-B") == RES_OK, "write before folder syncs fail");
    folder_error = EIO; n = dm_fs_commit_count(); nf = g_nfail;
    CHECK(commit(multi, 2) != RES_OK && same(path, "clean-A") && same(bpath, "clean-B") && dm_fs_commit_count() == n && g_nfail == nf + 1, "a disk error on a folder keeps both old saves and is reported");
    const int unsupported[] = {EINVAL, ENOTSUP, EROFS, ENOSYS, EACCES, EPERM};
    for (unsigned k = 0; k < sizeof unsupported / sizeof *unsupported; k++) {
        char a[16], b[16]; snprintf(a, sizeof a, "sync-A%u", k); snprintf(b, sizeof b, "sync-B%u", k);
        CHECK(write_save("save:/a", a) == RES_OK && write_save("other:/a", b) == RES_OK, "write on storage without folder sync");
        folder_error = unsupported[k];
        CHECK(!h_fs_Commit("save") && same(path, a), "a single save also works without folder sync");
        CHECK(commit(multi, 2) == RES_OK && same(path, a) && same(bpath, b), "storage that cannot sync folders still saves both");
        file_syncs = 0; full_at = 2;
        CHECK(write_save("save:/a", "no") == RES_OK && write_save("other:/a", "no") == RES_OK && commit(multi, 2) != RES_OK && same(path, a) && same(bpath, b), "there too a file that cannot be synced keeps both old saves");
        full_at = 0;
    }
    folder_error = 0;
    CHECK(write_save("save:/a", "clean-A") == RES_OK && write_save("other:/a", "clean-B") == RES_OK && commit(multi, 2) == RES_OK, "back to the earlier contents again");

    // No synchronization between mounting and failed fd I/O: the TSan target
    // must catch any access to the mutable mount count from the failure path.
    failed_io io = {0};
    CHECK(h_fs_OpenFile(&io.h, "other:/a", MODE_WRITE) == RES_OK, "open B before concurrent mount");
    CHECK(h_fs_SetFileSize(io.h, 3) == RES_OK, "truncate B before concurrent failure");
    fail_write = 1; write_calls = 0;
    pthread_t writer;
    if (pthread_create(&writer, NULL, fail_save_io, &io)) return 2;
    CHECK(h_fs_MountDeviceSave("other-alias") == RES_OK, "mount an alias while B's fd I/O fails");
    if (pthread_join(writer, NULL)) return 2;
    fail_write = 0;
    h_fs_CloseFile(io.h);
    CHECK(io.write_result == RES_NO_SPACE && io.size_result == RES_FAIL, "both fd failure paths ran");
    CHECK(write_save("save:/a", "after-race") == RES_OK, "stage a clean independent save");
    n = dm_fs_commit_count(); nf = g_nfail;
    CHECK(h_fs_Commit("save") == RES_OK && same(path, "after-race"), "concurrent mount and B failure leave A committable");
    CHECK(h_fs_Commit("other-alias") != RES_OK && same(bpath, "clean-B"), "new alias refuses B's damaged data");
    CHECK(dm_fs_commit_count() == n + 1 && g_nfail == nf + 1, "only B's failure is reported");
    CHECK(write_save("other:/a", "recovered") == RES_OK && h_fs_Commit("other") == RES_OK && same(bpath, "recovered"), "B can save after recovery");

    // A failed recovery clone must keep A tainted without preventing B's save.
    fail_write = 1; write_calls = 0;
    CHECK(write_save("save:/a", "bad") == RES_NO_SPACE, "damage A before recovery failure");
    fail_write = 0;
    setenv("DM_TEST_FS_FAILAT", "reclone:1", 1);
    n = dm_fs_commit_count(); nf = g_nfail;
    CHECK(h_fs_Commit("alias") != RES_OK && same(path, "after-race"), "failed recovery leaves A's committed data intact");
    unsetenv("DM_TEST_FS_FAILAT");
    CHECK(write_save("other:/a", "after-reclone") == RES_OK && h_fs_Commit("other") == RES_OK && same(bpath, "after-reclone"), "B commits while A still needs recovery");
    CHECK(h_fs_Commit("save") != RES_OK && same(path, "after-race"), "A stays tainted until recovery succeeds");
    CHECK(dm_fs_commit_count() == n + 1 && g_nfail == nf + 2, "only A's two refused commits report failures");
    CHECK(write_save("save:/a", "restored-A") == RES_OK && h_fs_Commit("save") == RES_OK && same(path, "restored-A"), "A saves normally after the recovery retry");

    // Hold an alias's fd I/O inside the host syscall. B can still commit, but
    // either Commit ABI for A must wait and observe the eventual I/O failure.
    for (int op = 1; op <= 2; op++) {
        pending_io io = {.op = op}; pending_commit committing = {.list = op == 1};
        CHECK(h_fs_OpenFile(&io.h, "alias:/a", MODE_WRITE) == RES_OK, "open alias for overlapping I/O");
        CHECK(h_fs_SetFileSize(io.h, 3) == RES_OK, "truncate A before overlapping I/O");
        pthread_mutex_lock(&io_lock);
        block_fd = (int)FH_IN(io.h); block_op = op; block_entered = block_release = 0;
        pthread_mutex_unlock(&io_lock);
        pthread_t writer, committer;
        if (pthread_create(&writer, NULL, blocked_save_io, &io)) return 2;
        pthread_mutex_lock(&io_lock);
        while (!block_entered) pthread_cond_wait(&io_cond, &io_lock);
        pthread_mutex_unlock(&io_lock);
        n = dm_fs_commit_count(); nf = g_nfail;
        CHECK(write_save("other:/a", "during-io") == RES_OK && h_fs_Commit("other") == RES_OK && same(bpath, "during-io"), "B commits while A's fd I/O is in flight");
        if (pthread_create(&committer, NULL, commit_during_io, &committing)) return 2;
        pthread_mutex_lock(&io_lock);
        while (!committing.started) pthread_cond_wait(&io_cond, &io_lock);
        struct timespec deadline; clock_gettime(CLOCK_REALTIME, &deadline);
        deadline.tv_nsec += 50000000;
        if (deadline.tv_nsec >= 1000000000) { deadline.tv_sec++; deadline.tv_nsec -= 1000000000; }
        int wait_error = 0;
        while (!committing.done && !wait_error) wait_error = pthread_cond_timedwait(&io_cond, &io_lock, &deadline);
        CHECK(!committing.done && wait_error == ETIMEDOUT, "A's commit waits for its in-flight fd I/O");
        block_release = 1; pthread_cond_broadcast(&io_cond);
        pthread_mutex_unlock(&io_lock);
        if (pthread_join(writer, NULL) || pthread_join(committer, NULL)) return 2;
        h_fs_CloseFile(io.h);
        pthread_mutex_lock(&io_lock); block_fd = -1; pthread_mutex_unlock(&io_lock);
        CHECK(io.result == RES_NO_SPACE && committing.result == RES_FAIL && same(path, "restored-A"), "A refuses the overlapping failed I/O and preserves its committed bytes");
        CHECK(dm_fs_commit_count() == n + 1 && g_nfail == nf + 1, "only B publishes and only A reports a failure");
    }
    CHECK(write_save("save:/a", "last-A") == RES_OK && write_save("other:/a", "last-B") == RES_OK, "write before a stop between moves");
    stop_before = bpath; n = dm_fs_commit_count();
    CHECK(commit(multi, 2) != RES_OK && same(path, "last-A") && same(bpath, "during-io") && dm_fs_commit_count() == n,
          "a stop after moving A cannot report success");
    CHECK(h_fs_Commit("other") != RES_OK, "a second commit must not clear a copy still needed by the list");
    g_nmnt = 0;
    CHECK(h_fs_MountSave("save", NULL) != RES_OK, "do not expose one half if recovery still fails");
    stop_before = NULL; g_nmnt = 0;
    CHECK(h_fs_MountDeviceSave("other") == RES_OK && same(path, "last-A") && same(bpath, "last-B"),
          "the first mount after a stop finishes both saves before cloning either");
    // The Android file swap has installed A1 but not B1. The Mac recovery hook
    // does nothing, as if storage keeps refusing moves until the retry below.
    CHECK(h_fs_MountSave("save", NULL) == RES_OK, "remount the first save");
    char neu[1200], marker[1200], slot[1300];
    // A failed work reclone has its own journal. A retry must finish that move before reusing its name.
    snprintf(neu, sizeof neu, "%s.work.re", save); snprintf(marker, sizeof marker, "%s.work.pend1", save);
    snprintf(slot, sizeof slot, "%s/a", neu);
    fail_write = 1; write_calls = 0;
    CHECK(write_save("save:/a", "bad") == RES_NO_SPACE, "disk fills before a refused reclone");
    fail_write = 0;
    CHECK(!mkdir(neu, 0755), "stage the working copy");
    put(marker, neu); put(slot, "last-A");
    CHECK(h_fs_Commit("save") != RES_OK && same(slot, "last-A"), "keep the reclone until recovery can run");
    CHECK(h_fs_Commit("save") != RES_OK && same(slot, "last-A"), "a retry cannot clear a journalled working copy");
    char workdir[1200]; snprintf(workdir, sizeof workdir, "%s.work", save);
    CHECK(!swap_stage2(neu, workdir, NULL) && !unlink(marker) && !rmdir(neu), "finish the working copy");
    CHECK(h_fs_Commit("save") != RES_OK && !h_fs_Commit("save") && same(path, "last-A"), "replace the failed write once recovery succeeds");
    snprintf(neu, sizeof neu, "%s.new", save); snprintf(marker, sizeof marker, "%s.pend2", save);
    snprintf(bpath, sizeof bpath, "%s/b", save); snprintf(slot, sizeof slot, "%s/b", neu);
    CHECK(!mkdir(neu, 0755), "stage B1");
    put(path, "A1"); put(bpath, "B0"); put(slot, "B1"); put(marker, neu);
    fail_write = 1; write_calls = 0;
    CHECK(write_save("save:/a", "bad") == RES_NO_SPACE, "disk fills during the next write");
    fail_write = 0;
    CHECK(h_fs_Commit("save") != RES_OK && same(slot, "B1"), "keep the pending move");
    extern int g_lasterr;
    unreadable = marker;
    CHECK(h_fs_Commit("save") != RES_OK && !unreadable && g_lasterr == EBUSY && same(slot, "B1"), "an I/O error checking the marker is not absence");
    CHECK(h_fs_Commit("save") != RES_OK && same(slot, "B1"), "still cannot recover");
    CHECK(!swap_stage2(neu, save, NULL) && !unlink(marker) && !rmdir(neu), "finish the interrupted swap");
    CHECK(h_fs_Commit("save") != RES_OK, "the write failure still needs a clean clone");
    CHECK(h_fs_Commit("save") == RES_OK && same(path, "A1") && same(bpath, "B1"), "never commit a clone of A1/B0");
    // One user can still have two saves. Reuse the same name without losing either transaction.
    g_nmnt = 0; snprintf(bpath, sizeof bpath, "%s/a", other);
    CHECK(!h_fs_MountSave("slot", NULL) && !write_save("slot:/a", "pending"), "stage account progress");
    setenv("DM_SAVE_NAME_HELD", "0", 1);
    CHECK(h_fs_MountDeviceSave("slot") == RES_MOUNT_NAME_EXISTS, "a held name cannot silently select a different save");
    unsetenv("DM_SAVE_NAME_HELD");
    h_fs_Unmount("slot");
    CHECK(!h_fs_MountDeviceSave("slot") && read_save("slot:/a", got, sizeof got) && !strcmp(got, "last-B"), "reuse the name for device data");
    CHECK(!write_save("slot:/a", "device") && !h_fs_Commit("slot") && same(bpath, "device") && same(path, "A1"), "publish just the device");
    for (int j = 0; j < 6; j++) {
        h_fs_Unmount("slot");
        CHECK(!(j % 2 ? h_fs_MountDeviceSave("slot") : h_fs_MountSave("slot", NULL)) && g_nmnt == 2, "two transactions suffice");
    }
    h_fs_Unmount("slot");
    CHECK(!h_fs_MountSave("slot", NULL) && !h_fs_Commit("slot") && same(path, "pending") && same(bpath, "device"), "the account kept its pending write");
    CHECK(!h_fs_MountSave("twin", NULL) && !write_save("twin:/a", "alias"), "alias shares account writes");
    h_fs_Unmount("slot");
    CHECK(!h_fs_MountDeviceSave("slot") && read_save("twin:/a", got, sizeof got) && !strcmp(got, "alias"),
          "changing a name does not change an alias");
    h_fs_Unmount("slot");
    CHECK(!h_fs_MountSave("slot", NULL) && read_save("slot:/a", got, sizeof got) && !strcmp(got, "alias"),
          "taking the name back does not clone over the alias");
    extern int g_test_users;
    g_test_users = 2; g_nmnt = 0;
    CHECK(!h_fs_MountSave("any", NULL) && !write_save("any:/a", "drop"), "write with multiple users");
    h_fs_Unmount("any");
    CHECK(!h_fs_MountDeviceSave("any") && same(bpath, "device") && g_nmnt == 1, "multi-user unmount frees the slot");
    h_fs_Unmount("any");
    CHECK(!h_fs_MountSave("any", NULL) && read_save("any:/a", got, sizeof got) && !strcmp(got, "pending"),
          "multi-user unmount discarded only the uncommitted write");
    g_test_users = 1;
    // A full disk left the second mount pointing straight at its live files. A rename must respect that too.
    g_nmnt = 0;
    CHECK(!h_fs_MountSave("save", NULL) && !h_fs_CreateDirectory("save:/folder"), "new account transaction");
    setenv("DM_TEST_FS_FAILAT", "mountclone", 1);
    CHECK(!h_fs_MountDeviceSave("other") && g_mnt[1].ro, "device is a read-only fallback");
    unsetenv("DM_TEST_FS_FAILAT");
    CHECK(h_fs_RenameFile("save:/a", "other:/b") == RES_ROM_WRITE, "no direct write through a rename");
    CHECK(h_fs_RenameDir("save:/folder", "other:/folder") == RES_ROM_WRITE, "no direct directory move either");
    snprintf(bpath, sizeof bpath, "%s/b", other);
    CHECK(access(bpath, F_OK) && !h_fs_Commit("save") && same(path, "pending"), "live saves stay intact");
    g_nmnt = 0;
    CHECK(!h_fs_MountSave("save", NULL) && !h_fs_MountDeviceSave("other"), "both writable again");
    snprintf(bpath, sizeof bpath, "%s/moved", other);
    CHECK(!h_fs_RenameFile("save:/a", "other:/moved") && !commit(multi, 2)
          && access(path, F_OK) && same(bpath, "pending"), "commit both sides of a working move");
    uint64_t h = 0;
    CHECK(!h_fs_OpenFile(&h, "other:/moved", MODE_WRITE), "open before moving back");
    CHECK(!h_fs_RenameFile("other:/moved", "save:/a") && !h_fs_WriteFile(h, 0, "updated", 7, NULL), "keep writing through the open handle");
    h_fs_CloseFile(h);
    CHECK(!commit(multi, 2) && same(path, "updated") && access(bpath, F_OK), "a paired commit keeps the last write");
    CHECK(!h_fs_DeleteDir("save:/folder"), "remove empty test folder");
    CHECK(!write_save("save:/a", "durable"), "write before single-save sync errors");
    for (int k = 1; k <= 3; k++) {   // new copy, parent, live directory
        dir_syncs = 0; dir_error_at = k; n = dm_fs_commit_count(); nf = g_nfail;
        CHECK(h_fs_Commit("save") && dm_fs_commit_count() == n && g_nfail == nf + 1, "a directory I/O error reaches the game and player");
        CHECK(same(path, k == 1 ? "updated" : "durable"), "an exchange is visible only after the copy sync");
    }
    dir_error_at = 0;
    CHECK(!h_fs_Commit("save") && same(path, "durable"), "a clean retry commits");
    folder_error = ENOSPC; nf = g_nfail;
    CHECK(!write_save("save:/a", "full") && h_fs_Commit("save") && same(path, "durable") && g_nfail == nf + 1 && g_lasterr == ENOSPC,
          "a full disk on folder sync is reported as such");
    CHECK(commit(multi, 2) && same(path, "durable") && access(bpath, F_OK) && g_nfail == nf + 2 && g_lasterr == ENOSPC,
          "the pair also reports a full disk on folder sync");
    folder_error = 0;
    read_only_save(save);
    rm_tree(root);
    printf("list Commit: %d checks, %d failed\n", checks, fails);
    return fails != 0;
}

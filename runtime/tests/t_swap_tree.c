// The save copy and both paths of the save swap of plat_android.c, run on the Mac: the Makefile cuts that section out into
// swap_tree.inc. A folder that cannot be read to its end must fail the copy or the swap and keep every file, never pass for a folder with fewer files.
// Made-up files in a temporary folder only.
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <ftw.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#define st_atim st_atimespec
#define st_mtim st_mtimespec
#define LOG(...) ((void)snprintf(g_log, sizeof g_log, __VA_ARGS__))
#define SYS_renameat2 0
static char g_log[8192];
static int g_calls, g_fail_at, g_lstat_fail; static const char *g_lstat_name;
static struct dirent *t_readdir(DIR *d) { if (++g_calls == g_fail_at) { errno = EIO; return NULL; } return readdir(d); }
static int t_lstat(const char *p, struct stat *s) { const char *n = strrchr(p, '/'); if (g_lstat_name && n && !strcmp(n + 1, g_lstat_name) && strstr(p, g_lstat_fail ? ".new/" : "/")) { errno = EIO; return -1; } return lstat(p, s); }
static int g_read_fail, g_short_write, g_zero, g_close;   // a marker that cannot be read, a disk that fills up while one is written
static ssize_t t_read(int fd, void *b, size_t n) { if (g_read_fail) { errno = EIO; return -1; } return read(fd, b, n); }
static int stop_at, exchange;
static void step(void) { if (stop_at && !--stop_at) _exit(73); }
static int change(int r) { if (!r) step(); return r; }
static ssize_t t_write(int fd, const void *b, size_t n) {
    if (g_zero && ++g_zero < 4) return 0;
    if (g_short_write) { ssize_t w = write(fd, b, n / 2); errno = ENOSPC; return w; }
    step();   // the marker has a name but no contents
    ssize_t w = write(fd, b, n); if (w > 0) step(); return w;
}
static int t_syscall(int n, int ad, const char *a, int bd, const char *b, int flags) {
    (void)n; (void)ad; (void)bd; (void)flags;
    step();
    if (exchange) return change(renamex_np(a, b, RENAME_SWAP));   // Mac equivalent of the private store's RENAME_EXCHANGE
    errno = EINVAL; return -1;   // shared storage's answer
}
static ssize_t llistxattr(const char *p, char *b, size_t n) { (void)p; (void)b; (void)n; return 0; }
static ssize_t lgetxattr(const char *p, const char *x, void *b, size_t n) { (void)p; (void)x; (void)b; (void)n; return -1; }
static int lsetxattr(const char *p, const char *x, const void *b, size_t n, int f) { (void)p; (void)x; (void)b; (void)n; (void)f; return -1; }
static int t_nftw(const char *p, int (*f)(const char *, const struct stat *, int, struct FTW *), int n, int fl) {   // the Mac's nftw refuses a plain file, Android's takes one
    struct stat st; if (!lstat(p, &st) && !S_ISDIR(st.st_mode)) return unlink(p);
    return nftw(p, f, n, fl);
}
static int refuse_decision;
static int dirs, fail_dir, unsupported, refuse_unlink, ordered, moved, synced, retired;
static int created, child_ordered;
static int t_remove(const char *p) { return change(remove(p)); }
static int t_rmdir(const char *p) { return change(rmdir(p)); }
static int t_mkdir(const char *p, mode_t mode) {
    int r = mkdir(p, mode);
    if (!r && strstr(p, "/newdir")) created = dirs;
    return change(r);
}
static int t_fsync(int fd) {
    struct stat st;
    if (!fstat(fd, &st) && S_ISDIR(st.st_mode)) {
        if (++dirs == fail_dir) { errno = EIO; return -1; }
        if (unsupported) { errno = unsupported; return -1; }
        if (moved) synced = 1;
    }
    return fsync(fd);
}
static int t_unlink(const char *p) {
    if (strstr(p, "/gone")) ordered = dirs > 0;
    if (strstr(p, ".pend2")) {
        if (refuse_unlink) { errno = EIO; return -1; }
        retired = synced;
    }
    return change(unlink(p));
}
static int t_rename(const char *a, const char *b) {
    if (refuse_decision && strstr(a, ".pend1")) { errno = EIO; return -1; }
    if (strstr(b, "/newdir/")) child_ordered = dirs > created;
    if (strstr(a, ".new/")) { moved = 1; synced = 0; }
    return change(rename(a, b));
}
static int t_close(int fd) {
    int out = (fcntl(fd, F_GETFL) & O_ACCMODE) == O_WRONLY;
    int r = close(fd);
    if (out && g_close) { errno = EIO; return -1; }
    return r;
}
#define close t_close
#define remove t_remove
#define rmdir t_rmdir
#define fsync t_fsync
#define mkdir t_mkdir
#define unlink t_unlink
#define rename t_rename
#define nftw t_nftw
#define readdir t_readdir
#define lstat t_lstat
#define syscall t_syscall
#define read t_read
#define write t_write
#include "swap_tree.inc"
#undef close
#undef remove
#undef rmdir
#undef fsync
#undef mkdir
#undef unlink
#undef rename
#undef readdir
#undef lstat
#undef read
#undef write

static int checks, failed;
#define CK(c, ...) do { checks++; if (!(c)) { failed++; printf("FAIL line %d: ", __LINE__); printf(__VA_ARGS__); puts(""); } } while (0)
static char S[600], N[600], P1[600], P2[600];
static void put(const char *d, const char *n, const char *v) { char p[800]; snprintf(p, sizeof p, "%s/%s", d, n); FILE *f = fopen(p, "w"); if (!f) { perror(p); exit(2); } fputs(v, f); fclose(f); }
static int is(const char *d, const char *n, const char *v) { char p[800], b[32] = ""; snprintf(p, sizeof p, "%s/%s", d, n); FILE *f = fopen(p, "r"); if (!f) return v == NULL; if (fread(b, 1, sizeof b - 1, f)) {} fclose(f); return v && !strcmp(b, v); }
static int there(const char *p) { return !access(p, F_OK); }
static void wipe(void) { swap_rm_tree(S); swap_rm_tree(N); unlink(P1); unlink(P2); }
static void setup(void) {   // the old save and the new version: a and sub/c change, gone is deleted, more is new
    char p[800]; g_fail_at = 0; g_lstat_name = NULL; wipe();
    mkdir(S, 0755); snprintf(p, sizeof p, "%s/sub", S); mkdir(p, 0755); put(S, "a", "old"); put(S, "sub/c", "old"); put(S, "gone", "old");
    mkdir(N, 0755); snprintf(p, sizeof p, "%s/sub", N); mkdir(p, 0755); put(N, "a", "new"); put(N, "sub/c", "new"); put(N, "more", "new");
    g_calls = dirs = ordered = moved = synced = retired = 0;
}
static int is_new(void) { return is(S, "a", "new") && is(S, "sub/c", "new") && is(S, "more", "new") && is(S, "gone", NULL); }
static int is_old(const char *d) { return is(d, "a", "old") && is(d, "sub/c", "old") && is(d, "gone", "old") && is(d, "more", NULL); }

// Stop just before and after the atomic exchange, or after each file change in the shared-storage path.
// Recovery runs in the parent, which never saw the child's memory.
static void stop_swap(int atomic, int clear, const char *undo, const char *own) {
    for (int k = 1; ; k++) {
        setup();
        if (clear) { swap_rm_tree(N); mkdir(N, 0755); }
        pid_t child = fork();
        if (!child) { stop_at = k; exchange = atomic; _exit(plat_rename_swap(N, S) ? 1 : 0); }
        int status;
        if (child < 0 || waitpid(child, &status, 0) != child || !WIFEXITED(status)) { CK(0, "swap child failed"); return; }
        int done = !WEXITSTATUS(status);
        CK(done || WEXITSTATUS(status) == 73, "swap failed at step %d", k);
        if (!done && WEXITSTATUS(status) != 73) return;
        plat_swap_recover(S); plat_swap_recover(S);
        int before = k == 1 || (!atomic && k == 2);
        CK(before ? is_old(S) : clear ? swap_has_files(S) == 0 : is_new(), "exchange=%d clear=%d step %d: complete save", atomic, clear, k);
        if (atomic && k > 1) CK(is_old(N), "atomic swap retains every old slot");
        CK(!there(P1) && !there(P2) && is(own, "note", "mine") && is(undo, "note", "mine too") && is_old(undo), "recovery keeps both neighbors");
        if (done) { CK(atomic ? k == 3 : k > 4, "ran through both sides of the decision"); return; }
    }
}

int main(void) {
    char t[400]; snprintf(t, sizeof t, "%s/swap_tree_XXXXXX", getenv("TMPDIR") ? getenv("TMPDIR") : "/tmp"); if (!mkdtemp(t)) { perror(t); return 2; }
    snprintf(S, sizeof S, "%s/save", t); snprintf(N, sizeof N, "%s.new", S); snprintf(P1, sizeof P1, "%s.pend1", S); snprintf(P2, sizeof P2, "%s.pend2", S);
    char c[600]; snprintf(c, sizeof c, "%s/copy", t);

    setup(); CK(!plat_clone_tree(N, c), "a plain copy"); CK(is(c, "a", "new") && is(c, "sub/c", "new") && is(c, "more", "new"), "the copy holds every file");
    int n = g_calls; swap_rm_tree(c);
    for (int k = 1; k <= n; k++) { setup(); g_fail_at = k; errno = 0; int r = plat_clone_tree(N, c); CK(r == -1 && errno == EIO, "copy with read %d failing: %d errno %d", k, r, errno); swap_rm_tree(c); }

    setup(); g_close = 1; errno = 0;
    CK(plat_clone_tree(N, c) == -1 && errno == EIO, "report failure closing a copied file"); swap_rm_tree(c);
    CK(plat_rename_swap(N, S) == -1 && errno == EIO && !there(P1) && is(S, "a", "old"), "a failed marker close stops before deletion");
    g_close = 0; g_zero = 1;
    CK(plat_clone_tree(N, c) == -1 && errno == ENOSPC && g_zero == 2, "a zero write does not spin on full storage"); swap_rm_tree(c);
    g_zero = 0;
    setup(); CK(!plat_rename_swap(N, S), "a plain swap"); CK(is_new() && !there(P1) && !there(P2), "the swap is complete");
    n = g_calls; CK(n > 6, "the swap read folders (%d)", n);
    CK(ordered && retired, "first marker synced before deletion (%d), moves synced before retirement (%d)", ordered, retired);
    int nsync = dirs;
    for (int k = 1; k <= nsync; k++) {
        setup(); fail_dir = k;
        CK(plat_rename_swap(N, S) == -1, "directory sync %d failed, no success", k);
        fail_dir = 0;
        CK(there(P1) || there(P2) || is_new(), "directory sync %d: incomplete swap keeps its journal", k);
        plat_swap_recover(S);
        CK(is_new() && !there(P1) && !there(P2), "directory sync %d: recovery finishes", k);
    }
    const int skipped[] = {EINVAL, ENOTSUP, EROFS, ENOSYS, EACCES, EPERM};
    for (unsigned k = 0; k < sizeof skipped / sizeof *skipped; k++) {
        setup(); unsupported = skipped[k];
        CK(!plat_rename_swap(N, S) && is_new() && !there(P1) && !there(P2), "unsupported folder sync %d still saves", unsupported);
        CK(strstr(g_log, "going on") != NULL, "folder sync refusal was logged");
        unsupported = 0;
    }
    setup(); refuse_unlink = 1;
    CK(plat_rename_swap(N, S) == -1 && there(P2), "failure to retire a marker reaches the caller");
    plat_swap_recover(S);
    CK(there(P2) && is_new(), "two failed unlinks keep the whole save");
    refuse_unlink = 0; plat_swap_recover(S);
    CK(!there(P2) && is_new(), "retry retires the marker");
    setup(); char child[800]; snprintf(child, sizeof child, "%s/newdir", N); mkdir(child, 0755); put(child, "save", "nested");
    CK(!plat_rename_swap(N, S) && is(S, "newdir/save", "nested") && child_ordered, "sync a new folder's name before moving the only copy into it");
    setup(); swap_has_files(N); int inspected = g_calls;
    for (int k = 1; k <= n; k++) {   // a failed inspection precedes the journal, later failures leave it for recovery
        setup(); g_fail_at = k; int r = plat_rename_swap(N, S);
        CK(r == -1, "swap with read %d failing: %d", k, r);
        CK((there(P1) || there(P2)) == (k > inspected), "read %d: journal after inspection", k);
        g_fail_at = 0; plat_swap_recover(S); CK(k > inspected ? is_new() : is_old(S), "read %d: complete save", k); CK(!there(P1) && !there(P2), "read %d: the journal is gone", k);
    }
    for (int side = 0; side < 2; side++) {   // a file that cannot be looked at (on either side, or only in the new version) is not a missing file
        setup(); g_lstat_name = "a"; g_lstat_fail = side; int r = plat_rename_swap(N, S);
        CK(r == -1 && is(S, "a", "old"), "lstat failing (side %d): %d, the old file stays", side, r);
        int published = there(P1);
        g_lstat_name = NULL; plat_swap_recover(S); CK(published ? is_new() : is_old(S), "lstat failing (side %d): complete save", side);
    }
    for (int k = 1; k <= 2; k++) for (int shut = 0; shut < 2; shut++) {   // a marker that cannot be opened or read is not an empty one: dropping it would drop the commit
        setup(); const char *m = k == 1 ? P1 : P2; FILE *f = fopen(m, "w"); fputs(N, f); fclose(f); if (k == 2) { char g[800]; snprintf(g, sizeof g, "%s/gone", S); unlink(g); }
        if (shut) chmod(m, 0); else g_read_fail = 1;
        plat_swap_recover(S); CK(there(m) && is(S, "a", "old") && is(N, "a", "new"), "marker %d unreadable (%d): everything stays", k, shut);
        g_read_fail = 0; chmod(m, 0600); plat_swap_recover(S); CK(is_new() && !there(m), "marker %d readable again (%d): finished", k, shut);
    }
    setup(); g_short_write = 1; int w = plat_rename_swap(N, S); g_short_write = 0;   // half a marker would be refused at every later start
    CK(w == -1 && !there(P1) && is(S, "a", "old") && is(S, "gone", "old") && is(N, "a", "new"), "a full disk while the marker is written: %d, nothing changed, no half marker", w);
    CK(!plat_rename_swap(N, S) && is_new(), "and the next commit goes through");
    // Clear to just an empty subfolder. Interrupt every read in turn, including between two removals.
    char undo[800]; snprintf(undo, sizeof undo, "%s.re", S);
    int reads = 0, syncs = 0;
    for (int k = 0; k <= reads + syncs; k++) {
        setup(); swap_rm_tree(N); mkdir(N, 0755);
        char sub[800]; snprintf(sub, sizeof sub, "%s/sub", N); mkdir(sub, 0755);
        g_calls = 0; g_fail_at = k <= reads ? k : 0; fail_dir = k > reads ? k - reads : 0;
        int r = plat_rename_swap(N, S);
        if (!k) { reads = g_calls; syncs = dirs; }
        CK(k ? r == -1 : !r, "clear with failure at read %d or sync %d: %d", g_fail_at, fail_dir, r);
        CK(!fail_dir || dirs == fail_dir, "reached directory sync %d", fail_dir);
        g_fail_at = fail_dir = 0; plat_swap_recover(S);
        snprintf(sub, sizeof sub, "%s/sub", S);
        CK(there(sub) && (!swap_has_files(S) || (k && is_old(S))) && !there(P1) && !there(P2), "clear at step %d leaves all old slots or none", k);
        CK(!there(undo), "clear leaves no new .re folder");
    }
    setup(); swap_rm_tree(N); mkdir(N, 0755);
    char own[800]; snprintf(own, sizeof own, "%s.old", S);
    mkdir(own, 0755); put(own, "note", "mine");
    refuse_decision = 1;
    CK(plat_rename_swap(N, S) == -1 && there(P1), "a failed handoff keeps the decision");
    refuse_decision = 0; plat_swap_recover(S);
    CK(!swap_has_files(S) && !there(P1) && is(own, "note", "mine"), "finish the clear");
    // A previous clear stopped just after the decision. Its .re could equally be a player's own folder.
    setup(); swap_rm_tree(N); mkdir(N, 0755);
    CK(!plat_clone_tree(S, undo), "previous slots are still beside the save");
    put(undo, "note", "mine too"); put(S, "a", "later");
    CK(!plat_rename_swap(N, S), "clear again with .re present");
    plat_swap_recover(S);
    CK(!swap_has_files(S) && !there(P1) && !there(P2), "the later slots are all gone");
    CK(is(undo, "a", "old") && is(undo, "sub/c", "old") && is(undo, "gone", "old")
       && is(own, "note", "mine") && is(undo, "note", "mine too"), "keep both neighboring folders intact");
    for (int atomic = 0; atomic < 2; atomic++) for (int clear = 0; clear < 2; clear++) stop_swap(atomic, clear, undo, own);
    swap_rm_tree(own); swap_rm_tree(undo);
    // The other caller replaces a tainted work folder with an empty copy of the committed save.
    char work[800], copy[800], neighbor[800];
    snprintf(work, sizeof work, "%s.work", S); snprintf(copy, sizeof copy, "%s.work.re", S); snprintf(neighbor, sizeof neighbor, "%s.work.new", S);
    mkdir(work, 0755); put(work, "slot", "tainted"); mkdir(copy, 0755); mkdir(neighbor, 0755); put(neighbor, "note", "mine");
    fail_dir = 1; dirs = 0;
    CK(plat_rename_swap(copy, work) == -1 && is(work, "slot", "tainted"), "stop before replacing the work folder");
    fail_dir = 0; plat_swap_recover(work);
    CK(!swap_has_files(work) && !there(copy) && is(neighbor, "note", "mine"), "finish the reclone without reusing .new");
    swap_rm_tree(work); swap_rm_tree(neighbor);
    for (int live = 0; live < 2; live++) {
        setup(); swap_rm_tree(N); mkdir(N, 0755);
        put(t, "save.pend1", N);   // an older swap already moved all the files
        g_calls = 0; if (live) swap_has_files(N);
        g_fail_at = g_calls + 1; g_calls = 0;
        plat_swap_recover(S);
        CK(there(P1) && is(S, "a", "old") && is(S, "sub/c", "old"), "cannot list %s: refuse the old marker", live ? S : N);
        g_fail_at = 0; plat_swap_recover(S);
        CK(!there(P1) && is(S, "a", "old") && is(S, "gone", "old"), "a retry sees that the older move is done");
    }
    wipe(); rmdir(t);
    printf("t_swap_tree: %d checks, %d failed\n", checks, failed); return failed != 0;
}

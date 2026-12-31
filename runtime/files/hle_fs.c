// nn::fs: on the real device it goes through the fsp-srv service; the host connects directly to the local file system. Mount name → host directory:
//   rom   → $DM_ROMFS (default $DM_ROOT/romfs, read-only; the game parses the storage blocks in it itself)
//   save  → $DM_SAVE (must be set, pointing to this run's copy of the standard save save_ref; if unset, report a failure and abort)
//   temp  → $DM_TEMP/game_storage (DM_TEMP by default $DM_ROOT/run/platform/temp)
// Paths look like "rom:/data/x". FileHandle / DirectoryHandle are 8 bytes passed by value, here they store the host fd (FH_OUT) / DIR*.
// Struct layout follows the public Horizon ABI: DirectoryEntry = {char name[0x301], pad[3], s8 type, pad[3], s64 size} (0x310 bytes).
#include "mii_models.h"
#include "guest/hle.h"
#include "guest/arm32_hooks.h"
#include "base/front.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <stdio.h>
#include <stdatomic.h>
#include "romfs_image.h"
#include "nup_image.h"
#include "split_image.h"
#include "nx_image.h"
#include "save_sync.h"
#include "base/swap_tree.h"

// Every take-over in this file runs on the big host stack (hle_bigstack.c): path buffers are sized by PATH_MAX and one file open takes 6-7 KB of stack, while a game's save thread can have as little as 8 KB (Super Mario 3D World + Bowser's Fury)
#undef HLE_FORCE
#define HLE_FORCE HLE_FORCE_BIG

#define RES_PATH_NOT_FOUND 0x202u      // fs module 2, description 1
#define RES_PATH_EXISTS    0x402u      // fs module 2, description 2
#define RES_FS(d) (2u | (uint32_t)(d) << 9)   // fs module 2, description d
#define RES_DIR_NOT_EMPTY RES_FS(8)
#define RES_OUT_OF_RANGE  RES_FS(3005)
#define RES_NULL_ARGUMENT RES_FS(6063)
#define RES_BAD_OPEN_MODE RES_FS(6072)
#define RES_NEEDS_APPEND  RES_FS(6201)
#define RES_NO_READ       RES_FS(6202)
#define RES_NO_WRITE      RES_FS(6203)
#define RES_MOUNT_NAME_EXISTS 0x7802u   // fs module 2, description 60
#define RES_NO_SPACE      RES_FS(31)    // the console's "not enough free space" is 30 to 45 (Atmosphère fs_results.hpp); 31 for a save is from memory. Games test for the range
#define RES_ROM_WRITE     RES_FS(6364)  // changing the game's own files (Atmosphère fs_romfs_filesystem.cpp); opening one for writing is RES_BAD_OPEN_MODE
#define RES_TARGET_NOT_FOUND 0x7D402u   // fs module 2, description 1002
enum { MODE_READ = 1, MODE_WRITE = 2, MODE_APPEND = 4 };
enum { ENT_DIR = 0, ENT_FILE = 1 };
enum { DIRMODE_DIR = 1, DIRMODE_FILE = 2 };

typedef struct { char name[0x301]; uint8_t pad0[3]; int8_t type; uint8_t pad1[3]; int64_t size; } DirectoryEntry;
_Static_assert(sizeof(DirectoryEntry) == 0x310, "DirectoryEntry layout");

#define MAX_MOUNT 512   // Monster Hunter Rise mounts every add-on content it owns (aoc0 … : 252 licences in the folder) right after the first-boot settings: 16 ended in "mount table full"
// Save transactions (HLE audit items 1–3): on the real device a save can be rolled back as a whole before commit, and after a crash / kill a remount sees only the version from the last Commit.
// Host: at mount, the committed directory commit (= $DM_SAVE) is clonefile'd as a whole tree into the working directory <commit>.work (APFS copy-on-write, nearly zero cost), and the mount points at the working directory,
// all game reads and writes happen in the working directory; Commit = clonefile(work → <commit>.new), then renamex_np(RENAME_SWAP) swaps it atomically with commit, then the swapped-out old version is deleted.
// Killed at any moment, commit is either the old version or the new version, never half-written / a mix of old and new; the next mount discards leftover .work / .new.
// RomFS image (prepare/formats/romfs_image.py): DM_ROMFS may name one image file instead of a folder. Its index is read at mount; a file handle is then an entry of the image
// (IMG_HANDLE, bit 58 set, never a valid fd), read with pread at its offset in the one descriptor kept open, and a directory lists its consecutive child entries.
// One file instead of a few hundred thousand copies: a folder copy of Tears of the Kingdom's 304,000 files ran the phone's file service out of open files
#define IMG_HANDLE(mi, k) ((1ull << 58) | ((uint64_t)(mi) << 32) | (uint64_t)(k))
#define IMG_H(h) (((h) >> 58) == 1)
#define IMG_M(h) ((int)(((h) >> 32) & 0x3ffffff))
#define IMG_K(h) ((uint32_t)(h))
// On Horizon a FileHandle is a pointer to the SDK's FileAccessor, a heap object, so its low bits are clear, and a game may use them: Metroid Prime 4's file device masks
// them off (handle & ~7) before ReadFile, which read image entry 7 as entry 0 (another file, then a null pointer at boot). The guest sees the host's handle shifted
// left by 4, 16-byte aligned as AArch64 heap blocks are (the image flag then lands on bit 62, as before): FH_OUT where a handle goes to the guest, FH_IN in each call that takes one
#define FH_OUT(h) ((uint64_t)(h) << 4)
#define FH_IN(h) ((uint64_t)(h) >> 4)
typedef struct {
    char name[32]; char dir[1024]; char overlay[4096]; char commit[1024];
    romfs_img *img;                  // non-NULL: dir is a RomFS image file
    int ro;
    dev_t archive_dev;
    ino_t archive_ino;               // the launcher's file behind an fd: archive, for other names of the same RomFS
    int aoc;                         // add-on content or cache storage: Unmount releases the name (mount_releasable)
    int released;                    // entry kept for open handles or pending writes and a later mount, matched by no name (mnt_is)
    int txn_root;                    // canonical mount entry for this backing transaction, or -1
    int save;                        // mounted as save data (a transaction, or its read-only fallback): Unmount frees its name (h_fs_Unmount)
    int held;                        // a save the game mounted and has not unmounted since: another save mount of its name fails (mount_ex)
    _Atomic int poison;              // failure state belongs to this backing, not to the process
    _Atomic uint64_t first_write_ns;
} mount_t;
static mount_t g_mnt[MAX_MOUNT];   // commit non-empty = transactional save mount
static int g_nmnt;
// Whether entry m is mounted under the n-byte name s; a released entry (aoc_release) is under none
static int mnt_is(const mount_t *m, const char *s, size_t n) { return !m->released && strlen(m->name) == n && !strncmp(m->name, s, n); }
static int mnt_named(const mount_t *m, const char *name) { return mnt_is(m, name, strlen(name)); }
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t g_path_lock = PTHREAD_MUTEX_INITIALIZER;
static void path_unlock(pthread_mutex_t **m) { pthread_mutex_unlock(*m); }
#define PATH_LOCK() pthread_mutex_t *path_guard __attribute__((cleanup(path_unlock))) = &g_path_lock; pthread_mutex_lock(path_guard)
static uint8_t g_fmode[65536];              // fd → open mode
static _Atomic uint16_t g_ftxn[65536];       // fd → 1-based canonical transaction index, or 0; TXN_STALE is added when its work folder was thrown away
#define TXN_STALE 0x8000
static _Atomic int g_save_writes;           // number of writes on the save mount (shared by the injection point and the commit log)
static pthread_once_t g_save_test_once = PTHREAD_ONCE_INIT;
static int g_save_kill_n, g_save_fail_n, g_save_fail_e;
static void save_test_init(void) {
    const char *k = getenv("DM_TEST_KILL_AT"), *f = getenv("DM_TEST_FS_FAIL");
    g_save_kill_n = k && !strncmp(k, "write:", 6) ? atoi(k + 6) : 0;
    if (f && !strncmp(f, "write:", 6)) { g_save_fail_n = atoi(f + 6); const char *c = strchr(f + 6, ':'); g_save_fail_e = c ? atoi(c + 1) : ENOSPC; }
}
static pthread_rwlock_t g_txn_lock[MAX_MOUNT];
static pthread_once_t g_txn_lock_once = PTHREAD_ONCE_INIT;
static void txn_locks_init(void) { for (int i = 0; i < MAX_MOUNT; i++) pthread_rwlock_init(&g_txn_lock[i], NULL); }
static void txn_unlock(pthread_rwlock_t **m) { if (*m) pthread_rwlock_unlock(*m); }
// Write failures are refused per transaction: on the real device save space is reserved when the save is created, overwrites cannot fail, and the game does not check the return values of WriteFile / SetFileSize either, it Commits as usual after a failure
// (after injecting a failure on the 1st write, the committed save file was 0 bytes). When a host write fails (disk full etc.):
// if any save write / set-size failed between the last Commit and this Commit, this Commit is refused -- the committed version is unchanged, the working directory is discarded and re-cloned from the committed version,
// and the front end is notified (front_save_failed); the next transaction (the game's next full save rewrite) is attempted as usual and committed if it succeeds. Each backing save records its own first error.
// The same host directory can have several guest mount names, but independent
// save directories must never consume each other's failure state.
static void save_poison_txn(int txn, int e) {
    // Callers use a published, permanent mount slot. Failed fd I/O does not
    // hold the path lock, so it must not read the mutable mount count.
    if (txn < 0 || txn >= MAX_MOUNT) return;
    int z = 0;
    atomic_compare_exchange_strong(&g_mnt[txn].poison, &z, e ? e : EIO);
}
static int fd_txn(int fd) { uint16_t t = atomic_load(&g_ftxn[fd]); return t ? (t & ~TXN_STALE) - 1 : -1; }
// The work folder of transaction txn is gone (a refused commit cloned it again, or a new mount took the entry): files still open point into the deleted one. What they
// write can never be saved, so their writes fail from here on until the game opens the file again. Caller holds the transaction's lock for writing
static int txn_handles_stale(int txn) {
    int n = 0;
    for (int k = 0; k < 65536; k++) { uint16_t t = (uint16_t)(txn + 1); n += atomic_compare_exchange_strong(&g_ftxn[k], &t, (uint16_t)(t | TXN_STALE)); }
    return n;
}
// A write through such a handle: refused, and the transaction counts as failed, so the next Commit is refused too. Caller holds the transaction's lock for reading
static int stale_write(int fd, int txn) {
    if (!(atomic_load(&g_ftxn[fd]) & TXN_STALE)) return 0;
    static atomic_int n; if (atomic_fetch_add(&n, 1) < 8) LOG("[RED] save write through a file opened before the save's work folder was replaced (fd %d): refused, the game has to open it again", fd);
    save_poison_txn(txn, EIO); errno = EIO; return 1;
}
static void save_poison(int e) { // Test helper: poison the first mounted transaction.
    for (int i = 0; i < g_nmnt; i++) if (g_mnt[i].txn_root == i) { save_poison_txn(i, e); return; }
}
static int save_txn_from_path(const char *hp) {
    int best = -1;
    size_t best_n = 0, hp_n = strlen(hp);
    for (int i = 0; i < g_nmnt; i++) {
        if (g_mnt[i].txn_root != i) continue;
        size_t n = strlen(g_mnt[i].dir);
        if (n > best_n && n <= hp_n && !strncmp(hp, g_mnt[i].dir, n) && (hp[n] == '/' || !hp[n])) { best = i; best_n = n; }
    }
    return best;
}
// The default weak implementation only logs. Called on the game thread, the front end switches to the main thread itself
__attribute__((weak)) void front_save_failed(int err) { LOG("front_save_failed(errno=%d): no front end attached (default weak implementation)", err); }
// DM_FSLOG=<file>: each ReadFile logs one TSV line "seconds since boot\tguest path\toffset\tlength\tguest buffer address" (which bytes boot read, for offline reverse lookup against the manifest)
static FILE *g_fslog; static char *g_fdpath[4096]; static pthread_mutex_t g_fslog_lock = PTHREAD_MUTEX_INITIALIZER;
// DM_FSLOG names files of an image mount (a .nup package, a RomFS image) too: their handles carry (mount, entry), not an fd, so the path each entry was opened by
// is kept per mount while the log is on (it printed "?" for every read of a .nup game: a replay could not tell the files apart). Image mounts are never unmounted
// (h_fs_Unmount frees save names only), so an entry's path stays valid for the run
static char **g_imgpath[MAX_MOUNT];
static void fslog_img_open(int mi, int64_t k, const char *path) {
    if (!g_fslog || mi < 0 || mi >= MAX_MOUNT || k < 0 || !g_mnt[mi].img || (uint64_t)k >= g_mnt[mi].img->n) return;
    pthread_mutex_lock(&g_fslog_lock);
    if (!g_imgpath[mi]) g_imgpath[mi] = calloc(g_mnt[mi].img->n, sizeof(char *));
    if (g_imgpath[mi] && !g_imgpath[mi][k]) g_imgpath[mi][k] = strdup(path);
    pthread_mutex_unlock(&g_fslog_lock);
}
static const char *fslog_img_path(uint64_t h) {   // under g_fslog_lock
    int mi = IMG_M(h); uint64_t k = IMG_K(h);
    return mi < MAX_MOUNT && g_imgpath[mi] && g_mnt[mi].img && k < g_mnt[mi].img->n && g_imgpath[mi][k] ? g_imgpath[mi][k] : "?";
}
static pthread_once_t g_fslog_once = PTHREAD_ONCE_INIT;
static void fslog_init(void) {
    const char *e = getenv("DM_FSLOG");
    if (e && !(g_fslog = fopen(e, "w"))) die("cannot open DM_FSLOG %s", e);
    if (g_fslog) setvbuf(g_fslog, NULL, _IOLBF, 0);   // a time limit or crash can end a run without flushing stdio
}

static const char *envdir(const char *var, const char *rel, char *buf, size_t n) {
    const char *v = getenv(var);
    if (v) return v;
    snprintf(buf, n, "%s%s/%s", getenv("DM_ROOT") ?: getenv("HOME"), getenv("DM_ROOT") ? "" : "/dm-work", rel); return buf;
}

// Steps that end in a failed write: test injection DM_TEST_FS_FAILAT=<point>[:<count>][,...] -- in a save transaction, mountclone (clone the work directory at mount),
// reclone (reclone after a refused commit), commitsync (fsync of a commit's new version), guestname (write the guest name after a rename), renameback (rename rollback) fail with ENOSPC for the first <count> times (default 1),
// to check "no exit, committed version unchanged, next commit works" (tests/t_fs.c 6). Without the variable it costs one getenv
static int dm_fs_test_fail(const char *pt) {
    static char spec[256]; static int cnt[8]; const char *e = getenv("DM_TEST_FS_FAILAT"); if (!e || !e[0]) return 0;
    if (strcmp(spec, e)) { strlcpy(spec, e, sizeof spec); memset(cnt, 0, sizeof cnt); }   // a new set of injections starts counting from zero
    size_t L = strlen(pt); int k = 0;
    for (const char *q = spec; *q && k < 8; k++) { const char *end = strchr(q, ','); size_t n = end ? (size_t)(end - q) : strlen(q);
        if (n >= L && !strncmp(q, pt, L) && (n == L || q[L] == ':')) { int lim = n > L ? atoi(q + L + 1) : 1; if (cnt[k] < lim) { cnt[k]++; errno = ENOSPC; LOG("DM_TEST_FS_FAILAT: %s fails with ENOSPC (#%d)", pt, cnt[k]); return 1; } return 0; }
        q = end ? end + 1 : q + n; }
    return 0;
}
static int in_txn_dir(const char *hp) { return save_txn_from_path(hp); }
static int rm_tree(const char *p);
// A leftover of an earlier transaction (.work, .new, .re) goes before its name is used again. One that cannot be deleted is renamed to <path>.stale-<n> instead: the
// transaction needs the name, not the bytes, and a rename needs only the folder the save is in. Android: a save copied in over adb belongs to `shell`, and the app may
// not delete the files in its folders; the version the first commit swapped out then stayed as .new, every later commit was refused, and the next start mounted the
// save read-only (docs/reference/services.md "A leftover the app cannot delete made the save read-only"). 0, or -1 with rm_tree's errno when it can be neither deleted nor renamed
static int clear_leftover(const char *p) {
    if (access(p, F_OK) || !rm_tree(p)) return 0;
    int e = errno; char aside[1200];
    for (int n = 0; n < 100; n++) {
        snprintf(aside, sizeof aside, "%s.stale-%d", p, n);
        if (!access(aside, F_OK)) continue;
        if (rename(p, aside)) break;
        LOG("[RED] save transaction: %s could not be deleted (errno=%d): renamed to %s so that saving goes on; nothing uses it any more and it can be deleted by hand", p, e, aside);
        return 0;
    }
    errno = e; return -1;
}
// Commit durability. A commit's new version is a fresh copy (.new); the swap that makes it the save is a rename (or, on shared storage, a journal of renames whose marker
// is fsynced). Without the copy's data on the storage first, a power loss or a forced restart (the phone held off, a kernel reset) after the swap could leave the save as
// files of the right names and sizes with their data never written: zeros, or nothing. So every file and folder of .new is fsynced before the swap, and the folder holding
// the save after it. A filesystem that cannot sync (EINVAL, ENOTSUP, EROFS) is taken as it is; a file whose fsync fails otherwise (EIO, ENOSPC) refuses the commit
// The next entry of a directory, without . and ..: NULL at its end with errno 0, NULL with errno set when reading failed (readdir answers both with NULL; only errno tells them apart)
static struct dirent *dir_next(DIR *d) {
    struct dirent *e;
    do { errno = 0; e = readdir(d); } while (e && (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")));
    return e;
}
static int sync_tree(const char *p) {
    struct stat st; if (lstat(p, &st)) return -1;
    if (S_ISLNK(st.st_mode)) return 0;
    if (!S_ISDIR(st.st_mode)) { int fd = open(p, O_RDONLY | O_CLOEXEC); if (fd < 0) return -1; int r = fsync(fd), e = errno; close(fd); errno = e; return sync_ok(r) ? 0 : -1; }
    DIR *d = opendir(p); if (!d) return -1;
    struct dirent *e; char c[1100]; int rc = 0;
    while (!rc && (e = dir_next(d))) {
        if (snprintf(c, sizeof c, "%s/%s", p, e->d_name) >= (int)sizeof c) { errno = ENAMETOOLONG; rc = -1; break; }
        rc = sync_tree(c);
    }
    if (!rc && errno) rc = -1;   // the folder could not be read to its end: files of it may not be on the storage
    if (!rc) rc = sync_dir_fd(dirfd(d), 0);
    int er = errno; closedir(d); errno = er; return rc;
}
// Whether a save swap journal (plat_rename_swap's file-level fallback: <save>.pend1 / .pend2) stands beside the save
static int swap_journal_left(const char *b) {
    char m[1100]; snprintf(m, sizeof m, "%s.pend1", b); if (!access(m, F_OK) || errno != ENOENT) return 1;
    snprintf(m, sizeof m, "%s.pend2", b); return !access(m, F_OK) || errno != ENOENT;
}
// A list commit has one record beside DM_SAVE (SaveStore.recoverCommit). Only suffixes of this game's saves, never arbitrary paths.
// .commit-set: all copies are whole. .commit-move: all deletions are done, only move files still in the copies. Both passes can restart.
enum { SET_BYTES = 16 + 40 * MAX_MOUNT };
static int commit_suffix(const char *s) {
    return !strcmp(s, "_device") || (!strncmp(s, "_user_", 6) && strlen(s) == 38 && strspn(s + 6, "0123456789abcdef") == 32);
}
static int set_present(const char *p) { struct stat st; return !lstat(p, &st) || errno != ENOENT; }
static int recover_commit_set(const char *base) {
    char set[1100], move[1100], b[1100], a[1100], buf[SET_BYTES]; const char *parts[MAX_MOUNT];
    if (strlen(base) >= 1024) { errno = ENAMETOOLONG; return -1; }
    snprintf(set, sizeof set, "%s.commit-set", base); snprintf(move, sizeof move, "%s.commit-move", base);
    int start = set_present(set), moving = set_present(move);
    if (!start && !moving) return 0;
    const char *record = start ? set : move;
    struct stat st;
    if ((start && moving) || lstat(record, &st) || !S_ISREG(st.st_mode) || st.st_size <= 0 || st.st_size >= SET_BYTES) goto bad;
    int fd = open(record, O_RDONLY | O_NOFOLLOW | O_CLOEXEC); if (fd < 0) return -1;
    ssize_t len = read(fd, buf, sizeof buf); close(fd);   // NOLINT(clang-analyzer-unix.BlockInCriticalSection): a save set is recovered under the path lock, so no one sees it half moved
    if (len != st.st_size || buf[len - 1] != '\n' || memchr(buf, 0, len)) goto bad;
    buf[len] = 0;
    char *line = strchr(buf, '\n'); *line++ = 0;
    int n = 0;
    while (*line) {
        char *end = strchr(line, '\n'); *end = 0;
        if (n == MAX_MOUNT || (strcmp(line, "main") && !commit_suffix(line))) goto bad;
        const char *s = !strcmp(line, "main") ? "" : line;
        for (int j = 0; j < n; j++) if (!strcmp(s, parts[j])) goto bad;
        parts[n++] = s;
        snprintf(b, sizeof b, "%s%s", base, s); snprintf(a, sizeof a, "%s.new", b);
        if (lstat(b, &st) || !S_ISDIR(st.st_mode) || lstat(a, &st) || !S_ISDIR(st.st_mode) || swap_journal_left(b)) goto bad;
        line = end + 1;
    }
    char head[32]; snprintf(head, sizeof head, "commit\t%d", n);
    if (n < 2 || strcmp(buf, head)) goto bad;
    if (sync_dir_of(record)) return -1;
    for (int stage = start ? 1 : 2; stage <= 2; stage++) {
        for (int j = 0; j < n; j++) {
            snprintf(b, sizeof b, "%s%s", base, parts[j]); snprintf(a, sizeof a, "%s.new", b);
            if (stage == 1 ? swap_stage1(a, b, sync_one) : swap_stage2(a, b, sync_one)) return -1;
        }
        if (stage == 1 && (rename(set, move) || sync_dir_of(move))) return -1;
    }
    if (unlink(move) || sync_dir_of(move)) return -1;
    for (int j = 0; j < n; j++) { snprintf(a, sizeof a, "%s%s.new", base, parts[j]); rmdir(a); }
    return 0;
bad:
    errno = EINVAL; return -1;
}
// Under the path lock. A failed move also protects the copies against another Commit in the same run.
static int commit_pending;
static int commit_base(char *base) {
    const char *d = getenv("DM_SAVE");
    if (!d || !*d || strlcpy(base, d, 1024) >= 1024) { errno = ENAMETOOLONG; return -1; }
    size_t n = strlen(base); while (n > 1 && base[n - 1] == '/') base[--n] = 0;
    return 0;
}
static int finish_commit_set(void) {
    char base[1024]; if (commit_base(base)) return -1;
    commit_pending = recover_commit_set(base) != 0;
    if (commit_pending) LOG("[RED] save commit: cannot finish the list beside %s (errno=%d), keeping its journal and copies", base, errno);
    return commit_pending ? -1 : 0;
}
// Only the launcher knows both parts of a restore until it hands them off to .pend2.
static int restore_left(const char *dir) {
    char set[1100]; snprintf(set, sizeof set, "%s.restore-set", dir);
    if (!set_present(set)) return 0;
    LOG("[RED] save mount: the launcher must finish %s first", set); return 1;
}
static int save_set_mount(void) { PATH_LOCK(); char base[1024]; return commit_base(base) || restore_left(base) || finish_commit_set(); }
// Reads and checks a RomFS image's header and index; NULL (and a red line) when it is not a complete image. A NUP container package
// ("<file>.nup[:<selector>]", nup_image.h, platform/android/NUP.md) opens as an image too
static romfs_img *img_open(const char *path) {
#ifdef DM_NXFORMAT
    if (nx_image_is_spec(path)) {
        char why[256] = "";
        romfs_img *m = nx_image_open(path, why, sizeof why);
        if (m) LOGQ(fs, "fs NX %s: %llu entries, 16 MiB block cache", path, (unsigned long long)m->n);
        else LOG("[RED] fs NX %s: %s", path, why);
        return m;
    }
#endif
    if (nup_is_spec(path)) {
        char why[256] = ""; romfs_img *m = nup_image_open(path, why, sizeof why);
        if (m) LOGQ(fs, "fs NUP %s: %llu entries, %llu zstd files (cache %llu MiB), %llu LZ4B files (read by block)", path, (unsigned long long)m->n,
                   (unsigned long long)((nup_aux *)m->aux)->nz, (unsigned long long)(((nup_aux *)m->aux)->budget >> 20), (unsigned long long)((nup_aux *)m->aux)->nb);
        else LOG("[RED] fs NUP %s: %s (errno=%d)", path, why, errno);
        return m;
    }
    const char *first = getenv("DM_SPLIT_VOLUME");
    if (first && *first && getenv("DM_ROMFS") && !strcmp(path, getenv("DM_ROMFS")))   // NOLINT(clang-analyzer-unix.cstring.NullArg): checked in the same condition, the environment does not change in between
        return split_image_open(path, first);
    romfs_img *m = romfs_image_open(path);
    if (m) LOGQ(fs, "fs RomFS image %s: %llu entries", path, (unsigned long long)m->n);
    else LOG("[RED] fs RomFS image %s is not a complete image (copied in part? errno=%d)", path, errno);
    if (m && m->damaged) LOG("[RED] fs RomFS image %s: damaged files %llu: the image marks them as failing a hash check when it was made; a crash or a wrong picture may come from their bytes", path, (unsigned long long)m->damaged);
    return m;
}
// The entry a path names in an image: each component is a binary search of its directory's children, which the packer sorted by name (bytes, a shorter prefix first)
static int64_t img_find(const romfs_img *m, const char *rest) {
    uint64_t k = 0;
    while (*rest) {
        while (*rest == '/') rest++;
        if (!*rest) break;
        const char *end = strchr(rest, '/'); if (!end) end = rest + strlen(rest);
        size_t len = end - rest;
        if (!(len == 1 && rest[0] == '.')) {
            if (m->e[k].type) { errno = ENOTDIR; return -1; }
            uint64_t lo = m->e[k].a, hi = lo + m->e[k].b; int found = 0;
            while (lo < hi) {
                uint64_t mid = lo + (hi - lo) / 2; const img_ent *x = &m->e[mid];
                int c = memcmp(m->names + x->name, rest, x->nlen < len ? x->nlen : len);
                if (!c) c = (x->nlen > len) - (x->nlen < len);
                if (!c) { k = mid; found = 1; break; }
                if (c < 0) lo = mid + 1; else hi = mid;
            }
            if (!found) { errno = ENOENT; return -1; }
        }
        rest = end;
    }
    return (int64_t)k;
}
// Horizon's file system accessor turns each backslash in a path into a slash before it normalizes the path (FileSystemAccessor::SetUpPath, InitializeWithReplaceBackslash),
// on every mount but the PC host's: Metroid Prime 4 (SDK 19) names its RomFS files rom:\StartupUI.pak. Each guest path resolver takes p through here first: p itself, or
// its copy in buf with slashes (a path too long for buf is left as it is, and is not found)
static const char *fwd_slashes(const char *p, char *buf, size_t n) {
    if (!p || !strchr(p, '\\') || strlen(p) >= n) return p;
    size_t i = 0; for (; p[i]; i++) buf[i] = p[i] == '\\' ? '/' : p[i];
    buf[i] = 0; return buf;
}
static int norm_rest(const char *rest, char *out, size_t n);
static int rom_overlay_path(const mount_t *m, const char *rest, char *out, size_t n);
// REDengine reads its startup options from bin/commandline.txt; a Switch 2 package has the file at the RomFS root (The Witcher 3: without its options the game stops before the first
// picture). Only for a file that is missing where it was asked for, in an image with that engine's Switch 2 shader cache. After nxnative, through 3decker-NX 7311f1f9
static int64_t img_red_options(const romfs_img *m, const char *rest) {   // -1 with errno set: none
    while (*rest == '/') rest++;
    int64_t k = -1;
    if (!strcmp(rest, "bin/commandline.txt") && img_find(m, "content/content0/shaderswitch2.cache") >= 0) k = img_find(m, "commandline.txt");
    if (k < 0) { errno = ENOENT; return -1; }
    static _Atomic int said; if (!atomic_exchange(&said, 1)) LOGQ(fs, "fs bin/commandline.txt is the commandline.txt at the RomFS root");
    errno = 0; return k;
}
// A path on an image mount: returns 1 with the mount in *mi and the entry in *k (-1 with errno set when there is none); 0 for a path on any other mount, or one an overlay folder (DM_ROMFS_OVERLAY) has, which then opens as a host file
static int img_path(const char *p, int *mi, int64_t *k) {
    PATH_LOCK(); char fwd[1024]; p = fwd_slashes(p, fwd, sizeof fwd); const char *c = p ? strchr(p, ':') : NULL; if (!c) return 0;
    size_t ln = c - p;
    for (int i = 0; i < g_nmnt; i++) {
        if (!mnt_is(&g_mnt[i], p, ln)) continue;
        if (!g_mnt[i].img) return 0;
        char normed[1024]; const char *rest = c + 1; *mi = i;
        if (strstr(rest, "/.")) { if (!norm_rest(rest, normed, sizeof normed)) { *k = -1; return 1; } rest = normed; }
        char ov[1024]; if (g_mnt[i].overlay[0] && rom_overlay_path(&g_mnt[i], rest, ov, sizeof ov)) return 0;
        *k = img_find(g_mnt[i].img, rest);
        if (*k < 0) *k = img_red_options(g_mnt[i].img, rest);
        return 1;
    }
    return 0;
}
// A game's read-only RomFS can have several names. For the launcher's process-lifetime descriptor, share the index and
// decoder cache across identical selectors. The separate mount slots keep their own handles, overlays and trace paths.
// Called under the mount locks. Only permanent mounts share images, never the temporary opens used to inspect DLC.
static romfs_img *mount_archive(mount_t *slot, const char *spec) {
    int fd;
    struct stat st;
    if (!strcmp(slot->dir, spec) && nup_fd_spec(spec, &fd) == 1 && !fstat(fd, &st) && S_ISREG(st.st_mode) && st.st_ino) {
        slot->archive_dev = st.st_dev;
        slot->archive_ino = st.st_ino;
        for (int i = 0; i < g_nmnt; i++) {
            const mount_t *other = &g_mnt[i];
            if (other->img && !other->aoc && other->archive_dev == st.st_dev && other->archive_ino == st.st_ino &&
                !strcmp(other->dir, spec)) return other->img;
        }
    }
    return img_open(spec);
}
// soft: game files that cannot be opened answer "target not found" with a [RED] line instead of stopping the host (add-on content: the game runs without that DLC)
static Result mount_ex(const char *name, const char *dir, int ro, int txn, int soft) {
    pthread_once(&g_txn_lock_once, txn_locks_init);
    PATH_LOCK();
    // A first-mount sync can leave a pair to finish after save_set_mount ran.
    if (txn && commit_pending && finish_commit_set()) return RES_FAIL;
    pthread_mutex_lock(&g_lock);
    for (int i = 0; i < g_nmnt; i++)
        if (mnt_named(&g_mnt[i], name)) {
            // A save name stays taken until its Unmount, as on Horizon. Games run their save jobs one at a time by it: DOOM Eternal's each mount "savedir", try again every
            // 100 ms while that fails, and fill one buffer they share. Answered with success, two ran at once and one file was written with the other's bytes. After
            // 3decker-NX ec43119cc (GPL-3.0-or-later). DM_SAVE_NAME_HELD=0: a repeated mount succeeds, as before
            mount_t *m = &g_mnt[i];
            int other = txn && m->save && strcmp(m->commit[0] ? m->commit : m->dir, dir);
            const char *held = getenv("DM_SAVE_NAME_HELD");
            if (txn && m->held && (other || !(held && !strcmp(held, "0")))) {
                pthread_mutex_unlock(&g_lock);
                LOGQ(fs, "fs mount %s: the game holds this save name already: answered \"mount name already exists\"", name);
                return RES_MOUNT_NAME_EXISTS;
            }
            if (other) { m->released = 1; break; }   // keep this user's pending writes while the name points at the other save
            if (txn && m->save) m->held = 1;
            pthread_mutex_unlock(&g_lock); return RES_OK;
        }
    for (int i = 0; txn && i < g_nmnt; i++) {
        mount_t *m = &g_mnt[i];
        if (m->released && m->save && !strcmp(m->name, name) && !strcmp(m->commit[0] ? m->commit : m->dir, dir)) {
            m->released = 0; m->held = 1;
            pthread_mutex_unlock(&g_lock); return RES_OK;
        }
    }
    // A save takes an entry an Unmount freed (h_fs_Unmount: only save entries are ever freed), unless a mounted entry still shares that entry's transaction (txn_root):
    // a game that mounts and unmounts its save again and again then keeps one entry instead of filling the table. Other mounts are never unmounted: they always append
    int s = g_nmnt;
    for (int f = 0; txn && f < g_nmnt && s == g_nmnt; f++) {
        if (g_mnt[f].name[0]) continue;
        int used = 0; for (int j = 0; j < g_nmnt && !used; j++) used = g_mnt[j].name[0] && g_mnt[j].txn_root == f;
        if (!used) s = f;
    }
    if (s == g_nmnt && g_nmnt >= MAX_MOUNT) die("mount table full");
    if (s < g_nmnt) { pthread_rwlock_wrlock(&g_txn_lock[s]); txn_handles_stale(s); pthread_rwlock_unlock(&g_txn_lock[s]); }   // files left open over the Unmount
    strlcpy(g_mnt[s].name, name, sizeof g_mnt[0].name);
    g_mnt[s].ro = ro; g_mnt[s].overlay[0] = 0; g_mnt[s].commit[0] = 0;
    g_mnt[s].txn_root = -1; g_mnt[s].save = g_mnt[s].held = txn; g_mnt[s].aoc = 0; g_mnt[s].released = 0;
    atomic_store(&g_mnt[s].poison, 0);
    atomic_store(&g_mnt[s].first_write_ns, 0);
    if (!strcmp(name, "rom") && getenv("DM_ROMFS_OVERLAY"))
        strlcpy(g_mnt[s].overlay, getenv("DM_ROMFS_OVERLAY"), sizeof g_mnt[0].overlay);
    // The transaction directory cannot be set up (leftovers cannot be cleared / clone failed, which really happens on a full disk): do not exit; mount the committed directory read-only -- saves still read, every write and commit fails, the committed version is untouched, and the front end is told
    // (each of these three failures used to call die: with the phone's storage full the game exited as soon as it mounted its saves)
    int txn_err = 0, k = 0;
    while (txn && k < g_nmnt && (strcmp(g_mnt[k].commit, dir) || !g_mnt[k].name[0])) k++;   // (an unmounted entry's transaction is not taken up again: a new mount starts from the committed save)
    if (txn && k < g_nmnt) {   // a second name for a save already mounted (account and device save data are one host save): it shares that transaction, whose pending writes a new clone would drop
        strlcpy(g_mnt[s].commit, g_mnt[k].commit, sizeof g_mnt[0].commit); strlcpy(g_mnt[s].dir, g_mnt[k].dir, sizeof g_mnt[0].dir);
        g_mnt[s].txn_root = g_mnt[k].txn_root;
    } else if (txn) {
        char work[1100], neu[1100]; snprintf(work, sizeof work, "%s.work", dir); snprintf(neu, sizeof neu, "%s.new", dir);
        plat_swap_recover(dir);   // a commit killed inside the file-level swap that stands in for RENAME_EXCHANGE on shared storage is finished (plat_rename_swap)
        mkdir(dir, 0755);
        const char *why = NULL;
        // A journal the recovery could not finish (its [RED] line says why) still names <save>.new: clearing that copy below would leave the save as the half-swapped
        // mix for good. Both stay as they are, and the save mounts read-only
        if (swap_journal_left(dir)) { errno = EBUSY; why = "an unfinished save swap journal is left beside it (the line above says why; the save and its .new are kept as they are)"; }
        else if (clear_leftover(work)) why = "cannot clear the work directory left over from last time";
        else if (clear_leftover(neu)) why = "cannot clear the .new left over from last time";
        else if (dm_fs_test_fail("mountclone") || plat_clone_tree(dir, work))   // ENOTSUP: HFS+ and exFAT can neither clone nor swap directories (RENAME_SWAP), so no transaction can work on them
            why = errno == ENOTSUP ? "the save folder's filesystem cannot clone directories (save transactions need APFS: set DM_SAVE to a folder on an APFS volume)" : "cloning the work directory failed";
        if (why) { txn_err = errno ? errno : EIO; g_mnt[s].ro = 1; strlcpy(g_mnt[s].dir, dir, sizeof g_mnt[0].dir);
            LOG("[RED] save transaction: %s (%s, errno=%d) -- mounting the committed directory %s read-only instead: saves cannot be written this session, the committed version is unchanged", why, work, txn_err, dir); }
        else {
            strlcpy(g_mnt[s].commit, dir, sizeof g_mnt[0].commit);
            g_mnt[s].txn_root = s;
            atomic_store(&g_mnt[s].poison, 0);
            atomic_store(&g_mnt[s].first_write_ns, 0);
            strlcpy(g_mnt[s].dir, work, sizeof g_mnt[0].dir); }
    } else strlcpy(g_mnt[s].dir, dir, sizeof g_mnt[0].dir);
    g_mnt[s].img = NULL;
    struct stat ist;
    if (ro && !txn) {   // game files: a RomFS folder, or a RomFS image file in its place
        // A path that is neither is a stale or mistyped one (an old run command still naming the RomFS folder a rebuild replaced with RomFS.img): stop here, not at the game's
        // first failed read (Echoes of Wisdom crashed 0.3 s after nnMain, GitHub issue #615). Add-on content and system data check their own paths before they mount
        const char *bad = NULL;
        if (nup_is_spec(dir) || nx_image_is_spec(dir)) {
            g_mnt[s].img = soft ? img_open(dir) : mount_archive(&g_mnt[s], dir);
            if (!g_mnt[s].img) bad = "cannot be opened as a game archive (the log line above says why)";
        } else if (stat(dir, &ist) || !(S_ISDIR(ist.st_mode) || S_ISREG(ist.st_mode))) bad = "are missing: neither a folder nor a RomFS image";
        else if (S_ISREG(ist.st_mode) && !(g_mnt[s].img = img_open(dir))) bad = "are not a complete RomFS image";
        if (bad && soft) {
            pthread_mutex_unlock(&g_lock);
            LOG("[RED] fs mount %s: the files %s %s: answered \"target not found\"", name, dir, bad);
            return RES_TARGET_NOT_FOUND;
        }
        if (bad) die("the game files %s (%s:) %s%s", dir, name, bad, strstr(bad, "missing") ? " (the rom mount is DM_ROMFS, or $DM_ROOT/romfs when DM_ROMFS is unset)" : "");
    }
    int reused = s < g_nmnt; if (!reused) g_nmnt++;
    char shown[sizeof g_mnt[0].dir]; strlcpy(shown, txn ? g_mnt[s].dir : dir, sizeof shown); int ov = g_mnt[s].overlay[0] != 0;   // read under the lock: an Unmount and a later mount may take the entry again
    pthread_mutex_unlock(&g_lock);
    if (txn_err) front_save_failed(txn_err);
    if (!ro && !txn) mkdir(dir, 0755);
    LOGQ(fs, "fs mount %s: → %s%s%s%s", name, shown, ro || txn_err ? " (read-only)" : txn ? " (transactional save: work directory, swapped in atomically on Commit)" : "", ov ? " (overlay first)" : "", reused ? " (an unmounted entry taken again)" : "");
    return RES_OK;
}
static Result mount(const char *name, const char *dir, int ro) { return mount_ex(name, dir, ro, 0, 0); }

// Add-on content under a name the game gives back. On Horizon Unmount releases the name and the next mount under it gets the add-on it names: Pokémon Friends'
// AocVersionCheker mounts each add-on as "AVCtitle", reads its AocVersion/AocVersion_<label>.json and unmounts it. The host's table keeps its entries, as an open
// image file names its entry by index (IMG_HANDLE): Unmount marks an add-on's entry released (aoc_release; it keeps its name for the log, and no name lookup matches it, mnt_is), and a later mount of the same image takes that entry back,
// so cycling through the add-ons does not grow the table. A name still in use keeps its target, as mount_ex does for every mount.
// Cache storage is released the same way: a game with several storages mounts them in turn under one name, and a kept name went on naming the first one's folder
static Result mount_releasable(const char *name, const char *dir, int ro) {
    {
        PATH_LOCK(); pthread_mutex_lock(&g_lock);
        int back = -1;
        for (int i = 0; i < g_nmnt; i++) {
            if (mnt_named(&g_mnt[i], name)) { pthread_mutex_unlock(&g_lock); return RES_OK; }
            if (g_mnt[i].aoc && g_mnt[i].released && !strcmp(g_mnt[i].dir, dir)) back = i;
        }
        if (back >= 0) {
            strlcpy(g_mnt[back].name, name, sizeof g_mnt[0].name); g_mnt[back].released = 0;
            pthread_mutex_unlock(&g_lock);
            LOGQ(fs, "fs mount %s: → %s (the entry it had before its unmount)", name, dir);
            return RES_OK;
        }
        pthread_mutex_unlock(&g_lock);
    }
    Result r = mount_ex(name, dir, ro, 0, ro);   // mount_ex logs it (soft: files that no longer open answer "target not found")
    if (r == RES_OK) {
        PATH_LOCK(); pthread_mutex_lock(&g_lock);
        for (int i = g_nmnt - 1; i >= 0; i--) if (mnt_named(&g_mnt[i], name)) { g_mnt[i].aoc = 1; break; }
        pthread_mutex_unlock(&g_lock);
    }
    return r;
}
// Unmount of an add-on content mount: the name is released, the entry and its image stay (a handle left open still reads the image it opened). 1 if the name was one
static int aoc_release(const char *name) {
    PATH_LOCK(); pthread_mutex_lock(&g_lock);
    for (int i = 0; i < g_nmnt; i++)
        if (g_mnt[i].aoc && mnt_named(&g_mnt[i], name)) {
            g_mnt[i].released = 1;
            pthread_mutex_unlock(&g_lock);
            LOGQ(fs, "fs unmount %s: released (%s)", name, g_mnt[i].dir);
            return 1;
        }
    pthread_mutex_unlock(&g_lock);
    return 0;
}

// APFS is case-insensitive by default, Horizon paths are case-sensitive: every component is looked up exactly by guest name.
// Ordinary host names are unchanged; only when a name collides on the host is a separate physical name chosen, with the guest name stored in an xattr.
// clonefile preserves xattr, so save Commit/remount needs no separate mapping table; enumeration must not leak physical aliases.
#define FS_GUEST_NAME "org.d2rmobile.guest-name"   // the name this host has always used: existing saves carry it, so it is kept
static int guest_name(const char *parent, const char *physical, char *out, size_t n) {
    // Only the physical names chosen on a case collision (.dm-case-N) carry the xattr (set_guest_name writes it only when the physical name differs from the guest name); any other physical name is the guest name,
    // so no per-entry getxattr is needed -- that was one system call per entry when listing, seconds for the 216,000 entries Engage walks in RomFS at boot
    if (strncmp(physical, ".dm-case-", 9)) { strlcpy(out, physical, n); return 1; }
    char p[1280]; snprintf(p, sizeof p, "%s/%s", parent, physical);
    ssize_t k = plat_getxattr(p, FS_GUEST_NAME, out, n - 1);
    if (k >= 0) { out[k] = 0; return 1; }
    if (errno != PLAT_ENOATTR) return 0;
    strlcpy(out, physical, n); return 1;
}
// Name index of the directories of read-only mounts (RomFS, a save that fell back to read-only): guest name → physical name, sorted by guest name. The mount table is resident and a read-only mount does not change for the whole process,
// so each directory's index is built once at its first lookup and stays valid. The entry-by-entry comparison below calls getxattr on every entry of the parent directory for each path component:
// Engage's voice bank directories have 38,000 entries, and walking the whole RomFS at boot (9,680 directories) took about 17 s of black screen on the Mac and longer on the phone;
// in play every audio file Wwise opened also took tens of milliseconds, all while holding the global path lock. Callers all hold PATH_LOCK (like host_path_ex), so the index takes no lock of its own.
typedef struct { const char *guest, *phys; } name_ent;
typedef struct dir_index { struct dir_index *next; uint64_t hash; char *path; size_t n; name_ent *e; char *pool; } dir_index;
#define DIR_INDEX_SLOTS 8192
static dir_index *g_dir_index[DIR_INDEX_SLOTS];
static uint64_t fnv1a(const char *s) { uint64_t h = 1469598103934665603ull; while (*s) { h ^= (uint8_t)*s++; h *= 1099511628211ull; } return h; }
static int name_ent_cmp(const void *a, const void *b) { return strcmp(((const name_ent *)a)->guest, ((const name_ent *)b)->guest); }
// Returns NULL when it cannot be built (the directory cannot be opened, reading an entry's xattr fails); the caller then takes the original path
static const dir_index *dir_index_get(const char *dir) {
    uint64_t h = fnv1a(dir); dir_index **slot = &g_dir_index[h % DIR_INDEX_SLOTS];
    for (dir_index *x = *slot; x; x = x->next) if (x->hash == h && !strcmp(x->path, dir)) return x;
    DIR *d = opendir(dir); if (!d) return NULL;
    // First gather the names into one pool (a physical name is stored separately only when it differs from the guest name), with offsets in off[]; they become pointers once the pool stops growing
    size_t n = 0, cap = 64, plen = 0, pcap = 4096; size_t (*off)[2] = malloc(cap * sizeof *off); char *pool = malloc(pcap);
    if (!off || !pool) die("directory index allocation failed");
    struct dirent *e; char guest[0x301]; int ok = 1;
    while ((e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        if (!guest_name(dir, e->d_name, guest, sizeof guest)) { ok = 0; break; }
        size_t gl = strlen(guest) + 1, same = !strcmp(guest, e->d_name), pl = same ? 0 : strlen(e->d_name) + 1;
        if (n == cap && !(off = realloc(off, (cap *= 2) * sizeof *off))) die("directory index allocation failed");
        while (plen + gl + pl > pcap) if (!(pool = realloc(pool, pcap *= 2))) die("directory index allocation failed");
        off[n][0] = plen; memcpy(pool + plen, guest, gl); plen += gl;
        off[n][1] = same ? off[n][0] : plen; if (!same) { memcpy(pool + plen, e->d_name, pl); plen += pl; }
        n++;
    }
    closedir(d);
    if (!ok) { free(off); free(pool); return NULL; }
    dir_index *x = calloc(1, sizeof *x); if (!x || !(x->path = strdup(dir)) || !(x->e = malloc((n ? n : 1) * sizeof *x->e))) die("directory index allocation failed");
    for (size_t i = 0; i < n; i++) { x->e[i].guest = pool + off[i][0]; x->e[i].phys = pool + off[i][1]; }
    free(off); qsort(x->e, n, sizeof *x->e, name_ent_cmp);
    x->hash = h; x->n = n; x->pool = pool; x->next = *slot; *slot = x;
    return x;
}
static int path_component(char *parent, size_t n, const char *name, int create, int ro) {
    if (ro && !create) {
        const dir_index *x = dir_index_get(parent);
        if (x) {
            name_ent key = {name, NULL}; const name_ent *hit = bsearch(&key, x->e, x->n, sizeof *x->e, name_ent_cmp);
            if (!hit) { errno = ENOENT; return 0; }
            size_t len = strlen(parent), k = strlen(hit->phys);
            if (len + k + 2 > n) { errno = ENAMETOOLONG; return 0; }
            parent[len] = '/'; memcpy(parent + len + 1, hit->phys, k + 1); return 1;
        }
    }
    DIR *d = opendir(parent); if (!d) return 0;
    struct dirent *e; char physical[0x301] = "", guest[0x301];
    while ((e = dir_next(d))) {
        if (!guest_name(parent, e->d_name, guest, sizeof guest)) { int err = errno; closedir(d); errno = err; return 0; }
        if (!strcmp(guest, name)) { strlcpy(physical, e->d_name, sizeof physical); break; }
    }
    int err = errno; closedir(d);
    if (!physical[0]) {
        if (err) { errno = err; return 0; }   // the folder could not be read to its end: the name may be there
        if (!create) { errno = ENOENT; return 0; }
        strlcpy(physical, name, sizeof physical);
        char p[1280]; struct stat st;
        snprintf(p, sizeof p, "%s/%s", parent, physical);
        if (!lstat(p, &st)) { // the exact guest name does not exist, but APFS matched the physical name to another entry
            unsigned i = 0;
            do { snprintf(physical, sizeof physical, ".dm-case-%u", ++i);
                 snprintf(p, sizeof p, "%s/%s", parent, physical); } while (!lstat(p, &st));
        }
        if (errno != ENOENT) return 0;
    }
    size_t len = strlen(parent), k = strlen(physical);
    if (len + k + 2 > n) { errno = ENAMETOOLONG; return 0; }
    parent[len] = '/'; memcpy(parent + len + 1, physical, k + 1); return 1;
}
// Match romfs_image.py on folder dumps, after restoring the guest name. A directory named .listing is still game data.
static int listing_name(const char *name) { return name[0] == '.' && !strcmp(name, ".listing"); }
static int listing_file(int fd, const char *path) {
    struct stat st;
    if (fstatat(fd, path, &st, 0) || S_ISDIR(st.st_mode)) return 0;
    errno = ENOENT; return 1;
}
static int root_path(const char *root, const char *rest, char *out, size_t n) {
    strlcpy(out, root, n);
    while (*rest) {
        while (*rest == '/') rest++;
        if (!*rest) break;
        const char *end = strchr(rest, '/'); if (!end) end = rest + strlen(rest);
        size_t k = end - rest; char part[0x301];
        if (k >= sizeof part) { errno = ENAMETOOLONG; return 0; }
        memcpy(part, rest, k); part[k] = 0;
        if (!strcmp(part, "..")) { errno = ENOENT; return 0; }
        if (strcmp(part, ".") && !path_component(out, n, part, 0, 1)) return 0;   // overlay roots are all RomFS, read-only
        if (listing_name(part) && listing_file(AT_FDCWD, out)) return 0;
        rest = end;
    }
    return 1;
}
static int rom_overlay_path(const mount_t *m, const char *rest, char *out, size_t n) {
    char *roots = strdup(m->overlay);
    if (!roots) die("rom overlay path allocation failed");
    char *save = NULL;
    for (char *root = strtok_r(roots, ":", &save); root; root = strtok_r(NULL, ":", &save)) {
        char candidate[1024];
        if (root_path(root, rest, candidate, sizeof candidate) && !access(candidate, F_OK)) {
            strlcpy(out, candidate, n); free(roots); return 1;
        }
    }
    int found = !m->img && root_path(m->dir, rest, out, n) && !access(out, F_OK);   // an image base is looked up by img_path
    free(roots);
    if (found) return 1;
    errno = ENOENT; return 0;
}
// The path after the mount name is normalized lexically as Horizon's PathNormalizer does: "." is dropped, ".." goes up one level, and going above the root is an error (ResultDirectoryUnobtainable on hardware, reported here as not found).
// Metroid Dread's stream sound paths are "rom:/system/snd/../../sounds/streams/...": ".." used to be reported as not found, and Atk's stream load task got an unexpected error code and aborted (main+0x1225a8c)
static int norm_rest(const char *rest, char *out, size_t n) {
    size_t len = 0; out[0] = 0;
    while (*rest) {
        while (*rest == '/') rest++;
        if (!*rest) break;
        const char *end = strchr(rest, '/'); if (!end) end = rest + strlen(rest);
        size_t k = end - rest;
        if (k == 2 && rest[0] == '.' && rest[1] == '.') {
            if (!len) { errno = ENOENT; return 0; }
            while (len && out[len - 1] != '/') len--;
            if (len) len--;
            out[len] = 0;
        } else if (!(k == 1 && rest[0] == '.')) {
            if (len + 1 + k + 1 > n) { errno = ENAMETOOLONG; return 0; }
            out[len++] = '/'; memcpy(out + len, rest, k); len += k; out[len] = 0;
        }
        rest = end;
    }
    return 1;
}
// create only allows the last component to not exist yet; intermediate directories still need an exact match.
static int host_path_ex(const char *p, char *out, size_t n, int *ro, int create) {
    char fwd[1024]; p = fwd_slashes(p, fwd, sizeof fwd); const char *c = strchr(p, ':');
    if (!c) { errno = ENOENT; return 0; }
    size_t ln = c - p;
    for (int i = 0; i < g_nmnt; i++) {
        if (!mnt_is(&g_mnt[i], p, ln)) continue;
        if (ro) *ro = g_mnt[i].ro;
        char normed[1024]; const char *rest = c + 1;
        if (strstr(rest, "/.")) { if (!norm_rest(rest, normed, sizeof normed)) return 0; rest = normed; }   // only paths with "." components are normalized; the rest walk component by component as before
        if (g_mnt[i].overlay[0] && !create) return rom_overlay_path(&g_mnt[i], rest, out, n);
        strlcpy(out, g_mnt[i].dir, n);
        while (*rest) {
            while (*rest == '/') rest++;
            if (!*rest) break;
            const char *end = strchr(rest, '/'); if (!end) end = rest + strlen(rest);
            size_t k = end - rest; char part[0x301];
            if (k >= sizeof part) { errno = ENAMETOOLONG; return 0; }
            memcpy(part, rest, k); part[k] = 0;
            if (!strcmp(part, "..")) { errno = ENOENT; return 0; }
            const char *next = end; while (*next == '/') next++;
            if (strcmp(part, ".") && !path_component(out, n, part, create && !*next, g_mnt[i].ro)) return 0;
            if (listing_name(part) && g_mnt[i].ro && !g_mnt[i].save && listing_file(AT_FDCWD, out)) return 0;
            rest = end;
        }
        return 1;
    }
    errno = ENOENT; return 0;
}
static int host_path(const char *p, char *out, size_t n, int *ro) { return host_path_ex(p, out, n, ro, 0); }
static int set_guest_name(const char *hp, const char *path) {
    char fwd[1024]; path = fwd_slashes(path, fwd, sizeof fwd);
    const char *end = path + strlen(path); while (end > path && end[-1] == '/') end--;
    const char *start = end; while (start > path && start[-1] != '/' && start[-1] != ':') start--;
    char guest[0x301]; size_t k = end - start;
    if (k >= sizeof guest) { errno = ENAMETOOLONG; return -1; }
    memcpy(guest, start, k); guest[k] = 0;
    const char *physical = strrchr(hp, '/') + 1;
    if (strcmp(physical, guest)) return plat_setxattr(hp, FS_GUEST_NAME, guest, strlen(guest));
    if (!plat_removexattr(hp, FS_GUEST_NAME) || errno == PLAT_ENOATTR) return 0;
    return -1;
}
// When an entry came into its folder, for the order a save is listed in (dir_ordered). Best effort: without it the entry comes after those that have it
#define FS_LINKED "org.d2rmobile.linked"
static void set_linked(const char *hp) {
    static _Atomic uint64_t last; struct timespec ts; clock_gettime(CLOCK_REALTIME, &ts);
    uint64_t now = (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec, was = atomic_load(&last);
    do if (now <= was) now = was + 1; while (!atomic_compare_exchange_weak(&last, &was, now));
    plat_setxattr(hp, FS_LINKED, &now, sizeof now);
}
static Result err_res(const char *op, const char *path) {
    if (errno == ENOENT || errno == ENOTDIR || errno == EISDIR) { if (g_flag.fs) LOG("fs %s not found: %s", op, path); return RES_PATH_NOT_FOUND; }   // Logged under DM_FS=1 (the game often probes with "not found", not logged by default)
    if (errno == EEXIST) return RES_PATH_EXISTS;
    if (errno == ENOTEMPTY) return RES_DIR_NOT_EMPTY;
    int e = errno; LOG("fs %s %s failed errno=%d", op, path, e); errno = e;
    return e == ENOSPC || e == EDQUOT ? RES_NO_SPACE : RES_FAIL;
}
// A refused change to a save. When the storage refused it (full, unreadable), the save's next commit is refused too, so the old save stays: a game that deletes a file, cannot create
// the new one and commits all the same would lose both. What a console refuses as well (not found, exists, not empty, a name or size past the limits, a folder into itself) does not count
static Result change_err(const char *op, const char *path, int txn) {
    int e = errno; Result r = err_res(op, path);
    if ((r == RES_FAIL || r == RES_NO_SPACE) && e != ENAMETOOLONG && e != EFBIG && e != EINVAL && e != EXDEV) save_poison_txn(txn, e);
    return r;
}
// Name resolution shares one lock with create/rename/enumerate, aliases and xattr are published to the guest together.
#define HP_EX(path, create, change) PATH_LOCK(); char hp[1024]; int ro = 0; hp[0] = 0; \
    if (!host_path_ex(path, hp, sizeof hp, &ro, create)) return (change) ? change_err("path", path, in_txn_dir(hp)) : err_res("path", path)   // hp then holds the part that was found
#define HP(path) HP_EX(path, 0, 0)
#define HP_CHANGE(path, create) HP_EX(path, create, 1)
#define RW() if (ro) { LOG("fs write to a read-only mount: %s", hp); return RES_ROM_WRITE; }
// Create directory / create file: if the target exists, answer "already exists" as a writable mount would -- that is the only failure the game understands (the original save storage never fails to write); with a generic failure it carries on with a null handle
#define RW_CREATE() if (ro) { if (!access(hp, F_OK)) return RES_PATH_EXISTS; LOG("fs write to a read-only mount: %s", hp); return RES_ROM_WRITE; }

// ---------- Mounts only the SDK holds ----------
// A mount call the host does not take over runs in the SDK and registers in the SDK's own table (nn::fs::MountRamDisk, a file system the game implements itself). The file calls below take over every
// path, so a path on such a mount was "not found". A path whose mount the host does not hold and the SDK does goes to the SDK's own call. A file handle that call opened is a heap
// object of the SDK, above every host handle (a descriptor or an image entry, FH_OUT); a directory handle of the host starts with DIR_MAGIC. No host lock is held across the SDK's calls.
// SDK_FN gives this SDK's own definition of the function a handler takes over, with the handler's type
static int host_mounted(const char *name);
#define SDK_FN(fn, mangled) ((__typeof__(&fn))guest_sym(mangled))
#define SDK_PATH(path, fn, mangled, ...) do { if (sdk_mounted(path)) { __typeof__(&fn) f_ = SDK_FN(fn, mangled); if (f_) return f_(__VA_ARGS__); } } while (0)
#define SDK_FH(h) ((h) >= FH_OUT(0x10000) && !((h) >> 62))
#define SDK_FILE(h, fn, mangled, ...) do { if (SDK_FH(h)) { __typeof__(&fn) f_ = SDK_FN(fn, mangled); if (f_) return f_(__VA_ARGS__); } } while (0)
static int sdk_mounted(const char *path) {
    const char *c = path ? strchr(path, ':') : NULL;
    char name[16];   // Horizon's mount names have at most 15 characters
    if (!c || c == path || (size_t)(c - path) >= sizeof name) return 0;
    memcpy(name, path, (size_t)(c - path)); name[c - path] = 0;
    if (host_mounted(name)) return 0;
    void *is_mounted = guest_sym("_ZN2nn2fs9IsMountedEPKc");
    int there = is_mounted && (guest_call(is_mounted, GUEST_P(guest_text(name)), 0, 0, 0) & 1);
    if (!there || !g_is_arm32) return there;
    // ponytail: a 32-bit game's own mounts (a RAM disk) are not reached; each SDK_PATH call would need its arguments put back into 32-bit form
    LOG("[RED] fs %s: mounted by the 32-bit SDK itself, which the host does not serve", name); return 0;
}

// ---------- Mount ----------
HLE_FORCE("_ZN2nn2fs22QueryMountRomCacheSizeEPm", "fsp-srv; rom reads the host directory directly, the cache gets only the minimum size", Result, h_fs_QueryRomCache, size_t *out) { *out = 0x1000; return RES_OK; }
HLE_FORCE("_ZN2nn2fs8MountRomEPKcPvm", "fsp-srv; rom → host RomFS directory", Result, h_fs_MountRom, const char *name, void *cache, size_t sz) { dm_thread_service_request();
    (void)cache; (void)sz; char b[1024];
    Result r = mount(name, envdir("DM_ROMFS", "romfs", b, sizeof b), 1);
    if (r == RES_OK && getenv("DM_ROMFS_OVERLAY")) {
        PATH_LOCK();
        for (int i = 0; i < g_nmnt; i++) if (mnt_named(&g_mnt[i], name)) {
            strlcpy(g_mnt[i].overlay, getenv("DM_ROMFS_OVERLAY"), sizeof g_mnt[i].overlay); break;
        }
    }
    return r;
}
// SDK 19+ overloads with a program index after the name (Metroid Prime 4: Beyond; a Switch 2 Edition's program 1, which reads program 0's RomFS too: Super Mario Bros. Wonder
// mounts its own as "content" and the original's as "conorig"). Index n mounts DM_ROMFS_PROGRAM_<n> (a directory or a RomFS / .nup spec, as DM_ROMFS); without one, index 0
// is DM_ROMFS (one program, as before), and another index fails as a missing target, rather than mounting this program's files under the other's name (PR #1639 upstream)
HLE_FORCE("_ZN2nn2fs8MountRomEPKciPvm", "fsp-srv; rom of program index n → DM_ROMFS_PROGRAM_<n> (DM_ROMFS for 0)", Result, h_fs_MountRomIdx, const char *name, int idx, void *cache, size_t sz) {
    char key[64]; snprintf(key, sizeof key, "DM_ROMFS_PROGRAM_%d", idx);
    const char *dir = getenv(key);
    if (dir && *dir) { dm_thread_service_request(); return mount(name, dir, 1); }
    if (!idx) return h_fs_MountRom(name, cache, sz);
    LOG("[RED] fs::MountRom(%s, program index %d): %s is unset", name, idx, key);
    return RES_TARGET_NOT_FOUND;
}
HLE_FORCE("_ZN2nn2fs22QueryMountRomCacheSizeEPmi", "fsp-srv; the cache gets only the minimum size (overload with a program index)", Result, h_fs_QueryRomCacheIdx, size_t *out, int idx) { (void)idx; return h_fs_QueryRomCache(out); }
// Add-on content (DLC) RomFS: DM_AOC_DIR/<index>/, extracted from the player's DLC NSPs by the packing script; mounted read-only, using the directory index like rom.
// The owned index list is reported by the aoc calls in hle_misc.c from the same directory; the game only mounts indices it was given, and a missing directory answers "target not found" (fs 2-1002, as on hardware without that DLC)
// The cache a Query…CacheSize asks for is, on Horizon, the RomFS's file table as RomFsFileSystem::GetRequiredWorkingMemorySize sizes it: the directory and file hash tables (4 bytes a bucket)
// and entries (0x18 / 0x20 bytes plus the name, padded to 4). The host reads the files directly and needs no cache, but games take it from heaps sized for the real answer:
// Mario Kart 8 Deluxe mounts its add-on content (two files) with a cache from its 0x3130-byte AocHeap, and with a 4 KB answer the decryption buffer that follows came back null (main+0x87376c).
static size_t romfs_buckets(size_t n) {   // the hash table size of the RomFS builder: 3 below 3 entries, odd below 19, else the next number with no prime factor up to 17
    if (n < 3) return 3;
    if (n < 19) return n | 1;
    while (!(n % 2 && n % 3 && n % 5 && n % 7 && n % 11 && n % 13 && n % 17)) n++;
    return n;
}
static void romfs_tables(const char *dir, size_t *ndir, size_t *dbytes, size_t *nfile, size_t *fbytes, int depth) {
    DIR *d = opendir(dir); struct dirent *e; char hp[1280], g[256];
    if (!d) return;
    while ((e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..") || !guest_name(dir, e->d_name, g, sizeof g)) continue;
        if (listing_name(g) && listing_file(dirfd(d), e->d_name)) continue;
        size_t name = (strlen(g) + 3) & ~(size_t)3;
        if (e->d_type == DT_DIR) {
            ++*ndir; *dbytes += 0x18 + name;
            if (depth < 64 && snprintf(hp, sizeof hp, "%s/%s", dir, e->d_name) < (int)sizeof hp) romfs_tables(hp, ndir, dbytes, nfile, fbytes, depth + 1);
        } else { ++*nfile; *fbytes += 0x20 + name; }
    }
    closedir(d);
}
static size_t romfs_work_size(const char *dir) {
    size_t ndir = 1, dbytes = 0x18, nfile = 0, fbytes = 0;   // the root directory has an entry with an empty name
    struct stat st;
    if (nup_is_spec(dir) || nx_image_is_spec(dir) || (!stat(dir, &st) && S_ISREG(st.st_mode))) {
        romfs_img *m = img_open(dir);
        if (!m) return 0x1000;
        for (uint64_t k = 1; k < m->n; k++) {
            const img_ent *e = &m->e[k]; size_t name = (e->nlen + 3) & ~(size_t)3;
            if (e->type) { nfile++; fbytes += 0x20 + name; }
            else { ndir++; dbytes += 0x18 + name; }
        }
        romfs_image_close(m);
    } else romfs_tables(dir, &ndir, &dbytes, &nfile, &fbytes, 0);
    return 4 * romfs_buckets(ndir) + dbytes + 4 * romfs_buckets(nfile) + fbytes;
}
static int aoc_dir(char *dir, size_t n, int index) {
    const char *base = getenv("DM_AOC_DIR"); struct stat st;
    // <index>.nup: a NUP container (or a link to one) holding the add-on as an addon package; the mount picks it by index (nup_image.h "aoc/<index>").
    // A link whose target is fd:<n>/<name> names the launcher's descriptor of a .nup used where it is (nup_image.h nup_fd_spec): nothing is at that target
    for (int x = 0; x < 2; x++) {   // .nup, or .nsp: a plaintext NSP is read as a NUP file (nsp_toc.h)
        const char *ext = x ? "nsp" : "nup";
        if (!(base && *base && snprintf(dir, n, "%s/%d.%s", base, index, ext) < (int)n)) break;
        if (!stat(dir, &st) && S_ISREG(st.st_mode)) return snprintf(dir, n, "%s/%d.%s:aoc/%d", base, index, ext, index) < (int)n;
        char t[512]; ssize_t L = readlink(dir, t, sizeof t - 1); int fd;
        if (L > 0 && (t[L] = 0, nup_fd_spec(t, &fd) > 0)) return snprintf(dir, n, "%s:aoc/%d", t, index) < (int)n;
    }
    if (base && *base && snprintf(dir, n, "%s/%d.img", base, index) < (int)n && !stat(dir, &st) && S_ISREG(st.st_mode)) return 1;
    return base && *base && snprintf(dir, n, "%s/%d", base, index) < (int)n && !stat(dir, &st) && S_ISDIR(st.st_mode);
}
// Whether add-on content <index> can be mounted: its DM_AOC_DIR entry is there and, for a .nup or a RomFS image, opens as an image (a .nup: an addon package of that
// index with a RomFS, nup_image.h "aoc/<index>"; an image: complete). hle_misc.c aoc_load reports only these as owned, so a DLC that cannot be read is one [RED] line and
// the game runs as on hardware without it: a launcher link to a .nup without that add-on stopped the game with a FATAL at its mount (Forgejo #30, docs/reference/packing.md)
int dm_aoc_usable(int index) {
    char dir[1024]; struct stat st; const char *base = getenv("DM_AOC_DIR");
    if (!aoc_dir(dir, sizeof dir, index)) {
        LOG("[RED] aoc: add-on content %d in DM_AOC_DIR=%s is neither a folder, a RomFS image nor a .nup that is there: the game runs without it", index, base ? base : "unset");
        return 0;
    }
    if (nup_is_spec(dir) || (!stat(dir, &st) && S_ISREG(st.st_mode))) {
        romfs_img *m = img_open(dir);   // a red line says why when it does not open
        if (!m) { LOG("[RED] aoc: add-on content %d (%s) cannot be read (the line above says why): the game runs without it", index, dir); return 0; }
        romfs_image_close(m);
    } else if (stat(dir, &st)) {   // neither a package spec nor a path that is there: a link to the launcher's descriptor of a file whose name no reader takes
        // (it does not end in ".nup" or ".nsp", e.g. "DLC.NSP"). It counted as owned and then did not mount
        LOG("[RED] aoc: add-on content %d (%s) is neither a package, a RomFS image nor a folder that is there: the game runs without it", index, dir); return 0;
    }
    return 1;
}
HLE_FORCE("_ZN2nn2fs31QueryMountAddOnContentCacheSizeEPmi", "fsp-srv; add-on content reads the host directory directly, the cache is the size of its RomFS file table", Result, h_fs_QueryAocCache, size_t *out, int index) {
    char dir[1024];
    *out = aoc_dir(dir, sizeof dir, index) ? romfs_work_size(dir) : 0x1000;   // an index the host does not have: the earlier minimum; the mount then fails
    return RES_OK;
}
HLE_FORCE("_ZN2nn2fs17MountAddOnContentEPKciPvm", "fsp-srv; add-on content → DM_AOC_DIR/<index> (read-only)", Result, h_fs_MountAoc, const char *name, int index, void *cache, size_t sz) {
    (void)cache; (void)sz; char dir[1024];
    if (!aoc_dir(dir, sizeof dir, index)) {
        LOGQ(fs, "fs mount add-on content %s: index %d does not exist (DM_AOC_DIR=%s)", name, index, getenv("DM_AOC_DIR") ? getenv("DM_AOC_DIR") : "unset");
        return RES_TARGET_NOT_FOUND;
    }
    return mount_releasable(name, dir, 1);   // mount_ex logs it; files that no longer open answer "target not found" (soft), never a FATAL
}
// System data archives are firmware content, which the host does not have. The two Mii model archives are the host's stand-in, one directory of files in their shared layout with
// every part blank (mii_models.c), written into <DM_TEMP>_sysdata/mii and mounted read-only: the Switch's MiiModel, 0100000000000802 (Mario Kart 8 Deluxe mounts it as
// MiiResource: and builds Mii heads from it at boot, for the title screen's demo race), and the Switch 2's, 0400000000000849 (Nintendo Switch Sports Resort mounts it as MiiResource:;
// refused, the game went on with an empty Mii resource and, minutes later in two-player Avioneta, read its texture file's part sizes through a null pointer, main+0x1cdcfb4 under
// main+0x1cd2e30). Any other archive answers "target not found", as for a title that is not installed
#define SYSDATA_MIIMODEL 0x0100000000000802ull
#define SYSDATA_MIIMODEL_SW2 0x0400000000000849ull
// The Switch's archive under its Switch 2 ID: Mario Kart 8 Deluxe's Switch 2 Edition mounts this one (refused, its CharModel::Initialize faulted). After BananaNative dff7c0c5af22
// (MIT) through 3decker-NX d3e1f6348
#define SYSDATA_MIIMODEL_SW2_NX 0x0400000000000802ull
static int sysdata_dir(char *dir, size_t n, uint64_t id) {
    char t[1024];
    if ((id != SYSDATA_MIIMODEL && id != SYSDATA_MIIMODEL_SW2 && id != SYSDATA_MIIMODEL_SW2_NX) || snprintf(dir, n, "%s_sysdata/mii", envdir("DM_TEMP", "run/platform/temp", t, sizeof t)) >= (int)n) return 0;
    return dm_mii_standin(dir);
}
HLE_FORCE("_ZN2nn2fs29QueryMountSystemDataCacheSizeEPmNS_3ncm12SystemDataIdE", "fsp-srv; system data reads the host directory directly, the cache is the size of its RomFS file table", Result, h_fs_QuerySysDataCache, size_t *out, uint64_t id) {
    char dir[1024];
    *out = sysdata_dir(dir, sizeof dir, id) ? romfs_work_size(dir) : 0x1000;
    return RES_OK;
}
HLE_FORCE("_ZN2nn2fs15MountSystemDataEPKcNS_3ncm12SystemDataIdEPvm", "fsp-srv; system data: the host's stand-in for the Switch's and the Switch 2's Mii model data, nothing else", Result, h_fs_MountSysData, const char *name, uint64_t id, void *cache, size_t sz) {
    (void)cache; (void)sz; char dir[1024];
    if (!sysdata_dir(dir, sizeof dir, id)) { LOG("[RED] fs mount system data %s: the host has no %016llx", name, (unsigned long long)id); return RES_TARGET_NOT_FOUND; }
    return mount(name, dir, 1);
}
static int host_mounted(const char *name) {
    PATH_LOCK();
    for (int i = 0; name && i < g_nmnt; i++) if (mnt_named(&g_mnt[i], name)) return 1;
    return 0;
}
// IsMounted: the original SDK checks its own mount table, which the host's mounts never enter. Engage (IL2CPP) uses it to check whether "rom:" is mounted before opening a file; a "no" fails with an invalid-parameter error (0x57) and global-metadata.dat cannot be opened
HLE_FORCE("_ZN2nn2fs9IsMountedEPKc", "fsp-srv; looks up the host mount table", int, h_fs_IsMounted, const char *name) {
    if (host_mounted(name)) return 1;
    void *sdk = guest_sym("_ZN2nn2fs9IsMountedEPKc"); return name && sdk && (guest_call(sdk, GUEST_P(name), 0, 0, 0) & 1);   // a RAM disk is in the SDK's table
}   // bool in w0: 1 / 0
// IsPathMounted / GetPathLengthMax: the SDK's C library (nnmusl) checks every path with them before it calls nn::fs (sdk+0x8ef50, under open / stat / opendir), and the original SDK answers from
// its own empty mount table. Ace Attorney Investigations Collection (Unity 2022 IL2CPP): File.Exists → SystemNative_Stat → stat → open failed with no nn::fs call at all, so Addressables
// never found StreamingAssets/aa/settings.json and the game crashed on a null asset (main+0x31100ec; found by armyja, GitHub issue #18). The mount name is the part before ':', as in FindFileSystem
HLE_FORCE("_ZN2nn2fs13IsPathMountedEPKc", "fsp-srv; looks up the host mount table", int, h_fs_IsPathMounted, const char *path) {   // bool in w0: 1 / 0
    const char *c = path ? strchr(path, ':') : NULL;
    { PATH_LOCK(); for (int i = 0; c && i < g_nmnt; i++) if (mnt_is(&g_mnt[i], path, (size_t)(c - path))) return 1; }
    if (sdk_mounted(path)) return 1;
    if (g_flag.fs) LOG("fs path not mounted: %s", path ? path : "(null)");
    return 0;
}
// The length limits nnmusl checks next (sdk+0x8f17c..0x8f254): Horizon's 0x300 bytes for paths and entry names, and no separate UTF-16 limit (false skips that check)
HLE_FORCE("_ZN2nn2fs16GetPathLengthMaxEPmPKc", "fsp-srv; every host mount takes Horizon's 0x300-byte paths", Result, h_fs_GetPathLengthMax, uint64_t *out, const char *path) {
    (void)path; *out = 0x300; return RES_OK;
}
HLE_FORCE("_ZN2nn2fs21GetEntryNameLengthMaxEPmPKc", "fsp-srv; every host mount takes Horizon's 0x300-byte entry names", Result, h_fs_GetEntryNameLengthMax, uint64_t *out, const char *path) {
    (void)path; *out = 0x300; return RES_OK;
}
HLE_FORCE("_ZN2nn2fs21GetUtf16PathLengthMaxEPbPmPKc", "fsp-srv; host mounts have no UTF-16 path limit", Result, h_fs_GetUtf16PathLengthMax, uint8_t *limited, uint64_t *out, const char *path) {
    (void)path; *limited = 0; *out = 0x300; return RES_OK;
}
HLE_FORCE("_ZN2nn2fs26GetUtf16EntryNameLengthMaxEPbPmPKc", "fsp-srv; host mounts have no UTF-16 entry name limit", Result, h_fs_GetUtf16EntryNameLengthMax, uint8_t *limited, uint64_t *out, const char *path) {
    (void)path; *limited = 0; *out = 0x300; return RES_OK;
}
static int rm_tree(const char *p);
HLE_FORCE("_ZN2nn2fs21MountTemporaryStorageEPKc", "fsp-srv; temporary storage → host directory", Result, h_fs_MountTemp, const char *name) {
    // A folder of its own inside the host's temporary folder: that one also holds the pipeline caches and the shader layer, which a game that lists or empties its storage found and deleted.
    // It starts each run empty, as storage made for the running application; what an earlier run left behind made CreateFile answer that the file exists
    static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER; static int cleared;
    char t[1024], b[1100]; snprintf(b, sizeof b, "%s/game_storage", envdir("DM_TEMP", "run/platform/temp", t, sizeof t));
    pthread_mutex_lock(&mu);
    if (!cleared) { cleared = 1; if (rm_tree(b) && errno != ENOENT) LOG("[RED] fs: the temporary storage of an earlier run could not be emptied: %s", strerror(errno)); }
    pthread_mutex_unlock(&mu);
    return mount(name, b, 0);
}
// The SD card: a folder beside temporary storage. Retail games import it from shared engine code; the SDK's own version reads the fsp-srv object the host never made
HLE_FORCE("_ZN2nn2fs11MountSdCardEPKc", "fsp-srv; SD card → host directory", Result, h_fs_MountSd, const char *name) {
    char t[1024], b[1100]; snprintf(b, sizeof b, "%s_sdcard", envdir("DM_TEMP", "run/platform/temp", t, sizeof t));
    return mount_releasable(name, b, 0);
}
HLE_FORCE("_ZN2nn2fs19MountSdCardForDebugEPKc", "fsp-srv; SD card → host directory", Result, h_fs_MountSdDebug, const char *name) { return h_fs_MountSd(name); }
HLE_FORCE("_ZN2nn2fs16IsSdCardInsertedEv", "fsp-srv; the SD card is a host directory, always there", int, h_fs_SdInserted, void) { return 1; }   // bool in w0
// Cache storage (Tears of the Kingdom; its first list call opened fsp-srv and aborted in sm::Initialize): storage <index> is the host folder <temporary storage>_cache<index>,
// created when it is created or mounted
static const char *cache_dir(int index, char *b, size_t n) { char t[1024]; snprintf(b, n, "%s_cache%d", envdir("DM_TEMP", "run/platform/temp", t, sizeof t), index); return b; }
// The list and the recorded sizes: seedds/nxnative (MIT), runtime/files/hle_fs.c
// The list is the cache storages that exist, as on Horizon: a fresh run has none, and a later one finds those an earlier run created (or a player copied in). Open takes a snapshot, one readdir of the
// temporary storage's parent for the folders cache_dir names (canonical decimal, index 0..65535), in index order; Read hands it out a page at a time, Close frees it. The handle the game holds
// is a list number, never a host pointer: a closed or foreign handle finds no list
typedef struct { uint64_t id; int n, next; uint16_t *index; } cache_list;
static cache_list g_cache_lists[16];
static uint64_t g_cache_list_id;
static pthread_mutex_t g_cache_list_lock = PTHREAD_MUTEX_INITIALIZER;
static int cmp_u16(const void *a, const void *b) { return (int)*(const uint16_t *)a - (int)*(const uint16_t *)b; }
static int cache_list_scan(uint16_t **out) {
    char path[1100]; cache_dir(0, path, sizeof path); path[strlen(path) - 1] = 0;   // "<temporary storage>_cache"
    char *leaf = strrchr(path, '/'); const char *dir = ".", *prefix = path;
    if (leaf) { *leaf = 0; dir = *path ? path : "/"; prefix = leaf + 1; }
    *out = NULL; DIR *d = opendir(dir); if (!d) return 0;
    size_t pl = strlen(prefix); int n = 0, cap = 0; struct dirent *e;
    while ((e = readdir(d))) {
        const char *s = e->d_name + pl; char *end; struct stat st;
        if (strncmp(e->d_name, prefix, pl) || *s < '0' || *s > '9' || (*s == '0' && s[1])) continue;
        unsigned long i = strtoul(s, &end, 10);
        if (*end || i > 0xFFFF || fstatat(dirfd(d), e->d_name, &st, 0) || !S_ISDIR(st.st_mode)) continue;
        if (n == cap) { uint16_t *v = realloc(*out, (size_t)(cap = cap ? cap * 2 : 16) * sizeof **out); if (!v) break; *out = v; }
        (*out)[n++] = (uint16_t)i;
    }
    closedir(d);
    if (n) qsort(*out, (size_t)n, sizeof **out, cmp_u16);
    return n;
}
static cache_list *cache_list_find(uint64_t h) {   // under g_cache_list_lock
    for (size_t i = 0; h && i < sizeof g_cache_lists / sizeof *g_cache_lists; i++) if (g_cache_lists[i].id == h) return &g_cache_lists[i];
    return NULL;
}
HLE_FORCE("_ZN2nn2fs20OpenCacheStorageListEPNS0_22CacheStorageListHandleE", "fsp-srv; cache storage list: the cache folders that exist", Result, h_fs_OpenCacheList, uint64_t *h) {
    uint16_t *index; int n = cache_list_scan(&index);
    pthread_mutex_lock(&g_cache_list_lock);
    cache_list *l = NULL; for (size_t i = 0; !l && i < sizeof g_cache_lists / sizeof *g_cache_lists; i++) if (!g_cache_lists[i].id) l = &g_cache_lists[i];
    if (l) { *l = (cache_list){.id = ++g_cache_list_id, .n = n, .index = index}; *h = l->id; }
    pthread_mutex_unlock(&g_cache_list_lock);
    if (!l) { free(index); LOG("[RED] fs::OpenCacheStorageList: %zu lists open, none closed", sizeof g_cache_lists / sizeof *g_cache_lists); return RES_FAIL; }
    LOGQ(fs, "fs cache storage list: %d", n); return RES_OK;
}
HLE_FORCE("_ZN2nn2fs20ReadCacheStorageListEPiPNS0_16CacheStorageInfoENS0_22CacheStorageListHandleEi", "fsp-srv; cache storage list: the cache folders that exist", Result, h_fs_ReadCacheList,
          int *n, void *info, uint64_t h, int max) {
    pthread_mutex_lock(&g_cache_list_lock);
    cache_list *l = cache_list_find(h); *n = 0;
    for (; l && l->next < l->n && *n < max; (*n)++) {   // CacheStorageInfo: 0x20 bytes, the index (s32) first, the rest reserved (zero)
        uint8_t *e = (uint8_t *)info + (size_t)*n * 0x20; int32_t i = l->index[l->next++];
        memset(e, 0, 0x20); memcpy(e, &i, sizeof i);
    }
    pthread_mutex_unlock(&g_cache_list_lock);
    if (!l) { LOG("[RED] fs::ReadCacheStorageList: handle %#llx is no open list", (unsigned long long)h); return RES_FAIL; }
    return RES_OK;
}
HLE_FORCE("_ZN2nn2fs21CloseCacheStorageListENS0_22CacheStorageListHandleE", "fsp-srv; cache storage list", void, h_fs_CloseCacheList, uint64_t h) {
    pthread_mutex_lock(&g_cache_list_lock);
    cache_list *l = cache_list_find(h); uint16_t *index = l ? l->index : NULL;
    if (l) *l = (cache_list){0};
    pthread_mutex_unlock(&g_cache_list_lock);
    free(index);
}
// A cache storage's size is the one it was created with (GetCacheStorageSize reports it, as Horizon does): CreateCacheStorage writes it beside the folder, <folder>.size = "<data> <journal>"
// (the list skips that name). Creating one that exists keeps its record, as its size does not change; a folder with no record (made by MountCacheStorage, an older host or the player) gets none
static const char *cache_size_path(int index, char *b, size_t n) { char d[1100]; snprintf(b, n, "%s.size", cache_dir(index, d, sizeof d)); return b; }
static void cache_size_put(int index, int64_t size, int64_t journal) {
    char p[1200], t[1300]; cache_size_path(index, p, sizeof p); snprintf(t, sizeof t, "%s.tmp", p);
    if (!access(p, F_OK)) return;
    FILE *f = fopen(t, "w"); int bad = !f || fprintf(f, "%lld %lld\n", (long long)size, (long long)journal) < 0;
    if (f && fclose(f)) bad = 1;
    if (bad || rename(t, p)) { LOG("[RED] fs cache storage %d: cannot record its size in %s (%s)", index, p, strerror(errno)); unlink(t); }
}
HLE_FORCE("_ZN2nn2fs18CreateCacheStorageEill", "fsp-srv; cache storage → host directory, its size recorded beside it", Result, h_fs_CreateCache, int index, int64_t size, int64_t journal) {
    char b[1100]; cache_dir(index, b, sizeof b); LOGQ(fs, "fs create cache storage %d (%lld bytes, journal %lld) → %s", index, (long long)size, (long long)journal, b);   // not in the log line: its arguments run only while that log is on
    if (mkdir(b, 0755) && errno != EEXIST) { LOG("[RED] fs create cache storage %d: %s", index, strerror(errno)); return RES_FAIL; }
    cache_size_put(index, size, journal); return RES_OK;
}
HLE_FORCE("_ZN2nn2fs17MountCacheStorageEPKci", "fsp-srv; cache storage → host directory", Result, h_fs_MountCache, const char *name, int index) {
    char b[1100]; cache_dir(index, b, sizeof b); mkdir(b, 0755); return mount_releasable(name, b, 0);
}
HLE_FORCE("_ZN2nn2fs18DeleteCacheStorageEi", "fsp-srv; cache storage → deletes the host directory", Result, h_fs_DeleteCache, int index) {
    char b[1100]; rm_tree(cache_dir(index, b, sizeof b)); unlink(cache_size_path(index, b, sizeof b)); return RES_OK;
}
// Deleting a save by its ID: a game learns IDs only from the save list, which the host does not give, so no ID names a save here. Nothing is deleted
static Result delete_save_by_id(uint64_t id) { LOG("[YELLOW] fs DeleteSaveData %#llx: no save has this ID, nothing deleted", (unsigned long long)id); return RES_FS(1002); }
HLE_FORCE("_ZN2nn2fs14DeleteSaveDataEm", "fsp-srv; no save has an ID on the host: target not found", Result, h_fs_DeleteSaveId, uint64_t id) { return delete_save_by_id(id); }
HLE_FORCE("_ZN2nn2fs14DeleteSaveDataENS0_15SaveDataSpaceIdEm", "fsp-srv; no save has an ID on the host: target not found", Result, h_fs_DeleteSaveIdIn, int space, uint64_t id) { (void)space; return delete_save_by_id(id); }
HLE_FORCE("_ZN2nn2fs17MountCacheStorageEPKc", "fsp-srv; cache storage 0 → host directory (SDK 11 one-argument form, Monster Hunter Rise)", Result, h_fs_MountCache0, const char *name) { return h_fs_MountCache(name, 0); }
// Save data size (Monster Hunter Rise, SDK 11): the save directory has no size of its own, so it reports 256 MB of data, more than a game asks for, and a 128 MB journal: a
// journal is the smaller of the two on a console, and with both equal a game that takes data - journal as its free room found none. A game may also take the journal as the most it can write
// before a Commit (Kirby Air Riders, a 30 MB file: with 16 MB here it left the file empty and could not read its save at the next start). An extension is remembered for the run, as a game may
// read the sizes back to see that it worked.
// With the game's control data (DM_NACP_SIZES, set by the launcher: SwitchBrew NACP +0x3080 to +0x3188) a save that starts empty has the game's own sizes, as on a console, and keeps an
// extension across runs in <DM_SAVE>_sizes. A save from before that file keeps the numbers above: the game may have extended it, and would now find it too small
#define SAVE_DATA_SIZE ((int64_t)256 << 20)
#define SAVE_JOURNAL_SIZE ((int64_t)128 << 20)
typedef struct { _Atomic int64_t size, journal; } save_sizes;
static save_sizes g_user_save = {SAVE_DATA_SIZE, SAVE_JOURNAL_SIZE}, g_device_save = {SAVE_DATA_SIZE, SAVE_JOURNAL_SIZE};
enum { N_USER, N_USER_J, N_DEV, N_DEV_J, N_USER_MAX, N_USER_JMAX, N_DEV_MAX, N_DEV_JMAX, N_CACHE, N_CACHE_J, N_CACHE_MAX, N_CACHE_INDEX, N_SIZES };
static int64_t g_nacp[N_SIZES];   // 0: the game does not say
static char g_sizes_file[1100];   // "" while the sizes are the fixed ones
static pthread_once_t g_sizes_once = PTHREAD_ONCE_INIT;
static void save_sizes_write(void) {
    if (!g_sizes_file[0]) return;
    char t[1110]; snprintf(t, sizeof t, "%s.new", g_sizes_file); FILE *f = fopen(t, "w");
    int ok = f && fprintf(f, "%lld %lld %lld %lld\n", (long long)atomic_load(&g_user_save.size), (long long)atomic_load(&g_user_save.journal), (long long)atomic_load(&g_device_save.size), (long long)atomic_load(&g_device_save.journal)) > 0;
    if (f && fclose(f)) ok = 0;
    if (!ok || rename(t, g_sizes_file)) LOG("[RED] fs the save's size cannot be kept in %s: errno %d", g_sizes_file, errno);
}
static void save_sizes_init(void) {
    const char *e = getenv("DM_NACP_SIZES"), *d = getenv("DM_SAVE");
    for (int i = 0; e && i < N_SIZES; i++) { char *end; int64_t v = strtoll(e, &end, 0); if (end == e) break; g_nacp[i] = v > 0 ? v : 0; e = *end == ',' ? end + 1 : end; }
    if (!d || !*d || (!g_nacp[N_USER] && !g_nacp[N_DEV])) return;
    char file[1100]; snprintf(file, sizeof file - 6, "%s", d); size_t L = strlen(file); while (L > 1 && file[L - 1] == '/') file[--L] = 0;
    int empty = 1; DIR *dir = opendir(file); struct dirent *x;
    while (dir && (x = readdir(dir))) if (x->d_name[0] != '.') empty = 0;
    if (dir) closedir(dir);
    strcat(file, "_sizes");
    long long v[4] = {g_nacp[N_USER], g_nacp[N_USER_J], g_nacp[N_DEV], g_nacp[N_DEV_J]}; int kept = 0; FILE *f = fopen(file, "r");
    if (f) { long long k[4]; kept = fscanf(f, "%lld %lld %lld %lld", k, k + 1, k + 2, k + 3) == 4; if (kept) memcpy(v, k, sizeof v); fclose(f); }
    if (!kept && !empty) return;
    if (v[0] > 0) { atomic_store(&g_user_save.size, v[0]); atomic_store(&g_user_save.journal, v[1]); }
    if (v[2] > 0) { atomic_store(&g_device_save.size, v[2]); atomic_store(&g_device_save.journal, v[3]); }
    snprintf(g_sizes_file, sizeof g_sizes_file, "%s", file); if (!kept) save_sizes_write();
    LOG("fs save size as the game's control data says: %lld bytes, journal %lld%s", v[0], v[1], kept ? " (kept from an earlier run)" : "");
}
static Result save_sizes_get(save_sizes *s, int64_t *size, int64_t *journal) {
    pthread_once(&g_sizes_once, save_sizes_init);
    if (size) *size = atomic_load(&s->size);
    if (journal) *journal = atomic_load(&s->journal);
    return RES_OK;
}
static Result save_sizes_set(save_sizes *s, int64_t size, int64_t journal) {
    LOGQ(save, "fs extend save data to %lld bytes (journal %lld)", (long long)size, (long long)journal);
    pthread_once(&g_sizes_once, save_sizes_init);
    atomic_store(&s->size, size); atomic_store(&s->journal, journal); save_sizes_write(); return RES_OK;
}
HLE_FORCE("_ZN2nn2fs15GetSaveDataSizeEPlS1_RKNS_7account3UidE", "fsp-srv; save data size: 256 MB data + 128 MB journal, or what the game extended it to", Result, h_fs_SaveSize, int64_t *size, int64_t *journal, const void *uid) {
    (void)uid; return save_sizes_get(&g_user_save, size, journal);
}
static Result size_max(int i, int64_t *size, int64_t *journal) {
    pthread_once(&g_sizes_once, save_sizes_init);
    if (size) *size = g_nacp[i] ? g_nacp[i] : 256 << 20;
    if (journal) *journal = g_nacp[i] ? g_nacp[i + 1] : 256 << 20;
    return RES_OK;
}
// The largest save data the game may extend to (Octopath Traveler 0, SDK 19: Unreal's save system asks before its first save, about 13 minutes in; the SDK's version read the fsp-srv
// object the host never made, SIGSEGV at GetSaveDataSizeMax+0xbc), the size of a cache storage and the free space of a mount: the same 256 MB the save data size reports, more than a game asks for
HLE_FORCE("_ZN2nn2fs18GetSaveDataSizeMaxEPlS1_", "fsp-srv; largest save data size: the control data's, else 256 MB data + 256 MB journal", Result, h_fs_SaveSizeMax, int64_t *size, int64_t *journal) {
    return size_max(N_USER_MAX, size, journal);
}
// A cache storage's size is its record's (CreateCacheStorage), else the control data's; one that does not exist is not found, as on Horizon
HLE_FORCE("_ZN2nn2fs19GetCacheStorageSizeEPlS1_i", "fsp-srv; cache storage size: the size it was created with, else the control data's, else 256 MB data + 256 MB journal", Result, h_fs_CacheSize, int64_t *size, int64_t *journal, int index) {
    char b[1200]; struct stat st; if (stat(cache_dir(index, b, sizeof b), &st) || !S_ISDIR(st.st_mode)) return RES_FS(1002);
    long long s, j; FILE *f = fopen(cache_size_path(index, b, sizeof b), "r"); int own = f && fscanf(f, "%lld %lld", &s, &j) == 2;
    if (f) fclose(f);
    if (!own) return size_max(N_CACHE, size, journal);
    if (size) *size = s;
    if (journal) *journal = j;
    return RES_OK;
}
// The application's cache storage limits: the largest index and the largest data + journal size (Just Dance at boot). From the control data (+0x3188 and
// +0x3180), else fixed values no smaller than the size above
#define CACHE_INDEX_MAX 255
HLE_FORCE("_ZN2nn2fs18GetCacheStorageMaxEPiPl", "fsp-srv; cache storage limits: index 255, 512 MB of data and journal", Result, h_fs_CacheMax, int *index, int64_t *size) {
    pthread_once(&g_sizes_once, save_sizes_init); int own = g_nacp[N_CACHE_MAX] > 0;
    if (index) *index = own ? (int)g_nacp[N_CACHE_INDEX] : CACHE_INDEX_MAX;
    if (size) *size = own ? g_nacp[N_CACHE_MAX] : 512 << 20;
    return RES_OK;
}
HLE_FORCE("_ZN2nn2fs16GetFreeSpaceSizeEPlPKc", "fsp-srv; free space of a mount: 256 MB (the host directory has no size limit of its own)", Result, h_fs_FreeSpace, int64_t *out, const char *path) {
    SDK_PATH(path, h_fs_FreeSpace, "_ZN2nn2fs16GetFreeSpaceSizeEPlPKc", out, path);
    if (out) *out = 256 << 20; return RES_OK;
}
HLE_FORCE("_ZN2nn2fs17GetTotalSpaceSizeEPlPKc", "fsp-srv; total space of a mount: 512 MB (above its free space)", Result, h_fs_TotalSpace, int64_t *out, const char *path) {
    SDK_PATH(path, h_fs_TotalSpace, "_ZN2nn2fs17GetTotalSpaceSizeEPlPKc", out, path);
    if (out) *out = 512 << 20; return RES_OK;
}
HLE_FORCE("_ZN2nn2fs14ExtendSaveDataERKNS_7account3UidEll", "fsp-srv; extend save data: the host directory has no size limit", Result, h_fs_ExtendSave, const void *uid, int64_t size, int64_t journal) {
    (void)uid; return save_sizes_set(&g_user_save, size, journal);
}
// Each user's save directory (hle_account.c dm_account_save_dir): the first user's (the fixed Uid every earlier run had) is DM_SAVE, so its save stays where it was; another
// user's is DM_SAVE_user_<uid>, made by EnsureSaveData. 1 when it is DM_SAVE. The weak forms are the single user's, for programs that link this file without hle_account.c
// (the fs unit tests); the host's strong ones replace them
__attribute__((weak)) int dm_account_save_dir(const void *uid, const char *base, char *out, size_t cap) { (void)uid; snprintf(out, cap, "%s", base); return 1; }
__attribute__((weak)) int dm_account_users(void) { return 1; }
static int user_save_dir(const void *uid, char *dd, size_t cap) {
    const char *d = getenv("DM_SAVE");
    if (!d) die("DM_SAVE is not set: point it at a writable copy of a save directory");
    char b[1024]; strlcpy(b, d, sizeof b); size_t L = strlen(b); while (L > 1 && b[L - 1] == '/') b[--L] = 0;   // strip trailing slashes (.work / .new are appended at the same level)
    return dm_account_save_dir(uid, b, dd, cap);
}
static int user_save_exists(const void *uid) {   // the first user's save exists from the game's point of view (made at mount, as before); another user's once EnsureSaveData made it
    char dd[1024]; if (user_save_dir(uid, dd, sizeof dd)) return 1;
    struct stat st; return stat(dd, &st) == 0 && S_ISDIR(st.st_mode);
}
HLE_FORCE("_ZN2nn2fs14EnsureSaveDataERKNS_7account3UidE", "fsp-srv; the user's save directory (the first user's is made at mount time)", Result, h_fs_EnsureSave, const void *uid) {
    char dd[1024];
    if (user_save_dir(uid, dd, sizeof dd)) return RES_OK;
    if (mkdir(dd, 0755)) {
        if (errno == EEXIST) {
            struct stat st; if (!lstat(dd, &st)) return S_ISDIR(st.st_mode) ? RES_OK : RES_PATH_EXISTS;
        }
        return err_res("create save", dd);
    }
    LOGQ(save, "fs save data of another user made: %s", dd);
    return RES_OK;
}
// Another application's save data (Tears of the Kingdom asks by application ID and would mount it read-only): the host keeps only this game's own saves, one per user
HLE_FORCE("_ZN2nn2fs18IsSaveDataExistingENS_13ApplicationIdERKNS_7account3UidE", "fsp-srv; only this game's own save data exists, a user's once made", int, h_fs_SaveExisting, uint64_t app, const void *uid) {
    if (!app) app = DM_GAME_PROGRAM_ID;   // ApplicationId 0 is the calling application
    int r = app == DM_GAME_PROGRAM_ID && user_save_exists(uid);
    LOGQ(save, "fs asks whether save data exists: program %016llx → %s", (unsigned long long)app, app != DM_GAME_PROGRAM_ID ? "another program, no" : r ? "this game, yes" : "this game, not for this user yet");
    return r;
}
HLE_FORCE("_ZN2nn2fs21MountSaveDataReadOnlyEPKcNS_13ApplicationIdERKNS_7account3UidE", "fsp-srv; this game's own save data once made; another program's: none", Result, h_fs_MountSaveRO, const char *name, uint64_t app, const void *uid) {
    if (app && app != DM_GAME_PROGRAM_ID) { LOG("[RED] fs read-only mount of another program's save data %s: program %016llx, the host has none", name, (unsigned long long)app); return RES_TARGET_NOT_FOUND; }
    char dd[1024];
    if (!user_save_exists(uid)) return RES_TARGET_NOT_FOUND;
    if (save_set_mount()) return RES_FAIL;
    // Mounted writable: with one user an Unmount keeps the name (h_fs_Unmount), and a later MountSaveData under it must be able to write
    if (user_save_dir(uid, dd, sizeof dd)) save_sync_mount(dd, DM_GAME_ID);
    else if (restore_left(dd)) return RES_FAIL;
    return mount_ex(name, dd, 0, 1, 0);
}
HLE_FORCE("_ZN2nn2fs13MountSaveDataEPKcRKNS_7account3UidE", "fsp-srv; save data → the user's host directory (DM_SAVE for the first user)", Result, h_fs_MountSave, const char *name, const void *uid) { dm_thread_service_request();
    if (save_set_mount()) return RES_FAIL;
    // No default directory: silently landing on a directory with no characters distorts the "character select" measurement (this once caused a misjudgment). Runs always use a fresh copy of save_ref
    char dd[1024]; pthread_once(&g_sizes_once, save_sizes_init);   // before the first commit: a new save is told from an old one by its files
    if (user_save_dir(uid, dd, sizeof dd))
        save_sync_mount(dd, DM_GAME_ID);   // DM_SAVE_SYNC: the cloud's save comes in before the work directory is cloned from the committed one (save_sync.h)
    else if (restore_left(dd)) return RES_FAIL;
    else { static int once; if (!once++) LOGQ(save, "fs save data of another user: %s (save sync, DM_SAVE_SYNC, covers the first user's save only)", dd); }
    return mount_ex(name, dd, 0, 1, 0);
}
// Device save data: one save for the console instead of one per user. Animal Crossing: New Horizons keeps its island there (3.0.3's main mounts no account save data at all); the host
// has one player, so it is the host save directory with its transaction, as the account save. Its size and extension follow the account save's.
// A game that mounts both is given two saves, as on Horizon: the device save is <DM_SAVE>_device, a transaction of its own. Mario Kart 8 Deluxe mounts CommonSave (device) and then
// UserSave (account, main+0x8b0c84), and at boot its save manager deletes CommonSave:/userdata.dat (main+0x8b1910, through its file device's DeleteFile); in one shared directory that
// was UserSave's own userdata.dat, so every boot started a new save. Decided by main's imports: of the games on hand only this one imports both, and ACNH's islands stay where they are
HLE_FORCE("_ZN2nn2fs19MountDeviceSaveDataEPKc", "fsp-srv; device save data → the host save directory (one player, as the account save), or a save of its own when main mounts account save data too", Result, h_fs_MountDeviceSave, const char *name) { dm_thread_service_request();
    if (!dm_game_imports("_ZN2nn2fs13MountSaveData")) return h_fs_MountSave(name, NULL);
    if (save_set_mount()) return RES_FAIL;
    const char *d = getenv("DM_SAVE");
    if (!d) die("DM_SAVE is not set: point it at a writable copy of a save directory");
    char dd[1024]; strlcpy(dd, d, sizeof dd); size_t L = strlen(dd); while (L > 1 && dd[L - 1] == '/') dd[--L] = 0;
    save_sync_mount(dd, DM_GAME_ID);   // the cloud's save holds both, so it comes in at whichever of the two mounts first
    strlcat(dd, "_device", sizeof dd);
    return mount_ex(name, dd, 0, 1, 0);
}
HLE_FORCE("_ZN2nn2fs21GetDeviceSaveDataSizeEPlS1_", "fsp-srv; device save data size: as the account save's", Result, h_fs_DeviceSaveSize, int64_t *size, int64_t *journal) { return save_sizes_get(&g_device_save, size, journal); }
HLE_FORCE("_ZN2nn2fs20ExtendDeviceSaveDataEll", "fsp-srv; extend device save data: the host directory has no size limit", Result, h_fs_ExtendDeviceSave, int64_t size, int64_t journal) { return save_sizes_set(&g_device_save, size, journal); }
// The restore flag marks save data the system restored from a backup (cloud save data backup), which a game may check once and then clear with the commit option below; the host never restores
HLE_FORCE("_ZN2nn2fs22GetSaveDataRestoreFlagEPbPKc", "fsp-srv; save data restored from a backup: never", Result, h_fs_RestoreFlag, uint8_t *out, const char *name) { (void)name; *out = 0; return RES_OK; }
static _Atomic uint64_t g_save_commits;   // number of successful commits (used by the front end when going to background to wait for "the game's current save has been committed")
uint64_t dm_fs_commit_count(void) { return atomic_load(&g_save_commits); }
// The cloud sender's copy of a committed save (save_sync.c): a Commit holds both locks for its clone and swap, so the clone taken under them is one whole committed version
int dm_fs_clone_committed(const char *dir, const char *to) {
    PATH_LOCK(); pthread_mutex_lock(&g_lock);
    int r = commit_pending ? (errno = EBUSY, -1) : plat_clone_tree(dir, to), e = errno;
    pthread_mutex_unlock(&g_lock);
    errno = e; return r;
}
int dm_save_log_on(void) { return LOG_ON(save); }   // save_sync.c's SLOGQ lines: the "save" log group (dm.h, which save_sync.c does not include)
// Deduplicate repeated commit failures on the same .new path (e.g. a leftover directory the app lacks permission to remove) so a retry loop does not flood the log. Caller holds g_lock.
enum { COMMIT_ERR_NONE = 0, COMMIT_ERR_CLEAR, COMMIT_ERR_CLONE, COMMIT_ERR_SWAP };
#define COMMIT_ERR_MAX 32
typedef struct {
    char path[1100];
    int kind, err;
    uint64_t count, next_log;
} commit_err_t;
static commit_err_t g_commit_err[COMMIT_ERR_MAX];
static int g_ncommit_err;
static commit_err_t *commit_err_find(const char *path, int create) {
    for (int i = 0; i < g_ncommit_err; i++)
        if (!strcmp(g_commit_err[i].path, path)) return &g_commit_err[i];
    if (!create || g_ncommit_err >= COMMIT_ERR_MAX) return NULL;
    commit_err_t *e = &g_commit_err[g_ncommit_err++];
    memset(e, 0, sizeof *e);
    strlcpy(e->path, path, sizeof e->path);
    return e;
}
static void commit_err_emit(const char *path, int kind, int err) {
    if (kind == COMMIT_ERR_CLEAR) LOG("[RED] save commit: cannot clear the %s left over errno=%d (committed version unchanged)", path, err);
    else if (kind == COMMIT_ERR_CLONE) LOG("[RED] save commit: clonefile %s failed errno=%d (committed version unchanged)", path, err);
    else LOG("[RED] save commit: atomic swap failed errno=%d (committed version unchanged)", err);
}
static void commit_err_log(const char *path, int kind, int err) {
    commit_err_t *e = commit_err_find(path, 1);
    if (!e) { commit_err_emit(path, kind, err); return; }
    if (e->count && e->kind == kind && e->err == err) {
        if (++e->count == e->next_log) {
            LOG("[RED] save commit: %s still failing (errno=%d, %llu times so far)", path, err, (unsigned long long)e->count);
            e->next_log = e->next_log <= UINT64_MAX / 10 ? e->next_log * 10 : UINT64_MAX;
        }
        return;
    }
    if (e->count > 1) LOG("save commit: %s previous error (errno=%d) occurred %llu times", path, e->err, (unsigned long long)e->count);
    e->kind = kind; e->err = err; e->count = 1; e->next_log = 10;
    commit_err_emit(path, kind, err);
}
static void commit_err_clear(const char *path) {
    commit_err_t *e = commit_err_find(path, 0);
    if (!e || !e->count) return;
    if (e->count > 1) LOG("save commit: %s cleared after %llu failed attempts (last errno=%d)", path, (unsigned long long)e->count, e->err);
    e->kind = COMMIT_ERR_NONE; e->err = 0; e->count = 0; e->next_log = 0;
}
// A failed swap owns its copy until recovery finishes, including the reclone after a failed write.
static int finish_swap(const char *dir) {
    if (!swap_journal_left(dir)) return 0;
    plat_swap_recover(dir);
    if (!swap_journal_left(dir)) return 0;
    LOG("[RED] save commit: unfinished swap beside %s, keeping the journal and copy", dir);
    return -1;
}
// Both Commit overloads share this transaction engine. Caller holds the path
// and mount locks; front-end failure notification is delivered after unlocking.
static Result commit_mount_locked(int i, int *notify_error) {
    if (commit_pending && finish_commit_set()) { *notify_error = EBUSY; return RES_FAIL; }
    int txn = g_mnt[i].txn_root;
    if (txn < 0 || txn >= g_nmnt) return RES_FAIL;
    pthread_once(&g_txn_lock_once, txn_locks_init);
    pthread_rwlock_wrlock(&g_txn_lock[txn]);
    pthread_rwlock_t *txn_guard __attribute__((cleanup(txn_unlock))) = &g_txn_lock[txn];
    if (finish_swap(g_mnt[i].commit)) { *notify_error = EBUSY; return RES_FAIL; }
    uint64_t tc1 = plat_clock_ns(CLOCK_MONOTONIC), tw0 = atomic_exchange(&g_mnt[txn].first_write_ns, 0);
    int perr = atomic_exchange(&g_mnt[txn].poison, 0);
    if (perr) {                                                         // a write failed in this transaction: refuse the commit, discard the working directory
        char torn[512] = ""; size_t tl = 0; DIR *d0 = opendir(g_mnt[i].dir); struct dirent *e0;   // record files truncated to 0 bytes (the damage that would enter the save if committed as usual)
        while (d0 && (e0 = readdir(d0))) {
            if (e0->d_name[0] == '.') continue;
            char sub[1300]; snprintf(sub, sizeof sub, "%s/%s", g_mnt[i].dir, e0->d_name); DIR *d1 = opendir(sub); struct dirent *e1;
            while (d1 && (e1 = readdir(d1))) { char f[1600]; struct stat st; snprintf(f, sizeof f, "%s/%s", sub, e1->d_name);
                if (e1->d_name[0] != '.' && !stat(f, &st) && S_ISREG(st.st_mode) && !st.st_size && tl + strlen(e0->d_name) + strlen(e1->d_name) + 3 < sizeof torn)
                    tl += snprintf(torn + tl, sizeof torn - tl, " %s/%s", e0->d_name, e1->d_name); }
            if (d1) closedir(d1);
        }
        if (d0) closedir(d0);
        int nopen = 0;
        // First clone the committed version into a sibling temporary directory; once that succeeds, atomically swap it with the tainted work directory and delete the swapped-out one. If any step fails, do not exit: the work directory stays and the "tainted" mark is put back
        // (the next commit is refused again and recloning is retried); the committed version is unchanged (before, the work directory was deleted first and then recloned, and a failed clone called die, so with a full disk the process exited and the work directory was gone)
        char re[1100]; snprintf(re, sizeof re, "%s.re", g_mnt[i].dir); int rerr = 0;
        if (finish_swap(g_mnt[i].dir)) rerr = EBUSY;
        else if (clear_leftover(re)) rerr = errno ? errno : EIO;
        else if (dm_fs_test_fail("reclone") || plat_clone_tree(g_mnt[i].commit, re)) { rerr = errno ? errno : EIO; rm_tree(re); }
        else if (plat_rename_swap(re, g_mnt[i].dir)) { rerr = errno ? errno : EIO; if (!swap_journal_left(g_mnt[i].dir)) rm_tree(re); }
        else { nopen = txn_handles_stale(txn); clear_leftover(re); }    // the swapped-out tainted work directory, and the handles that point into it
        if (rerr) { save_poison_txn(txn, perr); LOG("[RED] save transaction: recloning the work directory failed errno=%d -- the work directory is left as it is and stays tainted (the next commit is refused again and retries), the committed version is unchanged", rerr); }
        LOG("[RED] save commit refused: a save write failed in this transaction errno=%d (0-byte files in the work directory: %s); the committed version is unchanged, the work directory %s%s", perr, tl ? torn + 1 : "none", rerr ? "could not be recloned (see the previous line)" : "was recloned from the committed version", nopen ? "; [RED] save files are still open" : "");
        *notify_error = perr;
        return RES_FAIL;
    }
    char neu[1100]; snprintf(neu, sizeof neu, "%s.new", g_mnt[i].commit);
    Result r = RES_OK; int cerr = 0;   // the errno a failed commit tells the player with
    if (clear_leftover(neu)) { cerr = errno; commit_err_log(neu, COMMIT_ERR_CLEAR, cerr); r = RES_FAIL; }
    else if (plat_clone_tree(g_mnt[i].dir, neu)) { cerr = errno; commit_err_log(neu, COMMIT_ERR_CLONE, cerr); r = RES_FAIL; }
    else if (dm_fs_test_fail("commitsync") || sync_tree(neu)) { cerr = errno; LOG("[RED] save commit: the new version %s could not be written to the storage (fsync errno=%d; committed version unchanged)", neu, cerr); rm_tree(neu); r = RES_FAIL; }
    else if (plat_rename_swap(neu, g_mnt[i].commit)) {
        int e = cerr = errno;
        if (swap_journal_left(g_mnt[i].commit)) LOG("[RED] save commit: the file-level swap stopped part way errno=%d: %s and its journal are kept, the next start (or commit) finishes it", e, neu);
        else { commit_err_log(neu, COMMIT_ERR_SWAP, e); rm_tree(neu); }
        r = RES_FAIL;
    } else if (sync_dir_of(g_mnt[i].commit) || sync_one(g_mnt[i].commit)) {
        cerr = errno; r = RES_FAIL;
        LOG("[RED] save commit: %s was installed but could not be synced (errno=%d)", g_mnt[i].commit, cerr);
    } else clear_leftover(neu);   // the exchange is durable before the old version goes
    // Timing readouts (integer microseconds, no floating point): how long the clone + atomic swap took; how long in total from this transaction's first save write to the end of the commit (the game writing files + the commit; 0 = no save write in this transaction)
    static int n; if (r == RES_OK) { commit_err_clear(neu); uint64_t tc2 = plat_clock_ns(CLOCK_MONOTONIC);
        ++n; LOGQ(save, "save commit #%d: %s swapped atomically into %s (%d save writes so far) (clone + swap %llu us, since this transaction's first write %llu us)", n, g_mnt[i].dir, g_mnt[i].commit, atomic_load(&g_save_writes),
            (unsigned long long)((tc2 - tc1) / 1000), (unsigned long long)(tw0 ? (tc2 - tw0) / 1000 : 0)); atomic_fetch_add(&g_save_commits, 1);
        save_sync_committed();   // wakes the cloud sender, which clones the committed save through dm_fs_clone_committed above (save_sync.h)
    }
    if (r != RES_OK) *notify_error = cerr ? cerr : EIO;   // the game may not say so itself
    return r;
}
HLE_FORCE("_ZN2nn2fs6CommitEPKc", "fsp-srv; transactional save: the whole work directory tree is cloned, then swapped atomically with the committed directory (renamex_np RENAME_SWAP)", Result, h_fs_Commit, const char *name) { dm_thread_service_request();
    if (!name || !*name || !h_fs_IsMounted(name)) { LOG("[RED] fs commit %s: not mounted, nothing was saved", name ? name : "(null)"); return RES_FAIL; }   // asked before any lock: it may ask the SDK
    PATH_LOCK(); pthread_mutex_lock(&g_lock);
    int i = 0; while (i < g_nmnt && !mnt_named(&g_mnt[i], name)) i++;
    if (i == g_nmnt || !g_mnt[i].commit[0]) {   // a mount without a transaction (cache, temporary storage, an SDK mount): nothing to commit. A save mounted read-only: nothing it was given is saved
        int lost = i < g_nmnt && g_mnt[i].save && g_mnt[i].ro;
        pthread_mutex_unlock(&g_lock);
        if (lost) LOG("[RED] save commit refused: %s could only be mounted read-only (the line at its mount says why)", name);
        return lost ? RES_FAIL : RES_OK; }
    int notify_error = 0; Result r = commit_mount_locked(i, &notify_error);
    pthread_mutex_unlock(&g_lock);
    if (notify_error) front_save_failed(notify_error);
    return r;
}
// Once this rename succeeds, recovery owns all the copies, even on a failed move.
static int journal_copies(const char *base, const char *const *paths, int n) {
    char set[1100], tmp[1100], buf[SET_BYTES]; int err = 0;
    size_t len = strlen(base), used = snprintf(buf, sizeof buf, "commit\t%d\n", n);
    for (int j = 0; j < n; j++)
        used += snprintf(buf + used, sizeof buf - used, "%s\n", paths[j][len] ? paths[j] + len : "main");
    snprintf(set, sizeof set, "%s.commit-set", base);
    snprintf(tmp, sizeof tmp, "%s.commit-XXXXXX", base);
    int fd = mkstemp(tmp);
    if (fd < 0) return -1;
    if (write(fd, buf, used) != (ssize_t)used || fsync(fd)) err = errno ?: EIO;
    if (close(fd) && !err) err = errno;
    if (!err && (sync_dir_of(set) || rename(tmp, set))) err = errno;
    if (err) { unlink(tmp); errno = err; return -1; }
    return 0;
}

#if PLAT_ANDROID
// The two copies for a send or a backup must come from the same commit.
static int clone_pair(const char *save, const char *copy) {
    char from[1100], to[1200];
    // A sender running after a restart has no in-memory record of a pair still moving.
    if (snprintf(from, sizeof from, "%s.commit-move", save) >= (int)sizeof from) { errno = ENAMETOOLONG; return -1; }
    if (commit_pending || set_present(from) || restore_left(save)) { errno = EBUSY; return -1; }
    snprintf(from, sizeof from, "%s.commit-set", save);
    if (set_present(from)) { errno = EBUSY; return -1; }
    for (int i = 0; i < 2; i++) {
        const char *suffix = i ? "_device" : "";
        if (snprintf(from, sizeof from, "%s%s", save, suffix) >= (int)sizeof from ||
                snprintf(to, sizeof to, "%s%s", copy, suffix) >= (int)sizeof to) { errno = ENAMETOOLONG; return -1; }
        if (swap_journal_left(from)) { errno = EBUSY; return -1; }
        struct stat st;
        if (lstat(from, &st)) { if (errno == ENOENT) continue; return -1; }
        if (!S_ISDIR(st.st_mode)) { errno = ENOTDIR; return -1; }
        if (plat_clone_tree(from, to)) return -1;
    }
    return 0;
}
int dm_fs_sync_pair(const char *save, const char *copy) { PATH_LOCK(); return clone_pair(save, copy); }

// A file-by-file swap empties its source. Save sync keeps a verified copy first, then uses Commit's own journal.
int dm_fs_install_sync(const char *save, const char *incoming, const char *backup, const char *hash) {
    PATH_LOCK();
    char base[1024], device[1100], src[2][1200], neu[2][1100], old[1200];
    ss_meta check;
    if (commit_base(base) || strcmp(save, base) || finish_commit_set()) return -1;
    snprintf(device, sizeof device, "%s_device", base);
    const char *paths[] = {base, device};
    if (snprintf(src[1], sizeof src[1], "%s_device", incoming) >= (int)sizeof src[1]) { errno = ENAMETOOLONG; return -1; }
    strlcpy(src[0], incoming, sizeof src[0]);
    int n = set_present(device) || set_present(src[1]) ? 2 : 1, copied = 0, r = -1;
    for (int i = 0; i < n; i++) {
        struct stat st;
        snprintf(neu[i], sizeof neu[i], "%s.new", paths[i]);
        if (swap_journal_left(paths[i]) || set_present(neu[i])) { errno = EBUSY; goto out; }
        if (mkdir(paths[i], 0755) && (errno != EEXIST || lstat(paths[i], &st) || !S_ISDIR(st.st_mode))) goto out;
        if (set_present(src[i]) ? rename(src[i], neu[i]) : mkdir(neu[i], 0755)) goto out;
        copied++;
        if (sync_tree(neu[i])) goto out;
    }
    if (*backup) {
        if (snprintf(old, sizeof old, "%s/save", backup) >= (int)sizeof old || clone_pair(save, old)
                || sync_tree(backup) || sync_dir_of(backup)) goto out;
    }
    // Do not replace a save that changed during the fetch, even if it started empty.
    if (ss_scan(*backup ? old : save, &check)) goto out;
    if (strcmp(check.hash, hash)) { errno = EBUSY; goto out; }
    if (n == 1) {
        if (plat_rename_swap(neu[0], base)) { if (swap_journal_left(base)) copied = 0; goto out; }
        r = sync_dir_of(base);
    } else {
        if (journal_copies(base, paths, n)) goto out;
        copied = 0;
        r = finish_commit_set();
    }
out:
    for (int i = 0; i < copied; i++) { int err = errno; rm_tree(neu[i]); errno = err; }
    return r;
}
#endif

// The path and mount locks serialize commits. Hold every transaction's write lock too, so fd writes cannot change a copy or poison it after the check.
static Result commit_list_locked(const int *target, int n, int *notify_error) {
    char base[1024], neu[1100]; const char *paths[MAX_MOUNT];
    int copied = 0, err = 0;
    if (commit_base(base) || finish_commit_set()) { *notify_error = EBUSY; return RES_FAIL; }
    size_t len = strlen(base);
    for (int j = 0; j < n; j++) {
        const char *b = paths[j] = g_mnt[target[j]].commit;
        if (strncmp(b, base, len) || (b[len] && !commit_suffix(b + len))) return RES_FAIL;
    }
    for (int j = 0; j < n; j++) pthread_rwlock_wrlock(&g_txn_lock[g_mnt[target[j]].txn_root]);
    for (int j = 0; j < n; j++) {
        mount_t *m = &g_mnt[target[j]];
        err = atomic_load(&g_mnt[m->txn_root].poison);
        if (err) goto out;
        if (finish_swap(m->commit)) { err = EBUSY; goto out; }
        snprintf(neu, sizeof neu, "%s.new", m->commit);
        if (clear_leftover(neu)) { err = errno; goto out; }
        copied++;
        if (plat_clone_tree(m->dir, neu) || dm_fs_test_fail("commitsync") || sync_tree(neu)) { err = errno ?: EIO; goto out; }
    }
    if (journal_copies(base, paths, n)) { err = errno; goto out; }
    copied = 0;   // the record owns every copy from here on, including on a failed move
    if (finish_commit_set()) { err = errno ?: EIO; goto out; }
    for (int j = 0; j < n; j++) atomic_store(&g_mnt[g_mnt[target[j]].txn_root].first_write_ns, 0);
    atomic_fetch_add(&g_save_commits, n);
    save_sync_committed();
out:
    for (int j = 0; j < copied; j++) { snprintf(neu, sizeof neu, "%s.new", g_mnt[target[j]].commit); rm_tree(neu); }
    for (int j = n; j-- > 0;) pthread_rwlock_unlock(&g_txn_lock[g_mnt[target[j]].txn_root]);
    if (err) { *notify_error = err; LOG("[RED] save commit: list of %d failed (errno=%d)", n, err); return RES_FAIL; }
    return RES_OK;
}
// Check the whole list first. Aliases of one save share the single-name Commit path.
// Writable mounts without a transaction (cache / temporary storage, journaled on Horizon) are already on disk: skipped, as the single-name Commit returns OK.
HLE_FORCE("_ZN2nn2fs6CommitEPKPKci", "fsp-srv; commit a validated mount list under one journal", Result, h_fs_CommitList, const char *const *names, int count) { dm_thread_service_request();
    if (count < 0 || count > MAX_MOUNT || (count && !names)) return RES_FAIL;
    if (!count) return RES_OK;
    PATH_LOCK(); pthread_mutex_lock(&g_lock);
    int target[MAX_MOUNT], n = 0, notify_error = 0; Result r = RES_FAIL;
    for (int k = 0; k < count; k++) {
        if (!names[k] || strnlen(names[k], sizeof g_mnt[0].name) == sizeof g_mnt[0].name) goto out;
        int i = 0; while (i < g_nmnt && !mnt_named(&g_mnt[i], names[k])) i++;
        if (i == g_nmnt || g_mnt[i].ro) goto out;
        if (!g_mnt[i].commit[0]) continue;
        int j = 0; while (j < n && (strcmp(g_mnt[target[j]].commit, g_mnt[i].commit) || strcmp(g_mnt[target[j]].dir, g_mnt[i].dir))) j++;
        if (j == n) target[n++] = i;
    }
    r = RES_OK;
    for (int j = 0; j < n && r == RES_OK; j++) {   // a save with a failed write: its commit refuses and says so, before another one is published
        int txn = g_mnt[target[j]].txn_root;
        if (txn < 0 || txn >= g_nmnt || atomic_load(&g_mnt[txn].poison)) { r = commit_mount_locked(target[j], &notify_error); if (r == RES_OK) r = RES_FAIL; }
    }
    if (r == RES_OK && n) r = n == 1 ? commit_mount_locked(target[0], &notify_error) : commit_list_locked(target, n, &notify_error);
out:
    pthread_mutex_unlock(&g_lock);
    if (notify_error) front_save_failed(notify_error);
    return r;
}
// The overload with a CommitOption (Animal Crossing: New Horizons 3.0.3): its only flag clears the restore flag, which the host never sets
HLE_FORCE("_ZN2nn2fs6CommitEPKcRKNS0_12CommitOptionE", "fsp-srv; same as Commit (the option only clears the restore flag)", Result, h_fs_CommitOpt, const char *name, const void *opt) { (void)opt; return h_fs_Commit(name); }
// SDK 11's old name: CommitSaveData(mount name) is the later Commit (Metroid Dread)
HLE_FORCE("_ZN2nn2fs14CommitSaveDataEPKc", "fsp-srv; same as Commit (SDK 11's old name)", Result, h_fs_CommitSaveData, const char *name) { return h_fs_Commit(name); }
// Unmount of a host mount: a save's name is freed, so the next MountSaveData under it mounts that user's save (Super Mario Bros. Wonder unmounts "save" and mounts it again
// for the user whose save file it opens: a permanent table kept the first user's save under the name, and every user's save file was the first user's). What was not committed
// is dropped, as on Horizon. An add-on content mount's name is released (aoc_release, mount_releasable: a game may mount the next add-on under it), with any number of users.
// A cache storage's is too. Other host mounts (rom, temporary storage) stay: their table entries are permanent, as before. The freed entry is taken by the next save
// mount (mount_ex), so a game that mounts and unmounts its save again and again does not fill the table.
// Only with more than one user (dm_account_users): with one, keep pending writes even if the game mounts its device save under the
// same name in between (mount_ex). DM_UNMOUNT_DROP=1 does what the console does with one user too; it
// becomes the default once games have been checked with it on a device.
// A mount call the host does not take over runs in the SDK and registers in the SDK's own table (nn::fs::MountRamDisk), and only the SDK can release it. Paper Mario: The
// Thousand-Year Door unmounts its "cache" RAM disk, frees the buffer and mounts it again, which with the entry left behind failed with MountNameAlreadyExists and aborted
// (main+0x303b74, GitHub issue #1012). The SDK's Unmount aborts on a name it does not hold, hence its IsMounted first; a name in neither table stays a no-op. No host lock is
// held across the SDK's calls, which take the SDK's own locks and free guest memory
HLE_FORCE("_ZN2nn2fs7UnmountEPKc", "fsp-srv; host mounts: an add-on content or cache storage mount releases its name, with more than one user a save's name is freed (its uncommitted writes dropped), others stay; a mount in the SDK's own table (RAM disk) is released there", void, h_fs_Unmount, const char *name) {
    if (!name) return;
    if (host_mounted(name)) {
        pthread_mutex_lock(&g_lock);
        for (int i = 0; i < g_nmnt; i++) if (mnt_named(&g_mnt[i], name)) g_mnt[i].held = 0;   // a save's name can be mounted again, its entry kept or not
        pthread_mutex_unlock(&g_lock);
        if (aoc_release(name) || (dm_account_users() < 2 && !getenv("DM_UNMOUNT_DROP"))) return;
        PATH_LOCK(); pthread_mutex_lock(&g_lock);
        for (int i = 0; i < g_nmnt; i++)
            if (g_mnt[i].save && !strcmp(g_mnt[i].name, name)) {
                LOGQ(fs, "fs unmount %s (save %s)", name, g_mnt[i].commit[0] ? g_mnt[i].commit : g_mnt[i].dir); g_mnt[i].name[0] = 0;
                int txn = g_mnt[i].txn_root, shared = 0; for (int j = 0; j < g_nmnt; j++) shared |= g_mnt[j].name[0] && g_mnt[j].txn_root == txn;
                if (txn >= 0 && !shared && atomic_load(&g_mnt[txn].first_write_ns)) LOG("fs unmount %s: the game wrote to this save without a Commit, the writes are dropped (as on the console)", name);
            }
        pthread_mutex_unlock(&g_lock);
        return;
    }
    void *sdk_is_mounted = guest_sym("_ZN2nn2fs9IsMountedEPKc");
    void *sdk_unmount = guest_sym("_ZN2nn2fs7UnmountEPKc");
    if (!sdk_is_mounted || !sdk_unmount || !(guest_call(sdk_is_mounted, GUEST_P(name), 0, 0, 0) & 0xffffffff)) return;
    LOGQ(fs, "fs unmount %s: in the SDK's own mount table, released there", name);
    guest_call(sdk_unmount, GUEST_P(name), 0, 0, 0);
}

// ---------- Files ----------
// With DM_FS: the host's time opening and reading files for the game, one line every 2 s while it reads (how much of a load the files take; on Android's shared storage each
// open goes through FUSE)
static _Atomic uint64_t g_fst_open_n, g_fst_open_ns, g_fst_read_n, g_fst_read_ns, g_fst_read_b, g_fst_last;
static void fs_stat_note(int read, uint64_t t0, uint64_t bytes) {
    uint64_t t = now_ns(), dt = t - t0;
    if (read) { atomic_fetch_add(&g_fst_read_n, 1); atomic_fetch_add(&g_fst_read_ns, dt); atomic_fetch_add(&g_fst_read_b, bytes); }
    else { atomic_fetch_add(&g_fst_open_n, 1); atomic_fetch_add(&g_fst_open_ns, dt); }
    uint64_t last = atomic_load(&g_fst_last);
    if (g_flag.fs && t - last > 2000000000ull && atomic_compare_exchange_strong(&g_fst_last, &last, t))
        LOG("[fs] up to %.1f s: %llu opens %.0f ms, %llu reads %.1f MB %.0f ms (host time opening / reading, all threads)", (t - g_t0_ns) / 1e9,
            (unsigned long long)atomic_load(&g_fst_open_n), atomic_load(&g_fst_open_ns) / 1e6, (unsigned long long)atomic_load(&g_fst_read_n),
            atomic_load(&g_fst_read_b) / 1048576.0, atomic_load(&g_fst_read_ns) / 1e6);
}
// Cumulative, for the [longframe] line's attribution (hle_nvn.c): the host's time opening and reading files for the game, all threads
void dm_fs_time(uint64_t *open_ns, uint64_t *read_ns, uint64_t *read_bytes) {
    if (open_ns) *open_ns = atomic_load(&g_fst_open_ns); if (read_ns) *read_ns = atomic_load(&g_fst_read_ns); if (read_bytes) *read_bytes = atomic_load(&g_fst_read_b);
}

// A RomFS image file named *.zs that does not begin with a zstd frame (or a skippable frame) cannot be decompressed. Such a file is served as the substitute the profile key
// romfs_substitute names for it (<damaged path>=<substitute path> pairs, image paths without the mount; DM_ROMFS_SUBST replaces the profile's list), else answered "path not found", as a file
// the dump lacks; one [RED] line names it. Ocarina of Time (Switch 2), the NUP at hand: Tex/CmnTex_Map_Soil_FairyFountain_Floor_D_Nrm.bntx.zs, Tex/Rock_WaterTemple_Gate_M_01_Nrm.bntx.zs and
// Tex/RBake_Scene_GanonStage_G_2_1_d0_t0.bntx.zs begin with 12 KB of zeros (the container's SHA-256 of them matches: they were so when it was packed; whether a retail copy has them is not known). Served as stored, the fairy fountain model that uses
// the first (Model/Land_FairyFountain_Base_A.Land_FairyFountain_Base_A_01.bfres) failed to load, and the OptimizeChangeBanc thread (main+0xf7a0) asked for it again about 22 times a second for
// the whole session: its pass over the 852 entries of the area never ended "all done", so it never went back to its 16 ms sleep (one core, ~980 ms/s, on the Mac and the iPad), and a
// ParallelDecompThread decompressed the 2.4 MB model each time (~750 ms/s). "Not found" fails the model the same way (the game then asks for the .bntx, also missing); the game's own 1x1 flat
// normal map (Tex/Dummy_Flat_Normal_CmnTex_Chara_DetailMap_Nrm.bntx.zs) in its place loads the model once, and both threads go idle: Mac CPU 412% -> 180% (medians of 5-minute runs).
// Checked once per entry, at its first open or entry type (4 bytes); DM_ROMFS_ZSTD_CHECK=0 serves such files as stored
#define IMG_ENT_ZCHECKED 0x10   // in memory only: the zstd head check has run for this entry
#define IMG_ENT_BADZSTD  0x20   // in memory only: ... and found no zstd frame at the start
#ifndef DM_GAME_ROMFS_SUBST
#define DM_GAME_ROMFS_SUBST ""
#endif
static int subst_name(const char *path, const char **donor, int *dlen) {   // the substitute romfs_substitute (or DM_ROMFS_SUBST) names for a damaged path, without the mount: 0 when none
    const char *c = strchr(path, ':'), *rest = c ? c + 1 : path, *s = getenv("DM_ROMFS_SUBST");
    while (*rest == '/') rest++;
    if (!s) s = DM_GAME_ROMFS_SUBST;
    size_t rl = strlen(rest);
    while (*s) {
        while (*s == ' ' || *s == '\t') s++;
        const char *end = s + strcspn(s, " \t"), *eq = memchr(s, '=', (size_t)(end - s));
        if (eq && (size_t)(eq - s) == rl && !memcmp(s, rest, rl)) { *donor = eq + 1; *dlen = (int)(end - eq - 1); return 1; }
        s = end;
    }
    return 0;
}
static int64_t img_subst(mount_t *m, const char *path, const char **donor, int *dlen) {   // the substitute entry for a damaged path (-1: none named, or not in the image)
    const char *d0; int dl0;
    if (!subst_name(path, &d0, &dl0)) return -1;
    if (donor) { *donor = d0; *dlen = dl0; }
    char d[1024]; snprintf(d, sizeof d, "/%.*s", dl0, d0);
    int64_t k = img_find(m->img, d);
    return k > 0 && m->img->e[k].type ? k : -1;
}
static int zstd_check_on(void) { static int on = -1; if (on < 0) { const char *e = getenv("DM_ROMFS_ZSTD_CHECK"); on = !(e && *e == '0'); } return on; }
static int zstd_head_bad(const uint8_t h[4]) {   // neither a zstd frame nor a skippable frame begins here
    uint32_t mg = (uint32_t)h[0] | (uint32_t)h[1] << 8 | (uint32_t)h[2] << 16 | (uint32_t)h[3] << 24;
    return mg != 0xFD2FB528u && (mg & 0xFFFFFFF0u) != 0x184D2A50u;
}
// The same check for a game file in a folder (a read-only mount: the RomFS folder, an overlay): a *.zs whose first 4 bytes are no zstd frame is answered as a damaged image
// entry is, with the same [RED] line (served as the substitute, a file of the same mount, when the profile names one; else "not found"). Before, a folder served it as it was and
// only the game's own decompression failed, with no line from the host (Donkey Kong Bananza logs "LoadResult = 5" for such a model, then reads its null result). It does not
// find a file cut short after a good first block (the frame is not walked). Returns the descriptor to use: fd itself, the substitute's (fd closed), or -1 (fd closed).
// Called with the path lock held (host_path)
static int folder_zcheck(int fd, const struct stat *st, const char *path) {
    size_t pl = strlen(path);
    if (!zstd_check_on() || pl <= 3 || strcmp(path + pl - 3, ".zs") || st->st_size < 4) return fd;
    uint8_t h[4];
    if (pread(fd, h, 4, 0) != 4 || !zstd_head_bad(h)) return fd;
    close(fd);
    const char *d = NULL; int dl = 0, sfd = -1;
    if (subst_name(path, &d, &dl)) {
        const char *c = strchr(path, ':');
        char sp[1024], shp[1024]; snprintf(sp, sizeof sp, "%.*s:/%.*s", c ? (int)(c - path) : 0, path, dl, d);
        if (host_path(sp, shp, sizeof shp, NULL)) sfd = open(shp, O_RDONLY);
    }
    static atomic_int n;
    if (atomic_fetch_add(&n, 1) < 64) {
        if (sfd >= 0) LOG("[RED] fs %s is not a zstd stream (begins %02x %02x %02x %02x; damaged): served as %.*s (romfs_substitute)", path, h[0], h[1], h[2], h[3], dl, d);
        else LOG("[RED] fs %s is not a zstd stream (begins %02x %02x %02x %02x; damaged): answered \"not found\"%s (DM_ROMFS_ZSTD_CHECK=0 serves it as stored)%s", path, h[0], h[1], h[2], h[3],
                 d ? ", its substitute is not in the folder" : "", h[0] | h[1] | h[2] | h[3] ? "" : "; it begins with zeros: a copy that stopped or was cut, copy the game files again");
    }
    return sfd;
}
// The immutable bits share a byte with the diagnostic flags set atomically when another handle opens the same entry.
static uint8_t img_flags(const img_ent *ent) { return __atomic_load_n(&ent->flags, __ATOMIC_RELAXED); }
// The entry to serve for entry k: k itself, a damaged file's substitute, or -1 (answered "not found")
static int64_t img_serve(mount_t *m, int64_t k, const char *path) {
    img_ent *ent = &m->img->e[k];
    const char *nm = m->img->names + ent->name;
    if (!ent->type || ent->nlen <= 3 || memcmp(nm + ent->nlen - 3, ".zs", 3)) return k;   // other files keep their flags as they are
    uint8_t f = __atomic_load_n(&ent->flags, __ATOMIC_ACQUIRE);
    if (f & IMG_ENT_ZCHECKED) return f & IMG_ENT_BADZSTD ? img_subst(m, path, NULL, NULL) : k;
    const char *d = NULL; int dl = 0;
    int64_t sub = img_subst(m, path, &d, &dl);
    if (sub >= 0) {
        LOGQ(fs, "[RED] fs %s is a known damaged file: served as %.*s (romfs_substitute)", path, dl, d);
        __atomic_fetch_or(&ent->flags, (uint8_t)(IMG_ENT_ZCHECKED | IMG_ENT_BADZSTD), __ATOMIC_RELEASE);
        return sub;
    }
    int bad = 0; int64_t r = k;
    if (zstd_check_on() && ent->b >= 4) {
        uint8_t h[4];
        int got_header = 0;
        if (m->img->reader) {
            got_header = m->img->reader(m->img->aux, ent->a, 0, h, sizeof h) == sizeof h;
        } else if (f & IMG_ENT_LZ4B) {
            got_header = nup_lz4b_entry(m->img, ent, 0, h, sizeof h);
        } else if (f & IMG_ENT_ZSTD) {
            char why[400] = "";
            const uint8_t *zbytes = nup_z_get(m->img, ent->a, why, sizeof why);
            if (zbytes) {
                memcpy(h, zbytes, 4);
                nup_z_put(m->img, ent->a);
                got_header = 1;
            }
        } else {
            got_header = romfs_image_read(m->img->fd, h, 4, (off_t)ent->a);
        }
        if (got_header) {
            bad = zstd_head_bad(h);
            if (bad) {
                d = NULL; dl = 0; r = img_subst(m, path, &d, &dl);
                if (r >= 0) LOG("[RED] fs %s is not a zstd stream (begins %02x %02x %02x %02x; damaged): served as %.*s (romfs_substitute)", path, h[0], h[1], h[2], h[3], dl, d);
                else LOG("[RED] fs %s is not a zstd stream (begins %02x %02x %02x %02x; damaged): answered \"not found\"%s (DM_ROMFS_ZSTD_CHECK=0 serves it as stored)", path, h[0], h[1], h[2], h[3], d ? ", its substitute is not in the image" : "");
            }
        }
    }
    __atomic_fetch_or(&ent->flags, (uint8_t)(IMG_ENT_ZCHECKED | (bad ? IMG_ENT_BADZSTD : 0)), __ATOMIC_RELEASE);
    return r;
}
// Xbox button labels (DM_XBOX_LABELS=1, below h_fs_GetFileOpenMode): a font archive the game opens is served patched from memory; -1 when it is not one or the patch did not apply
static int labels_open(const char *path, int mode);
// With DM_FS: every change of a file, in order, with the game's call site (a file that ends up empty or short is found by what the game asked for)
static void fs_change(const char *op, const char *path, int fd, int64_t n, const uint64_t *fp) {
    char where[400] = ""; size_t w = 0;
    for (int i = 0, k = 0; i < 24 && k < 10 && fp && !((uintptr_t)fp & 7); i++) {   // the frame chain, through the big stack's switch; a frame record lies above the one before it on a stack
        uint64_t lr = fp[1] & 0xffffffffffull; module_t *m = module_of((void *)lr);
        if (m) { w += (size_t)snprintf(where + w, sizeof where - w, " %s+%#llx", m->name, (unsigned long long)((uint8_t *)lr - m->base)); k++; if (w > sizeof where - 40) break; }
        else if (k) break;
        fp = (const uint64_t *)(fp[0] & 0xffffffffffull);
    }
    LOG("fs %s [%.2fs] %s %d: %lld, called from%s", op, (now_ns() - g_t0_ns) / 1e9, path, fd, (long long)n, where);
}
#define FS_CHANGE(op, path, fd, n) do { if (g_flag.fs) fs_change(op, path, fd, n, __builtin_frame_address(0)); } while (0)
HLE_FORCE("_ZN2nn2fs8OpenFileEPNS0_10FileHandleEPKci", "fsp-srv → open(2)", Result, h_fs_OpenFile, uint64_t *out, const char *path, int mode) { dm_thread_service_request(); SDK_PATH(path, h_fs_OpenFile, "_ZN2nn2fs8OpenFileEPNS0_10FileHandleEPKci", out, path, mode);
    if (!(mode & (MODE_READ | MODE_WRITE))) return RES_BAD_OPEN_MODE;
    if (mode & ~(MODE_READ | MODE_WRITE | MODE_APPEND)) {   // Atmosphere fs_ifilesystem.hpp OpenFile. A Switch 2 may know more bits than are public: named there and let through
        LOG("fs open %s: mode %#x has unknown bits%s", path, mode, dm_sdk_ounce() ? "" : ", refused as Horizon does");
        if (!dm_sdk_ounce()) return RES_BAD_OPEN_MODE;
    }
    pthread_once(&g_fslog_once, fslog_init);
    int mi; int64_t k; uint64_t fst0 = now_ns();
    { int lf = labels_open(path, mode); if (lf >= 0) { g_fmode[lf] = (uint8_t)mode; *out = FH_OUT(lf); return RES_OK; } }
    if (img_path(path, &mi, &k)) {
        if (k < 0) return err_res("open", path);
        if (!g_mnt[mi].img->e[k].type) return RES_PATH_NOT_FOUND;
        if (mode & (MODE_WRITE | MODE_APPEND)) { LOG("fs write to a read-only mount: %s", path); return RES_BAD_OPEN_MODE; }
        img_ent *ent = &g_mnt[mi].img->e[k];   // a damaged file is named once, at its first open
        if ((img_flags(ent) & IMG_ENT_DAMAGED) && !(__atomic_fetch_or(&ent->flags, IMG_ENT_REPORTED, __ATOMIC_RELAXED) & IMG_ENT_REPORTED))
            LOG("[RED] fs %s is marked damaged in its image (it failed a hash check when the image was made); its bytes may be wrong", path);
        if ((k = img_serve(&g_mnt[mi], k, path)) < 0) return RES_PATH_NOT_FOUND;
        ent = &g_mnt[mi].img->e[k];
        if (img_flags(ent) & IMG_ENT_ZSTD) {   // a compressed file of a NUP package: decompressed now, held until CloseFile
            char why[400] = "";
            if (!nup_z_get(g_mnt[mi].img, ent->a, why, sizeof why)) { LOG("[RED] fs %s: cannot decompress it from %s: %s", path, ((nup_aux *)g_mnt[mi].img->aux)->what, why); return RES_FAIL; }
        }
        *out = FH_OUT(IMG_HANDLE(mi, k));
        fs_stat_note(0, fst0, 0);
        fslog_img_open(mi, k, path);   // DM_FSLOG names image files
        if (g_flag.fs) LOG("fs open [%.2fs] %s mode=%d → image entry %lld", (now_ns() - g_t0_ns) / 1e9, path, mode, (long long)k);
        return RES_OK;
    }
    FS_CHANGE("asks to open", path, -1, mode);
    int writes = mode & (MODE_WRITE | MODE_APPEND);
    HP_EX(path, 0, writes);
    if (writes && ro) { LOG("fs write to a read-only mount: %s", hp); return RES_BAD_OPEN_MODE; }
    int fd = open(hp, writes ? ((mode & MODE_READ) ? O_RDWR : O_WRONLY) : O_RDONLY);
    if (fd < 0) return writes ? change_err("open", hp, in_txn_dir(hp)) : err_res("open", hp);
    struct stat st; fstat(fd, &st);
    if (S_ISDIR(st.st_mode)) { close(fd); return RES_PATH_NOT_FOUND; }
    if (ro && (fd = folder_zcheck(fd, &st, path)) < 0) return RES_PATH_NOT_FOUND;   // a damaged *.zs game file (above)
    if (fd >= (int)sizeof g_fmode) die("fd beyond the table");
    g_fmode[fd] = (uint8_t)mode; *out = FH_OUT(fd);
    if (fd == 0) LOG("[RED] fs open %s returned descriptor 0 (stdin was closed in this process): the guest sees a null handle", hp);
    { const char *c = strchr(path, ':'); size_t ln = c ? (size_t)(c - path) : 0; uint16_t token = 0;
      for (int i = 0; c && i < g_nmnt; i++) if (mnt_is(&g_mnt[i], path, ln) && g_mnt[i].txn_root >= 0) { token = (uint16_t)(g_mnt[i].txn_root + 1); break; }
      atomic_store(&g_ftxn[fd], token); }
    if (g_fslog && fd < 4096) { pthread_mutex_lock(&g_fslog_lock); free(g_fdpath[fd]); g_fdpath[fd] = strdup(path); pthread_mutex_unlock(&g_fslog_lock); }
    fs_stat_note(0, fst0, 0);
    if (g_flag.fs) LOG("fs open [%.2fs] %s mode=%d → fd %d", (now_ns() - g_t0_ns) / 1e9, path, mode, fd);
    return RES_OK;
}
// What the console refuses before it touches the file. The first few are named: a game that depends on a refused call shows here
static Result refused(const char *op, uint64_t h, int64_t off, size_t sz, Result r) {
    static atomic_int n;
    if (atomic_fetch_add(&n, 1) < 8) LOG("fs %s refused as the console does: handle %#llx offset %lld size %#zx, 2-%u", op, (unsigned long long)h, (long long)off, sz, r >> 9);
    return r;
}
static Result io_args(int64_t off, const void *buf, size_t sz) {
    if (!buf) return RES_NULL_ARGUMENT;
    return off < 0 || sz > (uint64_t)(INT64_MAX - off) ? RES_OUT_OF_RANGE : RES_OK;
}
HLE_FORCE("_ZN2nn2fs8ReadFileEPmNS0_10FileHandleElPvm", "fsp-srv → pread(2)", Result, h_fs_ReadFile, size_t *out, uint64_t h, int64_t off, void *buf, size_t sz) { dm_thread_service_request(); SDK_FILE(h, h_fs_ReadFile, "_ZN2nn2fs8ReadFileEPmNS0_10FileHandleElPvm", out, h, off, buf, sz); h = FH_IN(h);
    if (!h) { *out = 0; return RES_FAIL; }   // a file handle is an fd; 0 is stdin and never a file the game opened: the null handle the game keeps using after a failed open
    if (!sz) { *out = 0; return RES_OK; }
    Result bad = io_args(off, buf, sz); if (bad) return refused("read", h, off, sz, bad);
    if (!IMG_H(h) && !(g_fmode[(int)h & 0xffff] & MODE_READ)) return refused("read", h, off, sz, RES_NO_READ);
    size_t got = 0; int reprep = 0, fd = (int)h; int64_t base = 0;
    uint64_t fst0 = now_ns();
    romfs_img *image = NULL;
    if (IMG_H(h)) {   // never read past an image entry's end
        image = g_mnt[IMG_M(h)].img;
        const img_ent *x = &image->e[IMG_K(h)];
        fd = image->fd; base = (int64_t)x->a;
        if ((uint64_t)off > x->b) return refused("read", h, off, sz, RES_OUT_OF_RANGE);
        sz = (size_t)(x->b - off) < sz ? (size_t)(x->b - off) : sz;
        if (sz && (img_flags(x) & IMG_ENT_ZSTD)) {
            // Keep a reference through the copy even if the game closed its handle. All readers share the accounting below.
            char why[400] = "";
            const uint8_t *src = nup_z_get(image, x->a, why, sizeof why);
            if (!src) { LOG("[RED] fs ReadFile: cannot decompress a file of %s: %s", ((nup_aux *)image->aux)->what, why); return RES_FAIL; }
            dm_guest_write_prepare(buf, sz);
            memcpy(buf, src + off, sz);
            nup_z_put(image, x->a);
            got = sz;
        } else if (sz && (img_flags(x) & IMG_ENT_LZ4B)) {
            dm_guest_write_prepare(buf, sz);
            if (!nup_lz4b_entry(image, x, off, buf, sz)) {
                LOG("[RED] fs ReadFile: cannot read an LZ4B block of %s", ((nup_aux *)image->aux)->what);
                return RES_FAIL;
            }
            got = sz;
        }
    }
    // A kernel write into a write-protected texture pool returns EFAULT. Unprotect and mark dirty first.
    if (got < sz) dm_guest_write_prepare(buf, sz);
    while (got < sz) {
        uint8_t *dst = (uint8_t *)buf + got;
        ssize_t r = image && image->reader
            ? image->reader(image->aux, (uint64_t)base, (uint64_t)off + got, dst, sz - got)
            : pread(fd, dst, sz - got, base + off + got);
        if (r < 0) { if (errno == EINTR) continue;
            // The graphics layer write-protects tracked pages again after each upload (nvn_dirty.c), so a page made writable above can be read-only again by the time pread
            // writes it: a plain write would fault into the tracker's handler, a system call gets EFAULT. Prepare the rest again (unprotect, mark dirty) and read on. Monster Train 2
            // at 60 fps lost one read this way in two of three runs on the Mac (0x2c000 bytes of pool pages, protection read-only), never at 30 fps, where uploads come half as often
            if (errno == EFAULT && reprep++ < 8) {
                static _Atomic int once; if (!once++) LOGQ(fs, "[fs] ReadFile into %p+%#zx: the destination was write-protected again during the read, prepared again at +%#zx (first case)", buf, sz, got);
                dm_guest_write_prepare((uint8_t *)buf + got, sz - got); continue; }
            if (errno == EFAULT) {   // the destination is not writable host memory: say where, with the protection of its VM region
                int e = errno; uint64_t ra = (uint64_t)(uintptr_t)((uint8_t *)buf + got), rs = 0; int prot = -1;
                int kr = plat_mem_region((uint64_t)(uintptr_t)((uint8_t *)buf + got), &ra, &rs, &prot);
                LOG("[RED] fs ReadFile into %p+%#zx failed at +%#zx (EFAULT): VM region %#lx+%#lx protection %d%s", buf, sz, got, (unsigned long)ra, (unsigned long)rs, !kr ? prot : -1, !kr ? "" : " (none)");
                errno = e; }
            return err_res("pread", "fd"); }
        if (r == 0) break;
        got += r;
    }
    if (!got && sz && !image) { struct stat st; if (!fstat(fd, &st) && off > st.st_size) return refused("read", h, off, sz, RES_OUT_OF_RANGE); }   // past the end; at the end is a read of 0 bytes
    *out = got;
    fs_stat_note(1, fst0, got);
    if (g_fslog) { pthread_mutex_lock(&g_fslog_lock);
        static int hash_on = -1; if (hash_on < 0) hash_on = getenv("DM_FSLOG_HASH") != NULL;   // DM_FSLOG_HASH=1: append a column with the FNV-1a 64 of the content read (to compare whether the bytes read from two resource packs match)
        uint64_t fh = 0xcbf29ce484222325ull; if (hash_on) for (size_t i = 0; i < got; i++) fh = (fh ^ ((uint8_t *)buf)[i]) * 0x100000001b3ull;
        if (hash_on) fprintf(g_fslog, "%.4f\t%s\t%lld\t%zu\t%p\t%016llx\n", (now_ns() - g_t0_ns) / 1e9, IMG_H(h) ? fslog_img_path(h) : (int)h < 4096 && g_fdpath[(int)h] ? g_fdpath[(int)h] : "?", (long long)off, got, buf, (unsigned long long)fh);
        else fprintf(g_fslog, "%.4f\t%s\t%lld\t%zu\t%p\n", (now_ns() - g_t0_ns) / 1e9, IMG_H(h) ? fslog_img_path(h) : (int)h < 4096 && g_fdpath[(int)h] ? g_fdpath[(int)h] : "?", (long long)off, got, buf);
        pthread_mutex_unlock(&g_fslog_lock); }
    if (g_flag.fs) {   // Read metering: print a line every 64 MiB accumulated or every 1000 reads
        static uint64_t n, bytes, next_b = 64 << 20; static pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER;
        pthread_mutex_lock(&m); n++; bytes += got;
        if (bytes >= next_b || n % 1000 == 0) { LOG("fs read total: %llu reads %.1f MiB (this one: fd %d offset %#llx length %#zx)", (unsigned long long)n, bytes / 1048576.0, (int)h, (unsigned long long)off, got); if (bytes >= next_b) next_b += 64 << 20; }
        pthread_mutex_unlock(&m);
    }
    return RES_OK;
}
HLE_FORCE("_ZN2nn2fs9WriteFileENS0_10FileHandleElPKvmRKNS0_11WriteOptionE", "fsp-srv → pwrite(2)", Result, h_fs_WriteFile, uint64_t h, int64_t off, const void *buf, size_t sz, const void *opt) { dm_thread_service_request(); SDK_FILE(h, h_fs_WriteFile, "_ZN2nn2fs9WriteFileENS0_10FileHandleElPKvmRKNS0_11WriteOptionE", h, off, buf, sz, opt); h = FH_IN(h);
    if (!h) return RES_FAIL;
    if (!sz) { FS_CHANGE("write of nothing", "fd", (int)h, off); return RES_OK; }
    // A call the console refuses is refused here before the save transaction: it changed nothing, so it must not count as a failed save write (which refuses the next Commit)
    Result bad = io_args(off, buf, sz); if (bad) return refused("write", h, off, sz, bad);
    int fd = (int)h & 0xffff;
    if (IMG_H(h) || !(g_fmode[fd] & MODE_WRITE)) return refused("write", h, off, sz, RES_NO_WRITE);
    if (!(g_fmode[fd] & MODE_APPEND)) { struct stat st; if (!fstat(fd, &st) && off + (int64_t)sz > st.st_size) return refused("write", h, off, sz, RES_NEEDS_APPEND); }
    int txn = fd_txn(fd);
    pthread_rwlock_t *txn_guard __attribute__((cleanup(txn_unlock))) = NULL;
    if (txn >= 0) { txn_guard = &g_txn_lock[txn]; pthread_rwlock_rdlock(txn_guard); }
    if (txn >= 0 && stale_write(fd, txn)) return err_res("pwrite", "fd");
    (void)opt; size_t put = 0;
    if (txn >= 0) {                                                     // Save write injection point (for deterministic regression; only writes on the save mount are counted)
        pthread_once(&g_save_test_once, save_test_init);
        int n = atomic_fetch_add(&g_save_writes, 1) + 1;
        { uint64_t z = 0; atomic_compare_exchange_strong(&g_mnt[txn].first_write_ns, &z, plat_clock_ns(CLOCK_MONOTONIC)); }
        if (g_save_kill_n && n == g_save_kill_n) { LOG("DM_TEST_KILL_AT: save write #%d, calling _exit (simulates being killed mid-write)", n); _exit(9); }
        if (g_save_fail_n && n == g_save_fail_n) { LOG("DM_TEST_FS_FAIL: save write #%d returns failure errno=%d", n, g_save_fail_e); errno = g_save_fail_e; save_poison_txn(txn, g_save_fail_e); return err_res("pwrite (injected)", "fd"); }
    }
    while (put < sz) {
        ssize_t r = pwrite((int)h, (const uint8_t *)buf + put, sz - put, off + put);
        if (r < 0) { if (errno == EINTR) continue; if (txn >= 0) save_poison_txn(txn, errno); return err_res("pwrite", "fd"); }
        if (r == 0) { errno = ENOSPC; if (txn >= 0) save_poison_txn(txn, ENOSPC); return err_res("pwrite (wrote 0 bytes)", "fd"); }   // This used to loop forever here
        put += r;
    }
    FS_CHANGE("write", "fd", (int)h, (int64_t)sz);
    return RES_OK;
}
HLE_FORCE("_ZN2nn2fs11GetFileSizeEPlNS0_10FileHandleE", "fsp-srv → fstat(2)", Result, h_fs_GetFileSize, int64_t *out, uint64_t h) { dm_thread_service_request(); SDK_FILE(h, h_fs_GetFileSize, "_ZN2nn2fs11GetFileSizeEPlNS0_10FileHandleE", out, h); uint64_t guest_h = h; h = FH_IN(h);
    if (!h) {   // a file handle is an fd; 0 is never a file the game opened. Named: a game that aborts on a failed size (Fire Emblem: Fortune's Weave, thread sndSetup) gave no hint here
        static atomic_int n; if (atomic_fetch_add(&n, 1) < 8) LOG("[RED] fs GetFileSize: null file handle (the guest passed %#llx): the open before it handed none back, or the game lost it", (unsigned long long)guest_h);
        return RES_FAIL; }
    if (IMG_H(h)) { *out = (int64_t)g_mnt[IMG_M(h)].img->e[IMG_K(h)].b; return RES_OK; }
    struct stat st; if (fstat((int)h, &st)) return err_res("fstat", "fd");
    *out = st.st_size; return RES_OK;
}
HLE_FORCE("_ZN2nn2fs11SetFileSizeENS0_10FileHandleEl", "fsp-srv → ftruncate(2)", Result, h_fs_SetFileSize, uint64_t h, int64_t sz) { dm_thread_service_request(); SDK_FILE(h, h_fs_SetFileSize, "_ZN2nn2fs11SetFileSizeENS0_10FileHandleEl", h, sz); h = FH_IN(h);
    if (!h) return RES_FAIL;
    if (sz < 0) return RES_OUT_OF_RANGE;
    int fd = (int)h & 0xffff;
    if (IMG_H(h) || !(g_fmode[fd] & MODE_WRITE)) return refused("set size", h, 0, (size_t)sz, RES_NO_WRITE);
    int txn = fd_txn(fd);
    pthread_rwlock_t *txn_guard __attribute__((cleanup(txn_unlock))) = NULL;
    if (txn >= 0) { txn_guard = &g_txn_lock[txn]; pthread_rwlock_rdlock(txn_guard); }
    if (txn >= 0 && stale_write(fd, txn)) return err_res("ftruncate", "fd");
    if (!ftruncate((int)h, sz)) { FS_CHANGE("set size", "fd", (int)h, sz); return RES_OK; }
    return change_err("ftruncate", "fd", txn);
}
HLE_FORCE("_ZN2nn2fs9FlushFileENS0_10FileHandleE", "fsp-srv; host writes are already in the page cache, flushing is a no-op", Result, h_fs_FlushFile, uint64_t h) { dm_thread_service_request(); SDK_FILE(h, h_fs_FlushFile, "_ZN2nn2fs9FlushFileENS0_10FileHandleE", h); FS_CHANGE("flush", "fd", (int)FH_IN(h), 0); return RES_OK; }
HLE_FORCE("_ZN2nn2fs9CloseFileENS0_10FileHandleE", "fsp-srv → close(2)", void, h_fs_CloseFile, uint64_t h) { dm_thread_service_request();
    if (SDK_FH(h)) { __typeof__(&h_fs_CloseFile) f = SDK_FN(h_fs_CloseFile, "_ZN2nn2fs9CloseFileENS0_10FileHandleE"); if (f) f(h); return; }
    h = FH_IN(h);
    if (h && IMG_H(h)) {   // an image entry holds no descriptor; a compressed NUP file gives back the bytes its open held
        const img_ent *x = &g_mnt[IMG_M(h)].img->e[IMG_K(h)];
        if (img_flags(x) & IMG_ENT_ZSTD) nup_z_put(g_mnt[IMG_M(h)].img, x->a);
        return; }
    if (!h) return;   // the null handle after a failed open (see ReadFile): do not touch fd 0
    g_fmode[(int)h & 0xffff] = 0; atomic_store(&g_ftxn[(int)h & 0xffff], 0);
    close((int)h); }
HLE_FORCE("_ZN2nn2fs15GetFileOpenModeENS0_10FileHandleE", "fsp-srv; the open mode is recorded by the host", int, h_fs_GetFileOpenMode, uint64_t h) { SDK_FILE(h, h_fs_GetFileOpenMode, "_ZN2nn2fs15GetFileOpenModeENS0_10FileHandleE", h); h = FH_IN(h); return IMG_H(h) ? MODE_READ : g_fmode[(int)h & 0xffff]; }

// ---------- Xbox button labels (DM_XBOX_LABELS=1; off by default) ----------
// The button prompts are drawn with Nintendo's NinDev-HardKey font: U+E0E0..E0E3 are A, B, X, Y. With an Xbox-style pad the labels on the buttons are the other way
// round (A bottom, B right, X left, Y top), so these prompts name the wrong button. This swaps the drawings of A with B and X with Y, nothing else: what the buttons
// do stays the same. The font is not shipped: it is patched from the game's own files when the game opens a font archive (<mount>:/Font/*.bfarc.zs; Donkey Kong Bananza's content:/Font/Font.Nin_Ounce_NVN2.bfarc.zs), in memory.
// The archive (zstd, a SARC inside) holds its fonts as BFTTF: an 8-byte header and an OpenType font, all XOR'ed with a 4-byte key. Each font is found by its masked
// "OTTO" signature, unmasked, checked for the four characters (cmap), patched in place (CFF CharStrings and hmtx swapped, the same sizes; checksums again) and masked
// again; the archive's size does not change, so its own tables stay valid. The result is served as a zstd frame of raw blocks from a memfd
#ifdef DM_NUP_ZSTD
#include <sys/mman.h>
unsigned long long ZSTD_getFrameContentSize(const void *src, size_t src_size);
static const uint8_t LB_KEY[4] = {0xa6, 0x01, 0x85, 0x02};
static uint32_t lb_be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static uint16_t lb_be16(const uint8_t *p) { return (uint16_t)(p[0] << 8 | p[1]); }
static void lb_put32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v; }
static uint32_t lb_sum(const uint8_t *p, size_t n) {   // an OpenType checksum: big-endian words, the tail padded with zeros
    uint32_t s = 0; for (size_t i = 0; i < n; i += 4) { uint8_t w[4] = {0}; memcpy(w, p + i, n - i < 4 ? n - i : 4); s += lb_be32(w); } return s;
}
static int lb_table(const uint8_t *f, size_t n, const char *tag, uint32_t *off, uint32_t *len, size_t *rec) {
    uint16_t nt = lb_be16(f + 4);
    for (uint16_t i = 0; i < nt && 12 + 16u * (i + 1u) <= n; i++) {
        const uint8_t *r = f + 12 + 16 * i;
        if (!memcmp(r, tag, 4)) { *off = lb_be32(r + 8); *len = lb_be32(r + 12); if (rec) *rec = (size_t)(r - f); return *off <= n && *len <= n - *off; }
    }
    return 0;
}
static int lb_gid(const uint8_t *f, size_t n, uint32_t cp) {   // the glyph of a character (cmap format 4 or 12), 0 when none
    uint32_t co, cl; if (!lb_table(f, n, "cmap", &co, &cl, NULL) || cl < 4) return 0;
    const uint8_t *c = f + co; uint16_t ns = lb_be16(c + 2);
    for (uint16_t i = 0; i < ns && 4 + 8u * (i + 1u) <= cl; i++) {
        uint32_t so = lb_be32(c + 4 + 8 * i + 4); if (so + 8 > cl) continue;
        const uint8_t *t = c + so; uint16_t fmt = lb_be16(t);
        if (fmt == 12 && so + 16 <= cl) {
            uint32_t ng = lb_be32(t + 12);
            for (uint32_t g = 0; g < ng && so + 16 + 12 * (g + 1) <= cl; g++) {
                const uint8_t *e = t + 16 + 12 * g; uint32_t a = lb_be32(e), b = lb_be32(e + 4);
                if (cp >= a && cp <= b) return (int)(lb_be32(e + 8) + cp - a);
            }
        } else if (fmt == 4) {
            uint16_t sx = lb_be16(t + 6) / 2; const uint8_t *ends = t + 14, *starts = ends + 2 * sx + 2, *deltas = starts + 2 * sx, *ranges = deltas + 2 * sx;
            if (so + 16 + 8u * sx > cl) continue;
            for (uint16_t k = 0; k < sx; k++) {
                uint16_t e = lb_be16(ends + 2 * k), st = lb_be16(starts + 2 * k); if (cp < st || cp > e) continue;
                uint16_t d = lb_be16(deltas + 2 * k), ro = lb_be16(ranges + 2 * k);
                if (!ro) return (uint16_t)(cp + d);
                const uint8_t *gp = ranges + 2 * k + ro + 2 * (cp - st); if (gp + 2 > c + cl) return 0;
                uint16_t g = lb_be16(gp); return g ? (uint16_t)(g + d) : 0;
            }
        }
    }
    return 0;
}
static int lb_index(const uint8_t *p, const uint8_t *end, uint16_t *count, uint8_t *osz, const uint8_t **offs, const uint8_t **data, const uint8_t **after) {   // a CFF INDEX
    if (p + 2 > end) return 0;
    *count = lb_be16(p);
    if (!*count) { *after = p + 2; return 1; }
    if (p + 3 > end) return 0;
    *osz = p[2];
    if (*osz < 1 || *osz > 4) return 0;
    *offs = p + 3; *data = *offs + (*count + 1) * *osz - 1; if (*data + 1 > end) return 0;
    uint32_t last = 0; for (int b = 0; b < *osz; b++) last = last << 8 | (*offs)[*count * *osz + b];
    *after = *data + last; return *after <= end;
}
static uint32_t lb_off(const uint8_t *offs, uint8_t osz, uint32_t k) { uint32_t v = 0; for (int b = 0; b < osz; b++) v = v << 8 | offs[k * osz + b]; return v; }
static int lb_charstrings(const uint8_t *cff, size_t n, uint32_t *at) {   // the Top DICT's CharStrings offset (operator 17)
    const uint8_t *end = cff + n, *offs, *data, *after; uint16_t cnt; uint8_t osz;
    const uint8_t *p = cff + cff[2];
    if (!lb_index(p, end, &cnt, &osz, &offs, &data, &after)) return 0;   // Name INDEX
    if (!lb_index(after, end, &cnt, &osz, &offs, &data, &after) || !cnt) return 0;   // Top DICT INDEX
    const uint8_t *d = data + lb_off(offs, osz, 0), *de = data + lb_off(offs, osz, 1); long ops[48]; int no = 0;
    while (d < de) {
        uint8_t b = *d++;
        if (b >= 32 && b <= 246) { if (no < 48) ops[no++] = b - 139; }
        else if (b >= 247 && b <= 250) { if (no < 48) ops[no++] = (b - 247) * 256 + *d + 108; d++; }
        else if (b >= 251 && b <= 254) { if (no < 48) ops[no++] = -(b - 251) * 256 - *d - 108; d++; }
        else if (b == 28) { if (no < 48) ops[no++] = (int16_t)lb_be16(d); d += 2; }
        else if (b == 29) { if (no < 48) ops[no++] = (int32_t)lb_be32(d); d += 4; }
        else if (b == 30) { while (d < de && (*d & 0x0f) != 0x0f && (*d & 0xf0) != 0xf0) d++; d++; if (no < 48) ops[no++] = 0; }
        else { if (b == 12) d++; else if (b == 17 && no) { *at = (uint32_t)ops[no - 1]; return *at < n; } no = 0; }
    }
    return 0;
}
static int lb_swap_font(uint8_t *f, size_t n, int pairs) {   // 1 when this is the button font and its pairs were swapped (pairs: 1 A/B, 2 X/Y)
    if (n < 12 || memcmp(f, "OTTO", 4)) return 0;
    int g[4]; for (int i = 0; i < 4; i++) if (!(g[i] = lb_gid(f, n, 0xE0E0 + (uint32_t)i))) return 0;
    uint32_t co, cl, ho, hl, eo, el, ao, al; size_t crec, hrec, arec;
    if (!lb_table(f, n, "CFF ", &co, &cl, &crec) || !lb_table(f, n, "hmtx", &ho, &hl, &hrec) || !lb_table(f, n, "hhea", &eo, &el, NULL) || el < 36
        || !lb_table(f, n, "head", &ao, &al, &arec) || al < 12) return 0;
    uint16_t nhm = lb_be16(f + eo + 34); for (int i = 0; i < 4; i++) if ((uint32_t)g[i] >= nhm || 4u * (uint32_t)g[i] + 4 > hl) return 0;
    uint8_t *cff = f + co; uint32_t csat; if (!lb_charstrings(cff, cl, &csat)) return 0;
    const uint8_t *offs, *data, *after; uint16_t cnt; uint8_t osz;
    if (!lb_index(cff + csat, cff + cl, &cnt, &osz, &offs, &data, &after)) return 0;
    for (int i = 0; i < 4; i++) if (g[i] >= cnt) return 0;
    uint32_t total = lb_off(offs, osz, cnt) - 1; uint8_t *nd = malloc(total ? total : 1); uint32_t *no = malloc(sizeof *no * (cnt + 1u)); if (!nd || !no) { free(nd); free(no); return 0; }
    uint32_t pos = 0;
    for (uint32_t k = 0; k < cnt; k++) {
        uint32_t src = k;
        if (pairs & 1) src = k == (uint32_t)g[0] ? (uint32_t)g[1] : k == (uint32_t)g[1] ? (uint32_t)g[0] : src;
        if (pairs & 2) src = k == (uint32_t)g[2] ? (uint32_t)g[3] : k == (uint32_t)g[3] ? (uint32_t)g[2] : src;
        uint32_t a = lb_off(offs, osz, src) - 1, b = lb_off(offs, osz, src + 1) - 1; no[k] = pos; memcpy(nd + pos, data + 1 + a, b - a); pos += b - a;
    }
    no[cnt] = pos;
    uint8_t *wo = (uint8_t *)(uintptr_t)offs;
    for (uint32_t k = 0; k <= cnt; k++) { uint32_t v = no[k] + 1; for (int b = osz - 1; b >= 0; b--) { wo[k * osz + b] = (uint8_t)v; v >>= 8; } }
    memcpy((uint8_t *)(uintptr_t)data + 1, nd, total); free(nd); free(no);
    uint8_t *hm = f + ho, t[4];
    for (int i = 0; i < 4; i += 2) if (pairs >> (i / 2) & 1) { memcpy(t, hm + 4 * g[i], 4); memcpy(hm + 4 * g[i], hm + 4 * g[i + 1], 4); memcpy(hm + 4 * g[i + 1], t, 4); }
    lb_put32(f + ao + 8, 0);
    lb_put32(f + crec + 4, lb_sum(f + co, cl)); lb_put32(f + hrec + 4, lb_sum(f + ho, hl)); lb_put32(f + arec + 4, lb_sum(f + ao, al));
    lb_put32(f + ao + 8, 0xB1B0AFBAu - lb_sum(f, n));
    return 1;
}
static int lb_patch_archive(uint8_t *a, size_t n, int pairs) {   // the button fonts patched in place: their number
    uint8_t sig[4]; for (int i = 0; i < 4; i++) sig[i] = (uint8_t)("OTTO"[i] ^ LB_KEY[i]);
    int done = 0;
    for (size_t p = 8; p + 4 <= n; p++) {
        if (memcmp(a + p, sig, 4)) continue;
        size_t s = p - 8; uint8_t h[8]; for (int i = 0; i < 8; i++) h[i] = a[s + i] ^ LB_KEY[i & 3];
        uint32_t len = lb_be32(h + 4); if (len < 12 || len > n - p) continue;
        uint8_t *f = malloc(len); if (!f) continue;
        for (uint32_t i = 0; i < len; i++) f[i] = a[p + i] ^ LB_KEY[i & 3];
        if (lb_swap_font(f, len, pairs)) { for (uint32_t i = 0; i < len; i++) a[p + i] = f[i] ^ LB_KEY[i & 3]; done++; p += len - 1; }
        free(f);
    }
    return done;
}
// The pairs to swap: A/B and X/Y with the face buttons by position; X/Y alone when A and B already go by label (DM_PAD_LABELLED=2: the confirm / cancel swap);
// none with all four by label (DM_PAD_LABELLED=1), where the game's own letters already match
static int labels_on(void) {
    static int on = -1;
    if (on < 0) {
        const char *e = getenv("DM_XBOX_LABELS"), *pl = getenv("DM_PAD_LABELLED"); int lab = pl ? atoi(pl) : 0;
        on = e && atoi(e) > 0 ? (lab == 1 ? 0 : lab == 2 ? 2 : 3) : 0;
        if (on) LOGQ(fs, "Xbox button labels on (DM_XBOX_LABELS): font archives are patched as the game opens them (%s)", on == 2 ? "X / Y; A and B go by label" : "A / B and X / Y");
    }
    return on;
}
static __thread int g_labels_busy;
// An anonymous file for the patched archive: a memfd on Linux and Android; elsewhere an unlinked temporary file
static int lb_anon_fd(void) {
#ifdef __linux__
    return memfd_create("xbox-labels", MFD_CLOEXEC);
#else
    const char *td = getenv("TMPDIR"); char t[1024];
    if (snprintf(t, sizeof t, "%s/xbox-labels-XXXXXX", td && *td ? td : "/tmp") >= (int)sizeof t) return -1;
    int fd = mkstemp(t); if (fd < 0) return -1;
    unlink(t); fcntl(fd, F_SETFD, FD_CLOEXEC);
    return fd;
#endif
}
static int labels_open(const char *path, int mode) {
    if (g_labels_busy || !labels_on() || (mode & (MODE_WRITE | MODE_APPEND))) return -1;
    size_t pl = strlen(path); if (pl < 9 || strcmp(path + pl - 9, ".bfarc.zs") || !strstr(path, "/Font/")) return -1;   // content:/Font/Font.Nin_Ounce_NVN2.bfarc.zs
    g_labels_busy = 1; int fd = -1; uint8_t *z = NULL, *a = NULL, *o = NULL; uint64_t h = 0; int64_t zn = 0;
    if (h_fs_OpenFile(&h, path, MODE_READ) != RES_OK) goto out;
    if (h_fs_GetFileSize(&zn, h) != RES_OK || zn <= 0 || !(z = malloc((size_t)zn))) { h_fs_CloseFile(h); goto out; }
    size_t got = 0; Result r = h_fs_ReadFile(&got, h, 0, z, (size_t)zn); h_fs_CloseFile(h);
    if (r != RES_OK || got != (size_t)zn) goto out;
    unsigned long long an = ZSTD_getFrameContentSize(z, (size_t)zn);
    if (an == 0 || an >= (1ull << 31) || !(a = malloc((size_t)an))) { LOG("[RED] Xbox button labels: %s has no usable size in its zstd frame: served as it is", path); goto out; }
    size_t dn = ZSTD_decompress(a, (size_t)an, z, (size_t)zn);
    if (ZSTD_isError(dn) || dn != an) { LOG("[RED] Xbox button labels: %s does not decompress (%s): served as it is", path, ZSTD_isError(dn) ? ZSTD_getErrorName(dn) : "short"); goto out; }
    int nf = lb_patch_archive(a, dn, labels_on());
    if (!nf) { LOGQ(fs, "Xbox button labels: no button font in %s", path); goto out; }
    size_t nb = (dn + 131071) / 131072, on = 4 + 1 + 8 + nb * 3 + dn, w = 0; if (!(o = malloc(on))) goto out;   // a zstd frame of raw blocks
    o[0] = 0x28; o[1] = 0xb5; o[2] = 0x2f; o[3] = 0xfd; o[4] = 0xe0; w = 5;   // magic; single segment, an 8-byte content size
    for (int i = 0; i < 8; i++) o[w++] = (uint8_t)((unsigned long long)dn >> (8 * i));
    for (size_t b = 0; b < nb; b++) {
        size_t len = dn - b * 131072 < 131072 ? dn - b * 131072 : 131072; uint32_t hd = (uint32_t)(len << 3) | (b + 1 == nb ? 1u : 0u);
        o[w++] = (uint8_t)hd; o[w++] = (uint8_t)(hd >> 8); o[w++] = (uint8_t)(hd >> 16); memcpy(o + w, a + b * 131072, len); w += len;
    }
    fd = lb_anon_fd();
    if (fd < 0 || fd >= (int)sizeof g_fmode) { if (fd >= 0) close(fd); fd = -1; goto out; }
    for (size_t put = 0; put < w;) { ssize_t k = write(fd, o + put, w - put); if (k <= 0) { close(fd); fd = -1; goto out; } put += (size_t)k; }
    LOGQ(fs, "Xbox button labels: %s served with %s swapped in %d font(s)", path, labels_on() == 2 ? "X/Y" : "A/B and X/Y", nf);
out:
    free(z); free(a); free(o); g_labels_busy = 0;
    return fd;
}
#else
static int labels_open(const char *path, int mode) { (void)path; (void)mode; return -1; }
#endif

// ---------- Path operations ----------
HLE_FORCE("_ZN2nn2fs10CreateFileEPKcl", "fsp-srv → open(O_CREAT|O_EXCL)+ftruncate", Result, h_fs_CreateFile, const char *path, int64_t sz) { dm_thread_service_request(); SDK_PATH(path, h_fs_CreateFile, "_ZN2nn2fs10CreateFileEPKcl", path, sz);
    if (sz < 0) return RES_OUT_OF_RANGE;
    int mi; int64_t k; if (img_path(path, &mi, &k)) return k >= 0 ? RES_PATH_EXISTS : RES_ROM_WRITE;   // as RW_CREATE answers on a read-only folder
    HP_CHANGE(path, 1); RW_CREATE();
    int fd = open(hp, O_WRONLY | O_CREAT | O_EXCL, 0644);
    if (fd < 0) return change_err("create", hp, in_txn_dir(hp));
    int rc = ftruncate(fd, sz); int e = errno; close(fd);
    if (!rc && set_guest_name(hp, path)) { rc = -1; e = errno; }
    if (rc) unlink(hp);
    if (!rc) { set_linked(hp); FS_CHANGE("create", path, -1, sz); }
    errno = e; return rc ? change_err("create", hp, in_txn_dir(hp)) : RES_OK;
}
HLE_FORCE("_ZN2nn2fs10DeleteFileEPKc", "fsp-srv → unlink(2)", Result, h_fs_DeleteFile, const char *path) { dm_thread_service_request(); SDK_PATH(path, h_fs_DeleteFile, "_ZN2nn2fs10DeleteFileEPKc", path); HP_CHANGE(path, 0); RW();
    struct stat st; if (!lstat(hp, &st) && S_ISDIR(st.st_mode)) return RES_PATH_NOT_FOUND;   // no file of that name; unlink's own error for a folder is EISDIR or EPERM, by system
    if (unlink(hp)) return change_err("unlink", hp, in_txn_dir(hp));
    FS_CHANGE("delete", path, -1, 0); return RES_OK; }
HLE_FORCE("_ZN2nn2fs15CreateDirectoryEPKc", "fsp-srv → mkdir(2)", Result, h_fs_CreateDirectory, const char *path) { dm_thread_service_request(); SDK_PATH(path, h_fs_CreateDirectory, "_ZN2nn2fs15CreateDirectoryEPKc", path);
    int mi; int64_t k; if (img_path(path, &mi, &k)) return k >= 0 ? RES_PATH_EXISTS : RES_ROM_WRITE;
    HP_CHANGE(path, 1); RW_CREATE();
    if (mkdir(hp, 0755)) return change_err("mkdir", hp, in_txn_dir(hp));
    if (set_guest_name(hp, path)) { int e = errno; rmdir(hp); errno = e; return change_err("mkdir name", hp, in_txn_dir(hp)); }
    set_linked(hp);
    return RES_OK; }
// Delete one directory entry: a directory with its tree, anything else (a symlink too, never followed) with unlink. lstat, not d_type: a filesystem may report DT_UNKNOWN
static int rm_entry(const char *c) {
    struct stat st; if (lstat(c, &st)) return -1;
    return S_ISDIR(st.st_mode) ? rm_tree(c) : unlink(c);
}
// Stops at the first child that fails and returns -1 with its errno (or the directory read's); rmdir only once every child is gone
static int rm_tree(const char *p) {
    struct stat st; if (lstat(p, &st)) return -1;
    if (!S_ISDIR(st.st_mode)) { errno = ENOTDIR; return -1; }   // a symlink to a directory is not entered: opendir would follow it and empty its target
    DIR *d = opendir(p); if (!d) return -1;
    struct dirent *e; char c[1024]; int rc = 0;
    while ((e = dir_next(d))) {
        snprintf(c, sizeof c, "%s/%s", p, e->d_name);
        if ((rc = rm_entry(c))) break;   // keep the first failure, before readdir can clear errno
    }
    int err = errno; closedir(d);
    if (rc || err) { errno = err; return -1; }
    return rmdir(p);
}
HLE_FORCE("_ZN2nn2fs26DeleteDirectoryRecursivelyEPKc", "fsp-srv → recursive delete (only inside writable mounts)", Result, h_fs_DeleteDirRec, const char *path) { dm_thread_service_request(); SDK_PATH(path, h_fs_DeleteDirRec, "_ZN2nn2fs26DeleteDirectoryRecursivelyEPKc", path);
    HP_CHANGE(path, 0); RW(); return rm_tree(hp) ? change_err("rmtree", hp, in_txn_dir(hp)) : RES_OK;
}
// empty a directory and keep the directory itself (13 Sentinels)
HLE_FORCE("_ZN2nn2fs25CleanDirectoryRecursivelyEPKc", "fsp-srv → recursively deletes the directory's contents and keeps the directory (only inside writable mounts)", Result, h_fs_CleanDirRec, const char *path) { dm_thread_service_request(); SDK_PATH(path, h_fs_CleanDirRec, "_ZN2nn2fs25CleanDirectoryRecursivelyEPKc", path);
    HP_CHANGE(path, 0); RW();
    DIR *d = opendir(hp); if (!d) return change_err("cleandir", hp, in_txn_dir(hp));
    struct dirent *e; char c[1024]; int rc = 0;
    while ((e = dir_next(d))) {
        snprintf(c, sizeof c, "%s/%s", hp, e->d_name);
        if ((rc = rm_entry(c))) break;
    }
    int err = errno; closedir(d);
    if (rc || err) { errno = err; return change_err("cleandir", hp, in_txn_dir(hp)); }
    return RES_OK;
}
// file data cache (a global read cache in the fs process): the host reads through the page cache and leaves the buffer unused
HLE_FORCE("_ZN2nn2fs25EnableGlobalFileDataCacheEPvm", "fsp-srv global read cache; unused by the host", void, h_fs_EnableGlobalCache, void *buf, size_t sz) { (void)buf; (void)sz; }
// the same cache for one file (SDK 11, Big Brain Academy: Brain vs. Brain; the game does not read the result)
HLE_FORCE("_ZN2nn2fs29EnableIndividualFileDataCacheEPKcPvm", "fsp-srv read cache for one file; unused by the host", Result, h_fs_EnableFileCache, const char *path, void *buf, size_t sz) {
    (void)path; (void)buf; (void)sz; return RES_OK;
}
HLE_FORCE("_ZN2nn2fs30DisableIndividualFileDataCacheEPKc", "fsp-srv read cache for one file; unused by the host", void, h_fs_DisableFileCache, const char *path) { (void)path; }
HLE_FORCE("_ZN2nn2fs26DisableGlobalFileDataCacheEv", "fsp-srv global read cache; unused by the host (DRAGON QUEST XI S's nninitStartup turns it off again after its start-up thread)", void, h_fs_DisableGlobalCache, void) {}
// SDK 11 (Metroid Dread): delete an empty directory
HLE_FORCE("_ZN2nn2fs15DeleteDirectoryEPKc", "fsp-srv → rmdir(2) (the directory must be empty)", Result, h_fs_DeleteDir, const char *path) { dm_thread_service_request(); SDK_PATH(path, h_fs_DeleteDir, "_ZN2nn2fs15DeleteDirectoryEPKc", path);
    HP_CHANGE(path, 0); RW(); return rmdir(hp) ? change_err("rmdir", hp, in_txn_dir(hp)) : RES_OK;
}
// A refused rename counts for both saves when the names are in two
static Result rename_err(const char *op, const char *hp, const char *hp2) {
    int e = errno; change_err(op, hp, in_txn_dir(hp));
    errno = e; return change_err(op, hp2, in_txn_dir(hp2));
}
static Result rename_entry(const char *from, const char *to, int dir) {
    HP_CHANGE(from, 0); RW(); char hp2[1024] = "";
    if (!host_path_ex(to, hp2, sizeof hp2, &ro, 1)) return rename_err("rename path", hp, hp2);
    if (!access(hp2, F_OK)) return RES_PATH_EXISTS;
    if (ro) { LOG("fs rename to a read-only mount: %s", hp2); return RES_ROM_WRITE; }
    struct stat st; if (!lstat(hp, &st) && S_ISDIR(st.st_mode) != dir) return RES_PATH_NOT_FOUND;   // no file, or no directory, of that name
    if (rename(hp, hp2)) return rename_err("rename", hp, hp2);
    if (dm_fs_test_fail("guestname") || set_guest_name(hp2, to)) { int e = errno ? errno : EIO;
        if (dm_fs_test_fail("renameback") || rename(hp2, hp)) {   // the rollback fails too: the file stays at the new path with wrong guest-name metadata; do not exit -- a save's commit is refused, whatever refused the name, and recloning restores it
            LOG("[RED] fs rename: writing the name metadata failed (errno=%d) and so did the rollback errno=%d: %s stays at the new path", e, errno, hp2);
            if (e != ENOSPC) e = EIO; }
        errno = e; return rename_err("rename name", hp, hp2); }
    size_t a = (size_t)(strrchr(hp, '/') - hp), b = (size_t)(strrchr(hp2, '/') - hp2);
    if (a != b || memcmp(hp, hp2, a)) set_linked(hp2);   // into another folder; a new name in the same one keeps its place
    return RES_OK;
}
HLE_FORCE("_ZN2nn2fs10RenameFileEPKcS2_", "fsp-srv → rename(2)", Result, h_fs_RenameFile, const char *from, const char *to) { dm_thread_service_request(); SDK_PATH(from, h_fs_RenameFile, "_ZN2nn2fs10RenameFileEPKcS2_", from, to); return rename_entry(from, to, 0); }
// The Great Ace Attorney Chronicles (SDK 10) imports it; a directory carries its guest name the same way as a file
HLE_FORCE("_ZN2nn2fs15RenameDirectoryEPKcS2_", "fsp-srv → rename(2) of a directory", Result, h_fs_RenameDir, const char *from, const char *to) { dm_thread_service_request(); SDK_PATH(from, h_fs_RenameDir, "_ZN2nn2fs15RenameDirectoryEPKcS2_", from, to); return rename_entry(from, to, 1); }
HLE_FORCE("_ZN2nn2fs12GetEntryTypeEPNS0_18DirectoryEntryTypeEPKc", "fsp-srv → stat(2)", Result, h_fs_GetEntryType, int32_t *out, const char *path) { dm_thread_service_request(); SDK_PATH(path, h_fs_GetEntryType, "_ZN2nn2fs12GetEntryTypeEPNS0_18DirectoryEntryTypeEPKc", out, path);
    int mi; int64_t k;
    if (img_path(path, &mi, &k)) { if (k < 0) return err_res("stat", path); if (img_serve(&g_mnt[mi], k, path) < 0) return RES_PATH_NOT_FOUND; *out = g_mnt[mi].img->e[k].type ? ENT_FILE : ENT_DIR; return RES_OK; }   // a damaged .zs without a substitute is "not found" here too (img_serve)
    HP(path); struct stat st;
    if (stat(hp, &st)) return err_res("stat", hp);
    *out = S_ISDIR(st.st_mode) ? ENT_DIR : ENT_FILE; return RES_OK;
}

// ---------- Directories ----------
#define DIR_MAGIC 0x72694474736f4861ull   // the first word of a host directory handle; an SDK one starts with a pointer
typedef struct { uint64_t magic; DIR *d; char path[1024]; DIR *od; char opath[1024]; DirectoryEntry *snap; int64_t nsnap, psnap; int mode, files, rewound, rom; } dirh_t;   // files: the folders are listed, the files follow
static void dir_snapshot(dirh_t *h, const mount_t *m, const char *rest) {
    char fwd[1024]; rest = fwd_slashes(rest, fwd, sizeof fwd);
    char *roots = strdup(m->overlay);
    size_t cap = 2048; char (*names)[0x301] = malloc(cap * sizeof *names);
    const char **all = calloc(65, sizeof *all);
    char *parent = malloc(1024), *guest = malloc(0x301), *rel = malloc(2048), *resolved = malloc(1024);
    if (!roots || !names || !all || !parent || !guest || !rel || !resolved) die("rom overlay directory snapshot allocation failed");
    size_t nn = 0; int nr = 0;
    all[nr++] = m->dir;
    char *save = NULL;
    for (char *root = strtok_r(roots, ":", &save); root && nr < 65; root = strtok_r(NULL, ":", &save)) all[nr++] = root;
    for (int ri = nr - 1; ri >= 0; ri--) {
        if (!root_path(all[ri], rest, parent, 1024)) continue;
        DIR *x = opendir(parent); if (!x) continue;   // an image base is no folder: its names are added below
        struct dirent *e;
        while ((e = readdir(x))) {
            if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
            if (!guest_name(parent, e->d_name, guest, 0x301)) continue;
            if (listing_name(guest) && listing_file(dirfd(x), e->d_name)) continue;
            int dup = 0; for (size_t j = 0; j < nn; j++) if (!strcmp(names[j], guest)) { dup = 1; break; }
            if (dup) continue;
            if (nn == cap && !(names = realloc(names, (cap *= 2) * sizeof *names))) die("rom overlay directory snapshot allocation failed");
            strlcpy(names[nn++], guest, sizeof names[0]);
        }
        closedir(x);
    }
    size_t nov = nn; int64_t dk = m->img ? img_find(m->img, rest) : -1;
    if (dk >= 0 && !m->img->e[dk].type)   // the image's own entries of this directory, after the overlay folders' (only those can repeat a name)
        for (uint64_t j = 0; j < m->img->e[dk].b; j++) {
            const img_ent *c = &m->img->e[m->img->e[dk].a + j]; size_t l = c->nlen < 0x300 ? c->nlen : 0x300;
            memcpy(guest, m->img->names + c->name, l); guest[l] = 0;
            int dup = 0; for (size_t i = 0; i < nov; i++) if (!strcmp(names[i], guest)) { dup = 1; break; }
            if (dup) continue;
            if (nn == cap && !(names = realloc(names, (cap *= 2) * sizeof *names))) die("rom overlay directory snapshot allocation failed");
            strlcpy(names[nn++], guest, sizeof names[0]);
        }
    h->snap = calloc(nn ? nn : 1, sizeof *h->snap); h->nsnap = (int64_t)nn;
    if (!h->snap) die("rom overlay directory snapshot allocation failed");
    for (size_t j = 0; j < nn; j++) {
        strlcpy(h->snap[j].name, names[j], sizeof h->snap[j].name);
        snprintf(rel, 2048, "%s/%s", rest, names[j]);
        struct stat st; int64_t k;
        if (rom_overlay_path(m, rel, resolved, 1024)) { if (!stat(resolved, &st)) { h->snap[j].type = S_ISDIR(st.st_mode) ? ENT_DIR : ENT_FILE; h->snap[j].size = S_ISDIR(st.st_mode) ? 0 : st.st_size; } }
        else if (m->img && (k = img_find(m->img, rel)) >= 0) { h->snap[j].type = m->img->e[k].type ? ENT_FILE : ENT_DIR; h->snap[j].size = m->img->e[k].type ? (int64_t)m->img->e[k].b : 0; }
    }
    free(resolved); free(rel); free(guest); free(parent); free(all); free(names); free(roots);
}
// The order of a folder's entries, which the phone's file system gives as it likes. A console's save keeps each folder's files and sub-folders in a list that a new one joins at the
// front, so the newest comes first (LibHac, LibHac/Tools/FsSystem/Save/HierarchicalSaveFileTable.cs LinkFileToParent, read in a public copy). A game folder that is not an image
// is listed by name, as an image is (romfs_image.py). A folder that cannot be read whole keeps the phone's order, and ReadDirectory reports what is wrong with it
typedef struct { DirectoryEntry e; uint64_t linked; } dir_ord;
static int dir_ord_cmp(const void *a, const void *b) {
    const dir_ord *x = a, *y = b;
    return x->linked != y->linked ? x->linked < y->linked ? 1 : -1 : strcmp(x->e.name, y->e.name);
}
static void dir_ordered(dirh_t *h, int save) {
    h->rom = !save;
    dir_ord *v = NULL; size_t n = 0, cap = 0; struct dirent *e; int bad = 0;
    while (!bad && (e = dir_next(h->d))) {
        char c[1280]; struct stat st; snprintf(c, sizeof c, "%s/%s", h->path, e->d_name);
        if (n == cap) { dir_ord *w = realloc(v, (cap = cap ? cap * 2 : 32) * sizeof *v); if (!w) { bad = 1; break; } v = w; }
        dir_ord *o = &v[n]; memset(o, 0, sizeof *o);
        if (e->d_type == DT_REG && !(h->mode & DIRMODE_FILE)) continue;
        if (e->d_type == DT_DIR) st.st_mode = S_IFDIR;   // no size to ask for: a game that walks its folders only pays for the names
        else if (stat(c, &st)) { if (errno == ENOENT) continue; break; }   // read errors fall back to the stream below
        if (!guest_name(h->path, e->d_name, o->e.name, sizeof o->e.name)) { bad = 1; break; }
        if (!save && !S_ISDIR(st.st_mode) && listing_name(o->e.name)) continue;
        o->e.type = S_ISDIR(st.st_mode) ? ENT_DIR : ENT_FILE; o->e.size = S_ISDIR(st.st_mode) ? 0 : st.st_size;
        if (save && plat_getxattr(c, FS_LINKED, &o->linked, sizeof o->linked) != sizeof o->linked) o->linked = 0;
        n++;
    }
    DirectoryEntry *s = bad || errno ? NULL : calloc(n ? n : 1, sizeof *s);
    if (s) { qsort(v, n, sizeof *v, dir_ord_cmp); for (size_t i = 0; i < n; i++) s[i] = v[i].e; h->snap = s; h->nsnap = (int64_t)n; }
    else rewinddir(h->d);
    free(v);
}
HLE_FORCE("_ZN2nn2fs13OpenDirectoryEPNS0_15DirectoryHandleEPKci", "fsp-srv → opendir(3)", Result, h_fs_OpenDirectory, uint64_t *out, const char *path, int mode) { dm_thread_service_request(); SDK_PATH(path, h_fs_OpenDirectory, "_ZN2nn2fs13OpenDirectoryEPNS0_15DirectoryHandleEPKci", out, path, mode);
    if (!(mode & (DIRMODE_DIR | DIRMODE_FILE))) return RES_BAD_OPEN_MODE;
    int mi; int64_t k;
    if (img_path(path, &mi, &k)) {   // an image directory: its children are one run of entries, listed from a snapshot like the overlay's
        if (k >= 0 && g_mnt[mi].img->e[k].type) errno = ENOTDIR, k = -1;
        if (k < 0) return err_res("opendir", path);
        const romfs_img *m = g_mnt[mi].img; const img_ent *x = &m->e[k];
        dirh_t *h = calloc(1, sizeof *h); if (!h || !(h->snap = calloc(x->b ? x->b : 1, sizeof *h->snap))) die("RomFS image directory allocation failed");
        h->magic = DIR_MAGIC;
        h->nsnap = (int64_t)x->b; h->mode = mode; strlcpy(h->path, path, sizeof h->path);
        for (uint64_t j = 0; j < x->b; j++) {
            const img_ent *c = &m->e[x->a + j]; DirectoryEntry *o = &h->snap[j];
            memcpy(o->name, m->names + c->name, c->nlen < sizeof o->name ? c->nlen : sizeof o->name - 1);
            o->type = c->type ? ENT_FILE : ENT_DIR; o->size = c->type ? (int64_t)c->b : 0;
        }
        *out = (uint64_t)h; return RES_OK;
    }
    HP(path); DIR *d = opendir(hp);
    if (!d) return err_res("opendir", hp);
    dirh_t *h = calloc(1, sizeof *h);
    if (!h) { int e = errno; closedir(d); errno = e; return err_res("directory allocation", hp); }
    h->magic = DIR_MAGIC; h->d = d; strlcpy(h->path, hp, sizeof h->path); h->mode = mode;
    const char *c = strchr(path, ':');
    if (c) for (int i = 0; i < g_nmnt; i++) if (g_mnt[i].overlay[0] && mnt_is(&g_mnt[i], path, (size_t)(c - path))) {
        dir_snapshot(h, &g_mnt[i], c + 1); break;
    }
    if (!h->snap) for (int i = 0; i < g_nmnt; i++) if (c && (g_mnt[i].save || g_mnt[i].ro) && mnt_is(&g_mnt[i], path, (size_t)(c - path))) { dir_ordered(h, g_mnt[i].save); break; }
    *out = (uint64_t)h; return RES_OK;
}
HLE_FORCE("_ZN2nn2fs13ReadDirectoryEPlPNS0_14DirectoryEntryENS0_15DirectoryHandleEl", "fsp-srv → readdir(3)", Result, h_fs_ReadDirectory, int64_t *count, DirectoryEntry *ents, uint64_t hh, int64_t max) { dm_thread_service_request();
    if (!hh) { *count = 0; return RES_FAIL; }
    if (*(const uint64_t *)hh != DIR_MAGIC) { __typeof__(&h_fs_ReadDirectory) f = SDK_FN(h_fs_ReadDirectory, "_ZN2nn2fs13ReadDirectoryEPlPNS0_14DirectoryEntryENS0_15DirectoryHandleEl"); if (f) return f(count, ents, hh, max); *count = 0; return RES_FAIL; }
    PATH_LOCK(); dirh_t *h = (dirh_t *)hh; int64_t n = 0; struct dirent *e;
    int dfd = h->d ? dirfd(h->d) : -1;
    // Folders first, then files, as the console lists them (Atmosphère fs_romfs_filesystem.cpp ReadInternal): one pass over the folder for each
    for (;; h->files = 1, h->psnap = 0) {
        int want = h->files ? DIRMODE_FILE : DIRMODE_DIR;
        if (h->mode & want) {
            if (h->files && h->d) { if (!h->rewound) rewinddir(h->d); h->rewound = 1; }
            while (h->snap && n < max && h->psnap < h->nsnap) { DirectoryEntry *src = &h->snap[h->psnap++]; if ((src->type == ENT_DIR) == !h->files) ents[n++] = *src; }
            while (!h->snap && n < max && (e = dir_next(h->d))) {
                // a directory's type comes from d_type without stat; files need a size, taken with fstatat relative to the directory fd (following links, like the old stat)
                struct stat st; int isdir;
                if (e->d_type == DT_DIR) isdir = 1;
                else if (e->d_type == DT_REG && !h->files) continue;
                else {
                    if (fstatat(dfd, e->d_name, &st, 0)) { if (errno == ENOENT) continue; *count = 0; return err_res("directory stat", h->path); }
                    isdir = S_ISDIR(st.st_mode);
                }
                if (isdir == h->files) continue;
                DirectoryEntry *o = &ents[n]; memset(o, 0, sizeof *o);
                if (!guest_name(h->path, e->d_name, o->name, sizeof o->name)) { char c[1280]; snprintf(c, sizeof c, "%s/%s", h->path, e->d_name); *count = n; return err_res("directory name", c); }
                if (h->rom && !isdir && listing_name(o->name)) continue;
                o->type = isdir ? ENT_DIR : ENT_FILE; o->size = isdir ? 0 : st.st_size;
                n++;
            }
            if (!h->snap && n < max && errno) { *count = 0; return err_res("readdir", h->path); }
            if (n == max) break;
        }
        if (h->files) break;
    }
    *count = n; return RES_OK;
}
HLE_FORCE("_ZN2nn2fs14CloseDirectoryENS0_15DirectoryHandleE", "fsp-srv → closedir(3)", void, h_fs_CloseDirectory, uint64_t hh) { dm_thread_service_request();
    if (!hh) return;   // the game also closes after a failed open (handle 0): nothing to do in the original either
    if (*(const uint64_t *)hh != DIR_MAGIC) { __typeof__(&h_fs_CloseDirectory) f = SDK_FN(h_fs_CloseDirectory, "_ZN2nn2fs14CloseDirectoryENS0_15DirectoryHandleE"); if (f) f(hh); return; }
    dirh_t *h = (dirh_t *)hh; if (h->d) closedir(h->d); if (h->od) closedir(h->od); free(h->snap); free(h);
}

// ---------- What a file handle or path is asked besides its bytes ----------
// Unhooked, the SDK's own reads the host's handle as its FileAccessor*: a crash in a game that asks. Games that can be played while they download ask how much of a file is there; here all of it is
// (the SDK clears the 0x40 bytes the service answers into and hands on what the service left: zeros say no missing range, no key and no speed emulation)
HLE_FORCE("_ZN2nn2fs10QueryRangeEPNS0_14QueryRangeInfoENS0_10FileHandleEll", "fsp-srv; a range's key and speed emulation: none", Result, h_fs_QueryRange, void *out, uint64_t h, int64_t off, int64_t sz) {
    SDK_FILE(h, h_fs_QueryRange, "_ZN2nn2fs10QueryRangeEPNS0_14QueryRangeInfoENS0_10FileHandleEll", out, h, off, sz); memset(out, 0, 0x40); return RES_OK; }
HLE_FORCE("_ZN2nn2fs15InvalidateCacheENS0_10FileHandleE", "fsp-srv; a file's read cache: the host keeps none of its own", Result, h_fs_InvalidateCache, uint64_t h) {
    SDK_FILE(h, h_fs_InvalidateCache, "_ZN2nn2fs15InvalidateCacheENS0_10FileHandleE", h); return RES_OK; }
HLE_FORCE("_ZN2nn2fs20QueryUnpreparedRangeEPNS0_5RangeENS0_10FileHandleE", "fsp-srv; the part of a file still to download: none", Result, h_fs_UnpreparedRange, int64_t *out, uint64_t h) {
    SDK_FILE(h, h_fs_UnpreparedRange, "_ZN2nn2fs20QueryUnpreparedRangeEPNS0_5RangeENS0_10FileHandleE", out, h); out[0] = out[1] = 0; return RES_OK; }
HLE_FORCE("_ZN2nn2fs26QueryUnpreparedRangeDetailEPNS0_19UnpreparedRangeInfoENS0_10FileHandleE", "fsp-srv; the part of a file still to download: none", Result, h_fs_UnpreparedDetail, void *out, uint64_t h) {
    SDK_FILE(h, h_fs_UnpreparedDetail, "_ZN2nn2fs26QueryUnpreparedRangeDetailEPNS0_19UnpreparedRangeInfoENS0_10FileHandleE", out, h); memset(out, 0, 0x40); return RES_OK; }
HLE_FORCE("_ZN2nn2fs27QueryLazyLoadCompletionRateEPiNS0_10FileHandleEi", "fsp-srv; how much of a file has been downloaded, in percent: 100", Result, h_fs_LazyLoadRate, int *out, uint64_t h, int guide) {
    SDK_FILE(h, h_fs_LazyLoadRate, "_ZN2nn2fs27QueryLazyLoadCompletionRateEPiNS0_10FileHandleEi", out, h, guide); *out = 100; return RES_OK; }
HLE_FORCE("_ZN2nn2fs33ReadyLazyLoadFileForciblyForDebugENS0_10FileHandleEll", "fsp-srv; download a part of a file now: it is there", Result, h_fs_ReadyLazyLoad, uint64_t h, int64_t off, int64_t sz) {
    SDK_FILE(h, h_fs_ReadyLazyLoad, "_ZN2nn2fs33ReadyLazyLoadFileForciblyForDebugENS0_10FileHandleEll", h, off, sz); return RES_OK; }
HLE_FORCE("_ZN2nn2fs30QueryUnpreparedFileInformationEPNS0_25UnpreparedFileInformationEPKc", "fsp-srv; the name of a file still to download on a mount: none", Result, h_fs_UnpreparedFile, char *out, const char *path) {
    SDK_PATH(path, h_fs_UnpreparedFile, "_ZN2nn2fs30QueryUnpreparedFileInformationEPNS0_25UnpreparedFileInformationEPKc", out, path); memset(out, 0, 0x301); return RES_OK; }
// FileTimeStamp: created, modified and read in seconds since 1970, then whether they are local time. Linux's stat has no creation time: the earlier of the other two stands in
HLE_FORCE("_ZN2nn2fs24GetFileTimeStampForDebugEPNS0_13FileTimeStampEPKc", "fsp-srv → stat(2)", Result, h_fs_FileTimeStamp, int64_t *out, const char *path) { dm_thread_service_request();
    SDK_PATH(path, h_fs_FileTimeStamp, "_ZN2nn2fs24GetFileTimeStampForDebugEPNS0_13FileTimeStampEPKc", out, path);
    HP(path); struct stat st;
    if (stat(hp, &st)) return err_res("stat", hp);
    if (S_ISDIR(st.st_mode)) return RES_PATH_NOT_FOUND;
    out[0] = st.st_mtime < st.st_ctime ? st.st_mtime : st.st_ctime; out[1] = st.st_mtime; out[2] = st.st_atime; out[3] = 0;
    return RES_OK;
}

// ---------- Overloads from newer SDKs (SDK 16: MountRom without a cache, ReadFile without the bytes-read output / with read options, directory entry count) ----------
HLE_FORCE("_ZN2nn2fs8MountRomEPKc", "fsp-srv; rom → host RomFS directory (overload without the cache arguments)", Result, h_fs_MountRom1, const char *name) { return h_fs_MountRom(name, NULL, 0); }
// ReadFile without the bytes-read output: the read must be complete; a short read (past the end of file) is returned as a failure
HLE_FORCE("_ZN2nn2fs8ReadFileENS0_10FileHandleElPvm", "fsp-srv → pread(2), must read in full", Result, h_fs_ReadFileExact, uint64_t h, int64_t off, void *buf, size_t sz) {
    size_t got = 0; Result r = h_fs_ReadFile(&got, h, off, buf, sz);
    if (r != RES_OK) return r;
    if (got != sz) { LOG("fs ReadFile short read: fd %d offset %lld wanted %zu got %zu", (int)FH_IN(h), (long long)off, sz, got); return RES_OUT_OF_RANGE; }
    return RES_OK;
}
HLE_FORCE("_ZN2nn2fs8ReadFileEPmNS0_10FileHandleElPvmRKNS0_10ReadOptionE", "fsp-srv → pread(2) (overload with read options, which the host ignores)", Result, h_fs_ReadFileOpt,
          size_t *out, uint64_t h, int64_t off, void *buf, size_t sz, const void *opt) { (void)opt; return h_fs_ReadFile(out, h, off, buf, sz); }
// With read options and no bytes-read output: must read in full, like h_fs_ReadFileExact. Unhooked, the SDK's own reads the host's handle as a FileAccessor* (SD GUNDAM G GENERATION CROSS RAYS)
HLE_FORCE("_ZN2nn2fs8ReadFileENS0_10FileHandleElPvmRKNS0_10ReadOptionE", "fsp-srv → pread(2), must read in full (overload with read options, which the host ignores)", Result, h_fs_ReadFileExactOpt,
          uint64_t h, int64_t off, void *buf, size_t sz, const void *opt) { (void)opt; return h_fs_ReadFileExact(h, off, buf, sz); }
HLE_FORCE("_ZN2nn2fs22GetDirectoryEntryCountEPlNS0_15DirectoryHandleE", "fsp-srv; directory entry count (filtered by the mode given at open, read position untouched)", Result, h_fs_DirCount, int64_t *out, uint64_t hh) { dm_thread_service_request();
    if (!hh) return RES_FAIL;
    if (*(const uint64_t *)hh != DIR_MAGIC) { __typeof__(&h_fs_DirCount) f = SDK_FN(h_fs_DirCount, "_ZN2nn2fs22GetDirectoryEntryCountEPlNS0_15DirectoryHandleE"); return f ? f(out, hh) : RES_FAIL; }
    PATH_LOCK(); dirh_t *h = (dirh_t *)hh; int64_t n = 0;
    if (h->snap) { for (int64_t i = 0; i < h->nsnap; i++) if (h->mode & (h->snap[i].type == ENT_DIR ? DIRMODE_DIR : DIRMODE_FILE)) n++; *out = n; return RES_OK; }
    DIR *d = opendir(h->path); if (!d) return err_res("opendir", h->path);
    struct dirent *e;
    while ((e = dir_next(d))) {
        char c[1280]; snprintf(c, sizeof c, "%s/%s", h->path, e->d_name);
        struct stat st; if (stat(c, &st)) { if (errno == ENOENT) continue; break; }
        char guest[0x301];
        if (h->rom && !S_ISDIR(st.st_mode) && guest_name(h->path, e->d_name, guest, sizeof guest) && listing_name(guest)) continue;
        if (h->mode & (S_ISDIR(st.st_mode) ? DIRMODE_DIR : DIRMODE_FILE)) n++;
    }
    int err = errno; closedir(d);
    if (err) { errno = err; return err_res("count entries", h->path); }
    *out = n; return RES_OK;
}
// Whether the user's save data exists: the first user's directory is created at mount time, so from the game's point of view it always exists; another user's once
// EnsureSaveData made it. A game asks before it offers to make one (Super Mario Bros. Wonder keeps a save file per user)
HLE_FORCE("_ZN2nn2fs18IsSaveDataExistingERKNS_7account3UidE", "fsp-srv; save data exists: the first user's always, another user's once made (returns bool)", unsigned, h_fs_SaveExists, const void *uid) { return (unsigned)user_save_exists(uid); }
// File system access log and thread priority: on the real device both ask fsp-srv (the access log switch lives in the service); the host has no access log and priority does not affect pread
HLE_FORCE("_ZN2nn2fs26SetPriorityOnCurrentThreadENS0_8PriorityE", "fsp-srv; file read priority, ignored by the host", void, h_fs_SetPrio, int prio) { (void)prio; }
HLE_FORCE("_ZN2nn2fs6detail18IsEnabledAccessLogEj", "fsp-srv; access log always off (returns bool)", unsigned, h_fs_AccessLogMask, unsigned mask) { (void)mask; return 0; }
HLE_FORCE("_ZN2nn2fs6detail18IsEnabledAccessLogEv", "fsp-srv; access log always off (returns bool)", unsigned, h_fs_AccessLog, void) { return 0; }

// ---------- The same calls with the application named, or the answer in an argument ----------
// Each of these is a second public form of a call above. Without a handler it runs in the SDK and reads the fsp-srv object the host never made. Only the running game's own data exists on the
// host, so another application's is "target not found", as on a console without it. A fs::UserId is an account::Uid passed by value
static int other_app(uint64_t app, const char *what) {
    if (!app || app == DM_GAME_PROGRAM_ID) return 0;
    LOG("[RED] fs %s of another program: %016llx, the host has none", what, (unsigned long long)app); return 1;
}
HLE_FORCE("_ZN2nn2fs10CreateFileEPKcli", "fsp-srv → as CreateFile (the option asks for a file above 4 GB)", Result, h_fs_CreateFileOpt, const char *path, int64_t sz, int opt) {
    SDK_PATH(path, h_fs_CreateFileOpt, "_ZN2nn2fs10CreateFileEPKcli", path, sz, opt); return h_fs_CreateFile(path, sz); }
HLE_FORCE("_ZN2nn2fs18IsSaveDataExistingEPbRKNS_7account3UidE", "fsp-srv; save data exists (answer in an argument)", Result, h_fs_SaveExistsOut, uint8_t *out, const void *uid) { *out = (uint8_t)user_save_exists(uid); return RES_OK; }
HLE_FORCE("_ZN2nn2fs18IsSaveDataExistingEPbNS_13ApplicationIdERKNS_7account3UidE", "fsp-srv; save data exists (answer in an argument)", Result, h_fs_SaveExistingOut, uint8_t *out, uint64_t app, const void *uid) {
    *out = (uint8_t)h_fs_SaveExisting(app, uid); return RES_OK; }
HLE_FORCE("_ZN2nn2fs13MountSaveDataEPKcNS_13ApplicationIdERKNS_7account3UidE", "fsp-srv; save data of a named application", Result, h_fs_MountSaveApp, const char *name, uint64_t app, const void *uid) {
    return other_app(app, "save data") ? RES_TARGET_NOT_FOUND : h_fs_MountSave(name, uid); }
HLE_FORCE("_ZN2nn2fs13MountSaveDataEPKcNS_3ncm13ApplicationIdENS0_6UserIdE", "fsp-srv; save data of a named application", Result, h_fs_MountSaveNcm, const char *name, uint64_t app, uint64_t u0, uint64_t u1) {
    uint64_t uid[2] = {u0, u1}; return h_fs_MountSaveApp(name, app, uid); }
HLE_FORCE("_ZN2nn2fs13MountSaveDataEPKcNS0_6UserIdE", "fsp-srv; save data of a user", Result, h_fs_MountSaveUser, const char *name, uint64_t u0, uint64_t u1) { uint64_t uid[2] = {u0, u1}; return h_fs_MountSave(name, uid); }
HLE_FORCE("_ZN2nn2fs21MountSaveDataReadOnlyEPKcNS_3ncm13ApplicationIdENS0_6UserIdE", "fsp-srv; save data, read-only", Result, h_fs_MountSaveRONcm, const char *name, uint64_t app, uint64_t u0, uint64_t u1) {
    uint64_t uid[2] = {u0, u1}; return h_fs_MountSaveRO(name, app, uid); }
#define DEVICE_SAVE_APP(mangled, cname) HLE_FORCE(mangled, "fsp-srv; device save data of a named application", Result, cname, const char *name, uint64_t app) { \
    return other_app(app, "device save data") ? RES_TARGET_NOT_FOUND : h_fs_MountDeviceSave(name); }
DEVICE_SAVE_APP("_ZN2nn2fs19MountDeviceSaveDataEPKcNS_13ApplicationIdE", h_fs_MountDeviceSaveApp)
DEVICE_SAVE_APP("_ZN2nn2fs19MountDeviceSaveDataEPKcNS_3ncm13ApplicationIdE", h_fs_MountDeviceSaveNcm)
HLE_FORCE("_ZN2nn2fs24IsDeviceSaveDataExistingENS_13ApplicationIdE", "fsp-srv; device save data exists: this game's always", unsigned, h_fs_DeviceSaveExists, uint64_t app) { return !other_app(app, "device save data"); }
HLE_FORCE("_ZN2nn2fs21GetDeviceSaveDataSizeEPlS1_NS_13ApplicationIdE", "fsp-srv; device save data size", Result, h_fs_DeviceSaveSizeApp, int64_t *size, int64_t *journal, uint64_t app) {
    return other_app(app, "device save data") ? RES_TARGET_NOT_FOUND : h_fs_DeviceSaveSize(size, journal); }
HLE_FORCE("_ZN2nn2fs24GetDeviceSaveDataSizeMaxEPlS1_", "fsp-srv; largest device save data size", Result, h_fs_DeviceSaveSizeMax, int64_t *size, int64_t *journal) { return size_max(N_DEV_MAX, size, journal); }
HLE_FORCE("_ZN2nn2fs17MountCacheStorageEPKcNS_3ncm13ApplicationIdEi", "fsp-srv; cache storage of a named application", Result, h_fs_MountCacheApp, const char *name, uint64_t app, int index) {
    return other_app(app, "cache storage") ? RES_TARGET_NOT_FOUND : h_fs_MountCache(name, index); }
HLE_FORCE("_ZN2nn2fs17MountCacheStorageEPKcNS_3ncm13ApplicationIdE", "fsp-srv; cache storage of a named application", Result, h_fs_MountCacheApp0, const char *name, uint64_t app) { return h_fs_MountCacheApp(name, app, 0); }
HLE_FORCE("_ZN2nn2fs8MountRomEPKcNS_13ApplicationIdEPvm", "fsp-srv; rom of a named application", Result, h_fs_MountRomApp, const char *name, uint64_t app, void *cache, size_t sz) {
    return other_app(app, "rom") ? RES_TARGET_NOT_FOUND : h_fs_MountRom(name, cache, sz); }
HLE_FORCE("_ZN2nn2fs22QueryMountRomCacheSizeEPmNS_13ApplicationIdE", "fsp-srv; rom cache size of a named application", Result, h_fs_QueryRomCacheApp, size_t *out, uint64_t app) {
    return other_app(app, "rom") ? RES_TARGET_NOT_FOUND : h_fs_QueryRomCache(out); }
HLE_FORCE("_ZN2nn2fs15MountSystemDataEPKcNS_3ncm12SystemDataIdE", "fsp-srv; system data (no cache argument)", Result, h_fs_MountSysData0, const char *name, uint64_t id) { return h_fs_MountSysData(name, id, NULL, 0); }
HLE_FORCE("_ZN2nn2fs25EnableGlobalFileDataCacheEPvmNS0_20ReplacementAlgorithmENS0_17PrefetchAlgorithmE", "fsp-srv global read cache; unused by the host", void, h_fs_EnableGlobalCacheAlg, void *buf, size_t sz, int replace, int prefetch) {
    (void)buf; (void)sz; (void)replace; (void)prefetch; }

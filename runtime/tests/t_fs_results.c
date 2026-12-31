// The result codes of the file calls: a game tells "not found", "exists" and "not empty" apart, and a call the console refuses must not be done, or counted as a failed save write.
// Expected values are the fs module's (2) documented descriptions, written out here
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "base/dm.h"
static int g_reads, g_fail_at;   // the g_fail_at-th readdir answers NULL with EIO, as a folder on a failing card does; 0: none
static struct dirent *t_readdir(DIR *d) { if (++g_reads == g_fail_at) { errno = EIO; return NULL; } return readdir(d); }
#define readdir t_readdir
// The next call of the function g_fail_fn names fails with g_fail_err, once, as the storage itself refuses it
static const char *g_fail_fn = ""; static int g_fail_err;
static int t_fail(const char *fn) { if (strcmp(fn, g_fail_fn)) return 0; g_fail_fn = ""; errno = g_fail_err; return 1; }
#define open(...) (t_fail("open") ? -1 : open(__VA_ARGS__))
#define ftruncate(...) (t_fail("ftruncate") ? -1 : ftruncate(__VA_ARGS__))
#define unlink(...) (t_fail("unlink") ? -1 : unlink(__VA_ARGS__))
#define mkdir(...) (t_fail("mkdir") ? -1 : mkdir(__VA_ARGS__))
#define rmdir(...) (t_fail("rmdir") ? -1 : rmdir(__VA_ARGS__))
#define rename(...) (t_fail("rename") ? -1 : rename(__VA_ARGS__))
#define opendir(...) (t_fail("opendir") ? NULL : opendir(__VA_ARGS__))
#define stat(...) (t_fail("stat") ? -1 : stat(__VA_ARGS__))
#define fstatat(...) (t_fail("fstatat") ? -1 : fstatat(__VA_ARGS__))
#define plat_removexattr(...) (t_fail("removexattr") ? -1 : plat_removexattr(__VA_ARGS__))
#include "files/hle_fs.c"
#undef readdir
struct dm_flags g_flag; uint64_t g_t0_ns; uint64_t now_ns(void) { return 0; }
void dm_guest_write_prepare(void *a, size_t n) { (void)a; (void)n; }
extern int g_nfail;
static int ounce; int dm_sdk_ounce(void) { return ounce; }
static int checks, fails;
#define CHECK(c, text) do { checks++; int ok_ = !!(c); fails += !ok_; printf("%s %s\n", ok_ ? "PASS" : "FAIL", text); } while (0)
#define IS(call, desc) do { Result r_ = (call); checks++; int ok_ = r_ == ((desc) ? (2u | (desc) << 9) : 0u); fails += !ok_; printf("%s %s = 2-%u%s", ok_ ? "PASS" : "FAIL", #call, (unsigned)(desc), ok_ ? "\n" : ""); if (!ok_) printf(", got %#x\n", r_); } while (0)
enum { OK = 0, NOT_FOUND = 1, EXISTS = 2, NOT_EMPTY = 8, RANGE = 3005, NULL_ARG = 6063, BAD_MODE = 6072, NEEDS_APPEND = 6201, NO_READ = 6202, NO_WRITE = 6203 };

// One change to the save "s", refused by the storage at fn with err
static Result change(int what) {
    uint64_t h = 0; Result r;
    switch (what) {
    case 'c': return h_fs_CreateFile("s:/f", 8);
    case 'C': return h_fs_CreateDirectory("s:/new");
    case 'u': return h_fs_DeleteFile("s:/f");
    case 'd': return h_fs_DeleteDir("s:/empty");
    case 'R': return h_fs_DeleteDirRec("s:/d");
    case 'K': return h_fs_CleanDirRec("s:/d");
    case 'r': return h_fs_RenameFile("s:/f", "s:/f9");
    case 'D': return h_fs_RenameDir("s:/d", "s:/d9");
    case 'w': return h_fs_OpenFile(&h, "s:/f", MODE_WRITE);
    case 'o': return h_fs_OpenFile(&h, "s:/f", MODE_READ);
    default:
        r = h_fs_OpenFile(&h, "s:/f", MODE_WRITE | MODE_APPEND); if (r) return r;
        r = h_fs_SetFileSize(h, 100); h_fs_CloseFile(h); return r;
    }
}
static const struct { int what; const char *fn; int err, commits; const char *text; } CHANGES[] = {
    {'c', "open", ENOSPC, 0, "create file, storage full"}, {'c', "ftruncate", ENOSPC, 0, "create file, no room for its size"},
    {'c', "removexattr", EIO, 0, "create file, its name not written"}, {'c', "readdir", EIO, 0, "create file, folder unreadable"}, {'c', "opendir", EIO, 0, "create file, folder cannot be opened"},
    {'C', "mkdir", ENOSPC, 0, "create folder, storage full"}, {'C', "removexattr", ENOSPC, 0, "create folder, its name not written"},
    {'u', "unlink", EIO, 0, "delete file"}, {'u', "readdir", EIO, 0, "delete file, folder unreadable"}, {'d', "rmdir", EIO, 0, "delete folder"},
    {'R', "unlink", EIO, 0, "delete folder with its files"}, {'K', "unlink", EIO, 0, "empty a folder"}, {'K', "readdir", EIO, 0, "empty a folder, unreadable"},
    {'r', "rename", ENOSPC, 0, "rename file"}, {'D', "rename", ENOSPC, 0, "rename folder"}, {'r', "removexattr", ENOSPC, 0, "rename file, its name not written and the rename undone"},
    {'s', "ftruncate", ENOSPC, 0, "resize, storage full"}, {'w', "open", EIO, 0, "open for writing"},
    // what a console refuses too, or what changes nothing
    {'s', "ftruncate", EFBIG, 1, "resize past the largest file"}, {'c', "ftruncate", EFBIG, 1, "create past the largest file"},
    {'D', "rename", EINVAL, 1, "rename a folder into itself"}, {'c', "open", EEXIST, 1, "create what exists"}, {'d', "rmdir", ENOTEMPTY, 1, "delete a folder with files"},
    {'o', "open", EIO, 1, "open for reading"}, {'o', "readdir", EIO, 1, "open for reading, folder unreadable"},
};
static int has(const char *save, const char *name) { char p[1200]; snprintf(p, sizeof p, "%s/%s", save, name); return !access(p, F_OK); }
static void listing_errors(const char *save) {
    uint64_t h = 0; int64_t n = 0;
    DirectoryEntry entries[8];
    IS(h_fs_CreateFile("s:/slot", 4), OK);
    g_fail_fn = "stat"; g_fail_err = EIO;
    Result r = h_fs_OpenDirectory(&h, "s:/", DIRMODE_FILE);
    if (!r) {
        r = h_fs_ReadDirectory(&n, entries, h, 8);
        h_fs_CloseDirectory(h);
    }
    CHECK(!*g_fail_fn && (r != RES_OK || n == 2), "an unreadable slot cannot vanish from an ordered listing");
    // An ordinary, unsorted folder uses the same reader as a save without a snapshot.
    CHECK(!mount("plain", g_mnt[0].dir, 0), "mount the same folder for streaming reads");
    IS(h_fs_OpenDirectory(&h, "plain:/", DIRMODE_FILE), OK);
    g_fail_fn = "fstatat";
    CHECK(h_fs_ReadDirectory(&n, entries, h, 8) != RES_OK && !*g_fail_fn, "streaming stat failure is not a missing slot");
    h_fs_CloseDirectory(h);
    IS(h_fs_OpenDirectory(&h, "plain:/", DIRMODE_FILE), OK);
    g_reads = 0; g_fail_at = 2;
    CHECK(h_fs_ReadDirectory(&n, entries, h, 8) != RES_OK, "a streaming read error is not end of directory");
    g_reads = 0; g_fail_at = 2;
    CHECK(h_fs_DirCount(&n, h) != RES_OK, "a count fails on an incomplete listing");
    g_fail_at = 0; g_fail_fn = "stat";
    CHECK(h_fs_DirCount(&n, h) != RES_OK && !*g_fail_fn, "a count fails on a stat error");
    g_fail_err = ENOENT; g_fail_fn = "stat";
    CHECK(!h_fs_DirCount(&n, h) && !*g_fail_fn && (n == 1 || n == 2), "an entry removed during counting may vanish");
    CHECK(!h_fs_DirCount(&n, h) && n == 2, "a fresh count sees both files");
    h_fs_CloseDirectory(h); g_fail_fn = "";
    CHECK(!h_fs_DeleteFile("s:/slot") && !has(save, "slot"), "remove the temporary slot");
}
// The game deletes a file, a later change is refused, the game commits all the same: the old save stays. Refused as a console refuses it: the commit goes through
static void refused_changes(const char *save) {
    extern int g_lasterr;
    for (size_t i = 0; i < sizeof CHANGES / sizeof *CHANGES; i++) {
        char t[300]; int rdir = !strcmp(CHANGES[i].fn, "readdir");
        h_fs_CreateFile("s:/f", 8); h_fs_CreateFile("s:/old", 8); h_fs_CreateDirectory("s:/empty"); h_fs_CreateDirectory("s:/d"); h_fs_CreateFile("s:/d/in", 0);
        IS(h_fs_Commit("s"), OK);
        h_fs_DeleteFile("s:/old"); if (CHANGES[i].what == 'c') h_fs_DeleteFile("s:/f");
        int before = g_nfail; g_fail_err = CHANGES[i].err;
        if (rdir) { g_reads = 0; g_fail_at = 1; } else g_fail_fn = CHANGES[i].fn;
        Result r = change(CHANGES[i].what); int fired = rdir ? g_reads > 0 : !*g_fail_fn;
        g_fail_at = 0; g_fail_fn = "";
        snprintf(t, sizeof t, "%s: the call is refused (%#x)", CHANGES[i].text, r); CHECK(fired && r, t);
        r = h_fs_Commit("s"); snprintf(t, sizeof t, "%s: the commit %s", CHANGES[i].text, CHANGES[i].commits ? "goes through" : "is refused");
        if (CHANGES[i].commits) { CHECK(!r && g_nfail == before && !has(save, "old"), t); continue; }
        CHECK(r && g_nfail == before + 1 && g_lasterr == CHANGES[i].err && has(save, "old") && has(save, "f") && has(save, "d/in"), t);
        IS(h_fs_DeleteFile("s:/old"), OK); IS(h_fs_Commit("s"), OK);   // the next transaction works as usual
    }
}

static void open_without_stdin(void) {
    int saved = dup(STDIN_FILENO);
    close(STDIN_FILENO);
    uint64_t h = 0;
    int64_t size = 0;
    size_t got = 0;
    char buf[8];
    IS(h_fs_OpenFile(&h, "s:/f", MODE_READ), OK);
    CHECK(h && !(h & 15) && !h_fs_GetFileSize(&size, h) && size == 8 &&
          !h_fs_ReadFile(&got, h, 0, buf, sizeof buf) && got == 8, "an open with stdin closed gives a usable file handle");
    h_fs_CloseFile(h);
    CHECK(fcntl(STDIN_FILENO, F_GETFD) == -1 && errno == EBADF, "closing the file leaves no open descriptor at zero");
    if (saved >= 0) { dup2(saved, STDIN_FILENO); close(saved); }
}

int main(void) {
    setenv("DM_LOG", "none", 1);   // as a phone runs: nothing may depend on a log line being printed
    char root[1024], save[1100]; const char *tmp = getenv("TMPDIR");
    snprintf(root, sizeof root, "%s/t_fs_results.XXXXXX", tmp ? tmp : "/private/tmp");
    if (!mkdtemp(root)) { perror("mkdtemp"); return 2; }
    snprintf(save, sizeof save, "%s/save", root); mkdir(save, 0755);
    setenv("DM_SAVE", save, 1); unsetenv("DM_TEST_FS_FAIL");
    IS(h_fs_MountSave("s", NULL), OK);
    uint64_t h = 0; char b[32] = "abcdefgh"; size_t got = 99; int64_t n = 0; int32_t type = -1;

    IS(h_fs_CreateFile("s:/f", 8), OK); IS(h_fs_CreateFile("s:/g", -1), RANGE); IS(h_fs_GetEntryType(&type, "s:/g"), NOT_FOUND);
    IS(h_fs_CreateDirectory("s:/d"), OK); IS(h_fs_CreateFile("s:/d/in", 0), OK);
    IS(h_fs_DeleteDir("s:/d"), NOT_EMPTY);

    open_without_stdin();
    listing_errors(save);
    // a rename of the other kind finds nothing, and leaves the entry where it was
    IS(h_fs_RenameFile("s:/d", "s:/d2"), NOT_FOUND); IS(h_fs_RenameDir("s:/f", "s:/f2"), NOT_FOUND);
    IS(h_fs_GetEntryType(&type, "s:/d"), OK); IS(h_fs_GetEntryType(&type, "s:/f"), OK);
    IS(h_fs_RenameFile("s:/none", "s:/f2"), NOT_FOUND); IS(h_fs_RenameFile("s:/f", "s:/d"), EXISTS);
    IS(h_fs_RenameFile("s:/f", "s:/f2"), OK); IS(h_fs_RenameFile("s:/f2", "s:/f"), OK);
    IS(h_fs_RenameDir("s:/d", "s:/d2"), OK); IS(h_fs_RenameDir("s:/d2", "s:/d"), OK);

    IS(h_fs_OpenFile(&h, "s:/f", 0), BAD_MODE); IS(h_fs_OpenFile(&h, "s:/f", MODE_APPEND), BAD_MODE);
    IS(h_fs_OpenDirectory(&h, "s:/d", 0), BAD_MODE); IS(h_fs_OpenFile(&h, "s:/d", MODE_READ), NOT_FOUND); IS(h_fs_OpenFile(&h, "s:/d", MODE_WRITE), NOT_FOUND);

    IS(h_fs_OpenFile(&h, "s:/f", MODE_READ), OK);
    IS(h_fs_WriteFile(h, 0, b, 1, NULL), NO_WRITE); IS(h_fs_SetFileSize(h, 4), NO_WRITE);
    IS(h_fs_ReadFile(&got, h, -1, b, 1), RANGE); IS(h_fs_ReadFile(&got, h, 0, NULL, 1), NULL_ARG); IS(h_fs_ReadFile(&got, h, 0, b, SIZE_MAX), RANGE);
    IS(h_fs_ReadFile(&got, h, 9, b, 1), RANGE); IS(h_fs_ReadFileExact(h, 4, b, 8), RANGE);
    IS(h_fs_ReadFile(&got, h, 8, b, 1), OK); CHECK(got == 0, "a read at the end of the file gives 0 bytes");
    IS(h_fs_ReadFile(&got, h, 4, b, 8), OK); CHECK(got == 4, "a read across the end gives what is there");
    IS(h_fs_ReadFile(&got, h, 99, NULL, 0), OK); CHECK(got == 0, "a read of nothing succeeds anywhere");
    h_fs_CloseFile(h);

    IS(h_fs_OpenFile(&h, "s:/f", MODE_WRITE), OK);
    IS(h_fs_ReadFile(&got, h, 0, b, 1), NO_READ);
    IS(h_fs_WriteFile(h, 0, b, 8, NULL), OK); IS(h_fs_WriteFile(h, 4, b, 5, NULL), NEEDS_APPEND);
    IS(h_fs_WriteFile(h, -1, b, 1, NULL), RANGE); IS(h_fs_WriteFile(h, 0, NULL, 1, NULL), NULL_ARG); IS(h_fs_WriteFile(h, 0, NULL, 0, NULL), OK);
    IS(h_fs_SetFileSize(h, -1), RANGE);
    IS(h_fs_GetFileSize(&n, h), OK); CHECK(n == 8, "a refused write leaves the size alone");
    IS(h_fs_SetFileSize(h, 9), OK); IS(h_fs_WriteFile(h, 4, b, 5, NULL), OK);
    h_fs_CloseFile(h);
    IS(h_fs_OpenFile(&h, "s:/f", MODE_WRITE | MODE_APPEND), OK); IS(h_fs_WriteFile(h, 9, b, 3, NULL), OK); h_fs_CloseFile(h);

    // calls that take a handle the SDK would read as its own object: nothing is left to download, and a file has its times
    uint8_t info[0x40]; memset(info, 0xaa, sizeof info); int64_t range[2] = {5, 5}, times[4] = {0}; int rate = -1; static const uint8_t zero[0x40];
    IS(h_fs_OpenFile(&h, "s:/f", MODE_READ), OK);
    IS(h_fs_QueryRange(info, h, 0, 8), OK); CHECK(!memcmp(info, zero, sizeof info), "a plain file's range: no key, no speed emulation");
    IS(h_fs_InvalidateCache(h), OK);
    IS(h_fs_UnpreparedRange(range, h), OK); CHECK(!range[0] && !range[1], "no part of a file is missing");
    IS(h_fs_LazyLoadRate(&rate, h, 0), OK); CHECK(rate == 100, "a file is all there");
    h_fs_CloseFile(h);
    IS(h_fs_FileTimeStamp(times, "s:/f"), OK); CHECK(times[0] > 1700000000 && times[1] >= times[0] && times[2] > 1700000000, "created, modified and read times in seconds");
    IS(h_fs_FileTimeStamp(times, "s:/none"), NOT_FOUND); IS(h_fs_FileTimeStamp(times, "s:/d"), NOT_FOUND);

    IS(h_fs_OpenFile(&h, "s:/f", MODE_READ | 8), BAD_MODE);   // Atmosphere's OpenFile: only the three known bits; a Switch 2 may know more
    ounce = 1; IS(h_fs_OpenFile(&h, "s:/f", MODE_READ | 8), OK); h_fs_CloseFile(h); ounce = 0;

    // the control data's sizes: a new save has them and keeps an extension for the next run, a save from before has the fixed ones
    char fresh[1100], sizes[1200], cmd0[1200]; int64_t sz, jn; int top; snprintf(fresh, sizeof fresh, "%s/new", root); mkdir(fresh, 0755); snprintf(sizes, sizeof sizes, "%s_sizes", fresh);
    setenv("DM_NACP_SIZES", "1000,200,0,0,5000,600,0,0,70,30,100,3", 1);
#define NEXT_RUN(dir) do { setenv("DM_SAVE", dir, 1); g_sizes_file[0] = 0; memset(g_nacp, 0, sizeof g_nacp); g_user_save = (save_sizes){SAVE_DATA_SIZE, SAVE_JOURNAL_SIZE}; save_sizes_init(); } while (0)
    NEXT_RUN(fresh); h_fs_SaveSize(&sz, &jn, NULL); CHECK(sz == 1000 && jn == 200, "a new save has the game's own size");
    h_fs_DeviceSaveSize(&sz, &jn); CHECK(sz == SAVE_DATA_SIZE, "a size the game does not give stays the fixed one");
    h_fs_SaveSizeMax(&sz, &jn); CHECK(sz == 5000 && jn == 600, "its largest size");
    h_fs_CacheMax(&top, &sz); CHECK(top == 3 && sz == 100, "its cache limits"); size_max(N_CACHE, &sz, &jn); CHECK(sz == 70 && jn == 30, "its cache size");
    h_fs_ExtendSave(NULL, 3000, 400); close(open(strcat(strcpy(cmd0, fresh), "/slot"), O_CREAT | O_WRONLY, 0644));
    NEXT_RUN(fresh); h_fs_SaveSize(&sz, &jn, NULL); CHECK(sz == 3000 && jn == 400, "an extension is there at the next start");
    extern int g_test_users; g_test_users = 2;
    uint8_t second[16] = {2};
    g_fail_fn = "mkdir"; g_fail_err = ENOSPC;
    CHECK(h_fs_EnsureSave(second) == RES_NO_SPACE && !*g_fail_fn && !h_fs_SaveExists(second), "failure to create the user's save is reported");
    g_fail_fn = "";
    CHECK(!h_fs_EnsureSave(second) && h_fs_SaveExists(second) && !h_fs_EnsureSave(second), "an existing account directory is accepted");
    char user[1200];
    CHECK(!user_save_dir(second, user, sizeof user) && !rmdir(user), "remove empty second account for the collision");
    close(open(user, O_CREAT | O_EXCL | O_WRONLY, 0644));
    CHECK(h_fs_EnsureSave(second) == RES_PATH_EXISTS && !h_fs_SaveExists(second), "a file is not a save folder");
    unlink(user); CHECK(!symlink(fresh, user) && h_fs_EnsureSave(second) != RES_OK, "do not create a save through a link");
    g_test_users = 1;
    unlink(sizes); NEXT_RUN(fresh); h_fs_SaveSize(&sz, &jn, NULL); CHECK(sz == SAVE_DATA_SIZE && jn == SAVE_JOURNAL_SIZE && access(sizes, F_OK), "a save from before keeps the fixed size");
    unsetenv("DM_NACP_SIZES");
    IS(h_fs_DeleteSaveId(1), 1002); IS(h_fs_DeleteSaveIdIn(1, 1), 1002); IS(h_fs_FileTimeStamp(times, "s:/f"), OK);

    IS(h_fs_Commit("s"), OK); CHECK(g_nfail == 0, "a refused call is no failed save write: the save commits");

    refused_changes(save);

    // a commit is on the storage only when every folder was read to its end, whichever read fails
    g_reads = g_fail_at = 0; CHECK(!sync_tree(save) && g_reads > 4, "a save that can be read is synced"); int all = g_reads, caught = 0;
    for (int k = 1; k <= all; k++) { g_reads = 0; g_fail_at = k; errno = 0; caught += sync_tree(save) == -1 && errno == EIO; }
    g_fail_at = 0; CHECK(caught == all, "a folder that cannot be read to its end is no finished sync, and says why");

    // cache storage: what an earlier run made is listed, in order and page by page, and keeps the size it was created with
    char temp[1100], other[1200]; snprintf(temp, sizeof temp, "%s/temp", root); setenv("DM_TEMP", temp, 1); save_sizes_init(); g_nacp[N_CACHE] = 300; g_nacp[N_CACHE_J] = 400;
    uint64_t list = 0; int found = 9; int32_t cs[2][8]; int64_t size = 1, journal = 1;
    IS(h_fs_OpenCacheList(&list), OK); IS(h_fs_ReadCacheList(&found, cs, list, 2), OK); CHECK(!found, "a new game has no cache storage"); h_fs_CloseCacheList(list);
    IS(h_fs_CacheSize(&size, &journal, 0), 1002);
    IS(h_fs_CreateCache(10, 5000, 600), OK); IS(h_fs_CreateCache(2, 7000, 800), OK); IS(h_fs_CreateCache(2, 1, 1), OK); IS(h_fs_MountCache("c", 0), OK);
    snprintf(other, sizeof other, "%s_cache07", temp); mkdir(other, 0755);
    IS(h_fs_OpenCacheList(&list), OK); memset(cs, 7, sizeof cs);
    IS(h_fs_ReadCacheList(&found, cs, list, 2), OK); CHECK(found == 2 && cs[0][0] == 0 && cs[1][0] == 2 && !cs[1][7], "the first two");
    IS(h_fs_ReadCacheList(&found, cs, list, 2), OK); CHECK(found == 1 && cs[0][0] == 10, "then the last; a folder of another name is none");
    h_fs_CloseCacheList(list); CHECK(h_fs_ReadCacheList(&found, cs, list, 2) != RES_OK && !found, "a closed list has nothing");
    IS(h_fs_CacheSize(&size, &journal, 2), OK); CHECK(size == 7000 && journal == 800, "the size it was created with, not a later one");
    IS(h_fs_CacheSize(&size, &journal, 0), OK); CHECK(size == 300 && journal == 400, "without a record the control data's size");
    IS(h_fs_DeleteCache(2), OK); IS(h_fs_CacheSize(&size, &journal, 2), 1002); IS(h_fs_CreateCache(2, 11, 12), OK); IS(h_fs_CacheSize(&size, &journal, 2), OK); CHECK(size == 11, "a new one after a delete has its own size");
    unsetenv("DM_TEMP");

    char cmd[1200]; snprintf(cmd, sizeof cmd, "rm -rf '%s'", root); system(cmd);
    printf("%d checks, %d failed\n", checks, fails); return !!fails;
}

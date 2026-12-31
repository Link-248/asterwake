// The two repeatable passes used by the Android save swap and by a list commit on every host.
// All stage 1 passes must finish durably before stage 2 takes the first file out of a copy.
#pragma once
#include <ftw.h>
#include <stdatomic.h>

static int sync_ok(int r) { return !r || errno == EINVAL || errno == ENOTSUP || errno == EROFS; }
// A folder: storage that cannot sync one, or does not let the app open it for that, must not refuse a save whose files are synced. A disk error (EIO, ENOSPC) still does
static int sync_dir_fd(int fd, int own) {
    int r = fd < 0 ? -1 : fsync(fd), e = errno;
    if (own && fd >= 0 && close(fd) && !r) { r = -1; e = errno; }
    if (!r) return 0;
    errno = e;
    if (!sync_ok(r) && e != ENOSYS && e != EACCES && e != EPERM) return -1;
    static atomic_int told;
    if (!atomic_exchange(&told, 1)) LOG("save commit: this storage does not sync folders (errno=%d), going on with the files synced", e);
    return 0;
}
static int sync_one(const char *p) { return sync_dir_fd(open(p, O_RDONLY | O_DIRECTORY | O_CLOEXEC), 1); }
static int sync_dir_of(const char *p) {
    char d[4200]; if (snprintf(d, sizeof d, "%s", p) >= (int)sizeof d) { errno = ENAMETOOLONG; return -1; }
    char *s = strrchr(d, '/'); if (s && s != d) { *s = 0; return sync_one(d); } return sync_one(s ? "/" : ".");
}

// The next entry with errno 0 before it, so NULL with errno set is a folder that could not be read to its end: counted as the end, files would be missed without a word
static struct dirent *next_entry(DIR *d) { errno = 0; return readdir(d); }
static int swap_rm_cb(const char *p, const struct stat *st, int f, struct FTW *w) { (void)st; (void)f; (void)w; return remove(p); }
static int swap_rm_tree(const char *p) {
#ifdef __APPLE__
    struct stat st;   // macOS nftw needs a directory as its root
    if (!lstat(p, &st) && !S_ISDIR(st.st_mode)) return unlink(p);
#endif
    return nftw(p, swap_rm_cb, 16, FTW_DEPTH | FTW_PHYS);
}

static int swap_stage1(const char *a, const char *b, int (*sync_folder)(const char *)) {   // remove from b what a does not have
    DIR *d = opendir(b); if (!d) return errno == ENOENT ? 0 : -1;
    int r = 0;
    for (struct dirent *e; !r && (e = next_entry(d));) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        char pa[4096], pb[4096];
        if (snprintf(pa, sizeof pa, "%s/%s", a, e->d_name) >= (int)sizeof pa || snprintf(pb, sizeof pb, "%s/%s", b, e->d_name) >= (int)sizeof pb) { r = -1; errno = ENAMETOOLONG; break; }
        struct stat sa, sb;
        if (lstat(pb, &sb)) { if (errno != ENOENT) r = -1; continue; }
        if (lstat(pa, &sa)) r = errno == ENOENT ? swap_rm_tree(pb) : -1;   // only what a surely lacks is deleted
        else if (S_ISDIR(sb.st_mode) && S_ISDIR(sa.st_mode)) r = swap_stage1(pa, pb, sync_folder);
        else if (S_ISDIR(sb.st_mode) != S_ISDIR(sa.st_mode)) r = swap_rm_tree(pb);   // a file where a directory is or the reverse
    }
    if (!r && errno) r = -1;
    int er = errno; closedir(d); errno = er; return !r && sync_folder ? sync_folder(b) : r;
}
static int swap_stage2(const char *a, const char *b, int (*sync_folder)(const char *)) {   // move a's files over b's
    DIR *d = opendir(a); if (!d) return errno == ENOENT ? 0 : -1;
    int r = 0;
    for (struct dirent *e; !r && (e = next_entry(d));) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        char pa[4096], pb[4096];
        if (snprintf(pa, sizeof pa, "%s/%s", a, e->d_name) >= (int)sizeof pa || snprintf(pb, sizeof pb, "%s/%s", b, e->d_name) >= (int)sizeof pb) { r = -1; errno = ENAMETOOLONG; break; }
        struct stat sa; if (lstat(pa, &sa)) { if (errno != ENOENT) r = -1; continue; }
        if (S_ISDIR(sa.st_mode)) {
            struct stat sb;
            if (mkdir(pb, sa.st_mode & 07777)) {
                if (errno != EEXIST || lstat(pb, &sb) || !S_ISDIR(sb.st_mode)) r = -1;
            } else if (sync_folder) r = sync_folder(b);   // persist the new name before moving the only copy into it
            if (!r && !(r = swap_stage2(pa, pb, sync_folder))) rmdir(pa);
        }
        else r = rename(pa, pb);
    }
    if (!r && errno) r = -1;
    int er = errno; closedir(d); errno = er; return !r && sync_folder ? sync_folder(b) : r;
}

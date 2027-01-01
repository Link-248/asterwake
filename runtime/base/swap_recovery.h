#pragma once

static const char clear_marker[] = "clear\t";
// Whether a folder holds a file anywhere below it (folders alone do not count): stage 2 leaves a as empty folders
static int swap_has_files(const char *a) {
    DIR *d = opendir(a); if (!d) return -1;
    int r = 0;
    for (struct dirent *e; !r && (e = next_entry(d));) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        char p[4096]; struct stat st;
        if (snprintf(p, sizeof p, "%s/%s", a, e->d_name) >= (int)sizeof p || lstat(p, &st)) { r = -1; break; }
        r = S_ISDIR(st.st_mode) ? swap_has_files(p) : 1;
    }
    if (!r && errno) r = -1;
    int er = errno; closedir(d); errno = er; return r;
}
// The decision must reach storage before any deletion. The same record changes name before a file
// leaves the copy. An older writer may have left both names, in which case .pend2 takes priority.
static int swap_apply(const char *a, const char *b, int stage1) {
    char m1[4200], m2[4200]; snprintf(m1, sizeof m1, "%s.pend1", b); snprintf(m2, sizeof m2, "%s.pend2", b);
    if (stage1) {
        if (sync_dir_of(m1) || swap_stage1(a, b, sync_one) || rename(m1, m2)) return -1;
    } else if (unlink(m1) && errno != ENOENT) return -1;
    if (sync_dir_of(m2) || swap_stage2(a, b, sync_one)) return -1;
    return unlink(m2);
}
// The folder a marker of b may name: only b's own siblings b.new (a commit), b.re (a work directory's reclone) and b.restore (the Android launcher's save restore,
// SaveStore.java, which keeps this journal's format and rules). Anything else is refused: the swap deletes from b what a lacks and then deletes a, so a marker naming another
// folder (damaged, or written by hand) must never run. Compared by name and by the real path of the two parents
static int swap_marker_ok(const char *a, const char *b, int clear) {
    const char *sa = strrchr(a, '/'), *sb = strrchr(b, '/');
    const char *na = sa ? sa + 1 : a, *nb = sb ? sb + 1 : b;
    size_t lb = strlen(nb);
    if (strncmp(na, nb, lb) || (strcmp(na + lb, ".new") && strcmp(na + lb, ".re") && (clear || strcmp(na + lb, ".restore")))) return 0;
    char pa[4096], pb[4096], ra[PATH_MAX], rb[PATH_MAX];
    snprintf(pa, sizeof pa, "%.*s", sa ? (int)(sa - a) : 1, sa ? a : ".");
    snprintf(pb, sizeof pb, "%.*s", sb ? (int)(sb - b) : 1, sb ? b : ".");
    if (!pa[0]) strcpy(pa, "/");
    if (!pb[0]) strcpy(pb, "/");
    return realpath(pa, ra) && realpath(pb, rb) && !strcmp(ra, rb);
}
// At mount, before the save folder b is used: finishes a swap a crash interrupted. The rules match SaveStore.recover (the launcher's side of the same journal): an empty marker
// is dropped and the next one looked at; a marker naming anything but b.new / b.re / b.restore is refused; .pend1 (stage 1 to come) with its folder gone is refused (stage 1
// would delete everything in b); both leave b and the marker as they are, with a [RED] line
void plat_swap_recover(const char *b) {
    char m[4200], record[4096 + sizeof clear_marker - 1];
    {   // b.old: left by the earlier three-directory-rename scheme (b -> b.old, a -> b): b missing -> the old version comes back; both present -> b is the new one, b.old stays: beside a folder the player picked it can be the player's own backup
        char o[4200]; struct stat st; snprintf(o, sizeof o, "%s.old", b);
        if (!lstat(o, &st) && lstat(b, &st)) rename(o, b);
    }
    for (int k = 2; k >= 1; k--) {
        snprintf(m, sizeof m, "%s.pend%d", b, k);
        int fd = open(m, O_RDONLY | O_CLOEXEC); if (fd < 0 && errno == ENOENT) continue;
        char *a = record;
        ssize_t n = fd < 0 ? -1 : read(fd, a, sizeof record); int er = errno; if (fd >= 0) close(fd);
        if (n < 0) { LOG("[RED] save swap journal %s cannot be read (errno %d): the save and the journal are left for the next start", m, er); return; }
        if (!n) { unlink(m); continue; }   // written but empty: that stage had not started; the other marker may still hold the swap
        if ((size_t)n == sizeof record || memchr(a, 0, n)) { LOG("[RED] save swap: invalid record in %s, the save is left as it is", m); return; }
        a[n] = 0;
        int clear = !strncmp(a, clear_marker, sizeof clear_marker - 1);
        if (clear) a += sizeof clear_marker - 1;
        else while (n > 0 && (a[n - 1] == '\n' || a[n - 1] == '\r' || a[n - 1] == ' ')) a[--n] = 0;
        struct stat st;
        if (!swap_marker_ok(a, b, clear)) { LOG("[RED] save swap journal %s names %s: refused, the save is left as it is", m, a); return; }
        if ((k == 1 || clear) && (lstat(a, &st) || !S_ISDIR(st.st_mode))) { LOG("[RED] save swap journal %s names %s, which is gone: the save is left as it is", m, a); return; }
        int files = k == 1 || clear ? swap_has_files(a) : 1;
        int live = clear || files || (access(b, F_OK) && errno == ENOENT) ? 0 : swap_has_files(b);
        if (files < 0 || live < 0) { LOG("[RED] save swap: cannot list %s (errno=%d)", files < 0 ? a : b, errno); return; }
        if (clear && files) { LOG("[RED] save swap: invalid clear in %s, the save is left as it is", m); return; }
        if (live) {   // a .pend1 left by an older recovery after its stage 2 emptied a: the swap was done, b is the new version
            LOG("[RED] save swap journal %s names %s, which holds no files while %s does: stage 1 refused (it would empty the save); the marker and the empty folder go, the save stays", m, a, b);
            if (unlink(m)) return;
        } else if (swap_apply(a, b, k == 1)) { LOG("[RED] save swap: cannot finish %s (errno=%d)", b, errno); return; }
        if (sync_dir_of(b)) LOG("[RED] save swap: cannot sync the folder holding %s (errno=%d)", b, errno);
        else swap_rm_tree(a);
        return;
    }
}

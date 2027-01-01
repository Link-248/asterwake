#pragma once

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

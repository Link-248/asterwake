#pragma once
#include "romfs_image.h"
#include <strings.h>

// The index never selects a host path. Use the launcher's pair and verify the opened descriptors.
typedef struct {
    int fd[2];
    uint64_t count;
    struct { uint64_t volume, start, size; } spans[101];
} split_view;

static void split_release(void *data) {
    split_view *v = data;
    for (int i = 0; i < 2; ++i) if (v->fd[i] >= 0) close(v->fd[i]);
    free(v);
}

static int split_matches(int fd, const uint64_t *id) {
    struct stat st;
    if (fd < 0 || fstat(fd, &st) || !S_ISREG(st.st_mode)) return 0;
#ifdef __APPLE__
    struct timespec mt = st.st_mtimespec, ct = st.st_ctimespec;
#else
    struct timespec mt = st.st_mtim, ct = st.st_ctim;
#endif
    // id[0], the storage's device number, is not compared: Android gives another one after a restart, and the game would no longer start
    return id[1] == st.st_ino && id[2] == (uint64_t)st.st_size &&
           id[3] == mt.tv_sec * 1000000000ULL + mt.tv_nsec && id[4] == ct.tv_sec * 1000000000ULL + ct.tv_nsec;
}

// The header probe needs four bytes even across a boundary. Return partial reads on page faults.
static ssize_t split_read(void *data, uint64_t base, uint64_t off, void *buf, size_t n) {
    split_view *v = data;
    if (off > UINT64_MAX - base) { errno = EINVAL; return -1; }
    off += base;
    size_t done = 0;
    if (!n) return 0;
    for (uint64_t i = 0; i < v->count; ++i) {
        uint64_t len = v->spans[i].size;
        if (off >= len) { off -= len; continue; }
        while (off < len && done < n) {
            size_t want = n - done < len - off ? n - done : len - off;
            ssize_t r = pread(v->fd[v->spans[i].volume], (char *)buf + done, want, v->spans[i].start + off);
            if (r < 0 && errno == EINTR) continue;
            if (r <= 0) {
                if (!r) errno = EIO;
                return done ? (ssize_t)done : -1;
            }
            off += r;
            done += r;
        }
        if (done == n) return (ssize_t)done;
        off = 0;
    }
    errno = EINVAL;
    return -1;
}

static romfs_img *split_image_open(const char *index_path, const char *first) {
    size_t len = strlen(first);
    if (len < 9 || strcasecmp(first + len - 8, ".zip.001")) return NULL;
    split_view *v = calloc(1, sizeof *v);
    if (!v) return NULL;
    v->fd[0] = v->fd[1] = -1;
    int fd = open(index_path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    uint64_t header[14], total = 0;
    romfs_img *m = NULL;
    char *second = strdup(first);
    if (!second || fd < 0 || !romfs_image_read(fd, header, sizeof header, 0) ||
        memcmp(header, "DMSPLIT1", 8) || !header[1] || header[1] > 101 || header[2] > (64u << 20)) goto fail;
    v->count = header[1];
    second[len-1] = '2';
    for (int i = 0; i < 2; i++) {
        v->fd[i] = open(i ? second : first, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
        if (!split_matches(v->fd[i], header + 4 + 5*i)) goto fail;
    }
    size_t bytes = v->count * sizeof v->spans[0];
    if (!romfs_image_read(fd, v->spans, bytes, sizeof header)) goto fail;
    for (uint64_t i = 0; i < v->count; i++) {
        uint64_t part = v->spans[i].volume, start = v->spans[i].start, size = v->spans[i].size;
        if (part > 1 || !size || start > header[6+5*part] || size > header[6+5*part]-start ||
            size > INT64_MAX-total) goto fail;
        total += size;
    }
    m = romfs_image_load(fd, sizeof header + bytes, total);
    fd = -1; // load takes ownership on success and closes on error
    if (!m) goto fail;
    m->aux = v;
    m->aux_free = split_release;
    m->reader = split_read;
    free(second);
    return m;
fail:
    free(second);
    if (fd >= 0) close(fd);
    split_release(v);
    errno = EINVAL;
    return NULL;
}

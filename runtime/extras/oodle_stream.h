#pragma once
#include <errno.h>
#include <unistd.h>

// 1 for a whole field, 0 for EOF at its boundary, -1 for a short field or read error.
static inline int oodle_read_all(int fd, void *data, size_t size) {
    char *p = data;
    for (size_t left = size; left; ) {
        ssize_t n = read(fd, p, left);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return n == 0 && left == size ? 0 : -1;
        p += n;
        left -= (size_t)n;
    }
    return 1;
}

static inline int oodle_write_all(int fd, const void *data, size_t size) {
    const char *p = data;
    while (size) {
        ssize_t n = write(fd, p, size);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return -1;
        p += n;
        size -= (size_t)n;
    }
    return 1;
}

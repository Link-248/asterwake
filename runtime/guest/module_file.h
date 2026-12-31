// Rewritten image and translation files. The layouts can scatter consecutive
// parts across distant addresses. Read each part into its final mapping.
#pragma once
#include "base/dm.h"
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

static inline int module_file_open(const char *dir, const char *name, const char *ext, size_t *size) {
    char path[1200];
    snprintf(path, sizeof path, "%s/%s%s", dir, name, ext);
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) die("open %s", path);
    struct stat st;
    if (fstat(fd, &st) || st.st_size <= 0) die("size of %s", path);
    *size = (size_t)st.st_size;
    return fd;
}

static inline void module_file_read(int fd, uint8_t *dst, size_t len, const char *name) {
    while (len) {
        ssize_t n = read(fd, dst, len);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) die("read %s (%zu bytes left)", name, len);
        dst += n;
        len -= (size_t)n;
    }
}

// Service-owned shared memory. Clients get read-only mappings of the same
// backing, even across a duplicate handle or a second session.
#pragma once
#include "handles.h"
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <unistd.h>

static inline int shared_memory_fd(void) {
#ifdef __linux__
    return memfd_create("guest-shared", MFD_CLOEXEC);
#else
    const char *dir = getenv("TMPDIR");
    char path[1024];
    if (snprintf(path, sizeof path, "%s/guest-shared-XXXXXX", dir && *dir ? dir : "/tmp") >= (int)sizeof path) return -1;
    int fd = mkstemp(path);
    if (fd < 0) return -1;
    if (unlink(path) || fcntl(fd, F_SETFD, FD_CLOEXEC)) { close(fd); return -1; }
    return fd;
#endif
}
static inline void shared_memory_destroy(void *p) {
    dm_shared_memory *mem = p;
    close(mem->fd);
    free(mem);
}
static inline dm_shared_memory *dm_shared_memory_create(size_t size) {
    if (!size || (size & 0xfff) || size > INT64_MAX) return NULL;
    dm_shared_memory *mem = malloc(sizeof *mem);
    if (!mem) return NULL;
    dm_object_init(&mem->object, DM_SHARED_MEMORY, shared_memory_destroy);
    mem->size = size;
    mem->fd = shared_memory_fd();
    if (mem->fd < 0) { free(mem); return NULL; }
    if (ftruncate(mem->fd, size)) { dm_object_release(mem); return NULL; }
    return mem;
}

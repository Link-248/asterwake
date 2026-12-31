// Deterministic short I/O and signal interruptions at request boundaries.
#include <assert.h>
#include <errno.h>
#include <string.h>
#include <unistd.h>

static int calls;
static ssize_t interrupted_read(int fd, void *buf, size_t n) {
    if (++calls % 2) { errno = EINTR; return -1; }
    return read(fd, buf, n > 3 ? 3 : n);
}
static ssize_t interrupted_write(int fd, const void *buf, size_t n) {
    if (++calls % 2) { errno = EINTR; return -1; }
    return write(fd, buf, n > 3 ? 3 : n);
}
#define read interrupted_read
#define write interrupted_write
#include "extras/oodle_stream.h"

int main(void) {
    int fds[2];
    char header[16];
    const char input[] = "0123456789abcdefextra";
    assert(pipe(fds) == 0);
    assert(oodle_write_all(fds[1], input, sizeof(input)) == 1);
    close(fds[1]);
    assert(oodle_read_all(fds[0], header, sizeof(header)) == 1);
    assert(memcmp(header, input, sizeof(header)) == 0);
    assert(oodle_read_all(fds[0], header, sizeof(header)) == -1);
    assert(oodle_read_all(fds[0], header, sizeof(header)) == 0);
    close(fds[0]);
    assert(oodle_read_all(-1, header, sizeof(header)) == -1);
    assert(oodle_write_all(-1, input, sizeof(input)) == -1);
    return 0;
}

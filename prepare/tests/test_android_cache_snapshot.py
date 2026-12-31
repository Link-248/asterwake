"""The import driver's contiguous cache buffer on storage without file-backed staging."""
from pathlib import Path
import subprocess
import tempfile
import unittest


class Snapshot(unittest.TestCase):
    def test_restricted_storage_and_competing_writer(self):
        source = r'''
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

enum { LOCK_REFUSED, NO_RESERVE, NO_MAP, BUSY, FULL, PRIVATE_FULL };
static int fault, private_maps;
static int scratch(int fd) {
    struct stat st;
    assert(fd >= 0 && !fstat(fd, &st));
    return !st.st_nlink;
}
static int lock_file(int fd, int op) {
    if (fault == LOCK_REFUSED || fault == BUSY) { errno = fault == BUSY ? EWOULDBLOCK : EOPNOTSUPP; return -1; }
    return flock(fd, op);
}
static int allocation_error(int fd) {
    if (scratch(fd)) return fault == PRIVATE_FULL ? ENOSPC : 0;
    if (fault == FULL) return ENOSPC;
    return fault == NO_RESERVE || fault == PRIVATE_FULL ? EOPNOTSUPP : 0;
}
#ifdef __APPLE__
static int reserve(int fd, int op, fstore_t *store) {
    int err = allocation_error(fd);
    if (err) { errno = err; return -1; }
    return fcntl(fd, op, store);
}
#define fcntl reserve
#else
static int reserve(int fd, off_t off, off_t n) {
    int err = allocation_error(fd);
    return err ? err : posix_fallocate(fd, off, n);
}
#define posix_fallocate reserve
#endif
static void *map_file(void *p, size_t n, int prot, int flags, int fd, off_t off) {
    assert(flags & MAP_SHARED);
    if (scratch(fd)) private_maps++;
    else if (fault == NO_MAP) { errno = ENODEV; return MAP_FAILED; }
    return mmap(p, n, prot, flags, fd, off);
}
#define flock lock_file
#define mmap map_file
#include "vulkan/vka_cachefile.h"
_Atomic int vka_cache_full;

int main(int argc, char **argv) {
    assert(!setenv("TMPDIR", ".", 1));
    assert(argc == 2);
    fault = atoi(argv[1]);
    assert(vka_cache_replace("cache", "old", 3));
    assert(vka_cache_replace("cache.snapshot", "previous", 8));
    vka_cache_snapshot s = {.fd = -1};
    private_maps = vka_cache_full = 0;
    int ok = vka_cache_snapshot_alloc(&s, "cache", 16384, 1);
    assert(vka_cache_equal("cache", "old", 3));
    if (fault == BUSY || fault == FULL || fault == PRIVATE_FULL) {
        assert(!ok && !private_maps && vka_cache_full == (fault != BUSY));
    } else {
        assert(ok && private_maps == 1 && !vka_cache_full && s.fd < 0);
        memset(s.data, 42, s.capacity);
        assert(vka_cache_publish("cache", s.data, s.capacity, 1, NULL) == 1);
        assert(vka_cache_equal("cache", s.data, s.capacity));
    }
    vka_cache_snapshot_close(&s);
    if (fault == BUSY || fault == LOCK_REFUSED) assert(vka_cache_equal("cache.snapshot", "previous", 8));
    if (!ok) assert(vka_cache_equal("cache", "old", 3));
    return 0;
}
'''
        root = Path(__file__).resolve().parents[2]
        with tempfile.TemporaryDirectory() as d:
            binary = Path(d) / 'snapshot'
            subprocess.run(['clang', '-std=gnu11', '-Wall', '-Werror', '-I', root / 'runtime', '-x', 'c', '-', '-o', binary],
                           input=source, text=True, check=True)
            for i, case in enumerate(('no lock', 'no allocation', 'no mapping', 'busy', 'full', 'private full')):
                with self.subTest(case=case):
                    folder = Path(d) / str(i)
                    folder.mkdir()
                    subprocess.run([binary, str(i)], cwd=folder, check=True, timeout=5)
                    names = {'cache', 'cache.snapshot'} if i in (0, 3) else {'cache'}
                    self.assertEqual({p.name for p in folder.iterdir()}, names)


if __name__ == '__main__':
    unittest.main()

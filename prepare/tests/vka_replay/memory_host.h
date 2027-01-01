// Android memory calls which the desktop linker discards. Fail if reached.
#pragma once
#include "fixture.h"
#ifdef __APPLE__
#include <sys/mman.h>
#include <fcntl.h>
#include <unistd.h>
typedef off_t off64_t;
#define fallocate(...) (abort(), -1)
#define sync_file_range(...) (abort(), -1)
#define posix_fadvise(...) (abort(), -1)
#define syscall(...) (abort(), -1L)
#define mincore(p, n, v) mincore(p, n, (char *)(v))
#endif
enum { PLAT_MMAP = 1, PLAT_MUNMAP, PLAT_MPROTECT, PLAT_MREMAP };
void plat_mem_name_guest(void *p, size_t n);

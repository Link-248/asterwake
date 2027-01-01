// What dl_iterate_phdr hands out and the parts of a loaded library the replay reads (ELF64 layouts: <link.h> clashes with dm.h's)
#pragma once
#include <stddef.h>
#include <stdint.h>
struct kg_phdr { uint32_t type, flags; uint64_t off, vaddr, paddr, filesz, memsz, align; };
struct kg_info { uintptr_t addr; const char *name; const struct kg_phdr *phdr; uint16_t phnum; unsigned long long adds; };   // adds: libraries loaded so far
struct kg_dyn { int64_t tag; uint64_t val; };
struct kg_rela { uint64_t off, info; int64_t add; };
struct kg_sym { uint32_t name; uint8_t info, other; uint16_t shndx; uint64_t value, size; };
extern int dl_iterate_phdr(int (*)(struct kg_info *, size_t, void *), void *);

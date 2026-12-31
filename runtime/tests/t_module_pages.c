// Exercise appended, front and split patches. Record the requested page protections
// when modelling a 4 KiB phone on a 16 KiB host, and use real mprotect on the native page size.
#include "base/dm.h"
#include <assert.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <unistd.h>

static size_t page, rx;
static size_t largest;
static void *record_malloc(size_t n) {
    if (n > largest) largest = n;
    return malloc(n);
}
static int interrupt_read;
static ssize_t short_read(int fd, void *buf, size_t n) {
    if (interrupt_read) { interrupt_read = 0; errno = EINTR; return -1; }
    return read(fd, buf, page == 0x4000 && n > 13001 ? 13001 : n);
}
static module_t mod;
static jmp_buf refused;
static _Noreturn void fail(const char *fmt, ...) {
    va_list ap; va_start(ap, fmt); vfprintf(stderr, fmt, ap); va_end(ap);
    longjmp(refused, 1);
}
static int protect(void *p, size_t n, int perm) {
    assert(!((perm & PROT_WRITE) && (perm & PROT_EXEC)));
    if (p == mod.base && perm == (PROT_READ | PROT_EXEC)) rx = n;
    return page == plat_page_size() ? mprotect(p, n, perm) : 0;
}
#define plat_page_size() page
#define mprotect protect
#undef die
#define die fail
#define malloc record_malloc
#define read short_read
#include "guest/loader.c"
#undef read
#undef malloc

struct dm_flags g_flag;
uint64_t now_ns(void) { return 0; }
void gate_register(uint64_t a, const char *k, int n, uint64_t o) {}
void hlecount_seal(void) {}
void *hlecount_wrap(const char *kind, const char *name, void *fn) { return fn; }
uint64_t resolve_import(module_t *m, const char *name) { return 0; }
int hle_implements(const char *name) { return 0; }
int svc_nro_deactivate(module_t *m) { return 1; }

static int check(const char *dir, int front, size_t pg, unsigned data) {
    char path[512];
    snprintf(path, sizeof path, "%s/t.fixups.tsv", dir);
    FILE *f = fopen(path, "w"); assert(f);
    unsigned ro = data == 0x3000 ? 0x2000 : 0x1000;   // executable padding before ro
    fprintf(f, "# TEXT_END\t1000\n# RO_OFF\t%x\n# DATA_OFF\t%x\n# KEY_PAGE_OFF\t8000\n# KEY_PAGE_SIZE\t4000\n"
               "# KEY_K18_IDX\t0\n# KEY_KTLS_IDX\t1\n# KEY_KTLR_IDX\t2\n# KEY_KGATE_IDX\t3\n%s", ro, data,
            front == 2 ? "# PATCH_OFF\t-8000\n# FILE_IMAGE_LEN\t8000\n# IMAGE_SIZE\t14000\n# BACK_OFF\t10000\n# BACK_LEN\t4000\n" :
            front ? "# PATCH_OFF\t-8000\n# FILE_IMAGE_LEN\t8000\n# IMAGE_SIZE\tc000\n" : "# PATCH_OFF\t10000\n");
    assert(!fclose(f));
    mod = (module_t){.name = "t"}; page = pg; rx = 0;
    if (setjmp(refused)) { fprintf(stderr, " (unexpected loader error)\n"); return 1; }
    size_t pre = front ? 0x8000 : 0;
    read_layout(&mod, dir);
    largest = 0;
    interrupt_read = pg == 0x4000;
    map_image(&mod, dir);
    assert(largest < 0xc000 && !interrupt_read);
    assert(mod.base[0x7fff] == 0x5a);
    uint8_t *patch = front ? mod.base - pre : mod.base + 0x10000;
    assert(patch[0] == 0x15 && patch[0x3fff] == 0x16);
    if (front == 2) assert(!mod.base[0xc000] && mod.base[0x10000] == 0x17 && mod.base[0x13fff] == 0x18);
    if (data < pg) {   // code and data on one page: loads as it always did
        int same = rx == pg; assert(!munmap(mod.base - pre, mod.size + pre));
        return !same;
    }
    int bad = rx != (data < 0x4000 ? ro : 0x4000) || rx > mod.data_off;
    if (page == getpagesize()) {
        uint64_t start, len; int prot;
        assert(!plat_mem_region((uintptr_t)mod.base + data, &start, &len, &prot));
        if (prot != (PROT_READ | PROT_WRITE)) {
            fprintf(stderr, "native page %#zx, data protection %d, expected RW (3)\n", page, prot);
            bad = 1;
        }
    }
    if (bad) fprintf(stderr, "patch %lld, page %#zx: RX ends at %#zx, data starts at %#x\n", mod.patch_off, pg, rx, data);
    else {
        Elf64_Dyn dyn[] = {{.d_tag = DT_RELA, .d_un.d_ptr = 0x100}, {.d_tag = DT_RELASZ, .d_un.d_val = sizeof(Elf64_Rela)}, {0}};
        mod.dyn = dyn;
        relocate(&mod);
        assert(*(uint64_t *)(mod.base + data) == (uint64_t)mod.base + 8);
    }
    assert(!munmap(mod.base - pre, mod.size + pre));
    return bad;
}
int main(void) {
    char dir[400], path[512];
    snprintf(dir, sizeof dir, "%s/pages_XXXXXX", getenv("TMPDIR") ? getenv("TMPDIR") : "/tmp");
    assert(mkdtemp(dir));
    plat_slots_init();
    int bad = 0;
    for (int front = 0; front < 3; front++) for (unsigned data = 0x2000; data <= 0x4000; data += 0x1000) {
        snprintf(path, sizeof path, "%s/t.patched.bin", dir);
        FILE *f = fopen(path, "wb"); assert(f);
        Elf64_Rela r = {.r_offset = data, .r_info = R_AARCH64_RELATIVE, .r_addend = 8};
        assert(!fseek(f, 0x100, SEEK_SET) && fwrite(&r, sizeof r, 1, f) == 1);
        assert(!fseek(f, 0x7fff, SEEK_SET) && fputc(0x5a, f) != EOF);
        assert(!fseek(f, front ? 0x8000 : 0x10000, SEEK_SET) && fputc(0x15, f) != EOF);
        assert(!fseek(f, 0x3ffe, SEEK_CUR) && fputc(0x16, f) != EOF);
        if (front == 2) {
            assert(fputc(0x17, f) != EOF);
            assert(!fseek(f, 0x3ffe, SEEK_CUR) && fputc(0x18, f) != EOF);
        }
        assert(!fclose(f));
        bad += check(dir, front, 0x1000, data);
        bad += check(dir, front, 0x4000, data);
    }
    assert(!unlink(path));
    snprintf(path, sizeof path, "%s/t.fixups.tsv", dir); assert(!unlink(path) && !rmdir(dir));
    if (bad) return 1;
    puts("t_module_pages: OK");
}

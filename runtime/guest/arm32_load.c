// 32-bit games: loading. loader.c calls these for a module whose layout table says "ARCH 32"; everything else about modules (name lookups, load order,
// the module list) stays the common code, which is why the 32-bit symbol table is widened to the 64-bit form here.
// After seedds/nxnative runtime/guest/loader.c (MIT, third_party/nxnative/LICENSE).
#include "hle.h"
#include "arm32.h"
#include <stdatomic.h>
#include <sys/mman.h>
#include <unistd.h>

typedef struct { uint32_t st_name, st_value, st_size; uint8_t st_info, st_other; uint16_t st_shndx; } Elf32_Sym;
typedef struct { int32_t d_tag; uint32_t d_val; } Elf32_Dyn;
typedef struct { uint32_t r_offset, r_info; } Elf32_Rel;
enum { DT_HASH = 4, DT_REL = 17, DT_RELSZ = 18 };
enum { R_ARM_ABS32 = 2, R_ARM_GLOB_DAT = 21, R_ARM_JUMP_SLOT = 22, R_ARM_RELATIVE = 23 };
#define META_PAGE 0x4000u   // before the translated code: the module's guest base, which the code reads relative to itself

static uint32_t g_next_base = ARM32_MOD_START;
static struct { uint64_t lo, hi; } g_code[ARM32_MAX_MODULES];   // the translated code of each module; written before any game thread or, for a module loaded later, before its count
static _Atomic int g_ncode;
int arm32_in_code(uint64_t pc) { for (int i = 0, n = atomic_load(&g_ncode); i < n; i++) if (pc >= g_code[i].lo && pc < g_code[i].hi) return 1; return 0; }

static uint32_t to_guest(const void *p) { return p ? (uint32_t)((const uint8_t *)p - g_guest32_base) : 0; }
static int inside(const module_t *m, uint64_t off, uint64_t len) { return off <= m->size && len <= m->size - off; }
static const Elf32_Dyn *dynamic_of(const module_t *m) {
    uint32_t mod0; memcpy(&mod0, m->base + 4, 4);
    if (!inside(m, mod0, 8) || memcmp(m->base + mod0, "MOD0", 4)) die("%s: no MOD0", m->name);
    int32_t rel; memcpy(&rel, m->base + mod0 + 4, 4);
    if (!inside(m, (uint64_t)((int64_t)mod0 + rel), sizeof(Elf32_Dyn))) die("%s: MOD0 points outside the module", m->name);
    return (const Elf32_Dyn *)(m->base + (int64_t)mod0 + rel);
}

void arm32_check_layout(const module_t *m, const char *path) {
    if (!m->text_end || (m->text_end & 3) || !m->image_size || !m->file_image_len || m->file_image_len > m->image_size || m->text_end > m->file_image_len)
        die("%s: incomplete table of a 32-bit module: prepare the game again", path);
}

void arm32_parse_dynamic(module_t *m) {
    uint32_t symtab = 0, strtab = 0, hash = 0;
    for (const Elf32_Dyn *d = dynamic_of(m); d->d_tag; d++) switch (d->d_tag) {
        case DT_HASH: hash = d->d_val; break;
        case DT_SYMTAB: symtab = d->d_val; break;
        case DT_STRTAB: strtab = d->d_val; break;
        case DT_INIT: m->init = d->d_val; break;
        case DT_FINI: m->fini = d->d_val; break;
        case DT_INIT_ARRAY: m->init_array = d->d_val; break;
        case DT_INIT_ARRAYSZ: m->init_arraysz = d->d_val; break;
    }
    uint32_t n = 0;
    if (hash && inside(m, hash, 8)) memcpy(&n, m->base + hash + 4, 4);
    else if (strtab > symtab) n = (strtab - symtab) / (uint32_t)sizeof(Elf32_Sym);
    if (!symtab || !strtab || !inside(m, symtab, (uint64_t)n * sizeof(Elf32_Sym)) || !inside(m, strtab, 1)) die("%s: broken 32-bit symbol table", m->name);
    const Elf32_Sym *s = (const Elf32_Sym *)(m->base + symtab);
    Elf64_Sym *wide = calloc(n ? n : 1, sizeof *wide);
    if (!wide) die("%s: symbol table", m->name);
    for (uint32_t i = 0; i < n; i++)
        wide[i] = (Elf64_Sym){.st_name = s[i].st_name, .st_info = s[i].st_info, .st_other = s[i].st_other, .st_shndx = s[i].st_shndx, .st_value = s[i].st_value, .st_size = s[i].st_size};
    m->symtab = wide; m->strtab = (const char *)(m->base + strtab); m->nsym = n;
}

// The address a 32-bit module binds a symbol to: the host's where it takes the name over, then the first loaded module that defines it, then the module's own,
// 0 for a weak one nobody has, else a host address whose call names what is missing
static uint32_t bind(module_t *m, const Elf64_Sym *s) {
    const char *name = m->strtab + s->st_name;
    if (arm32_hle_is_forced(name)) return arm32_hle_register(name);
    const char *other = arm32_hle_alias(name);
    uint32_t stand_in = other ? to_guest(loaded_sym(other)) : 0;
    if (stand_in) return stand_in;
    uint32_t self = s->st_shndx ? m->guest_base32 + (uint32_t)s->st_value : 0;
    if (self && (ELF64_ST_BIND(s->st_info) == STB_LOCAL || ELF64_ST_VISIBILITY(s->st_other) != STV_DEFAULT)) return self;
    uint32_t v = to_guest(loaded_sym(name));
    if (v || self) return v ? v : self;
    if (ELF64_ST_BIND(s->st_info) == STB_WEAK && !arm32_hle_implements(name)) return 0;
    return arm32_hle_register(name);
}

// What nn::ro::LookupSymbol finds: as an import of the name is bound, with the graphics driver after the modules
void *arm32_lookup(const char *name) {
    void *p = guest_sym(name);
    return (p ? arm32_hle_is_forced(name) : !strncmp(name, "vk", 2) && arm32_hle_implements(name)) ? arm32_ptr(arm32_hle_register(name)) : p;
}

// The two relocation tables of a module: their offsets and sizes in bytes
static void tables_of(const module_t *m, uint32_t off[2], uint32_t size[2]) {
    for (const Elf32_Dyn *d = dynamic_of(m); d->d_tag; d++) switch (d->d_tag) {
        case DT_REL: off[0] = d->d_val; break;
        case DT_RELSZ: size[0] = d->d_val; break;
        case DT_JMPREL: off[1] = d->d_val; break;
        case DT_PLTRELSZ: size[1] = d->d_val; break;
        case DT_RELA: case DT_RELR: die("%s: a 32-bit module with 64-bit style relocations (tag %d)", m->name, d->d_tag);
    }
    for (int t = 0; t < 2; t++) if (!inside(m, off[t], size[t])) die("%s: relocation table outside the module", m->name);
}

// These relocations keep their addend in the place they change. What R_ARM_ABS32 needs again when a module loaded or unloaded later changes the binding, in table order
static uint32_t *g_addend[ARM32_MAX_MODULES];

void arm32_relocate(module_t *m) {
    uint32_t off[2] = {0}, size[2] = {0}, count[3] = {0}, nadd = 0;
    tables_of(m, off, size);
    uint32_t **add = &g_addend[m - g_mod];
    if (!*add && !(*add = malloc(size[0] / sizeof(Elf32_Rel) * 4 + size[1] / sizeof(Elf32_Rel) * 4 + 4))) die("%s: relocation addends", m->name);
    for (int t = 0; t < 2; t++) {
        for (uint32_t i = 0; i < size[t] / sizeof(Elf32_Rel); i++) {
            Elf32_Rel r; memcpy(&r, m->base + off[t] + i * sizeof r, sizeof r);
            unsigned type = r.r_info & 0xFF, si = r.r_info >> 8;
            if (!inside(m, r.r_offset, 4) || si >= m->nsym) die("%s: relocation %u outside the module", m->name, i);
            uint32_t old; memcpy(&old, m->base + r.r_offset, 4);
            uint32_t v;
            if (type == R_ARM_RELATIVE)       { v = old + m->guest_base32; count[0]++; }
            else if (type == R_ARM_ABS32)     { (*add)[nadd++] = old; v = old + bind(m, &m->symtab[si]); count[1]++; }
            else if (type == R_ARM_GLOB_DAT)  { v = bind(m, &m->symtab[si]); count[1]++; }
            else if (type == R_ARM_JUMP_SLOT) { v = bind(m, &m->symtab[si]); count[2]++; }
            else die("%s: relocation type %u of %s", m->name, type, m->strtab + m->symtab[si].st_name);
            memcpy(m->base + r.r_offset, &v, 4);
        }
    }
    size_t pg = (size_t)getpagesize();   // the game's own code is only read (its constants): writes to it crash on the spot, as in a 64-bit game
    if (mprotect(m->base, m->text_end & ~(uint64_t)(pg - 1), PROT_READ)) die("%s: mprotect text (errno %d)", m->name, errno);
    LOG("%s (32-bit): reloc relative=%u abs/glob=%u jump=%u", m->name, count[0], count[1], count[2]);
}

// loader.c rebind for a 32-bit module k: bind again what nm defines (load) or what points into nm (unload). Returns how many changed
unsigned arm32_rebind(module_t *k, module_t *nm, int load) {
    uint32_t off[2] = {0}, size[2] = {0}, nadd = 0; unsigned n = 0;
    tables_of(k, off, size);
    for (int t = 0; t < 2; t++) for (uint32_t i = 0; i < size[t] / sizeof(Elf32_Rel); i++) {
        Elf32_Rel r; memcpy(&r, k->base + off[t] + i * sizeof r, sizeof r);
        if ((r.r_info & 0xFF) == R_ARM_RELATIVE) continue;
        uint32_t add = (r.r_info & 0xFF) == R_ARM_ABS32 ? g_addend[k - g_mod][nadd++] : 0, cur;
        const Elf64_Sym *s = &k->symtab[r.r_info >> 8];
        memcpy(&cur, k->base + r.r_offset, 4); cur -= add;
        if (load ? s->st_shndx || !module_sym(nm, k->strtab + s->st_name) : cur - nm->guest_base32 >= nm->size) continue;
        uint32_t v = bind(k, s);
        if (v != cur) { v += add; memcpy(k->base + r.r_offset, &v, 4); n++; }
    }
    return n;
}

static uint8_t *file_into(const char *dir, const char *name, const char *ext, size_t *n) {
    char path[1200]; snprintf(path, sizeof path, "%s/%s%s", dir, name, ext);
    FILE *f = fopen(path, "rb"); if (!f) die("open %s", path);
    fseek(f, 0, SEEK_END); long len = ftell(f); rewind(f);   // NOLINT(bugprone-unsafe-functions): a file that did not rewind reads short, which ends the start on the next line but one
    uint8_t *b = malloc(len > 0 ? (size_t)len : 1);   // NOLINT(clang-analyzer-unix.Errno): nothing here decides by errno
    if (!b || len <= 0 || fread(b, 1, (size_t)len, f) != (size_t)len) die("read %s", path);
    fclose(f); *n = (size_t)len; return b;
}

void arm32_map_image(module_t *m, const char *dir) {
    if (!g_is_arm32) { g_is_arm32 = 1; arm32_runtime_init(); }
    uint32_t span = (uint32_t)((m->image_size + 0xFFFF) & ~UINT64_C(0xFFFF));
    if (m->image_size > ARM32_MOD_END || g_next_base + (uint64_t)span > ARM32_MOD_END) die("%s: the 32-bit modules exceed %#x", m->name, ARM32_MOD_END);
    m->guest_base32 = g_next_base; g_next_base += span;
    m->base = g_guest32_base + m->guest_base32; m->size = span;
    if (mprotect(m->base, span, PROT_READ | PROT_WRITE)) die("%s: mprotect image (errno %d)", m->name, errno);
    size_t n; uint8_t *raw = file_into(dir, m->name, ".patched.bin", &n);
    if (n > m->image_size) die("%s: image of %#zx bytes, %#llx announced", m->name, n, (unsigned long long)m->image_size);
    memcpy(m->base, raw, n); free(raw);

    raw = file_into(dir, m->name, ".tr.bin", &n);
    size_t code = (n + 0x3FFF) & ~(size_t)0x3FFF;
    uint8_t *map = mmap(NULL, META_PAGE + code, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (map == MAP_FAILED) die("%s: mmap translated code (%#zx)", m->name, code);
    memcpy(map, &m->guest_base32, 4); memcpy(map + META_PAGE, raw, n); free(raw);
    if (mprotect(map, META_PAGE, PROT_READ) || mprotect(map + META_PAGE, code, PROT_READ | PROT_EXEC)) die("%s: mprotect translated code (errno %d)", m->name, errno);
    __builtin___clear_cache((char *)map + META_PAGE, (char *)map + META_PAGE + code);

    int k = atomic_load(&g_ncode); if (k == (int)(sizeof g_code / sizeof *g_code)) die("%s: too many 32-bit modules", m->name);
    g_code[k].lo = (uint64_t)(uintptr_t)map + META_PAGE; g_code[k].hi = g_code[k].lo + code; atomic_store(&g_ncode, k + 1);

    uint32_t *idx = (uint32_t *)file_into(dir, m->name, ".tr.idx", &n);   // header, then an offset per word of text, then the entries of the Thumb code; kept
    uint64_t table = 16 + (uint64_t)m->text_end / 4 * 4;
    if (n < 16 || idx[0] != ARM32_TR_MAGIC || idx[1] != ARM32_TR_VERSION || idx[2] != m->text_end || idx[3] > code || n < table || (n - table) % 8)
        die("%s: the address table does not belong to this translation: prepare the game again", m->name);
    arm32_mod_desc_t *d = calloc(1, sizeof *d); if (!d) die("%s: module entry", m->name);
    *d = (arm32_mod_desc_t){m->guest_base32, (uint32_t)m->text_end, map + META_PAGE, idx + 4, m->name, span, (uint32_t)((n - table) / 8)};
    arm32_register_module(d);
    LOG("%s (32-bit): guest %#x +%#x, translated code %p +%#zx", m->name, m->guest_base32, span, (void *)d->tr_base, code);
}

void arm32_module_init(module_t *m) {
    LOG("%s (32-bit): DT_INIT +%#llx (init_array %llu entries)", m->name, (unsigned long long)m->init, (unsigned long long)m->init_arraysz / 4);
    arm32_call(m->guest_base32 + (uint32_t)m->init, 0, 0, 0, 0);
}

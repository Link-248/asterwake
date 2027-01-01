// The Vulkan shader library reader (platform/android/SHADERS.md "Library format"): one file per game, dmsh_vk.lib, made by prepare/shaders/vk_android_build.py. Plain C with no Vulkan,
// so the Mac unit test (runtime/tests t_android_shlib) runs the same code against a real library. The replay (vka_shader.c) maps the file once and takes modules from it by key
#pragma once
#include <stddef.h>
#include <stdint.h>
#include "gpu/dmsh_abi_vk.h"

typedef struct {
    const uint8_t *base; size_t size;          // the whole file (mapped, or a caller's buffer)
    const dmsh_vk_header *h;
    const dmsh_vk_entry *ent; const dmsh_vk_bind *bind; const dmsh_vk_module *mod; const uint8_t *blob;
    _Atomic uint64_t *hash;   // one cached content hash per entry in an immutable file mapping
    uint32_t *same;   // per entry the first one that is the same shader under another key (vka_shlib_same); NULL: every entry is its own
    uint32_t geometry;
    struct vka_stage_io *interfaces;   // optional, only during the parts pass on a library with unlisted geometry programs
    int mapped;   // 1: base is a mapping of the file (vka_shlib_open); 2: base is a malloc'd image of one entry (vka_shlib_extract); vka_shlib_close undoes either
    int by_abi;   // of another shaders version, taken by its library version (an older library played while its update runs)
} vka_shlib;

// Checks a library image against what the host was built with: magic, format, version (DM_SHADERS_VERSION) and game (NULL = not checked), then every table and range inside the
// file and the entries' key order. abi (DM_LIBRARY_VERSION; NULL = version only): a library of another shaders version is still taken when its header names this library version
// (by_abi), the rule for an older library while its update runs (platform/android/SHADERS.md#delta-updates). 1 = usable; else 0 and err says why (one line)
int vka_shlib_check(vka_shlib *L, const void *base, size_t size, const char *version, const char *game, const char *abi, char *err, size_t errn);
// Maps path read-only and checks it as above
int vka_shlib_open(vka_shlib *L, const char *path, const char *version, const char *game, const char *abi, char *err, size_t errn);
// For the live layer, report the file actually opened across a concurrent rename. Returns 1 on success,
// 0 for a transient open/stat/map error, -1 for an invalid file. On 1 or -1, opened receives the file's identity.
struct stat;
int vka_shlib_open_file(vka_shlib *L, const char *path, const char *version, const char *game, const char *abi, char *err, size_t errn, struct stat *opened);
void vka_shlib_close(vka_shlib *L);
// Entry e of L as a library of its own: one malloc'd image of L's header (translator answers, ABI) with e (rebased), its bindings, its module records and its blob bytes (c1
// and every module), checked like a file. The run-time shader layer's shaders keep such a copy (vka_shader.c), so no shader points into a layer file that a newer one
// replaces and its mapping can go. Its entry hash (vka_shlib_entry_hash) is e's in L. 1 = *out usable (vka_shlib_close frees it); 0 = out of memory or a bad entry (err)
int vka_shlib_extract(vka_shlib *out, const vka_shlib *L, const dmsh_vk_entry *e, char *err, size_t errn);
// An empty library: no entries, its header (h, the caller's storage, which must outlive L) the host's own (version, game, abi; NULL = left zero) with the translator
// answers sg (subgroup_size) and sa (ssbo_align) the host's tools build with. Played when a pack has no library but the run-time shader layer may make every shader
// (vka_shader.c lib_load, platform/android/SHADERS.md "Shaders the library lacks"): every key is a miss. 1 = L usable (0 only for a header string of the wrong length)
int vka_shlib_empty(vka_shlib *L, dmsh_vk_header *h, const char *version, const char *game, const char *abi, uint16_t sg, uint16_t sa, char *err, size_t errn);

// After an update that moved the library version: the run-time layer an earlier version left in layers (<layer folder>/lib, folders v-<version>), to be played while this
// version's is being made. It must read as this host's own ABI and translator answers and hold more shaders than this version's (cur, 12 hex digits) has so far; of several, the
// newest that holds at least half of what the fullest does (one that only ran for a moment is passed over). 1 = its file's path in out
int vka_shlib_older_layer(const char *layers, const char *cur, const char *game, const char *abi, uint16_t sg, uint16_t sa, char *out, size_t n);

uint64_t vka_shlib_key(const uint8_t md[8]);   // the host's 8-byte program key (prog_key) as the library's sort key: its 16 hex digits read as one big-endian number
const dmsh_vk_entry *vka_shlib_find(const vka_shlib *L, uint64_t key);   // NULL = not in the library
static inline const dmsh_vk_bind *vka_shlib_binds(const vka_shlib *L, const dmsh_vk_entry *e) { return L->bind + e->bind; }
// A compute shader with an image the translator tied to no slot: it runs, but what it writes there is lost. A library made before the translator could place it
// (UniformSlotImages.cs) keeps such entries, so the host takes it to lack them and the run-time layer translates each once more (vka_shader.c main_visible)
static inline int vka_shlib_unplaced_image(const dmsh_vk_entry *e, const dmsh_vk_bind *b) {
    for (unsigned i = 0; e->stage == DMSH_VK_STAGE_CS && i < e->bind_count; i++) if (b[i].kind == DMSH_VK_KIND_IMG && (b[i].flags & DMSH_VK_BF_NOSLOT)) return 1;
    return 0;
}
const dmsh_vk_module *vka_shlib_module(const vka_shlib *L, const dmsh_vk_entry *e, int variant);   // NULL = no module of that variant
// Offsets in the blob: the low 32 bits and the high bits of their records (a blob past 4 GiB; 0 in a smaller one)
static inline uint64_t vka_shlib_c1_off(const dmsh_vk_entry *e) { return (uint64_t)e->c1_off_hi << 32 | e->c1_off; }
static inline uint64_t vka_shlib_mod_off(const dmsh_vk_module *m) { return (uint64_t)m->off_hi << 32 | m->off; }
static inline const uint8_t *vka_shlib_c1(const vka_shlib *L, const dmsh_vk_entry *e) { return e->c1_len ? L->blob + vka_shlib_c1_off(e) : NULL; }
// The SPIR-V words of entry e's module m, decompressed when stored with zstd: malloc'd (the caller frees), *nbytes its size. NULL with err on a bad module
uint32_t *vka_shlib_spirv(const vka_shlib *L, const dmsh_vk_entry *e, const dmsh_vk_module *m, size_t *nbytes, char *err, size_t errn);
// Where the vertex shaders' set-0 bindings start: 0 as the library has them, or VKA_VS_LAST, behind every other stage's range (vka_pso.c vka_order_init, before the first
// shader). vka_shlib_spirv then gives a vertex module with its set-0 bindings moved there; whoever takes a vertex entry's binding records moves them too (vka_shader.c make_new)
enum { VKA_VS_LAST = 5 * DMSH_VK_STAGE_BINDINGS };   // compute shares the vertex range. The mesh emulation buffers at 381..384 never share a pipeline with a guest vertex stage.
extern uint32_t vka_vs_base;
uint32_t vka_shlib_vs_base(const vka_shlib *L, const dmsh_vk_entry *e);   // entry e's own: with vka_large_last only a vertex shader of more than VKA_PAD_UNITS descriptors is moved
// The place of the pixel shader's bindings behind the vertex shader's (DM_VK_FREE_PARTS, vka_psopad.c pad_units), in units of one descriptor (64 bytes with Turnip)
enum { VKA_PAD_UNITS = 16, VKA_PAD_BINDING = DMSH_VK_STAGE_FS * DMSH_VK_STAGE_BINDINGS - 1,   // (the geometry stage's last binding: a geometry shader that uses it gets no padding)
       VKA_PAD_LAST = VKA_VS_LAST - 1 };   // the same between a pixel shader's bindings and those of a large vertex shader behind them
// A geometry writer normally uses the padding slot for its per-primitive claim. When the
// shader itself uses that slot, put the claim after the transform feedback buffers (384..388).
enum { VKA_GS_CLAIM_BINDING = VKA_PAD_BINDING, VKA_GS_CLAIM_EXTRA = 389 };
_Static_assert(DMSH_VK_OVERFLOW_BASE > VKA_GS_CLAIM_EXTRA && VKA_VS_LAST % DMSH_VK_OVERFLOW_STEP == 0, "moving vertex bindings must preserve the overflow stage");
static inline uint16_t vka_gs_claim_binding(const dmsh_vk_entry *e, const dmsh_vk_bind *b) {
    for (unsigned i = 0; i < e->bind_count; i++)
        if (b[i].set == DMSH_VK_SET_DRAW && b[i].binding == VKA_GS_CLAIM_BINDING) return VKA_GS_CLAIM_EXTRA;
    return VKA_GS_CLAIM_BINDING;
}
extern int vka_free_parts;
extern uint32_t vka_large_last;   // with vka_free_parts: a large vertex shader's bindings lie behind the pixel shader's. 0 = no, else the units of a storage buffer
static inline uint32_t vka_pad_size(uint32_t desc, uint32_t ssbo) { return desc == 7 ? ssbo : desc == 1 ? 2 : 1; }   // VkDescriptorType: a storage buffer, a combined image sampler
static inline uint32_t vka_bind_units(const dmsh_vk_bind *b, unsigned n, uint32_t ssbo) {   // of a shader's set 0
    uint32_t u = 0;
    for (unsigned i = 0; i < n; i++) if (b[i].set == DMSH_VK_SET_DRAW && b[i].kind != DMSH_VK_KIND_TEX_POOL && b[i].kind != DMSH_VK_KIND_SAMP_POOL) u += vka_pad_size(b[i].desc, ssbo) * (b[i].count ? b[i].count : 1);
    return u;
}
static inline uint32_t vka_pad_start(uint32_t units) { return units <= VKA_PAD_UNITS ? VKA_PAD_UNITS : (units + VKA_PAD_UNITS - 1) / VKA_PAD_UNITS * VKA_PAD_UNITS; }
// Adds `add` to the binding of every variable of a vertex module's descriptor set 0, in place; the number moved, 0 for a module of another stage
int vka_shlib_move_vertex(uint32_t *w, size_t nw, uint32_t add);
// The device's VkSubgroupFeatureFlags (vka_dev.c, once known): a profile edit whose module declares a subgroup capability outside them is not applied (vka_shlib_spirv).
// Until it is called every edit applies, as before
void vka_shlib_device_subgroup_ops(uint32_t ops);
// What an entry is, as one number for the pipeline cache's stamp (vka_pso.c, vka_pckeep.h): the 64-byte entry with its positions in the file zeroed (first module, first
// binding, c1 offset), its binding records, its c1 bytes, and each module record (offset zeroed) with its bytes as stored. Two libraries give the same number for an entry
// whose shader is byte for byte the same, wherever it lies in each file and whatever their headers say (a restamped library, a delta update's reused entries); never 0
uint64_t vka_shlib_entry_hash(const vka_shlib *L, const dmsh_vk_entry *e);
// The first entry of L that is e's shader under another key: a vertex or pixel shader, the same entry but for its key, the same bindings, and c1 bytes and modules at the same
// place in the file, where the library's writer puts equal ones (vk_writer.py write_library; a library made before that has none), so only the tables are read. e itself
// when there is none, and before vka_shlib_find_same looked (once, for a library opened from its file). e: an entry of L's table
void vka_shlib_find_same(vka_shlib *L);
const dmsh_vk_entry *vka_shlib_same(const vka_shlib *L, const dmsh_vk_entry *e);
// A header string (shaders, game, inputs: 16 bytes NUL padded) as a C string
void vka_shlib_str(const char field[16], char out[17]);

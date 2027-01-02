// SPIR-V rewrites made by the replay at pipeline time, in vka_spvpatch.c and the vka_spv_*.c beside it. Plain C, no Vulkan
#pragma once
#include <stddef.h>
#include <stdint.h>
// Expand fixed-size vertex input arrays. Also collect declared vertex outputs and pixel inputs (vka_spv_fout_comps)
// during reflection, so a draw can recognize a new pairing with missing locations. Unknown layouts keep the original pair.
void vka_spv_vin_arrays(const uint32_t *w, size_t nw, uint32_t *mask, uint64_t *types, uint32_t *outputs);
// Parts pass only. The locations and components actually exchanged by translated vec4 stages.
typedef struct { uint32_t loc, lane[4]; } vka_spv_slots;
typedef struct vka_stage_io {
    vka_spv_slots in, out;
    int8_t valid;   // 0 unread, 1 usable, -1 unknown
    uint8_t position, layer, depth, colour;   // position written by VS or read by GS, layer written by GS or read by FS
    uint8_t builtin;   // the fragment reads a system input such as FragCoord
} vka_stage_io;
void vka_spv_stage(const uint32_t *w, size_t nw, unsigned stage, vka_stage_io *io);
// The colour outputs 0 to 7 (a bit each) that can hold whole numbers: all but those with an ordinary colour, where three or more components vary, float
// arithmetic made one and integer arithmetic (conversions included) none. All 8 when the module cannot be read.
uint32_t vka_spv_whole_outputs(const uint32_t *w, size_t nw);
// The vertex module w (nw words) with the vec4 float Input variables at the locations of umask retyped as uvec4 and those of smask as ivec4, every load of them bit-cast back
// to float: the shader then sees the integer register bits Maxwell's fetch gives an integer format. A malloc'd copy (*out_nw words), or NULL with the reason in err
int vka_spv_gs_vertices(const uint32_t *w, size_t nw);   // the vertices of a geometry shader's input primitive as its module declares it (1, 2, 3; 4 and 6 with adjacency), 0 none
int vka_spv_gs_min(const uint32_t *w, size_t nw);   // smallest primitive covering every constant input subscript, 0 if unknown
uint32_t *vka_spv_gs_input(const uint32_t *w, size_t nw, uint32_t n, size_t *out_nw, char *err, size_t errn);   // the module for primitives of n vertices
int vka_spv_builtin(const uint32_t *w, size_t nw, uint32_t builtin);   // whether a variable or member is decorated with that BuiltIn
int vka_spv_dual_source(uint32_t **w, size_t *nw);   // colour output 1 as target 0's second blend source
uint32_t *vka_spv_vin_retype(const uint32_t *w, size_t nw, uint32_t umask, uint32_t smask, size_t *out_nw, char *err, size_t errn);
// Subgroup operations and built-ins rewritten as subgroups of one invocation, for a stage the device runs none in. A malloc'd copy (*out_nw words,
// *changed = 1), NULL with err empty when the module has none, NULL with the reason in err when it cannot be rewritten
uint32_t *vka_spv_subgroup_single(const uint32_t *w, size_t nw, size_t *out_nw, int *changed, char *err, size_t errn);
// 1 when module w (nw words) decorates BuiltIn SubgroupId or NumSubgroups: it addresses whole subgroups, which vka_spv_subgroup_single leaves as the device has them
int vka_spv_subgroup_rows(const uint32_t *w, size_t nw);
// 1 when a compute module decodes sRGB and stores the result opaque: it holds the decode's constants (0.04045, 1 / 12.92, 1 / 1.055, 2.4) and not the encode's (0.0031308),
// and the last component of every texel it writes is the constant 1. For a network known by its interface to scale one image into another (vka_draw.c ndsr_iface)
int vka_spv_srgb_opaque(const uint32_t *w, size_t nw);
// What must run once a pixel in a pixel module: its discards (a cut-out's edge), VKA_CUTS_WRITE when it writes memory other than by a minimum, maximum, and / or (one run or four leave the
// same: a game's record of the texture levels it wants), VKA_CUTS_ALL when it writes depth or the sample mask, reads its sample or cannot be read
enum { VKA_CUTS_WRITE = 254, VKA_CUTS_ALL = 255 };
int vka_spv_pixel_cuts(const uint32_t *w, size_t nw);
// Whether the first invocation of the first workgroup of a compute module sets up memory for the other workgroups (vka_spv_first.c, DM_VK_FIRST_GROUP)
int vka_spv_first_group(const uint32_t *w, size_t nw);
// The float textures and images (bindings base + n) whose texels a module treats as whole numbers: all, and the buffer textures among them (vka_spv_int.c)
void vka_spv_int_uses(const uint32_t *w, size_t nw, uint32_t base, uint64_t *all, uint64_t *buf);
// Keep the form without texels that may also feed float operations through a reassigned variable.
// optional: one pixel binding with weaker evidence. Try all and all | optional.
typedef struct { uint64_t all, buf, unmixed, optional; } vka_int_masks;
vka_int_masks vka_spv_int_forms(const uint32_t *w, size_t nw, uint32_t base);
// Float vec4 inputs used only as whole numbers, by location and sign. Disjoint masks for vka_spv_vin_retype.
void vka_spv_vin_uses(const uint32_t *w, size_t nw, uint32_t *u, uint32_t *s);
// The other workgroups of a dispatch of x, y, z: up to three boxes {base x, y, z, count x, y, z} that with workgroup 0 cover it once. Returns how many
static inline int vka_after_first_group(uint32_t x, uint32_t y, uint32_t z, uint32_t box[3][6]) {
    int n = 0;
    #define BOX(...) do { const uint32_t b_[6] = {__VA_ARGS__}; for (int k_ = 0; k_ < 6; k_++) box[n][k_] = b_[k_]; n++; } while (0)
    if (x > 1) BOX(1, 0, 0, x - 1, 1, 1);
    if (y > 1) BOX(0, 1, 0, x, y - 1, 1);
    if (z > 1) BOX(0, 0, 1, x, y, z - 1);
    #undef BOX
    return n;
}
// Each scalar shuffle of lane (SubgroupLocalInvocationId & ~31) | k, k a constant under 32, as broadcasts of lanes k and 32 + k and a select on the half: right only where
// the subgroup has exactly 64 lanes (vka_spv_bcast.c). A malloc'd copy (*out_nw words, *sites the shuffles rewritten); NULL with err empty when the module has none, NULL
// with the reason in err when it cannot be read
uint32_t *vka_spv_half_bcast(const uint32_t *w, size_t nw, size_t *out_nw, int *sites, char *err, size_t errn);
// A geometry shader's memory writes, counted (the return; -1 with err on failure) and, with out and a count above 0, the module with each of them made only by the run of
// the shader that first claims its primitive in the storage buffer at set 0 binding (zeroed for each draw, a word per primitive), malloc'd (*out_nw words)
int vka_spv_gs_claim(const uint32_t *w, size_t nw, uint32_t binding, uint32_t **out, size_t *out_nw, char *err, size_t errn);
// A pixel shader's float colour outputs at the locations of umask / smask as unsigned / signed integers of their bits (each store bit-cast), for integer attachments: malloc'd
// (*out_nw words), NULL with the reason in err
uint32_t *vka_spv_fout_retype(const uint32_t *w, size_t nw, uint32_t umask, uint32_t smask, size_t *out_nw, char *err, size_t errn);
// A compute-like module's specialization constants made plain constants, SpecId spec_id taking value, when it reads a subgroup lane built-in (Qualcomm's driver reads the
// lane as 0 in such a module that has any specialization constant): malloc'd (*out_nw words), NULL when there is nothing to do or it cannot
uint32_t *vka_spv_spec_freeze(const uint32_t *w, size_t nw, uint32_t spec_id, uint32_t value, size_t *out_nw);
uint32_t *vka_spv_spec_fold(const uint32_t *w, size_t nw, uint32_t spec_id, uint32_t value, size_t *out_nw);   // the same in a module that reads no lane built-in too: for a pipeline made without VkSpecializationInfo
// The module's float storage images of unknown format at set 0 bindings base + n (n in umask / smask) as images of uint / int sampled type, each read and written texel
// bit-cast, for integer textures bound to them (a formatted surface access moves register bits the texture's format reads): malloc'd (*out_nw words), NULL with the reason in err
uint32_t *vka_spv_img_retype(const uint32_t *w, size_t nw, uint32_t base, uint64_t umask, uint64_t smask, size_t *out_nw, char *err, size_t errn);
// A vertex shader that writes no point size, writing `size` at its start (NVN's SetPointSize; Vulkan has no such state): malloc'd (*out_nw words), NULL with err empty when it
// writes one itself, NULL with the reason in err
uint32_t *vka_spv_point_size(const uint32_t *w, size_t nw, float size, size_t *out_nw, char *err, size_t errn);
// An instanced variant of a vertex or pixel shader: reads of the uniform block at `binding` moved by a per-instance offset (a uint vertex input at `loc`, passed flat to
// the pixel shader), malloc'd (*out_nw words), NULL with the reason in err
uint32_t *vka_spv_instance(const uint32_t *w, size_t nw, uint32_t binding, uint32_t loc, size_t *out_nw, char *err, size_t errn);
// A geometry shader with outputs added for the pixel shader's inputs it does not write, each copied from the vertex shader's output at the same location for the vertex
// emitted (or null when the vertex shader has none): the passthrough copies a shader translated alone lacks. A malloc'd copy (*out_nw words; *copied /
// *nulled the locations added); NULL with err empty when the pixel shader reads nothing more, NULL with the reason in err when it cannot be made
uint32_t *vka_spv_gs_link(const uint32_t *gw, size_t gn, const uint32_t *vw, size_t vn, const uint32_t *fw, size_t fn, uint32_t *copied, uint32_t *nulled, size_t *out_nw, char *err, size_t errn);
// A geometry shader that may emit nothing for a primitive made to emit one degenerate primitive instead (Adreno's binning pass). NULL with err empty: nothing to do
uint32_t *vka_spv_gs_fill(const uint32_t *w, size_t nw, size_t *out_nw, char *err, size_t errn);
// A pixel shader that reads its triangle's corners (vka_spv_corners.c): each such input is a value the geometry shader of vka_spv_corner_gs writes at a location of its own. attr: the attribute whose vec4 at `corner`
// it is; 32 the coordinates between the corners, 33 the same without perspective. vka_spv_corners changes a pixel or vertex module in place (it never grows) -> how many (a vertex module: 0), -1 too many
typedef struct { uint8_t loc, attr, corner; } vka_corner;
enum { VKA_CORNERS = 32 };
int vka_spv_corners(uint32_t *w, size_t *nw, vka_corner out[VKA_CORNERS]);
uint32_t *vka_spv_corner_gs(const vka_corner *c, int n, int prim_id, size_t *out_nw);
// A pixel shader's float colour outputs written as 0 where the value is NaN or infinite (the profile's fs_nan_zero). A malloc'd copy (*out_nw words, *sites
// the stores rewritten); NULL with err empty: no such store; NULL with the reason in err: an output used in a way this does not rewrite
uint32_t *vka_spv_fout_finite(const uint32_t *w, size_t nw, int clear_only, size_t *out_nw, int *sites, char *err, size_t errn);
// A pixel shader's colour outputs: the components each location's stores can write (bit c of comp[loc]), for the colour write mask: 0, or -1 when the module is not read
int vka_spv_fout_comps(const uint32_t *w, size_t nw, uint8_t comp[8], uint32_t *inputs);
// Texture-use feedback for the texture pool (vka_spv_poolfb.c vka_spv_pool_fb): before each read of the pool (a one-index access chain into the sampled-image array at set
// `set` binding `tex_binding`) the module sets bit (id & 31) of word id >> 5 of a storage buffer at set `fb_set` binding `fb_binding`, id the index's low 20 bits: an atomic
// OR when a load finds the bit clear, one test at the block's end for all its reads (a loop's header block: the OR alone, at the read). flags: VKA_PFB_VTX_STORES (the device has vertexPipelineStoresAndAtomics: vertex, tessellation and geometry modules may take it),
// VKA_PFB_EARLY (a pixel shader whose tests can give the same result early gets EarlyFragmentTests: its stores would otherwise move its depth test after shading).
// alpha_spec: the SpecId of the alpha test's function (DMSH_VK_SPEC_ALPHA_FUNC). A malloc'd copy (*out_nw words; *sites the reads given code; *early 0 no mode added,
// 1 added and right for every pipeline without alpha to coverage, 2 added and right only with the alpha test off too); NULL with err empty when the module reads no pool,
// NULL with the reason in err when it cannot take the code (the module is then used as it is: its pool reads report nothing)
// VKA_PFB_KILL (a measurement, wrong at cut-outs that write depth): a pixel shader with a discard of its own gets the mode too. VKA_PFB_AHEAD:
// the bitmap asked as soon as the ID is known, when that is in an earlier block than the read, and one branch for all reads of a block. Without it the code is the one of Dev 793
enum { VKA_PFB_VTX_STORES = 1, VKA_PFB_EARLY = 2, VKA_PFB_KILL = 4, VKA_PFB_AHEAD = 8 };
uint32_t *vka_spv_pool_fb(const uint32_t *w, size_t nw, uint32_t set, uint32_t tex_binding, uint32_t fb_set, uint32_t fb_binding, unsigned flags, uint32_t alpha_spec, size_t *out_nw, int *sites, int *early, char *err, size_t errn);
// Lists (buffer textures) read through the pool, at any address (vka_spv_poollist.c): each read of a pool image at (x & 0x3FFF, x >> 14) takes the list's start and length from
// word ID of a read-only table at byte `tab_at` of set `tab_set` binding `tab_binding`; a pool image's size is cut to the length. A malloc'd copy (*sites the reads and sizes); NULL: none, or no memory
#define VKA_NO_LIST 0xFFFFFFC0u   // the word of an ID that names no list: start 0, no end
#define VKA_LIST_AT ((VKA_WIDE_FIRST + VKA_WIDE_LOCKS) * 4u)   // where the host's table is: behind the bitmap and the locks, in their binding, so no pipeline layout changes with it
#define VKA_LIST_CODE "lists read in place 3\n"   // what vka_spv_pool_lists writes: counted up when that changes, so that stored shader parts and compute pipelines are gone through again
uint32_t *vka_spv_pool_lists(const uint32_t *w, size_t nw, uint32_t set, uint32_t tex_binding, uint32_t tab_set, uint32_t tab_binding, uint32_t tab_at, size_t *out_nw, int *sites);
// A pixel shader's user inputs moved to other locations, or made constant, for another earlier stage than its own (vka_spvpatch.c vka_spv_input_remap): the input at location
// L < 16 moves to nibble L of map, or with nibble 0xf becomes a Private (0, 0, 0, 1). A malloc'd copy (*out_nw words; *moved / *consts the original locations of each kind);
// NULL with err empty when nothing changes, NULL with the reason in err when it cannot be made
uint32_t *vka_spv_input_remap(const uint32_t *w, size_t nw, uint64_t map, size_t *out_nw, uint32_t *moved, uint32_t *consts, char *err, size_t errn);
// The 16-byte raw global memory loads of a module (a helper int H(int lo, int hi) that looks the address up in the pool table and loads a uvec4 through a physical
// pointer, storing words 1..3 to a Private array) rewritten (vka_spv_rawload.c vka_spv_rawload, DM_VK_RAWLOAD): mode 1 calls a function that reads through the table entry
// H chose last, kept in six Private words, and calls H only when the address leaves it (the same words); mode 9 (a diagnostic, wrong picture) reads every raw load from
// the table's sink with no lookup. A malloc'd copy (*out_nw words; *calls the call sites retargeted); NULL with err empty when the module has no wide helper, no call
// of it, or mode is another value; NULL with the reason in err when something that looks like a wide helper is refused
uint32_t *vka_spv_rawload(const uint32_t *w, size_t nw, int mode, size_t *out_nw, int *calls, char *err, size_t errn);
// A module's calls of its raw load functions (after vka_spv_rawload) that stand in one block and need nothing of one another, up to 8 of one function at a time, made one
// call that checks all their addresses and then loads (vka_spv_rawgroup.c, DM_VK_RAWGROUP): the same words. Not a vertex module. A malloc'd copy (*groups, *calls of
// them); NULL: nothing to group
uint32_t *vka_spv_rawgroup(const uint32_t *w, size_t nw, int mode, size_t *out_nw, int *groups, int *calls);
// Share page lookups for single-word fragment loads from one base across blocks.
// Before rawload and rawgroup. Returns a malloc'd copy or NULL to leave the module alone.
uint32_t *vka_spv_rawpages(const uint32_t *w, size_t nw, size_t *out_nw, int *groups, int *calls);
// A module that declares Int64 only to make physical storage buffer pointers from two 32-bit words (OpCompositeConstruct uvec2, OpBitcast to a 64-bit integer,
// OpConvertUToPtr) made without 64-bit integers: each pointer an OpBitcast of its uvec2, Int64 and the 64-bit types gone (vka_spvpatch.c vka_spv_i64_ptr), for a device
// without shaderInt64. A malloc'd copy (*out_nw words, *sites the pointers made); NULL with err empty when the module declares no Int64, NULL with the reason in err
// when it uses a 64-bit integer for anything else
uint32_t *vka_spv_i64_ptr(const uint32_t *w, size_t nw, size_t *out_nw, int *sites, char *err, size_t errn);
// The clip position through NVN's viewport swizzle: 3 bits per component x, y, z, w, NVNviewportSwizzle ^ 2 * component (vka_spv_geometry.c). malloc'd; NULL with the reason in err: not rewritten
uint32_t *vka_spv_vp_swizzle(const uint32_t *w, size_t nw, uint32_t swz, size_t *out_nw, char *err, size_t errn);
// A module that makes half floats (which & 1: PackHalf2x16, OpFConvert to 16 bits) or turns whole numbers into floats (which & 2), with a request to round them to the nearest, even on a tie, as
// the consoles do; where nothing is asked a driver may cut them off (Turnip does). For a device with shaderRoundingModeRTEFloat16 or 32. malloc'd (*out_nw words), NULL when there is nothing to do
uint32_t *vka_spv_round_even(const uint32_t *w, size_t nw, int which, size_t *out_nw);
// A compute module whose workgroups wait for one another in a loop, with a request for fair scheduling added: malloc'd (*out_nw words), NULL when there is nothing to do
uint32_t *vka_spv_fair(const uint32_t *w, size_t nw, size_t *out_nw);
// The twins a pixel shader's module can have (VKPT_CENTROID, VKPT_LATE), without making it: most have neither. vka_spv_pool_fb still decides about a late one
int vka_spv_twins(const uint32_t *w, size_t nw, uint32_t alpha_spec);
// A module without the Centroid marks of its inputs: malloc'd (*out_nw words), NULL when it has none
uint32_t *vka_spv_centroid(const uint32_t *w, size_t nw, size_t *out_nw);
// Integer results that follow from constants alone (the component of a constant buffer word in an array of records), written as those constants:
// malloc'd (*out_nw words, *folds the results that need more than constant folding), NULL when there is none
uint32_t *vka_spv_lowbits(const uint32_t *w, size_t nw, size_t *out_nw, int *folds);
// A pixel shader's reads of a 2D picture at a screen-linear (NoPerspective) input's own position, at the pixel's exact place where the two are the same but for the hardware's
// interpolation error (vka_spv_samesize.c, DM_VK_SAME_SIZE): a malloc'd copy (*sites reads); NULL: nothing to change
uint32_t *vka_spv_samesize(const uint32_t *w, size_t nw, size_t *out_nw, int *sites);
// Whether a module has ray queries, and such a module made for a device without them (vka_spv_norays.c): malloc'd, every ray hits nothing; NULL: not a module it can read
int vka_spv_rays(const uint32_t *w, size_t nw);
uint32_t *vka_spv_no_rays(const uint32_t *w, size_t nw, size_t *out_nw);
// Whether a module has 64-bit image minimums or maximums, and such a module made for a device without them (vka_spv_wide.c): each one done with 32-bit words under a lock of its
// pixel, one of VKA_WIDE_LOCKS words from `first` on in the storage buffer at set, binding. malloc'd; NULL: not a module it can read, or one that does something else with them
enum { VKA_WIDE_FIRST = 1 << 15, VKA_WIDE_LOCKS = 1 << 14 };   // (the host's: right behind the bitmap of the pool reads, vka_texpool.c)
int vka_spv_wide(const uint32_t *w, size_t nw);
uint32_t *vka_spv_wide_lock(const uint32_t *w, size_t nw, uint32_t set, uint32_t binding, uint32_t first, size_t *out_nw);
// A pixel shader's early discards ahead of implicit derivatives (texture levels) made demotions to a helper invocation, which stays in its quad for its neighbours
// (vka_spv_demote.c, DM_VK_KILL_DEMOTE): a malloc'd copy (*out_nw words, *changed discards); NULL with err empty: nothing to do, else why the module was not read
uint32_t *vka_spv_kill_demote(const uint32_t *w, size_t nw, size_t *out_nw, int *changed, char *err, size_t errn);
// A vertex module that reads through physical storage pointers, with every load and calculation of a block placed right before its first user:
// malloc'd (*out_nw == nw words, the same instructions), NULL when it is another kind of module, writes anything but its own variables or is in that order already
uint32_t *vka_spv_sink(const uint32_t *w, size_t nw, size_t *out_nw);
// A task or mesh module that ends its lanes late with a test it could have made early, with the test asked for the whole subgroup before the long part (vka_spv_early.c):
// malloc'd, NULL when it is another kind of module or has no such test. Uses subgroupAny: only where the device has the vote operations
uint32_t *vka_spv_early(const uint32_t *w, size_t nw, size_t *out_nw);
// vka_spv_flat.c: every lane walks past every subgroup operation, for vka_spv_lanes32. merges: the merge labels of loops all lanes go round together (*nmerges: room, then how many)
uint32_t *vka_spv_flat(const uint32_t *w, size_t nw, uint32_t *merges, int *nmerges, size_t *out_nw, char *err, size_t errn);
// Compute can have several functions. Flatten just fn (0: inline one-block helpers first), taking calls of sync functions and barriers outside the mask.
// active[result] gets the participation mask of each exchange. votes[i] gets the vote that keeps the entire workgroup in loop i.
typedef struct { uint32_t fn, *active, *votes; const uint8_t *sync; } vka_flat_cs;
uint32_t *vka_spv_flat_cs(const uint32_t *w, size_t nw, uint32_t *merges, int *nmerges, size_t *out_nw, char *err, size_t errn, vka_flat_cs *cs);
// A mesh module whose vertices go straight to their outputs instead of through a copy in workgroup memory (vka_spv_vstore.c). Only for the way to the compute form, where
// an output may be written at any time and by any lane. A malloc'd module, or NULL: not of that shape.
uint32_t *vka_spv_vstore(const uint32_t *w, size_t nw, size_t *out_nw);

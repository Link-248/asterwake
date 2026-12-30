// SPDX-FileCopyrightText: Copyright 2026 Hokkaido contributors (the compute mesh emulation: pavelgajdo/Hokkaido #569)
// SPDX-FileCopyrightText: Copyright 2026 Banana Native (this port)
// SPDX-License-Identifier: GPL-3.0-or-later
//
// NVN2 task and mesh programs as compute shaders, and the vertex shaders that draw what they wrote (vka_memu_spv.c). Plain C, no Vulkan: unit-tested on the Mac
// (dm/host/tests t_android_memu). The record and arena layout is vka_memu_abi.h's. GPL-3.0-or-later: see vka_memu_abi.h.
#pragma once
#include <stddef.h>
#include <stdint.h>

// What a task or mesh module of the library is, read from the module itself (the translator's SpirvMeshEntry.cs forms). Words: what one vertex or primitive takes in
// the arena. A vertex: position x, y, z, w, then the point size (points), then 4 words per per-vertex location in vloc order. A primitive: its indices (3, or 1 for
// a point), then a cull word if present, 4 words per per-primitive location in ploc order, and an optional PrimitiveId word.
// an indexed draw's primitive is its 3 indices only
typedef struct {
    int task;                       // 1 task (TaskEXT), 0 mesh (MeshEXT)
    uint32_t local[3], threads;     // the workgroup
    uint32_t payload_words;         // the task payload the module writes (task) or reads (mesh; 0: it reads none)
    uint32_t max_v, max_p;          // mesh: OutputVertices, OutputPrimitivesEXT
    int points;                     // mesh: OutputPoints (else OutputTrianglesEXT)
    int point_size, cull;           // mesh: the per-vertex block has PointSize; the CullPrimitiveEXT array is there
    uint8_t vloc[32], ploc[32];     // mesh: the per-vertex and per-primitive generic locations, in arena order (ascending)
    int nvloc, nploc;
    uint32_t vw, pw;                // mesh: words per vertex, words per primitive (the expanded form's)
    uint32_t id_slot;              // flat PrimitiveId location + 1 (0 when absent), after the generic values in each primitive's record
    int indexed;                    // mesh: drawn as indexed triangles (triangles without per-primitive values); else expanded (each corner a vertex of its own)
    uint32_t idv;                   // DM_VK_MEMU_SHARE: triangles whose only per-primitive value is PrimitiveId are indexed too, their numbers behind the workgroup's vertices, in the room of idv of them (0: not so)
} vka_memu_layout;
extern int vka_memu_share;          // DM_VK_MEMU_SHARE as the first layout read found it, for the whole process; a test sets it (0, 1) before
#define VKA_MEMU_VS_IDS 2           // vka_memu_vs form: of a layout with idv, the expanded draw that hands the pixel shader the number. Without it: the indexed draw, no number
#define VKA_MEMU_KEY_CS 0x4d454d555f43535full   // a compute form's key: the shader's key XOR this (XOR VKA_MEMU_KEY_GL for GL depth): no library key
#define VKA_MEMU_KEY_GL 0x00000000474c3130ull
#define VKA_MEMU_KEY_VS 0x4d454d555f56535full
#define VKA_MEMU_KEY_SOA 0x0000000000534f41ull   // XORed into a mesh shader's compute form and vertex shader made component-major (vka_memu_vword)
// The derived forms by key tag: the compute form (GL depth 0, 1) and the vertex shader, each vertex-major, then component-major (prewarm: vka_memu_by_key, vka_pwshader.inc)
#define VKA_MEMU_KEY_IDS 0x0000000000494453ull   // XORed into the vertex shader that hands over the primitive's number, of a layout with idv (DM_VK_MEMU_SHARE)
#define VKA_MEMU_KEY_MANY 0x000000004d414e59ull   // XORed into the compute form that runs several draws in one dispatch (DM_VK_MEMU_MANY)
#define VKA_MEMU_NTAG 12
// (form i: 0..5 cs(gl, soa) and vs(soa); 6..7 vs with VKA_MEMU_KEY_IDS in each order; 8..9 many with soa=0 (gl 0, 1); 10..11 many with soa=1 (gl 0, 1))
static inline int vka_memu_tag_many(int i) { return i >= 8; }
static inline int vka_memu_tag_ids(int i) { return i == 6 || i == 7; }
static inline int vka_memu_tag_vs(int i) { return i < 6 ? i % 3 == 2 : i < 8; }
static inline int vka_memu_tag_gl(int i) { return i < 6 ? i % 3 == 1 : i >= 8 && (i & 1); }
static inline int vka_memu_tag_soa(int i) { return i < 6 ? i >= 3 : i == 7 || i >= 10; }
static inline int vka_memu_tag_form(int i) { return vka_memu_tag_soa(i) | (vka_memu_tag_ids(i) ? VKA_MEMU_VS_IDS : 0); }   // a vertex shader's form (vka_memu_vs)
static inline uint64_t vka_memu_tag(int i) {
    return (vka_memu_tag_vs(i) ? VKA_MEMU_KEY_VS : VKA_MEMU_KEY_CS ^ (vka_memu_tag_gl(i) ? VKA_MEMU_KEY_GL : 0)) ^ (vka_memu_tag_soa(i) ? VKA_MEMU_KEY_SOA : 0) ^ (vka_memu_tag_ids(i) ? VKA_MEMU_KEY_IDS : 0) ^ (vka_memu_tag_many(i) ? VKA_MEMU_KEY_MANY : 0);
}

// The layout of a task or mesh module. 1 = known; 0 with the reason in err (a form the emulation does not take: lines, other built-in outputs, 16-bit outputs)
int vka_memu_layout_of(const uint32_t *w, size_t nw, vka_memu_layout *L, char *err, size_t errn);
// The record words a mesh draw of this layout takes from the host (vka_memu_abi.h): VKA_MEMU_R_VSTRIDE, _PSTRIDE, _VW, _MAXV, _DRAWV and the VKA_MEMU_F_INDEXED /
// _INTERLEAVED flags
void vka_memu_rec_mesh(const vka_memu_layout *L, uint32_t rec[32]);

// The task or mesh module w as a GLCompute module (malloc'd, *out_nw words; NULL with the reason in err): its entry point dispatched over the draw's workgroups
// (WorkgroupId.x + WorkgroupId.y x NumWorkgroups.x, past VKA_MEMU_R_NTASK / _TOTAL returning), its record at the push constant. A task module writes its payload and its
// mesh workgroup count into the arena where OpEmitMeshTasksEXT was; a mesh module finds its task by a binary search of the offsets and copies that task's payload into
// its own workgroup memory, and stores its vertices and primitives into the arena where it stored its outputs (no OpSetMeshOutputsEXT). Its workgroup index is the one
// the program reads as WorkgroupId (CtaId): its index among its task's mesh workgroups, or, without a task, the draw's first workgroup plus its own index (task: the same)
// soa: the vertex region component-major (vka_memu_vword; a mesh module only, a task module ignores it). Invocation 0 of a draw's first workgroup adds the draw's
// workgroups to the control word VKA_MEMU_CTL_MESH_WG / _TASK_WG (set 0 binding VKA_MEMU_CTL_BINDING). The search for the task takes the steps it needs unless the record has
// VKA_MEMU_F_SEARCH_FULL (all 17, the old form; the result is the same)
uint32_t *vka_memu_cs(const uint32_t *w, size_t nw, int soa, size_t *out_nw, char *err, size_t errn);
// pair: two of the draw's workgroups in one of 64 invocations (vka_memu_pair.inc), for a library built for 64 lanes and a pipeline pinned to 64. The draw's record has
// VKA_MEMU_F_PAIR_MESH / _TASK then, and half the workgroups are dispatched. vka_memu_pair_ok: may this module (as the library has it) be paired? else *why
uint32_t *vka_memu_cs2(const uint32_t *w, size_t nw, int soa, int pair, size_t *out_nw, char *err, size_t errn);
uint32_t *vka_memu_many(const uint32_t *w, size_t n, size_t *out_nw, char *err, size_t errn);   // a finished compute form made to run up to VKA_MEMU_MANY_MAX draws in one dispatch (vka_memu_many.inc); NULL: not this one, err why
uint32_t *vka_spv_many(const uint32_t *w, size_t n, uint64_t same, size_t *out_nw, char *err, size_t errn);   // the same for an ordinary compute shader: jobs of x by y by 1 workgroups as one of x by y by jobs; same: the set-0 bindings (bit b) that stay as they are. NULL: it cannot be joined (err)
int vka_memu_pair_ok(const uint32_t *w, size_t nw, uint32_t shared_max, int votes, const char **why);   // votes: its only votes are those of vka_spv_early
int vka_spv_exchanges(const uint32_t *w, size_t n);   // a compute exchange or reduction that vka_spv_lanes32 can try
// A compute module of whole warps, or a task or mesh module of 32 invocations, for a chip with fewer lanes. NULL: not this one, err why
uint32_t *vka_spv_lanes32(const uint32_t *w, size_t n, uint32_t shared_max, size_t *out_nw, char *err, size_t errn);
// The vertex shader that draws a mesh layout's arena words: indexed (VertexIndex = the arena vertex) or expanded (VertexIndex = slot x DRAWV + primitive x corners +
// corner), with Position (Invariant), PointSize for points, every per-vertex location, and every per-primitive location as an output of each of its corners. Set 0
// binding VKA_MEMU_ARENA_BINDING. soa: it reads the vertex region component-major, as vka_memu_cs(soa) wrote it. malloc'd (*out_nw words), NULL with the reason in err
uint32_t *vka_memu_vs(const vka_memu_layout *L, int form, size_t *out_nw, char *err, size_t errn);   // form: soa, | VKA_MEMU_VS_IDS

// Where a vertex's words are, shared by the compute form (which stores them), the vertex shader (which reads them) and the tests (t_android_memu checks that the two
// agree for every vertex and word). A workgroup's vertex region starts at word slot (a multiple of vw: of the slot for an expanded draw). Vertex-major (soa 0):
// word w of vertex v at slot + v x vw + w, so one store of the 32 lanes (vertex lid) touches 32 places vw words apart. SoA (soa 1, DM_VK_MESH_EMU_SOA):
// when the layout is 16-byte (4-word) aligned (vka_memu_v4_aligned: no PointSize and interleaved slot divisible by 4), attribute-major vec4 SoA places attribute a = w >> 2
// of vertex v at slot + (w & ~3) x max_v + 4 x v + (w & 3) so adjacent lanes write and pull coalesced 16-byte uvec4 slots in one 128-bit memory op; otherwise
// scalar component-major at slot + w x max_v + v.
// An indexed draw's index of vertex v is slot / vw + v vertex-major; SoA it is (slot / vw << vka_memu_vbits) + v, from which the vertex shader takes the slot
// and v back (the slot need not be a multiple of the region)
static inline int vka_memu_v4_aligned(const vka_memu_layout *L) {
    if (!L || L->task || (L->vw & 3u)) return 0;
    if (!L->indexed && (((uint64_t)L->max_v * L->vw + (uint64_t)L->max_p * L->pw) & 3u)) return 0;
    return 1;
}
static inline uint32_t vka_memu_vbits(const vka_memu_layout *L) { uint32_t k = 0; while ((1u << k) < L->max_v) k++; return k; }
static inline uint32_t vka_memu_vword(const vka_memu_layout *L, int soa, uint32_t slot, uint32_t v, uint32_t w) {
    if (!soa) return slot + v * L->vw + w;
    if (vka_memu_v4_aligned(L)) return slot + (w & ~3u) * L->max_v + (v << 2) + (w & 3u);
    return slot + w * L->max_v + v;
}
static inline uint32_t vka_memu_vindex(const vka_memu_layout *L, int soa, uint32_t slot, uint32_t v) { return soa ? ((slot / L->vw) << vka_memu_vbits(L)) + v : slot / L->vw + v; }
// The vertex shader's side of an indexed draw: word w of the vertex of index n
static inline uint32_t vka_memu_vread(const vka_memu_layout *L, int soa, uint32_t n, uint32_t w) {
    if (!soa) return n * L->vw + w;
    uint32_t k = vka_memu_vbits(L);
    return vka_memu_vword(L, 1, (n >> k) * L->vw, n & ((1u << k) - 1u), w);
}
// Component-major indices of an indexed draw fit: every index of an arena of cap words below 0xffffffff (a primitive restart value) and within the device's
// maxDrawIndexedIndexValue. An expanded draw has no indices: always
static inline int vka_memu_soa_fits(const vka_memu_layout *L, uint32_t cap, uint32_t max_index) {
    if (!L->indexed) return 1;
    uint64_t top = ((uint64_t)(cap / L->vw) << vka_memu_vbits(L)) + L->max_v;
    return top < 0xffffffffull && top <= (uint64_t)max_index;
}
// A pixel shader of per-primitive inputs (PerPrimitiveEXT, made Flat by the library build) for a vertex pipeline: the decoration, MeshShadingEXT and SPV_EXT_mesh_shader
// dropped, every such input flat. malloc'd (*out_nw words); NULL with err empty when the module has none
uint32_t *vka_memu_fs_flat(const uint32_t *w, size_t nw, size_t *out_nw, char *err, size_t errn);
// The generic locations a mesh layout writes. The extra PrimitiveId slot cannot satisfy a generic input.
uint64_t vka_memu_vs_locs(const vka_memu_layout *L);
// The user input locations a pixel shader reads (bit L for location L; an array takes one location per element) into *mask: 1, or 0 when it cannot tell (a block of
// inputs, a 64-bit or matrix input, a location past 63, not SPIR-V)
int vka_memu_fs_input_locs(const uint32_t *w, size_t nw, uint64_t *mask);

// The same generic mask plus the separate PrimitiveId input, before any location replacement.
int vka_memu_fs_inputs(const uint32_t *w, size_t nw, uint64_t *mask, int *primitive_id);
// Rewrite a direct flat signed PrimitiveId on a private copy of a translated fragment shader (after vka_memu_fs_flat).
// slot is the emulated vertex shader's id_slot. Leaves the input unchanged on failure.
int vka_memu_fs_id(uint32_t *w, size_t nw, unsigned slot);

// SPDX-FileCopyrightText: Copyright 2026 Hokkaido contributors (the compute mesh emulation: pavelgajdo/Hokkaido #569, #642)
// SPDX-FileCopyrightText: Copyright 2026 Banana Native (this port)
// SPDX-License-Identifier: GPL-3.0-or-later
// NVN2 task and mesh draws through compute (vka_memu.c, the draws in vka_draw.c's memu batch, the look-ahead in vka_exec.c memu_scan). See vka_memu_abi.h for the licence.
#pragma once
#include <stdint.h>
#include <vulkan/vulkan_core.h>
#include "vka_memu_spv.h"
#include "gpu/dmsh_abi_vk.h"
struct vka_shader;
// A task or mesh shader's emulation: its layout and, made at first use, its compute forms (by GL depth) and the vertex shader of its output
typedef struct vka_memu_sh {
    int state;                       // 1 usable, -1 refused (logged once)
    vka_memu_layout L;
    uint32_t nsb;                    // its storage buffer descriptors (with the emulation's two: within maxPerStageDescriptorStorageBuffers)
    dmsh_vk_entry ve[4];             // vertex shader entries by vertex order, | VKA_MEMU_VS_IDS
    struct vka_shader *cs[2][2], *many[2], *vs[4];   // by GL depth, then vertex order (DM_VK_MESH_EMU_SOA: 1 component-major); the vertex shaders by vertex order, | VKA_MEMU_VS_IDS; many: the compute form for several draws in one dispatch, by GL depth
    uint8_t many_no;                 // it has none (under vka_memu.c's lock)
} vka_memu_sh;
#define VKA_MEMU_KEY_CS 0x4d454d555f43535full   // a compute form's key: the shader's key XOR this (XOR VKA_MEMU_KEY_GL for GL depth): no library key
#define VKA_MEMU_KEY_GL 0x00000000474c3130ull
#define VKA_MEMU_KEY_VS 0x4d454d555f56535full
#define VKA_MEMU_KEY_SOA 0x0000000000534f41ull   // XORed into a mesh shader's compute form and vertex shader made component-major (vka_memu_spv.h vka_memu_vword)
// The derived forms by key tag: the compute form (GL depth 0, 1) and the vertex shader, each vertex-major, then component-major (prewarm: vka_memu_by_key, vka_shader.c)
#define VKA_MEMU_KEY_IDS 0x0000000000494453ull   // XORed into the vertex shader that hands over the primitive's number, of a layout with idv (DM_VK_MEMU_SHARE)
#define VKA_MEMU_KEY_MANY 0x000000004d414e59ull   // XORed into the compute form that runs several draws in one dispatch (DM_VK_MEMU_MANY)
#define VKA_MEMU_NTAG 10
// (form i: i % 3 is 0 compute, 1 compute with GL depth, 2 vertex shader; i / 3 the vertex order; 6, 7 the vertex shader with VKA_MEMU_KEY_IDS in each order; 8, 9 the compute form, without and with GL depth, with VKA_MEMU_KEY_MANY)
static inline int vka_memu_tag_many(int i) { return i >= 8; }
static inline int vka_memu_tag_ids(int i) { return i == 6 || i == 7; }
static inline int vka_memu_tag_vs(int i) { return i < 6 ? i % 3 == 2 : i < 8; }
static inline int vka_memu_tag_gl(int i) { return i < 6 ? i % 3 == 1 : i == 9; }
static inline int vka_memu_tag_soa(int i) { return i < 6 ? i >= 3 : i == 7; }
static inline int vka_memu_tag_form(int i) { return vka_memu_tag_soa(i) | (vka_memu_tag_ids(i) ? VKA_MEMU_VS_IDS : 0); }   // a vertex shader's form (vka_memu_vs)
static inline uint64_t vka_memu_tag(int i) {
    return (vka_memu_tag_vs(i) ? VKA_MEMU_KEY_VS : VKA_MEMU_KEY_CS ^ (vka_memu_tag_gl(i) ? VKA_MEMU_KEY_GL : 0)) ^ (vka_memu_tag_soa(i) ? VKA_MEMU_KEY_SOA : 0) ^ (vka_memu_tag_ids(i) ? VKA_MEMU_KEY_IDS : 0) ^ (vka_memu_tag_many(i) ? VKA_MEMU_KEY_MANY : 0);
}
vka_memu_sh *vka_memu_of(struct vka_shader *s);                 // NULL: s cannot be drawn through compute (logged)
struct vka_shader *vka_memu_cs_of(struct vka_shader *s, int gl, int soa);   // its compute form (soa: component-major, a mesh shader's only), NULL = not made (logged)
int vka_memu_many_now(void);   // DM_VK_MEMU_MANY as it is set now (live)
struct vka_shader *vka_memu_many_of(struct vka_shader *s, int gl);   // its compute form for several draws in one dispatch (V.memu_many), NULL = none (quiet: its draws keep dispatches of their own)
struct vka_shader *vka_memu_form_of(struct vka_shader *s, int i);     // the form of key tag i
struct vka_lyh;
struct vka_shader *vka_memu_parent_open(uint64_t key, struct vka_lyh **held);
void vka_memu_parent_close(struct vka_shader *s, struct vka_lyh *held);
unsigned vka_memu_orders(struct vka_shader *s);   // the arena orders that can come up (bit 0 vertex-major, bit 1 component-major)
struct vka_shader *vka_memu_private_cs(struct vka_shader *s, int form);   // private to its caller (the preparation)
void vka_memu_free_cs(struct vka_shader *s);
struct vka_shader *vka_memu_vs_of(struct vka_shader *s, int form);        // its vertex shader (a mesh shader's; form: vka_memu_vs), NULL = not made
// The vertex shader a draw with pixel shader fs takes: vs, or, where vs shares its vertices (DM_VK_MEMU_SHARE) and fs reads the primitive's number, the form that hands it over. Any other vs as it is
struct vka_shader *vka_memu_vs_for(struct vka_shader *vs, struct vka_shader *fs);
struct vka_shader *vka_memu_by_key(uint64_t key);                // a compute form or vertex shader by its key (the prewarm list), NULL = none
// 0 when the generated vertex shader vs (vka_memu_vs_of) leaves an input of pixel shader fs unwritten, a pipeline Vulkan does not allow (VUID-RuntimeSpirv-OpEntryPoint-08743;
// Qualcomm's driver answers VK_ERROR_UNKNOWN): no mesh draw pairs them, so a prewarm record of the pair is stale (vka_pso.c). 1 otherwise, or when it cannot tell
int vka_memu_vs_feeds(struct vka_shader *vs, struct vka_shader *fs);
// A generated vertex shader with a PrimitiveId slot. Return its slot if read, 0 for an ordinary input set, -1 for an incompatible pair.
int vka_memu_fragment_slot(struct vka_shader *vs, struct vka_shader *fs);
// The arena of the submission being recorded (acquired at its first emulated draw: its control words cleared in cb), the records of a batch, the helper passes
// Plan while collecting the batch so the last fence's feedback still limits this batch. Take before its first arena binding.
typedef struct { int slot, k, predict; uint32_t want, maxw; uint64_t frame; } vka_memu_plan;
int vka_memu_arena(vka_memu_plan *plan);   // 0 = none, 2 = first batch, 1 = reuse
int vka_memu_take(const vka_memu_plan *plan, uint64_t need, VkCommandBuffer cb, VkBuffer *buf, VkBuffer *ctl, uint32_t *cap_words);   // 0 = none (logged), 2 = taken now (its control words cleared), 1 = the submission's
int vka_memu_batch_cap(void);                                    // the most mesh draws a batch takes now (vka_exec.c memu_walk; 128 unless a batch outgrew the arena's limit)
const volatile uint32_t *vka_memu_prof_word(VkDeviceSize *off);   // DM_VK_GPUPROF: a control buffer word for a record's count (vka_memu.c), NULL none
void vka_memu_retire(uint64_t fence);                            // the arena used since the last call belongs to the submission of fence
int vka_memu_helpers(VkPipeline *setup, VkPipeline *dist, VkPipelineLayout *layout);   // the setup and distribution pipelines, their layout (push descriptors: records, control, arena)
int vka_memu_occ_pipe(VkPipeline *pipe, VkPipelineLayout *layout);   // the occlusion test's depth pyramid pipeline and layout (push descriptors: depth image, levels), 0 = none (logged)
void vka_memu_stats(char *b, size_t n);                          // the replay's statistics line part
extern uint64_t vka_memu_n_batches, vka_memu_n_draws, vka_memu_n_splits, vka_memu_n_skip;
void vka_memu_bench(void);                                       // DM_VK_MEMU_BENCH: the compute benchmark (vka_memu.c), run once by vka_init

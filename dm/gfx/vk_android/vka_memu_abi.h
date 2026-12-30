// SPDX-FileCopyrightText: Copyright 2026 Hokkaido contributors (the compute mesh emulation: pavelgajdo/Hokkaido #569, #642)
// SPDX-FileCopyrightText: Copyright 2026 Banana Native (this port)
// SPDX-License-Identifier: GPL-3.0-or-later
//
// NVN2 task and mesh draws through compute on a device without VK_EXT_mesh_shader (vka_memu_spv.c, vka_memu.c; docs/reference/rendering.md "Mesh draws through
// compute"): what the converted task / mesh modules, the generated vertex shaders, the helper passes (memu/memu_setup.comp, memu/memu_dist.comp) and the replay
// agree on. Only #define lines with integers: the GLSL helpers include this file too (glslangValidator, GL_GOOGLE_include_directive).
//
// Each emulated draw of a batch has a record of VKA_MEMU_REC_WORDS words in the batch's records buffer (host-visible scratch). The replay fills the "in" words
// (and copies an indirect draw's {count, first} into COUNT / FIRST on the GPU), the setup pass and the distribution pass fill the "out" words; the record's
// dispatch and draw words are the arguments of the draw's vkCmdDispatchIndirect and vkCmdDraw[Indexed]Indirect.
// The arena (one device-local buffer per submission, vka_memu.c) holds every draw's task payloads, task mesh-workgroup counts (then their offsets), vertices and
// primitives; its words are handed out by the counter in the arena's control buffer (word 0; word 1 the most ever asked, for the host to grow the arena).
//
// This program is free software: you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software
// Foundation, either version 3 of the License, or (at your option) any later version. This program is distributed in the hope that it will be useful, but
// WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the GNU General Public License for more
// details. You should have received a copy of the GNU General Public License along with this program. If not, see <https://www.gnu.org/licenses/>.
#ifndef VKA_MEMU_ABI_H
#define VKA_MEMU_ABI_H

#define VKA_MEMU_REC_WORDS 32
#define VKA_MEMU_R_TASK_X 0       // out: the task dispatch {x, y, z} (words 0-2)
#define VKA_MEMU_R_MESH_X 3       // out: the mesh dispatch {x, y, z} (words 3-5)
#define VKA_MEMU_R_DRAW 6         // out: the draw, indexed {indexCount, instanceCount, firstIndex, vertexOffset, firstInstance}, else {vertexCount, instanceCount, firstVertex, firstInstance}
#define VKA_MEMU_R_COUNT 11       // in: task workgroups, or mesh workgroups without a task (the direct count, or word 0 of the indirect record)
#define VKA_MEMU_R_FIRST 12       // in: the first workgroup (the direct draw's, or word 1 of the indirect record)
#define VKA_MEMU_R_FLAGS 13       // in: VKA_MEMU_F_*
#define VKA_MEMU_R_WT 14          // in: task payload words per task workgroup (0 without a task)
#define VKA_MEMU_R_VSTRIDE 15     // in: vertex region words per mesh workgroup
#define VKA_MEMU_R_PSTRIDE 16     // in: primitive region words per mesh workgroup
#define VKA_MEMU_R_VW 17          // in: words per vertex
#define VKA_MEMU_R_MAXV 18        // in: the mesh program's most vertices
#define VKA_MEMU_R_DRAWV 19       // in: vertices drawn (indices of an indexed draw) per mesh workgroup
#define VKA_MEMU_R_MAXG 20        // in: the most workgroups in one dispatch dimension (the device's maxComputeWorkGroupCount[0], at most 65535)
#define VKA_MEMU_R_NTASK 21       // out: task workgroups dispatched. In, for the setup pass: a multi-draw's record number + 1, else 0
#define VKA_MEMU_R_PAYLOAD 22     // out: arena word of the task payloads (WT words each)
#define VKA_MEMU_R_COUNTS 23      // out: arena word of the tasks' mesh workgroup counts, which the distribution pass turns into exclusive offsets
#define VKA_MEMU_R_TOTAL 24       // out: mesh workgroups dispatched. In: the draw count of the multi-draw, copied on the GPU
#define VKA_MEMU_R_VBASE 25       // out: arena word of the vertex region (a multiple of VW; of VSTRIDE for an interleaved draw)
#define VKA_MEMU_R_PBASE 26       // out: arena word of the primitive region (an indexed draw's index buffer: firstIndex)
#define VKA_MEMU_R_WANT 27        // out: mesh workgroups asked for, before the arena's room cut them
#define VKA_MEMU_R_MESH_XA 28     // out: the mesh dispatch {x, y, z} again (words 28-30), at a 16-byte boundary of the record: an indirect dispatch whose arguments are not at one costs Turnip two waits for an idle GPU each (DM_VK_MEMU_ARG_ALIGN)
#define VKA_MEMU_R_LUT 31         // out: arena word of the O(1) mesh-workgroup-to-task lookup table (packed (rel << 16) | task_id), valid when VKA_MEMU_F_LUT is set

#define VKA_MEMU_F_TASK 1         // a task program runs first (its mesh workgroups found by the distribution pass)
#define VKA_MEMU_F_INDEXED 2      // indexed triangles: the vertex and index regions apart, the indices the arena's vertex numbers (VBASE / VW + workgroup x MAXV + v)
#define VKA_MEMU_F_INTERLEAVED 4  // one slot of VSTRIDE words per mesh workgroup (vertices, then primitives), its base a multiple of the slot: the vertex shader finds it from VertexIndex
#define VKA_MEMU_F_SEARCH_FULL 8  // a mesh workgroup finds its task in all 17 steps of the search (DM_VK_MESH_EMU_SEARCH=0), not the O(1) LUT or ceil(log2(tasks)) loop
#define VKA_MEMU_F_PAIR_MESH 16   // the mesh program's compute form runs two of the draw's workgroups in one (DM_VK_MEMU_PAIR): half as many are dispatched, rounded up
#define VKA_MEMU_F_PAIR_TASK 32   // the task program's does
#define VKA_MEMU_F_IDS 64         // indexed, with the primitives' numbers behind each workgroup's vertices (DM_VK_MEMU_SHARE): VBASE a multiple of VSTRIDE and PBASE of DRAWV, by which a draw that reads the numbers finds them
#define VKA_MEMU_F_XYZ 128       // an indirect draw in three dimensions: {x, y, z} in words 0-2 before the setup pass, which makes COUNT their product
#define VKA_MEMU_F_LUT 256        // memu_dist built the O(1) task lookup table at VKA_MEMU_R_LUT (total mesh workgroups <= VKA_MEMU_LUT_MAX, nt > 1, DM_VK_MESH_EMU_SEARCH=1)
#define VKA_MEMU_LUT_MAX 16384    // max mesh workgroups for the O(1) direct task LUT (at most 64 KiB in the arena; fits rel in 16 bits alongside 16-bit task_id)
// Bits 16-23 and 24-31: the mesh and the task dispatch this draw shares with other draws of its shader + 1 (DM_VK_MEMU_MANY; 0 its own alone)
#define VKA_MEMU_MESH_GROUP_AT 16
#define VKA_MEMU_TASK_GROUP_AT 24
#define VKA_MEMU_MANY_MAX 32      // the most draws in one dispatch: the length of the buffer arrays (vka_memu_many.inc)
#define VKA_MEMU_MANY_BINDS 15    // the most buffers of a shader that may (15 x 32 and the emulation's own stay under the 512 descriptors of a draw, vka_draw.c g_w)
// Behind the records: the shared dispatches' arguments {x, y, z, unused} (x, y the draws' largest, found on the GPU; z the draws), then the record index of each member
#define VKA_MEMU_RECS 128         // the records of a batch (VKA_MEMU_ORDER_MAX)
#define VKA_MEMU_GROUPS_MAX 128   // each has two draws or more, of the mesh or the task stage
#define VKA_MEMU_GROUPS 4096      // word: VKA_MEMU_RECS x VKA_MEMU_REC_WORDS
#define VKA_MEMU_MEMBERS 4608     // word: VKA_MEMU_GROUPS + 4 x VKA_MEMU_GROUPS_MAX
#define VKA_MEMU_REC_BUF_WORDS 4864   // the members: two a record
// The vertex region's order is the module's, not a record word: a compute form and vertex shader made SoA (DM_VK_MESH_EMU_SOA; vka_memu_spv.h
// vka_memu_vword) pack vec4 attributes contiguously per workgroup (slot + (w & ~3) x MAXV + 4 x v + (w & 3)) for coalesced 128-bit uvec4 loads/stores when 16-byte aligned
// (scalar component-major slot + w x MAXV + v otherwise), and an indexed draw's indices are (VBASE / VW << vka_memu_vbits) + v

#define VKA_MEMU_CTL_COUNTER 0    // control buffer words: the arena words handed out in this batch (cleared before each batch; DM_VK_MESH_EMU_RESET=0: in this submission)
#define VKA_MEMU_CTL_ASKED 1      // the most the counter would have reached in this submission (the room asked for: its largest batch's)
#define VKA_MEMU_CTL_MESH_WG 2    // mesh workgroups that ran in this submission (each draw's first workgroup adds the draw's; the statistics)
#define VKA_MEMU_CTL_TASK_WG 3    // task workgroups that ran
#define VKA_MEMU_CTL_SINGLE 4     // largest single draw cut to the arena size, in words before the cut (saturating)

// Set 0 bindings of the converted modules and of the generated vertex shaders: past every stage range the library uses (compute takes range 0, task 1, mesh 0)
#define VKA_MEMU_CTL_BINDING 381  // the converted modules only: the arena's control words (the workgroup counts)
#define VKA_MEMU_ARENA_BINDING 382
#define VKA_MEMU_REC_BINDING 383
#define VKA_MEMU_OCC_BINDING 384  // the converted task modules only: the occlusion test's depth pyramid (vka_memu_occ.h; DM_VK_MESH_OCCLUSION), word 0 = 0 when there is none
                                  // (vka_tf.h's TF_JOB_BINDING 384-388 are vertex stages of graphics pipelines: never in one pipeline with a task compute form)
// The converted modules' push constant: the draw's record index in the records buffer (bytes 0-3)
#define VKA_MEMU_PUSH_BYTES 16

// The words of the buffer at VKA_MEMU_OCC_BINDING (32-bit, std430): a header, then the pyramid's levels as floats (vka_memu_occ.h)
#define VKA_MEMU_OCC_VALID 0         // 1 = a pyramid, 0 = none (every cell kept)
#define VKA_MEMU_OCC_FLAGS 1         // bit 0: the mesh stage turns z into (z + w) / 2 (its dm_gl_depth)
#define VKA_MEMU_OCC_LEVELS 2        // the levels (at most VKA_MEMU_OCC_MAX_LEVELS); word 3 is 0
#define VKA_MEMU_OCC_VIEWPORT 4      // the draw's viewport as drawn: x, y, width, height (floats; the height may be negative)
#define VKA_MEMU_OCC_DEPTH_RANGE 8   // its minDepth, maxDepth (floats)
#define VKA_MEMU_OCC_SIZE 10         // the depth image's width and height
#define VKA_MEMU_OCC_ROWS 12         // rows 3, 4, 5, 6 and 771 of the mesh stage's guest bank c3, a vec4 each (words 12-31)
#define VKA_MEMU_OCC_TABLE 32        // per level: width, height, word offset (from word 0), 0
#define VKA_MEMU_OCC_MAX_LEVELS 12
#define VKA_MEMU_OCC_DATA 80         // the header's size in words: the levels come after it

#endif

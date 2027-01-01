// The textures a stage of the last draws was bound with, kept while they stay the same (vka_texkeep.c)
#pragma once
#include "vka.h"
enum { TEXKEEP_MAX = 64 };
typedef struct { int32_t tid, sid; uint32_t ver, sver, epoch; uint16_t bucket; uint8_t at, dim; VkDescriptorImageInfo ii; } texkeep_one;   // at: its place in the walk
typedef struct { const vka_shader *sh; int n, pool, nt, same; uint32_t gen; uint64_t frame, fence, images, tex_u, tex_s; texkeep_one t[TEXKEEP_MAX]; } texkeep;   // images: fb_bit of each; tex_u, tex_s: its integer textures (tex_masks)
extern texkeep g_texkeep[VKA_NSTAGE];
extern int vka_texkeep_on;
int vka_texkeep_check(int st, const vka_shader *sh, const vka_res *r, int n, int pool);   // the stage's textures are the kept ones and nothing about them changed
void vka_texkeep_fill(int st, const vka_shader *sh, const vka_res *r, int n, int pool, const VkDescriptorImageInfo *ii);   // ii: what the walk's n bindings were written with
const texkeep *vka_texkeep(int st);   // what this draw's check found: NULL when they are to be looked up, also once one is an attachment of the open pass
extern uint64_t g_texkeep_kept, g_texkeep_asked;   // stages with textures written from the kept ones, and looked up

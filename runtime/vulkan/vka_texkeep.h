// The textures a shader stage was bound with, kept while nothing about them changes (vka_texkeep.c)
#pragma once
#include "vka.h"
enum { TEXKEEP_MAX = 32 };
typedef struct { int32_t tid, sid; uint32_t ver, sver, epoch; uint16_t bucket; uint8_t at, dim; vka_img *im; VkDescriptorImageInfo ii; } texkeep_one;   // at: its place in the walk
typedef struct { const vka_shader *sh; int n, pool, nt; uint32_t gen; uint64_t frame, fence, images, tex_u, tex_s; texkeep_one t[TEXKEEP_MAX]; } texkeep;   // images: fb_bit of each; tex_u, tex_s: its integer textures (tex_masks)
typedef struct { texkeep *k; int same, in_pass; } texkeep_now;   // same: this draw's stage has the textures of k, and what was found out about them stands; in_pass: the open pass draws into one
extern texkeep_now g_texkeep[VKA_NSTAGE];
extern int vka_texkeep_on;
extern uint64_t g_texkeep_kept, g_texkeep_asked;   // stages with textures written from the kept ones, and looked up
void vka_texkeep_check(int st, const vka_shader *sh, const vka_res *r, int n, int pool);   // sets g_texkeep[st]
void vka_texkeep_fill(int st, const vka_shader *sh, const vka_res *r, int n, int pool, const VkDescriptorImageInfo *ii);   // ii: what the walk's n bindings were written with
static inline const texkeep *vka_texkeep(int st) { return g_texkeep[st].same && !g_texkeep[st].in_pass ? g_texkeep[st].k : NULL; }   // NULL: looked up as always

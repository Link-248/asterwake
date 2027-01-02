// What vka_tbuf.c (buffer textures: texel buffers, image copies) and vka_tbuf_direct.c (images over the guest memory itself) share. vka_tex_parts.h includes it for vka_tbuf_words
#pragma once
#include "vka.h"
enum { TBUF_ROW = 16384 };   // texels in a row of a buffer texture read as a 2D image
int vka_tex_id_components(int id, VkFormat vk, VkComponentMapping *m);   // vka_texdraw.c: of a buffer texture's ID; 0 = none
static inline int vka_tbuf_order_same(const VkComponentMapping *a, const VkComponentMapping *b) { return a->r == b->r && a->g == b->g && a->b == b->b && a->a == b->a; }
typedef struct { int id, format; uint64_t addr, bytes; uint32_t elems; vka_fmt f; VkComponentMapping order; } tb_t;
// The 2D view of t straight over its guest memory, VK_NULL_HANDLE: none, t is copied. cb: for its slot of the texture pool, made when needed, outside a render pass; its readers
// take the list's start in the image and its length from the table (vka_tbuf_list_word). cb NULL: for a binding of its own, one that is ready and is the list and no more
VkImageView vka_tbuf_direct(const tb_t *t, VkCommandBuffer cb);
// A buffer texture of signed 32-bit words is read as unsigned ones unless the shader itself declares it signed (keep): the same words, and the preparation cannot tell from a shader which
// of the two the game will bind, so its retyped parts (vka_shader_int_uses) fit both. NVN numbers each signed format one above its unsigned twin
static inline int vka_tbuf_words(int format, int keep) {
    int sint = format == NVN_FORMAT_R32I || format == NVN_FORMAT_RG32I || format == NVN_FORMAT_RGB32I || format == NVN_FORMAT_RGBA32I || format == NVN_FORMAT_RGBX32I;
    return sint && !keep ? format - 1 : format;
}

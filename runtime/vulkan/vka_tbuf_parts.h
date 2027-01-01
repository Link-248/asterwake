// What vka_tbuf.c (buffer textures: texel buffers, image copies) and vka_tbuf_direct.c (images over the guest memory itself) share. Only these include it
#pragma once
#include "vka.h"
enum { TBUF_ROW = 16384 };   // texels in a row of a buffer texture read as a 2D image
typedef struct { int id, format; uint64_t addr, bytes; uint32_t elems; vka_fmt f; } tb_t;
// The 2D view of t straight over its guest memory, VK_NULL_HANDLE: none, t is copied. cb: for its slot of the texture pool, made when needed, outside a render pass; its readers
// take the list's start in the image and its length from the table (vka_tbuf_list_word). cb NULL: for a binding of its own, one that is ready and is the list and no more
VkImageView vka_tbuf_direct(const tb_t *t, VkCommandBuffer cb);

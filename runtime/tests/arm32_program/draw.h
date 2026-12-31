// The memory draw.c works in: the same layout in 32-bit code and in the host's
#pragma once
#include "gpu/nvn.h"
#define OBJECT _Alignas(16)
typedef struct {
    OBJECT NVNdevice device; OBJECT NVNmemoryPool pool; OBJECT NVNbuffer buffer; OBJECT NVNtexture color; OBJECT NVNtexture depth; OBJECT NVNtexturePool textures; OBJECT NVNsamplerPool samplers;
    OBJECT NVNsampler sampler; OBJECT NVNcommandBuffer commands; OBJECT NVNprogram program; OBJECT NVNqueue queue; OBJECT NVNsync sync; OBJECT NVNwindow window; OBJECT NVNtexture back[2];
    OBJECT uint32_t used; uint32_t controls, count, pad;
    uint64_t answers[256];
    _Alignas(256) uint8_t shader_control[2][0x800];
    _Alignas(4096) uint8_t queue_memory[0x10000];
    _Alignas(4096) uint8_t control[4][0x800];
    _Alignas(4096) uint8_t memory[0x60000];   // the pool: commands from 0, buffers from 0x20000, textures from 0x30000, descriptors from 0x50000
} scene;
int draw(scene *s, PFNNVNBOOTSTRAPLOADERPROC boot);

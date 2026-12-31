// A frame's worth of NVN calls as a game makes them. Built twice: as 32-bit code of the test program, and for the host; t_arm32_draw.c runs both on the same memory and compares what the
// graphics layer recorded. So every argument has to arrive the same from both: registers, floats, 64-bit addresses and handles, arrays, strings, structs, callbacks
#include "draw.h"
#include "gpu/nvn_protos.h"

static PFNNVNDEVICEGETPROCADDRESSPROC g_proc;
static scene *g_scene;
#define P(name) ((NVNT_##name)g_proc(&g_scene->device, #name))
#define SAY(v) (s->answers[s->count++] = (uint64_t)(v))
static uint32_t bits(float f) { union { float f; uint32_t u; } v = {f}; return v.u; }

static void more_memory(NVNcommandBuffer *c, NVNcommandBufferMemoryEvent event, size_t least, void *data) {
    scene *s = data; SAY(event); SAY(least); SAY(c == &s->commands);
    if (event == NVN_COMMAND_BUFFER_MEMORY_EVENT_OUT_OF_COMMAND_MEMORY) { P(nvnCommandBufferAddCommandMemory)(c, &s->pool, (ptrdiff_t)s->used, 0x400); s->used += 0x400; }
    else P(nvnCommandBufferAddControlMemory)(c, s->control[s->controls++ % 4], sizeof s->control[0]);
}
static void range(NVNbufferRange *r, NVNbufferAddress at, size_t size) {
    r->address = at; r->size = 0xEEEEEEEE00000000ull;   // a 32-bit SDK may have a size_t here, with anything behind it (nvn.h comes from a 64-bit game)
    __builtin_memcpy(&r->size, &size, sizeof size);
}
static void texture(scene *s, NVNtexture *t, NVNformat format, int flags, ptrdiff_t at) {
    NVNtextureBuilder b; NVNmemoryPool *pool = &s->pool;
    P(nvnTextureBuilderSetDevice)(&b, &s->device); P(nvnTextureBuilderSetDefaults)(&b); P(nvnTextureBuilderSetTarget)(&b, NVN_TEXTURE_TARGET_2D);
    P(nvnTextureBuilderSetFlags)(&b, flags); P(nvnTextureBuilderSetSize2D)(&b, 64, 32); P(nvnTextureBuilderSetFormat)(&b, format); P(nvnTextureBuilderSetLevels)(&b, 1);
    SAY(P(nvnTextureBuilderGetStorageSize)(&b)); SAY(P(nvnTextureBuilderGetStorageAlignment)(&b));
    P(nvnTextureBuilderSetStorage)(&b, pool, at);
    SAY(P(nvnTextureBuilderGetMemoryPool)(&b) == pool); SAY(P(nvnTextureBuilderGetMemoryOffset)(&b));
    SAY(P(nvnTextureInitialize)(t, &b)); SAY(P(nvnTextureGetWidth)(t)); SAY(P(nvnTextureGetTextureAddress)(t));
}

int draw(scene *s, PFNNVNBOOTSTRAPLOADERPROC boot) {
    g_scene = s; g_proc = (PFNNVNDEVICEGETPROCADDRESSPROC)boot("nvnDeviceGetProcAddress"); if (!g_proc) return 1;
    NVNdeviceBuilder db; P(nvnDeviceBuilderSetDefaults)(&db); P(nvnDeviceBuilderSetFlags)(&db, 0); SAY(P(nvnDeviceInitialize)(&s->device, &db));
    int n = 0; P(nvnDeviceGetInteger)(&s->device, NVN_DEVICE_INFO_UNIFORM_BUFFER_ALIGNMENT, &n); SAY(n);
    P(nvnDeviceSetDebugLabel)(&s->device, "device");

    NVNmemoryPoolBuilder pb; P(nvnMemoryPoolBuilderSetDevice)(&pb, &s->device); P(nvnMemoryPoolBuilderSetDefaults)(&pb);
    P(nvnMemoryPoolBuilderSetFlags)(&pb, NVN_MEMORY_POOL_FLAGS_CPU_UNCACHED | NVN_MEMORY_POOL_FLAGS_GPU_CACHED); P(nvnMemoryPoolBuilderSetStorage)(&pb, s->memory, sizeof s->memory);
    SAY(P(nvnMemoryPoolInitialize)(&s->pool, &pb)); SAY(P(nvnMemoryPoolGetSize)(&s->pool)); SAY(P(nvnMemoryPoolMap)(&s->pool) == s->memory);
    NVNbufferAddress at = P(nvnMemoryPoolGetBufferAddress)(&s->pool); SAY(at);

    NVNbufferBuilder bb; P(nvnBufferBuilderSetDevice)(&bb, &s->device); P(nvnBufferBuilderSetDefaults)(&bb); P(nvnBufferBuilderSetStorage)(&bb, &s->pool, 0x20000, 0x1000);
    SAY(P(nvnBufferInitialize)(&s->buffer, &bb)); SAY(P(nvnBufferGetAddress)(&s->buffer) - at); SAY(P(nvnBufferGetSize)(&s->buffer));
    SAY((uint8_t *)P(nvnBufferMap)(&s->buffer) - s->memory);
    P(nvnBufferFlushMappedRange)(&s->buffer, 0x100, 0x200);

    texture(s, &s->color, NVN_FORMAT_RGBA8, NVN_TEXTURE_FLAGS_COMPRESSIBLE, 0x30000); texture(s, &s->depth, NVN_FORMAT_DEPTH24_STENCIL8, NVN_TEXTURE_FLAGS_COMPRESSIBLE, 0x40000);
    SAY(P(nvnTexturePoolInitialize)(&s->textures, &s->pool, 0x50000, 512)); SAY(P(nvnSamplerPoolInitialize)(&s->samplers, &s->pool, 0x58000, 512));
    NVNtextureView view; P(nvnTextureViewSetDefaults)(&view); P(nvnTextureViewSetLevels)(&view, 0, 1); int first = 5, levels = 5; SAY(P(nvnTextureViewGetLevels)(&view, &first, &levels)); SAY(first); SAY(levels);
    P(nvnTexturePoolRegisterTexture)(&s->textures, 300, &s->color, &view);
    NVNsamplerBuilder sb; P(nvnSamplerBuilderSetDevice)(&sb, &s->device); P(nvnSamplerBuilderSetDefaults)(&sb); P(nvnSamplerBuilderSetLodClamp)(&sb, -1.5f, 7.25f); P(nvnSamplerBuilderSetLodBias)(&sb, 0.75f);
    const float border[4] = {0.25f, 0.5f, 0.75f, 1}; P(nvnSamplerBuilderSetBorderColor)(&sb, border); SAY(bits(P(nvnSamplerBuilderGetLodBias)(&sb)));
    float low = 0, high = 0; P(nvnSamplerBuilderGetLodClamp)(&sb, &low, &high); SAY(bits(low)); SAY(bits(high));
    SAY(P(nvnSamplerInitialize)(&s->sampler, &sb)); P(nvnSamplerPoolRegisterSampler)(&s->samplers, 301, &s->sampler);
    NVNtextureHandle handle = P(nvnDeviceGetTextureHandle)(&s->device, 300, 301); SAY(handle);

    NVNcommandBuffer *c = &s->commands; SAY(P(nvnCommandBufferInitialize)(c, &s->device));
    P(nvnCommandBufferSetMemoryCallback)(c, more_memory); P(nvnCommandBufferSetMemoryCallbackData)(c, s);
    P(nvnCommandBufferAddCommandMemory)(c, &s->pool, 0, 0x400); s->used = 0x400; P(nvnCommandBufferAddControlMemory)(c, s->control[3], sizeof s->control[3]);
    P(nvnCommandBufferBeginRecording)(c);
    P(nvnCommandBufferSetTexturePool)(c, &s->textures); P(nvnCommandBufferSetSamplerPool)(c, &s->samplers);
    const NVNtexture *colors[1] = {&s->color}; const NVNtextureView *views[1] = {&view};
    P(nvnCommandBufferSetRenderTargets)(c, 1, colors, 0, &s->depth, 0); P(nvnCommandBufferSetRenderTargets)(c, 1, colors, views, 0, 0); P(nvnCommandBufferSetRenderTargets)(c, 1, colors, 0, &s->depth, 0);
    P(nvnCommandBufferSetViewport)(c, 1, 2, 63, 30); P(nvnCommandBufferSetScissor)(c, 0, 0, 64, 32); P(nvnCommandBufferSetDepthRange)(c, 0.125f, 0.875f);
    const float clear[4] = {0.1f, 0.2f, 0.3f, 0.4f}; P(nvnCommandBufferClearColor)(c, 0, clear, NVN_CLEAR_COLOR_MASK_RGBA); P(nvnCommandBufferClearDepthStencil)(c, 0.625f, 1, 7, 0xff);

    NVNblendState blend; P(nvnBlendStateSetDefaults)(&blend); P(nvnBlendStateSetBlendTarget)(&blend, 1);
    P(nvnBlendStateSetBlendFunc)(&blend, NVN_BLEND_FUNC_SRC_ALPHA, NVN_BLEND_FUNC_ONE_MINUS_SRC_ALPHA, NVN_BLEND_FUNC_ONE, NVN_BLEND_FUNC_ZERO); P(nvnCommandBufferBindBlendState)(c, &blend);
    NVNcolorState color; P(nvnColorStateSetDefaults)(&color); P(nvnColorStateSetBlendEnable)(&color, 0, 1); P(nvnCommandBufferBindColorState)(c, &color); SAY(P(nvnColorStateGetBlendEnable)(&color, 0));
    NVNchannelMaskState mask; P(nvnChannelMaskStateSetDefaults)(&mask); P(nvnChannelMaskStateSetChannelMask)(&mask, 0, 1, 0, 1, 1); P(nvnCommandBufferBindChannelMaskState)(c, &mask);
    NVNdepthStencilState ds; P(nvnDepthStencilStateSetDefaults)(&ds); P(nvnDepthStencilStateSetDepthTestEnable)(&ds, 1); P(nvnDepthStencilStateSetDepthFunc)(&ds, NVN_DEPTH_FUNC_GEQUAL); P(nvnCommandBufferBindDepthStencilState)(c, &ds);
    NVNpolygonState poly; P(nvnPolygonStateSetDefaults)(&poly); P(nvnPolygonStateSetCullFace)(&poly, NVN_FACE_FRONT); P(nvnCommandBufferBindPolygonState)(c, &poly); P(nvnCommandBufferSetPolygonOffsetClamp)(c, 1.5f, -2.5f, 3.5f);

    NVNvertexAttribState attribs[2]; NVNvertexStreamState streams[2];
    for (int i = 0; i < 2; i++) {
        P(nvnVertexAttribStateSetDefaults)(&attribs[i]); P(nvnVertexAttribStateSetFormat)(&attribs[i], NVN_FORMAT_RGB32F, 12 * i); P(nvnVertexAttribStateSetStreamIndex)(&attribs[i], i);
        P(nvnVertexStreamStateSetDefaults)(&streams[i]); P(nvnVertexStreamStateSetStride)(&streams[i], 24 + i); P(nvnVertexStreamStateSetDivisor)(&streams[i], i);
    }
    NVNformat format = 0; ptrdiff_t offset[2] = {0, 0x5a}; P(nvnVertexAttribStateGetFormat)(&attribs[1], &format, offset); SAY(format); SAY(offset[0]); SAY(offset[1]); SAY(P(nvnVertexStreamStateGetStride)(&streams[1]));
    P(nvnCommandBufferBindVertexAttribState)(c, 2, attribs); P(nvnCommandBufferBindVertexStreamState)(c, 2, streams);
    NVNbufferRange r[3]; for (int i = 0; i < 3; i++) range(&r[i], at + 0x20000 + 0x100 * i, 0x80 + 16 * i);
    P(nvnCommandBufferBindVertexBuffers)(c, 0, 3, r); P(nvnCommandBufferBindVertexBuffer)(c, 5, at + 0x20800, 0x44);
    P(nvnCommandBufferBindUniformBuffers)(c, NVN_SHADER_STAGE_VERTEX, 1, 3, r); P(nvnCommandBufferBindUniformBuffer)(c, NVN_SHADER_STAGE_FRAGMENT, 2, at + 0x20900, 0x100);
    P(nvnCommandBufferBindStorageBuffers)(c, NVN_SHADER_STAGE_FRAGMENT, 0, 2, r); P(nvnCommandBufferBindStorageBuffer)(c, NVN_SHADER_STAGE_COMPUTE, 3, at + 0x20a00, 0x40);
    P(nvnCommandBufferBindTexture)(c, NVN_SHADER_STAGE_FRAGMENT, 4, handle); const NVNtextureHandle handles[2] = {handle, handle}; P(nvnCommandBufferBindTextures)(c, NVN_SHADER_STAGE_VERTEX, 1, 2, handles);
    const float constants[8] = {1, 2, 3, 4, 5, 6, 7, 8}; P(nvnCommandBufferUpdateUniformBuffer)(c, at + 0x20900, 0x100, 0x20, sizeof constants, constants);
    NVNcopyRegion region = {1, 2, 0, 16, 8, 1}; P(nvnCommandBufferSetCopyRowStride)(c, 256); P(nvnCommandBufferCopyBufferToTexture)(c, at + 0x28000, &s->color, 0, &region, 0); P(nvnCommandBufferCopyBufferToBuffer)(c, at + 0x28000, at + 0x29000, 0x180, 0);
    NVNshaderData shaders[2]; for (int i = 0; i < 2; i++) { shaders[i].data = at + 0x2c000 + 0x100 * i; shaders[i].control = s->shader_control[i]; }
    SAY(P(nvnProgramInitialize)(&s->program, &s->device)); SAY(P(nvnProgramSetShaders)(&s->program, 2, shaders));
    P(nvnCommandBufferBindProgram)(c, &s->program, NVN_SHADER_STAGE_ALL_GRAPHICS_BITS);
    P(nvnCommandBufferSetPrimitiveRestart)(c, 1, 0xffff); P(nvnCommandBufferSetStencilRef)(c, NVN_FACE_FRONT_AND_BACK, 9);
    P(nvnCommandBufferDrawArrays)(c, NVN_DRAW_PRIMITIVE_TRIANGLES, 3, 6); P(nvnCommandBufferDrawArraysInstanced)(c, NVN_DRAW_PRIMITIVE_TRIANGLE_STRIP, 1, 4, 5, 2);
    P(nvnCommandBufferDrawElements)(c, NVN_DRAW_PRIMITIVE_TRIANGLES, NVN_INDEX_TYPE_UNSIGNED_SHORT, 36, at + 0x2a000);
    P(nvnCommandBufferDrawElementsBaseVertex)(c, NVN_DRAW_PRIMITIVE_TRIANGLES, NVN_INDEX_TYPE_UNSIGNED_INT, 12, at + 0x2a100, -4);
    P(nvnCommandBufferDrawElementsInstanced)(c, NVN_DRAW_PRIMITIVE_LINES, NVN_INDEX_TYPE_UNSIGNED_SHORT, 18, at + 0x2a200, -7, 3, 1);
    P(nvnCommandBufferDispatchCompute)(c, 4, 5, 6); P(nvnCommandBufferBarrier)(c, NVN_BARRIER_ORDER_PRIMITIVES_BIT);
    for (int i = 0; i < 40; i++) P(nvnCommandBufferDrawArrays)(c, NVN_DRAW_PRIMITIVE_TRIANGLES, i, 3 * i);   // past the memory given so far: the callback's
    SAY(P(nvnCommandBufferGetCommandMemoryUsed)(c)); SAY(P(nvnCommandBufferGetCommandMemoryFree)(c));
    NVNcommandHandle list = P(nvnCommandBufferEndRecording)(c); SAY(list - at);

    NVNqueueBuilder qb; P(nvnQueueBuilderSetDevice)(&qb, &s->device); P(nvnQueueBuilderSetDefaults)(&qb); P(nvnQueueBuilderSetQueueMemory)(&qb, s->queue_memory, sizeof s->queue_memory);
    SAY(P(nvnQueueBuilderGetQueueMemorySize)(&qb)); SAY(P(nvnQueueInitialize)(&s->queue, &qb)); SAY(P(nvnSyncInitialize)(&s->sync, &s->device));
    const NVNcommandHandle lists[1] = {list}; P(nvnQueueSubmitCommands)(&s->queue, 1, lists); P(nvnQueueFenceSync)(&s->queue, &s->sync, NVN_SYNC_CONDITION_ALL_GPU_COMMANDS_COMPLETE, 0); P(nvnQueueFlush)(&s->queue);
    SAY(P(nvnSyncWait)(&s->sync, 0));

    for (int i = 0; i < 2; i++) texture(s, &s->back[i], NVN_FORMAT_RGBA8, NVN_TEXTURE_FLAGS_DISPLAY | NVN_TEXTURE_FLAGS_COMPRESSIBLE, 0x30000 + 0x10000 * i);
    NVNwindowBuilder wb; P(nvnWindowBuilderSetDevice)(&wb, &s->device); P(nvnWindowBuilderSetDefaults)(&wb); P(nvnWindowBuilderSetNativeWindow)(&wb, (NVNnativeWindow)s->queue_memory);
    NVNtexture *const back[2] = {&s->back[0], &s->back[1]}; P(nvnWindowBuilderSetTextures)(&wb, 2, back); P(nvnWindowBuilderSetPresentInterval)(&wb, 2);
    SAY(P(nvnWindowInitialize)(&s->window, &wb)); SAY(P(nvnWindowGetPresentInterval)(&s->window)); P(nvnWindowSetCrop)(&s->window, 1, 2, 60, 28);
    NVNrectangle crop = {0}; P(nvnWindowGetCrop)(&s->window, &crop); SAY(crop.x); SAY(crop.y); SAY(crop.width); SAY(crop.height);
    int image = -1; SAY(P(nvnWindowAcquireTexture)(&s->window, &s->sync, &image)); SAY(image);
    P(nvnCommandBufferFinalize)(c);
    return 0;
}

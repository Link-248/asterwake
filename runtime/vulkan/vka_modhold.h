// A shader's modules live only while a pipeline is built from them (vka_shader.c vka_shader_pin / vka_shader_unpin, DM_VK_MOD_RELEASE), free of Vulkan so the Mac's unit
// test (runtime/tests/t_android_modhold.c) checks it. A VkShaderModule is the driver's own copy of the stage's SPIR-V (Mesa: one heap block of the code's size, over
// 64 KiB a memory map of its own), and a pipeline needs it only while vkCreate*Pipelines runs. Kept for the shader's life, as they were until 2026-11-21, they grew with
// every pipeline a game had ever drawn: Kirby Air Riders' prewarm of 7,120 recorded pipelines left 10,819 such blocks, 3,283 MiB, and the start ran the phone out of
// memory (docs/reference/memory.md "Shader modules kept after their pipelines").
// A build pins its shaders before it fetches a module and unpins them when the driver has returned; the last unpin gives the slotted modules back. GPL parts key on
// the module's content (vka_modmap.h), so the same part can be used after the module is given back. A module
// that a rewrite made (retyped inputs, outputs, textures, a geometry link) has a slot that remembers it was made, so a question that needs no module (is this output
// retyped? can these textures be retyped?) is answered without making it again, and the next build makes it again from the library's words.
#ifndef VKA_MODHOLD_H
#define VKA_MODHOLD_H
#include <stdint.h>
#ifndef VKA_MH_T
#define VKA_MH_T uint64_t   // the module handle (vka.h: VkShaderModule)
#endif

// mod: the module while a build holds the shader (0: none now). gone: one was made and given back
typedef struct { VKA_MH_T mod; uint8_t gone; } vka_mh;

// 1 = *out answers for the slot (the module, or 0: none can be made); 0 = it was given back: make it and vka_mh_put it. The shader's lock held
static inline int vka_mh_get(const vka_mh *m, VKA_MH_T *out) { *out = m->mod; return m->mod || !m->gone; }
// 1 = a module of the slot's own exists or existed (what vka_mh_get's handle used to say, without a module)
static inline int vka_mh_has(const vka_mh *m) { return m->mod || m->gone; }
// The caller's newly made module (0: it could not be made) into the slot, the lock held. Returns the slot's module; *drop is the caller's when another thread's was
// there first (destroy the extra creation even when the driver returned the same handle). A slot whose remake failed answers "none" from then on
static inline VKA_MH_T vka_mh_put(vka_mh *m, VKA_MH_T made, VKA_MH_T *drop) {
    if (m->mod) { *drop = made; return m->mod; }
    *drop = 0;
    m->mod = made; m->gone = 0;
    return made;
}
// The slot's module out for destroying (0: none), the lock held: the last build of its shader has ended
static inline VKA_MH_T vka_mh_take(vka_mh *m) { VKA_MH_T h = m->mod; if (h) { m->mod = 0; m->gone = 1; } return h; }
// A build begins / has ended, the lock held. vka_mh_unpin: 1 = no build uses the shader now, its modules go
static inline void vka_mh_pin(int *pins) { ++*pins; }
static inline int vka_mh_unpin(int *pins) { return --*pins == 0; }
#endif

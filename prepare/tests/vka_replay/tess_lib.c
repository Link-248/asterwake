#include "vka_pso_parts.h"
#define gettid() 1
#define vka_shader_module(s, variant) ((VkShaderModule)(s))
#define vka_shader_module_id(m) ((uint64_t)(uintptr_t)(m))
#define vka_shader_same(k,h) ((void)0)
#define vka_memu_fragment_slot(...) 0
#include "vka_psolib.c"
#include "vka_psoparts.c"

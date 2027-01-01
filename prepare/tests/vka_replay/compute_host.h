#pragma once
#include "vka_pso_parts.h"
#define gettid() 0
#define pc_open() ((void)0)
#define pc_host_sync() 0
#define crash_id(...) 0
#define crash_skip(...) 0
#define build_begin(...) 0
#define build_end(...) ((void)0)
#define pipe_code_want(...) 0
#define vka_is_ndve_key(...) 0
#define vka_shader_pin(...) ((void)0)
#define vka_shader_unpin(...) ((void)0)
#define vka_shader_first_group(...) 0
#define vka_shader_sg_pin(...) 0
#define vka_shader_cs_module(s) ((VkShaderModule)(s))
#define vka_shader_img_module(s,u,i) ((VkShaderModule)((uintptr_t)(s) | 1))
#define pw_note_cs(...) ((void)0)
#define cs_measure(...) ((void)0)
#define vka_pso_save(...) ((void)0)
VkPipelineCache g_pc;
double g_create_ms;
uint64_t g_ncs, g_nfail, g_ncs_over, g_create_ns, g_frame_made;
_Atomic uint64_t g_made;
#include "vka_psocs.c"

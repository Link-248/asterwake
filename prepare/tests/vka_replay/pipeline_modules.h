#pragma once
#define vka_shader_module(s, variant) ((VkShaderModule)(s))
#define vka_shader_module_id(m) ((uint64_t)(uintptr_t)(m))
#define vka_shader_same(k, h) ((void)0)
#define vka_shader_pin(...) ((void)0)
#define vka_tf_shader(...) 0
#define vka_tf_module(...) VK_NULL_HANDLE
#define vka_shader_gs_module(...) VK_NULL_HANDLE
#define vka_shader_gs_link_module(...) VK_NULL_HANDLE
#define vka_shader_multi_vp(...) 0
#define vka_shader_fout_module(...) VK_NULL_HANDLE
#define vka_shader_spec_module(...) VK_NULL_HANDLE
#define vka_shader_tex_range(...) (-1)
#define vka_shader_tex_module(...) VK_NULL_HANDLE
#define vka_shader_pfb_pick(m, ...) (m)
#define vka_shader_sg_pin(...) 0
#define vka_memu_fragment_slot(...) 0
#define vka_cons_quarters(q) 0

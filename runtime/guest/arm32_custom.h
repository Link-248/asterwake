// The calls written by hand (arm32_custom.c), by the names prepare/rewrite/arm32_exceptions.py gives them
#pragma once
#include "arm32_bridge.h"
void custom_show_keyboard(arm32_ctx_t *c, void *fn);
void custom_keyboard_text(arm32_ctx_t *c, void *fn);
void custom_shared_fonts(arm32_ctx_t *c, void *fn);
void custom_font_lists(arm32_ctx_t *c, void *fn);
void custom_font_address(arm32_ctx_t *c, void *fn);
void custom_function_by_name0(arm32_ctx_t *c, void *fn);
void custom_function_by_name1(arm32_ctx_t *c, void *fn);
void custom_window_textures(arm32_ctx_t *c, void *fn);
void custom_program_shaders(arm32_ctx_t *c, void *fn);
void custom_program_shaders_ext(arm32_ctx_t *c, void *fn);
void custom_built_in_fonts(arm32_ctx_t *c, void *fn);
void custom_prepo_send(arm32_ctx_t *c, void *fn);
void custom_built_in_font(arm32_ctx_t *c, void *fn);
void custom_map_virtual(arm32_ctx_t *c, void *fn);

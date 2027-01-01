#pragma once
#include <stdint.h>

enum f4_backend { F4_GPU, F4_NPU, F4_SGSR, F4_GAME };
void f4_done(uint32_t iw, uint32_t ih, uint32_t ow, uint32_t oh, enum f4_backend backend, uint32_t us, const char *state);

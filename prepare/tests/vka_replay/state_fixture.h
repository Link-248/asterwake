#include "fixture.h"
static int errors, refused;
#undef VRED_ONCE
#define VRED_ONCE(...) ((void)++errors)
#include "vulkan/vka_draw.c"
#include "hle_nvn_parts.h"
#undef ONCE_LOG
#define ONCE_LOG(...) ((void)++refused)
#include "hle_nvncmd.c"
#include "state_host.inc"

uint64_t dm_nvn_frame_count(void) { return 0; }

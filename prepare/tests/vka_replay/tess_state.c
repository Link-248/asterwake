#include "state_fixture.h"
#undef VRED_ONCE
#define VRED_ONCE(...) do { static int seen; if (!seen++) errors++; } while (0)
#include "vka_drawstages.c"

static NVNcommandBuffer command;
static void record(void *out) {
    h_nvnCommandBufferInitialize(&command, NULL);
    cmd_new_segment(CB(&command), out, sizeof(NVNcommandBuffer));
    h_nvnCommandBufferBeginRecording(&command);
}
void sample_mask(NVNcommandBuffer *out, int value) {
    record(out);
    h_nvnCommandBufferSetSampleMask(&command, value);
}
void patch_size(NVNcommandBuffer *out, int value) {
    record(out);
    h_nvnCommandBufferSetPatchSize(&command, value);
}
int patch_ok(const vka_dstate *d, vka_shader *const sh[], int indexed) {
    return patch_draw_ok(d, sh, indexed);
}
int warning_count(void) { return errors; }
void set_nvn2(void) { g_nvn2 = 1; }
int dm_sdk_ounce(void) { return 0; }
#include "pipeline.h"
void layouts_init(void) { pipeline_init(); }

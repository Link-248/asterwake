#include "fixture.h"
#include "vka_ctl.c"
#include "vka_draw.c"
#include "vka_draw_skip.h"
int vka_layer_on(void) { return 1; }
#define rtl_update() ((void)0)
#define g_rtl_skips 0
#define rtl_counted_skip(...) ((void)0)
void graphics(int p, int wait, unsigned bad) {
    enum { skip_dispatch = 0 };
    if (bad) { DRAW_BAD(bad); return; }
    if (!p) DRAW_NO_PIPELINE(wait);
}

static unsigned missing;
static vka_shader shader;
#define resolve(p,st,out,bad) (*(bad) = missing, *(out) = &shader, 1)
#define vka_hung() 0
#define draws_on() 1
#define statics() 1
#define vka_rp_end() ((void)0)
#define vka_is_ndve_key(k) 0
#define vka_nan_on() 0
static int limited;
#define vka_layout_of(sh,cs,lay) (limited ? ((lay)->refused = 1, 0) : 1)
#define single_indirect(...) 0
#define vka_nvn2() 0
#define spill_bytes(cs) 0
#define walk_compute(...) ((void)0)
#define cs_pipe(...) VK_NULL_HANDLE
_Thread_local int vka_pso_wait;
#include "vka_dispatch.c"
static void compute(unsigned bad) {
    static vka_dstate d = {.inited=1};
    missing = bad;
    g_draw_cb = (VkCommandBuffer)1;
    vka_dispatch(&d, &(p_dispatch){0});
}
int main(void) {
    graphics(0, 0, 0);  // Outside the capture.
    assert(vka_draw_skip_counts(&g_reasons[127 % NREC]) == 1);
    graphics(0, 1, 0);
    graphics(0, 1, 0);
    graphics(1, 0, 1);
    compute(VKA_BAD_MISSING);
    compute(0);
    assert(g_skipped == 6 && vka_draw_skip_counts(&g_reasons[128 % NREC]) == 6);
    assert(g_skip_dev[VKS_PIPELINE] == 2 && g_skip_dev[VKS_SHADER] == 1 && g_skip_dev[VKS_MISSING] == 0);
    cap_skips(127);
    assert(vka_draw_skip_counts(&g_reasons[129 % NREC]) == 6);
    cap_skips(128);  // No new skips after wrapping the history ring.
    limited = 1;
    compute(0);
    assert(g_skipped == 7 && g_skip_dev[VKS_SHADER] == 2);
}

#include <assert.h>
#include "vka_fsr3.c"

static float frame(vka_img *im, float exposure, int reset) {
    p_dlss_t2t op = {.reset=reset};
    op.c.sr.width = op.c.sr.height = op.c.dr.width = op.c.dr.height = 64;
    p_dlss eval = {.pre_exposure=exposure};
    F.last.tv_sec = 0;
    assert(vka_dlss_fsr3(0, im+DLSS_COLOR, 0, im+DLSS_OUTPUT, 0, im+DLSS_DEPTH, im+DLSS_MOTION, &op, &eval));
    f3_consts k;
    memcpy(&k, F.ubo_map + (F.ring - 1) * F3_FRAME, sizeof k);
    return k.delta_pre_exposure;
}
void fsr_history(vka_img *im) {
    f3_res res = {.rw=64, .rh=64, .uw=64, .uh=64};
    uint8_t data[F3_LUT_OFF];
    res.spd.levels = F3_SPD_STORED_MIPS;
    res.acc[0].img = res.acc[1].img = res.info.img = (VkImage)1;
    res.prev_depth.img = res.spd_atomic.img = res.spd.img = (VkImage)2;
    F.state = 1; F.res = &res; F.ubo_map = data;
    assert(frame(im, 0.5f, 1) == 1);
    assert(0.5f * frame(im, 2, 0) == 2);
    assert(2 * frame(im, 0.5f, 0) == 0.5f);
    assert(frame(im, 2, 1) == 1);
    assert(frame(im, 2, 0) == 1);
}

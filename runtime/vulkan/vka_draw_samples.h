// Sample positions and per-sample shading are pipeline state. The sample mask can be dynamic.
#pragma once
static inline uint32_t draw_sample_key(vka_gkey *k, const vka_dstate *d, int discard_rect,
                                       int depth_clamp, int sample_shading, int sample_mask_dyn) {
    k->raster_flags = d->raster.flags |
        (d->exclusive_on && discard_rect && d->exclusive[0].x && d->exclusive[0].y ? 4 : 0) |
        (d->depth_clamp && depth_clamp ? 1 : 0) | (d->b.own_pos ? 8 : 0);
    k->a2c = (uint8_t)((d->ms.a2c != 0) | (k->samples > 1 && sample_shading && prog_per_sample(d->bst[1])) << 1);
    // Only ordinary MSAA. A later target may use more bits of the same queue mask.
    if (k->samples > 1 && k->samples <= 16 && d->ms.enable &&
        (!d->ms.raster_samples || d->ms.raster_samples == k->samples) &&
        (!d->ms.samples || d->ms.samples == k->samples))
        k->disabled_samples = (uint16_t)(~d->sample_mask & ((1u << k->samples) - 1));
    // The sample count distinguishes a full dynamic mask from a pipeline with static state.
    uint32_t mask_state = 0;
    if (sample_mask_dyn && k->samples > 1 && k->samples <= 16) {
        mask_state = (uint32_t)k->samples << 16 | k->disabled_samples;
        k->disabled_samples = 0;
    }
    return mask_state;
}

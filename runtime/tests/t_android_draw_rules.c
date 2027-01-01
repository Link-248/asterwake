#include <assert.h>
#include "vulkan/vka.h"
#define __ANDROID__ 1
#include "vulkan/vka_draw_parts.h"
#include "vulkan/vka_draw_rules.h"
#include "vulkan/vka_mesh_rules.h"
#include "vulkan/vka_output_key.h"
#include "vulkan/vka_counter_rules.h"

static int prior;
static int add(vka_shader *ts, vka_shader *ms, int bars, int cond, int ok) {
    int writes;
    int result = memu_can_add(ts, ms, ms != NULL, bars, cond, prior, &writes);
    if (result == 1 && ok) prior |= writes;
    return result;
}
int main(void) {
    assert(vka_counter_kind(1, 0, 0, 0, 0, 0) == RCK_TS);
    assert(vka_counter_kind(0, 1, 1, 0, 0, 0) == RCK_OQ);
    assert(vka_counter_kind(0, 1, 0, 0, 0, 0) == RCK_OQC);
    assert(vka_counter_kind(0, 0, 0, 1, 0, 0) == RCK_MEASURED);
    assert(vka_counter_kind(0, 0, 0, 0, 1, 0) == RCK_CONST);
    assert(vka_counter_kind(0, 0, 0, 0, 1, 1) == RCK_MEASURED);

    pstate pipeline = {0};
    pipeline.ms.rasterizationSamples = VK_SAMPLE_COUNT_4_BIT;
    fokey output;
    output_key(&output, &pipeline, &(vka_gkey){.disabled_samples=5});
    assert(output.samples == 4 && output.disabled_samples == 5);
    assert(draw_empty_extent(0) == 1 && draw_empty_extent(80) == 80 && draw_empty_extent(-40) == 40);
    dmsh_vk_entry e = {.bind_count=1};
    dmsh_vk_bind src = {.kind = DMSH_VK_KIND_SBUF, .flags = DMSH_VK_BF_RW}, dst = {.kind = DMSH_VK_KIND_SBUF};
    vka_shader wr = {.e=&e, .b=&src}, rd = {.e=&e, .b=&dst};
    for (int i = 0; i < 3; i++) {
        prior = 0;
        assert(add(i == 1 ? &wr : 0, i == 0 ? &wr : &rd, 0, 0, 1) == 1);
        assert(add(0, &rd, 0, 0, 1) == 1);
        int count = 0, early = add(0, &rd, 1, 0, 1);
        int copied = early ? count : -1;   // A single batch copies every indirect argument before its compute work.
        if (i < 2) count = 3;               // The first task or mesh shader writes the count.
        if (!early) copied = count;         // A new batch sees that write.
        assert(copied == count && early == (i == 2));
    }
    src.kind = DMSH_VK_KIND_IMG_UBO;
    assert(add(0, &wr, 1, 0, 1) == 0);
    assert(add(0, &wr, 0, 1, 1) == -1 && !prior);
    assert(add(&wr, &rd, 0, 0, 0) == 1 && !prior);
    assert(add(0, &rd, 1, 1, 1) == 1);
    assert(add(&wr, &rd, 0, 0, 1) == 1 && prior);
    assert(add(0, &wr, 0, 1, 1) == -1);
    assert(add(0, &rd, 1, 0, 1) == 0);
}

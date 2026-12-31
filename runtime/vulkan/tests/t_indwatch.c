// The one-frame loss test of DM_VK_IND_PEEK=5 (vka_indwatch.h): cc -I../vk_android t_indwatch.c && ./a.out
#include <assert.h>
#include <stdio.h>
#include "vulkan/vka_indwatch.h"
static iw_val t[IW_FRAMES][IW_DRAWS], was, low;
static int put(unsigned pos, uint64_t key, uint64_t f, uint32_t n, uint64_t sum) { return iw_put(t, pos, (iw_val){key, f, sum, n}, &was, &low); }
int main(void) {
    uint32_t w[] = {30, 1, 0, 0, 0, 60, 2, 0, 0, 0, 999, 9, 0, 0, 0};
    iw_val v = iw_sum(7, 1, w, 5, 2, 64); assert(v.sum == 150 && v.count == 2);       // records past the count do not count
    v = iw_sum(7, 1, w, 5, 90, 1); assert(v.sum == 30 && v.count == 90);              // no more records read than were copied
    for (int f = 10; f < 15; f++) assert(!put(3, 7, f, 14, 900));                     // steady
    assert(!put(3, 7, 15, 13, 800)); assert(put(3, 7, 16, 14, 900)); assert(was.count == 14 && low.count == 13 && low.frame == 15);
    assert(!put(3, 7, 17, 14, 900));                                                  // said once
    assert(!put(3, 7, 18, 14, 0)); assert(put(3, 7, 19, 14, 900));                    // records there, but empty
    assert(!put(3, 7, 20, 13, 900)); assert(!put(3, 7, 21, 13, 900));                 // gone for good is no flicker
    assert(!put(3, 8, 22, 14, 900)); assert(!put(3, 7, 23, 14, 900));                 // another draw at that place
    assert(!put(3, 7, 40, 1, 1)); assert(!put(3, 7, 41, 9, 9)); assert(!put(IW_DRAWS, 7, 42, 9, 9));   // a gap in the frames; past the table
    puts("ok"); return 0;
}

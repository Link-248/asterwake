// The list of large textures' memory got ahead (runtime/vulkan/vka_bigahead.h)
#include <assert.h>
#include <stdio.h>
#include "vulkan/vka_bigahead.h"
#define MB (1ull << 20)
int main(void) {
    vkba_tab s = {0}; vkba_ent e;
    // five of one size, 1 GiB at most: the sixth and one larger than the limit stay out
    for (int i = 1; i <= 5; i++) assert(vkba_want(&s, (uint64_t)i, 7, 189 * MB, 1024 * MB));
    assert(!vkba_want(&s, 6, 7, 189 * MB, 1024 * MB) && !vkba_want(&s, 6, 7, 2048 * MB, 1024 * MB) && s.bytes == 945 * MB);
    // one is ready, one in work, three wanted: each draw takes its own texture's, waits for it, or strikes it off, in any order; another size or type is none
    assert(vkba_next(&s)->serial == 1 && vkba_made(&s, 11, 100) && vkba_next(&s)->serial == 2);
    assert(vkba_take(&s, 1, 7, 188 * MB, &e) == 0 && vkba_take(&s, 1, 6, 189 * MB, &e) == 0 && vkba_take(&s, 9, 7, 189 * MB, &e) == 0 && s.n == 5);
    assert(vkba_take(&s, 4, 7, 189 * MB, &e) == 0 && vkba_take(&s, 2, 7, 189 * MB, &e) == -1 && s.n == 4);
    assert(vkba_take(&s, 1, 7, 189 * MB, &e) == 1 && e.mem == 11 && e.serial == 1);
    assert(vkba_take(&s, 3, 7, 189 * MB, &e) == 0 && vkba_take(&s, 5, 7, 189 * MB, &e) == 0 && s.n == 1);
    assert(vkba_made(&s, 12, 200) && vkba_take(&s, 2, 7, 189 * MB, &e) == 1 && e.mem == 12 && !s.n && !s.bytes);
    // a texture that goes: wanted ones leave the list, the one in work is freed once made, a ready one comes back to be freed; the others stay
    for (int i = 1; i <= 3; i++) assert(vkba_want(&s, (uint64_t)i, 7, 100 * MB, 1024 * MB));
    vkba_next(&s); assert(!vkba_drop(&s, 1, 0, 0).mem && !vkba_drop(&s, 2, 0, 0).mem && s.n == 2);
    assert(vkba_take(&s, 3, 7, 100 * MB, &e) == 0 && s.n == 1 && !vkba_made(&s, 13, 300) && !s.n);
    // memory runs short: all of it goes; one nobody took goes by age; one that could not be made leaves no trace
    for (int i = 1; i <= 2; i++) { assert(vkba_want(&s, (uint64_t)i, 7, 100 * MB, 1024 * MB)); vkba_next(&s); assert(vkba_made(&s, 20 + (uint64_t)i, 1000)); }
    assert(!vkba_drop(&s, 0, 1500, 600).mem && vkba_drop(&s, 0, 1600, 600).mem == 21 && vkba_drop(&s, 0, 0, 0).mem == 22 && !vkba_drop(&s, 0, 0, 0).mem && !s.n && !s.bytes);
    assert(vkba_want(&s, 1, 7, MB, MB) && vkba_next(&s) && !vkba_next(&s) && !vkba_made(&s, 0, 1) && !s.n && !s.bytes);
    puts("ok"); return 0;
}

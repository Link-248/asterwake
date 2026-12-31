#include "extras/fpslocker_plan.h"
#include <assert.h>

static _Alignas(16384) uint8_t image[0x100000];
int main(void) {
    assert(fpslocker_matches(FRAME_CLOCK_BUILD, NULL) == LOCKER_CLOCK);
    assert(fpslocker_matches("d4a7205845845bca707f9b2f60a7096b", NULL) == LOCKER_RATE_PAIR);
    assert(fpslocker_matches(FRAME_CLOCK_BUILD, FRAME_CLOCK_BUILD));
    assert(!fpslocker_matches("ff773e90972d544e", NULL));
    assert(!fpslocker_matches(FRAME_CLOCK_BUILD, "different"));
    size_t n = sizeof clock_words / sizeof clock_words[0];
    for (size_t i = 0; i < n; ++i)
        memcpy(image + clock_words[i].offset, &clock_words[i].expected, 4);
    uintptr_t page = (uintptr_t)(image + sizeof image);
    unsigned off;
    const struct clock_word *last = &clock_words[n-1];
    image[last->offset] ^= 1;
    assert(fpslocker_patch(image, sizeof image, page, &off) && off == last->offset);
    for (size_t i = 0; i + 1 < n; ++i)
        assert(!memcmp(image + clock_words[i].offset, &clock_words[i].expected, 4));
    image[last->offset] ^= 1;
    assert(fpslocker_patch(image, last->offset + 3, page, &off));
    assert(fpslocker_patch(image, sizeof image, page + 1, &off));
    assert(!fpslocker_patch(image, sizeof image, page, &off));
    for (size_t i = 0; i < n; ++i) {
        uint32_t word;
        memcpy(&word, image + clock_words[i].offset, 4);
        if (clock_words[i].adrp) {
            unsigned delta = ((word >> 29) & 3) | (((word >> 5) & 0x7ffff) << 2);
            assert(((uintptr_t)(image + clock_words[i].offset) >> 12) + delta == page >> 12);
        } else assert(word == clock_words[i].replacement);
    }
    return 0;
}

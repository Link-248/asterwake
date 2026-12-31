#include "guest/fiber_entry.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

enum { INIT = 8, TARGET = 3, RESUME = 48, SIZE = 96 };

static uint32_t adr(unsigned reg, int from, int target) {
    // All fixture targets are word-aligned.
    return 0x10000000u | (((unsigned)(target - from) & 0x7ffffu) << 5) | reg;
}
static uint32_t branch(int from, int target) {
    return 0x14000000u | ((unsigned)(target - from) & 0x03ffffffu);
}
static void fixture(uint32_t *text, int target) {
    memset(text, 0, SIZE * sizeof *text);
    // Sign two copies of the tagged entry with the new stack, then compare them.
    uint32_t init[] = {adr(1, INIT, target), 0xb2400021, 0xdac10121, 0xd503201f,
        adr(8, INIT+4, target), 0xb2400108, 0xdac10128, 0xeb08003f, 0x54000040, 0x0000800a};
    // A resumed fiber has an ordinary authenticated return. The first entry has a
    // distinct authentication, a tag, an exact destination check and a direct branch.
    uint32_t resume[] = {0x3700005e, 0xd65f0fff, 0xd50323bf, 0xd24003de, 0xd503201f,
        adr(2, RESUME+5, target), 0xeb0203df, 0x54000041, branch(RESUME+8, target), 0x00008009};
    memcpy(text+INIT, init, sizeof init);
    memcpy(text+RESUME, resume, sizeof resume);
}

int main(void) {
    uint32_t text[SIZE], expected[SIZE];
    for (int target = TARGET; target < SIZE; target += 64) {
        fixture(text, target);
        memcpy(expected, text, sizeof text);
        expected[INIT+2] = 0xdac10521; expected[INIT+6] = 0xdac10528;
        expected[RESUME+2] = 0xd50323ff;
        assert(dm_fiber_tagged_entry(text, SIZE) == 1);
        assert(!memcmp(text, expected, sizeof text));
        assert(dm_fiber_tagged_entry(text, SIZE) == 0);
    }
    const unsigned mismatches[] = {INIT+4, INIT+7, RESUME+1, RESUME+5, RESUME+6, RESUME+8, RESUME+9};
    for (size_t n=0; n < sizeof mismatches / sizeof mismatches[0]; ++n) {
        fixture(text, TARGET);
        text[mismatches[n]] ^= 0x20;
        memcpy(expected, text, sizeof text);
        assert(dm_fiber_tagged_entry(text, SIZE) == 0);
        assert(!memcmp(text, expected, sizeof text));
    }
    fixture(text, TARGET);
    assert(dm_fiber_tagged_entry(text, RESUME+9) == 0);
    assert(dm_fiber_tagged_entry(text, 0) == 0);
    puts("t_android_fiber_entry: ok");
}

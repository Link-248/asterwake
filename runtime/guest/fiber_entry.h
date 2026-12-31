// Authenticated cross-thread entry for the SDK fiber ABI with a tagged initial LR.
#ifndef DM_ANDROID_FIBER_ENTRY_H
#define DM_ANDROID_FIBER_ENTRY_H
#include <stddef.h>
#include <stdint.h>

// ADR of a word-aligned label has immlo zero. Both ADR and B then describe
// PC-relative offsets in instruction words.
static inline int32_t dm_fiber_signed_offset(uint32_t value, uint32_t sign) {
    return (int32_t)(value ^ sign) - (int32_t)sign;
}
static inline int64_t dm_fiber_adr(uint32_t insn, unsigned reg, size_t pc) {
    if ((insn & 0xff00001fu) != (0x10000000u | reg)) return -1;
    return (int64_t)pc + dm_fiber_signed_offset((insn >> 5) & 0x7ffffu, 1u << 18);
}

static inline int dm_fiber_tagged_entry(uint32_t *text, size_t count) {
    size_t init = count, resume = count;
    int64_t signed_target = -1, checked_target = -1;
    for (size_t i = 0; i + 10 <= count; ++i) {
        const uint32_t *w = text + i;
        // Initialize signs the same tagged address twice with x9 (the fiber's
        // initial SP), compares the two signed values, and traps on mismatch.
        if (w[2] == 0xdac10121 && w[1] == 0xb2400021 && w[3] == 0xd503201f &&
            w[5] == 0xb2400108 && w[6] == 0xdac10128 && w[7] == 0xeb08003f &&
            w[8] == 0x54000040 && w[9] == 0x0000800a) {
            int64_t target = dm_fiber_adr(w[0], 1, i);
            if (target < 0 || (uint64_t)target >= count || dm_fiber_adr(w[4], 8, i+4) != target) continue;
            if (init != count) return 0;
            init = i;
            signed_target = target;
        }
        // The initial resume authenticates LR at the restored SP, removes the
        // entry tag, compares the exact destination, then branches to that label.
        else if (w[2] == 0xd50323bf && w[0] == 0x3700005e && w[1] == 0xd65f0fff &&
                 w[3] == 0xd24003de && w[4] == 0xd503201f && w[6] == 0xeb0203df &&
                 w[7] == 0x54000041 && (w[8] >> 26) == 5 && w[9] == 0x00008009) {
            int64_t target = dm_fiber_adr(w[5], 2, i+5);
            int64_t branch = (int64_t)i+8 + dm_fiber_signed_offset(w[8] & 0x03ffffffu, 1u << 25);
            if (target < 0 || (uint64_t)target >= count || branch != target) continue;
            if (resume != count) return 0;
            resume = i;
            checked_target = target;
        }
    }
    if (init == count || resume == count || signed_target != checked_target) return 0;
    // Use the same process-wide key on both ends of the first handoff. The tag,
    // checked direct destination and authenticated return of ordinary resumes stay intact.
    text[init+2] = 0xdac10521;       // pacib x1, x9
    text[init+6] = 0xdac10528;       // pacib x8, x9
    text[resume+2] = 0xd50323ff;     // autibsp
    return 1;
}
#endif

#ifndef DM_FPSLOCKER_PLAN_H
#define DM_FPSLOCKER_PLAN_H
#include <stdint.h>
#include <string.h>

void dm_fpslocker_start(void *page, int interval);
void dm_fpslocker_rate_start(uint32_t *rate, uint32_t *period);

struct clock_word { unsigned offset, expected, replacement, adrp; };
#include "third_party/macnativegames/fpslocker_rows.h"

enum fpslocker_method { LOCKER_OFF, LOCKER_CLOCK, LOCKER_RATE_PAIR };
static inline enum fpslocker_method fpslocker_matches(const char *build, const char *selection) {
    if (selection && strcmp(selection, build)) return LOCKER_OFF;
    if (!strcmp(build, FRAME_CLOCK_BUILD)) return LOCKER_CLOCK;
    if (!strcmp(build, "d4a7205845845bca707f9b2f60a7096b")) return LOCKER_RATE_PAIR;
    return LOCKER_OFF;
}

// Validate both timing blocks before writing either. The RW clock page follows
// the module mapping and stays outside both executable ranges.
static inline const char *fpslocker_patch(uint8_t *text, size_t len, uintptr_t clock_page,
                                        unsigned *failed_offset) {
    uint32_t words[sizeof clock_words / sizeof clock_words[0]];
    for (unsigned i = 0; i < sizeof words / sizeof words[0]; ++i) {
        const struct clock_word *row = &clock_words[i];
        *failed_offset = row->offset;
        if (row->offset > len || len - row->offset < 4) return "outside text";
        uint32_t original;
        memcpy(&original, text + row->offset, 4);
        if (original != row->expected) return "unexpected instruction";
        words[i] = row->replacement;
        if (row->adrp) {
            intptr_t pc_page = (uintptr_t)(text + row->offset) >> 12;
            intptr_t pages = (intptr_t)(clock_page >> 12) - pc_page;
            if ((clock_page & 4095) || pages < -1048576 || pages >= 1048576)
                return "clock page out of reach";
            uint32_t imm = (uint32_t)pages & 0x1fffff;
            words[i] |= ((imm & 3) << 29) | ((imm >> 2) << 5);
        }
    }
    for (unsigned i = 0; i < sizeof words / sizeof words[0]; ++i)
        memcpy(text + clock_words[i].offset, &words[i], 4);
    return NULL;
}
#endif

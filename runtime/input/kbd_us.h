// US keyboard usages shared by the modeless keyboard and the HID key map.
#pragma once
#include <stdint.h>
#include <string.h>

enum { KBD_FIRST = 4, KBD_SHIFT = 1 << 8 };
static const char KBD_US[2][54] = {"abcdefghijklmnopqrstuvwxyz1234567890\n\x1b\b\t -=[]\\\\;'`,./", "ABCDEFGHIJKLMNOPQRSTUVWXYZ!@#$%^&*()\n\x1b\b\t _+{}||:\"~<>?"};
_Static_assert(sizeof KBD_US[0] - 1 == 0x38 - KBD_FIRST + 1, "usages 4 to 0x38");

// USB usage and shift bit, or zero if the character cannot be typed. No key is pressed here.
static inline uint32_t kbd_us_key(int ch) {
    const char *at; int shift = 0;
    if (ch <= 0 || ch > 0x7e || !((at = strchr(KBD_US[0], ch)) || (shift = 1, at = strchr(KBD_US[1], ch)))) return 0;
    return (uint32_t)(at - KBD_US[shift] + KBD_FIRST) | (shift ? KBD_SHIFT : 0);
}

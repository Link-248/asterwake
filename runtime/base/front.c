// The answers of a program without a front end (runtime/shell): no window and nobody to ask (front.h)
#include "front.h"
#define HOOK __attribute__((weak))
HOOK int front_screen_max_fps(void) { return 0; }
HOOK int front_text_input(const char *title, const char *sub, const char *guide, const char *initial, int max_chars, char *out, int out_cap) {
    (void)title; (void)sub; (void)guide; (void)initial; (void)max_chars; (void)out; (void)out_cap; return -1;
}
HOOK int front_web_page(int kind, const char *path, int link_ends, char *url, int url_cap) { (void)kind; (void)path; (void)link_ends; (void)url; (void)url_cap; return -1; }
HOOK void front_touch_mode(int in_hand) { (void)in_hand; }

// The part of a window texture a present shows (nvn/present_crop.h): never anything beside the texture
#include <assert.h>
#include <string.h>
#include "nvn/present_crop.h"
static int g_layer[4];
void dm_vi_layer_crop(int c[4]) { memcpy(c, g_layer, sizeof g_layer); }
static void shows(const int *win, const int *layer, int tw, int th, const int *want) {
    int at[4]; memcpy(g_layer, layer, sizeof g_layer);
    assert(!memcmp(present_crop(win, tw, th, at), want, sizeof g_layer));
}
#define C(...) ((const int[4]){__VA_ARGS__})
int main(void) {
    const int *none = C(0);
    shows(none, none, 1920, 1080, none);
    shows(C(0, 0, 1280, 720), C(0, 0, 640, 360), 1920, 1080, C(0, 0, 1280, 720));   // the window's own goes first
    shows(C(64, 32, 1280, 720), none, 1920, 1080, C(64, 32, 1280, 720));
    shows(none, C(0, 0, 1280, 720), 1920, 1080, C(0, 0, 1280, 720));
    shows(none, C(0, 0, 1920, 1080), 1280, 720, none);
    shows(C(0, 0, 1920, 1080), none, 1280, 720, C(0, 0, 1280, 720));
    shows(C(0, 0, 1920, 1080), none, 848, 480, C(0, 0, 848, 480));
    shows(C(100, 60, 1280, 720), none, 1280, 720, C(100, 60, 1180, 660));
    shows(C(-10, 0, 1280, 720), none, 1280, 720, C(0, 0, 1270, 720));
    shows(C(1280, 0, 640, 720), none, 1280, 720, C(0, 0, 1280, 720));   // nothing of it inside
    shows(C(0, 0, 2147483647, 2147483647), none, 1280, 720, C(0, 0, 1280, 720));
    puts("present crop: ok"); return 0;
}

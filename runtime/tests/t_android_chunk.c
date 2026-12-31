// DM_VK_CHUNK_IDLE's decisions (runtime/vulkan/vka_chunk.h)
#include "vulkan/vka_chunk.h"
#include <stdio.h>
#define CHECK(c) do { if (!(c)) { printf("FAIL %d: %s\n", __LINE__, #c); return 1; } } while (0)
int main(void) {
    CHECK(!vkchunk_ask(0, 5000, 0, 32));       // off
    CHECK(!vkchunk_ask(96, 95, 0, 32));        // too few draws
    CHECK(vkchunk_ask(96, 96, 0, 32));
    CHECK(vkchunk_ask(96, 96, 23, 32));
    CHECK(!vkchunk_ask(96, 96, 24, 32));       // the last parts are DM_VK_CHUNK's
    CHECK(!vkchunk_past(0, 0, 0));             // not run yet
    CHECK(!vkchunk_past(1, 700, 700));         // the slot's previous use: the reset has not run
    CHECK(vkchunk_past(1, 900, 700));
    printf("t_android_chunk ok\n"); return 0;
}

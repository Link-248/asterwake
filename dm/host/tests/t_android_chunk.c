// DM_VK_CHUNK_IDLE's decisions (gfx/vk_android/vka_chunk.h)
#include "../../gfx/vk_android/vka_chunk.h"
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
    CHECK(vkchunk_pass_fits(16ull << 20, 16));
    CHECK(!vkchunk_pass_fits((16ull << 20) + 1, 16));
    CHECK(vkchunk_pass_fits(512ull << 20, 0)); // 0 = uncapped
    CHECK(!vkchunk_pass_ok(600, 600, 0, 8ull << 20, 16));  // busy GPU: never split mid-pass
    CHECK(vkchunk_pass_ok(600, 600, 1, 8ull << 20, 16));   // idle GPU + small pass: split
    CHECK(!vkchunk_pass_ok(600, 600, 1, 46ull << 20, 16)); // idle GPU + 46 MiB 5-MRT G-buffer: never split
    CHECK(!vkchunk_pass_ok(600, 599, 1, 8ull << 20, 16));  // below draw threshold
    CHECK(!vkchunk_pass_ok(0, 600, 1, 8ull << 20, 16));    // DM_VK_CHUNK_PASS=0: off
    printf("t_android_chunk ok\n"); return 0;
}

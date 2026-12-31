// The pool tables' slots on the Android replay (runtime/vulkan/vka_poolslot.h): a slot is written only when the view it would get is another than it holds, judged by
// the view handle and its image's serial, and a write over a known view counts as a change (a slot rewritten while parts that may read it are on the GPU)
#include "vulkan/vka_poolslot.h"
#include <stdio.h>

static int g_fail;
#define CHECK(c, ...) do { if (!(c)) { g_fail++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

int main(void) {
    vkps t = {0}; const void *old = (const void *)1;
    int a, b; const void *va = &a, *vb = &b;
    CHECK(vkps_put(&t, 5, va, 10, &old) == 1 && old == NULL && t.writes == 1 && t.changes == 0, "a first write: written, no change");
    CHECK(vkps_put(&t, 5, va, 10, &old) == 0 && t.writes == 1, "the same view again: not written");
    CHECK(vkps_put(&t, 5, vb, 10, &old) == 1 && old == va && t.changes == 1, "another view of the same image: written, a change");
    CHECK(vkps_put(&t, 5, vb, 11, &old) == 1 && old == vb && t.changes == 2, "the same handle of a new image (a handle reused after its image went): written");
    CHECK(vkps_put(&t, 5, NULL, 0, &old) == 0 && t.e[5].v == vb, "no view: nothing written, the slot keeps what it holds");
    CHECK(vkps_clear(&t, 5) == 1 && t.e[5].v == NULL && vkps_serial(&t, 5) == 0, "its image is gone: the slot is cleared once and names nothing");
    CHECK(vkps_clear(&t, 5) == 0 && vkps_clear(&t, 6) == 0 && vkps_clear(&t, 0x7fffffff) == 0, "a slot that names nothing: no write");
    CHECK(vkps_put(&t, 5, vb, 11, &old) == 1 && old == NULL, "the same view after a clear: written again");
    CHECK(vkps_put(&t, 3000000, va, 1, &old) == 1 && t.n > 3000000 && t.e[5].v == vb && t.e[5].serial == 11, "a high ID: the table grows, earlier slots kept");
    CHECK(vkps_put(&t, 4096, va, 1, NULL) == 1 && vkps_put(&t, 4096, va, 1, NULL) == 0, "without old");
    // A slot's image replaced by a new one (vkps_late): put off only while parts older than the new image's first content are on the GPU
    CHECK(vkps_serial(&t, 5) == 11 && vkps_serial(&t, 6) == 0 && vkps_serial(&t, 0x7fffffff) == 0, "a slot's serial; 0 for a slot never written or beyond the table");
    CHECK(vkps_late(11, 12, 100, 98) == 1, "another image whose first content is in part 100 while part 99 is not done: put off");
    CHECK(vkps_late(11, 12, 100, 99) == 0 && vkps_late(11, 12, 100, 150) == 0, "every older part done: written at once");
    CHECK(vkps_late(0, 12, 100, 98) == 0 && vkps_late(11, 0, 100, 98) == 0, "from or to the null view: written at once");
    CHECK(vkps_late(11, 11, 100, 98) == 0 && vkps_late(11, 12, 0, 98) == 0, "the same image, or a first content not known: written at once");
    // The same texture through another view (a streamed texture's finer levels)
    CHECK(vkps_late_view(&t, 5, va, 11, 100, 98) == 1, "new levels filled in part 100 while part 99 is not done: put off");
    CHECK(!vkps_late_view(&t, 5, va, 11, 100, 99) && !vkps_late_view(&t, 5, va, 11, 0, 98), "every older part done, or no new levels: written at once");
    CHECK(!vkps_late_view(&t, 5, vb, 11, 100, 98) && !vkps_late_view(&t, 5, va, 12, 100, 98), "the view it holds, or another texture (vkps_late)");
    CHECK(!vkps_late_view(&t, 6, va, 11, 100, 98) && !vkps_late_view(&t, 0x7fffffff, va, 11, 100, 98), "a slot that names nothing: written at once");
    CHECK(vkps_ready(1, 15, 16, 18, 15), "prepare of part 16 with later reservations and all readers done");
    CHECK(!vkps_ready(1, 16, 16, 18, 15) && !vkps_ready(1, 19, 16, 18, 15), "a recorded or parked pool read still holds the slot");
    CHECK(!vkps_ready(1, 14, 16, 18, 14) && !vkps_ready(1, 15, 0, 18, 15), "an older part is pending, or no worker fence");
    CHECK(!vkps_ready(1, 15, 16, 16, 15) && !vkps_ready(1, 15, 16, 0, 15), "no later estimate");
    CHECK(!vkps_ready(0, 15, 16, 18, 15), "a preexisting image can belong to a later parked part");
    vkps_free(&t);
    if (g_fail) { printf("t_android_poolslot: %d FAILED\n", g_fail); return 1; }
    printf("PASS: pool table slots (vka_poolslot.h): written only when their view changes, changes counted\n");
    return 0;
}

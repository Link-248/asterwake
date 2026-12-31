// vka_share.h: what finished submissions gave back is used again, and only what nobody needed for a minute goes
#include <stdio.h>
#include "vulkan/vka_share.h"
static int fails;
#define EXPECT(n, want, got) do { long w_ = (long)(want), g_ = (long)(got); if (w_ != g_) { fails++; printf("%s: expected %ld, got %ld\n", n, w_, g_); } } while (0)
int main(void) {
    uint64_t v[64], next = 1, s = 1000000000ull, now = s; vksh_list l = {.v = v, .cap = 64};
    // 32 slots in turn, 3 in flight, every 7th submission heavy (3 pools, the others 1): as many as are in flight together, not 3 a slot
    uint64_t held[32][3] = {{0}}; int nh[32] = {0};
    for (int i = 0; i < 1000; i++) {
        int k = i % 32, done = (i + 29) % 32;   // the submission three back is done
        for (int j = 0; j < nh[done]; j++) vksh_give(&l, held[done][j]);
        nh[done] = 0;
        for (int j = 0; j < (i % 7 ? 1 : 3); j++) { uint64_t h = vksh_take(&l); held[k][nh[k]++] = h ? h : next++; }
        for (int a = 0; a < 32; a++) for (int j = 0; j < nh[a]; j++) for (int b = 0; b <= a; b++) for (int m = 0; m < (b == a ? j : nh[b]); m++) if (held[a][j] == held[b][m]) { fails++; puts("one pool in two submissions"); }
    }
    EXPECT("made in all", 5, next - 1);
    // An area load's 40: kept for the window, then all but the spare ones go, one a call
    l.n = 0; for (uint64_t h = 100; h < 140; h++) vksh_give(&l, h);
    EXPECT("nothing at first", 0, vksh_surplus(&l, now));
    for (int i = 0; i < 50; i++) { uint64_t a = vksh_take(&l), b = vksh_take(&l); vksh_give(&l, b); vksh_give(&l, a); now += s; EXPECT("nothing within the window", 0, vksh_surplus(&l, now)); }
    now += 20 * s; int gone = 0; while (vksh_surplus(&l, now)) gone++;
    EXPECT("38 of 40 never needed, 4 spare", 34, gone); EXPECT("left", 6, l.n); EXPECT("the last used stays on top", 139, l.v[l.n - 1] > l.v[l.n - 2] ? l.v[l.n - 1] : l.v[l.n - 2]);
    l.cap = l.n; EXPECT("a full list refuses", 0, vksh_give(&l, 7));
    printf("t_android_share: %s\n", fails ? "FAILED" : "ok"); return fails != 0;
}

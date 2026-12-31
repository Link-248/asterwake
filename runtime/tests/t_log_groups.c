// Log groups (runtime/base/dm.h): DM_LOG names groups, "all" and "none"; an unknown name is a [RED] line and is skipped; unset is the platform default (Mac: every group)
#include <stdio.h>
#include "base/dm.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static void *try_log_stream(void *arg) {
    int *available = arg;
    *available = ftrylockfile(stderr) == 0;
    if (*available) funlockfile(stderr);
    return NULL;
}

static int log_stream_available(void) {
    pthread_t other;
    int available = 0;
    if (pthread_create(&other, NULL, try_log_stream, &available)) return 0;
    pthread_join(other, NULL);
    return available;
}

int main(void) {
    CHECK(dm_log_mask >> 31, "DM_LOG read before the first check");
    setenv("DM_LOG", "vk, perf ,bogus", 1); uint32_t m = dm_log_init();
    CHECK((m >> DM_LG_vk & 1) && (m >> DM_LG_perf & 1) && !(m >> DM_LG_tex & 1), "named groups: %#x", m);
    setenv("DM_LOG", "all", 1); CHECK(dm_log_init() == (1u << DM_LG_N) - 1, "all");
    setenv("DM_LOG", "none", 1); CHECK(dm_log_init() == 0 && !LOG_ON(misc), "none");
    unsetenv("DM_LOG"); CHECK(dm_log_init() == DM_LOG_DEFAULT, "unset: the platform default");
    CHECK(dm_log_group("launch", 6) == DM_LG_launch && dm_log_group("launc", 5) == -1, "group names");
    int available;
    LOG("argument evaluated outside the stderr lock: %d", (available = log_stream_available()));
    CHECK(available, "logging arguments must run before locking stderr");
    printf("%s\n", fails ? "t_log_groups FAILED" : "t_log_groups ok");
    return fails != 0;
}

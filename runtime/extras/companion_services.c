#ifdef __ANDROID__
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>
#include "companion.h"
#include "companion_services.h"
#include "companion_image.h"

static _Atomic int battery;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static uint64_t next, measured;
static int64_t elapsed;
static companion_image *addon;

void nxhost_companion_battery(int pct, int charging) {
    atomic_store(&battery, pct < 0 || pct > 100 ? 0 : 1 + pct + (charging ? 128 : 0));
}
static int power(int *pct, int *charging) {
    int value = atomic_load(&battery);
    if (!value) return 0;
    *pct = (value & 127) - 1;
    *charging = value >= 128;
    return 1;
}
uint64_t vka_frame(void);
double mtl_gpu_ms(uint64_t frame);
static void totals(uint64_t *game, uint64_t *system, int64_t *ns) {
    pthread_mutex_lock(&lock);
    uint64_t f = vka_frame();
    // The replay keeps 64 GPU measurements. Leave its newest nine frames time to finish.
    if (f > 64 && next < f - 64) next = f - 64;
    while (next + 9 <= f) {
        double ms = mtl_gpu_ms(next++);
        if (ms >= 0) { measured++; elapsed += (int64_t)(ms * 1000000); }
    }
    *game = f; *system = measured; *ns = elapsed;
    pthread_mutex_unlock(&lock);
}
static int open_addon(const char *dir, int index, AwRtRomfs *out, char *why, size_t len) {
    const char *extensions[] = {"nup", "nsp", "img"};
    pthread_mutex_lock(&lock);
    for (size_t i = 0; !addon && i < 3; i++) {
        char path[1200], target[1200], spec[1400];
        if (snprintf(path, sizeof path, "%s/%d.%s", dir, index, extensions[i]) >= (int)sizeof path) break;
        struct stat st;
        const char *file = path;
        if (stat(path, &st)) {
            ssize_t n = readlink(path, target, sizeof target - 1);
            if (n < 4 || n == sizeof target - 1) continue;
            target[n] = 0;
            if (strncmp(target, "fd:", 3)) continue;
            file = target;
        }
        if (i < 2) { snprintf(spec, sizeof spec, "%s:aoc/%d", file, index); file = spec; }
        addon = companion_image_open(file);
        break;
    }
    int ok = addon != NULL;
    if (ok) companion_image_provider(addon, out);
    else snprintf(why, len, "add-on image unavailable");
    pthread_mutex_unlock(&lock);
    return ok;
}
AwRtServices companion_services(void) { return (AwRtServices){power, totals, open_addon}; }
void companion_services_close(void) {
    companion_image_close(addon); addon = NULL;
    next = measured = 0; elapsed = 0;
}
#endif

// The renderer's cache writer: unchanged bytes do no write; every changed byte is published atomically.
#include <sys/mman.h>
#include <assert.h>
static size_t discarded;
static void *snapshot;
static int discard_chunk(void *p, size_t n, int advice) {
    assert(p == (char *)snapshot + discarded && n <= (4u << 20) && advice == MADV_DONTNEED);
    discarded += n;
    return madvise(p, n, advice);
}
#include <unistd.h>
#include <stdio.h>
#include <errno.h>
static int synced;   // files put on storage before their rename
static int fail_flush, fail_sync, fail_close;
static int fault(int err) { errno = err; return -1; }
static int count_sync(int fd) { synced++; return fail_sync ? fault(fail_sync) : fsync(fd); }
static int test_flush(FILE *f) { return fail_flush ? fault(fail_flush) : fflush(f); }
static int test_close(FILE *f) { int rc = fclose(f); return fail_close ? fault(fail_close) : rc; }
#define madvise discard_chunk
#define fsync count_sync
#define fflush test_flush
#define fclose test_close
#include "vulkan/vka_cachefile.h"
_Atomic int vka_cache_full;
#undef fclose
#undef fflush
#undef madvise
#undef fsync
#include "vulkan/vka_pso_saver.h"
#include <stdlib.h>
#include <sys/stat.h>

static void *ask_for_full_save(void *queue) {
    vka_save_request(queue, VKA_SAVE_ALL);
    return NULL;
}

static void *save_after_crash(void *queue) {
    vka_save_queue *q = queue;
    if (vka_save_next(q) == VKA_SAVE_CRASH) atomic_store(&q->crash_saved, 1);
    return NULL;
}

static void test_crash_save(void) {
    vka_save_queue queue = VKA_SAVE_QUEUE_INIT, stuck = VKA_SAVE_QUEUE_INIT;
    queue.changed = plat_sem_create(0);
    stuck.changed = plat_sem_create(0);
    assert(queue.changed && stuck.changed);
    pthread_t saver;
    assert(!pthread_create(&saver, NULL, save_after_crash, &queue));
    assert(vka_save_crash(&queue, 5000));   // returns once the worker has saved
    pthread_join(saver, NULL);
    vka_save_request(&stuck, VKA_SAVE_ALL);
    // A signal can interrupt the thread that owns the queue while a different worker compiles.
    pthread_mutex_lock(&stuck.mutex);
    alarm(2);
    assert(!vka_save_crash(&stuck, 60));   // no worker answers: the crash goes on to its report
    alarm(0);
    pthread_mutex_unlock(&stuck.mutex);
    vka_save_request(&stuck, VKA_SAVE_ALL);
    assert(vka_save_next(&stuck) == VKA_SAVE_CRASH && !stuck.pending);   // it takes the place of a save that was due
    plat_sem_destroy(stuck.changed);
    plat_sem_destroy(queue.changed);
}

static void test_recipe_saves(void) {
    vka_save_queue queue = VKA_SAVE_QUEUE_INIT;
    queue.changed = plat_sem_create(0);
    assert(queue.changed);
    vka_save_request(&queue, VKA_SAVE_RECIPES);
    struct timespec first = queue.due;
    vka_save_request(&queue, VKA_SAVE_RECIPES);
    assert(first.tv_sec == queue.due.tv_sec && first.tv_nsec == queue.due.tv_nsec);
    // No full save and no further frames: the worker must still return the batch.
    assert(vka_save_next(&queue) == VKA_SAVE_RECIPES && !queue.pending);
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    assert(now.tv_sec > first.tv_sec || (now.tv_sec == first.tv_sec && now.tv_nsec >= first.tv_nsec));
    vka_save_request(&queue, VKA_SAVE_RECIPES);
    pthread_t full;
    assert(!pthread_create(&full, NULL, ask_for_full_save, &queue));
    assert(vka_save_next(&queue) == VKA_SAVE_ALL);
    assert(!pthread_join(full, NULL));
    vka_save_request(&queue, VKA_SAVE_ALL);
    vka_save_request(&queue, VKA_SAVE_RECIPES);
    assert(vka_save_next(&queue) == VKA_SAVE_ALL && !queue.pending);
    plat_sem_destroy(queue.changed);
    pthread_mutex_destroy(&queue.mutex);
}

// The periodic save's wait (vka_save_wait_s): a small cache keeps its schedule; a big one in play is never due unless DM_VK_PCACHE_SAVE_BIG_S is over 0
static void test_save_schedule(void) {
    assert(vka_save_wait_s(0, 0, 0, 20, 3, 0, 10) == 20 && vka_save_wait_s(2, 0, 0, 20, 3, 0, 10) == 3);   // small: every 20 s, 3 s after a slow pipeline
    assert(vka_save_wait_s(0, 1, 999, 20, 3, 0, 10) == -1);   // big, default: not even after a long calm (only suspend and the hold save it)
    assert(vka_save_wait_s(2, 1, 999, 20, 3, 0, 10) == -1);   // nor after a slow pipeline
    assert(vka_save_wait_s(0, 1, 5, 20, 3, 300, 10) == -1 && vka_save_wait_s(0, 1, 11, 20, 3, 300, 10) == 300);   // big_s 300: after 10 quiet seconds, every 300 s
    assert(vka_save_wait_s(2, 1, 999, 20, 3, 300, 10) == -1);
}

static void contents(const char *path, const unsigned char *want, size_t n) {
    FILE *f = fopen(path, "rb"); assert(f);
    for (size_t i = 0; i < n; i++) assert(fgetc(f) == want[i]);
    assert(fgetc(f) == EOF); assert(!ferror(f)); fclose(f);
}

static int cancel_after_chunk(void) { return discarded > 0; }

static void test_snapshot_pages(const char *path) {
    unsigned char prior[64];
    memset(prior, 0x15, sizeof prior);
    assert(vka_cache_replace(path, prior, sizeof prior) == 1);
    size_t n = 0;
    const void *old = vka_cache_map(path, &n);
    assert(old && n == sizeof prior && !memcmp(old, prior, n));
    size_t cap = (9u << 20) + 1;
    snapshot = mmap(NULL, cap, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    assert(snapshot != MAP_FAILED);
    memset(snapshot, 0x65, cap);
    assert(vka_cache_publish(path, snapshot, cap, 1, cancel_after_chunk) == 0);
    assert(discarded == (4u << 20) && vka_cache_equal(path, prior, sizeof prior));
    memset(snapshot, 0x65, cap);
    discarded = 0;
    synced = 0;
    assert(vka_cache_publish(path, snapshot, cap, 1, NULL) == 1 && discarded == cap && synced == 1);
    assert(!munmap(snapshot, cap));
    size_t len;
    const unsigned char *new_data = vka_cache_map(path, &len);
    assert(new_data && len == cap);
    for (size_t i = 0; i < cap; i++) assert(new_data[i] == 0x65);
    assert(!memcmp(old, prior, n));
    assert(!munmap((void *)old, n) && !munmap((void *)new_data, cap));
}

int main(void) {
    test_save_schedule();
    test_recipe_saves();
    test_crash_save();
    // A due save leaves the driver's cache alone only when its file is that cache and the driver reports the size it had then (vka_pso.c save_now)
    assert(vka_cache_same_size(1, 1296178461u, 1296178461u));    // a warm start that compiled nothing: Kirby Air Riders' 1.3 GB, not written again
    assert(!vka_cache_same_size(1, 1296178461u, 1296261885u));   // one pipeline compiled: saved
    assert(!vka_cache_same_size(0, 1296178461u, 1296178461u));   // the file is not this cache (not read, another library's, a save that failed)
    assert(!vka_cache_same_size(1, 0, 0));                       // a cold start: no size known, and a failed size query
    assert(!vka_cache_same_size(1, 4096, 0));
    char dir[] = "/tmp/nx-cachefile-XXXXXX"; assert(mkdtemp(dir));
    char path[256], tmp[260], missing[256];
    snprintf(path, sizeof path, "%s/cache", dir);
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    snprintf(missing, sizeof missing, "%s/missing/cache", dir);
    const size_t n = 3 * 65536 + 17;
    unsigned char *data = malloc(n); assert(data);
    for (size_t i = 0; i < n; i++) data[i] = (unsigned char)(i * 37 + i / 251);
    assert(vka_cache_replace(path, data, n) == 1);
    contents(path, data, n);
    // Keep the previous checkpoint on a failed write. Only ENOSPC should pause the import.
    int *faults[] = {&fail_flush, &fail_sync, &fail_close};
    for (int i = 0; i < 3; i++) {
        *faults[i] = EIO; errno = ENOSPC;
        assert(!vka_cache_replace(path, "new", 3) && vka_cache_result(-3) == -3);
        *faults[i] = ENOSPC;
        assert(!vka_cache_replace(path, "new", 3) && vka_cache_result(-3) == -ENOSPC);
        *faults[i] = vka_cache_full = 0;
        contents(path, data, n);
    }
    struct stat before, after; assert(!stat(path, &before));
    // A stale temporary file must remain untouched when there is nothing to publish.
    FILE *f = fopen(tmp, "wb"); assert(f); fputs("sentinel", f); fclose(f);
    assert(vka_cache_replace(path, data, n) == 2);
    assert(!stat(path, &after)); assert(before.st_ino == after.st_ino);
    contents(tmp, (const unsigned char *)"sentinel", 8);
    const size_t offsets[] = {0, 65535, 65536, n / 2, n - 1};
    for (size_t i = 0; i < sizeof offsets / sizeof offsets[0]; i++) {
        data[offsets[i]] ^= 0x80;
        assert(vka_cache_replace(path, data, n) == 1);
        contents(path, data, n);
        assert(vka_cache_replace(path, data, n) == 2);
    }
    assert(vka_cache_replace(path, data, n - 1) == 1); contents(path, data, n - 1);
    assert(vka_cache_replace(path, data, n) == 1); contents(path, data, n);
    assert(vka_cache_replace(path, data, 0) == 1); contents(path, data, 0);
    assert(vka_cache_replace(path, data, 0) == 2);
    size_t len = 1;
    assert(!vka_cache_map(path, &len) && !len);
    test_snapshot_pages(path);
    assert(vka_cache_replace(missing, data, n) == 0);
    // Failed publication leaves the destination intact and removes its temporary file.
    assert(!unlink(path)); assert(!mkdir(path, 0700));
    assert(vka_cache_replace(path, data, n) == 0);
    assert(!stat(path, &after) && S_ISDIR(after.st_mode)); assert(access(tmp, F_OK) != 0);
    assert(!rmdir(path)); assert(!rmdir(dir)); free(data);
    puts("t_android_cachefile: ok");
    return 0;
}

"""The drawing parts step (vka_psoparts.c pt_take): every pair once, and each pair being made is named by the crash record on disk while it is made"""
import pathlib, re, subprocess, tempfile, unittest
from tools.parts import take, whole
INCLUDES = [f'-I{pathlib.Path(__file__).resolve().parents[2] / d}' for d in ('runtime', '.')]   # where the C sources' includes start

SRC = pathlib.Path(__file__).resolve().parents[2] / 'runtime/vulkan/vka_pso.c'
HARNESS = r'''
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
enum { VKPB_MAX = 256, VKPG_CAP_MAX = 8 };
static _Atomic int vka_cache_full;
%s
typedef struct { uint64_t vs, fs; } ptpair;
typedef struct { ptpair p; uint32_t bytes; } ptjob;
%s
static pthread_mutex_t rec_mu = PTHREAD_MUTEX_INITIALIZER; static uint64_t rec[VKPB_MAX]; static int rec_n, writes, bad; static _Atomic int times[5000];
static void vka_pso_prep_begin(const uint64_t *k, int n) {
    usleep(300);   // the storage
    pthread_mutex_lock(&rec_mu); if (n > VKPB_MAX) { bad++; n = VKPB_MAX; } memcpy(rec, k, n * sizeof *k); rec_n = n; writes++; pthread_mutex_unlock(&rec_mu);
}
static int named(uint64_t k) { int r = 0; pthread_mutex_lock(&rec_mu); for (int i = 0; i < rec_n; i++) r |= rec[i] == k; pthread_mutex_unlock(&rec_mu); return r; }
%s
static int stop_at;
static void *work(void *a) {
    pt_group *g = a; int w = atomic_fetch_add(&g->id, 1); unsigned seed = w + 1;
    for (int i; (i = pt_take(g, w)) >= 0;) {
        for (int r = 0; r < 3; r++) { if (!named(g->p[i].p.vs) || !named(g->p[i].p.fs)) __atomic_fetch_add(&bad, 1, __ATOMIC_RELAXED); usleep(rand_r(&seed) %% (i %% 97 ? 30 : 9000)); }   // some take long
        times[(g->p[i].p.vs - 1) / 2]++;
        if (i == stop_at) { pthread_mutex_lock(&g->mu); g->stop = 1; pthread_mutex_unlock(&g->mu); }
    }
    return NULL;
}
int main(int c, char **v) {
    int n = atoi(v[1]), workers = atoi(v[2]); stop_at = atoi(v[3]); ptjob *p = calloc(n, sizeof *p); pthread_t t[8];
    for (int i = 0; i < n; i++) { p[i].p = (ptpair){2 * i + 1, 2 * i + 2}; p[i].bytes = i * 7919u %% 1000; }
    pt_group g = {.p = p, .n = n, .mu = PTHREAD_MUTEX_INITIALIZER, .cv = PTHREAD_COND_INITIALIZER}; for (int i = 0; i < VKPG_CAP_MAX; i++) g.at[i] = -1;
    for (int i = 0; i < workers; i++) pthread_create(&t[i], NULL, work, &g);
    for (int i = 0; i < workers; i++) pthread_join(t[i], NULL);
    int once = 0; for (int i = 0; i < n; i++) if (times[(p[i].p.vs - 1) / 2] == (i < g.next)) once++;   // all up to next once, none after it
    printf("%%d %%d %%d %%d\n", once, g.next, bad, writes);
}
'''


class PartsQueue(unittest.TestCase):
    def test_lost_group_then_one_compile(self):
        """Carry the real on-disk records across two abrupt process exits."""
        src = whole(SRC)
        code = r'''
#include <assert.h>
#include <pthread.h>
#include "vulkan/vka_cachefile.h"
#include "vulkan/vka_psoguard.h"
_Atomic int vka_cache_full;
static char g_pc_path[] = "cache";
static int vka_importing = 1;
static vkpc_log g_crashed;
static void crash_load(void) {}
static int build_exited(void) { return 0; }   // (no compile was running)
static int long_alone(void) { return 1; }
#define VLOG(...) do { printf(__VA_ARGS__); puts(""); fflush(stdout); } while (0)
#define VLOGQ(...)
#define VRED(...)
void spec_end(uint64_t);
void vka_pso_clean_exit(void);
static inline int unf_has(uint64_t);
''' + src[src.index('enum { NHEAVY ='):src.index('void spec_crashed(void) {')] + take(SRC, 'unf_has vka_pso_clean_exit') + r'''
int main(int argc, char **argv) {
    const uint64_t keys[] = {1, 2, 3};
    int pass = atoi(argv[1]);
    unf_load();
    for (int i = 0; i < 3; i++) {
        assert(vka_pso_prep_heavy(keys[i]) == (pass ? 2 : 0));
        assert(vka_pso_prep_skip(keys[i]) == (pass == 2 && i == 1));
    }
    if (!pass) vka_pso_prep_begin(keys, 3);
    else for (int i = 0; i < 3; i++) if (!vka_pso_prep_skip(keys[i])) {
        vka_pso_prep_begin(keys + i, 1);
        if (pass == 1 && i == 1) _exit(0);
        vka_pso_prep_end(keys + i, 1);
    }
    _exit(0);
}
'''
        with tempfile.TemporaryDirectory() as d:
            c = pathlib.Path(d, 't.c')
            c.write_text(code)
            subprocess.run(['clang', '-std=gnu11', '-pthread', *INCLUDES, 't.c', '-o', 't'], cwd=d, check=True)
            logs = [subprocess.check_output(['./t', str(i)], cwd=d, text=True).strip() for i in range(3)]
            self.assertIn('batch=3 busy=0 held=0', logs[1])
            self.assertIn('batch=0 busy=1 held=1', logs[2])
            self.assertFalse(pathlib.Path(d, 'cache.busy').exists())

    def test_each_pair_once_and_named_by_the_record(self):
        src = whole(SRC)
        size = re.search(r'PT_OPEN = .*?, PT_AHEAD = [^,}]*', src).group(0)
        group = re.search(r'^typedef struct \{ ptjob \*p;.*$', src, re.M).group(0)
        larger = re.search(r'^static int pt_larger.*$', src, re.M).group(0)
        take = re.search(r'^static int pt_take\(.*?^}\n', src, re.M | re.S).group(0)
        with tempfile.TemporaryDirectory() as d:
            c, x = pathlib.Path(d, 't.c'), pathlib.Path(d, 't')
            c.write_text(HARNESS % (f'enum {{ {size} }};', larger + '\n' + group, take))
            subprocess.run(['clang', '-std=gnu11', '-O1', '-fsanitize=thread', '-pthread', str(c), '-o', str(x)], check=True)
            for n, workers, stop in ((1, 1, -1), (3, 8, -1), (2000, 1, -1), (2000, 7, -1), (2000, 8, 700)):
                with self.subTest(n=n, workers=workers, stop=stop):
                    once, reached, bad, writes = map(int, subprocess.run([str(x), str(n), str(workers), str(stop)], check=True, capture_output=True, text=True, timeout=120).stdout.split())
                    self.assertEqual((once, bad), (n, 0))
                    self.assertTrue(reached == n if stop < 0 else stop < reached < n)
                    self.assertLessEqual(writes, n // 50 + 1)

    def test_an_empty_store_opens_its_record(self):
        """A store lost while its record says that all is made would never be made again (pt_open_play)"""
        body = re.search(r'^static void pt_open_play\(.*?^}\n', whole(SRC), re.M | re.S).group(0)
        typed = re.search(r'^int vka_pass_typed\(.*?^}\n', (pathlib.Path(__file__).resolve().parents[2] / 'runtime/vulkan/vka_shader.c').read_text(), re.M | re.S).group(0)
        code = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "vulkan/vka_cachefile.h"
_Atomic int vka_cache_full;
enum { TYPED_ASK, TYPED_PASS, TYPED_PLAY };
static int store, same, room = 1; static uint32_t g_pt_n; static int at, of, out;
static int pt_room(void) { return room; }
''' + typed + r'''
static int parts_on(void) { return 1; }
static int pt_open(uint32_t more) { g_pt_n = store > 0 ? store : 0; return store >= 0; }
static int pt_set_same(char *a, size_t n, char *b, size_t m) { *a = *b = 0; return same; }
static void pt_line(char *s) {}
static void pt_progress(uint32_t d, uint32_t n, uint32_t s) { at = d; of = n; out = s; }
#define VRED(...) ((void)0)
#define VLOG(...) ((void)0)
''' + body + r'''
static void is(const char *rec, int st, int sm, int d, int n) {
    remove("r.parts"); if (rec) { FILE *f = fopen("r.parts", "w"); fputs(rec, f); fclose(f); }
    store = st; same = sm; at = of = -1; pt_open_play();
    if (at != d || of != n) fprintf(stderr, "progress %s changed to %d/%d, expected %d/%d\\n", rec ? rec : "absent", at, of, d, n);
    assert(at == d && of == n);
}
int main(void) {
    setenv("DM_VK_IMPORT_PROGRESS", "r", 1);
    assert(vka_pass_typed(TYPED_PASS));   // a new pass, including whole-number textures
    is("1 00 50 50 0\\n", -1, 1, 0, 50); is("1 00 50 50 7\\n", 0, 1, 0, 50);   // no index, or an empty one
    is("1 00 50 50 50\\n", -1, 1, -1, -1);                                    // no room for any: nothing is missing
    is("1 00 20 50 0\\n", -1, 1, -1, -1); is("1 00 0 0 0\\n", -1, 1, -1, -1); is(NULL, -1, 1, -1, -1);   // open already, none wanted, none recorded
    is("1 00 50 50 0\\n", 50, 1, -1, -1); is("1 00 50 50 0\\n", 50, 0, 0, 50); is("1 00 20 50 0\\n", 50, 0, -1, -1); is(NULL, 9, 0, 0, 9);
    // Play must leave a completed pass, with or without skips, alone even before the update check has run.
    is("1 00 50 50 7\\n", 50, 1, -1, -1);
    // A pass checking older settings ran out of space. It kept the older .set until all replacements fit.
    room = 0;
    for (int play = 0; play < 3; play++) is("1 00 50 50 7\\n", 50, 0, -1, -1);
    is("1 00 50 50 0\\n", 50, 0, 0, 50);   // no previous shortage
    room = 1;
    is("1 00 50 50 7\\n", 50, 0, 0, 50);
    assert(!unlink("r.typed"));   // prepared before the second versions for whole-number textures: one step open, what found no room stays counted, an open pass and one over other settings as they are
    is("1 00 50 50 7\\n", 50, 1, 50, 51); assert(out == 7);
    is("1 00 50 51 7\\n", 50, 1, -1, -1); is("1 00 51 51 7\\n", 51, 1, -1, -1);
    assert(!unlink("r.typed")); is(NULL, 9, 1, 9, 10);
    assert(!unlink("r.typed")); is("1 00 20 50 0\\n", 50, 1, -1, -1); is("1 00 50 50 0\\n", 50, 0, 0, 50); is("1 00 50 50 0\\n", 0, 1, 0, 50);
}
'''.replace('\\\\n', '\\n')
        with tempfile.TemporaryDirectory() as d:
            c, x = pathlib.Path(d, 't.c'), pathlib.Path(d, 't')
            c.write_text(code)
            subprocess.run(['clang', '-std=gnu11', '-fsanitize=address,undefined', *INCLUDES, '-I', str(pathlib.Path(__file__).resolve().parents[2] / 'runtime/vulkan'), str(c), '-o', str(x)], check=True)
            subprocess.run([str(x)], check=True, cwd=d)

    def test_only_a_full_disk_leaves_the_note_that_room_helps(self):
        """What the store's own limit leaves out stays out; what the disk had no room for is made later (ComputeProgress.partsRoom reads the note)"""
        src = whole(SRC); body = ''.join(re.search(rf'^static {f}\(.*?(?:^}}|}}[^\n]*)\n', src, re.M | re.S).group(0) for f in ('int pt_full', 'int pt_room', 'int pt_short'))
        code = r'''
#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
struct statvfs { unsigned long f_bavail, f_frsize; };
enum { PT_MB = 4096, PT_FREE_MB = 2048 };
static uint64_t g_pt_end, free_mb, extra_blocks; static int g_pt_fd;
#define VKA_ENV(n, d) (d)
static int fstatvfs(int fd, struct statvfs *v) { v->f_frsize = 4096; v->f_bavail = (free_mb << 8) + extra_blocks; return 0; }
static int vka_cache_replace(const char *p, const void *b, size_t n) { FILE *f = fopen(p, "w"); if (!f) return 0; fwrite(b, 1, n, f); return !fclose(f); }
''' + body + r'''
static int noted(void) { return !access("r.parts.short", F_OK); }
int main(void) {
    setenv("DM_VK_IMPORT_PROGRESS", "r", 1);
    free_mb = 9000; assert(pt_room() && !noted());
    free_mb = 1900; assert(!pt_room()); pt_short(!pt_full()); assert(noted());   // the disk
    free_mb = 2048; extra_blocks = 255; assert(!pt_room());
    free_mb = 2049; extra_blocks = 0; assert(pt_room());
    pt_short(0); assert(!noted());                                            // the next pass begins
    free_mb = 9000; g_pt_end = 4096ull << 20; assert(!pt_room()); pt_short(!pt_full()); assert(!noted());   // the store's own size
}
'''
        with tempfile.TemporaryDirectory() as d:
            c, x = pathlib.Path(d, 't.c'), pathlib.Path(d, 't')
            c.write_text(code)
            subprocess.run(['clang', '-std=gnu11', '-fsanitize=address,undefined', str(c), '-o', str(x)], check=True)
            subprocess.run([str(x)], check=True, cwd=d)
        run = src.split('int nxhost_vk_prepare_parts(', 1)[1]
        self.assertLess(run.index('pt_short(0);'), run.index('if (!pt_room()) {'))
        self.assertLess(run.index('pt_finish()'), run.index('pt_short(!pt_full())'))
        self.assertLess(run.index('pt_short(!pt_full())'), run.index('pt_progress(total, total, full)'))


if __name__ == '__main__':
    unittest.main()

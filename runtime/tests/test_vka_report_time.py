"""Hold full resolution (vka_gputime.c report_ns): the game reads a short GPU time, and still the real time at which a frame was done, from which some games pick their steps per frame."""
import os, pathlib, re, subprocess, tempfile, unittest

SRC = pathlib.Path(os.environ.get('VKA_GPUTIME') or pathlib.Path(__file__).parents[1] / 'vulkan/vka_gputime.c').read_text()
MAIN = r'''
// Mario Kart World's pick: what a frame took beyond its steps adds up (66.7 ms at most), and from one step's length on the next frame does two. Pictures queue up to two steps ahead of
// the screen. -> the game's speed in %, less 1000 when a time ran backwards or a held frame looked long
static double run(const char *what, double (*ms)(int), int pieces, int hold) {
    static uint32_t frame = 100; double now = 1e4, shown = now, acc = 0, steps = 0, longest = 0; int n = 1, bad = 0; uint64_t before = 0; frame += 50; g_hold = hold;
    double t0 = now; const double step = 1000 / 60.;
    for (int i = 0; i < 600; i++) {
        double w = ms(i), from = now; uint64_t first = 0, last = 0; frame++;
        for (int p = 0; p <= pieces; p++) { if (hold == 2) g_hold = (i * 5 + p) % 3 != 0; uint64_t r = report_ns(frame, (uint64_t)((from + 1 + (w - 1) * p / pieces) * 1e6)); if (!p) first = r; if (r < last) bad++; last = r; }
        if (first < before) bad++; before = last;
        double span = (double)(last - first) / 1e6; if (i > 1 && span > longest) longest = span;
        steps += n; double took = (double)last / 1e6 - from; shown = (shown > from + w ? shown : from + w) + n * step; now = from + w > shown - 3 * step ? from + w : shown - 3 * step;
        acc += took - n * step; acc = acc > 66.7 ? 66.7 : acc < -66.7 ? -66.7 : acc; n = acc < 0 ? 1 : (int)(acc / step) + 1 > 2 ? 2 : (int)(acc / step) + 1;
    }
    double speed = 100 * steps * step / (now - t0);
    printf("%s, %d pieces, %s: speed %.0f %%, longest GPU time read %.1f ms, %d times backwards\n", what, pieces, hold == 2 ? "held now and then" : hold ? "held" : "not held", speed, longest, bad); return bad || (hold == 1 && longest > 4.01) ? speed - 1000 : speed;
}
static double steady(int i) { (void)i; return 28; }
static double uneven(int i) { return 24 + (i * 7) % 9; }
static double quick(int i) { (void)i; return 12; }
static double load(int i) { return i % 100 == 50 ? 900 : 28; }
int main(void) {
    static const struct { const char *what; double (*ms)(int); } c[] = {{"28 ms a frame", steady}, {"24 to 32 ms", uneven}, {"12 ms", quick}, {"28 ms and loads", load}};
    int f = 0;
    for (int i = 0; i < 4; i++) for (int p = 1; p < 4; p += 2) { double real = run(c[i].what, c[i].ms, p, 0), held = run(c[i].what, c[i].ms, p, 1), some = run(c[i].what, c[i].ms, p, 2); if (some < 0 || held < real - 3 || held > real + 3) { f++; puts("FAIL: the hold changes the game's speed or its times"); } }
    return f;
}
'''


class ReportTime(unittest.TestCase):
    def test_speed_and_size(self):
        cut = lambda a, b: SRC[SRC.index(a):SRC.index(b, SRC.index(a))]
        body = re.search(r'enum \{ HOLD_PCT.*?\};', SRC).group(0) + '\n' + cut('// What a report shows of its real time t', 'int crash_requested(void) {')
        head = '#include <stdint.h>\n#include <stdio.h>\n#include <pthread.h>\n#include <stdatomic.h>\n#define VKA_ENV(n, d) (d)\nstatic int g_hold;\nstatic int dm_auto_hold(void) { return g_hold ? 3 : 0; }\nstatic int vka_scene_plain(void) { return 0; }\n'
        with tempfile.TemporaryDirectory() as d:
            c = pathlib.Path(d) / 't.c'; c.write_text(head + body + MAIN)
            subprocess.run(['cc', '-Wall', '-Werror', '-o', f'{d}/t', c], check=True)
            r = subprocess.run([f'{d}/t'], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, '\n' + r.stdout)
        if os.environ.get('SHOW'): print(r.stdout)


if __name__ == '__main__':
    unittest.main()

"""The background optimizer takes the waiting pipeline that draws the most first (vka_pso.c opt_take), the oldest among equals, and keeps the list's tail right."""
import pathlib, re, subprocess, tempfile, unittest
from tools.parts import whole

SRC = pathlib.Path(__file__).resolve().parents[2] / 'runtime/vulkan/vka_pso.c'
MAIN = r'''
#include <assert.h>
#include <stdint.h>
#include <stddef.h>
typedef struct { uint32_t drawn; } gval;
typedef struct opt_job { struct opt_job *next; gval *g; } opt_job;
%s
static opt_job *head, **tail = &head;
static void put(opt_job *j) { j->next = NULL; *tail = j; tail = &j->next; }
int main(void) {
    gval g[4] = {{0}, {8}, {100}, {8}}; opt_job j[4]; for (int i = 0; i < 4; i++) { j[i].g = &g[i]; put(&j[i]); }
    assert(opt_take(&head, &tail) == &j[2] && g[1].drawn == 4 && g[2].drawn == 50);
    g[3].drawn += 1000;                                                      // the last one, so the tail moves back
    assert(opt_take(&head, &tail) == &j[3] && tail == &j[1].next);
    put(&j[2]);                                                              // still linked in after the removal
    assert(opt_take(&head, &tail) == &j[2]);
    assert(opt_take(&head, &tail) == &j[1] && opt_take(&head, &tail) == &j[0] && !head && tail == &head);
    g[0].drawn = g[1].drawn = 0; put(&j[0]); put(&j[1]);
    assert(opt_take(&head, &tail) == &j[0]);                                 // nothing drawn: the oldest
    return 0;
}
'''


class OptTake(unittest.TestCase):
    def test_most_drawn_first(self):
        fn = re.search(r'static opt_job \*opt_take\(.*?\n}\n', whole(SRC), re.S).group(0)
        with tempfile.TemporaryDirectory() as d:
            c, exe = pathlib.Path(d, 'a.c'), pathlib.Path(d, 'a')
            c.write_text(MAIN % fn)
            subprocess.run(['cc', '-Wall', '-Werror', '-fsanitize=address,undefined', '-o', exe, c], check=True)
            subprocess.run([exe], check=True)


if __name__ == '__main__':
    unittest.main()

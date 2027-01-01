#define vka_buffer_run(...) 0
int vka_scene_plain(void) { return 0; }
#define gettid() 1
#define vka_device_lost(...) (vka_hang_declared = 1)
#define vka_qtrace(...) ((void)0)
#define vka_floor_done(...) ((void)0)
#define vka_floor_span(...) ((void)0)
#include "vka_query.c"
#include "vka_gputime.c"
#include "vka_exec.c"

uint64_t guest_ns(void) { return 600; }
uint64_t now_ns(void) { return 700; }

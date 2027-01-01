#include "fixture.h"
#include "vka_pso_parts.h"

static char log_line[1024];
#undef VLOG
#define VLOG(...) snprintf(log_line, sizeof log_line, __VA_ARGS__)
static int mappings = 30000;
int plat_maps_count(int *max) { *max = 65530; return mappings; }
static uint64_t available = 4096;
#define mem_avail_mb() available
#define vka_mem_total() (12ull << 30)
#define gettid() 0
#include "vka_prewarm.c"
#include "vka_psoparts.c"
char g_pc_path[1024], g_pw_shared[1100] = "x";
static unsigned progress;
int pass_progress(const char *part, uint32_t done, uint32_t total, uint32_t skipped) {
    assert(!strcmp(part, "parts") && total == 100 && !skipped);
    progress = done;
    return 1;
}
int main(int argc, char **argv) {
    if (argc == 2) {
        setenv("DM_TEMP", ".", 1);
        snprintf(g_pc_path, sizeof g_pc_path, "%s", argv[1]);
        guesses_drop();
        assert(strstr(log_line, "8 files"));
        *log_line = 0;
        guesses_drop();
        assert(!*log_line);
        return 0;
    }

    assert(vka_pso_prep_slots(4) && pt_slots(4, 1) && !*log_line);
    mappings = 32765;
    assert(!pt_slots(4, 0) && !*log_line);   // a worker adjustment is not a final stop
    assert(!pt_slots(4, 1) && strstr(log_line, "phase=parts reason=maps-limit"));
    assert(!vka_pso_prep_slots(4) && strstr(log_line, "phase=compute reason=maps-limit"));
    assert(strstr(log_line, "workerLimit=4 availableMiB=4096 reserveMiB=2048"));
    assert(strstr(log_line, "maps=32765 stopMaps=32765 maxMaps=65530"));
    mappings = -1;
    assert(pt_slots(4, 1));   // only compute requires known counters
    assert(!vka_pso_prep_slots(4) && strstr(log_line, "reason=maps-unknown"));
    available = 0;
    assert(!pt_slots(0, 1) && strstr(log_line, "reason=worker-limit workerLimit=0 availableMiB=?"));
    assert(!vka_pso_prep_slots(4) && strstr(log_line, "reason=memory-unknown workerLimit=4 availableMiB=?"));

    *log_line = 0;
    assert(pt_batch_result(0, 0, 100, 4) == 0 && progress == 96 && !*log_line);
    assert(pt_batch_result(1, 1, 100, 3) == -3 && progress == 96 && !*log_line);
    assert(pt_batch_result(0, 1, 100, 2) == 1 && progress == 98);
    assert(strstr(log_line, "prepare limit: phase=parts reason=allocation"));
}

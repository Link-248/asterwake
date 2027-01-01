#include "fixture.h"
static void *plat_table(const char *name, unsigned long *size) { return NULL; }
#include "hle_nvn.c"
#include "hle_nvnpool.c"

void *nvn_thunk[NVN_NFUNC], *nvn_thunk_fast[NVN_NFUNC];
const char *nvn_names[NVN_NFUNC];
void nvn_unimpl_entry(void) {}
void nvn_big_entry(void) {}
void nvn_prof_entry(void) {}
static void record(void) {}

int main(int argc, char **argv) {
    int count = argc > 1;
    set_number("DM_NVN_COUNT", count);
    for (unsigned i = 0; i < NVN_NFUNC; i++) nvn_names[i] = "";
    nvn_names[0] = "nvnDeviceInitialize";
    nvn_names[1] = "nvnCommandBufferSetLineWidth";
    nvn_names[486] = "nvnCommandBufferPopDebugGroup";
    nvn_names[490] = "nvnCommandBufferInsertDebugMarker";
    assert(!nvn_lookup("missing"));
    void *entries[] = {nvn_unimpl_entry, nvn_big_entry, nvn_prof_entry, nvn_nop, record};
    for (unsigned i = 0; i < NVN_NFUNC; i++) if (*nvn_names[i]) {
        nvn_thunk[i] = &nvn_thunk[i];
        nvn_thunk_fast[i] = &nvn_thunk_fast[i];
        for (unsigned j = 0; j < sizeof entries / sizeof *entries; j++) {
            nvn_slot[i].fn = entries[j];
            void *expected = count ? nvn_thunk[i] :
                (i == 1 && entries[j] == record ? entries[j] : nvn_thunk_fast[i]);
            assert(nvn_lookup(nvn_names[i]) == expected);
        }
    }
}

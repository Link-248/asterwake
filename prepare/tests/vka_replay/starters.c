#include "fixture.h"
#include "vka_pso_parts.h"
#define gettid() 1
_Atomic int vka_cache_full;
char g_pw_path[1100] = "./vk_pipelines-local.keys", g_pc_path[1024] = "./vk_pipelines-local.bin", g_pw_shared[1100] = "./vk_pipelines.keys";
int g_pc_persisted;
#define dm_module_dir() "."
#define vka_mem_total() 8192
#define la_on() 0
#define la_learn(...) ((void)0)
#include "vka_prewarm.c"

static const uint64_t local[] = {7, 4}, pack[] = {3, 4, 5}, other[] = {9, 7}, decoy[] = {11};
static void list(const char *path, const uint64_t *keys, size_t n, int wrong) {
    FILE *f = fopen(path, "wb"); assert(f);
    pwhdr2 header = {"NXVKPW2", sizeof(vka_gkey), (uint32_t)n, vka_pw_layout() + wrong, 0};
    assert(fwrite(&header, sizeof header, 1, f) == 1);
    for (size_t i = 0; i < n; i++) {
        pwrec r = {.kind = VKA_PW_CS, .key = {keys[i]}};
        assert(fwrite(&r, sizeof r, 1, f) == 1);
    }
    assert(!fclose(f));
}
static void gfx_list(const char *path, uint64_t key) {   // one vertex pipeline of the dynamic vertex input mode
    FILE *f = fopen(path, "wb"); assert(f);
    pwhdr2 header = {"NXVKPW2", sizeof(vka_gkey), 1, vka_pw_layout(), 0};
    vka_gkey k; memset(&k, 0, sizeof k); k.samples = 1;
    pwrec r = {.kind = VKA_PW_GFX, .klen = offsetof(vka_gkey, va), .key = {key}};
    assert(fwrite(&header, sizeof header, 1, f) == 1 && fwrite(&r, sizeof r, 1, f) == 1 && fwrite(&k, (r.klen + 7) & ~7u, 1, f) == 1);
    assert(!fclose(f));
}
static uint64_t cs_hash(uint64_t key) { pwrec r = {.kind = VKA_PW_CS, .key = {key}}; return vka_pw_hash(&r, &r); }
static void costs(const char *path, uint64_t a, uint32_t na, uint64_t b, uint32_t nb) {   // two recipes with their session counts
    pw_cost c[2] = {{cs_hash(a), 3, na}, {cs_hash(b), 90, nb}};
    FILE *f = fopen(path, "wb"); assert(f && fwrite("NXVKPRI1", 8, 1, f) == 1 && fwrite(c, sizeof c, 1, f) == 1 && !fclose(f));
}
int main(int argc, char **argv) {
    assert(argc == 2);
    int mode = atoi(argv[1]);  // fresh, local overlap, disabled, incorrect layout, another driver's list of the game, its vertex pipeline of the other vertex input
    // mode (not taken) and of this one (taken, not saved), no DM_TEMP (the folder may hold other games' lists: none taken)
    if (mode != 7) setenv("DM_TEMP", ".", 1); else unsetenv("DM_TEMP");
    V.vin_dyn = mode == 6;
    if (mode == 5 || mode == 6) gfx_list("vk_pipelines-other.keys", 13);
    if (mode == 4 || mode == 7) { list("vk_pipelines-other.keys", other, 2, 0); list("vk_pipelines-other.keys.tmp", decoy, 1, 0); }   // (its 9 made ahead, not saved; a .tmp not read)
    if (mode == 4 || mode == 7) { costs("vk_pipelines-local.bin.priority", 7, 1, 4, 20); costs("vk_pipelines-other.bin.priority", 7, 17, 4, 5); }
    if (mode != 0) list(g_pw_path, local, 2, 0);
    if (mode == 2) set_number("DM_VK_PREWARM_SEED", 0);
    list("vk_prewarm.keys", pack, 3, mode == 3);
    pw_load();
    if (mode == 2 || mode == 3) { assert(g_pw_load_n == 2); return 0; }
    assert(g_pw_load_n == (mode == 0 ? 3 : mode == 4 || mode == 6 ? 5 : 4));
    if (mode == 4 || mode == 7) {   // the other driver's session counts where they are higher; the build times stay this driver's
        pw_entry *seven = pw_slot(cs_hash(7)), *four = pw_slot(cs_hash(4));
        assert(seven->cost.sessions == (mode == 4 ? 17u : 1u) && seven->cost.peak_ms == 3 && four->cost.sessions == 20 && four->cost.peak_ms == 90);
    }
    const pwrec *rr = (pwrec *)g_pw_load;
    assert(rr[0].key[0] == (mode == 0 ? 3 : 7));
    assert(pw_save() == 0);   // speculative records do not replace the user's list
    if (mode == 0) assert(access(g_pw_path, F_OK));
    pwrec used = {.kind = VKA_PW_CS, .key = {3}};
    pw_observe(vka_pw_hash(&used, &used), 0, 1);
    assert(pw_save() == (mode == 0 ? 1 : 3));
    const uint64_t fresh[] = {3}, merged[] = {7, 4, 3};
    list("expected", mode == 0 ? fresh : merged, mode == 0 ? 1 : 3, 0);
    size_t len;
    const void *bytes = vka_cache_map("expected", &len);
    assert(bytes && vka_cache_equal(g_pw_path, bytes, len));
    assert(!munmap((void *)bytes, len));
    return 0;
}

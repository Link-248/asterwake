// Install a fixup against a synthetic main image and observe whether its constructor gate is armed.
#include "extras/hle_uemalloc.c"
#include <assert.h>

static module_t main_module;
module_t *g_mod = &main_module;
int g_nmod = 1;
static int installed;
static void (*obs_cb)(uint64_t *, int);
int gate_obs_present(int id) { return id == OBS_UE_MALLOC; }
void gate_obs_set(int id, void (*fn)(uint64_t *, int)) { assert(id == OBS_UE_MALLOC && fn); obs_cb = fn; installed++; }
int dm_guest_as_contains(uintptr_t a) { return 0; }
int dm_map_source_overlap(uint64_t a, uint64_t n, uint64_t *start, uint64_t *size) { return 0; }

static void *(*sdk_alloc)(size_t, size_t); static void (*sdk_free)(void *, size_t);
static void sdk_set(void *(*a)(size_t, size_t), void (*f)(void *, size_t)) { sdk_alloc = a; sdk_free = f; }
void *guest_sym(const char *name) { assert(!strcmp(name, "_ZN2nn2os32SetMemoryAllocatorForThreadLocalEPFPvmmEPFvS1_mE")); return (void *)sdk_set; }
static void *game_alloc(size_t n, size_t a) { (void)n; (void)a; return NULL; }
static void game_free(void *p, size_t n) { (void)p; (void)n; }

int main(void) {
    // Without the host zone the SDK's thread-local allocator gets the game's own pair
    h_ue_SetTlsAllocator(game_alloc, game_free);
    assert(sdk_alloc == game_alloc && sdk_free == game_free);
    uint64_t words[64] = {0};
    main_module = (module_t){.name="main", .base=(uint8_t *)words, .size=sizeof words, .data_off=32, .ue_malloc_vt=48};
    const unsigned layouts[][2] = {{19, 21}, {22, 26}, {26, 32}};
    for (int i = 0; i < 3; i++) {
        main_module.ue_malloc_slot = layouts[i][0];
        uint64_t end = main_module.ue_malloc_vt + layouts[i][1] * sizeof words[0];
        for (int front = 0; front <= 1; front++) {
            main_module.patch_off = front ? -0x4000 : 0x4000;
            main_module.file_image_len = front ? end : 0;
            main_module.key_page_off = front ? sizeof words : end;
            uint64_t *limit = front ? &main_module.file_image_len : &main_module.key_page_off;
            installed = 0;
            --*limit;
            dm_ue_malloc_install();
            assert(!installed);
            ++*limit;
            main_module.size = end - 1;
            dm_ue_malloc_install();
            assert(!installed);
            main_module.size = sizeof words;
            dm_ue_malloc_install();
            assert(installed == 1);
        }
    }
    // Fixed-location globals in BSS (past file_image_len, before key_page_off): validated and populated at OBS_UE_MALLOC.
    uint64_t vt_end = 48 + 32 * sizeof words[0];
    uint64_t ptr_off = 50 * sizeof words[0], fixed_off = 51 * sizeof words[0], key_off = 56 * sizeof words[0];
    main_module = (module_t){
        .name = "main", .base = (uint8_t *)words, .size = sizeof words,
        .data_off = 32, .patch_off = -0x4000, .file_image_len = vt_end, .key_page_off = key_off,
        .ue_malloc_vt = 48, .ue_malloc_slot = 26,
    };
    const struct { uint64_t ptr, fixed; } bad[] = {
        { 0, fixed_off },               // fixed without ptr
        { 24, 0 },                      // ptr below data_off
        { ptr_off + 4, 0 },             // ptr unaligned
        { key_off - 4, 0 },             // ptr crosses key_page_off
        { key_off, 0 },                 // ptr at key_page_off
        { ptr_off, 24 },                // fixed below data_off
        { ptr_off, fixed_off + 4 },     // fixed unaligned
        { ptr_off, key_off },           // fixed at key_page_off
    };
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        main_module.ue_malloc_ptr = bad[i].ptr;
        main_module.ue_malloc_fixed = bad[i].fixed;
        installed = 0;
        dm_ue_malloc_install();
        assert(!installed);
    }
    main_module.ue_malloc_ptr = ptr_off;
    main_module.ue_malloc_fixed = fixed_off;
    installed = 0; obs_cb = NULL;
    dm_ue_malloc_install();
    assert(installed == 1 && obs_cb != NULL);
    void *obj[2] = {0};
    uint64_t regs[32] = { (uint64_t)(uintptr_t)obj };
    obs_cb(regs, 0);
    assert(obj[0] == (void *)g_vt);
    assert(words[50] == (uint64_t)(uintptr_t)obj);
    assert(words[51] == (uint64_t)(uintptr_t)&words[50]);
    // Subsequent install without fixed pointers must clear the slots and leave previous addresses untouched.
    words[50] = 0x1111; words[51] = 0x2222;
    main_module.ue_malloc_ptr = 0; main_module.ue_malloc_fixed = 0;
    installed = 0;
    dm_ue_malloc_install();
    assert(installed == 1);
    obs_cb(regs, 0);
    assert(words[50] == 0x1111 && words[51] == 0x2222);

    // With it, the host's: memory of the asked alignment (0 = the default) that its own free takes back
    h_ue_SetTlsAllocator(game_alloc, game_free);
    assert(sdk_alloc != game_alloc && sdk_free != game_free);
    const size_t aligns[] = {0, 16, 64, 4096};
    for (int i = 0; i < 4; i++) {
        uint8_t *p = sdk_alloc(0x408, aligns[i]);
        assert(p && !((uintptr_t)p & ((aligns[i] ? aligns[i] : 16) - 1)));
        memset(p, 0xa5, 0x408); sdk_free(p, 0x408);
    }
    sdk_free(NULL, 0);
}

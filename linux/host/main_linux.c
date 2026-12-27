// Entry on Linux: checks the thread slot word (tls_slot.c), applies the Linux
// Turnip/replay defaults (without overriding explicit environment or launcher
// settings), then runs the Vulkan selftest (--vk-selftest [frames]) or the host
// (the arguments dmhost takes: main.c)
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
struct ANativeWindow;
int nxhost_main(int argc, char **argv);
int nxhost_vk_selftest(struct ANativeWindow *w, int frames);
void *nx_tls_slot_app_addr(void);
struct ANativeWindow *nx_linux_window(void);   // front_sdl.c
void nxhost_set_window(struct ANativeWindow *w);
void companion_panel_start(void);   // companion_panel.c

static void nx_linux_apply_defaults(void) {
    // Never overwrite an explicit user, settings.env or launcher value (overwrite=0).
    // Mirrors the general Turnip/replay stack that Android's launcher turns on via
    // profile recommendations; per-game options stay in <title ID>.env.
#ifdef NX_PROFILE_EDITS
    setenv("DM_VK_PROFILE_EDITS", "1", 0);
#endif
    setenv("DM_VK_RAWLOAD", "1", 0);
    setenv("DM_VK_RC_GPU", "1", 0);
    // DM_VK_IMG_PARK stays off: pressure-gate eviction of live GPU render targets
    // produced a solid white frame on Linux Turnip (Adreno 830, Mesa 26.3.1).
    // DM_VK_PUSH_DELTA stays off: marked off until phone-checked in docs/env_switches.tsv
    // (drivers that mishandle incremental push descriptors can corrupt bindings).
    setenv("DM_VK_MESH_PAYLOAD_DIRECT", "1", 0);
    setenv("DM_VK_REPLAY_HOT", "1", 0);
    setenv("DM_VK_FIRST_EDGES_AFTER_UPLOAD", "1", 0);
}

int nx_linux_entry(int argc, char **argv) {
    void **tp; __asm__ volatile("mrs %0, tpidr_el0" : "=r"(tp));
    if ((void *)(tp + 2) != nx_tls_slot_app_addr()) {
        fprintf(stderr, "[RED] thread slot word: tpidr_el0 + 0x10 is %p but nx_tls_slot_app is at %p: another thread-local variable comes first, or the block is aligned above 16\n", (void *)(tp + 2), nx_tls_slot_app_addr());
        return 70;
    }
    if (argc > 1 && !strcmp(argv[1], "--vk-selftest")) {
        int frames = argc > 2 ? atoi(argv[2]) : 60;
        int r = nxhost_vk_selftest(nx_linux_window(), frames);
        fprintf(stderr, "vk selftest: %d\n", r);
        return r;
    }
    nx_linux_apply_defaults();
    struct ANativeWindow *w = nx_linux_window(); if (w) nxhost_set_window(w);
    companion_panel_start();   // the game's companion page on a leased second panel (NX_COMPANION)
    return nxhost_main(argc, argv);
}
#undef main
int main(int argc, char **argv) { return nx_linux_entry(argc, argv); }

// nxoodle: the game's own Oodle (or LZ5) decoder on the phone, for packing on a PC that cannot run it (Windows, Linux x86-64): the DM_OODLE_SERVE tool mode of the host
// (runtime/extras/hle_oodle.c) as an executable for adb shell, pushed beside libnxhost.so as nxreplay is. Run with the rewritten modules' folder:
//   DM_OODLE_SERVE=1 LD_LIBRARY_PATH=. ./nxoodle <modules dir>
// Requests come on stdin and answers go to stdout in split_decoder.py oodle_ask's protocol ({u64 compressed length, u64 raw length} + bytes → {u64 decoded length} + bytes);
// the log stays on stderr. The game's own settings do not matter to its decoder: the modules in the folder and a usual memory layout are enough (settings below).
// The host serves from the guest's main thread before the SDK starts (dm_oodle_serve_maybe exits when stdin ends), so nothing of the game runs
// and no window is needed. tools/oodle_adb.py is the PC side (DM_OODLE_HOST points at it): stdin / stdout are then a TCP socket handed over by toybox nc.
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
int nxhost_main(int argc, char **argv);   // front_android.c: heap tagging off, then the host's main (bound inside libnxhost.so by -Bsymbolic, not to this one)
const char *nxhost_configure(const char *text, const char *title, const char *modules, const char *build);   // generic_profile.c

// The build ID of a rewritten module, from its fixups table; 0 when the folder has no such module
static int build_id(const char *dir, const char *module, char id[33]) {
    char line[1024]; snprintf(line, sizeof line, "%s/%s.fixups.tsv", dir, module);
    FILE *f = fopen(line, "r"); int found = 0;
    while (f && !found && fgets(line, sizeof line, f)) found = sscanf(line, "# BUILD_ID%*[ \t]%32[0-9a-f]", id) == 1;
    if (f) fclose(f);
    return found;
}
static const char *configure(const char *dir) {
    static const char title[] = "0400000000000000", *const order[] = {"main", "subsdk0", "subsdk1", "subsdk2", "subsdk3", "subsdk4", "subsdk5", "subsdk6", "subsdk7", "subsdk8", "subsdk9", "sdk"};
    char modules[128] = "", ids[640] = "", build[660], id[33], text[2048];
    for (size_t i = 0; i < sizeof order / sizeof *order; i++) if (build_id(dir, order[i], id)) {
        snprintf(modules + strlen(modules), sizeof modules - strlen(modules), "%s%s", i ? " " : "", order[i]);
        snprintf(ids + strlen(ids), sizeof ids - strlen(ids), "\t%s=%s", order[i], id);
    }
    snprintf(build, sizeof build, "v0%s", ids);
    snprintf(text, sizeof text, "own\t1\ngraphics\tnvn\ntitle_id\t%s\nprogram_id\t%s\nmodules\t%s\nbuild\tv0\t?%s\n"
             "mem_reserve\t0x270000000\nmem_alias\t0x10000000\nmem_stack\t0x10000000\napp_pool\t0x240000000\nsys_resource\t0\n", title, title, modules, ids);
    return nxhost_configure(text, title, modules, build);
}

gc, char **argv);   // front_android.c: heap tagging off, then the host's main (bound inside libnxhost.so by -Bsymbolic, not to this one)

#include "guest/hle.h"
#include "input/dm_input.h"
#include <pthread.h>
#include <unistd.h>

// DM_CTL=<file> (the launcher sets <app files>/ctl.txt; platform/android/tools/nxctl.sh appends to it): drives a running game from a shell. The host reads the lines appended to the file
// (polled every 100 ms, from the file's end at the start; a file that shrank is read again from its start) and acts on each at once:
//   "key[+key][~hold]" presses as a DM_KEYS step does (hold 0.15 s by default), "shot <path>" saves the next presented frame as a PNG (dm_gfx_shot_at),
//   "env KEY=VALUE" sets a switch read at the time of use (dm_gfx_ctl_env: the renderer reads its switches again at the next frame), "cvarf <main offset> <value>" sets an Unreal
//   float console variable (hle_fpslock.c dm_ctl_cvar_f32; "cvari" an int one), "peek <address> <count>" logs that many floats of guest memory, "memdump <address> <bytes> <path>"
//   saves guest memory to a file, "drag <x0> <y0> <x1> <y1> [seconds=0.3]" moves one finger in a straight line between the two normalized picture points over that time and lifts it
//   (hle_touch.c gesture_sample), "dump" logs what each guest thread waits on and the graphics wait points (crash_dump_now), "fps <n>" sets the frame rate cap while the game runs
//   (0 = the game's own, 15 to 60: hle_fpslock.c dm_fps_target_set), "#…" is ignored.
// The renderer takes "capture <n>", "screenshot [path]", "stats", "switches [group]" and "logs <group> on|off" (dm_gfx_ctl, vka_ctl.c).
#if defined(__ANDROID__)
void dm_gfx_ctl_env(const char *key, const char *val); int dm_gfx_ctl(const char *line);
#endif
static void *ctl_main(void *arg) {
    const char *path = arg; long off = 0; char line[1100];
#if defined(__ANDROID__)
    { FILE *f = fopen(path, "r"); if (f) { if (!fseek(f, 0, SEEK_END)) off = ftell(f); fclose(f); } }
#endif
    for (;;) {
        FILE *f = fopen(path, "r");
        if (f && !fseek(f, 0, SEEK_END) && ftell(f) < off) off = 0;
        if (f && !fseek(f, off, SEEK_SET)) {
            while (fgets(line, sizeof line, f)) {
                size_t n = strlen(line); if (!n || line[n - 1] != '\n') break;   // a line still being written: read it next time
                off += (long)n; line[--n] = 0; if (n && line[n - 1] == '\r') line[--n] = 0;
                if (!n || line[0] == '#') continue;
                if (!strcmp(line, "dump")) { crash_dump_now("DM_CTL dump"); continue; }
                if (!strncmp(line, "shot ", 5)) { dm_gfx_shot_at(1, line + 5); LOG("DM_CTL: screenshot of the next frame → %s", line + 5); continue; }
                if (!strncmp(line, "peek ", 5)) { void dm_ctl_peek(uint64_t a, int n); char *e2; uint64_t a = strtoull(line + 5, &e2, 16); dm_ctl_peek(a, (int)strtol(e2, NULL, 0)); continue; }
                if (!strncmp(line, "poke ", 5)) { void dm_ctl_poke(uint64_t a, const char *w); char *e2; uint64_t a = strtoull(line + 5, &e2, 16); dm_ctl_poke(a, e2); continue; }
                if (!strncmp(line, "memdump ", 8)) { void dm_ctl_memdump(uint64_t a, uint64_t n, const char *path); char *e2, *e3; uint64_t a = strtoull(line + 8, &e2, 16), n = strtoull(e2, &e3, 0);
                                                     while (*e3 == ' ') e3++; dm_ctl_memdump(a, n, e3); continue; }
                if (!strncmp(line, "cvari ", 6)) { void dm_ctl_cvar_i32(uint64_t off, int32_t v); char *e2; uint64_t off = strtoull(line + 6, &e2, 16); dm_ctl_cvar_i32(off, (int32_t)strtol(e2, NULL, 0)); continue; }
                if (!strncmp(line, "fps ", 4)) { void dm_fps_target_set(int t, const char *src); dm_fps_target_set(atoi(line + 4), "DM_CTL fps"); LOG("DM_CTL: fps %d", atoi(line + 4)); continue; }
                if (!strncmp(line, "cvarf ", 6)) { void dm_ctl_cvar_f32(uint64_t off, float v); char *e2; uint64_t off = strtoull(line + 6, &e2, 16); dm_ctl_cvar_f32(off, strtof(e2, NULL)); continue; }
#if defined(__ANDROID__)
                if (!strncmp(line, "env ", 4)) { char *eq = strchr(line + 4, '='); if (eq) { *eq = 0; dm_gfx_ctl_env(line + 4, eq + 1); } continue; }
                if (dm_gfx_ctl(line)) continue;
#endif
                if (!strncmp(line, "env ", 4)) { char *eq = strchr(line + 4, '='); if (eq) { *eq = 0; setenv(line + 4, eq + 1, 1); LOG("DM_CTL: env %s=%s", line + 4, eq + 1); } continue; }
                hid_script_line(line);
            }
        }
        if (f) fclose(f);
        usleep(100000);
    }
    return NULL;
}
void devctl_start(void) {
    const char *e = getenv("DM_CTL"); if (!e || !*e) return;
    pthread_t th; if (!pthread_create(&th, NULL, ctl_main, strdup(e))) { pthread_detach(th); LOGQ(input, "DM_CTL: reading key presses and screenshot requests from %s", e); }
}

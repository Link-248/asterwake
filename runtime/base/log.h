#pragma once
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// A single stdio call keeps the line together and evaluates its arguments before locking stderr.
// Frame statistics can take replay locks while gathering those arguments.
#define LOG(fmt, ...) do { fprintf(stderr, "[dm] " fmt "\n", ##__VA_ARGS__); } while (0)
#define die(...) do { LOG("FATAL " __VA_ARGS__); abort(); } while (0)
// Log groups. LOGQ(g, ...) is a line default play would print (status, statistics, one-time notes): it prints only while group g is on. On Android every group starts
// off, so default play writes none of them; on Linux every group starts on. DM_LOG=<group>[,<group>...] | all | none sets them at start (read again when the
// launcher's environment is set; DM_LOG=all is the log a run wrote before log groups), the ctl.txt line "logs <group|all> on|off" while the game runs
// (runtime/vulkan/vka_ctl.c; it also sets the group's log switches of vka_switches.h). LOG stays for what must always reach the log: errors ([RED], FATAL, CRASH), lines behind their own switch, answers to commands, and the lines
// the launcher reads (tools/log_rules.tsv, LogDigest.java, ExitWatch.java)
#define DM_LOG_GROUPS(X) X(boot) X(hle) X(fs) X(save) X(input) X(audio) X(codec) X(net) X(nvn) X(vk) X(pool) X(tex) X(draw) X(sync) X(mem) X(pso) X(shader) X(present) \
                         X(perf) X(nan) X(dev) X(host) X(launch) X(driver) X(misc)
#define DM_LG_ENUM(g) DM_LG_##g,
enum { DM_LOG_GROUPS(DM_LG_ENUM) DM_LG_N };
#if defined(__ANDROID__)
#define DM_LOG_DEFAULT 0u
#else
#define DM_LOG_DEFAULT ((1u << DM_LG_N) - 1)
#endif
// ponytail: defined (weak) in the header, so every program and host test that includes dm.h shares the one mask without a new source file in each build
__attribute__((weak)) uint32_t dm_log_mask = 1u << 31;   // bit DM_LG_<g>: group g on; bit 31: DM_LOG not read yet
static inline int dm_log_group(const char *s, size_t n) {   // the group named by s[0..n), or -1
#define DM_LG_NAME(g) #g,
    static const char *const names[] = {DM_LOG_GROUPS(DM_LG_NAME)};
#undef DM_LG_NAME
    for (int i = 0; i < DM_LG_N; i++) if (strlen(names[i]) == n && !strncmp(names[i], s, n)) return i;
    return -1;
}
static inline uint32_t dm_log_init(void) {   // reads DM_LOG (again): the new mask
    const char *s = getenv("DM_LOG"); uint32_t m = DM_LOG_DEFAULT;
    if (s && *s) {
        m = 0;
        for (const char *p = s; *p;) {
            size_t n = strcspn(p, ", ");
            int g = n == 3 && !strncmp(p, "all", 3) ? DM_LG_N : n == 4 && !strncmp(p, "none", 4) ? -2 : dm_log_group(p, n);
            if (g == DM_LG_N) m = (1u << DM_LG_N) - 1; else if (g >= 0) m |= 1u << g; else if (g == -1 && n) LOG("[RED] DM_LOG: no log group %.*s", (int)n, p);
            p += n; while (*p == ',' || *p == ' ') p++;
        }
    }
    __atomic_store_n(&dm_log_mask, m, __ATOMIC_RELAXED);
    return m;
}
static inline int dm_log_on(int g) { uint32_t m = __atomic_load_n(&dm_log_mask, __ATOMIC_RELAXED); if (m >> 31) m = dm_log_init(); return m >> g & 1; }
#define LOG_ON(g) dm_log_on(DM_LG_##g)
#define LOGQ(g, ...) do { if (LOG_ON(g)) LOG(__VA_ARGS__); } while (0)

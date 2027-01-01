#pragma once
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *env_shown(const char *key, const char *value) {   // players share logs: no room, address or player name in them
    return !strncmp(key, "DM_COOP", 7) || !strncmp(key, "DM_USER", 7) ? "(not logged)" : value;
}
// Log group "launch" (runtime/base/dm.h "Log groups"; this file does not include dm.h, so the check is its own, with dm.h's rule on Android): the start-up notes below print
// only while DM_LOG names launch or all. Failures and "[nxlaunch] build " (ExitWatch.java) always print
static int launch_log_on(void) {
    const char *s = getenv("DM_LOG");
    for (const char *p = s ? s : ""; *p;) {
        size_t n = strcspn(p, ", ");
        if ((n == 6 && !strncmp(p, "launch", 6)) || (n == 3 && !strncmp(p, "all", 3))) return 1;
        p += n; while (*p == ',' || *p == ' ') p++;
    }
    return 0;
}

static void launch_env(char *kv, char *eq, int log) {
    *eq = 0;
    setenv(kv, eq + 1, 1);
    if (log && launch_log_on()) fprintf(stderr, "[nxlaunch] env %s=%s\n", kv, env_shown(kv, eq + 1));
}

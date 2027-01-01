#include "launch_env.h"
#include "services/hle_account.c"

int main(int argc, char **argv) {
    for (int i = 2; i < argc; i++) {
        char *kv = argv[i], *eq = strchr(kv, '=');
        launch_env(kv, eq, atoi(argv[1]));
        if (!getenv(kv) || strcmp(getenv(kv), eq + 1)) return 1;
    }
    h_acc_Init();
    if (g_nusers != 2 || strcmp(g_users[g_def].name, "PlayerTwo")) return 1;
    // The game already has the default player. Select the only other one.
    Uid excluded[9] = {g_users[g_def].uid}, picked;
    ((uint8_t *)excluded)[0x80] = 1;
    return h_acc_ShowSel(&picked, excluded) != RES_OK || !uid_eq(&picked, &g_users[0].uid);
}

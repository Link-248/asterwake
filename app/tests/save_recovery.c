#define _XOPEN_SOURCE 700
#define _DARWIN_C_SOURCE
#include <stdatomic.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <ftw.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#define LOG(...) (printf(__VA_ARGS__), printf("\n"))
#define LOGQ(g, ...) LOG(__VA_ARGS__)
#define LOG_ON(g) 1
#define MAX_MOUNT 512
#include "base/swap_tree.h"
#include "base/swap_recovery.h"
#include "files/save_commit.h"
int main(int argc, char **argv) {
    (void)argc;
    if (recover_commit_set(argv[1])) LOG("[RED] refused save list");
    else plat_swap_recover(argv[1]);
    return 0;
}

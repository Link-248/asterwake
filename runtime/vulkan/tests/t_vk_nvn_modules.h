// Shader module callbacks run concurrently during part preparation.
// Read the count and the last creator together, including on an error path.
#pragma once
#include <pthread.h>
#include <string.h>

typedef struct { int count; char by[32]; } mod_snapshot_t;
static pthread_mutex_t g_mod_mu = PTHREAD_MUTEX_INITIALIZER;
static mod_snapshot_t g_modules;

static void count_mod(void) {
    char name[sizeof g_modules.by] = "";
    pthread_getname_np(pthread_self(), name, sizeof name);
    if (!strcmp(name, "vk-psopt")) return;
    pthread_mutex_lock(&g_mod_mu);
    g_modules.count++;
    memcpy(g_modules.by, name, sizeof name);
    pthread_mutex_unlock(&g_mod_mu);
}
static mod_snapshot_t mod_snapshot(void) {
    pthread_mutex_lock(&g_mod_mu);
    mod_snapshot_t result = g_modules;
    pthread_mutex_unlock(&g_mod_mu);
    return result;
}

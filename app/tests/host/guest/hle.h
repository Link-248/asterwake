// Account replay has no guest table, event handles or system applets.
#pragma once
#include <pthread.h>
#include <stdatomic.h>
#include "base/log.h"

typedef uint32_t Result;
#define RES_OK 0u
#define RES_FAIL 0x2A2u
#define HLE_FORCE(mangled, why, ret, cname, ...) static ret cname(__VA_ARGS__)
#define HLE_FORCE_BIG HLE_FORCE
#define DM_APPLET(name) ((void)0)
static void hle_signal_system_event(void *event) { (void)event; }

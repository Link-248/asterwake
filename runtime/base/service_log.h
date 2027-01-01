// A failed service call can be an ordinary feature probe. Print the first
// instance per site, then the most recent matching calls if this thread aborts.
#pragma once
#include "dm.h"
#include <stdarg.h>
#include <stdatomic.h>

typedef struct {
    uint32_t result;
    char call[208];
} dm_service_entry;

// Share the history across services and the abort handlers, also in host tests
// that link only a subset of them. Never retain a pointer into guest memory.
typedef struct { unsigned next; dm_service_entry entries[4]; } dm_service_log;
__attribute__((weak)) __thread dm_service_log dm_service_history;

__attribute__((format(printf, 4, 5)))
static inline void dm_service_note(_Atomic unsigned char *seen, int red, uint32_t result, const char *format, ...) {
    dm_service_log *log = &dm_service_history;
    dm_service_entry *e = &log->entries[log->next++ % 4];
    va_list ap;
    va_start(ap, format);
    vsnprintf(e->call, sizeof e->call, format, ap);
    va_end(ap);
    e->result = result;
    if (!atomic_load_explicit(seen, memory_order_relaxed) && !atomic_exchange_explicit(seen, 1, memory_order_relaxed))
        LOG("%s%s result=%#x", red ? "[RED] " : "", e->call, result);
}

#define DM_SERVICE_NOTE(red, result, ...) do { \
    static _Atomic unsigned char logged; \
    dm_service_note(&logged, (red), (result), __VA_ARGS__); \
} while (0)

static inline void dm_log_recent_services(uint32_t result) {
    const dm_service_log *log = &dm_service_history;
    for (unsigned i = 0; i < 4; i++) {
        const dm_service_entry *e = &log->entries[(log->next + i) % 4];
        if (e->call[0] && (!result || result == e->result))
            LOG("recent service call on this thread: %s result=%#x", e->call, e->result);
    }
}

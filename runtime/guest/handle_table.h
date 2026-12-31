// The process handle table. Private to hle_thread.c. Every operation holds G,
// the same lock that registers a wait and removes a thread or an event.
#pragma once
#include "handles.h"

static pthread_mutex_t G = PTHREAD_MUTEX_INITIALIZER;

enum { O_FREE, O_THREAD, O_EVENT_R, O_EVENT_W, O_RESERVED, O_OBJECT };
enum { MAX_H = 4096, H_BASE = 0x1000, H_GENERATION = 1u << 15 };
typedef struct { int type; uint32_t number; void *obj; } handle_t;
static handle_t g_h[MAX_H];

// Horizon uses the low 15 bits for a slot and the next 15 for its identity.
// Keep the original first numbers. Bits 30 (mutex waiters) and 31 are never
// part of a handle. Retire a slot before it could repeat an old number.
static unsigned h_index(uint32_t h) { return (h & (H_GENERATION - 1)) - H_BASE; }
static unsigned h_slot(uint32_t h) {
    unsigned i = h_index(h);
    return i < MAX_H && g_h[i].number == h && g_h[i].type ? i : 0;
}
static uint32_t h_try_new(int type, void *obj) {
    for (unsigned i = 1; i < MAX_H; i++) {
        handle_t *slot = &g_h[i];
        if (slot->type) continue;
        uint32_t number = slot->number ? slot->number + H_GENERATION : H_BASE + i;
        if (number >= (1u << 30)) continue;
        *slot = (handle_t){type, number, obj};
        return number;
    }
    return 0;
}
static uint32_t h_new(int type, void *obj) {
    uint32_t h = h_try_new(type, obj);
    if (!h) die("handle table full");
    return h;
}
// Only a validated slot or a private allocation can be returned to the table.
static void h_free(unsigned i) {
    g_h[i].type = O_FREE;
    g_h[i].obj = NULL;
}

// Remove a live handle. A private slot is invisible to CloseHandle until
// the creating thread publishes its object.
static handle_t h_take(uint32_t h) {
    unsigned i = h_slot(h);
    handle_t slot = g_h[i];
    if (!i || slot.type == O_RESERVED) return (handle_t){0};
    h_free(i);
    return slot;
}

// Only the table's owner includes this implementation. Standalone tests
// of the service transport use the same table without the thread scheduler.
uint32_t dm_handle_publish(dm_object *o) {
    pthread_mutex_lock(&G);
    uint32_t h = h_try_new(O_OBJECT, o);
    pthread_mutex_unlock(&G);
    return h;
}
static dm_object *h_object(uint32_t h, dm_object_kind kind, int take) {
    pthread_mutex_lock(&G);
    unsigned i = h_slot(h);
    dm_object *o = g_h[i].type == O_OBJECT ? g_h[i].obj : NULL;
    if (o && o->kind != kind) o = NULL;
    if (o) {
        if (take) h_free(i);
        else dm_object_retain(o);
    }
    pthread_mutex_unlock(&G);
    return o;
}
void *dm_handle_get(uint32_t h, dm_object_kind kind) { return h_object(h, kind, 0); }
void *dm_handle_take(uint32_t h, dm_object_kind kind) { return h_object(h, kind, 1); }

// The process handle table. Private to hle_thread.c. Every operation holds G,
// the same lock that registers a wait and removes a thread or an event.
#pragma once

enum { O_FREE, O_THREAD, O_EVENT_R, O_EVENT_W, O_RESERVED };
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

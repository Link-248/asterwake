// Kernel objects with owners other than handles, such as an in-flight
// request or a mapping. Embed this header first in the owning object.
#pragma once
#include <stdint.h>
#include <stdatomic.h>

typedef enum { DM_SESSION, DM_TRANSFER_MEMORY, DM_SHARED_MEMORY } dm_object_kind;
typedef struct {
    dm_object_kind kind;
    _Atomic unsigned refs;
    void (*destroy)(void *);
} dm_object;

// The owner cannot release or lend these pages again until the last reference goes away.
typedef struct { dm_object object; uint64_t addr, size; } dm_transfer_memory;

// Services publish read-only views of these pages. Each mapping owns a reference.
typedef struct { dm_object object; uint64_t size; int fd; } dm_shared_memory;

static inline void dm_object_init(dm_object *o, dm_object_kind kind, void (*destroy)(void *)) {
    o->kind = kind;
    atomic_init(&o->refs, 1);
    o->destroy = destroy;
}
static inline void dm_object_retain(dm_object *o) {
    atomic_fetch_add_explicit(&o->refs, 1, memory_order_relaxed);
}
static inline void dm_object_release(void *p) {
    dm_object *o = p;
    if (o && atomic_fetch_sub_explicit(&o->refs, 1, memory_order_acq_rel) == 1) o->destroy(p);
}

// Success transfers one reference to the table. Get gives the caller a
// reference, take removes the handle and hands over its reference instead.
// Always drop the reference outside the lock needed by the destructor.
uint32_t dm_handle_publish(dm_object *o);
void *dm_handle_get(uint32_t h, dm_object_kind kind);
void *dm_handle_take(uint32_t h, dm_object_kind kind);

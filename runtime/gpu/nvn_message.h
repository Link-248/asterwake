#pragma once
#include "base/dm.h"
#include "gpu/nvn_pools.h"

// CPU side of a device message buffer. The shared header is three 32-bit words.
// Begin takes one snapshot of the limit. End discards the cursor, keeping storage.
typedef struct {
    NVNdevice *dev;
    const pool_t *pool;
    int32_t offset;
    uint32_t size;
    uint8_t *base;
    uint32_t cursor, limit;
    uint64_t reserved;
} device_msg_t;
_Static_assert(sizeof(device_msg_t) == 48 && offsetof(device_msg_t, base) == 24, "message buffer fields");

// The deferred message reset borrows a descriptor until submission. Resolve
// into a local copy so another submission can observe a new storage binding.
static inline int resolve_message(p_msg_reset *p, int binding) {
    if (binding && !p->target && !p->bytes && p->deferred <= 1) { p->deferred = 0; return 1; }
    if (!p->deferred) return p->bytes >= 12 && p->target && !(p->target & 3) && p->target <= UINTPTR_MAX - p->bytes;
    if (p->deferred != 1 || !p->target || p->target > UINTPTR_MAX - offsetof(device_msg_t, base) ||
        dm_guest_unmapped((uintptr_t)p->target, offsetof(device_msg_t, base))) return 0;
    device_msg_t b;
    memcpy(&b, (const void *)(uintptr_t)p->target, offsetof(device_msg_t, base));
    if (binding && !b.pool) { *p = (p_msg_reset){0}; return 1; }
    if (b.offset < 0 || (b.offset & 3) || b.size < 12) return 0;
    pool_use(1);
    const pool_t *o = b.pool;
    uint64_t end = (uint64_t)b.offset + b.size;
    int ok = pool_live(o, NULL, NULL) && !(o->flags & NVN_MEMORY_POOL_FLAGS_GPU_NO_ACCESS) && o->mem &&
             end <= o->size && end <= UINTPTR_MAX - (uintptr_t)o->mem && !((uintptr_t)o->mem & 3);
    if (ok) *p = (p_msg_reset){(uintptr_t)o->mem + b.offset, b.size, 0};
    pool_use(0);
    return ok;
}
#ifndef NVN_MESSAGE_API
#define NVN_MESSAGE_API static inline
#endif
NVN_MESSAGE_API int nvn_resolve_message_reset(p_msg_reset *p) { return resolve_message(p, 0); }
NVN_MESSAGE_API int nvn_resolve_message_bind(p_msg_bind *p) {
    return p->stage <= 8 && resolve_message(&p->dst, 1);
}
#undef NVN_MESSAGE_API

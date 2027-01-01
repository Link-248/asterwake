// HID clients linked into the game use these service objects directly.
// The SDK entry points for controller and mouse input live in hle_hid.c.
#pragma once
#include "guest/shared_memory.h"
#include "base/service_log.h"

typedef enum { HID_NONE, HID_MANAGER, HID_APPLET_RESOURCE } hid_kind;
typedef struct {
    hid_kind kind;
    dm_shared_memory *page;
} hid_object;

static void hid_object_close(hid_object *o) {
    dm_object_release(o->page);
}

static Result hid_resource(hid_object *o, uint32_t *copy, hid_object *child) {
    if (o->kind == HID_MANAGER) {    // IHidServer::CreateAppletResource
        if (!o->page) o->page = dm_shared_memory_create(0x40000);
        if (!o->page) return 0xce01u;
        dm_object_retain(&o->page->object);
        *child = (hid_object){.kind = HID_APPLET_RESOURCE, .page = o->page};
    } else {    // IAppletResource::GetSharedMemoryHandle
        dm_object_retain(&o->page->object);
        *copy = dm_handle_publish(&o->page->object);
        if (!*copy) { dm_object_release(o->page); return 0xd201u; }
    }
    return RES_OK;
}

// A directly linked JCMS client passes a copy of its work handle after
// the PID. Only the service can initialize a ring lent read-only by the
// client. There is no live sample producer on this IPC path.
static Result hid_initialize_jcms(uint32_t handle) {
    dm_transfer_memory *t = dm_handle_get(handle, DM_TRANSFER_MEMORY);
    if (!t) {
        DM_SERVICE_NOTE(1, 0xe401u, "hid InitializeJcms(transfer=%#x)", handle);
        return 0xe401u;
    }
    if (t->size == 0x4000) {
        void *ring = (void *)(uintptr_t)t->addr;
        dm_guest_write_prepare(ring, t->size);
        memset(ring, 0, t->size);
        DM_SERVICE_NOTE(0, RES_OK, "hid InitializeJcms(transfer=%#x, size=%#llx, samples=0)", handle, (unsigned long long)t->size);
    } else {
        // Other layouts are unknown. Keep the old empty reply and leave their bytes alone.
        DM_SERVICE_NOTE(1, RES_OK, "hid InitializeJcms(transfer=%#x, unknown size=%#llx)", handle, (unsigned long long)t->size);
    }
    dm_object_release(t);
    return RES_OK;
}

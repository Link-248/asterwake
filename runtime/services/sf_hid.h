// HID clients linked into the game use these service objects directly.
// The SDK entry points for controller and mouse input live in hle_hid.c.
#pragma once
#include "guest/shared_memory.h"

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

// irs, the infrared camera of the right Joy-Con, for games that link the camera's client themselves. The host has no such camera: the client gets the status page a console
// without one shows, and every other command succeeds with zeroed output
#pragma once
#include "guest/shared_memory.h"

enum { IRS_CAMERAS = 9, IRS_CAMERA_SIZE = 0xe30, IRS_PAGE_SIZE = 0x8000, IRS_UNCONNECTED = 2 };   // players 1 to 8 and handheld; the applet table follows at +0x7fb0
static Result irs_answer(unsigned cmd, uint32_t *copy) {
    if (cmd != 304) return RES_OK;   // GetIrsensorSharedMemoryHandle; the SDK's client aborts when a processor's configuration (307) fails
    static dm_shared_memory *page;   // one for all clients, kept (under g_sf_mu)
    if (!page) {
        dm_shared_memory *made = dm_shared_memory_create(IRS_PAGE_SIZE);
        if (!made) return 0xce01u;
        const uint32_t status = IRS_UNCONNECTED;
        for (int i = 0; i < IRS_CAMERAS; i++) if (pwrite(made->fd, &status, sizeof status, i * IRS_CAMERA_SIZE) != sizeof status) { dm_object_release(made); return 0xce01u; }
        page = made;
    }
    dm_object_retain(&page->object);
    *copy = dm_handle_publish(&page->object);
    if (!*copy) { dm_object_release(page); return 0xd201u; }
    return RES_OK;
}

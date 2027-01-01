#pragma once

static inline void probe_guest_maps(int placed, int x_fd, int x_ahb) {
    // Background give-backs (DM_VK_UNPLACE_ASYNC, vka_mem.c) run only on the exported alias: with them asked for, the alias goes ahead of a driver's placed maps when it
    // works. On placed maps every give-back ran on the frame (Turnip c5ef4bd: 19 s of long frames in a 12-minute Ocarina route, against 0.4 s on the alias)
    if (placed && V.placed && VKA_ENV("DM_VK_UNPLACE_ASYNC", V.driver_id == VK_DRIVER_ID_MESA_TURNIP) && x_fd && vka_fd_enabled()) {
        char why[160]; V.fd_alias = vka_fd_probe(&vk, V.pd, V.dev, V.qf, &V.memp, V.bda | V.ray << 1, VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT, why, sizeof why);
        VLOGQ(dev, "exported guest memory alias: %s (%s), ahead of placed maps for background give-backs", V.fd_alias ? "on" : "unavailable", why);
        // Placed maps stay on beside it for the memory behind virtual pools, which sparse buffers bind (vka_mem.c place_exported): exported memory is not bound to them
        if (V.fd_alias && !V.sparse_geom) V.placed = V.placed_range = V.unmap_reserve = 0;
    }
    // An advertised placed-map feature can still refuse the guest pools' remaps (vka_remap_probe.h): then the tested exported-memory alias, if it works
    if (placed && V.placed) {
        char why[512]; V.placed = vka_guest_remap_probe(&vk, V.dev, V.guest_type, V.bda, V.placed_align, why, sizeof why);
        VLOGQ(dev, "guest placed memory: %s", why);
        if (!V.placed) {
            V.placed_range = V.unmap_reserve = 0;
            if (!V.fd_alias && vka_fd_enabled()) { V.fd_alias = vka_alias_probe(&vk, V.pd, V.dev, V.qf, &V.memp, V.bda | V.ray << 1, x_fd, x_ahb, why, sizeof why); VLOG("exported guest memory alias: %s (%s)", V.fd_alias ? "on" : "unavailable", why); }
        }
    }
}

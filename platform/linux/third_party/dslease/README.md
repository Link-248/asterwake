# dslease

A small C library for a second panel that the compositor leases out instead of showing itself: the Wayland DRM lease
(`wp_drm_lease_device_v1`), the panel's mode, CRTC and plane, double-buffered atomic flips of a CPU picture turned for the
panel's orientation, and the panel's touchscreen read from its evdev device. The aarch64 Linux host uses it for the
companion page on the AYN Thor's bottom panel in Armada's Game Mode (`platform/linux/README.md`, "Second screen").

This folder is the library's tree at its commit `7284aa0` (only its `.gitignore` differs). It is MIT (`LICENSE`). Its sources are ported from
other permissively licensed projects (Monado, kmscube, Mesa, wlroots, SDL, SDL_gfx, libevdev, David Rheinsberg's DRM
how-to, vkcube); each function names what it was taken from, and their notices are in `LICENSES/`.

| | |
|---|---|
| `include/dslease.h` | the interface |
| `src/dsl_lease.c` | the lease from the compositor |
| `src/dsl_kms.c` | the panel: mode, buffers, flips |
| `src/dsl_rotate.c` | turning a picture for the panel's orientation |
| `src/dsl_touch.c`, `src/dsl_touch_thread.c` | the touchscreen |
| `src/dsl_vulkan.c`, `include/dslease_vulkan.h` | a Vulkan display surface on a lease (not used by the host) |
| `protocol/` | the drm-lease-v1 protocol: the XML and the two files wayland-scanner makes from it |
| `tests/` | `rotate_test`, `touch_test` and `revoke_test` need no hardware; `panel_test` and `vulkan_test` need a leased panel |

## Build and test

It needs libdrm and libwayland-client with their headers, and pkg-config.

    make check          # rotate_test, vulkan_test, touch_test, revoke_test

`prepare/tests/test_linux_dslease.py` builds and runs the three tests that need neither hardware nor Vulkan headers.

## The Wayland protocol files

`protocol/drm-lease-v1.xml` is wayland-protocols' `staging/drm-lease/drm-lease-v1.xml` (MIT, its notice is in the file).
`drm-lease-v1-client-protocol.h` and `drm-lease-v1-protocol.c` are what wayland-scanner makes from it. To make all three
again from the installed wayland-protocols (they need `wayland-scanner` and the `wayland-protocols` package):

    make protocol

which runs

    cp $(pkg-config --variable=pkgdatadir wayland-protocols)/staging/drm-lease/drm-lease-v1.xml protocol/drm-lease-v1.xml
    wayland-scanner client-header protocol/drm-lease-v1.xml protocol/drm-lease-v1-client-protocol.h
    wayland-scanner private-code protocol/drm-lease-v1.xml protocol/drm-lease-v1-protocol.c

// NVN2 acceleration structures: the descriptors a game hands to the build calls, and the records the calls leave in a command list. The layouts are nxnative 319ec4b's
// (nvn_accel.h, MIT), which read them out of the SDK's public entry points. The packed 64-byte instance is Vulkan's VkAccelerationStructureInstanceKHR.
// The descriptors are the game's CPU memory and are read when the list is submitted, not when it is recorded (vka_accel.c vka_as_note).
#pragma once
#include <stddef.h>
#include <stdint.h>

enum { NVN_AS_TRIANGLES = 1, NVN_AS_AABBS = 2, NVN_AS_INSTANCES = 3 };
enum { NVN_AS_ALLOW_UPDATE = 1 };   // build flags 0 to 4 are Vulkan's; 5 (NVIDIA's own) asks for nothing here
typedef struct {
    uint32_t type, _pad;
    union {
        struct { uint64_t vertices; uint32_t vertex_count, vertex_format, vertex_stride, _pad; uint64_t indices; uint32_t index_count, index_type, primitive_offset, flags; uint64_t transform; } triangles;
        struct { uint64_t boxes; uint32_t count, stride, flags; uint8_t _pad[36]; } aabbs;
        struct { uint64_t address; uint32_t count; uint8_t _pad[44]; } instances;
    };
} nvn_as_geometry;
typedef struct {
    uint32_t flags, operation;   // operation: 0 build, 1 update
    const nvn_as_geometry *geometries;
    uint32_t count, _pad;
    uint64_t source, destination, destination_size, scratch, scratch_size;
} nvn_as_build;
typedef struct { uint32_t type, _pad; uint64_t address; } nvn_as_post;   // type 0: the size after compaction, 64 bits for each build
typedef struct { uint64_t count; const nvn_as_build *builds; uint64_t post_count; const nvn_as_post *post; } p_as_build;
typedef struct { uint64_t source, destination; } p_as_copy;
_Static_assert(sizeof(nvn_as_geometry) == 64 && sizeof(nvn_as_build) == 64 && sizeof(nvn_as_post) == 16, "NVN2 structure descriptors");
_Static_assert(offsetof(nvn_as_build, geometries) == 8 && offsetof(nvn_as_build, count) == 0x10 && offsetof(nvn_as_build, source) == 0x18 && offsetof(nvn_as_build, scratch) == 0x30, "NVN2 build offsets");
_Static_assert(offsetof(nvn_as_geometry, triangles.indices) == 0x20 && offsetof(nvn_as_geometry, triangles.flags) == 0x34 && offsetof(nvn_as_geometry, triangles.transform) == 0x38, "NVN2 triangle offsets");

int vka_ray_on(void);   // the device traces rays and the setting asks for them (DM_VK_RAY): fixed for the process
uint64_t vka_as_size(const nvn_as_build *b);   // the game memory a structure takes: what its shaders read of it (vka_accel.c)

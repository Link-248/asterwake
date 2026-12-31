// Ray tracing (DM_VK_RAY; vka_accel.c): structures built by the game's calls from vertices, indices, a transform and instances of every kind used here, then rays traced through them by a
// translated console program (test_dmsh_ampere_ttu.py trace(), which writes t_vk_rays_spv.h). Alone in its process: t_vk_nvn rays
#if __has_include("t_vk_rays_spv.h")
#include "t_vk_rays_spv.h"
#include "gpu/nvn_accel.h"
enum { R_VTX = O_BUF, R_IDX = O_BUF + 4 * K, R_INST = O_BUF + 8 * K, R_POST = O_BUF + 12 * K, R_IO = O_BUF + 16 * K, R_AS = O_BUF + M };
static vka_shader *ray_program_shader(void) {
    static uint8_t L[1 << 18]; static vka_shlib lib; char err[200]; dmsh_vk_header *h = (void *)L; size_t eo = sizeof *h, bo = eo + sizeof(dmsh_vk_entry), mo = bo + 4 * sizeof(dmsh_vk_bind), blo = (mo + sizeof(dmsh_vk_module) + 15) & ~(size_t)15, n = sizeof spv_ray;
    CHECK(blo + n <= sizeof L); const uint64_t key = 0x7e58000000000001ull;
    *(dmsh_vk_entry *)(L + eo) = (dmsh_vk_entry){.key = key, .stage = 5, .bind_count = 4, .mod_count = 1};
    const dmsh_vk_bind b[4] = {{.kind = DMSH_VK_KIND_SUPPORT, .desc = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, .binding = 0, .count = 1, .soff = 0xFFFF}, {.kind = DMSH_VK_KIND_DRVCB, .desc = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, .binding = 1, .count = 1, .soff = 0xFFFF},
        {.kind = DMSH_VK_KIND_SBUF, .desc = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .binding = 2, .count = 1, .flags = DMSH_VK_BF_RW, .soff = 0xFFFF}, {.kind = DMSH_VK_KIND_GMEM_MAP, .desc = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .binding = 3, .count = 1, .soff = 0xFFFF}};
    memcpy(L + bo, b, sizeof b); *(dmsh_vk_module *)(L + mo) = (dmsh_vk_module){0, n, n, DMSH_VK_MOD_BASE, DMSH_VK_CODEC_RAW, 0}; memcpy(L + blo, spv_ray, n);
    h->magic = DMSH_VK_LIB_MAGIC; h->version = DMSH_VK_LIB_VERSION; memcpy(h->shaders, DM_SHADERS_VERSION, strlen(DM_SHADERS_VERSION)); memcpy(h->game, "rays", 4); memcpy(h->inputs, "rays", 4); memcpy(h->abi, "rays", 4);
    h->entry_count = 1; h->entry_off = eo; h->bind_count = 4; h->bind_off = bo; h->mod_count = 1; h->mod_off = mo; h->blob_off = blo; h->blob_size = n;
    if (!vka_shlib_check(&lib, L, blo + n, DM_SHADERS_VERSION, NULL, NULL, err, sizeof err)) { printf("library: %s\n", err); CHECK(0); }
    vka_shader *sh = vka_shader_make(&lib, key); CHECK(sh); return sh;
}
static NVNprogram *ray_program(void) {
    static prog_t p; vka_progsh s; memset(&s, 0, sizeof s); s.sh[5] = ray_program_shader();
    p.magic = MAGIC('P', 'R', 'O', 'G'); p.nstage = 1; p.serial = nvn_new_serial(); vka_prog_put(p.serial, &s); return (NVNprogram *)&p;
}
typedef struct { uint32_t hit[4], inst[2], more[2], hit2[4], inst2[2], more2[2]; float corner[9]; uint32_t _a[7]; uint32_t flags[4]; float from[3], tmin, dir[3], tmax; uint32_t state[4]; float tmax2; uint32_t _b; uint64_t tri; uint8_t _c[0x30]; } ray_io;
_Static_assert(offsetof(ray_io, flags) == 0x80 && offsetof(ray_io, tmax2) == 0xc0 && offsetof(ray_io, tri) == 0xc8 && sizeof(ray_io) == 256, "the program's buffer");
static ray_io *ray(uint64_t as, uint32_t mask, float x, float y, float z, float tmax) {   // traced at the next submit: down -z; both kinds of triangles as the program finds them
    static int k; ray_io *r = (ray_io *)(base + R_IO) + k++ % 64; static NVNprogram *p; if (!p) p = ray_program();
    memset(r, 0x5a, sizeof *r); *r = (ray_io){.flags = {mask << 24}, .from = {x, y, z}, .dir = {0, 0, -1}, .tmax = tmax, .state = {0, 1 << 16}, .tmax2 = tmax, .tri = r->tri};
    r->tri = (uintptr_t)(base + R_VTX);   // (any memory: only the corner check reads what comes of it)
    void (*bind)(NVNcommandBuffer *, int, int, uint64_t) = proc("nvnCommandBufferBindAccelerationStructure");
    P(nvnCommandBufferBindProgram)(&cmd, p, NVN_SHADER_STAGE_COMPUTE_BIT); P(nvnCommandBufferBindStorageBuffer)(&cmd, NVN_SHADER_STAGE_COMPUTE, 0, (uintptr_t)r, sizeof *r); bind(&cmd, NVN_SHADER_STAGE_COMPUTE, 0, as);
    P(nvnCommandBufferDispatchCompute)(&cmd, 1, 1, 1); return r;
}
static float fl(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }
static int miss(const uint32_t *hit) { return hit[3] == 0xe0000000u; }
static void ray_is(const char *what, const ray_io *r, float t, uint32_t prim, uint32_t inst) {
    T(!miss(r->hit) && near(fl(r->hit[1]), t, 1e-3f) && r->hit[0] == prim && r->inst[1] == inst + 1, "ray, %s: distance %g, triangle %#x, instance %d, last word %#x; expected %g, %#x, %u", what, fl(r->hit[1]), r->hit[0], (int)r->inst[1] - 1, r->hit[3], t, prim, inst);
}
static void ray_misses(const char *what, const ray_io *r) { T(miss(r->hit), "ray, %s: a hit at %g (triangle %#x) where nothing is", what, fl(r->hit[1]), r->hit[0]); }
static void g_rays(void) {
    if (!vka_ray_on()) { vka_shader *sh = ray_program_shader(); T(!vka_shader_module(sh, DMSH_VK_MOD_BASE), "a program that traces rays is given to a device without them");
        printf("LIMIT rays: the driver traces none, or DM_VK_RAY is off\n"); g_limits++; return; }
    void (*sizes)(const NVNdevice *, const nvn_as_build *, uint64_t *, uint64_t *, uint64_t *) = proc("nvnDeviceCalculateAccelerationStructureMemoryRequirements");
    void (*build)(NVNcommandBuffer *, uint64_t, const nvn_as_build *, uint64_t, const nvn_as_post *) = proc("nvnCommandBufferBuildAccelerationStructures"); void (*copy)(NVNcommandBuffer *, uint64_t, uint64_t) = proc("nvnCommandBufferCompactAccelerationStructure");
    // Structure 0: geometry 0 a square at z = 0 of two indexed triangles, geometry 1 one half-float triangle moved to x + 5 and z + 1 by a transform. Structure 1 is a square at z = 2 that lets rays decide
    static const float V0[4][3] = {{-1, -1, 0}, {1, -1, 0}, {-1, 1, 0}, {1, 1, 0}}, MOVE[12] = {1, 0, 0, 5, 0, 1, 0, 0, 0, 0, 1, 1}; static const uint16_t I0[6] = {0, 1, 2, 2, 1, 3}, V1[3][4] = {{0xbc00, 0xbc00, 0, 0x3c00}, {0x3c00, 0xbc00, 0, 0x3c00}, {0xbc00, 0x3c00, 0, 0x3c00}};
    static const float V2[6][3] = {{-1, -1, 2}, {1, -1, 2}, {-1, 1, 2}, {-1, 1, 2}, {1, -1, 2}, {1, 1, 2}};
    uint8_t *v = base + R_VTX; memcpy(v, V0, sizeof V0); memcpy(v + 0x100, V1, sizeof V1); memcpy(v + 0x200, V2, sizeof V2); memcpy(v + 0x300, MOVE, sizeof MOVE); memcpy(base + R_IDX, I0, sizeof I0); memset(base + R_AS, 0, M);
    nvn_as_geometry g0[2] = {{.type = NVN_AS_TRIANGLES, .triangles = {.vertices = (uintptr_t)v, .vertex_count = 4, .vertex_format = NVN_FORMAT_RGB32F, .vertex_stride = 12, .indices = (uintptr_t)(base + R_IDX), .index_count = 6, .index_type = 1, .flags = 1}},
                             {.type = NVN_AS_TRIANGLES, .triangles = {.vertices = (uintptr_t)(v + 0x100), .vertex_count = 3, .vertex_format = NVN_FORMAT_RGBA16F, .vertex_stride = 8, .flags = 1, .transform = (uintptr_t)(v + 0x300)}}},
                    g1 = {.type = NVN_AS_TRIANGLES, .triangles = {.vertices = (uintptr_t)(v + 0x200), .vertex_count = 6, .vertex_format = NVN_FORMAT_RGB32F, .vertex_stride = 12}},
                    gi = {.type = NVN_AS_INSTANCES, .instances = {.address = (uintptr_t)(base + R_INST), .count = 4}};
    nvn_as_build b[3] = {{.flags = 1, .geometries = g0, .count = 2}, {.geometries = &g1, .count = 1}, {.geometries = &gi, .count = 1}}; uint64_t at = (uintptr_t)(base + R_AS), size[3] = {0};
    for (int i = 0; i < 3; i++) { uint64_t s1, s2; sizes(&dev, &b[i], &size[i], &s1, &s2); b[i].destination = b[i].source = at; b[i].destination_size = size[i]; at += (size[i] + 0xffff) & ~0xffffull; }
    const uint64_t scene = b[2].destination, nobody = at, other = at + 0x10000;
    // Instances: 0 structure 0 as it stands, 1 structure 0 at x + 10 under mask 2 alone, 2 a structure nobody built, 3 structure 1 at y + 10
    struct { float m[12]; uint32_t id_mask, sbt_flags; uint64_t as; } *in = (void *)(base + R_INST); const float at_x[4] = {0, 10, 20, 0}, at_y[4] = {0, 0, 0, 10}; const uint64_t whose[4] = {b[0].destination, b[0].destination, nobody, b[1].destination};
    for (int i = 0; i < 4; i++) { memset(&in[i], 0, sizeof in[i]); in[i].m[0] = in[i].m[5] = in[i].m[10] = 1; in[i].m[3] = at_x[i]; in[i].m[7] = at_y[i]; in[i].id_mask = 100u + (uint32_t)i | (i == 1 ? 2u : 1u) << 24; in[i].as = whose[i]; }
    uint64_t *post = (uint64_t *)(base + R_POST); memset(post, 0, 64); const nvn_as_post ask = {0, 0, (uintptr_t)post};
    nvn_as_build empty = {.destination = other + 0x10000, .destination_size = 0x1000}; begin(); build(&cmd, 1, &empty, 0, NULL); submit();   // before any triangle: nothing to index yet
    begin(); build(&cmd, 3, b, 1, &ask); barrier();   // all in one call: the instances name the structures before them
    ray_io *a = ray(scene, 1, -0.5f, -0.25f, 5, 100), *c = ray(scene, 1, 0.5f, 0.75f, 5, 100), *off = ray(scene, 1, 3, 3, 5, 100), *second = ray(scene, 1, 4.25f, -0.5f, 5, 100), *masked = ray(scene, 1, 9.5f, -0.5f, 5, 100), *moved = ray(scene, 3, 9.5f, -0.5f, 5, 100);
    ray_io *gone = ray(scene, 1, 19.5f, -0.5f, 5, 100), *near_ = ray(scene, 1, -0.5f, -0.5f, 5, 4), *none = ray(nobody, 1, -0.5f, -0.5f, 5, 100), *ask1 = ray(scene, 1, -0.5f, 9.5f, 5, 100), *ask2 = ray(scene, 1, -0.5f, 9.5f, 5, 100), *part = ray(b[0].destination, 1, -0.5f, -0.5f, 5, 100);
    ask1->tmax2 = 3;   // the game's shader takes the triangle: the ray ends there
    const uint8_t *lay = base + R_AS; a->tri = 0;   // (the handle is written below, once the structure says where its triangles are)
    submit();
    ray_is("a square's first triangle", a, 5, 0, 0); T(near(fl(a->hit[2] & 0x7fffffff), 0.25f, 1e-3f) && near(fl(a->hit[3]), 0.375f, 1e-3f), "ray: the place in the triangle is %g, %g, expected 0.25, 0.375", fl(a->hit[2] & 0x7fffffff), fl(a->hit[3])); T(!(a->hit[2] >> 31), "ray: a front face is reported as a back face");
    ray_is("a square's second triangle", c, 5, 1, 0); ray_misses("beside everything", off); ray_is("the second geometry, moved by its transform", second, 4, 1u << 29 | 1u << 24, 0);
    ray_misses("an instance under another mask", masked); ray_is("an instance under its mask", moved, 5, 0, 1); ray_misses("an instance of a structure nobody built", gone); ray_misses("ending before the square", near_); ray_misses("a structure nobody built", none); ray_misses("triangles without an instance", part);
    T(ask1->hit[1] >> 31 && near(fl(ask1->hit[1] & 0x7fffffff), 3, 1e-3f) && ask1->more[1] == 1 && ask1->inst[1] == 4, "ray, a triangle that asks: distance %g, asks %u, more %u, instance %d", fl(ask1->hit[1] & 0x7fffffff), ask1->hit[1] >> 31, ask1->more[1], (int)ask1->inst[1] - 1);
    T(!miss(ask1->hit2) && near(fl(ask1->hit2[1]), 3, 1e-3f) && !ask1->more2[1], "ray, a triangle taken: %g, last word %#x, more %u", fl(ask1->hit2[1]), ask1->hit2[3], ask1->more2[1]); T(ask2->hit[1] >> 31 && miss(ask2->hit2), "ray, a triangle refused: it is a hit at %g all the same", fl(ask2->hit2[1]));
    for (int i = 0; i < 3; i++) T(post[i] == size[i], "structure %d reports %llu bytes after compaction, expected %llu", i, (unsigned long long)post[i], (unsigned long long)size[i]);
    // A triangle's corners by its handle (triangle 1 of block 0), and rays through a copy, whose source is overwritten
    uint64_t blocks; memcpy(&blocks, lay + 0x10, 8); begin(); copy(&cmd, scene, other); barrier(); P(nvnCommandBufferClearBuffer)(&cmd, scene, size[2], 0); barrier(); ray_io *corner = ray(other, 1, -0.5f, -0.25f, 5, 100); corner->tri = b[0].destination + blocks | 1ull << 53; submit();
    ray_is("a copied structure", corner, 5, 0, 0); static const float C1[9] = {-1, 1, 0, 1, -1, 0, 1, 1, 0}; T(!memcmp(corner->corner, C1, sizeof C1), "a triangle's corners: %g %g %g, %g %g %g, %g %g %g", corner->corner[0], corner->corner[1], corner->corner[2], corner->corner[3], corner->corner[4], corner->corner[5], corner->corner[6], corner->corner[7], corner->corner[8]);
    // Moved by an update, every frame for a while: the descriptors are the game's stack, changed as soon as the list is submitted
    for (int i = 0; i < 200; i++) {
        for (int k = 0; k < 4; k++) ((float *)v)[3 * k + 2] = 0.01f * (float)i;
        nvn_as_build u[2] = {b[0], b[2]}; u[0].operation = 1; begin(); build(&cmd, 2, u, 0, NULL); barrier(); ray_io *r = ray(scene, 1, -0.5f, -0.25f, 5, 100); submit(); memset(u, 0xff, sizeof u);
        if (!near(fl(r->hit[1]), 5 - 0.01f * (float)i, 1e-3f) || miss(r->hit)) { T(0, "a structure moved %d times: the ray ends at %g, expected %g", i, fl(r->hit[1]), 5 - 0.01f * (float)i); break; }
    }
    // An update whose geometries hold other numbers of triangles, the same in all; and two builds of one call at one place, where the later one stands (its square is at z = 2)
    const nvn_as_geometry turned[2] = {g0[1], g0[0]}; nvn_as_build u[2] = {b[0], b[2]}; u[0].operation = 1; u[0].geometries = turned; begin(); build(&cmd, 2, u, 0, NULL); barrier(); ray_io *turn = ray(scene, 1, -0.5f, -0.25f, 5, 100); submit();
    T(!miss(turn->hit) && near(fl(turn->hit[1]), 3.01f, 1e-3f), "an update with its geometries changed over: the ray ends at %g, expected 3.01", fl(turn->hit[1]));
    nvn_as_geometry solid = g1; solid.triangles.flags = 1; nvn_as_build twice[3] = {b[0], b[1], b[2]}; twice[1].geometries = &solid; twice[1].destination = twice[1].source = b[0].destination; begin(); build(&cmd, 3, twice, 0, NULL); barrier(); ray_io *later = ray(scene, 1, -0.5f, -0.25f, 5, 100); submit();
    ray_is("two builds at one place", later, 3, 0, 0);
    begin(); P(nvnCommandBufferClearBuffer)(&cmd, scene, size[2], 0); barrier(); ray_io *wiped = ray(scene, 1, -0.5f, -0.25f, 5, 100); submit(); ray_misses("a structure overwritten with zeros", wiped);
}
#else
static void g_rays(void) { printf("LIMIT rays: built without the console program (test_dmsh_ampere_ttu.py --header)\n"); g_limits++; }
#endif

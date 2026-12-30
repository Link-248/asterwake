// Replay, one part: ray tracing, acceleration structures built from the game's
#if defined(__ANDROID__)
#include "vka_exec_parts.h"
// The acceleration structures of an NVN2 game, built with VK_KHR_acceleration_structure (DM_VK_RAY).
//
// - The Vulkan structure lives in the host's own memory. The game's memory for it holds what the game's shaders read of a structure (nxnative 319ec4b, MIT, found the layouts): for
//   instances their transforms, for triangles their corners. One compute program (vka_accel.comp) writes both. It decodes every vertex and index format, so the Vulkan build
//   always reads the same plain triangles, out of the game's structure.
// - Shaders find the Vulkan structure through a link in the header of the game's one: VKA_AS_LINK holds its device address, a magic word and its complement
//   (InstEmitAmpereTtu.cs ATtuFindStructure). Memory nobody built has no link: its rays hit nothing. No binding kind is needed for it, so no shader pack changes.
// - The descriptors of a build are read when the list is submitted (vka_as_note, on the game's thread), as the console's queue does.
// - Structures are known by their address in the game until another is built over them. Commands may put any structure into an instance on the GPU, so a structure of instances
//   keeps every structure of triangles alive that existed when it was built.
#include "vka_accel_spv.h"
enum { VKA_AS_LINK = 0x60, VKA_AS_MAGIC = 0x31534152 };
enum { AS_HEAD = 0x100, AS_INSTANCES = 0x180, AS_BLOCK = 128, AS_BLOCK_TRIS = 3 };   // the game's structure: its header, the instance records, a block of triangles
enum { AS_MEM = 8 << 20, AS_SCRATCH = 64 << 20, AS_BATCH = 64, AS_GROUPS = 65535 };   // host memory taken at once; scratch and builds of one Vulkan call; dispatch limit

int vka_ray_on(void) { return vka_init() && V.ray; }

// ---------- Layout of the game's structure ----------
typedef struct { uint64_t size, index, blocks; uint32_t tris; int instances; } as_layout;
static uint32_t as_tris(const nvn_as_geometry *g) { return g->type == NVN_AS_TRIANGLES ? (g->triangles.index_count ? g->triangles.index_count : g->triangles.vertex_count) / 3 : 0; }
static as_layout as_lay(const nvn_as_build *b) {
    as_layout l = {.instances = b->count && b->geometries[0].type == NVN_AS_INSTANCES};
    if (l.instances) { l.size = (AS_INSTANCES + 128ull * b->geometries[0].instances.count + 255) & ~255ull; return l; }
    uint64_t tris = 0;
    for (uint32_t i = 0; i < b->count; i++) tris += as_tris(&b->geometries[i]);
    l.tris = (uint32_t)tris;
    l.index = AS_HEAD + 16ull * b->count;
    l.blocks = (l.index + 4 * tris + AS_BLOCK - 1) & ~(uint64_t)(AS_BLOCK - 1);
    l.size = (l.blocks + (tris + AS_BLOCK_TRIS - 1) / AS_BLOCK_TRIS * AS_BLOCK + 255) & ~255ull;
    return l;
}
uint64_t vka_as_size(const nvn_as_build *b) { return b && (!b->count || b->geometries) ? as_lay(b).size : 256; }

// ---------- Host memory ----------
typedef struct as_mem { struct as_mem *next; VkBuffer buf; VkDeviceMemory mem; VkDeviceAddress at; VkDeviceSize size, used; void *ptr; int live; } as_mem;
static pthread_mutex_t g_as_mu = PTHREAD_MUTEX_INITIALIZER;   // the blocks and the counts of the structures in them: freed on the thread that sees the fence
static as_mem *g_as_mem;
static void as_mem_del(void *p) { as_mem *m = p; if (m->buf) vk.vkDestroyBuffer(V.dev, m->buf, NULL); if (m->mem) vk.vkFreeMemory(V.dev, m->mem, NULL); free(m); }
static as_mem *as_mem_new(VkDeviceSize n, VkBufferUsageFlags usage, int host) {
    as_mem *m = calloc(1, sizeof *m); if (!m) return NULL;
    VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = n, .usage = usage | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT};
    VkMemoryRequirements mr; m->size = n;
    if (vk.vkCreateBuffer(V.dev, &bi, NULL, &m->buf)) { m->buf = VK_NULL_HANDLE; goto fail; }
    vk.vkGetBufferMemoryRequirements(V.dev, m->buf, &mr);
    VkMemoryAllocateFlagsInfo af = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO, .flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT};
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .pNext = &af, .allocationSize = mr.size,
        .memoryTypeIndex = vka_mem_type(mr.memoryTypeBits, host ? VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT : VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0)};
    if (ai.memoryTypeIndex == UINT32_MAX || vk.vkAllocateMemory(V.dev, &ai, NULL, &m->mem)) { m->mem = VK_NULL_HANDLE; goto fail; }
    if (vk.vkBindBufferMemory(V.dev, m->buf, m->mem, 0) || (host && vk.vkMapMemory(V.dev, m->mem, 0, VK_WHOLE_SIZE, 0, &m->ptr))) goto fail;
    VkBufferDeviceAddressInfo ad = {VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO, .buffer = m->buf};
    m->at = vk.vkGetBufferDeviceAddress(V.dev, &ad);
    return m;
fail:
    VRED_ONCE("ray tracing: no memory for %llu bytes", (unsigned long long)n); as_mem_del(m); return NULL;
}
// A buffer the builds share, grown when one needs more: the old one goes when the GPU is done with it
static as_mem *as_grow(as_mem **m, VkDeviceSize n, VkBufferUsageFlags usage) {
    if (*m && (*m)->size >= n) return *m;
    as_mem *b = as_mem_new(n + n / 2, usage, 0); if (!b) return NULL;
    if (*m) vka_after(vka_rp_fence(), as_mem_del, *m);
    return *m = b;
}

// ---------- Structures ----------
typedef struct vka_as {
    VkAccelerationStructureKHR as; VkDeviceAddress at; as_mem *home, *in;   // in: the instances Vulkan builds from, after the map to them
    VkDeviceSize size; uint64_t shape; uint32_t flags; int instances;   // shape: a hash of what an update may not change
   
    int refs, owners;                    // refs: places in the game's memory and structures of instances that hold it (g_as_mu); owners: the places alone (replay thread)
    struct vka_as **kids; int nkids;     // the structures its instances may name
} vka_as;
typedef struct { uint64_t addr, size; vka_as *as; } as_place;
static as_place *g_as;
static int g_nas, g_as_cap;   // by address (replay thread)

static void as_free(void *p) {
    vka_as *a = p;
    vk.vkDestroyAccelerationStructureKHR(V.dev, a->as, NULL);
    pthread_mutex_lock(&g_as_mu);
    if (!--a->home->live) {   // an empty block is used again from its start; one made for a large structure is given back
        a->home->used = 0;
        if (a->home->size > AS_MEM) { as_mem **pp = &g_as_mem; while (*pp != a->home) pp = &(*pp)->next; *pp = a->home->next; as_mem_del(a->home); }
    }
    pthread_mutex_unlock(&g_as_mu);
    if (a->in) as_mem_del(a->in);
    free(a);
}
static void as_unref(vka_as *a);
typedef struct { int n; vka_as *k[]; } as_kids;
static void as_kids_free(void *p) { as_kids *k = p; for (int i = 0; i < k->n; i++) as_unref(k->k[i]); free(k); }
static void as_kids_drop(vka_as *a) {   // the GPU may still trace them
    if (!a->nkids) return;
    as_kids *k = malloc(sizeof *k + (size_t)a->nkids * sizeof *k->k);
    if (!k) return;   // (out of memory: they stay)
    k->n = a->nkids; memcpy(k->k, a->kids, (size_t)a->nkids * sizeof *k->k);
    free(a->kids); a->kids = NULL; a->nkids = 0;
    vka_after(vka_fence_use(), as_kids_free, k);
}
static void as_unref(vka_as *a) {
    pthread_mutex_lock(&g_as_mu); int left = --a->refs; pthread_mutex_unlock(&g_as_mu);
    if (left) return;
    as_kids_drop(a); vka_after(vka_fence_use(), as_free, a);
}
static vka_as *as_new(VkDeviceSize size, int instances) {
    size = (size + 255) & ~255ull;
    vka_as *a = calloc(1, sizeof *a); if (!a) return NULL;
    pthread_mutex_lock(&g_as_mu);
    as_mem *m = g_as_mem;
    while (m && m->used + size > m->size) m = m->next;   // ponytail: first fit over the blocks, and room inside one comes back only when all of it is dead; a free list if memory shows it
    if (!m && (m = as_mem_new(size > AS_MEM ? size : AS_MEM, VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR, 0))) { m->next = g_as_mem; g_as_mem = m; }
    VkAccelerationStructureCreateInfoKHR ci = {VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR, .buffer = m ? m->buf : VK_NULL_HANDLE, .offset = m ? m->used : 0, .size = size,
        .type = instances ? VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR : VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR};
    int ok = m && !vk.vkCreateAccelerationStructureKHR(V.dev, &ci, NULL, &a->as);
    if (ok) { m->used += size; m->live++; }
    pthread_mutex_unlock(&g_as_mu);
    if (!ok) { free(a); return NULL; }
    VkAccelerationStructureDeviceAddressInfoKHR ad = {VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR, .accelerationStructure = a->as};
    a->at = vk.vkGetAccelerationStructureDeviceAddressKHR(V.dev, &ad); a->home = m; a->size = size; a->instances = instances;
    return a;
}
static int as_at(uint64_t addr) { int lo = 0, hi = g_nas; while (lo < hi) { int m = (lo + hi) / 2; if (g_as[m].addr < addr) lo = m + 1; else hi = m; } return lo; }   // the first place at or after addr
static vka_as *as_find(uint64_t addr) { int i = as_at(addr); return i < g_nas && g_as[i].addr == addr ? g_as[i].as : NULL; }
// a (NULL: none) is now what stands at [addr, addr + size): whatever stood there is gone
static int as_put(uint64_t addr, uint64_t size, vka_as *a) {
    if (a && g_nas == g_as_cap) {
        int cap = g_as_cap ? 2 * g_as_cap : 256; as_place *n = realloc(g_as, (size_t)cap * sizeof *n);
        if (!n) return 0;
        g_as = n; g_as_cap = cap;
    }
    if (a) { pthread_mutex_lock(&g_as_mu); a->refs++; pthread_mutex_unlock(&g_as_mu); a->owners++; }
    int i = as_at(addr); while (i && g_as[i - 1].addr + g_as[i - 1].size > addr) i--;   // (places do not overlap: only the one before can reach in)
    int e = i; while (e < g_nas && g_as[e].addr < addr + size) { g_as[e].as->owners--; as_unref(g_as[e].as); e++; }
    memmove(g_as + i + (a != NULL), g_as + e, (size_t)(g_nas - e) * sizeof *g_as); g_nas += (a != NULL) - (e - i);
    if (a) g_as[i] = (as_place){addr, size, a};
    return 1;
}
static void as_sweep(void) {   // the structures whose pool is gone
    static unsigned n; if (++n & 255) return;
    for (int i = g_nas; i-- > 0;) if (!vka_addr(g_as[i].addr, 1, NULL, NULL, NULL)) as_put(g_as[i].addr, g_as[i].size, NULL);
}

// ---------- The build's descriptors, as they stood when the list was submitted ----------
typedef struct as_note { struct as_note *next; const void *rec; uint64_t fence; p_as_build b; } as_note;
static as_note *g_as_notes;
static pthread_mutex_t g_as_nmu = PTHREAD_MUTEX_INITIALIZER;
void vka_as_note(const void *rec, uint64_t fence) {   // game's thread, before the submission is queued
    p_as_build p; memcpy(&p, rec, sizeof p);
    if (!vka_ray_on() || !p.count || !p.builds) return;
    size_t geoms = 0; for (uint64_t i = 0; i < p.count; i++) geoms += p.builds[i].geometries ? p.builds[i].count : 0;
    size_t nb = p.count * sizeof(nvn_as_build), np = p.post ? p.post_count * sizeof(nvn_as_post) : 0;
    as_note *n = malloc(sizeof *n + nb + np + geoms * sizeof(nvn_as_geometry));
    if (!n) { VRED_ONCE("ray tracing: no memory for a build's descriptors"); return; }
    nvn_as_build *b = (nvn_as_build *)(n + 1); nvn_as_post *post = (nvn_as_post *)((uint8_t *)b + nb); nvn_as_geometry *g = (nvn_as_geometry *)((uint8_t *)post + np);
    memcpy(b, p.builds, nb); if (np) memcpy(post, p.post, np);
    for (uint64_t i = 0; i < p.count; i++) {
        if (!b[i].geometries) { b[i].count = 0; continue; }
        memcpy(g, b[i].geometries, b[i].count * sizeof *g); b[i].geometries = g; g += b[i].count;
    }
    n->rec = rec; n->fence = fence; n->b = (p_as_build){p.count, b, np ? p.post_count : 0, post};
    uint64_t done = vka_done(); as_note *gone = NULL;
    pthread_mutex_lock(&g_as_nmu);
    for (as_note **pp = &g_as_notes; *pp;) { as_note *o = *pp; if (o->fence <= done) { *pp = o->next; o->next = gone; gone = o; } else pp = &o->next; }
    n->next = g_as_notes; g_as_notes = n;
    pthread_mutex_unlock(&g_as_nmu);
    while (gone) { as_note *o = gone->next; free(gone); gone = o; }
}
static const p_as_build *as_noted(const void *rec) {   // stays until the submission is done
    pthread_mutex_lock(&g_as_nmu);
    const as_note *n = g_as_notes; while (n && (n->rec != rec || n->fence != vka_rp_fence())) n = n->next;
    pthread_mutex_unlock(&g_as_nmu);
    return n ? &n->b : g_cur_fence ? NULL : (const p_as_build *)rec;   // replayed on the submitting thread: the game's own descriptors, at the same moment
}

// ---------- The compute program ----------
typedef struct { uint64_t src, indices, other, dst; uint32_t instances, first, count, base, vertices, stride, format, index_type, has_transform, index_table, blocks; } as_push;
static VkPipelineLayout g_as_pl;
static VkPipeline g_as_pipe;
static int as_pipeline(void) {
    static int tried; if (tried) return g_as_pipe != VK_NULL_HANDLE;
    tried = 1;
    VkPushConstantRange r = {VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(as_push)};
    VkPipelineLayoutCreateInfo pl = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .pushConstantRangeCount = 1, .pPushConstantRanges = &r};
    VkShaderModuleCreateInfo sm = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof accel_spv, .pCode = accel_spv}; VkShaderModule mod;
    if (vk.vkCreatePipelineLayout(V.dev, &pl, NULL, &g_as_pl) || vk.vkCreateShaderModule(V.dev, &sm, NULL, &mod)) return 0;
    VkComputePipelineCreateInfo ci = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, .layout = g_as_pl,
        .stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = mod, .pName = "main"}};
    if (vk.vkCreateComputePipelines(V.dev, VK_NULL_HANDLE, 1, &ci, NULL, &g_as_pipe)) { g_as_pipe = VK_NULL_HANDLE; VRED("ray tracing: the build program was refused"); }
    vk.vkDestroyShaderModule(V.dev, mod, NULL);
    return g_as_pipe != VK_NULL_HANDLE;
}
static void as_run(VkCommandBuffer cb, as_push p) {
    vk.vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, g_as_pipe);
    for (p.first = 0; p.first < p.count; p.first += AS_GROUPS * 64u) {
        uint32_t left = p.count - p.first;
        vk.vkCmdPushConstants(cb, g_as_pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof p, &p);
        vk.vkCmdDispatch(cb, left > AS_GROUPS * 64u ? AS_GROUPS : (left + 63) / 64, 1, 1);
        if (left <= AS_GROUPS * 64u) break;
    }
}
static int as_format(uint32_t f, uint32_t *bytes) {   // the program's number for a vertex format, -1: none
    switch (f) {
    case NVN_FORMAT_RG32F: *bytes = 8; return 0;
    case NVN_FORMAT_RGB32F: *bytes = 12; return 1;
    case NVN_FORMAT_RGBX32F: case NVN_FORMAT_RGBA32F: *bytes = 16; return 1;
    case NVN_FORMAT_RG16F: *bytes = 4; return 2;
    case NVN_FORMAT_RGB16F: *bytes = 6; return 3;
    case NVN_FORMAT_RGBA16F: *bytes = 8; return 3;
    case NVN_FORMAT_RG16: *bytes = 4; return 4;
    case NVN_FORMAT_RGB16: *bytes = 6; return 5;
    case NVN_FORMAT_RGBA16: *bytes = 8; return 5;
    case NVN_FORMAT_RG16SN: *bytes = 4; return 6;
    case NVN_FORMAT_RGB16SN: *bytes = 6; return 7;
    case NVN_FORMAT_RGBA16SN: *bytes = 8; return 7;
    case NVN_FORMAT_RGB10A2: *bytes = 4; return 8;
    case NVN_FORMAT_RGB10A2SN: *bytes = 4; return 9;
    default: return -1;
    }
}
// Triangle k's corners are nine floats at block k / 3, place k % 3 of the game's structure, which Vulkan reads as a list of single floats: this index list, the same for every
// structure, says where each corner starts
static VkDeviceAddress as_corners(uint32_t tris) {
    static as_mem *list; static uint32_t have;
    if (list && tris <= have) return list->at;
    uint32_t n = have ? have : 1u << 16; while (n < tris) n = n > UINT32_MAX / 2 ? tris : 2 * n;
    as_mem *m = as_mem_new(12ull * n, VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR, 1); if (!m) return 0;
    uint32_t *at = m->ptr;
    for (uint32_t k = 0; k < n; k++) for (uint32_t c = 0; c < 3; c++) at[3 * (size_t)k + c] = k / AS_BLOCK_TRIS * (AS_BLOCK / 4) + k % AS_BLOCK_TRIS * 9 + 3 * c;
    if (list) vka_after(vka_rp_fence(), as_mem_del, list);
    list = m; have = n;
    return m->at;
}

// ---------- Builds ----------
// Structures of triangles wait here for one Vulkan call: the driver then builds them side by side
typedef struct { VkAccelerationStructureBuildGeometryInfoKHR info; VkAccelerationStructureGeometryKHR *geom; VkAccelerationStructureBuildRangeInfoKHR *range; VkDeviceSize scratch; uint64_t addr, size; } as_job;   // addr, size: where in the game's memory, which the build reads
static as_job g_as_job[AS_BATCH];
static int g_as_njob;
static VkDeviceSize g_as_scratch;
static as_mem *g_as_scr;
static void as_flush(VkCommandBuffer cb) {
    if (!g_as_njob) return;
    vka_barrier(cb);
    const VkDeviceAddress scratch = (g_as_scr->at + V.as_scratch_align - 1) / V.as_scratch_align * V.as_scratch_align;   // (large enough: as_queue)
    VkAccelerationStructureBuildGeometryInfoKHR info[AS_BATCH]; const VkAccelerationStructureBuildRangeInfoKHR *range[AS_BATCH];
    for (int i = 0; i < g_as_njob; i++) {
        info[i] = g_as_job[i].info; info[i].pGeometries = g_as_job[i].geom; range[i] = g_as_job[i].range;
        info[i].scratchData.deviceAddress = scratch + g_as_job[i].scratch;
    }
    vka_enc_sync(); vk.vkCmdBuildAccelerationStructuresKHR(cb, (uint32_t)g_as_njob, info, range);
    for (int i = 0; i < g_as_njob; i++) { free(g_as_job[i].geom); free(g_as_job[i].range); }
    g_as_njob = 0; g_as_scratch = 0;
    vka_barrier(cb);
}
// A build into dst handed on: geom and range are its own. Returns the structure, now what stands at dst
static vka_as *as_queue(VkCommandBuffer cb, const nvn_as_build *b, const as_layout *l, uint32_t n, uint32_t prims, VkAccelerationStructureGeometryKHR *geom, VkAccelerationStructureBuildRangeInfoKHR *range) {
    uint32_t count[1] = {0}, *counts = n > 1 ? malloc(n * sizeof *counts) : count;
    if (!counts) goto fail;
    uint64_t shape = 0xcbf29ce484222325ull ^ prims;
    for (uint32_t i = 0; i < n; i++) { counts[i] = range[i].primitiveCount; shape = ((shape ^ counts[i]) * 0x100000001b3ull ^ geom[i].flags) * 0x100000001b3ull; }
    vka_as *was = as_find(b->destination);
    int own = was && was->owners == 1 && was->instances == l->instances;
    int update = b->operation == 1 && own && (!b->source || b->source == b->destination) && was->flags & NVN_AS_ALLOW_UPDATE && was->shape == shape;   // else built anew: the same rays hit
    uint32_t flags = update ? was->flags : b->flags & 0x1d;   // Vulkan's flags, without the wish to compact: copies share the structure
    if ((flags & 0xc) == 0xc) flags &= ~8u;   // (fast to trace and fast to build at once is not allowed)
    VkAccelerationStructureBuildGeometryInfoKHR in = {VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR, .flags = flags, .geometryCount = n, .pGeometries = geom,
        .type = l->instances ? VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR : VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR,
        .mode = update ? VK_BUILD_ACCELERATION_STRUCTURE_MODE_UPDATE_KHR : VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR};
    VkAccelerationStructureBuildSizesInfoKHR sz = {VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR};
    vk.vkGetAccelerationStructureBuildSizesKHR(V.dev, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &in, counts, &sz);
    if (counts != count) free(counts);
    counts = count;
    VkDeviceSize need = ((update ? sz.updateScratchSize : sz.buildScratchSize) + V.as_scratch_align - 1) / V.as_scratch_align * V.as_scratch_align;
    int again = 0; for (int i = 0; was && i < g_as_njob; i++) again |= g_as_job[i].info.dstAccelerationStructure == was->as;
    if (again || g_as_njob == AS_BATCH || (g_as_njob && g_as_scratch + need > AS_SCRATCH)) as_flush(cb);
    if (!as_grow(&g_as_scr, g_as_scratch + need + V.as_scratch_align, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT)) goto fail;   // (here, where the build can still be refused)
    vka_as *a = own && was->size >= sz.accelerationStructureSize ? was : update ? NULL : as_new(sz.accelerationStructureSize, l->instances);   // (an update has its first build's size)
    if (!a) goto fail;
    if (a != was || g_as[as_at(b->destination)].size != l->size) {
        pthread_mutex_lock(&g_as_mu); a->refs++; pthread_mutex_unlock(&g_as_mu);   // (kept while the place it stands at is made anew)
        int ok = as_put(b->destination, l->size, a); as_unref(a);
        if (!ok) goto fail;
    }
    a->shape = shape; a->flags = flags;
    in.dstAccelerationStructure = a->as; in.srcAccelerationStructure = update ? a->as : VK_NULL_HANDLE;
    g_as_job[g_as_njob++] = (as_job){in, geom, range, g_as_scratch, b->destination, l->size}; g_as_scratch += need;
    return a;
fail:
    if (counts && counts != count) free(counts);
    free(geom); free(range); return NULL;
}
static int as_guest(uint64_t addr, uint64_t n, VkDeviceAddress *at, const char *what) {   // a range of the game's memory a shader may read
    if (addr && n && n < 1ull << 40 && !(addr >> 48) && vka_addr(addr, n, NULL, NULL, at) && *at) return 1;
    VRED_ONCE("ray tracing: %s at %#llx (%llu bytes) is not in placed memory: left out", what, (unsigned long long)addr, (unsigned long long)n); return 0;
}
static void as_header(VkCommandBuffer cb, const nvn_as_build *b, const as_layout *l, VkBuffer buf, VkDeviceSize off) {
    size_t n = l->instances ? AS_INSTANCES : AS_HEAD + 16ull * b->count; vka_span s;
    if (!vka_scratch(n, 16, &s)) return;
    memset(s.ptr, 0, n);   // no link yet
    if (!l->instances) {
        const uint64_t geometries = AS_HEAD; uint32_t base = 0;
        memcpy(s.ptr + 0x10, &l->blocks, 8); memcpy(s.ptr + 0xb0, &geometries, 8); memcpy(s.ptr + 0xb8, &l->index, 8);
        for (uint32_t i = 0; i < b->count; i++) { memcpy(s.ptr + AS_HEAD + 16ull * i, &base, 4); base += as_tris(&b->geometries[i]); }
    }
    vk.vkCmdCopyBuffer(cb, s.buf, buf, 1, &(VkBufferCopy){s.off, off, n});
}
// One geometry's triangles into the game's structure; 0: they cannot be read, and none is built
static int as_bake(VkCommandBuffer cb, const nvn_as_geometry *g, const as_layout *l, VkDeviceAddress dst, uint32_t base) {
    const typeof(g->triangles) *t = &g->triangles; uint32_t bytes = 0; int f = as_format(t->vertex_format, &bytes);
    if (f < 0) { VRED_ONCE("ray tracing: vertex format %#x is not known: its triangles are left out", t->vertex_format); return 0; }
    if (!t->vertex_count || (t->index_count && t->index_type > 2)) return 0;
    if (t->primitive_offset) { VRED_ONCE("ray tracing: triangles with a primitive offset (%#x) are left out", t->primitive_offset); return 0; }
    as_push p = {.dst = dst, .count = as_tris(g), .base = base, .vertices = t->vertex_count, .stride = t->vertex_stride ? t->vertex_stride : bytes, .format = (uint32_t)f,
        .index_type = t->index_count ? t->index_type : 3, .has_transform = t->transform != 0, .index_table = (uint32_t)l->index, .blocks = (uint32_t)l->blocks};
    if (!as_guest(t->vertices, (t->vertex_count - 1ull) * p.stride + bytes, &p.src, "a vertex buffer")) return 0;
    if (t->index_count && !as_guest(t->indices, (uint64_t)t->index_count << t->index_type, &p.indices, "an index buffer")) return 0;
    if (t->transform && !as_guest(t->transform, 48, &p.other, "a transform")) return 0;
    as_run(cb, p); return 1;
}
static vka_as *as_triangles(VkCommandBuffer cb, const nvn_as_build *b, const as_layout *l, VkDeviceAddress dst) {
    uint32_t n = b->count; VkDeviceAddress corners = as_corners(l->tris);
    VkAccelerationStructureGeometryKHR *geom = calloc(n ? n : 1, sizeof *geom); VkAccelerationStructureBuildRangeInfoKHR *range = calloc(n ? n : 1, sizeof *range);
    if (!corners || !geom || !range) { free(geom); free(range); return NULL; }
    for (uint32_t i = 0, base = 0; i < n; i++) {
        const nvn_as_geometry *g = &b->geometries[i]; uint32_t tris = as_tris(g);
        if (g->type != NVN_AS_TRIANGLES) VRED_ONCE("ray tracing: a geometry of kind %u (2: boxes with shapes of the game's own) is left out", g->type);
        geom[i] = (VkAccelerationStructureGeometryKHR){VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR, .geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR,
            .flags = g->type == NVN_AS_TRIANGLES ? g->triangles.flags & 3 : 0,
            .geometry.triangles = {VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR, .vertexFormat = VK_FORMAT_R32G32B32_SFLOAT, .vertexData.deviceAddress = dst + (l->tris ? l->blocks : 0),
                .vertexStride = 4, .maxVertex = l->tris ? (l->tris - 1) / AS_BLOCK_TRIS * (AS_BLOCK / 4) + (l->tris - 1) % AS_BLOCK_TRIS * 9 + 6 : 0, .indexType = VK_INDEX_TYPE_UINT32, .indexData.deviceAddress = corners}};
        range[i] = (VkAccelerationStructureBuildRangeInfoKHR){.primitiveCount = tris && as_bake(cb, g, l, dst, base) ? tris : 0, .primitiveOffset = base * 12};
        base += tris;
    }
    return as_queue(cb, b, l, n, l->tris, geom, range);
}
static vka_as *as_instances(VkCommandBuffer cb, const nvn_as_build *b, const as_layout *l, VkDeviceAddress dst) {
    uint32_t n = b->geometries[0].instances.count, nmap = 0; vka_span s;
    VkAccelerationStructureGeometryKHR *geom = calloc(1, sizeof *geom); VkAccelerationStructureBuildRangeInfoKHR *range = calloc(1, sizeof *range); vka_as **kids = malloc((size_t)(g_nas + 1) * sizeof *kids);
    if (!geom || !range || !kids || !vka_scratch(16ull * (uint32_t)(g_nas + 1), 16, &s)) { free(geom); free(range); free(kids); return NULL; }
    for (int i = 0; i < g_nas; i++) if (!g_as[i].as->instances) {
        const uint64_t pair[2] = {g_as[i].addr, g_as[i].as->at}; memcpy(s.ptr + 16ull * nmap, pair, 16); kids[nmap++] = g_as[i].as;
    }
    pthread_mutex_lock(&g_as_mu); for (uint32_t i = 0; i < nmap; i++) kids[i]->refs++; pthread_mutex_unlock(&g_as_mu);   // before as_queue: the new structure may stand where one of them stood
    if (n && !as_guest(b->geometries[0].instances.address, 64ull * n, &(VkDeviceAddress){0}, "an instance buffer")) n = 0;
    geom->sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR; geom->geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR;
    geom->geometry.instances.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR; range->primitiveCount = n;
    vka_as *a = as_queue(cb, b, l, 1, n, geom, range);
    if (!a) { for (uint32_t i = 0; i < nmap; i++) as_unref(kids[i]); free(kids); return NULL; }
    as_kids_drop(a); free(a->kids); a->kids = kids; a->nkids = (int)nmap;
    const VkDeviceSize map = 64ull * n, bytes = map + 16ull * nmap + 64;
    if (!as_grow(&a->in, bytes, VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT)) { g_as_njob--; free(geom); free(range); return NULL; }   // (the caller lets go of the structure)
    geom->geometry.instances.data.deviceAddress = a->in->at;
    if (nmap) vk.vkCmdCopyBuffer(cb, s.buf, a->in->buf, 1, &(VkBufferCopy){s.off, map, 16ull * nmap});
    vka_barrier(cb);
    as_push p = {.instances = 1, .count = n, .base = nmap, .indices = a->in->at, .other = a->in->at + map, .dst = dst};
    if (n) { vka_addr(b->geometries[0].instances.address, 64ull * n, NULL, NULL, &p.src); as_run(cb, p); }
    return a;
}
void as_build(VkCommandBuffer cb, const void *rec) {
    if (!V.ray || !as_pipeline()) return;
    const p_as_build *p = as_noted(rec);
    if (!p || !p->builds) return;
    as_sweep(); vka_barrier(cb); vka_compute_push_invalidate();
    for (uint64_t i = 0; i < p->count; i++) {
        const nvn_as_build *b = &p->builds[i]; VkBuffer buf; VkDeviceSize off; VkDeviceAddress dst;
        if (b->count && !b->geometries) continue;
        const as_layout l = as_lay(b);
        if (b->destination & 255 || b->destination_size < l.size || !as_guest(b->destination, l.size, &dst, "a structure")) {
            VRED_ONCE("ray tracing: a structure of %llu bytes at %#llx (%llu bytes) is not built", (unsigned long long)l.size, (unsigned long long)b->destination, (unsigned long long)b->destination_size); continue; }
        vka_addr(b->destination, l.size, &buf, &off, NULL);
        int wait = l.instances; for (int j = 0; j < g_as_njob; j++) wait |= g_as_job[j].addr < b->destination + l.size && b->destination < g_as_job[j].addr + g_as_job[j].size;
        if (wait) as_flush(cb);   // it names structures of this very call, or stands where one waits to be built from
        as_header(cb, b, &l, buf, off);
        vka_as *a = l.instances ? as_instances(cb, b, &l, dst) : as_triangles(cb, b, &l, dst);
        if (!a) { as_put(b->destination, l.size, NULL); VRED_ONCE("ray tracing: a structure at %#llx could not be built", (unsigned long long)b->destination); continue; }
        if (l.instances) {
            as_flush(cb);
            const uint32_t link[4] = {(uint32_t)a->at, (uint32_t)(a->at >> 32), VKA_AS_MAGIC, ~(uint32_t)VKA_AS_MAGIC};
            vk.vkCmdUpdateBuffer(cb, buf, off + VKA_AS_LINK, sizeof link, link);
            if (i + 1 < p->count) vka_barrier(cb);
        }
        for (uint64_t j = 0; p->post && j < p->post_count; j++) {
            VkBuffer rb; VkDeviceSize ro;
            if (p->post[j].type) { VRED_ONCE("ray tracing: report %u about a build is not known", p->post[j].type); continue; }
            if (!(p->post[j].address & 3) && vka_addr(p->post[j].address + 8 * i, 8, &rb, &ro, NULL)) vk.vkCmdUpdateBuffer(cb, rb, ro, 8, &l.size);
        }
    }
    as_flush(cb); vka_barrier(cb); vka_compute_push_invalidate();
    static int told; if (!told) { told = 1; VLOG("ray tracing: the game builds acceleration structures"); }
}
// A copy, or a compacted one, shares the Vulkan structure. ponytail: nothing gets smaller; vkCmdCopyAccelerationStructureKHR with its size query if memory runs short
void as_copy(VkCommandBuffer cb, const p_as_copy *c) {
    int i = as_at(c->source); VkBuffer sb, db; VkDeviceSize so, dof;
    if (!V.ray || i == g_nas || g_as[i].addr != c->source) { VRED_ONCE("ray tracing: a structure that was not built is copied"); return; }
    if (c->source == c->destination) return;
    const as_place s = g_as[i];
    if (c->destination < s.addr + s.size && s.addr < c->destination + s.size) { VRED_ONCE("ray tracing: a structure is copied over itself"); return; }
    if (c->destination & 255 || !vka_addr(s.addr, s.size, &sb, &so, NULL) || !vka_addr(c->destination, s.size, &db, &dof, NULL)) { VRED_ONCE("ray tracing: a structure is copied to %#llx, outside placed memory", (unsigned long long)c->destination); return; }
    if (!as_put(c->destination, s.size, s.as)) return;
    vka_barrier(cb); vk.vkCmdCopyBuffer(cb, sb, db, 1, &(VkBufferCopy){so, dof, s.size}); vka_barrier(cb);
}
#endif

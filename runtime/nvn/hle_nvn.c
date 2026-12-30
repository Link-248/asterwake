// NVN interface layer: takes over the nvnBootstrapLoader imported by main; the NVN driver in sdk is not executed at all.
// The table in nvn_thunks.S provides counting and forwarding entries.
// Ordinary Android command-buffer calls can go straight to the registered function.
//   - those with semantics (device / memory pools / textures and samplers / queue / window / sync / events / command buffer memory) are implemented per NVN semantics, and the objects are real;
//   - those that only change GPU state and have no CPU-visible result (state objects, bindings, draws, clears...) are recorded as commands and replayed at submit;
//   - the rest (the 307 that main only loads but never calls + those without a prototype in the header) go to nvn_unimpl_entry: reports a failure and prints the name when called.
// GPU address = CPU address (memory pools use the real memory given by the game). Commands are recorded into the command memory given by the game and replayed at submit into a
// Vulkan command buffer (vka_exec.c): buffer copies / uniform updates go through blit (GPU ordering), event value writes / counters are written after the GPU completes;
// sync object = submit fence value, and waits are released only after the GPU completes.
// Every implementation gets a compile-time signature check against the prototypes in nvn_protos.h (NVNboolean parameters are received as uint32_t, only the low 8 bits are looked at).
// Environment switches: DM_NVN_FRAMES=N prints the call table per frame for the first N frames (default 3); DM_NVN_TSV=path writes the per-frame call table and timing to a TSV (DM_NVN_TSV_CALLS=0 writes timing only); DM_SLOWFRAME=1 writes only the per-frame breakdown of dropped frames to the log; DM_NVN_LOG=1 logs object creation.
#define NVN_MESSAGE_API   // emit the public definitions here: the address check uses dm_guest_unmapped
#include "hle_nvn_parts.h"
nvn_slot_t nvn_slot[NVN_NFUNC];                 // The thunk accesses it by i*16; the layout must not change
_Static_assert(sizeof(nvn_slot_t) == 16, "the trampolines are addressed in 16-byte steps");
extern void *nvn_thunk[NVN_NFUNC], *nvn_thunk_fast[NVN_NFUNC];
// Call counts (the counting trampolines, nvn_thunks.S): only when asked for (DM_NVN_COUNT=1, or a non-empty per-frame table DM_NVN_TSV with its call rows; DM_NVN_TSV_CALLS=0
// writes only the timing rows): each count is an atomic add on a cache line every recording thread shares. Otherwise the game gets the uncounted trampolines and the
// per-frame call lines are not written (nxnative e250bb8b)
int nvn_counting(void) {
    static int v = -1;
    if (v < 0) { const char *e = getenv("DM_NVN_COUNT"), *c = getenv("DM_NVN_TSV_CALLS"), *t = getenv("DM_NVN_TSV"); v = (e && atoi(e)) || (t && *t && !(c && !atoi(c))); }
    return v;
}
extern const char *nvn_names[NVN_NFUNC];
extern void nvn_unimpl_entry(void);
extern void nvn_prof_entry(void);
extern void nvn_big_entry(void);
void *nvn_big_real[NVN_NFUNC];            // the real implementation of functions that run on the big host stack (nvn_entry.S nvn_big_entry)
void *nvn_real[NVN_NFUNC];               // DM_NVN_PROF: the real implementation called by the timing wrapper
static uint8_t g_unimpl_seen[NVN_NFUNC];

// What a game misses by a call without an implementation, by a part of its name. 0 is the refusal of every one that answers
const char *nvn_unimpl_lack(const char *name) {
    static const struct { const char *part, *lack; } L[] = {
        {"AccelerationStructure", "ray tracing: the structure is not built or moved, its memory keeps what it held"}, {"DispatchRays", "ray tracing: no ray is traced, the output keeps what it held"},
        {"ShaderGroupHandle", "ray tracing: no handle is written"}, {"DirtyTileMap", "the map of changed tiles is not written: what a game skips or redraws by it can be wrong"},
        {"DeviceCommands", "commands that shaders write for the GPU: they are not run, what they draw is missing"}, {"GLSync", "a sync shared with OpenGL: refused, the game gets none"},
        {"TexturePoolWriteDescriptorTableData", "textures registered as raw descriptors: their slots keep the textures they had"},
        {"ConvertCooperativeVectorMatrix", "a neural network's weights: the converted matrix is not written"}};
    for (unsigned i = 0; i < sizeof L / sizeof *L; i++) if (strstr(name, L[i].part)) return L[i].lack;
    return NULL;
}

uint64_t nvn_unimpl_c(nvn_slot_t *slot, const uint64_t x[8]) {
    unsigned i = (unsigned)(slot - nvn_slot);
    if (!g_unimpl_seen[i]++) { const char *l = nvn_unimpl_lack(nvn_names[i]); LOG("[RED] NVN function not implemented: %s (x0-x7 %llx %llx %llx %llx %llx %llx %llx %llx): it does nothing and returns 0%s%s%s", nvn_names[i], x[0], x[1], x[2], x[3], x[4], x[5], x[6], x[7], l ? " (" : "", l ? l : "", l ? ")" : ""); }
    return 0;
}

int g_log;
static pthread_mutex_t g_sub_mu = PTHREAD_MUTEX_INITIALIZER;
static unsigned g_nsem;                          // Number of semantic implementations (filled by nvn_init_slots)

static void nvn_init_slots(void) {
    static int done; if (done) return; done = 1;
    g_log = getenv("DM_NVN_LOG") != NULL;
    unsigned long sz;
    const nvn_impl *im = (const nvn_impl *)plat_table("swnvn", &sz);
    unsigned nim = im ? (unsigned)(sz / sizeof *im) : 0, hit = 0;
    for (unsigned i = 0; i < NVN_NFUNC; i++) nvn_slot[i].fn = (void *)nvn_unimpl_entry;
    for (unsigned k = 0; k < nim; k++) {
        unsigned i = 0;
        while (i < NVN_NFUNC && strcmp(nvn_names[i], im[k].name)) i++;
        if (i == NVN_NFUNC) die("NVN implementation %s is not in main's name table", im[k].name);
        nvn_slot[i].fn = im[k].fn; hit++;
    }
    g_nsem = hit;
}

static void nvn_nop(void);
static void *nvn_lookup(const char *name) {
    nvn_init_slots();
    for (unsigned i = 0; i < NVN_NFUNC; i++) {
        if (strcmp(nvn_names[i], name)) continue;
        if (nvn_counting()) return nvn_thunk[i];
        // The shared assembly entries need the slot in x16. Ordinary command
        // handlers use only their arguments, so avoid the extra jump per call.
        // These two names have different signatures across generations.
        // Keep their calls on the assembly path with x0 through x2 intact.
        enum { SLOT_POP_DEBUG_GROUP = 486, SLOT_INSERT_DEBUG_MARKER = 490 };
        if (i == SLOT_POP_DEBUG_GROUP || i == SLOT_INSERT_DEBUG_MARKER) return nvn_thunk_fast[i];
        void *fn = nvn_slot[i].fn;
        if (fn != (void *)nvn_unimpl_entry && fn != (void *)nvn_big_entry &&
            fn != (void *)nvn_prof_entry && fn != (void *)nvn_nop &&
            !strncmp(name, "nvnCommandBuffer", 16))
            return fn;
        return nvn_thunk_fast[i];
    }
    // Each name once (by hash): a game may look the same name up for every device or every frame
    static _Atomic uint32_t seen[64]; static _Atomic unsigned nseen; uint32_t h = 2166136261u; for (const char *p = name ? name : ""; *p; p++) h = (h ^ (uint8_t)*p) * 16777619u;
    unsigned n = atomic_load(&nseen), k = 0; while (k < n && k < 64 && atomic_load(&seen[k]) != h) k++;
    if (k == n && n < 64) { atomic_store(&seen[atomic_fetch_add(&nseen, 1) & 63], h); LOG("[RED] NVN address lookup of an unknown name: %s: the game gets no function", name ? name : "(null)"); }
    return NULL;
}

// nvnBootstrapLoader is imported by main (defined in sdk); after it is forcibly taken over, the NVN driver in sdk is no longer referenced
HLE_FORCE("nvnBootstrapLoader", "the NVN graphics API is replaced wholesale with a host null device (Metal behind it); the SDK's NVN driver does not run",
          void *, h_nvnBootstrapLoader, const char *name) { return nvn_lookup(name); }

#include "gpu/nvn_capture.h"   // DM_NVN_CAPTURE hooks

// ---------- Device ----------
_Atomic int g_integer_clears, g_control_records;
// Both marker interfaces use the previous value of one process-wide counter.
static _Atomic uint32_t g_debug_domain;
NVN(nvnDeviceGenerateDebugDomainId, NVNdebugDomainId, const NVNdevice *d, const char *name) {
    (void)d; (void)name;
    return (NVNdebugDomainId)atomic_fetch_add_explicit(&g_debug_domain, 1, memory_order_acq_rel);
}
NVN(nvnDeviceBuilderSetDefaults, void, NVNdeviceBuilder *b) { memset(b, 0, sizeof(dev_builder_t)); }
NVN(nvnDeviceBuilderSetFlags, void, NVNdeviceBuilder *b, int f) { ((dev_builder_t *)b)->flags = f; }
NVN(nvnDeviceBuilderGetFlags, int, const NVNdeviceBuilder *b) { return (int)((const dev_builder_t *)b)->flags; }
#if DM_RELEASE_DIAGNOSTICS_TRIAL
// The release backend has no attached debugger, object database or debugger IDs.
// A diagnostic callback on a device does not attach an external debugger.
NVN(nvnDeviceSetDebugLabel, void, NVNdevice *d, const char *label) { (void)d; (void)label; }
NVN(nvnDeviceWalkDebugDatabase, void, const NVNdevice *d, NVNdebugObjectType type, PFNNVNWALKDEBUGDATABASECALLBACKPROC visit, void *data) {
    (void)d; (void)type; (void)visit; (void)data;
}
NVN(nvnDeviceIsExternalDebuggerAttached, NVNboolean, const NVNdevice *d) { (void)d; return 0; }
NVN(nvnBufferGetDebugID, uint64_t, const NVNbuffer *b) { (void)b; return 0; }
NVN(nvnTextureGetDebugID, uint64_t, const NVNtexture *t) { (void)t; return 0; }
NVN(nvnSamplerGetDebugID, uint64_t, const NVNsampler *s) { (void)s; return 0; }
#endif
// NVN2 sets up ray tracing only for a device made with this flag (Ocarina of Time's sdk, SDK 21: tbz w8, #9 at sdk+0x6560a4 before it loads the "raytracing" library), so the flag tells which games use it
enum { NVN2_DEVICE_RAY_TRACING = 0x200 };
#include "gpu/nvn_accel.h"
static int nvn_ray_on(void) { return vka_ray_on(); }
static int device_wants_ray_tracing(int flags, int switch2) { return switch2 && (flags & NVN2_DEVICE_RAY_TRACING); }
// NVN2: the device's textures are laid out as the Switch 1 does it. A Switch 2 Edition that shares its texture files with the Switch version sets it (Metroid Prime 4, main+0xa523b4: always);
// Mario Kart World and Ocarina of Time, whose files are the Switch 2's own, do not. The driver gives such textures storage class 0x3xx for 0x1xx (sdk 19.3.15, sdk+0x5c7af0).
// ponytail: one order for the whole device; LINEAR and COMPRESSIBLE textures keep class 0x1xx, but the one has no tiles and the other's are the GPU's own
enum { NVN2_DEVICE_SWITCH1_TILES = 0x10000 };
static int device_gob_switch2(int flags, int switch2) { return switch2 && !(flags & NVN2_DEVICE_SWITCH1_TILES); }
int g_nvn2_calls;   // a Switch 2 game: its commands are recorded as NVN2 lays them out
NVN(nvnDeviceInitialize, NVNboolean, NVNdevice *d, const NVNdeviceBuilder *b) {
    dev_t_ *o = (dev_t_ *)d; memset(o, 0, sizeof *o);
    o->magic = MAGIC('D', 'E', 'V', 0); o->flags = ((const dev_builder_t *)b)->flags;
    const char *sc = getenv("DM_VK_SPARSE_COPIES");
    atomic_store_explicit(&nvn_sparse_copies_on, sc && !strcmp(sc, "1"), memory_order_relaxed);
    const char *cr = getenv("DM_NVN_CONTROL_RECORDS");
    atomic_store_explicit(&g_control_records, cr && !strcmp(cr, "1"), memory_order_relaxed);
    const char *ic = getenv("DM_VK_INTEGER_CLEARS");
    atomic_store_explicit(&g_integer_clears, !ic || strcmp(ic, "0") != 0, memory_order_relaxed);
    g_nvn2_calls = dm_sdk_ounce();
    nvn_gob_switch2 = device_gob_switch2(o->flags, g_nvn2_calls);   // the order inside a GOB of the textures the game tiled itself (nvn_deswizzle.h)
    if (g_nvn2_calls) LOG("[nvn] device flags %#x: textures in the Switch %d's tile order", o->flags, nvn_gob_switch2 ? 2 : 1);
    nvn_timestamp_ns = dm_sdk_ounce();   // NVN2's counter reports record nanoseconds (nvn_timestamp.h)
    o->origin = NVN_WINDOW_ORIGIN_MODE_LOWER_LEFT; mtl_set_origin_lower_left(1);   // NVN's default; every game so far switched to upper-left right away, Link's Awakening keeps it
    mtl_set_depth_zero(0);   // NVN's default depth mode: near = -w (GL)
    OLOG("DeviceInitialize %p flags=%#x", (void *)d, o->flags);
    if (device_wants_ray_tracing(o->flags, dm_sdk_ounce()))
        ONCE_LOG("%sthe game asks for ray tracing (device flags %#x): %s", nvn_ray_on() ? "" : "[RED] ", o->flags,
                 nvn_ray_on() ? "on" : "off or not available, its structures are not built and its rays are not traced");
    return 1;
}
NVN_NOPROTO(nvnDeviceGetFlags, int, const NVNdevice *d) { return (int)((const dev_t_ *)d)->flags; }
NVN(nvnDeviceFinalize, void, NVNdevice *d) { ((dev_t_ *)d)->magic = 0; }
NVN(nvnDeviceGetProcAddress, PFNNVNGENERICFUNCPTRPROC, const NVNdevice *d, const char *name) {
    (void)d; return (PFNNVNGENERICFUNCPTRPROC)nvn_lookup(name);
}

static void nvn_api(int api[2]);
static int g_api[2];
static pthread_once_t g_api_once = PTHREAD_ONCE_INIT;
static void api_find(void) { int api[2] = {-1, -1}; nvn_api(api); const char *e = getenv("DM_NVN_API"); if (e) sscanf(e, "%d.%d", &api[0], &api[1]); g_api[0] = api[0]; g_api[1] = api[1]; }
// Device properties: values measured on Tegra X1 (nnheaders nvn_DeviceConstantsNX.h, obtained by calling nvnDeviceGetInteger item by item on SMO), through 0x5E. 0x5F to 0x68, newer
// than SMO's SDK, are the Switch's own driver's: the NVN linked into a game's sdk answers the items it does not read from the device from a table of constants (SDK 19.3: Metroid Prime 4
// sdk+0x4a3cb0, Pokemon Legends: Z-A sdk+0x4a3820, read statically; items 2 to 0x68, and 0 past them), which agrees with the measured items. 0x5F, separate sampler bindings per stage, is 32:
// Frostpunk sizes its renderer's 32-slot binding table per stage to min(0x5E, 0x5F) and clears that many slots each frame, so a larger answer runs past the table into a crash.
// 0x62 is read from the device (+0xbc, copied at nvnDeviceInitialize from the GPU description the system gives, +0x228: sdk+0x4b7f30, sdk+0x4b34e4), and the table answers 32 for it.
// The table's answer is the X1's: where it and the device both answer (0x2B, 0x2D, 0x38), the table holds the measured values
static const int g_devinfo[] = {
    // API version: 55.15 here, 53.313 for SDK 10 and older (nvn_api below; the profile's device_api overrides): SMBW (SDK 16) requires major == 55 and minor >= 15 (main 0x5a7b48); Super Mario 3D World + Bowser's Fury (SDK 10) requires major == 53 and minor >= 313 (main+0x711c88),
    // and on a mismatch it creates no device and leaves the device pointer null, which crashes in nnMain right after. DM_NVN_API=major.minor overrides
    [0x00] = 55, [0x01] = 15,
    [0x02] = 14, [0x03] = 65536, [0x04] = 256, [0x05] = 8, [0x06] = 16, [0x07] = 4, [0x08] = 16, [0x09] = 32,
    [0x0A] = 16, [0x0B] = 4, [0x0C] = 4, [0x0D] = 4, [0x0E] = 16, [0x0F] = 32, [0x10] = 32, [0x11] = 256, [0x12] = 256,
    [0x13] = 4, [0x14] = 8, [0x15] = 512, [0x16] = 256, [0x17] = 2, [0x18] = 256, [0x19] = 4096, [0x1A] = 131072,
    [0x1B] = 16, [0x1C] = 1536, [0x1D] = 1024, [0x1E] = 64, [0x1F] = 1536, [0x20] = 65535, [0x21] = 65535, [0x22] = 65535,
    [0x23] = 8, [0x24] = 1048576, [0x25] = 4096, [0x26] = 16, [0x27] = 4096, [0x28] = 1, [0x29] = 1, [0x2A] = 1,
    [0x2B] = 262144, [0x2C] = 15, [0x2D] = 2048, [0x2E] = 1, [0x2F] = 1, [0x30] = 14, [0x31] = 5, [0x32] = 1, [0x33] = 8,
    [0x34] = 8, [0x35] = 4, [0x36] = 32, [0x37] = 128, [0x38] = 32, [0x39] = 128, [0x3A] = 65536, [0x3B] = 1, [0x3C] = 4,
    [0x3D] = 16384, [0x3E] = 134217728, [0x3F] = 2048, [0x40] = 16384, [0x41] = 16384, [0x42] = 1, [0x43] = 1, [0x44] = 1,
    [0x45] = 1, [0x46] = 5, [0x47] = 1, [0x48] = 1, [0x49] = 1, [0x4A] = 1, [0x4B] = 1, [0x4C] = 1, [0x4D] = 16,
    [0x4E] = 1024, [0x4F] = 32, [0x50] = 4096, [0x51] = 65536, [0x52] = 65536, [0x53] = 256, [0x54] = 16384,
    [0x55] = 262144, [0x56] = 4096, [0x57] = 1, [0x58] = 4, [0x59] = 2, [0x5A] = 0, [0x5B] = 4096, [0x5C] = 16384,
    [0x5D] = 4096, [0x5E] = 128, [0x5F] = 32, [0x60] = 65535, [0x61] = 1, [0x62] = 32, [0x63] = 256, [0x64] = 16,
    [0x65] = 65535, [0x66] = 65535, [0x67] = 256, [0x68] = 16383,
};
// The Switch 2's values: NVN2 compiled into the game's own sdk answers from constants (Donkey Kong Bananza, sdk 20.5.19: the switch at sdk+0x5d9960 and its table lookup
// sdk+0x5c0a20, read statically; the switch's own constants, among them the versions, are read from the game's sdk at run time, dm_sdk_nvn2_item, and this table has the newest seen, SDK 21.4.4's).
// The item numbers are NVN's: API 231.39 at 0 / 1 and GPU code 201.0-201.20 at 0x2E-0x31 (0xc9 = the version of its shaders' control sections).
// Ampere differs from the X1 in: 32 vertex bindings and attributes (the host keeps 16, all its tables hold), 1,024 compute threads, an unbounded dispatch width, 16 texture
// levels, 16 KB scratch granularity, 2 KB shader code padding, 32 separate sampler bindings, and items up to 0xA9. DEVINFO_RT: items NVN2 reads from the device's own GPU
// description at run time (scratch scale factors, L2 size, layers, texture sizes, linear stride alignment, pool page size, …), not knowable from the binary: these keep the X1 table's
// value below 0x60, and above it answer 0 with a red line as before
enum { DEVINFO_RT = -1 };
static const int g_devinfo2[] = {
    [0x00] = 231, [0x01] = 39, [0x02] = 14, [0x03] = 65536, [0x04] = 256, [0x05] = 8, [0x06] = 16 /* NVN2 32 */, [0x07] = 4, [0x08] = 16, [0x09] = 32, [0x0A] = 16, [0x0B] = 4,
    [0x0C] = 4, [0x0D] = 4, [0x0E] = 16 /* NVN2 32 */, [0x0F] = 32, [0x10] = 32, [0x11] = 256, [0x12] = 256, [0x13] = 4, [0x14] = 8, [0x15] = 512, [0x16] = 256, [0x17] = DEVINFO_RT,
    [0x18] = DEVINFO_RT, [0x19] = 4096, [0x1A] = 16384, [0x1B] = 16, [0x1C] = 1024, [0x1D] = 1024, [0x1E] = 64, [0x1F] = 1024, [0x20] = 2147483647, [0x21] = 65535, [0x22] = 65535,
    [0x23] = 8, [0x24] = 1048576, [0x25] = 4096, [0x26] = 16, [0x27] = 4096, [0x28] = 1, [0x29] = 1, [0x2A] = 1, [0x2B] = DEVINFO_RT, [0x2C] = 16, [0x2D] = DEVINFO_RT,
    [0x2E] = 201, [0x2F] = 201, [0x30] = 20, [0x31] = 0, [0x32] = 1, [0x33] = 8, [0x34] = 8, [0x35] = 4, [0x36] = 32, [0x37] = DEVINFO_RT, [0x38] = DEVINFO_RT, [0x39] = 128,
    [0x3A] = DEVINFO_RT, [0x3B] = 1, [0x3C] = 4, [0x3D] = DEVINFO_RT, [0x3E] = DEVINFO_RT, [0x3F] = DEVINFO_RT, [0x40] = DEVINFO_RT, [0x41] = DEVINFO_RT, [0x42] = 1, [0x43] = 1,
    [0x44] = 1, [0x45] = 1, [0x46] = 5, [0x47] = 1, [0x48] = 1, [0x49] = 1, [0x4A] = 1, [0x4B] = 1, [0x4C] = 1, [0x4D] = 16, [0x4E] = 2048, [0x4F] = 32, [0x50] = 4096,
    [0x51] = 65536, [0x52] = 65536, [0x53] = 256, [0x54] = 16384, [0x55] = 262144, [0x56] = 4096, [0x57] = 1, [0x58] = 4, [0x59] = 2, [0x5A] = 0, [0x5B] = 4096, [0x5C] = 16384,
    [0x5D] = 4096, [0x5E] = 128, [0x5F] = 32, [0x60] = 65535, [0x61] = 1, [0x62] = DEVINFO_RT, [0x63] = 256, [0x64] = 16, [0x65] = 65535, [0x66] = 65535, [0x67] = 256,
    [0x68] = 1, [0x69] = 16, [0x6A] = 16, [0x6B] = 16, [0x6C] = 1, [0x6D] = 1, [0x6E] = 1, [0x6F] = 256, [0x70] = 0, [0x71] = 16, [0x72] = 8, [0x73] = 16, [0x74] = 32,
    [0x75] = 31, [0x76] = 536870912, [0x77] = 16777216, [0x78] = 16777216, [0x79] = 1073741824, [0x7A] = 32, [0x7B] = 1, [0x7C] = 64, [0x7D] = DEVINFO_RT, [0x7E] = 1,
    [0x7F] = 2147483647, [0x80] = 32, [0x81] = 32, [0x82] = 4194303, [0x83] = 512, [0x84] = 256, [0x85] = 32, [0x86] = 16383, [0x87] = DEVINFO_RT, [0x88] = 8, [0x89] = 0,
    [0x8A] = 0, [0x8B] = 4, [0x8C] = 256, [0x8D] = 16, [0x8E] = 0, [0x8F] = 1, [0x90] = 31, [0x91] = 0, [0x92] = 64, [0x93] = 1, [0x94] = 58368, [0x95] = 24576, [0x96] = 0,
    [0x97] = 256, [0x98] = 262144, [0x99] = DEVINFO_RT, [0x9A] = DEVINFO_RT, [0x9B] = 0, [0x9C] = 201, [0x9D] = 14, [0x9E] = 201, [0x9F] = 20, [0xA0] = 163840, [0xA1] = 8,
    [0xA2] = 4, [0xA3] = 256, [0xA4] = 256, [0xA5] = 4, [0xA6] = 65536, [0xA7] = 201, [0xA8] = 5, [0xA9] = 1,
};
// The NVN API version the game's own driver would report follows its SDK: games check it and create no device on a mismatch. SDK 10 and older are API 53 (Super Mario 3D World 10.4,
// Age of Calamity 9.6, Link's Awakening 8, Odyssey 7.3, Three Houses 6.5); SDK 11 and later take 55.15
__attribute__((weak)) int dm_sdk_major(void) { return 0; }   // loader.c; graphics unit tests have no loader
__attribute__((weak)) int dm_sdk_ounce(void) { return 0; }
__attribute__((weak)) int dm_sdk_nvn2_item(unsigned item, int *out) { (void)item; (void)out; return 0; }
__attribute__((weak)) int dm_glslc_gpu_code(int *major, int *minor) { *major = *minor = 0; return 0; }   // hle_glslc.c: the game's own GLSLC's GPU code version
__attribute__((weak)) void dm_gfx_pool_fileback(const void *mem, uint64_t size, int kind) { (void)mem; (void)size; (void)kind; }   // vka_mem.c (DM_MEM_FILEBACK)
__attribute__((weak)) int dm_gfx_fileback_line(char *b, size_t n) { (void)b; (void)n; return 0; }   // vka_mem.c: the file-backed pools' totals (0: none moved)
static void nvn_api(int api[2]) {
#ifdef DM_GAME_NVN_API_MAJOR
    api[0] = DM_GAME_NVN_API_MAJOR; api[1] = DM_GAME_NVN_API_MINOR; LOG("[nvn] device API %d.%d (game profile device_api)", api[0], api[1]);
#else
    // The Switch 2's NVN2 is API 231, and its minor moves with the SDK: the game's sdk holds the answer of its own driver (dm_sdk_nvn2_item). Games require it and create their graphics system
    // only then: Donkey Kong Bananza (SDK 20.5.19) major == 231 and minor >= 30 (main+0x5c61a4), Splatoon Raiders (SDK 21.4.4) minor >= 39 (main+0x31b86b0)
    int m = dm_sdk_major();
    if (dm_sdk_ounce()) { api[0] = 231; if (!dm_sdk_nvn2_item(1, &api[1])) api[1] = g_devinfo2[1]; }
    else { api[0] = DM_SDK_OLD(m) ? 53 : g_devinfo[0]; api[1] = DM_SDK_OLD(m) ? 313 : g_devinfo[1]; }
    LOG("[nvn] device API %d.%d (SDK %d%s)", api[0], api[1], m, dm_sdk_ounce() ? ", Switch 2" : "");
#endif
}
NVN(nvnDeviceGetInteger, void, const NVNdevice *d, NVNdeviceInfo what, int *out) {
    (void)d;
    unsigned w = (unsigned)what;
    // The versions (0 / 1) are answered below for both consoles. 0x67, the alignment of shader code in a memory pool (256 on both): FINAL FANTASY TACTICS - The Ivalice Chronicles (SDK 19)
    // reads it before every program it loads and aligns its copies of the shader's control section and code to it (main+0x49800); the host reads shaders by key, so the value only has to be valid
    const unsigned n1 = sizeof g_devinfo / sizeof *g_devinfo, n2 = sizeof g_devinfo2 / sizeof *g_devinfo2;
    if (dm_sdk_ounce() && w > 1 && w < n2 && g_devinfo2[w] != DEVINFO_RT) {   // the sdk's own constant where its switch has one: the GPU code versions move with the SDK
        *out = g_devinfo2[w]; dm_sdk_nvn2_item(w, out); OLOG("DeviceGetInteger %#x -> %d (NVN2)", w, *out); return;
    }
    if (w >= n1) {   // past the X1's items: one NVN2 reads from the GPU at run time, or unknown
        int rt = dm_sdk_ounce() && w < n2 && g_devinfo2[w] == DEVINFO_RT;
        LOG("[RED] nvnDeviceGetInteger item %#x: %s; returning 0", w, rt ? "NVN2 reads it from the GPU at run time, not known here" : "unknown item");
        *out = 0; return;
    }
    *out = g_devinfo[w];
    // 0x2E / 0x30 describe the GPU code the host can translate, not the linked SDK's driver. Precompiled shaders can come from a newer compiler: ASTRAL CHAIN links SDK 6.4 but its
    // hwfillcolor.vso is 1.15; main+0x9e97d0 rejects the old SDK-based answer 1.14 and initialization unwinds into a null read at main+0x9c0d1c. Our chain translates through 1.16
    // (Bayonetta 3), so advertise that range for every SDK. Retain the floor from a game's own run-time GLSLC (Catherine: Full Body), whose outputs the build also translates.
    if (w == 0x2E || w == 0x30) {
        int gv[2], cur[2] = {1, 16};
        if (dm_glslc_gpu_code(&gv[0], &gv[1]) && (gv[0] > cur[0] || (gv[0] == cur[0] && gv[1] > cur[1]))) { cur[0] = gv[0]; cur[1] = gv[1]; }
        *out = w == 0x2E ? cur[0] : cur[1];
    }
    if (w <= 1) { pthread_once(&g_api_once, api_find); *out = g_api[w]; }   // once for every thread: a second thread reading api[] half written answered minor -1 (Mario Kart World then makes no graphics system)
    OLOG("DeviceGetInteger %#x -> %d", w, *out);
}
// A uniform handle carries the base and the rounded-up extent in units of 16 bytes.
NVN_NOPROTO(nvnDeviceGetUniformBufferHandle, uint64_t, const NVNdevice *d, NVNbufferAddress address, size_t size) {
    (void)d;
    uint64_t units = ((uint64_t)size + 15) >> 4;
    return (units << 45) | ((uint64_t)address >> 4);
}
NVN(nvnDeviceGetImageHandle, NVNimageHandle, const NVNdevice *d, int id) { (void)d; return (NVNimageHandle)id; }
// Separate texture / sampler handles: value = descriptor index (the sampler index goes in bit 20 and above, consistent with the bit layout of combined handles)
NVN(nvnDeviceGetSeparateTextureHandle, NVNseparateTextureHandle, const NVNdevice *d, int id) { (void)d; return (NVNseparateTextureHandle){(uint64_t)id}; }
NVN(nvnDeviceGetSeparateSamplerHandle, NVNseparateSamplerHandle, const NVNdevice *d, int id) { (void)d; return (NVNseparateSamplerHandle){(uint64_t)id << 20}; }
NVN(nvnDeviceInstallDebugCallback, void, NVNdevice *d, const PFNNVNDEBUGCALLBACKPROC cb, void *data, uint32_t enable) {
    dev_t_ *o = (dev_t_ *)d; o->dbg_cb = B(enable) ? (void *)cb : NULL; o->dbg_data = data;
}
NVN(nvnDeviceSetWindowOriginMode, void, NVNdevice *d, NVNwindowOriginMode m) { ((dev_t_ *)d)->origin = m; mtl_set_origin_lower_left(m == NVN_WINDOW_ORIGIN_MODE_LOWER_LEFT); LOGQ(nvn, "[nvn] window origin %s", m ? "upper left (as D3D / Metal)" : "lower left (GL)"); }
NVN(nvnDeviceSetDepthMode, void, NVNdevice *d, NVNdepthMode m) { ((dev_t_ *)d)->depth_mode = m; mtl_set_depth_zero(m != 0); LOGQ(nvn, "[nvn] depth mode %s", m ? "near=0 (as D3D / Metal)" : "near=-w (GL)"); }
// Pokémon Sword sets neither mode and reads both, keeping NVN's defaults (lower-left origin, near = -w); the two were red stubs
NVN(nvnDeviceGetWindowOriginMode, NVNwindowOriginMode, const NVNdevice *d) { return ((const dev_t_ *)d)->origin; }
NVN(nvnDeviceGetDepthMode, NVNdepthMode, const NVNdevice *d) { return ((const dev_t_ *)d)->depth_mode; }
NVN(nvnDeviceFinalizeCommandHandle, void, NVNdevice *d, NVNcommandHandle h) { (void)d; (void)h; }
// Keep the page walk and its stack frame off the ordinary indexed draw path.
static __attribute__((noinline)) void sparse_buffer_need(uint64_t, uint64_t);

// ---------- Programs ----------
NVN(nvnProgramInitialize, NVNboolean, NVNprogram *p, NVNdevice *d) {
    (void)d; memset(p, 0, sizeof(prog_t)); ((prog_t *)p)->magic = MAGIC('P', 'R', 'O', 'G'); return 1;
}
// A backend without per-queue bindings has nothing to drop at a program's finalize (the Vulkan replay's is vka_worker.c)
__attribute__((weak)) void mtl_prog_forget(const prog_t *p) { (void)p; }
NVN(nvnProgramFinalize, void, NVNprogram *p) {
    const prog_t *bound = nvn_prog_copy_have(p);   // what the queues have bound; none: no command buffer ever bound this program
    if (bound) { pthread_mutex_lock(&g_sub_mu); mtl_prog_forget(bound); pthread_mutex_unlock(&g_sub_mu); }
    mtl_prog_release((prog_t *)p); ((prog_t *)p)->magic = 0; nvn_pk_publish(p, NULL);
}
NVN_NOPROTO(nvnProgramGetDeviceComputeMemorySize, size_t, const NVNprogram *p) { return nvn_program_stage_query(p, 5); }
NVN_NOPROTO(nvnProgramGetSubtileSize, int, const NVNprogram *p) { return (int)nvn_program_stage_query(p, 1); }
__attribute__((weak)) void dm_glslc_save_program(int n, const void *const *ctl, const uint32_t *nctl, const void *const *code, const uint32_t *ncode) { (void)n; (void)ctl; (void)nctl; (void)code; (void)ncode; }   // hle_glslc.c: DM_GLSLC_CAPTURE
// An unseen start saves each program whose code is all there (every key was computed: the code is readable)
static void save_program(const prog_keys_t *k, int n, const NVNshaderData *sd) {
    const void *ctl[6], *code[6]; uint32_t nctl[6], ncode[6];
    if (!n || k->ok != (1u << n) - 1) return;
    for (int i = 0; i < n; i++) {
        uint32_t own;
        nvn_ctl_lens(sd[i].control, &own, &ncode[i]);
        ctl[i] = k->ctl + k->off[i]; nctl[i] = k->off[i + 1] - k->off[i]; code[i] = (const void *)(uintptr_t)sd[i].data;
        if (!nctl[i]) return;
    }
    dm_glslc_save_program(n, ctl, nctl, code, ncode);
}
NVN(nvnProgramSetShaders, NVNboolean, NVNprogram *p, int n, const NVNshaderData *sd) {
    prog_t *o = (prog_t *)p;
    if (n < 0 || n > 6) { LOG("[RED] ProgramSetShaders stage count %d", n); return 0; }
    prog_keys_t *k = nvn_pk_capture(n, sd);
    if (!k) { LOG("[RED] ProgramSetShaders: could not allocate shader controls"); return 0; }
    mtl_prog_release(o); o->nstage = (uint16_t)n; o->own_sample = 0; memcpy(o->sd, sd, n * sizeof *sd); o->serial = new_serial();
    for (int i = 0; i < n; i++) {   // an NVN2 pixel shader's file says at 0x5a whether it runs per sample (sdk+0x663fa0), its stage at 0x56
        const uint8_t *c = k->ctl + k->off[i];
        if (k->off[i + 1] - k->off[i] == NVN2_CAPTURE_SIZE && c[0x56] == 1 && c[0x5a]) o->own_sample = 1;
    }
    // The keys are computed here (see prog_key in nvn_program.h): the control section is only guaranteed valid during this call; the code area lives in a memory pool and stays valid while the program is in use
    static int dump = -1; if (dump < 0) dump = getenv("DM_NVN_SHDUMP") != NULL;
    static int unseen = -1; if (unseen < 0) { const char *e = getenv("DM_GLSLC_CAPTURE"); unseen = e && *e; }
    static const char *trace; static int trace_init;
    if (!trace_init) { trace = getenv("DM_NVN_PROGTRACE"); trace_init = 1; }
    for (int i = 0; i < n; i++) {
        if (keys_hash(&sd[i], k->key[i])) k->ok |= (uint8_t)(1u << i);
        // Diagnostic: trace the loader of selected shader keys (comma-separated hex).
        if (trace && (k->ok & (1u << i))) {
            char key[17]; for (int j = 0; j < 8; j++) snprintf(key + j * 2, 3, "%02x", k->key[i][j]);
            if (strstr(trace, key)) {
                LOG("[nvn] ProgramSetShaders key=%s control=%p code=%#llx", key, sd[i].control, (unsigned long long)sd[i].data);
                dm_backtrace((uint64_t)__builtin_frame_address(0));
            }
        }
        // Both debug dumpers read the control through sd, possibly after the caller has freed its section.
        if (dump) o->sd[i].control = k->off[i + 1] > k->off[i] ? k->ctl + k->off[i] : NULL;
    }
    if (unseen) save_program(k, n, sd);
    nvn_pk_publish(p, k);
    OLOG("ProgramSetShaders %p n=%d data0=%#llx", (void *)p, n, n ? (unsigned long long)sd[0].data : 0ull);
    mtl_prog_prefetch(o);   // its libraries load in the background now, not at its first draw
    return 1;
}

// ---------- Sync / events ----------
NVN(nvnSyncInitialize, NVNboolean, NVNsync *s, NVNdevice *d) { (void)d; *(sync_t *)s = (sync_t){MAGIC('S', 'Y', 'N', 'C'), 0, 0}; return 1; }
NVN(nvnSyncFinalize, void, NVNsync *s) { ((sync_t *)s)->magic = 0; }
NVN(nvnSyncSetDebugLabel, void, NVNsync *s, const char *l) { (void)s; (void)l; }
// Fence = "all commands previously submitted to the queue have completed": record the fence value of the most recent submit
// A queue's sync covers that queue's commands (NVN orders queues only through syncs): its last submission's fence, not the last any queue reserved. With the last reserved,
// Ocarina of Time's main-queue sync could land on its other queue's submission that waits for an event the game sets only after that sync's wait: the game waited for the
// gated work, a CPU wait opened the gate before the game had written its data, and vegetation blinked and the screen flashed white in Zora's Domain (2026-12-06; the two
// queues submit from two threads, so a quarter of frames). DM_NVN_SYNC_ANY_QUEUE=1: the last fence any queue reserved, as before
NVN(nvnQueueFenceSync, void, NVNqueue *q, NVNsync *s, NVNsyncCondition c, int f) {
    (void)c; (void)f; static int any = -1; if (any < 0) { const char *e = getenv("DM_NVN_SYNC_ANY_QUEUE"); any = e && *e == '1'; }
    ((sync_t *)s)->fenced = 1; ((sync_t *)s)->fence = any ? mtl_last_fence() : ((const queue_t *)q)->last_fence;
}
// A sync object that was never fenced fails at once, whatever the timeout (the console's driver, read in SDK 21); a fenced one is released only after the GPU has actually completed up to that fence value
// The Android replay (vka_worker.c) orders the queue's later work after the fence's submission; a sync not fenced yet passes at once, as a snapshot of nothing to wait for (the
// SDK's semantics: DRAGON BALL Sparking! ZERO waits on its own queue before that queue's first fence of the sync, upstream 9b69d27d)
__attribute__((weak)) void mtl_queue_wait_fence(uint64_t serial, uint64_t fence) { (void)serial; (void)fence; }
__attribute__((weak)) void mtl_event_cpu_signal(void) {}
NVN(nvnQueueWaitSync, NVNboolean, NVNqueue *q, const NVNsync *s) {
    const sync_t *o = (const sync_t *)s; static int once;
    if (!o->fenced) { if (!once++) LOGQ(nvn, "[nvn] QueueWaitSync: the sync object has no fence yet: the wait passes"); return 1; }
    pthread_mutex_lock(&g_sub_mu); mtl_queue_wait_fence(((const queue_t *)q)->serial, o->fence); pthread_mutex_unlock(&g_sub_mu);
    return 1;
}
// ZCull data: the host does no ZCull, so there is nothing to save / restore
NVN(nvnCommandBufferRestoreZCullData, void, NVNcommandBuffer *c, NVNbufferAddress a, size_t n) { (void)c; (void)a; (void)n; }
NVN(nvnCommandBufferSaveZCullData, void, NVNcommandBuffer *c, NVNbufferAddress a, size_t n) { (void)c; (void)a; (void)n; }
// The stencil test ZCull's stencil cull assumes (a stencil function, then its reference and mask): only a hint for culling ahead of the real stencil test, which the draws'
// depth-stencil state still does. The host does no ZCull, so there is nothing to set (Donkey Kong Bananza: EQUAL, 0xff)
NVN_NOPROTO(nvnCommandBufferSetStencilCullCriteria, void, NVNcommandBuffer *c, int func, int ref) { (void)c; (void)func; (void)ref; }
_Atomic uint64_t g_sync_ns;
// The last fence reserved at each of the last two presents ([0] the latest; nvnQueuePresentTexture). A poll (timeout 0) on work fenced at or before [1] asks about work two
// frames old, which the console's GPU has long finished, and so does a poll on a sync whose polls have failed for two presents: when ours has not, the poll waits until it is done (DM_NVN_POLL_WAIT=0: answer at once, as before). The cap only
// keeps a fence that waits on the game itself (a submission parked on an event the game signals later) from hanging it: a hitch, never the answer "not done"
// Metroid Prime 4 keeps three GPU-timer queries in flight and takes a free one each frame without checking: a result still pending three frames on emptied its pool (crash)
_Atomic uint64_t g_pres_fence[2], g_pres_n;
enum { POLL_WAIT_NS = 250000000, POLL_RING = 16 };
// The last failed waits, for the crash report (poll_explain, in the signal handler: read without a lock). why: u never fenced, n a poll on work under two presents old
// (answered at once), w still not done after the poll's wait, b a blocking wait that timed out
static struct { const void *sync; uint64_t fence, pres1, pres0, last, pres_n, waited_ns; char why; } g_poll_ring[POLL_RING];
static _Atomic unsigned g_poll_n;
static void poll_note(const sync_t *o, char why, uint64_t waited_ns) {
    unsigned k = atomic_fetch_add_explicit(&g_poll_n, 1, memory_order_relaxed) % POLL_RING;
    g_poll_ring[k].sync = o; g_poll_ring[k].fence = o->fence; g_poll_ring[k].pres1 = atomic_load(&g_pres_fence[1]); g_poll_ring[k].pres0 = atomic_load(&g_pres_fence[0]);
    g_poll_ring[k].last = mtl_last_fence(); g_poll_ring[k].pres_n = atomic_load(&g_pres_n); g_poll_ring[k].waited_ns = waited_ns; g_poll_ring[k].why = why;
}
static void poll_explain(void *addr) {
    (void)addr; unsigned n = atomic_load(&g_poll_n); if (!n) return;
    fprintf(stderr, "[dm] fault sync waits: %u failed in all; the last %u, oldest first (u never fenced, n a poll on work under two presents old, w not done after the poll's wait, "
                    "b a blocking wait timed out):\n", n, n < POLL_RING ? n : POLL_RING);
    for (unsigned i = n > POLL_RING ? n - POLL_RING : 0; i < n; i++) { unsigned k = i % POLL_RING;
        fprintf(stderr, "[dm]   %c sync %p fence %llu at present %llu (reserved at the last two presents %llu, %llu; last reserved %llu), waited %.1f ms\n", g_poll_ring[k].why, g_poll_ring[k].sync,
                (unsigned long long)g_poll_ring[k].fence, (unsigned long long)g_poll_ring[k].pres_n, (unsigned long long)g_poll_ring[k].pres1, (unsigned long long)g_poll_ring[k].pres0,
                (unsigned long long)g_poll_ring[k].last, g_poll_ring[k].waited_ns / 1e6); }
}
NVN(nvnSyncWait, NVNsyncWaitResult, const NVNsync *s, uint64_t timeout) {
    const sync_t *o = (const sync_t *)s;
    { static _Atomic int reg; if (!atomic_load_explicit(&reg, memory_order_relaxed) && !atomic_exchange(&reg, 1)) dm_fault_explain_register(poll_explain); }
    if (!o->fenced) { atomic_fetch_add_explicit(&nvn_sync_wait_n[3], 1, memory_order_relaxed); poll_note(o, 'u', 0); return NVN_SYNC_WAIT_RESULT_FAILED; }
    int (*w)(uint64_t, uint64_t) = o->fenced == 2 ? mtl_wait_acq : mtl_wait;
    if (w(o->fence, 0)) { atomic_fetch_add_explicit(&nvn_sync_wait_n[0], 1, memory_order_relaxed); return NVN_SYNC_WAIT_RESULT_ALREADY_SIGNALED; }
    int poll = !timeout, old = 0;
    if (poll && o->fenced == 1) {   // two presents on: the work was fenced two presents ago, or this sync has failed its polls since (its FenceSync went to the queue late)
        // A sync's first failed poll on its current fence: the present count then (+1), in a small table by address (sync_t is 16 bytes, the capture format's)
        // ponytail: 64 slots by hash, a collision restarts the count (the wait comes up to two presents later); a table per device if games poll more syncs
        static struct { const void *s; uint64_t fence, pres; } ff[64];
        uint64_t pn = atomic_load_explicit(&g_pres_n, memory_order_relaxed) + 1; unsigned h = (unsigned)(((uintptr_t)o >> 4) * 0x9E3779B1u) >> 26;
        if (ff[h].s != o || ff[h].fence != o->fence) { ff[h].s = o; ff[h].fence = o->fence; ff[h].pres = pn; }
        old = o->fence <= atomic_load_explicit(&g_pres_fence[1], memory_order_relaxed) || pn >= ff[h].pres + 2;
    }
    if (old) {
        static _Atomic unsigned nl; static int on = -1; if (on < 0) { const char *e = getenv("DM_NVN_POLL_WAIT"); on = !e || *e != '0'; }
        unsigned k = atomic_fetch_add_explicit(&nl, 1, memory_order_relaxed);
        if (k < 16 || !(k & (k - 1))) LOG("[nvn] late poll %u: sync %p fence %llu, not done two presents on (reserved at them %llu, %llu; now %llu)%s", k + 1, (const void *)o, (unsigned long long)o->fence,
                                          (unsigned long long)atomic_load(&g_pres_fence[1]), (unsigned long long)atomic_load(&g_pres_fence[0]), (unsigned long long)mtl_last_fence(), on ? ": waiting until it is done" : "");
        if (on) timeout = POLL_WAIT_NS;
    }
    if (!timeout) {   // (the ring skips the newest frame's work, which fails a poll every frame)
        atomic_fetch_add_explicit(&nvn_sync_wait_n[2], 1, memory_order_relaxed);
        if (o->fence <= atomic_load_explicit(&g_pres_fence[0], memory_order_relaxed)) poll_note(o, 'n', 0);
        return NVN_SYNC_WAIT_RESULT_TIMEOUT_EXPIRED;
    }
    uint64_t t0 = now_ns(); int ok = w(o->fence, timeout); uint64_t waited = now_ns() - t0; atomic_fetch_add(&g_sync_ns, waited);   // the frame's blocked SyncWait time (@sync_ms)
    atomic_fetch_add_explicit(&nvn_sync_wait_n[ok ? 1 : 2], 1, memory_order_relaxed);
    if (!ok) poll_note(o, poll ? 'w' : 'b', waited);
    return ok ? NVN_SYNC_WAIT_RESULT_CONDITION_SATISFIED : NVN_SYNC_WAIT_RESULT_TIMEOUT_EXPIRED;
}
NVN(nvnEventBuilderSetDefaults, void, NVNeventBuilder *b) { memset(b, 0, sizeof(ev_builder_t)); }
NVN(nvnEventBuilderSetStorage, void, NVNeventBuilder *b, const NVNmemoryPool *p, int64_t off) { *(ev_builder_t *)b = (ev_builder_t){(const pool_t *)p, off}; }
NVN_NOPROTO(nvnEventBuilderGetStorage, NVNmemoryPool *, const NVNeventBuilder *b, int64_t *offset) {
    const ev_builder_t *e = (const ev_builder_t *)b;
    *offset = e->off;
    return (NVNmemoryPool *)e->pool;
}
NVN(nvnEventInitialize, NVNboolean, NVNevent *e, const NVNeventBuilder *b) {
    const ev_builder_t *s = (const ev_builder_t *)b;
    if (!s->pool || !s->pool->mem) { LOG("[RED] EventInitialize has no storage"); return 0; }
    *(ev_t *)e = (ev_t){MAGIC('E', 'V', 'N', 'T'), (volatile uint32_t *)(s->pool->mem + s->off), s->pool, s->off}; return 1;
}
// Assassin's Creed Revelations asks an event for its storage and maps that pool at start-up; a null pool crashed it in MemoryPoolMap
NVN_NOPROTO(nvnEventGetMemoryPool, NVNmemoryPool *, const NVNevent *e) { return (NVNmemoryPool *)((const ev_t *)e)->pool; }
NVN_NOPROTO(nvnEventGetMemoryOffset, int64_t, const NVNevent *e) { return ((const ev_t *)e)->off; }
NVN(nvnEventFinalize, void, NVNevent *e) { ((ev_t *)e)->magic = 0; }
NVN(nvnEventGetValue, uint32_t, const NVNevent *e) { return *((const ev_t *)e)->val; }
static void ev_signal(const ev_t *e, int mode, uint32_t v) { if (mode == NVN_EVENT_SIGNAL_MODE_ADD) __atomic_fetch_add(e->val, v, __ATOMIC_RELEASE); else __atomic_store_n(e->val, v, __ATOMIC_RELEASE); }   // (atomic: the completion of a GPU signal can add at the same time)
NVN(nvnEventSignal, void, NVNevent *e, NVNeventSignalMode m, uint32_t v) { ev_signal((const ev_t *)e, m, v); mtl_event_cpu_signal(); }
NVN(nvnQueueBuilderSetDefaults, void, NVNqueueBuilder *b) {
    memset((uint8_t *)b + offsetof(queue_builder_t, flags), 0, sizeof(queue_builder_t) - offsetof(queue_builder_t, flags));
    QB(b)->priority = 100;
    QB(b)->cmd_sz = 65536; QB(b)->comp_sz = 262144; QB(b)->ctl_sz = 16384; QB(b)->flush = 4096;   // Device defaults
}
NVN(nvnQueueBuilderSetDevice, void, NVNqueueBuilder *b, NVNdevice *d) { QB(b)->dev = d; }
NVN(nvnQueueBuilderSetFlags, void, NVNqueueBuilder *b, int f) { QB(b)->flags = f; }
NVN(nvnQueueBuilderSetCommandMemorySize, void, NVNqueueBuilder *b, size_t n) { QB(b)->cmd_sz = (uint32_t)n; QB(b)->cmd_set = 1; }
NVN(nvnQueueBuilderSetComputeMemorySize, void, NVNqueueBuilder *b, size_t n) { QB(b)->comp_sz = (uint32_t)n; QB(b)->comp_set = 1; }
NVN(nvnQueueBuilderSetControlMemorySize, void, NVNqueueBuilder *b, size_t n) { QB(b)->ctl_sz = (uint32_t)n; QB(b)->ctl_set = 1; }
// The driver stores each block size in 32 bits. An explicit zero overrides
// the device default. Without a ray execution backend there is no RT block
// in the host allocation, and reservation alone never increments usage.
NVN_NOPROTO(nvnQueueBuilderSetRayTracingMemorySize, void, NVNqueueBuilder *b, uint32_t bytes) {
    QB(b)->rt_sz = bytes; QB(b)->rt_set = 1;
}
NVN_NOPROTO(nvnQueueBuilderGetRayTracingMemorySize, NVNboolean, const NVNqueueBuilder *b, uint32_t *bytes) {
    *bytes = QB(b)->rt_sz;
    return QB(b)->rt_set;
}
NVN_NOPROTO(nvnQueueGetTotalRayTracingMemoryUsed, size_t, NVNqueue *q) {
    return ((const queue_t *)q)->rt_used;
}
NVN(nvnQueueBuilderSetCommandFlushThreshold, void, NVNqueueBuilder *b, size_t n) { QB(b)->flush = (uint32_t)n; QB(b)->flush_set = 1; }
// Queue memory: the sum of the command + compute + control blocks rounded to 4 KiB (the host does not use it; the game only needs to allocate this size)
NVN(nvnQueueBuilderGetQueueMemorySize, size_t, const NVNqueueBuilder *b) {
    const queue_builder_t *o = (const queue_builder_t *)b;
    return ((size_t)o->cmd_sz + o->comp_sz + o->ctl_sz + 4095) & ~(size_t)4095;
}
NVN(nvnQueueBuilderSetQueueMemory, void, NVNqueueBuilder *b, void *m, size_t n) { QB(b)->mem = m; QB(b)->mem_sz = (uint32_t)n; }
NVN_NOPROTO(nvnQueueBuilderSetQueuePriority, void, NVNqueueBuilder *b, int prio) { QB(b)->priority = prio; }
NVN_NOPROTO(nvnQueueBuilderGetQueuePriority, int, const NVNqueueBuilder *b) { return QB(b)->priority; }
NVN_NOPROTO(nvnQueueBuilderGetDevice, NVNdevice *, const NVNqueueBuilder *b) { return QB(b)->dev; }
NVN_NOPROTO(nvnQueueBuilderGetFlags, int, const NVNqueueBuilder *b) { return (int)QB(b)->flags; }
NVN_NOPROTO(nvnQueueBuilderGetMemory, void *, const NVNqueueBuilder *b) { return QB(b)->mem; }
NVN_NOPROTO(nvnQueueBuilderGetMemorySize, uint32_t, const NVNqueueBuilder *b) { return QB(b)->mem_sz; }
// Queries expose explicit requests. The allocation estimate also uses device defaults.
NVN_NOPROTO(nvnQueueBuilderGetCommandMemorySize, NVNboolean, const NVNqueueBuilder *b, uint32_t *bytes) {
    *bytes = QB(b)->cmd_set ? QB(b)->cmd_sz : 0;
    return QB(b)->cmd_set;
}
NVN_NOPROTO(nvnQueueBuilderGetComputeMemorySize, NVNboolean, const NVNqueueBuilder *b, uint32_t *bytes) {
    *bytes = QB(b)->comp_set ? QB(b)->comp_sz : 0;
    return QB(b)->comp_set;
}
NVN_NOPROTO(nvnQueueBuilderGetControlMemorySize, NVNboolean, const NVNqueueBuilder *b, uint32_t *bytes) {
    *bytes = QB(b)->ctl_set ? QB(b)->ctl_sz : 0;
    return QB(b)->ctl_set;
}
NVN_NOPROTO(nvnQueueBuilderGetCommandFlushThreshold, NVNboolean, const NVNqueueBuilder *b, uint32_t *bytes) {
    *bytes = QB(b)->flush_set ? QB(b)->flush : 0;
    return QB(b)->flush_set;
}
NVN(nvnQueueInitialize, NVNboolean, NVNqueue *q, const NVNqueueBuilder *b) {
    NVNdevice *d = ((const queue_builder_t *)b)->dev;
    // NVN emits SET_WINDOW_ORIGIN / FLIP_Y into the queue's initial GPU state.
    // Changing the device origin later changes viewport construction, but does
    // not rewrite that queue state (Xenoblade 2 creates its queue first).
    *(queue_t *)q = (queue_t){MAGIC('Q', 'U', 'E', 'U'), d, 0,
                            !d || ((const dev_t_ *)d)->origin == NVN_WINDOW_ORIGIN_MODE_LOWER_LEFT, new_serial()};
    OLOG("QueueInitialize %p", (void *)q); return 1;
}
NVN(nvnQueueFinalize, void, NVNqueue *q) {
    pthread_mutex_lock(&g_sub_mu); mtl_queue_forget(((queue_t *)q)->serial); ((queue_t *)q)->magic = 0; pthread_mutex_unlock(&g_sub_mu);
}
NVN(nvnQueueGetError, NVNqueueGetErrorResult, NVNqueue *q, NVNqueueErrorInfo *info) {
    (void)q; if (info) memset(info, 0, sizeof *info); return NVN_QUEUE_GET_ERROR_RESULT_GPU_NO_ERROR;
}
NVN(nvnQueueFlush, void, NVNqueue *q) { (void)q; }
// This queue's commands only (the console's driver fences the queue and waits for that): another queue may be waiting for an event this thread sets next
NVN(nvnQueueFinish, void, NVNqueue *q) {
    atomic_fetch_add_explicit(&nvn_sync_wait_n[4], 1, memory_order_relaxed);
    mtl_wait(((const queue_t *)q)->last_fence, UINT64_MAX);
}

// ---------- Lifecycle: dm_gfx_suspend (equivalent to Switch suspend) ----------
// on=1: subsequent submits / presents block until on=0; before returning, wait for in-progress submit / present calls to exit and for all in-flight GPU work to complete.
__attribute__((weak)) void dm_keys_stop(void) {}   // hle_hid.c: drop the remaining DM_KEYS steps (DM_MARK_KEYS_STOP; the graphics unit tests have no scripted input)
__attribute__((weak)) void dm_vk_drain(void) {}
__attribute__((weak)) void dm_gl_drain(void) {}
// Raised at each resume: the frame step takes the frame that spans the pause as a stall and owes none of its time (fstep_tick, nvn_fstep.h settle; upstream nxnative 6ef18a1f,
// Banana Native #612). Android pauses here when the app leaves the screen (input_android.c) and for the system's overlays (hle_oe.c). Raised at the suspend too: Android
// wakes the guest before it resumes graphics, so a frame started in between still sees a new value
_Atomic uint64_t g_fs_settle_seq;
void dm_gfx_suspend(int on) {
    atomic_fetch_add(&g_fs_settle_seq, 1);
    pthread_mutex_lock(&nvn_susp_mu);
    nvn_susp = on != 0;
    if (on) while (nvn_inflight_api) pthread_cond_wait(&nvn_susp_cv, &nvn_susp_mu);
    else pthread_cond_broadcast(&nvn_susp_cv);
    pthread_mutex_unlock(&nvn_susp_mu);
    if (on) { dm_vk_drain(); dm_gl_drain(); mtl_drain(); LOGQ(nvn, "[nvn] graphics suspended: in-flight GPU work drained"); } else LOGQ(nvn, "[nvn] graphics resumed");   // the Vulkan and GL queues first: presents on the NVN queue wait for their frames
}

// One submission at a time: Fire Emblem: Three Houses initializes two queues and
// submits on both from two threads; the second submission arrived while the first was replaying and the host stopped with "submit re-entered" at the ninth frame. NVN orders work on different queues only
// through syncs, so replaying the two queues' submissions in lock order is one valid order.
// The first submission's prepare step (mtl_prepare: the prewarm and the pipeline prebuild) loads shaders and builds pipelines and submits no GPU work, so it runs under the lock but outside the
// graphics gate: inside it, going to the background meanwhile (dm_gfx_suspend, on the main thread) waited for it, minutes on a first start. It stays host work for the guest scheduler. The lock
// comes before the gate: a second submission waiting for it must not count as in flight, or the suspend waits for it while the first waits to enter the closed gate holding the lock
NVN(nvnQueueSubmitCommands, void, NVNqueue *q, int n, const NVNcommandHandle *h) {
    dm_host_mutex_lock(&g_sub_mu);
    dm_host_work++; mtl_prepare(); dm_host_work--;
    gfx_enter();
    uint64_t t0 = now_ns(), c0 = plat_clock_ns(CLOCK_THREAD_CPUTIME_ID), i0, y0, s0 = thr_sys_ns(); thr_counts(&i0, &y0);
    ((queue_t *)q)->submits++;
    mtl_queue_activate(((const queue_t *)q)->serial);
    mtl_set_queue_origin_lower_left(((const queue_t *)q)->origin_ll);
    nvn_cap_submit(n, (const uint64_t *)h);   // DM_NVN_CAPTURE (vka_capture.c)
    mtl_sub_begin();
    ft_poll();
    mtl_sub_index((const uint64_t *)h, n);
    for (int i = 0; i < n; i++) { mtl_exec_rest((const uint64_t *)h + i + 1, n - i - 1); mtl_exec((const uint8_t *)h[i]); }
    mtl_exec_rest(NULL, 0);
    uint64_t f0 = mtl_last_fence(); mtl_sub_commit();
    if (mtl_last_fence() != f0) ((queue_t *)q)->last_fence = mtl_last_fence();   // (under g_sub_mu: this submission's fence; an empty one reserves none and keeps the last)
    pthread_mutex_unlock(&g_sub_mu);
    uint64_t dw = now_ns() - t0;
    atomic_fetch_add(&g_nvn_ns, dw); atomic_fetch_add(&g_sub_wall_ns, dw);
    uint64_t i1, y1; thr_counts(&i1, &y1); uint64_t dc = plat_clock_ns(CLOCK_THREAD_CPUTIME_ID) - c0, di = i1 - i0;
    atomic_fetch_add(&g_cum_sub_cyc, y1 - y0); atomic_fetch_add(&g_cum_sub_sys_ns, thr_sys_ns() - s0); atomic_fetch_add(&g_cum_sub_wall_ns, dw);
    atomic_fetch_add(&g_sub_cpu_ns, dc); atomic_fetch_add(&g_cum_sub_cpu_ns, dc);
    atomic_fetch_add(&g_sub_instr, di); atomic_fetch_add(&g_cum_sub_instr, di);
    gfx_leave();
}

// Commands that only affect GPU state / only execute on the GPU: the null device only counts them (the thunk has already counted)
static void nvn_nop(void) {}
static const char *const g_nops[] = {
};
// Float blend results past a format's range become its largest finite value instead of infinity (the driver sets one register: sdk+0x686920). Vulkan has no such switch and leaves the
// result to the GPU: runtime/vulkan/tests/t_vk_nvn.c "floatclamp" shows which of the two a driver does
NVN_NOPROTO(nvnCommandBufferSetFloatBlendClamp, void, NVNcommandBuffer *c, uint32_t en) { (void)c; if (en & 0xff) ONCE_LOGQ(nvn, "SetFloatBlendClamp on: float blend results past the format's range are the driver's"); }
// Subroutines: the values choose among the functions a program's linkage maps name. A program with such maps is refused (below and ProgramInitializeFromBuilder), so on every program the
// host accepts there is nothing to choose. The driver answers 0 for a linkage it does not take
NVN_NOPROTO(nvnCommandBufferSetProgramSubroutines, void, NVNcommandBuffer *c, NVNprogram *p, NVNshaderStage st, int first, int n, const int *v) {
    (void)c; (void)p; (void)v; if (n > 0) ONCE_LOG("[RED] SetProgramSubroutines stage %d, %d values from %d: no program with subroutines is linked", (int)st, n, first);
}
NVN_NOPROTO(nvnProgramSetSubroutineLinkage, NVNboolean, NVNprogram *p, int n, const NVNsubroutineLinkageMapPtr *maps) {
    (void)p; if (n > 0 && maps) ONCE_LOG("[RED] ProgramSetSubroutineLinkage: %d subroutine maps are not linked: refused", n);
    return 0;
}
static const float hdr_display_defaults[HDR_DISPLAY_N] = {.64f, .33f, .30f, .60f, .15f, .06f, .3127f, .329f, .03f, 1000.f};
NVN_NOPROTO(nvnWindowBuilderSetHdrDisplayMetadata, void, NVNwindowBuilder *b,
            float rx, float ry, float gx, float gy, float bx, float by, float wx, float wy, float min_lum, float max_lum) {
    const float v[HDR_DISPLAY_N] = {rx, ry, gx, gy, bx, by, wx, wy, min_lum, max_lum};
    memcpy(WB_DISPLAY(b), v, sizeof v);
    ((win_builder_t *)b)->has_display = 1;
}
NVN_NOPROTO(nvnWindowBuilderGetHdrDisplayMetadata, void, const NVNwindowBuilder *b,
            float *rx, float *ry, float *gx, float *gy, float *bx, float *by, float *wx, float *wy, float *min_lum, float *max_lum) {
    float *const out[HDR_DISPLAY_N] = {rx, ry, gx, gy, bx, by, wx, wy, min_lum, max_lum};
    const float *v = ((const win_builder_t *)b)->has_display ? WB_DISPLAY(b) : hdr_display_defaults;
    for (int i = 0; i < HDR_DISPLAY_N; i++) memcpy(out[i], &v[i], sizeof v[i]);
}
// How long an acquire may wait for a texture, in nanoseconds (-1, the default: without end). The console's driver stores it in the builder and the window and hands it back
// (sdk+0x66d2d0, +0x66d380, +0x66d6b0, +0x66d770). An acquire here waits for the display's own pace alone and always hands out a texture, so nothing times out
enum { WB_TIMEOUT_AT = 0x68 };   // behind the display's values
NVN_NOPROTO(nvnWindowBuilderSetAcquireTimeout, void, NVNwindowBuilder *b, uint64_t ns) { memcpy((uint8_t *)b + WB_TIMEOUT_AT, &ns, 8); ((win_builder_t *)b)->has_timeout = 1; }
NVN_NOPROTO(nvnWindowBuilderGetAcquireTimeout, uint64_t, const NVNwindowBuilder *b) { uint64_t ns = UINT64_MAX; if (((const win_builder_t *)b)->has_timeout) memcpy(&ns, (const uint8_t *)b + WB_TIMEOUT_AT, 8); return ns; }
NVN_NOPROTO(nvnWindowSetAcquireTimeout, void, NVNwindow *w, uint64_t ns) { memcpy(((win_ext_t *)w)->timeout, &ns, 8); ((win_t *)w)->has_timeout = 1; }
NVN_NOPROTO(nvnWindowGetAcquireTimeout, uint64_t, const NVNwindow *w) { uint64_t ns = UINT64_MAX; if (((const win_t *)w)->has_timeout) memcpy(&ns, ((const win_ext_t *)w)->timeout, 8); return ns; }
// How coverage scales colour when there are more raster samples than colour samples. The host draws with the colour samples alone, where the table has no use
NVN_NOPROTO(nvnCommandBufferBindCoverageModulationTable, void, NVNcommandBuffer *c, const float *t) { (void)c; if (t) ONCE_LOGQ(nvn, "coverage modulation table %g %g %g %g: no use without extra raster samples", t[0], t[1], t[2], t[3]); }
// Calls without a visible effect. The checkpoint calls only answer 1 in the console's own driver (sdk+0x64bf60 to +0x64bfd0). The precision bias counts for conservative
// rasterization alone and the subtile size is a cache hint. The queue's memory counters are for development: this queue uses none of the memory they count
#define ANSWERS(name, v) NVN_NOPROTO(name, uint64_t, void) { return v; }
ANSWERS(nvnCommandBufferInsertCheckpointStatic, 1) ANSWERS(nvnCommandBufferInsertCheckpointDynamic, 1) ANSWERS(nvnDeviceSetAutomaticCheckpointsEnable, 1)
ANSWERS(nvnDeviceSetAutomaticCheckpointsSamplingInterval, 1) ANSWERS(nvnDeviceSetAutomaticCheckpointsByDebugGroup, 1) ANSWERS(nvnDeviceSetAutomaticCheckpointsMask, 1)
ANSWERS(nvnDeviceSetCheckpointCallStacksEnable, 1) ANSWERS(nvnDeviceSetCheckpointMaxCallStacksDepth, 1)
ANSWERS(nvnCommandBufferSetSubpixelPrecisionBias, 0) ANSWERS(nvnCommandBufferOverrideSubtileSize, 0) ANSWERS(nvnDeviceApplyDeferredFinalizes, 0)
ANSWERS(nvnQueueGetTotalCommandMemoryUsed, 0) ANSWERS(nvnQueueGetTotalControlMemoryUsed, 0) ANSWERS(nvnQueueGetTotalComputeMemoryUsed, 0) ANSWERS(nvnQueueResetMemoryUsageCounts, 0)
#undef ANSWERS
// Display primaries, white point and luminance are independent of the content levels.
NVN_NOPROTO(nvnWindowSetHdrDisplayMetadata, void, NVNwindow *w,
            float rx, float ry, float gx, float gy, float bx, float by, float wx, float wy, float min_lum, float max_lum) {
    win_ext_t *o = (win_ext_t *)w;
    const float v[] = {rx, ry, gx, gy, bx, by, wx, wy, min_lum, max_lum};
    memcpy(o->display, v, sizeof v);
    o->base.has_display = 1;
}
NVN_NOPROTO(nvnWindowGetHdrDisplayMetadata, void, const NVNwindow *w,
            float *rx, float *ry, float *gx, float *gy, float *bx, float *by, float *wx, float *wy, float *min_lum, float *max_lum) {
    const win_ext_t *o = (const win_ext_t *)w;
    float v[10];
    memcpy(v, o->base.has_display ? o->display : hdr_display_defaults, sizeof v);
    *rx = v[0]; *ry = v[1];
    *gx = v[2]; *gy = v[3];
    *bx = v[4]; *by = v[5];
    *wx = v[6]; *wy = v[7];
    *min_lum = v[8]; *max_lum = v[9];
}
// Keep the caller stack for matrix columns, display luminance and the last
// three output pointers. The stack switch and timing wrappers forward registers only.
static int nvn_uses_stack_args(void *fn) {
    return fn == (void *)h_nvnWindowGetHdrDisplayMetadata ||
           fn == (void *)h_nvnWindowSetHdrDisplayMetadata ||
           fn == (void *)h_nvnWindowBuilderGetHdrDisplayMetadata ||
           fn == (void *)h_nvnWindowBuilderSetHdrDisplayMetadata ||
           fn == (void *)h_nvnDeviceConvertCooperativeVectorMatrix;
}
__attribute__((constructor)) static void nvn_nops_register(void) {
    // Empty implementations overwrite the unimplemented stubs after the slot table is initialized; a misspelled name (not in main's name table) reports a failure and aborts at startup
    nvn_init_slots();
    for (unsigned k = 0; k < sizeof g_nops / sizeof *g_nops; k++) {
        unsigned i = 0;
        while (i < NVN_NFUNC && strcmp(nvn_names[i], g_nops[k])) i++;
        if (i == NVN_NFUNC) die("NVN empty implementation %s is not in main's name table", g_nops[k]);
        if (nvn_slot[i].fn != (void *)nvn_unimpl_entry) die("NVN %s has an implementation and is also listed as an empty implementation", g_nops[k]);
        nvn_slot[i].fn = (void *)nvn_nop;
    }
    unsigned nnop = sizeof g_nops / sizeof *g_nops;
    // Implemented functions other than command recording (nvnCommandBuffer*, tens of thousands per frame, where the host only appends records) run on the big host stack: submit / present / object creation do GPU work, and a game thread's stack may be too small (see nvn_entry.S nvn_big_entry)
    unsigned nbig = 0;
    for (unsigned i = 0; i < NVN_NFUNC; i++)
        if (nvn_slot[i].fn != (void *)nvn_unimpl_entry &&
#if DM_RELEASE_DIAGNOSTICS_TRIAL
            // Detached diagnostics return directly without needing the large host stack.
            strcmp(nvn_names[i], "nvnDeviceSetDebugLabel") && strcmp(nvn_names[i], "nvnDeviceWalkDebugDatabase") &&
            strcmp(nvn_names[i], "nvnDeviceIsExternalDebuggerAttached") && strcmp(nvn_names[i], "nvnBufferGetDebugID") &&
            strcmp(nvn_names[i], "nvnTextureGetDebugID") && strcmp(nvn_names[i], "nvnSamplerGetDebugID") &&
#endif
            !nvn_uses_stack_args(nvn_slot[i].fn) && nvn_slot[i].fn != (void *)nvn_nop && strncmp(nvn_names[i], "nvnCommandBuffer", 16)) {
            nvn_big_real[i] = nvn_slot[i].fn; nvn_slot[i].fn = (void *)nvn_big_entry; nbig++;
        }
    // DM_NVN_PROF=1: implemented functions (except unimplemented stubs and present: present includes the display-link wait and is counted separately) get a timing wrapper, used to break down the time spent in the "translation layer recording phase"
    if (getenv("DM_NVN_PROF"))
        for (unsigned i = 0; i < NVN_NFUNC; i++)
            if (nvn_slot[i].fn != (void *)nvn_unimpl_entry &&
                !nvn_uses_stack_args(nvn_slot[i].fn) && strcmp(nvn_names[i], "nvnQueuePresentTexture")) {
                nvn_real[i] = nvn_slot[i].fn; nvn_slot[i].fn = (void *)nvn_prof_entry;
            }
    LOGQ(nvn, "[nvn] null device: %u names, %u implemented (%u semantic + %u empty, %u of them on the large host stack), the other %u go to the red-reporting stub",
        NVN_NFUNC, g_nsem + nnop, g_nsem, nnop, nbig, NVN_NFUNC - g_nsem - nnop);
}
// Whether late frames may raise the hold above the cap's vsyncs (profile fps_hold, DM_FPS_HOLD=on / off). Off for a game whose updates do not wait for the presents and step
// by the cap whatever the hold (Age of Calamity): holding frames there only paces the screen, and the device lowered the GPU clock to the longer hold, so frames got slower and
// the hold never came back (battle GPU 10 → 41 ms at the same draws, 20 fps at thermal state 0); off, each frame is shown as soon as it is ready
__attribute__((weak)) int dm_fps_hold60(void);   // hle_fpslock.c (weak: the gfx tests link no host): the Android launcher's Hold 60 fps (DM_FPS_HOLD60, live from the in-game panel)

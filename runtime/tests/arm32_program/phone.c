// The test program as a game of its own: the names a start needs of an SDK, the loader and kernel checks (main.c, threads.c), then a picture through NVN until it is closed:
// a colour that changes and a white square that moves to the right. No shaders. build.py makes a dump of it for the app
#include "gpu/nvn.h"
#include "gpu/nvn_protos.h"
typedef unsigned u32;
u32 run(u32 tls), threads(void), read_tls(void);
void *malloc(u32 n);
void _init_libc0(void) {}
void _init_libc1(void) {}
void _init_libc2(void) {}
void nnosInitialize(u32 thread, u32 arg) { (void)thread; (void)arg; }
void nninitInitializeSdkModule(void) {}
void nninitStartup(void) {}
void _ZN2nn2os11SetHostArgcEi(int n) { (void)n; }
void _ZN2nn2os11SetHostArgvEPPc(char **v) { (void)v; }
void _ZN2nn2vi10InitializeEv(void);
u32 _ZN2nn2vi18OpenDefaultDisplayEPPNS0_7DisplayE(void **), _ZN2nn2vi11CreateLayerEPPNS0_5LayerEPNS0_7DisplayE(void **, void *), _ZN2nn2vi15GetNativeWindowEPPvPNS0_5LayerE(void **, void *);
PFNNVNGENERICFUNCPTRPROC nvnBootstrapLoader(const char *);

static void say(const char *what, u32 v) {
    static char line[96]; int n = 0; for (const char *p = "arm32 test program: "; *p; p++) line[n++] = *p;
    for (; *what; what++) line[n++] = *what;
    for (int i = 28; i >= 0; i -= 4) line[n++] = "0123456789abcdef"[v >> i & 15];
    register const char *r0 __asm__("r0") = line; register u32 r1 __asm__("r1") = (u32)n; __asm__ volatile("svc 0x27" : "+r"(r0), "+r"(r1) :: "r2", "r3", "memory", "cc");
}

enum { WIDE = 1280, HIGH = 720, BACKS = 3, COMMANDS = 0x10000, CONTROL = 0x4000, POOL = 0xE00000 };
static PFNNVNDEVICEGETPROCADDRESSPROC g_proc;
static _Alignas(16) NVNdevice g_device; static _Alignas(16) NVNqueue g_queue; static _Alignas(16) NVNmemoryPool g_pool; static _Alignas(16) NVNtexture g_back[BACKS];
static _Alignas(16) NVNwindow g_window; static _Alignas(16) NVNcommandBuffer g_commands; static _Alignas(16) NVNsync g_free, g_done[BACKS];
static _Alignas(4096) unsigned char g_control[BACKS][CONTROL];
#define P(name) ((NVNT_##name)g_proc(&g_device, #name))
#define NEED(what, ok) do { if (!(ok)) { say(what " failed ", 0); return; } } while (0)

void _ZN2nn5audio17SetVoicePlayStateEPNS0_9VoiceTypeENS1_9PlayStateE(int *, int), _ZN2nn5audio36ReleaseAudioOutputDeviceNotificationEPNS_2os11SystemEventE(u32 *);
u32 _ZN2nn5audio36AcquireAudioOutputDeviceNotificationEPNS_2os11SystemEventE(u32 *);
static u32 back_into_the_sdk(void) {   // calls the host answers with the help of the SDK's own code (phone_sdk.c)
    static int voice; static u32 ev[16]; u32 bad = 0;
    _ZN2nn5audio17SetVoicePlayStateEPNS0_9VoiceTypeENS1_9PlayStateE(&voice, 2); if (voice != 42) bad |= 1;
    if (_ZN2nn5audio36AcquireAudioOutputDeviceNotificationEPNS_2os11SystemEventE(ev) || !ev[0]) bad |= 2;
    _ZN2nn5audio36ReleaseAudioOutputDeviceNotificationEPNS_2os11SystemEventE(ev); if (ev[0] != 0x77) bad |= 4;
    return bad;
}

static void picture(void) {
    void *display = 0, *layer = 0, *native = 0;
    _ZN2nn2vi10InitializeEv();
    NEED("display", !_ZN2nn2vi18OpenDefaultDisplayEPPNS0_7DisplayE(&display) && !_ZN2nn2vi11CreateLayerEPPNS0_5LayerEPNS0_7DisplayE(&layer, display) && !_ZN2nn2vi15GetNativeWindowEPPvPNS0_5LayerE(&native, layer));
    g_proc = (PFNNVNDEVICEGETPROCADDRESSPROC)nvnBootstrapLoader("nvnDeviceGetProcAddress"); NEED("nvn", g_proc);
    NVNdeviceBuilder db; P(nvnDeviceBuilderSetDefaults)(&db); P(nvnDeviceBuilderSetFlags)(&db, 0); NEED("device", P(nvnDeviceInitialize)(&g_device, &db));
    int major = 0, minor = 0; P(nvnDeviceGetInteger)(&g_device, NVN_DEVICE_INFO_GLSLC_MAX_SUPPORTED_GPU_CODE_MAJOR_VERSION, &major); P(nvnDeviceGetInteger)(&g_device, NVN_DEVICE_INFO_GLSLC_MAX_SUPPORTED_GPU_CODE_MINOR_VERSION, &minor);
    say("newest shader code as the SDK says, wrong ones ", major != 0x7001 || minor != 0x7002);
    unsigned char *memory = (unsigned char *)(((u32)malloc(POOL + 0x10000) + 0xFFFF) & ~0xFFFFu);
    NVNmemoryPoolBuilder pb; P(nvnMemoryPoolBuilderSetDevice)(&pb, &g_device); P(nvnMemoryPoolBuilderSetDefaults)(&pb);
    P(nvnMemoryPoolBuilderSetFlags)(&pb, NVN_MEMORY_POOL_FLAGS_CPU_UNCACHED | NVN_MEMORY_POOL_FLAGS_GPU_CACHED); P(nvnMemoryPoolBuilderSetStorage)(&pb, memory, POOL); NEED("pool", P(nvnMemoryPoolInitialize)(&g_pool, &pb));
    NVNqueueBuilder qb; P(nvnQueueBuilderSetDevice)(&qb, &g_device); P(nvnQueueBuilderSetDefaults)(&qb); NEED("queue", P(nvnQueueInitialize)(&g_queue, &qb));
    u32 at = BACKS * COMMANDS; NVNtexture *backs[BACKS];
    for (int i = 0; i < BACKS; i++) {
        NVNtextureBuilder b; P(nvnTextureBuilderSetDevice)(&b, &g_device); P(nvnTextureBuilderSetDefaults)(&b); P(nvnTextureBuilderSetTarget)(&b, NVN_TEXTURE_TARGET_2D); P(nvnTextureBuilderSetLevels)(&b, 1);
        P(nvnTextureBuilderSetFlags)(&b, NVN_TEXTURE_FLAGS_DISPLAY | NVN_TEXTURE_FLAGS_COMPRESSIBLE); P(nvnTextureBuilderSetSize2D)(&b, WIDE, HIGH); P(nvnTextureBuilderSetFormat)(&b, NVN_FORMAT_RGBA8);
        u32 align = (u32)P(nvnTextureBuilderGetStorageAlignment)(&b), size = (u32)P(nvnTextureBuilderGetStorageSize)(&b); at = (at + align - 1) & ~(align - 1);
        NEED("texture size", at + size <= POOL); P(nvnTextureBuilderSetStorage)(&b, &g_pool, (ptrdiff_t)at); at += size; backs[i] = &g_back[i]; NEED("texture", P(nvnTextureInitialize)(backs[i], &b));
        NEED("sync", P(nvnSyncInitialize)(&g_done[i], &g_device));
    }
    NVNwindowBuilder wb; P(nvnWindowBuilderSetDevice)(&wb, &g_device); P(nvnWindowBuilderSetDefaults)(&wb); P(nvnWindowBuilderSetNativeWindow)(&wb, (NVNnativeWindow)native); P(nvnWindowBuilderSetTextures)(&wb, BACKS, backs);
    NEED("window", P(nvnWindowInitialize)(&g_window, &wb) && P(nvnSyncInitialize)(&g_free, &g_device)); P(nvnWindowSetPresentInterval)(&g_window, 1);
    NVNcommandBuffer *c = &g_commands; NEED("command buffer", P(nvnCommandBufferInitialize)(c, &g_device));
    say("drawing ", 0);
    for (u32 frame = 0;; frame++) {
        int image = 0, slot = (int)(frame % BACKS); if (P(nvnWindowAcquireTexture)(&g_window, &g_free, &image) != NVN_WINDOW_ACQUIRE_TEXTURE_RESULT_SUCCESS) { say("no window texture ", frame); return; }
        if (frame >= BACKS) P(nvnSyncWait)(&g_done[slot], ~0ull);
        P(nvnCommandBufferAddCommandMemory)(c, &g_pool, slot * COMMANDS, COMMANDS); P(nvnCommandBufferAddControlMemory)(c, g_control[slot], CONTROL); P(nvnCommandBufferBeginRecording)(c);
        const NVNtexture *target[1] = {&g_back[image]}; P(nvnCommandBufferSetRenderTargets)(c, 1, target, 0, 0, 0);
        u32 step = frame % 256; float up = (float)step / 255; const float ground[4] = {up * 0.5f, 0.2f, 0.6f - up * 0.5f, 1}, white[4] = {1, 1, 1, 1};
        P(nvnCommandBufferSetScissor)(c, 0, 0, WIDE, HIGH); P(nvnCommandBufferClearColor)(c, 0, ground, NVN_CLEAR_COLOR_MASK_RGBA);
        P(nvnCommandBufferSetScissor)(c, (int)step * 4, 260, 200, 200); P(nvnCommandBufferClearColor)(c, 0, white, NVN_CLEAR_COLOR_MASK_RGBA);
        NVNcommandHandle list = P(nvnCommandBufferEndRecording)(c);
        P(nvnQueueWaitSync)(&g_queue, &g_free); P(nvnQueueSubmitCommands)(&g_queue, 1, &list); P(nvnQueueFenceSync)(&g_queue, &g_done[slot], NVN_SYNC_CONDITION_ALL_GPU_COMMANDS_COMPLETE, 0);
        P(nvnQueuePresentTexture)(&g_queue, &g_window, image);
        if (frame % 300 == 0) say("frame ", frame);
    }
}

void nnMain(void) {
    say("loader checks, wrong ones ", run(read_tls()) & ~(1u << 13));   // 13: the clock of the Mac's test
    say("kernel checks, wrong ones ", threads());
    say("calls back into the SDK, wrong ones ", back_into_the_sdk());
    picture();
    say("stopped ", 0);
}

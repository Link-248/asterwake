// Games that draw with OpenGL (EGL and desktop OpenGL 3.2 to 4.5, shaders as text). Mesa's Zink turns OpenGL into Vulkan and runs on the renderer's own device through vka_guestvk.c, so window images,
// pacing and memory limits are the same as for a game that draws with Vulkan itself. Mesa (MIT; libEGL_aw.so and libgallium_dri.so, built by platform/android/tools/mesa-gl; the launcher unpacks them and names the first in DM_GL_LIB) is loaded at the game's first
// eglGetDisplay: a game without OpenGL never loads it.
// The game's gl* and egl* imports, and what eglGetProcAddress gives it, are entries of one jump table that run Mesa on the thread's big host stack. The few functions below differ.
#include "vka.h"
#include "gpu/nvn_present.h"
#include "guest/hle.h"
#include <dlfcn.h>
#include <sys/stat.h>

typedef void *(*proc_fn)(const char *);
void vka_guest_gl_on(void);   // vka_guestvk.c
PFN_vkVoidFunction vka_guest_gl_gipa(VkInstance i, const char *name), vka_guest_gl_gdpa(VkDevice d, const char *name);
extern _Atomic int vka_gvk_interval;

enum { NSLOT = 4096 };
void *vka_gl_slot[NSLOT] __attribute__((used, visibility("hidden")));
static const char *g_name[NSLOT]; static int g_n; static void *g_lib;
static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static uint32_t g_win[2] = {1280, 720};   // the native window Mesa gets: its size

// dm_bigstack_enter carries only register arguments; glTexSubImage3D and others have more. This entry also copies the first 8 words of the caller's stack arguments (glCopyImageSubData needs 7)
__asm__(".text\n.p2align 2\n" PLAT_ASM_SYM(vka_gl_enter) ":\n"
    "    sub sp, sp, #0xa0\n    stp x29, x30, [sp, #0x90]\n    add x29, sp, #0x90\n"
    "    stp x0, x1, [sp]\n    stp x2, x3, [sp, #0x10]\n    stp x4, x5, [sp, #0x20]\n    stp x6, x7, [sp, #0x30]\n    stp x8, x16, [sp, #0x40]\n    stp d0, d1, [sp, #0x50]\n    stp d2, d3, [sp, #0x60]\n"
    "    mov x0, sp\n    bl " PLAT_ASM_SYM(dm_bigstack_top) "\n    mov x17, x0\n"
    "    ldp x0, x1, [sp]\n    ldp x2, x3, [sp, #0x10]\n    ldp x4, x5, [sp, #0x20]\n    ldp x6, x7, [sp, #0x30]\n    ldp x8, x16, [sp, #0x40]\n    ldp d0, d1, [sp, #0x50]\n    ldp d2, d3, [sp, #0x60]\n"
    "    cbz x17, 1f\n    mov x9, sp\n    ldr x10, [x9, #0x98]\n    mov sp, x17\n    stp x9, x10, [sp, #-16]!\n    sub sp, sp, #64\n"
    "    ldp x11, x12, [x9, #0xa0]\n    stp x11, x12, [sp]\n    ldp x11, x12, [x9, #0xb0]\n    stp x11, x12, [sp, #16]\n"
    "    ldp x11, x12, [x9, #0xc0]\n    stp x11, x12, [sp, #32]\n    ldp x11, x12, [x9, #0xd0]\n    stp x11, x12, [sp, #48]\n"
    "    blr x16\n    ldr x9, [sp, #64]\n    mov sp, x9\n    ldp x29, x30, [sp, #0x90]\n    add sp, sp, #0xa0\n    ret\n"
    "1:\n    ldp x29, x30, [sp, #0x90]\n    add sp, sp, #0xa0\n    br x16\n");
extern const char vka_gl_thunks[], vka_gl_wide[];
#define THUNKS(label, enter) __asm__(".text\n.p2align 2\n.globl " PLAT_ASM_SYM(label) "\n" PLAT_ASM_HIDDEN " " PLAT_ASM_SYM(label) "\n" PLAT_ASM_SYM(label) ":\n.set " #label "_i, 0\n.rept 4096\n" \
        "    adrp x16, " PLAT_ASM_PAGE(vka_gl_slot) "+" #label "_i\n    ldr x16, [x16, " PLAT_ASM_PAGEOFF(vka_gl_slot) "+" #label "_i]\n    b " PLAT_ASM_SYM(enter) "\n.set " #label "_i, " #label "_i + 8\n.endr\n")
THUNKS(vka_gl_thunks, dm_bigstack_enter);
THUNKS(vka_gl_wide, vka_gl_enter);
static int stacked(const char *n) { return strstr(n, "Image") || strstr(n, "Blit") || strstr(n, "PageCommitment") || !strncmp(n, "glMap2", 6); }

static uint64_t absent(void) { VRED_ONCE("a game called an OpenGL function Mesa does not have, or one before eglGetDisplay"); return 0; }
static void quiet(void) {}   // glDebugMessageCallback: Mesa would call the game's function on a thread of its own
typedef struct { const char *name; void *fn; } own_t;
extern const own_t vka_gl_own[] __attribute__((visibility("hidden")));
static void *mesa(const char *name) {
    static proc_fn ask;
    for (int i = 0; vka_gl_own[i].name; i++) if (!strcmp(vka_gl_own[i].name, name)) return vka_gl_own[i].fn;
    if (!g_lib) return NULL;
    if (!strncmp(name, "glDebugMessageCallback", 22)) return (void *)quiet;
    void *f = dlsym(g_lib, name); if (f) return f;
    if (!ask) ask = (proc_fn)dlsym(g_lib, "eglGetProcAddress");
    return ask ? ask(name) : NULL;
}
static int is_gl(const char *n) { return n && ((n[0] == 'g' && n[1] == 'l' && n[2] >= 'A' && n[2] <= 'Z') || (!strncmp(n, "egl", 3) && n[3] >= 'A' && n[3] <= 'Z')); }
// must: an import, which needs an address whether or not Mesa has the function (it is not loaded yet)
static void *entry(const char *name, int must) {
    if (!is_gl(name)) return NULL;
    pthread_mutex_lock(&g_mu); int i = 0; while (i < g_n && strcmp(g_name[i], name)) i++;
    if (i == g_n && i < NSLOT) {
        void *f = mesa(name); char *s = f || must ? strdup(name) : NULL;
        if (s) { g_name[i] = s; vka_gl_slot[i] = f ? f : (void *)absent; g_n++; }
    }
    int ok = i < g_n && (must || vka_gl_slot[i] != (void *)absent); pthread_mutex_unlock(&g_mu);
    return ok ? (void *)((stacked(name) ? vka_gl_wide : vka_gl_thunks) + 12 * i) : NULL;
}
void *vka_guest_gl_fn(const char *name) { return entry(name, 1); }

// The console's compiler is NVIDIA's, which takes GLSL Mesa's defaults refuse; the names are the console driver's
static void options(void) {
    static const char *const ON[] = {"allow_extra_pp_tokens", "allow_glsl_extension_directive_midshader", "allow_glsl_builtin_const_expression", "allow_glsl_builtin_variable_redeclaration",
        "allow_glsl_cross_stage_interpolation_mismatch", "allow_glsl_relaxed_es", "allow_glsl_120_subset_in_110", "allow_glsl_embedded_structure_declarations", "force_glsl_extensions_warn"};
    for (size_t i = 0; i < sizeof ON / sizeof *ON; i++) setenv(ON[i], "true", 0);
    setenv("force_gl_vendor", "NVIDIA Corporation", 0); setenv("force_gl_renderer", "NVIDIA Tegra X1 (nvgpu)/integrated", 0);
    setenv("EGL_PLATFORM", "surfaceless", 1); setenv("LIBGL_ALWAYS_SOFTWARE", "1", 1); setenv("MESA_LOADER_DRIVER_OVERRIDE", "zink", 1);   // no DRM device is opened: Zink through the host
    const char *t = getenv("DM_TEMP"), *tag = vka_driver_tag(); char p[1024];   // Mesa keeps its compiled shaders and pipelines here, per game and driver
    if (t && *t) { snprintf(p, sizeof p, "%s/guest-gl-%s", t, tag ? tag : "system"); mkdir(p, 0700); setenv("MESA_SHADER_CACHE_DIR", p, 1); setenv("MESA_SHADER_CACHE_MAX_SIZE", "256M", 0); }
}
static int load(void) {
    static int tried; pthread_mutex_lock(&g_mu);
    if (!tried) {
        tried = 1; vka_guest_gl_on(); options();
        const char *e = getenv("DM_GL_LIB"), *cut = e ? strrchr(e, '/') : NULL; char dep[1024];
        if (cut) { snprintf(dep, sizeof dep, "%.*s/libgallium_dri.so", (int)(cut - e), e); dlopen(dep, RTLD_NOW | RTLD_LOCAL); }   // the linker looks for it beside no library outside the APK
        void *h = dlopen(e && *e ? e : "libEGL_aw.so", RTLD_NOW | RTLD_LOCAL);
        void (*vulkan)(PFN_vkGetInstanceProcAddr, PFN_vkGetDeviceProcAddr) = h ? (void (*)(PFN_vkGetInstanceProcAddr, PFN_vkGetDeviceProcAddr))dlsym(h, "zink_set_host_vulkan") : NULL;
        if (!vulkan) VRED("OpenGL: Mesa does not load: %s", dlerror());
        else {
            vulkan(vka_guest_gl_gipa, vka_guest_gl_gdpa); g_lib = h;
            int none = 0; for (int i = 0; i < g_n; i++) { void *f = mesa(g_name[i]); if (f) vka_gl_slot[i] = f; else { none++; VLOG("OpenGL: %s is not in Mesa", g_name[i]); } }
            VLOG("OpenGL: the game draws with OpenGL (%d functions, %d not there)", g_n, none);
        }
    }
    pthread_mutex_unlock(&g_mu); return g_lib != NULL;
}
#define MESA(name, ret, ...) ({ static ret (*p_)(__VA_ARGS__); if (!p_) p_ = (ret (*)(__VA_ARGS__))dlsym(g_lib, #name); p_; })
static void size(void) { int w, h; dm_vi_layer_size(&w, &h); if (w <= 0 || h <= 0) { w = 1280; h = 720; } g_win[0] = (uint32_t)w; g_win[1] = (uint32_t)h; }

static void *own_eglGetDisplay(void *native) { (void)native; return load() ? MESA(eglGetDisplay, void *, void *)(NULL) : NULL; }
static unsigned own_eglInitialize(void *d, int32_t *major, int32_t *minor) {
    unsigned ok = MESA(eglInitialize, unsigned, void *, int32_t *, int32_t *)(d, major, minor);
    if (!ok) VRED("OpenGL: Mesa does not start on this GPU driver (it needs VK_KHR_maintenance5 or Vulkan 1.4, and nullDescriptor); the driver that comes with the app has them");
    return ok;
}
static void *own_eglGetPlatformDisplay(unsigned platform, void *native, const void *attr) { (void)platform; (void)attr; return own_eglGetDisplay(native); }
static void *own_eglCreateWindowSurface(void *d, void *cfg, void *win, const int32_t *attr) { (void)win; size(); return MESA(eglCreateWindowSurface, void *, void *, void *, void *, const int32_t *)(d, cfg, g_win, attr); }
static void *own_eglCreatePlatformWindowSurface(void *d, void *cfg, void *win, const void *attr) { (void)attr; return own_eglCreateWindowSurface(d, cfg, win, NULL); }
static unsigned own_eglSwapBuffers(void *d, void *s) { size(); return MESA(eglSwapBuffers, unsigned, void *, void *)(d, s); }
static unsigned own_eglSwapBuffersWithDamage(void *d, void *s, const int32_t *r, int32_t n) { (void)r; (void)n; return own_eglSwapBuffers(d, s); }
static unsigned own_eglSwapInterval(void *d, int32_t n) { (void)d; atomic_store(&vka_gvk_interval, n < 1 ? 1 : n > 4 ? 4 : n); return 1; }   // the host's window paces (vkAcquireNextImageKHR)
static void *own_eglGetProcAddress(const char *name) { load(); return entry(name, 0); }   // (a loader may ask before eglGetDisplay)
const own_t vka_gl_own[] = {
#define O(n) {#n, (void *)own_##n}
    O(eglGetDisplay), O(eglInitialize), O(eglGetPlatformDisplay), {"eglGetPlatformDisplayEXT", (void *)own_eglGetPlatformDisplay}, O(eglCreateWindowSurface), O(eglCreatePlatformWindowSurface),
    {"eglCreatePlatformWindowSurfaceEXT", (void *)own_eglCreatePlatformWindowSurface}, O(eglSwapBuffers), {"eglSwapBuffersWithDamageKHR", (void *)own_eglSwapBuffersWithDamage},
    {"eglSwapBuffersWithDamageEXT", (void *)own_eglSwapBuffersWithDamage}, O(eglSwapInterval), O(eglGetProcAddress),
#undef O
    {NULL, NULL}};

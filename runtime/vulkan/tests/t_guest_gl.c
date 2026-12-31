// A small OpenGL program written as a Switch game is: every call is an import resolved by name, EGL gives it a window, its shaders are text, and it runs on a 64 KB stack in the game's memory. Mesa's Zink
// (DM_GL_LIB, platform/android/tools/mesa-gl) runs it on the renderer's device through vka_guestgl.c.   t_guest_gl   prints one FAIL line per wrong result
#include "vulkan/vka.h"
#include "base/generic_profile.h"
#include "gpu/nvn_mtl.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "base/dm.h"
uint64_t resolve_import(module_t *m, const char *name);
uint64_t svc_dispatch(int num, uint64_t *regs, uint64_t orig_addr);   // hle_svc.c
void mtl_present_progress(uint64_t *queued, uint64_t *done);   // vka_present.c
extern vka_img *vka_gvk_shown;
static int g_checks, g_fails;
const VkDeviceCreateInfo *vka_device_info(void);
#define T(ok, ...) do { g_checks++; if (!(ok)) { g_fails++; printf("FAIL " __VA_ARGS__); printf("\n"); } } while (0)
#define NEED(ok, ...) do { T(ok, __VA_ARGS__); if (!(ok)) { fflush(stdout); _exit(1); } } while (0)
enum { W = 1280, H = 720, TEX2D = 0xde1, TEX3D = 0x806f, RGBA = 0x1908, RGBA8 = 0x8058, UBYTE = 0x1401, FB = 0x8d40, READFB = 0x8ca8, DRAWFB = 0x8ca9, COLOR0 = 0x8ce0, COLORBIT = 0x4000, NEAREST = 0x2600, MINF = 0x2801, MAGF = 0x2800, BC3 = 0x83f3, BUF = 0x8892, SCISSOR = 0xc11 };
typedef void *P; typedef const char *S; typedef const void *C; typedef unsigned U; typedef float F;
#define FNS(X) X(P, eglGetDisplay, (P)) X(U, eglInitialize, (P, int *, int *)) X(U, eglBindAPI, (U)) X(U, eglChooseConfig, (P, const int *, P *, int, int *)) X(P, eglCreateContext, (P, P, P, const int *)) \
    X(P, eglCreateWindowSurface, (P, P, P, const int *)) X(U, eglMakeCurrent, (P, P, P, P)) X(U, eglSwapBuffers, (P, P)) X(U, eglSwapInterval, (P, int)) X(U, eglGetError, (void)) X(P, eglGetProcAddress, (S)) \
    X(U, eglQuerySurface, (P, P, int, int *)) X(U, eglDestroySurface, (P, P)) X(U, eglDestroyContext, (P, P)) X(U, eglTerminate, (P)) \
    X(S, glGetString, (U)) X(U, glGetError, (void)) X(U, glCreateShader, (U)) X(void, glShaderSource, (U, int, const S *, const int *)) X(void, glCompileShader, (U)) X(void, glGetShaderiv, (U, U, int *)) \
    X(void, glGetShaderInfoLog, (U, int, int *, char *)) X(U, glCreateProgram, (void)) X(void, glAttachShader, (U, U)) X(void, glLinkProgram, (U)) X(void, glGetProgramiv, (U, U, int *)) X(void, glUseProgram, (U)) \
    X(int, glGetUniformLocation, (U, S)) X(void, glUniform4f, (int, F, F, F, F)) X(void, glUniform1i, (int, int)) X(void, glGenBuffers, (int, U *)) X(void, glBindBuffer, (U, U)) X(void, glBufferStorage, (U, long, C, U)) \
    X(P, glMapBufferRange, (U, long, long, U)) X(void, glGenVertexArrays, (int, U *)) X(void, glBindVertexArray, (U)) X(void, glVertexAttribPointer, (U, int, U, unsigned char, int, C)) X(void, glEnableVertexAttribArray, (U)) \
    X(void, glGenTextures, (int, U *)) X(void, glBindTexture, (U, U)) X(void, glTexParameteri, (U, U, int)) X(void, glTexStorage2D, (U, int, U, int, int)) X(void, glTexStorage3D, (U, int, U, int, int, int)) \
    X(void, glCompressedTexSubImage2D, (U, int, int, int, int, int, U, int, C)) X(void, glTexSubImage3D, (U, int, int, int, int, int, int, int, U, U, C)) \
    X(void, glCopyImageSubData, (U, U, int, int, int, int, U, U, int, int, int, int, int, int, int)) X(void, glGenFramebuffers, (int, U *)) X(void, glBindFramebuffer, (U, U)) \
    X(void, glFramebufferTexture2D, (U, U, U, U, int)) X(U, glCheckFramebufferStatus, (U)) X(void, glBlitFramebuffer, (int, int, int, int, int, int, int, int, U, U)) X(void, glViewport, (int, int, int, int)) \
    X(void, glScissor, (int, int, int, int)) X(void, glEnable, (U)) X(void, glDisable, (U)) X(void, glClearColor, (F, F, F, F)) X(void, glClear, (U)) X(void, glDrawArrays, (U, int, int)) \
    X(void, glReadPixels, (int, int, int, int, U, U, P)) X(void, glFinish, (void)) X(void, glDebugMessageCallback, (P, C)) X(void, glNotAFunctionAnywhere, (void))
#define D(ret, n, a) static ret (*n) a;
FNS(D)
#undef D
static double ms(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (double)t.tv_sec * 1e3 + (double)t.tv_nsec / 1e6; }
static double pss(void) { FILE *f = fopen("/proc/self/smaps_rollup", "r"); char l[200]; long kb = 0; while (f && fgets(l, sizeof l, f)) if (sscanf(l, "Pss: %ld", &kb) == 1) break; if (f) fclose(f); return (double)kb / 1024; }   // MB; 0 on a Mac
static double cpu(void) { struct timespec t; clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &t); return (double)t.tv_sec * 1e3 + (double)t.tv_nsec / 1e6; }
static int near(uint32_t px, int r, int g, int b) { return abs((int)(px & 255) - r) <= 2 && abs((int)(px >> 8 & 255) - g) <= 2 && abs((int)(px >> 16 & 255) - b) <= 2; }
static U shader(U stage, S body) {
    S s[2] = {"#version 430 core\n", body}; U h = glCreateShader(stage); int ok = 0; glShaderSource(h, 2, s, NULL); glCompileShader(h); glGetShaderiv(h, 0x8b81, &ok);
    if (!ok) { char l[600] = ""; glGetShaderInfoLog(h, sizeof l, NULL, l); NEED(0, "a shader does not compile: %s", l); } return h;
}
static U program(S vs, S fs) { U p = glCreateProgram(); int ok = 0; glAttachShader(p, shader(0x8b31, vs)); glAttachShader(p, shader(0x8b30, fs)); glLinkProgram(p); glGetProgramiv(p, 0x8b82, &ok); NEED(ok, "a program does not link"); return p; }
static uint32_t pixel(int x, int y) { uint32_t v = 0; glReadPixels(x, y, 1, 1, RGBA, UBYTE, &v); return v; }
// The window image presented last, read by the host: rows from the top
static void on_screen(uint32_t *top, uint32_t *bottom) {
    vka_img *im = vka_gvk_shown; NEED(im != NULL, "nothing was presented"); VkBuffer b; VkDeviceMemory m; VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = im->w * im->h * 4ull, .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT}; vk.vkCreateBuffer(V.dev, &bi, NULL, &b);
    VkMemoryRequirements r; vk.vkGetBufferMemoryRequirements(V.dev, b, &r); VkPhysicalDeviceMemoryProperties mp; vk.vkGetPhysicalDeviceMemoryProperties(V.pd, &mp); uint32_t t = 0; while (!(r.memoryTypeBits >> t & 1) || (mp.memoryTypes[t].propertyFlags & 6) != 6) t++;
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = r.size, .memoryTypeIndex = t}; vk.vkAllocateMemory(V.dev, &ai, NULL, &m); vk.vkBindBufferMemory(V.dev, b, m, 0); const uint32_t *px; vk.vkMapMemory(V.dev, m, 0, VK_WHOLE_SIZE, 0, (void **)&px);
    VkCommandPoolCreateInfo pi = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO}; VkCommandPool pool; vk.vkCreateCommandPool(V.dev, &pi, NULL, &pool); VkCommandBufferAllocateInfo ca = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = pool, .commandBufferCount = 1}; VkCommandBuffer cb; vk.vkAllocateCommandBuffers(V.dev, &ca, &cb);
    VkCommandBufferBeginInfo bb = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO}; vk.vkBeginCommandBuffer(cb, &bb); VkBufferImageCopy c = {.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .imageExtent = {im->w, im->h, 1}}; vk.vkCmdCopyImageToBuffer(cb, im->img, VK_IMAGE_LAYOUT_GENERAL, b, 1, &c); vk.vkEndCommandBuffer(cb);
    VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cb}; vk.vkQueueSubmit(V.q, 1, &si, VK_NULL_HANDLE); vk.vkDeviceWaitIdle(V.dev); *top = px[im->w * 10 + 10]; *bottom = px[im->w * (im->h - 10) + 10]; if (im->f.vk == VK_FORMAT_B8G8R8A8_UNORM) { *top = (*top & 0xff00ff00) | (*top & 255) << 16 | (*top >> 16 & 255); *bottom = (*bottom & 0xff00ff00) | (*bottom & 255) << 16 | (*bottom >> 16 & 255); } T(im->w == W && im->h == H, "the window is %ux%u", im->w, im->h);
    vk.vkDestroyCommandPool(V.dev, pool, NULL); vk.vkDestroyBuffer(V.dev, b, NULL); vk.vkFreeMemory(V.dev, m, NULL);
}
static void *game(void *arg) {
    (void)arg;
#define X(ret, n, a) n = (ret (*) a)resolve_import(NULL, #n);
    FNS(X)
#undef X
    T(!V.dev, "resolving imports made the device before the game asked for OpenGL");
    double mem = pss(), t0 = ms(); P d = eglGetDisplay(NULL); int maj = 0, min = 0, n = 0; NEED(d != NULL, "no display"); NEED(eglInitialize(d, &maj, &min), "eglInitialize %#x", eglGetError()); NEED(eglBindAPI(0x30a2), "eglBindAPI %#x", eglGetError());
    const int ca[] = {0x3033, 4, 0x3040, 8, 0x3024, 8, 0x3023, 8, 0x3022, 8, 0x3021, 8, 0x3025, 24, 0x3026, 8, 0x3038}; P cfg = NULL; NEED(eglChooseConfig(d, ca, &cfg, 1, &n) && n, "no window configuration %#x", eglGetError());   // a window, desktop OpenGL, 8 bits each, 24 depth, 8 stencil
    P win = eglCreateWindowSurface(d, cfg, &n, NULL); NEED(win != NULL, "no window %#x", eglGetError()); const int xa[] = {0x3098, 4, 0x30fb, 3, 0x30fd, 1, 0x3038}; P ctx = eglCreateContext(d, cfg, NULL, xa); NEED(ctx != NULL, "no OpenGL 4.3 context %#x", eglGetError());
    NEED(eglMakeCurrent(d, win, win, ctx), "eglMakeCurrent %#x", eglGetError()); int w = 0, h = 0; eglQuerySurface(d, win, 0x3057, &w); eglQuerySurface(d, win, 0x3056, &h); T(w == W && h == H, "the surface is %dx%d", w, h);
    printf("DEVICE %s | %s | %s, started in %.0f ms\n", V.props.deviceName, glGetString(0x1f02), glGetString(0x1f01), ms() - t0); T(!strncmp(glGetString(0x1f00), "NVIDIA", 6), "the vendor is %s", glGetString(0x1f00));
    T(eglGetProcAddress("glDrawArrays") != NULL, "eglGetProcAddress knows no glDrawArrays"); T(!eglGetProcAddress("glNotAFunctionAtAll"), "an unknown function has an address"); glNotAFunctionAnywhere(); glDebugMessageCallback(NULL, NULL);
    // Text shaders, a buffer mapped for good, a BC3 texture and a 3D one
    U p = program("layout(location=0) in vec4 a; out vec2 uv; void main() { uv = a.zw; gl_Position = vec4(a.xy, 0.0, 1.0); }", "in vec2 uv; layout(binding=0) uniform sampler2D t; layout(binding=1) uniform sampler3D v; uniform vec4 tint; layout(location=0) out vec4 o; void main() { o = texture(t, uv) * tint + texture(v, vec3(0.5, 0.5, 0.75)); }");
    U va, vb, tx[4], fb[2]; glGenVertexArrays(1, &va); glBindVertexArray(va); glGenBuffers(1, &vb); glBindBuffer(BUF, vb); glBufferStorage(BUF, 65536, NULL, 0xc2); float *q = glMapBufferRange(BUF, 0, 65536, 0xc2); NEED(q != NULL, "no persistent map %#x", glGetError());
    static const float tri[] = {-1, -1, 0, 0, 3, -1, 2, 0, -1, 3, 0, 2}; memcpy(q, tri, sizeof tri); glVertexAttribPointer(0, 4, 0x1406, 0, 16, NULL); glEnableVertexAttribArray(0);
    static const uint8_t bc[16] = {255, 255, 0, 0, 0, 0, 0, 0, 0xe0, 0xff, 0xe0, 0xff}; uint32_t vol[2 * 2 * 2] = {[4 ... 7] = 0x00400000};   // yellow; the volume's far half adds blue 64
    glGenTextures(4, tx); glBindTexture(TEX3D, tx[1]); glTexStorage3D(TEX3D, 1, RGBA8, 2, 2, 2); glTexSubImage3D(TEX3D, 0, 0, 0, 0, 2, 2, 2, RGBA, UBYTE, vol); glTexParameteri(TEX3D, MINF, NEAREST); glTexParameteri(TEX3D, MAGF, NEAREST);
    void (*active)(U) = (void (*)(U))eglGetProcAddress("glActiveTexture"); active(0x84c1); glBindTexture(TEX3D, tx[1]); active(0x84c0);
    glBindTexture(TEX2D, tx[0]); glTexStorage2D(TEX2D, 1, BC3, 4, 4); glCompressedTexSubImage2D(TEX2D, 0, 0, 0, 4, 4, BC3, 16, bc); glTexParameteri(TEX2D, MINF, NEAREST); U e = glGetError(); T(!e, "textures: %#x", e);
    glGenFramebuffers(2, fb); for (int i = 0; i < 2; i++) { glBindTexture(TEX2D, tx[2 + i]); glTexStorage2D(TEX2D, 1, RGBA8, 64, 64); glBindFramebuffer(FB, fb[i]); glFramebufferTexture2D(FB, COLOR0, TEX2D, tx[2 + i], 0); T(glCheckFramebufferStatus(FB) == 0x8cd5, "framebuffer %d", i); glClearColor(0, 0, 0, 1); glClear(COLORBIT); }
    glBindFramebuffer(FB, fb[0]); glViewport(0, 0, 64, 64); glUseProgram(p); glUniform4f(glGetUniformLocation(p, "tint"), .5f, 1, 1, 1); glBindTexture(TEX2D, tx[0]); glDrawArrays(4, 0, 3); uint32_t v = pixel(32, 32); T(near(v, 128, 255, 64), "the triangle gives %08x, not 0040ff80", v);
    // Calls whose last arguments come on the stack
    glCopyImageSubData(tx[2], TEX2D, 0, 8, 8, 0, tx[3], TEX2D, 0, 40, 4, 0, 16, 12, 1); glBindFramebuffer(FB, fb[1]); T(near(pixel(41, 5), 128, 255, 64) && near(pixel(55, 15), 128, 255, 64) && near(pixel(56, 16), 0, 0, 0) && near(pixel(39, 5), 0, 0, 0), "glCopyImageSubData copied to the wrong place");
    glBindFramebuffer(READFB, fb[0]); glBindFramebuffer(DRAWFB, fb[1]); glBlitFramebuffer(0, 0, 8, 8, 4, 40, 20, 60, COLORBIT, NEAREST); glBindFramebuffer(FB, fb[1]); T(near(pixel(5, 41), 128, 255, 64) && near(pixel(19, 59), 128, 255, 64) && near(pixel(21, 59), 0, 0, 0), "glBlitFramebuffer drew to the wrong place");
    // OpenGL takes flat values from a triangle's last corner. A device without that makes Mesa put a geometry shader into every draw, ten times slower on Mali
    VkPhysicalDeviceProvokingVertexFeaturesEXT pv = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROVOKING_VERTEX_FEATURES_EXT}; vk.vkGetPhysicalDeviceFeatures2(V.pd, &(VkPhysicalDeviceFeatures2){.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &pv});
    const VkDeviceCreateInfo *dci = vka_device_info(); int on = 0; for (uint32_t i = 0; i < dci->enabledExtensionCount; i++) on |= !strcmp(dci->ppEnabledExtensionNames[i], VK_EXT_PROVOKING_VERTEX_EXTENSION_NAME);
    T(on || !pv.provokingVertexLast, "the driver can take the last corner, the device was made without it");
    // What a draw with a changed uniform costs the game's thread, and the memory OpenGL took (with the renderer's own device)
    enum { DRAWS = 2000, ROUNDS = 10 }; int tint = glGetUniformLocation(p, "tint"); double cost = 0, all = 0, busy = 0;
    for (int k = 0; k <= ROUNDS; k++) { double t = ms(), c = cpu(); for (int i = 0; i < DRAWS; i++) { glUniform4f(tint, (float)(i & 255) / 255, 1, 1, 1); glDrawArrays(4, 0, 3); } if (k) cost += ms() - t; glFinish(); if (k) all += ms() - t, busy += cpu() - c; }
    printf("COST %.2f us a draw on the game's thread, %.2f on all threads, %.2f until the GPU is done, %.0f MB for OpenGL and the device\n", cost * 1000 / (DRAWS * ROUNDS), busy * 1000 / (DRAWS * ROUNDS), all * 1000 / (DRAWS * ROUNDS), pss() - mem);
    // The window: OpenGL's upper half is the screen's
    uint64_t q0, d0, q1, d1; mtl_present_progress(&q0, &d0); enum { SWAPS = 30 }; glBindFramebuffer(FB, 0); glViewport(0, 0, W, H); double took[2];
    for (int k = 0; k < 2; k++) { eglSwapInterval(d, k + 1); double t = ms(); for (int i = 0; i < SWAPS; i++) { glClearColor(0, 0, 1, 1); glClear(COLORBIT); glEnable(SCISSOR); glScissor(0, H / 2, W, H / 2); glClearColor(1, 0, 0, 1); glClear(COLORBIT); glDisable(SCISSOR); if (!i) { v = pixel(10, H - 10); T(near(v, 255, 0, 0), "the window's back buffer is %08x at the top", v); } T(eglSwapBuffers(d, win), "eglSwapBuffers %#x", eglGetError()); } took[k] = (ms() - t) / SWAPS; }
    glFinish(); double end = ms() + 1000; do { usleep(5000); mtl_present_progress(&q1, &d1); } while (q1 - q0 < 2 * SWAPS && ms() < end); mtl_present_flush();   // (Zink presents on a thread of its own)
    T(q1 - q0 == 2 * SWAPS, "%llu presents for %d swaps", (unsigned long long)(q1 - q0), 2 * SWAPS); printf("PACE %.1f ms a frame, %.1f ms with a swap interval of 2\n", took[0], took[1]);
    T(took[0] > 12 && took[0] < 21, "%.1f ms a frame, not 16.7", took[0]); T(took[1] > 28 && took[1] < 40, "%.1f ms a frame with an interval of 2, not 33.3", took[1]); uint32_t top = 0, bottom = 0; on_screen(&top, &bottom);
    T(near(top, 255, 0, 0) || near(top, 0, 0, 255), "the picture's top is %08x", top); T(near(top, 255, 0, 0) == near(bottom, 0, 0, 255) && near(top, 255, 0, 0), "the picture is upside down or wrong: top %08x, bottom %08x", top, bottom);
    e = glGetError(); T(!e, "OpenGL error %#x", e); eglMakeCurrent(d, NULL, NULL, NULL); eglDestroySurface(d, win); eglDestroyContext(d, ctx); eglTerminate(d);
    T(!vka_hung(), "the GPU hung"); printf("%s: %d checks, %d wrong\n", g_fails ? "FAILED" : "passed", g_checks, g_fails); fflush(stdout); _exit(g_fails ? 1 : 0);
}
int main(void) {   // as t_guest_vulkan guest_thread
    dm_generic.reserve = 0x140000000; dm_generic.alias = 0x40000000; dm_generic.stack = 0x10000000; dm_generic.pool = 0x80000000; uint64_t r[32] = {0, 32 << 20}; svc_dispatch(1, r, 0); NEED(!r[0], "no heap");
    pthread_attr_t a; pthread_attr_init(&a); pthread_attr_setstack(&a, (void *)r[1], 64 << 10); pthread_t t; if (!pthread_create(&t, &a, game, NULL)) pthread_join(t, NULL);
    return 1;
}

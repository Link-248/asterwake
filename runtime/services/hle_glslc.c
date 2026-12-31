// GLSLC at run time. Fire Emblem: Three Houses (KTGL, SDK 6.5.0) compiles 9 built-in GLSL shaders at boot with the game's own runtime compiler (subsdk0, glslcCompile called through a function
// table from main+0x9c89f8; the sources are plain strings in main, e.g. "in vec3 ktglPosition0; …"). Their outputs are in no game file, and shaders are translated offline only, so the
// outputs are captured during a preparation boot: DM_GLSLC_CAPTURE=<dir> writes every successful compile's GLSLC output (magic 0x19866891, the whole output's length at +0x44) to
// <dir>/<FNV-1a of the output>.glslc. shader_split.py reads that folder like any other source of GLSLC outputs (the NSP script makes it for a game whose main holds GLSL sources and imports glslcCompile).
// The compile object's first word points at its last results {GLSLCcompilationStatus *, GLSLCoutput *}; the status has "success" at +0xc and "allocation error" at +0xd, which is what the
// game itself reads after the call (main+0x9c8a04)
#include "guest/hle.h"
#include "guest/arm32_hooks.h"
#include <sys/stat.h>
#include <unistd.h>

static const char *capture_dir;
static uint8_t (*orig_compile)(void *);
static pthread_once_t dir_once = PTHREAD_ONCE_INIT;
static void dir_init(void) {
    capture_dir = getenv("DM_GLSLC_CAPTURE");
    if (capture_dir && *capture_dir) mkdir(capture_dir, 0755);
    else capture_dir = NULL;
}
static void compile_init(void) {
    orig_compile = guest_sym("glslcCompile");
    if (!orig_compile) die("glslcCompile missing");
    pthread_once(&dir_once, dir_init);
}

static int matches_snapshot(const char *path, const uint8_t *out, uint32_t n) {
    struct stat st;
    if (stat(path, &st) || !S_ISREG(st.st_mode) || st.st_size != n) return 0;
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    uint8_t buf[512];
    while (n) {
        size_t chunk = n < sizeof buf ? n : sizeof buf;
        if (fread(buf, 1, chunk, f) != chunk || memcmp(buf, out, chunk)) break;
        n -= chunk;
        out += chunk;
    }
    int same = !n && fgetc(f) == EOF && !ferror(f);
    fclose(f);
    return same;
}

static int publish(const uint8_t *out, uint32_t n) {   // 1: a new file
    uint64_t h = 0xcbf29ce484222325ull; for (uint32_t i = 0; i < n; i++) h = (h ^ out[i]) * 0x100000001b3ull;
    char path[1024], tmp[1040];
    if (snprintf(path, sizeof path, "%s/%016llx.glslc", capture_dir, (unsigned long long)h) >= (int)sizeof path) {
        LOG("[RED] glslc: capture path too long"); return 0;
    }
    if (matches_snapshot(path, out, n)) return 0;
    // The boot may be stopped between any two writes. Only complete outputs have the suffix the splitter reads.
    snprintf(tmp, sizeof tmp, "%s.XXXXXX", path);
    int fd = mkstemp(tmp);
    if (fd < 0) { LOG("[RED] glslc: cannot create %s: %s", tmp, strerror(errno)); return 0; }
    FILE *f = fdopen(fd, "wb");
    int ok = f && fwrite(out, 1, n, f) == n;
    if (f) { if (fclose(f)) ok = 0; } else close(fd);
    if (!ok || rename(tmp, path)) { LOG("[RED] glslc: cannot publish %s", path); unlink(tmp); return 0; }
    return 1;
}

static void capture(const void *obj, uintptr_t caller_sp) {
    dm_guest_local_memory thread = dm_guest_local;
    thread.caller_sp = caller_sp;
    uint64_t results, pair[2];
    uint8_t status[14];
    uint32_t header[0x48 / 4];
    if (dm_guest_copy_checked((uintptr_t)obj, &results, sizeof results, 0, &thread) ||
        dm_guest_copy_checked(results, pair, sizeof pair, 0, &thread) ||
        dm_guest_copy_checked(pair[0], status, sizeof status, 0, &thread) ||
        dm_guest_copy_checked(pair[1], header, sizeof header, 0, &thread)) {
        LOG("[RED] glslc: a run-time compile's results cannot be read, not saved");
        return;
    }
    if (!status[12] || status[13]) { LOG("[RED] glslc: a run-time compile reports success %u, allocation error %u, not saved", status[12], status[13]); return; }
    uint32_t n = header[0x44 / 4];
    if (header[0] != 0x19866891 || n < sizeof header || n > (64u << 20)) {
        LOG("[RED] glslc: unknown output header (magic %#x length %#x), not saved", header[0], n);
        return;
    }
    uint32_t *snapshot = malloc(n);
    if (!snapshot) return;
    if (!dm_guest_copy_checked(pair[1], snapshot, n, 0, &thread) &&
        snapshot[0] == header[0] && snapshot[0x44 / 4] == n) {
        if (publish((const uint8_t *)snapshot, n)) LOG("glslc: saved a run-time compile output of %u bytes", n);
    } else LOG("[RED] glslc: a run-time compile output of %u bytes cannot be read whole, not saved", n);
    free(snapshot);
}

// Every program the game makes in the same start (nvnProgramSetShaders), wherever its shaders came from: Azure Striker Gunvolt's title draws with shaders it neither compiles nor keeps in a
// file the split can read. One file a program, in the form of a GLSLC output as far as the launcher checks it (magic, whole length at +0x44, name = the hash): "NVNP" at +4, the stage count
// at +8, {control length, code length} of each stage from +0xc, and from +0x48 each stage's control bytes and code (shader_glslc.py saved_program)
enum { PROGRAM_HEADER = 0x48, PROGRAM_STAGES = 6, PROGRAM_CAP = 8192 };   // ponytail: a ceiling on the files of one start; the rest is asked for in play
void dm_glslc_save_program(int n, const void *const *ctl, const uint32_t *nctl, const void *const *code, const uint32_t *ncode) {
    static _Atomic unsigned saved;
    pthread_once(&dir_once, dir_init);
    if (!capture_dir || n < 1 || n > PROGRAM_STAGES || atomic_load(&saved) >= PROGRAM_CAP) return;
    uint64_t size = PROGRAM_HEADER;
    for (int i = 0; i < n; i++) size += (uint64_t)nctl[i] + ncode[i];
    if (size > (64u << 20)) return;
    uint32_t *out = calloc(1, size);
    if (!out) return;
    out[0] = 0x19866891; memcpy(&out[1], "NVNP", 4); out[2] = (uint32_t)n; out[0x44 / 4] = (uint32_t)size;
    uint8_t *at = (uint8_t *)out + PROGRAM_HEADER;
    for (int i = 0; i < n; i++) {
        out[3 + 2 * i] = nctl[i]; out[4 + 2 * i] = ncode[i];
        memcpy(at, ctl[i], nctl[i]); at += nctl[i];
        memcpy(at, code[i], ncode[i]); at += ncode[i];
    }
    if (publish((const uint8_t *)out, (uint32_t)size)) {
        unsigned k = atomic_fetch_add(&saved, 1) + 1;
        if (!(k & (k - 1))) LOG("glslc: %u programs the game made saved for translation", k);
        if (k == PROGRAM_CAP) LOG("[RED] glslc: %u programs saved, no more are", k);
    }
    free(out);
}

// The GPU code version the game's own GLSLC writes (glslcGetVersion returns GLSLCversion {apiMajor, apiMinor, gpuCodeVersionMajor, gpuCodeVersionMinor, package, …}, 0x34 bytes, through x8),
// 0 when the game carries no GLSLC. nvnDeviceGetInteger reports at least this as the driver's newest supported GPU code version (hle_nvn.c): a game's driver, in the same SDK, runs that code
int dm_glslc_gpu_code(int *major, int *minor) {
    static int v[2] = {-1, -1};
    if (v[0] < 0) {
        typedef struct { uint32_t w[16]; } glslc_version_t;
        void *get = guest_sym("glslcGetVersion");
        v[0] = v[1] = 0;
        if (get) {
            glslc_version_t r;
            if (g_is_arm32) { uint32_t to = arm32_alloc_aux(sizeof r, 8); guest_call(get, GUEST_P(arm32_ptr(to)), 0, 0, 0); memcpy(&r, arm32_ptr(to), sizeof r); }   // its place comes as the first argument there
            else r = ((glslc_version_t (*)(void))get)();
            v[0] = (int)r.w[2]; v[1] = (int)r.w[3]; LOGQ(hle, "glslc: GLSLC API %u.%u, GPU code version %d.%d", r.w[0], r.w[1], v[0], v[1]); }
    }
    *major = v[0]; *minor = v[1];
    return v[0] > 0;
}

HLE_FORCE("glslcCompile", "record the game's compiler output for offline translation", uint8_t, h_glslc_Compile, void *obj) {
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    pthread_once(&once, compile_init);
    uint8_t ok = orig_compile(obj);
    if (ok && capture_dir) capture(obj, (uintptr_t)__builtin_dwarf_cfa());
    return ok;
}

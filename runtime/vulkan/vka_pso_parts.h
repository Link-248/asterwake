// What the parts of the pipeline layer share: vka_pso.c (layouts, graphics pipelines and their lookup), vka_psocache.c, vka_psocrash.c, vka_psolib.c, vka_psoopt.c, vka_prewarm.c, vka_psohold.c, vka_psocs.c, vka_psoparts.h, vka_psoparts.c, vka_psopartjobs.c. Only these include it
#ifndef VKA_PSO_PARTS_H   // (a test defines it and brings its own stand-ins)
#define VKA_PSO_PARTS_H
#if defined(__ANDROID__)
#include "vka.h"
#include "vka_tf.h"
#include "vka_memu_abi.h"
#include "vka_pwlist.h"
#include "vka_psogate.h"
#include "vka_pso_saver.h"
#include "vka_cachefile.h"
#include "vka_pwpriority.h"
#include "vka_psoguard.h"
#include "vka_libsahead.h"
#include "vka_partslive.h"
#include "vka_partshdr.h"
#include "vka_lowram.h"
#include "gpu/nvn_mtl.h"
#include "vka_spvpatch.h"
#include <stdlib.h>
#include <string.h>
#include <stddef.h>
#include <stdio.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/resource.h>
#include <errno.h>
#include <signal.h>
#include <time.h>
#include <malloc.h>
#include <dirent.h>
#include <sched.h>
#include <sys/statvfs.h>
#include <zlib.h>
#pragma GCC visibility push(hidden)
extern pthread_mutex_t g_mu;
extern _Atomic int g_pso_paused;
void vka_pso_pause(int on);
static inline void pause_point(void) { while (atomic_load_explicit(&g_pso_paused, memory_order_relaxed)) usleep(100000); }
// The keys' hash, 8 bytes a step: the draw path hashes a pipeline key (about 1 KB) per draw, and FNV a byte at a time took 1 us of it on the Adreno 840 phone's cores
static inline uint64_t fnv(const void *p, size_t n, uint64_t h) { return vka_pw_fnv(p, n, h); }
// A small map from a byte key to a value (layouts, pipelines): open addressing on the key's hash, keys copied
typedef struct { uint64_t h; void *key; void *val; } ment;
typedef struct { ment *e; size_t cap, n, klen; } kmap;
static inline void *km_get(kmap *m, const void *key, uint64_t h) {
    if (!m->cap) return NULL;
    for (size_t i = h & (m->cap - 1);; i = (i + 1) & (m->cap - 1)) { if (!m->e[i].key) return NULL; if (m->e[i].h == h && !memcmp(m->e[i].key, key, m->klen)) return m->e[i].val; }
}
void km_put(kmap *m, const void *key, uint64_t h, void *val);
// The value slot of key, to change an entry in place (NULL: not in the map)
static inline void **km_slot(kmap *m, const void *key, uint64_t h) {
    if (!m->cap) return NULL;
    for (size_t i = h & (m->cap - 1);; i = (i + 1) & (m->cap - 1)) { if (!m->e[i].key) return NULL; if (m->e[i].h == h && !memcmp(m->e[i].key, key, m->klen)) return &m->e[i].val; }
}
extern uint64_t g_nlayouts;
// The layout of a set of shaders, remembered by the shaders themselves: building the bindings key (3 KB) and hashing it was a third of the replay's CPU time at 5,500 draws a frame
typedef struct { vka_shader *sh[VKA_NSTAGE]; uint64_t compute; } skey;   // compute: 1, or 2 x the padding asked for (layout_pad)
extern kmap g_lshort;
static inline int layout_slow(vka_shader *const sh[VKA_NSTAGE], int compute, uint32_t pad, vka_layout *out, int keep_fail);   // keep_fail 0 (work before play): a layout that cannot be made is not remembered, so a later draw tries it again
int vka_layout_of(vka_shader *const sh[VKA_NSTAGE], int compute, vka_layout *out);
// The hold compiler shares binding construction, never the game's cached handles.
typedef struct {
    VkDevice dev;
    vka_fns fn;
    VkDescriptorSetLayout pool, bitmap;
    VkPipelineCache cache, saved;   // what this device builds; the game's saved file, only read (hc_saved)
    PFN_vkDestroyDevice destroy;
    vka_pck_ent *stamp;
} hc_device;
extern hc_device g_hc;
static inline int stage_overflow(const vka_shader *s) {
    if (!s || s->e->bind_count <= DMSH_VK_STAGE_BINDINGS) return 0;
    for (unsigned i = 0; i < s->e->bind_count; i++)
        if (s->b[i].set == DMSH_VK_SET_DRAW && s->b[i].binding >= DMSH_VK_OVERFLOW_BASE) return 1;
    return 0;
}
uint32_t pad_start_of(const vka_shader *vs);
uint32_t fs_end(const vka_shader *fs);
int binds_last(const vka_shader *vs);
void pad_fill(vka_shader *const sh[VKA_NSTAGE], uint32_t pad, uint32_t used, uint32_t fill[2]);
uint32_t vs_units(vka_shader *const sh[VKA_NSTAGE]);
int layout_make(vka_shader *const sh[VKA_NSTAGE], int compute, uint32_t pad, vka_layout *out, int keep_fail, const hc_device *target);
static inline int layout_slow(vka_shader *const sh[VKA_NSTAGE], int compute, uint32_t pad, vka_layout *out, int keep_fail) {
    return layout_make(sh, compute, pad, out, keep_fail, NULL);
}
extern uint64_t g_pc_lib;
extern int g_pc_persisted;
extern _Atomic size_t g_pc_size;
extern vka_pck_stamp g_pck;
extern VkPipelineCache g_pc;
extern char g_pc_path[1024], g_pw_path[1100], g_pw_shared[1100];
extern _Atomic uint64_t g_made, g_save_ns, g_saved_at;
extern double g_create_ms;
extern uint64_t g_ngfx, g_ncs, g_nfail, g_ncs_over, g_create_ns, g_frame_made;
extern uint64_t g_probe_hit, g_probe_miss, g_probe_miss_ns;
extern _Atomic uint64_t g_save_ns_total, g_hy_draws, g_pw_wait_ns;
void pw_load(void);
void pw_start(int nt, int hold);
int pw_save(void);
void unf_load(void);
int pw_pick_on(void);
void guesses_drop(void);
void spec_crashed(void);
extern pthread_mutex_t g_save_mu;
extern pthread_rwlock_t g_pc_access;
static inline int pc_host_sync(void) { return !V.pc_merge && V.driver_id == VK_DRIVER_ID_MESA_TURNIP; }
VkResult pc_graphics(VkPipelineCache cache, const VkGraphicsPipelineCreateInfo *ci, VkPipeline *p);
extern vka_save_queue g_save_queue;
extern int g_sv_up;
// The cache file's entries left where they lie (platform/android/tools/thor-turnip/pcache-ref.patch, in the bundled oq Turnip). Asked through a private structure chained to
// the create info, that Turnip keeps each entry as a reference into the mapped file and makes the shader, and uploads it, only when a pipeline first looks it up. Eager
// loading took 685 MiB of malloc for Ocarina of Time's 593 MB file (2026-12-09), 252 MiB of it shaders no pipeline of the run used, and put every one in GPU memory.
// Its answer (honoured) means the mapping must stay for the process. It never changes under the entries: a save writes another file and renames it over this one
// (vka_cachefile.h), and this mapping keeps the old one. Any other Turnip ignores the structure and copies as before; it goes to no other driver
#define VKA_PC_REF_STYPE ((VkStructureType)0x41575043)
typedef struct { VkStructureType sType; const void *pNext; uint32_t requested, honoured; } vka_pc_ref;
extern const void *g_pc_map;
extern size_t g_pc_map_len;
#ifndef DM_VK_HC_CHUNK_SEC
#define DM_VK_HC_CHUNK_SEC 0
#endif
enum { HC_MAP_MAX = 32 };
extern struct pc_compute_state { void *data; size_t len; } g_pc_compute[HC_MAP_MAX];
extern unsigned g_pc_compute_n;
void pc_name(char *path, size_t size);
void pc_open(void);
int save_now(void);
void vka_pso_save(int force);
int vka_pso_checkpoint(void);
void vka_gpl_line(char *out, size_t n);
void vka_pso_async_line(char *out, size_t n);
int parts_line(char *out, size_t n);   // vka_psoparts.c
int ca_line(char *out, size_t n);   // vka_psocs.c
extern uint64_t g_nlinked_pub;
// ---------- Graphics pipelines ----------
// The map's value: the pipeline (VK_NULL_HANDLE = failed, its draws skipped), whether it is a fast-linked one, and whether a thread is still making it (busy: the frame path
// waits for that thread instead of making it a second time). p and linked change in place when the optimized pipeline replaces the linked one
typedef struct gval { VkPipeline p; uint8_t linked, busy, pw, late; pid_t tid; uint32_t drawn; uint64_t pw_hash;   // drawn: its draws while it is a linked one (opt_take)
} gval;   // pw: prewarm, tid: its thread (busy_wait) or the compute worker, late: a dispatch has waited for it in vain (csw_wait)
typedef struct { vka_shader *sh[VKA_NSTAGE]; VkPipelineLayout layout; vka_gkey k; } gkey_full;   // (sh[5], compute, stays NULL)
extern pthread_cond_t g_busy_cv;
// The create info of a graphics pipeline, built in place (its members point at one another): the whole pipeline and each stage library take their parts from it
typedef struct {
    VkPipelineShaderStageCreateInfo ss[5]; uint32_t ns; VkPipelineShaderStageRequiredSubgroupSizeCreateInfo rsg[5];
    VkBool32 gl_true; uint32_t afunc; VkSpecializationMapEntry me, ae; VkSpecializationInfo spec, aspec;
    VkVertexInputBindingDescription vb[33]; VkVertexInputAttributeDescription va[32]; VkVertexInputBindingDivisorDescription vd[33];
    VkPipelineVertexInputDivisorStateCreateInfo vds; VkPipelineVertexInputStateCreateInfo vi; VkPipelineInputAssemblyStateCreateInfo ia; VkPipelineTessellationStateCreateInfo ts;
    VkPipelineTessellationDomainOriginStateCreateInfo domain_origin;
    VkPipelineDiscardRectangleStateCreateInfoEXT discard;
    VkPipelineSampleLocationsStateCreateInfoEXT own_pos;
    VkPipelineRepresentativeFragmentTestStateCreateInfoNV representative;
    VkPipelineRasterizationProvokingVertexStateCreateInfoEXT provoking;
    VkPipelineRasterizationConservativeStateCreateInfoEXT conservative;
    VkSampleMask sample_mask;
    VkPipelineViewportDepthClipControlCreateInfoEXT clip;
    VkPipelineViewportStateCreateInfo vp; VkPipelineRasterizationStateCreateInfo rs; VkPipelineMultisampleStateCreateInfo ms; VkPipelineDepthStencilStateCreateInfo ds;
    VkPipelineColorBlendAttachmentState cb[8]; VkPipelineColorBlendStateCreateInfo bs; VkDynamicState dyn[28]; VkPipelineDynamicStateCreateInfo dy;
    VkFormat cf[8]; VkPipelineRenderingCreateInfo ri; VkGraphicsPipelineCreateInfo ci; int tess, mesh;   // mesh: a task / mesh pipeline (pstate_fill)
    VkDescriptorSetLayout set0;   // the layout's set 0 (the library probe's independent-sets layout)
    uint64_t lay_id;              // the layout's vka_layout.id
    vka_layout pre_lay, fs_lay;   // the layouts the pre-rasterization and the fragment part are made with (part_layout_of)
    VkShaderModule generated;   // optional pass-through tessellation control stage
    vka_shader *sh[VKA_NSTAGE]; int pinned;   // pinned: pstate_fill holds sh's modules until pstate_free (vka_shader_pin)
    uint8_t picked[2];   // viewport swizzle applied, pixel twins selected (vka_partid.h)
} pstate;
void pstate_free(pstate *P);
// A host shader patch may insert early tests for other reasons. Require the guest to request them.
static inline int representative_supported(const vka_gkey *k, vka_shader *const sh[VKA_NSTAGE]) {
    return !k->representative || (V.representative && sh[1] && sh[1]->e && (sh[1]->e->flags & DMSH_VK_F_EARLY_Z));
}
int conservative_supported(const vka_gkey *k, vka_shader *const sh[VKA_NSTAGE]);
int pre_layout_on(void);
vka_layout part_layout_of(vka_shader *const sh[VKA_NSTAGE], const vka_layout *lay, int fs);
extern _Thread_local const void *t_known;
int pstate_fill_parts(pstate *P, vka_shader *const sh[VKA_NSTAGE], const vka_layout *lay, const vka_gkey *k, unsigned parts);
static inline int pstate_fill(pstate *P, vka_shader *const sh[VKA_NSTAGE], const vka_layout *lay, const vka_gkey *k) {
    return pstate_fill_parts(P, sh, lay, k, 3);
}
static const char *stage_name(VkShaderStageFlagBits b) { return b == VK_SHADER_STAGE_VERTEX_BIT ? "vertex" : b == VK_SHADER_STAGE_FRAGMENT_BIT ? "fragment" : b == VK_SHADER_STAGE_GEOMETRY_BIT ? "geometry"
                                                              : b == VK_SHADER_STAGE_TASK_BIT_EXT ? "task" : b == VK_SHADER_STAGE_MESH_BIT_EXT ? "mesh" : "tessellation"; }
// Pipelines being made now (whole pipelines, any thread): the watchdog's dump names them (vka_pso_wait_dump), so a stop inside the driver's compiler says which shaders
// (a frame-pointer backtrace ends in the stripped driver). Slots are claimed with a compare-and-swap; a build that finds none full is simply not listed
enum { NBUILD = 16 };
extern struct build_state { _Atomic pid_t tid; _Atomic uint64_t t0, vs, fs, id[2]; const char *_Atomic what; } g_build[NBUILD];
void vka_pso_wait_dump(void);
uint64_t crash_id(uint64_t h, const vka_shader *s);
static inline void crash_ids(vka_shader *const sh[VKA_NSTAGE], uint64_t id[2]) {
    id[0] = 0; for (int i = 0; i < VKA_NSTAGE; i++) if (i != 1) id[0] = crash_id(id[0], sh[i]);
    id[1] = crash_id(0, sh[1]);
}
int crash_skip(uint64_t pre, uint64_t fs, uint64_t vs_key, uint64_t fs_key);
static inline int crash_skip_sh(vka_shader *const sh[VKA_NSTAGE], uint64_t id[2]) { crash_ids(sh, id); return crash_skip(id[0], id[1], sh[7] ? sh[7]->key : sh[0] ? sh[0]->key : 0, sh[1] ? sh[1]->key : 0); }
// DM_VK_PIPE_CODE=<shader key>[,<key>...] (restart): what the driver made of these shaders. The first pipeline with a listed pixel or compute shader is made once more, without
// the pipeline cache, and its statistics, NIR and machine code go to $DM_TEMP/pipe-<key>.txt (VK_KHR_pipeline_executable_properties, which vka_dev.c then turns on)
enum { PIPE_CODE_FLAGS = VK_PIPELINE_CREATE_CAPTURE_STATISTICS_BIT_KHR | VK_PIPELINE_CREATE_CAPTURE_INTERNAL_REPRESENTATIONS_BIT_KHR };
int pipe_code_want(uint64_t key);
void pipe_code_write(VkPipeline p, uint64_t key);
int build_begin(const char *what, uint64_t vs, uint64_t fs, const uint64_t *id);
int build_exited(void);
int heavy_has(uint64_t k);
void heavy_load(void);
// Speculative compiles that did not finish (vka_pwbusy.h): while a prewarm key or an optimizer's twin builds, its shader key is in <cache file>.busy; a key still there at
// the next start was building when the process ended, and joins <cache file>.unfinished, which prewarm and the optimizer leave out on this driver (a workaround for a
// driver compiler that runs away on one shader: Pokopia's af8f64d9f5542ef2, 60-77 s and the process's memory maps on Qualcomm's). A build of it that finishes on any path
// takes it off the list (build_end)
void vka_pso_clean_exit(void);
extern int g_spec_exiting;
extern vkpb_set g_busy, g_unf;
extern char g_busy_path[1100], g_unf_path[1100];
extern pthread_mutex_t g_unf_mu;
extern _Atomic int g_unf_n;
void unf_write(const char *path, const vkpb_set *s);
extern int g_unf_blocked;
static inline int unf_has(uint64_t k) { if (g_unf_blocked) return 1; if (!k || !atomic_load(&g_unf_n)) return 0; pthread_mutex_lock(&g_unf_mu); int r = vkpb_has(&g_unf, k); pthread_mutex_unlock(&g_unf_mu); return r; }
#if DM_VK_HC_RETRY
extern vkpb_set g_hc_retry;
extern _Atomic int g_hc_sampling, g_hc_peak;
extern uint64_t g_hc_retry_active;
#endif
static inline int unf_retry_heavy(uint64_t k) {
#if DM_VK_HC_RETRY
    if (!atomic_load(&g_unf_n)) return 0;
    pthread_mutex_lock(&g_unf_mu);
    int retry = vkpb_has(&g_hc_retry, k);
    pthread_mutex_unlock(&g_unf_mu);
    return retry;
#else
    (void)k; return 0;
#endif
}
// hc_one only, after the hold, low-memory, cache-only and guard checks.
// gate_wait returns 1 only with an exclusive heavy slot. No ungated fallback.
static inline int unf_retry_claim(uint64_t k, int tok) {
#if DM_VK_HC_RETRY
    if (tok != 1) return 0;
    pthread_mutex_lock(&g_unf_mu);
    int ok = !g_spec_exiting && !g_hc_retry_active && !g_busy.n && vkpb_has(&g_unf, k) && vkpb_del(&g_hc_retry, k);
    if (ok) g_hc_retry_active = k;
    pthread_mutex_unlock(&g_unf_mu);
    return ok;
#else
    (void)k; (void)tok; return 0;
#endif
}
void spec_begin(uint64_t k);
void spec_end(uint64_t k);
// Adreno's drivers: a long compile there takes thousands of memory maps (NHEAVY's note), so it runs alone. Elsewhere it takes two slots (vkpg_may_enter_beside)
static inline int long_alone(void) { return V.driver_id == VK_DRIVER_ID_MESA_TURNIP || V.driver_id == VK_DRIVER_ID_QUALCOMM_PROPRIETARY; }
int vka_pso_prep_heavy(uint64_t k);
int vka_pso_prep_skip(uint64_t k);
void vka_pso_prep_begin(const uint64_t *keys, int n);
void vka_pso_prep_end(const uint64_t *keys, int n);
// hc_one calls after spec_end. build_end also runs on driver errors, so
// defer clearing a claimed key until the enclosing pipeline succeeds.
static inline void unf_retry_finish(uint64_t k, int success) {
#if DM_VK_HC_RETRY
    if (!k || !atomic_load(&g_unf_n)) return;
    pthread_mutex_lock(&g_unf_mu);
    if (g_hc_retry_active == k) {
        if (success && !g_busy.n && access(g_busy_path, F_OK) && errno == ENOENT && vkpb_del(&g_unf, k)) {
            atomic_store(&g_unf_n, g_unf.n);
            unf_write(g_unf_path, &g_unf);
        }
        g_hc_retry_active = 0;
    }
    pthread_mutex_unlock(&g_unf_mu);
#else
    (void)k; (void)success;
#endif
}
void build_end(int i);
VkPipeline full_pipeline(pstate *P, vka_shader *const sh[VKA_NSTAGE], const char *how);
// ---------- Graphics pipeline libraries (VK_EXT_graphics_pipeline_library, V.gpl) ----------
// Making a pipeline the cache lacks took 60-160 ms on the Adreno 840's own driver (500 ms at the phone's 1 GHz thermal cap), on the replay thread in the middle of a frame:
// the frame's GPU work waited for the rest of its recording, and the game's frame-rate controller, which times frame start to GPU end, dropped to 20 fps for a moment.
// With libraries the pipeline is linked without optimization from four parts, each kept by its own key: vertex input, the pre-rasterization shaders, the fragment shader
// and the fragment output. Parts recur far more than whole pipelines (a fragment shader with many vertex shaders, the same targets and blending), so a miss usually compiles
// one stage, or none. The optimized whole pipeline is then made on a background thread (into the pipeline cache) and takes the linked one's place in the map; draws recorded
// before that keep the linked one, which stays alive with the process like every pipeline here.
// Found 2026-11-03 (stutter-agent cold2gpl / cold3gpl / gpl-2335 logs): Qualcomm's Adreno 840 driver (build 718a07726a) refused EVERY pre-rasterization library with
// VK_ERROR_UNKNOWN (-13), 0 made in any run: no pipeline was ever linked, each miss paid a vertex-input library, a refused library and then the whole pipeline on the frame
// path (cold3gpl 70 ms a pipeline against 59 without GPL). The first refusal now runs a probe (pre_probe): the same library made with one thing changed at a time, each
// result logged; a change that makes it is adopted for the run (g_pre_adapt), and with none, GPL turns itself off after DM_VK_GPL_GIVEUP refusals (default 3) with no
// pre-rasterization library made, so a miss costs the whole pipeline only
enum { L_VI, L_PRE, L_FS, L_FO, L_PREFS, NLIB };
// rp: with classic render passes (DM_VK_CLASSIC_RP) the shader parts are made against the pipeline's render pass (vka_rp_compat), which must be the same for every part
// of one link; the fragment output's key holds the formats and samples that pick it
typedef struct { uint64_t mod_id[4]; VkShaderStageFlagBits stage[4]; uint32_t pin[4]; uint8_t gl[4]; VkPipelineLayout layout; VkRenderPass rp; uint8_t depth_clamp, poly_mode, tess, vin_static, patch_cp, provoking_last, clip; } prekey;
typedef struct { uint64_t mod_id; uint32_t pin, afunc; VkPipelineLayout layout; VkRenderPass rp; uint8_t samples, a2c, vin_static, paired; uint16_t disabled_samples; } fskey;
typedef struct { prekey pre; fskey fs; } prefskey;
enum { A_NOCACHE = 1, A_RETAIN = 2, A_NORI = 4, A_COMBINED = 8 };
extern unsigned g_pre_adapt;
int gpl_on(void);
// cached: PART_CACHED only a part that is made already or that a cache holds: nothing is compiled. Only t_part_wait waits for a busy key;
// PART_STORE made for the parts store (vka_psoparts.c): into this thread's own cache t_part_pc (none for a part: it is not made), in no map, and let go (returned only as made
// or not; with t_part_try only if t_part_pc holds it already). A PART_CACHED part comes from t_part_pc when there is one. t_part_pc: the pre-rasterization part's and the fragment part's
enum { PART_CACHED = 1, PART_STORE = 2 };
extern _Thread_local VkPipelineCache t_part_pc[2];
extern _Thread_local int t_part_try, t_part_alone;
// Private [tu-twin-v1] contract, chained to a fragment library's create info: module is the library's own with the float textures at bindings first + n of a set, n in textures, read
// as uints. The driver writes that module's program from the library's compile into cache, under its own key, and says so in made; if not, it has to be compiled.
typedef struct { uint32_t type; void *next; VkShaderModule module; VkPipelineCache cache; uint64_t textures; uint32_t set, first; uint32_t *made; } vka_part_twin;
enum { VKA_PART_TWIN = 0x41574332 };
extern _Thread_local vka_part_twin *t_part_twin;   // the first of those for the next fragment library of this thread (its caller sets it back)
void part_chain(VkGraphicsPipelineCreateInfo *ci, VkBaseInStructure *pair, int paired);
enum { PART_WAIT_ANY = 1, PART_WAIT_STORED };
extern __thread int t_part_wait;
extern _Thread_local uint32_t t_part_raw[2];
// The keys and create infos of P's two shader parts, pre-rasterization and fragment shader (gpl_link; la_main makes the same parts ahead through gpl_shader_parts). Its
// members point at one another and into P: filled in place, never copied
typedef struct {
    VkDynamicState dl[NLIB][28]; VkPipelineDynamicStateCreateInfo dy[NLIB];
    VkPipelineShaderStageCreateInfo pre[4], *fs; uint32_t npre; VkPipelineRenderingCreateInfo ri0; prefskey key; VkRenderPass rp; uint64_t vs_key, fs_key, id[2];   // id: crash_ids
} gpl_parts;
int pt_paired(vka_shader *const sh[VKA_NSTAGE]);
void gpl_keys(pstate *P, const vka_gkey *k, gpl_parts *G);
// Why a draw's shader parts were not there and the background thread got its pipeline: the frame's loading time was used up, no part of this state is stored, it is damaged, of another
// state or just being made, or the driver's cache-only try was slow (DRV_PROBE_NS), so the store was not asked. Only the second is a hole in the preparation
enum { LATE_TIME, LATE_ABSENT, LATE_OTHER, LATE_PROBE, LATE_N };
extern _Atomic uint32_t g_late[LATE_N];
void parts_kept(uint64_t raw);
int parts_on(void);
uint64_t parts_bytes(void);
void parts_freed(uint64_t raw);
int parts_load(pstate *P, const vka_gkey *k, gpl_parts *G, int frame);   // the shader parts made before play (vka_psoparts.c)
int parts_has(vka_shader *const sh[VKA_NSTAGE], uint64_t id, const vka_gkey *k);
void parts_for_link(pstate *P, const vka_gkey *k, gpl_parts *G);
enum { PT_STARTS = 32 };   // places the pixel shader's descriptors may start at (pad_units / VKA_PAD_UNITS), more than any game's
int gpl_made(const gpl_parts *G);
static inline int gpl_ready(const gpl_parts *G) { return gpl_made(G) == 3; }   // both: a link of them compiles no shader
void parts_note(const pstate *P, const vka_gkey *k, const gpl_parts *G);
const prefskey *parts_known(vka_shader *const sh[VKA_NSTAGE], const vka_layout *lay, const vka_gkey *k);
int gpl_shader_parts(pstate *P, gpl_parts *G, VkPipeline *part, uint32_t *nparts, int cached);
VkPipeline gpl_link(pstate *P, const vka_gkey *k, int *ready);
int pso_overlap(void);
// The background compiles' gate (vka_psogate.h): the asynchronous threads' compiles (draws wait for them) first, the optimizer's and prewarm's after them, as many at once
// as MemAvailable and the memory maps' headroom allow (DM_VK_PSO_SLOTS at most, default 4; 1 on Turnip, gate_cap), a shader known to compile long (.heavy) alone. It replaced one mutex
// (g_pw_one) that on Turnip ran every background compile one at a time in whatever order the threads reached it: with Ocarina of Time's market, 431 pipelines that
// draws waited for queued behind 751 prewarm keys, and after them still drained at one pipeline at a time with 1.7 GB of memory and half the maps budget free.
// The memory and maps it reads are refreshed at most every 500 ms, by the thread that finds them stale, outside the gate's lock (/proc/self/maps takes milliseconds)
static inline uint64_t mem_avail_mb(void);
extern _Atomic int g_gate_slots, g_gate_slots_logged, g_gate_maps, g_gate_mx;
extern _Atomic uint64_t g_gate_spec_held, g_gate_spec_since, g_gate_spec_cached;
extern _Atomic uint64_t g_gate_t, g_gate_frame_wait_ns, g_gate_spec_wait_ns;
extern _Atomic int g_prep;
extern _Thread_local int g_gate_cs;
int gate_slots(void);
// When the maps went over the speculative builds' share (0: under it now): nxhost_prepare_progress, pw_wait_maps
static inline void spec_since(int over) { uint64_t none = 0; if (over) atomic_compare_exchange_strong(&g_gate_spec_since, &none, now_ns()); else atomic_store(&g_gate_spec_since, 0); }
// frame: a compile a draw waits for (an asynchronous thread's); heavy: its shader is in the .heavy list; cached (NULL: a build that compiles): a speculative build that
// can be made from the driver's pipeline cache alone (pw_main): over the maps' share it enters with *cached = 1 and must not compile (vkpg_spec_mode).
// Returns the token gate_leave takes (-1: not gated)
int hold_live(void);
int gate_enter(int frame, int heavy, int *cached);
void gate_leave(int tok);
int hw_enter(int heavy, int *cached);
void hw_leave(int tok);
int hw_release(void);
int hw_hold(int tok, uint64_t key);
// A job's shaders against the .heavy list: its pre-rasterization (or compute) shader or its fragment shader
static inline int gate_heavy(const vka_shader *pre, const vka_shader *fs) { return (pre && heavy_has(pre->key)) || (fs && heavy_has(fs->key)); }
uint64_t gate_hold(int tok, uint64_t key);
extern _Atomic uint64_t g_opt_burst;
extern uint64_t g_opt_waiting, g_nopt;   // g_mu
extern _Atomic uint64_t g_opt_freed;
void opt_queue(gval *g, vka_shader *const sh[VKA_NSTAGE], const vka_layout *lay, const vka_gkey *k);
extern _Atomic uint64_t g_la_seen, g_la_known, g_la_queued, g_la_done, g_la_unres, g_la_budget, g_la_gpl, g_la_nodonor, g_la_other, g_la_left, g_la_flinks, g_la_fready, g_la_stored;
int la_on(void);
void la_learn(const uint64_t key[5], const void *kb, uint32_t klen, int known);
int la_known(const uint64_t key[5]);
void la_prewarmed(int kind, int built);
// Behind the prewarm threads and the optimizer: they share the gate's slots with this thread (one on Turnip), the boot hold waits for the prewarm's pipelines, and an
// optimized pipeline replaces a linked one that draws slower until it is there; what is made here is for a draw that has not come yet
int pw_running(void);
void la_start(void);
extern pthread_mutex_t g_pw_mu;
extern _Thread_local uint64_t g_pw_build_hash;
extern uint8_t *g_pw_load;
extern size_t g_pw_load_len;
extern uint32_t g_pw_load_n;
extern _Atomic int g_prepare_state;
extern _Atomic uint32_t g_pw_checked, g_pw_failed, g_pw_left, g_pw_later;
extern uint32_t g_pw_target;
extern int g_pw_room;
void pw_observe(uint64_t hash, uint64_t cost_ns, int requested);
void pw_used(gval *g);
// A graphics pipeline's stages as a record's five slots (vka_pwlist.h): a vertex pipeline's are its first five, a mesh pipeline's mesh, fragment and task
static inline void pw_slots(vka_shader *const sh[VKA_NSTAGE], vka_shader *s5[5], int *kind) {
    if (sh[7]) { *kind = VKA_PW_MESH; s5[0] = sh[7]; s5[1] = sh[1]; s5[2] = sh[6]; s5[3] = s5[4] = NULL; }
    else { *kind = VKA_PW_GFX; for (int i = 0; i < 5; i++) s5[i] = sh[i]; }
}
void pw_note(int kind, vka_shader *const sh[5], const void *kb, uint32_t klen, uint64_t cost_ns);
void pw_note_cs(vka_shader *cs, uint64_t umask, uint64_t smask, uint64_t cost_ns);
void pw_mark_bad(size_t off);
void pw_explain(int kind, vka_shader *const sh[5], const vka_gkey *k, uint32_t klen, double ms, int linked, const char *where, const char *extra);
gval *gfx_obtain(const gkey_full *fk, uint64_t h, size_t len, vka_shader *const sh[VKA_NSTAGE], const vka_layout *lay, const vka_gkey *k, int prewarm, int *made);
VkPipeline cs_obtain(vka_shader *cs, const vka_layout *lay, int prewarm, int *made, uint64_t umask, uint64_t smask, int frame);
int gfx_cached(const gkey_full *fk, uint64_t h, vka_shader *const sh[VKA_NSTAGE], const vka_layout *lay, const vka_gkey *k, int *made);
int cs_cached(vka_shader *cs, const vka_layout *lay, uint64_t umask, uint64_t smask, int *made);
int parts_stored(vka_shader *const sh[VKA_NSTAGE], const vka_layout *lay, const vka_gkey *k);
extern int g_prep_floor, g_prep_guard;
extern _Atomic int g_prep_low;
int prep_low_memory(uint64_t available);
int pw_wait_maps(int *tok, int heavy);
// MemAvailable in MiB (/proc/meminfo; 0 = not known)
static inline uint64_t mem_avail_mb(void) {
    uint64_t total, avail; vka_ram_now(&total, &avail);
    return avail && avail < (1ull << 20) ? 1 : avail >> 20;   // only a missing sample may bypass the reserve
}
void prep_limit(const char *phase, const char *reason, int limit, uint64_t mb, int reserve, int maps, int max);
int pw_memu_rec(const pwrec *r);
extern size_t *g_pw_order;
extern uint32_t g_pw_mesh;
void pw_work_done(uint32_t i, uint64_t t0);
int pw_order(int saver);
extern pthread_mutex_t g_eta_mu;
extern vkpg_work g_prep_work;
extern uint64_t *g_hc_keys;
extern unsigned g_hc_n;
enum { HC_SKIPPED = 0, HC_MADE = 1, HC_PRESENT = 2 };
extern int g_hc_private;
int hc_present(uint64_t key);
void hc_start(void);
int hc_build(unsigned i);
int hc_finish(unsigned made);
int pass_progress(const char *part, uint32_t done, uint32_t n, uint32_t skipped);
void busy_wait(gval *g);
typedef struct as_job { struct as_job *next; gval *g; size_t len; vka_shader *sh[VKA_NSTAGE]; vka_layout lay; vka_gkey k; uint64_t t0, cost; int cs; uint64_t umask, smask; } as_job;   // umask, smask: a compute job's retyped images (cs_obtain)
extern as_job *g_as_head, **g_as_tail;
extern pthread_mutex_t g_as_mu;
extern pthread_cond_t g_as_cv;
extern _Atomic uint64_t g_as_queued, g_as_made, g_as_skips, g_as_ns, g_as_lat_max_ns;
extern _Atomic int g_as_depth, g_as_depth_max;
extern _Atomic uint64_t g_csw_n, g_csw_late, g_csw_ns;
uint64_t as_cost(vka_shader *const sh[VKA_NSTAGE]);
VkResult cs_build(gval *g, vka_shader *cs, const vka_layout *lay, uint64_t umask, uint64_t smask, int prewarm, int async);
int as_threads(void);
extern _Thread_local int vka_pso_wait;
// Successful calls to the Vulkan driver, grouped by the thread that needed the pipeline.
enum { CS_FRAME, CS_ASYNC, CS_PREP, CS_PATHS };
static const char *cs_cache_status(VkPipelineCreationFeedback fb) {
    if (!(fb.flags & VK_PIPELINE_CREATION_FEEDBACK_VALID_BIT)) return "unknown";
    return (fb.flags & VK_PIPELINE_CREATION_FEEDBACK_APPLICATION_PIPELINE_CACHE_HIT_BIT) ? "hit" : "miss";
}
void cs_measure(unsigned path, VkPipelineCreationFeedback fb, VkResult result, uint64_t ns, int typed);
void vka_compute_report_log(void);
int vka_prepare_compute_pipeline(vka_shader *cs, const vka_layout *lay, uint64_t umask);
#include "vka_psoparts.h"
extern int vka_importing;
extern _Atomic int vka_cache_full;
#pragma GCC visibility pop
#endif
#endif

// Services whose client a game links into its own main (nn::sf::hipc), and sessions the SDK gets from another service (the Switch 2's camera, below): Animal Crossing: New Horizons 3.0.3 carries the clients of olsc:u (cloud save data backup settings,
// main+0x404bc6c) and npns (push notifications). The SDK's client code connects through sm (an abort in sm::Initialize under InitializeHipcServiceResolution, from main+0x5b8198) and talks
// HIPC through svcSendSyncRequest; the host has neither. It hands out sessions of its own instead and answers each request in the message buffer, for the services listed in sf_served:
// success, the output data zeroed, no objects or handles. For olsc that reads as "backup off for every user", so the game leaves the settings alone (main+0x2809c8c asks per user and
// switches backup off where it is on). Audio and HID clients can open and close service objects and share handles. An unknown service gets empty output and a red line: refused as sm refuses an unregistered
// service, the SDK aborts, so one call nobody had replaced ended the game. The file system's own services fail every request (fsp_answer: a false success could lose a save); DM_SF_REFUSE=1 refuses them all.
// The SDK's own client functions are taken over where they reach the kernel (their calls inside sdk go through its PLT): the session manager's CreateNewSession runs natively on
// DuplicateSession, and ConvertToDomainImpl on QueryPointerBufferSize and ConvertSessionToDomain. DM_SF_TRACE=1 dumps every request.
// Message layout (Atmosphère / libnx): HIPC header {u16 type, counts of X / A / B / W descriptors; u32 data words, receive list, special header flag}, the special header and descriptors,
// then the data words, whose CMIF part starts 16-byte aligned to the buffer: in a domain session the domain header {u8 type, u8 objects, u16 size, u32 object, u32, u32 token} first,
// then {"SFCI", version, command, token} and the arguments. The response is the same with {u32 objects, 3 × u32} and {"SFCO", version, result, token}
#include "guest/hle.h"
#include "guest/handles.h"
#include "guest/arm32_hooks.h"
#include "media/audren_service.h"
#include "sf_hid.h"
#include "sf_irs.h"
#include <pthread.h>

// A service's own answer to a command: its result, and a kernel handle to copy to the client in *copy (0: none). NULL: success, zeroed output (olsc:u)
typedef Result (*sf_answer)(unsigned cmd, uint32_t *copy);
// Duplicate handles share their service object and domain children. Object IDs increase
// across closes so an old ID cannot address a newly opened service object.
typedef struct { aud_object audio; hid_object hid; } sf_object;
typedef struct {
    unsigned refs, next;
    int hid;
    uint32_t message[0x1800/4];  // descriptors plus at most 1023 HIPC data words
    struct { unsigned id; sf_object object; } objects[16];
} sf_channel;
typedef struct {
    dm_object object;
    sf_channel *channel;
    char name[16];
    int domain, zero;
    unsigned seen;
    sf_answer answer;
} sf_session;
static pthread_mutex_t g_sf_mu = PTHREAD_MUTEX_INITIALIZER;
// notif:a, the reminder alarms (nn::notification, linked by most SDKs; Fit Boxing 3 lists them when its Settings open, PR 1974): the SDK's client sends only 1000 Initialize (with the process
// ID), 500 Register, 510 Update, 520 List, 530 LoadApplicationParameter and 540 Delete (SDK 21's sdk+0x58ac80..0x58ad10), and aborts on any failure; its notification event comes from am.
// The host schedules no alarms, so zeroed output is its answer: no alarms listed, a registration that never fires (ID 0), a parameter of 0 bytes
// mnpp:app (13.0.0+): Initialize takes a PID and a reserved u64, SubmitEvent a Uid and an input buffer; neither has output. SNES Classics 6.0.0 links its own client and aborts
// when sm refuses it (0xe15, main+0x37080). An offline stand-in: events are acknowledged and discarded, with no queue kept for an upload (services.md, "Mission events through mnpp:app")
static const char *const sf_served[] = {"olsc:u", "caps:su", "caps:u", "caps:a", "caps:c", "caps:sc", "caps:ss", "notif:a", "mnpp:app"};

static void sf_object_close(sf_object obj) {
    if (obj.audio.kind) aud_service_close(obj.audio);
    if (obj.hid.kind) hid_object_close(&obj.hid);
}
static void sf_destroy(void *p) {
    sf_session *s = p;
    if (s->channel) {
        dm_host_mutex_lock(&g_sf_mu);
        sf_channel *a = s->channel;
        if (!--a->refs) {
            for (size_t j = 0; j < sizeof a->objects / sizeof *a->objects; j++) sf_object_close(a->objects[j].object);
            free(a);
        }
        pthread_mutex_unlock(&g_sf_mu);
    }
    free(s);
}
// A session has one kernel handle. In-flight requests hold references of
// their own, so either close path can remove the handle while they finish.
static uint32_t sf_new(const char *name, int domain, int zero, sf_answer answer, sf_channel *channel) {
    sf_session *s = calloc(1, sizeof *s);
    if (!s) return 0;
    dm_object_init(&s->object, DM_SESSION, sf_destroy);
    strlcpy(s->name, name, sizeof s->name);
    s->domain = domain;
    s->zero = zero;
    s->answer = answer;
    s->channel = channel;
    uint32_t h = dm_handle_publish(&s->object);
    if (!h) free(s);
    return h;
}
static uint32_t sf_object_session(sf_object root) {
    sf_channel *a = calloc(1, sizeof *a);
    if (!a) return 0;
    a->refs = a->next = a->objects[0].id = 1;
    a->objects[0].object = root;
    a->hid = !!root.hid.kind;
    const char *name = root.hid.kind == HID_APPLET_RESOURCE ? "hid:ar" : root.hid.kind ? "hid" : "audren:u";
    uint32_t h = sf_new(name, 0, a->hid, NULL, a);
    if (!h) free(a);
    return h;
}

// A host session the host hands out itself, not through sm: answered like the served services
uint32_t dm_sf_host_session(const char *name) {
    uint32_t h = sf_new(name, 0, 0, NULL, NULL);
    if (h) LOGQ(hle, "sf: %s → host session %#x (every request succeeds with zeroed output)", name, h);
    return h;
}

// The Switch 2's camera (a USB camera, for GameChat's video). nn::camera::sdk::CreateCameraContext asks the graphics system's user session (gsv) for a session to the camera service and
// gives it to the caller as a UniqueNativeHandle (a 32-bit handle; SDK 22.2.0 sdk+0x2c42c0 writes it), with 0x3af3 when the SDK has no gsv session, which the host never opens. The game then
// talks to the camera through that session with the SDK's HIPC client. The host has no camera, so the session answers as a console with none: by Mario Kart World 1.8.0 (pull request #1116,
// not checked here) the game opens the camera with command 3 and takes 0xdc4 as "no camera" (any other error aborts), then asks for the camera's event with
// command 21 (a copied handle it attaches to a SystemEvent; an error aborts). So 0xdc4 for every command, and an event that never fires for 21
// Star Fox (SDK 21.4.4, its own camera module subsdk3): nn::camera::Initialize sends command 3 with the device name "Default" and takes success or 0xdc4 (any other result aborts, subsdk3+0x1ef4).
// With 0xdc4 it returns that to the game, which reads it as "This platform does not support the camera function." (vwebcam.switch2.cpp:997) and then dereferences a null on a path a console
// never takes (main+0xba54e4c): a Switch 2 supports the camera whether or not one is plugged in. So command 3 succeeds here, and so does 4 from Finalize (the module aborts on any failure there,
// subsdk3+0x200c); QueryDeviceConnection's 29 and any other command answer 0x7c4, which the module and the game read as "No camera device detected.", and the first unknown command logs its number.
// Mario Kart World 1.8.0 is the game that took 0xdc4 for "no camera" above; that build is not available, so it has not been run with these answers
static Result camera_answer(unsigned cmd, uint32_t *copy) {
    if (cmd == 3 || cmd == 4) return RES_OK;
    if (cmd == 21) { *copy = hle_new_event(NULL); return RES_OK; }
    if (cmd != 29) { static int once; if (!once++) LOGQ(hle, "sf: camera command %u answered 0x7c4 (no camera device)", cmd); }
    return 0x7c4u;
}
// The camera module takes the applet's camera resource before it opens a device (nn::applet::BeginUsingCameraResource read a null service object at sdk+0x1dfeb4): the host runs the only
// application, so the resource is always this game's. The context's end: the SDK's DestroyCameraContext asks the gsv session the host never opened and fails, which aborts Finalize
// (subsdk3+0x2010); the module closes the context's handle itself, so there is nothing left to do here
HLE_FORCE("_ZN2nn6camera3sdk20DestroyCameraContextEv", "camera context destroyed: nothing to release on the host", Result, h_cam_ContextEnd, void) { return RES_OK; }
HLE_FORCE("_ZN2nn6applet24BeginUsingCameraResourceEv", "applet camera resource: always available to this game", Result, h_applet_CamBegin, void) { return RES_OK; }
HLE_FORCE("_ZN2nn6applet22EndUsingCameraResourceEv", "applet camera resource released", Result, h_applet_CamEnd, void) { return RES_OK; }
HLE_FORCE("_ZN2nn6camera3sdk19CreateCameraContextEPNS_5gsdrv18UniqueNativeHandleE", "camera context (a camera service session through gsv) → a host session with no camera", Result, h_cam_Context,
          uint32_t *out) {
    *out = sf_new("camera", 0, 0, camera_answer, NULL);
    if (!*out) return 0xd201;
    LOGQ(hle, "sf: camera context → host session %#x (no camera)", *out);
    return RES_OK;
}

// The file system's services, reached by an nn::fs function the host does not take over. The session itself opens (command 1 of fsp-srv, SetCurrentProcess, has to succeed); everything else
// is "path not found" (2-1). The SDK hands a game the results 2-0 to 2-999 and ends it on any other (Atmosphère fs_results.hpp HandledByAllProcess, fs_context.cpp), and nothing is ever
// said to be written that is not. Each command is named once in the log
static Result fsp_answer(unsigned cmd, uint32_t *copy) {
    (void)copy; if (cmd == 1) return RES_OK;
    static uint32_t seen[2048]; uint32_t bit = 1u << (cmd & 31);   // under g_sf_mu
    if (!(seen[cmd >> 5 & 2047] & bit)) { seen[cmd >> 5 & 2047] |= bit; LOG("[RED] sf: the game's file system asks its service for command %u, which the host does not have: path not found", cmd); }
    return 2u | 1u << 9;
}

HLE_FORCE("_ZN2nn2sf4hipc31InitializeHipcServiceResolutionEv", "service name resolution (connects to sm); the host resolves the names it serves itself", Result, h_sf_InitRes, void) { return RES_OK; }
HLE_FORCE("_ZN2nn2sf4hipc29FinalizeHipcServiceResolutionEv", "service name resolution (sm)", void, h_sf_FinRes, void) {}
HLE_FORCE("_ZN2nn2sf4hipc20ConnectToHipcServiceEPNS_3svc6HandleEPKc", "connect to a service through sm → a host session for the services the host serves", Result, h_sf_Connect,
          uint32_t *out, const char *name) {
    if (!strncmp(name, "hid", 8)) {
        *out = sf_object_session((sf_object){.hid.kind = HID_MANAGER});
        return *out ? RES_OK : 0xd201u;
    }
    if (!strncmp(name, "audren:u", 8)) {
        dm_host_mutex_lock(&g_sf_mu);
        *out = sf_object_session((sf_object){.audio.kind = AUD_MANAGER});
        pthread_mutex_unlock(&g_sf_mu);
        return *out ? RES_OK : AUD_FAILED;
    }
    if (!strncmp(name, "irs", 8)) { *out = sf_new("irs", 0, 1, irs_answer, NULL); return *out ? RES_OK : 0xd201u; }
    for (size_t k = 0; k < sizeof sf_served / sizeof *sf_served; k++)
        if (!strncmp(name, sf_served[k], 8)) { *out = dm_sf_host_session(sf_served[k]); return *out ? RES_OK : 0xd201; }
    const char *refuse = getenv("DM_SF_REFUSE");
    if (refuse && atoi(refuse)) {
        LOG("[RED] sf: the game connects to service %.8s itself, which the host does not serve", name);
        return 0xe15u;   // sm ResultNotRegistered
    }
    char any[9]; snprintf(any, sizeof any, "%.8s", name);
    int fsp = !strncmp(name, "fsp-", 4);
    *out = sf_new(any, 0, !fsp, fsp ? fsp_answer : NULL, NULL);
    if (!*out) return 0xd201;
    if (fsp) LOGQ(hle, "sf: %s → host session %#x (every request fails: path not found)", any, *out);
    else LOG("[RED] sf: the game connects to service %s itself, which the host does not know: every request succeeds with empty output", any);
    return RES_OK;
}
HLE_FORCE("_ZN2nn2sf4hipc24CloseClientSessionHandleENS_3svc6HandleE", "close a session (kernel handle) → the host session", void, h_sf_Close, uint32_t h) {
    sf_session *s = dm_handle_take(h, DM_SESSION);
    if (!s) LOG("[RED] sf: CloseClientSessionHandle on %#x, not a host session", h);
    dm_object_release(s);
}
// Control requests: the pointer buffer is the server's receive buffer for X descriptors (none: the host reads them in place), the domain conversion makes the session's object 1, a duplicate
// is a new session to the same object
HLE_FORCE("_ZN2nn2sf4hipc6client22QueryPointerBufferSizeEPtNS_3svc6HandleE", "control request: pointer buffer size of a session → 0 for a host session", Result, h_sf_PtrBuf, uint16_t *out, uint32_t h) {
    sf_session *s = dm_handle_get(h, DM_SESSION);
    if (!s) { LOG("[RED] sf: QueryPointerBufferSize on %#x, not a host session", h); return RES_FAIL; }
    dm_object_release(s);
    *out = 0; return RES_OK;
}
HLE_FORCE("_ZN2nn2sf4hipc6client22ConvertSessionToDomainEPNS0_4cmif18CmifDomainObjectIdENS_3svc6HandleE", "control request: convert a session to a domain → the host session's object 1", Result, h_sf_ToDomain,
          uint32_t *out, uint32_t h) {
    sf_session *s = dm_handle_get(h, DM_SESSION);
    if (!s) { LOG("[RED] sf: ConvertSessionToDomain on %#x, not a host session", h); return RES_FAIL; }
    dm_host_mutex_lock(&g_sf_mu);
    s->domain = 1;
    pthread_mutex_unlock(&g_sf_mu);
    dm_object_release(s);
    *out = 1; return RES_OK;
}
HLE_FORCE("_ZN2nn2sf4hipc6client16DuplicateSessionEPNS_3svc6HandleES4_", "control request: clone a session → a new host session to the same service", Result, h_sf_Dup, uint32_t *out, uint32_t h) {
    sf_session *s = dm_handle_get(h, DM_SESSION);
    if (!s) { LOG("[RED] sf: DuplicateSession on %#x, not a host session", h); return RES_FAIL; }
    dm_host_mutex_lock(&g_sf_mu);
    *out = sf_new(s->name, s->domain, s->zero, s->answer, s->channel);
    if (*out && s->channel) s->channel->refs++;
    pthread_mutex_unlock(&g_sf_mu);
    dm_object_release(s);
    return *out ? RES_OK : AUD_FAILED;
}
HLE_FORCE("_ZN2nn2sf4hipc6client18DuplicateSessionExEPNS_3svc6HandleES4_j", "control request: clone a session (with a tag) → a new host session to the same service", Result, h_sf_DupEx,
          uint32_t *out, uint32_t h, unsigned tag) { (void)tag; return h_sf_Dup(out, h); }

// Map-alias descriptors hold 58 address bits and 36 size bits. Auto-select
// supplies an empty map descriptor when the buffer uses a pointer descriptor.
static uint64_t sf_ptr(uint64_t a) { return a && g_is_arm32 ? (uint64_t)(uintptr_t)arm32_ptr((uint32_t)a) : a; }   // a 32-bit game's address, where the host finds it
static aud_buffer sf_alias(const uint32_t *p) {
    return (aud_buffer){sf_ptr(p[1] | (uint64_t)(p[2] >> 28) << 32 | (uint64_t)(p[2] >> 2 & 0x3fffff) << 36),
                        p[0] | (uint64_t)(p[2] >> 24 & 15) << 32};
}
// An unknown service's output buffers: the map-alias receive descriptors and the receive list after the data words. Left alone they would hand the game its own stack as the answer
static void sf_zero_outputs(const uint32_t *m, size_t b, unsigned nb, size_t end_data, uint64_t size) {
    for (unsigned k = 0; k < nb; k++) { aud_buffer o = sf_alias(m + b + 3 * k); if (o.addr && o.size) memset((void *)(uintptr_t)o.addr, 0, o.size); }
    unsigned mode = m[1] >> 10 & 15, nc = mode >= 3 ? mode - 2 : mode == 2;
    if (nc * 8 > size - end_data) return;
    for (const uint32_t *c = m + end_data / 4; nc--; c += 2) { uint64_t a = sf_ptr(c[0] | (uint64_t)(c[1] & 0xffff) << 32); if (a && c[1] >> 16) memset((void *)(uintptr_t)a, 0, c[1] >> 16); }
}
static Result sf_object_request(sf_channel *a, unsigned obj, unsigned dtype, unsigned cmd, int domain, int *handled,
                               const aud_request *req, aud_reply *reply, uint32_t *move, uint32_t *child) {
    size_t count = sizeof a->objects / sizeof *a->objects, i = 0;
    while (i < count && a->objects[i].id != obj) i++;
    if (!obj || i == count) return SF_NO_OBJECT;
    sf_object *target = &a->objects[i].object;
    if (dtype == 2) {
        sf_object_close(*target);
        a->objects[i].id = 0;
        *target = (sf_object){0};
        return RES_OK;
    }
    sf_object opened = {0};
    Result r;
    if (target->hid.kind) {
        if (target->hid.kind == HID_MANAGER && cmd == 0xc26 && req->copies == 1) return hid_initialize_jcms(req->work_handle);
        if (cmd != 0) { *handled = 0; return RES_OK; }   // retain the existing answer for unserved commands
        r = hid_resource(&target->hid, &reply->copy, &opened.hid);
    } else {
        r = aud_service_command(target->audio, cmd, req, reply);
        opened.audio = reply->child;
    }
    if (r || (!opened.audio.kind && !opened.hid.kind)) return r;
    if (!domain) {
        *move = sf_object_session(opened);
        if (*move) return RES_OK;
    } else {
        for (i = 0; i < count; i++) if (!a->objects[i].id && a->next < UINT32_MAX) {
            a->objects[i].id = *child = ++a->next;
            a->objects[i].object = opened;
            return RES_OK;
        }
    }
    sf_object_close(opened);
    return opened.hid.kind ? (domain ? 0xce01u : 0xd201u) : AUD_FAILED;
}

static int sf_request_buffers(aud_request *req, const uint32_t *m, size_t x, size_t ab, unsigned na, unsigned nb, size_t end_data, uint64_t size) {
    if (na) req->input = sf_alias(m + ab);
    if (nb) req->output = sf_alias(m + ab + na * 3);
    if (ab != x && !req->input.size) {
        uint32_t v = m[x];
        req->input = (aud_buffer){sf_ptr(m[x+1] | (uint64_t)(v >> 12 & 15) << 32 | (uint64_t)(v >> 6 & 0x3f) << 36), v >> 16};
    }
    unsigned mode = m[1] >> 10 & 15, nc = mode >= 3 ? mode - 2 : mode == 2;
    if (nc) {
        if (nc * 8 > size - end_data) return 0;
        const uint32_t *c = m + end_data / 4;
        if (!req->output.size) req->output = (aud_buffer){sf_ptr(c[0] | (uint64_t)(c[1] & 0xffff) << 32), c[1] >> 16};
    }
    return 1;
}

static Result sf_send_locked(sf_session *s, uint32_t h, uint32_t *m, uint64_t size) {
    if (!s || !m || ((uintptr_t)m & 3) || size < 0x40) { LOG("[RED] sf: SendSyncRequest on %#x (%llu bytes), not a host session", h, (unsigned long long)size); return 0xe401u; }   // kernel ResultInvalidHandle
    uint8_t *base = (uint8_t *)m;
    unsigned type = m[0] & 0xffff, nx = m[0] >> 16 & 15, na = m[0] >> 20 & 15;
    unsigned nb = m[0] >> 24 & 15, nw = m[0] >> 28, ndw = m[1] & 0x3ff;
    if (type == 2) return 0xf601u;
    unsigned sh = m[1] >> 31 ? m[2] : 0;
    size_t x = 2 + (m[1] >> 31) + 2 * (sh & 1) + (sh >> 1 & 15) + (sh >> 5 & 15);
    size_t ab = x + nx * 2, data = (ab + 3 * (na + nb + nw)) * 4;
    size_t cm = (data + 15) & ~(size_t)15, end_data = data + ndw * 4;
    int dom = s->domain && (type == 4 || type == 6);
    if (end_data > size || cm + (dom ? 16 : 0) > end_data) return 0xe401u;
    unsigned dtype = dom ? base[cm] : 1, obj = dom ? m[cm / 4 + 1] : 0;
    size_t hin = cm + (dom ? 16 : 0);
    if (dtype != 2 && hin + 16 > end_data) return 0xe401u;
    uint32_t magic = 0, ver = 0, cmd = 0;
    if (dtype != 2) { magic = m[hin / 4]; ver = m[hin / 4 + 1]; cmd = m[hin / 4 + 2]; }
    static int trace = -1; if (trace < 0) trace = getenv("DM_SF_TRACE") && atoi(getenv("DM_SF_TRACE"));
    if (trace) { char hx[3 * 0x80 + 1] = ""; for (unsigned k = 0; k < 0x80 && k < size; k++) snprintf(hx + 3 * k, 4, "%02x ", base[k]); LOG("sf: %s request: %s", s->name, hx); }
    if (type != 4 && type != 6) return 0xe401u;
    if (dtype != 2 && (dtype != 1 || magic != 0x49434653)) return 0xe401u;
    aud_reply reply = {0};
    uint32_t move = 0, child = 0;
    Result res = RES_OK;
    int handled = s->channel != NULL;
    if (handled) {
        size_t raw_end = end_data;
        if (dom && dtype == 1) {
            size_t len = m[cm / 4] >> 16;
            if (len < 16 || len > end_data - hin) return 0xe401u;
            raw_end = hin + len;
        }
        aud_request req = {.copies = sh >> 1 & 15};
        if (dtype == 1) { req.raw = base + hin + 16; req.size = raw_end - hin - 16; }
        if (req.copies) {
            const uint32_t *handles = m + 3 + 2 * (sh & 1);
            req.work_handle = req.copies == 2 && handles[0] == 0xffff8001u ? handles[1] : handles[0];  // the other handle is the current process
        }
        if (!sf_request_buffers(&req, m, x, ab, na, nb, end_data, size)) return 0xe401u;
        res = sf_object_request(s->channel, dom ? obj : 1, dtype, cmd, dom, &handled, &req, &reply, &move, &child);
        if (res == 0xe401u) return res;   // the kernel could not copy a handle, no CMIF reply
    }
    if (dtype == 2) { memset(base, 0, 16); return res; }
    if (!handled && s->zero) sf_zero_outputs(m, ab + 3 * na, nb, end_data, size);
    unsigned key = (obj & 0xff) << 16 | (cmd & 0xffff);   // log each object / command once
    int first = s->seen != key; s->seen = key;
    uint32_t copy = reply.copy;
    if (!handled && s->answer) res = s->answer(cmd, &copy);   // CMIF uses the whole command word, only the log key above is shortened
    if (!handled && ((first && LOG_ON(hle)) || trace)) LOG("sf: %s object %u command %u (%u data words in): %s%s", s->name, obj, cmd, ndw, res ? "fails" : "success, zeroed output", copy ? ", a copied handle" : "");
    // The response: no descriptors. Without a handle there is no special header, so the data words start at +8; a copied handle takes a special header (its copy count) and the handle,
    // so they start at +0x10. The CMIF part starts at +0x10 either way (16-byte aligned); everything after the headers up to the buffer's end reads as zero
    size_t end = size < 0x1000 ? size : 0x1000, dw = copy || move ? 0x10 : 8;
    if (handled) end = dw + 16 + (dom ? 16 : 0) + 16 + (res ? 0 : reply.value_size) + (child ? 4 : 0);
    memset(base, 0, end);
    m[1] = (uint32_t)((end - dw) / 4 < 0x3ff ? (end - dw) / 4 : 0x3ff);
    if (copy) { m[1] |= 1u << 31; m[2] = 1u << 1; m[3] = copy; }   // special header: no process ID, 1 copy handle, 0 move handles
    if (move) { m[1] |= 1u << 31; m[2] = 1u << 5; m[3] = move; }
    size_t out = 0x10 + (dom ? 16 : 0);
    uint32_t *o = (uint32_t *)(base + out); o[0] = 0x4f434653; o[1] = ver; o[2] = res; o[3] = 0;   // "SFCO"; a domain's out-object count before it stays 0
    if (handled) {
        if (!res) memcpy(o + 4, &reply.value, reply.value_size);
        if (child) { m[4] = 1; o[4] = child; }
    }
    return RES_OK;
}

HLE_FORCE_BIG("_ZN2nn2sf4hipc15SendSyncRequestENS_3svc6HandleEPvm", "send a request on a session (svcSendSyncRequest) → answered by the host for its sessions", Result, h_sf_Send,
          uint32_t h, uint32_t *m, uint64_t size) {
    sf_session *s = dm_handle_get(h, DM_SESSION);
    sf_session *discard = NULL;
    dm_host_mutex_lock(&g_sf_mu);
    sf_channel *channel = s ? s->channel : NULL;
    Result res;
    if (channel) {
        // A service request carries guest addresses and can run concurrently with
        // the client. Decode a checked snapshot, including all descriptor words.
        size_t n = size < sizeof channel->message ? size : sizeof channel->message;
        dm_guest_local.caller_sp = (uintptr_t)__builtin_dwarf_cfa();
        if (n < 0x40 || dm_guest_read_checked((uintptr_t)m, channel->message, n)) res = 0xe401u;
        else {
            res = sf_send_locked(s, h, channel->message, n);
            // The command may have returned an object or handle. If the response
            // cannot reach the client, ownership stays here.
            uint32_t words = channel->message[1];
            size_t written = (words >> 31 ? 16 : 8) + (words & 0x3ff) * 4;
            if (!res && (written > n || dm_guest_write_checked((uintptr_t)m, channel->message, written))) {
                const uint32_t *reply = channel->message;
                if (reply[1] >> 31) {
                    if (reply[2] == (1u << 5)) discard = dm_handle_take(reply[3], DM_SESSION);
                    else if (channel->hid) dm_object_release(dm_handle_take(reply[3], DM_SHARED_MEMORY));
                    else aud_service_close_event(reply[3]);
                } else if (s->domain && reply[4] == 1) {
                    aud_request req = {0}; aud_reply ignored = {0}; uint32_t move = 0, child = 0;
                    sf_object_request(channel, reply[12], 2, 0, 1, NULL, &req, &ignored, &move, &child);
                }
                res = 0xe401u;
            }
        }
        dm_guest_local.caller_sp = 0;
    } else res = sf_send_locked(s, h, m, size);
    pthread_mutex_unlock(&g_sf_mu);
    dm_object_release(discard);
    dm_object_release(s);
    return res;
}
Result sf_send_sync_request(uint32_t h, uint32_t *m, uint64_t size) { return h_sf_Send(h, m, size); }   // direct system calls (hle_svc.c, arm32_svc.c)

// The network request of nn::nifm: the functions (SubmitNetworkRequest ...) and the objects behind them, nn::nifm::NetworkConnection and nn::nifm::Request, which a game may also make itself.
// The host opens no nifm session, and the SDK's constructor aborts without one (0xca6e, SDK 22 sdk+0x589030), so the objects are the host's: offline, or accepted with DM_ONLINE=1.
// The functions use one object of their own, as in the SDK (GetGlobalNetworkConnectionPointer).
// The request is asynchronous on Horizon: SubmitNetworkRequest only hands it to the nifm service, and IsNetworkRequestOnHold stays true until the service has evaluated it, so a query
// right after the submission finds it on hold. Pikmin 4 (Unreal Engine 4.26, main+0x203f3b0) relies on that: it starts its BCAT thread, whose Run (main+0x203f510) sets its status
// to 2, submits, waits while on hold and sets 6 (done, offline), and only then stores status 1 itself; answered at once, a thread that ran first finished before that store, the 1 stayed,
// and the boot state machine (main+0x1f2f764, state 7) waited for the status forever at the black loading screen (about 1 boot in 6, 3 in 4 with four at once). Pikmin 4 sleeps 10 ms
// between its queries, so a request that is on hold at the first query is all it needs.
// Each query is an IPC to the nifm service on Horizon, which evaluates the request as it serves them (offline, a rejection), so the request is on hold for the first query after
// the submission and settled at the next. The hold used to be 50 ms of host time: Hades' NetworkPollThread (main+0x27aaa0) polls with SleepThread(0) and cancels after 2,000
// queries, 2,000 IPCs on the Switch but 0.1 ms here, so it cancelled and submitted again forever (1.17 billion queries a minute, a host core). Its stamp, now_ns() | 1, also read
// as settled at once whenever the next query came within the same 42 ns clock tick (30% of Hades' submissions)
#include "guest/hle.h"
#include "guest/arm32_hooks.h"
#include <pthread.h>

enum { REQ_FREE = 1, REQ_ON_HOLD = 2, REQ_ACCEPTED = 3 };   // nn::nifm::RequestState
#define RES_NIFM(d) (110u | (uint32_t)(d) << 9)
#define RES_NIFM_PROCESSING RES_NIFM(111)
#define RES_NIFM_DISABLED RES_NIFM(1111)   // network communication disabled: how a request ends with no network
typedef struct { int state; Result result; void *event; uint64_t binding, attached; _Alignas(16) uint8_t own_event[0x100]; } nifm_request;
static pthread_mutex_t g_nifm_mu = PTHREAD_MUTEX_INITIALIZER;

static void nifm_new(void *self, int autoclear) {
    nifm_request *r = calloc(1, sizeof *r); if (!r) die("nifm: no memory for a network request");
    memset(self, 0, g_is_arm32 ? 4 : 8);   // the session pointer, which the SDK's own methods read
    r->state = REQ_FREE; r->result = RES_NIFM_DISABLED; r->event = r->own_event;
    hle_bind_system_event(r->event, autoclear);
    r->binding = hle_system_event_binding(r->event);
    objmap_put(self, r);
}
static void nifm_delete(void *self) {
    nifm_request *r = objmap_del(self); if (!r) return;
    void *destroy = guest_sym("_ZN2nn2os18DestroySystemEventEPNS0_15SystemEventTypeE"); if (destroy) guest_call(destroy, GUEST_P(r->event), 0, 0, 0);
    free(r);
}
// A change of state signals the event. A request nobody knows (made before the host took over) reads as settled offline
static void nifm_set(nifm_request *r, int state, Result result) {
    r->state = state; r->result = result;
    hle_signal_system_event_binding(r->binding);
    if (r->attached) hle_signal_system_event_binding(r->attached);
}
static void nifm_settle(nifm_request *r) { nifm_set(r, dm_online() ? REQ_ACCEPTED : REQ_FREE, dm_online() ? RES_OK : RES_NIFM_DISABLED); }
static void nifm_submit(void *self, bool wait) {
    pthread_mutex_lock(&g_nifm_mu);
    nifm_request *r = objmap_get(self);
    if (r) { if (wait) nifm_settle(r); else nifm_set(r, REQ_ON_HOLD, RES_NIFM_PROCESSING); }
    pthread_mutex_unlock(&g_nifm_mu);
}
static void nifm_cancel(void *self) {
    pthread_mutex_lock(&g_nifm_mu);
    nifm_request *r = objmap_get(self); if (r && r->state != REQ_FREE) nifm_set(r, REQ_FREE, RES_NIFM_DISABLED);
    pthread_mutex_unlock(&g_nifm_mu);
}
// Each query of a request on hold is answered so once and settles it
static int nifm_query(const void *self, Result *result) {
    pthread_mutex_lock(&g_nifm_mu);
    nifm_request *r = objmap_get(self); int state = r ? r->state : REQ_FREE;
    if (result) *result = r ? r->result : RES_NIFM_DISABLED;
    if (state == REQ_ON_HOLD) nifm_settle(r);
    pthread_mutex_unlock(&g_nifm_mu);
    return state;
}
static void *nifm_event(const void *self) { nifm_request *r = objmap_get(self); return r ? r->event : NULL; }

// ---------- the functions ----------
static void *nifm_global(void) {
    static _Alignas(16) uint8_t object[0x400]; static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
    pthread_mutex_lock(&mu); if (!objmap_get(object)) nifm_new(object, 1); pthread_mutex_unlock(&mu);
    return object;
}
HLE_FORCE("_ZN2nn4nifm20SubmitNetworkRequestEv", "offline: the request is on hold for the first query, then settles as unavailable", void, h_nifm_Submit, void) { nifm_submit(nifm_global(), false); NET_TRACE("nifm::SubmitNetworkRequest"); }
HLE_FORCE("_ZN2nn4nifm27SubmitNetworkRequestAndWaitEv", "offline: the request settles as unavailable at once", void, h_nifm_SubmitWait, void) { nifm_submit(nifm_global(), true); NET_TRACE("nifm::SubmitNetworkRequestAndWait"); }
HLE_FORCE("_ZN2nn4nifm20CancelNetworkRequestEv", "offline: drops the pending request", void, h_nifm_Cancel, void) { nifm_cancel(nifm_global()); NET_TRACE("nifm::CancelNetworkRequest"); }
HLE_FORCE("_ZN2nn4nifm22IsNetworkRequestOnHoldEv", "offline: on hold for the first query after the submission", int, h_nifm_OnHold, void) {
    int h = nifm_query(nifm_global(), NULL) == REQ_ON_HOLD; NET_TRACE("nifm::IsNetworkRequestOnHold -> %d", h); return h;
}
HLE_FORCE("_ZN2nn4nifm30AttachRequestStateUpdatedEventEPNS_2os15SystemEventTypeE", "event of the functions' request: signalled when its state changes", void, h_nifm_Attach, void *ev) {
    void *g = nifm_global(); hle_bind_system_event(ev, 1);
    // A game can destroy the event and bind another at the same address.
    uint64_t binding = hle_system_event_binding(ev);
    pthread_mutex_lock(&g_nifm_mu);
    ((nifm_request *)objmap_get(g))->attached = binding;
    pthread_mutex_unlock(&g_nifm_mu);
}
HLE_FORCE("_ZN2nn4nifm33GetGlobalNetworkConnectionPointerEv", "the functions' own NetworkConnection", void *, h_nifm_Global, void) { return nifm_global(); }

// ---------- NetworkConnection and Request: the same methods; each constructor and destructor has two names ----------
enum { EVENT_AUTO_CLEAR = 1 };   // the clear mode without the argument
#define NIFM_CLASS(c, id) \
    HLE_FORCE("_ZN2nn4nifm" c "6CancelEv", "network request object: dropped", void, h_##id##_Cancel, void *s) { nifm_cancel(s); } \
    HLE_FORCE("_ZN2nn4nifm" c "13CancelRequestEv", "network request object: dropped", void, h_##id##_CancelRequest, void *s) { nifm_cancel(s); } \
    HLE_FORCE("_ZN2nn4nifm" c "6SubmitEv", "network request object: on hold for one query, then settled", void, h_##id##_Submit, void *s) { nifm_submit(s, false); } \
    HLE_FORCE("_ZN2nn4nifm" c "13SubmitRequestEv", "network request object: on hold for one query, then settled", void, h_##id##_SubmitRequest, void *s) { nifm_submit(s, false); } \
    HLE_FORCE("_ZN2nn4nifm" c "13SubmitAndWaitEv", "network request object: settled at once", void, h_##id##_SubmitWait, void *s) { nifm_submit(s, true); } \
    HLE_FORCE("_ZN2nn4nifm" c "20SubmitRequestAndWaitEv", "network request object: settled at once", void, h_##id##_SubmitRequestWait, void *s) { nifm_submit(s, true); } \
    HLE_FORCE("_ZN2nn4nifm" c "9GetResultEv", "network request object: being processed, then no network", Result, h_##id##_Result, void *s) { Result r; nifm_query(s, &r); return r; } \
    HLE_FORCE("_ZN2nn4nifm" c "14GetSystemEventEv", "network request object: the event of its state", void *, h_##id##_Event, void *s) { return nifm_event(s); } \
    HLE_FORCE("_ZNK2nn4nifm" c "22GetNetworkAccessStatusEv", "network request object: no access", int, h_##id##_Access, const void *s) { (void)s; return 0; }
NIFM_CLASS("17NetworkConnection", nc) NIFM_CLASS("7Request", nr)
HLE_FORCE("_ZN2nn4nifm17NetworkConnectionC1Ev", "network connection object of the host", void, h_nc_C1, void *s) { nifm_new(s, EVENT_AUTO_CLEAR); }
HLE_FORCE("_ZN2nn4nifm17NetworkConnectionC2Ev", "network connection object of the host", void, h_nc_C2, void *s) { nifm_new(s, EVENT_AUTO_CLEAR); }
HLE_FORCE("_ZN2nn4nifm17NetworkConnectionC1ENS_2os14EventClearModeE", "network connection object of the host", void, h_nc_C1m, void *s, int mode) { nifm_new(s, mode); }
HLE_FORCE("_ZN2nn4nifm17NetworkConnectionC2ENS_2os14EventClearModeE", "network connection object of the host", void, h_nc_C2m, void *s, int mode) { nifm_new(s, mode); }
HLE_FORCE("_ZN2nn4nifm17NetworkConnectionD1Ev", "network connection object of the host", void, h_nc_D1, void *s) { nifm_delete(s); }
HLE_FORCE("_ZN2nn4nifm17NetworkConnectionD2Ev", "network connection object of the host", void, h_nc_D2, void *s) { nifm_delete(s); }
HLE_FORCE("_ZN2nn4nifm7RequestC1ERKNS0_17RequestParametersE", "network request object of the host", void, h_nr_C1, void *s, const void *p) { (void)p; nifm_new(s, EVENT_AUTO_CLEAR); }
HLE_FORCE("_ZN2nn4nifm7RequestC2ERKNS0_17RequestParametersE", "network request object of the host", void, h_nr_C2, void *s, const void *p) { (void)p; nifm_new(s, EVENT_AUTO_CLEAR); }
HLE_FORCE("_ZN2nn4nifm7RequestC1ERKNS0_17RequestParametersENS_2os14EventClearModeE", "network request object of the host", void, h_nr_C1m, void *s, const void *p, int mode) { (void)p; nifm_new(s, mode); }
HLE_FORCE("_ZN2nn4nifm7RequestC2ERKNS0_17RequestParametersENS_2os14EventClearModeE", "network request object of the host", void, h_nr_C2m, void *s, const void *p, int mode) { (void)p; nifm_new(s, mode); }
HLE_FORCE("_ZN2nn4nifm7RequestD1Ev", "network request object of the host", void, h_nr_D1, void *s) { nifm_delete(s); }
HLE_FORCE("_ZN2nn4nifm7RequestD2Ev", "network request object of the host", void, h_nr_D2, void *s) { nifm_delete(s); }
HLE_FORCE("_ZNK2nn4nifm17NetworkConnection15IsRequestOnHoldEv", "network connection object: on hold for one query", int, h_nc_OnHold, const void *s) { return nifm_query(s, NULL) == REQ_ON_HOLD; }
HLE_FORCE("_ZNK2nn4nifm17NetworkConnection11IsAvailableEv", "network connection object: no network (accepted with DM_ONLINE=1)", int, h_nc_Available, const void *s) { return nifm_query(s, NULL) == REQ_ACCEPTED; }
HLE_FORCE("_ZN2nn4nifm17NetworkConnection15GetRequestStateEv", "network connection object: on hold for one query, then free", int, h_nc_State, const void *s) { return nifm_query(s, NULL); }
HLE_FORCE("_ZNK2nn4nifm7Request15GetRequestStateEv", "network request object: on hold for one query, then free", int, h_nr_State, const void *s) { return nifm_query(s, NULL); }
HLE_FORCE("_ZN2nn4nifm17NetworkConnection31HandleNetworkRequestErrorResultEv", "network connection object: not resolved, no system network screen", unsigned, h_nc_HandleErr, void *s) { (void)s; return 0; }
HLE_FORCE("_ZN2nn4nifm17NetworkConnection26HandleNetworkRequestResultEv", "network connection object: its result, no system network screen", Result, h_nc_Handle, void *s) { Result r; nifm_query(s, &r); return r; }

// ---------- options of a request, by its handle (the object's address): nothing to set ----------
#define NIFM_OPTION(m, id) HLE_FORCE(m, "option of a network request: ignored", Result, h_nifm_##id, void *handle, uint64_t value) { (void)handle; (void)value; return RES_OK; }
NIFM_OPTION("_ZN2nn4nifm27SetRequestRequirementPresetENS0_13RequestHandleENS0_17RequirementPresetE", ReqPreset)
NIFM_OPTION("_ZN2nn4nifm31SetRequestRequirementBySubmitIdENS0_13RequestHandleEj", ReqSubmitId)
NIFM_OPTION("_ZN2nn4nifm18SetRequestPriorityENS0_13RequestHandleEh", ReqPriority)
NIFM_OPTION("_ZN2nn4nifm21SetRequestRawPriorityENS0_13RequestHandleEh", ReqRawPriority)
NIFM_OPTION("_ZN2nn4nifm26SetRequestNetworkProfileIdENS0_13RequestHandleERKNS_4util4UuidE", ReqProfile)
NIFM_OPTION("_ZN2nn4nifm20SetRequestRejectableENS0_13RequestHandleEb", ReqRejectable)
NIFM_OPTION("_ZN2nn4nifm38SetRequestConnectionConfirmationOptionENS0_13RequestHandleENS0_28ConnectionConfirmationOptionE", ReqConfirm)
NIFM_OPTION("_ZN2nn4nifm20SetRequestPersistentENS0_13RequestHandleEb", ReqPersistent)
NIFM_OPTION("_ZN2nn4nifm17SetRequestInstantENS0_13RequestHandleEb", ReqInstant)
NIFM_OPTION("_ZN2nn4nifm21SetRequestSustainableENS0_13RequestHandleEb", ReqSustainable)
NIFM_OPTION("_ZN2nn4nifm16SetRequestGreedyENS0_13RequestHandleEb", ReqGreedy)
NIFM_OPTION("_ZN2nn4nifm18SetRequestSharableENS0_13RequestHandleEb", ReqSharable)
NIFM_OPTION("_ZN2nn4nifm21SetRequestKeptInSleepENS0_13RequestHandleEb", ReqKept)
NIFM_OPTION("_ZN2nn4nifm31RegisterRequestSocketDescriptorENS0_13RequestHandleEi", ReqSocket)
HLE_FORCE("_ZN2nn4nifm33UnregisterRequestSocketDescriptorENS0_13RequestHandleE", "option of a network request: ignored", Result, h_nifm_ReqSocketOff, void *handle) { (void)handle; return RES_OK; }

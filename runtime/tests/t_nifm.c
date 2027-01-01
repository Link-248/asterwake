// The network request (hle_nifm.c): as functions and as NetworkConnection / Request objects. Every way a game waits for one has to end, offline and with DM_ONLINE=1
#include "services/hle_nifm.c"
static struct { void *ev; int signals, autoclear; } g_ev[8]; static int g_nev, g_destroyed, checks, fails;
static int ev_of(void *ev) { for (int i = 0; i < g_nev; i++) if (g_ev[i].ev == ev) return i; return -1; }
void hle_bind_system_event(void *ev, int autoclear) { if (ev_of(ev) < 0) { g_ev[g_nev].ev = ev; g_ev[g_nev].signals = 0; g_ev[g_nev++].autoclear = autoclear; } }
int hle_signal_bound_system_event(void *ev) { int i = ev_of(ev); if (i >= 0) g_ev[i].signals = 1; return i >= 0; }
// Each bind at reused storage gets a new lifetime, as in the kernel.
uint64_t hle_system_event_binding(void *ev) { return (uint64_t)(ev_of(ev) + 1); }
int hle_signal_system_event_binding(uint64_t binding) {
    if (!binding || binding > (uint64_t)g_nev || !g_ev[binding - 1].ev) return 0;
    return hle_signal_bound_system_event(g_ev[binding - 1].ev);
}
static int wait_event(void *ev) { int i = ev_of(ev); if (i < 0 || !g_ev[i].signals) return 0; if (g_ev[i].autoclear) g_ev[i].signals = 0; return 1; }   // 0: this wait would never end
static void destroy_event(void *ev) { int i = ev_of(ev); if (i >= 0) { g_ev[i].ev = NULL; g_destroyed++; } }
void *guest_sym(const char *name) { return strstr(name, "DestroySystemEvent") ? (void *)destroy_event : NULL; }
static struct { const void *k; void *v; } g_map[8];
void objmap_put(const void *k, void *v) { for (int i = 0; i < 8; i++) if (!g_map[i].k) { g_map[i].k = k; g_map[i].v = v; return; } }
void *objmap_get(const void *k) { for (int i = 0; i < 8; i++) if (g_map[i].k == k) return g_map[i].v; return NULL; }
void *objmap_del(const void *k) { for (int i = 0; i < 8; i++) if (g_map[i].k == k) { g_map[i].k = NULL; return g_map[i].v; } return NULL; }
#define CHECK(c, s) do { checks++; if (!(c)) { fails++; printf("✗ %s (line %d)\n", s, __LINE__); } } while (0)

int main(int argc, char **argv) {
    (void)argv; int online = argc > 1; if (online) setenv("DM_ONLINE", "1", 1);
    // the functions: on hold for one query (Pikmin 4, Hades), then settled
    CHECK(!h_nifm_OnHold(), "nothing submitted");
    h_nifm_Submit(); CHECK(h_nifm_OnHold() && !h_nifm_OnHold() && !h_nifm_OnHold(), "on hold once per submission");
    h_nifm_Submit(); h_nifm_Cancel(); CHECK(!h_nifm_OnHold(), "cancelled");
    h_nifm_Submit(); h_nifm_SubmitWait(); CHECK(!h_nifm_OnHold(), "waited for");
    int mine; h_nifm_Attach(&mine); h_nifm_Submit(); CHECK(wait_event(&mine), "the attached event follows the functions' request");
    // an object, as the constructor finds it on the game's stack
    uint64_t obj[0x158 / 8]; memset(obj, 0xaa, sizeof obj); h_nc_C1(obj);
    CHECK(!obj[0] && h_nc_State(obj) == REQ_FREE && !h_nc_Available(obj) && h_nc_Result(obj), "a new object is free");
    int turns = 0; h_nc_SubmitRequest(obj); while (turns < 9 && h_nc_OnHold(obj)) turns++;
    CHECK(turns == 1 && h_nc_Available(obj) == online && (h_nc_Result(obj) == RES_OK) == online && (h_nc_Handle(obj) == RES_OK) == online && !h_nc_HandleErr(obj), "polled: settles");
    void *ev = h_nc_Event(obj); wait_event(ev); h_nc_SubmitRequest(obj); turns = 0;
    do { CHECK(wait_event(ev), "waiting for the event ends"); } while (turns++ < 9 && h_nc_OnHold(obj));
    CHECK(turns == 2, "waited for by event: one more round");
    h_nc_SubmitRequestWait(obj); CHECK(!h_nc_OnHold(obj) && h_nc_Available(obj) == online, "SubmitRequestAndWait");
    h_nc_CancelRequest(obj); CHECK(!h_nc_Available(obj) && h_nc_Result(obj), "cancelled");
    CHECK(!h_nifm_ReqPreset(obj, 1) && !h_nifm_ReqPriority(obj, 5) && !h_nifm_ReqPersistent(obj, 1), "options are taken");
    h_nc_D1(obj); CHECK(g_destroyed == 1 && !h_nc_Event(obj) && h_nc_State(obj) == REQ_FREE, "destroyed, and a call after that is harmless"); h_nc_D1(obj);
    h_nr_C1m(obj, NULL, 0); h_nr_Submit(obj); ev = h_nr_Event(obj); CHECK(wait_event(ev) && wait_event(ev), "a manual-clear event stays signalled"); h_nr_D1(obj);
    void *g = h_nifm_Global(); h_nifm_Submit(); CHECK(h_nc_State(g) == REQ_ON_HOLD && !h_nifm_OnHold(), "the functions share the global object");
    destroy_event(&mine);
    hle_bind_system_event(&mine, 1);   // another service at the same address
    h_nifm_Submit();
    CHECK(!wait_event(&mine), "an old network attachment cannot signal a replacement event");
    h_nifm_Attach(&mine); h_nifm_Cancel();
    CHECK(wait_event(&mine), "an explicit attachment reaches the new event");
    printf("nifm%s: %d checks, %d failed\n", online ? " online" : "", checks, fails); return fails != 0;
}

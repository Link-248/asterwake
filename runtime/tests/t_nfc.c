// Public NFC hooks must stop an older SDK from opening nfc:user, while preserving
// the existing NFP no-tag path. Exercise the real forced registrations, no guest SDK.
#include "services/hle_sdk16.c"

static int checks, fails, lookups;
#define CHECK(c, msg) do { checks++; if (!(c)) { fails++; fprintf(stderr, "FAIL: %s\n", msg); } } while (0)
void *guest_sym(const char *name) { (void)name; lookups++; return NULL; }
module_t *g_mod;
int g_nmod;
uint64_t g_t0_ns;
uint64_t now_ns(void) { return 0; }
static uint64_t g_guest; static int g_waited;
uint64_t guest_ns(void) { return g_guest; }
void guest_clock_read_wait(void) { g_waited++; }
int dm_sdk_major(void) { return 3; }
int dm_sdk_ounce(void) { return 0; }
static int nfp_init_imported = 1;   // the game imports nn::nfp::Initialize (h_nfp_LibState asks)
int dm_game_imports(const char *prefix) { return !strcmp(prefix, "_ZN2nn3nfp10InitializeEv") ? nfp_init_imported : 0; }
module_t *module_of(const void *p) { (void)p; return NULL; }
void dm_backtrace(uint64_t fp) { (void)fp; }
void hle_bind_system_event(void *ev, int autoclear) { (void)ev; (void)autoclear; }
void hle_signal_system_event(void *ev) { (void)ev; }
// The included SDK source also registers vsync hooks; NFC must never enter them.
uint64_t hle_system_event_binding(void *ev) { (void)ev; abort(); }
int hle_signal_system_event_binding(uint64_t binding) { (void)binding; abort(); }
uint32_t hle_hid_connected_npad(void) { return 0; }
void dm_host_helper_qos(qos_class_t q) { (void)q; }
static void *forced(const hle_force_ent *e, const char *name) {
    // ASan places redzones between section globals; inspect the emitted registration
    // objects individually instead of treating the Mach-O section as a packed array.
    CHECK(!strcmp(e->name, name) && e->fn, "forced registration has the exact public symbol and a function");
    CHECK(e->why && e->why[0], "forced hook has a reason");
    return e->fn;
}

// nn::diag's module list from the host's module table: an NRO is left out, a short buffer takes what fits
static void test_modules(void) {
    static uint8_t img[2][16]; static module_t m[3];
    strcpy(m[0].name, "main"); m[0].base = img[0]; m[0].size = 0x3000; m[0].ro_off = 0x1000; m[0].data_off = 0x2000;
    strcpy(m[1].name, "plugin"); m[1].nro = 1; m[1].base = img[1];
    strcpy(m[2].name, "sdk"); m[2].base = img[1]; m[2].size = 0x5000; m[2].ro_off = 0x3000; m[2].data_off = 0x4000;
    g_mod = m; g_nmod = 3;
    uint64_t buf[13]; void *out = NULL; buf[12] = 0xa5;
    CHECK(h_diag_ModSize() == 0x60, "module list size: two modules");
    CHECK(h_diag_Mods(&out, buf, 0x60) == 2 && out == buf && buf[12] == 0xa5, "two modules, within the buffer");
    CHECK(!strcmp((const char *)buf[0], "main") && buf[1] == (uint64_t)img[0] && buf[2] == 0x3000, "the first is main");
    CHECK(!strcmp((const char *)buf[6], "sdk") && buf[7] == (uint64_t)img[1] && buf[8] == 0x5000, "the NRO is left out");
    CHECK(h_diag_Mods(&out, buf, 0x5f) == 1 && h_diag_Mods(&out, NULL, 0) == 0, "a short buffer and none");
    uint64_t s = 0, e = 0;
    CHECK(h_diag_RoRange(&s, &e, (uint64_t)img[1]) == 1 && s == (uint64_t)img[1] + 0x3000 && e == (uint64_t)img[1] + 0x4000, "the sdk's read-only data");
    CHECK(h_diag_RoRange(&s, &e, 1) == 0, "no module at this address");
    g_mod = NULL; g_nmod = 0;
}

int main(void) {
    test_modules();
    // GetProgramTotalActiveTime (movie players time their frames with it): the guest clock, which stands still in the background, where a read waits
    g_t0_ns = 1000; g_guest = 6000; CHECK(h_oe_ActiveTime() == 5000 && g_waited == 1, "active time follows the guest clock"); g_t0_ns = 0;
    void (*init)(void) = forced(&hle_force_h_nfc_Init, "_ZN2nn3nfc10InitializeEv");
    void (*fini)(void) = forced(&hle_force_h_nfc_Fini, "_ZN2nn3nfc8FinalizeEv");
    int (*state)(void) = forced(&hle_force_h_nfc_State, "_ZN2nn3nfc8GetStateEv");
    unsigned (*enabled)(void) = forced(&hle_force_h_nfc_Enabled, "_ZN2nn3nfc12IsNfcEnabledEv");
    void (*nfp_init)(void) = forced(&hle_force_h_nfp_Init, "_ZN2nn3nfp10InitializeEv");
    void (*nfp_fini)(void) = forced(&hle_force_h_nfp_Fini, "_ZN2nn3nfp8FinalizeEv");
    Result (*list)(NfpDeviceHandle *, int *, int) = forced(&hle_force_h_nfp_List, "_ZN2nn3nfp11ListDevicesEPNS0_12DeviceHandleEPii");
    Result (*start)(const NfpDeviceHandle *) = forced(&hle_force_h_nfp_Start, "_ZN2nn3nfp14StartDetectionERKNS0_12DeviceHandleE");
    Result (*stop)(const NfpDeviceHandle *) = forced(&hle_force_h_nfp_Stop, "_ZN2nn3nfp13StopDetectionERKNS0_12DeviceHandleE");
    int (*device_state)(const NfpDeviceHandle *) = forced(&hle_force_h_nfp_State, "_ZN2nn3nfp14GetDeviceStateERKNS0_12DeviceHandleE");
    Result (*tag_info)(void *, const NfpDeviceHandle *) = forced(&hle_force_h_nfp_TagInfo, "_ZN2nn3nfp10GetTagInfoEPNS0_7TagInfoERKNS0_12DeviceHandleE");
    int (*nfp_lib)(void) = forced(&hle_force_h_nfp_LibState, "_ZN2nn3nfp8GetStateEv");
    if (fails) return 1;
    // The amiibo library's own state: Breath of the Wild and Tears of the Kingdom initialize it and attach their availability event only when it is not 1 (#613).
    // A game that does not import Initialize is told 1, so it does not start a client of its own for nfp:user (Kirby Air Riders)
    nfp_init_imported = 0; atomic_store(&g_nfp_through, -1);
    CHECK(nfp_lib() == 1, "NFP reads initialized for a game that cannot initialize it through the host");
    nfp_init_imported = 1; atomic_store(&g_nfp_through, -1);
    CHECK(nfp_lib() == 0, "NFP begins uninitialized");
    CHECK(state() == 0, "NFC begins uninitialized");
    CHECK(enabled() == 0, "NFC has no physical reader before initialization");
    nfp_init();
    CHECK(nfp_lib() == 1, "NFP initialization is observable");
    struct { uint64_t before; NfpDeviceHandle handle; uint64_t after; } device;
    memset(&device, 0xa5, sizeof device);
    int count = -1;
    CHECK(list(&device.handle, &count, 1) == RES_OK && count == 1, "existing NFP device remains available");
    CHECK(device.before == UINT64_C(0xa5a5a5a5a5a5a5a5) && device.after == UINT64_C(0xa5a5a5a5a5a5a5a5), "device enumeration respects output bounds");
    CHECK(start(&device.handle) == RES_OK && device_state(&device.handle) == NFP_STATE_SEARCH, "existing NFP detection can search without a tag");
    // Repeated entry/dismissal follows the caller's state check, init, disabled branch,
    // and conditional finalization. A missing forced export fails before this sequence.
    for (int pass = 0; pass < 3; pass++) {
        CHECK(state() == 0, "NFC entry starts finalized");
        if (state() != 1) init();
        CHECK(state() == 1, "NFC initialization is observable");
        CHECK(enabled() == 0, "initialization cannot fabricate physical NFC support");
        CHECK(device_state(&device.handle) == NFP_STATE_SEARCH, "NFC initialization preserves NFP detection");
        unsigned char output[0x80]; memset(output, 0x5a, sizeof output);
        CHECK(tag_info(output + 16, &device.handle) == (115u | 97u << 9), "tag access still returns tag-not-found");
        int unchanged = 1; for (unsigned i = 0; i < sizeof output; i++) if (output[i] != 0x5a) unchanged = 0;
        CHECK(unchanged, "no-tag result neither fabricates tag data nor overwrites guards");
        if (state()) fini();
        CHECK(state() == 0 && enabled() == 0, "dismissal finalizes NFC and keeps it disabled");
        CHECK(device_state(&device.handle) == NFP_STATE_SEARCH, "NFC finalization preserves NFP detection");
    }
    CHECK(stop(&device.handle) == RES_OK && device_state(&device.handle) == NFP_STATE_INIT, "NFP detection stops normally");
    nfp_fini();
    CHECK(nfp_lib() == 0, "NFP finalization is observable");
    CHECK(state() == 0, "NFP finalization leaves NFC finalized");
    nfp_init();
    CHECK(nfp_lib() == 1, "NFP initializes again after finalization");
    nfp_fini();
    CHECK(lookups == 0, "NFC and NFP hooks do not call an original SDK service path");
    printf("NFC availability: %d checks, %d failed\n", checks, fails);
    return fails != 0;
}

void dm_applet_enter(const char *name) { (void)name; }
void dm_applet_leave(void) {}

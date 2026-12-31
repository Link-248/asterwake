// hle_unopened.c: what a game reads after a call which the SDK could only answer through a session. No list may hold a count nobody wrote, and a web page session has to end by itself
#include "services/hle_unopened.c"
static void *g_bound, *g_signalled;
void hle_bind_system_event(void *ev, int autoclear) { (void)autoclear; g_bound = ev; }
void hle_signal_system_event(void *ev) { if (ev == g_bound) g_signalled = ev; }
static int g_sk_err; void dm_sk_seterr(int e) { g_sk_err = e; }
static int g_applets, g_entered; void dm_applet_enter(const char *n) { (void)n; g_applets++; g_entered++; } void dm_applet_leave(void) { g_applets--; }
static const void *g_page_arg; Result dm_web_page(void *rv, const void *arg, const char *call) { (void)call; g_page_arg = arg; return WEB_CLOSED(rv); }
static int checks, fails;
#define CHECK(c, s) do { checks++; if (!(c)) { fails++; printf("✗ %s\n", s); } } while (0)
int main(void) {
    CHECK(h_un_ldnSetProtocol() == RES_OK && h_un_ldnSetWirelessControllerRestriction() == RES_OK && h_un_ldnSetOperationMode() == RES_OK, "local wireless settings are taken");
    CHECK(h_un_ldnSendActionFrame() != RES_OK, "a frame is not sent");
    int n = 77; CHECK(h_un_albumGetAlbumScreenshotFileList(&n) == RES_OK && n == 0, "the album is empty");
    n = 77; CHECK(h_un_friendsGetFriendList(&n) == RES_OK && n == 0, "the friend list is empty");
    n = 77; CHECK(h_un_irsensorGetPointingProcessorStates(NULL, &n) != RES_OK && n == 0, "the infrared camera has no states");
    uint64_t span[2] = {1, 7}; CHECK(h_un_albumGetAlbumScreenshotFileList3(span) == RES_OK && !span[1], "the album is empty, as a span");
    uint8_t needed = 1; CHECK(h_un_irsFirmware(&needed, NULL) != RES_OK && !needed, "no camera firmware update");
    CHECK(h_un_accountNaGetResult() != RES_OK && h_un_accountLoadLicense() != RES_OK && h_un_sslInitializeN() == RES_OK, "an online request fails, the library itself starts");
    CHECK(h_un_stplOpen() != RES_OK && h_un_stplStart() != RES_OK && !h_un_stplAudioFree(), "game sharing: no session, no room for a guest's sound");
    CHECK(h_un_settingsGetTextToSpeechVoiceSpeed() == 1.0f && !h_un_settingsGetTextToSpeechFlag(), "text to speech: off, normal speed");
    void *session = NULL, *ev = NULL; uint64_t size = 9;
    CHECK(h_ws_Start(&session, &ev) == RES_OK && ev && ev == g_signalled, "a web page session: its exit event is signalled, so waiting for it ends");
    CHECK(!h_ws_Needs(&session) && !h_ws_Recv(&session, &size, NULL, 0) && !size && h_ws_Wait(&session, NULL) != RES_OK, "closed, with no message");
    uint32_t got = 9, certs = 9; CHECK(h_un_sslRead(&got, NULL, &got) != RES_OK && !got && h_un_sslPending() == -1, "a secure connection reads 0 bytes");
    got = 9; CHECK(h_un_sslHandshakeCerts(NULL, &got, &certs) != RES_OK && !got && !certs, "no handshake, no certificates");
    CHECK(!h_un_skHostCancel() && g_sk_err == 50 && !h_un_skCancelHandle() && h_un_skCancel() == -1, "a look-up that can be cancelled: the network is down");
    char url[8] = "x"; CHECK(h_un_friendsImageUrl(NULL, url) == RES_OK && !*url, "a profile picture has no address");
    static uint8_t page[0x1010]; memset(page, 7, sizeof page); CHECK(h_un_webOfflineGen0(page, page) == RES_OK && g_page_arg == page && page[0] == 1 && !page[8] && !page[0x1008], "a Switch 1 web page is closed as with B");
    memset(page, 7, sizeof page); CHECK(h_un_webSystemData(page) == RES_OK && page[0] == 1 && !page[8] && !page[0x1008], "a page from the console's own data is closed as with B");
    memset(page, 7, sizeof page); CHECK(h_un_webCalibration(page) == RES_OK && page[0] == 1 && !page[8] && !page[0x1008], "a calibration page is closed as with B");
    n = 77; CHECK(h_un_nfcList(NULL, &n) != RES_OK && !n && h_un_nfcStart() != RES_OK, "no NFC reader");
    h_un_nfcErrSet(0); CHECK(!h_un_nfcErr() && h_un_nfpErr(), "each error window setting is its own");
    uint16_t alarm = 7; uint64_t len = 7; CHECK(!h_un_alarmSet(&alarm) && !alarm && !h_un_alarmList() && !h_un_alarmPop(&len) && !len, "an alarm is refused, none is listed");
    int zone; h_un_timeZoneEvent(&zone); CHECK(g_bound == &zone && g_signalled != &zone, "a clock event is bound, not signalled");
    void *ifm = &n; g_sk_err = 0; CHECK(h_un_skOpen() == -1 && g_sk_err == 50 && h_un_skIfm(&ifm) == -1 && !ifm, "socket calls fail: the network is down");
    g_entered = 0; h_un_ecManage(); CHECK(g_entered == 1 && !g_applets, "a shop screen gives the game its focus back");
    h_un_ecMenu0(); CHECK(g_entered == 2 && !g_applets, "so does a page of the system menu's");
    uint64_t left = 9; CHECK(h_un_ecDataTryWait() && !h_un_ecDataWait() && h_un_ecDataSize(NULL, &left) != RES_OK && !left && h_un_ecDataGet() != RES_OK, "a shop request that was never made is over, with no data");
    left = 9; CHECK(h_un_ecDataGetAt(NULL, &left) != RES_OK && !left && h_un_ecResultTryWait() && h_un_ecResultGet() != RES_OK, "nor a result");
    setenv("DM_PROGRAM_ID", "0100f43008c44001", 1); CHECK(h_un_aocBase() == 0x0100f43008c45000ull, "add-on contents count from the application's number + 0x1000");
    CHECK(h_un_aocPath() != RES_OK && h_un_aocRequired() == RES_OK && h_un_ecRequired() == RES_OK, "add-on contents: no console path, those a game needs stay");
    CHECK(h_un_bcatSync() == 0x107a && h_un_bcatSyncAppDir() == 0x107a, "news data offline: the SDK's own 122-8");
    n = 77; CHECK(h_un_bcatEnum(&n) != RES_OK && !n, "no news data is listed");
    CHECK(!h_un_albumMakerRun() && !h_un_albumWriterInit() && h_un_albumWriterStart() != RES_OK, "no film is being made, and none starts");
    needed = 1; CHECK(h_un_accountThumb(&needed) == RES_OK && !needed && !h_un_nifmInternet() && !h_un_hidPenStates() && h_un_viCopyright() == RES_OK, "no save picture, no network, no pen, the copyright line is taken");
    void *hw = h_un_oeHealth(); CHECK(hw && hw == g_bound && hw == g_signalled, "the health warning is gone"); g_signalled = NULL;
    CHECK(h_un_oeHealth() == hw && !g_signalled, "the same event again, signalled only once");
    printf("unopened: %d checks, %d failed\n", checks, fails); return fails != 0;
}

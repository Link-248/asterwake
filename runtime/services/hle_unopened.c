// SDK functions which the SDK would answer through a service session. The host takes over each service's Initialize, so no session exists, and the function jumps through a null pointer
// or aborts. Found by calling every function without a handler in an emulator: these are the ones a game may call. The answers are those of a console with no network, camera or pictures.
#include "guest/hle.h"
#include <pthread.h>
void dm_sk_seterr(int e);   // hle_net.c: the calling thread's BSD error code
enum { UN_ENETDOWN = 50 };   // FreeBSD's "network is down"
#define TAKEN(m, note, id) HLE_FORCE(m, note, Result, id, void) { return RES_OK; }
#define FAILS(m, note, id) HLE_FORCE(m, note, Result, id, void) { return RES_FAIL; }
#define NOTHING(m, note, id) HLE_FORCE(m, note, uint64_t, id, void) { return 0; }   // void, false or 0
#define ONE(m, note, id) HLE_FORCE(m, note, float, id, void) { return 1.0f; }
#define NO_LIST1(m, note, id) HLE_FORCE(m, note, Result, id, int *count) { if (count) *count = 0; return RES_OK; }
#define NO_LIST1_64(m, note, id) HLE_FORCE(m, note, Result, id, uint64_t *span) { if (span) span[0] = span[1] = 0; return RES_OK; }
#define NO_LIST2(m, note, id) HLE_FORCE(m, note, Result, id, void *list, int *count) { (void)list; if (count) *count = 0; return RES_FAIL; }

// ---------- ldn: a setting is taken, so a game that insists on it goes on; a frame or a connection fails, as in hle_offline.c ----------
TAKEN("_ZN2nn3ldn20AddAcceptFilterEntryERKNS0_8NodeInfoE", "local wireless setting: nothing to set", h_un_ldnAddAcceptFilterEntry)
TAKEN("_ZN2nn3ldn17ClearAcceptFilterEv", "local wireless setting: nothing to set", h_un_ldnClearAcceptFilter)
TAKEN("_ZN2nn3ldn18DisableActionFrameEv", "local wireless setting: nothing to set", h_un_ldnDisableActionFrame)
TAKEN("_ZN2nn3ldn17EnableActionFrameERKNS0_19ActionFrameSettingsE", "local wireless setting: nothing to set", h_un_ldnEnableActionFrame)
TAKEN("_ZN2nn3ldn12ResetTxPowerEv", "local wireless setting: nothing to set", h_un_ldnResetTxPower)
TAKEN("_ZN2nn3ldn14SetHomeChannelEi", "local wireless setting: nothing to set", h_un_ldnSetHomeChannel)
TAKEN("_ZN2nn3ldn16SetOperationModeENS0_13OperationModeE", "local wireless setting: nothing to set", h_un_ldnSetOperationMode)
TAKEN("_ZN2nn3ldn11SetProtocolENS0_8ProtocolE", "local wireless setting: nothing to set", h_un_ldnSetProtocol)
TAKEN("_ZN2nn3ldn10SetTxPowerEi", "local wireless setting: nothing to set", h_un_ldnSetTxPower)
TAKEN("_ZN2nn3ldn22SetWirelessAudioPolicyENS_4util7BitPackIjNS0_24WirelessAudioPolicyFieldEEE", "local wireless setting: nothing to set", h_un_ldnSetWirelessAudioPolicy)
TAKEN("_ZN2nn3ldn27SetWirelessControllerPolicyENS_4util7BitPackIjNS0_29WirelessControllerPolicyFieldEEE", "local wireless setting: nothing to set", h_un_ldnSetWirelessControllerPolicy)
TAKEN("_ZN2nn3ldn32SetWirelessControllerRestrictionENS0_29WirelessControllerRestrictionE", "local wireless setting: nothing to set", h_un_ldnSetWirelessControllerRestriction)
FAILS("_ZN2nn3ldn15RecvActionFrameEPvPmPNS0_10MacAddressES4_PiS5_mNS_4util10BitFlagSetILi32ENS0_11MessageFlagEEE", "local wireless frame: not sent, none received", h_un_ldnRecvActionFrame)
FAILS("_ZN2nn3ldn15SendActionFrameENS0_10MacAddressES1_PKvmiNS_4util10BitFlagSetILi32ENS0_11MessageFlagEEE", "local wireless frame: not sent, none received", h_un_ldnSendActionFrame)

// ---------- irsensor: no camera (hle_offline.c) ----------
NOTHING("_ZN2nn8irsensor23GetImageProcessorStatusERKNS0_14IrCameraHandleE", "IR camera (cut): stopped", h_un_irsensorGetImageProcessorStatus)
NOTHING("_ZN2nn8irsensor20InitializeForLibraryERKNS0_14IrCameraHandleE", "IR camera (cut): stopped", h_un_irsensorInitializeForLibrary)
NOTHING("_ZN2nn8irsensor28ResetPulseRateProcessorStateERKNS0_14IrCameraHandleE", "IR camera (cut): stopped", h_un_irsensorResetPulseRateProcessorState)
NOTHING("_ZN2nn8irsensor23StopImageProcessorAsyncERKNS0_14IrCameraHandleE", "IR camera (cut): stopped", h_un_irsensorStopImageProcessorAsync)
NO_LIST2("_ZN2nn8irsensor36GetAdaptiveClusteringProcessorStatesEPNS0_32AdaptiveClusteringProcessorStateEPiilRKNS0_14IrCameraHandleE", "IR camera (cut): 0 states", h_un_irsensorGetAdaptiveClusteringProcessorStates)
NO_LIST2("_ZN2nn8irsensor48GetHandAnalysisSilhouetteStateWithFullFrameShapeEPNS0_45HandAnalysisSilhouetteStateWithFullFrameShapeEPiilRKNS0_14IrCameraHandleE", "IR camera (cut): 0 states", h_un_irsensorGetHandAnalysisSilhouetteStateWithFullFrameShape)
NO_LIST2("_ZN2nn8irsensor32GetPointingProcessorMarkerStatesEPNS0_28PointingProcessorMarkerStateEPiiRKNS0_14IrCameraHandleE", "IR camera (cut): 0 states", h_un_irsensorGetPointingProcessorMarkerStates)
NO_LIST2("_ZN2nn8irsensor26GetPointingProcessorStatesEPNS0_22PointingProcessorStateEPiiRKNS0_14IrCameraHandleE", "IR camera (cut): 0 states", h_un_irsensorGetPointingProcessorStates)
NO_LIST2("_ZN2nn8irsensor28GetTeraPluginProcessorStatesEPNS0_24TeraPluginProcessorStateEPiiljiRKNS0_14IrCameraHandleE", "IR camera (cut): 0 states", h_un_irsensorGetTeraPluginProcessorStates)
FAILS("_ZN2nn8irsensor27GetClusteringProcessorStateEPNS0_24ClusteringProcessorStateERKNS0_14IrCameraHandleE", "IR camera (cut)", h_un_irsensorGetClusteringProcessorState)
FAILS("_ZN2nn8irsensor22GetIrLedProcessorStateERKNS0_14IrCameraHandleE", "IR camera (cut)", h_un_irsensorGetIrLedProcessorState)
FAILS("_ZN2nn8irsensor23GetMomentProcessorStateEPNS0_20MomentProcessorStateERKNS0_14IrCameraHandleE", "IR camera (cut)", h_un_irsensorGetMomentProcessorState)
FAILS("_ZN2nn8irsensor26GetPulseRateProcessorStateEPNS0_23PulseRateProcessorStateERKNS0_14IrCameraHandleE", "IR camera (cut)", h_un_irsensorGetPulseRateProcessorState)
FAILS("_ZN2nn8irsensor30RunAdaptiveClusteringProcessorERKNS0_14IrCameraHandleERKNS0_33AdaptiveClusteringProcessorConfigE", "IR camera (cut)", h_un_irsensorRunAdaptiveClusteringProcessor)
FAILS("_ZN2nn8irsensor17RunIrLedProcessorERKNS0_14IrCameraHandleERKNS0_20IrLedProcessorConfigE", "IR camera (cut)", h_un_irsensorRunIrLedProcessor)
FAILS("_ZN2nn8irsensor20RunPointingProcessorERKNS0_14IrCameraHandleE", "IR camera (cut)", h_un_irsensorRunPointingProcessor)
FAILS("_ZN2nn8irsensor22RunTeraPluginProcessorERKNS0_14IrCameraHandleERKNS0_25TeraPluginProcessorConfigE", "IR camera (cut)", h_un_irsensorRunTeraPluginProcessor)

// ---------- album: the host has none (hle_offline.c) ----------
NO_LIST1("_ZN2nn5album21GetAlbumMovieFileListEPiPNS0_14AlbumFileEntryEi", "album: no pictures or films", h_un_albumGetAlbumMovieFileList)
NO_LIST1("_ZN2nn5album26GetAlbumScreenshotFileListEPiPNS0_14AlbumFileEntryEi", "album: no pictures or films", h_un_albumGetAlbumScreenshotFileList)
NO_LIST1("_ZN2nn5album26GetAlbumScreenshotFileListEPiPNS0_14AlbumFileEntryEiRKNS_7account3UidE", "album: no pictures or films", h_un_albumGetAlbumScreenshotFileList2)
NO_LIST1("_ZN2nn5album29GetAllAlbumScreenshotFileListEPiPNS0_14AlbumFileEntryEi", "album: no pictures or films", h_un_albumGetAllAlbumScreenshotFileList)
NO_LIST1_64("_ZN2nn5album26GetAlbumScreenshotFileListEPNS_4SpanINS0_14AlbumFileEntryEEES3_PKS2_NS0_13FileListOrderE", "album: no pictures", h_un_albumGetAlbumScreenshotFileList3)
FAILS("_ZN2nn5album23GetAlbumMovieStreamSizeEPmNS0_17MovieStreamHandleE", "album: none, fails", h_un_albumGetAlbumMovieStreamSize)
FAILS("_ZN2nn5album20InitializeMovieMakerEPvm", "album: none, fails", h_un_albumInitializeMovieMaker)
FAILS("_ZN2nn5album21InitializeMovieWriterEPvm", "album: none, fails", h_un_albumInitializeMovieWriter)
FAILS("_ZN2nn5album14LoadAlbumImageEPiS1_PNS0_18AlbumFileAttributeEPmPvmS5_mS5_mRKNS0_14AlbumFileEntryE", "album: none, fails", h_un_albumLoadAlbumImage)
FAILS("_ZN2nn5album14LoadAlbumImageEPiS1_PNS0_18AlbumFileAttributeEPvmS4_mRKNS0_14AlbumFileEntryE", "album: none, fails", h_un_albumLoadAlbumImage2)
FAILS("_ZN2nn5album14LoadAlbumImageEPiS1_PmPvmS3_mS3_mRKNS0_14AlbumFileEntryE", "album: none, fails", h_un_albumLoadAlbumImage3)
FAILS("_ZN2nn5album14LoadAlbumImageEPiS1_PvmS2_mRKNS0_14AlbumFileEntryE", "album: none, fails", h_un_albumLoadAlbumImage4)
FAILS("_ZN2nn5album23LoadAlbumThumbnailImageEPiS1_PNS0_18AlbumFileAttributeEPmPvmS5_mS5_mRKNS0_14AlbumFileEntryE", "album: none, fails", h_un_albumLoadAlbumThumbnailImage)
FAILS("_ZN2nn5album23LoadAlbumThumbnailImageEPiS1_PNS0_18AlbumFileAttributeEPvmS4_mRKNS0_14AlbumFileEntryE", "album: none, fails", h_un_albumLoadAlbumThumbnailImage2)
FAILS("_ZN2nn5album23LoadAlbumThumbnailImageEPiS1_PmPvmS3_mS3_mRKNS0_14AlbumFileEntryE", "album: none, fails", h_un_albumLoadAlbumThumbnailImage3)
FAILS("_ZN2nn5album23LoadAlbumThumbnailImageEPiS1_PvmS2_mRKNS0_14AlbumFileEntryE", "album: none, fails", h_un_albumLoadAlbumThumbnailImage4)
FAILS("_ZN2nn5album25PrecheckToStartMovieMakerEm", "album: none, fails", h_un_albumPrecheckToStartMovieMaker)
FAILS("_ZN2nn5album26PrecheckToStartMovieWriterEm", "album: none, fails", h_un_albumPrecheckToStartMovieWriter)

// ---------- account, friends, web, err: online or a console screen, unavailable ----------
FAILS("_ZN2nn7account36CheckNetworkServiceAvailabilityAsyncEPNS0_12AsyncContextE", "network service account (cut)", h_un_accountCheckNetworkServiceAvailabilityAsync)
FAILS("_ZN2nn7account36CheckNetworkServiceAvailabilityAsyncEPNS0_12AsyncContextERKNS0_27SystemProgramIdentificationE", "network service account (cut)", h_un_accountCheckNetworkServiceAvailabilityAsync2)
FAILS("_ZN2nn7account49LoadSignedDeviceIdentifierCacheForNintendoAccountEPNS0_22SignedDeviceIdentifierE", "network service account (cut)", h_un_accountLoadSignedDeviceIdentifierCacheForNintendoAccount)
FAILS("_ZN2nn7account59ShowLicenseRequirementsForNetworkServiceForUnspecifiedUsersERKNS_3err9ErrorCodeE", "network service account (cut)", h_un_accountShowLicenseRequirementsForNetworkServiceForUnspecifiedUsers)
FAILS("_ZN2nn7account59ShowLicenseRequirementsForNetworkServiceWithUserContextImplERKNS0_3UidEPKvm", "network service account (cut)", h_un_accountShowLicenseRequirementsForNetworkServiceWithUserContextImpl)
NO_LIST1("_ZN2nn7friends13GetFriendListEPiPNS_7account23NetworkServiceAccountIdEiiRKNS0_12FriendFilterE", "friend list: empty", h_un_friendsGetFriendList)
NO_LIST1("_ZN2nn7friends13GetFriendListEPiPNS_7account23NetworkServiceAccountIdERKNS2_3UidEiiRKNS0_12FriendFilterE", "friend list: empty", h_un_friendsGetFriendList2)
FAILS("_ZN2nn7friends14ShowAddFriendsERKNS_7account3UidE", "friends applet (cut)", h_un_friendsShowAddFriends)
FAILS("_ZN2nn7friends13ShowMyProfileERKNS_7account3UidE", "friends applet (cut)", h_un_friendsShowMyProfile)
FAILS("_ZN2nn7friends28ShowReceivedInvitationDetailERKNS_7account3UidERKNS0_18FriendInvitationIdERKNS0_23FriendInvitationGroupIdE", "friends applet (cut)", h_un_friendsShowReceivedInvitationDetail)
FAILS("_ZN2nn7friends21StartFriendInvitationERKNS_7account3UidEiRKNS0_37FriendInvitationGameModeDescriptionV2EPKvm", "friends applet (cut)", h_un_friendsStartFriendInvitation)
FAILS("_ZN2nn7friends21StartFriendInvitationENS0_24FriendInvitationViewModeERKNS_7account3UidEiRKNS0_35FriendInvitationGameModeDescriptionEPKvm", "friends applet (cut)", h_un_friendsStartFriendInvitation2)
FAILS("_ZN2nn7friends21StartFriendInvitationENS0_24FriendInvitationViewModeERKNS_7account3UidEiRKNS0_37FriendInvitationGameModeDescriptionV2EPKvm", "friends applet (cut)", h_un_friendsStartFriendInvitation3)
FAILS("_ZN2nn7friends28StartSendingFriendInvitationERKNS_7account3UidEPKNS1_23NetworkServiceAccountIdEiRKNS0_37FriendInvitationGameModeDescriptionV2EPKvm", "friends applet (cut)", h_un_friendsStartSendingFriendInvitation)
HLE_FORCE("_ZN2nn3web35ShowApplicationLegalInformationPageEPNS0_26OfflineHtmlPageReturnValueERKNS0_38ShowApplicationLegalInformationPageArgE", "legal information page: the game's own, over the game", Result, h_un_webShowApplicationLegalInformationPage, void *rv, const void *arg) { return dm_web_page(rv, arg, "ShowApplicationLegalInformationPage"); }
HLE_FORCE("_ZN2nn3web13ShowSharePageEPNS0_20SharePageReturnValueERKNS0_16ShowSharePageArgE", "share page (cut)", Result, h_un_webShowSharePage, void) { return RES_WEB_NONE; }
NOTHING("_ZN2nn3err21ReportMultimediaErrorENS_6ResultERKN5movie25MultimediaTelemetryReportE", "error report: not sent", h_un_errReportMultimediaError)
NOTHING("_ZN2nn3err15ReportNplnErrorENS_6ResultE", "error report: not sent", h_un_errReportNplnError)

FAILS("_ZN2nn7account34LoadNetworkServiceLicenseInfoAsyncEPNS0_37AsyncNetworkServiceLicenseInfoContextERKNS0_10UserHandleE", "network service licence (cut): the request fails at once", h_un_accountLoadLicense)
FAILS("_ZN2nn7account42NintendoAccountAuthorizationRequestContext9GetResultEv", "authorization result; always fails (hle_account.c)", h_un_accountNaGetResult)
FAILS("_ZNK2nn7account42NintendoAccountAuthorizationRequestContext9GetResultEv", "authorization result; always fails (hle_account.c)", h_un_accountNaGetResultC)
FAILS("_ZN2nn7account42NintendoAccountAuthorizationRequestContext12GetRawResultEv", "authorization result; always fails (hle_account.c)", h_un_accountNaGetRaw)
FAILS("_ZNK2nn7account42NintendoAccountAuthorizationRequestContext12GetRawResultEv", "authorization result; always fails (hle_account.c)", h_un_accountNaGetRawC)
TAKEN("_ZN2nn3ssl10InitializeEj", "as Initialize(): succeeds, creates no session (cut)", h_un_sslInitializeN)
NOTHING("_ZN2nn2ec40ShowShopApplicationInformationForUpgradeENS_13ApplicationIdENS0_14UpgradeEditionE", "shop upgrade page, out of scope; no-op", h_un_ecUpgradeApp)
NOTHING("_ZN2nn2ec40ShowShopApplicationInformationForUpgradeENS_13ApplicationIdENS0_14UpgradeEditionERKNS_7account10UserHandleE", "shop upgrade page, out of scope; no-op", h_un_ecUpgradeAppUser)

// ---------- streamplay (GameShare): the host opens no session (hle_misc.c), so a session cannot be opened and there is no guest ----------
FAILS("_ZN2nn10streamplay31OpenSessionWithMatchmakeSupportEPNS0_11SessionInfoERKNS0_15MatchmakeConfigE", "game sharing (cut): no session", h_un_stplOpen)
FAILS("_ZN2nn10streamplay31OpenSessionWithMatchmakeSupportEPNS0_11SessionInfoERKNS0_15MatchmakeConfigENS0_18StreamingFrameRateE", "game sharing (cut): no session", h_un_stplOpenRate)
FAILS("_ZN2nn10streamplay14StartStreamingEv", "game sharing (cut): no session", h_un_stplStart)
FAILS("_ZN2nn10streamplay13GetGuestNsaIdEPNS_7account23NetworkServiceAccountIdENS0_7GuestIdE", "game sharing (cut): no guest", h_un_stplNsaId)
FAILS("_ZN2nn10streamplay16GetGuestNicknameEPNS_7account8NicknameENS0_7GuestIdE", "game sharing (cut): no guest", h_un_stplNickname)
FAILS("_ZN2nn10streamplay20GetGuestProfileImageEPmPvmNS0_7GuestIdE", "game sharing (cut): no guest", h_un_stplImage)
NOTHING("_ZN2nn10streamplay12CloseSessionEv", "game sharing (cut): no session to close", h_un_stplClose)
NOTHING("_ZN2nn10streamplay16SetLayerUserDataENS0_7GuestIdEm", "game sharing (cut): no guest", h_un_stplUserData)
NOTHING("_ZN2nn10streamplay52SetLayerNextHdrExtendedContentLuminanceRangeMetadataENS0_7GuestIdEtt", "game sharing (cut): no guest", h_un_stplHdrExt)
NOTHING("_ZN2nn10streamplay52SetLayerNextHdrStandardContentLuminanceRangeMetadataENS0_7GuestIdEtt", "game sharing (cut): no guest", h_un_stplHdrStd)
NOTHING("_ZN2nn10streamplay30SetGuestTouchScreenOutputRangeEii", "game sharing (cut): no guest", h_un_stplTouchRange)
NOTHING("_ZN2nn10streamplay33GetGuestAudioStreamFreeFrameCountENS0_7GuestIdE", "game sharing (cut): no guest's sound", h_un_stplAudioFree)
NOTHING("_ZN2nn10streamplay35GetGuestAudioStreamFilledFrameCountENS0_7GuestIdE", "game sharing (cut): no guest's sound", h_un_stplAudioFilled)
NOTHING("_ZN2nn10streamplay37GetGuestAudioStreamCapacityFrameCountEv", "game sharing (cut): no guest's sound", h_un_stplAudioCapacity)
NOTHING("_ZN2nn10streamplay21WriteGuestAudioStreamENS0_7GuestIdEPKvi", "game sharing (cut): no guest's sound", h_un_stplAudioWrite)

// ---------- settings, time ----------
NOTHING("_ZN2nn8settings19GetTextToSpeechFlagEv", "text to speech off; keyboard layout: the host has one", h_un_settingsGetTextToSpeechFlag)
NOTHING("_ZN2nn8settings29GetTextToSpeechVoiceTypeForUiEv", "text to speech off; keyboard layout: the host has one", h_un_settingsGetTextToSpeechVoiceTypeForUi)
NOTHING("_ZN2nn8settings31SetApplicationOwnKeyboardLayoutENS0_14KeyboardLayoutE", "text to speech off; keyboard layout: the host has one", h_un_settingsSetApplicationOwnKeyboardLayout)
ONE("_ZN2nn8settings25GetTextToSpeechVoiceSpeedEv", "text to speech: normal", h_un_settingsGetTextToSpeechVoiceSpeed)
ONE("_ZN2nn8settings26GetTextToSpeechVoiceVolumeEv", "text to speech: normal", h_un_settingsGetTextToSpeechVoiceVolume)
NOTHING("_ZN2nn4time38CancelEnsuringNetworkClockAvailabilityEv", "network clock: nothing to cancel", h_un_timeCancelEnsuringNetworkClockAvailability)
HLE_FORCE("_ZN2nn4time30EnsureNetworkClockAvailabilityEv", "network clock: offline, fails (DM_ONLINE=1: succeeds)", Result, h_un_timeEnsure, void) { return dm_online() ? RES_OK : RES_FAIL; }
HLE_FORCE("_ZN2nn8irsensor28CheckFirmwareUpdateNecessityEPbRKNS0_14IrCameraHandleE", "IR camera (cut): no update", Result, h_un_irsFirmware, uint8_t *needed, const void *h) { (void)h; if (needed) *needed = 0; return RES_FAIL; }

// ---------- web::OfflineWebSession and WebSession: a page beside the game. It is closed as soon as it opens: the exit event is signalled, no message arrives ----------
static void *web_closed(void) { static _Alignas(16) uint8_t ev[0x100]; hle_bind_system_event(ev, 0); hle_signal_system_event(ev); return ev; }
#define WEB_SESSION(c, start, wait, id, own) \
    HLE_FORCE("_ZN2nn3web" c "5StartEPPNS_2os15SystemEventTypeERKNS0_" start "E", "web page session (cut): closed at once", Result, h_##id##_Start, void *s, void **exit_event) { (void)s; *exit_event = web_closed(); return RES_OK; } \
    HLE_FORCE("_ZN2nn3web" c "6AppearEv", "web page session (cut): not shown", unsigned, h_##id##_Appear, void *s) { (void)s; return 0; } \
    HLE_FORCE("_ZN2nn3web" c "8FinalizeEv", "web page session (cut)", void, h_##id##_Finalize, void *s) { (void)s; } \
    HLE_FORCE("_ZNK2nn3web" c "16NeedsWaitForExitEv", "web page session (cut): closed", unsigned, h_##id##_Needs, const void *s) { (void)s; return 0; } \
    HLE_FORCE("_ZN2nn3web" c "11RequestExitEv", "web page session (cut): closed", void, h_##id##_Exit, void *s) { (void)s; } \
    HLE_FORCE("_ZN2nn3web" c "11WaitForExitEPNS0_" wait "E", "web page session (cut): closed", Result, h_##id##_Wait, void *s, void *rv) { (void)s; return (own) ? WEB_CLOSED(rv) : RES_WEB_NONE; } \
    HLE_FORCE("_ZN2nn3web" c "24TryReceiveContentMessageEPmPcm", "web page session (cut): no message", unsigned, h_##id##_Recv, void *s, uint64_t *n, char *b, size_t max) { (void)s; (void)b; (void)max; if (n) *n = 0; return 0; } \
    HLE_FORCE("_ZN2nn3web" c "21TrySendContentMessageEPKcm", "web page session (cut): not sent", unsigned, h_##id##_Send, void *s, const char *b, size_t n) { (void)s; (void)b; (void)n; return 0; }
WEB_SESSION("17OfflineWebSession", "22ShowOfflineHtmlPageArg", "26OfflineHtmlPageReturnValue", ows, 1)
WEB_SESSION("10WebSession", "14ShowWebPageArg", "18WebPageReturnValue", ws, 0)

// ---------- ssl, in the forms hle_net.c does not list: without a network there is no connection, so each fails and says 0 bytes. Names and argument order: seedds/nxnative (MIT), runtime/hle_ssl.c ----------
HLE_FORCE("_ZN2nn3ssl14ContextPrivate6CreateENS1_10SslVersionE", "a session of the local ssl service: succeeds offline, as Context::Create (cut)", Result, h_un_sslPrivCreate, void) { return RES_OK; }
HLE_FORCE("nnsslContextCreate", "a session of the local ssl service: succeeds offline, as Context::Create (cut)", Result, h_un_nsslCtxCreate, void) { return RES_OK; }
HLE_FORCE("nnsslInitializeWithConcurrencyLimit", "as nnsslInitialize: succeeds, creates no session (cut)", Result, h_un_nsslInitializeN, void) { return RES_OK; }
#define SSL_OUT1(m, id) HLE_FORCE(m, "ssl service (cut): fails", Result, id, void *self, uint32_t *out) { (void)self; if (out) *out = 0; return RES_FAIL; }
#define SSL_OUT2(m, id) HLE_FORCE(m, "ssl service (cut): fails", Result, id, void *self, void *b, uint32_t *out) { (void)self; (void)b; if (out) *out = 0; return RES_FAIL; }
#define SSL_CERTS(m, id) HLE_FORCE(m, "ssl service (cut): fails", Result, id, void *self, uint32_t *size, uint32_t *count) { (void)self; if (size) *size = 0; if (count) *count = 0; return RES_FAIL; }
#define SSL_FAILS(m, id) FAILS(m, "ssl service (cut): fails", id)
SSL_OUT2("_ZN2nn3ssl10Connection4ReadEPcPij", h_un_sslRead) SSL_OUT2("_ZN2nn3ssl10Connection5WriteEPKcPij", h_un_sslWrite)
SSL_OUT2("_ZN2nn3ssl10Connection11GetHostNameEPcPjj", h_un_sslGetHost) SSL_OUT2("nnsslConnectionGetHostName", h_un_nsslGetHost)
SSL_OUT1("_ZN2nn3ssl10Connection7PendingEPi", h_un_sslPendingN) SSL_OUT1("_ZN2nn3ssl10Connection29GetNeededServerCertBufferSizeEPj", h_un_sslCertSize)
SSL_OUT1("_ZN2nn3ssl17ConnectionPrivate12GetIoTimeoutEPj", h_un_sslGetTimeout)
SSL_CERTS("_ZN2nn3ssl10Connection11DoHandshakeEPjS2_", h_un_sslHandshakeCerts) SSL_CERTS("_ZN2nn3ssl10Connection11DoHandshakeEPjS2_Pcj", h_un_sslHandshakeBuf)
SSL_CERTS("nnsslConnectionDoHandshakeWithBuffer", h_un_nsslHandshakeBuf)
SSL_FAILS("_ZN2nn3ssl10Connection19GetSocketDescriptorEPi", h_un_sslGetSock) SSL_FAILS("_ZN2nn3ssl10Connection9GetIoModeEPNS1_6IoModeE", h_un_sslGetIoMode)
SSL_FAILS("_ZN2nn3ssl10Connection15SetVerifyOptionENS1_12VerifyOptionE", h_un_sslSetVerify) SSL_FAILS("_ZN2nn3ssl10Connection15GetVerifyOptionEPNS1_12VerifyOptionE", h_un_sslGetVerify)
SSL_FAILS("_ZN2nn3ssl10Connection19GetSessionCacheModeEPNS1_16SessionCacheModeE", h_un_sslGetCache) SSL_FAILS("_ZN2nn3ssl17ConnectionPrivate12SetIoTimeoutEj", h_un_sslSetTimeout)
SSL_FAILS("_ZN2nn3ssl10Connection9SetOptionENS1_10OptionTypeEb", h_un_sslSetOption) SSL_FAILS("_ZN2nn3ssl10Connection9GetOptionEPbNS1_10OptionTypeE", h_un_sslGetOption)
SSL_FAILS("_ZN2nn3ssl10Connection19SetServerCertBufferEPcj", h_un_sslCertBuf) SSL_FAILS("_ZN2nn3ssl10Connection19GetServerCertDetailEPNS1_16ServerCertDetailEPKcj", h_un_sslCertDetail)
SSL_FAILS("_ZN2nn3ssl10Connection13GetCipherInfoEPNS1_10CipherInfoE", h_un_sslCipher) SSL_FAILS("_ZN2nn3ssl10Connection16SetNextAlpnProtoEPKhj", h_un_sslSetAlpn)
SSL_FAILS("_ZN2nn3ssl10Connection16GetNextAlpnProtoEPNS1_14AlpnProtoStateEPhPjj", h_un_sslGetAlpn)
SSL_FAILS("nnsslConnectionGetSocketDescriptor", h_un_nsslGetSock) SSL_FAILS("nnsslConnectionGetIoMode", h_un_nsslGetIoMode) SSL_FAILS("nnsslConnectionGetVerifyOption", h_un_nsslGetVerify)
SSL_FAILS("nnsslConnectionGetOption", h_un_nsslGetOption) SSL_FAILS("nnsslConnectionDoHandshake", h_un_nsslHandshake) SSL_FAILS("nnsslConnectionSetServerCertBuffer", h_un_nsslCertBuf)
SSL_FAILS("nnsslConnectionGetServerCertDetail", h_un_nsslCertDetail) SSL_FAILS("nnsslConnectionPoll", h_un_nsslPoll) SSL_FAILS("nnsslConnectionGetContextId", h_un_nsslGetCtxId)
HLE_FORCE("_ZN2nn3ssl10Connection7PendingEv", "ssl service (cut): -1", int, h_un_sslPending, void) { return -1; }

// ---------- socket: a name look-up the game may cancel (Splatoon 2, SDK 3.4.1, by the same source): no network, so none starts and there is nothing to cancel ----------
HLE_FORCE("_ZN2nn6socket13GetHostByNameEPKci", "cancellable name resolution (cut): NULL", void *, h_un_skHostCancel, void) { dm_sk_seterr(UN_ENETDOWN); return NULL; }
HLE_FORCE("_ZN2nn6socket19RequestCancelHandleEv", "handle of a cancellable look-up (cut): 0", int, h_un_skCancelHandle, void) { dm_sk_seterr(UN_ENETDOWN); return 0; }
HLE_FORCE("_ZN2nn6socket6CancelEi", "cancels a look-up (cut): none", int, h_un_skCancel, void) { dm_sk_seterr(UN_ENETDOWN); return -1; }
HLE_FORCE("nnsocketGetHostByNameCancel", "cancellable name resolution (cut): NULL", void *, h_un_nskHostCancel, void) { return h_un_skHostCancel(); }
HLE_FORCE("nnsocketRequestCancelHandle", "handle of a cancellable look-up (cut): 0", int, h_un_nskCancelHandle, void) { return h_un_skCancelHandle(); }
HLE_FORCE("nnsocketCancel", "cancels a look-up (cut): none", int, h_un_nskCancel, void) { return h_un_skCancel(); }

// ---------- Bluetooth accessories and friend pictures. A console without the accessory still registers for its messages (Pokémon: Let's Go and Violet, by the same source) ----------
FAILS("_ZN2nn9bluetooth24DisconnectFromGattServerEj", "BLE disconnect (cut): no connection", h_un_btDisconnect)
TAKEN("_ZN2nn9bluetooth33RegisterGattOperationNotificationERKNS0_17GattAttributeUuidE", "BLE notification (cut): registered, nothing arrives", h_un_btRegister)
TAKEN("_ZN2nn9bluetooth35UnregisterGattOperationNotificationERKNS0_17GattAttributeUuidE", "BLE notification (cut)", h_un_btUnregister)
HLE_FORCE("_ZNK2nn7friends7Profile18GetProfileImageUrlEPNS0_3UrlENS0_9ImageSizeE", "address of a profile picture: empty offline, which a game skips", Result, h_un_friendsImageUrl, const void *self, char *url) {
    (void)self; if (url) *url = 0; return RES_OK; }
HLE_FORCE("_ZN2nn3web23ShowOfflineHtmlPageGen0EPNS0_26OfflineHtmlPageReturnValueERKNS0_22ShowOfflineHtmlPageArgE", "a game's own web page, Switch 1 form", Result,
          h_un_webOfflineGen0, void *rv, const void *arg) { return dm_web_page(rv, arg, "ShowOfflineHtmlPageGen0"); }
HLE_FORCE("_ZN2nn3web18ShowSystemDataPageEPNS0_26OfflineHtmlPageReturnValueERKNS0_21ShowSystemDataPageArgE", "a page from the console's own data: not shown, closed at once as with B", Result,
          h_un_webSystemData, void *rv) { LOG("[RED] web::ShowSystemDataPage: the page is not shown, closed as with B"); return WEB_CLOSED(rv); }
HLE_FORCE("_ZN2nn3web30ShowCalibrationOfflineHtmlPageEPNS0_26OfflineHtmlPageReturnValueERKNS0_33ShowCalibrationOfflineHtmlPageArgE", "a calibration page: not shown, closed at once as with B", Result,
          h_un_webCalibration, void *rv) { LOG("[RED] web::ShowCalibrationOfflineHtmlPage: the page is not shown, closed as with B"); return WEB_CLOSED(rv); }

// ---------- oe: calls whose service object oe::Initialize would have made ----------
FAILS("_ZN2nn2oe37CreateAlternativeScreenRecordingLayerEPPNS_2vi5LayerEPNS1_7DisplayEPKNS1_21LayerCreationSettingsE", "a second picture for video recordings (cut): none", h_un_oeRecordingLayer)
NOTHING("_ZN2nn2oe41SetAlternativeScreenRecordingLayerEnabledEb", "a second picture for video recordings (cut)", h_un_oeRecordingLayerOn)
NOTHING("_ZN2nn2oe41RestrictPowerOperationForSecureLaunchModeEv", "power button setting: nothing to set", h_un_oeRestrictPower)

// ---------- Found by the same run over the whole SDK 20 library (2026-12-25) ----------
#define SCREEN(m, note, name, id) HLE_FORCE(m, note, void, id, void) { DM_APPLET(name); LOG("[RED] " note " (cut): %s", m); }
#define EVENT(m, note, id) HLE_FORCE(m, note, void, id, void *ev) { hle_bind_system_event(ev, 0); }
#define EVENT_OK(m, note, id) HLE_FORCE(m, note, Result, id, void *ev) { hle_bind_system_event(ev, 0); return RES_OK; }
#define SHOP(m, id) SCREEN(m, "shop screen", "shop", id)
SHOP("_ZN2nn2ec11LaunchEShopERKNS_7account3UidENS0_8SourceIdE", h_un_ecLaunch) SHOP("_ZN2nn2ec29ShowShopInformationWithParamsEPKcRKNS_7account3UidENS0_8SourceIdE", h_un_ecInfo)
SHOP("_ZN2nn2ec36ShowShopMembershipServiceInformationERKNS_7account3UidENS_13ApplicationIdENS0_29MembershipServiceGuidedReasonENS0_8SourceIdE", h_un_ecMember)
SHOP("_ZN2nn2ec36ShowShopMembershipServiceInformationERKNS_7account3UidENS0_8SourceIdE", h_un_ecMember2)
SHOP("_ZN2nn2ec27ShowShopSubscriptionDetailsENS_13ApplicationIdERKNS0_8CourseIdENS0_5NsUidE", h_un_ecSub) SHOP("_ZN2nn2ec27ShowShopSubscriptionDetailsENS_13ApplicationIdERKNS0_8CourseIdENS0_5NsUidERKNS_7account10UserHandleE", h_un_ecSub2)
SHOP("_ZN2nn2ec27ShowShopSubscriptionDetailsERKNS0_8CourseIdENS0_5NsUidE", h_un_ecSub3)   // the form with a UserHandle: hle_misc.c
SHOP("_ZN2nn2ec30ShowShopSubscriptionManagementEv", h_un_ecManage) SHOP("_ZN2nn2ec30ShowShopSubscriptionManagementERKNS_7account10UserHandleE", h_un_ecManage2)
SHOP("_ZN2nn2ec30ShowShopSubscriptionManagementEPKNS0_8CourseIdEi", h_un_ecManage3) SHOP("_ZN2nn2ec30ShowShopSubscriptionManagementEPKNS0_8CourseIdEiRKNS_7account10UserHandleE", h_un_ecManage4)
TAKEN("_ZN2nn2ec33InitializeForShopServiceAccessorsEPvmNS_13ApplicationIdE", "shop service accessors' library init; offline, nothing to set up", h_un_ecSsaInit)   // as the form in hle_misc.c
TAKEN("_ZN2nn2ec54InitializeForShopServiceAccessorsForLegacyCancelPolicyEPvm", "shop service accessors' library init; offline, nothing to set up", h_un_ecSsaInit2)
TAKEN("_ZN2nn2ec56InitializeForShopServiceAccessorsWithSmallWorkMemorySizeEPvm", "shop service accessors' library init; offline, nothing to set up", h_un_ecSsaInit3)
TAKEN("_ZN2nn2ec56InitializeForShopServiceAccessorsWithSmallWorkMemorySizeEPvmNS_13ApplicationIdE", "shop service accessors' library init; offline, nothing to set up", h_un_ecSsaInit4)
FAILS("_ZN2nn2ec33RequestContentsAuthorizationTokenEPNS0_9AsyncDataERKNS_7account10UserHandleERKNS0_5NonceEPKcPvm", "shop request (cut)", h_un_ecToken)
FAILS("_ZN2nn2ec33RequestContentsAuthorizationTokenEPNS0_9AsyncDataERKNS0_5NonceEPKc", "shop request (cut)", h_un_ecToken2)
// The system menu's own forms of these pages; no game is known to use one
SHOP("_ZN2nn2ec21ShowShopCouponForMenuENS0_8CouponIdERKNS_7account3UidENS0_8SourceIdE", h_un_ecMenu0)
SHOP("_ZN2nn2ec23ShowShopSettingsForMenuERKNS_7account3UidENS0_8SourceIdE", h_un_ecMenu1)
SHOP("_ZN2nn2ec29ShowShopRedownloadListForMenuERKNS_7account3UidENS0_8SourceIdE", h_un_ecMenu2)
SHOP("_ZN2nn2ec31ShowShopAddOnContentListForMenuENS_13ApplicationIdERKNS_7account3UidENS0_8SourceIdE", h_un_ecMenu3)
SHOP("_ZN2nn2ec33ShowShopConsumableItemListForMenuENS_13ApplicationIdERKNS_7account3UidENS0_8SourceIdEb", h_un_ecMenu4)
SHOP("_ZN2nn2ec34ShowShopAddOnContentDetailsForMenuENS0_5NsUidERKNS_7account3UidENS0_8SourceIdE", h_un_ecMenu5)
SHOP("_ZN2nn2ec36ShowShopConsumableItemDetailsForMenuENS_13ApplicationIdERKNS0_12ConsumableIdENS0_5NsUidERKNS_7account3UidENS0_8SourceIdEb", h_un_ecMenu6)
SHOP("_ZN2nn2ec36ShowShopPreinstallInformationForMenuERKNS_7account3UidENS0_8SourceIdE", h_un_ecMenu7)
SHOP("_ZN2nn2ec37ShowShopApplicationInformationForMenuENS0_5NsUidERKNS_7account3UidENS0_8SourceIdE", h_un_ecMenu8)
SHOP("_ZN2nn2ec37ShowShopApplicationInformationForMenuENS0_5NsUidERKNS_7account3UidENS0_8SourceIdEPKc", h_un_ecMenu9)
SHOP("_ZN2nn2ec37ShowShopApplicationInformationForMenuENS_13ApplicationIdERKNS_7account3UidENS0_8SourceIdE", h_un_ecMenu10)
SHOP("_ZN2nn2ec37ShowShopApplicationInformationForMenuENS_13ApplicationIdERKNS_7account3UidENS0_8SourceIdEPKc", h_un_ecMenu11)
SHOP("_ZN2nn2ec37ShowShopApplicationInformationForMenuENS_13ApplicationIdERKNS_7account3UidENS_4SpanIKNS0_15AdditionalParamEEENS0_8SourceIdE", h_un_ecMenu12)
SHOP("_ZN2nn2ec37ShowShopApplicationInformationForMenuENS_13ApplicationIdERKNS_7account3UidERKNS0_15AdditionalParamENS0_8SourceIdE", h_un_ecMenu13)
SHOP("_ZN2nn2ec39ShowShopApplicationInformationForAppletENS_3ncm13ApplicationIdE", h_un_ecMenu14)
SHOP("_ZN2nn2ec43ShowShopMembershipServiceInformationForMenuERKNS_7account3UidENS_13ApplicationIdENS0_29MembershipServiceGuidedReasonENS0_8SourceIdE", h_un_ecMenu15)
SHOP("_ZN2nn2ec47ShowShopApplicationInformationForUpgradeForMenuENS_13ApplicationIdERKNS_7account3UidENS0_14UpgradeEditionENS_4SpanIKNS0_15AdditionalParamEEENS0_8SourceIdE", h_un_ecMenu16)
SHOP("_ZN2nn2ec47ShowShopApplicationInformationForUpgradeForMenuENS_13ApplicationIdERKNS_7account3UidENS0_14UpgradeEditionERKNS0_15AdditionalParamENS0_8SourceIdE", h_un_ecMenu17)
SHOP("_ZN2nn2ec51ShowShopMembershipServiceContractInformationForMenuERKNS_7account3UidENS0_8SourceIdE", h_un_ecMenu18)
TAKEN("_ZN2nn2ec38InitializeShopServiceAccessorForAppletEPvmNS_13ApplicationIdE", "shop service accessors' library init; offline, nothing to set up", h_un_ecSsaInit5)
TAKEN("_ZN2nn2ec48InitializeShopServiceAccessorForMicroApplicationEPvm", "shop service accessors' library init; offline, nothing to set up", h_un_ecSsaInit6)
TAKEN("_ZN2nn2ec56SetRequiredAddOnContentsOnContentsAvailabilityTransitionENS_4SpanIKiEE", "add-on contents that must stay: they always do", h_un_ecRequired)
// The request behind an AsyncData or AsyncResult is never made (above), and the SDK's own calls on an empty one jump through a null pointer: complete at once, no data
#define EC_ASYNC(c, id) NOTHING("_ZN2nn2ec" c "4WaitEv", "shop request (cut): over at once", id##Wait) NOTHING("_ZN2nn2ec" c "6CancelEv", "shop request (cut): nothing to cancel", id##Cancel) \
    NOTHING("_ZN2nn2ec" c "8FinalizeEv", "shop request (cut): nothing to finalize", id##Finalize) HLE_FORCE("_ZN2nn2ec" c "7TryWaitEv", "shop request (cut): over at once", unsigned, id##TryWait, void) { return 1; } \
    HLE_FORCE("_ZN2nn2ec" c "8GetEventEv", "shop request (cut): its event, already signalled", void *, id##Event, void) { static _Alignas(16) uint8_t ev[0x100]; hle_signal_system_event(ev); return ev; }
EC_ASYNC("9AsyncData", h_un_ecData) EC_ASYNC("11AsyncResult", h_un_ecResult)
FAILS("_ZN2nn2ec9AsyncData3GetEPvm", "shop request (cut): no data", h_un_ecDataGet) FAILS("_ZN2nn2ec11AsyncResult3GetEv", "shop request (cut): it failed", h_un_ecResultGet)
HLE_FORCE("_ZN2nn2ec9AsyncData3GetEPmlPvm", "shop request (cut): no data", Result, h_un_ecDataGetAt, void *self, uint64_t *got) { (void)self; if (got) *got = 0; return RES_FAIL; }
HLE_FORCE("_ZN2nn2ec9AsyncData7GetSizeEPm", "shop request (cut): no data", Result, h_un_ecDataSize, void *self, uint64_t *size) { (void)self; if (size) *size = 0; return RES_FAIL; }
HLE_FORCE("_ZN2nn3web16ShowYouTubeVideoEPNS0_18WebPageReturnValueERKNS0_19ShowYouTubeVideoArgE", "online video (cut)", Result, h_un_webVideo, void) { return RES_WEB_NONE; }

// nfc: no reader (hle_sdk16.c answers that NFC is off); events are bound and never signalled
NO_LIST2("_ZN2nn3nfc11ListDevicesEPNS0_12DeviceHandleEPii", "NFC readers: none", h_un_nfcList)
EVENT_OK("_ZN2nn3nfc19AttachActivateEventEPNS_2os15SystemEventTypeERKNS0_12DeviceHandleE", "NFC tag event, never signalled", h_un_nfcOn) EVENT_OK("_ZN2nn3nfc21AttachDeactivateEventEPNS_2os15SystemEventTypeERKNS0_12DeviceHandleE", "NFC tag event, never signalled", h_un_nfcOff)
EVENT("_ZN2nn3nfc29AttachAvailabilityChangeEventEPNS_2os15SystemEventTypeE", "NFC availability event, never signalled", h_un_nfcAvail)
FAILS("_ZN2nn3nfc14StartDetectionERKNS0_12DeviceHandleE", "NFC: no reader", h_un_nfcStart) FAILS("_ZN2nn3nfc14StartDetectionERKNS0_12DeviceHandleENS0_11NfcProtocolE", "NFC: no reader", h_un_nfcStart2)
FAILS("_ZN2nn3nfc13StopDetectionERKNS0_12DeviceHandleE", "NFC: no reader", h_un_nfcStop) FAILS("_ZN2nn3nfc10GetTagInfoEPNS0_7TagInfoERKNS0_12DeviceHandleE", "NFC: no reader", h_un_nfcTag)
FAILS("_ZN2nn3nfc9GetNpadIdEPjRKNS0_12DeviceHandleE", "NFC: no reader", h_un_nfcNpad) FAILS("_ZN2nn3nfc22KeepPassThroughSessionERKNS0_12DeviceHandleE", "NFC: no reader", h_un_nfcKeep)
FAILS("_ZN2nn3nfc25ReleasePassThroughSessionERKNS0_12DeviceHandleE", "NFC: no reader", h_un_nfcRelease) FAILS("_ZN2nn3nfc24SendCommandByPassThroughEPvPmRKNS0_12DeviceHandleEPKvmmNS_8TimeSpanE", "NFC: no reader", h_un_nfcSend)
FAILS("_ZN2nn3nfc10ReadMifareEPNS0_19MifareReadBlockDataERKNS0_12DeviceHandleEPKNS0_24MifareReadBlockParameterEm", "NFC: no reader", h_un_nfcRead)
FAILS("_ZN2nn3nfc11WriteMifareERKNS0_12DeviceHandleEPKNS0_25MifareWriteBlockParameterEm", "NFC: no reader", h_un_nfcWrite)
static _Atomic uint8_t g_nfc_error = 1, g_nfp_error = 1;   // whether the system shows the readers' error window; there is none, so only the setting is kept
HLE_FORCE("_ZN2nn3nfc15SetErrorVisibleEb", "NFC error window setting: kept", void, h_un_nfcErrSet, unsigned on) { g_nfc_error = on & 1; }
HLE_FORCE("_ZN2nn3nfc14IsErrorVisibleEv", "NFC error window setting: kept", unsigned, h_un_nfcErr, void) { return g_nfc_error; }
HLE_FORCE("_ZN2nn3nfp15SetErrorVisibleEb", "amiibo error window setting: kept", void, h_un_nfpErrSet, unsigned on) { g_nfp_error = on & 1; }
HLE_FORCE("_ZN2nn3nfp14IsErrorVisibleEv", "amiibo error window setting: kept", unsigned, h_un_nfpErr, void) { return g_nfp_error; }

// notification: an alarm would have to ring while the game is closed, which the host cannot do. Refused (false), as a console does when its eight are taken, so no game promises one
#define ALARM_OFF(m, id) HLE_FORCE(m, "alarm (cut): refused", unsigned, id, uint16_t *alarm) { if (alarm) *alarm = 0; LOG("[RED] notification::RegisterAlarmSetting: refused, the host has no alarms"); return 0; }
ALARM_OFF("_ZN2nn12notification20RegisterAlarmSettingEPNS0_14AlarmSettingIdERKNS0_12AlarmSettingE", h_un_alarmSet) ALARM_OFF("_ZN2nn12notification20RegisterAlarmSettingEPNS0_14AlarmSettingIdERKNS0_12AlarmSettingEPKvm", h_un_alarmSet2)
NOTHING("_ZN2nn12notification17ListAlarmSettingsEPNS0_12AlarmSettingEi", "alarms: none", h_un_alarmList) NOTHING("_ZN2nn12notification24LoadApplicationParameterEPvmNS0_14AlarmSettingIdE", "alarms: none", h_un_alarmLoad)
NOTHING("_ZN2nn12notification18DeleteAlarmSettingENS0_14AlarmSettingIdE", "alarms: none", h_un_alarmDelete) NOTHING("_ZN2nn12notification18UpdateAlarmSettingERKNS0_12AlarmSettingE", "alarms: none", h_un_alarmUpdate)
NOTHING("_ZN2nn12notification18UpdateAlarmSettingERKNS0_12AlarmSettingEPKvm", "alarms: none", h_un_alarmUpdate2)
HLE_FORCE("_ZN2nn12notification34TryPopNotifiedApplicationParameterEPmPvm", "the alarm that started the game: none (returns bool)", unsigned, h_un_alarmPop, uint64_t *n) { if (n) *n = 0; return 0; }

// aoc: the host's add-on content is there from the start and never changes
TAKEN("_ZN2nn3aoc28CheckAddOnContentMountStatusEv", "add-on content: still there", h_un_aocCheck) NOTHING("_ZN2nn3aoc16UpdateCachedListEv", "add-on content: nothing new", h_un_aocUpdate)
EVENT("_ZN2nn3aoc37GetAddOnContentListChangedEventLegacyEPNS_2os11SystemEventE", "add-on content change event, never signalled", h_un_aocEvent)
TAKEN("_ZN2nn3aoc19InitializeForSystemEv", "add-on content library: nothing to connect", h_un_aocInit) TAKEN("_ZN2nn3aoc21SetupHostAddOnContentEv", "development add-on content: none", h_un_aocHost)
TAKEN("_ZN2nn3aoc23NotifyMountAddOnContentENS_3ncm6DataIdE", "add-on content: the host mounts it itself", h_un_aocOn) TAKEN("_ZN2nn3aoc25NotifyUnmountAddOnContentENS_3ncm6DataIdE", "add-on content: the host mounts it itself", h_un_aocOff)
NOTHING("_ZN2nn3aoc29IsAddOnContentMountedForDebugENS_3ncm6DataIdE", "add-on content, a developer's question: no", h_un_aocDebug)
TAKEN("_ZN2nn3aoc56SetRequiredAddOnContentsOnContentsAvailabilityTransitionENS_4SpanIKiEE", "add-on contents that must stay: they always do", h_un_aocRequired)
FAILS("_ZN2nn3aoc29GetRegisteredAddOnContentPathENS_4SpanIcEEi", "add-on content path on the console: none", h_un_aocPath)
// The number add-on contents count from: the application's own + 0x1000 (switchbrew.org/wiki/Title_list). ponytail: a game file that names another base (NACP 0x3070) is not read here
HLE_FORCE("_ZN2nn3aoc21GetAddOnContentBaseIdEv", "add-on content base number, from the program number", uint64_t, h_un_aocBase, void) {
    const char *e = getenv("DM_PROGRAM_ID"); uint64_t id = e ? strtoull(e, NULL, 16) : DM_GAME_PROGRAM_ID; return (id & ~0xfffull) + 0x1000;
}

// hid: controllers the host never presents (PAD_ABSENT, PALMA_FAIL in hle_hid.c), and the first SDKs' controllers, of which none is connected
NOTHING("_ZN2nn3hid24GetGcStyleControllerTypeERKj", "GameCube style controller: none", h_un_hidGcType) NOTHING("_ZN2nn3hid16GetNpadLagerTypeERKj", "retro controller: none", h_un_hidLager)
NOTHING("_ZN2nn3hid10GetXpadIdsEPNS0_11BasicXpadIdEi", "Xpad controllers: none", h_un_hidXpads) NOTHING("_ZN2nn3hid14InitializeXpadERKNS0_11BasicXpadIdE", "Xpad controllers: none", h_un_hidXpad)
HLE_FORCE("_ZN2nn3hid30GetActualVibrationGcErmCommandEPNS0_21VibrationGcErmCommandERKNS0_21VibrationDeviceHandleE", "GameCube rumble: stopped", void, h_un_hidGcErm, uint64_t *out) { *out = 0; }   // 0: stop (libnx, HidVibrationGcErmCommand)
NOTHING("_ZN2nn3hid27EnablePairedPalmaConnectionEv", "Poké Ball Plus: none", h_un_hidPalmaOn) NOTHING("_ZN2nn3hid28DisablePairedPalmaConnectionEv", "Poké Ball Plus: none", h_un_hidPalmaOff)
FAILS("_ZN2nn3hid9PairPalmaERKNS0_21PalmaConnectionHandleE", "Poké Ball Plus: none", h_un_hidPalmaPair) FAILS("_ZN2nn3hid25CancelWritePalmaWaveEntryERKNS0_21PalmaConnectionHandleE", "Poké Ball Plus: none", h_un_hidPalmaCancel)

// time: an event for a clock change; the host's clocks are not changed from the console's settings
EVENT("_ZN2nn4time35GetDeviceLocationNameOperationEventEPNS_2os11SystemEventENS1_14EventClearModeE", "time zone change event, never signalled", h_un_timeZoneEvent)
EVENT("_ZN2nn4time37GetStandardNetworkClockOperationEventEPNS_2os11SystemEventENS1_14EventClearModeE", "network clock change event, never signalled", h_un_timeNetEvent)
EVENT("_ZN2nn4time34GetStandardUserClockOperationEventEPNS_2os11SystemEventENS1_14EventClearModeE", "user clock change event, never signalled", h_un_timeUserEvent)
NOTHING("_ZN2nn4time18IsRtcResetDetectedEv", "the clock's battery ran out: no", h_un_timeRtc)
HLE_FORCE("_ZN2nn4time51IsStandardUserSystemClockAutomaticCorrectionEnabledEv", "clock set over the internet: yes, the phone's is", unsigned, h_un_timeAuto, void) { return 1; }

// pl: the word list of the Chinese console, and socket: settings and sockets the host does not have. Online play is out of scope, so each fails with "the network is down"
NOTHING("_ZN2nn2pl39GetNgWordDataSizeForPlatformRegionChinaEv", "Chinese console's word list: none", h_un_plNgSize) NOTHING("_ZN2nn2pl36LoadNgWordDataForPlatformRegionChinaEPvml", "Chinese console's word list: none", h_un_plNgLoad)
#define SK_FAILS(m, id) HLE_FORCE(m, "socket call without a stand-in (cut): fails", int, id, void) { dm_sk_seterr(UN_ENETDOWN); return -1; }
SK_FAILS("_ZN2nn6socket15DuplicateSocketEim", h_un_skDup) SK_FAILS("_ZN2nn6socket4OpenEPKci", h_un_skOpen) SK_FAILS("_ZN2nn6socket4OpenEPKcNS0_8OpenFlagE", h_un_skOpen2)
SK_FAILS("_ZN2nn6socket12SocketExemptEiii", h_un_skExempt) SK_FAILS("_ZN2nn6socket12SocketExemptENS0_6FamilyENS0_4TypeENS0_8ProtocolE", h_un_skExempt2)
SK_FAILS("_ZN2nn6socket6SysctlEPimPvPmS2_m", h_un_skSysctl) SK_FAILS("_ZN2nn6socket11NoSfEventFdEv", h_un_skEventFd) SK_FAILS("_ZN2nn6socket18NoSfEventFdTriggerEi", h_un_skEventFdSet)
SK_FAILS("_ZN2nn6socket18ShutdownAllSocketsEPKNS0_8SockAddrEjNS0_22ShutdownAllSocketsMaskE", h_un_skShutAll) SK_FAILS("_ZN2nn6socket21GetResourceStatisticsENS0_14StatisticsTypeEPvmjPKcm", h_un_skResStats)
HLE_FORCE("_ZN2nn6socket11GetIfMAddrsEPPNS0_8IfMAddrsE", "multicast addresses (cut): fails", int, h_un_skIfm, void **out) { if (out) *out = NULL; dm_sk_seterr(UN_ENETDOWN); return -1; }

// ---------- The rest of that run (2026-12-25): what a game can plausibly call ----------
// bcat: news data. Without an accepted internet request the SDK itself answers 122-8 (NintendoSDK 20, bcat::RequestSyncDeliveryCache, before it asks the service); the storage is never mounted (hle_offline.c)
enum { RES_BCAT_NO_REQUEST = 0x107a };
#define BCAT_OFFLINE(m, id) HLE_FORCE(m, "news data: no internet request accepted, 122-8", Result, id, void) { return RES_BCAT_NO_REQUEST; }
BCAT_OFFLINE("_ZN2nn4bcat24RequestSyncDeliveryCacheEPNS0_21DeliveryCacheProgressE", h_un_bcatSync)
BCAT_OFFLINE("_ZN2nn4bcat24RequestSyncDeliveryCacheEPNS0_21DeliveryCacheProgressEPKc", h_un_bcatSyncDir)
BCAT_OFFLINE("_ZN2nn4bcat24RequestSyncDeliveryCacheEPNS0_21DeliveryCacheProgressENS_13ApplicationIdEj", h_un_bcatSyncApp)
BCAT_OFFLINE("_ZN2nn4bcat24RequestSyncDeliveryCacheEPNS0_21DeliveryCacheProgressENS_13ApplicationIdEjPKc", h_un_bcatSyncAppDir)
NOTHING("_ZN2nn4bcat30CancelSyncDeliveryCacheRequestEv", "news data: nothing to cancel", h_un_bcatCancel)
HLE_FORCE("_ZN2nn4bcat31EnumerateDeliveryCacheDirectoryEPiPNS0_13DirectoryNameEi", "news data: not mounted, fails", Result, h_un_bcatEnum, int *count) { if (count) *count = 0; return RES_FAIL; }

// album: the film maker and writer never start (above), so none is running
NOTHING("_ZN2nn5album23IsMovieMakerInitializedEv", "film maker: no", h_un_albumMakerInit) NOTHING("_ZN2nn5album19IsMovieMakerRunningEv", "film maker: no", h_un_albumMakerRun)
NOTHING("_ZN2nn5album24IsMovieWriterInitializedEv", "film writer: no", h_un_albumWriterInit) NOTHING("_ZN2nn5album20IsMovieWriterRunningEv", "film writer: no", h_un_albumWriterRun)
NOTHING("_ZN2nn5album19FinalizeMovieWriterEv", "film writer: none", h_un_albumWriterFini) NOTHING("_ZN2nn5album16AbortMovieWriterEv", "film writer: none", h_un_albumWriterAbort)
NOTHING("_ZN2nn5album21CloseAlbumMovieStreamENS0_17MovieStreamHandleE", "album: no film open", h_un_albumStreamClose)
FAILS("_ZN2nn5album21CheckMovieWriterErrorEv", "film writer: none, fails", h_un_albumWriterError) FAILS("_ZN2nn5album16StartMovieWriterERKNS0_25MovieWriterMovieParameterE", "film writer: none, fails", h_un_albumWriterStart)
FAILS("_ZN2nn5album20OpenAlbumMovieStreamEPNS0_17MovieStreamHandleERKNS0_14AlbumFileEntryE", "album: none, fails", h_un_albumStreamOpen)
NO_LIST1("_ZN2nn5album21GetExtraMovieFileListEPiPNS0_14AlbumFileEntryEi", "album: no films", h_un_albumExtraList)

// account, nifm: what a console without a network says
NOTHING("_ZN2nn7account8FinalizeEv", "account library closed: the host keeps nothing open", h_un_accountFinalize)
HLE_FORCE("_ZN2nn7account34GetSaveDataThumbnailImageExistenceEPbRKNS0_3UidERKNS_13ApplicationIdE", "picture of a save: none", Result, h_un_accountThumb, uint8_t *there) { if (there) *there = 0; return RES_OK; }
FAILS("_ZN2nn7account26LoadSaveDataThumbnailImageEPvmRKNS0_3UidERKNS_13ApplicationIdE", "picture of a save: none, fails", h_un_accountThumbLoad)
NOTHING("_ZN2nn4nifm30IsAnyForegroundRequestAcceptedEv", "network: no request accepted", h_un_nifmForeground)
NOTHING("_ZN2nn4nifm28IsAnyInternetRequestAcceptedENS0_8ClientIdE", "network: no request accepted", h_un_nifmInternet) NOTHING("_ZN2nn4nifm11GetClientIdEv", "network client number", h_un_nifmClient)

// socket: settings for a network that is not there
SK_FAILS("_ZN2nn6socket23ResolverSetDnsAddressesEPKNS0_10DnsAddressEj", h_un_skDns) SK_FAILS("_ZN2nn6socket19GetSocketStatisticsEPvmNS0_20SocketStatisticsTypeE", h_un_skStats)
SK_FAILS("_ZN2nn6socket21RegisterForStatisticsEPKcm", h_un_skRegStats) SK_FAILS("_ZN2nn6socket21RegisterForStatisticsEPKcmPNS0_16StatisticsMemoryE", h_un_skRegStats2)
SK_FAILS("_ZN2nn6socket24SetSocketBufferAttributeENS0_15BufferAttributeENS0_15BufferDirectionEm", h_un_skBufAttr) SK_FAILS("_ZN2nn6socket17SetThreadCoreMaskEm", h_un_skCores)

// hid: the Switch 2 pen, and vi, oe: settings of the picture. InitializeCopyrightFramebuffer never came back
NOTHING("_ZN2nn3hid19InitializeDigitizerEv", "pen: none", h_un_hidPen) NOTHING("_ZN2nn3hid18GetDigitizerStatesEPNS0_14DigitizerStateEi", "pen: 0 states", h_un_hidPenStates)
TAKEN("_ZN2nn2vi30InitializeCopyrightFramebufferEPvm", "copyright line in screenshots (cut)", h_un_viCopyright) TAKEN("_ZN2nn2vi30SetCopyrightCompositionEnabledEb", "copyright line in screenshots (cut)", h_un_viCopyrightOn)
TAKEN("_ZN2nn2vi27WriteToCopyrightFramebufferEPKvmiiiiNS0_10OriginModeE", "copyright line in screenshots (cut)", h_un_viCopyrightWrite)
NOTHING("_ZN2nn2oe26ActivateHdcpAuthenticationEv", "copy protection of the television (cut)", h_un_oeHdcpOn) NOTHING("_ZN2nn2oe28DeactivateHdcpAuthenticationEv", "copy protection of the television (cut)", h_un_oeHdcpOff)
EVENT("_ZN2nn2oe37GetHdcpAuthenticationStateChangeEventEPNS_2os11SystemEventE", "copy protection change event, never signalled", h_un_oeHdcpEvent)
NOTHING("_ZN2nn2pl10IsVrMode3dEv", "VR picture in 3D: off", h_un_plVr3d) NOTHING("_ZN2nn2pl11EndVrMode3dEv", "VR picture in 3D: off", h_un_plVr3dEnd)
NOTHING("_ZN2nn3hid35EnableNpadGcAnalogStick8bitRawValueEv", "GameCube controller setting: none connected", h_un_hidGcRaw)
NOTHING("_ZN2nn3hid36DisableNpadGcAnalogStick8bitRawValueEv", "GameCube controller setting: none connected", h_un_hidGcRawOff)
// Pokemon Brilliant Diamond names it (2026-12-25). The host shows no health warning, so it is already gone: one event for the whole run, signalled once. NintendoSDK 20 returns the same event at each call
static _Alignas(16) uint8_t health_gone[0x100];
static void health_gone_init(void) { hle_bind_system_event(health_gone, 0); hle_signal_system_event(health_gone); }
HLE_FORCE("_ZN2nn2oe38GetHealthWarningDisappearedSystemEventEv", "health warning gone: signalled, none is shown", void *, h_un_oeHealth, void) {
    static pthread_once_t once = PTHREAD_ONCE_INIT; pthread_once(&once, health_gone_init); return health_gone; }
NOTHING("_ZN2nn7account37AsyncNetworkServiceLicenseInfoContext28GetNetworkServiceLicenseKindEv", "network service licence (cut): none", h_un_accountLicenseKind)

// What titles with online features ask for: friends, shop, network, microphones, add-ons. All of it is there and answers "offline".
#include "cafe.h"
#include <time.h>
#include <zlib.h>
#include <coreinit/time.h>
static int zero(void) { return 0; }
static int one(void) { return 1; }
static int neg(void) { return -1; }                          // also a failed nn::Result
static void *ident(void *p) { return p; }
static int out0(u32 *o) { if (o) *o = 0; return 0; }
static int out0b(u8 *o) { if (o) *o = 0; return 0; }
static int out0q(u64 *o) { if (o) *o = 0; return 0; }
static int run0(void *h, u32 *n) { if (n) *n = 0; return 0; }
static int uuid(u8 *o) { for (int i = 0; i < 16; i++) o[i] = i * 17 + 1; return 0; }
static int mii(u8 *o) { memset(o, 0, 96); return 0; }
static int pin(u8 *a) { if (a) *a = 0; return 0; }
static u32 aoc_size(void) { return 0x1000; }
static int wpad_ready(void) {
#ifdef PROF
    static int told; u32 *r = __builtin_return_address(0); if (told++ < 2) SYS_Report("WPADGetStatus from %08x: %08x %08x %08x %08x\n", (unsigned)r, (unsigned)r[0], (unsigned)r[1], (unsigned)r[2], (unsigned)r[3]);
#endif
    return 1; }
static int no_voices(u32 prio, void *cb, void *u, void *setup, void **o) { if (o) *o = NULL; return -0x15; }      // voices of several channels: none free
static int name_w(u16 *o) { static const char n[] = "Player"; u32 i = 0; do o[i] = n[i]; while (n[i++]); return 0; }
static int country(char *o) { strcpy(o, "US"); return 0; }
static const char *ntoa(void) { return "0.0.0.0"; }
static const char *empty(void) { return ""; }
static s64 cal2ticks(const OSCalendarTime *c) {
    struct tm m = { .tm_sec = c->tm_sec, .tm_min = c->tm_min, .tm_hour = c->tm_hour, .tm_mday = c->tm_mday, .tm_mon = c->tm_mon, .tm_year = c->tm_year - 1900 };
    return (s64)(mktime(&m) - 946684800) * (g_tbms * 1000) + (s64)c->tm_msec * g_tbms;
}

// zlib's work memory comes from the title's heap: there is little outside it.
void *title_alloc(u32 n, s32 align); void title_free(void *p);
static voidpf za(voidpf o, uInt a, uInt b) { return title_alloc(a * b, 32); }
static void zf(voidpf o, voidpf p) { title_free(p); }
static void own(z_stream *s) { if (!s->zalloc) { s->zalloc = za; s->zfree = zf; } }
static int inf2(z_stream *s, int w, const char *v, int n) { own(s); return inflateInit2_(s, w, v, n); }
static int def2(z_stream *s, int l, int m, int w, int ml, int st, const char *v, int n) { own(s); return deflateInit2_(s, l, m, w, ml, st, v, n); }
static int comp(Bytef *d, uLongf *dn, const Bytef *p, uLong n) {
    z_stream s = { .next_in = (Bytef *)p, .avail_in = n, .next_out = d, .avail_out = *dn }; own(&s); int r = deflateInit(&s, 6); if (r) return r;
    r = deflate(&s, Z_FINISH); *dn = s.total_out; deflateEnd(&s); return r == Z_STREAM_END ? Z_OK : r == Z_OK ? Z_BUF_ERROR : r;
}
static int uncomp(Bytef *d, uLongf *dn, const Bytef *p, uLong n) {
    z_stream s = { .next_in = (Bytef *)p, .avail_in = n, .next_out = d, .avail_out = *dn }; own(&s); int r = inflateInit(&s); if (r) return r;
    r = inflate(&s, Z_FINISH); *dn = s.total_out; inflateEnd(&s); return r == Z_STREAM_END ? Z_OK : r == Z_OK ? Z_BUF_ERROR : r;
}

#define R(n, f) { #n, (void *)(f) }
#define Z(n) { #n, (void *)zero }
#define E(n) { #n, (void *)neg }
#define I(n) { #n, (void *)ident }
const HleSym sym_online[] = {
    R(inflateInit2_, inf2), R(deflateInit2_, def2), R(compress, comp), R(uncompress, uncomp), R(adler32, adler32), R(crc32, crc32), R(deflate, deflate), R(deflateBound, deflateBound), R(deflateEnd, deflateEnd),
    R(deflateReset, deflateReset), R(inflateReset, inflateReset), R(inflateReset2, inflateReset2), R(OSCalendarTimeToTicks, cal2ticks),

    E(AcquireNexServiceToken__Q2_2nn3actFP26ACTNexAuthenticationResultUi), R(GetAccountId__Q2_2nn3actFPc, out0b), Z(GetErrorCode__Q2_2nn3actFRCQ2_2nn6Result), R(GetMiiEx__Q2_2nn3actFP12FFLStoreDataUc, mii),
    R(GetParentalControlSlotNoEx__Q2_2nn3actFPUcUc, pin), Z(GetPrincipalId__Q2_2nn3actFv), Z(GetSimpleAddressId__Q2_2nn3actFv), R(GetTransferableIdEx__Q2_2nn3actFPULUiUc, out0q),
    R(GetUuidEx__Q2_2nn3actFP7ACTUuidUc, uuid), R(GetUuid__Q2_2nn3actFP7ACTUuid, uuid), Z(HasNfsAccount__Q2_2nn3actFv), Z(IsNetworkAccount__Q2_2nn3actFv),

    Z(AddRecentPlayRecord__Q2_2nn2fpFPCQ3_2nn2fp16RecentPlayRecordUi), E(GetBlackListAccountId__Q2_2nn2fpFPA17_cPCUiUi), E(GetFriendAccountId__Q2_2nn2fpFPA17_cPCUiUi), E(GetFriendList__Q2_2nn2fpFPUiT1UiT3),
    E(GetFriendPresence__Q2_2nn2fpFPQ3_2nn2fp14FriendPresencePCUiUi), E(GetFriendRequestAccountId__Q2_2nn2fpFPA17_cPCUiUi), E(GetFriendRequestMessageId__Q2_2nn2fpFPULPCUiUi), Z(Initialize__Q2_2nn2fpFv),
    R(IsInitialized__Q2_2nn2fpFv, one), Z(IsJoinable__Q2_2nn2fpFPCQ3_2nn2fp14FriendPresenceUL), Z(IsOnline__Q2_2nn2fpFv), E(LoginAsync__Q2_2nn2fpFPFQ2_2nn6ResultPv_vPv), Z(Logout__Q2_2nn2fpFv),
    E(RegisterAccountAsync__Q2_2nn2fpFPFQ2_2nn6ResultPv_vPv), Z(ResultToErrorCode__Q2_2nn2fpFQ2_2nn6Result), Z(SetNotificationHandler__Q2_2nn2fpFUiPFQ3_2nn2fp16NotificationTypeUiPv_vPv),
    Z(UpdateGameModeDescription__Q2_2nn2fpFPCw), Z(UpdateGameMode__Q2_2nn2fpFPCQ3_2nn2fp8GameModePCwUi),

    R(AOC_CalculateWorkBufferSize, aoc_size), Z(AOC_CloseTitle), Z(AOC_Finalize), E(AOC_GetPurchaseInfo), Z(AOC_Initialize), R(AOC_ListTitle, out0), E(AOC_OpenTitle),

    Z(CheckDownloadable__Q3_2nn2ec4ItemCFv), Z(CheckPurchasable__Q3_2nn2ec4ItemCFv), E(Download__Q3_2nn2ec6appletFPCQ3_2nn2ec4Item), Z(Finish__Q3_2nn2ec6appletFv), Z(GetAmount__Q3_2nn2ec5MoneyCFv),
    I(GetAoc__Q3_2nn2ec4ItemCFv), R(GetAttribute__Q3_2nn2ec4ItemCFPCc, empty), E(GetBalance__Q2_2nn2ecFPQ3_2nn2ec5Money), Z(GetContentIndexes__Q3_2nn2ec3AocCFv), Z(GetDataSize__Q3_2nn2ec3AocCFv),
    R(GetDescription__Q3_2nn2ec4ItemCFv, empty), Z(GetErrorCode__Q2_2nn2ecFRCQ2_2nn6Result), I(GetItem__Q3_2nn2ec8ItemListFUi), E(GetLastServerErrorMessage__Q2_2nn2ecFPwT1), R(GetName__Q3_2nn2ec4ItemCFv, empty),
    Z(GetNumContents__Q3_2nn2ec3AocCFv), Z(GetNumItems__Q3_2nn2ec8ItemListCFv), I(GetPrice__Q3_2nn2ec4ItemCFv), Z(GetReturnCode__Q3_2nn2ec6appletFv), I(GetSalesPrice__Q3_2nn2ec5PriceCFv),
    Z(GetSalesStatus__Q3_2nn2ec4ItemCFv), Z(GetTotal__Q3_2nn2ec15ShoppingCatalogCFv), E(Initialize__Q2_2nn2ecFUi), Z(IsExecuting__Q3_2nn2ec6appletFv), Z(IsInstalled__Q3_2nn2ec3AocCFv), E(Login__Q2_2nn2ecFv),
    E(Purchase__Q3_2nn2ec6appletFPCQ3_2nn2ec4ItemPQ3_2nn2ec5Money), E(RetrieveAocs__Q3_2nn2ec15ShoppingCatalogFPCQ3_2nn2ec5QueryUiT2), Z(SetSalesStatusFilter__Q3_2nn2ec5QueryFQ3_2nn2ec17SalesStatusFilter),
    E(SynchronizeAocRights__Q2_2nn2ecFv), I(__ct__Q3_2nn2ec15ShoppingCatalogFv), I(__ct__Q3_2nn2ec5MoneyFPCcN21), I(__ct__Q3_2nn2ec5QueryFv), Z(__dt__Q3_2nn2ec5QueryFv),

    Z(SYSGetArguments), Z(_SYSGetSystemApplicationTitleId), Z(Finalize__Q2_2nn3ndmFv), Z(Initialize__Q2_2nn3ndmFv), Z(ResumeDaemons__Q2_2nn3ndmFUi), Z(SuspendDaemons__Q2_2nn3ndmFUi),
    E(MICClose), E(MICGetState), E(MICGetStatus), E(MICInit), E(MICOpen), E(MICSetDataConsumed), E(MICSetState), E(MICUninit),
    E(USBMICClose), E(USBMICGetState), E(USBMICGetStatus), E(USBMICOpen), E(USBMICOpenQuery), E(USBMICSetDataConsumed), E(USBMICSetState), E(USBMICStart), E(USBMICStop),

    Z(curl_easy_cleanup), Z(curl_easy_getinfo), Z(curl_easy_pause), R(curl_easy_perform, one), Z(curl_easy_reset), Z(curl_easy_setopt), Z(curl_formfree), Z(curl_global_cleanup), Z(curl_global_init), Z(curl_global_init_mem),
    Z(curl_multi_add_handle), Z(curl_multi_cleanup), Z(curl_multi_info_read), Z(curl_multi_init), R(curl_multi_perform, run0), Z(curl_multi_remove_handle), Z(curl_share_cleanup), Z(curl_share_init), Z(curl_share_setopt),
    Z(curl_slist_append), Z(curl_slist_free_all), Z(mw_curl_easy_init),
    E(NSSLAddServerPKIGroups), E(NSSLCreateContext), Z(NSSLDestroyContext), Z(NSSLInit), E(connect), E(bind), Z(freeaddrinfo), E(getaddrinfo), Z(gethostbyname), E(getsockname), R(inet_ntoa, ntoa), Z(inet_pton), E(mw_socket),
    I(ntohl), I(ntohs), E(recvfrom), E(recvfrom_ex), Z(select), E(sendto_multi), Z(shutdown),
    Z(Close__Q2_2nn2acFv), E(ConnectAsync__Q2_2nn2acFv), E(Connect__Q2_2nn2acFv), E(GetAssignedAddress__Q2_2nn2acFPUl), E(GetAssignedSubnet__Q2_2nn2acFPUl), R(GetConnectStatus__Q2_2nn2acFPQ3_2nn2ac6Status, out0),
    R(GetLastErrorCode__Q2_2nn2acFPUi, out0), Z(Initialize__Q2_2nn2acFv), R(IsApplicationConnected__Q2_2nn2acFPb, out0b),
    R(WPADGetStatus, wpad_ready), Z(WPADInit), E(WPADRead), Z(WPADGetAddress), Z(WPADSetAutoSleepTime), Z(WPADSetConnectCallback), E(WPADSetDataFormat), Z(WPADSetExtensionCallback), Z(WPADSetSensorBar), Z(KPADShutdown),
    Z(VPADSetAccParam), Z(VPADSetBtnRepeat), Z(ProcUIInShutdown), Z(ProcUIRegisterCallbackCore), Z(OSGetShutdownReason), Z(NSSLFinish), Z(Finalize__Q2_2nn2acFv),
    R(AXAcquireMultiVoice, no_voices), Z(AXFreeMultiVoice), Z(AXIsMultiVoiceRunning), Z(AXRegisterExceedCallback), Z(AXSetDeviceVolume), Z(AXSetMultiVoiceAdpcm), Z(AXSetMultiVoiceAdpcmLoop), Z(AXSetMultiVoiceLoop),
    Z(AXSetMultiVoiceOffsets), Z(AXSetMultiVoiceSrc), Z(AXSetMultiVoiceSrcRatio), Z(AXSetMultiVoiceSrcType), Z(AXSetMultiVoiceState), Z(AXSetMultiVoiceType), Z(AXSetMultiVoiceVe), Z(AXSetVoiceAdpcmLoop),
    Z(EnableParentalControlCheck__Q2_2nn3actFb), R(GetCountry__Q2_2nn3actFPc, country), R(GetMiiNameEx__Q2_2nn3actFPwUc, name_w), Z(IsParentalControlCheckEnabled__Q2_2nn3actFv),
    Z(Finalize__Q2_2nn2fpFv), E(GetMyPresence__Q2_2nn2fpFPQ3_2nn2fp10MyPresence), Z(HasLoggedIn__Q2_2nn2fpFv),
    E(AddCommonData__Q3_2nn3olv15UploadParamBaseFUiPCUcT1), Z(Finalize__Q2_2nn3olvFv), Z(GetDataTypeNum__Q3_2nn3olv15UploadParamBaseCFUi), Z(GetErrorCode__Q2_2nn3olvFRCQ2_2nn6Result), R(GetPostId__Q3_2nn3olv16UploadedPostDataCFv, empty),
    E(GetResultWithUploadedPostDataByPostApp__Q2_2nn3olvFPQ3_2nn3olv16UploadedPostData), E(Initialize__Q2_2nn3olvFPCQ3_2nn3olv15InitializeParam), Z(SetBodyTextMaxLength__Q3_2nn3olv28UploadPostDataByPostAppParamFUi),
    Z(SetBodyText__Q3_2nn3olv15UploadParamBaseFPCw), Z(SetFeeling__Q3_2nn3olv15UploadParamBaseFQ3_2nn3olv7Feeling), Z(SetFlags__Q3_2nn3olv15InitializeParamFUi), Z(SetFlags__Q3_2nn3olv28UploadPostDataByPostAppParamFUi),
    Z(SetWork__Q3_2nn3olv15InitializeParamFPUcUi), Z(SetWork__Q3_2nn3olv28UploadPostDataByPostAppParamFPUcUi), E(UploadPostDataByPostApp__Q2_2nn3olvFPCQ3_2nn3olv28UploadPostDataByPostAppParam), I(__ct__Q3_2nn3olv15InitializeParamFv),
    I(__ct__Q3_2nn3olv16UploadedPostDataFv), I(__ct__Q3_2nn3olv28UploadPostDataByPostAppParamFv), Z(__dt__Q3_2nn3olv16UploadedDataBaseFv), Z(__dt__Q3_2nn3olv28UploadPostDataByPostAppParamFv),
    Z(KPADEnableMpls), Z(KPADReset), Z(KPADSetConnectCallback), Z(WPADControlDpd), Z(COSWarn), Z(MEMDumpHeap), Z(OSCancelAlarms), Z(OSGetSecurityLevel), R(OSSetThreadRunQuantum, one),
    Z(AXPrepareEfxData), Z(AXRegisterDeviceFinalMixCallback), Z(AXSetDefaultMixerSelect), Z(AXSetDeviceUpsampleStage), Z(AXUserBegin), Z(AXUserEnd),
    Z(MIXDRCInitChannel), Z(MIXInit), Z(MIXInitChannel), Z(MIXSetSoundMode), Z(MIXUpdateSettings), { NULL, NULL }
};

// The rest of coreinit plus vpad, padscore, proc_ui, nn_act, nsysnet and friends.
#include "cafe.h"
#include "vm.h"
#include "latte.h"
#include <stdarg.h>
#include <coreinit/dynload.h>
#include <coreinit/mcp.h>
#include <coreinit/systeminfo.h>
#include <coreinit/userconfig.h>
#include <coreinit/time.h>
#include <vpad/input.h>
#include <proc_ui/procui.h>
#include <ogc/cache.h>
#include <tuxedo/sync.h>
#include <coreinit/time.h>
#include <time.h>
#include <zlib.h>

// ---- time ----------------------------------------------------------------
// The guest derives its tick rate from OSGetSystemInfo, so reporting the Wii's
// real clocks lets it use the time base unscaled.
static OSSystemInfo s_info = { .busClockSpeed = 243000000, .coreClockSpeed = 729000000 };
static OSSystemInfo *OSGetSystemInfo_(void) { s_info.busClockSpeed = g_tbms * 4000; s_info.coreClockSpeed = g_tbms * 12000; return &s_info; }
#ifdef CORES
void stat_time(void);
#else
#define stat_time() (void)0
#endif
static OSTime OSGetSystemTime_(void) { stat_time(); return PPCGetTickCount(); }
static OSTime OSGetTime_(void) {
    static s64 base;
    if (!base) base = (s64)(time(NULL) - 946684800) * (g_tbms * 1000) - (s64)PPCGetTickCount();     // epoch 2000
    return base + (s64)PPCGetTickCount();
}
// ---- debug / process -------------------------------------------------------
// libogc's report path takes the EXI lock without waiting; two threads logging
// at once can leave it held and silence the log for good, so serialise it.
char g_last[NLAST][78]; u32 g_lastn;
void cafe_vlog(const char *pre, const char *f, va_list a) {
    char b[512]; int n = snprintf(b, sizeof b, "%s", pre);
    vsnprintf(b + n, sizeof b - n, f, a);
    PPCIrqState s = PPCIrqLockByMsr(); SYS_Report("%s%s", b, *pre ? "\n" : "");
    if (*pre) { strncpy(g_last[g_lastn++ % NLAST], b + 7, sizeof g_last[0] - 1); }           // for the screen that says why it stopped
    PPCIrqUnlockByMsr(s);
}
void cafe_log(const char *f, ...) { va_list a; va_start(a, f); cafe_vlog("[cafe] ", f, a); va_end(a); }
static void OSReport_(const char *f, ...) { va_list a; va_start(a, f); cafe_vlog("", f, a); va_end(a); }
static int __os_snprintf_(char *b, u32 n, const char *f, ...) { va_list a; va_start(a, f); int r = vsnprintf(b, n, f, a); va_end(a); return r; }
void title_exit(int rc);
static void OSFatal_(const char *m) {
    LOG("OSFatal: %s", m);
    gfx_begin2d(640, 480); gfx_quad(0, 0, 640, 480, 0x301020ff); gfx_text(24, 24, 8, 16, 0xffffffff, "OSFatal\n"); gfx_text(24, 56, 8, 16, 0xffffffff, m); video_present(true);
    KThreadSleepMs(8000); title_exit(-1);
}
static BOOL no(void) { return FALSE; }
static BOOL yes(void) { return TRUE; }
static int zero(void) { return 0; }
static u64 title_id(void) { return 0x000500004D155555ull; }
static int neg(void) { return -1; }
static u32 OSEffectiveToPhysical_(u32 a) { return a & 0x3fffffff; }
static void *g_set(void *d, int v, u32 n) { vm_discard(d, n); return memset(d, v, n); }
// A negative length: Terraria's light map, moved by more than its own height when the camera jumps into a new world. Nothing of it is worth keeping.
static void *g_move(void *d, const void *s, u32 n) { if ((s32)n <= 0) { if (n) { static u8 told; if (told < 5) told++, LOG("a copy of %d bytes left out", (int)n); } return d; } if ((u32)d + n <= (u32)s || (u32)s + n <= (u32)d) vm_discard(d, n); return memmove(d, s, n); }
// The caches. What a title flushes, it flushes for a GPU and for devices that do not exist here: paged memory is read by
// the CPU alone, or by code that looks after the cache itself, and a flush would only fetch pages from the swap file. What it
// declares invalid was written by the Wii U's disc drive or GPU past the cache. Here the CPU wrote it, and it may be nowhere
// but in the cache: to really throw it away would lose whole files. Emulators without caches do not show that.
static void DCFlush_(void *p, u32 n) { if (!VM_IS(p)) DCFlushRange(p, n); }
static void DCStore_(void *p, u32 n) { if (!VM_IS(p)) DCStoreRange(p, n); }
#ifdef INVLOG
static void DCInv_(void *p, u32 n) { static int k; if (k++ < 40 || k % 1000 == 0) LOG("INV %d: %p %u from %p", k, p, (unsigned)n, __builtin_return_address(0)); DCStore_(p, n); }
#else
#define DCInv_ DCStore_
#endif
static void *OSBlockMove_(void *d, const void *s, u32 n, BOOL f) { g_move(d, s, n); if (f) DCFlush_(d, n); return d; }
static void *OSBlockSet_(void *d, u8 v, u32 n) { return g_set(d, v, n); }
static void OSMemoryBarrier_(void) { __asm__ volatile("sync"); }

// ---- atomics ---------------------------------------------------------------
static BOOL casex(volatile u32 *p, u32 c, u32 v, u32 *old) {
    PPCIrqState s = PPCIrqLockByMsr(); u32 o = *p; if (o == c) *p = v; PPCIrqUnlockByMsr(s); if (old) *old = o; return o == c;
}
static BOOL cas(volatile u32 *p, u32 c, u32 v) { return casex(p, c, v, NULL); }
static u32 swp(volatile u32 *p, u32 v) { PPCIrqState s = PPCIrqLockByMsr(); u32 o = *p; *p = v; PPCIrqUnlockByMsr(s); return o; }
static s32 add(volatile s32 *p, s32 v) { PPCIrqState s = PPCIrqLockByMsr(); s32 o = *p; *p = o + v; PPCIrqUnlockByMsr(s); return o; }

// ---- dynload ---------------------------------------------------------------
// Libraries that exist only as names; exports resolve through the HLE table.
static u32 worksize(void) { return 0x10000; }
static const char *const s_libs[] = { "coreinit", "gx2", "vpad", "padscore", "proc_ui", "sndcore2", "sysapp", "nsysnet", "nn_act", "avm", "dmae", "erreula", "swkbd" };
static OSDynLoad_Error OSDynLoad_Acquire_(const char *n, OSDynLoad_Module *m) {
    for (u32 i = 0; i < sizeof s_libs / sizeof *s_libs; i++) { u32 l = strlen(s_libs[i]); if (!strncmp(n, s_libs[i], l) && (!n[l] || n[l] == '.')) { *m = (OSDynLoad_Module)(i + 1); return 0; } }
    LOG("OSDynLoad_Acquire(%s): not available", n); *m = NULL; return (OSDynLoad_Error)0xfffffffa;
}
static bool s_kb; static bool kb_open(void) { return s_kb = true; } static bool kb_cancel(u8 *o) { bool r = s_kb; s_kb = false; if (o) *o = r; return r; }       // the keyboard: cancelled at once, the text stays as it was
static OSDynLoad_Error OSDynLoad_FindExport_(OSDynLoad_Module m, OSDynLoad_ExportType t, const char *n, void **o) {
    *o = hle_find(n); if (*o) return 0;
    if (strstr(n, "SwkbdAppearInputForm")) { *o = (void *)kb_open; return 0; } if (strstr(n, "SwkbdIsDecideCancelButton")) { *o = (void *)kb_cancel; return 0; }
    if ((u32)m > sizeof s_libs / sizeof *s_libs - 2) { *o = strstr(n, "GetWorkMemorySize") ? (void *)worksize : strstr(n, "Create") ? (void *)yes : (void *)zero; return 0; }     // system dialogs: they exist, and never show
    LOG("OSDynLoad_FindExport(%s): missing", n); return (OSDynLoad_Error)0xbad10001;
}
static void *s_dla, *s_dlf;
static OSDynLoad_Error OSDynLoad_SetAllocator_(void *a, void *f) { s_dla = a; s_dlf = f; return 0; }
static OSDynLoad_Error OSDynLoad_GetAllocator_(void **a, void **f) { *a = s_dla; *f = s_dlf; return 0; }

// ---- settings --------------------------------------------------------------
static UCError UCReadSysConfig_(UCHandle h, uint32_t n, UCSysConfig *s) {
    for (u32 i = 0; i < n; i++) {
        s[i].error = 0;
        if (s[i].data) memset(s[i].data, 0, s[i].dataSize);
        if (strstr(s[i].name, "language") && s[i].data && s[i].dataSize == 4) *(u32 *)s[i].data = 1;    // English
    }
    return 0;
}
static MCPError MCP_GetSysProdSettings_(int32_t h, MCPSysProdSettings *s) { memset(s, 0, sizeof *s); s->product_area = 2; s->game_region = 2; return 0; }
static u32 GetMiiName_(int16_t *o) { static const char n[] = "Player"; for (int i = 0; i < 7; i++) o[i] = n[i]; return 0; }

// ---- input -----------------------------------------------------------------
static u64 s_lastpoll; u32 g_keys;                              // counts changes of the buttons
static int32_t VPADRead_(VPADChan c, VPADStatus *b, uint32_t n, VPADReadError *err) {
    static u32 prev;
    if (c != VPAD_CHAN_0 || !n) { if (err) *err = VPAD_READ_INVALID_CONTROLLER; return 0; }
    Pad p; input_read(&p); s_lastpoll = PPCGetTickCount();
    memset(b, 0, sizeof *b);
    if (p.lx < -.5f) p.hold |= VPAD_STICK_L_EMULATION_LEFT; if (p.lx > .5f) p.hold |= VPAD_STICK_L_EMULATION_RIGHT;
    if (p.ly < -.5f) p.hold |= VPAD_STICK_L_EMULATION_DOWN; if (p.ly > .5f) p.hold |= VPAD_STICK_L_EMULATION_UP;
    b->hold = p.hold; b->trigger = p.hold & ~prev; b->release = prev & ~p.hold; g_keys += p.hold != prev; prev = p.hold;
    b->leftStick.x = p.lx; b->leftStick.y = p.ly; b->rightStick.x = p.rx; b->rightStick.y = p.ry;
    b->accelerometer.acc.y = -1; b->battery = 0xC0;
    // Raw digitiser range, bottom-left origin.
    if (p.touch) { b->tpNormal.touched = 1; b->tpNormal.x = 92 + p.tx * 3883; b->tpNormal.y = 3999 - p.ty * 3730; }
    else b->tpNormal.validity = VPAD_INVALID_X | VPAD_INVALID_Y;
    b->tpFiltered1 = b->tpFiltered2 = b->tpNormal;
    if (err) *err = VPAD_READ_SUCCESS;
    return 1;
}
static void VPADGetTPCalibratedPoint_(VPADChan c, VPADTouchData *o, const VPADTouchData *i) {
    *o = *i; int x = ((int)i->x - 92) * 1280 / 3883, y = (3999 - (int)i->y) * 720 / 3730;
    o->x = x < 0 ? 0 : x > 1279 ? 1279 : x; o->y = y < 0 ? 0 : y > 719 ? 719 : y;
}

// ---- proc_ui ---------------------------------------------------------------
static bool s_pui;
static void ProcUIInit_(void) { s_pui = true; }
static BOOL ProcUIIsRunning_(void) { return s_pui; }
static void ProcUIShutdown_(void) { s_pui = false; }
static ProcUIStatus ProcUIProcessMessages_(BOOL block) {
    // HOME must work even in titles that never read the GamePad.
    if (PPCGetTickCount() - s_lastpoll > PPCMsToTicks(100)) { Pad p; input_read(&p); s_lastpoll = PPCGetTickCount(); }
    static u64 t; if (g_quit) { if (!t) t = PPCGetTickCount(); else if (PPCGetTickCount() - t > PPCMsToTicks(3000)) title_exit(0); }   // do not trust titles to leave
    return g_quit ? PROCUI_STATUS_EXITING : PROCUI_STATUS_IN_FOREGROUND;
}
static void SYSLaunchMenu_(void) { g_quit = true; }

// ---- nsysnet: present but offline --------------------------------------------
static u32 hle_htonl(u32 v) { return v; }
static u16 hle_htons(u16 v) { return v; }

// ---- what commercial titles add ---------------------------------------------
static u32 s_iob[128][4], s_fopenmax = 100, s_nullp[8]; static KMutex s_ghs; static int s_errno;
static KThread *s_ghsown; static u32 s_ghsn;                 // one thread may take it several times
static void ghs_lock(void) { if (s_ghsown != KThreadGetSelf()) { KMutexLock(&s_ghs); s_ghsown = KThreadGetSelf(); } s_ghsn++; }
static void ghs_unlock(void) { if (s_ghsown == KThreadGetSelf() && !--s_ghsn) { s_ghsown = NULL; KMutexUnlock(&s_ghs); } }
static void ghs_errno(int e) { s_errno = e; }
static int *ghs_errnop(void) { return &s_errno; }
static bool cas64(volatile u64 *p, u64 c, u64 v, u64 *old) { PPCIrqState s = PPCIrqLockByMsr(); u64 o = *p; if (o == c) *p = v; PPCIrqUnlockByMsr(s); if (old) *old = o; return o == c; }
static s64 add64(volatile s64 *p, s64 v) { PPCIrqState s = PPCIrqLockByMsr(); s64 o = *p; *p = o + v; PPCIrqUnlockByMsr(s); return o; }
static void OSPanic_(const char *file, u32 line, const char *f, ...) { char b[256]; va_list a; va_start(a, f); vsnprintf(b, sizeof b, f, a); va_end(a); LOG("OSPanic %s:%u: %s", file, (unsigned)line, b); OSFatal_(b); }
static void *flock_ptr(void *f) { static u32 l[128]; return &l[((u32)f >> 4) & 127]; }
static void *ident(void *p) { return p; }
static void DCZeroRange_(void *p, u32 n) { u32 a = (u32)p & ~31, e = ((u32)p + n + 31) & ~31; g_set((void *)a, 0, e - a); }
static int ENVGet_(const char *n, char *o, u32 l) { if (o && l) *o = 0; return -1; }
static void OSTicksToCalendarTime_(OSTime t, OSCalendarTime *c) {
    time_t s = t / (g_tbms * 1000) + 946684800; struct tm m; gmtime_r(&s, &m); memset(c, 0, sizeof *c);
    c->tm_sec = m.tm_sec; c->tm_min = m.tm_min; c->tm_hour = m.tm_hour; c->tm_mday = m.tm_mday; c->tm_mon = m.tm_mon; c->tm_year = m.tm_year + 1900; c->tm_wday = m.tm_wday; c->tm_yday = m.tm_yday;
    c->tm_msec = t % (g_tbms * 1000) / g_tbms;
}
static void OSConsoleWrite_(const char *s, u32 n) { LOG("console: %.*s", (int)n, s); }
static u32 OSGetStackPointer_(void) { u32 r; __asm__ volatile("mr %0,1" : "=r"(r)); return r; }
#include "sysfont.inc"
#include "opt.h"
// The console's own fonts (0 Chinese, 1 Korean, 2 standard, 3 Taiwanese). They are not ours to ship: a file from the user's own
// console is used if it is there (/wiiu/fonts/CafeStd.ttf and so on), else a plain free one with Latin letters.
void *title_alloc(u32 n, s32 align); void title_free(void *p);
static BOOL shared(u32 t, u32 f, void **p, u32 *n) {
    static const char *const N[] = { "CafeCn", "CafeKr", "CafeStd", "CafeTw" }; static struct { void *p; u32 n; } c[4];
    if (t > 3) { if (p) *p = NULL; if (n) *n = 0; return FALSE; }
    for (int k = 0; k < 2 && !c[t].p; k++) {
        char b[48]; snprintf(b, sizeof b, "%s:/wiiu/fonts/%s.ttf", (k ? !g_store_usb : g_store_usb) ? "usb" : "sd", N[t]); FILE *h = fopen(b, "rb"); if (!h) continue;
        fseek(h, 0, SEEK_END); long z = ftell(h); fseek(h, 0, SEEK_SET); u8 *q = z > 64 && z < 16 << 20 ? title_alloc(z, 64) : NULL, *m = q ? malloc(16384) : NULL; long at = 0;      // through a buffer: the title's memory may be swapped out
        while (m && at < z) { size_t r = fread(m, 1, z - at < 16384 ? z - at : 16384, h); if (!r) break; memcpy(q + at, m, r); at += r; }
        free(m); fclose(h); if (q && at == z) { c[t].p = q; c[t].n = z; LOG("font %s: %ld KB", b, z >> 10); } else if (q) title_free(q);
    }
    if (!c[t].p) { c[t].p = (void *)k_sysfont; c[t].n = SYSFONT_SIZE; LOG("font %s: the built-in one", N[t]); }
    if (p) *p = c[t].p; if (n) *n = c[t].n; return TRUE;
}
static u32 persistent(void) { return 0x80000001; }
static int bspver(u32 *v) { *v = 0x25100028; return 0; }
static u32 mplsize(void) { return 0x5a0; }

#define U(n) { #n, (void *)n##_ }
#define R(n, f) { #n, (void *)(f) }
const HleSym sym_misc[] = {
    { "_iob", s_iob }, { "__stdio_cleanup", &s_nullp[3] }, { "environ", &s_nullp[4] }, { "__gh_FOPEN_MAX", &s_fopenmax }, { "__atexit_cleanup", &s_nullp[0] }, { "__cpp_exception_init_ptr", &s_nullp[1] }, { "__cpp_exception_cleanup_ptr", &s_nullp[2] },
    R(__ghsLock, ghs_lock), R(__ghsUnlock, ghs_unlock), R(__gh_set_errno, ghs_errno), R(__ghs_flock_ptr, flock_ptr), R(__ghs_flock_file, zero), R(__ghs_funlock_file, zero), R(__PPCExit, title_exit),
    R(memcpy, g_move), R(memmove, g_move), R(memset, g_set), U(DCZeroRange), R(DCFlushRangeNoSync, DCFlush_), R(ENVGetEnvironmentVariable, ENVGet_), U(OSTicksToCalendarTime), U(OSConsoleWrite),
    R(bspGetHardwareVersion, bspver), R(OSIsAddressRangeDCValid, yes), R(OSEnforceInorderIO, OSMemoryBarrier_), R(OSDriver_Register, zero), R(KPADGetMplsWorkSize, mplsize), U(OSGetStackPointer), R(OSGetSharedData, shared), R(GetPersistentIdEx__Q2_2nn3actFUc, persistent), R(OSSetScreenCapturePermission, yes), R(OSEnableForegroundExit, zero), R(OSBlockThreadsOnExit, zero),
    R(OSReadRegister16, zero), R(OSWriteRegister16, zero), R(__OSReadRegister32Ex, zero), R(__OSWriteRegister32Ex, zero), R(UCDeleteSysConfig, zero), R(UCWriteSysConfig, zero), R(SYSLaunchSettings, zero), R(WENCGetEncodeData, zero), R(__ghs_ftrylock_file, zero), R(VPADControlMotor, zero), R(VPADSetSensorBar, zero), R(VPADStopMotor, zero), R(KPADDisableDPD, zero), R(KPADEnableDPD, zero), R(KPADInitEx, zero), R(WPADCanSendStreamData, zero), R(WPADControlMotor, zero), R(WPADControlSpeaker, zero), R(WPADDisconnect, zero), R(WPADRegisterAllocator, zero), R(WPADSendStreamData, zero), R(IMIsAPDEnabledBySysSettings, zero),
    R(GetNumOfAccounts__Q2_2nn3actFv, yes), R(GetSlotNo__Q2_2nn3actFv, yes), R(IsSlotOccupied__Q2_2nn3actFUc, yes),
    R(__ct__Q3_2nn4boss10TaskResultFQ2_2nn6Result, ident), R(__ct__Q3_2nn4boss15NbdlTaskSettingFv, ident), R(__ct__Q3_2nn4boss17PlayReportSettingFv, ident), R(__ct__Q3_2nn4boss4TaskFv, ident),
    R(__ct__Q3_2nn4boss5TitleFUiQ3_2nn4boss7TitleID, ident), R(__ct__Q3_2nn4boss7TitleIDFUL, ident), R(__dt__Q3_2nn4boss15NbdlTaskSettingFv, zero), R(__dt__Q3_2nn4boss17PlayReportSettingFv, zero),
    R(__dt__Q3_2nn4boss4TaskFv, zero), R(__dt__Q3_2nn4boss5TitleFv, zero), R(inflate, inflate), R(inflateEnd, inflateEnd), R(__gh_errno_ptr, ghs_errnop), R(OSCompareAndSwapAtomicEx64, cas64), R(OSAddAtomic64, add64), U(OSPanic),

    U(OSGetSystemInfo), U(OSGetSystemTime), U(OSGetTime), R(OSGetTick, OSGetSystemTime_), U(OSReport), U(__os_snprintf), U(OSFatal), R(exit, title_exit), R(_Exit, title_exit),
    R(OSIsDebuggerPresent, no), R(OSIsDebuggerInitialized, no), R(OSSavesDone_ReadyToRelease, zero), U(OSEffectiveToPhysical), U(OSBlockMove), U(OSBlockSet), U(OSMemoryBarrier),
    R(DCFlushRange, DCFlush_), R(DCStoreRange, DCStore_), R(DCInvalidateRange, DCInv_),
    R(OSCompareAndSwapAtomicEx, casex), R(OSCompareAndSwapAtomic, cas), R(OSSwapAtomic, swp), R(OSAddAtomic, add),
    U(OSDynLoad_Acquire), U(OSDynLoad_FindExport), R(OSDynLoad_Release, zero), U(OSDynLoad_SetAllocator), U(OSDynLoad_GetAllocator),
    R(OSGetTitleID, title_id), R(OSEnableHomeButtonMenu, yes), R(UCOpen, yes), R(UCClose, zero), U(UCReadSysConfig), R(MCP_Open, yes), R(MCP_Close, zero), U(MCP_GetSysProdSettings),
    R(Initialize__Q2_2nn3actFv, zero), R(Finalize__Q2_2nn3actFv, zero), R(GetMiiName__Q2_2nn3actFPw, GetMiiName_),
    R(VPADInit, zero), U(VPADRead), U(VPADGetTPCalibratedPoint), R(KPADInit, zero), R(KPADReadEx, zero), R(WPADProbe, neg), R(WPADEnableURCC, zero),
    U(ProcUIInit), R(ProcUIInitEx, ProcUIInit_), U(ProcUIIsRunning), U(ProcUIShutdown), U(ProcUIProcessMessages), R(ProcUISubProcessMessages, ProcUIProcessMessages_),
    R(ProcUIDrawDoneRelease, zero), R(ProcUIRegisterCallback, zero), U(SYSLaunchMenu), R(KBDSetup, zero), R(KBDTeardown, zero), R(AVMSetTVScale, yes),
    { "DMAECopyMem", NULL }, R(DMAEWaitDone, yes),
    R(ACInitialize, zero), R(ACFinalize, zero), R(ACConnectAsync, zero), R(ACClose, zero), R(socket_lib_init, zero), R(socket_lib_finish, zero), R(socket, neg), R(socketclose, zero),
    R(setsockopt, neg), R(send, neg), R(sendto, neg), R(recv, neg), R(socketlasterr, zero), R(set_multicast_state, zero), R(htonl, hle_htonl), R(htons, hle_htons), { NULL, NULL }
};
static u64 DMAECopyMem_(void *d, const void *s, u32 words, u32 swap) { memcpy(d, s, words * 4); DCFlush_(d, words * 4); return 1; }

extern const HleSym sym_mem[], sym_online[];
void *hle_find(const char *name) {
    static const HleSym *const all[] = { sym_os, sym_mem, sym_fs, sym_gx2, sym_screen, sym_ax, sym_misc, sym_online };
    if (g_title.retail) for (const HleSym *s = sym_latte; s->name; s++) if (!strcmp(s->name, name)) return s->addr;
    if (!strcmp(name, "DMAECopyMem")) return (void *)DMAECopyMem_;
    for (u32 i = 0; i < sizeof all / sizeof *all; i++) for (const HleSym *s = all[i]; s->name; s++) if (!strcmp(s->name, name)) return s->addr;
    return NULL;
}

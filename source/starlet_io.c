// ARMBOOT build: everything libogc normally asks IOS for. Disk I/O goes to our
// own Starlet firmware through the mailbox; the rest answers "not available".
// Defining these symbols here keeps libogc's IOS client out of the link.
#include <gctypes.h>
u32 g_tbms = 60750;
#ifdef ARMBOOT
#include <gccore.h>
#include <string.h>
#include <ogc/disc_io.h>
#include <ogc/machine/processor.h>
#include <ogc/lwp_watchdog.h>
#include <tuxedo/thread.h>
#include <tuxedo/interrupt.h>
#include <tuxedo/sync.h>
#include "mailbox.h"
#include "starlet_io.h"

#define IPC(n) (((vu32 *)0xCD000000)[n])
enum { PPCMSG, PPCCTRL, ARMMSG };
enum { X1 = 1, Y2 = 2, Y1 = 4, IY1 = 0x10 };

static Mail s_mail; bool g_dead;
static KThrQueue s_wait, s_busyq;
static volatile bool s_done, s_busy;
static u8 *s_bounce;                       // MEM2, for buffers the DMA cannot use
#define BOUNCE_SECT 64
MailStats g_mail;

static void irq(u32 a, void *b) {
    if (IPC(PPCCTRL) & Y1) { s_done = true; IPC(PPCCTRL) = IY1 | Y1; KThrQueueUnblockOneByValue(&s_wait, 1); }
    IPC(PPCCTRL) = IY1 | Y2;
    ((vu32 *)0xCD000000)[12] = 1u << 30;   // acknowledge at the interrupt controller
}
static int post(Mail *out, u32 op, u32 dev, u32 lba, u32 count, u32 phys, const void *key, const void *iv) {
    PPCIrqState st = PPCIrqLockByMsr();
    while (s_busy) KThrQueueBlock(&s_busyq, 1);
    s_busy = true; s_done = false;
    memset(&s_mail, 0, sizeof s_mail);
    s_mail.op = op; s_mail.dev = dev; s_mail.lba = lba; s_mail.count = count; s_mail.buf = phys;
    if (key) { memcpy(s_mail.arg, key, 16); memcpy(s_mail.pad, iv, 16); }
    DCFlushRange(&s_mail, sizeof s_mail);
    u32 t = gettick();
    IPC(PPCMSG) = MEM_VIRTUAL_TO_PHYSICAL(&s_mail); IPC(PPCCTRL) = IY1 | X1;
    while (!s_done) KThrQueueBlock(&s_wait, 1);         // other threads run meanwhile
    g_mail.calls++; g_mail.ticks += gettick() - t;
    DCInvalidateRange(&s_mail, sizeof s_mail);
    int r = s_mail.status; if (out) *out = s_mail;
    s_busy = false; KThrQueueUnblockOneByValue(&s_busyq, 1);
    PPCIrqUnlockByMsr(st);
    return r;
}
int mail_call(Mail *out, u32 op, u32 dev, u32 lba, u32 count, u32 phys) { return post(out, op, dev, lba, count, phys, NULL, NULL); }
int mail_aes(u32 phys, u32 len, const void *key, const void *iv) { return post(NULL, MB_AES, 0, 0, len / 16, phys, key, iv); }
// For the way back to the menu (mailbox.h)
extern u8 __CTOR_LIST__[], __sbss_start[]; static const u8 s_keep[40960] ATTRIBUTE_ALIGN(32) = { 0 };
__attribute__((used)) const Again g_again = { AGAIN_MAGIC, (unsigned)__CTOR_LIST__, (unsigned)__sbss_start, (unsigned)s_keep, sizeof s_keep };
void mail_quiet(void) { IRQ_Disable(); while (s_busy) KThrQueueBlock(&s_busyq, 1); }      // the last transfer is over, and from here on nobody else runs
void mail_final(u32 op) {                               // does not come back
    __asm__ volatile("" :: "r"(&g_again));                // so that the linker keeps it
    IRQ_Disable();
    if (!g_dead && !PPCIsInExcpt()) while (s_busy) KThrQueueBlock(&s_busyq, 1);   // let a transfer finish
    memset(&s_mail, 0, sizeof s_mail); s_mail.op = op; DCFlushRange(&s_mail, sizeof s_mail);
    IPC(PPCMSG) = MEM_VIRTUAL_TO_PHYSICAL(&s_mail); IPC(PPCCTRL) = X1;
    for (;;);
}

// ---- libfat ---------------------------------------------------------------
static KMutex s_bl;
static bool rw_(u32 dev, u32 lba, u32 n, void *buf, bool wr) {
    u32 a = (u32)buf;
    bool direct = !(a & 31) && ((a >= 0x80000000 && a < 0x81800000) || (a >= 0x90000000 && a < 0x94000000));
    g_mail.bytes += n * 512;
    while (n) {
        u32 k = direct ? (n > 2048 ? 2048 : n) : (n > BOUNCE_SECT ? BOUNCE_SECT : n), len = k * 512;
        void *p = direct ? buf : s_bounce;
        if (wr) { if (!direct) memcpy(p, buf, len); DCFlushRange(p, len); } else DCInvalidateRange(p, len);
        if (mail_call(NULL, wr ? MB_WRITE : MB_READ, dev, lba, k, MEM_VIRTUAL_TO_PHYSICAL(p))) return false;
        if (!wr) { DCInvalidateRange(p, len); if (!direct) memcpy(buf, p, len); }
        lba += k; n -= k; buf = (u8 *)buf + len;
    }
    return true;
}
static bool rw(u32 dev, u32 lba, u32 n, void *buf, bool wr) { KMutexLock(&s_bl); bool r = rw_(dev, lba, n, buf, wr); KMutexUnlock(&s_bl); return r; }
static bool present(u32 dev) { Mail m; return mail_call(&m, MB_INFO, 0, 0, 0, 0) > 0 && m.arg[dev]; }
static bool yes(void) { return true; }
#define DISK(name, dev, id, feat) \
    static bool name##_up(void) { return present(dev); } \
    static bool name##_rd(sec_t s, sec_t n, void *b) { return rw(dev, s, n, b, false); } \
    static bool name##_wr(sec_t s, sec_t n, const void *b) { return rw(dev, s, n, (void *)b, true); } \
    const DISC_INTERFACE name = { id, FEATURE_MEDIUM_CANREAD | FEATURE_MEDIUM_CANWRITE | feat, name##_up, name##_up, name##_rd, name##_wr, yes, yes };
DISK(g_disk_sd, 0, 0x53444D42, FEATURE_WII_SD)
DISK(g_disk_usb, 1, 0x55534D42, FEATURE_WII_USB)

// ---- startup --------------------------------------------------------------
void *__myArena1Hi = (void *)0x81800000;                // all of MEM1
void *__myArena2Lo = (void *)0x90000000;                // MEM2 from its first byte...
void *__myArena2Hi = (void *)(0x94000000 - 0x8000);     // ...to the firmware's 32 KB
void __SYS_PreInit(void) {                              // the low memory IOS and the apploader fill in
    memset((void *)0x80003100, 0, 0x100);
    *(vu32 *)0x80000028 = 0x01800000; *(vu32 *)0x8000002C = 0x00000023;
    *(vu32 *)0x800000F0 = 0x01800000; g_tbms = *(vu32 *)0x800000F8 == 315000000 ? 78750 : 60750;           // the firmware says so if it overclocked
    *(vu32 *)0x800000F8 = g_tbms * 4000; *(vu32 *)0x800000FC = g_tbms * 12000;
    *(vu32 *)0x80003118 = 0x04000000;
    // Broadway leaves reset with its clock at 0, and libogc's pad code takes
    // "within 50 ms of 0" to mean a probe is already under way: start at 1 s.
    memset((void *)0x800030C0, 0, 0x40);
    settime(secs_to_ticks(1));
}
u32 __IPC_ClntInit(void) {
    s_bounce = (u8 *)(((u32)SYS_GetArena2Hi() - BOUNCE_SECT * 512) & ~31); SYS_SetArena2Hi(s_bounce);   // top: MEM2 stays aligned
    IRQ_Request(IRQ_PI_ACR, irq, NULL); __UnmaskIrq(IM_PI_ACR);
    IPC(PPCCTRL) = IY1 | Y1 | Y2;
    return 0;
}

// ---- no IOS behind these ----------------------------------------------------
s32 __IOS_LoadStartupIOS(void) { return 0; }
s32 __IOS_InitializeSubsystems(void) { return 0; }
s32 __IOS_ShutdownSubsystems(void) { return 0; }
s32 IOS_Open(const char *p, u32 m) { return -6; }
s32 IOS_Close(s32 fd) { return -4; }
s32 IOS_Read(s32 fd, void *b, s32 n) { return -4; }
s32 IOS_Write(s32 fd, const void *b, s32 n) { return -4; }
s32 IOS_Seek(s32 fd, s32 w, s32 h) { return -4; }
s32 IOS_Ioctl(s32 fd, s32 c, void *a, s32 al, void *b, s32 bl) { return -4; }
s32 IOS_Ioctlv(s32 fd, s32 c, s32 i, s32 o, ioctlv *v) { return -4; }
s32 IOS_IoctlAsync(s32 fd, s32 c, void *a, s32 al, void *b, s32 bl, ipccallback cb, void *u) { return -4; }
s32 IOS_IoctlvAsync(s32 fd, s32 c, s32 i, s32 o, ioctlv *v, ipccallback cb, void *u) { return -4; }
s32 IOS_OpenAsync(const char *p, u32 m, ipccallback cb, void *u) { return -6; }
s32 IOS_CloseAsync(s32 fd, ipccallback cb, void *u) { return -4; }
s32 IOS_ReadAsync(s32 fd, void *b, s32 n, ipccallback cb, void *u) { return -4; }
s32 IOS_WriteAsync(s32 fd, const void *b, s32 n, ipccallback cb, void *u) { return -4; }
s32 IOS_SeekAsync(s32 fd, s32 w, s32 h, ipccallback cb, void *u) { return -4; }
s32 IOS_IoctlvFormat(s32 h, s32 fd, s32 c, const char *f, ...) { return -4; }
s32 IOS_IoctlvFormatAsync(s32 h, s32 fd, s32 c, ipccallback cb, void *u, const char *f, ...) { return -4; }
s32 IOS_IoctlvReboot(s32 fd, s32 c, s32 i, s32 o, ioctlv *v) { return -4; }
s32 iosCreateHeap(s32 n) { return -22; }
void *iosAlloc(s32 h, s32 n) { return NULL; }
void iosFree(s32 h, void *p) {}
stmcallback STM_RegisterEventHandler(stmcallback cb) { return NULL; }
s32 STM_RebootSystem(void) { mail_final(MB_RESET); return 0; }
s32 STM_ShutdownToIdle(void) { mail_final(MB_OFF); return 0; }
s32 STM_ShutdownToStandby(void) { mail_final(MB_OFF); return 0; }
s32 STM_SetLedMode(u32 m) { return -6; }
s32 WII_Initialize(void) { return 0; }
s32 WII_ReturnToMenu(void) { mail_final(MB_RELOAD); return 0; }   // exit() from a title: back to the launcher
s32 CONF_Init(void) { return -1; }
s32 CONF_GetCounterBias(u32 *b) { return -1; }
s32 CONF_GetDisplayOffsetH(s8 *o) { return -1; }
s32 CONF_GetVideo(void) { return -1; }                            // the mode then comes from the video hardware
s32 CONF_GetProgressiveScan(void) { return -1; }
s32 CONF_GetEuRGB60(void) { return -1; }
s32 CONF_GetShutdownMode(void) { return -1; }
s32 CONF_GetIdleLedMode(void) { return -1; }
s32 CONF_GetAspectRatio(void) { return -1; }
#endif

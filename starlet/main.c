// WiiU4Wii Starlet firmware (armboot.bin). Replaces IOS while the emulator
// runs: boots ppcboot.elf from SD or USB, then serves block I/O to Broadway
// over the hardware mailbox. It sleeps between requests and never enables
// interrupts: waking from wait-for-interrupt works with them masked.
#include "hw.h"
#include "../source/mailbox.h"

void _main(void *base);
void fault(u32 pc, u32 psr) { con_printf("ARM fault at %08x, psr %08x\n", pc, psr); (void)pc; (void)psr; for (;;); }
u32 g_ms = 1898, g_bus = 243000000;
void udelay(u32 us) { u32 n = us * g_ms / 1000 + 1, t = ticks(); while (ticks() - t < n); }

#define ARM_Y1 1        // reply ready
#define ARM_X1 4        // request waiting (write 1 to clear)
#define ARM_IX1 0x10    // interrupt when a request arrives

static bool sane(u32 p, u32 len) {
    u32 e = p + len; if (p & 31 || e < p) return false;
    return e <= 0x01800000 || (p >= 0x10000000 && e <= DMA_BASE);
}
static u32 s_io;
static int serve(volatile Mail *m) {
    Disk *d = m->dev ? &g_usb : &g_sd;
    switch (m->op) {
    case MB_INFO:
        m->arg[0] = g_sd.sectors; m->arg[1] = g_usb.sectors; m->arg[2] = DMA_BASE; m->arg[3] = s_io; m->pad[0] = g_usb_changes; return MB_VERSION;
    case MB_READ: case MB_WRITE: {
        u32 len = m->count << 9, t = ticks(); int r;
        if (m->count > 0x8000 || !sane(m->buf, len) || m->lba + m->count < m->lba || m->lba + m->count > d->sectors) return -22;
        if (m->op == MB_READ) { dc_invalidaterange((void *)m->buf, len); r = d->read(m->lba, m->count, m->buf); }
        else { dc_flushrange((void *)m->buf, 32); r = d->write(m->lba, m->count, m->buf); }
        s_io += ticks() - t; return r;
    }
    case MB_MAP: {
        u32 len = m->count * 8; if (!d->sectors || m->count > 512 || !sane(m->buf, len)) return -22;
        int r = map_swap(d, (volatile u32 *)m->buf, m->count); dc_flushrange((void *)m->buf, len); return r;
    }
    case MB_AES: {                                         // AES-128-CBC, in place, with Hollywood's engine
        u32 len = m->count * 16; if (!sane(m->buf, len)) return -22;
        write32(AES_CMD, 0); for (u32 t = ticks(); read32(AES_CMD);) if (ticks() - t > 10 * MS) return -5;
        for (int i = 0; i < 4; i++) write32(AES_KEY, m->arg[i]);
        for (int i = 0; i < 4; i++) write32(AES_IV, m->pad[i]);
        dc_invalidaterange((void *)m->buf, len); ahb_flush_to(AHB_AES);
        for (u32 at = 0, n; at < m->count; at += n) {
            n = m->count - at; if (n > 128) n = 128;
            write32(AES_SRC, m->buf + at * 16); write32(AES_DEST, m->buf + at * 16); write32(AES_CMD, 0x9800u << 16 | (at ? 0x1000 : 0) | (n - 1));
            for (u32 t = ticks(); read32(AES_CMD) & 0x80000000;) if (ticks() - t > 50 * MS) return -5;
        }
        ahb_flush_from(AHB_AES); ahb_flush_to(AHB_STARLET); return 0;
    }
    case MB_LOG: {
        u32 n = g_logn < m->count ? g_logn : m->count; if (!sane(m->buf, m->count)) return -22;
        memcpy((void *)m->buf, g_log + g_logn - n, n); dc_flushrange((void *)m->buf, n); return n;
    }
    case MB_TURBO: return usb_turbo(m->count);
    case MB_RESCAN: return m->dev ? usb_init() : sd_init();
    }
    return -38;
}
void _main(void *base) {
    (void)base;
    con_init();
#if OC
    g_bus = overclock();                                   // before anything is in main memory
#endif
    mem_initialize();
    con_printf("system clock %u Hz\n", g_bus);
    for (int i = 0; i < 13; i++) ((volatile u32 *)PAD_AT)[i] = 0;
    con_printf("WiiU4Wii Starlet firmware %d, %s\n", MB_VERSION, "WU4W-BUILD-0015");     // ArmbootNow looks for this in the file
    set32(HW_GPIO1OWNER, 0xc120);                          // Broadway drives the video encoder, sensor bar and slot LED
    write32(HW_ARMIRQMASK, 0); write32(HW_ARMIRQFLAG, 0xffffffff);
    sd_init(); bool fresh = usb_power(false); usb_init(); bt_init();
    if (!bt_there(1000)) { con_printf("bluetooth: not there, once more\n"); if (!fresh) { usb_power(true); usb_init(); } else usb_inner(true); bt_init(); bt_there(1000); }
reload:;
    int r = -1, u = -1;
    if ((r = boot_again()) && (r = boot_ram()) && (r = boot_load(&g_sd)) && (u = boot_load(&g_usb)) && usb_swap()) { u = boot_load(&g_usb); usb_swap(); }      // may be on the other stick than the games
    if (r && u) {
        con_printf("boot failed: sd %d, usb %d\n", r, u);
        for (;;) {                                         // blink the slot light and keep looking
            clear32(HW_GPIO1OWNER, 0x20); set32(HW_GPIO1ENABLE, 0x20); set32(HW_GPIO1DIR, 0x20);
            for (int i = 0; i < 4; i++) { set32(HW_GPIO1OUT, 0x20); udelay(150000); clear32(HW_GPIO1OUT, 0x20); udelay(150000); }
            sd_init(); usb_init(); bt_init(); set32(HW_GPIO1OWNER, 0x20);
            goto reload;
        }
    }
    boot_start();
    // Broadway is running and may already have a request in: clear nothing here
    write32(HW_IPC_ARMCTRL, ARM_IX1);
    write32(HW_ARMIRQMASK, 1u << 31 | 1);
    for (;;) {
        while (!(read32(HW_IPC_ARMCTRL) & ARM_X1)) {
            ((volatile u32 *)PAD_AT)[FW_BUSY] = 1; bt_poll(); usb_watch(); bt_plug(); ((volatile u32 *)PAD_AT)[FW_BUSY] = 0; if (read32(HW_IPC_ARMCTRL) & ARM_X1) break;
            u32 at = ticks() + 4 * MS; write32(HW_ALARM, at);                 // wakes for the remote too
            if ((int)(at - ticks()) > (int)MS)                                 // it only goes off at that very tick
                __asm__ volatile("mcr p15, 0, %0, c7, c0, 4" :: "r"(0));   // sleep
            write32(HW_ARMIRQFLAG, 1u << 31 | 1);
        }
        u32 p = read32(HW_IPC_PPCMSG);
        write32(HW_IPC_ARMCTRL, ARM_IX1 | ARM_X1);
        write32(HW_ARMIRQFLAG, 1u << 31);
        if (!sane(p, sizeof(Mail))) { con_printf("bad mail %08x\n", p); continue; }
        volatile Mail *m = (Mail *)p;
        dc_invalidaterange((void *)m, sizeof *m);
        if (m->op == MB_RELOAD) goto reload;
        if (m->op == MB_RESET || m->op == MB_OFF) bt_off();
        if (m->op == MB_RESET) { clear32(HW_RESETS, 1); for (;;); }
        if (m->op == MB_OFF) { clear32(HW_GPIO1OWNER, 2); set32(HW_GPIO1ENABLE, 2); set32(HW_GPIO1DIR, 2); set32(HW_GPIO1OUT, 2); for (;;); }
        if (DEBUG > 1) con_printf("mail op %u dev %u lba %u n %u buf %08x\n", m->op, m->dev, m->lba, m->count, m->buf);
        m->status = serve(m);
        if (DEBUG > 1) con_printf(" -> %d\n", m->status);
        dc_flushrange((void *)m, sizeof *m);
        write32(HW_IPC_ARMMSG, p);
        write32(HW_IPC_ARMCTRL, ARM_IX1 | ARM_Y1);
    }
}

#include "vsprintf.h"
char g_log[LOG_SIZE]; u32 g_logn;
#if DEBUG
// USB Gecko console in memory card slot B.
static bool s_gecko;
static u32 gecko(u32 v, u32 cr) {
    write32(EXI1_CSR, 0xd0); write32(EXI1_DATA, v); write32(EXI1_CR, cr); while (read32(EXI1_CR) & 1);
    u32 r = read32(EXI1_DATA); write32(EXI1_CSR, 0); return r;
}
void con_init(void) { set32(HW_EXICTRL, 1); s_gecko = gecko(0x90000000, 0x19) >> 16 == 0x0470; }
#else
void con_init(void) {}
#endif
void con_printf(const char *f, ...) {
    static char b[200]; va_list a;
    va_start(a, f); vsnprintf(b, sizeof b, f, a); va_end(a);
    for (char *p = b; *p; p++) {
        if (g_logn == LOG_SIZE) { memcpy(g_log, g_log + LOG_SIZE / 2, LOG_SIZE / 2); g_logn = LOG_SIZE / 2; }      // the older half goes
        g_log[g_logn++] = *p;
#if DEBUG
        if (s_gecko) for (int i = 0; i < 10000 && !(gecko(0xb0000000 | *p << 20, 0x19) >> 26 & 1); i++);
#endif
    }
}

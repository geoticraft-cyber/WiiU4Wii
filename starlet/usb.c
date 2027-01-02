// USB 2.0 mass storage on the Hollywood EHCI controller.
// Registers are plain words here, descriptors are little-endian: le(). Only the
// asynchronous schedule is used: three queue heads (control, bulk in, bulk
// out) stay linked for good, and work is added through each queue's inactive
// "dummy" descriptor, which is safe against whatever the controller cached.
#include "hw.h"
#include "../source/mailbox.h"
#define COUNT(i) (((volatile u32 *)PAD_AT)[i]++)

#define EHCI 0x0d040000
#define OP   (EHCI + 0x10)
enum { CMD = OP, STS = OP + 4, INTR = OP + 8, ASYNC = OP + 0x18, CONF = OP + 0x40, PORT = OP + 0x44 };

// With room for the upper halves of addresses, which a controller with 64-bit addressing reads and writes.
typedef volatile struct { u32 next, alt, tok, buf[5], hi[5], pad[3]; } Qtd;     // 64 bytes
typedef volatile struct { u32 link, ep, cap, cur; u32 next, alt, tok, buf[5], hi[5]; u32 pad[15]; } Qh;  // 128 bytes
#define NTD 16
typedef volatile struct {
    Qh qh[3];
    Qtd td[3][NTD];
    u8 setup[32], cbw[32], csw[32], small[512];
} Shared;
#define S ((Shared *)DMA_BASE)
#define BOUNCE (DMA_BASE + 0x1000)
#define BOUNCE_SIZE 0x6000
_Static_assert(sizeof(Shared) <= 0x1000, "descriptor area");
enum { CTL, IN, OUT };
enum { PID_OUT, PID_IN, PID_SETUP };
enum { ACTIVE = 0x80, HALTED = 0x40 };

Disk g_usb;
static u8 s_head[3], s_tag; static bool s_present, s_sick;

// Park mode: the controller stays with a queue for three packets at a time instead of going round all queues after
// each one. Not every controller can, and some are said to garble data, so the menu compares and decides (MB_TURBO),
// and the first error ends it.
static bool s_turbo, s_step;                               // s_step: something went wrong once: no two steps of a command at a time
bool usb_turbo(bool on) {
    bool can = read32(EHCI + 8) & 4; u32 v = read32(CMD) & ~0xb00u; s_turbo = on && can; write32(CMD, v | (s_turbo ? 0xb00 : 0)); return s_turbo;
}
static u32 s_alt = 1;                                      // where a short read goes on: 1 = with the next descriptor
static void enqueue(int q, int pid, u32 buf, u32 len, int toggle) {
    int i = s_head[q], n = (i + 1) % NTD;
    Qtd *d = &S->td[q][i], *e = &S->td[q][n];
    e->next = le(1); e->alt = le(1); e->tok = 0;                   // the new dummy
    d->buf[0] = le(buf);
    for (int k = 1; k < 5; k++) d->buf[k] = le((buf & ~0xfff) + k * 0x1000);
    d->next = le((u32)e); d->alt = le(s_alt);
    sync_out();
    d->tok = le((u32)toggle << 31 | len << 16 | 3 << 10 | pid << 8 | ACTIVE);   // hand over last
    sync_out();
    s_head[q] = n;
}
static void requeue(int q) {                               // restart a halted queue at its dummy
    Qh *h = &S->qh[q];
    h->next = le((u32)&S->td[q][s_head[q]]); h->alt = le(1); sync_out(); h->tok = 0; sync_out();
}
// Waits for the descriptor issued at index i. Returns bytes left, or -1.
static int finish(int q, int i, u32 ms) {
    Qtd *d = &S->td[q][i]; u32 tok;
    for (u32 t = ticks();;) {
        sync_in(); tok = le(d->tok); if (!(tok & ACTIVE)) break;
        bool halted = le(S->qh[q].tok) & HALTED;
        if (ticks() - t > ms * MS || halted) {
            sync_in(); if (!((tok = le(d->tok)) & ACTIVE)) break;
            con_printf("usb: queue %d: %s, %08x/%08x, status %08x\n", q, halted ? "refused" : "no answer", tok, le(S->qh[q].tok), read32(STS));
            if (!halted) s_sick = true;
            // Unanswered: stop the schedule before touching the queue.
            write32(CMD, read32(CMD) & ~0x20); for (u32 w = ticks(); read32(STS) & 0x8000 && ticks() - w < 50 * MS;);
            for (int k = 0; k < NTD; k++) S->td[q][k].tok = 0;
            requeue(q); write32(CMD, read32(CMD) | 0x20);
            return -1;
        }
        bt_poll();
    }
    sync_in();                                             // for the data
    if (tok & HALTED) { requeue(q); return -1; }
    return tok >> 16 & 0x7fff;
}
static int control(u8 type, u8 req, u16 val, u16 idx, u16 len) {
    volatile u32 *w = (u32 *)S->setup;                     // wire order is little-endian
    w[0] = type << 24 | req << 16 | (val & 0xff) << 8 | val >> 8;
    w[1] = (u32)(idx & 0xff) << 24 | (u32)(idx >> 8) << 16 | (len & 0xff) << 8 | len >> 8;
    sync_out();
    int last, r;
    bool in = type & 0x80;
    int a = s_head[CTL];
    enqueue(CTL, PID_SETUP, (u32)S->setup, 8, 0);
    if (finish(CTL, a, 500) < 0) return -1;
    int got = 0;
    if (len) { a = s_head[CTL]; enqueue(CTL, in ? PID_IN : PID_OUT, (u32)S->small, len, 1); r = finish(CTL, a, 500); if (r < 0) return -1; got = len - r; }
    last = s_head[CTL];
    enqueue(CTL, in && len ? PID_OUT : PID_IN, 0, 0, 1);
    return finish(CTL, last, 500) < 0 ? -1 : got;
}
static void set_qh(int q, u32 addr, u32 ep, u32 mps) {
    S->qh[q].ep = le(mps << 16 | (q == CTL ? 1 << 15 | 1 << 14 : 0) | 2 << 12 | ep << 8 | addr); sync_out();   // high speed; control uses qTD toggles
}
static bool clear_halt(int q) {
    u32 ep = le(S->qh[q].ep) >> 8 & 15;
    requeue(q);                                            // also zeroes our toggle
    return control(2, 1, 0, ep | (q == IN ? 0x80 : 0), 0) >= 0;
}
// Up to 120 KB, any alignment: a descriptor covers five 4 KB pages, and 15 can wait. post() hands it to the controller,
// bulk_end() waits for it. alt_next: if the drive sends less than asked, what follows in the queue is the status, which
// must not land in the descriptors of the data.
static u32 s_ask[NTD];
static int post(int q, u32 buf, u32 len) {
    int first = s_head[q], n = 0; for (u32 at = 0; at < len; n++) { u32 k = len - at, room = 0x5000 - ((buf + at) & 0xfff); at += k > room ? room & ~511 : k; }
    s_alt = q == IN ? (u32)&S->td[q][(first + n) % NTD] : 1;
    for (u32 done = 0, i = 0; done < len; i++) {
        u32 k = len - done, room = 0x5000 - ((buf + done) & 0xfff);
        if (k > room) k = room & ~511;
        if (buf != (u32)S->cbw && buf != (u32)S->csw) s_ask[i] = k;
        enqueue(q, q == IN ? PID_IN : PID_OUT, buf + done, k, 0); done += k;
    }
    s_alt = 1; return n;
}
static int bulk_end(int q, int first, int n, u32 ms) {
    int done = 0; for (int i = 0; i < n; i++) { int r = finish(q, (first + i) % NTD, ms); if (r < 0) return -1; done += s_ask[i] - r; if (r) break; }      // the rest was skipped
    return done;
}
// Takes back what is still waiting in a queue. The schedule has to stand still for that.
static void cancel(int q) {
    write32(CMD, read32(CMD) & ~0x20); for (u32 w = ticks(); read32(STS) & 0x8000 && ticks() - w < 50 * MS;);
    for (int k = 0; k < NTD; k++) S->td[q][k].tok = 0;
    requeue(q); write32(CMD, read32(CMD) | 0x20);
}
static void bot_reset(void) { cancel(IN); cancel(OUT); control(0x21, 0xff, 0, 0, 0); clear_halt(IN); clear_halt(OUT); }

// One SCSI command, bulk-only transport. Returns the CSW status, or -1.
static bool s_short;                                       // the last command moved less than it should have
static int scsi(const u8 *cdb, int clen, u32 buf, u32 len, bool in) {
    u8 c[32] __attribute__((aligned(4))); u32 tag = ++s_tag;
    memset(c, 0, 32);
    c[0] = 'U'; c[1] = 'S'; c[2] = 'B'; c[3] = 'C'; c[4] = tag;
    for (int i = 0; i < 4; i++) c[8 + i] = len >> 8 * i;
    c[12] = in ? 0x80 : 0; c[14] = clen;
    for (int i = 0; i < clen; i++) c[15 + i] = cdb[i];
    put32((u32)S->cbw, c, 32); sync_out();
    // Command, data and status are all handed over at once: the drive answers "not yet" until it is ready for each, and no
    // time is lost in between. (The next command has to wait for the status: that is the protocol.)
    int q = in ? IN : OUT, o = s_head[OUT], i, n = 0, got = 0; post(OUT, (u32)S->cbw, 31);
    if (s_step && finish(OUT, o, 1000) < 0) { bot_reset(); return -1; }
    int first = s_head[q]; if (len) n = post(q, buf, len);
    if (s_step && len) got = bulk_end(q, first, n, 5000);
    memset((void *)S->csw, 0, 13); sync_out(); i = s_head[IN]; if (got >= 0) post(IN, (u32)S->csw, 13);
    if (!s_step && finish(OUT, o, 1000) < 0) { bot_reset(); return -1; }
    if (!s_step && len) got = bulk_end(q, first, n, 5000);
    if (got < 0) { clear_halt(q); if (q == IN || s_step) { i = s_head[IN]; post(IN, (u32)S->csw, 13); } }        // the status was behind the data, and went with it
    int r = finish(IN, i, 5000);
    if (r < 0) { clear_halt(IN); i = s_head[IN]; post(IN, (u32)S->csw, 13); r = finish(IN, i, 5000); }
    r = r < 0 ? -1 : 13 - r;
    volatile u8 *w = S->csw;
    if (r != 13 || w[0] != 'U' || w[1] != 'S' || w[2] != 'B' || w[3] != 'S' || w[4] != (u8)tag || w[12] > 1) { bot_reset(); return -1; }
    s_short = got != (int)len || w[8] | w[9] | w[10] | w[11];
    return w[12];
}
static void sense(void) { u8 c[6] = { 3, 0, 0, 0, 18, 0 }; scsi(c, 6, (u32)S->small, 18, true); }

static int transfer(u32 lba, u32 n, u32 phys, bool in) {
    if (!s_present) return -19;
    while (n) {
        // The bounce buffer sits in MEM2: Hollywood's USB DMA to MEM1 is not
        // relied upon, and MEM2 buffers are used directly.
        bool bounce = phys < 0x10000000;
        u32 k = bounce ? BOUNCE_SIZE / 512 : 240; // the longest that every stick is known to take
        // Flash is written in blocks of its own: pieces that end on their borders, 64 KB apart, spare the stick from reading and
        // rewriting the rest of a block, which costs it far more than one more command.
        if (!in) { u32 a = bounce ? 32 : 128, to = a - lba % a; k = to; }
        if (k > n) k = n;
        u32 at = bounce ? BOUNCE : phys, len = k * 512; int r = -1;
        if (bounce && !in) { dc_invalidaterange((void *)phys, len); memcpy32((void *)BOUNCE, (void *)phys, len); sync_out(); }
        for (int try = 0; try < 4 && r; try++) {
            u8 c[10] = { in ? 0x28 : 0x2a, 0, lba >> 24, lba >> 16, lba >> 8, lba, 0, k >> 8, k, 0 };
            r = scsi(c, 10, at, len, in);
            if (!r && s_short) { r = -2; COUNT(USB_SHORT); }
            if (r) { COUNT(USB_BAD); if (r < 0) s_step = true; if (s_turbo) usb_turbo(false); con_printf("usb: %s %u+%u -> %d, retry %d\n", in ? "read" : "write", lba, k, r, try); if (r > 0) sense(); }
        }
        if (r) return -5;
        if (in) { ahb_flush_all(); ((volatile u32 *)PAD_AT)[USB_FLUSH] = ahb_flush_bits(); }                           // the last bytes may still be on their way to memory
        if (bounce && in) { memcpy32((void *)phys, (void *)BOUNCE, len); dc_flushrange((void *)phys, len); }
        lba += k; n -= k; phys += len;
    }
    return 0;
}
static int usb_read(u32 l, u32 n, u32 p)  { return transfer(l, n, p, true); }
static int usb_write(u32 l, u32 n, u32 p) { return transfer(l, n, p, false); }

static bool enumerate(void) {
    volatile u8 *b = S->small;
    set_qh(CTL, 0, 0, 64);
    if (control(0x80, 6, 0x100, 0, 18) != 18) { con_printf("usb: no description from the device\n"); return false; }
    set_qh(CTL, 0, 0, b[7]);
    if (control(0, 5, 1, 0, 0) < 0) { con_printf("usb: no address\n"); return false; }
    udelay(3000);
    set_qh(CTL, 1, 0, b[7]);
    int len = control(0x80, 6, 0x200, 0, 255); if (len < 9) { con_printf("usb: no configuration\n"); return false; }
    u8 conf = b[5]; int in = 0, out = 0, imps = 0, omps = 0; bool mass = false;
    for (int i = 0; i + 1 < len && b[i]; i += b[i]) {
        if (b[i + 1] == 4) { if (in && out) break; mass = b[i + 5] == 8 && b[i + 6] == 6 && b[i + 7] == 0x50; in = out = 0; }
        if (b[i + 1] == 5 && mass && (b[i + 3] & 3) == 2) {
            int m = b[i + 4] | (b[i + 5] & 7) << 8;
            if (b[i + 2] & 0x80) in = b[i + 2] & 15, imps = m; else out = b[i + 2], omps = m;
        }
    }
    if (!in || !out || control(0, 9, conf, 0, 0) < 0) { con_printf("usb: not a disk\n"); return false; }
    set_qh(IN, 1, in, imps); set_qh(OUT, 1, out, omps); requeue(IN); requeue(OUT);
    s_present = true;
    u8 tur[6] = { 0 }, cap[10] = { 0x25 };
    int r = -1; for (int i = 0; i < 100 && r; i++) { r = scsi(tur, 6, 0, 0, true); if (r) { sense(); udelay(50000); } }
    if (r || scsi(cap, 10, (u32)b, 8, true)) { con_printf("usb: disk not ready\n"); return s_present = false; }
    volatile u32 *w = (u32 *)b;
    if (w[1] != 512) { con_printf("usb: %u-byte sectors not supported\n", w[1]); return s_present = false; }
    g_usb.sectors = w[0] + 1;
    con_printf("usb: %u MB disk\n", g_usb.sectors >> 11);
    return true;
}
static int s_port = -1; static u32 s_not;
// Started by BootMii, nobody has switched the USB block on yet, and the Bluetooth adapter does not show up. What IOS does
// for that when it starts, after starstruck (GPL v2, (C) 2021 DacoTaco, kernel/source/peripherals/usb.c and core/pll.c):
// clock, resets one after the other, and the settings of the physical part. Returns false if it was on already.
#define USBFRCRST 0x0d800088
#define PLLUSBEXT 0x0d8001d8
bool usb_power(bool again) {
    u32 was = read32(EHCI + 0xa4), rst = read32(USBFRCRST), pll = read32(PLLUSBEXT), rev = read32(HW_VERSION) & 15;
    con_printf("usb: block %08x %08x %08x, chip %08x\n", was, rst, pll, read32(HW_VERSION));
    if (!again && was & 0x4000 && !(rst & 0xff) && pll >> 30 == 3) return false;
    write32(USBFRCRST, 0xfe); udelay(2);
    write32(PLLUSBEXT, pll & 0x7fffffff); udelay(2); write32(PLLUSBEXT, pll & 0x3fffffff); udelay(10);
    write32(PLLUSBEXT, read32(PLLUSBEXT) | 0x40000000); udelay(50); write32(PLLUSBEXT, read32(PLLUSBEXT) | 0x80000000); udelay(2);
    static const u8 step[7] = { 0xf6, 0xf4, 0xf0, 0x70, 0x60, 0x40, 0 }; for (int i = 0; i < 7; i++) { write32(USBFRCRST, step[i]); udelay(i ? 2 : 50); }
    static const u8 conf[3][2] = { { 2, 0 }, { 4, 0 }, { 5, 15 } }; const u8 *c = conf[rev > 2 ? 2 : rev]; u32 a = rev < 2 ? 0x26 : 0x23;
    write32(EHCI + 0xb0, (c[0] * 5 - 4) << 8 | 0x20000); write32(EHCI + 0xb4, c[0] << 8 | (u32)c[1] << 23 | 0x2014);
    write32(EHCI + 0xa4, a); udelay(2); write32(EHCI + 0xa4, a | 0x2000); udelay(2); write32(EHCI + 0xa4, a | 0x4000); udelay(20);
    write32(EHCI + 0xcc, 0x111); udelay(1000); s_sick = true;
    con_printf("usb: switched on, now %08x %08x %08x\n", read32(EHCI + 0xa4), read32(USBFRCRST), read32(PLLUSBEXT)); return true;
}
// The inner ports, for Bluetooth, belong to the other controller. again: takes them back first, resets what is there, as
// for any device that turns out not to be high speed, and then hands them over.
void usb_inner(bool again) {
    for (int p = 2, n = read32(EHCI + 4) & 15; p < n; p++) {
        u32 r = PORT + p * 4;
        if (again) { write32(r, 0x1000); udelay(20000); if (read32(r) & 1) { write32(r, 0x1100); udelay(50000); write32(r, 0x1000); udelay(5000); } }
        if (again || !(read32(r) & 0x2000)) { write32(r, 0x3000); udelay(1000); }
    }
}
// Resets what is on a port. High speed: stays here. Others go to the companion controller, which is for Bluetooth only.
static bool fast(int p) {
    u32 r = PORT + p * 4, v = read32(r);
    if (!(v & 1) || v & 0x2000 || s_not >> p & 1) return false;
    if ((v >> 10 & 3) == 1) { write32(r, 0x3000); return false; }       // low speed
    write32(r, 0x1100); udelay(55000); write32(r, 0x1000); udelay(12000);
    v = read32(r); if (!(v & 1)) return false;
    if (!(v & 4)) { con_printf("usb: port %d is not high speed\n", p); write32(r, 0x3000); return false; }
    return true;
}
// Takes the first disk that is not on one of the ports in skip, and waits up to ms for it.
static bool usb_find(u32 skip, u32 ms) {
    g_usb = (Disk){ "usb", 0, usb_read, usb_write }; s_present = false; s_port = -1; s_not = skip;
    write32(CMD, read32(CMD) & ~1); for (u32 t = ticks(); !(read32(STS) & 0x1000);) if (ticks() - t > 50 * MS) { con_printf("usb: controller does not stop\n"); return false; }
    // A reset takes all ports along, also the one of the Bluetooth adapter, and the remote would be gone: only when needed.
    static bool up; if (!up || s_sick) { write32(CMD, 2); for (u32 t = ticks(); read32(CMD) & 2;) if (ticks() - t > 250 * MS) { con_printf("usb: controller does not reset\n"); return false; } }
    up = true; s_sick = false; s_step = false; zero32(DMA_BASE, sizeof(Shared));
    for (int q = 0; q < 3; q++) {
        Qh *h = &S->qh[q];
        for (int i = 0; i < NTD; i++) { S->td[q][i].next = le(1); S->td[q][i].alt = le(1); }
        s_head[q] = 0; set_qh(q, 0, 0, 64);
        h->link = le((u32)&S->qh[(q + 1) % 3] | 2); h->cap = le(1 << 30); h->next = le((u32)&S->td[q][0]); h->alt = le(1); h->tok = 0;
    }
    sync_out();
    write32(INTR, 0); write32(ASYNC, (u32)&S->qh[CTL]); write32(OP + 0x10, 0);
    write32(CMD, 8 << 16 | 1 | (s_turbo ? 0xb00 : 0)); int ports = read32(EHCI + 4) & 15;
    if (!(read32(CONF) & 1)) write32(CONF, 1);
    usb_inner(false);
    udelay(5000);
    write32(CMD, read32(CMD) | 0x20);
    if (ports > 2) ports = 2;
    for (int p = 0; p < ports; p++) write32(PORT + p * 4, 0x1000);
    udelay(100000);
    if (!skip) { con_printf("usb: %08x %08x %08x, ports", read32(EHCI), read32(EHCI + 4), read32(EHCI + 8)); for (int p = 0; p < ports; p++) con_printf(" %04x", read32(PORT + p * 4)); con_printf("\n"); }
    // USB 3 sticks can take a second and more to show up, or need to be asked twice.
    for (u32 t = ticks(), first = 1; first || ticks() - t < ms * MS; first = 0, udelay(50000)) for (int p = 0; p < ports; p++) {
        u32 r = PORT + p * 4;
        if (!fast(p)) continue;
        for (int i = 0; i < 3; i++) {
            if (enumerate()) { s_port = p; return true; }
            for (int q = 0; q < 3; q++) requeue(q);
            write32(r, 0x1100); udelay(55000); write32(r, 0x1000); udelay(20000);
            if (!(read32(r) & 4)) break;
        }
        write32(r, 0x1000); s_not |= 1 << p;                            // no disk: leave it alone from now on
    }
    if (!skip) con_printf("usb: no disk\n");
    return false;
}
// With a disk in each port, the one that has /wiiu is for games, or else the larger one. s_other: the
// port of the second disk, or -1.
static int s_other;
static bool back_to(int p) {                               // leaves other things plugged in alone
    bool ok = usb_find(~(1u << p), 2000) || usb_find(s_other < 0 ? 0 : 1u << s_other, 2000);
    s_not = s_other < 0 ? 0 : 1u << s_other; return ok;
}
static bool usb_search(void) {
    s_other = -1;
    if (!usb_find(0, 2000)) return false;
    int a = s_port; u32 n = g_usb.sectors; bool w = has_wiiu(&g_usb);
    if (!usb_find(1u << a, w ? 0 : 1000)) { con_printf("usb: one disk, port %d\n", a); return back_to(a); }
    int b = s_port; bool x = has_wiiu(&g_usb), second = x != w ? x : g_usb.sectors > n;
    con_printf("usb: two disks, taking port %d\n", second ? b : a);
    s_other = second ? a : b; if (second) return true;
    return back_to(a);
}
static void settle(void) {                                 // what is there now is no news
    for (int p = 0; p < 2; p++) { u32 v = read32(PORT + p * 4); if (v & 2) write32(PORT + p * 4, (v & ~0x2a) | 2); }
}
bool usb_init(void) { bool ok = usb_search(); settle(); return ok; }
bool usb_swap(void) {                                      // over to the other disk, and back with the next call
    if (s_other < 0) return false;
    int p = s_port; if (!usb_find(1u << p, 500)) { s_other = -1; back_to(p); settle(); return false; }
    s_other = p; settle(); return true;
}
// Notices what is plugged in and out while Broadway runs. The menu looks for drives again when the count changes.
u32 g_usb_changes;
void usb_watch(void) {
    static u32 t0; u32 t = ticks(); if (t - t0 < 300 * MS) return; t0 = t;
    for (int p = 0; p < 2; p++) {
        u32 r = PORT + p * 4, v = read32(r); bool changed = v & 2;
        if (changed) write32(r, (v & ~0x2a) | 2);
        if (v & 0x2000) continue;                          // the other controller's
        if (changed || !(v & 1)) {
            s_not &= ~(1u << p); if (p == s_other) s_other = -1;
            if (p == s_port) { con_printf("usb: disk removed from port %d\n", p); g_usb.sectors = 0; s_present = false; s_port = -1; g_usb_changes++; }
        }
        if (!(v & 1) || p == s_port || s_not >> p & 1) continue;
        udelay(100000);                                    // until the plug sits
        if (fast(p)) { con_printf("usb: something new on port %d\n", p); s_not |= 1u << p; g_usb_changes++; }
    }
}

// The Wii's own Bluetooth adapter, and one Wii Remote with a Nunchuk. Nothing else.
// The adapter is a full speed USB device on Hollywood's second OHCI. Registers are plain words, descriptors
// little-endian. HCI commands go over the control pipe; events and both directions of data are all served from
// the interrupt table: the bulk list of this controller gets stuck after a while (Linux, ohci-hlwd.c), and one
// packet in a millisecond is ten times what a remote sends.
// What the remote reports lies at PAD_AT, where Broadway reads it whenever it likes.
#include "hw.h"
#include "../source/mailbox.h"

#define OH  0x0d060000
#define CTL 0x0d0400cc                                  // vendor register of the USB block: routes interrupts
enum { CONTROL = OH + 4, CMDSTAT = OH + 8, INTSTAT = OH + 12, INTOFF = OH + 0x14, HCCA = OH + 0x18, CTLHEAD = OH + 0x20, CTLCUR = OH + 0x24, BULKHEAD = OH + 0x28,
       FMINT = OH + 0x34, FMNUM = OH + 0x3c, PERSTART = OH + 0x40, RHA = OH + 0x48, RHSTAT = OH + 0x50, PORTS = OH + 0x54 };
typedef volatile struct { u32 info, tail, head, next; } Ed;
typedef volatile struct { u32 info, at, next, end; } Td;
#define TD(info, at, next, end) (Td){ le(info), le(at), le(next), le(end) }
#define NR 8                                            // descriptors in a ring, one always stays empty
enum { EVT, RX, TX };
typedef volatile struct {
    u32 hcca[64];
    Ed ctl, idle, ring[3]; Td idletd, td[4], rtd[3][NR];
    u32 setup[4], buf[16], data[3][NR][16];
} Mem;
#define M ((Mem *)OHCI_MEM)
_Static_assert(sizeof(Mem) <= 0xf00, "Bluetooth driver memory");
#define PAD ((volatile PadShare *)PAD_AT)
enum { RUN = 0x80, PLE = 4, CLE = 0x10 };               // control register: operational, periodic list, control list
enum { SETUP, OUT, IN };

static bool s_usb; static int s_port; static u32 s_since; static u8 s_at[3];      // rings: what comes next
static u32 s_rx[2][70]; static u16 s_len[2];                                       // packets being put together: events, data
static u8 s_cmd[8][32], s_cin, s_cout; static bool s_wait; static u32 s_sent;      // commands on their way
static u8 s_me[6], s_bd[6], s_key[16]; static bool s_haskey;
enum { NONE, CALLING, LINKED } ; static u8 s_link; static u16 s_handle; static u32 s_linkt; static bool s_mine;
static bool s_auth, s_own; static u8 s_turn; static u32 s_sync;       // authenticated; which PIN was used; failed pairings; until when SYNC counts
static struct { u16 to; u8 conf; bool asked; } s_ch[2]; static u8 s_id;                         // control, interrupt channel
enum { STATUS, UNLOCK1, UNLOCK2, IDENT, CALIB, PLAY }; static u8 s_step, s_try; static u32 s_stept, s_heard;
static u8 s_mid[4], s_lo[4], s_hi[4];
static u8 s_kind; static bool s_rest; static u32 s_cls;                                          // 0 Nunchuk, 1 Classic Controller, 2 Wii U Pro Controller

static bool fail(const char *why, u32 v) { con_printf("bluetooth: %s (%08x)\n", why, v); return false; }
static void state(u32 s) { if (s != 3) PAD->in = PAD->pad = PAD->sticks = PAD->kind = 0; PAD->state = s; sync_out(); }

// ---- USB ------------------------------------------------------------------------------
// Lets the controller go through a whole frame, by its own count: the clock says little about where it is.
static void frame(void) { u32 f = read32(FMNUM); for (u32 t = ticks(); ((read32(FMNUM) - f) & 0xffff) < 2 && ticks() - t < 20 * MS;); }
static int control(u32 addr, u32 mps, u8 type, u8 req, u16 val, u16 idx, u32 len) {
    M->setup[0] = type << 24 | req << 16 | (val & 0xff) << 8 | val >> 8; M->setup[1] = (u32)(idx & 0xff) << 24 | (u32)(idx >> 8) << 16 | (len & 0xff) << 8 | len >> 8;
    // Hollywood's OHCI stops working when more is added to a control list after a transfer. As Linux does
    // on the Wii (ohci-hlwd.c), it is given an empty endpoint to look at first,
    // for a whole frame, since the list is switched on with the next one.
    write32(CONTROL, RUN | PLE);
    M->idle.info = le(1 << 11); M->idle.tail = M->idle.head = le((u32)&M->idletd); M->idle.next = 0; sync_out();
    write32(CTLHEAD, (u32)&M->idle); write32(CONTROL, RUN | PLE | CLE); write32(CMDSTAT, 2);
    frame(); for (u32 t = ticks(); read32(CTLCUR) && ticks() - t < 3 * MS;);
    write32(CONTROL, RUN | PLE); frame();               // off from the next frame on
    bool in = type & 0x80; int n = 0;
    M->td[n++] = TD(0xf2000000 | SETUP << 19 | 7 << 21, (u32)M->setup, (u32)&M->td[1], (u32)M->setup + 7);
    if (len) { M->td[n] = TD(0xf3000000 | (in ? IN : OUT) << 19 | 7 << 21 | 1 << 18, (u32)M->buf, (u32)&M->td[n + 1], (u32)M->buf + len - 1); n++; }
    M->td[n] = TD(0xf3000000 | (in && len ? OUT : IN) << 19 | 7 << 21, 0, (u32)&M->td[n + 1], 0); n++;
    M->ctl.info = le(mps << 16 | addr); M->ctl.head = le((u32)&M->td[0]); M->ctl.tail = le((u32)&M->td[n]); M->ctl.next = 0; sync_out();
    write32(CTLCUR, 0); write32(CTLHEAD, (u32)&M->ctl); write32(CONTROL, RUN | PLE | CLE); write32(CMDSTAT, 2);
    int r = -1;
    for (u32 t = ticks(); ticks() - t < 300 * MS;) {
        sync_in(); u32 h = le(M->ctl.head);
        if (h & 1) break;                               // halted: refused, or no answer
        if ((h & ~15) == le(M->ctl.tail)) { sync_in(); r = !len ? 0 : M->td[1].at ? le(M->td[1].at) - (u32)M->buf : len; break; }
    }
    M->ctl.info |= le(1 << 14); sync_out(); write32(CONTROL, RUN | PLE); frame(); write32(INTSTAT, 0xffffffff);
    return r;
}
static u32 mps(int r) { return r == EVT ? 16 : 64; }
static void give(int r, int i, u32 len) {                // hands descriptor i over; the one after it becomes the end
    int n = (i + 1) % NR;
    M->rtd[r][i] = TD(0xf0000000 | 7 << 21 | 1 << 18, (u32)M->data[r][i], (u32)&M->rtd[r][n], (u32)M->data[r][i] + len - 1);
    sync_out(); M->ring[r].tail = le((u32)&M->rtd[r][n]); sync_out();
}
static int reached(int r) { sync_in(); u32 h = le(M->ring[r].head), i = ((h & ~15) - (u32)&M->rtd[r][0]) / sizeof(Td); return h & 1 || i >= NR ? -1 : (int)i; }      // never a place outside the ring
static void gone(const char *why) {
    con_printf("bluetooth: %s\n", why); s_usb = false; s_link = NONE; for (int r = 0; r < 3; r++) M->ring[r].info |= le(1 << 14);
    state(0);
}

// ---- HCI ------------------------------------------------------------------------------
static void hci(u16 op, const void *p, int n) {
    u8 *c = s_cmd[s_cin % 8]; if ((u8)(s_cin - s_cout) == 8) return;
    c[0] = op; c[1] = op >> 8; c[2] = n; memcpy(c + 3, p, n); s_cin++;
}
static void hci_push(void) {
    if (s_cin == s_cout || (s_wait && ticks() - s_sent < 2000 * MS)) return;
    static u32 w[8]; u8 *c = s_cmd[s_cout++ % 8]; memcpy(w, c, 32); put32((u32)M->buf, w, 32); s_wait = true; s_sent = ticks();
    if (control(1, 64, 0x20, 0, 0, 0, c[2] + 3) < 0) gone("adapter does not take commands");
}
static void with_bd(u16 op, const u8 *bd, const void *more, int n) { u8 b[29]; memcpy(b, bd, 6); memcpy(b + 6, more, n); hci(op, b, 6 + n); }
static void seek(void) {                                 // remotes in 1+2 or SYNC mode; the paired ones call by themselves
    static u8 lap = 0x33; u8 b[5] = { lap ^= 0x33, 0x8b, 0x9e, 3, 0 }; hci(0x0401, b, 5); s_linkt = ticks();
}
static void hang_up(void) { u8 b[3] = { s_handle, s_handle >> 8, 0x13 }; hci(0x0406, b, 3); }

// ---- L2CAP ----------------------------------------------------------------------------
static void acl(u16 cid, const u8 *p, int n) {
    int i = s_at[TX], at = reached(TX); if (at < 0 || (i + 1) % NR == at || n > 56) return;
    static u32 w[16]; u8 *b = (u8 *)w; u16 h = s_handle | 0x2000;
    b[0] = h; b[1] = h >> 8; b[2] = n + 4; b[3] = 0; b[4] = n; b[5] = 0; b[6] = cid; b[7] = cid >> 8; memcpy(b + 8, p, n);
    put32((u32)M->data[TX][i], w, n + 8); give(TX, i, n + 8); s_at[TX] = (i + 1) % NR;
}
static void signal(u8 code, u8 id, const u8 *p, int n) { u8 b[32] = { code, id, n, 0 }; memcpy(b + 4, p, n); acl(1, b, n + 4); }
static void open_ch(int c) { u8 b[4] = { c ? 0x13 : 0x11, 0, 0x40 + c, 0 }; s_ch[c].asked = true; signal(2, ++s_id ? s_id : ++s_id, b, 4); }
static void configure(int c) { u8 b[8] = { s_ch[c].to, s_ch[c].to >> 8, 0, 0, 1, 2, 185, 0 }; signal(4, ++s_id ? s_id : ++s_id, b, 8); }

// ---- the remote -----------------------------------------------------------------------
static void report(const u8 *p, int n) { u8 b[24] = { 0xa2 }; memcpy(b + 1, p, n); acl(s_ch[1].to, b, n + 1); }
static void poke(u8 reg, u8 v) { u8 b[22] = { 0x16, 4, 0xa4, 0, reg, 1, v }; report(b, 22); }
static void peek(u8 reg, u8 n) { u8 b[7] = { 0x17, 4, 0xa4, 0, reg, 0, n }; report(b, 7); }
static void step(int s) {
    s_step = s; s_stept = ticks();
    switch (s) {
    case STATUS: { u8 b[2] = { 0x15, 0 }; report(b, 2); break; }
    case UNLOCK1: poke(0xf0, 0x55); break;
    case UNLOCK2: poke(0xfb, 0); break;
    case IDENT: peek(0xfa, 6); break;
    case CALIB: peek(0x20, 16); break;
    case PLAY: { u8 b[3] = { 0x12, 4, s_kind == 2 ? 0x34 : 0x32 }; report(b, 3); break; }       // buttons and 8 bytes of the extension, all the time
    }
}
static void no_nunchuk(void) { state(2); s_step = PLAY; s_heard = s_stept = ticks(); u8 b[3] = { 0x12, 4, 0x30 }; report(b, 3); }
static u8 axis(int i, int v) {                            // to -127 .. 127
    int m = s_mid[i], d = v - m, r = d < 0 ? m - s_lo[i] : s_hi[i] - m; d = d * 127 / r; return d > 127 ? 127 : d < -127 ? -127 : d;
}
#if PADS
static void pads(const u8 *e) {                           // what the extension says -> buttons and both sticks
    int v[4]; u32 b, s = 0;
    if (s_kind == 2) {
        b = (e[8] << 8 | e[9] | (e[10] & 3) << 16) ^ 0x3ffff;
        static s16 mid[4]; static const u8 at[4] = { 0, 4, 2, 6 };                            // left x, left y, right x, right y; 1000 to 3000
        for (int i = 0; i < 4; i++) { int w = e[at[i]] | e[at[i] + 1] << 8; if (!s_rest) mid[i] = w > 1700 && w < 2400 ? w : 2048; v[i] = (w - mid[i]) * 127 / 900; }
        s_rest = true;
    } else {
        b = (e[4] << 8 | e[5]) ^ 0xffff;
        v[0] = (e[0] & 63) << 2; v[1] = (e[1] & 63) << 2; v[2] = ((e[0] >> 6) << 3 | (e[1] >> 6) << 1 | e[2] >> 7) << 3; v[3] = (e[2] & 31) << 3;
        for (int i = 0; i < 4; i++) v[i] = (s8)axis(i, v[i]);
    }
    for (int i = 0; i < 4; i++) s = s << 8 | (u8)(v[i] > 127 ? 127 : v[i] < -127 ? -127 : v[i]);
    PAD->pad = b & ~0x100; PAD->sticks = s;
}
#endif
static void heard(const u8 *p, int n) {                   // a1, number of the report, content
    if (n < 4 || p[0] != 0xa1) return;
    s_heard = ticks(); u32 b = (p[2] & 0x1f) << 8 | (p[3] & 0x9f);
    switch (p[1]) {
    case 0x20: if (n < 8) return;
        PAD->battery = p[7] ? p[7] : 1; if (p[4] & 2 || (PADS && s_cls == 0x508)) { s_try = 0; step(UNLOCK1); } else { con_printf("remote: no Nunchuk\n"); no_nunchuk(); } break;
    case 0x22: if (n < 6) return;
        if (p[4] == 0x16 && s_step == UNLOCK1) step(UNLOCK2); else if (p[4] == 0x16 && s_step == UNLOCK2) step(IDENT); break;
    case 0x21: {
        const u8 *d = p + 7; if (n < 7 + (p[4] >> 4) + 1 || p[4] & 15) return;       // refused: the next try comes by itself
        if (s_step == IDENT) {
            s_kind = 0; s_rest = false;
#if PADS
            if (d[2] == 0xa4 && d[3] == 0x20 && d[4] == 1 && (d[5] == 1 || d[5] == 0x20)) { s_kind = d[5] == 1 ? 1 : 2; if (s_kind == 1) step(CALIB); else { con_printf("remote: Wii U Pro Controller ready\n"); step(PLAY); PAD->in = 0; PAD->kind = 2; state(3); } break; }
#endif
            if (d[2] != 0xa4 || d[3] != 0x20 || d[4] || d[5]) { con_printf("remote: what is plugged in is no Nunchuk (%02x%02x %02x%02x)\n", d[2], d[3], d[4], d[5]); no_nunchuk(); } else step(CALIB);
        } else if (s_step == CALIB) {
#if PADS
            if (s_kind == 1) {                               // most, least, middle of each axis, in steps of 4 (left) or 8 (right) of what they send
                for (int i = 0; i < 4; i++) { const u8 *c = d + 3 * i; bool ok = c[0] > c[2] + 40 && c[2] > c[1] + 40; s_hi[i] = ok ? c[0] : 224; s_lo[i] = ok ? c[1] : 32; s_mid[i] = ok ? c[2] : 128; }
                con_printf("remote: Classic Controller ready\n"); step(PLAY); PAD->kind = 1; state(3); break;
            }
#endif
            for (int i = 0; i < 2; i++) { const u8 *c = d + 8 + 3 * i; bool ok = c[0] > c[2] + 20 && c[2] > c[1] + 20; s_hi[i] = ok ? c[0] : 224; s_lo[i] = ok ? c[1] : 32; s_mid[i] = ok ? c[2] : 128; }
            con_printf("remote: Nunchuk ready\n"); step(PLAY); state(3);
        } break; }
    case 0x30: if (PAD->state == 2) { PAD->in = b << 16; sync_out(); } break;
#if PADS
    case 0x34: if (n < 15 || PAD->state != 3 || s_kind != 2) return; pads(p + 4); sync_out(); break;
#endif
    case 0x32: if (n < 10 || PAD->state != 3) return;
#if PADS
        if (s_kind == 1) { pads(p + 4); PAD->in = b << 16; sync_out(); break; }
#endif
        b |= (p[9] & 1 ? 0 : 0x2000) | (p[9] & 2 ? 0 : 0x4000);
        PAD->in = b << 16 | axis(0, p[4]) << 8 | axis(1, p[5]); sync_out(); break;
    }
}
static void channels(void) {
    if (s_ch[0].conf == 3 && !s_ch[1].to && !s_ch[1].asked && s_mine) open_ch(1);
    if (s_ch[0].conf == 3 && s_ch[1].conf == 3 && !PAD->battery) {
        con_printf("remote: connected\n"); PAD->battery = 1; state(2); u8 b[2] = { 0x11, 0x10 }; report(b, 2); s_heard = ticks(); s_try = 0; step(STATUS);
    }
}
static void signals(const u8 *p, int n) {
    while (n >= 4) {
        int len = p[2] | p[3] << 8; const u8 *d = p + 4; if (len > n - 4) return;
        u16 a = d[0] | d[1] << 8, b = d[2] | d[3] << 8; int c;
        switch (p[0]) {
        case 2: { c = a == 0x11 ? 0 : a == 0x13 ? 1 : -1; u8 r[8] = { c < 0 ? 0 : 0x40 + c, 0, b, b >> 8, c < 0 ? 2 : 0, 0, 0, 0 };
            signal(3, p[1], r, 8); if (c >= 0) { s_ch[c].to = b; s_ch[c].conf = 0; configure(c); } break; }
        case 3: c = b - 0x40; if (c != 0 && c != 1) break;
            if (d[4] == 1) break;                       // not yet
            if (d[4]) { con_printf("remote: refuses channel %d (%d)\n", c, d[4]); hang_up(); break; }
            s_ch[c].to = a; configure(c); break;
        case 4: { c = a - 0x40; if (c != 0 && c != 1) break; u8 r[6] = { s_ch[c].to, s_ch[c].to >> 8 }; signal(5, p[1], r, 6); s_ch[c].conf |= 2; break; }
        case 5: c = a - 0x40; if (c != 0 && c != 1) break; if (d[4] | d[5]) configure(c); else s_ch[c].conf |= 1; break;
        case 6: signal(7, p[1], d, 4); hang_up(); break;
        case 8: signal(9, p[1], d, len < 28 ? len : 28); break;
        case 10: { u8 r[4] = { d[0], d[1], 1, 0 }; signal(11, p[1], r, 4); break; }
        }
        p += 4 + len; n -= 4 + len;
    }
    channels();
}
static void event(const u8 *e, int n) {
    const u8 *d = e + 2; if (DEBUG > 1) con_printf("bt event %02x %02x %02x %02x %02x\n", e[0], d[0], d[1], d[2], d[3]);
    switch (e[0]) {
    case 0x02: {                                        // found one
        u32 k = d[0], cls; if (!k || s_link != NONE) break; const u8 *c = d + 1 + 6 * k + 3 * k, *o = d + 1 + 12 * k;       // first of the list
        cls = c[0] | c[1] << 8 | c[2] << 16; if (cls != 0x2504 && cls != 0x508) break;
        con_printf("remote: found, calling it\n"); memcpy(s_bd, d + 1, 6); s_cls = cls; hci(0x0402, 0, 0);
        u8 b[7] = { 0x18, 0xcc, d[1 + 6 * k], 0, o[0], o[1] | 0x80, 1 }; with_bd(0x0405, s_bd, b, 7); s_link = CALLING; s_mine = true; s_linkt = ticks(); break; }
    case 0x04: {                                        // one calls
        u32 cls = d[6] | d[7] << 8 | d[8] << 16;
        if (s_link == LINKED || (cls != 0x2504 && cls != 0x508)) { u8 why = 0x0d; with_bd(0x040a, d, &why, 1); break; }
        con_printf("remote: it calls\n"); memcpy(s_bd, d, 6); s_cls = cls; u8 role = 0; if (s_link == NONE) hci(0x0402, 0, 0); with_bd(0x0409, d, &role, 1); s_link = CALLING; s_mine = false; s_linkt = ticks(); break; }
    case 0x03: if (d[9] != 1) break;
        if (d[0]) { con_printf("remote: no connection (%02x)\n", d[0]); if (s_link == CALLING) s_link = NONE; s_linkt = ticks(); break; }
        con_printf("remote: linked, opening channels\n"); s_handle = (d[1] | d[2] << 8) & 0xfff; s_link = LINKED; s_linkt = ticks(); s_len[1] = 0; memset(s_ch, 0, sizeof s_ch); PAD->battery = 0;
        // First this, then the channels: newer remotes (-TR) turn themselves off when the data channel comes before it.
        s_auth = false; hci(0x0411, d + 1, 2); break;
    case 0x06: if (s_link != LINKED || ((d[1] | d[2] << 8) & 0xfff) != s_handle) break;
        con_printf("remote: %s (%02x)\n", d[0] ? "authentication failed" : "authenticated", d[0]); s_auth = true;
        if (d[0] && s_mine) { s_turn++; hang_up(); break; }                       // another try, with the other PIN
        if (!d[0]) s_turn = 0;
        if (s_mine && !s_ch[0].asked) open_ch(0);
        break;
    case 0xff: if (d[0] == 8) { con_printf("remote: SYNC on the Wii pressed\n"); s_sync = (ticks() + 30000 * MS) | 1; if (s_link == NONE) s_linkt = ticks() - 8000 * MS; } break;      // the button is wired to the adapter
    case 0x05: if (s_link == LINKED && ((d[1] | d[2] << 8) & 0xfff) == s_handle) { con_printf("remote: gone (%02x)\n", d[3]); s_link = NONE; s_linkt = ticks() - (s_turn & 1 ? 7000 * MS : 0); state(1); } break;
    case 0x0e: s_wait = !d[0]; { u16 op = d[1] | d[2] << 8;
        if (op == 0x1009 && !d[3]) memcpy(s_me, d + 4, 6);
        if (op == 0x0c1a) { con_printf("bluetooth: ready\n"); state(1); s_linkt = ticks() - 5000 * MS; }
        if (op == 0x0c0d) { con_printf("remote: %s\n", s_haskey ? "known, sent its key" : s_mine ? "pairing" : "not paired with this Wii, press 1 and 2"); if (s_haskey) with_bd(0x040b, s_bd, s_key, 16); else with_bd(0x040c, s_bd, 0, 0); } } break;
    case 0x0f: s_wait = !d[1]; if (d[0] && (d[2] | d[3] << 8) == 0x0411 && s_link == LINKED) { s_auth = true; if (s_mine && !s_ch[0].asked) open_ch(0); }
        if (d[0] && (d[2] | d[3] << 8) == 0x0405) { s_link = NONE; s_linkt = ticks(); } break;
    case 0x15: for (int i = 0; i < d[0] && 3 + 22 * (i + 1) <= n; i++) if (!memcmp(d + 1 + 6 * i, s_bd, 6)) { memcpy(s_key, d + 1 + 6 * d[0] + 16 * i, 16); s_haskey = true; } break;
    // Paired with 1 and 2 (for now): the PIN is the remote's address. With SYNC (for good), which the Pro Controller always
    // is: the adapter's, and the key is kept in the adapter, where the Wii's own software looks for it too. Which of the two
    // is not always known, so that a failed try is followed by one with the other.
    case 0x16: { bool sync = (s_sync && (int)(s_sync - ticks()) > 0) || (PADS && s_cls == 0x508);
        s_own = s_mine && sync == (s_turn & 1); u8 b[17] = { 6 }; memcpy(b + 1, s_own ? d : s_me, 6); with_bd(0x040d, d, b, 17); break; }
    case 0x18: if (!s_own && !memcmp(d, s_bd, 6)) { u8 b[23] = { 1 }; memcpy(b + 1, d, 22); hci(0x0c11, b, 23); con_printf("remote: paired with this Wii\n"); } break;
    case 0x17: { s_haskey = false; u8 all = 1; memcpy(s_bd, d, 6); with_bd(0x0c0d, d, &all, 1); break; }       // the keys of paired remotes are kept in the adapter
    }
    (void)n;
}
static void take(int q, const u8 *p, int n) {             // packets of USB -> packets of Bluetooth, by the length these give
    u8 *b = (u8 *)s_rx[q]; int h = q ? 4 : 2;
    if (s_len[q] + n > (int)sizeof s_rx[q]) { s_len[q] = 0; return; }
    memcpy(b + s_len[q], p, n); s_len[q] += n; if (s_len[q] < h) return;
    int want = h + (q ? b[2] | b[3] << 8 : b[1]); if (s_len[q] < want) return;
    s_len[q] = 0;
    if (!q) { event(b, want); return; }
    if (s_link != LINKED || ((b[0] | b[1] << 8) & 0xfff) != s_handle || want < 8) return;
    int len = b[4] | b[5] << 8, cid = b[6] | b[7] << 8; if (len > want - 8) return;
    if (cid == 1) signals(b + 8, len); else if (cid == 0x41) heard(b + 8, len);
}

// ---- from outside -----------------------------------------------------------------------
static bool adapter(int p) {
    u32 r = PORTS + 4 * p; static u32 d[16]; u8 *b = (u8 *)d;
    write32(r, 0x10); for (u32 t = ticks(); !(read32(r) & 0x100000);) if (ticks() - t > 300 * MS) return fail("port does not reset", read32(r));
    write32(r, 0x1f0000); udelay(15000);
    if (!(read32(r) & 2) || read32(r) & 0x200) return fail("port not enabled", read32(r));
    if (control(0, 8, 0x80, 6, 0x100, 0, 8) != 8) return fail("adapter: no answer", le(M->ctl.head));
    get32(d, (u32)M->buf, 8); u32 m = b[7];
    if (control(0, m, 0, 5, 1, 0, 0) < 0) return fail("adapter: no address", le(M->ctl.head));
    udelay(5000);
    if (control(1, m, 0x80, 6, 0x100, 0, 18) != 18) return fail("adapter: no description", le(M->ctl.head));
    get32(d, (u32)M->buf, 18);
    if (b[4] != 0xe0) { con_printf("bluetooth: %02x%02x:%02x%02x is no adapter\n", b[9], b[8], b[11], b[10]); return false; }
    if (control(1, m, 0, 9, 1, 0, 0) < 0) return fail("adapter: cannot be configured", 0);
    static const u32 ep[3] = { 2 << 11 | 1 << 7 | 1, 2 << 11 | 2 << 7 | 1, 1 << 11 | 2 << 7 | 1 };
    for (int q = 0; q < 3; q++) {
        M->ring[q].head = M->ring[q].tail = le((u32)&M->rtd[q][0]); s_at[q] = 0; sync_out();
        if (q != TX) for (int i = 0; i < NR - 1; i++) give(q, i, mps(q));
        M->ring[q].info = le(mps(q) << 16 | ep[q]); sync_out();
    }
    s_usb = true; s_port = p; s_link = NONE; s_len[0] = s_len[1] = 0; s_cin = s_cout = 0; s_wait = false; s_since = ticks();
    con_printf("bluetooth: adapter on port %d\n", p);
    static const u8 often[4] = { 0, 4, 0x80, 0 }, cls[3] = { 4, 2, 0x40 }, scan = 2, one = 1, old = 0;
    hci(0x0c03, 0, 0); hci(0x1009, 0, 0); hci(0x0c24, cls, 3); hci(0x0c45, &old, 1); hci(0x0c1c, often, 4); hci(0x0c47, &one, 1); hci(0x0c1a, &scan, 1);
    return true;
}
void bt_poll(void) {
    static u32 t0; u32 t = ticks(); if (t - t0 < MS) return; t0 = t;
    if (!s_usb) return;
    if (!(read32(PORTS + 4 * s_port) & 1)) { gone("adapter gone"); return; }
    for (int q = 0; q < 2; q++) {
        if (q && s_link == CALLING) break;               // the first data can overtake the news that there is a connection
        int at = reached(q); if (at < 0) { gone("adapter stopped answering"); return; }
        if (s_at[q] != at) ahb_flush_all();                  // what came with them may still be on its way to memory
        for (int i = s_at[q]; i != at; i = (i + 1) % NR) {
            static u32 w[16]; u32 end = le(M->rtd[q][i].at), n = end ? end - (u32)M->data[q][i] : mps(q); if (n > mps(q)) n = 0;
            get32(w, (u32)M->data[q][i], n); give(q, (i + NR - 1) % NR, mps(q)); s_at[q] = (i + 1) % NR;
            take(q, (u8 *)w, n); if (!s_usb) return;
        }
    }
    if (reached(TX) < 0) { gone("adapter takes no data"); return; }
    hci_push(); if (!s_usb) return;
    if (!PAD->state) { if (t - s_since > 8000 * MS) gone("adapter does not start"); return; }
    t = ticks(); u32 w = t - s_linkt;                                             // now: the events above may have set these
    if (s_link == NONE && w > 8000 * MS) seek();                                      // looks for 3.8 s, then leaves it alone for as long
    if (s_link == CALLING && w > 12000 * MS) { s_link = NONE; s_linkt = t; }
    if (s_link == LINKED && PAD->battery == 0) {
        if (s_mine && !s_ch[0].asked && w > 5000 * MS) open_ch(0);
        if (!s_mine && !s_ch[0].to && !s_ch[0].asked && w > (s_auth ? 1500 : 5000) * MS) { s_mine = true; open_ch(0); }       // it called, but opens nothing
        if (w > 10000 * MS) { con_printf("remote: does not finish connecting\n"); hang_up(); s_linkt = t; }
    }
    if (s_link == LINKED && PAD->battery) {
        if (s_step != PLAY && t - s_stept > 250 * MS) {
            if (++s_try < 12) { if (s_step == STATUS) step(STATUS); else step(UNLOCK1); } else { con_printf("remote: Nunchuk does not answer\n"); no_nunchuk(); }
        }
        if (s_step == PLAY && t - s_heard > 1000 * MS && t - s_stept > 1000 * MS) { if (t - s_heard > 6000 * MS) { hang_up(); s_heard = t; } else step(STATUS); }
    }
    write32(INTSTAT, 0xffffffff);
}
void bt_plug(void) {                                      // may take a tenth of a second when there is something new
    static u32 t0, every, tries, none, took; u32 t = ticks();
    if (s_usb || t - t0 < (every ? every : 300 * MS) + 4 * took) return;          // what Broadway asks for goes first: after a long try a longer break
    bool any = false; took = 0;
    for (int p = 0; p < 2; p++) {
        u32 v = read32(PORTS + 4 * p); if (v & 0x1f0000) write32(PORTS + 4 * p, v & 0x1f0000);
        if (!(v & 1)) continue;
        any = true; if (adapter(p)) { tries = none = every = 0; t0 = ticks(); return; }
        bt_init();                                                             // in case the controller got stuck
    }
    if (!any && ++none % 4) { t0 = ticks(); return; }
    if (!any) con_printf("bluetooth: nothing there (%08x %08x, %08x)\n", read32(PORTS), read32(PORTS + 4), read32(CONTROL));
    // Again from the start: the port goes back to the USB 2.0 controller and over once more, which the adapter sees as a new
    // connection. At first often, then every 3 s, as this holds up the disk for a moment.
    if (!any || ++tries % 2 == 0) { usb_inner(any || none % 8 == 0); bt_init(); if (++tries > 12 || none > 24) every = 3000 * MS; }
    t0 = ticks(); took = t0 - t;
}
void bt_init(void) {
    zero32(OHCI_MEM, 0xf00); s_usb = false; state(0);
    write32(CTL, read32(CTL) | 0xe1800);
    write32(INTOFF, 0xffffffff); write32(CONTROL, 0); write32(CMDSTAT, 1);
    for (u32 t = ticks(); read32(CMDSTAT) & 1;) if (ticks() - t > 10 * MS) return;
    for (int q = 0; q < 3; q++) { M->ring[q].info = le(1 << 14); M->ring[q].next = q < 2 ? le((u32)&M->ring[q + 1]) : 0; }
    for (int i = 0; i < 32; i++) M->hcca[i] = le((u32)&M->ring[0]);                       // every millisecond
    sync_out();
    write32(HCCA, OHCI_MEM); write32(CTLHEAD, 0); write32(CTLCUR, 0); write32(BULKHEAD, 0);
    write32(FMINT, 0x27782edf | (~read32(FMINT) & 0x80000000)); write32(PERSTART, 0x2a2f);
    write32(CONTROL, RUN | PLE);                                                          // within 2 ms of the reset
    write32(RHA, (read32(RHA) | 0x200) & ~0x100); write32(RHSTAT, 0x10000); udelay(20000);
}
bool bt_there(u32 ms) { for (u32 t = ticks();; udelay(5000)) { if ((read32(PORTS) | read32(PORTS + 4)) & 1) return true; if (ticks() - t > ms * MS) return false; } }
void bt_off(void) {                                       // so that the remote does not stay on after the Wii has gone
    if (!s_usb || s_link != LINKED) return;
    s_cin = s_cout; hang_up(); s_wait = false; hci_push(); for (u32 t = ticks(); ticks() - t < 300 * MS && s_usb && s_link == LINKED;) bt_poll();
}

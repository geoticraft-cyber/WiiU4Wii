// SD card driver for the Hollywood SD host controller.
// 32-bit register access only, one short delay after each write (the block
// needs it), polled, multi-block DMA straight to the caller's buffer.
#include "hw.h"

#define R(o) read32(SDHC_REG_BASE + (o))
static void W(u32 o, u32 v) { write32(SDHC_REG_BASE + o, v); udelay(5); }
enum { ADDR = 0, BLK = 4, ARG = 8, CMD = 0xc, RESP = 0x10, PRES = 0x24, HOST = 0x28, CLK = 0x2c, STAT = 0x30, STEN = 0x34, SGEN = 0x38, CAPS = 0x40 };
enum { RNONE = 0, R136 = 9, R1 = 0x1a, R1B = 0x1b, R3 = 2, DATA = 0x20 };      // command-register flags
enum { S_CMD = 1, S_XFER = 2, S_DMA = 8, S_ERR = 0x8000 };
enum { M_DMA = 1, M_COUNT = 2, M_STOP = 4, M_READ = 16, M_MULTI = 32 };

Disk g_sd;
static u32 s_rca; static bool s_blockaddr;

static bool wait_reg(u32 off, u32 mask, u32 want, u32 ms) {
    for (u32 t = ticks(); ticks() - t < ms * MS;) if ((R(off) & mask) == want) return true;
    return (R(off) & mask) == want;
}
static void recover(void) {                              // reset command and data lines
    W(CLK, R(CLK) | 6u << 24); wait_reg(CLK, 6u << 24, 0, 50); W(STAT, 0xffffffff);
}
static bool cmd(u32 idx, u32 arg, u32 flags, u32 mode) {
    if (!wait_reg(PRES, flags & DATA || (flags & 3) == 3 ? 3 : 1, 0, 100)) { recover(); return false; }
    W(STAT, 0xffffffff); W(ARG, arg); W(CMD, (idx << 8 | flags) << 16 | mode);
    for (u32 t = ticks(); ticks() - t < 200 * MS;) {
        u32 s = R(STAT);
        if (s & S_ERR) { recover(); return false; }
        if (s & S_CMD) return true;
    }
    recover(); return false;
}
static bool acmd(u32 idx, u32 arg, u32 flags) { return cmd(55, s_rca, R1, 0) && cmd(idx, arg, flags, 0); }
static void clock(u32 khz) {
    u32 base = (R(CAPS) >> 8 & 63) * 1000, div = 0;
    if (!base) base = 48000;
    while (base / (div ? div * 2 : 1) > khz && div < 128) div = div ? div * 2 : 1;
    W(CLK, 14 << 16); W(CLK, 14 << 16 | div << 8 | 1);
    wait_reg(CLK, 2, 2, 50);
    W(CLK, 14 << 16 | div << 8 | 5);
}
static int transfer(u32 lba, u32 n, u32 phys, bool read) {
    while (n) {
        u32 k = n > 512 ? 512 : n; bool ok = false;
        for (int try = 0; try < 4 && !ok; try++) {
            u32 left = k * 512, at = phys;
            _drain(); ahb_flush_from(AHB_1); ahb_flush_to(AHB_SDHC);
            W(ADDR, at); W(BLK, k << 16 | 7 << 12 | 512);
            if (!cmd(read ? 18 : 25, s_blockaddr ? lba : lba * 512, R1 | DATA, M_DMA | M_COUNT | M_MULTI | M_STOP | (read ? M_READ : 0))) goto failed;
            for (u32 t = ticks();;) {
                u32 s = R(STAT);
                if (s & S_ERR) break;
                if (s & S_XFER) { ok = true; break; }
                if (s & S_DMA) {                         // paused at a 512 KB boundary
                    W(STAT, S_DMA); at = (at + 0x80000) & ~0x7ffff; W(ADDR, at); t = ticks();
                }
                if (ticks() - t > 1000 * MS) break;
            }
            (void)left;
            ahb_flush_from(AHB_SDHC); ahb_flush_to(AHB_STARLET);
        failed:
            if (!ok) { con_printf("sd: %s %u+%u failed (%08x), retry %d\n", read ? "read" : "write", lba, k, R(STAT), try); recover(); cmd(12, 0, R1B, 0); wait_reg(PRES, 3, 0, 500); }
        }
        if (!ok) return -5;
        lba += k; n -= k; phys += k * 512;
    }
    return 0;
}
static int sd_read(u32 lba, u32 n, u32 p)  { return transfer(lba, n, p, true); }
static int sd_write(u32 lba, u32 n, u32 p) { return transfer(lba, n, p, false); }

bool sd_init(void) {
    g_sd = (Disk){ "sd", 0, sd_read, sd_write }; s_rca = 0;
    W(CLK, 1u << 24);
    if (!wait_reg(CLK, 1u << 24, 0, 100)) return false;
    W(STEN, 0xffffffff & ~(0x100)); W(SGEN, 0);
    if (!(R(PRES) & 1 << 16)) { con_printf("sd: no card\n"); return false; }
    W(HOST, 0xe << 8); W(HOST, 0xf << 8); udelay(10000);  // 3.3 V, on
    if (!(R(HOST) & 0x100)) return false;
    clock(400); udelay(2000);
    if (!cmd(0, 0, RNONE, 0)) return false;
    bool v2 = cmd(8, 0x1aa, R1, 0) && (R(RESP) & 0xfff) == 0x1aa;
    u32 ocr = 0;
    for (u32 t = ticks(); ticks() - t < 1500 * MS; udelay(10000))
        if (acmd(41, 0x00300000 | (v2 ? 1u << 30 : 0), R3) && (ocr = R(RESP)) >> 31) break;
    if (!(ocr >> 31)) { con_printf("sd: card did not power up\n"); return false; }
    s_blockaddr = ocr >> 30 & 1;
    if (!cmd(2, 0, R136, 0) || !cmd(3, 0, R1, 0)) return false;
    s_rca = R(RESP) & 0xffff0000;
    if (!cmd(9, s_rca, R136, 0)) return false;
    u32 r1 = R(RESP + 4), r2 = R(RESP + 8), r3 = R(RESP + 12), n;   // CSD without its CRC byte
    if (r3 >> 22 & 3) n = ((r1 >> 8 & 0x3fffff) + 1) * 1024;        // CSD bits 48..69
    else { u32 cs = (r2 & 3) << 10 | r1 >> 22, m = r1 >> 7 & 7, bl = r2 >> 8 & 15; n = (cs + 1) << (m + 2 + bl - 9); }
    if (!cmd(7, s_rca, R1B, 0) || !wait_reg(PRES, 3, 0, 500)) return false;
    if (acmd(6, 2, R1)) W(HOST, R(HOST) | 2);                     // 4-bit bus
    clock(25000);
    if (!s_blockaddr && !cmd(16, 512, R1, 0)) return false;
    g_sd.sectors = n;
    con_printf("sd: %u MB, %s\n", n >> 11, s_blockaddr ? "SDHC" : "SD");
    return true;
}

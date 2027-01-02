// Finds /bootmii/ppcboot.elf on a FAT16/FAT32/exFAT volume, loads it, starts Broadway.
#include "hw.h"
#include "elf.h"
#include "../source/mailbox.h"

static u8 s_sec[512], s_fat[512];
static u32 s_fatlba, s_data, s_root, s_rootc, s_rootn, s_spc, s_fatsec; static bool s_32, s_ex, s_run;       // exFAT; the file found last lies in one piece and has no chain
static Disk *D;
#define LE16(p) ((p)[0] | (p)[1] << 8)
#define LE32(p) (LE16(p) | (u32)LE16((p) + 2) << 16)

static bool sector(u32 lba, u8 *b) {                    // by way of the DMA area, which every bus master can reach
    if (D->read(lba, 1, DMA_BASE + 0x1000)) return false;
    memcpy(b, (void *)(DMA_BASE + 0x1000), 512); return true;
}
static u32 next(u32 c) {
    if (s_run) return c + 1;
    u32 o = c * (s_32 ? 4 : 2), l = s_fatlba + o / 512;
    if (l != s_fatsec) { if (!sector(l, s_fat)) return 0xfffffff; s_fatsec = l; }
    u8 *p = s_fat + o % 512; u32 n = s_ex ? (LE32(p) >= 0xfffffff7u ? 0xfffffff : LE32(p)) : s_32 ? LE32(p) & 0xfffffff : (u32)LE16(p);
    return n >= (s_32 ? 0xffffff7u : 0xfff7u) ? 0 : n;
}
static bool mount(void) {
    u32 base = 0; s_fatsec = 0; s_ex = s_run = false;
    if (!sector(0, s_sec) || s_sec[510] != 0x55) return false;
    if (memcmp(s_sec + 54, "FAT", 3) && memcmp(s_sec + 82, "FAT", 3) && memcmp(s_sec + 3, "EXFAT", 5)) { base = LE32(s_sec + 454); if (!sector(base, s_sec) || s_sec[510] != 0x55) return false; }
    if (!memcmp(s_sec + 3, "EXFAT", 5)) {
        if (s_sec[108] != 9 || s_sec[109] > 16) return false;
        s_ex = s_32 = true; s_spc = 1u << s_sec[109]; s_rootn = 0; s_rootc = LE32(s_sec + 96);
        s_fatlba = base + LE32(s_sec + 80); s_data = s_root = base + LE32(s_sec + 88); return true;
    }
    if (LE16(s_sec + 11) != 512 || !(s_spc = s_sec[13])) return false;
    u32 fs = LE16(s_sec + 22); s_32 = !fs; if (s_32) fs = LE32(s_sec + 36); s_rootc = LE32(s_sec + 44);
    s_rootn = LE16(s_sec + 17) / 16;
    s_fatlba = base + LE16(s_sec + 14); s_root = s_fatlba + fs * s_sec[16]; s_data = s_root + s_rootn;
    return true;
}
static u8 up(u8 c) { return c >= 'a' && c <= 'z' ? c - 32 : c; }
static bool find(u32 dir, const char *name, u32 *clus, u32 *size) {   // dir 0 = root; name in capitals
    char dos[11]; for (int i = 0; i < 11; i++) dos[i] = ' ';
    int nl = 0; for (int k = 0; name[nl]; nl++) if (name[nl] == '.') k = 8; else dos[k++] = name[nl];
    if (!dir) { s_run = false; if (s_32) dir = s_rootc; }
    u32 fc = 0, fs = 0; int at = -1; bool one = false;                       // exFAT: a file is a set of entries
    for (u32 c = dir;; ) {
        u32 l = c ? s_data + (c - 2) * s_spc : s_root, n = c ? s_spc : s_rootn;
        for (u32 i = 0; i < n; i++) {
            if (!sector(l + i, s_sec)) return false;
            for (u8 *e = s_sec; e < s_sec + 512; e += 32) {
                if (!e[0]) return false;
                if (!s_ex) {
                    if (e[11] & 8 || memcmp(e, dos, 11)) continue;
                    *clus = (u32)LE16(e + 20) << 16 | LE16(e + 26); *size = LE32(e + 28); return true;
                }
                if (e[0] == 0x85) at = -1;
                else if (e[0] == 0xc0) { at = e[3] == nl && !LE32(e + 28) ? 0 : -1; one = e[1] & 2; fc = LE32(e + 20); fs = LE32(e + 24); }
                else if (e[0] == 0xc1 && at >= 0) {
                    for (int k = 2; k < 32 && at < nl; k += 2, at++) if (e[k + 1] || up(e[k]) != name[at]) { at = -1; break; }
                    if (at == nl) { *clus = fc; *size = fs; s_run = one; return true; }
                }
            }
        }
        if (!c || !(c = next(c))) return false;
    }
}
// Reads [off, off+len) of a file to physical memory, merging adjacent clusters.
static bool load(u32 c, u32 off, u32 len, u32 dst) {
    u32 cb = s_spc * 512;
    for (; off >= cb; off -= cb) if (!(c = next(c))) return false;
    while (len) {
        u32 l = s_data + (c - 2) * s_spc + off / 512, in = off % 512;
        if (in || len < 512 || dst & 31) {
            if (!sector(l, s_sec)) return false;
            u32 k = 512 - in; if (k > len) k = len;
            memcpy((void *)dst, s_sec + in, k); off += k; dst += k; len -= k;
        } else {
            u32 run = cb - off, first = c, n;
            while (run < len && (n = next(c)) == c + 1) c = n, run += cb;
            u32 k = (run < len ? run : len) & ~511;
            dc_flushrange((void *)dst, k); if (D->read(l, k / 512, dst)) return false; dc_invalidaterange((void *)dst, k);
            dst += k; len -= k; off = off + k - (c - first) * cb;
        }
        if (len && off >= cb) { off -= cb; if (!(c = next(c))) return false; }
    }
    return true;
}
void ppc_hold(void) {
    clear32(HW_RESETS, 0x30); udelay(100); set32(HW_RESETS, 0x20); udelay(100);
    write32(HW_IPC_ARMCTRL, 6);                         // drop whatever the last program left in the mailbox
}
static u32 s_entry;
void boot_start(void) {
    const u32 entry = s_entry;
    const u32 code[6] = { 0x3c600000 | entry >> 16, 0x60630000 | (entry & 0xffff), 0x7c7a03a6, 0x38600000, 0x7c7b03a6, 0x4c000064 };
    set32(HW_EXICTRL, EXICTRL_ENABLE_EXI);                 // boot words live in the EXI block
    for (int i = 0; i < 16; i++) write32(EXI_BOOT_BASE + 4 * i, i < 6 ? code[i] : 0);
    set32(HW_DIFLAGS, DIFLAGS_BOOT_CODE);
    set32(HW_AHBPROT, 0xffffffff);
    clear32(HW_EXICTRL, EXICTRL_ENABLE_EXI);
    write32(HW_PPCIRQMASK, 1 << 30);                       // let the mailbox interrupt Broadway
    clear32(HW_RESETS, 0x30); udelay(100); set32(HW_RESETS, 0x20); udelay(100); set32(HW_RESETS, 0x10);
    udelay(100000);
    set32(HW_EXICTRL, EXICTRL_ENABLE_EXI);
}
bool has_wiiu(Disk *d) { u32 c, n; D = d; if (!d->sectors) return false;
    if (!sector(0, s_sec)) { con_printf("%s: cannot be read\n", d->name); return false; }
    con_printf("%s: partition type %02x at %u%s\n", d->name, s_sec[450], LE32(s_sec + 454), s_sec[510] != 0x55 ? ", no partition table" : s_sec[450] == 0xee ? ": GPT, has to be MBR" : "");
    if (!mount()) { con_printf("%s: neither FAT32 nor exFAT\n", d->name); return false; }
    bool w = find(0, "WIIU", &c, &n); con_printf("%s: %s, folder /wiiu %s\n", d->name, s_ex ? "exFAT" : "FAT", w ? "is there" : "is missing"); return w; }
// ---- the same program once more (mailbox.h) ----
static u32 k_lo, k_end, k_sum, k_entry; static Again k;
static u32 sum_mem(u32 a, u32 end) { u32 s = 0; for (; a < end; a += 4) s = (s << 1 | s >> 31) + *(u32 *)a; return s; }
static void keep_image(u32 lo, u32 end, u32 entry) {       // after loading, while Broadway is held
    static const u32 m[3] = AGAIN_MAGIC; k_entry = 0;
    for (u32 a = lo & ~3; a + sizeof(Again) <= end; a += 4) if (*(u32 *)a == m[0] && ((u32 *)a)[1] == m[1] && ((u32 *)a)[2] == m[2]) {
        k = *(Again *)a; k.from &= 0x3fffffe0; k.to &= 0x3fffffff; k.keep &= 0x3fffffff; u32 n = k.to - k.from;
        if (k.from <= lo || k.to > end || k.from > k.to || n > k.room || k.keep < lo || k.keep + k.room > k.from) return;
        memcpy((void *)k.keep, (void *)k.from, n); k_lo = lo & ~3; k_end = end; k_sum = sum_mem(k_lo, k.from); k_entry = entry; return;
    }
}
int boot_again(void) {
    if (!k_entry) return -1;
    ppc_hold(); dc_invalidaterange((void *)(k_lo & ~31), k_end - (k_lo & ~31));
    if (sum_mem(k_lo, k.from) != k_sum) { con_printf("boot: the program in memory is damaged\n"); k_entry = 0; return -2; }
    memcpy((void *)k.from, (void *)k.keep, k.to - k.from); memset((void *)k.to, 0, k_end - k.to);
    write32(0xF8, g_bus); dc_flushall(); s_entry = k_entry;
    con_printf("boot: once more from memory\n"); return 0;
}
int boot_ram(void) {
    volatile u32 *h = (u32 *)(RAM_ELF - 32); dc_invalidaterange((void *)h, 32);
    u32 size = h[1], sum = 0; if (h[0] != RAM_MAGIC || size > 0x200000) return -1;
    dc_invalidaterange((void *)RAM_ELF, size);
    for (u32 i = 0; i < size / 4; i++) sum += ((u32 *)RAM_ELF)[i];
    h[0] = 0; dc_flushrange((void *)h, 32);
    if (sum != h[2]) { con_printf("boot: damaged in memory\n"); return -2; }
    Elf32_Ehdr *e = (Elf32_Ehdr *)RAM_ELF; Elf32_Phdr *p = (Elf32_Phdr *)(RAM_ELF + e->e_phoff);
    if (memcmp(e->e_ident, "\x7f" "ELF\1\2", 6)) return -4;
    ppc_hold(); u32 lo = ~0u, top = 0;
    for (int i = 0; i < e->e_phnum; i++, p++) {
        if (p->p_type != PT_LOAD) continue;
        u32 at = (u32)p->p_paddr & 0x3fffffff; if (at + p->p_memsz > 0x01800000) return -6;
        if (at < lo) { lo = at; } if (at + p->p_memsz > top) { top = at + p->p_memsz; }
        memcpy((void *)at, (void *)(RAM_ELF + p->p_offset), p->p_filesz);
        memset((void *)(at + p->p_filesz), 0, p->p_memsz - p->p_filesz);
    }
    keep_image(lo, top, e->e_entry & 0x3fffffff);
    write32(0xF8, g_bus); dc_flushall(); s_entry = e->e_entry & 0x3fffffff;
    con_printf("boot: ppcboot.elf from memory\n"); return 0;
}
int boot_load(Disk *d) {
    static union { Elf32_Ehdr h; Elf32_Phdr p[16]; } __attribute__((aligned(32))) b;
    u32 c, n; D = d;
    if (!d->sectors) return -1;
    if (!mount()) return -2;
    if (!find(0, "BOOTMII", &c, &n) || !find(c, "PPCBOOT.ELF", &c, &n)) return -3;
    if (!load(c, 0, sizeof b.h, (u32)&b) || memcmp(b.h.e_ident, "\x7f" "ELF\1\2", 6) || b.h.e_phnum > 16) return -4;
    u32 entry = b.h.e_entry & 0x3fffffff, phoff = b.h.e_phoff; int ph = b.h.e_phnum;
    if (!load(c, phoff, ph * sizeof(Elf32_Phdr), (u32)&b)) return -5;
    ppc_hold(); u32 lo = ~0u, top = 0;
    for (int i = 0; i < ph; i++) {
        if (b.p[i].p_type != PT_LOAD) continue;
        u32 at = (u32)b.p[i].p_paddr & 0x3fffffff, end = at + b.p[i].p_memsz;
        if (!((end >= at && end <= 0x01800000) || (at >= 0x10000000 && end <= DMA_BASE))) return -6;
        if (end <= 0x01800000) { if (at < lo) lo = at; if (end > top) top = end; }
        if (b.p[i].p_filesz && !load(c, b.p[i].p_offset, b.p[i].p_filesz, at)) return -7;
        memset((void *)(at + b.p[i].p_filesz), 0, b.p[i].p_memsz - b.p[i].p_filesz);
    }
    if (top) keep_image(lo, top, entry);
    write32(0xF8, g_bus);                                    // Broadway cannot tell by itself
    dc_flushall();
    con_printf("boot: %s:/bootmii/ppcboot.elf entry %08x\n", d->name, entry);
    s_entry = entry; return 0;
}

// Lists the runs of sectors that hold /wiiu/swap.bin.
int map_swap(Disk *d, volatile u32 *out, u32 max) {
    u32 c, n, size; D = d;
    if (!mount() || !find(0, "WIIU", &c, &size) || !find(c, "SWAP.BIN", &c, &size)) return -2;
    u32 left = size / 512; int k = 0; if (!c) return -2;
    while (left) {
        u32 a = c, run = s_spc; while (run < left && (n = next(c)) == c + 1) c = n, run += s_spc;
        if (run > left) run = left;
        if ((u32)k == max) return -7;
        out[k * 2] = s_data + (a - 2) * s_spc; out[k * 2 + 1] = run; k++; left -= run;
        if (left && !(c = next(c))) return -5;
    }
    return k;
}

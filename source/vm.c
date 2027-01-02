#include <stdio.h>
#include "vm.h"
#ifdef ARMBOOT
// Three tiers: page frames, a log of packed pages in RAM ("pool"), the swap
// file. The log is cut into 64 KB blocks; a block's number is also its place in
// the swap file. When the pool is full its oldest block is written out in one
// go, unless nothing in it is alive any more. Broadway's page table supplies
// the referenced and changed bits, so a page that was only read is dropped
// without packing it again.
// A thread of its own keeps some frames and pool segments free, so that a fault
// normally waits for nothing but the page it needs. Pages leave together with
// their idle neighbours: what was used together lies together in the swap file,
// and one read brings it back. No lock is held while the disk works.
#include <gccore.h>
#include <string.h>
#include <ogc/cache.h>
#include <ogc/lwp_watchdog.h>
#include <tuxedo/ppc/exception.h>
#include <tuxedo/sync.h>
#include "cpage.h"
#include "starlet_io.h"
#define PG 4096u
#define BLK 65536u
#define NOSEG 0xffff
#ifndef POOL
#define POOL (8u << 20)                                  // with a disk behind it, at most
#endif
void cafe_log(const char *f, ...); void fatal_show(const char *why, void *ctx) __attribute__((noreturn));
#define LOG cafe_log
#ifndef NOPACK
#define NOPACK 0
#endif
extern void vm_dsi(void), vm_isi(void);
bool vm_file_read(const void *e, u32 off, void *p, u32 n);      // hle_fs.c

typedef struct { u16 frame, size; u32 loc; } Page;       // frame+1; packed size, 0 = no copy
enum { UNIFORM = 1, FILED = 2 };                         // size 1: loc is the word it is filled with; 2: it is as it came from the game's file, place loc in s_fm
VmStats g_vm; u32 g_vm_size; bool g_vm_sparse; u8 *g_vm_low, *g_vm_low2; u32 g_vm_lowsize, g_vm_low2size; u8 *g_vm_fr1; u32 g_vm_fr1size;
static KMutex s_lock, s_rd; static KCondVar s_cv;           // s_rd: one reader at a time, taken before s_lock
#define NIO 12
static u32 *s_htab; static u32 s_hmask;
// The table of pages comes in pieces of 512 (2 MB of the window), made when first touched: most of a big window never is.
static Page **s_dir, s_none[512]; static u32 *s_owner;
#define PAGE(pg) (&s_dir[(pg) >> 9][(pg) & 511])
static u8 *s_pinned;   // per page; per frame
static u8 *s_frames, *s_io, **s_segp;                    // blocks of the pool lie wherever 64 KB are left over
#define SEG(i) s_segp[i]
static u8 *s_fr1; static u32 s_nf1;                      // the first s_nf1 frames lie in MEM1
#define FR(f) ((f) < s_nf1 ? s_fr1 + (f) * PG : (f) < s_nf2 ? s_frames + ((f) - s_nf1) * PG : s_fr2 + ((f) - s_nf2) * PG)
#define MORE 512                                              // frames that may be added later
static u32 s_nf2 = ~0u; static u8 *s_fr2;
static u32 s_nframe, s_hand, s_npage, s_fresh;
static u16 *s_live, *s_seg; static u16 *s_blkof;   // per block; per pool segment
static u32 s_nblk, s_nseg, s_open, s_off, s_openseg, s_oldest, s_blkhand;
static u32 s_nio, s_iobl[NIO], s_iolo[NIO], s_iohi[NIO], s_ioage[NIO], s_iot, s_miss[8];   // blocks read lately, from where to where, and blocks not read whole
static u32 s_ahead = ~0u, s_mark = ~0u, s_last[4], s_lastn;      // read ahead: this group next; the group read ahead last; the last ones that were waited for
static u32 s_nfseg, s_busyseg = ~0u, s_rdblk = ~0u; static bool s_rdbad; static u16 *s_free; static u32 s_nfree, s_low, s_high; static u8 *s_cio;
static u16 s_hash[1024] ATTRIBUTE_ALIGN(32); static const VmExtent *s_ext; static int s_next, s_dev;
static u8 s_tmp[8192] ATTRIBUTE_ALIGN(32);

static void die(const char *why) { LOG("swap: %s", why); fatal_show(why, NULL); }
static u32 phys(const void *p) { return MEM_VIRTUAL_TO_PHYSICAL(p); }

// ---- page table ------------------------------------------------------------
#define VSID(pg) (4 + ((pg) >> 16))
#define PTE0(pg) (0x80000000u | VSID(pg) << 7 | ((pg) >> 10 & 63))
static u32 *pteg(u32 pg) { return s_htab + ((VSID(pg) ^ (pg & 0xffff)) & s_hmask) * 16; }
static u32 *pte_find(u32 pg) { u32 *e = pteg(pg); for (int i = 0; i < 8; i++, e += 2) if (e[0] == PTE0(pg)) return e; return NULL; }
static void tlb(u32 pg) { __asm__ volatile("sync; tlbie %0; sync; isync" :: "r"(VM_BASE + pg * PG)); }
static u8 *s_dirty;                                      // per frame: changed bit kept when a PTE goes
static void pte_drop(u32 pg) {
    u32 *e = pte_find(pg); if (!e) return;
    e[0] = 0; tlb(pg); if (e[1] & 0x80) s_dirty[PAGE(pg)->frame - 1] = 1;
}
static void pte_set(u32 pg) {
    u32 *g = pteg(pg), *e = NULL; for (int i = 0; i < 8; i++) if (!(g[i * 2] >> 31)) { e = g + i * 2; break; }
    for (int k = 0; !e; k++) {                           // full group: push one out, but never a stack: a fault there could not be handled
        if (k == 8) die("page table full"); static u32 r; u32 *v = g + (r++ & 7) * 2, vs = v[0] >> 7 & 0xffffff, q = (vs - 4) << 16 | (v[0] & 63) << 10 | (((u32)(g - s_htab) >> 4 ^ vs) & 1023);
        if (s_pinned[PAGE(q)->frame - 1] & 1) {
#ifdef PROF
            static u32 n; SYS_Report("PTE kept: stack page %08x, time %u\n", (unsigned)(VM_BASE + q * PG), (unsigned)++n);
#endif
            continue; }
        pte_drop(q); e = v;
    }
    e[1] = phys(FR(PAGE(pg)->frame - 1u)) | 0x100 | 2; __asm__ volatile("eieio"); e[0] = PTE0(pg); __asm__ volatile("sync");
}

#ifdef VMTRACE
void SYS_Report(const char *f, ...); static u32 s_tb[32], s_tn, s_fb[8192];
static void ev(u32 t, u32 pg, u32 size) { s_tb[s_tn++] = t << 30 | (size + 3) / 4 << 18 | pg; if (s_tn == 32) { s_tn = 0; char c[300]; for (int i = 0; i < 32; i++) for (int k = 0; k < 8; k++) c[i * 8 + k] = "0123456789abcdef"[s_tb[i] >> (28 - 4 * k) & 15]; c[256] = 0; SYS_Report("VMT %s\n", c); } }
#else
#define ev(t, pg, size) ((void)0)
#endif
// ---- disk --------------------------------------------------------------------
static void disk(bool wr, u32 blk, u32 off, u32 len, void *buf) {   // whole sectors, buffer 32-byte aligned
    u64 t = gettime(); u32 at = blk * (BLK / 512) + off / 512, n = len / 512;
    if (wr) DCFlushRange(buf, len); else DCInvalidateRange(buf, len);
    for (int i = 0; n && i < s_next; i++) {
        if (at >= s_ext[i].count) { at -= s_ext[i].count; continue; }
        u32 k = s_ext[i].count - at; if (k > n) k = n;
        for (int tries = 0; mail_call(NULL, wr ? MB_WRITE : MB_READ, s_dev, s_ext[i].lba + at, k, phys(buf)); )
            if (++tries == 5) die("the swap disk stopped answering");
        n -= k; buf = (u8 *)buf + k * 512; at = 0;
    }
    if (n) die("swap file too short");
    if (!wr) DCInvalidateRange((u8 *)buf - len, len);
    g_vm.disk_ticks += gettime() - t;
}

// Every page in the log has room for the sum of its packed bytes in front of it, filled in when it goes to the disk (sign()):
// what the disk brings back is checked.
static u32 sum_of(u32 pg, const void *p, u32 n) {
    const u32 *w = p; u32 a = pg * 0x9e3779b1u + n, b = 0; n = (n + 3) / 4; if (n & 1) { a += *w++; b ^= a; }
    for (n /= 2; n; n--, w += 2) { a += w[0]; b = (b << 5 | b >> 27) ^ a; a += w[1]; b = (b << 5 | b >> 27) ^ a; }
    return a ^ b;
}
static bool good(u32 pg, const Page *p, const u8 *d) { if (((u32 *)d)[-1] == sum_of(pg, d, p->size)) return true; g_vm.bad++; LOG("swap: page %05x came back wrong from block %u", (unsigned)pg, (unsigned)(p->loc >> 14)); return false; }
// ---- the log -------------------------------------------------------------------
static void append(u32 pg, const void *data, u32 size);
// What the title reads from its files need not go to the swap file as long as it is not changed: it can be read again.
#define NFM 384
static struct { const void *e; u32 pg, n, off, live; } s_fm[NFM]; static u32 s_fmi; static KMutex s_fl;      // pages pg to pg + n are file e from off
static void drop(Page *p) { if (p->size > FILED) s_live[p->loc >> 14]--; else if (p->size == FILED) s_fm[p->loc].live--; p->size = 0; }
static u32 blk_alloc(void) {
    for (u32 i = 0; i < s_nblk; i++) { u32 b = s_blkhand; s_blkhand = (b + 1) % s_nblk; if (!s_live[b] && s_seg[b] == NOSEG) { for (int k = 0; k < NIO; k++) if (s_iobl[k] == b) s_iobl[k] = ~0u; for (int k = 0; k < 8; k++) if (s_miss[k] == b) s_miss[k] = ~0u; if (s_rdblk == b) s_rdbad = true; return b; } }
    return ~0u;
}
static bool seg_free(u32 seg) { u32 b = s_blkof[seg]; return b == NOSEG; }
static void open_seg(u32 seg) {
    u32 b = blk_alloc(); if (b == ~0u) die("out of swap space");
    s_nfseg--; s_blkof[seg] = b; s_seg[b] = seg; s_openseg = seg; s_open = b; s_off = 0; memset(SEG(seg), 0, 4);
}
// Live pages of a block move to the open segment. Only with 2 segments spare.
static void compact(u32 b, const u8 *src) {
    g_vm.compact++;
    for (u32 o = 0; o + 12 <= BLK; ) {
        u32 h = *(u32 *)(src + o); if (!h) break;
        u32 pg = (h >> 13) - 1, sz = h & 0x1fff; Page *p = PAGE(pg);
        if (p->size == sz && p->loc == (b << 14 | (o + 8) >> 2)) { s_live[b]--; p->size = 0; append(pg, src + o + 8, sz); }
        o += 8 + ((sz + 3) & ~3);
    }
}
static bool all_good(u32 b, const u8 *src) {
    for (u32 o = 0; o + 12 <= BLK; ) {
        u32 h = *(u32 *)(src + o); if (!h) break;
        u32 pg = (h >> 13) - 1, sz = h & 0x1fff; if (pg >= s_npage || sz > PG) return false;
        Page *p = PAGE(pg); if (p->size == sz && p->loc == (b << 14 | (o + 8) >> 2) && !good(pg, p, src + o + 8)) return false;
        o += 8 + ((sz + 3) & ~3);
    }
    return true;
}
static void release(u32 seg) { s_nfseg++; u32 b = s_blkof[seg]; s_seg[b] = NOSEG; s_blkof[seg] = NOSEG; }
static void sweep(void) { for (u32 i = 0; i < s_nseg; i++) if (!seg_free(i) && i != s_openseg && i != s_busyseg && !s_live[s_blkof[i]]) release(i); }
static void sign(u32 b, u8 *src) {
    for (u32 o = 0; o + 12 <= BLK; ) {
        u32 h = *(u32 *)(src + o); if (!h) break;
        u32 pg = (h >> 13) - 1, sz = h & 0x1fff; const Page *p = PAGE(pg);
        if (p->size == sz && p->loc == (b << 14 | (o + 8) >> 2)) ((u32 *)(src + o))[1] = sum_of(pg, src + o + 8, sz);
        o += 8 + ((sz + 3) & ~3);
    }
}
static bool flush_one(bool unlock) {                     // oldest first; segments are used round robin
    u32 seg = s_oldest, n = 0; do { seg = (seg + 1) % s_nseg; if (n++ > s_nseg) return false; } while (seg_free(seg) || seg == s_openseg || seg == s_busyseg);
    s_oldest = seg; u32 b = s_blkof[seg];
    if (s_live[b]) {                                     // stays readable until it is on disk
        g_vm.blk_out++; sign(b, SEG(seg)); if (unlock) { s_busyseg = seg; KMutexUnlock(&s_lock); }
        disk(true, b, 0, BLK, SEG(seg));
        if (unlock) { KMutexLock(&s_lock); s_busyseg = ~0u; }
    }
    release(seg); return true;
}
static void spare_blocks(void) {                         // keep blocks free in the file too
    static u32 turn; if (turn++ & 31) return;
    for (int i = 0; i < 40; i++) {
        u32 fr = 0, best = ~0u, n = ~0u; for (u32 b = 0; b < s_nblk && fr < 48; b++) { if (s_seg[b] != NOSEG) continue; if (!s_live[b]) fr++; else if (s_live[b] < n) n = s_live[b], best = b; }
        if (fr >= 48 || best == ~0u || s_nfseg < 2) return;
        for (int t = 0; disk(false, best, 0, BLK, s_cio), !all_good(best, s_cio); ) if (++t == 4) die("the USB drive returned wrong swap data");
        compact(best, s_cio);
    }
}
static void reclaim(void) {                              // get back to 3 free pool segments
    sweep();
    while (s_nfseg < 3) {
        if (s_next) { if (!flush_one(false)) die("pool too small"); }
        else {                                           // no disk: squeeze the emptiest segment
            u32 best = ~0u, n = ~0u; for (u32 i = 0; i < s_nseg; i++) if (!seg_free(i) && i != s_openseg && s_live[s_blkof[i]] < n) n = s_live[s_blkof[i]], best = i;
            if (best == ~0u) die("pool too small");
            compact(s_blkof[best], SEG(best)); release(best);
        }
    }
    if (s_next) spare_blocks();
}
static void append(u32 pg, const void *data, u32 size) {
    u32 need = 8 + ((size + 3) & ~3);
    if (s_off + need + 4 > BLK) {
        u32 s = s_openseg; do s = (s + 1) % s_nseg; while (!seg_free(s) && s != s_openseg);
        if (s == s_openseg) die("pool overrun");
        open_seg(s);
    }
    u8 *d = SEG(s_openseg) + s_off;
    *(u32 *)d = (pg + 1) << 13 | size; memcpy(d + 8, data, size);
    PAGE(pg)->size = size; PAGE(pg)->loc = s_open << 14 | (s_off + 8) >> 2; s_live[s_open]++;
    s_off += need; if (s_off + 4 <= BLK) *(u32 *)(SEG(s_openseg) + s_off) = 0;
}

static u32 s_code, s_ncode;                              // pages with instructions: the instruction cache does not see what is written
static void code(u32 pg, u32 f) { if (pg - s_code < s_ncode) { DCStoreRange(FR(f), PG); ICInvalidateRange(FR(f), PG); } }
// ---- frames ----------------------------------------------------------------------
static void page_out(u32 pg, const u8 *f) {
    Page *p = PAGE(pg); drop(p);
    const u32 *w = (const u32 *)f; u32 i = 1; while (i < PG / 4 && w[i] == w[0]) i++;
    if (i == PG / 4) { ev(0, pg, 0); p->size = UNIFORM; p->loc = w[0]; g_vm.uniform++; return; }
    u64 t = gettime(); u32 n = NOPACK ? 0 : cpage_pack(f, s_tmp, 3900, s_hash); g_vm.pack_ticks += gettime() - t;
    g_vm.in_bytes += PG; g_vm.out_bytes += n ? n : PG; if (n) g_vm.packed++; else g_vm.raw++;
    ev(0, pg, n ? n : PG - 4); append(pg, n ? s_tmp : f, n ? n : PG);
    if (s_nfseg < 2) reclaim();
}
static bool idle(u32 pg) { u32 f = PAGE(pg)->frame, *e; return f && !s_pinned[f - 1] && (!(e = pte_find(pg)) || (!(e[1] & 0x100) && pg - s_code >= s_ncode)); }
static void evict(u32 f) {
    u32 pg = s_owner[f];
#ifdef PROF
    if (pg >= s_npage || PAGE(pg)->frame != f + 1) { SYS_Report("VMBAD evict: frame %u owner %x has %u\n", (unsigned)f, (unsigned)pg, pg < s_npage ? PAGE(pg)->frame : 0); die("owner wrong"); }
#endif
    pte_drop(pg); code(pg, f); PAGE(pg)->frame = 0; s_owner[f] = ~0u; g_vm.evict++;
    if (s_dirty[f] || !PAGE(pg)->size) page_out(pg, FR(f)); else { g_vm.clean++; ev(3, pg, 0); }
    s_dirty[f] = 0; s_free[s_nfree++] = f;
}
static void make_room(void) {                            // the clock picks a page, its idle neighbours go with it
    for (u32 scan = 0;; ) {
        u32 f = s_hand; s_hand = (f + 1) % s_nframe;
        if (++scan > 3 * s_nframe) die("every page is pinned");
        if (f >= s_fresh || s_owner[f] == ~0u || s_pinned[f]) continue;
        u32 pg = s_owner[f], *e = pte_find(pg);
        if (e && pg - s_code < s_ncode) { pte_drop(pg); code(pg, f); continue; }             // code that is in use faults its way back in, without the disk
        if (e && e[1] & 0x100) { __asm__ volatile("sync"); ((u8 *)e)[6] = (e[1] >> 8 & 0xff) & ~1; tlb(pg); continue; }   // used lately
        if (!s_next) { evict(f); return; }
        for (u32 q = pg & ~15, end = q + 16; q < end && q < s_npage; q++) if (idle(q)) evict(PAGE(q)->frame - 1);
        return;
    }
}
static u32 spare(void) { return s_nfree + s_nframe - s_fresh; }
#ifdef PROF
static u32 sane(u32 f, const char *who) {
    if (f < s_nframe && s_owner[f] == ~0u && s_nfree <= s_nframe) return f;
    SYS_Report("VMBAD %s: frame %u of %u, owner %x, free %u, fresh %u, window %u; me %p\n", who, (unsigned)f, (unsigned)s_nframe, f < s_nframe ? (unsigned)s_owner[f] : 0, (unsigned)s_nfree, (unsigned)s_fresh, (unsigned)s_npage, KThreadGetSelf());
    u32 n = 0; for (u32 i = 0; i < s_nfree && i < s_nframe; i++) for (u32 k = i + 1; k < s_nfree && k < s_nframe; k++) if (s_free[i] == s_free[k] && n++ < 5) SYS_Report("VMBAD twice free: %u at %u and %u\n", s_free[i], (unsigned)i, (unsigned)k);
    die("frame list damaged");
    return f;
}
#else
#define sane(f, w) (f)
#endif
static u32 frame_get(void) {
    if (s_low && spare() <= s_low) KCondVarSignal(&s_cv);
    if (s_nfree) return sane(s_free[--s_nfree], "free");
    if (s_fresh < s_nframe) return s_fresh++;
    g_vm.direct++; do make_room(); while (!s_nfree);     // the page it picked may be looked at in this very moment, and then stays
    return sane(s_free[--s_nfree], "direct");
}
u32 vm_more(void *p, u32 len) {
    u32 n = len / PG; if (!s_nframe || s_fr2 || (u32)p & (PG - 1)) return 0; if (n > MORE) n = MORE; if (s_nframe + n > 0xfffe) return 0;
    PPCIrqState st = PPCIrqLockByMsr(); s_fr2 = p; s_nf2 = s_nframe; s_nframe += n; PPCIrqUnlockByMsr(st); return n * PG;
}
static void read_ahead(void);
static sptr cleaner(void *a) {
    KMutexLock(&s_lock);
    for (;;) {
        u32 want = s_nseg / 4 < 6 ? s_nseg / 4 : 6; if (s_nfseg < want) sweep();
        if (s_ahead != ~0u) read_ahead();
        else if (s_nfseg < want) flush_one(true);
        else if (spare() < s_high) { make_room(); KMutexUnlock(&s_lock); KMutexLock(&s_lock); }
        else KCondVarWait(&s_cv, &s_lock);
    }
    return 0;
}
static int cached(const Page *p) {
    u32 b = p->loc >> 14, o = (p->loc & 0x3fff) << 2;
    for (u32 k = 0; k < s_nio; k++) if (s_iobl[k] == b && o >= s_iolo[k] + 8 && o + p->size <= s_iohi[k]) return k;
    return -1;
}
static bool on_disk(const Page *p) { return p->size > FILED && s_seg[p->loc >> 14] == NOSEG && cached(p) < 0; }
static int slot(void) { u32 k = 0; for (u32 i = 1; i < s_nio; i++) if (s_ioage[i] < s_ioage[k]) k = i; return k; }
static void unpack(const Page *p, const u8 *src, u8 *f) {
    if (p->size == PG) { memcpy(f, src, PG); return; }
    u64 t = gettime(); if (cpage_unpack(src, f) != f + PG) die("a page came back damaged"); g_vm.unpack_ticks += gettime() - t;
}
static void page_in(u32 pg, u8 *f) {                     // from anywhere but the disk
    Page *p = PAGE(pg);
    if (p->size <= UNIFORM) {
        u32 v = p->size ? p->loc : 0, *w = (u32 *)f; g_vm.zero++;
        if (!v) for (u32 i = 0; i < PG; i += 32) __asm__ volatile("dcbz %0, %1" :: "b"(f), "r"(i) : "memory"); else for (int i = 0; i < 1024; i++) w[i] = v;
        return;
    }
    ev(1, pg, 0); u32 b = p->loc >> 14, o = (p->loc & 0x3fff) << 2;
    if (s_seg[b] != NOSEG) { g_vm.pool_in++; unpack(p, SEG(s_seg[b]) + o, f); }
    else { int k = cached(p); g_vm.disk_in++; s_ioage[k] = ++s_iot; unpack(p, s_io + k * BLK + o, f); }
}
static void install(u32 pg, u32 f) { PAGE(pg)->frame = f + 1; s_owner[f] = pg; s_dirty[f] = 0; g_vm.faults++; if (pg - s_code < s_ncode) { g_vm.code++; code(pg, f); } }
// Reads what page pg needs, and what its neighbours (the 16 pages it was packed with) have in the same block: they
// lie together there, so this is rarely the whole block. A second miss in a block takes all of it. Both locks are held.
static void bring(u32 pg, bool ahead) {
    Page *p = PAGE(pg); u32 b = p->loc >> 14, lo = ~0u, hi = 0, m = 0, near = 0, first = pg & ~15, end = first + 16 < s_npage ? first + 16 : s_npage;
    #define OUT(q) (!PAGE(q)->frame && PAGE(q)->size > FILED && PAGE(q)->loc >> 14 == b)
    for (u32 q = first; q < end; q++) if (OUT(q)) { u32 o = ((PAGE(q)->loc & 0x3fff) << 2) - 8, e = o + 8 + PAGE(q)->size; if (o < lo) lo = o; if (e > hi) hi = e; near++; }
    while (m < 8 && s_miss[m] != b) m++;
    lo &= ~511; hi = (hi + 511) & ~511;
    if (m < 8 && !ahead) { s_miss[m] = ~0u; lo = 0; hi = BLK; }
    else if (m == 8 && hi - lo < BLK) { static u32 r; s_miss[r++ & 7] = b; }
    if (near < 2) g_vm.one_in++; else g_vm.blk_in++;
    g_vm.in_kb += (hi - lo) >> 10;
    u32 k = slot(); s_iobl[k] = ~0u; s_rdblk = b; s_rdbad = false;
    for (int tries = 0; ; ) {
        KMutexUnlock(&s_lock); disk(false, b, lo, hi - lo, s_io + k * BLK + lo); KMutexLock(&s_lock);
        if (s_rdbad || !OUT(pg) || good(pg, p, s_io + k * BLK + ((p->loc & 0x3fff) << 2))) break;
        if (++tries == 5) die("the USB drive returned wrong swap data");
    }
    if (!s_rdbad) {
        s_iobl[k] = b; s_iolo[k] = lo; s_iohi[k] = hi; s_ioage[k] = ++s_iot;             // the neighbours come along; unmapped, so the clock takes them first if nobody looks
        for (u32 q = first; q < end && s_nfree > (ahead ? 32 : 1); q++) if ((ahead || q != pg) && OUT(q) && cached(PAGE(q)) == (int)k && good(q, PAGE(q), s_io + k * BLK + ((PAGE(q)->loc & 0x3fff) << 2))) { u32 f = sane(s_free[--s_nfree], "near"); page_in(q, FR(f)); install(q, f); g_vm.faults--; g_vm.ahead++; }
    }
    s_rdblk = ~0u;
}
static void fetch(u32 pg) {                              // locks as in touch()
    KMutexUnlock(&s_lock); KMutexLock(&s_rd); KMutexLock(&s_lock);
    if (!PAGE(pg)->frame && on_disk(PAGE(pg))) {         // nobody else was faster
        bring(pg, false);
        u32 g = pg >> 4; for (int i = 0; i < 4; i++) if (s_last[i] + 1 == g) { s_ahead = g + 1; KCondVarSignal(&s_cv); break; }     // the second in a row: go on reading
        s_last[s_lastn++ & 3] = g;
    }
    KMutexUnlock(&s_rd);
}
static void read_ahead(void) {                           // the cleaner does it, s_lock is held
    u32 g = s_ahead; s_ahead = ~0u; if (g * 16 + 16 > s_npage || s_nfree < 48) return;
    KMutexUnlock(&s_lock); KMutexLock(&s_rd); KMutexLock(&s_lock);
    for (u32 q = g * 16; q < g * 16 + 16; q++) if (!PAGE(q)->frame && on_disk(PAGE(q))) { bring(q, true); s_mark = g; g_vm.early++; break; }
    KMutexUnlock(&s_rd);
}
static void file_fetch(u32 pg) {                         // s_lock is held, but not while the file is read: that may wait for somebody who waits for a page
    static u8 tmp[PG] ATTRIBUTE_ALIGN(32); KMutexUnlock(&s_lock); KMutexLock(&s_fl); KMutexLock(&s_lock); u64 t0 = gettime(); g_vm.file_n++;
    u32 end = (pg | 15) + 1; if (end > s_npage) end = s_npage;
    for (u32 q = pg; q < end; q++) {                     // the next ones come along: 64 KB of the file have been decoded anyway
        Page *p = PAGE(q); if (p->frame || p->size != FILED) { if (q == pg) break; continue; } if (q != pg && s_nfree < 64) break;
        u32 m = p->loc; const void *e = s_fm[m].e; u32 off = s_fm[m].off + (q - s_fm[m].pg) * PG;
        KMutexUnlock(&s_lock); if (!vm_file_read(e, off, tmp, PG)) die("a file of the game cannot be read again"); KMutexLock(&s_lock);
        if (p->frame || p->size != FILED || p->loc != m || s_fm[m].e != e || s_fm[m].off + (q - s_fm[m].pg) * PG != off) { if (q == pg) q--; continue; }
        u32 f = frame_get(); if (p->frame || p->size != FILED || p->loc != m) { s_free[s_nfree++] = f; continue; }
        memcpy(FR(f), tmp, PG); install(q, f); g_vm.file_in++; if (q != pg) g_vm.faults--;
    }
    g_vm.file_ticks += gettime() - t0; KMutexUnlock(&s_fl);
}
// Called when all of d has just been read from file e at off.
void vm_filed(void *d, u32 len, const void *e, u32 off) {
    if (len < PG || !g_vm_size || !g_vm_sparse || !VM_IS(d)) return;
    u32 a = ((u32)d - VM_BASE + PG - 1) / PG, end = ((u32)d + len - VM_BASE) / PG; if (end > s_npage) end = s_npage; if (a >= end) return; off += a * PG + VM_BASE - (u32)d;
    KMutexLock(&s_lock); u32 m = s_fmi;
    if (s_fm[m].live && s_fm[m].e == e && s_fm[m].pg + s_fm[m].n == a && s_fm[m].off + s_fm[m].n * PG == off) s_fm[m].n += end - a;       // it reads on
    else { u32 i = 0; while (i < NFM && s_fm[m].live) m = (m + 1) % NFM, i++; if (i == NFM) { KMutexUnlock(&s_lock); return; } s_fmi = m; s_fm[m].e = e; s_fm[m].pg = a; s_fm[m].n = end - a; s_fm[m].off = off; }
    for (; a < end; a++) { Page *p = PAGE(a); if (!p->frame) continue; u32 f = p->frame - 1; drop(p); pte_drop(a); s_dirty[f] = 0; p->size = FILED; p->loc = m; s_fm[m].live++; }      // those that are gone already went the old way
    KMutexUnlock(&s_lock);
}
// Not read at all, only noted: each page comes from the file when it is first looked at. For what titles load whole and hardly use.
// d and len: whole pages. False: no, read it.
bool vm_lazy(void *d, u32 len, const void *e, u32 off) {
    if (!len || ((u32)d | len) & (PG - 1) || !g_vm_size || !g_vm_sparse || !VM_IS(d)) return false;
    u32 a = ((u32)d - VM_BASE) / PG, end = a + len / PG; if (end > s_npage) return false;
    KMutexLock(&s_lock); u32 m = s_fmi, i = 0; while (i < NFM && s_fm[m].live) m = (m + 1) % NFM, i++; if (i == NFM) { KMutexUnlock(&s_lock); return false; }
    s_fmi = m; s_fm[m].e = e; s_fm[m].pg = a; s_fm[m].n = end - a; s_fm[m].off = off; s_fm[m].live = 1;                   // (1: ours while this goes on)
    for (u32 q = a; q < end; q++) {
        if (s_dir[q >> 9] == s_none) { u32 f = frame_get(); if (s_dir[q >> 9] == s_none) { s_dir[q >> 9] = memset(FR(f), 0, PG); g_vm.tables++; } else s_free[s_nfree++] = f; }
        Page *p = PAGE(q); if (p->frame) { u32 f = p->frame - 1;
            if (s_pinned[f]) { KMutexUnlock(&s_lock); if (!vm_file_read(e, off + (q - a) * PG, (void *)(VM_BASE + q * PG), PG)) die("a file of the game cannot be read"); KMutexLock(&s_lock); continue; }      // somebody needs it to stay
            pte_drop(q); code(q, f); p->frame = 0; s_owner[f] = ~0u; s_dirty[f] = 0; s_free[s_nfree++] = f; }
        drop(p); p->size = FILED; p->loc = m; s_fm[m].live++;
    }
    s_fm[m].live--; KMutexUnlock(&s_lock); return true;
}
static void touch(u32 pg, u32 pin);
// Before something is read into part of a page: reading files must not need a file.
void vm_unfile(void *d, u32 len) {
    if (!len || !g_vm_size || !VM_IS(d)) return; u32 at[2] = { ((u32)d - VM_BASE) / PG, ((u32)d + len - 1 - VM_BASE) / PG };
    for (int i = 0; i < 2; i++) for (u32 a = at[i]; a < s_npage; ) { KMutexLock(&s_lock); Page *p = PAGE(a); bool f = p->size == FILED; if (f && p->frame) { s_dirty[p->frame - 1] = 1; drop(p); f = false; } KMutexUnlock(&s_lock); if (!f) break; g_vm.unfile++; touch(a, 0); }
}
static void touch(u32 pg, u32 pin) {
    u64 t = gettime(); KMutexLock(&s_lock); if (s_dir[pg >> 9] == s_none) { u32 f = frame_get(); s_dir[pg >> 9] = memset(FR(f), 0, PG); g_vm.tables++; }
    Page *p = PAGE(pg);
    if (p->frame) { g_vm.soft++; if (pg >> 4 == s_mark) { s_ahead = s_mark + 1; s_mark = ~0u; KCondVarSignal(&s_cv); } }   // what was read ahead is wanted: some more
    while (!p->frame) {
        if (on_disk(p)) { fetch(pg); continue; }
        if (p->size == FILED) { file_fetch(pg); continue; }
        u32 f = frame_get();                             // may push this very page's block out
        if (on_disk(p) || p->size == FILED || p->frame) { s_free[s_nfree++] = f; continue; }
        if (p->size > FILED && s_seg[p->loc >> 14] == NOSEG) { int k = cached(p); if (!good(pg, p, s_io + k * BLK + ((p->loc & 0x3fff) << 2))) { s_iobl[k] = ~0u; s_free[s_nfree++] = f; continue; } }
        page_in(pg, FR(f)); install(pg, f);
    }
    if (pin) s_pinned[p->frame - 1] |= pin;
    if (!pte_find(pg)) pte_set(pg);
    KMutexUnlock(&s_lock); g_vm.wait_ticks += gettime() - t;
}
// The caller is about to overwrite all of this: do not bother to bring it back.
void vm_discard(void *d, u32 len) {
    if (len < PG || !g_vm_size || !VM_IS(d)) return;
    KMutexLock(&s_lock);
    for (u32 a = ((u32)d - VM_BASE + PG - 1) / PG, e = ((u32)d + len - VM_BASE) / PG; a < e && a < s_npage; a++) if (!PAGE(a)->frame && PAGE(a)->size) { drop(PAGE(a)); g_vm.discard++; ev(2, a, 0); } else if (PAGE(a)->size == FILED) { s_dirty[PAGE(a)->frame - 1] = 1; drop(PAGE(a)); }     // (must not need its file in the middle of the next read)
    KMutexUnlock(&s_lock);
}
#ifdef VMTRACE
void vm_freed(void *d, u32 len) { if (len < PG || !g_vm_size || !VM_IS(d)) return; KMutexLock(&s_lock); for (u32 a = ((u32)d - VM_BASE + PG - 1) / PG, e = ((u32)d + len - VM_BASE) / PG; a < e && a < s_npage; a++) if (PAGE(a)->frame || PAGE(a)->size) ev(2, a, 4); KMutexUnlock(&s_lock); }
#endif
#ifdef PROF                          // who waits for pages while a frame is drawn: per caller, faults / disk reads / ms
static struct { u32 pc, n, d; u64 t; } s_who[64];
void vm_who(void) {
    for (int k = 0; k < 12; k++) { int b = 0; for (int i = 1; i < 64; i++) if (s_who[i].t > s_who[b].t) b = i; if (!s_who[b].n) break;
        SYS_Report("WHO %08x %u faults %u disk %u ms\n", (unsigned)s_who[b].pc, (unsigned)s_who[b].n, (unsigned)s_who[b].d, (unsigned)PPCTicksToMs(s_who[b].t)); s_who[b].t = 0; s_who[b].n = 0; }
    memset(s_who, 0, sizeof s_who);
}
#endif
#ifdef PROF
u32 g_zpc[64][4];
#endif
// Some titles leave little of a thread's stack unused (Terraria: 3 KB of 64), and this needs several: then it gets one of ours.
#define NFST 4
static u8 s_fst[NFST][6144] ATTRIBUTE_ALIGN(32); static volatile u32 s_fstfree = (1 << NFST) - 1; static KThrQueue s_fstq;
static void fault(u32 addr, u32 dsisr, u32 pc);
#ifdef THREADS
void vm_fst_say(void) { static bool f; char b[100]; int n = 0; for (int k = 0; k < NFST; k++) { u32 *p = (u32 *)s_fst[k], i = 0; if (!f) { for (i = 0; i < sizeof s_fst[k] / 4 - 64; i++) p[i] = 0xabcdef01; n = snprintf(b, sizeof b, " filled"); continue; } while (i < sizeof s_fst[k] / 4 && p[i] == 0xabcdef01) i++; n += snprintf(b + n, sizeof b - n, " %u", (unsigned)(sizeof s_fst[k] - i * 4)); } f = true; SYS_Report("FST free %x used%s\n", (unsigned)s_fstfree, b); }
#endif
void vm_fault(u32 addr, u32 dsisr, u32 pc) {
    u32 sched_stackleft(u32 sp); if (sched_stackleft((u32)__builtin_frame_address(0)) >= 8192) { fault(addr, dsisr, pc); return; }
    PPCIrqState st = PPCIrqLockByMsr(); while (!s_fstfree) KThrQueueBlock(&s_fstq, 1); int k = __builtin_ctz(s_fstfree); s_fstfree &= ~(1u << k); PPCIrqUnlockByMsr(st);
    register u32 r3 __asm__("r3") = addr, r4 __asm__("r4") = dsisr, r5 __asm__("r5") = pc, r7 __asm__("r7") = (u32)(s_fst[k] + sizeof s_fst[k] - 64), r8 __asm__("r8") = (u32)fault;
    __asm__ volatile("mtctr 8; stw 1, 0(7); stw 1, 16(7); mr 1, 7; bctrl; lwz 1, 16(1)" : "+r"(r3), "+r"(r4), "+r"(r5), "+r"(r7), "+r"(r8) :
        : "r0", "r6", "r9", "r10", "r11", "r12", "ctr", "lr", "cr0", "cr1", "cr5", "cr6", "cr7", "xer", "memory");
    st = PPCIrqLockByMsr(); s_fstfree |= 1u << k; KThrQueueUnblockOneByValue(&s_fstq, 1); PPCIrqUnlockByMsr(st);
}
static void who_was(u32 pc) {                                   // the registers vm_asm.S put on the stack, and who called
    const u32 *f = __builtin_frame_address(0); for (int i = 0; i < 8 && f && !((u32)f & 3); i++) { const u32 *n = (const u32 *)f[0]; if ((u32)n - (u32)f == 240 && f[34] == pc) {
        LOG("r3 %08x %08x %08x %08x %08x %08x %08x %08x r28 %08x %08x %08x %08x", f[5], f[6], f[7], f[8], f[9], f[10], f[11], f[12], f[30], f[31], f[32], f[33]);
        char b[120]; int k = snprintf(b, sizeof b, "LR %08x", (unsigned)f[37]); for (int j = 0; j < 9 && ((u32)n >> 28 == 8 || (u32)n >> 28 == 9 || (u32)n >> 28 == 4 || (u32)n >> 28 == 5) && !((u32)n & 3); j++) { n = (const u32 *)n[0]; if (!n || (u32)n & 3 || (u32)n < 0x40000000 || (u32)n >= 0xa0000000) break; k += snprintf(b + k, sizeof b - k, " %08x", (unsigned)n[1]); } LOG("%s", b); return; } f = n; }
}
static void fault(u32 addr, u32 dsisr, u32 pc) {
    u32 pg = (addr - VM_BASE) / PG;
    if (pg >= s_npage || !(dsisr & 0x40000000)) { LOG("Invalid access to paged memory %08x from %08x (%08x)", addr, pc, dsisr); who_was(pc); die("bad address"); }
#ifdef PROF
    extern u32 g_latte_skip; if (!g_latte_skip) { u64 t = gettime(); u32 d = g_vm.disk_in, q = pc >= 0x80400000 ? 0x80400000 : pc & ~0xff; touch(pg, false); int i = 0; while (i < 63 && s_who[i].n && s_who[i].pc != q) i++; s_who[i].pc = q; s_who[i].n++; s_who[i].d += g_vm.disk_in - d; s_who[i].t += gettime() - t; return; }
#endif
#ifdef PROF
    { extern u32 g_zpc[64][4]; Page *p = PAGE(pg); u32 z = p->size == 0 ? 1 : p->size == UNIFORM ? 2 : 3; if (!p->frame && pc >= 0x80400000) { u32 k = pc & ~0x3f; int i = 0; while (i < 63 && g_zpc[i][0] && g_zpc[i][0] != k) i++; g_zpc[i][0] = k; g_zpc[i][z]++; } }
#endif
    touch(pg, false);
}
u32 *vm_peek(u32 a) {
    u32 pg = (a - VM_BASE) / PG; if (!s_dir || a < VM_BASE || a & 3 || pg >= s_npage || !PAGE(pg)->frame) return NULL;
    return (u32 *)(FR(PAGE(pg)->frame - 1u) + (a & (PG - 1)));
}
void vm_code(void *p, u32 len) {
    if (!VM_IS(p)) return;
    KMutexLock(&s_lock); s_code = ((u32)p - VM_BASE) / PG; s_ncode = (len + PG - 1) / PG;
    for (u32 q = s_code; q < s_code + s_ncode; q++) if (PAGE(q)->frame) { pte_drop(q); code(q, PAGE(q)->frame - 1); }
    KMutexUnlock(&s_lock);
}
void vm_pin(void *p, u32 len) {
    if (!VM_IS(p)) return;
    for (u32 a = ((u32)p - VM_BASE) / PG, e = ((u32)p + len - 1 - VM_BASE) / PG; a <= e && a < s_npage; a++) touch(a, 1);
}
// For the GPU, which knows only real addresses: where the pages from p to p + len are, one address each. They stay
// there until vm_gpu_done(), called when it has drawn. False: too much of the memory is held already.
#define NGPU 3072
static u16 s_gpu[NGPU]; static u32 s_ngpu;
bool vm_gpu(const void *p, u32 len, u32 *at) {
    u32 a = (u32)p & ~(PG - 1), n = ((u32)p + len - 1) / PG - a / PG + 1;
    if (!VM_IS(p)) { for (u32 i = 0; i < n; i++) at[i] = a + i * PG; return true; }
    a = (a - VM_BASE) / PG; if (a + n > s_npage || s_ngpu + n > NGPU || s_ngpu + n > s_nframe / 4) return false;
    KMutexLock(&s_lock);
    for (u32 i = 0; i < n; i++) {
        Page *q = PAGE(a + i); u32 *e;
        if (!q->frame || !(e = pte_find(a + i))) { KMutexUnlock(&s_lock); touch(a + i, 2); KMutexLock(&s_lock); q = PAGE(a + i); s_gpu[s_ngpu++] = q->frame - 1; e = pte_find(a + i); }
        else if (!(s_pinned[q->frame - 1] & 2)) { s_pinned[q->frame - 1] |= 2; s_gpu[s_ngpu++] = q->frame - 1; }
        if (e) ((u8 *)e)[6] |= 1; /* a byte: the CPU may note a write in the last one at any time */                         // in use, for the clock that looks for idle pages
        at[i] = (u32)FR(q->frame - 1);
    }
    KMutexUnlock(&s_lock); return true;
}
void vm_gpu_done(void) { if (!s_ngpu) return; KMutexLock(&s_lock); while (s_ngpu) s_pinned[s_gpu[--s_ngpu]] &= ~2; KMutexUnlock(&s_lock); }

bool vm_map_fast(void) {                       // DBAT6/7: 16 MB from 0x12000000, then 32 MB from 0x10000000
    u32 a, b; __asm__("mfspr %0,572; mfspr %1,574" : "=r"(a), "=r"(b));
    if ((a | b) & 3) { LOG("swap: no free BATs"); return false; }
    PPCIrqState st = PPCIrqLockByMsr();
    __asm__ volatile("isync; mtspr 573,%0; mtspr 572,%1; mtspr 575,%2; mtspr 574,%3; isync" ::
        "r"(0x12000002), "r"(0x3D0001FF), "r"(0x10000002), "r"(0x3E0003FF));
    PPCIrqUnlockByMsr(st); return true;
}
u32 vm_init(void *ram, u32 size, u32 want, int dev, const VmExtent *ext, int n) {
    u32 a = (u32)ram, end = (a + size) & ~31, sect = 0;
    for (int i = 0; i < n; i++) sect += ext[i].count;
    s_ext = ext; s_next = n; s_dev = dev; s_nblk = sect / (BLK / 512);
    if (want > 0x3ff00000) want = 0x3ff00000;
    #define TAKE(al, len) ({ a = (a + (al) - 1) & ~((al) - 1); u32 r_ = a; a += (len); (void *)r_; })
    u32 ht = size > 32 << 20 ? 262144 : 65536; u32 gap[2][2] = { { (u32)g_vm_low + 31 & ~31, (u32)g_vm_low + g_vm_lowsize & ~31 } };
    if (g_vm_lowsize > ht) { u32 h = (gap[0][1] - ht) & ~(ht - 1); if (h >= gap[0][0]) { s_htab = (u32 *)h; gap[1][0] = h + ht; gap[1][1] = gap[0][1]; gap[0][1] = h; } }
    #define TAB(len) ({ u32 n_ = ((len) + 31) & ~31; int g_ = gap[0][1] - gap[0][0] >= n_ ? 0 : gap[1][1] - gap[1][0] >= n_ ? 1 : 2; void *p_; if (g_ < 2) { p_ = (void *)gap[g_][0]; gap[g_][0] += n_; } else p_ = TAKE(32, n_); p_; })
    if (!s_htab) s_htab = TAKE(ht, ht); s_hmask = ht / 64 - 1;
    if (a + 0x180000 > end) return 0;
    u32 meta = want / PG / 128 + 0x18000, room = end - a - meta, pool = room / 4;
    if (n) { if (pool > POOL) pool = POOL; } else pool = room * 3 / 4;
    pool = (pool & ~(BLK - 1)); if (pool < 6 * BLK) return 0;
    s_nio = n && g_vm_sparse ? NIO : n ? 4 : 1; pool -= s_nio * BLK; s_nseg = pool / BLK;
    // Without help from the codec a block holds 15 pages: promise no more than fits.
    if (!n) s_nblk = s_nseg;
    if (s_nblk > 0xfff0) s_nblk = 0xfff0;
    if (s_nblk < 16) return 0;
    u32 fits = (n ? s_nblk - 12 : s_nseg - 5) * 15 * PG; if (want > fits && !(g_vm_sparse && n)) want = fits & ~0xfffff;
    if (!want) return 0;
    s_npage = want / PG;
    u32 nd = (s_npage + 511) / 512; s_dir = TAB(nd * sizeof(Page *)); s_live = TAB(s_nblk * 2); s_seg = TAB(s_nblk * 2); s_blkof = TAB(s_nseg * 2);
    s_nf1 = g_vm_fr1size > PG ? (g_vm_fr1size - PG) / PG : 0; s_nframe = (end - a) / PG + s_nf1; s_owner = TAB((s_nframe + MORE) * 4); s_free = TAB((s_nframe + MORE) * 2); s_pinned = TAB(s_nframe + MORE); s_dirty = TAB(s_nframe + MORE); s_segp = TAB(s_nseg * sizeof *s_segp);
    u32 x = 0, left[3][2] = { { (u32)g_vm_low2, (u32)g_vm_low2 + g_vm_low2size }, { gap[0][0], gap[0][1] }, { gap[1][0], gap[1][1] } };
    for (int i = 0; i < 3; i++) for (u32 p = left[i][0] + 31 & ~31; p + BLK <= left[i][1] && x < s_nseg; p += BLK) s_segp[x++] = (u8 *)p;
    LOG("swap: %u of %u blocks in MEM1", (unsigned)x, (unsigned)s_nseg);
    s_io = TAKE(32, BLK * s_nio); s_cio = TAKE(32, BLK); while (x < s_nseg) s_segp[x++] = TAKE(32, BLK);
    s_fr1 = (u8 *)((u32)g_vm_fr1 + PG - 1 & ~(PG - 1)); 
    s_frames = TAKE(PG, 0); { u32 most = s_nframe; s_nframe = (end - (u32)s_frames) / PG + s_nf1; if (s_nframe > most) s_nframe = most; }       // the tables have room for no more
    if (s_nframe > 0xfffe) s_nframe = 0xfffe;
    memset(s_htab, 0, ht); for (u32 i = 0; i < nd; i++) s_dir[i] = s_none; memset(s_live, 0, s_nblk * 2); memset(s_seg, 0xff, s_nblk * 2);
    memset(s_blkof, 0xff, s_nseg * 2); memset(s_owner, 0xff, (s_nframe + MORE) * 4); memset(s_pinned, 0, s_nframe + MORE); memset(s_dirty, 0, s_nframe + MORE);
    memset(s_iobl, 0xff, sizeof s_iobl); memset(s_miss, 0xff, sizeof s_miss); s_nfseg = s_nseg; open_seg(0); s_oldest = s_nseg - 1;
    DCFlushRange(s_htab, ht);
    PPCIrqState st = PPCIrqLockByMsr();
    __asm__ volatile("sync; mtsdr1 %0; isync; mtsr 4, %1; mtsr 5, %2; mtsr 6, %3; mtsr 7, %4; isync" :: "r"(phys(s_htab) | (ht / 65536 - 1)), "r"(4), "r"(5), "r"(6), "r"(7));
    for (u32 i = 0; i < 64; i++) __asm__ volatile("tlbie %0" :: "r"(i << 12));
    __asm__ volatile("sync; isync");
    PPCExcptSetHandler(PPC_EXCPT_DSI, vm_dsi); PPCExcptSetHandler(PPC_EXCPT_ISI, vm_isi);
    PPCIrqUnlockByMsr(st);
    g_vm_size = want;
    if (n) {
        static KThread th; static u8 stack[8192] ATTRIBUTE_ALIGN(32); s_low = s_nframe / 128 + 8; s_high = s_nframe / 48 + 24;
        KThreadPrepare(&th, cleaner, NULL, stack + sizeof stack - 16, 0x30); KThreadResume(&th);
    }
    LOG("swap: %u MB window, %u KB frames, %u KB pool, %u MB on %s", (unsigned)(want >> 20), (unsigned)(s_nframe * 4), (unsigned)(pool >> 10), (unsigned)(sect >> 11), n ? dev ? "USB" : "SD" : "no disk");
    return want;
}
#else
bool vm_map_fast(void) { return false; }
VmStats g_vm; u32 g_vm_size; bool g_vm_sparse; u8 *g_vm_low, *g_vm_low2; u32 g_vm_lowsize, g_vm_low2size;
u32 vm_more(void *p, u32 len) { return 0; }
void vm_pin(void *p, u32 len) {}
bool vm_gpu(const void *p, u32 len, u32 *at) { enum { PG = 4096 }; u32 a = (u32)p & ~(PG - 1); for (u32 i = 0; a + i * PG < (u32)p + len; i++) at[i] = a + i * PG; return true; }
void vm_gpu_done(void) {}
void vm_discard(void *d, u32 len) {}
void vm_filed(void *d, u32 len, const void *e, u32 off) {}
void vm_unfile(void *d, u32 len) {}
bool vm_lazy(void *d, u32 len, const void *e, u32 off) { return false; }
u32 *vm_peek(u32 a) { return NULL; }
void vm_code(void *p, u32 len) {}
u8 *g_vm_fr1; u32 g_vm_fr1size;
u32 vm_init(void *r, u32 s, u32 w, int d, const VmExtent *e, int n) { return 0; }
#endif

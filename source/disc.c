// Games in one file, as Cemu uses them, read where they are:
//   .wua         ZArchive: 64 KB pieces packed with Zstandard, not encrypted
//   .wux, .wud   disc image with or without repeated sectors, encrypted: needs the owner's keys, see keys()
// Everything lives in MEM2 the caller sets aside (g_disc_mem): work space, the list of files, their names.
// Callers take turns: hle_fs.c holds its lock, the loader and the menu run alone.
#include "cafe.h"
#include <fcntl.h>
#include <unistd.h>
#include <ogc/cache.h>
#include <tuxedo/sync.h>
#define ZSTD_STATIC_LINKING_ONLY
#include <zstd.h>
#ifdef ARMBOOT
#include "starlet_io.h"
#endif

#define BLK 0x10000
#define NWIN 3
#define SECT 0x8000
u8 *g_disc_mem; u32 g_disc_size; const char *g_disc_why = ""; char g_disc_has[160];
static u8 *s_in, *s_out[NWIN]; static struct { u32 cl, blk, len, used, todo, iv[16][4]; } s_win[NWIN]; static u32 s_clock, s_top;      // todo: which of its sixteen 4 KB are still encrypted, and what each starts from
static int s_fd = -1; static enum { NONE, WUA, WUD } s_kind; static bool s_wux;
static ZSTD_DCtx *s_z; static u8 s_key[16];
static u64 s_base, s_recs, s_size; static u32 s_nrec, s_nent;
static u32 s_map[1024] __attribute__((aligned(32))), s_mapat;                    // the piece of the sector or block table used last
typedef struct { u64 at; u32 mode; } Cluster; static Cluster *s_cl; static u32 s_ncl;

static void *room(u32 n) { n = (n + 31) & ~31; if (n > g_disc_size - s_top) return NULL; void *p = g_disc_mem + s_top; s_top += n; return p; }
#ifdef PROF
#include <ogc/lwp_watchdog.h>
u64 g_dt[3]; u32 g_dn[3];
#define DT(i, x) ({ u64 t_ = gettime(); __typeof__(x) r_ = (x); g_dt[i] += gettime() - t_; g_dn[i]++; r_; })
#else
#define DT(i, x) (x)
#endif
static bool rd(u64 at, void *p, u32 n) { return DT(n > 4096, lseek(s_fd, at, SEEK_SET) == (off_t)at && read(s_fd, p, n) == (ssize_t)n); }
static u32 le(u32 v) { return __builtin_bswap32(v); }

// ---- AES-128-CBC, by Hollywood's engine; in C if that is missing, answers wrongly or is much slower ----------------
static u8 s_sb[256], s_inv[256];
static u8 x2(u8 a) { return a << 1 ^ (a >> 7 ? 0x1b : 0); }
static void tables(void) {
    u8 p = 1, q = 1; do { p ^= x2(p); q ^= q << 1; q ^= q << 2; q ^= q << 4; if (q & 0x80) q ^= 9;
        u8 x = q ^ (u8)(q << 1 | q >> 7) ^ (u8)(q << 2 | q >> 6) ^ (u8)(q << 3 | q >> 5) ^ (u8)(q << 4 | q >> 4); s_sb[p] = x ^ 0x63; s_inv[x ^ 0x63] = p; } while (p != 1);
    s_sb[0] = 0x63; s_inv[0x63] = 0;
}
static void soft(u8 *d, u32 n, const u8 *key, const u8 *iv) {
    static u32 T[256]; static bool made; if (!made) { tables(); for (int i = 0; i < 256; i++) { u8 a = s_inv[i], b = x2(a), c = x2(b), e = x2(c); T[i] = (e ^ c ^ b) << 24 | (e ^ a) << 16 | (e ^ c ^ a) << 8 | (e ^ b ^ a); } made = true; }
    #define ROR(v, k) ((v) >> (k) | (v) << (32 - (k)))
    #define MIX(v) (T[s_sb[(v) >> 24]] ^ ROR(T[s_sb[(v) >> 16 & 255]], 8) ^ ROR(T[s_sb[(v) >> 8 & 255]], 16) ^ ROR(T[s_sb[(v) & 255]], 24))
    u32 k[44], c[4], o[4]; memcpy(k, key, 16); u8 rc = 1;
    for (int i = 4; i < 44; i++) { u32 t = k[i - 1]; if (!(i & 3)) { t = ROR(t, 24); t = s_sb[t >> 24] << 24 | s_sb[t >> 16 & 255] << 16 | s_sb[t >> 8 & 255] << 8 | s_sb[t & 255]; t ^= rc << 24; rc = x2(rc); } k[i] = k[i - 4] ^ t; }
    for (int i = 4; i < 40; i++) k[i] = MIX(k[i]);
    memcpy(o, iv, 16);
    // Everything in registers; the next block is fetched ahead, for a piece is larger than the cache it goes through.
    u32 o0 = o[0], o1 = o[1], o2 = o[2], o3 = o[3]; const u32 *t_ = T;
    #define RND(a, b, c, d, k) (t_[(a) >> 24] ^ ROR(t_[(b) >> 16 & 255], 8) ^ ROR(t_[(c) >> 8 & 255], 16) ^ ROR(t_[(d) & 255], 24) ^ (k))
    #define LAST(a, b, c, d, k) (((u32)s_inv[(a) >> 24] << 24 | s_inv[(b) >> 16 & 255] << 16 | s_inv[(c) >> 8 & 255] << 8 | s_inv[(d) & 255]) ^ (k))
    for (u32 *p = (u32 *)d; n >= 16; n -= 16, p += 4) {              // d: a whole number of words
        if (!((u32)p & 31)) __builtin_prefetch(p + 16);
        u32 c0 = p[0], c1 = p[1], c2 = p[2], c3 = p[3], a = c0 ^ k[40], b = c1 ^ k[41], e = c2 ^ k[42], f = c3 ^ k[43];
        for (const u32 *r = k + 36; r != k; r -= 4) {
            u32 a2 = RND(a, f, e, b, r[0]), b2 = RND(b, a, f, e, r[1]), e2 = RND(e, b, a, f, r[2]), f2 = RND(f, e, b, a, r[3]);
            a = a2; b = b2; e = e2; f = f2;
        }
        p[0] = LAST(a, f, e, b, k[0]) ^ o0; p[1] = LAST(b, a, f, e, k[1]) ^ o1; p[2] = LAST(e, b, a, f, k[2]) ^ o2; p[3] = LAST(f, e, b, a, k[3]) ^ o3;
        o0 = c0; o1 = c1; o2 = c2; o3 = c3;
    }
}
static int s_hw = -1;
static bool hard(u8 *d, u32 n, const u8 *key, const u8 *iv) {        // d: whole cache lines of real memory
#ifdef ARMBOOT
    DCFlushRange(d, n); int r = DT(2, mail_aes(MEM_VIRTUAL_TO_PHYSICAL(d), n, key, iv)); DCInvalidateRange(d, n); return !r;
#else
    return false;
#endif
}
static void aes(u8 *d, u32 n, const u8 *key, const u8 *iv) {
    if (s_hw < 0) {                                                  // the example of the standard, twice, so that chaining is seen too
        static const u32 K[4] = { 0x00010203, 0x04050607, 0x08090a0b, 0x0c0d0e0f }, C[4] = { 0x69c4e0d8, 0x6a7b0430, 0xd8cdb780, 0x70b4c55a }, P[4] = { 0x00112233, 0x44556677, 0x8899aabb, 0xccddeeff }, Z[4];
        u32 *t = (u32 *)s_out[NWIN - 1]; s_win[NWIN - 1].len = 0; for (int i = 0; i < 1024; i++) t[i] = C[i & 3];
        bool ok = hard((u8 *)t, 4096, (const u8 *)K, (const u8 *)Z); for (int i = 0; i < 1024; i++) if (t[i] != (P[i & 3] ^ (i < 4 ? 0 : C[i & 3]))) ok = false;
        u32 th = ~0u, ts = ~0u;                                      // the best of a few: one try can fall into a moment when the other side is busy
        for (int i = 0; ok && i < 5; i++) { u64 t0 = PPCGetTickCount(); ok = hard((u8 *)t, BLK, (const u8 *)K, (const u8 *)Z); u32 u = PPCTicksToUs(PPCGetTickCount() - t0); if (u < th) th = u; }
        for (int i = 0; i < 2; i++) { u64 t0 = PPCGetTickCount(); soft((u8 *)t, BLK / 4, (const u8 *)K, (const u8 *)Z); u32 u = PPCTicksToUs(PPCGetTickCount() - t0) * 4; if (u < ts) ts = u; }
        s_hw = ok && th <= ts + ts / 2; LOG("AES by %s: 64 KB take Hollywood %u us, the CPU %u us", s_hw ? "Hollywood" : "the CPU", (unsigned)th, (unsigned)ts);
    }
    if (!s_hw || !hard(d, n, key, iv)) soft(d, n, key, iv);
}

// ---- the disc behind a .wux: equal sectors are there once -------------------------------------------
static bool raw(u64 at, u8 *p, u32 n) {
    if (at + n > s_size) return false;
    if (!s_wux) return rd(at, p, n);
    while (n) {
        u32 s = at / SECT, in = at % SECT, k = 0, first = 0;
        for (u32 i = 0; k < n; i++) {                                // neighbours are read in one go
            u32 w = (s + i) & ~1023; if (w != s_mapat) { s_mapat = ~0u; u32 left = s_nrec - w; if (!rd(32 + (u64)w * 4, s_map, (left > 1024 ? 1024 : left) * 4)) return false; s_mapat = w; }
            u32 to = le(s_map[(s + i) & 1023]); if (!i) first = to; else if (to != first + i) break;
            k += i ? SECT : SECT - in;
        }
        if (k > n) k = n;
        if (!rd(s_base + (u64)first * SECT + in, p, k)) return false;
        at += k; p += k; n -= k;
    }
    return true;
}

// Packed pieces lie one behind the other. Whole sectors go straight to s_in, and when the title reads on, the next pieces come along.
#define RAW (3 * BLK)
static u64 s_rlo, s_rhi; static u32 s_rblk;
static const u8 *packed_at(u64 at, u32 n, u32 blk) {
    if (at < s_rlo || at + n > s_rhi) {
        u64 lo = at & ~511ull; u32 len = (at + n - lo + 511) & ~511; if (blk - s_rblk <= 2 && len < 2 * BLK) len = 2 * BLK;
        s_rhi = 0; if (lo + len > s_size) len = s_size - lo;
        if (at + n > lo + len || !rd(lo, s_in, len)) return NULL;
        s_rlo = lo; s_rhi = lo + len;
    }
    s_rblk = blk; return s_in + (u32)(at - s_rlo);
}
// ---- 64 KB at a time, unpacked or decrypted -----------------------------------------------------------
static void later(int k, u32 n, const void *iv) {                     // decrypted piece by piece when asked for: see window()
    u32 m = (n + 4095) >> 12; memcpy(s_win[k].iv[0], iv, 16); for (u32 i = 1; i < m; i++) memcpy(s_win[k].iv[i], s_out[k] + i * 4096 - 16, 16); s_win[k].todo = (1u << m) - 1;
}
static bool fill(int w, u32 cl, u32 blk, u32 *len) {
    u8 *o = s_out[w]; s_win[w].todo = 0;
    if (s_kind == WUA) {
        u32 r = blk / 16; if (blk >= s_nrec * 16) return false;
        if (r / 100 != s_mapat) { s_mapat = ~0u; u32 w = r / 100 * 100, k = s_nrec - w; if (!rd(s_recs + (u64)w * 40, s_map, (k > 100 ? 100 : k) * 40)) return false; s_mapat = r / 100; }
        const u32 *e = &s_map[r % 100 * 10]; const u16 *z = (const u16 *)(e + 2); u64 at = (u64)e[0] << 32 | e[1]; for (u32 i = 0; i < blk % 16; i++) at += z[i] + 1;
        u32 n = z[blk % 16] + 1;
        if (n == BLK) { *len = BLK; return rd(s_base + at, o, BLK); }
        for (int tries = 0; ; tries++) {
            const u8 *p = packed_at(s_base + at, n, blk); if (!p) return false;
            size_t k = ZSTD_decompressDCtx(s_z, o, BLK, p, n); if (!ZSTD_isError(k) && k == BLK) { *len = k; return true; }
            LOG("block %u is damaged: %s", (unsigned)blk, ZSTD_isError(k) ? ZSTD_getErrorName(k) : "too short"); s_rhi = 0; if (tries == 3) return false;     // read it again
        }
    }
    static const u32 zero[4]; u64 at = s_cl[cl].at + (u64)blk * BLK;
    if (s_cl[cl].mode == 2) {                                        // 1 KB of hashes, then data that starts from one of them
        if (!raw(at, s_in, BLK)) return false;
        static u8 h[16]; static u32 hb[12] __attribute__((aligned(32))); u32 a = 20 * (blk & 15), a0 = a & ~15;       // 16 bytes of it are needed: done here sooner than asked for
        memcpy(hb, s_in + a0, 48); soft((u8 *)hb, 48, s_key, a0 ? s_in + a0 - 16 : (const u8 *)zero); memcpy(h, (u8 *)hb + (a - a0), 16);
        memcpy(o, s_in + 1024, BLK - 1024); later(w, BLK - 1024, h); *len = BLK - 1024; return true;
    }
    u32 iv[4] = { cl << 16 }; if (blk && !raw(at - 16, (u8 *)iv, 16)) return false;
    u32 n = BLK; if (at + n > s_size) n = (s_size - at) & ~15; if (!n || !raw(at, o, n)) return false;
    later(w, n, iv); *len = n; return true;
}
static const u8 *window(u32 cl, u32 blk, u32 *len, u32 in, u32 n) {
    int k = 0; for (int i = 0; i < NWIN; i++) { if (s_win[i].len && s_win[i].cl == cl && s_win[i].blk == blk) { k = i; goto got; } if (s_win[i].used < s_win[k].used) k = i; }
    s_win[k].len = 0; u32 n_ = 0; if (!fill(k, cl, blk, &n_)) return NULL;
    s_win[k].cl = cl; s_win[k].blk = blk; s_win[k].len = n_;
got: s_win[k].used = ++s_clock; *len = s_win[k].len;
    if (s_win[k].todo && in < *len && n) {
        if (n > *len - in) n = *len - in;
        for (u32 i = in >> 12, e = (in + n - 1) >> 12; i <= e; ) {
            if (!(s_win[k].todo >> i & 1)) { i++; continue; }
            u32 j = i; while (j <= e && s_win[k].todo >> j & 1) s_win[k].todo &= ~(1u << j++);
            u32 to = j * 4096 < *len ? j * 4096 : *len; aes(s_out[k] + i * 4096, to - i * 4096, s_key, (const u8 *)s_win[k].iv[i]); i = j;
        }
    }
    return s_out[k];
}
// A few KB from somewhere: only they are read and decrypted. Not what goes on where a read before it ended: there a whole piece pays.
static u64 s_ends[8]; static u32 s_nends;
static bool few(u32 cl, u64 at, u32 per, u8 *d, u32 n) {
    if (s_kind != WUD || n > 8192) return false;
    u32 in = at % per, blk = at / per, hole = per == BLK ? 0 : 1024; if (in < 16 || in + n > per) return false;
    for (int i = 0; i < NWIN; i++) if (s_win[i].len && s_win[i].cl == cl && s_win[i].blk == blk) return false;
    bool on = false; u64 me = (u64)cl << 48 | at; for (int i = 0; i < 8; i++) if (s_ends[i] == me) { s_ends[i] = me + n; on = true; } if (on) return false;
    s_ends[s_nends++ & 7] = me + n;
    u64 a = s_cl[cl].at + (u64)blk * BLK + hole + (in & ~15), lo = (a - 16) & ~511ull; u32 m = ((in & 15) + n + 15) & ~15, len = (a + m - lo + 511) & ~511;
    if (lo + len > s_size || !raw(lo, s_in, len)) return false;
    static u8 iv[16]; u8 *q = s_in + (u32)(a - lo); memcpy(iv, q - 16, 16); soft(q, m, s_key, iv); memcpy(d, q + (in & 15), n); return true;
}
static bool read_it(const PakEntry *e, u32 off, void *p, u32 n) {
    u8 *d = p; u64 at = e->off + off; u32 cl = e->cl, per = s_kind == WUD && s_cl[cl].mode == 2 ? BLK - 1024 : BLK;
#ifdef DISCCHECK                                         // the short way against the long one
    { static u8 t[8192]; static u32 good, bad, seen; if (few(cl, at, per, t, n)) { u32 m = n, x = 0; u64 b = at; bool same = true; while (m) { u32 in = b % per, len, k; const u8 *w = window(cl, b / per, &len, in, m); if (!w || in >= len) return false; k = len - in; if (k > m) k = m; if (memcmp(w + in, t + x, k)) same = false; memcpy(d + x, w + in, k); x += k; b += k; m -= k; } if (same) good++; else bad++; if (++seen % 20 == 0 || !same) SYS_Report("DISCCHECK %u good %u bad\n", (unsigned)good, (unsigned)bad); return true; } }
#endif
    if (few(cl, at, per, d, n)) return true;
    while (n) {
        u32 in = at % per, len, k; const u8 *w = window(cl, at / per, &len, in, n); if (!w || in >= len) return false;
        k = len - in; if (k > n) k = n; memcpy(d, w + in, k); d += k; at += k; n -= k;
    }
    return true;
}

// Unpacking needs more stack than some threads of a title have (4 KB): it gets one of its own. One reader at a time (hle_fs.c).
static u8 s_stack[16384] __attribute__((aligned(32)));
static KMutex s_one;                                     // titles read, and so does the swap (vm.c)
static volatile u32 s_wait;
static bool read_part(const PakEntry *e, u32 off, void *p, u32 n) {
    KMutexLock(&s_one);
    register u32 r3 __asm__("r3") = (u32)e, r4 __asm__("r4") = off, r5 __asm__("r5") = (u32)p, r6 __asm__("r6") = n, r7 __asm__("r7") = (u32)(s_stack + sizeof s_stack - 64), r8 __asm__("r8") = (u32)read_it;
    __asm__ volatile("mtctr 8; stw 1, 0(7); stw 1, 16(7); mr 1, 7; bctrl; lwz 1, 16(1)" : "+r"(r3), "+r"(r4), "+r"(r5), "+r"(r6), "+r"(r7), "+r"(r8) :
        : "r0", "r9", "r10", "r11", "r12", "ctr", "lr", "cr0", "cr1", "cr5", "cr6", "cr7", "xer", "memory", "fr0", "fr1", "fr2", "fr3", "fr4", "fr5", "fr6", "fr7", "fr8", "fr9", "fr10", "fr11", "fr12", "fr13");
    bool ok = r3 & 0xff; KMutexUnlock(&s_one); return ok;
}
// A big file is read in parts: a thread that waits for a page (disc_page) has the right of way between them.
bool disc_read(const PakEntry *e, u32 off, void *p, u32 n) {
    do {
        u32 k = BLK - off % BLK; if (k > n) k = n;
        for (int i = 0; s_wait && i < 40; i++) KThreadSleepMs(1);
        if (!read_part(e, off, p, k)) return false;
        off += k; p = (u8 *)p + k; n -= k;
    } while (n);
    return true;
}
bool disc_page(const PakEntry *e, u32 off, void *p, u32 n) {
    PPCIrqState st = PPCIrqLockByMsr(); s_wait++; PPCIrqUnlockByMsr(st);
    bool ok = read_part(e, off, p, n);
    st = PPCIrqLockByMsr(); s_wait--; PPCIrqUnlockByMsr(st); return ok;
}

// ---- lists of files --------------------------------------------------------------------------------------
u32 pak_hash(const char *s) { u32 h = 5381; for (; *s; s++) h = h * 33 ^ (*s >= 'A' && *s <= 'Z' ? *s + 32 : *s); return h; }
PakEntry *pak_find(Title *t, const char *p) { u32 h = pak_hash(p); for (int i = 0; i < t->nent; i++) if (t->ent[i].hash == h && !strcasecmp(t->ent[i].path, p)) return &t->ent[i]; return NULL; }
static bool s_over;                                                  // an update is in the list already: its files win
static bool add(Title *t, const char *path, u32 cl, u64 off, u32 size, bool dir) {
    if (s_over && pak_find(t, path)) return true;
    if ((u32)t->nent == s_nent) return false;
    u32 n = strlen(path) + 1; char *s = room(n); if (!s) return false; memcpy(s, path, n);
    t->ent[t->nent++] = (PakEntry){ .path = s, .off = off, .size = size, .hash = pak_hash(path), .cl = cl, .dir = dir }; return true;
}
static u32 *s_tree; static u8 *s_names; static u32 s_ntree, s_lnames;
static u32 wname(u32 i, char *o) {
    u32 a = s_tree[i * 4] & 0x7fffffff; *o = 0; if (a >= s_lnames) return 0;
    u32 n = s_names[a++]; if (n & 0x80) n = (n & 0x7f) | s_names[a++] << 7;
    if (n > 200 || a + n > s_lnames) return 0;
    memcpy(o, s_names + a, n); o[n] = 0; return n;
}
static bool wwalk(Title *t, u32 dir, char *path, u32 len, int depth) {
    u32 a = s_tree[dir * 4 + 1], n = s_tree[dir * 4 + 2]; if (a > s_ntree || n > s_ntree - a || depth > 12) return false;
    for (u32 i = a; i < a + n; i++) {
        const u32 *e = &s_tree[i * 4]; if (len + 202 > 512) return false;
        path[len] = '/'; u32 k = wname(i, path + len + 1); if (!k) continue; k += len + 1;
        bool file = e[0] >> 31; u32 hi = e[3];                       // high halves: of the size, of the place
        if (!add(t, path, 0, file ? (u64)(hi & 0xffff) << 32 | e[1] : 0, file ? e[2] : 0, !file)) return false;
        if (!file && !wwalk(t, i, path, k, depth + 1)) return false;
        path[len] = 0;
    }
    return true;
}
// Which folder is the game: one with a folder "code". Cemu names them <title id>_v<version>: 0005000e... is an update,
// 0005000c... extras. Other tools use other names, or pack the three folders without one around them.
static bool holds(u32 dir, const char *what) {
    char nm[256]; u32 a = s_tree[dir * 4 + 1], n = s_tree[dir * 4 + 2];
    for (u32 i = a; i < s_ntree && i - a < n; i++) if (!(s_tree[i * 4] >> 31) && wname(i, nm) && !strcasecmp(nm, what)) return true;
    return false;
}
static void look(u32 dir, int depth, int *game, int *up) {
    char nm[256]; wname(dir, nm);
    if (holds(dir, "code")) {
        if (!strncasecmp(nm, "0005000e", 8)) { if (*up < 0) *up = dir; }
        else if (strncasecmp(nm, "0005000c", 8) && *game < 0) *game = dir;
        return;
    }
    u32 a = s_tree[dir * 4 + 1], n = s_tree[dir * 4 + 2]; if (depth > 3) return;
    for (u32 i = a; i < s_ntree && i - a < n; i++) if (i && !(s_tree[i * 4] >> 31)) look(i, depth + 1, game, up);
}
static bool wua(Title *t) {
    struct { u64 o[12]; u8 hash[32]; u64 total; u32 ver, magic; } f;
    s_size = lseek(s_fd, 0, SEEK_END); g_disc_why = "damaged, or not copied completely";
    if (s_size < sizeof f || !rd(s_size - sizeof f, &f, sizeof f) || f.magic != 0x169f52d6 || f.ver != 0x61bf3a01 || f.total != s_size) return false;
    s_kind = WUA; s_base = f.o[0]; s_recs = f.o[2]; s_nrec = f.o[3] / 40; s_mapat = ~0u;
    s_lnames = f.o[5]; s_ntree = f.o[7] / 16; s_nent = s_ntree;
    g_disc_why = "too many files for a Wii"; if (f.o[5] > 1 << 20 || f.o[7] > 1 << 20) return false;
    t->ent = room(s_nent * sizeof(PakEntry)); u32 keep = s_top;
    s_top = g_disc_size - ((f.o[5] + 64 + 31) & ~31) - ((f.o[7] + 31) & ~31); if (!t->ent || s_top < keep || s_top > g_disc_size) return false;
    s_names = room(f.o[5] + 64); s_tree = room(f.o[7]); s_top = keep;    // in use only here, at the far end
    if (!rd(f.o[4], s_names, f.o[5]) || !rd(f.o[6], s_tree, f.o[7])) return false;
    int game = -1, up = -1; look(0, 0, &game, &up);
    if (game < 0) {                                                  // say what there is instead
        g_disc_why = up >= 0 ? "only an update in it, not the game" : "no game in it"; char nm[256]; u32 n = 0;
        for (u32 i = s_tree[1]; i < s_ntree && i - s_tree[1] < s_tree[2] && n < sizeof g_disc_has - 30; i++) if (wname(i, nm)) n += snprintf(g_disc_has + n, sizeof g_disc_has - n, "%s%.24s", n ? ", " : "", nm);
        if (!n) snprintf(g_disc_has, sizeof g_disc_has, "no names (%u entries, %u bytes of names, first %08x %08x %08x)", (unsigned)s_ntree, (unsigned)s_lnames, (unsigned)s_tree[0], (unsigned)s_tree[1], (unsigned)s_tree[2]);
        LOG("in it: %s", g_disc_has); return false;
    }
    char path[512] = ""; g_disc_why = "too many files for a Wii";
    if (up >= 0) { if (!wwalk(t, up, path, 0, 0)) return false; s_over = true; path[0] = 0; LOG("with its update"); }
    bool ok = wwalk(t, game, path, 0, 0); s_over = false; return ok;
}

// Keys come from the owner's console and disc dump, in any of these files:
//   <game>.key beside the image (16 bytes, or 32 digits), /wiiu/common.key (the same), /wiiu/otp.bin (of the console), /wiiu/keys.txt (32 digits a line)
// Which is which does not matter: each is tried.
static u8 (*s_keys)[16]; static u32 s_nkey;
static void keytext(const char *b, int n) {
    for (int i = 0; i < n && s_nkey < 256; ) {
        int k = 0, v[32]; while (k < 32 && i + k < n) { char c = b[i + k]; if (c >= '0' && c <= '9') v[k] = c - '0'; else if ((c | 32) >= 'a' && (c | 32) <= 'f') v[k] = (c | 32) - 'a' + 10; else break; k++; }
        if (k == 32) { for (int j = 0; j < 16; j++) s_keys[s_nkey][j] = v[j * 2] << 4 | v[j * 2 + 1]; s_nkey++; }
        while (i < n && b[i] != '\n') i++;
        i++;
    }
}
static void keyfile(const char *p, u32 at) {
    int f = open(p, O_RDONLY); if (f < 0) return;
    char *b = (char *)s_in; int n = lseek(f, at, SEEK_SET) == at ? read(f, b, BLK - 1) : 0; close(f); if (n < 16) return;
    if ((at || n == 16) && s_nkey < 256) memcpy(s_keys[s_nkey++], b, 16); else { b[n] = 0; keytext(b, n); }
}
static void keys(const char *path) {
    char p[270]; const char *c = strchr(path, ':'), *dot = strrchr(path, '.'), *sl = strrchr(path, '/'); int v = c ? c - path + 1 : 0; s_nkey = 0;
    snprintf(p, sizeof p, "%.*s.key", (int)(dot - path), path); keyfile(p, 0);
    snprintf(p, sizeof p, "%.*s/game.key", (int)(sl - path), path); keyfile(p, 0);
    snprintf(p, sizeof p, "%.*s/wiiu/common.key", v, path); keyfile(p, 0);
    snprintf(p, sizeof p, "%.*s/wiiu/otp.bin", v, path); keyfile(p, 0xe0);
    snprintf(p, sizeof p, "%.*s/wiiu/keys.txt", v, path); keyfile(p, 0);
}
// Reads the list of files of a partition to the far end of our memory. NULL: wrong key, or damaged.
static u32 *fst(u64 part, const u32 *head, const u8 *key) {
    static const u32 zero[4]; u32 size = (head[5] + 31) & ~31; u64 at = part + (u64)head[6] * SECT;
    if (head[5] < 64 || size > 2 << 20 || size > g_disc_size - s_top) return NULL;
    u32 *f = (u32 *)(g_disc_mem + g_disc_size - size); if (!raw(at, (u8 *)f, 32)) return NULL;
    u32 t[8] __attribute__((aligned(32))); memcpy(t, f, 32); u8 *w = s_out[0]; s_win[0].len = 0; memcpy(w, t, 32); aes(w, 32, key, (const u8 *)zero); if (*(u32 *)w != 0x46535400) return NULL;
    if (!raw(at, (u8 *)f, size)) return NULL;
    const u8 *iv = (const u8 *)zero; u32 next[4]; for (u32 i = 0; i < size; i += BLK) { u32 n = size - i < BLK ? size - i : BLK; u8 *p = (u8 *)f + i; memcpy(t, p + n - 16, 16); aes(p, n, key, iv); memcpy(next, t, 16); iv = (u8 *)next; }
    u32 nc = f[2]; if (nc > 4096 || 32 + nc * 32 + 16 > size || f[8 + nc * 8 + 2] > (size - 32 - nc * 32) / 16) return NULL;
    return f;
}
static bool clusters(const u32 *f, u64 part) {
    s_ncl = f[2]; if (!(s_cl = room(s_ncl * sizeof(Cluster)))) return false;
    for (u32 i = 0; i < s_ncl; i++) s_cl[i] = (Cluster){ part + (u64)f[8 + i * 8] * SECT, f[8 + i * 8 + 5] >> 24 };
    for (int i = 0; i < NWIN; i++) s_win[i].len = 0;
    return true;
}
static bool list(Title *t, const u32 *f, u32 size, const char *only, PakEntry *one) {        // all files, or one of them
    const u32 *e = f + 8 + f[2] * 8; u32 n = e[2], end[16], len[16]; const char *names = (const char *)(e + n * 4), *stop = (const char *)f + size; char path[512]; int d = 0;
    end[0] = n; len[0] = 0;
    for (u32 i = 1; i < n; i++) {
        const u32 *x = e + i * 4; while (d && i >= end[d]) d--;
        const char *s = names + (x[0] & 0xffffff); u32 l = 0; while (s + l < stop && s[l]) l++;
        if (s + l >= stop || len[d] + l + 2 > sizeof path) return false;
        path[len[d]] = '/'; memcpy(path + len[d] + 1, s, l + 1); bool dir = x[0] >> 24 & 1; u32 cl = x[3] & 0xffff;
        if (!(x[0] >> 31)) {
            if (!dir && cl >= s_ncl) return false;
            if (!only) { if (!add(t, path, dir ? 0 : cl, dir ? 0 : (u64)x[1] * f[1], dir ? 0 : x[2], dir)) return false; }
            else if (!strcasecmp(path, only)) { *one = (PakEntry){ .off = (u64)x[1] * f[1], .size = x[2], .cl = cl }; return true; }
        }
        if (dir) { if (d == 15) return false; d++; end[d] = x[2]; len[d] = len[d - 1] + l + 1; }
    }
    return !only;
}
static bool wud(Title *t, const char *path) {
    u32 h[8]; g_disc_why = "damaged, or not copied completely"; s_size = lseek(s_fd, 0, SEEK_END); s_wux = false; s_base = 0; s_mapat = ~0u; s_kind = WUD;
    if (s_size < 0x20000 || !rd(0, h, 32)) return false;
    if (h[0] == 0x57555830) {                                            // "WUX0"
        u64 file = s_size; if (le(h[2]) != SECT) return false;
        s_wux = true; s_size = (u64)le(h[5]) << 32 | le(h[4]); s_nrec = (s_size + SECT - 1) / SECT; s_base = (32 + (u64)s_nrec * 4 + SECT - 1) & ~(u64)(SECT - 1); if (s_base >= file) return false;
    }
    if (!raw(2 * SECT, (u8 *)h, 16) || h[0] != 0xcc549eb9) return false;
    s_keys = (u8 (*)[16])room(256 * 16); u8 *tab = room(SECT); if (!s_keys || !tab) return false;
    keys(path); static const u32 zero[4]; u32 dk;
    for (dk = 0; dk < s_nkey; dk++) { if (!raw(3 * SECT, tab, SECT)) return false; aes(tab, SECT, s_keys[dk], (const u8 *)zero); if (*(u32 *)tab == 0xcca6e67b) break; }
    g_disc_why = s_nkey ? "the key of this disc is not among your keys" : "disc images need your keys: /wiiu/keys.txt"; if (dk == s_nkey) return false;
    g_disc_why = "damaged, or not copied completely";
    u32 np = ((u32 *)tab)[7], si = ~0u; if (np > 30) return false;
    #define PART(i) (tab + 0x800 + (i) * 0x80)
    #define PAT(i) ((u64)*(u32 *)(PART(i) + 0x20) * SECT)
    for (u32 i = 0; i < np; i++) if (!memcmp(PART(i), "SI", 2)) si = i;
    if (si == ~0u) return false;
    u32 base = s_top; bool key = false;
    for (u32 g = 0; g < np; g++) if (!memcmp(PART(g), "GM", 2)) {
        s_top = base; if (!raw(PAT(si), (u8 *)h, 32)) return false;
        u32 *f = fst(PAT(si), h, s_keys[dk]); if (!f) return false;
        memcpy(s_key, s_keys[dk], 16); if (!clusters(f, PAT(si))) return false;
        char nm[32]; PakEntry tk; u8 tik[0x200]; snprintf(nm, sizeof nm, "/%02x/title.tik", (unsigned)g);
        if (!list(t, f, h[5], nm, &tk) || tk.size < 0x200 || !disc_read(&tk, 0, tik, sizeof tik)) continue;
        if (!raw(PAT(g), (u8 *)h, 32)) return false;
        u32 iv[4] = { 0 }; memcpy(iv, tik + 0x1dc, 8); s_top = base;
        for (u32 k = 0; k < s_nkey; k++) for (int own = 0; own < 2; own++) {        // the console's common key, or this title's own
            u8 *w = s_out[0]; s_win[0].len = 0; if (own) memcpy(w, s_keys[k], 16); else { memcpy(w, tik + 0x1bf, 16); aes(w, 32, s_keys[k], (u8 *)iv); }
            u8 tkey[16]; memcpy(tkey, w, 16); if (!(f = fst(PAT(g), h, tkey))) continue;
            key = true; memcpy(s_key, tkey, 16); if (!clusters(f, PAT(g))) return false;
            s_nent = f[8 + f[2] * 8 + 2]; t->nent = 0; g_disc_why = "too many files for a Wii"; if (!(t->ent = room(s_nent * sizeof(PakEntry)))) return false;
            if (!list(t, f, h[5], NULL, NULL)) return false;
            if (pak_find(t, "/meta/meta.xml")) return true;
            break;
        }
    }
    g_disc_why = key ? "no game in it" : "the console's common key is not among your keys"; return false;
}

bool disc_is(const char *path) { const char *x = strrchr(path, '.'); return x && (!strcasecmp(x, ".wua") || !strcasecmp(x, ".wux") || !strcasecmp(x, ".wud")); }
u32 disc_used(void) { return s_top; }
void disc_close(void) { if (s_fd >= 0) close(s_fd); s_fd = -1; s_kind = NONE; }
bool disc_open(Title *t, const char *path) {                             // fills in the list of files; false: g_disc_why says why
    disc_close(); g_disc_has[0] = 0; s_top = 0; s_over = false; s_ncl = 0; t->nent = 0; g_disc_why = "no memory"; if (!g_disc_mem) return false;
    const char *x = strrchr(path, '.');
    u32 zn = ZSTD_estimateDCtxSize(); void *z = room(zn); s_in = room(strcasecmp(x, ".wua") ? BLK : RAW); s_rhi = 0; for (int i = 0; i < NWIN; i++) { s_out[i] = room(BLK); s_win[i].len = s_win[i].used = 0; } if (!s_out[NWIN - 1]) return false;
    s_z = ZSTD_initStaticDCtx(z, zn); if (!s_z) return false;
    if ((s_fd = open(path, O_RDONLY)) < 0) { g_disc_why = "cannot be opened"; return false; }
    u32 top = s_top, *tab = room(8192), k = fat_map(s_fd, tab, 2048); s_top = top; if (k) room(k * 4); LOG("%s: in %d pieces", path, (int)k / 2 - 1);
    t->disc = true;
    if (!strcasecmp(x, ".wua") ? wua(t) : wud(t, path)) { g_disc_why = ""; return true; }
    disc_close(); t->nent = 0; return false;
}

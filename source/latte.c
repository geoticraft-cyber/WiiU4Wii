#ifndef DUMPN
#define DUMPN 1200
#endif
// Software Latte: runs a title's own R700 shaders on the CPU. For titles whose
// graphics do not fit hle_gx2.c's direct mapping onto the Wii's GPU. Slow by
// nature, so everything is drawn at a fraction of the resolution.
//   GX2 call -> command (recorded into a display list, or run at once) -> draw()
#ifdef PROF
#include <malloc.h>
unsigned xheap_used(void *heap, unsigned *total);
#endif
#include "cafe.h"
#define GH ((int)g_gh)                                       // lines of the big picture: 432 for 16:9
u32 g_latte_pics;                                            // the title's pictures, drawn or not
static unsigned s_fastn;                                     // terrain drawn without setting anything up (told by PROF)
#include "vm.h"
#include "latte.h"
#include "opt.h"
#include <gx2/enum.h>
#include <gx2/surface.h>
#include <gx2/texture.h>
#include <gx2/shaders.h>
#include <gx2/sampler.h>
#include <gx2/registers.h>
#include <gx2/swap.h>
#include <ogc/cache.h>
#include <math.h>
// The C library's ask twice what kind of number it is, by function calls. The same results, NaN included:
static inline float min_f(float a, float b) { return a < b || b != b ? a : b; }
static inline float max_f(float a, float b) { return a > b || b != b ? a : b; }
#define fminf min_f
#define fmaxf max_f
#include <malloc.h>

typedef union { float f; u32 u; s32 i; } V;
typedef struct { const u8 *img; u16 w, h, pitch, depth; u8 dim, tile, fmt, aa; u16 flags, swz; u32 map; } Surf;     // 6 words
enum { NOP, CB, DB, TEX, SMP, UBLK, UREG, ABUF, SHVS, SHPS, SHFS, SHGS, VIEW, SCIS, DEPTHC, BLENDC, COLORC, ALPHAC, POLYC, MASKC, BCOL, SMASK, POLYO, CLEAR, CLEARD, DRAW, DRAWI, CALL, COPYS, SCAN, RESTART, CTX, NOPS };
typedef struct { const void *key; u32 w, h, div, sw, sh, used, sum; bool depth, wide; void *px; u32 ver; u8 lazy; bool whole, hold; u8 run; u32 pic, seen; s16 bx[4]; } Target;      // bx: the part drawn on since version `seen`, which the GPU has; whole: all of it     // sum: fingerprint of the one draw that made it
static struct {
    Surf cb[8], db, tex[2][18]; u32 smp[2][18][3]; const u8 *ub[2][16]; u32 ublen[2][16]; V ur[2][256][4];
    struct { const u8 *p; u32 size, stride; } ab[16];
    struct { const u32 *prog; u32 size, mode, nsem, outn; u8 sem[32], outid[40]; } vs;
    struct { const u32 *prog; u32 size, in0, cbmask; u16 in[32]; } ps; const u32 *fs; const void *gs;
    float vp[6]; u32 sc[4], depthc, blend[8], colorc, atest, poly, mask, restart; float aref, bcol[4], poff[4];
} L;
static struct { u32 *buf, n, max; } s_dl[3];
#define NTG 72
static struct { const u8 *p; u32 n; } s_mip[2][18];            // mip levels: count | first micro tiled level << 8
static Target s_tg[NTG]; static void *s_heap; static u32 s_frame, s_swaps, s_ndraw, s_ntri, s_npix, s_skipd; static u64 s_t0;
u32 g_latte_skip = 0; extern bool g_latte_due, g_latte_late, g_latte_solid, g_latte_deep, g_latte_computes; extern u8 g_latte_new;
#ifdef PROF
u32 g_prof_lv, g_prof_c[2][2];                              // what each ms goes to: picture or not, busy or idle
#endif
// Who reads a target: something on TV, or only what goes to the GamePad? Judged by
// the last drawn frame, so a chain of GamePad-only copies is found link by link.
// Told apart by size too: titles reuse the memory within a frame.
static struct { const u8 *img; bool tv, pad, wtv, wpad; } s_use[32]; static u32 s_usen;
static void used(const u8 *img, u32 w, bool tv) { img += w; u32 i = 0; while (i < s_usen && s_use[i].img != img) i++; if (i == 32) return; if (i == s_usen) { memset(&s_use[i], 0, sizeof s_use[i]); s_use[s_usen++].img = img; } if (tv) s_use[i].tv = true; else s_use[i].pad = true; }
static bool padonly(const u8 *img, u32 w) { img += w; for (u32 i = 0; i < s_usen; i++) if (s_use[i].img == img) return s_use[i].wpad && !s_use[i].wtv && !s_use[i].tv; return false; }
static void used_next(void) { u32 n = 0; for (u32 i = 0; i < s_usen; i++) if (s_use[i].tv | s_use[i].pad) { s_use[n] = s_use[i]; s_use[n].wtv = s_use[n].tv; s_use[n].wpad = s_use[n].pad; s_use[n].tv = s_use[n].pad = false; n++; } s_usen = n; }
static const u8 *s_scan, *s_drc; static bool s_scanned, s_shown;   // colour buffer shown on TV; handed over in this frame; already copied, as the title goes on drawing on it
static void run(u32 op, const u32 *a, u32 n);

// ---- command stream ---------------------------------------------------------
static u32 core(void) { extern u32 cafe_core(void); return cafe_core(); }
static void cmd(u32 op, const void *a, u32 n) {
    u32 c = core();
    if (!s_dl[c].buf) { run(op, a, n); return; }
    if (s_dl[c].n + n + 1 > s_dl[c].max) { static u32 told; if (!told++) LOG("display list overflow (%u words)", (unsigned)s_dl[c].max); return; }
    u32 *d = s_dl[c].buf + s_dl[c].n; d[0] = 0xCA000000 | op << 16 | n; memcpy(d + 1, a, n * 4); s_dl[c].n += n + 1;
}
#define CMD(op, ...) do { u32 a_[] = { __VA_ARGS__ }; cmd(op, a_, sizeof a_ / 4); } while (0)
static u32 fb(float f) { V v = { .f = f }; return v.u; }
static void play(const u32 *d, u32 words) {
    for (u32 i = 0; i < words; ) { u32 h = d[i]; if (h >> 24 != 0xCA) { if (h) { static u32 told; if (told++ < 4) LOG("odd display list word %08x", (unsigned)h); return; } i++; continue; } run(h >> 16 & 255, d + i + 1, h & 0xffff); i += 1 + (h & 0xffff); }
}

// ---- surfaces ------------------------------------------------------------------
static u32 bits(u32 f) {
    static const u8 b[64] = { [1] = 8, 8, [5] = 16, 16, 16, 16, [10] = 16, 16, 16, 32, 32, 32, 32, 32, [0x14] = 32, 32, 32, 32, 32, 32, 32, 32, 64, 64, 64, 64, [0x22] = 128, 128, [0x31] = 64, 128, 128, 64, 128 };
    return b[f & 63] ? b[f & 63] : 32;
}
static bool bc(u32 f) { f &= 63; return f >= 0x31 && f <= 0x35; }
// Pictures a title writes through a tiling aperture stay plain rows here: it gets the picture itself, and nothing is copied.
static struct { const void *img; u32 n; u16 w, h, pitch, fmt; } s_rows[8]; static u32 s_nrows;
static bool rows_(const GX2Surface *s) {
    for (u32 i = 0; i < 8; i++) if (s_rows[i].img == s->image && s->image) {
        if (s_rows[i].w == s->width && s_rows[i].h == s->height && s_rows[i].pitch == s->pitch && s_rows[i].fmt == s->format) return true;
        s_rows[i].img = NULL; s_nrows--; }                       // other contents at the same place
    return false;
}
static inline bool rows_at(const void *p) { if (s_nrows) for (int i = 0; i < 8; i++) if (p && s_rows[i].img == p) return true; return false; }
static inline u32 tile_of(const GX2Surface *s) { return s_nrows && rows_(s) ? 1 : s->tileMode; }
static Surf mk(const GX2Surface *s, u32 map) {
    return (Surf){ s->image, s->width, s->height, s->pitch, s->depth, s->dim, tile_of(s), s->format & 63, s->aa, s->format >> 8, s->swizzle >> 8 & 7, map };
}
static u32 texel_off(const Surf *s, u32 x, u32 y, u32 z, u32 bpp) {      // byte offset of an element (R700 address library)
    u32 pitch = s->pitch ? s->pitch : s->w, h = bc(s->fmt) ? (s->h + 3) / 4 : s->h;
    #define B(v, b, to) (((v) >> (b) & 1) << (to))
    if (s->tile <= 1 || s->tile == 16) return (y * pitch + x + z * pitch * h) * bpp / 8;
    u32 i;
    if (s->depth == 0xffff) i = B(x,0,0)|B(y,0,1)|B(x,1,2)|B(y,1,3)|B(x,2,4)|B(y,2,5);
    else switch (bpp) {
    case 8:  i = B(x,0,0)|B(x,1,1)|B(x,2,2)|B(y,1,3)|B(y,0,4)|B(y,2,5); break;
    case 16: i = B(x,0,0)|B(x,1,1)|B(x,2,2)|B(y,0,3)|B(y,1,4)|B(y,2,5); break;
    case 64: i = B(x,0,0)|B(y,0,1)|B(x,1,2)|B(x,2,3)|B(y,1,4)|B(y,2,5); break;
    case 128:i = B(y,0,0)|B(x,0,1)|B(x,1,2)|B(x,2,3)|B(y,1,4)|B(y,2,5); break;
    default: i = B(x,0,0)|B(x,1,1)|B(y,0,2)|B(x,2,3)|B(y,1,4)|B(y,2,5);
    }
    u32 el = i * bpp / 8;
    if (s->tile == 2 || s->tile == 3) { h = (h + 7) & ~7; return el + bpp * 8 * ((x >> 3) + (y >> 3) * (pitch >> 3)) + z * pitch * h * bpp / 8; }
    h = (h + 15) & ~15; pitch = (pitch + 31) & ~31;            // whole macro tiles
    u32 pipe = ((y >> 3) ^ (x >> 3)) & 1, bank = (((y >> 5) ^ (x >> 3)) & 1) | (((y >> 4) ^ (x >> 4)) & 1) << 1;
    u32 bp = ((pipe | bank << 1) ^ ((s->swz & 7) + z * 2)) & 7;
    u32 mt = (x >> 5) + (pitch >> 5) * (y >> 4), tot = el + ((mt * (bpp * 64) + z * (pitch * h * bpp / 8)) >> 3);
    return (bp >> 1) << 9 | (bp & 1) << 8 | (tot & 255) | (tot & ~255u) << 3;
}
static bool s_slow; static u32 s_npic;         // pictures drawn
static Target *finds(const Surf *s) {        // depth buffers of different sizes may take turns in the same memory: each is kept
    Target *o = NULL; if (s->img) for (int i = 0; i < NTG; i++) if (s_tg[i].px && s_tg[i].key == s->img) { o = &s_tg[i]; if (o->w == s->w && o->h == s->h) break; } return o; }
static Target *find(const void *k) { for (int i = 0; i < NTG; i++) if (s_tg[i].px && s_tg[i].key == k) return &s_tg[i]; return NULL; }
// Finished lighting maps, by the fingerprint of the draw that made them. A title makes
// a hundred or more for each picture, in a few buffers that take turns, and most are
// what they were a picture ago. If not all fit, those already here stay: with a hundred
// taking turns, making room for the newest would throw out each just before its turn.
static struct { u32 sum, n, used; void *px; } s_lm[192]; static u32 s_lmhit, s_lmnew, s_pic[2];      // s_pic: s_skipd when this picture and the one before began
static bool lm_drop(bool any) { int b = -1; for (int i = 0; i < 192; i++) if (s_lm[i].px && (b < 0 || s_lm[i].used < s_lm[b].used)) b = i; if (b < 0 || (!any && s_lm[b].used > s_pic[1])) return false; xheap_free(s_heap, s_lm[b].px); s_lm[b].px = NULL; return true; }
// The buffer is about to become another map: its memory goes to the shelf as it is, and
// the wanted map's, if we have it, takes its place. True: nothing left to draw.
static bool lm_swap(u32 was, u32 want, Target *t) {
    u32 n = t->sw * t->sh * (t->wide ? 8 : 4); int f = -1, w = -1, d = -1;
    for (int i = 0; i < 192; i++) if (!s_lm[i].px) f = i; else if (s_lm[i].n == n) { if (s_lm[i].sum == want) w = i; if (s_lm[i].sum == was) d = i; }
    if (w >= 0) {
        void *p = s_lm[w].px; s_lm[w].px = NULL; s_lmhit++;
        if (was && d < 0) { s_lm[w].px = t->px; s_lm[w].sum = was; s_lm[w].used = ++s_skipd; } else xheap_free(s_heap, t->px);
        t->px = p; return true;
    }
    s_lmnew++; if (!was || d >= 0) return false;
    if (f < 0) { if (!lm_drop(false)) return false; for (f = 0; s_lm[f].px; f++); }
    void *p = xheap_alloc(s_heap, n, 32); if (!p && lm_drop(false)) p = xheap_alloc(s_heap, n, 32); if (!p) return false;
    s_lm[f].px = t->px; s_lm[f].sum = was; s_lm[f].n = n; s_lm[f].used = ++s_skipd; memset(p, 0, n); t->px = p; return false;
}
// A target nobody drew or read in the last two pictures
// A title that draws its world with sprites (Terraria) has next to no shaders, but seven large layers. What is set aside for
// shaders is then used for those (layers.inc).
#define LAYER (512 * 304 * 4)
static void *s_hx[2]; static bool s_lent;
static void *tg_alloc(u32 n) { void *p = NULL; if (n == LAYER) for (int i = 0; i < 2 && !p; i++) if (s_hx[i]) p = xheap_alloc(s_hx[i], n, 32); return p ? p : xheap_alloc(s_heap, n, 32); }
static void tg_free(void *p) { for (int i = 0; i < 2; i++) if (s_hx[i] && (u32)p - (u32)s_hx[i] < LAYER + 256) { xheap_free(s_hx[i], p); return; } xheap_free(s_heap, p); }
static bool tg_stale(const void *but) { Target *o = NULL; for (int i = 0; i < NTG; i++) { Target *q = &s_tg[i]; if (q->px && q->key != but && q->key != s_scan && q->used <= s_pic[1] && (!o || q->used < o->used)) o = q; } if (!o) return false; tg_free(o->px); o->px = NULL; return true; }
static bool gt_oldest(void); static Target *big_pull(const Surf *s); static void big_decode(Target *t);
static inline const u8 *px8(const Target *t) { if (t->lazy) big_decode((Target *)t); return t->px; }      // a picture of the GPU is only decoded when a value of it is asked for
// Glow, sheets of little moving pictures: what is drawn anew in every picture is drawn in every other one.
static bool held(const Surf *s) {
    Target *t = s->img ? finds(s) : NULL; if (!t || (t->depth && !s_slow) || t->w != s->w || t->h != s->h || (t->w <= 64 && t->h <= 64)) return false;
    if (t->depth && t->w == t->h) { if (t->pic != s_npic) { t->run = s_npic - t->pic < 6 && t->run < 250 ? t->run + 1 : t->run < 250 ? 0 : 6; t->pic = s_npic; t->hold = t->run > 5 && t->run % 3; } return t->hold; }      // shadows: there may be two or three that take turns; drawn every third time
    if (t->pic != s_npic) { t->run = t->pic + 1 == s_npic ? t->run < 200 ? t->run + 1 : t->run : 0; t->pic = s_npic; t->hold = t->run > 5 && s_npic & 1;
#ifdef PROF
        if (s_slow) SYS_Report("HELD %p %ux%u->%ux%u depth %d run %u hold %d\n", t->key, t->w, t->h, t->sw, t->sh, t->depth, (unsigned)t->run, t->hold);
#endif
    } return t->hold;
}
static Target *target(const Surf *s, bool depth) {
    if (!s->img || !s->w || !s->h) return NULL;
    bool wide = !depth && (bits(s->fmt) == 64 || bits(s->fmt) == 128 || s->fmt == 0x10 || s->fmt == 0x16 || s->fmt == 0xe || s->fmt == 6);
    Target *t = finds(s);
    if (t && t->depth && depth && (t->w != s->w || t->h != s->h)) t = NULL;
    if (t && (t->w != s->w || t->h != s->h || t->depth != depth || t->wide != wide)) {
#ifdef PROF
        if (s_slow) SYS_Report("TDROP %p %ux%u depth %d wide %d -> %ux%u depth %d wide %d f%x\n", t->key, t->w, t->h, t->depth, t->wide, s->w, s->h, depth, wide, s->fmt);
#endif
        tg_free(t->px); t->px = NULL; t = NULL; }
    if (!t) {
        u32 div = 1; while (s->w / div > (USE_GX && depth ? g_opt.width / 2 : g_opt.width)) div++;       /* shadows are only looked up at corners */ if (USE_GX && !depth && !wide && s->img != s_scan && s->w * 9 == s->h * 16) while (s->w / div > 80) div++;      // glow, made from the GPU's picture
        if ((SHADE == 2 || USE_GX) && !depth && s->w == s->h && s->w >= 32 && s->w <= 64) div = 2;       // lighting maps: smooth, and there are a hundred of them
        u32 sw = (s->w + div - 1) / div, sh = (s->h + div - 1) / div; void *p = NULL;
        for (;;) {
            Target *old = NULL, *fr = NULL;
            for (int i = 0; i < NTG; i++) { Target *q = &s_tg[i]; if (!q->px) fr = q; else if (q->key != s->img && q->key != s_scan && (!old || q->used < old->used)) old = q; }
            if (fr && (p = tg_alloc(sw * sh * (wide ? 8 : 4)))) { t = fr; break; }
            if (fr && (tg_stale(s->img) || lm_drop(false) || (USE_GX && !g_gpu.size && gt_oldest()) || lm_drop(true))) continue;
            if (!old) { LOG("no room for a %ux%u target", (unsigned)sw, (unsigned)sh); return NULL; }
#ifdef PROF
            if (s_slow) SYS_Report("TOLD %p %ux%u for %p %ux%u slot %d\n", old->key, old->w, old->h, s->img, s->w, s->h, !!fr);
#endif
            tg_free(old->px); old->px = NULL;
        }
        *t = (Target){ s->img, s->w, s->h, div, sw, sh, 0, 0, depth, wide, p }; memset(p, 0, sw * sh * (wide ? 8 : 4));
        if (depth) for (u32 i = 0; i < sw * sh; i++) ((float *)p)[i] = 1;
    }
    t->used = ++s_skipd; t->sum = 0; t->ver = s_skipd; t->whole = true; return t;
}
// What small textures hold, as one number, until the title says it wrote there.
// Titles report every little thing they write. Which 64 KB of memory hold anything of which something is remembered here
// (textures, their sums, blocks of them)? All else can be passed over.
static u32 s_wmap[2048]; static void wm_add(const void *p, u32 n) { for (u32 g = (u32)p >> 16, e = ((u32)p + n - 1) >> 16; n && g <= e; g++) s_wmap[g >> 5] |= 1u << (g & 31); }
static bool wm_any(const void *p, u32 n) { if (!p || n > 8u << 20) return true; for (u32 g = (u32)p >> 16, e = ((u32)p + n - 1) >> 16; n && g <= e; g++) if (s_wmap[g >> 5] >> (g & 31) & 1) return true; return false; }
static struct { const u8 *p; u32 n, sum; } s_ts[64];
static u32 tex_sum(const u8 *p, u32 n) {
    static u32 turn; for (int i = 0; i < 64; i++) if (s_ts[i].p == p && s_ts[i].n == n) return s_ts[i].sum;
    u32 h = 0x811c9dc5; const u32 *q = (const u32 *)p; for (u32 i = 0; i < n / 4; i++) h = (h << 5 | h >> 27) * 5 + q[i]; int i = turn++ & 63; s_ts[i].p = p; s_ts[i].n = n; s_ts[i].sum = h; wm_add(p, n); return h;
}
static void ts_wrote(const u8 *p, u32 n) { for (int i = 0; i < 64; i++) if (!p || (u32)(s_ts[i].p - p) < n || (u32)(p - s_ts[i].p) < s_ts[i].n) s_ts[i].p = NULL; }
static u8 s_enc[1025]; static float s_dec[256], s_unit[256], s_sunit[256];     // 8 bits <-> float, sRGB or not
static u32 clamp255(float v) { return v <= 0 ? 0 : v >= 1 ? 255 : (u32)(v * 255 + .5f); }
// GQR2 and GQR3 hold u8 and u16 without scaling (the title relies on that too): a paired store converts, clamps and packs two at once.
typedef struct { float a, b; } Two;
static inline void st8(u8 *d, const float *c, float k) { asm volatile("psq_l 0,0(%1),0,0; ps_muls0 0,0,%2; ps_add 0,0,%3; psq_st 0,0(%4),0,2" : "=m"(*(u16 *)d) : "b"(c), "f"(k), "f"(.5f), "b"(d), "m"(*(const Two *)c) : "fr0"); }
static inline void st16(u16 *d, const float *c) { asm volatile("psq_l 0,0(%1),0,0; ps_muls0 0,0,%2; psq_st 0,0(%3),0,3" : "=m"(*(u32 *)d) : "b"(c), "f"(4096.f), "b"(d), "m"(*(const Two *)c) : "fr0"); }
static inline void ld16(float *c, const u16 *d) { asm volatile("psq_l 0,0(%1),0,3; ps_muls0 0,0,%2; psq_st 0,0(%3),0,0" : "=m"(*(Two *)c) : "b"(d), "f"(1 / 4096.f), "b"(c), "m"(*(const u32 *)d) : "fr0"); }
static void put(const Target *t, u32 at, const float *c, bool srgb) {
    if (t->wide) { u16 *d = (u16 *)t->px + at * 4; st16(d, c); st16(d + 2, c + 2); return; }
    u8 *d = (u8 *)t->px + at * 4;
    if (srgb) { for (int i = 0; i < 3; i++) d[i] = s_enc[c[i] <= 0 ? 0 : c[i] >= 1 ? 1024 : (int)(c[i] * 1024)]; d[3] = clamp255(c[3]); return; }
    st8(d, c, 255); st8(d + 2, c + 2, 255);
}
static void get(const Target *t, u32 at, float *c, bool srgb) {
    if (t->depth) { c[0] = ((float *)t->px)[at]; c[1] = c[2] = 0; c[3] = 1; return; }
    if (t->wide) { const u16 *d = (u16 *)t->px + at * 4; ld16(c, d); ld16(c + 2, d + 2); return; }
    const u8 *d = px8(t) + at * 4;
    const float *u = srgb ? s_dec : s_unit; c[0] = u[d[0]]; c[1] = u[d[1]]; c[2] = u[d[2]]; c[3] = s_unit[d[3]];
}

// ---- textures ----------------------------------------------------------------------
static float half(u32 h) { u32 e = h >> 10 & 31, m = h & 1023; V v; if (!e) v.f = m * (1 / 16777216.f); else v.u = (e == 31 ? 255 : e + 112) << 23 | m << 13; return h >> 15 ? -v.f : v.f; }
static float mini(u32 v, int mb) { u32 e = v >> mb, m = v & ((1 << mb) - 1); return e ? ldexpf(1 + m / (float)(1 << mb), (int)e - 15) : ldexpf(m / (float)(1 << mb), -14); }
static u32 l16(const u8 *p) { return p[0] | p[1] << 8; }
static u32 l32(const u8 *p) { return __builtin_bswap32(*(const u32 *)p); }
typedef struct { const u8 *key; u8 px[16][4]; } Bc;
static Bc s_bc[512];
static void bcalpha(const u8 *p, u8 (*o)[4], int ch, bool sn) {
    int a[8]; a[0] = sn ? (s8)p[0] + 128 : p[0]; a[1] = sn ? (s8)p[1] + 128 : p[1];
    if (a[0] > a[1]) for (int i = 1; i < 7; i++) a[i + 1] = ((7 - i) * a[0] + i * a[1]) / 7;
    else { for (int i = 1; i < 5; i++) a[i + 1] = ((5 - i) * a[0] + i * a[1]) / 5; a[6] = 0; a[7] = 255; }
    u64 b = 0; for (int i = 7; i > 1; i--) b = b << 8 | p[i];
    for (int i = 0; i < 16; i++, b >>= 3) o[i][ch] = a[b & 7];
}
static const u8 *bcfetch(const u8 *p, u32 fmt, u32 sub, bool sn) {
    Bc *e = &s_bc[((u32)p >> 3 ^ (u32)p >> 12) & 511];
    if (e->key != p) {
        e->key = p; wm_add(p, 16); const u8 *c = p + (fmt == 0x32 || fmt == 0x33 ? 8 : 0);
        if (fmt <= 0x33) {
            u32 c0 = l16(c), c1 = l16(c + 2), ix = l32(c + 4); int q[4][4];
            for (int i = 0; i < 2; i++) { u32 v = i ? c1 : c0; q[i][0] = (v >> 11) * 255 / 31; q[i][1] = (v >> 5 & 63) * 255 / 63; q[i][2] = (v & 31) * 255 / 31; q[i][3] = 255; }
            bool four = c0 > c1 || fmt != 0x31;
            for (int k = 0; k < 3; k++) { q[2][k] = four ? (2 * q[0][k] + q[1][k]) / 3 : (q[0][k] + q[1][k]) / 2; q[3][k] = four ? (q[0][k] + 2 * q[1][k]) / 3 : 0; }
            q[2][3] = 255; q[3][3] = four ? 255 : 0;
            for (int i = 0; i < 16; i++, ix >>= 2) for (int k = 0; k < 4; k++) e->px[i][k] = q[ix & 3][k];
            if (fmt == 0x32) for (int i = 0; i < 16; i++) e->px[i][3] = (p[i / 2] >> (i & 1) * 4 & 15) * 17;
            if (fmt == 0x33) bcalpha(p, e->px, 3, false);
        } else { for (int i = 0; i < 16; i++) { e->px[i][1] = e->px[i][2] = 0; e->px[i][3] = 255; } bcalpha(p, e->px, 0, sn); if (fmt == 0x35) bcalpha(p + 8, e->px, 1, sn); }
    }
    return e->px[sub];
}
static void texel(const Surf *s, u32 x, u32 y, u32 z, float *o) {
    bool srgb = s->flags & 4, sn = s->flags & 2, in = s->flags & 1; u32 f = s->fmt, bp = bits(f);
    o[0] = o[1] = o[2] = 0; o[3] = 1;
    if (bc(f)) {
        const u8 *q = bcfetch(s->img + texel_off(s, x >> 2, y >> 2, z, bp), f, (x & 3) | (y & 3) << 2, sn);
        if (sn) { o[0] = (q[0] - 128) * (1 / 127.f); o[1] = (q[1] - 128) * (1 / 127.f); return; }
        if (srgb) { o[0] = s_dec[q[0]]; o[1] = s_dec[q[1]]; o[2] = s_dec[q[2]]; } else for (int i = 0; i < 3; i++) o[i] = q[i] * (1 / 255.f);
        o[3] = q[3] * (1 / 255.f); return;
    }
    const u8 *p = s->img + texel_off(s, x, y, z, bp); u32 v; (void)in;
    #define N8(b) (sn ? (s8)(b) * (1 / 127.f) : (b) * (1 / 255.f))
    switch (f) {
    case 0x01: o[0] = N8(p[0]); break;
    case 0x02: o[0] = (p[0] & 15) / 15.f; o[1] = (p[0] >> 4) / 15.f; break;
    case 0x05: o[0] = l16(p) / 65535.f; break;
    case 0x06: o[0] = half(l16(p)); break;
    case 0x07: o[0] = N8(p[0]); o[1] = N8(p[1]); break;
    case 0x08: v = l16(p); o[0] = (v & 31) / 31.f; o[1] = (v >> 5 & 63) / 63.f; o[2] = (v >> 11) / 31.f; break;
    case 0x0a: v = l16(p); o[0] = (v & 31) / 31.f; o[1] = (v >> 5 & 31) / 31.f; o[2] = (v >> 10 & 31) / 31.f; o[3] = v >> 15; break;
    case 0x0b: v = l16(p); for (int i = 0; i < 4; i++) o[i] = (v >> i * 4 & 15) / 15.f; break;
    case 0x0e: case 0x0d: { V k = { .u = l32(p) }; o[0] = k.f; break; }
    case 0x0f: o[0] = l16(p) / 65535.f; o[1] = l16(p + 2) / 65535.f; break;
    case 0x10: o[0] = half(l16(p)); o[1] = half(l16(p + 2)); break;
    case 0x11: o[0] = (l32(p) & 0xffffff) / 16777215.f; break;
    case 0x16: v = l32(p); o[0] = mini(v & 2047, 6); o[1] = mini(v >> 11 & 2047, 6); o[2] = mini(v >> 22, 5); break;
    case 0x19: v = l32(p); o[0] = (v & 1023) / 1023.f; o[1] = (v >> 10 & 1023) / 1023.f; o[2] = (v >> 20 & 1023) / 1023.f; o[3] = (v >> 30) / 3.f; break;
    case 0x1f: for (int i = 0; i < 4; i++) o[i] = l16(p + 2 * i) / 65535.f; break;
    case 0x20: for (int i = 0; i < 4; i++) o[i] = half(l16(p + 2 * i)); break;
    case 0x22: case 0x23: for (int i = 0; i < 4; i++) { V k = { .u = l32(p + 4 * i) }; o[i] = k.f; } break;
    default: if (srgb) { o[0] = s_dec[p[0]]; o[1] = s_dec[p[1]]; o[2] = s_dec[p[2]]; o[3] = p[3] * (1 / 255.f); } else for (int i = 0; i < 4; i++) o[i] = N8(p[i]);
    }
}
static int wrap(int x, int n, u32 m) {
    if (m == 0) { x %= n; return x < 0 ? x + n : x; }
    if (m == 1) { x %= 2 * n; if (x < 0) x += 2 * n; return x < n ? x : 2 * n - 1 - x; }
    return x < 0 ? 0 : x >= n ? n - 1 : x;
}
// A texture as the current draw sees it, worked out on first use: where every mip
// level is, how its texels are laid out and how one becomes four floats.
enum { K_ANY, K_BC, K_RGBA, K_R8, K_RG8, K_T8, K_TW, K_TZ };
typedef struct { const u8 *img; int w, h; float fw, fh; u32 pit, mt; u8 tile; } Lv;
typedef struct { bool ok, fast, ident; u8 kind, nlev, swz, bpp, wu, wv, m[8]; int mw, mh; const Surf *s; const u32 *sm; const Target *t; const float *tab, *tabw; const u16 *tx, *ty; float tu, tv; Lv l[5]; } Tx;
static Tx s_tx[2][18];
static u16 s_tilx[5][8], s_tily[5][8];                       // byte offset inside a micro tile, by log2 of the element size
static u32 pow2up(u32 v) { u32 p = 1; while (p < v) p <<= 1; return p; }
static bool level(const Surf *s, u32 n, u32 sw, u32 l, u32 *off, Lv *o) {   // laid out as the address library does it; *off runs along
    u32 bp = bits(s->fmt), b = bc(s->fmt), w = pow2up(s->w >> l ? s->w >> l : 1), h = pow2up(s->h >> l ? s->h >> l : 1), ew = b ? (w + 3) / 4 : w, eh = b ? (h + 3) / 4 : h, tile = l >= sw ? 2 : s->tile;
    if (l >= n || tile < 2 || tile == 16) return false;
    u32 pa = tile < 4 ? 256 / bp : 32 * (32 / bp), ha = tile < 4 ? 8 : 16; if (pa < 8) pa = 8; if (tile >= 4 && pa < 32) pa = 32;
    ew = (ew + pa - 1) & ~(pa - 1); eh = (eh + ha - 1) & ~(ha - 1);
    o->w = s->w >> l ? s->w >> l : 1; o->h = s->h >> l ? s->h >> l : 1; o->img = (const u8 *)*off; o->tile = tile; o->pit = tile < 4 ? ew >> 3 : ew >> 5; o->mt = bp * 8; *off += ew * eh * bp / 8; return true;
}
static Tx *tx_bind(int st, u32 u) {
    Tx *x = &s_tx[st][u]; const Surf *s = &L.tex[st][u]; memset(x, 0, sizeof *x); x->ok = true; x->s = s; if (!s->img) return x;
    for (int i = 0; i < 4; i++) { u32 m = s->map >> (24 - 8 * i) & 7; x->m[i] = m < 4 ? m : m == 5 ? 5 : 4; }
    if (s->fmt == 1) for (int i = 0; i < 4; i++) if (x->m[i] == 3) x->m[i] = 0;                  // one channel: it is also what is read as alpha (fonts)
    x->m[4] = 4; x->m[5] = 5;
    x->nlev = 1; x->l[0].img = s->img; x->l[0].w = s->w; x->l[0].h = s->h ? s->h : 1; x->tu = x->tv = 1; x->tab = s->flags & 4 ? s_dec : s->flags & 2 ? s_sunit : s_unit; x->tabw = s->flags & 2 ? s_sunit : s_unit;
    Target *t = USE_GX ? big_pull(s) : NULL; if (!t) t = finds(s);
    if (t && t->sw) { t->used = ++s_skipd; x->t = t; used(s->img, s->w, true); x->kind = t->depth ? K_TZ : t->wide ? K_TW : K_T8; x->tab = s->flags & 4 ? s_dec : s_unit; x->tabw = s_unit; x->l[0].w = t->sw; x->l[0].h = t->sh; x->tu = t->sw / (float)s->w; x->tv = t->sh / (float)s->h; }
    else if (padonly(s->img, s->w)) used(s->img, s->w, true);                // left undrawn, wrongly: draw it from now on
    else if (s->tile > 1 && s->tile != 16 && s->depth != 0xffff && (bc(s->fmt) || s->fmt == 0x1a || s->fmt == 1 || s->fmt == 7)) {
        u32 bp = bits(s->fmt), p = s->pitch ? s->pitch : s->w, k = 0; while (8u << k < bp) k++;
        x->kind = s->fmt == 0x1a ? K_RGBA : s->fmt == 1 ? K_R8 : s->fmt == 7 ? K_RG8 : K_BC; x->tx = s_tilx[k]; x->ty = s_tily[k]; x->swz = s->swz & 7; x->bpp = bp; Lv *l = &x->l[0]; l->tile = s->tile; l->mt = bp * 8; l->pit = s->tile < 4 ? p >> 3 : (p + 31) >> 5;
        if (st && s_mip[st][u].n & 0xfe) { u32 off = (u32)s_mip[st][u].p; while (x->nlev < 5 && level(s, s_mip[st][u].n & 255, s_mip[st][u].n >> 8, x->nlev, &off, &x->l[x->nlev])) x->nlev++; }
    }
    x->mw = x->l[0].w & (x->l[0].w - 1) ? 0 : 1; x->mh = x->l[0].h & (x->l[0].h - 1) ? 0 : 1;
    for (int i = 0; i < x->nlev; i++) { x->l[i].fw = x->l[i].w; x->l[i].fh = x->l[i].h; }
    x->fast = x->kind != K_ANY && x->kind != K_TZ && s->dim == 1 && s->depth <= 1 && !(x->kind == K_BC && s->flags & 2); x->ident = !memcmp(x->m, "\0\1\2\3", 4); return x;
}
static inline const u8 *tiled(const Tx *t, const Lv *l, u32 x, u32 y) {       // = texel_off for one slice
    u32 el = t->tx[x & 7] | t->ty[y & 7]; if (l->tile < 4) return l->img + el + l->mt * ((x >> 3) + (y >> 3) * l->pit);
    u32 bp = ((((y >> 3) ^ (x >> 3)) & 1) | (((y >> 5) ^ (x >> 3)) & 1) << 1 | (((y >> 4) ^ (x >> 4)) & 1) << 2) ^ t->swz;
    u32 tot = el + ((x >> 5) + l->pit * (y >> 4)) * l->mt; return l->img + ((bp >> 1) << 9 | (bp & 1) << 8 | (tot & 255) | (tot & ~255u) << 3);
}
static inline int ifloor(float f) { return (int)((double)f + 1073741824.0) - 1073741824; }
static inline int wrapf(int x, int n, u32 m, int p2) { if ((u32)x < (u32)n) return x; if (m == 0 && p2) return x & (n - 1); return wrap(x, n, m); }
typedef struct { u8 op, st, unit, su, ct, simple, ident, in[4], out[4]; const V *r; V *d; int px, py, cx, cy; float pu, pv, cu, cv, du, dv, eu, ev; } Tex;     // a texture instruction; the rest: where it sampled last
static int s_px, s_py; static float s_step = 1;                 // the pixel; how many pixels one step to the left is
// r: x y z w, then 0 and 1 for the swizzles
static void fetch(const Tx *t, const Lv *l, int x, int y, u32 z, float *r) {
    const u8 *q;
    switch (t->kind) {
    case K_BC: q = tiled(t, l, x >> 2, y >> 2); if (z) q += texel_off(t->s, x >> 2, y >> 2, z, t->bpp) - (q - l->img); q = bcfetch(q, t->s->fmt, (x & 3) | (y & 3) << 2, t->s->flags & 2);
        if (t->s->flags & 2) { r[0] = (q[0] - 128) * (1 / 127.f); r[1] = (q[1] - 128) * (1 / 127.f); r[2] = 0; r[3] = 1; return; } break;
    case K_RGBA: q = tiled(t, l, x, y); if (z) q += texel_off(t->s, x, y, z, t->bpp) - (q - l->img); break;
    case K_R8: case K_RG8: q = tiled(t, l, x, y); if (z) q += texel_off(t->s, x, y, z, t->bpp) - (q - l->img); r[0] = t->tabw[q[0]]; r[1] = t->kind == K_RG8 ? t->tabw[q[1]] : 0; r[2] = 0; r[3] = 1; return;
    case K_T8: q = px8(t->t) + (y * t->t->sw + x) * 4; break;
    case K_TW: case K_TZ: get(t->t, y * t->t->sw + x, r, false); return;
    default: texel(t->s, x, y, z, r); return;
    }
    r[0] = t->tab[q[0]]; r[1] = t->tab[q[1]]; r[2] = t->tab[q[2]]; r[3] = t->tabw[q[3]];
}
static void lod(Tex *i, float u, float v) {                   // how far the coordinates move per pixel, from the neighbours to the left and above
    if (i->py == s_py && i->px == s_px - 1) { i->du = fabsf(u - i->pu) * s_step; i->dv = fabsf(v - i->pv) * s_step; }
    if (i->cx == s_px && i->cy == s_py - 1) { i->eu = fabsf(u - i->cu); i->ev = fabsf(v - i->cv); }
    if (i->py != s_py || i->cx == s_px) { i->cx = s_px; i->cy = s_py; i->cu = u; i->cv = v; }
    i->px = s_px; i->py = s_py; i->pu = u; i->pv = v;
}
static bool s_bake;
static void sample(Tex *i, const V *c, float *r) {
#ifdef PROF
    extern u32 g_nsm; g_nsm++;
#endif
    Tx *t = &s_tx[i->st][i->unit]; if (!t->ok) tx_bind(i->st, i->unit);
    const Surf *s = t->s; r[0] = r[1] = r[2] = 0; r[3] = 1; if (!s->img) { r[0] = r[1] = r[2] = 1; return; }
    const Lv *l = &t->l[0]; int x, y; u32 z = 0; const u32 *sm = L.smp[i->st][i->su];
    if (i->op == 3) { x = c[0].i; y = c[1].i; if (s->dim == 5 || s->dim == 2) z = c[2].i; if (t->t) { x = x * l->w / s->w; y = y * l->h / s->h; } }
    else {
        float u = c[0].f, v = c[1].f; if (s->dim == 3) { u -= 1; v -= 1; z = (u32)(c[2].f + .5f) % 6; } else if (s->dim == 5) z = (u32)(c[2].f + .5f); else if (s->dim == 2) z = (u32)((c[2].f - floorf(c[2].f)) * s->depth);
        if (!(fabsf(u) < 1e6f)) u = 0; if (!(fabsf(v) < 1e6f)) v = 0;
        if (s_bake) l = &t->l[t->nlev > 2 ? 2 : t->nlev - 1]; else if (t->nlev > 1 && (i->ct & 3) == 3) {
            lod(i, u, v); float du = i->du > i->eu ? i->du : i->eu, dv = i->dv > i->ev ? i->dv : i->ev; V d; d.f = du * l->w > dv * l->h ? du * l->w : dv * l->h; d.f *= 1.4142f;
            int n = (int)(d.u >> 23) - 127; if (n > 0) l = &t->l[n < t->nlev ? n : t->nlev - 1];
        }
        x = ifloor(i->ct & 1 ? u * l->w : u * t->tu); y = ifloor(i->ct & 2 ? v * l->h : v * t->tv);
    }
    if (s->dim == 0) y = 0;
    x = wrapf(x, l->w, sm[0] & 7, t->mw); y = wrapf(y, l->h, sm[0] >> 3 & 7, t->mh);
    if (z >= s->depth && s->depth) z = s->depth - 1;
    fetch(t, l, x, y, z, r);
    if (i->op >= 0x18 && i->op < 0x20) { float k = c[3].f; u32 fn = sm[0] >> 26 & 7; float d = r[0]; r[0] = r[1] = r[2] = r[3] = fn == 0 ? 0 : fn == 7 ? 1 : (fn & 1 && k < d) || (fn & 2 && k == d) || (fn & 4 && k > d); }
}
#ifdef WATCH       // is our idea of the mip layout the title's? offsets must agree, and each level must look like level 0 shrunk
static void mip_check(const GX2Surface *f) {
    static const void *seen[256]; static u32 n, bad, pix; if (f->mipLevels < 2 || !f->mipmaps || f->dim != 1 || n == 256 || find(f->image)) return; for (u32 i = 0; i < n; i++) if (seen[i] == f->image) return; seen[n++] = f->image;
    Surf s = mk(f, 0x00010203); u32 off = 0, sw = f->swizzle >> 16 & 255; Lv l; Tx t = { .s = &s, .kind = K_BC, .swz = s.swz & 7, .bpp = bits(s.fmt), .tab = s_unit, .tabw = s_unit }; u32 k = 0; while (8u << k < t.bpp) k++; t.tx = s_tilx[k]; t.ty = s_tily[k];
    if (s.fmt == 0x1a) t.kind = K_RGBA; else if (!bc(s.fmt)) return; if (s.flags & 2) return; float worst = 0; int wl = 0; s.flags = 0;
    for (u32 i = 1; i < 5 && level(&s, f->mipLevels, sw, i, &off, &l); i++) {
        if (i > 1 && (u32)l.img != f->mipLevelOffset[i - 1]) { bad++; SYS_Report("MIP %08x %ux%u f%x tile %u sw %u level %u at %x, title says %x\n", (unsigned)f->image, s.w, s.h, s.fmt, s.tile, (unsigned)sw, (unsigned)i, (unsigned)l.img, (unsigned)f->mipLevelOffset[i - 1]); break; }
        l.img = (const u8 *)f->mipmaps + (u32)l.img; if (l.w < 4 || l.h < 4) break; float e = 0; u32 g = 1 << i;
        for (int q = 0; q < 16; q++) { u32 x = (q & 3) * l.w / 4, y = (q >> 2) * l.h / 4; float a[4], b[4] = { 0 }, c[4]; fetch(&t, &l, x, y, 0, a); for (u32 m = 0; m < g; m++) for (u32 o = 0; o < g; o++) { texel(&s, x * g + m, y * g + o, 0, c); for (int h = 0; h < 4; h++) b[h] += c[h] / (g * g); } for (int h = 0; h < 4; h++) e += fabsf(a[h] - b[h]) / 64; }
        if (e > worst) { worst = e; wl = i; }
    }
    if (worst > .08f) pix++; if (worst > .08f || n % 32 == 0) SYS_Report("MIP check %u: %08x %ux%u f%x tile %u sw %u worst level %d differs %.3f; so far %u bad offsets, %u bad pictures\n", (unsigned)n, (unsigned)f->image, s.w, s.h, s.fmt, s.tile, (unsigned)sw, wl, worst, (unsigned)bad, (unsigned)pix);
}
#endif

// ---- R700 shaders --------------------------------------------------------------------
typedef struct { const V *p; u8 neg, abs, rel; } Src;
#define INGPR(p_, st_) ((u32)((p_) - &s_R[st_][0][0]) < 640)
typedef struct { Src s[3]; V *d; u8 op, op3, n, unit, chan, last, omod, clamp, wm, exec, idx, drel; } Alu;
typedef struct { V *d; const V *s[4]; u8 m; } Exp;            // export: destination, source of each component, components written
typedef struct { u8 type, op, pop; bool nof; u16 addr, n; Alu *a; u32 w0, w1; u8 kb[2], km[2]; u16 ka[2]; V *kc; u32 (*code)(u32); union { Tex *t; Exp *x; }; } Cf;
typedef struct { Tex *pick, *pick2, *flat; u8 mode, amode, sel, sel2, one; bool cut, pure, bent, wide; } Choice;
#define NTW 8                                                       // twins of one shader: one for each pair of textures asked about
typedef struct { const void *key; u32 len, sum; int st, ncf; u8 use[12]; u32 ur[8]; bool rel, konst; Cf *cf; void (*all)(void); Choice p; bool fork; u8 nw; u32 way[6]; void (*wfn[6])(void); void (*pos)(void), (*wpos[6])(void); u32 preg, wreg[6]; void (*tw[NTW])(void); const void *twa[NTW], *twb[NTW]; u8 twn; } Sh;       // pos: only the position, from the inputs in preg (one bit each).       // fork: it branches, but only on uniforms: compiled for each way through       // use: pixel inputs read, xy | zw << 1; ur: uniform registers read; rel: anything indexed; konst: same answer for every pixel
enum { C_ALU, C_TEX, C_VTX, C_EXP, C_CTL };
static V s_R[2][160][4], s_pv[5], s_ar[4], s_out[8][4], s_par[33][4], s_poso[4];
static const V k_const[8] = { { .f = 0 }, { .f = 1 }, { .u = 1 }, { .i = -1 }, { .f = .5f } };
#define NSH 512
static Sh s_sh[NSH]; static u8 *s_ar0, *s_arp, *s_are; static u32 s_shn;   // decoded shaders live in an arena, thrown away as a whole when full
static void *take(u32 n) { n = (n + 7) & ~7; if (s_are - s_arp < (s32)n) return NULL; void *p = s_arp; s_arp += n; memset(p, 0, n); return p; }
static bool s_kill; static u32 s_badop[8];
static u32 pw(const void *p, u32 i) { return __builtin_bswap32(((const u32 *)p)[i]); }

static bool trans_only(u32 op) { return op >= 0x60 && op < 0x80 && !(op >= 0x70 && op <= 0x72); }     // shifts also run in the vector units on R700
static void *taketop(u32 n) { n = (n + 7) & ~7; if (s_are - s_arp < (s32)n) return NULL; s_are -= n; memset(s_are, 0, n); return s_are; }   // decoded arithmetic: from the other end, given back once compiled
static Alu *dec_alu(const void *pr, u32 at, u32 n, int st, V *kc, u32 *cnt) {
    u32 na = 0; Alu *out = taketop((n + 1) * sizeof(Alu)); if (!out) return NULL;
    V (*R)[4] = s_R[st];
    for (u32 i = 0; i < n; ) {
        u32 g0 = na, lits = 0; int lastc = -1;
        for (;;) {
            u32 a = pw(pr, 2 * (at + i)), b = pw(pr, 2 * (at + i) + 1); i++;
            Alu *q = &out[na++]; memset(q, 0, sizeof *q);
            q->op3 = (b >> 15 & 7) != 0; q->op = q->op3 ? b >> 13 & 31 : b >> 7 & 0x7ff; q->chan = b >> 29 & 3; q->last = a >> 31; q->clamp = b >> 31; q->idx = a >> 26 & 7;
            q->d = &R[b >> 21 & 127][q->chan]; q->drel = b >> 28 & 1; q->n = q->op3 ? 3 : 2;
            if (q->op3) q->wm = 1; else { q->wm = b >> 4 & 1; q->exec = b >> 2 & 3; q->omod = b >> 5 & 3; q->s[0].abs = b & 1; q->s[1].abs = b >> 1 & 1; }
            u32 sel[3] = { a & 511, a >> 13 & 511, b & 511 }, ch[3] = { a >> 10 & 3, a >> 23 & 3, b >> 10 & 3 }, ng[3] = { a >> 12 & 1, a >> 25 & 1, b >> 12 & 1 }, rl[3] = { a >> 9 & 1, a >> 22 & 1, b >> 9 & 1 };
            if ((!q->op3 && trans_only(q->op)) || q->chan <= lastc) q->unit = 4; else { q->unit = q->chan; lastc = q->chan; }
            for (int k = 0; k < q->n; k++) {
                Src *s = &q->s[k]; u32 e = sel[k]; s->neg = ng[k]; s->rel = rl[k] ? 1 + (q->idx & 3) : 0;                // by which index, + 1
                if (e < 128) s->p = &R[e][ch[k]];
                else if (e < 192) s->p = kc ? &kc[(e - 128) * 4 + ch[k]] : &k_const[0];
                else if (e >= 256) s->p = &L.ur[st][e - 256][ch[k]];
                else if (e == 253) { s->p = NULL; s->rel = ch[k]; if (ch[k] / 2 + 1 > lits) lits = ch[k] / 2 + 1; }
                else if (e == 254) s->p = &s_pv[ch[k]]; else if (e == 255) s->p = &s_pv[4];
                else s->p = &k_const[e == 249 ? 1 : e == 250 ? 2 : e == 251 ? 3 : e == 252 ? 4 : 0];
            }
            if (q->last || i >= n) { q->last = 1; break; }
        }
        if (lits) {                                             // literals: keep host-order copies
            V *l = take(16); if (!l) return NULL; for (u32 k = 0; k < lits * 2; k++) l[k].u = pw(pr, 2 * (at + i) + k); i += lits;
            for (u32 k = g0; k < na; k++) for (int j = 0; j < 3; j++) if (j < out[k].n && !out[k].s[j].p) { out[k].s[j].p = &l[out[k].s[j].rel]; out[k].s[j].rel = 0; }
        }
    }
    *cnt = na; return out;
}
static u32 *s_jpool, *s_jstart, *s_je0;
static u32 (*jit(const Alu *q, u32 n, int st))(u32);
static void reads(Sh *s) {                                        // which inputs does it look at? the others need no interpolation
    memset(s->use, 0, sizeof s->use); const V *r = &s_R[s->st][0][0]; bool all = false, indexed = false;
    #define SEE(p) do { u32 i_ = (p) - r; if (i_ < 48) s->use[i_ >> 2] |= i_ & 2 ? 2 : 1; } while (0)
    for (int i = 0; i < s->ncf; i++) { const Cf *c = &s->cf[i];
        if (c->type == C_ALU) for (u32 k = 0; k < c->n; k++) for (int j = 0; j < c->a[k].n; j++) { SEE(c->a[k].s[j].p); if (c->a[k].s[j].rel) { if (INGPR(c->a[k].s[j].p, s->st)) all = true; indexed = true; } }
        if (c->type == C_TEX) for (u32 k = 0; k < c->n; k++) for (int j = 0; j < 4; j++) if (c->t[k].in[j] < 4) SEE(c->t[k].r + c->t[k].in[j]);
        if (c->type == C_TEX || c->type == C_VTX) for (u32 k = 0; k < c->n; k++) if (c->type == C_VTX || c->t[k].op < 2) SEE(&r[(pw(s->key, 2 * (c->addr + 2 * k)) >> 16 & 127) * 4 + (pw(s->key, 2 * (c->addr + 2 * k)) >> 24 & 3)]);
        if (c->type == C_EXP) for (u32 k = 0; k < c->n; k++) for (int j = 0; j < 4; j++) if (c->x[k].d) SEE(c->x[k].s[j]);
    }
    if (all) memset(s->use, 3, sizeof s->use);
    // Straight code without textures that reads no register before writing it: always the same answer.
    u32 set[20] = { 0 }; s->konst = !all && !indexed;
    #define HAS(p) do { u32 i_ = (p) - r; if (i_ < 640 && !(set[i_ >> 5] >> (i_ & 31) & 1)) s->konst = false; } while (0)
    for (int i = 0; i < s->ncf && s->konst; i++) { const Cf *c = &s->cf[i];
        if (c->type == C_TEX || c->type == C_VTX || (c->type == C_CTL && c->op) || (c->type == C_ALU && c->op != 8)) s->konst = false;
        if (c->type == C_ALU) for (u32 k = 0, g = 0; k < c->n; k++) { const Alu *q = &c->a[k]; if (q->drel || (!q->op3 && q->exec & 1)) s->konst = false; for (int j = 0; j < q->n; j++) HAS(q->s[j].p);
            if (q->last) for (; g <= k; g++) if (c->a[g].wm) { u32 x = c->a[g].d - r; if (x < 640) set[x >> 5] |= 1u << (x & 31); } }
        if (c->type == C_EXP) for (u32 k = 0; k < c->n; k++) for (int j = 0; j < 4; j++) if (c->x[k].d && c->x[k].m >> j & 1) HAS(c->x[k].s[j]);
    }
}
static u32 s_live[20];                                            // bit per GPR component read elsewhere
static void live(const Sh *s, int me) {                           // which registers must be in memory after clause `me`: those anyone else may read
    const V *r = &s_R[s->st][0][0]; memset(s_live, 0, sizeof s_live); u32 set[20] = { 0 };
    #define LIVE(p) do { u32 i_ = (p) - r; if (i_ < 640) s_live[i_ >> 5] |= 1u << (i_ & 31); } while (0)
    for (int i = 0; i < s->ncf; i++) { const Cf *c = &s->cf[i];
        if (c->type == C_ALU) for (u32 k = 0, g = 0; k < c->n; k++) {
            for (int j = 0; j < c->a[k].n; j++) { if (c->a[k].s[j].rel && INGPR(c->a[k].s[j].p, s->st)) { memset(s_live, 255, sizeof s_live); return; } u32 x = c->a[k].s[j].p - r; if (x < 640 && (i != me || !(set[x >> 5] >> (x & 31) & 1))) LIVE(c->a[k].s[j].p); }
            if (c->a[k].drel) { memset(s_live, 255, sizeof s_live); return; }
            if (i == me && c->a[k].last) { for (; g <= k; g++) if (c->a[g].wm) { u32 x = c->a[g].d - r; if (x < 640) set[x >> 5] |= 1u << (x & 31); } }
        }
        if (c->type == C_TEX) for (u32 k = 0; k < c->n; k++) for (int j = 0; j < 4; j++) if (c->t[k].in[j] < 4) LIVE(c->t[k].r + c->t[k].in[j]);
        if (c->type == C_TEX || c->type == C_VTX) for (u32 k = 0; k < c->n; k++) if (c->type == C_VTX || c->t[k].op < 2) LIVE(&r[(pw(s->key, 2 * (c->addr + 2 * k)) >> 16 & 127) * 4 + (pw(s->key, 2 * (c->addr + 2 * k)) >> 24 & 3)]);
        if (c->type == C_EXP) for (u32 k = 0; k < c->n; k++) for (int j = 0; j < 4; j++) if (c->x[k].d) LIVE(c->x[k].s[j]);
    }
}
static void (*jitall(Sh *s))(void); static bool forks(const Sh *s); static void (*posonly(const Sh *s, const u8 *on, int n, u32 *reg))(void);
static u32 s_shgen;                                             // shaders were built or moved: pointers into them are void
static Sh *shader(const void *pr, u32 size, int st) {
    u32 h = ((u32)pr >> 8) % NSH, sum = size;
    for (u32 i = 0; i < size / 4 && i < 64; i++) sum = (sum << 5 | sum >> 27) ^ ((const u32 *)pr)[i];
    for (u32 k = 0; k < NSH; k++, h = (h + 1) % NSH) {
        Sh *s = &s_sh[h]; if (s->key == pr && s->st == st && s->sum == sum) return s;
        if (s->key && s->key != pr) continue;
        u32 max = 1; for (u32 i = 0; i < size / 8; i++) { max++; u32 w = pw(pr, 2 * i + 1); if (!(w >> 29 & 1) && w >> 21 & 1) break; }
        s->key = pr; s->st = st; s->sum = sum; s->ncf = 0; s->all = NULL; s->twn = 0; memset(&s->p, 0, sizeof s->p); s_shgen++; u8 *top = s_are; s->cf = take(max * sizeof(Cf)); s_shn++; if (!s->cf) return NULL;
        for (u32 i = 0;; i++) {
            if (s->ncf == (int)max) break;
            u32 a = pw(pr, 2 * i), b = pw(pr, 2 * i + 1), t = b >> 29 & 1; Cf *c = &s->cf[s->ncf++]; memset(c, 0, sizeof *c); c->w0 = a; c->w1 = b;
            if (t) {                                            // ALU clause
                c->type = C_ALU; c->op = b >> 26 & 15; c->kb[0] = a >> 22 & 15; c->kb[1] = a >> 26 & 15; c->km[0] = a >> 30; c->km[1] = b & 3; c->ka[0] = (b >> 2 & 255) * 16; c->ka[1] = (b >> 10 & 255) * 16;
                if (c->km[0] | c->km[1]) if (!(c->kc = take(c->km[1] ? c->km[1] == 1 ? 768 : 1024 : c->km[0] == 1 ? 256 : 512))) return NULL;
                u32 n = 0; c->a = dec_alu(pr, a & 0x3fffff, (b >> 18 & 127) + 1, st, c->kc, &n); c->n = n; if (!c->a) return NULL; continue;
            }
            c->op = b >> 23 & 127; c->pop = b & 7; c->addr = a; c->n = ((b >> 10 & 7) | (b >> 19 & 1) << 3) + 1;
            c->type = c->op == 1 ? C_TEX : c->op == 2 || c->op == 3 ? C_VTX : c->op == 39 || c->op == 40 ? C_EXP : C_CTL;
            if (c->type == C_TEX) {
                if (!(c->t = take(c->n * sizeof(Tex)))) return NULL;
                for (u32 j = 0; j < c->n; j++) { Tex *t = &c->t[j]; u32 at = 2 * (c->addr + 2 * j), w0 = pw(pr, at), w1 = pw(pr, at + 1), w2 = pw(pr, at + 2); t->op = w0 & 31; t->st = st; t->unit = (w0 >> 8 & 255) % 18; t->su = (w2 >> 15 & 31) % 18; t->ct = w1 >> 28;
                    t->r = s_R[st][w0 >> 16 & 127]; t->d = s_R[st][w1 & 127]; for (int k = 0; k < 4; k++) { t->in[k] = w2 >> (20 + 3 * k) & 7; t->out[k] = w1 >> (9 + 3 * k) & 7; } t->px = t->py = t->cx = t->cy = -9;
                    t->simple = t->op >= 0x10 && t->op < 0x18 && (t->ct & 3) == 3 && t->in[0] < 4 && t->in[1] < 4; t->ident = !memcmp(t->out, "\0\1\2\3", 4); }
            }
            if (c->type == C_EXP) {
                u32 base = c->w0 & 0x1fff, ty = c->w0 >> 13 & 3, g = c->w0 >> 15 & 127; c->n = (b >> 17 & 15) + 1; if (!(c->x = take(c->n * sizeof(Exp)))) return NULL;
                for (u32 j = 0; j < c->n; j++) { Exp *x = &c->x[j]; x->d = ty == 0 ? base + j < 8 ? s_out[base + j] : NULL : ty == 1 ? base + j == 60 ? s_poso : NULL : ty == 2 && base + j < 32 ? s_par[base + j] : NULL;
                    if (x->d) for (int k = 0; k < 4; k++) { u32 e = b >> 3 * k & 7; if (e < 6) x->m |= 1 << k; x->s[k] = e < 4 ? &s_R[st][(g + j) & 127][e] : &k_const[e == 5]; } }
            }
            if ((b >> 21 & 1) || i > size / 8) break;
        }
        reads(s); memset(s->ur, 0, sizeof s->ur); s->rel = false;
        for (int i = 0; i < s->ncf; i++) if (s->cf[i].type == C_ALU) for (u32 k = 0; k < s->cf[i].n; k++) for (int j = 0; j < s->cf[i].a[k].n; j++) { const Src *q = &s->cf[i].a[k].s[j]; u32 x = q->p - &L.ur[st][0][0]; if (q->rel) s->rel = true; if (x < 1024) s->ur[x >> 7] |= 1u << (x >> 2 & 31); }
        s->fork = false; s->nw = 0; s->all = g_opt.fast ? jitall(s) : NULL; s->fork = g_opt.fast && !s->all && forks(s); s->pos = NULL; if (s->all && !st && s->ncf <= 256) { static u8 on[256]; for (int i = 0; i < s->ncf; i++) on[i] = i; s->pos = posonly(s, on, s->ncf, &s->preg); }
#ifdef PROF
        if (!s->all) SYS_Report("FORK %p st %d size %u: %s\n", pr, st, (unsigned)size, s->fork ? "yes" : "no");
#endif
        bool code = g_opt.fast;
#if !defined WATCH && !defined WAYCHECK
        if (!s->all)
#endif
        if (g_opt.fast) for (int i = 0; i < s->ncf; i++) if (s->cf[i].type == C_ALU) { live(s, i); if (!(s->cf[i].code = jit(s->cf[i].a, s->cf[i].n, st))) code = false; }
#ifndef WATCH
        if (code) { s_are = top; for (int i = 0; i < s->ncf; i++) if (s->cf[i].type == C_ALU) s->cf[i].a = NULL; }
#endif
        return s;
    }
    return NULL;
}
static void cube(const Alu *g, V *res) {                             // slots x,y,z,w: src0 = zzxy, src1 = yxzz
    float z = g[0].s[0].p->f, x = g[2].s[0].p->f, y = g[3].s[0].p->f; if (g[0].s[0].neg) z = -z; if (g[2].s[0].neg) x = -x; if (g[3].s[0].neg) y = -y;
    float ax = fabsf(x), ay = fabsf(y), az = fabsf(z), sc, tc, ma, f;
    if (az >= ax && az >= ay) { f = z < 0 ? 5 : 4; sc = z < 0 ? -x : x; tc = -y; ma = 2 * z; }
    else if (ay >= ax) { f = y < 0 ? 3 : 2; sc = x; tc = y < 0 ? -z : z; ma = 2 * y; }
    else { f = x < 0 ? 1 : 0; sc = x < 0 ? z : -z; tc = -y; ma = 2 * x; }
    res[0].f = tc; res[1].f = sc; res[2].f = ma; res[3].f = f;
}
static inline V src(const Src *s, const Alu *q) {
    V v = *(s->rel ? s->p + 4 * s_ar[q->idx & 3].i : s->p);
    if (s->abs) v.u &= 0x7fffffff; if (s->neg) v.u ^= 0x80000000; return v;
}
static float recip(float a) { return a ? 1 / a : 3.4e38f; }
// Returns the execute mask after the clause (pred result), unchanged if nothing set it.
static bool alu(const Alu *q, u32 n, bool act) {
    const Alu *end = q + n; V res[5]; static float dot;
    while (q < end) {
        const Alu *g = q; bool setar = false; V ar[4]; bool pred = act;
        for (;; q++) {
            V a = src(&q->s[0], q), b = src(&q->s[1], q), r = { .u = 0 };
            if (q->op3) { V c = src(&q->s[2], q); switch (q->op) {
                case 0x0c: r.f = a.f * b.f; break;
                case 0x10: case 0x14: r.f = a.f * b.f + c.f; break; case 0x11: case 0x15: r.f = (a.f * b.f + c.f) * 2; break; case 0x12: case 0x16: r.f = (a.f * b.f + c.f) * 4; break; case 0x13: case 0x17: r.f = (a.f * b.f + c.f) / 2; break;
                case 0x18: r = a.f == 0 ? b : c; break; case 0x19: r = a.f > 0 ? b : c; break; case 0x1a: r = a.f >= 0 ? b : c; break;
                case 0x1c: r = a.i == 0 ? b : c; break; case 0x1d: r = a.i > 0 ? b : c; break; case 0x1e: r = a.i >= 0 ? b : c; break;
                default: s_badop[1] = q->op; }
            } else switch (q->op) {
                case 0x00: r.f = a.f + b.f; break; case 0x01: case 0x02: r.f = a.f * b.f; if (r.f != r.f) r.f = 0; break;
                case 0x03: case 0x05: r.f = a.f >= b.f ? a.f : b.f; break; case 0x04: case 0x06: r.f = a.f < b.f ? a.f : b.f; break;
                case 0x08: r.f = a.f == b.f; break; case 0x09: r.f = a.f > b.f; break; case 0x0a: r.f = a.f >= b.f; break; case 0x0b: r.f = a.f != b.f; break;
                case 0x0c: r.i = -(a.f == b.f); break; case 0x0d: r.i = -(a.f > b.f); break; case 0x0e: r.i = -(a.f >= b.f); break; case 0x0f: r.i = -(a.f != b.f); break;
                case 0x10: r.f = a.f - floorf(a.f); break; case 0x11: r.f = truncf(a.f); break; case 0x12: r.f = ceilf(a.f); break; case 0x13: r.f = nearbyintf(a.f); break; case 0x14: r.f = floorf(a.f); break;
                case 0x15: case 0x16: ar[q->chan].i = (int)floorf(q->op == 0x15 ? a.f + .5f : a.f); setar = true; r = ar[q->chan]; break; case 0x18: ar[q->chan] = a; setar = true; r = a; break;
                case 0x19: r = a; break; case 0x1a: break;
                case 0x20: case 0x28: pred = a.f == b.f; r.f = !pred; break; case 0x21: case 0x29: pred = a.f > b.f; r.f = !pred; break; case 0x22: case 0x2a: pred = a.f >= b.f; r.f = !pred; break; case 0x23: case 0x2b: pred = a.f != b.f; r.f = !pred; break;
                case 0x2c: if (a.f == b.f) s_kill = true; break; case 0x2d: if (a.f > b.f) s_kill = true; break; case 0x2e: if (a.f >= b.f) s_kill = true; break; case 0x2f: if (a.f != b.f) s_kill = true; break;
                case 0x30: r.u = a.u & b.u; break; case 0x31: r.u = a.u | b.u; break; case 0x32: r.u = a.u ^ b.u; break; case 0x33: r.u = ~a.u; break; case 0x34: r.i = a.i + b.i; break; case 0x35: r.i = a.i - b.i; break;
                case 0x36: r.i = a.i > b.i ? a.i : b.i; break; case 0x37: r.i = a.i < b.i ? a.i : b.i; break; case 0x38: r.u = a.u > b.u ? a.u : b.u; break; case 0x39: r.u = a.u < b.u ? a.u : b.u; break;
                case 0x3a: r.i = -(a.i == b.i); break; case 0x3b: r.i = -(a.i > b.i); break; case 0x3c: r.i = -(a.i >= b.i); break; case 0x3d: r.i = -(a.i != b.i); break; case 0x3e: r.i = -(a.u > b.u); break; case 0x3f: r.i = -(a.u >= b.u); break;
                case 0x1e: pred = a.u > b.u; r.f = !pred; break; case 0x1f: pred = a.u >= b.u; r.f = !pred; break;
                case 0x42: pred = a.i == b.i; r.f = !pred; break; case 0x43: pred = a.i > b.i; r.f = !pred; break; case 0x44: pred = a.i >= b.i; r.f = !pred; break; case 0x45: pred = a.i != b.i; r.f = !pred; break;
                case 0x46: if (a.i == b.i) s_kill = true; break; case 0x47: if (a.i > b.i) s_kill = true; break; case 0x48: if (a.i >= b.i) s_kill = true; break; case 0x49: if (a.i != b.i) s_kill = true; break;
                case 0x50: case 0x51: if (q == g || q[-1].op != q->op || q[-1].op3) { float d = 0; for (int k = 0; k < 4 && q + k < end; k++) { V x = src(&q[k].s[0], &q[k]), y = src(&q[k].s[1], &q[k]); float m = x.f * y.f; if (m == m) d += m; if (q[k].last) break; } dot = d; } r.f = dot; break;
                case 0x52: { V t[4]; cube(q - q->chan, t); r = t[q->chan]; break; }
                case 0x53: { const Alu *k = q - q->chan; r = src(&k->s[0], k); for (int j = 1; j < 4; j++) { V t = src(&k[j].s[0], &k[j]); if (t.f > r.f) r = t; } break; }
                case 0x60: ar[q->chan] = a; setar = true; r = a; break;
                case 0x61: r.f = exp2f(a.f); break; case 0x62: case 0x63: r.f = a.f > 0 ? log2f(a.f) : -3.4e38f; break;
                case 0x64: case 0x65: case 0x66: r.f = recip(a.f); break; case 0x67: case 0x68: case 0x69: r.f = a.f > 0 ? 1 / sqrtf(a.f) : 3.4e38f; break; case 0x6a: r.f = a.f > 0 ? sqrtf(a.f) : 0; break;
                case 0x6b: r.i = fabsf(a.f) < 2e9f ? (int)a.f : 0; break; case 0x6c: r.f = a.i; break; case 0x6d: r.f = a.u; break; case 0x79: r.u = a.f > 0 ? (u32)a.f : 0; break;
                case 0x6e: r.f = sinf(a.f * 6.2831853f); break; case 0x6f: r.f = cosf(a.f * 6.2831853f); break;
                case 0x70: r.i = a.i >> (b.u & 31); break; case 0x71: r.u = a.u >> (b.u & 31); break; case 0x72: r.u = a.u << (b.u & 31); break;
                case 0x73: case 0x75: r.u = a.u * b.u; break; case 0x74: r.i = (s64)a.i * b.i >> 32; break; case 0x76: r.u = (u64)a.u * b.u >> 32; break;
                default: s_badop[0] = q->op;
            }
            if (q->omod) r.f *= q->omod == 1 ? 2 : q->omod == 2 ? 4 : .5f;
            if (q->clamp) r.f = r.f > 0 ? r.f < 1 ? r.f : 1 : 0;
            res[q->unit] = r;
            if (q->last) break;
        }
        for (; g <= q; g++) { s_pv[g->unit] = res[g->unit]; if (g->wm) *(g->drel ? g->d + 4 * s_ar[g->idx & 3].i : g->d) = res[g->unit]; if (!g->op3 && g->exec & 1) act = pred; }
        if (!q->op3 && (q->op == 0x50 || q->op == 0x51)) for (int k = 0; k < 4; k++) s_pv[k] = res[q->unit];
        if (setar) memcpy(s_ar, ar, sizeof ar);
        q++;
    }
    return act;
}
static void buf_fetch(int st, const void *pr, u32 at) {
    V (*R)[4] = s_R[st]; u32 w0 = pw(pr, at), w1 = pw(pr, at + 1), w2 = pw(pr, at + 2), id = w0 >> 8 & 255, ix = R[w0 >> 16 & 127][w0 >> 24 & 3].u; V o[4] = { { .u = 0 } };
    if (id >= 128) id -= 128; id &= 15; const u8 *b = L.ub[st][id]; u32 off = ix * 16 + (w2 & 0xffff);
    bool in = b && off + 16 <= L.ublen[st][id]; V *d = R[w1 & 127];
    if (in && (w1 >> 9 & 0xfff) == 0x688) { b += off; u32 x = l32(b), y = l32(b + 4), z = l32(b + 8), w = l32(b + 12); d[0].u = x; d[1].u = y; d[2].u = z; d[3].u = w; return; }     // nearly always: all four, in order
    if (in) for (int k = 0; k < 4; k++) o[k].u = l32(b + off + 4 * k);
    for (int k = 0; k < 4; k++) { u32 e = w1 >> (9 + 3 * k) & 7; if (e < 4) d[k] = o[e]; else if (e < 6) d[k].f = e == 5; }
}
static inline void ld8(V *d, const u8 *q) { asm volatile("psq_l 0,0(%2),0,2; ps_muls0 0,0,%3; psq_l 1,2(%2),0,2; psq_st 0,0(%4),0,0; ps_muls0 1,1,%3; psq_st 1,8(%4),0,0" : "=m"(*(Two *)d), "=m"(*(Two *)(d + 2)) : "b"(q), "f"(1 / 255.f), "b"(d), "m"(*(const u32 *)q) : "fr0", "fr1"); }
// For the Wii's GPU (latte_gx.inc): one texture is only said to be black or white,
// and where it would have been read is noted; the others are read blurred.
static Tex *s_pick, *s_pick2; static float s_pu, s_pv_, s_pz, s_pu2, s_pv2; static const float k_ones[4] = { 1, 1, 1, 1 }, *s_raw, *s_raw2 = k_ones; static bool s_bake;
static int s_fpn = -1; static float s_fpv[16][4], s_fpu[16][2]; static const Tex *s_fpt[16];      // see filter_draw
static void filter_tex(Tex *t) {
    Tx *b = &s_tx[1][t->unit]; if (!b->ok) tx_bind(1, t->unit); int n = s_fpn < 15 ? s_fpn++ : 15; s_fpt[n] = t; s_fpu[n][0] = t->r[t->in[0] & 3].f; s_fpu[n][1] = t->r[t->in[1] & 3].f;
    float q[4]; memcpy(q, s_fpv[n], 16); for (int k = 0; k < 4; k++) { u32 e = t->out[k]; if (e < 6) t->d[k].f = b->m[e] < 4 ? q[b->m[e]] : b->m[e] == 5; }
}
// A triangle that spans much of a texture says little about it at its corners. The textures laid the
// same way as the one the GPU draws (dashes, dents, gloss) then count with their average over what
// is to be seen of that one.
static const Tex *s_flatby; typedef struct { const u8 *img; u32 fmt, at; float m[4]; } Mean; static Mean s_mean[128];
static const float *mean(Tx *b) {
    const Surf *f = b->s; Mean *m = &s_mean[((u32)f->img >> 8 ^ (u32)f->img >> 15) & 127]; u32 k = f->fmt << 16 | f->flags << 24 | (f->w ^ f->h); Tx *a = &s_tx[1][s_flatby->unit]; if (!a->ok) tx_bind(1, s_flatby->unit); k ^= (u32)a->s->img >> 6; if (m->img == f->img && m->fmt == k && s_frame - m->at < 1800) return m->m;
    m->img = f->img; m->fmt = k; m->at = s_frame; const Lv *l = &b->l[b->nlev > 2 ? 2 : b->nlev - 1], *la = &a->l[a->nlev > 2 ? 2 : a->nlev - 1]; float t[4] = { 0 }, n = 0;
    for (int i = 0; i < 64; i++) { float q[6], w[6]; int x = (i & 7) * 2 + 1, y = (i >> 3) * 2 + 1; fetch(b, l, l->w * x / 16, l->h * y / 16, 0, q); fetch(a, la, la->w * x / 16, la->h * y / 16, 0, w); w[4] = 0; w[5] = 1; float v = w[a->m[3]] + .01f; n += v; for (int c = 0; c < 4; c++) t[c] += q[c] * v; }
    for (int c = 0; c < 4; c++) m->m[c] = t[c] / n; return m->m;
}
#ifdef PROF
static void texrun_(Tex *t); static u32 s_see;
static void texrun(Tex *t) {
    float u = t->st ? t->r[t->in[0]].f : 0, v = t->st ? t->r[t->in[1]].f : 0, z = t->st && t->in[2] < 4 ? t->r[t->in[2]].f : 0, w = t->st && t->in[3] < 4 ? t->r[t->in[3]].f : 0; texrun_(t);
    if (s_see && s_bake && t->st) { Tx *b = &s_tx[1][t->unit]; const Surf *f = &L.tex[1][t->unit]; SYS_Report("SEE %p unit %d op %x img %p %ux%u f%x dim %u kind %d target %p sw %u: at %.3f %.3f %.4f %.4f gave %.3f %.3f %.3f %.3f simple %d\n", L.ps.prog, t->unit, t->op, f->img, f->w, f->h, f->fmt, f->dim, b->kind, b->t, b->t ? b->t->sw : 0, u, v, z, w, t->d[0].f, t->d[1].f, t->d[2].f, t->d[3].f, t->simple); s_see--; }
}
static void texrun_(Tex *t) {
#else
static void texrun(Tex *t) {
#endif
    if (s_fpn >= 0) { filter_tex(t); return; }
    if (s_bake && s_pick2 && t->st && t->unit == s_pick2->unit && t->simple) { Tx *b = &s_tx[1][t->unit]; if (!b->ok) tx_bind(1, t->unit); if (t == s_pick2) { s_pu2 = t->r[t->in[0]].f; s_pv2 = t->r[t->in[1]].f; } V *d = t->d; for (int k = 0; k < 4; k++) { u32 e = t->out[k]; if (e < 6) d[k].f = b->m[e] < 4 ? s_raw2[e] : b->m[e] == 5; } return; }
    if (s_bake && s_pick && t->st && t->unit == s_pick->unit && t->simple) { Tx *b = &s_tx[1][t->unit]; if (!b->ok) tx_bind(1, t->unit); if (t == s_pick) { s_pu = t->r[t->in[0]].f; s_pv_ = t->r[t->in[1]].f; if (t->in[2] < 4) s_pz = t->r[t->in[2]].f; } V *d = t->d; for (int k = 0; k < 4; k++) { u32 e = t->out[k]; if (e < 6) d[k].f = b->m[e] < 4 ? s_raw[e] : b->m[e] == 5; } return; }
    if (s_bake && s_flatby && t->st && t->simple && t->unit != s_flatby->unit && t->r == s_flatby->r && t->in[0] == s_flatby->in[0] && t->in[1] == s_flatby->in[1]) {
        Tx *b = &s_tx[1][t->unit]; if (!b->ok) tx_bind(1, t->unit);
        if (b->s->img && b->s->dim == 1 && b->nlev && b->kind != K_TZ && b->kind != K_TW && b->kind != K_T8) { const float *m = mean(b); V *d = t->d; for (int k = 0; k < 4; k++) { u32 e = t->out[k]; if (e < 6) d[k].f = b->m[e] < 4 ? m[b->m[e]] : b->m[e] == 5; } return; }
    }
#ifdef PROF
    extern u32 g_nsm; if (t->simple) g_nsm++;
#endif
    if (t->simple) {                                          // the usual thing: a plain 2D texture with normalised coordinates
        Tx *b = &s_tx[t->st][t->unit]; if (!b->ok) tx_bind(t->st, t->unit);
        if (b->fast) {
            float u = t->r[t->in[0]].f, v = t->r[t->in[1]].f; const Lv *l = &b->l[0]; const u8 *q;
            if (s_bake) l = &b->l[b->nlev > 2 ? 2 : b->nlev - 1]; else if (b->nlev > 1) { lod(t, u, v); float du = t->du > t->eu ? t->du : t->eu, dv = t->dv > t->ev ? t->dv : t->ev; V d; du *= l->fw * 1.4142f; dv *= l->fh * 1.4142f; d.f = du > dv ? du : dv; int n = (int)(d.u >> 23) - 127; if (n > 0) l = &b->l[n < b->nlev ? n : b->nlev - 1]; }
            u32 sm = L.smp[t->st][t->su][0]; int x = wrapf(ifloor(u * l->fw), l->w, sm & 7, b->mw), y = wrapf(ifloor(v * l->fh), l->h, sm >> 3 & 7, b->mh); bool id = t->ident && b->ident; V *d = t->d; float r[8];
            switch (b->kind) {
            case K_T8: q = px8(b->t) + (y * b->t->sw + x) * 4; if (id && b->tab == s_unit) { ld8(d, q); return; } break;
            case K_TW: { const u16 *w = (const u16 *)b->t->px + (y * b->t->sw + x) * 4; float *o = id ? &d->f : r; ld16(o, w); ld16(o + 2, w + 2); if (id) return; goto swz; }
            case K_RGBA: q = tiled(b, l, x, y); if (id && b->tab == s_unit) { ld8(d, q); return; } break;
            case K_R8: r[0] = b->tabw[*tiled(b, l, x, y)]; r[1] = r[2] = 0; r[3] = 1; goto swz;
            case K_RG8: q = tiled(b, l, x, y); r[0] = b->tabw[q[0]]; r[1] = b->tabw[q[1]]; r[2] = 0; r[3] = 1; goto swz;
            default: q = tiled(b, l, x >> 2, y >> 2); { const Bc *e = &s_bc[((u32)q >> 3 ^ (u32)q >> 12) & 511]; u32 sub = (x & 3) | (y & 3) << 2; q = e->key == q ? e->px[sub] : bcfetch(q, b->s->fmt, sub, false); }
            }
            if (id) { const float *a = b->tab; d[0].f = a[q[0]]; d[1].f = a[q[1]]; d[2].f = a[q[2]]; d[3].f = b->tabw[q[3]]; return; }
            r[0] = b->tab[q[0]]; r[1] = b->tab[q[1]]; r[2] = b->tab[q[2]]; r[3] = b->tabw[q[3]];
            swz: r[4] = 0; r[5] = 1; for (int k = 0; k < 4; k++) { u32 e = t->out[k]; if (e < 6) d[k].f = r[b->m[e]]; } return;
        }
    }
    V in[4]; float o[8]; o[4] = 0; o[5] = 1; const V *r = t->r;
    for (int k = 0; k < 4; k++) { u32 e = t->in[k]; if (e < 4) in[k] = r[e]; else in[k].f = e == 5; }
    V *d = t->d;
    if (t->op == 3 || t->op >= 0x10) { sample(t, in, o); const u8 *m = s_tx[t->st][t->unit].m; for (int k = 0; k < 4; k++) { u32 e = t->out[k]; if (e < 6) d[k].f = o[m[e]]; } return; }
    const Surf *f = &L.tex[t->st][t->unit];
    if (t->op == 4) { V *q = (V *)o; q[0].i = f->w; q[1].i = f->h; q[2].i = f->depth; q[3].i = 1; }
    else if (t->op == 15) {
        static const u8 dx[4] = { 0, 1, 1, 0 }, dy[4] = { 1, 1, 0, 0 }; float iw = t->ct & 1 ? 1.f / (f->w ? f->w : 1) : 1, ih = t->ct & 2 ? 1.f / (f->h ? f->h : 1) : 1;
        for (int k = 0; k < 4; k++) { V c[4]; float q[8]; q[4] = 0; q[5] = 1; memcpy(c, in, 16); c[0].f += (dx[k] - .5f) * iw; c[1].f += (dy[k] - .5f) * ih; Tex g = *t; g.op = 16; g.px = g.py = g.cx = g.cy = -9; sample(&g, c, q); o[k] = q[s_tx[t->st][t->unit].m[0]]; }
    }
    else { o[0] = o[1] = o[2] = o[3] = 0; if (t->op != 11) s_badop[2] = t->op | 0x100; }
    for (int k = 0; k < 4; k++) { u32 e = t->out[k]; if (e < 6) d[k].f = o[e]; }
}
#include "latte_jit.inc"
static void attr_fetch(const u8 *p, u32 fmt, V *o);
#ifdef WATCH       // debug builds run the first few passes of every compiled clause both ways
static u32 s_jcheck, s_jbad;
static bool checked(const Sh *sh, Cf *c, bool act) { int st = sh->st; live(sh, c - sh->cf);
    static V a[160][4], b[160][4]; memcpy(a, s_R[st], sizeof a); V ar[4]; memcpy(ar, s_ar, sizeof ar); bool k = s_kill;
    bool r1 = alu(c->a, c->n, act); bool k1 = s_kill; memcpy(b, s_R[st], sizeof b); memcpy(s_R[st], a, sizeof a); memcpy(s_ar, ar, sizeof ar); s_kill = k;
    bool r2 = jrun(c->code, act); s_jcheck++;
    const V *pb = (const V *)b, *pr = (const V *)s_R[st];
    for (int i = 0; i < 640; i++) { V x = pb[i], y = pr[i]; if (x.u == y.u || !(s_live[i >> 5] >> (i & 31) & 1)) continue; float d = fabsf(x.f - y.f), m = fabsf(x.f) + 1e-3f; if (d <= m * 1e-3f || (x.f != x.f && y.f != y.f)) continue;
        if (s_jbad++ < 12) { SYS_Report("JIT mismatch st%d R%d.%c %08x %g want %08x %g\n", st, i / 4, "xyzw"[i & 3], (unsigned)y.u, y.f, (unsigned)x.u, x.f); for (u32 j = 0; j < c->n; j++) if (c->a[j].d == pr + i) SYS_Report("  written by op%d %02x unit %d om%d cl%d in %u of %u\n", c->a[j].op3 ? 3 : 2, c->a[j].op, c->a[j].unit, c->a[j].omod, c->a[j].clamp, (unsigned)j, (unsigned)c->n); } }
    if ((r1 != r2 || k1 != s_kill) && s_jbad++ < 12) SYS_Report("JIT flag mismatch %d %d\n", r1 != r2, k1 != s_kill);
    return r2;
}
#define RUN(c, act) ((c)->code ? (c)->w0 < 0xffffff00 && ((c)->pop < 200 ? ++(c)->pop : 0) ? checked(s, c, act) : (bool)jrun((c)->code, act) : alu((c)->a, (c)->n, act))
#else
#ifdef PROF
static struct { const void *k; u32 px, sm, cl, in, info, n; u64 t; } s_ps[128]; static int s_pi; static u32 s_nsm, s_ncl, s_nin;
#define RUN(c, act) (s_ncl++, s_nin += (c)->n, (c)->code ? (bool)jrun((c)->code, act) : alu((c)->a, (c)->n, act))
#else
#define RUN(c, act) ((c)->code ? (bool)jrun((c)->code, act) : alu((c)->a, (c)->n, act))
#endif
#endif
// Shaders for figures ask how many bones a corner has, and that is a uniform: the same for all of a
// draw. So the way through is found once a draw, and each way is compiled as if it had no branches.
#ifdef PROF
#define WHYF(n) SYS_Report("  no fork: %d at step %d (op %d addr %x)\n", n, i, c->op, c->type == C_ALU ? (unsigned)c->w0 & 0x3fffff : c->addr)
#else
#define WHYF(n) (void)0
#endif
static bool forks(const Sh *s) {
    const V *R = &s_R[s->st][0][0]; bool any = false;
    for (int i = 0; i < s->ncf; i++) { Cf *c = &s->cf[i]; c->nof = false;
        if (c->type == C_CTL && c->op && c->op != 19 && (c->op < 10 || c->op > 14 || c->op == 12)) { WHYF(1); c->nof = true; } if (c->type != C_ALU) continue; if (c->op < 8 || c->op > 11) { WHYF(2); c->nof = true; continue; }
        static u32 k[20]; memset(k, 0, sizeof k); u32 pk = 0;                   // registers of this clause that come of uniforms alone; and PV, PS
        for (const Alu *g = c->a, *e = c->a + c->n; g < e; ) {
            const Alu *l = g; while (!l->last) l++; u32 fix = 0;
            for (const Alu *q = g; q <= l; q++) { bool f = !q->drel; if (q->drel) { WHYF(3); c->nof = true; }
                for (int j = 0; j < q->n; j++) { const V *p = q->s[j].p; u32 x = p - R, v = p - s_pv; if (q->s[j].rel) { if (INGPR(p, s->st)) { WHYF(4); c->nof = true; } f = false; } else if (x < 640) f = f && k[x >> 5] >> (x & 31) & 1; else if (v < 5) f = f && pk >> v & 1; else if ((u32)(p - s_ar) < 4 || (u32)(p - &s_R[0][0][0]) < 1280) f = false; }
                if (!q->op3 && q->exec & 1) { if (!f || l + 1 != e) { WHYF(f ? 6 : 5); c->nof = true; } else any = true; } if (f) fix |= 1 << q->unit; }
            for (const Alu *q = g; q <= l; q++) if (q->wm) { u32 x = q->d - R; if (x < 640) { if (fix >> q->unit & 1) k[x >> 5] |= 1u << (x & 31); else k[x >> 5] &= ~(1u << (x & 31)); } }
            pk = fix; g = l + 1; }
    }
    return any;
}
// The position alone, for corners whose colours are known: all that does not lead to it is taken out.
// `on`: the n steps that are gone through.
static void (*posonly(const Sh *s, const u8 *on, int n, u32 *reg))(void) {
    static Cf cf[256]; static Exp ex[4]; u8 *top = s_are; Sh t = *s; int ne = 0; if (n > 256) return NULL; t.cf = cf; t.ncf = n; const V *R = &s_R[s->st][0][0]; u32 lv[20] = { 0 }; void (*fn)(void) = NULL;
    #define ON(p) do { u32 z_ = (p) - R; if (z_ < 640) lv[z_ >> 5] |= 1u << (z_ & 31); } while (0)
    #define OFF(p) do { u32 z_ = (p) - R; if (z_ < 640) lv[z_ >> 5] &= ~(1u << (z_ & 31)); } while (0)
    #define ISON(p) ({ u32 z_ = (p) - R; z_ < 640 && lv[z_ >> 5] >> (z_ & 31) & 1; })
    for (int i = n - 1; i >= 0; i--) { Cf *c = &cf[i]; *c = s->cf[on[i]];
        if (c->type == C_EXP) { Exp *x = c->x; u32 m = c->n; c->x = &ex[ne]; c->n = 0; for (u32 k = 0; k < m; k++) if (x[k].d == s_poso) { if (ne == 4) goto out; ex[ne++] = x[k]; c->n++; for (int j = 0; j < 4; j++) if (x[k].m >> j & 1) ON(x[k].s[j]); } continue; }
        if (c->type == C_TEX || c->type == C_VTX) { if (c->n > 16) goto out; bool any = false; for (int k = c->n - 1; k >= 0; k--) {
                if (c->type == C_TEX && c->t[k].op >= 2) goto out; u32 at = 2 * (c->addr + 2 * k), w0 = pw(s->key, at), w1 = pw(s->key, at + 1); const V *d = R + (w1 & 127) * 4;
                for (int j = 0; j < 4; j++) if ((w1 >> (9 + 3 * j) & 7) < 6) { if (ISON(d + j)) any = true; OFF(d + j); } ON(R + (w0 >> 16 & 127) * 4 + (w0 >> 24 & 3)); }
            if (!any) { c->type = C_CTL; c->op = 0; } continue; }
        if (c->type != C_ALU) continue; c->op = 8; u32 k = 0; c->a = dec_alu(s->key, c->w0 & 0x3fffff, (c->w1 >> 18 & 127) + 1, s->st, c->kc, &k); if (!c->a) goto out;
        static u16 gs[260]; int ng = 0; static u8 need[640]; if (k > 640) goto out; for (u32 q = 0; q < k; q++) { if (!q || c->a[q - 1].last) { if (ng == 260) goto out; gs[ng++] = q; } } u32 pv = 0; gs[ng] = k;
        for (int h = ng - 1; h >= 0; h--) { u32 a = gs[h], b = gs[h + 1]; bool dot = false;
            for (u32 q = a; q < b; q++) { const Alu *z = &c->a[q]; bool w = (z->wm && ISON(z->d)) || pv >> z->unit & 1 || z->drel; if (!z->op3 && ((z->op >= 0x2c && z->op <= 0x2f) || z->op == 0x18 || z->op == 0x60 || z->op == 0x15 || z->op == 0x16)) w = true; if (w && !z->op3 && z->op >= 0x50 && z->op <= 0x5f) dot = true; need[q] = w; }
            if (dot) for (u32 q = a; q < b; q++) if (!c->a[q].op3 && c->a[q].op >= 0x50 && c->a[q].op <= 0x5f) need[q] = true;
            for (u32 q = a; q < b; q++) if (need[q] && c->a[q].wm) OFF(c->a[q].d); pv = 0;
            for (u32 q = a; q < b; q++) if (need[q]) for (int j = 0; j < c->a[q].n; j++) { const V *p = c->a[q].s[j].p; ON(p); if ((u32)(p - s_pv) < 5) pv |= 1 << (p - s_pv); } }
        u32 o = 0; for (int h = 0; h < ng; h++) { int l = -1; for (u32 q = gs[h]; q < gs[h + 1]; q++) if (need[q]) { c->a[o] = c->a[q]; c->a[o].last = 0; l = o++; } if (l >= 0) c->a[l].last = 1; }
        c->n = o; if (!o) { c->type = C_CTL; c->op = 0; } }
    if (!ne) goto out; *reg = 0; for (int i = 0; i < 32; i++) if (lv[i >> 3] >> (i & 7) * 4 & 15) *reg |= 1u << i; for (int i = 4; i < 20; i++) if (lv[i]) goto out;       // inputs beyond R31: not that simple
    fn = jitall(&t);
    out: s_are = top; return fn;
}
static void way(Sh *s) {
    static u8 on[512]; bool act = true, stk[32]; int sp = 0, n = 0; u32 h = 0x811c9dc5, budget = 1024; s->all = s->pos = NULL;
    for (int pc = 0; pc < s->ncf && budget--; ) { Cf *c = &s->cf[pc++]; if (c->nof) { if (act || c->type != C_CTL) return; if (c->op == 4 || c->op == 6 || c->op == 7) pc = c->addr; continue; }
        if (c->type != C_CTL) { if (c->type == C_ALU && c->op == 9 && sp < 31) stk[sp++] = act; if (act) { if (n == 512) return; on[n++] = pc - 1; h = (h ^ pc) * 0x01000193; } if (c->type == C_ALU && c->op != 8) { if (act) act = RUN(c, act); if (c->op > 9) { sp -= c->op - 9; if (sp < 0) sp = 0; act = stk[sp]; } } continue; }
        if (c->op == 10) { if (!act) { pc = c->addr; sp -= c->pop; if (sp < 0) sp = 0; if (c->pop) act = stk[sp]; } }
        else if (c->op == 11) { if (sp < 31) stk[sp++] = act; }
        else if (c->op == 13) { bool t = sp ? stk[sp - 1] : true; act = t && !act; if (!act) { pc = c->addr; sp -= c->pop; if (sp < 0) sp = 0; if (c->pop) act = stk[sp]; } }
        else if (c->op == 14) { sp -= c->pop; if (sp < 0) sp = 0; if (c->pop) act = stk[sp]; } }
    for (int i = 0; i < s->nw; i++) if (s->way[i] == h) { s->all = s->wfn[i]; s->pos = s->wpos[i]; s->preg = s->wreg[i]; return; }
    if (s->nw == 6 || s->ncf > 255) return; static Cf cf[512]; u8 *top = s_are; Sh t = *s; t.cf = cf; t.ncf = n; bool ok = true;
    for (int i = 0; i < n && ok; i++) { cf[i] = s->cf[on[i]]; Cf *c = &cf[i]; if (c->type != C_ALU) continue; c->op = 8; u32 k = 0; c->a = dec_alu(s->key, c->w0 & 0x3fffff, (c->w1 >> 18 & 127) + 1, s->st, c->kc, &k); c->n = k; if (!c->a) ok = false; }
    s->way[s->nw] = h; s->wfn[s->nw] = ok ? jitall(&t) : NULL; s->all = s->wfn[s->nw]; s_are = top; s->pos = s->wpos[s->nw] = s->all && !s->st && n <= 256 ? posonly(s, on, n, &s->wreg[s->nw]) : NULL; s->preg = s->wreg[s->nw++];
#ifdef PROF
    SYS_Report("WAY %p st %d: %d of %d steps, %s\n", s->key, s->st, n, s->ncf, s->all ? s->pos ? "compiled, position too" : "compiled" : "no");
#endif
}
static void bind_sh(Sh *s) {                                             // uniform blocks are little-endian: copy what each clause locks
    for (int i = 0; i < s->ncf; i++) { Cf *c = &s->cf[i]; if (!c->kc) continue;
        for (int k = 0; k < 2; k++) if (c->km[k]) { const u8 *b = L.ub[s->st][c->kb[k]]; u32 off = c->ka[k] * 16, n = c->km[k] == 1 ? 64 : 128, len = L.ublen[s->st][c->kb[k]];
            for (u32 j = 0; j < n; j++) c->kc[k * 128 + j].u = b && off + j * 4 < len ? l32(b + off + j * 4) : 0; } }
    if (s->fork) way(s);
}
static void exec(Sh *s) {
    bool act = true, stk[32]; int sp = 0; struct { int cf, sp, n; } lp[8]; int nl = 0; const void *pr = s->key; u32 budget = 4096;
    for (int pc = 0; pc < s->ncf && budget--; ) {
        Cf *c = &s->cf[pc++];
        switch (c->type) {
        case C_ALU:
            if (c->op == 9 && sp < 31) stk[sp++] = act;
            if (c->op == 15) { bool t = sp ? stk[sp - 1] : true; if (act) act = RUN(c, act); act = t && !act; break; }
            if (act) act = RUN(c, act);
            if (c->op == 10 || c->op == 11) { sp -= c->op - 9; if (sp < 0) sp = 0; act = stk[sp]; }
            break;
        case C_TEX: if (!act) break;
            for (u32 i = 0; i < c->n; i++) {
                if (c->t[i].op < 2) buf_fetch(s->st, pr, 2 * (c->addr + 2 * i)); else texrun(&c->t[i]);         // buffers may be read through the texture unit too
            } break;
        case C_VTX: if (act) for (u32 i = 0; i < c->n; i++) buf_fetch(s->st, pr, 2 * (c->addr + 2 * i)); break;
        case C_EXP: if (act) for (const Exp *x = c->x, *e = x + c->n; x < e; x++) { if (x->m == 15) { x->d[0] = *x->s[0]; x->d[1] = *x->s[1]; x->d[2] = *x->s[2]; x->d[3] = *x->s[3]; } else for (int k = 0; k < 4; k++) if (x->m >> k & 1) x->d[k] = *x->s[k]; }
            break;
        default: switch (c->op) {
            case 0: case 19: break;
            case 4: case 6: case 7: if (nl < 8) { lp[nl].cf = pc; lp[nl].sp = sp; lp[nl++].n = 0; } if (!act) { pc = c->addr; nl--; } break;
            case 5: if (nl) { sp = lp[nl - 1].sp; act = true; if (++lp[nl - 1].n < 256) pc = lp[nl - 1].cf; else nl--; } break;
            case 8: if (act && nl) { pc = c->addr; sp = lp[nl - 1].sp; } break;
            case 9: if (act && nl) { pc = c->addr + 1; nl--; sp = lp[nl].sp; } break;
            case 10: if (!act) { pc = c->addr; sp -= c->pop; if (sp < 0) sp = 0; if (c->pop) act = stk[sp]; } break;
            case 11: if (sp < 31) stk[sp++] = act; break;
            case 13: { bool t = sp ? stk[sp - 1] : true; act = t && !act; if (!act) { pc = c->addr; sp -= c->pop; if (sp < 0) sp = 0; if (c->pop) act = stk[sp]; } } break;
            case 14: sp -= c->pop; if (sp < 0) sp = 0; if (c->pop) act = stk[sp]; break;
            default: s_badop[3] = c->op; } }
    }
}

#ifdef WATCH       // whole shaders: interpreter first, compiled second, outputs must agree
static void go(Sh *s) {
    static struct { const void *k; u32 n; } c[256]; static V r[160][4]; if (!s->all) { exec(s); return; }
    u32 h = (u32)s->key >> 8 & 255; if (c[h].k != s->key) { c[h].k = s->key; c[h].n = 0; } if (c[h].n > 300) { s->all(); return; } c[h].n++;
    memcpy(r, s_R[s->st], sizeof r); bool k = s_kill; for (int i = 0; i < s->ncf; i++) if (s->cf[i].type == C_ALU) s->cf[i].code = NULL;
    static V a[42][4], b[42][4]; exec(s); memcpy(a, s_out, 128); memcpy(a + 8, s_par, 528); memcpy(a + 41, s_poso, 16); bool k1 = s_kill;
    memcpy(s_R[s->st], r, sizeof r); s_kill = k; s->all(); memcpy(b, s_out, 128); memcpy(b + 8, s_par, 528); memcpy(b + 41, s_poso, 16); s_jcheck++;
    for (int i = 0; i < 168; i++) { V x = a[i >> 2][i & 3], y = b[i >> 2][i & 3]; if (x.u == y.u) continue; float d = fabsf(x.f - y.f), m = fabsf(x.f) + 1e-3f; if (d <= m * 2e-3f || (x.f != x.f && y.f != y.f)) continue;
        if (s_jbad++ < 12) SYS_Report("SHADER mismatch %p st%d out %d.%c %08x %g want %08x %g\n", s->key, s->st, i / 4, "xyzw"[i & 3], (unsigned)y.u, y.f, (unsigned)x.u, x.f); }
    if (k1 != s_kill && s_jbad++ < 12) SYS_Report("SHADER kill mismatch %p\n", s->key);
}
#else
#ifdef WAYCHECK
static void go(Sh *s) {
    if (!s->all) { exec(s); return; } static u32 n, bad; static V r[160][4], a[42][4], b[42][4]; memcpy(r, s_R[s->st], sizeof r); bool k = s_kill;
    exec(s); memcpy(a, s_out, 128); memcpy(a + 8, s_par, 528); memcpy(a + 41, s_poso, 16); bool k1 = s_kill; memcpy(s_R[s->st], r, sizeof r); s_kill = k; s->all(); memcpy(b, s_out, 128); memcpy(b + 8, s_par, 528); memcpy(b + 41, s_poso, 16);
    if (++n % 20000 == 0) SYS_Report("WAYCHECK %u runs, %u bad\n", (unsigned)n, (unsigned)bad);
    for (int i = 0; i < 168; i++) { V x = a[i >> 2][i & 3], y = b[i >> 2][i & 3]; if (x.u == y.u) continue; float d = fabsf(x.f - y.f), m = fabsf(x.f) + 1e-3f; if (d <= m * 2e-3f || (x.f != x.f && y.f != y.f)) continue;
        if (bad++ < 20) SYS_Report("WAYBAD %p st%d out %d.%c %08x %g want %08x %g\n", s->key, s->st, i / 4, "xyzw"[i & 3], (unsigned)y.u, y.f, (unsigned)x.u, x.f); }
    if (k1 != s_kill && bad++ < 20) SYS_Report("WAYBAD kill %p\n", s->key);
}
#else
#define go(s) ((s)->all ? (s)->all() : exec(s))
#endif
#endif

// ---- vertices ---------------------------------------------------------------------------
static void attr_fetch(const u8 *p, u32 fmt, V *o) {
    static const u8 nc[20] = { 1, 2, 1, 1, 2, 1, 1, 2, 2, 3, 4, 4, 2, 2, 4, 4, 3, 3, 4, 4 }; u32 t = fmt & 31, n = t < 20 ? nc[t] : 1; bool in = fmt & 0x100, sn = fmt & 0x200, sc = fmt & 0x800;
    o[0].u = o[1].u = o[2].u = 0; if (in) o[3].u = 1; else o[3].f = 1;
    if (t == 11) { u32 v = *(u32 *)p; for (int i = 0; i < 4; i++) { u32 b = i == 3 ? 2 : 10, k = v >> i * 10 & ((1 << b) - 1); o[i].f = sn ? ((s32)(k << (32 - b)) >> (32 - b)) / (float)((1 << (b - 1)) - 1) : k / (float)((1 << b) - 1); } return; }
    for (u32 i = 0; i < n; i++) switch (t) {
        case 0: case 4: case 10: { s32 k = sn ? (s8)p[i] : p[i]; if (in) o[i].i = k; else o[i].f = sc ? k : k * (sn ? 1 / 127.f : 1 / 255.f); break; }
        case 2: case 7: case 14: { s32 k = sn ? ((s16 *)p)[i] : ((u16 *)p)[i]; if (in) o[i].i = k; else o[i].f = sc ? k : k * (sn ? 1 / 32767.f : 1 / 65535.f); break; }
        case 3: case 8: case 15: o[i].f = half(((u16 *)p)[i]); break;
        default: o[i] = ((V *)p)[i]; if (sc && !(t == 6 || t == 13 || t == 17 || t == 19)) o[i].f = sn ? o[i].i : o[i].u;
    }
}
typedef struct { float x, y, z, w; const float (*par)[4]; } SV;
typedef struct { u32 idx; float p[4]; SV s; float par[12][4]; float u, v, u2, v2; u32 cm, ca; bool lit; u8 layer; } PVtx;           // s: on screen, if in front of the eye
static float s_vsx, s_vox, s_vsy, s_voy, s_vsz, s_voz;
#define EPS 1e-5f
#define NVC 512
static PVtx s_vc[NVC]; static u32 s_vi[NVC], s_nvs;              // corners already worked out, by index; whose they are; how many were
static u32 s_npar; static u8 s_parsrc[12], s_flat[12];
static Sh *s_vsh, *s_psh; static struct { u8 gpr, kind, n, src[4]; const GX2AttribStream *a; const u8 *p; u32 stride, size; const float *tab; float mul; u32 k[4]; } s_at[16]; static u32 s_nat;
enum { A_ANY, A_F32, A_TAB, A_S16, A_U16, A_HALF };
// How each attribute of this draw is read, worked out once: the usual kinds need no look at the format for each vertex.
static void at_setup(void) {
    static const u8 nc[20] = { 1, 2, 1, 1, 2, 1, 1, 2, 2, 3, 4, 4, 2, 2, 4, 4, 3, 3, 4, 4 };
    for (u32 i = 0; i < s_nat; i++) {
        const GX2AttribStream *a = s_at[i].a; u32 f = a->format, t = f & 31, b = a->buffer & 15, sz = L.ab[b].size; bool plain = !(f & 0x900), sn = f & 0x200; s_at[i].kind = A_ANY; s_at[i].n = t < 20 ? nc[t] : 1;
        s_at[i].p = L.ab[b].p ? L.ab[b].p + a->offset : NULL; s_at[i].stride = L.ab[b].stride; s_at[i].size = sz > a->offset ? sz - a->offset : 0;
        for (int c = 0; c < 4; c++) { u32 m = a->mask >> (24 - 8 * c) & 7; if (a->endianSwap == 2 && t == 10 && m < 4) m = 3 - m; s_at[i].src[c] = m; s_at[i].k[c] = m == 5 || m == 3 ? 0x3f800000 : 0; }
        if (a->type || !s_at[i].p) continue;
        if (t == 6 || t == 13 || t == 17 || t == 19) { if (!(f & 0x100)) s_at[i].kind = A_F32; }
        else if ((t == 0 || t == 4 || t == 10) && plain) { s_at[i].kind = A_TAB; s_at[i].tab = sn ? s_sunit : s_unit; }
        else if ((t == 2 || t == 7 || t == 14) && plain) { s_at[i].kind = sn ? A_S16 : A_U16; s_at[i].mul = sn ? 1 / 32767.f : 1 / 65535.f; }
        else if ((t == 3 || t == 8 || t == 15) && !(f & 0x100)) s_at[i].kind = A_HALF;
    }
}
#ifdef PROF
static u32 s_vt[8], s_vn[8]; static inline u32 tb(void) { u32 t; asm volatile("mftb %0" : "=r"(t)); return t; }
#define TIMED(i, ...) do { u32 t_ = tb(); __VA_ARGS__; s_vt[i] += tb() - t_; } while (0)
#define VN(i) (s_vn[i]++)
#else
#define TIMED(i, ...) do { __VA_ARGS__; } while (0)
#define VN(i) (void)0
#endif
static u32 s_areg = ~0u;                                        // the inputs wanted
static void attrs(u32 idx, u32 inst) {
    V (*R)[4] = s_R[0]; R[0][0].u = idx; R[0][1].u = R[0][2].u = 0; R[0][3].u = inst;
    for (u32 i = 0; i < s_nat; i++) {
        if (s_at[i].gpr < 32 && !(s_areg >> s_at[i].gpr & 1)) continue; V *d = R[s_at[i].gpr]; u32 o = idx * s_at[i].stride, n = s_at[i].n; const u8 *p = s_at[i].p + o, *m = s_at[i].src;
        if (s_at[i].kind && o < s_at[i].size) {
            #define EACH(x) for (int c = 0; c < 4; c++) if (m[c] < n) x; else d[c].u = s_at[i].k[c]
            switch (s_at[i].kind) {
            case A_F32: EACH(d[c] = ((const V *)p)[m[c]]); break;
            case A_TAB: { const float *tab = s_at[i].tab; EACH(d[c].f = tab[p[m[c]]]); break; }
            case A_S16: { float k = s_at[i].mul; EACH(d[c].f = ((const s16 *)p)[m[c]] * k); break; }
            case A_U16: { float k = s_at[i].mul; EACH(d[c].f = ((const u16 *)p)[m[c]] * k); break; }
            default: EACH(d[c].f = half(((const u16 *)p)[m[c]])); break;
            }
            continue;
        }
        const GX2AttribStream *a = s_at[i].a; u32 k = a->type ? (a->aluDivisor ? inst / a->aluDivisor : inst) : idx, b = a->buffer & 15; V t[4]; o = a->offset + k * L.ab[b].stride;
        if (!L.ab[b].p || o + 1 > L.ab[b].size) memset(t, 0, sizeof t); else attr_fetch(L.ab[b].p + o, a->format, t);
        for (int c = 0; c < 4; c++) { u32 q = m[c]; if (q < 4) d[c] = t[q]; else d[c].f = q == 5; }
    }
}
// Most vertex shaders only take the position through a matrix. That matrix is found by running the
// shader on four made-up positions and checked against real corners; with it, triangles that are off
// the screen, seen from behind or between the pixels are found out before their corners are worked out.
typedef struct { u32 idx, out; float x, y; } LVtx; static int s_x0, s_y0, s_x1, s_y1;
static struct { bool on, bad, near; int at; float m[4][4]; } s_lin; static LVtx s_lv[512];
static struct { const void *vs, *fs; s8 at; } s_lknow[256]; static int s_lk;         // which attribute is the position, by shader; -1: it is not that simple
static u32 s_nout; static bool s_lfew;         // few: known from the picture before, three corners are enough
static bool lin_pos(u32 idx, float *o) {
    u32 i = s_lin.at, f = idx * s_at[i].stride; if (f >= s_at[i].size) return false; const u8 *p = s_at[i].p + f;
    if (s_at[i].kind == A_F32) { const float *q = (const float *)p; o[0] = q[0]; o[1] = q[1]; o[2] = q[2]; } else { V t[4]; attr_fetch(p, s_at[i].a->format, t); o[0] = t[0].f; o[1] = t[1].f; o[2] = t[2].f; }
    return true;
}
static bool lin_near(const float *q, const V *is) {
    float w = fabsf(is[3].f), e = 5e-4f * w + 1e-3f; const float (*m)[4] = (const float (*)[4])s_lin.m;
    for (int c = 0; c < 4; c++) if (!(fabsf(q[0] * m[c][0] + q[1] * m[c][1] + q[2] * m[c][2] + m[c][3] - is[c].f) <= e)) return false; return true;
}
static const LVtx *lin_vtx(u32 idx) {
    LVtx *v = &s_lv[idx & 511]; if (v->idx == idx) return v; v->idx = idx; float q[3], c[4]; const float (*m)[4] = (const float (*)[4])s_lin.m; if (!lin_pos(idx, q)) { v->out = 64; return v; }
    for (int i = 0; i < 4; i++) c[i] = q[0] * m[i][0] + q[1] * m[i][1] + q[2] * m[i][2] + m[i][3];
    float w = c[3], e = w + fabsf(w) * 1e-3f + 1e-3f; if (!(w > 1e-3f)) { v->out = 64; } else v->out = 0;
    v->out |= (c[0] > e) | (c[0] < -e) << 1 | (c[1] > e) << 2 | (c[1] < -e) << 3 | (c[2] > e) << 4 | (s_lin.near && c[2] < -e) << 5;
    if (!(v->out & 64)) { float k = 1 / w; v->x = c[0] * k * s_vsx + s_vox; v->y = c[1] * k * s_vsy + s_voy; } return v;
}
static bool lin_out(u32 i, u32 j, u32 k) {
    const LVtx a = *lin_vtx(i), b = *lin_vtx(j), c = *lin_vtx(k); if (a.out & b.out & c.out & 63) return true; if ((a.out | b.out | c.out) & 64) return false;
    float ar = (b.x - a.x) * (c.y - a.y) - (c.x - a.x) * (b.y - a.y);
    if (fabsf(ar) > .02f) { bool ccw = ar < 0, front = (L.poly >> 2 & 1) ? !ccw : ccw; if (front ? L.poly & 1 : L.poly & 2) return true; }
    float x0 = fminf(a.x, fminf(b.x, c.x)), x1 = fmaxf(a.x, fmaxf(b.x, c.x)), y0 = fminf(a.y, fminf(b.y, c.y)), y1 = fmaxf(a.y, fmaxf(b.y, c.y));
    if (x0 >= s_x1 + 1 || y0 >= s_y1 + 1 || x1 <= s_x0 - 1 || y1 <= s_y0 - 1) return true;
    return x0 > -9999 && x1 < 9999 && y0 > -9999 && y1 < 9999 && (ifloor(x0 - .65f) == ifloor(x1 - .45f) || ifloor(y0 - .65f) == ifloor(y1 - .45f));
}
static void where(u32 idx, int at, const float *q) {           // the position of a corner; q: with this for attribute `at`
    Sh *s = s_vsh; if (s->pos) { s_areg = s->preg; attrs(idx, 0); s_areg = ~0u; } else attrs(idx, 0); if (q) { V *d = s_R[0][s_at[at].gpr]; for (int c = 0; c < 3; c++) d[c].f = q[c]; }
#ifdef WAYCHECK
    if (s->pos) { static u32 n, bad; s->pos(); V a[4]; memcpy(a, s_poso, 16); attrs(idx, 0); if (q) { V *d = s_R[0][s_at[at].gpr]; for (int c = 0; c < 3; c++) d[c].f = q[c]; } go(s); for (int k = 0; k < 4; k++) if (!(fabsf(a[k].f - s_poso[k].f) <= 2e-3f * (fabsf(a[k].f) + 1)) && bad++ < 20) SYS_Report("POSBAD %p %d: %g want %g\n", s->key, k, a[k].f, s_poso[k].f); if (++n % 5000 == 0) SYS_Report("POSCHECK %u, %u bad\n", (unsigned)n, (unsigned)bad); return; }
#endif
    if (s->pos) s->pos(); else go(s);
}
static bool lin_try(int at, const u32 *ids, int n) {
    float q[3], S; s_lin.at = at; if (!lin_pos(ids[0], q)) return false; S = fabsf(q[0]) + fabsf(q[1]) + fabsf(q[2]); if (!(S > 1)) S = 1; if (!(S < 1e6f)) return false;
    float r[4][4]; for (int k = 0; k < 4; k++) { float v[3]; for (int c = 0; c < 3; c++) v[c] = c == k - 1 ? S : 0; where(ids[0], at, v); for (int c = 0; c < 4; c++) r[k][c] = s_poso[c].f; }
    for (int c = 0; c < 4; c++) { s_lin.m[c][3] = r[0][c]; for (int k = 0; k < 3; k++) s_lin.m[c][k] = (r[k + 1][c] - r[0][c]) / S; }
    for (int i = 0; i < n; i++) { if (!lin_pos(ids[i], q)) return false; where(ids[i], 0, NULL); if (!lin_near(q, s_poso)) return false; } return true;
}
static void lin_fit(const u32 *ids, int n) {
    s_lin.on = s_lin.bad = false; int k = 0; while (k < s_lk && (s_lknow[k].vs != L.vs.prog || s_lknow[k].fs != L.fs)) k++;
    if (k < s_lk) { if (s_lknow[k].at < 0) return; s_lin.on = lin_try(s_lknow[k].at, ids, n); if (!s_lin.on) s_lknow[k].at = -1; }
    else { if (s_lk == 256) { static u32 turn; k = turn++ & 255; } else s_lk++; s_lknow[k].vs = L.vs.prog; s_lknow[k].fs = L.fs; s_lknow[k].at = -1;
        for (u32 i = 0; i < s_nat && !s_lin.on; i++) if (s_at[i].n >= 3 && s_at[i].src[0] == 0 && s_at[i].src[1] == 1 && s_at[i].src[2] == 2 && s_at[i].p && !s_at[i].a->type && lin_try(i, ids, n)) { s_lin.on = true; s_lknow[k].at = i; }
#ifdef PROF
#if defined PROF && 1
        if (s_lknow[k].at < 0) { SYS_Report("SKVS %p size %u nat %u\n", L.vs.prog, (unsigned)L.vs.size, (unsigned)s_nat); for (u32 i = 0; i < s_nat; i++) { const u8 *p = s_at[i].p ? s_at[i].p + ids[1] * s_at[i].stride : NULL; SYS_Report("  at%u gpr %u loc %u buf %u off %u fmt %x mask %08x stride %u: %08x %08x %08x %08x\n", (unsigned)i, s_at[i].gpr, (unsigned)s_at[i].a->location, (unsigned)s_at[i].a->buffer, (unsigned)s_at[i].a->offset, (unsigned)s_at[i].a->format, (unsigned)s_at[i].a->mask, (unsigned)s_at[i].stride, p ? (unsigned)((u32 *)p)[0] : 0, p ? (unsigned)((u32 *)p)[1] : 0, p ? (unsigned)((u32 *)p)[2] : 0, p ? (unsigned)((u32 *)p)[3] : 0); }
            for (u32 i = 0; i < L.vs.size / 4 && i < 1200; i += 8) { const u32 *w = L.vs.prog + i; SYS_Report("   VS %p %03x: %08x %08x %08x %08x %08x %08x %08x %08x\n", L.vs.prog, (unsigned)i, (unsigned)w[0], (unsigned)w[1], (unsigned)w[2], (unsigned)w[3], (unsigned)w[4], (unsigned)w[5], (unsigned)w[6], (unsigned)w[7]); } }
#endif
        SYS_Report("LIN vs %p: position is attribute %d of %u (format %x)\n", L.vs.prog, s_lknow[k].at, (unsigned)s_nat, s_lin.on ? (unsigned)s_at[s_lin.at].a->format : 0);
#endif
    }
    if (s_lin.on) memset(s_lv, 255, sizeof s_lv);
}
static void lin_bad(void) { s_lin.on = false; s_lin.bad = true; for (int k = 0; k < s_lk; k++) if (s_lknow[k].vs == L.vs.prog && s_lknow[k].fs == L.fs) s_lknow[k].at = -1; }
static const PVtx *vertex(u32 idx, u32 inst) {
    PVtx *v = &s_vc[idx & (NVC - 1)]; if (s_vi[idx & (NVC - 1)] == idx) return v; s_vi[idx & (NVC - 1)] = idx; s_nvs++;
    v->idx = idx; v->lit = false;
    TIMED(0, attrs(idx, inst));
    s_px = -9; TIMED(1, go(s_vsh)); if (s_lin.on) { float q[3]; if (!lin_pos(idx, q) || !lin_near(q, s_poso)) lin_bad(); } for (int i = 0; i < 4; i++) v->p[i] = s_poso[i].f;
    for (u32 i = 0; i < s_npar; i++) for (int k = 0; k < 4; k++) v->par[i][k] = s_par[s_parsrc[i]][k].f;
    if (v->p[3] > EPS) { float iw = 1 / v->p[3]; v->s = (SV){ v->p[0] * iw * s_vsx + s_vox, v->p[1] * iw * s_vsy + s_voy, v->p[2] * iw * s_vsz + s_voz, iw, (const float (*)[4])v->par }; }
    return v;
}

// ---- pixels -------------------------------------------------------------------------------
static Target *s_ct[4], *s_dt; static bool s_srgb[4]; static int s_nct;
static float bfac(u32 m, int c, const float *s, const float *d) {
    switch (m) { case 0: return 0; case 1: return 1; case 2: return s[c]; case 3: return 1 - s[c]; case 4: return s[3]; case 5: return 1 - s[3]; case 6: return d[3]; case 7: return 1 - d[3]; case 8: return d[c]; case 9: return 1 - d[c];
    case 10: return c == 3 ? 1 : s[3] < 1 - d[3] ? s[3] : 1 - d[3]; case 13: return L.bcol[c]; case 14: return 1 - L.bcol[c]; case 19: return L.bcol[3]; case 20: return 1 - L.bcol[3]; default: return 1; }
}
static bool cmpf(u32 f, float a, float b) { return f == 7 || (f & 1 && a < b) || (f & 2 && a == b) || (f & 4 && a > b); }
static struct { u8 cs, cd, as, ad; bool easy; } s_bl[8];     // blend factors of this draw; easy: sums, with factors that are the same for r, g and b
static void blend_setup(void) {
    for (int t = 0; t < 4; t++) { u32 b = L.blend[t], a = b >> 29 & 1 ? b >> 16 : b; s_bl[t].cs = b & 31; s_bl[t].cd = b >> 8 & 31; s_bl[t].as = a & 31; s_bl[t].ad = a >> 8 & 31;
        #define FLAT(m) ((m) < 2 || ((m) >= 4 && (m) <= 7) || (m) == 19 || (m) == 20)
        s_bl[t].easy = !(b >> 5 & 7) && !(a >> 5 & 7) && FLAT(s_bl[t].cs) && FLAT(s_bl[t].cd); }
}
// two at a time: below 0 or not a number -> 0, above 1 -> 1 if wanted
static inline void sat2(float *d, const V *s) {
    asm volatile("psq_l 0,0(%1),0,0; ps_merge00 1,30,30; ps_merge00 2,31,31; ps_sel 0,0,0,1; ps_sub 1,2,0; ps_sel 0,1,0,2; psq_st 0,0(%2),0,0" : "=m"(*(Two *)d) : "b"(s), "b"(d), "m"(*(const Two *)s) : "fr0", "fr1", "fr2");
}
// Polygon offset: how far a draw is pulled towards the eye (or away), as depth. Slopes are not
// worked out; an offset that is asked for is at least large enough to win.
static float s_poff;
#ifdef PROF
static bool s_trace;
#define TRACE(...) do { if (s_trace) SYS_Report(__VA_ARGS__); } while (0)
#else
#define TRACE(...) (void)0
#endif
static void poly_offset(void) {
    s_poff = 0; if (!(L.poly & 0x1800)) return; const float *o = L.poff + (L.poly & 0x800 ? 0 : 2); float n = o[0] + o[1] * 16; if (!n) return;
    if (fabsf(n) < 64) n = n < 0 ? -64 : 64; if (fabsf(n) > 65536) n = n < 0 ? -65536 : 65536; s_poff = n / 16777216;
#ifdef PROF
    static u32 told; if (told++ < 12) SYS_Report("POFF ps %p poly %x offset %f slope %f / %f %f -> %g\n", L.ps.prog, (unsigned)L.poly, L.poff[0], L.poff[1], L.poff[2], L.poff[3], s_poff);
#endif
}
static void shade(void) { s_npix++; s_kill = false; go(s_psh); }
static void pixel(u32 at, float z) {                          // what the shader returned -> targets
    if (s_kill) return;
    if (L.atest & 8 && !cmpf(L.atest & 7, s_out[0][3].f, L.aref)) return;
    if (s_dt && (L.depthc & 6) == 6) ((float *)s_dt->px)[at] = z;
    if ((L.colorc >> 4 & 7) == 1) return;
    for (int t = 0; t < s_nct; t++) if (s_ct[t]) {
        const Target *c = s_ct[t]; u32 m = L.mask >> 4 * t & 15; if (!m) continue; float s[4] ATTRIBUTE_ALIGN(8), d[4] ATTRIBUTE_ALIGN(8), o[4] ATTRIBUTE_ALIGN(8); if (!c->wide) { sat2(s, s_out[t]); sat2(s + 2, s_out[t] + 2); } else for (int i = 0; i < 4; i++) { s[i] = s_out[t][i].f; if (s[i] != s[i]) s[i] = 0; }
        bool bl = L.colorc >> (8 + t) & 1; if (!bl && m == 15) { put(c, at, s, s_srgb[t]); continue; }
        if (bl && s_bl[t].easy) {                             // see-through: nothing changes
            u32 f = s_bl[t].cs << 8 | s_bl[t].cd;
            if (f == 0x0405 && s[3] == 0 && (s_bl[t].ad == 5 || s_bl[t].ad == 1)) continue;
        }
        get(c, at, d, s_srgb[t]);
        if (bl && s_bl[t].easy) {
            float cs = bfac(s_bl[t].cs, 3, s, d), cd = bfac(s_bl[t].cd, 3, s, d), as = bfac(s_bl[t].as, 3, s, d), ad = bfac(s_bl[t].ad, 3, s, d);
            for (int i = 0; i < 3; i++) o[i] = s[i] * cs + d[i] * cd; o[3] = s[3] * as + d[3] * ad;
        } else for (int i = 0; i < 4; i++) {
            if (!bl) { o[i] = s[i]; continue; }
            u32 b = L.blend[t]; if (i == 3 && b >> 29 & 1) b >>= 16; float x = s[i], y = d[i], fs = bfac(b & 31, i, s, d), fd = bfac(b >> 8 & 31, i, s, d);
            switch (b >> 5 & 7) { case 0: o[i] = x * fs + y * fd; break; case 1: o[i] = x * fs - y * fd; break; case 2: o[i] = x < y ? x : y; break; case 3: o[i] = x > y ? x : y; break; default: o[i] = y * fd - x * fs; }
        }
        if (m != 15) for (int i = 0; i < 4; i++) if (!(m >> i & 1)) o[i] = d[i];
        put(c, at, o, s_srgb[t]);
    }
}
// Coarse shading: inside one triangle, 2x1 or 2x2 pixels share one run of the shader.
// Outlines and depth stay exact to the pixel; only what is painted on gets coarser.
static bool s_const, s_constok, s_nothing;                                // the shader looks at nothing that changes within a draw; s_out has its answer
static int s_coarse; static u32 s_triid;                       // 0 off, 1 pairs, 2 squares
static struct { u32 id; int y; bool kill; V o[4]; } s_row[512];   // results of the row above, by column / 2
#ifdef PROF                          // where the time of a picture goes: each stage without those inside it
static u64 s_zt[16], s_zat; static int s_zn;
static inline int Z(int n) { u64 t = PPCGetTickCount(); s_zt[s_zn] += t - s_zat; s_zat = t; int o = s_zn; s_zn = n; return o; }
#define ZRESET (memset(s_zt, 0, sizeof s_zt), s_zat = PPCGetTickCount(), s_zn = 0)
static void z_told(void) { static const char *k[16] = { "title", "setup", "small", "gxfront", "tex", "big", "colkey", "state", "keptfind", "keptprobe", "keptupd", "keptbuild", "direct", "present", "inval", "pick" }; char b[300]; int n = 0; Z(0); for (int i = 0; i < 16; i++) { n += sprintf(b + n, " %s %u", k[i], (unsigned)PPCTicksToUs(s_zt[i])); s_zt[i] = 0; } SYS_Report("ZONES%s\n", b); }
#else
#define Z(n) 0
#define ZRESET (void)0
#endif
static bool s_video;                                           // the picture comes finished from the title (an older console, emulated)
static u32 s_nshare, s_solid, s_deep;                         // draws of this picture that write depth: 3D; those with perspective, too
static inline void mix2(float *d, const float *a, const float *b, const float *c, float x, float y, float z) {      // two inputs at once
    asm volatile("psq_l 0,0(%1),0,0; psq_l 1,0(%2),0,0; ps_muls0 0,0,%4; psq_l 2,0(%3),0,0; ps_madds0 0,1,%5,0; ps_madds0 0,2,%6,0; psq_st 0,0(%7),0,0" : "=m"(*(Two *)d) : "b"(a), "b"(b), "b"(c), "f"(x), "f"(y), "f"(z), "b"(d), "m"(*(const Two *)a), "m"(*(const Two *)b), "m"(*(const Two *)c) : "fr0", "fr1", "fr2");
}
static void raster(const SV *a, const SV *b, const SV *c) {
    float ar = (b->x - a->x) * (c->y - a->y) - (c->x - a->x) * (b->y - a->y); if (!(fabsf(ar) > 1e-6f)) return;
    bool ccw = ar < 0, front = (L.poly >> 2 & 1) ? !ccw : ccw; if (front ? L.poly & 1 : L.poly & 2) return;      // screen y points down
    if (ar < 0) { const SV *t = b; b = c; c = t; ar = -ar; }
    float fx0 = fminf(a->x, fminf(b->x, c->x)), fx1 = fmaxf(a->x, fmaxf(b->x, c->x)), fy0 = fminf(a->y, fminf(b->y, c->y)), fy1 = fmaxf(a->y, fmaxf(b->y, c->y));
    if (fx0 >= s_x1 || fy0 >= s_y1 || fx1 <= s_x0 || fy1 <= s_y0) return;
    int x0 = fx0 < s_x0 ? s_x0 : -ifloor(.5f - fx0), y0 = fy0 < s_y0 ? s_y0 : -ifloor(.5f - fy0), x1 = fx1 >= s_x1 ? s_x1 : ifloor(fx1 - .5f) + 1, y1 = fy1 >= s_y1 ? s_y1 : ifloor(fy1 - .5f) + 1; if (x1 > s_x1) x1 = s_x1; if (y1 > s_y1) y1 = s_y1;
    if (x0 >= x1 || y0 >= y1) { s_ntri++; return; }                           // no pixel centre inside
    float inv = 1 / ar; s_ntri++; if (s_nothing) return; s_triid++;
    float ex0 = -(c->y - b->y) * inv, ey0 = (c->x - b->x) * inv, ex1 = -(a->y - c->y) * inv, ey1 = (a->x - c->x) * inv;
    bool tl0 = c->y - b->y < 0 || (c->y == b->y && c->x > b->x), tl1 = a->y - c->y < 0 || (a->y == c->y && a->x > c->x), tl2 = b->y - a->y < 0 || (b->y == a->y && b->x > a->x);
    u32 w = s_ct[0] ? s_ct[0]->sw : s_dt->sw; V (*R)[4] = s_R[1];
    const float (*pa)[4] = a->par, (*pb)[4] = b->par, (*pc)[4] = c->par; const u8 *use = s_psh->use; float ex2 = -ex0 - ex1;
    int coarse = s_coarse; s_step = coarse ? .5f : 1;
    for (int y = y0; y < y1; y++) {
        float px = x0 + .5f, py = y + .5f, l0 = (px - b->x) * ex0 + (py - b->y) * ey0, l1 = (px - c->x) * ex1 + (py - c->y) * ey1;
        float q2 = 1 - l0 - l1, skip = 0; int x = x0;                // jump to where the span starts, stop where it ends
        if (l0 < 0) { if (ex0 <= 0) continue; float n = -l0 / ex0; if (n > skip) skip = n; } if (l1 < 0) { if (ex1 <= 0) continue; float n = -l1 / ex1; if (n > skip) skip = n; } if (q2 < 0) { if (ex2 <= 0) continue; float n = -q2 / ex2; if (n > skip) skip = n; }
        if (skip >= x1 - x0 + 2) continue; if (skip > 2) { int n = (int)skip - 1; x += n; l0 += n * ex0; l1 += n * ex1; }
        s_py = y; bool in = false; int have = -9;                 // column pair whose result is in s_out
        for (; x < x1; x++, l0 += ex0, l1 += ex1) {
            float l2 = 1 - l0 - l1;
            if (l0 < 0 || l1 < 0 || l2 < 0 || (l0 == 0 && !tl0) || (l1 == 0 && !tl1) || (l2 == 0 && !tl2)) { if (in) break; continue; }
            in = true;
            float z = l0 * a->z + l1 * b->z + l2 * c->z + s_poff; u32 at = y * w + x;
            if (s_dt && L.depthc & 2 && !cmpf(L.depthc >> 4 & 7, z, ((float *)s_dt->px)[at])) continue;
            if (s_const) { if (!s_constok) {
                s_constok = true; s_px = x; shade(); bool dw = s_dt && (L.depthc & 6) == 6;
                if (s_kill || (s_nct == 1 && !dw && L.colorc >> 8 & 1 && s_bl[0].easy && s_bl[0].cs == 4 && s_bl[0].cd == 5 && (s_bl[0].ad == 5 || s_bl[0].ad == 1) && !s_ct[0]->wide && !(s_out[0][3].f > 0))) { s_nothing = true; return; }      // see-through all over
            } else s_nshare++; pixel(at, z); continue; }
            float m0 = l0, m1 = l1, m2 = l2;
            if (coarse) {
                int h = x >> 1; if (h == have) { s_nshare++; pixel(at, z); continue; }
                if (coarse == 2 && y & 1 && h < 512 && s_row[h].id == s_triid && s_row[h].y == y - 1) { have = h; s_kill = s_row[h].kill; memcpy(s_out[0], s_row[h].o, 16); s_nshare++; pixel(at, z); continue; }
                have = h; s_px = h;
                if (!(x & 1)) { float n0 = l0 + ex0, n1 = l1 + ex1, n2 = 1 - n0 - n1; if (n0 >= 0 && n1 >= 0 && n2 >= 0) { m0 += .5f * ex0; m1 += .5f * ex1; m2 = 1 - m0 - m1; } }        // between the two
                if (coarse == 2 && !(y & 1)) { float n0 = m0 + ey0, n1 = m1 + ey1, n2 = 1 - n0 - n1; if (n0 >= 0 && n1 >= 0 && n2 >= 0) { m0 += .5f * ey0; m1 += .5f * ey1; m2 = 1 - m0 - m1; } }
            } else s_px = x;
            float pw_ = 1 / (m0 * a->w + m1 * b->w + m2 * c->w), k0 = m0 * a->w * pw_, k1 = m1 * b->w * pw_, k2 = m2 * c->w * pw_;
            for (u32 i = 0; i < s_npar; i++) if (s_flat[i]) memcpy(R[i], pa[i], 16); else { if (use[i] & 1) mix2(&R[i][0].f, &pa[i][0], &pb[i][0], &pc[i][0], k0, k1, k2); if (use[i] & 2) mix2(&R[i][2].f, &pa[i][2], &pb[i][2], &pc[i][2], k0, k1, k2); }
            u32 ic = L.ps.in0; if (ic >> 8 & 1) { V *p = R[ic >> 10 & 31]; u32 dv = s_ct[0] ? s_ct[0]->div : 1; p[0].f = (x + .5f) * dv; p[1].f = (y + .5f) * dv; p[2].f = z; p[3].f = pw_; }
            shade(); if (coarse == 2 && !(y & 1) && x >> 1 < 512) { int h = x >> 1; s_row[h].id = s_triid; s_row[h].y = y; s_row[h].kill = s_kill; memcpy(s_row[h].o, s_out[0], 16); }
            pixel(at, z);
        }
    }
}
static void tri(const PVtx *a, const PVtx *b, const PVtx *c) {                // clip against the near plane, then project
    const PVtx *v[3] = { a, b, c }; float aw = a->p[3], bw = b->p[3], cw = c->p[3];
    for (int k = 0; k < 2; k++) if ((a->p[k] > aw && b->p[k] > bw && c->p[k] > cw) || (a->p[k] < -aw && b->p[k] < -bw && c->p[k] < -cw)) return;
    if (a->p[2] > aw && b->p[2] > bw && c->p[2] > cw) return;
    if (aw > EPS && bw > EPS && cw > EPS) { raster(&a->s, &b->s, &c->s); return; }
    static float par[4][12][4]; SV s[4]; float cl[4][4]; int m = 0, n;
    for (int i = 0; i < 3 && m < 4; i++) {
        const PVtx *p = v[i], *q = v[(i + 1) % 3]; bool pi = p->p[3] > EPS, qi = q->p[3] > EPS;
        if (pi) { memcpy(cl[m], p->p, 16); memcpy(par[m], p->par, s_npar * 16); m++; }
        if (pi != qi && m < 4) { float t = (EPS - p->p[3]) / (q->p[3] - p->p[3]); for (int k = 0; k < 4; k++) cl[m][k] = p->p[k] + t * (q->p[k] - p->p[k]); for (u32 j = 0; j < s_npar; j++) for (int k = 0; k < 4; k++) par[m][j][k] = p->par[j][k] + t * (q->par[j][k] - p->par[j][k]); m++; }
    }
    for (n = 0; n < m; n++) { float iw = 1 / cl[n][3]; s[n] = (SV){ cl[n][0] * iw * s_vsx + s_vox, cl[n][1] * iw * s_vsy + s_voy, cl[n][2] * iw * s_vsz + s_voz, iw, (const float (*)[4])par[n] }; }
    for (int i = 2; i < n; i++) raster(&s[0], &s[i - 1], &s[i]);
}
static u32 index_at(const void *p, u32 t, u32 i) { return t == 4 ? ((const u16 *)p)[i] : t == 9 ? ((const u32 *)p)[i] : t == 0 ? __builtin_bswap16(((const u16 *)p)[i]) : __builtin_bswap32(((const u32 *)p)[i]); }
// Models come with their fetch shader already compiled to R700 microcode: a vertex
// clause of semantic fetches. Turned back into the attribute list ours carry.
static GX2AttribStream s_fsas[16];
static u32 fs_decode(const u32 *p, GX2AttribStream *o) {
    static const s8 ty[64] = { [0 ... 63] = -1, [1] = 0, [2] = 1, [5] = 2, [6] = 3, [7] = 4, [13] = 5, [14] = 6, [15] = 7, [16] = 8, [22] = 9, [25] = 11, [26] = 10, [29] = 12, [30] = 13, [31] = 14, [32] = 15, [34] = 18, [35] = 19, [47] = 16, [48] = 17 };
    u32 n = 0;
    for (u32 i = 0; i < 16; i++) {
        u32 c0 = pw(p, 2 * i), c1 = pw(p, 2 * i + 1), in = c1 >> 23 & 127; if (c1 >> 29 & 1) continue;      // ALU: instance divisors, not done
        if (in == 2 || in == 3) for (u32 k = 0, cnt = ((c1 >> 10 & 7) | (c1 >> 19 & 1) << 3) + 1; k < cnt; k++) {
            u32 at = 2 * (c0 + 2 * k), w0 = pw(p, at), w1 = pw(p, at + 1), w2 = pw(p, at + 2), nf = w1 >> 28 & 3; int t = ty[w1 >> 22 & 63];
            if ((w0 & 31) != 1 || t < 0 || n == 16 || (w0 >> 8 & 255) < 160) { static u32 told; if (told++ < 4) LOG("vertex fetch %08x %08x %08x not handled", (unsigned)w0, (unsigned)w1, (unsigned)w2); continue; }
            GX2AttribStream *a = &o[n++]; memset(a, 0, sizeof *a); a->location = w1 & 255; a->buffer = (w0 >> 8 & 255) - 160; a->offset = w2 & 0xffff; a->type = (w0 >> 24 & 3) == 3;
            a->format = t | (nf == 1 ? 0x100 : nf == 2 ? 0x800 : 0) | (w1 >> 30 & 1 ? 0x200 : 0); a->mask = (w1 >> 9 & 7) << 24 | (w1 >> 12 & 7) << 16 | (w1 >> 15 & 7) << 8 | (w1 >> 18 & 7);
        }
        if (in == 20 || c1 >> 21 & 1) break;
    }
    return n;
}
#ifdef WATCH        // draws left out, by reason: no shader, geometry shader, GamePad, no target, bad fetch shader
static u32 s_drop[5];
#define DROP(i) (s_drop[i]++, SYS_Report(" drop%d n%u vs %08x ps %08x fs %08x mode %u cb %08x %ux%u db %08x mask %x cbmask %x depthc %x\n", i, (unsigned)count, (unsigned)L.vs.prog, (unsigned)L.ps.prog, (unsigned)L.fs, (unsigned)L.vs.mode, (unsigned)L.cb[0].img, L.cb[0].w, L.cb[0].h, (unsigned)L.db.img, (unsigned)L.mask, (unsigned)L.ps.cbmask, (unsigned)L.depthc))
#else
#define DROP(i) ((void)0)
#endif
#ifdef PROF
u32 g_nsm;
static void ps_note(u32 px, u64 t) { int i = 0; while (i < 127 && s_ps[i].k && s_ps[i].k != L.ps.prog) i++; s_ps[i].k = L.ps.prog; s_ps[i].px += px; s_ps[i].sm += g_nsm; s_ps[i].cl += s_ncl; s_ps[i].in += s_nin; s_ps[i].t += t; s_ps[i].n++; { Target *m = s_ct[0] ? s_ct[0] : s_dt; s_ps[i].info = m->sw << 16 | m->sh << 4 | (s_dt && L.depthc & 2 ? 1 : 0) | (L.colorc >> 8 & 1 ? 2 : 0) | (s_ct[0] ? 4 : 0); } g_nsm = s_ncl = s_nin = 0; }
static void ps_dump(void) { for (int k = 0; k < 40; k++) { int b = 0; for (int i = 1; i < 128; i++) if (s_ps[i].t > s_ps[b].t) b = i; if (!s_ps[b].t) break; u32 p = s_ps[b].px ? s_ps[b].px : 1; SYS_Report("PS %p %3ux%3u %s%s%s %u draws %u px %u ms, %u ns/px; per 100 px: %u samples %u clauses %u alu\n", s_ps[b].k, (unsigned)s_ps[b].info >> 16, (unsigned)s_ps[b].info >> 4 & 0xfff, s_ps[b].info & 1 ? "Z" : "-", s_ps[b].info & 2 ? "B" : "-", s_ps[b].info & 4 ? "C" : "-", (unsigned)s_ps[b].n, (unsigned)s_ps[b].px, (unsigned)PPCTicksToMs(s_ps[b].t), (unsigned)(PPCTicksToUs(s_ps[b].t) * 1000 / p), (unsigned)((u64)s_ps[b].sm * 100 / p), (unsigned)((u64)s_ps[b].cl * 100 / p), (unsigned)((u64)s_ps[b].in * 100 / p)); s_ps[b].t = 0; } memset(s_ps, 0, sizeof s_ps); }
#endif
static void draw_(u32 mode, u32 count, u32 type, const void *ix, u32 base, u32 inst);
static bool s_cksame, chunk_next(u32 mode, u32 count, u32 base, u32 inst);          // the last draw was terrain, and no state has changed since
#define FPS(X) X(14) X(15) X(16) X(17) X(18) X(19) X(20) X(21) X(22) X(23) X(24) X(25) X(26) X(27) X(28) X(29) X(30) X(31)
static void draw(u32 mode, u32 count, u32 type, const void *ix, u32 base, u32 inst) {
    if (g_latte_skip) { s_ndraw++; return; }
    struct { double d[18]; float p[18]; } f;                   // both halves of the title's registers
    #define SV(n) asm volatile("stfd " #n ",0(%0); ps_merge11 0," #n "," #n "; stfs 0,0(%1)" :: "b"(&f.d[n - 14]), "b"(&f.p[n - 14]) : "fr0", "memory");
    #define LD(n) asm volatile("lfs " #n ",0(%1); lfd " #n ",0(%0)" :: "b"(&f.d[n - 14]), "b"(&f.p[n - 14]) : "memory");
    FPS(SV) asm volatile("lfs 30,0(%0); lfs 31,4(%0)" :: "b"(k_const) : "memory");
    int o_ = Z(1); if (ix || !chunk_next(mode, count, base, inst)) { s_cksame = false; draw_(mode, count, type, ix, base, inst); } (void)Z(o_); (void)o_; FPS(LD)
}
// Whole-screen passes that only move a picture, texel for pixel, are copies. So is
// FXAA (gathers from a brightness picture made just for it): at a third of the
// size it mostly blurs, and it costs a quarter of a frame. aa=1 keeps it.
static const u8 *s_luma, *s_luma2;                                    // brightness picture FXAA read last frame, this frame
static bool plain_copy(Target *m, const void *ix, u32 type, u32 count, u32 base) {
    if (m != s_ct[0] || s_nct != 1 || s_dt || L.colorc >> 8 & 1 || (L.mask & 15) != 15 || L.atest & 8 || (L.colorc >> 4 & 7) == 1 || s_x0 || s_y0 || s_x1 != (int)m->sw || s_y1 != (int)m->sh || (count != 3 && count != 6)) return false;
    if (!USE_AA && s_luma && m->key == s_luma && L.cb[0].fmt == 1) return true;
    const Tex *t = NULL; int nt = 0, na = 0; bool fx = false; const Exp *x = NULL;
    for (int i = 0; i < s_psh->ncf; i++) { const Cf *c = &s_psh->cf[i]; if (c->type == C_VTX) return false; na += c->type == C_ALU;
        if (c->type == C_EXP && c->x[0].d) x = &c->x[0];
        if (c->type == C_TEX) for (u32 k = 0; k < c->n; k++, nt++) { const Tex *q = &c->t[k]; const Surf *f = &L.tex[1][q->unit]; if (q->op == 15 && f->fmt == 1 && f->w == m->w && f->h == m->h) { fx = true; s_luma2 = f->img; } else if (!t) t = q; } }
    if (!t || !t->simple || !t->ident) return false;
    if (fx ? USE_AA || nt != 6 : nt != 1 || na || !x || x->m != 15 || x->s[0] != t->d || x->s[1] != t->d + 1 || x->s[2] != t->d + 2 || x->s[3] != t->d + 3) return false;
    Tx *b = &s_tx[1][t->unit]; if (!b->ok) tx_bind(1, t->unit); const Target *q = b->t; const Surf *f = &L.tex[1][t->unit];
    if (!q || q == m || !b->ident || q->wide != m->wide || q->depth || q->sw != m->sw || q->sh != m->sh || q->w != m->w || q->h != m->h || !(f->flags & 4) != !s_srgb[0]) return false;
    if (!fx) {                                                        // corner to corner?
        u32 in = (t->r - s_R[1][0]) / 4; if (in >= s_npar || s_flat[in]) return false; float lx = 9, hx = -9, ly = 9, hy = -9, dv = m->div;
        memset(s_vi, 255, sizeof s_vi);
        for (u32 i = 0; i < count; i++) {
            const PVtx *v = vertex((ix ? index_at(ix, type, i) : i) + base, 0); if (fabsf(v->p[3] - 1) > 1e-4f) return false; float px = v->s.x * dv / m->w, py = v->s.y * dv / m->h;
            if (fabsf(v->par[in][t->in[0]] - px) > 1e-3f || fabsf(v->par[in][t->in[1]] - py) > 1e-3f) return false;
            lx = fminf(lx, px); hx = fmaxf(hx, px); ly = fminf(ly, py); hy = fmaxf(hy, py);
        }
        float need = count == 3 ? 1.99f : .999f; if (lx > 1e-3f || ly > 1e-3f || hx < need || hy < need) return false;
    }
    memcpy(m->px, q->px, m->sw * m->sh * (m->wide ? 8 : 4)); s_npix += m->sw * m->sh; return true;
}
// Blurs and the like: a rectangle over the whole target, each pixel the sum of some samples times fixed weights. Whether it
// is that, and with what weights, is found by running the shader on made-up samples; then it is done with whole numbers.
static bool filter_run(float x, float y, const float (*g)[4][3], int nt) {
    for (u32 i = 0; i < s_npar; i++) for (int k = 0; k < 4; k++) s_R[1][i][k].f = g[i][k][0] + g[i][k][1] * x + g[i][k][2] * y;
    s_kill = false; s_fpn = 0; s_px = x; s_py = y; go(s_psh); bool ok = s_fpn == nt && !s_kill; s_fpn = -1; return ok;
}
#ifdef PROF
#define FNO(n) do { static u32 told; if ((u32)L.ps.prog == 0x43e58900 && m->sw == 80 && told++ < 4) SYS_Report("FILTER no: %d, nt %d fmt %02x srgb %d blend %x mask %x sc %d %d %d %d of %u %u, count %u\n", n, s_fpn, L.cb[0].fmt, s_srgb[0], (unsigned)L.colorc, (unsigned)L.mask, s_x0, s_y0, s_x1, s_y1, (unsigned)m->sw, (unsigned)m->sh, (unsigned)count); return false; } while (0)
#else
#define FNO(n) return false
#endif
static bool filter_draw(Target *m, const void *ix, u32 type, u32 count, u32 base) {
    if (m != s_ct[0] || s_nct != 1 || s_dt || m->wide || m->depth || s_srgb[0] || L.colorc >> 8 & 1 || (L.mask & 7) != 7 || L.atest & 8 || (L.colorc >> 4 & 7) == 1 || s_x0 || s_y0 || s_x1 != (int)m->sw || s_y1 != (int)m->sh || (count != 3 && count != 6) || m->sw > 512 || L.ps.in0 >> 8 & 1 || s_npar > 12) FNO(1);
    int nt = 0; for (int i = 0; i < s_psh->ncf; i++) { const Cf *c = &s_psh->cf[i]; if (c->type != C_TEX && c->type != C_ALU && c->type != C_EXP) FNO(2);
        if (c->type == C_TEX) for (u32 k = 0; k < c->n; k++, nt++) { const Tex *q = &c->t[k]; if (!q->simple || nt == 12) FNO(3); Tx *b = &s_tx[1][q->unit]; if (!b->ok) tx_bind(1, q->unit); if (!b->fast || b->kind != K_T8 || b->tab != s_unit || b->tabw != s_unit || !b->t || b->t == m || b->nlev > 1) FNO(4); } }
    if (nt < 1 || m->sw * m->sh < 400) FNO(5);              // (finding out takes some ten runs of the shader)
    static float g[12][4][3]; PVtx v[3]; float lx = 9, hx = -9, ly = 9, hy = -9, dv = m->div; memset(s_vi, 255, sizeof s_vi);
    for (u32 i = 0; i < count; i++) {
        const PVtx *p = vertex((ix ? index_at(ix, type, i) : i) + base, 0); if (fabsf(p->p[3] - 1) > 1e-4f) FNO(6); float px = p->s.x * dv / m->w, py = p->s.y * dv / m->h; lx = fminf(lx, px); hx = fmaxf(hx, px); ly = fminf(ly, py); hy = fmaxf(hy, py);
        if (i < 3) { v[i] = *p; if (i == 2) {
            float ax = v[1].s.x - v[0].s.x, ay = v[1].s.y - v[0].s.y, bx = v[2].s.x - v[0].s.x, by = v[2].s.y - v[0].s.y, d = ax * by - ay * bx; if (fabsf(d) < 1) FNO(7);
            for (u32 j = 0; j < s_npar; j++) for (int k = 0; k < 4; k++) { float a = v[1].par[j][k] - v[0].par[j][k], b = v[2].par[j][k] - v[0].par[j][k], gx = (a * by - b * ay) / d, gy = (b * ax - a * bx) / d; if (s_flat[j]) gx = gy = 0; g[j][k][1] = gx; g[j][k][2] = gy; g[j][k][0] = v[0].par[j][k] + gx * (.5f - v[0].s.x) + gy * (.5f - v[0].s.y); }
        } } else for (u32 j = 0; j < s_npar; j++) for (int k = 0; k < 4; k++) if (!(fabsf(g[j][k][0] + g[j][k][1] * (p->s.x - .5f) + g[j][k][2] * (p->s.y - .5f) - p->par[j][k]) < 1e-3f)) FNO(8);
    }
    float need = count == 3 ? 1.99f : .999f; if (lx > 1e-3f || ly > 1e-3f || hx < need || hy < need) FNO(9);
    // The weights, at one pixel; then three others must agree.
    static const float K[4] = { .25f, .5f, .75f, 1 }; float bias[4], w[12][4], u0[12][2], du[12], dw[12]; const Tex *tx[12]; u32 W = m->sw, H = m->sh;
    memset(s_fpv, 0, sizeof s_fpv); if (!filter_run(0, 0, g, nt)) FNO(10); for (int c = 0; c < 4; c++) bias[c] = s_out[0][c].f; memcpy(u0, s_fpu, sizeof u0); memcpy(tx, s_fpt, sizeof tx);
    for (int i = 0; i < nt; i++) { memset(s_fpv, 0, sizeof s_fpv); memcpy(s_fpv[i], K, 16); if (!filter_run(0, 0, g, nt)) FNO(11); for (int c = 0; c < 4; c++) { w[i][c] = (s_out[0][c].f - bias[c]) / K[c]; if (!(fabsf(w[i][c]) < 100)) FNO(12); } }
    for (int q = 0; q < 4; q++) {
        float x = q == 1 ? W - 1 : q == 3 ? W / 2 : 0, y = q == 2 ? H - 1 : q == 3 ? H / 2 : 0; u32 r = 12345 + q; for (int i = 0; i < nt; i++) for (int c = 0; c < 4; c++) { r = r * 1664525 + 1013904223; s_fpv[i][c] = (r >> 8 & 0xffff) / 65535.f; }
        if (!filter_run(x, y, g, nt)) FNO(13);
        for (int c = 0; c < 4; c++) if (L.mask >> c & 1) { float s = bias[c]; for (int i = 0; i < nt; i++) s += w[i][c] * s_fpv[i][c]; if (!(fabsf(fminf(fmaxf(s, 0), 1) - fminf(fmaxf(s_out[0][c].f, 0), 1)) < 2e-3f)) {
            FNO(14); } }
        for (int i = 0; i < nt; i++) { float a = s_fpu[i][0] - u0[i][0], b = s_fpu[i][1] - u0[i][1]; if (q == 1) { du[i] = a / (W - 1); if (fabsf(b) > 1e-4f) FNO(15); } else if (q == 2) { dw[i] = b / (H - 1); if (fabsf(a) > 1e-4f) FNO(16); } else if (q == 3 && (fabsf(a - x * du[i]) > 1e-4f || fabsf(b - y * dw[i]) > 1e-4f)) FNO(17); }
    }
    static u16 cx[12][512]; s32 wi[12][4], bi[4]; const Tx *tb[12]; for (int c = 0; c < 4; c++) bi[c] = (s32)(bias[c] * 255 * 65536) + 32768;
    for (int i = 0; i < nt; i++) { const Tx *b = tb[i] = &s_tx[1][tx[i]->unit]; u32 sm = L.smp[1][tx[i]->su][0]; for (u32 x = 0; x < W; x++) cx[i][x] = wrapf(ifloor((u0[i][0] + du[i] * x) * b->l[0].fw), b->l[0].w, sm & 7, b->mw) * 4; for (int c = 0; c < 4; c++) wi[i][c] = (s32)(w[i][c] * 65536 + (w[i][c] < 0 ? -.5f : .5f)); }
    for (u32 y = 0; y < H; y++) {
        const u8 *row[12]; for (int i = 0; i < nt; i++) { const Tx *b = tb[i]; row[i] = px8(b->t) + wrapf(ifloor((u0[i][1] + dw[i] * y) * b->l[0].fh), b->l[0].h, L.smp[1][tx[i]->su][0] >> 3 & 7, b->mh) * b->t->sw * 4; }
        u8 *o = (u8 *)m->px + y * W * 4;
        for (u32 x = 0; x < W; x++, o += 4) {
            s32 r = bi[0], gg = bi[1], bb = bi[2], a = bi[3];
            for (int i = 0; i < nt; i++) { const u8 *p = row[i] + cx[i][x]; const s32 *k = wi[i]; r += p[0] * k[0]; gg += p[1] * k[1]; bb += p[2] * k[2]; a += p[3] * k[3]; }
            #define SAT(v) ((v) < 0 ? 0 : (v) >> 16 > 255 ? 255 : (v) >> 16)
            o[0] = SAT(r); o[1] = SAT(gg); o[2] = SAT(bb); if (L.mask & 8) o[3] = SAT(a);
        }
    }
    s_npix += W * H; s_ntri += count / 3; return true;
}
static void (*s_tri)(const PVtx *a, const PVtx *b, const PVtx *c) = tri;
static void lin_start(u32 count, u32 type, const void *ix, u32 base, u32 inst, bool near) {       // near: what lies before the near plane is cut off
    s_lin.on = false; if (count < (near ? 36 : 96) || inst > 1) return; u32 id[8]; int n = 0; s_lin.near = near;
    for (u32 i = 0; i < 8; i += s_lfew ? 3 : 1) { u32 q = i * (count - 1) / 7; if (ix) { q = index_at(ix, type, q); if (q == (type == 4 ? 0xffff : L.restart)) continue; } id[n++] = q + base; } if (n > (s_lfew ? 1 : 4)) lin_fit(id, n);
}
static void primitives(u32 mode, u32 count, u32 type, const void *ix, u32 base, u32 inst) {
    for (u32 in = 0; in < (inst ? inst : 1); in++) {
        memset(s_vi, 255, sizeof s_vi);
        #define VT(i) ({ u32 q_ = (i); PVtx t_ = *vertex(ix ? index_at(ix, type, q_) + base : q_ + base, in); t_; })
        #define IX(i) ({ u32 q_ = (i); ix ? index_at(ix, type, q_) + base : q_ + base; })
        #define T3(a, b, c) do { u32 i_ = IX(a), j_ = IX(b), k_ = IX(c), sl_ = NVC - 1; if (s_lin.on && lin_out(i_, j_, k_)) { s_nout++; break; } if ((i_ & sl_) != (j_ & sl_) && (j_ & sl_) != (k_ & sl_) && (i_ & sl_) != (k_ & sl_)) s_tri(vertex(i_, in), vertex(j_, in), vertex(k_, in)); \
            else { PVtx x_ = *vertex(i_, in), y_ = *vertex(j_, in), z_ = *vertex(k_, in); x_.s.par = (const float (*)[4])x_.par; y_.s.par = (const float (*)[4])y_.par; z_.s.par = (const float (*)[4])z_.par; s_tri(&x_, &y_, &z_); } } while (0)
        switch (mode) {
        case 4: for (u32 i = 0; i + 2 < count; i += 3) T3(i, i + 1, i + 2); break;
        case 5: for (u32 i = 2; i < count; i++) T3(0, i - 1, i); break;
        case 6: { u32 st = 0; for (u32 i = 0; i < count; i++) { if (ix && index_at(ix, type, i) == (type == 4 ? 0xffff : L.restart)) { st = i + 1; continue; } if (i >= st + 2) { if ((i - st) & 1) T3(i - 1, i - 2, i); else T3(i - 2, i - 1, i); } } break; }
        case 19: for (u32 i = 0; i + 3 < count; i += 4) { T3(i, i + 1, i + 2); T3(i, i + 2, i + 3); } break;
        case 20: for (u32 i = 0; i + 3 < count; i += 2) { T3(i, i + 1, i + 3); T3(i, i + 3, i + 2); } break;
        case 17: for (u32 i = 0; i + 2 < count; i += 3) { PVtx a = VT(i), b = VT(i + 1), c = VT(i + 2), d;
            #define EDGE(p_, q_) ({ float u_ = (p_).p[0] / (p_).p[3] - (q_).p[0] / (q_).p[3], v_ = (p_).p[1] / (p_).p[3] - (q_).p[1] / (q_).p[3]; u_ * u_ + v_ * v_; })
            float ab = EDGE(a, b), bc = EDGE(b, c), ca = EDGE(c, a); if (bc > ab && bc > ca) { d = a; a = b; b = d; } else if (ab > bc && ab > ca) { d = c; c = b; b = d; } d = b;       // b: the corner across from the longest edge; the fourth lies beyond that edge
             for (int k = 0; k < 4; k++) d.p[k] = a.p[k] + c.p[k] - b.p[k]; for (u32 j = 0; j < s_npar; j++) for (int k = 0; k < 4; k++) d.par[j][k] = a.par[j][k] + c.par[j][k] - b.par[j][k]; a.s.par = (const float (*)[4])a.par; b.s.par = (const float (*)[4])b.par; c.s.par = (const float (*)[4])c.par; d.s.par = (const float (*)[4])d.par; if (d.p[3] > EPS) { float iw = 1 / d.p[3]; d.s.x = d.p[0] * iw * s_vsx + s_vox; d.s.y = d.p[1] * iw * s_vsy + s_voy; d.s.z = d.p[2] * iw * s_vsz + s_voz; d.s.w = iw; } s_tri(&a, &b, &c); s_tri(&a, &c, &d); } break;
        default: break;
        }
    }
}
static bool sp_gx(u32 mode, u32 count, u32 type, const void *ix, u32 base); static bool ly_reads(void); static void ly_lost(u32 mode, u32 count, bool depth);
#include "latte_gx.inc"
#include "sprites.inc"
#ifdef PROF
static struct { const void *vs, *ps; u32 mode, n, c, big; u64 t; } s_vsn[48];
static void vs_note(u32 count, u64 t) { int i = 0; while (i < 47 && s_vsn[i].n && (s_vsn[i].vs != L.vs.prog || s_vsn[i].ps != L.ps.prog)) i++; s_vsn[i].vs = L.vs.prog; s_vsn[i].ps = L.ps.prog; s_vsn[i].n++; s_vsn[i].c += count; if (count > s_vsn[i].big) s_vsn[i].big = count; s_vsn[i].t += t; }
static void vs_told(void) { for (int i = 0; i < 48 && s_vsn[i].n; i++) if (PPCTicksToMs(s_vsn[i].t) > 1) SYS_Report("VSN %p ps %p: %u draws %u corners (most %u) %u ms\n", s_vsn[i].vs, s_vsn[i].ps, (unsigned)s_vsn[i].n, (unsigned)s_vsn[i].c, (unsigned)s_vsn[i].big, (unsigned)PPCTicksToMs(s_vsn[i].t)); memset(s_vsn, 0, sizeof s_vsn); }
#endif
static void draw_(u32 mode, u32 count, u32 type, const void *ix, u32 base, u32 inst) {
#ifdef THREADS
    { static u32 n; if (++n % 400 < 30) SYS_Report("DR m%u n%u t%u i%u vs %08x ps %08x fs %08x sem %u cb %08x %ux%u f%x map%u db %08x mask %x cbm %x cc %x dc %x bl %x scan %08x drc %08x tex %08x %ux%u f%x\n", (unsigned)mode, (unsigned)count, (unsigned)type, (unsigned)inst, (unsigned)L.vs.prog, (unsigned)L.ps.prog, (unsigned)L.fs, (unsigned)L.vs.nsem, (unsigned)L.cb[0].img, (unsigned)L.cb[0].w, (unsigned)L.cb[0].h, (unsigned)L.cb[0].fmt, (unsigned)L.cb[0].map, (unsigned)L.db.img, (unsigned)L.mask, (unsigned)L.ps.cbmask, (unsigned)L.colorc, (unsigned)L.depthc, (unsigned)L.blend[0], (unsigned)s_scan, (unsigned)s_drc, (unsigned)L.tex[1][0].img, (unsigned)L.tex[1][0].w, (unsigned)L.tex[1][0].h, (unsigned)L.tex[1][0].fmt); }
#endif
    s_ndraw++;
    static const u32 no_input[8] = { 0x57434653 }; if (!L.fs && !L.vs.nsem) L.fs = no_input;                   // full-screen passes make their corners up
    if (!L.fs || !L.vs.prog || !L.ps.prog) { DROP(0); return; }
    if (L.vs.mode >= GX2_SHADER_MODE_GEOMETRY_SHADER) { static u32 told; if (!told++) LOG("geometry shaders are not supported"); DROP(1); return; }
    if ((L.cb[0].img == s_drc && s_drc != s_scan) || padonly(L.cb[0].img, L.cb[0].w)) {                // for the GamePad: nothing to show it on. Pictures only it reads need no drawing either
        Sh *p = shader(L.ps.prog, L.ps.size, 1); if (p) for (int i = 0; i < p->ncf; i++) if (p->cf[i].type == C_TEX) for (u32 k = 0; k < p->cf[i].n; k++) { const Surf *t = &L.tex[1][p->cf[i].t[k].unit]; if (t->img && (finds(t) || (USE_GX && big_find(t->img)) || padonly(t->img, t->w))) used(t->img, t->w, false); }
        DROP(2); return; }
    if (L.cb[0].map) { DROP(3); return; }                                    // a lower mip level of a target: only level 0 is ever sampled
    poly_offset();
    bool big = big_ok(&L.cb[0]) && (((L.colorc >> 4 & 7) != 1 && L.mask & 15 && L.ps.cbmask & 15) || !(L.depthc & 6) || big_ok(&L.db));       // a shadow pass may still have the picture set
    Target *old = finds(&L.cb[0]); u32 osum = old ? old->sum : 0, nosum = 0; bool owhole = old ? old->whole : true;      // target() forgets it
    s_nct = 0; memset(s_ct, 0, sizeof s_ct); s_dt = NULL; const u32 mk_ = L.mask & L.ps.cbmask & 0xffff; bool lay = ly_ok(&L.cb[0]) && (mk_ & 15) && (L.colorc >> 4 & 7) != 1; if (lay && (mk_ > 15 || (L.depthc & 6 && L.db.img))) {
        lay = false; ly_off("depth or several targets"); }
    if (USE_GX && !big && L.cb[0].img && (L.mask & 15) && (L.ps.cbmask & 15) && held(&L.cb[0])) return;
    if (USE_GX && !big && !((L.colorc >> 4 & 7) != 1 && L.mask & 15 && L.ps.cbmask & 15) && L.db.img && L.depthc & 6 && held(&L.db)) return;
    if (!big) for (int i = 0; i < 4; i++) if (L.cb[i].img && (L.mask >> 4 * i & 15) && (L.ps.cbmask >> 4 * i & 15)) { s_ct[i] = lay ? (s_lyt = (Target){ .key = L.cb[0].img, .w = 1536, .h = 912, .div = 2, .sw = 768, .sh = 456 }, &s_lyt) : target(&L.cb[i], false); s_srgb[i] = L.cb[i].flags & 4; if (s_ct[i]) s_nct = i + 1; }
    if (!big && L.db.img && L.depthc & 6) s_dt = target(&L.db, true);
    Target *m = s_ct[0]; for (int i = 1; i < 4 && !m; i++) m = s_ct[i]; if (!m) m = s_dt; if (!m && !big) { DROP(3); return; }
    if (s_dt && (s_dt->sw != m->sw || s_dt->sh > m->sh + 1000)) { if (s_dt->sw != m->sw) s_dt = NULL; }
    for (int i = 0; i < 18; i++) s_tx[0][i].ok = s_tx[1][i].ok = false;
    static bool asked; bool lend = false; if (!asked && L.cb[0].w == 1536 && L.cb[0].h == 912 && !s_lent) { asked = true; lend = (u32)(s_arp - s_ar0) < 64 * 1024 && (u32)(s_jpool - s_jstart) * 4 < 64 * 1024; }
    if (s_are - s_arp < (s_lent ? 64 : 200) * 1024 || s_je0 - s_jpool < 16384 || s_shn > NSH - 32 || lend) { LOG("shader cache flushed: %u shaders, %u KB decoded, %u KB code", (unsigned)s_shn, (unsigned)(s_arp - s_ar0) >> 10, (unsigned)(s_jpool - s_jstart) >> 8); memset(s_sh, 0, sizeof s_sh); if (lend) {
            const u32 n = LAYER + 256; s_hx[0] = xheap_create(s_ar0, n); s_ar0 += n; s_je0 = (u32 *)((u8 *)s_je0 - n); s_hx[1] = xheap_create(s_je0, n); s_lent = s_hx[0] && s_hx[1]; LOG("shader memory lent to the layers"); }
        s_arp = s_ar0; s_are = (u8 *)s_jstart; s_jpool = s_jstart; s_shn = 0; }
    s_vsh = shader(L.vs.prog, L.vs.size, 0); s_psh = shader(L.ps.prog, L.ps.size, 1); if (!s_vsh || !s_psh) { static u32 told; if (!told++) LOG("out of memory for shaders"); return; }
    bind_sh(s_vsh); bind_sh(s_psh);
    s_nat = 0; u32 nf = L.fs[1]; const GX2AttribStream *as = (const GX2AttribStream *)(L.fs + 8); if (L.fs[0] != 0x57434653) { nf = fs_decode(L.fs, s_fsas); as = s_fsas; } if (nf > 32) { DROP(4);
#ifdef WATCH
        SYS_Report("  fs words %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x\n", (unsigned)L.fs[0], (unsigned)L.fs[1], (unsigned)L.fs[2], (unsigned)L.fs[3], (unsigned)L.fs[4], (unsigned)L.fs[5], (unsigned)L.fs[6], (unsigned)L.fs[7], (unsigned)L.fs[8], (unsigned)L.fs[9]);
#endif
        return; }
    for (u32 i = 0; i < L.vs.nsem; i++) for (u32 j = 0; j < nf; j++) if (as[j].location == L.vs.sem[i] && s_nat < 16) { s_at[s_nat].gpr = i + 1; s_at[s_nat++].a = &as[j]; }
    at_setup();
    if (count > 6 && s_dt && (L.depthc & 6) == 6 && s_ct[0]) s_solid++;
    s_const = s_psh->konst; s_constok = s_nothing = false;
    // Not for 2D (nothing to test depth against), small targets (shadows, glow), or depth alone.
    s_coarse = SHADE && s_dt && L.depthc & 2 && (L.depthc >> 4 & 7) != 7 && s_ct[0] && m->w >= 960 ? SHADE : 0; if (s_coarse == 2 && s_nct > 1) s_coarse = 1;
    blend_setup(); s_npar = L.ps.in0 & 63; if (s_npar > 12) s_npar = 12;
    for (u32 i = 0; i < s_npar; i++) { u32 c = L.ps.in[i]; s_parsrc[i] = 32; s_flat[i] = c >> 10 & 1; memset(s_par[32], 0, 16); for (u32 k = 0; k < 32 && k < L.vs.outn; k++) if (L.vs.outid[k] == (c & 255)) { s_parsrc[i] = k; break; } }
    if (big) {
#ifdef PROF
        u32 np = s_npix; u64 tt = PPCGetTickCount(); (void)Z(3); gx_draw(mode, count, type, ix, base, inst); vs_note(count, PPCGetTickCount() - tt); static Target fake = { .sw = 640, .sh = 480 }; s_ct[0] = &fake; ps_note(s_npix - np, PPCGetTickCount() - tt); s_ct[0] = NULL;
#else
        gx_draw(mode, count, type, ix, base, inst);
#endif
        return;
    }
    (void)Z(2); float dv = 1.f / m->div; s_vsx = L.vp[2] / 2 * dv; s_vox = (L.vp[0] + L.vp[2] / 2) * dv; s_vsy = -L.vp[3] / 2 * dv; s_voy = (L.vp[1] + L.vp[3] / 2) * dv; s_vsz = (L.vp[5] - L.vp[4]) / 2; s_voz = (L.vp[5] + L.vp[4]) / 2;
    s_x0 = L.sc[0] / m->div; s_y0 = L.sc[1] / m->div; s_x1 = (L.sc[0] + L.sc[2] + m->div - 1) / m->div; s_y1 = (L.sc[1] + L.sc[3] + m->div - 1) / m->div; if (s_x1 > (int)m->sw) s_x1 = m->sw; if (s_y1 > (int)m->sh) s_y1 = m->sh;
    if (s_x0 < 0) s_x0 = 0; if (s_y0 < 0) s_y0 = 0;
    if (lay) { Layer *l = ly_get(L.cb[0].img); if (!l || inst > 1 || ly_reads() || !ly_quads(l, mode, count, type, ix, base)) ly_lost(mode, count, false); return; } if (ly_reads()) ly_lost(mode, count, false);
    if (!owhole && m == s_ct[0] && m == old && s_nct == 1) { float hx = fabsf(s_vsx), hy = fabsf(s_vsy); int a = ifloor(s_vox - hx), b = ifloor(s_voy - hy), c = ifloor(s_vox + hx) + 1, d = ifloor(s_voy + hy) + 1;
        if (count <= 12) { float lx = 1e9f, ly = 1e9f, mx = -1e9f, my = -1e9f; bool ok = true; memset(s_vi, 255, sizeof s_vi); for (u32 i = 0; i < count; i++) { const PVtx *v = vertex((ix ? index_at(ix, type, i) : i) + base, 0); if (!(v->p[3] > EPS)) { ok = false; break; } lx = fminf(lx, v->s.x); mx = fmaxf(mx, v->s.x); ly = fminf(ly, v->s.y); my = fmaxf(my, v->s.y); } if (ok && inst < 2 && mode != 17 && lx > -9999 && ly > -9999 && mx < 9999 && my < 9999) { a = ifloor(lx) - 1; b = ifloor(ly) - 1; c = ifloor(mx) + 2; d = ifloor(my) + 2; } }
        if (a < s_x0) a = s_x0; if (b < s_y0) b = s_y0; if (c > s_x1) c = s_x1; if (d > s_y1) d = s_y1;
        m->whole = false; if (a < c && b < d) { if (a < m->bx[0]) m->bx[0] = a; if (b < m->bx[1]) m->bx[1] = b; if (c > m->bx[2]) m->bx[2] = c; if (d > m->bx[3]) m->bx[3] = d; } }
#ifdef WATCH
    u32 px0 = s_npix; { int t0 = -1; for (int i = 0; i < 16; i++) if (L.tex[1][i].img) { t0 = i; break; } Surf *q = &L.tex[1][t0 < 0 ? 0 : t0];
        SYS_Report(" draw m%u n%u t%u vs %08x ps %08x cb %08x %ux%u f%02x db %08x blend %x %08x cc %x mask %x z %x at %u:%f vp %d %d %d %d tex%d %08x %ux%u f%02x tile%u %s\n", (unsigned)mode, (unsigned)count, (unsigned)type, (unsigned)L.vs.prog, (unsigned)L.ps.prog, (unsigned)L.cb[0].img, L.cb[0].w, L.cb[0].h, L.cb[0].fmt | L.cb[0].flags << 8, s_dt ? (unsigned)L.db.img : 0, (unsigned)(L.colorc >> 8 & 255), (unsigned)L.blend[0], (unsigned)(L.colorc >> 4 & 7), (unsigned)L.mask, (unsigned)L.depthc, (unsigned)L.atest, L.aref, (int)L.vp[0], (int)L.vp[1], (int)L.vp[2], (int)L.vp[3], t0, (unsigned)q->img, q->w, q->h, q->fmt | q->flags << 8, q->tile, finds(q) ? "RT" : ""); }
#endif
#ifdef WATCH
    if (s_swaps == 150 && count == 4) {
        memset(s_vi, 255, sizeof s_vi);
        for (u32 i = 0; i < 4; i++) { const PVtx *v = vertex(ix ? index_at(ix, type, i) + base : i + base, 0); char l[256]; int n = sprintf(l, "   v%u pos %.3f %.3f", (unsigned)v->idx, v->p[0], v->p[1]); for (u32 k = 0; k < s_npar && k < 5; k++) n += sprintf(l + n, " p%u %.3f %.3f %.3f %.3f", (unsigned)k, v->par[k][0], v->par[k][1], v->par[k][2], v->par[k][3]); SYS_Report("%s\n", l); }
        static const u8 *seen[32]; static int ns;
        for (int u = 0; u < 3; u++) { const Surf *q = &L.tex[1][u]; if (!q->img || finds(q)) continue; int k = 0; while (k < ns && seen[k] != q->img) k++; if (k < ns || ns == 32) continue; seen[ns++] = q->img;
            SYS_Report("   TEX unit %d %08x %ux%u pitch %u f%02x tile %u swz %u map %08x smp %08x\n", u, (unsigned)q->img, q->w, q->h, q->pitch, q->fmt | q->flags << 8, q->tile, q->swz, (unsigned)q->map, (unsigned)L.smp[1][u][0]);
            for (int y = 0; y < 24; y++) { char l[128]; for (int x = 0; x < 24; x++) { float o[4]; texel(q, x * q->w / 24, y * q->h / 24, 0, o); sprintf(l + x * 4, "%02x%02x", (int)(o[0] * 255) & 255, (int)(o[q->fmt == 0x35 ? 1 : 3] * 255) & 255); } SYS_Report("   %s\n", l); } }
    }
#endif
    if (count <= 6 && mode == 4 && inst < 2 && plain_copy(m, ix, type, count, base)) return;
    { 
#ifdef PROF
        u64 tf = PPCGetTickCount(); u32 nf = s_npix;
#endif
        if (count <= 6 && mode == 4 && inst < 2 && filter_draw(m, ix, type, count, base)) {
#ifdef PROF
            ps_note(s_npix - nf, PPCGetTickCount() - tf);
#endif
            return; } }
    // Lighting maps: small pictures, each from one draw, that mostly come out as they did last time.
    if (count == 3 && mode == 4 && inst < 2 && m->w <= 64 && m->h <= 64 && m == s_ct[0] && s_nct == 1 && !s_dt && !(L.colorc >> 8 & 1) && (L.mask & 15) == 15 && !(L.atest & 8)) {
        u32 h = 0x811c9dc5; bool ok = true;
        #define MIX(p, n) do { const u32 *p_ = (const u32 *)(p); for (u32 i_ = 0; i_ < (n) / 4; i_++) h = (h << 5 | h >> 27) * 5 + p_[i_]; } while (0)
        memset(s_vi, 255, sizeof s_vi);
        for (u32 i = 0; i < 3; i++) { const PVtx *v = vertex((ix ? index_at(ix, type, i) : i) + base, 0); MIX(v->p, 16); MIX(v->par, s_npar * 16); }
        MIX(&s_psh->key, 4); MIX(&s_psh->sum, 4); MIX(L.vp, 24); MIX(L.sc, 16); h = (h << 5 | h >> 27) * 5 + (L.cb[0].fmt << 16 | L.cb[0].flags);
        if (s_psh->rel) ok = false; for (u32 i = 0; i < 256; i++) if (s_psh->ur[i >> 5] >> (i & 31) & 1) MIX(L.ur[1][i], 16);
        for (int i = 0; i < s_psh->ncf; i++) { const Cf *c = &s_psh->cf[i]; if (c->type == C_VTX) ok = false; for (int k = 0; k < 2; k++) if (c->kc && c->km[k]) MIX(&c->kc[k * 128], c->km[k] == 1 ? 256 : 512);
            if (c->type == C_TEX) for (u32 k = 0; k < c->n; k++) { const Tex *t = &c->t[k]; const Surf *q = &L.tex[1][t->unit]; u32 n = q->w * q->h * bits(q->fmt) / 8; if (bc(q->fmt)) n /= 16; if (t->op < 2 || !q->img || q->depth > 1 || finds(q) || n > 65536) ok = false; else { MIX(q, sizeof *q); MIX(L.smp[1][t->su], 12); if (!k || c->t[k - 1].unit != t->unit) { u32 ts = tex_sum(q->img, n); MIX(&ts, 4); } } } }
        if (ok) { nosum = h | 1;
#ifdef PROF
            static u32 same, diff, none; if (osum == nosum) same++; else if (osum) diff++; else none++; if ((same + diff + none) % 200 == 0) SYS_Report("MAPS %u same %u changed %u fresh\n", (unsigned)same, (unsigned)diff, (unsigned)none);
#endif
            if (osum == nosum) { m->sum = osum; return; }
            if (lm_swap(osum, nosum, m)) { m->sum = nosum; return; }
            // They change slowly: a quarter of them in each picture, or an eighth where pictures come quickly. But when they begin to, after a picture in which none
            // did, it is a new scene with another light: then all of them at once.
            static u32 pic, now, before; if (pic != s_npic) { before = pic + 1 == s_npic ? now : 0; pic = s_npic; now = 0; } if (osum) now++;
            if (osum && before && ((m - s_tg) + s_npic) & (s_slow ? 3 : 7)) { m->sum = osum; return; } }
    }
    if (nosum) m->sum = nosum;
#ifdef PROF
    u32 np = s_npix; u64 tt = PPCGetTickCount();
#endif
    if (inst > 1 || !sp_quads(m, mode, count, type, ix, base)) { lin_start(count, type, ix, base, inst, false); primitives(mode, count, type, ix, base, inst); s_lin.on = false; }
#ifdef PROF
    ps_note(s_npix - np, PPCGetTickCount() - tt);
#endif
#ifdef WATCH
    SYS_Report("   -> %u px, last pos %f %f %f %f par0 %f %f %f %f out %f %f %f %f\n", (unsigned)(s_npix - px0), s_poso[0].f, s_poso[1].f, s_poso[2].f, s_poso[3].f, s_par[0][0].f, s_par[0][1].f, s_par[0][2].f, s_par[0][3].f, s_out[0][0].f, s_out[0][1].f, s_out[0][2].f, s_out[0][3].f);
#endif
}

// ---- running commands ---------------------------------------------------------------------
static void clear(const Surf *s, const float *c) {
    if (g_latte_skip && USE_GX) return; if (big_ok(s)) { if (s->fmt != 1) big_clear(s, c); return; }
    if (ly_ok(s) && ly_clear(s, c)) return;
    if (USE_GX && held(s)) return; Target *t = target(s, false); if (!t) return; u32 n = t->sw * t->sh; put(t, 0, c, s->flags & 4);
    if (t->wide) { u64 v = *(u64 *)t->px, *d = t->px; for (u32 i = 0; i < n; i++) d[i] = v; } else { u32 v = *(u32 *)t->px, *d = t->px; for (u32 i = 0; i < n; i++) d[i] = v; }
}
static void copy_surf(const Surf *s, const Surf *d) {
    if (ly_find(s->img) || ly_ok(d)) ly_off("copied");
    // In a picture left out, only copies of what was not drawn are left out: others may be made once and be needed for good.
    if (USE_GX) { if (g_latte_skip && (big_find(s->img) || finds(s) || big_ok(d))) return; if (big_ok(d)) { Big *a = big_find(s->img); if (a && a != big_find(d->img) && (a == s_own || a == s_same || a->pend || a->saved)) { big_keep(a, true); Big *b = big_get(d); big_bind(d); if (a->saved) big_show(a); b->ver = ++s_gver; } return; } if (big_ok(s) && !big_pull(s)) return; }
    Target *a = finds(s); if (!a) {                              // real pixels
        if (s->w != d->w || s->h != d->h || bits(s->fmt) != bits(d->fmt)) return; u32 bp = bits(s->fmt), w = s->w, h = s->h; if (bc(s->fmt)) { w = (w + 3) / 4; h = (h + 3) / 4; }
        for (u32 y = 0; y < h; y++) for (u32 x = 0; x < w; x++) memcpy((u8 *)d->img + texel_off(d, x, y, 0, bp), s->img + texel_off(s, x, y, 0, bp), bp / 8);
        return;
    }
    if (d->img != s_drc) used(s->img, s->w, true); a->used = ++s_skipd; Target *b = target(d, a->depth); a = finds(s); if (!a || !b) return;
    px8(a); for (u32 y = 0; y < b->sh; y++) for (u32 x = 0; x < b->sw; x++) { u32 p = y * a->sh / b->sh * a->sw + x * a->sw / b->sw, q = y * b->sw + x; if (a->depth) ((float *)b->px)[q] = ((float *)a->px)[p]; else { float c[4]; get(a, p, c, s->flags & 4); put(b, q, c, d->flags & 4); } }
}
// A context state is the title's own copy of all registers (41 KB, ours needs 11). Libraries keep one each and
// expect to find everything as they left it. What is set goes into the current one: written there when it changes.
#define CTX_MAGIC 0x57344331
static u32 *s_ctx;
#ifdef PROF
static u32 s_nctx, *s_lastctx[2]; static u64 s_tctx;
#endif
static void context(u32 *to, bool fresh) {
    _Static_assert(sizeof L + sizeof s_mip + 4 <= 0xa100, "context state");
    if (to == s_ctx && !fresh) return;
#ifdef PROF
    s_nctx++; u64 t0 = PPCGetTickCount(); s_lastctx[1] = s_lastctx[0]; s_lastctx[0] = to;
#endif
    s_cksame = false;
    if (s_ctx && s_ctx != to) { s_ctx[0] = CTX_MAGIC; memcpy(s_ctx + 1, &L, sizeof L); memcpy((u8 *)(s_ctx + 1) + sizeof L, s_mip, sizeof s_mip); }
    if (fresh) memset(&L, 0, sizeof L), memset(s_mip, 0, sizeof s_mip); else if (to && to[0] == CTX_MAGIC) { memcpy(&L, to + 1, sizeof L); memcpy(s_mip, (u8 *)(to + 1) + sizeof L, sizeof s_mip); }
    s_ctx = to;
#ifdef PROF
    s_tctx += PPCGetTickCount() - t0;
#endif
}
#ifdef PROF
static u32 s_brk[64], s_seenop[64]; static void run_(u32 op, const u32 *a, u32 n); static void run(u32 op, const u32 *a, u32 n) { bool w = s_cksame; run_(op, a, n); s_seenop[op & 63]++; if (w && !s_cksame && op != CALL) s_brk[op & 63]++; }
#define run run_
#endif
static void run(u32 op, const u32 *a, u32 n) {
    #define SET(d, s, n) do { if (memcmp(d, s, n)) { memcpy(d, s, n); s_cksame = false; } } while (0)
    switch (op) {
    case ABUF: if (a[0] & 15) s_cksame = false; break;
    case SHVS: if (L.vs.prog != (const u32 *)a[0] || L.vs.size != a[1]) s_cksame = false; break;
    case SHPS: if (L.ps.prog != (const u32 *)a[0] || L.ps.size != a[1] || L.ps.in0 != a[2] || L.ps.cbmask != a[3]) s_cksame = false; break;
    case SHFS: if (L.fs != (const u32 *)a[0]) s_cksame = false; break;
    case CB: case DB: case TEX: case SMP: case UREG: case DRAW: case VIEW: case SCIS: case DEPTHC: case BLENDC: case COLORC: case ALPHAC: case POLYC: case POLYO: case MASKC: case CALL: case CTX: break;       // these look for themselves
    default: s_cksame = false; }
#ifdef CMDLOG
    { static const char *const nm[] = { [CB] = "CB", [DB] = "DB", [TEX] = "TEX", [SMP] = "SMP", [UREG] = "UREG", [VIEW] = "VIEW", [SCIS] = "SCIS", [DRAW] = "DRAW", [DRAWI] = "DRAWI", [SCAN] = "SCAN", [CLEAR] = "CLEAR", [COPYS] = "COPYS", [CTX] = "CTX", [CALL] = "CALL", [ABUF] = "ABUF", [BLENDC] = "BLENDC", [COLORC] = "COLORC", [MASKC] = "MASKC", [SHFS] = "SHFS", [SHPS] = "SHPS", [SHVS] = "SHVS" };
      static u32 f, k; if (f != s_swaps) { f = s_swaps; k = 0; } if (f % CMDLOG < 2 && k++ < 90) { const float *q = (const float *)a; bool fl = op == UREG || op == VIEW; u32 o = op == UREG;
        if (op == ABUF) { const float *v = (const float *)a[3]; for (u32 i = 0; i < a[1] / 4 && i < 16; i += 4) SYS_Report("   %.3f %.3f %.3f %.3f\n", v[i], v[i + 1], i + 2 < a[1] / 4 ? v[i + 2] : 0, i + 3 < a[1] / 4 ? v[i + 3] : 0); }
        if (op == TEX) { const u32 *v = (const u32 *)a[1]; u32 w = 0, h = 0, dup = 0, nd = 0; for (u32 y = 0; y < 512; y++) for (u32 x = 0; x < 512; x++) if (v[y * 512 + x] & 0xffffff00) { if (x > w) w = x; if (y > h) h = y; if (!(x & 1)) { nd++; dup += v[y * 512 + x] == v[y * 512 + x + 1]; } } SYS_Report("   filled to %u %u, pairs %u of %u; %08x %08x\n", (unsigned)w, (unsigned)h, (unsigned)dup, (unsigned)nd, (unsigned)v[512 * 20 + 20], (unsigned)v[512 * 200 + 100]); }
        if (fl) SYS_Report("C%u %s %x: %.3f %.3f %.3f %.3f\n", (unsigned)f, nm[op], (unsigned)a[0], q[o], q[o + 1], n > 2 + o ? q[o + 2] : 0, n > 3 + o ? q[o + 3] : 0);
        else SYS_Report("C%u %s(%u) %x %x %x %x %x %x %x %x skip %d\n", (unsigned)f, op < sizeof nm / sizeof *nm && nm[op] ? nm[op] : "?", (unsigned)op, (unsigned)a[0], (unsigned)(n > 1 ? a[1] : 0), (unsigned)(n > 2 ? a[2] : 0), (unsigned)(n > 3 ? a[3] : 0), (unsigned)(n > 4 ? a[4] : 0), (unsigned)(n > 5 ? a[5] : 0), (unsigned)(n > 6 ? a[6] : 0), (unsigned)(n > 7 ? a[7] : 0), g_latte_skip); } }
#endif
    switch (op) {
    case CB: SET(&L.cb[a[0] & 7], a + 1, sizeof(Surf)); break; case DB: { Surf s; memcpy(&s, a, sizeof s); s.depth = 0xffff; SET(&L.db, &s, sizeof s); } break;
    case TEX: { u32 st = a[0] >> 8 & 1, u = (a[0] & 255) % 18; SET(&L.tex[st][u], a + 1, sizeof(Surf)); if (n > 7) { s_mip[st][u].p = (const u8 *)a[7]; s_mip[st][u].n = a[8]; } else s_mip[st][u].n = 1; break; }
    case SMP: SET(L.smp[a[0] >> 8 & 1][(a[0] & 255) % 18], a + 1, 12); break;
    case UBLK: { u32 s = a[0] >> 8 & 1, i = a[0] & 15; L.ublen[s][i] = a[1]; L.ub[s][i] = (const u8 *)a[2]; break; }
    case UREG: { u32 s = a[0] >> 16 & 1, o = a[0] & 0xffff, c = n - 1; if (o + c > 1024) break; u32 *d = &L.ur[s][0][0].u + o; if (!s && o + c <= 16) memcpy(d, a + 1, c * 4); else SET(d, a + 1, c * 4); break; }
    case ABUF: L.ab[a[0] & 15].size = a[1]; L.ab[a[0] & 15].stride = a[2]; L.ab[a[0] & 15].p = (const u8 *)a[3]; break;
    case SHVS: L.vs.prog = (const u32 *)a[0]; L.vs.size = a[1]; L.vs.mode = a[2] >> 16; L.vs.nsem = a[2] & 255; L.vs.outn = a[2] >> 8 & 255; memcpy(L.vs.sem, a + 3, (L.vs.nsem + 3) & ~3); memcpy(L.vs.outid, a + 3 + (L.vs.nsem + 3) / 4, (L.vs.outn + 3) & ~3); break;
    case SHPS: L.ps.prog = (const u32 *)a[0]; L.ps.size = a[1]; L.ps.in0 = a[2]; L.ps.cbmask = a[3]; memcpy(L.ps.in, a + 4, (n - 4) * 4); break;
    case SHFS: L.fs = (const u32 *)a[0]; break; case SHGS: L.gs = (const void *)a[0]; break;
    case VIEW: SET(L.vp, a, 24); break; case SCIS: SET(L.sc, a, 16); break; case DEPTHC: SET(&L.depthc, a, 4); break; case BLENDC: SET(&L.blend[a[0] & 7], a + 1, 4); break; case COLORC: SET(&L.colorc, a, 4); break;
    case ALPHAC: SET(&L.atest, a, 4); SET(&L.aref, a + 1, 4); break; case POLYC: { u32 v = a[0] & 1 << 31 ? (a[0] & 0x7ff) | (L.poly & 0x1800) : a[0]; SET(&L.poly, &v, 4); } break; case POLYO: SET(L.poff, a, 16); break; case MASKC: SET(&L.mask, a, 4); break; case BCOL: memcpy(L.bcol, a, 16); break;
    case RESTART: L.restart = a[0]; break; case CTX: context((u32 *)a[0], a[1]); break;
    case CLEAR: { Surf s; memcpy(&s, a, sizeof s); clear(&s, (const float *)(a + 6)); break; }
    case CLEARD: { Surf s; memcpy(&s, a, sizeof s); s.depth = 0xffff; if (!(a[7] & 1)) break; if (big_ok(&s)) { float q; memcpy(&q, a + 6, 4); if (!g_latte_skip) big_zclear(s.img, q); break; } if (USE_GX && (g_latte_skip || held(&s))) break; Target *t = target(&s, true); float z; memcpy(&z, a + 6, 4); if (t) for (u32 i = 0; i < t->sw * t->sh; i++) ((float *)t->px)[i] = z; break; }
    case DRAW: draw(a[0], a[1], 0, NULL, a[2], a[3]); break; case DRAWI: draw(a[0], a[1], a[2], (const void *)a[3], a[4], a[5]); break;
    case CALL: play((const u32 *)a[0], a[1] / 4); break;
    case COPYS: { Surf s, d; memcpy(&s, a, sizeof s); memcpy(&d, a + 6, sizeof d); copy_surf(&s, &d); break; }
    case SCAN: TRACE("SCAN %x of %08x\n", (unsigned)a[1], (unsigned)a[0]); if (a[1] & 1) { s_scan = (const u8 *)a[0]; s_scanned = true; s_shown = false; used(s_scan, a[2], true); } else s_drc = (const u8 *)a[0]; break;
    }
}
#ifdef PROF
#undef run
#endif
void latte_stat(void) { SYS_Report("GPU swaps %u, this frame %u draws %u tris %u px, faults %u disk %u\n", (unsigned)s_swaps, (unsigned)s_ndraw, (unsigned)s_ntri, (unsigned)s_npix, (unsigned)g_vm.faults, (unsigned)g_vm.disk_in); }
static struct { u32 m; void *p; u32 n; } s_inv[128]; static u32 s_ninv;               // memory the title wrote during frames that were not drawn
static void wm_new(void) { static u32 was; if (s_frame - was < 600) return; was = s_frame; memset(s_wmap, 0, sizeof s_wmap); for (int i = 0; i < 64; i++) if (s_ts[i].p) wm_add(s_ts[i].p, s_ts[i].n); for (int i = 0; i < NGT; i++) if (s_gt[i].gx) gt_mark(&s_gt[i]); memset(s_bc, 0, sizeof s_bc); }
static void wrote(u32 m, void *p, u32 n) { bool tex = false; if (m & 0x42) { s_cksame = false; if ((tex = wm_any(p, n))) gt_wrote(p, n), ts_wrote(p, n); } if (m & 0x41) rep_wrote(p, n); if (!tex) return; if (n < 1024) for (u32 q = (u32)p & ~7, e = (u32)p + n; q < e; q += 8) { Bc *b = &s_bc[(q >> 3 ^ q >> 12) & 511]; if ((u32)b->key - (u32)p < n) b->key = NULL; } else for (int i = 0; i < 512; i++) if ((u32)s_bc[i].key - (u32)p < n) s_bc[i].key = NULL; }
static void present_(void);
static void inv_all(void) { int o = Z(14); wm_new(); for (u32 i = 0; i < s_ninv; i++) wrote(s_inv[i].m, s_inv[i].p, s_inv[i].n); s_ninv = 0; (void)Z(o); (void)o; }
static void present(void) { present_(); if (!g_latte_skip) inv_all(); }
static bool s_restful;                                            // a loading screen: skipped to give the loader time
bool latte_begin(void) { if (s_ndraw || s_restful || g_opt.every) return false; g_latte_skip = 0; ZRESET; inv_all(); s_t0 = PPCGetTickCount(); return true; }      // draw this frame after all
static void present_(void) {
#ifdef WATCH
    if (!g_latte_skip) { SYS_Report("JIT check: %u clause runs compared, %u wrong; dropped %u %u %u %u %u\n", (unsigned)s_jcheck, (unsigned)s_jbad, (unsigned)s_drop[0], (unsigned)s_drop[1], (unsigned)s_drop[2], (unsigned)s_drop[3], (unsigned)s_drop[4]); memset(s_drop, 0, sizeof s_drop); }
#endif
    static u8 *gx; static u32 gw, gh; Target *t = find(s_scan); u64 now = PPCGetTickCount();
    s_swaps++; s_frame++; g_latte_pics++;
#if defined TIMES && !defined PROF
    if (s_ndraw && !g_latte_skip) SYS_Report("AT %u ms\n", (unsigned)PPCTicksToMs(PPCGetTickCount()));
#endif
    if (s_ndraw && !g_latte_skip) LOG("frame %u: %u draws, %u triangles, %u pixels, %u shared, %u ms%s; bad ops %x %x %x %x; jit %u groups %u slow; vm %u faults %u disk", (unsigned)s_swaps, (unsigned)s_ndraw, (unsigned)s_ntri, (unsigned)s_npix, (unsigned)s_nshare, (unsigned)PPCTicksToMs(now - s_t0), t ? "" : " (no TV image)",
        (unsigned)s_badop[0], (unsigned)s_badop[1], (unsigned)s_badop[2], (unsigned)s_badop[3], (unsigned)s_jgroups, (unsigned)s_jslow, (unsigned)g_vm.faults, (unsigned)g_vm.disk_in);
#ifdef PROF
    if (s_ndraw && !g_latte_skip) { static u32 top[2]; unsigned t0, t1; u32 a = xheap_used(s_heap, &t0), b = xheap_used(s_gheap, &t1); if (a > top[0]) top[0] = a; if (b > top[1]) top[1] = b; struct mallinfo mi = mallinfo(); SYS_Report("RAM host %u KB used, %u KB taken, %u KB never; targets %u of %u KB (most %u); GX textures %u of %u KB (most %u); jit %u KB of %u; decoded %u KB of %u\n", (unsigned)mi.uordblks >> 10, (unsigned)mi.arena >> 10, (unsigned)((u32)SYS_GetArena1Hi() - (u32)SYS_GetArena1Lo()) >> 10, (unsigned)a >> 10, (unsigned)t0 >> 10, (unsigned)top[0] >> 10, (unsigned)b >> 10, (unsigned)t1 >> 10, (unsigned)top[1] >> 10, (unsigned)((u8 *)s_jpool - (u8 *)s_jstart) >> 10, (unsigned)((u8 *)s_je0 - (u8 *)s_jstart) >> 10, (unsigned)(s_arp - s_ar0) >> 10, (unsigned)(s_are - s_ar0) >> 10); }
    if (s_ndraw && !g_latte_skip) { extern u64 g_dt[3]; extern u32 g_dn[3]; SYS_Report("DISC small %u in %u ms, big %u in %u ms, aes %u in %u ms\n", (unsigned)g_dn[0], (unsigned)PPCTicksToMs(g_dt[0]), (unsigned)g_dn[1], (unsigned)PPCTicksToMs(g_dt[1]), (unsigned)g_dn[2], (unsigned)PPCTicksToMs(g_dt[2])); }
    if (s_ndraw && !g_latte_skip) { VmStats *v = &g_vm; SYS_Report("SWAP code %u read %u MB early %u blocks in %u single %u, out %u; pool %u, came along %u, evict %u clean %u direct %u; disk %u ms wait %u ms; tables %u KB; file pages in %u, %u times, %u ms, own first %u\n", (unsigned)v->code, (unsigned)v->in_kb >> 10, (unsigned)v->early, (unsigned)v->blk_in, (unsigned)v->one_in, (unsigned)v->blk_out, (unsigned)v->pool_in, (unsigned)v->ahead, (unsigned)v->evict, (unsigned)v->clean, (unsigned)v->direct, (unsigned)PPCTicksToMs(v->disk_ticks), (unsigned)PPCTicksToMs(v->wait_ticks), (unsigned)v->tables * 4, (unsigned)v->file_in, (unsigned)v->file_n, (unsigned)PPCTicksToMs(v->file_ticks), (unsigned)v->unfile); }
#endif
#ifdef WATCH
    if (!g_latte_skip) for (int i = 0; i < NTG; i++) if (s_tg[i].px) { Target *q = &s_tg[i]; u32 a[4] = { 0 }, n = q->sw * q->sh; if (!q->depth && !q->wide) for (u32 k = 0; k < n; k++) for (int c = 0; c < 4; c++) a[c] += ((u8 *)q->px)[k * 4 + c]; SYS_Report("  target %08x %ux%u /%u%s%s mean %u %u %u %u%s\n", (unsigned)q->key, (unsigned)q->w, (unsigned)q->h, (unsigned)q->div, q->depth ? " depth" : "", q->wide ? " wide" : "", (unsigned)(a[0] / n), (unsigned)(a[1] / n), (unsigned)(a[2] / n), (unsigned)(a[3] / n), q == t ? " <- TV" : ""); }
#endif
#if defined PROF || defined CORES
    if (s_ndraw && !g_latte_skip) { int k = 0; u32 b = 0; for (int i = 0; i < 192; i++) if (s_lm[i].px) k++, b += s_lm[i].n; for (int i = 0; i < NTG; i++) if (s_tg[i].px) SYS_Report("TG %08x %ux%u /%u %s%s %u KB%s\n", (unsigned)s_tg[i].key, (unsigned)s_tg[i].w, (unsigned)s_tg[i].h, (unsigned)s_tg[i].div, s_tg[i].depth ? "D" : "", s_tg[i].wide ? "W" : "", (unsigned)(s_tg[i].sw * s_tg[i].sh * (s_tg[i].wide ? 8 : 4)) >> 10, s_tg[i].used <= s_pic[1] ? " stale" : ""); SYS_Report("LMCACHE %u hits %u made; holds %d, %u KB\n", (unsigned)s_lmhit, (unsigned)s_lmnew, k, (unsigned)b >> 10); s_lmhit = s_lmnew = 0; }
#endif
#ifdef PROF
    { extern u32 g_zpc[64][4], g_hp[8]; static u32 n; if (s_ndraw && !g_latte_skip && !(++n & 63)) { SYS_Report("HEAPS free %u: %u MB, alloc %u: %u MB; uniform %u packed %u raw %u zero %u\n", (unsigned)g_hp[0], (unsigned)g_hp[1] >> 10, (unsigned)g_hp[2], (unsigned)g_hp[3] >> 10, (unsigned)g_vm.uniform, (unsigned)g_vm.packed, (unsigned)g_vm.raw, (unsigned)g_vm.zero);
        for (int k = 0; k < 14; k++) { int b = k; for (int i = k; i < 64; i++) if (g_zpc[i][1] + g_zpc[i][2] + g_zpc[i][3] > g_zpc[b][1] + g_zpc[b][2] + g_zpc[b][3]) b = i; u32 t[4]; memcpy(t, g_zpc[b], 16); memcpy(g_zpc[b], g_zpc[k], 16); memcpy(g_zpc[k], t, 16); SYS_Report("ZPC %08x new %u uniform %u other %u\n", (unsigned)t[0], (unsigned)t[1], (unsigned)t[2], (unsigned)t[3]); } } }
    { static VmStats o; if (s_ndraw && !g_latte_skip) SYS_Report("AT %u ms\n", (unsigned)PPCTicksToMs(now)); if (s_ndraw && !g_latte_skip) SYS_Report("FRAME swap wait %u ms (disk %u, %u alone, %u direct), %u disk reads %u blocks, %u faults, pack %u ms, unpack %u ms, %u evicted; jit at %p heap %p\n", (unsigned)PPCTicksToMs(g_vm.wait_ticks - o.wait_ticks), (unsigned)PPCTicksToMs(g_vm.disk_ticks - o.disk_ticks), (unsigned)(g_vm.one_in - o.one_in), (unsigned)(g_vm.direct - o.direct), (unsigned)(g_vm.disk_in - o.disk_in), (unsigned)(g_vm.blk_in - o.blk_in), (unsigned)(g_vm.faults - o.faults), (unsigned)PPCTicksToMs(g_vm.pack_ticks - o.pack_ticks), (unsigned)PPCTicksToMs(g_vm.unpack_ticks - o.unpack_ticks), (unsigned)(g_vm.evict - o.evict), s_jstart, s_heap); if (s_ndraw && !g_latte_skip) { extern void vm_who(void); vm_who(); ps_dump(); } o = g_vm; }
#endif
#ifdef PROF
    { static u32 told; if (!g_latte_skip) { s_trace = s_solid && s_gdraws < 250 && s_gtris > 5000 && told < 3; told += s_trace;
#ifdef FTRACE
        { static u32 n; if (s_ndraw > 8 && ++n % FTRACE < 2 && n / FTRACE && n / FTRACE < 6) s_trace = true; }
#endif
        TRACE("TRACE scan %p\n", s_scan); } }
#endif
#ifdef PROF
    { extern void sched_runs(void); if (!g_latte_skip) { sched_runs(); vs_told(); } }
    if (!g_latte_skip) { g_prof_lv = s_solid && s_gtris > 5000; SYS_Report("CYCLE between: busy %u idle %u ms; picture: busy %u idle %u ms\n", (unsigned)g_prof_c[1][0], (unsigned)g_prof_c[1][1], (unsigned)g_prof_c[0][0], (unsigned)g_prof_c[0][1]); memset(g_prof_c, 0, sizeof g_prof_c); }
#endif
#ifdef PROF
    if (!g_latte_skip) { z_told(); char b[400]; int n = 0; for (int i = 0; i < 64; i++) if (s_seenop[i]) n += snprintf(b + n, sizeof b - n, " %d:%u/%u", i, (unsigned)s_brk[i], (unsigned)s_seenop[i]); SYS_Report("STATE op:broke/seen, fast %u:%s; contexts %u %u us, last %p %p\n", (unsigned)s_fastn, b, (unsigned)s_nctx, (unsigned)PPCTicksToUs(s_tctx), s_lastctx[0], s_lastctx[1]); s_nctx = 0; s_tctx = 0; s_fastn = 0; memset(s_brk, 0, sizeof s_brk); memset(s_seenop, 0, sizeof s_seenop); }
#endif
    if (!g_latte_skip) gx_stat();
#ifdef PROF
    { extern void sched_dump(void); static u32 n; if (!s_solid && !(++n % DUMPN)) sched_dump(); }
#endif
    (void)Z(13); s_ndraw = s_ntri = s_npix = s_nshare = 0; bool drawn = !g_latte_skip; 
    // A flat picture while no button is pressed is a loading screen, or might as well be one:
    // drawing it gets a ninth of the time (but once in 2 s at least), the loader the rest.
    static u32 keys; static u64 last, key; static bool flat; if (drawn) { flat = !(g_latte_solid = s_solid); g_latte_deep = s_deep || !USE_GX; last = now; } s_solid = s_deep = 0;
    static bool s_solid0; static u64 s_gone; if (drawn) s_solid0 = g_latte_solid;
    if (keys != g_keys) { keys = g_keys; key = now; }
    static u32 count; static u64 cost, end; if (drawn) { s_npic++; g_latte_new = 4; cost = now - s_t0; s_slow = cost > PPCMsToTicks(90); if (cost > PPCMsToTicks(200) && g_latte_solid && cost < PPCMsToTicks(600)) cost = PPCMsToTicks(200); end = now; g_latte_due = false; }        // every 0: as soon as the title has caught up with the clock, or for half the time if it never does (a big scene: 200 ms, for more pictures)
    s_restful = g_opt.every != 1 && flat && now - last < PPCMsToTicks(2000) && now - last < 8 * cost && now - key > PPCMsToTicks(3000);
    u64 rest = g_latte_computes && !g_latte_deep ? PPCMsToTicks(400) : s_slow ? cost / 2 : cost;                                    // a loading screen that computes: a picture now and then is enough
    // Skipping helps a title that is held up by the pictures. One whose own work for a frame takes longer than 45 ms goes by the
    // clock and not by its frames: there each frame is drawn, but for three in 48, to see whether that is still so (two in a
    // row that are not drawn are what it takes to measure it). One that only loads for a moment must not get there: it would run in slow motion.
    static u32 own, row, slow;       /* with other threads computing all the time (Minecraft) the clock rules in any case: 15 ms */ static bool was; if (!drawn && was && s_solid0) { u64 g = now - s_gone; u32 ms = g < PPCMsToTicks(400) ? PPCTicksToMs(g) : 400; own = own ? ms < own ? (own + ms * 3) / 4 : (own * 3 + ms) / 4 : ms; u32 lim = g_latte_computes ? 15 : 45; if (own <= lim) slow = slow > 8 ? slow - 8 : 0; else if (slow < 16) slow++; } was = !drawn; s_gone = now;
    if (drawn && !s_solid0) own = slow = 0; if (slow >= 8 && s_solid0 && (!g_latte_computes || g_latte_deep) && ++row % 48 > 2) rest = 0;
    g_latte_skip = (g_opt.every ? ++count < g_opt.every : !g_latte_due && now - end < rest && now - end < PPCMsToTicks(4000)) || s_restful; if (!g_latte_skip) count = 0;
    static bool video; if (drawn) video = s_video, s_video = false; if (video && !g_opt.every) g_latte_skip = g_latte_late;       // costs next to nothing: every frame, unless behind the clock
    if (!drawn) { g_frames++; s_t0 = PPCGetTickCount(); return; }
    s_pic[1] = s_pic[0]; s_pic[0] = s_skipd; used_next(); s_luma = s_luma2; s_luma2 = NULL;
    if (s_shown) { s_shown = s_scanned = false; video_flip(true); goto end; } s_scanned = false;
    if (USE_GX) chunk_end();
    Big *big = USE_GX ? big_find(s_scan) : NULL; if (big && !(big == s_own || big == s_same) && !big_fill(big)) big = NULL;
    if (big) { if (big != s_own && big != s_same) { big_pf(false); big_show(big); } GX_SetZCompLoc(GX_TRUE); GX_SetColorUpdate(GX_TRUE); s_gsync = s_skipd; probe("present", s_scan); video_copy(); video_flip(!video); vm_gpu_done(); }
    else if (t && !t->depth) { if (s_own) big_keep(s_own, false); if (s_same) big_keep(s_same, false); s_own = s_same = NULL; s_edb = NULL; big_pf(false);
        u32 w = (t->sw + 3) & ~3, h = (t->sh + 3) & ~3; if (w != gw || h != gh) { static bool ours; if (ours) xheap_free(s_heap, gx); else free(gx); gx = memalign(32, w * h * 4); if ((ours = !gx)) gx = xheap_alloc(s_heap, w * h * 4, 32); if (!gx) { ours = false; gw = 0; goto shown; } gw = w; gh = h; }
        if (gx) {
            for (u32 y = 0; y < h; y++) for (u32 x = 0; x < w; x++) {
                u32 at = (y < t->sh ? y : t->sh - 1) * t->sw + (x < t->sw ? x : t->sw - 1);
                u8 c[4]; if (t->wide) { float f[4]; get(t, at, f, false); for (int i = 0; i < 3; i++) c[i] = clamp255(f[i]); } else memcpy(c, (u8 *)t->px + at * 4, 4);
                u8 *d = gx + ((y >> 2) * (w >> 2) + (x >> 2)) * 64 + ((y & 3) * 4 + (x & 3)) * 2; d[0] = 255; d[1] = c[0]; d[32] = c[1]; d[33] = c[2];
            }
            DCFlushRange(gx, w * h * 4); GX_InvalidateTexAll();
            gfx_begin2d(640, GH); gfx_tex2d(gx, w, h, GX_TF_RGBA8, 640, GH); 
        }
        shown: video_present(true);
    } else VIDEO_WaitVSync();
    end: s_t0 = PPCGetTickCount();
}

// ---- GX2 entry points ------------------------------------------------------------------------
#define SURF(s) ((u32 *)&(s))
static void GX2SetColorBuffer_(const GX2ColorBuffer *c, u32 t) { struct { u32 i; Surf s; } a = { t, mk(&c->surface, 0) }; if (c->viewMip) a.s.map = 1; cmd(CB, &a, 7); }
static void GX2SetDepthBuffer_(const GX2DepthBuffer *c) { Surf s = mk(&c->surface, 0); cmd(DB, &s, 6); }
static void settex(const GX2Texture *t, u32 u) {
    const GX2Surface *f = &t->surface; u32 n = f->mipLevels; if (t->viewNumMips && t->viewNumMips < n) n = t->viewNumMips;
    struct { u32 i; Surf s; const void *mip; u32 n; } a = { u, mk(f, t->compMap), f->mipmaps, n | (f->swizzle >> 16 & 255) << 8 };
#ifdef WATCH
    mip_check(f);
#endif
    cmd(TEX, &a, n > 1 && f->mipmaps && !t->viewFirstMip && f->depth <= 1 && f->dim == 1 ? 9 : 7);
}
static void GX2SetPixelTexture_(const GX2Texture *t, u32 u) { settex(t, u | 256); }
static void GX2SetVertexTexture_(const GX2Texture *t, u32 u) { settex(t, u); }
static void GX2SetPixelSampler_(const GX2Sampler *s, u32 u) { CMD(SMP, u | 256, s->regs[0], s->regs[1], s->regs[2]); }
static void GX2SetVertexSampler_(const GX2Sampler *s, u32 u) { CMD(SMP, u, s->regs[0], s->regs[1], s->regs[2]); }
static void GX2SetVertexUniformBlock_(u32 l, u32 n, const void *p) { CMD(UBLK, l, n, (u32)p); }
static void GX2SetPixelUniformBlock_(u32 l, u32 n, const void *p) { CMD(UBLK, l | 256, n, (u32)p); }
static void ureg(u32 o, u32 n, const void *p) { u32 b[257]; while (n) { u32 k = n > 256 ? 256 : n; b[0] = o; memcpy(b + 1, p, k * 4); cmd(UREG, b, k + 1); o += k; n -= k; p = (u8 *)p + k * 4; } }
static void GX2SetVertexUniformReg_(u32 o, u32 n, const void *p) { ureg(o & 0xffff, n, p); }
static void GX2SetPixelUniformReg_(u32 o, u32 n, const void *p) { ureg((o & 0xffff) | 0x10000, n, p); }
static void GX2SetAttribBuffer_(u32 i, u32 n, u32 st, const void *p) { CMD(ABUF, i, n, st, (u32)p); }
// Titles build shader descriptions on the stack, so everything needed is copied into the stream.
static void initvals(u32 st, u32 n, const GX2UniformInitialValue *v) { if (v && (u32)v > 0x1000) for (u32 i = 0; i < n && i < 256; i++) ureg((v[i].offset & 0xffff) | st, 4, v[i].value); }
static void GX2SetVertexShader_(const GX2VertexShader *s) {
    u32 b[24] = { 0 }, ns = s->regs.num_sq_vtx_semantic, no = (s->regs.spi_vs_out_config >> 1 & 31) + 1; if (ns > 32) ns = 32;
    b[0] = (u32)(s->program ? s->program : s->gx2rBuffer.buffer); b[1] = s->program ? s->size : s->gx2rBuffer.elemSize * s->gx2rBuffer.elemCount; b[2] = s->mode << 16 | no << 8 | ns; u8 *q = (u8 *)(b + 3);
    for (u32 i = 0; i < ns; i++) q[i] = s->regs.sq_vtx_semantic[i];
    q += (ns + 3) & ~3; for (u32 i = 0; i < no; i++) q[i] = s->regs.spi_vs_out_id[i / 4] >> (i & 3) * 8;
    cmd(SHVS, b, 3 + (ns + 3) / 4 + (no + 3) / 4); initvals(0, s->initialValueCount, s->initialValues);
}
static void GX2SetPixelShader_(const GX2PixelShader *s) {
    u32 b[20] = { (u32)(s->program ? s->program : s->gx2rBuffer.buffer), s->program ? s->size : s->gx2rBuffer.elemSize * s->gx2rBuffer.elemCount, s->regs.spi_ps_in_control_0, s->regs.cb_shader_mask }, n = s->regs.spi_ps_in_control_0 & 63; if (n > 32) n = 32;
    for (u32 i = 0; i < n; i++) ((u16 *)(b + 4))[i] = s->regs.spi_ps_input_cntls[i];
    cmd(SHPS, b, 4 + (n + 1) / 2); initvals(0x10000, s->initialValueCount, s->initialValues);
}
static void GX2SetGeometryShader_(const void *s) { CMD(SHGS, (u32)s); }
static void GX2SetFetchShader_(const GX2FetchShader *s) { CMD(SHFS, (u32)s->program); }
static u32 GX2CalcFetchShaderSizeEx_(u32 n, u32 t, u32 m) { return 32 + n * 32; }
static void GX2InitFetchShaderEx_(GX2FetchShader *f, u32 *b, u32 n, const GX2AttribStream *a, u32 t, u32 m) {
    memset(f, 0, sizeof *f); f->type = t; f->size = 32 + n * 32; f->program = b; f->attribCount = n; b[0] = 0x57434653; b[1] = n; memcpy(b + 8, a, n * 32);
#ifdef WATCH
    if (n > 32 || t) SYS_Report("fetch shader %p: %u attributes, type %u %u\n", b, (unsigned)n, (unsigned)t, (unsigned)m);
#endif
}
static void GX2SetViewport_(float x, float y, float w, float h, float n, float f) { float a[6] = { x, y, w, h, n, f }; cmd(VIEW, a, 6); }
static void GX2SetScissor_(u32 x, u32 y, u32 w, u32 h) { CMD(SCIS, x, y, w, h); }
static void GX2SetDepthStencilControl_(u32 t, u32 w, u32 f) { CMD(DEPTHC, (t ? 2 : 0) | (w ? 4 : 0) | f << 4); }
static void GX2SetDepthStencilControlReg_(const u32 *r) { CMD(DEPTHC, r[0]); }
static void GX2SetBlendControl_(u32 t, u32 cs, u32 cd, u32 cc, u32 ua, u32 as, u32 ad, u32 ac) { CMD(BLENDC, t, cs | cc << 5 | cd << 8 | as << 16 | ac << 21 | ad << 24 | (ua ? 1u << 29 : 0)); }
static void GX2SetBlendControlReg_(const u32 *r) { CMD(BLENDC, r[0], r[1]); }
static void GX2SetColorControl_(u32 rop, u32 be, u32 mw, u32 cw) { CMD(COLORC, (cw ? 0 : 1 << 4) | (be & 255) << 8 | rop << 16); }
static void GX2SetColorControlReg_(const u32 *r) { CMD(COLORC, r[0]); }
static void GX2SetAlphaTest_(u32 on, u32 f, float ref) { CMD(ALPHAC, f | (on ? 8 : 0), fb(ref)); }
static void GX2SetAlphaTestReg_(const u32 *r) { CMD(ALPHAC, r[0], r[1]); }
static void GX2SetCullOnlyControl_(u32 face, u32 cf, u32 cb) { CMD(POLYC, (cf ? 1 : 0) | (cb ? 2 : 0) | face << 2 | 1u << 31); }       // the rest stays as it is
static void GX2SetPolygonControl_(u32 face, u32 cf, u32 cb, u32 mode, u32 mf, u32 mb, u32 of, u32 ob) { CMD(POLYC, (cf ? 1 : 0) | (cb ? 2 : 0) | face << 2 | (of ? 1 << 11 : 0) | (ob ? 1 << 12 : 0)); }
static void GX2SetPolygonOffset_(float fo, float fs, float bo, float bs, float cl) { float v[4] = { fo, fs, bo, bs }; cmd(POLYO, v, 4); }
static void GX2InitPolygonControlReg_(u32 *r, u32 face, u32 cf, u32 cb, u32 mode, u32 mf, u32 mb, u32 of, u32 ob) { r[0] = (cf ? 1 : 0) | (cb ? 2 : 0) | face << 2 | (of ? 1 << 11 : 0) | (ob ? 1 << 12 : 0); }
static void GX2InitPolygonOffsetReg_(float *r, float fo, float fs, float bo, float bs, float cl) { r[0] = fs * 16; r[1] = fo; r[2] = bs * 16; r[3] = bo; r[4] = cl; }
static void GX2SetPolygonOffsetReg_(const float *r) { GX2SetPolygonOffset_(r[1], r[0] / 16, r[3], r[2] / 16, r[4]); }
static u32 GX2GetSurfaceFormatBits_(u32 f) { return bits(f); }
static void GX2SetPolygonControlReg_(const u32 *r) { CMD(POLYC, r[0]); }
static void GX2SetTargetChannelMasks_(u32 a, u32 b, u32 c, u32 d, u32 e, u32 f, u32 g, u32 h) { CMD(MASKC, a | b << 4 | c << 8 | d << 12 | e << 16 | f << 20 | g << 24 | h << 28); }
static void GX2SetBlendConstantColor_(float r, float g, float b, float a) { float v[4] = { r, g, b, a }; cmd(BCOL, v, 4); }
static void GX2SetBlendConstantColorReg_(const float *v) { cmd(BCOL, v, 4); }
static void GX2SetPrimitiveRestartIndex_(u32 i) { CMD(RESTART, i); }
// The title only keeps these for GX2Set...Reg: what is in them is up to us, up to the real size.
static void GX2InitBlendControlReg_(u32 *r, u32 t, u32 cs, u32 cd, u32 cc, u32 ua, u32 as, u32 ad, u32 ac) { r[0] = t; r[1] = cs | cc << 5 | cd << 8 | as << 16 | ac << 21 | ad << 24 | (ua ? 1u << 29 : 0); }
static void GX2InitColorControlReg_(u32 *r, u32 rop, u32 be, u32 mw, u32 cw) { r[0] = (cw ? 0 : 1 << 4) | (be & 255) << 8 | rop << 16; }
static void GX2InitDepthStencilControlReg_(u32 *r, u32 t, u32 w, u32 f) { r[0] = (t ? 2 : 0) | (w ? 4 : 0) | f << 4; }
static void GX2InitScissorReg_(u32 *r, u32 x, u32 y, u32 w, u32 h) { r[0] = x | y << 16; r[1] = w | h << 16; }
static void GX2SetScissorReg_(const u32 *r) { GX2SetScissor_(r[0] & 0xffff, r[0] >> 16, r[1] & 0xffff, r[1] >> 16); }
static void GX2InitViewportReg_(float *r, float x, float y, float w, float h, float n, float f) { r[0] = x; r[1] = y; r[2] = w; r[3] = h; r[4] = n; r[5] = f; }
static void GX2SetViewportReg_(const float *r) { cmd(VIEW, r, 6); }
static void GX2InitTargetChannelMasksReg_(u32 *r, u32 a, u32 b, u32 c, u32 d, u32 e, u32 f, u32 g, u32 h) { r[0] = a | b << 4 | c << 8 | d << 12 | e << 16 | f << 20 | g << 24 | h << 28; }
static void GX2SetTargetChannelMasksReg_(const u32 *r) { CMD(MASKC, r[0]); }
static void GX2SetDefaultState_(void) {
    GX2SetDepthStencilControl_(1, 1, 1); GX2SetPolygonControl_(0, 0, 0, 0, 0, 0, 0, 0); GX2SetTargetChannelMasks_(15, 15, 15, 15, 15, 15, 15, 15); GX2SetColorControl_(0xcc, 0, 0, 1); GX2SetAlphaTest_(0, 1, 0);
    for (int i = 0; i < 8; i++) GX2SetBlendControl_(i, 4, 5, 0, 1, 4, 5, 0); GX2SetPrimitiveRestartIndex_(~0u);
}
static void GX2SetContextState_(void *c) { CMD(CTX, (u32)c, 0); }
static void GX2SetupContextStateEx_(void *c, u32 fl) { CMD(CTX, (u32)c, 1); GX2SetDefaultState_(); }
static void GX2ClearColor_(const GX2ColorBuffer *c, float r, float g, float b, float a) { struct { Surf s; float c[4]; } x = { mk(&c->surface, 0), { r, g, b, a } }; cmd(CLEAR, &x, 10); }
static void GX2ClearDepthStencilEx_(const GX2DepthBuffer *d, float z, u32 st, u32 fl) { struct { Surf s; float z; u32 f; } x = { mk(&d->surface, 0), z, fl }; cmd(CLEARD, &x, 8); }
static void GX2ClearBuffersEx_(const GX2ColorBuffer *c, const GX2DepthBuffer *d, float r, float g, float b, float a, float z, u32 st, u32 fl) { GX2ClearColor_(c, r, g, b, a); GX2ClearDepthStencilEx_(d, z, st, fl); }
static void GX2SetClearDepthStencil_(GX2DepthBuffer *d, float z, u32 s) { d->depthClear = z; d->stencilClear = s; }
static void GX2DrawEx_(u32 m, u32 n, u32 off, u32 inst) { CMD(DRAW, m, n, off, inst); }
static void GX2DrawIndexedEx_(u32 m, u32 n, u32 t, const void *ix, u32 off, u32 inst) { CMD(DRAWI, m, n, t, (u32)ix, off, inst); }
static void GX2BeginDisplayListEx_(void *p, u32 n, u32 x) { u32 c = core(); s_dl[c].buf = p; s_dl[c].n = 0; s_dl[c].max = n / 4; }
static u32 GX2EndDisplayList_(void *p) { u32 c = core(), n = s_dl[c].n; while (n & 7 && n < s_dl[c].max) s_dl[c].buf[n++] = 0; s_dl[c].buf = NULL; return n * 4; }
static void GX2CallDisplayList_(const void *p, u32 n) { CMD(CALL, (u32)p, n); }
static BOOL GX2GetCurrentDisplayList_(void **p, u32 *n) { u32 c = core(); if (!s_dl[c].buf) return FALSE; if (p) *p = s_dl[c].buf; if (n) *n = s_dl[c].max * 4; return TRUE; }
static void GX2CopySurface_(const GX2Surface *s, u32 sl, u32 sd, GX2Surface *d, u32 dl, u32 dd) { if (sl | dl) return; struct { Surf s, d; } x = { mk(s, 0), mk(d, 0) }; cmd(COPYS, &x, 12); }
static void GX2CopyColorBufferToScanBuffer_(const GX2ColorBuffer *c, u32 t) { CMD(SCAN, (u32)c->surface.image, t, c->surface.width); }
static u64 s_vs;
// Events: 2 at every refresh of the screen, 3 when a picture is shown. A thread of ours calls the title's function.
static struct { void (*fn)(u32, void *); void *user; } s_ev[5]; static volatile u32 s_flips;
static void ev_main(void) {
    u32 seen = s_flips;
    for (;;) { VIDEO_WaitVSync(); if (s_ev[2].fn) s_ev[2].fn(2, s_ev[2].user); if (seen != s_flips) { seen = s_flips; if (s_ev[3].fn) s_ev[3].fn(3, s_ev[3].user); } }
}
static void GX2SetEventCallback_(u32 t, void (*fn)(u32, void *), void *user) {
    static bool on; if (t > 4) return; LOG("event %u calls %p", (unsigned)t, fn); s_ev[t].fn = NULL; s_ev[t].user = user; s_ev[t].fn = fn;
    if (fn && (t == 2 || t == 3) && !on) { on = true; sched_host_thread(ev_main, 0x1f, "events"); }
}
// The GPU writes the low half first. It gets there only when the picture before is on the screen: titles without GX2WaitForVsync rely on it.
static void GX2SubmitUserTimeStamp_(u64 *o, u64 t, u32 pipe, u32 irq) { static u32 seen; if (irq && seen != s_flips) { seen = s_flips; sched_vsync(); } if (o) { ((u32 *)o)[0] = (u32)t; ((u32 *)o)[1] = t >> 32; DCFlushRange(o, 8); } if (irq && pipe < 2 && s_ev[pipe].fn) s_ev[pipe].fn(pipe, s_ev[pipe].user); }
static void GX2GetEventCallback_(u32 t, void **fn, void **user) { if (t < 5) { if (fn) *fn = s_ev[t].fn; if (user) *user = s_ev[t].user; } }
static void GX2SwapScanBuffers_(void) { present(); s_vs = PPCGetTickCount(); s_flips++; }
static void GX2WaitForVsync_(void) { sched_vsync(); s_vs = PPCGetTickCount(); }
static void GX2GetSwapStatus_(u32 *a, u32 *b, u64 *c, u64 *d) { if (a) *a = s_swaps; if (b) *b = s_swaps; if (c) *c = s_vs; if (d) *d = s_vs; }
static u64 GX2GetTime_(void) { return PPCGetTickCount(); }
static BOOL GX2True_(void) { return TRUE; }
// Smaller copies of a texture: sides rounded up to powers of two; those below a macro tile are micro tiled, with all after them.
static u32 mip_dim(const GX2Surface *s, u32 l, u32 tile, u32 *ew, u32 *eh) {
    u32 bp = bits(s->format), w = pow2up(s->width >> l ? s->width >> l : 1), h = pow2up(s->height >> l ? s->height >> l : 1); if (bc(s->format)) { w = (w + 3) / 4; h = (h + 3) / 4; }
    if (tile >= 4 && tile < 16 && (w < (1024 / bp < 32 ? 32 : 1024 / bp) || h < 16)) tile = 2;
    u32 pa = tile == 1 || tile == 16 ? (2048 / bp < 64 ? 64 : 2048 / bp) : tile < 4 ? (256 / bp < 8 ? 8 : 256 / bp) : 1024 / bp < 32 ? 32 : 1024 / bp, ha = tile == 1 || tile == 16 ? 1 : tile < 4 ? 8 : 16;
    *ew = (w + pa - 1) & ~(pa - 1); *eh = (h + ha - 1) & ~(ha - 1); return tile;
}
static void GX2CalcSurfaceSizeAndAlignment_(GX2Surface *s) {
    u32 bp = bits(s->format), w = s->width, h = s->height, d = s->depth ? s->depth : 1; if (bc(s->format)) { w = (w + 3) / 4; h = (h + 3) / 4; }
    if (!s->tileMode) s->tileMode = s->dim == 0 || s->dim == 4 ? 1 : w < 32 || h < 16 ? 2 : 4;
    u32 pa, ha; if (s->tileMode == 1 || s->tileMode == 16) { pa = 2048 / bp; if (pa < 64) pa = 64; ha = 1; s->alignment = 256; } else if (s->tileMode < 4) { pa = 256 / bp; if (pa < 8) pa = 8; ha = 8; s->alignment = 256; } else { pa = 4 * 256 / bp; if (pa < 32) pa = 32; ha = 16; s->alignment = 2048 * (bp >= 64 ? bp / 32 : 1); }
    s->pitch = (w + pa - 1) & ~(pa - 1); h = (h + ha - 1) & ~(ha - 1); s->imageSize = s->pitch * h * bp / 8 * d << (s->aa & 3); s->imageSize = (s->imageSize + s->alignment - 1) & ~(s->alignment - 1);
    s->mipmapSize = 0; s->swizzle = (s->swizzle & 0xffff) | (s->tileMode >= 4 && s->tileMode < 16 ? 13 << 16 : 0);
    if (s->mipLevels > 1) { u32 o = 0, tile = s->tileMode; for (u32 l = 1; l < s->mipLevels && l < 14; l++) { u32 ew, eh, was = tile; tile = mip_dim(s, l, tile, &ew, &eh); if (tile != was) s->swizzle = (s->swizzle & 0xffff) | l << 16; s->mipLevelOffset[l - 1] = l == 1 ? s->imageSize : o; o += ew * eh * bp / 8 * d; } s->mipmapSize = (o + 2047) & ~2047; }
}
static u32 GX2GetSurfaceMipPitch_(const GX2Surface *s, u32 l) { u32 w, h, sw = s->swizzle >> 16 & 255; if (!l) return s->pitch; mip_dim(s, l, s->tileMode >= 4 && s->tileMode < 16 && l >= sw ? 2 : s->tileMode, &w, &h); return w; }
static u32 GX2GetSurfaceSwizzleOffset_(const GX2Surface *s, u32 level) { return s->tileMode >= 4 && s->tileMode < 16 && (!level || level < (s->swizzle >> 16 & 255)) ? s->swizzle & 0xffff : 0; }
static void sz(void *b, u32 *n, u32 *a) { if (n) *n = 2048; if (a) *a = 2048; }
static void GX2SetSurfaceSwizzle_(GX2Surface *s, u32 z) { s->swizzle = (s->swizzle & ~0xff00) | z << 8; }
static void GX2InitSampler_(GX2Sampler *s, u32 c, u32 f) { s->regs[0] = c | c << 3 | c << 6 | f << 9 | f << 12; s->regs[1] = s->regs[2] = 0; }
static void GX2InitSamplerClamping_(GX2Sampler *s, u32 x, u32 y, u32 z) { s->regs[0] = (s->regs[0] & ~511) | x | y << 3 | z << 6; }
static void GX2InitSamplerXYFilter_(GX2Sampler *s, u32 g, u32 m, u32 a) { s->regs[0] = (s->regs[0] & ~0x7e00) | g << 9 | m << 12; }
static void GX2InitSamplerBorderType_(GX2Sampler *s, u32 b) { s->regs[0] = (s->regs[0] & ~(3u << 22)) | (b & 3) << 22; }
static void GX2InitSamplerDepthCompare_(GX2Sampler *s, u32 f) { s->regs[0] = (s->regs[0] & ~(7u << 26)) | f << 26; }
static u32 gsring(void) { return 0x1000; }
static u32 gpuver(void) { return 2; }
static void GX2Invalidate_(u32 m, void *p, u32 n);
// A tiling aperture: the picture as plain rows, for the CPU. Here a copy, tiled again when it is given back. Full size only.
void *title_alloc(u32 n, s32 align); void title_free(void *p);
static struct { Surf s; u8 *p; u32 z; bool on; } s_ap[8];
static void ap_copy(u32 i, bool back) {
    Surf *s = &s_ap[i].s; u32 bp = bits(s->fmt), w = s->w, h = s->h, pitch = s->pitch ? s->pitch : s->w, n = bp / 8; if (bc(s->fmt)) { w = (w + 3) / 4; h = (h + 3) / 4; }
    for (u32 y = 0; y < h; y++) for (u32 x = 0; x < w; x++) { u8 *a = s->img + texel_off(s, x, y, s_ap[i].z, bp), *b = s_ap[i].p + (y * pitch + x) * n; if (back) memcpy(a, b, n); else memcpy(b, a, n); }
}
static void GX2AllocateTilingApertureEx_(const GX2Surface *g, u32 level, u32 z, u32 endian, u32 *handle, void **out) {
    *handle = 0; *out = NULL; if (level || !g->image) { LOG("tiling aperture of level %u: none", (unsigned)level); return; }
    for (u32 i = 0; i < 8; i++) { PPCIrqState st = PPCIrqLockByMsr(); bool was = s_ap[i].on; s_ap[i].on = true; PPCIrqUnlockByMsr(st); if (was) continue;
        s_ap[i].s = mk(g, 0); s_ap[i].z = z; *handle = i + 1;
        if (g->tileMode > 1 && g->tileMode != 16 && g->depth <= 1 && g->mipLevels <= 1 && !g->aa && !rows_(g) && s_nrows < 8 && (s_ap[i].p = title_alloc(g->imageSize, 256))) {       // from now on rows
            ap_copy(i, false); memcpy(g->image, s_ap[i].p, g->imageSize); title_free(s_ap[i].p);
            for (u32 k = 0; k < 8; k++) if (!s_rows[k].img) { s_rows[k].img = g->image; s_rows[k].w = g->width; s_rows[k].h = g->height; s_rows[k].pitch = g->pitch; s_rows[k].fmt = g->format; s_nrows++; break; }
            LOG("picture %p, %ux%u, is kept as rows", g->image, (unsigned)g->width, (unsigned)g->height); s_ap[i].s = mk(g, 0);
        }
        if (s_ap[i].s.tile <= 1 || s_ap[i].s.tile == 16) { s_ap[i].p = NULL; *out = (u8 *)g->image + texel_off(&s_ap[i].s, 0, 0, z, bits(g->format)); return; }      // rows already
        if (!(s_ap[i].p = title_alloc(g->imageSize, 256))) { s_ap[i].on = false; *handle = 0; LOG("no memory for a tiling aperture"); return; }
        ap_copy(i, false); *out = s_ap[i].p; return;
    }
}
static void GX2FreeTilingAperture_(u32 h) {
    if (!h-- || h > 7 || !s_ap[h].on) return;
    if (s_ap[h].p) { ap_copy(h, true); title_free(s_ap[h].p); }
    GX2Invalidate_(0x40, s_ap[h].s.img, s_ap[h].s.pitch * s_ap[h].s.h * bits(s_ap[h].s.fmt) / 8); s_ap[h].on = false;
}
static u32 tvaspect(void) { return 1; }                      // 16:9
static void GX2Init_(u32 *a) {
    if (!s_heap) { 
#ifdef WATCH
        u32 ar = 1664 * 1024, jc = 384 * 1024;                     // the check needs the decoded form
#else
        u32 ar = (g_vm_low2size ? 704 : 1280) * 1024, jc = 768 * 1024;
#endif
         video_shape(); s_ar0 = s_arp = g_tex.base; s_are = s_ar0 + ar; s_jpool = s_jstart = (u32 *)s_are; s_je0 = s_jstart + jc / 4; s_heap = xheap_create((u8 *)g_tex.base + ar + jc, g_tex.size - ar - jc); for (int i = 0; i < 256; i++) { s_dec[i] = powf(i / 255.f, 2.2f); s_unit[i] = i / 255.f; s_sunit[i] = (s8)i / 127.f; } for (u32 k = 0; k < 5; k++) for (u32 i = 0; i < 8; i++) { Surf f = { .w = 8, .h = 8, .pitch = 8, .tile = 2 }; s_tilx[k][i] = texel_off(&f, i, 0, 0, 8 << k); s_tily[k][i] = texel_off(&f, 0, i, 0, 8 << k); } for (int i = 0; i <= 1024; i++) s_enc[i] = clamp255(powf(i / 1024.f, 1 / 2.2f)); for (int i = 0; i < 64; i++) s_e2[i] = exp2f(i / 64.f); for (int i = 0; i < 128; i++) s_l2[i] = log2f(1 + i / 128.f); }
    GX2SetDefaultState_(); LOG("software GPU ready, %u KB for render targets", (unsigned)(g_tex.size - ((u8 *)s_je0 - s_ar0)) >> 10);
}
static void GX2Invalidate_(u32 m, void *p, u32 n) {
    if (!g_latte_skip) { wrote(m, p, n); return; } if (!(m & 0x43) || ((m & 0x43) == 1 && USE_GX && !rep_near(p, n))) return;         // (a frame that is not drawn uses none of it: noted once, for the next that is)
    u32 i = 0; while (i < s_ninv && (s_inv[i].p != p || s_inv[i].n != n)) i++; if (i < s_ninv) { s_inv[i].m |= m; return; }
    if (i == 128) { wrote(m, p, n); return; } s_inv[i].m = m; s_inv[i].p = p; s_inv[i].n = n; s_ninv++;
}
static void none(void) {}

#define U(n) { #n, (void *)n##_ }
#define N(n) { #n, (void *)none }
#define R(n, f) { #n, (void *)f }
const HleSym sym_latte[] = {
    U(GX2AllocateTilingApertureEx), U(GX2FreeTilingAperture), R(GX2GetSystemTVAspectRatio, tvaspect), N(GX2RInvalidateSurface), N(GX2SetDRCGamma), N(GX2SetTVGamma), N(GX2SetMaxTessellationLevel), N(GX2SetMinTessellationLevel), N(GX2SetTessellation), N(GX2SetPointLimits), N(GX2SetStreamOutEnable),
    R(GX2TempGetGPUVersion, gpuver), U(GX2Init), U(GX2SetColorBuffer), U(GX2SetDepthBuffer), U(GX2SetPixelTexture), U(GX2SetVertexTexture), U(GX2SetPixelSampler), U(GX2SetVertexSampler), U(GX2SetVertexUniformBlock), U(GX2SetPixelUniformBlock),
    U(GX2SetVertexUniformReg), U(GX2SetPixelUniformReg), U(GX2SetAttribBuffer), U(GX2SetVertexShader), U(GX2SetPixelShader), U(GX2SetGeometryShader), U(GX2SetFetchShader), U(GX2CalcFetchShaderSizeEx), U(GX2InitFetchShaderEx),
    U(GX2SetViewport), U(GX2SetScissor), U(GX2SetDepthStencilControl), U(GX2SetDepthStencilControlReg), U(GX2SetBlendControl), U(GX2SetBlendControlReg), U(GX2SetColorControl), U(GX2SetColorControlReg), U(GX2SetAlphaTest), U(GX2SetAlphaTestReg),
    R(GX2SetDepthOnlyControl, GX2SetDepthStencilControl_), U(GX2SetCullOnlyControl), U(GX2SetPolygonControl), U(GX2SetPolygonControlReg), U(GX2InitPolygonControlReg), U(GX2InitPolygonOffsetReg), U(GX2SetPolygonOffsetReg), U(GX2GetSurfaceFormatBits), N(GX2InitAlphaToMaskReg), N(GX2SetAlphaToMaskReg), U(GX2SetEventCallback), U(GX2GetEventCallback), U(GX2SubmitUserTimeStamp), N(GX2RGetDebugOptions), N(GX2TempDumpResources), N(GX2TempGetResourceCount), N(GX2GetLastFrame), U(GX2SetTargetChannelMasks), U(GX2SetBlendConstantColor), U(GX2SetBlendConstantColorReg), U(GX2SetPrimitiveRestartIndex), U(GX2SetDefaultState), U(GX2SetContextState), U(GX2SetupContextStateEx),
    U(GX2GetSurfaceMipPitch), U(GX2GetSurfaceSwizzleOffset), U(GX2InitBlendControlReg), U(GX2InitColorControlReg), U(GX2InitDepthStencilControlReg), U(GX2InitScissorReg), U(GX2SetScissorReg), U(GX2InitViewportReg), U(GX2SetViewportReg), U(GX2InitTargetChannelMasksReg), U(GX2SetTargetChannelMasksReg), N(GX2InitStencilMaskReg), N(GX2SetStencilMaskReg),
    U(GX2ClearColor), U(GX2ClearDepthStencilEx), U(GX2ClearBuffersEx), U(GX2SetClearDepthStencil), U(GX2DrawEx), U(GX2DrawIndexedEx), U(GX2BeginDisplayListEx), U(GX2EndDisplayList), U(GX2CallDisplayList), R(GX2DirectCallDisplayList, GX2CallDisplayList_), U(GX2GetCurrentDisplayList),
    U(GX2CopySurface), U(GX2CopyColorBufferToScanBuffer), U(GX2SwapScanBuffers), U(GX2WaitForVsync), U(GX2GetSwapStatus), U(GX2CalcSurfaceSizeAndAlignment), R(GX2CalcDepthBufferHiZInfo, sz), R(GX2CalcColorBufferAuxInfo, sz), U(GX2SetSurfaceSwizzle),
    U(GX2InitSampler), U(GX2InitSamplerClamping), U(GX2InitSamplerXYFilter), U(GX2InitSamplerDepthCompare), U(GX2InitSamplerBorderType), N(GX2InitSamplerLOD), N(GX2InitSamplerZMFilter), U(GX2Invalidate),
    R(GX2DrawDone, GX2True_), N(GX2Flush), R(GX2GetLastSubmittedTimeStamp, GX2GetTime_), R(GX2GetRetiredTimeStamp, GX2GetTime_), R(GX2WaitTimeStamp, GX2True_), R(GX2SampleTopGPUCycle, none), R(GX2SampleBottomGPUCycle, none),
    R(GX2CalcGeometryShaderInputRingBufferSize, gsring), R(GX2CalcGeometryShaderOutputRingBufferSize, gsring), N(GX2SetShaderModeEx), N(GX2SetStencilMask), N(GX2SetAlphaToMask), U(GX2SetPolygonOffset), N(GX2SetRasterizerClipControl),
    N(GX2SetGeometryUniformBlock), N(GX2SetGeometrySampler), N(GX2SetGeometryTexture), N(GX2SetGeometrySamplerBorderColor), N(GX2SetPixelSamplerBorderColor), N(GX2SetVertexSamplerBorderColor), N(GX2SetGeometryShaderInputRingBuffer), N(GX2SetGeometryShaderOutputRingBuffer),
    N(GX2ExpandAAColorBuffer), N(GX2ExpandDepthBuffer), N(GX2InitDepthBufferRegs), N(GX2InitDepthBufferHiZEnable), N(GX2InitColorBufferRegs), N(GX2InitTextureRegs), { NULL, NULL }
};

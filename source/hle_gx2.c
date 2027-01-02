// GX2 -> GX. A deliberately light mapping of Latte onto Flipper/Hollywood:
//   - attribute buffers are used in place as GX vertex arrays (both GPUs read
//     big-endian floats and RGBA8), so drawing copies nothing but indices;
//   - the vertex shader is assumed to be "position * mat4 uniform", which is what
//     2D renderers such as SDL2's use; the matrix is loaded into the GX XF unit;
//   - the pixel shader is classified by whether it samples a texture:
//     colour, or texture * colour, each a single TEV stage;
//   - textures are swizzled into GX tiles on first use and cached;
//   - colour buffers live in the EFB and are only spilled if the target changes.
#include "cafe.h"
#include "opt.h"
#include "vm.h"
#include <gx2/clear.h>
#include <gx2/display.h>
#include <gx2/draw.h>
#include <gx2/enum.h>
#include <gx2/event.h>
#include <gx2/mem.h>
#include <gx2/registers.h>
#include <gx2/sampler.h>
#include <gx2/shaders.h>
#include <gx2/state.h>
#include <gx2/surface.h>
#include <gx2/swap.h>
#include <gx2/texture.h>
#include <gx2r/buffer.h>
#include <gx2r/mem.h>
#include <gx2r/surface.h>
#include <ogc/cache.h>
#include <math.h>

// ---- state -------------------------------------------------------------
typedef struct { const GX2FetchShader *key; int n; GX2AttribStream a[8]; } Fetch;
static Fetch s_fetch[32];
static const Fetch *s_fs;
static const GX2VertexShader *s_vs;
static const GX2PixelShader *s_ps;
static struct { const u8 *p; u32 stride, size; } s_ab[16];
static float s_vc[64][4];
static GX2Texture s_tex; static GX2Sampler s_smp; static bool s_have_tex;
static GX2ColorBuffer s_cb; static bool s_have_cb;
static float s_vp[4]; static u32 s_sc[4];
static bool s_blend_on, s_cwrite = true; static int s_bs = GX2_BLEND_MODE_ONE, s_bd = GX2_BLEND_MODE_ZERO, s_bop;
static bool s_atest; static int s_afunc = GX2_COMPARE_FUNC_ALWAYS; static float s_aref;
static u32 s_interval = 1, s_draws; static OSTime s_submitted, s_retired;
static bool s_pending_swap;
static void *(*s_ralloc)(GX2RResourceFlags, uint32_t, uint32_t);
static void (*s_rfree)(GX2RResourceFlags, void *);
u32 g_stat_draws, g_stat_frames, g_stat_verts;

// ---- surfaces ----------------------------------------------------------
static u32 bpp(u32 fmt) {                                         // bits per element
    switch (fmt & 0x3f) {
    case 0x01: case 0x02: return 8;
    case 0x05: case 0x06: case 0x07: case 0x08: case 0x0a: case 0x0b: case 0x0c: return 16;
    case 0x1f: case 0x20: case 0x1d: case 0x1e: return 64;
    case 0x22: case 0x23: return 128;
    case 0x31: case 0x34: return 64;                              // BC1/4 per 4x4 block
    case 0x32: case 0x33: case 0x35: return 128;
    default: return 32;
    }
}
static bool is_bc(u32 f) { return (f & 0x3f) >= 0x31 && (f & 0x3f) <= 0x35; }
static void GX2CalcSurfaceSizeAndAlignment_(GX2Surface *s) {
    u32 w = s->width, h = s->height;
    if (is_bc(s->format)) { w = (w + 3) / 4; h = (h + 3) / 4; }
    s->pitch = (w + 63) & ~63; s->alignment = 256;
    s->imageSize = s->pitch * h * bpp(s->format) / 8 * (s->depth ? s->depth : 1);
    s->mipmapSize = 0;
}

// ---- texture cache -----------------------------------------------------
typedef struct { const void *img; void *gx; u16 w, h, gw, gh; u32 map, size, used; bool dirty; u64 hash; } TexE;
#define GHOST ((void *)1)                      // converted texture whose original is gone
static TexE s_tc[256];
static void *s_theap; static u32 s_frame;

static void tc_drop(TexE *t) { GX_DrawDone(); xheap_free(s_theap, t->gx); memset(t, 0, sizeof *t); }
static void tc_dirty(const void *p, u32 size) {
    for (int i = 0; i < 256; i++) if (s_tc[i].img && (u32)s_tc[i].img < (u32)p + size && (u32)s_tc[i].img + s_tc[i].size > (u32)p) s_tc[i].dirty = true;
}
static void tc_evict(const void *img) {
    if (g_opt.fast) { for (int i = 0; i < 256; i++) if (s_tc[i].img == img && s_tc[i].gx) { if (s_tc[i].hash && !s_tc[i].dirty) s_tc[i].img = GHOST; else tc_drop(&s_tc[i]); } return; }
    for (int i = 0; i < 256; i++) if (s_tc[i].img == img && s_tc[i].gx) tc_drop(&s_tc[i]); }
static void *tc_alloc(u32 size) {
    void *p;
    while (!(p = xheap_alloc(s_theap, size, 32))) {
        TexE *o = NULL;
        for (int i = 0; i < 256; i++) if (s_tc[i].gx && (!o || s_tc[i].used < o->used)) o = &s_tc[i];
        if (!o) return NULL;
        tc_drop(o);
    }
    return p;
}
static inline u32 fetch(const u8 *row, u32 x, u32 f) {            // -> bytes c0 c1 c2 c3
    u32 v;
    switch (f) {
    case 0x01: return (u32)row[x] << 24;
    case 0x07: v = ((u16 *)row)[x]; return v << 16;
    case 0x08: v = ((u16 *)row)[x]; return (v >> 11) * 255 / 31 << 24 | (v >> 5 & 63) * 255 / 63 << 16 | (v & 31) * 255 / 31 << 8 | 255;
    case 0x0b: v = ((u16 *)row)[x]; return (v >> 12) * 17 << 24 | (v >> 8 & 15) * 17 << 16 | (v >> 4 & 15) * 17 << 8 | (v & 15) * 17;
    case 0x0a: v = ((u16 *)row)[x]; return (v >> 11) * 255 / 31 << 24 | (v >> 6 & 31) * 255 / 31 << 16 | (v >> 1 & 31) * 255 / 31 << 8 | (v & 1 ? 255 : 0);
    default: return ((u32 *)row)[x];
    }
}
static void tile(TexE *t, const GX2Surface *s, u32 map) {
    u32 f = s->format & 0x3f, pitch = s->pitch * bpp(f) / 8;
    u32 dx = s->width > 1024 ? (s->width + 1023) / 1024 : 1, dy = s->height > 1024 ? (s->height + 1023) / 1024 : 1;
    const u8 *src = s->image; u8 *o = t->gx;
    u8 m[4] = { map >> 24, map >> 16, map >> 8, map };
    bool plain = map == 0x00010203;
    if (plain && dx == 1 && dy == 1 && bpp(f) == 32) {            // the common case, a few instructions per pixel
        u32 *q = (u32 *)o, w4 = s->width / 4;
        for (u32 y = 0; y < t->gh; y += 4) {
            const u32 *r[4];
            for (u32 j = 0; j < 4; j++) r[j] = (const u32 *)(src + (y + j < s->height ? y + j : s->height - 1) * pitch);
            for (u32 x = 0; x < t->gw / 4; x++, q += 16) for (u32 j = 0; j < 4; j++) {
                const u32 *p = r[j] + x * 4; u32 e[4];
                if (x >= w4) { for (u32 i = 0; i < 4; i++) e[i] = r[j][x * 4 + i < s->width ? x * 4 + i : s->width - 1]; p = e; }
                u32 a = p[0], b = p[1], c = p[2], d = p[3];
                q[j * 2]     = a << 24 | a >> 24 << 16 | (b & 255) << 8 | b >> 24; q[j * 2 + 1] = c << 24 | c >> 24 << 16 | (d & 255) << 8 | d >> 24;
                q[j * 2 + 8] = a << 8 >> 16 << 16 | (b >> 8 & 0xffff);             q[j * 2 + 9] = c << 8 >> 16 << 16 | (d >> 8 & 0xffff);
            }
        }
        DCFlushRange(t->gx, t->gw * t->gh * 4);
        return;
    }
    for (u32 y = 0; y < t->gh; y += 4) for (u32 x = 0; x < t->gw; x += 4, o += 64)
        for (u32 j = 0; j < 4; j++) {
            u32 sy = (y + j) * dy; if (sy >= s->height) sy = s->height - 1;
            const u8 *row = src + sy * pitch;
            for (u32 i = 0; i < 4; i++) {
                u32 sx = (x + i) * dx; if (sx >= s->width) sx = s->width - 1;
                u32 c = fetch(row, sx, f);
                if (!plain) {
                    u32 r = 0;
                    for (int k = 0; k < 4; k++) r = r << 8 | (m[k] < 4 ? c >> (24 - 8 * m[k]) & 255 : m[k] == 5 ? 255 : 0);
                    c = r;
                }
                u32 q = (j * 4 + i) * 2;
                o[q] = c; o[q + 1] = c >> 24; o[q + 32] = c >> 16; o[q + 33] = c >> 8;     // AR.. GB..
            }
        }
    DCFlushRange(t->gx, t->gw * t->gh * 4);
}
static u32 s_same;
static u64 contents(const GX2Surface *s) {                   // two sums over every word: order matters in the second
    u32 a = 0x9E3779B9, b = s->format, row = s->width * bpp(s->format) / 8, pitch = s->pitch * bpp(s->format) / 8;
    for (u32 y = 0; y < s->height; y++) {
        const u32 *p = (const u32 *)((u8 *)s->image + y * pitch); u32 n = row / 4;
        for (; n >= 4; n -= 4, p += 4) { a = (a << 5 | a >> 27) + p[0]; b += a; a = (a << 5 | a >> 27) + p[1]; b += a; a = (a << 5 | a >> 27) + p[2]; b += a; a = (a << 5 | a >> 27) + p[3]; b += a; }
        for (; n; n--) { a = (a << 5 | a >> 27) + *p++; b += a; }
        if (row & 3) { u32 v = 0; memcpy(&v, p, row & 3); a = (a << 5 | a >> 27) + v; b += a; }
    }
    return ((u64)a << 32 | b) | 1;
}
static TexE *tc_get(const GX2Surface *s, u32 map, bool convert) {
    if (!s->image || !s->width || !s->height) return NULL;
    TexE *t = NULL, *fr = NULL, *old = NULL;
    for (int i = 0; i < 256 && !t; i++) {
        if (s_tc[i].img == s->image && s_tc[i].w == s->width && s_tc[i].h == s->height && s_tc[i].map == map) t = &s_tc[i];
        else if (!s_tc[i].img) fr = &s_tc[i];
        else if (!old || s_tc[i].used < old->used) old = &s_tc[i];
    }
    u64 hash = 0;
    if (g_opt.fast && convert && (!t || t->dirty) && !is_bc(s->format)) {
        hash = contents(s);
        if (t && t->hash == hash) { t->dirty = false; s_same++; }
        else if (!t) for (int i = 0; i < 256; i++) if (s_tc[i].img == GHOST && s_tc[i].hash == hash && s_tc[i].w == s->width && s_tc[i].h == s->height && s_tc[i].map == map) {
            t = &s_tc[i]; t->img = s->image; t->size = s->pitch * s->height * bpp(s->format) / 8; t->dirty = false; s_same++; break;
        }
    }
    if (!t) {
        if (!fr) { tc_drop(old); fr = old; }
        u32 gw = s->width > 1024 ? s->width / ((s->width + 1023) / 1024) : s->width, gh = s->height > 1024 ? s->height / ((s->height + 1023) / 1024) : s->height;
        gw = (gw + 3) & ~3; gh = (gh + 3) & ~3;
        void *p = tc_alloc(gw * gh * 4);
        if (!p) { LOG("texture %ux%u does not fit", (unsigned)s->width, (unsigned)s->height); return NULL; }
        t = fr;
        *t = (TexE){ s->image, p, s->width, s->height, gw, gh, map, s->pitch * s->height * bpp(s->format) / 8, s_frame, true };
    }
    if (t->dirty && convert) {
        static u32 warned;
        if ((s->tileMode > 1 || is_bc(s->format)) && !warned++) LOG("texture format %x tile mode %d unsupported", (unsigned)s->format, s->tileMode);
        if (t->used == s_frame) GX_DrawDone();
        tile(t, s, map); GX_InvalidateTexAll(); t->dirty = false; t->hash = hash;
    }
    t->used = s_frame;
    return t;
}

// ---- render target -----------------------------------------------------
static const void *s_efb;                 // guest image currently held in the EFB
static u16 s_ew, s_eh;
static void scale(float *x, float *y) {
    *x = s_ew <= g_rmode->fbWidth && s_eh <= g_rmode->efbHeight ? 1 : (float)g_rmode->fbWidth / s_ew;
    *y = *x == 1 ? 1 : (float)g_rmode->efbHeight / s_eh;
}
static void bind(const GX2ColorBuffer *cb, bool preserve) {
    if (s_efb == cb->surface.image) return;
    float sx, sy;
    if (s_efb) {                          // spill the old target to its cached texture
        GX2Surface o = { .image = (void *)s_efb, .width = s_ew, .height = s_eh, .format = 0x1a, .pitch = s_ew };
        TexE *t = NULL;
        scale(&sx, &sy);
        if (sx == 1 && (t = tc_get(&o, 0x00010203, false))) {
            GX_SetTexCopySrc(0, 0, t->gw, t->gh); GX_SetTexCopyDst(t->gw, t->gh, GX_TF_RGBA8, GX_FALSE);
            GX_CopyTex(t->gx, GX_FALSE); GX_PixModeSync(); GX_InvalidateTexAll(); t->dirty = false; t->hash = 0;
        }
    }
    s_efb = cb->surface.image; s_ew = cb->surface.width; s_eh = cb->surface.height;
    if (!preserve) return;
    for (int i = 0; i < 256; i++) if (s_tc[i].img == s_efb && !s_tc[i].dirty) {
        gfx_begin2d(g_rmode->fbWidth, g_rmode->efbHeight);
        GX_SetBlendMode(GX_BM_NONE, GX_BL_ONE, GX_BL_ZERO, GX_LO_COPY);
        gfx_tex2d(s_tc[i].gx, s_tc[i].gw, s_tc[i].gh, GX_TF_RGBA8, s_tc[i].gw, s_tc[i].gh);
        return;
    }
}

static int blend(int m, bool src) {
    switch (m) {
    case GX2_BLEND_MODE_ZERO: return GX_BL_ZERO; case GX2_BLEND_MODE_ONE: return GX_BL_ONE;
    case GX2_BLEND_MODE_SRC_ALPHA: return GX_BL_SRCALPHA; case GX2_BLEND_MODE_INV_SRC_ALPHA: return GX_BL_INVSRCALPHA;
    case GX2_BLEND_MODE_DST_ALPHA: return GX_BL_ONE; case GX2_BLEND_MODE_INV_DST_ALPHA: return GX_BL_ZERO;   // EFB is opaque
    case GX2_BLEND_MODE_DST_COLOR: return src ? GX_BL_DSTCLR : GX_BL_ONE; case GX2_BLEND_MODE_INV_DST_COLOR: return src ? GX_BL_INVDSTCLR : GX_BL_ZERO;
    case GX2_BLEND_MODE_SRC_COLOR: return src ? GX_BL_ONE : GX_BL_SRCCLR; case GX2_BLEND_MODE_INV_SRC_COLOR: return src ? GX_BL_ZERO : GX_BL_INVSRCCLR;
    default: return src ? GX_BL_ONE : GX_BL_ZERO;
    }
}

// The GPU cannot follow our page table: vertices in paged memory are copied out.
static const void *unpage(const void *p, u32 n) {
    static u8 *ring; static u32 at; enum { RING = 256 * 1024 };
    if (!ring && !(ring = aligned_alloc(32, RING))) return ring;
    if (n > RING) n = RING;
    if (at + n > RING) { GX_DrawDone(); at = 0; }
    u8 *d = ring + at; at += (n + 31) & ~31; memcpy(d, p, n); DCFlushRange(d, n); return d;
}
static void GX2DrawEx_(GX2PrimitiveMode mode, uint32_t count, uint32_t offset, uint32_t inst) {
    static const u8 prims[] = { [1] = GX_POINTS, [2] = GX_LINES, [3] = GX_LINESTRIP, [4] = GX_TRIANGLES, [5] = GX_TRIANGLEFAN, [6] = GX_TRIANGLESTRIP, [19] = GX_QUADS };
    if (!s_fs || !s_have_cb || !count || mode >= sizeof prims || !prims[mode]) return;
    bind(&s_cb, true);
    float sx, sy; scale(&sx, &sy);
    Mtx44 p; Mtx m; guOrtho(p, 1, -1, -1, 1, 0, 1); GX_LoadProjectionMtx(p, GX_ORTHOGRAPHIC);
    u32 mo = s_vs && s_vs->uniformVarCount && s_vs->uniformVars[0].offset < 240 ? s_vs->uniformVars[0].offset / 4 : 0;
    for (int r = 0; r < 2; r++) for (int c = 0; c < 4; c++) m[r][c] = s_vc[mo + c][r];
    m[2][0] = m[2][1] = m[2][2] = 0; m[2][3] = -0.5f;
    GX_LoadPosMtxImm(m, GX_PNMTX0); GX_SetCurrentMtx(GX_PNMTX0);
    GX_SetViewport(s_vp[0] * sx, s_vp[1] * sy, s_vp[2] * sx, s_vp[3] * sy, 0, 1);
    u32 x0 = s_sc[0] * sx, y0 = s_sc[1] * sy, x1 = ceilf((s_sc[0] + s_sc[2]) * sx), y1 = ceilf((s_sc[1] + s_sc[3]) * sy);
    if (x1 > g_rmode->fbWidth) x1 = g_rmode->fbWidth;
    if (y1 > g_rmode->efbHeight) y1 = g_rmode->efbHeight;
    if (x1 <= x0 || y1 <= y0) return;
    GX_SetScissor(x0, y0, x1 - x0, y1 - y0);
    GX_SetCullMode(GX_CULL_NONE); GX_SetZMode(GX_FALSE, GX_ALWAYS, GX_FALSE); GX_SetColorUpdate(s_cwrite);
    if (s_blend_on && (s_bop == GX2_BLEND_COMBINE_MODE_REV_SUB)) GX_SetBlendMode(GX_BM_SUBTRACT, GX_BL_ONE, GX_BL_ONE, GX_LO_CLEAR);
    else GX_SetBlendMode(s_blend_on ? GX_BM_BLEND : GX_BM_NONE, blend(s_bs, true), blend(s_bd, false), GX_LO_COPY);
    GX_SetAlphaCompare(s_atest ? s_afunc : GX_ALWAYS, (u8)(s_aref * 255.0f), GX_AOP_AND, GX_ALWAYS, 0);
    GX_SetNumChans(1); GX_SetNumTevStages(1); GX_SetNumIndStages(0);

    // Attribute semantics: first float2+ is position, first RGBA8 colour, second float pair texcoord.
    const GX2AttribStream *pos = NULL, *col = NULL, *uv = NULL;
    for (int i = 0; i < s_fs->n; i++) {
        const GX2AttribStream *a = &s_fs->a[i];
        if (a->format == GX2_ATTRIB_FORMAT_UNORM_8_8_8_8) { if (!col) col = a; }
        else if (a->format >= GX2_ATTRIB_FORMAT_FLOAT_32_32) { if (!pos) pos = a; else if (!uv) uv = a; }
    }
    if (!pos) return;
    bool tex = s_ps && s_ps->samplerVarCount && uv && s_have_tex;
    TexE *t = tex ? tc_get(&s_tex.surface, s_tex.compMap, true) : NULL;
    if (tex && !t) return;
    GX_ClearVtxDesc();
    GX_SetVtxDesc(GX_VA_POS, GX_INDEX16);
    GX_SetVtxAttrFmt(GX_VTXFMT0, GX_VA_POS, GX_POS_XY, GX_F32, 0);
    if (col) { GX_SetVtxDesc(GX_VA_CLR0, GX_INDEX16); GX_SetVtxAttrFmt(GX_VTXFMT0, GX_VA_CLR0, GX_CLR_RGBA, GX_RGBA8, 0); }
    GX_SetChanMatColor(GX_COLOR0A0, (GXColor){ 255, 255, 255, 255 });
    GX_SetChanCtrl(GX_COLOR0A0, GX_DISABLE, GX_SRC_REG, col ? GX_SRC_VTX : GX_SRC_REG, GX_LIGHTNULL, GX_DF_NONE, GX_AF_NONE);
    if (t) {
        GX_SetVtxDesc(GX_VA_TEX0, GX_INDEX16); GX_SetVtxAttrFmt(GX_VTXFMT0, GX_VA_TEX0, GX_TEX_ST, GX_F32, 0);
        GXTexObj o; u8 fl = s_smp.regs[2] ? GX_LINEAR : GX_NEAR, wr = s_smp.regs[1];
        bool pot = !(t->gw & (t->gw - 1)) && !(t->gh & (t->gh - 1));
        u8 wm = pot ? (wr == GX2_TEX_CLAMP_MODE_WRAP ? GX_REPEAT : wr == GX2_TEX_CLAMP_MODE_MIRROR ? GX_MIRROR : GX_CLAMP) : GX_CLAMP;
        GX_InitTexObj(&o, t->gx, t->gw, t->gh, GX_TF_RGBA8, wm, wm, GX_FALSE);
        GX_InitTexObjLOD(&o, fl, fl, 0, 0, 0, GX_FALSE, GX_FALSE, GX_ANISO_1); GX_LoadTexObj(&o, GX_TEXMAP0);
        // Rows/columns were padded to a multiple of four: scale UVs to match.
        Mtx tm; guMtxScale(tm, t->gw >= t->w ? (float)t->w / t->gw : 1, t->gh >= t->h ? (float)t->h / t->gh : 1, 1);
        GX_LoadTexMtxImm(tm, GX_TEXMTX0, GX_MTX2x4);
        GX_SetNumTexGens(1); GX_SetTexCoordGen(GX_TEXCOORD0, GX_TG_MTX2x4, GX_TG_TEX0, GX_TEXMTX0);
        GX_SetTevOp(GX_TEVSTAGE0, GX_MODULATE); GX_SetTevOrder(GX_TEVSTAGE0, GX_TEXCOORD0, GX_TEXMAP0, GX_COLOR0A0);
    } else {
        GX_SetNumTexGens(0); GX_SetTevOp(GX_TEVSTAGE0, GX_PASSCLR); GX_SetTevOrder(GX_TEVSTAGE0, GX_TEXCOORDNULL, GX_TEXMAP_NULL, GX_COLOR0A0);
    }
    GX_InvVtxCache();
    int nidx = 1 + (col != NULL) + (t != NULL);
    for (u32 done = 0; done < count;) {
        u32 n = count - done; if (n > 65532) n = 65532;             // multiple of 2, 3 and 4
        const GX2AttribStream *as[3] = { pos, col, t ? uv : NULL }; static const u8 va[3] = { GX_VA_POS, GX_VA_CLR0, GX_VA_TEX0 };
        for (int i = 0; i < 3; i++) if (as[i]) {
            u32 b = as[i]->buffer & 15;
            const void *arr = s_ab[b].p + as[i]->offset + (offset + done) * s_ab[b].stride;
            u32 len = n * s_ab[b].stride, end = (u32)arr + len;
            if (VM_IS(arr) || ((u32)arr >= VM_FAST && ((u32)arr < 0x3E000000 ? end > 0x3E000000 : (u32)arr < VM_BASE && end > VM_BASE))) arr = unpage(arr, len);
            else arr = vm_linear(arr);
            GX_SetArray(va[i], (void *)arr, s_ab[b].stride);
        }
        GX_Begin(prims[mode], GX_VTXFMT0, n);
        for (u32 i = 0; i < n; i++) { wgPipe->U16 = i; if (nidx > 1) wgPipe->U16 = i; if (nidx > 2) wgPipe->U16 = i; }
        GX_End();
        done += n;
    }
    s_draws++; g_stat_draws++; g_stat_verts += count;
}

static void GX2ClearColor_(GX2ColorBuffer *cb, float r, float g, float b, float a) {
    bind(cb, false);
    float sx, sy; scale(&sx, &sy);
    u32 c = (u32)(r * 255) << 24 | (u32)(g * 255) << 16 | (u32)(b * 255) << 8 | (u32)(a * 255);
    gfx_begin2d(g_rmode->fbWidth, g_rmode->efbHeight);
    GX_SetBlendMode(GX_BM_NONE, GX_BL_ONE, GX_BL_ZERO, GX_LO_COPY);
    gfx_quad(0, 0, cb->surface.width * sx, cb->surface.height * sy, c);
}
static void GX2CopyColorBufferToScanBuffer_(const GX2ColorBuffer *cb, GX2ScanTarget t) {
    if (((t & (GX2_SCAN_TARGET_DRC0 | GX2_SCAN_TARGET_DRC1)) != 0) != g_show_drc) return;
    bind(cb, true); s_pending_swap = true;
}
static void GX2SwapScanBuffers_(void) {
    if (s_pending_swap) {
        video_present(true);              // even at interval 0: the Wii only scans out 60 frames a second
        s_pending_swap = false;
    }
    s_retired = ++s_submitted; s_frame++; g_stat_frames++;
    static u64 t0; u64 now = PPCGetTickCount();
    if (!t0) t0 = now;
    if (now - t0 >= PPCMsToTicks(5000)) {
        LOG("%u.%u fps, %u draws, %u verts/frame, slices core0/1/2 = %u/%u/%u, reused %u textures %u glyph sets", (unsigned)(g_stat_frames / 5), (unsigned)(g_stat_frames * 2 % 10),
            (unsigned)(g_stat_draws / g_stat_frames), (unsigned)(g_stat_verts / g_stat_frames), (unsigned)g_core_slices[0], (unsigned)g_core_slices[1], (unsigned)g_core_slices[2], (unsigned)s_same, (unsigned)g_font_skips);
        if (g_vm.faults) LOG("swap: %u faults (%u pool, %u disk), %u evictions, %u blocks out", (unsigned)g_vm.faults, (unsigned)g_vm.pool_in, (unsigned)g_vm.disk_in, (unsigned)g_vm.evict, (unsigned)g_vm.blk_out);
        s_same = g_font_skips = 0;
        t0 = now; g_stat_frames = g_stat_draws = g_stat_verts = 0;
    }
}

// ---- register-style state ------------------------------------------------
static void GX2Init_(uint32_t *attr) {
    if (!s_theap) s_theap = xheap_create(g_tex.base, g_tex.size);
    GX_SetCurrentGXThread(); GX_SetLineWidth(6, GX_TO_ZERO); GX_SetPointSize(6, GX_TO_ZERO);
}
static void nop(void) {}
static void GX2SetViewport_(float x, float y, float w, float h, float n, float f) { s_vp[0] = x; s_vp[1] = y; s_vp[2] = w; s_vp[3] = h; }
static void GX2SetScissor_(uint32_t x, uint32_t y, uint32_t w, uint32_t h) { s_sc[0] = x; s_sc[1] = y; s_sc[2] = w; s_sc[3] = h; }
static void GX2SetColorControl_(GX2LogicOp op, uint8_t be, BOOL mw, BOOL cw) { s_blend_on = be & 1; s_cwrite = cw; }
static void GX2SetBlendControl_(GX2RenderTarget t, GX2BlendMode cs, GX2BlendMode cd, GX2BlendCombineMode cc, BOOL ua, GX2BlendMode as, GX2BlendMode ad, GX2BlendCombineMode ac) {
    if (t == GX2_RENDER_TARGET_0) { s_bs = cs; s_bd = cd; s_bop = cc; }
}
static void GX2SetAlphaTest_(BOOL on, GX2CompareFunction f, float ref) { s_atest = on; s_afunc = f; s_aref = ref; }
static void GX2SetColorBuffer_(const GX2ColorBuffer *cb, GX2RenderTarget t) { if (t == GX2_RENDER_TARGET_0) { s_cb = *cb; s_have_cb = true; } }
static void GX2SetFetchShader_(const GX2FetchShader *f) { s_fs = NULL; for (int i = 0; i < 32; i++) if (s_fetch[i].key == f) s_fs = &s_fetch[i]; }
static void GX2SetVertexShader_(const GX2VertexShader *v) { s_vs = v; }
static void GX2SetPixelShader_(const GX2PixelShader *p) { s_ps = p; }
static void GX2SetPixelTexture_(const GX2Texture *t, uint32_t u) { if (!u) { s_tex = *t; s_have_tex = true; } }
static void GX2SetPixelSampler_(const GX2Sampler *s, uint32_t u) { if (!u) s_smp = *s; }
static void GX2SetVertexUniformReg_(uint32_t off, uint32_t n, const void *d) { if (off + n <= 256) memcpy(&s_vc[0][0] + off, d, n * 4); }
static void GX2SetAttribBuffer_(uint32_t i, uint32_t size, uint32_t stride, const void *p) { if (i < 16) { s_ab[i].p = p; s_ab[i].stride = stride; s_ab[i].size = size; } }
static uint32_t GX2CalcFetchShaderSizeEx_(uint32_t n, GX2FetchShaderType t, GX2TessellationMode m) { return 64 + n * 32; }
static void GX2InitFetchShaderEx_(GX2FetchShader *f, uint8_t *buf, uint32_t n, const GX2AttribStream *a, GX2FetchShaderType t, GX2TessellationMode m) {
    memset(f, 0, sizeof *f); f->type = t; f->size = 64 + n * 32; f->program = buf; f->attribCount = n;
    Fetch *e = NULL;
    for (int i = 0; i < 32; i++) { if (s_fetch[i].key == f) { e = &s_fetch[i]; break; } if (!e && !s_fetch[i].key) e = &s_fetch[i]; }
    if (!e) return;
    e->key = f; e->n = n > 8 ? 8 : n; memcpy(e->a, a, e->n * sizeof *a);
}
static void GX2InitSampler_(GX2Sampler *s, GX2TexClampMode c, GX2TexXYFilterMode f) { s->regs[0] = 0; s->regs[1] = c; s->regs[2] = f; }
static void size_unk(uint32_t *size, uint32_t *unk) { if (size) *size = 4096; if (unk) *unk = 0; }      // scan-out uses the Wii's XFB
static void GX2CalcTVSize_(GX2TVRenderMode m, GX2SurfaceFormat f, GX2BufferingMode b, uint32_t *s, uint32_t *u) { size_unk(s, u); }
static void GX2CalcDRCSize_(GX2DrcRenderMode m, GX2SurfaceFormat f, GX2BufferingMode b, uint32_t *s, uint32_t *u) { size_unk(s, u); }
static GX2TVScanMode GX2GetSystemTVScanMode_(void) { return GX2_TV_SCAN_MODE_720P; }
static GX2DrcRenderMode GX2GetSystemDRCScanMode_(void) { return GX2_DRC_RENDER_MODE_SINGLE; }
static void GX2SetSwapInterval_(uint32_t n) { s_interval = n; }
static uint32_t GX2GetSwapInterval_(void) { return s_interval; }
static BOOL GX2DrawDone_(void) { GX_DrawDone(); s_retired = s_submitted; return TRUE; }
static void GX2Flush_(void) { GX_Flush(); }
static OSTime GX2GetLastSubmittedTimeStamp_(void) { return s_submitted; }
static OSTime GX2GetRetiredTimeStamp_(void) { return s_retired; }
static BOOL GX2WaitTimeStamp_(OSTime t) { GX_DrawDone(); if (t > s_submitted) s_submitted = t; s_retired = s_submitted; return TRUE; }
static void GX2Invalidate_(GX2InvalidateMode m, void *p, uint32_t n) {
    if (!p || !n || n > 0x4000000) return;
    if (m & GX2_INVALIDATE_MODE_CPU && !VM_IS(p)) DCFlushRange(p, n);
    if (m & (GX2_INVALIDATE_MODE_TEXTURE | GX2_INVALIDATE_MODE_CPU)) tc_dirty(p, n);
}

// ---- GX2R ----------------------------------------------------------------
static void *ralloc(GX2RResourceFlags f, u32 n, u32 a) { extern void *g_guest_heaps[3]; return s_ralloc ? s_ralloc(f, n, a) : xheap_alloc(g_guest_heaps[2], n, a); }
static void rfree(GX2RResourceFlags f, void *p) { extern void *g_guest_heaps[3]; if (s_rfree) s_rfree(f, p); else xheap_free(g_guest_heaps[2], p); }
static void GX2RSetAllocator_(GX2RAllocFunction a, GX2RFreeFunction f) { s_ralloc = a; s_rfree = f; }
static u32 bsz(GX2RBuffer *b) { return (b->elemSize * b->elemCount + 63) & ~63; }
#define USERMEM 0x80000000u
static BOOL GX2RCreateBuffer_(GX2RBuffer *b) { b->flags &= ~USERMEM; b->buffer = ralloc(b->flags, bsz(b), 256); return b->buffer != NULL; }
static void GX2RDestroyBufferEx_(GX2RBuffer *b, GX2RResourceFlags f) { if (b->buffer && !(b->flags & USERMEM)) rfree(b->flags, b->buffer); b->buffer = NULL; }
static void *GX2RLockBufferEx_(GX2RBuffer *b, GX2RResourceFlags f) { return b->buffer; }
static void GX2RUnlockBufferEx_(GX2RBuffer *b, GX2RResourceFlags f) { if (b->buffer && !VM_IS(b->buffer)) DCFlushRange(b->buffer, bsz(b)); }
static void GX2RSetAttributeBuffer_(GX2RBuffer *b, uint32_t i, uint32_t stride, uint32_t off) { GX2SetAttribBuffer_(i, bsz(b), stride, (u8 *)b->buffer + off); }
static BOOL GX2RCreateSurface_(GX2Surface *s, GX2RResourceFlags f) {
    GX2CalcSurfaceSizeAndAlignment_(s);
    // A pure render target's pixels live in the EFB / texture cache; the guest
    // only needs a unique address, not 8 MB of Wii RAM for a 1080p buffer.
    if ((f & GX2R_RESOURCE_BIND_COLOR_BUFFER) && !(f & GX2R_RESOURCE_USAGE_FORCE_MEM2) && s->imageSize > 1 << 20) s->imageSize = 4096;
    s->resourceFlags = f & ~USERMEM; s->image = ralloc(s->resourceFlags, s->imageSize, s->alignment);
    if (!s->image) { LOG("surface %ux%u alloc failed", (unsigned)s->width, (unsigned)s->height); return FALSE; }
    tc_evict(s->image);
    return TRUE;
}
static BOOL GX2RCreateSurfaceUserMemory_(GX2Surface *s, uint8_t *img, uint8_t *mip, GX2RResourceFlags f) {
    if (!s->imageSize) GX2CalcSurfaceSizeAndAlignment_(s);
    s->resourceFlags = f | USERMEM; s->image = img; s->mipmaps = mip; return TRUE;
}
static BOOL GX2RDestroySurfaceEx_(GX2Surface *s, GX2RResourceFlags f) {
    if (s->image) { tc_evict(s->image); if (s_efb == s->image) s_efb = NULL; if (!(s->resourceFlags & USERMEM)) rfree(s->resourceFlags, s->image); }
    s->image = NULL; return TRUE;
}
static void *GX2RLockSurfaceEx_(GX2Surface *s, int32_t l, GX2RResourceFlags f) { return s->image; }
static void GX2RUnlockSurfaceEx_(GX2Surface *s, int32_t l, GX2RResourceFlags f) { if (!(f & GX2R_RESOURCE_LOCKED_READ_ONLY)) tc_dirty(s->image, s->imageSize); }

#define U(n) { #n, (void *)n##_ }
#define N(n) { #n, (void *)nop }
const HleSym sym_gx2[] = {
    U(GX2Init), N(GX2Shutdown), U(GX2Flush), U(GX2DrawDone), U(GX2DrawEx), U(GX2ClearColor), U(GX2CopyColorBufferToScanBuffer), U(GX2SwapScanBuffers),
    U(GX2SetViewport), U(GX2SetScissor), U(GX2SetColorControl), U(GX2SetBlendControl), U(GX2SetAlphaTest), U(GX2SetColorBuffer), U(GX2SetFetchShader),
    U(GX2SetVertexShader), U(GX2SetPixelShader), U(GX2SetPixelTexture), U(GX2SetPixelSampler), U(GX2SetVertexUniformReg), U(GX2SetAttribBuffer),
    U(GX2CalcFetchShaderSizeEx), U(GX2InitFetchShaderEx), U(GX2InitSampler), U(GX2CalcTVSize), U(GX2CalcDRCSize), U(GX2GetSystemTVScanMode),
    U(GX2GetSystemDRCScanMode), U(GX2SetSwapInterval), U(GX2GetSwapInterval), U(GX2GetLastSubmittedTimeStamp), U(GX2GetRetiredTimeStamp), U(GX2WaitTimeStamp),
    U(GX2Invalidate), U(GX2CalcSurfaceSizeAndAlignment), U(GX2RSetAllocator), U(GX2RCreateBuffer), U(GX2RDestroyBufferEx), U(GX2RLockBufferEx),
    U(GX2RUnlockBufferEx), U(GX2RSetAttributeBuffer), U(GX2RCreateSurface), U(GX2RCreateSurfaceUserMemory), U(GX2RDestroySurfaceEx), U(GX2RLockSurfaceEx), U(GX2RUnlockSurfaceEx),
    // State that has no visible effect in this model.
    N(GX2SetPointSize), N(GX2SetLineWidth), N(GX2InitColorBufferRegs), N(GX2InitTextureRegs), N(GX2SetTVEnable), N(GX2SetDRCEnable), N(GX2SetTVBuffer), N(GX2SetDRCBuffer),
    N(GX2SetTVScale), N(GX2SetDRCScale), N(GX2SetCullOnlyControl), N(GX2SetDepthOnlyControl), { NULL, NULL }
};

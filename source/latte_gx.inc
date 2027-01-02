// The Wii's GPU draws the big picture. It cannot run the title's pixel shaders, so
// these run once per corner of a triangle instead of once per pixel: with the texture
// that matters most read as black, then as white. That gives picture = M * texture + A
// for each corner, which GX can do, with real filtering and depth, at 640x480.
// Small targets (shadows, lighting maps, text) are still drawn by the code above.

// ---- pictures of 1280x720 that live in the frame buffer, one at a time ----
typedef struct { const u8 *key; u16 w, h; u32 ver, pulled, used; void *save; u32 clr; bool saved, read, skip, pend, layer, empty, sa, again, fs; u32 room; } Big;      // layer: cleared to see-through; empty: nothing drawn on it since; sa: saved with alpha; again: it returns to the frame buffer to be drawn on, so it is saved at full size (fs)
// pend: cleared to clr, but not in the frame buffer yet; read: someone looked at the saved copy; skip: nobody did last time, so do not make one
static Big s_big[6]; static Big *s_own, *s_same;               // what the frame buffer holds; another one with the same content
static const u8 *s_edb; static struct { const u8 *key; float z; bool todo; } s_zc[4]; static u32 s_gver, s_gdraws, s_gverts, s_gtris, s_gbad; static u64 s_gtex, s_gpull;
static bool big_ok(const Surf *s) { return USE_GX && s->img && s->w >= 960 && s->h >= 540 && s->w * 9 == s->h * 16; }
static Big *big_find(const void *k) { for (int i = 0; i < 6; i++) if (k && s_big[i].key == k) return &s_big[i]; return NULL; }
typedef struct { const u8 *img; u32 ver, map, used, size; u16 w, h, gw, gh, z; u8 fmt, mips, sfmt; bool stale, check, aonly; float lo[4], hi[4]; u32 sum, full; void *gx; } GTex;
#define NGT 512
static GTex s_gt[NGT]; static u32 s_gsync;                     // textures used after this stamp may still be waited for by the GPU
static void *s_gheap;                                          // memory of its own
static void gt_mark(const GTex *t) { wm_add(t->img, t->w * t->h * bits(t->sfmt) / (bc(t->sfmt) ? 128u : 8u) + 1); if (t->sfmt == 7) wm_add((void *)t->map, 1); }
static void gt_drop(GTex *t) { if (t->used > s_gsync) { GX_DrawDone(); s_gsync = s_skipd; } xheap_free(s_gheap, t->gx); memset(t, 0, sizeof *t); }
static bool gt_oldest(void) { GTex *o = NULL; for (int i = 0; i < NGT; i++) if (s_gt[i].gx && (!o || s_gt[i].used < o->used)) o = &s_gt[i]; if (!o) return false; gt_drop(o); return true; }
static bool rep_yield(void);
static void *g_room(u32 n) { if (!s_gheap && g_gpu.size) s_gheap = xheap_create(g_gpu.base, g_gpu.size); if (!s_gheap) s_gheap = s_heap; void *p; while (!(p = xheap_alloc(s_gheap, n, 32))) if (rep_yield()) continue; else if (s_gheap == s_heap ? !tg_stale(NULL) && !lm_drop(false) && !gt_oldest() && !lm_drop(true) : !gt_oldest()) return NULL; return p; }

static void chunk_end(void);
static void gx_quad(float x0, float y0, float x1, float y1, u32 c, bool tex) {      // in frame buffer pixels
    chunk_end();
    Mtx44 p; Mtx m; guOrtho(p, 0, GH, 0, 640, 0, 1); GX_LoadProjectionMtx(p, GX_ORTHOGRAPHIC); guMtxIdentity(m); GX_LoadPosMtxImm(m, GX_PNMTX0); GX_SetCurrentMtx(GX_PNMTX0);
    GX_SetViewport(0, 0, 640, GH, 0, 1); GX_SetScissor(0, 0, 640, GH); GX_SetCullMode(GX_CULL_NONE); GX_SetAlphaCompare(GX_ALWAYS, 0, GX_AOP_AND, GX_ALWAYS, 0); GX_SetBlendMode(GX_BM_NONE, GX_BL_ONE, GX_BL_ZERO, GX_LO_COPY); GX_SetAlphaUpdate(GX_TRUE);
    GX_SetNumChans(1); GX_SetNumTevStages(1); GX_SetNumIndStages(0); GX_SetChanCtrl(GX_COLOR0A0, GX_DISABLE, GX_SRC_REG, GX_SRC_VTX, GX_LIGHTNULL, GX_DF_NONE, GX_AF_NONE);
    GX_ClearVtxDesc(); GX_SetVtxDesc(GX_VA_POS, GX_DIRECT); GX_SetVtxDesc(GX_VA_CLR0, GX_DIRECT); GX_SetVtxAttrFmt(GX_VTXFMT5, GX_VA_POS, GX_POS_XY, GX_F32, 0); GX_SetVtxAttrFmt(GX_VTXFMT5, GX_VA_CLR0, GX_CLR_RGBA, GX_RGBA8, 0); GX_SetVtxAttrFmt(GX_VTXFMT5, GX_VA_TEX0, GX_TEX_ST, GX_F32, 0);
    if (tex) GX_SetVtxDesc(GX_VA_TEX0, GX_DIRECT); GX_SetNumTexGens(tex); GX_SetTexCoordGen(GX_TEXCOORD0, GX_TG_MTX2x4, GX_TG_TEX0, GX_IDENTITY); GX_SetTevOp(GX_TEVSTAGE0, tex ? GX_REPLACE : GX_PASSCLR); GX_SetTevOrder(GX_TEVSTAGE0, tex ? GX_TEXCOORD0 : GX_TEXCOORDNULL, tex ? GX_TEXMAP0 : GX_TEXMAP_NULL, GX_COLOR0A0);
    GX_Begin(GX_QUADS, GX_VTXFMT5, 4);
    GX_Position2f32(x0, y0); GX_Color1u32(c); if (tex) GX_TexCoord2f32(0, 0); GX_Position2f32(x1, y0); GX_Color1u32(c); if (tex) GX_TexCoord2f32(1, 0);
    GX_Position2f32(x1, y1); GX_Color1u32(c); if (tex) GX_TexCoord2f32(1, 1); GX_Position2f32(x0, y1); GX_Color1u32(c); if (tex) GX_TexCoord2f32(0, 1); GX_End();
}
// A clear is only noted down: titles clear helper pictures in the middle of a scene, and
// the scene should not have to leave the frame buffer for that.
// Menus draw text and shadows on see-through layers. Those get a frame buffer with alpha (six bits a colour) and
// are kept as RGB5A3 at full size; which pictures are ever used that way is remembered.
static const void *s_seen[16]; static bool s_pf;
#ifdef FTRACE
static void probe(const char *what, const void *k) { if (!s_trace) return; static u8 t[128 * 24 * 2] __attribute__((aligned(32))); DCInvalidateRange(t, sizeof t); GX_SetCopyFilter(GX_FALSE, NULL, GX_FALSE, NULL); GX_SetTexCopySrc(180, 188, 128, 24); GX_SetTexCopyDst(128, 24, GX_TF_RGB565, GX_FALSE); GX_CopyTex(t, GX_FALSE); GX_PixModeSync(); GX_DrawDone(); GX_SetCopyFilter(g_rmode->aa, g_rmode->sample_pattern, GX_TRUE, g_rmode->vfilter); DCInvalidateRange(t, sizeof t);
    u32 a = 0, b = 0, c = 0; for (u32 q = 0; q < 128 * 24; q++) { u32 g = ((u16 *)t)[q] >> 5 & 63; if (g < 16) a++; else if (g < 40) b++; else c++; } SYS_Report("PROBE %s %p: dark %u mid %u light %u\n", what, k, (unsigned)a, (unsigned)b, (unsigned)c); }
#else
#define probe(a, b) (void)0
#endif
static bool big_wants(const void *k) { for (int i = 0; i < 16; i++) if (s_seen[i] == k) return true; return false; }
static void big_want(const void *k) { static u32 n; if (!big_wants(k)) s_seen[n++ & 15] = k; }
static void big_pf(bool a) { if (a == s_pf) return; s_pf = a; GX_DrawDone(); GX_SetPixelFmt(a ? GX_PF_RGBA6_Z24 : GX_PF_RGB8_Z24, GX_ZC_LINEAR); }
static bool big_al(const Big *b) { return b->layer && big_wants(b->key); }
static bool big_mem(Big *b, bool full) { u32 n = full ? 640 * GH * 2 : 320 * (GH / 2) * 2; if (b->save && b->room == n) return true; if (b->save) { GX_DrawDone(); s_gsync = s_skipd; xheap_free(s_gheap, b->save); } b->room = n; return (b->save = g_room(n)) != NULL; }
static bool big_fill_z(Big *b) {
    if (!b->pend) return b->saved; bool al = big_al(b); b->fs = al || b->again; if (!big_mem(b, b->fs)) return false; GX_DrawDone(); s_gsync = s_skipd; b->sa = al;
    u32 c = (b->clr >> 27) << 11 | (b->clr >> 18 & 63) << 5 | (b->clr >> 11 & 31), *d = b->save; if (al) c = (b->clr >> 5 & 7) << 12 | b->clr >> 28 << 8 | (b->clr >> 20 & 15) << 4 | (b->clr >> 12 & 15); c |= c << 16; for (u32 i = 0; i < b->room / 4; i++) d[i] = c;
    DCFlushRange(b->save, b->room); GX_InvalidateTexAll(); b->pend = false; return b->saved = true;
}
static bool big_fill(Big *b) { int o = Z(5); (void)o; bool r_ = big_fill_z(b); (void)Z(o); return r_; }
static bool big_keep_z(Big *b, bool must) { chunk_end();                        // frame buffer -> memory, as a texture of half the size each way
    if (b && b->pend && !big_fill(b)) return false; if (!b || b->saved) { if (b && must) b->read = true; return b != NULL; } if (b->skip && !must) return false; b->fs = s_pf || b->again; if (!big_mem(b, b->fs)) { if (s_pf || !b->fs) return false; b->again = b->fs = false; if (!big_mem(b, false)) return false; } b->sa = s_pf;
    probe("keep", b->key); DCInvalidateRange(b->save, b->room); GX_SetCopyFilter(GX_FALSE, NULL, GX_FALSE, NULL); GX_SetTexCopySrc(0, 0, 640, GH); if (b->fs) GX_SetTexCopyDst(640, GH, s_pf ? GX_TF_RGB5A3 : GX_TF_RGB565, GX_FALSE); else GX_SetTexCopyDst(320, GH / 2, GX_TF_RGB565, GX_TRUE); GX_CopyTex(b->save, GX_FALSE); GX_PixModeSync(); GX_InvalidateTexAll();
    GX_SetCopyFilter(g_rmode->aa, g_rmode->sample_pattern, GX_TRUE, g_rmode->vfilter); b->saved = true; b->read = must; return true;
}
static bool big_keep(Big *b, bool must) { int o = Z(5); (void)o; bool r_ = big_keep_z(b, must); (void)Z(o); return r_; }
static void big_tex(Big *b, u8 wr) { GXTexObj o; GX_InitTexObj(&o, b->save, b->fs ? 640 : 320, b->fs ? GH : GH / 2, b->sa ? GX_TF_RGB5A3 : GX_TF_RGB565, wr, wr, GX_FALSE); GX_LoadTexObj(&o, GX_TEXMAP0); b->read = true; }
static void big_new(Big *b) { if (b->saved && !(b->skip = !b->read)) ; else if (b->skip && b->save) { GX_DrawDone(); xheap_free(s_gheap, b->save); b->save = NULL; } b->saved = b->pend = false; b->ver = ++s_gver; }      // about to change
static void big_show(Big *b) { big_tex(b, GX_CLAMP); GX_SetZMode(GX_FALSE, GX_ALWAYS, GX_FALSE); GX_SetColorUpdate(GX_TRUE); gx_quad(0, 0, 640, GH, 0xffffffff, true); probe("show", b->key); }
// Handed over for the TV, and about to change before it was shown: the title takes it for copied, so it is copied now.
static void big_tv(Big *b) {
    if (b->key != s_scan || !s_scanned || s_shown || g_latte_skip) return; if (b != s_own && b != s_same) { if (!big_fill(b)) return; if (s_own) big_keep(s_own, false); if (s_same) big_keep(s_same, false); s_own = b; s_same = NULL; big_pf(b->sa); big_show(b); }
    TRACE("TV copy of %p\n", b->key); GX_SetZCompLoc(GX_TRUE); GX_SetColorUpdate(GX_TRUE); video_copy(); s_shown = true;
}
static Big *big_get(const Surf *s) {
    Big *b = big_find(s->img); if (b) { b->w = s->w; b->h = s->h; b->used = ++s_skipd; return b; }
    for (int i = 0; i < 6; i++) if (&s_big[i] != s_own && &s_big[i] != s_same && (!b || !s_big[i].key || s_big[i].used < b->used)) { b = &s_big[i]; if (!b->key) break; }
    if (b->save) { GX_DrawDone(); xheap_free(s_gheap, b->save); } *b = (Big){ .key = s->img, .w = s->w, .h = s->h, .used = ++s_skipd, .ver = ++s_gver }; return b;
}
static void big_bind_z(const Surf *s) {                            // the frame buffer becomes this picture, about to be drawn on
    Big *b = big_get(s); big_tv(b); bool al = big_al(b);
    if (al != s_pf && (b == s_own || b == s_same)) { big_keep(b, true); Big *o = b == s_own ? s_same : s_own; if (o) big_keep(o, false); s_own = b; s_same = NULL; big_pf(al); big_show(b); }
    else if (b == s_own) { if (s_same) { big_keep(s_same, false); s_same = NULL; } }
    else if (b == s_same) { big_keep(s_own, false); s_own = b; s_same = NULL; }
    else { if (s_own) big_keep(s_own, false); if (s_same) big_keep(s_same, false); s_same = NULL; s_own = b; big_pf(al); if (b->saved) { b->again = true; big_show(b); } else { if (!b->pend) b->skip = false; GX_SetZMode(GX_FALSE, GX_ALWAYS, GX_FALSE); GX_SetColorUpdate(GX_TRUE); gx_quad(0, 0, 640, GH, b->pend ? b->clr : al ? 0 : 0x000000ff, false); } }      // skip: it was needed after all
    big_new(b); b->empty = false;
}
static void big_bind(const Surf *s) { int o = Z(5); (void)o; big_bind_z(s); (void)Z(o); }
static void big_depth_z(const u8 *k) {
    int i = 0; while (i < 3 && s_zc[i].key != k) i++; if (s_zc[i].key != k) i = 3; bool todo = s_zc[i].key == k && s_zc[i].todo; if (s_edb == k && !todo) return;
    float z = todo ? s_zc[i].z : 1; if (todo) s_zc[i].todo = false; s_edb = k;
    GX_SetZMode(GX_TRUE, GX_ALWAYS, GX_TRUE); GX_SetColorUpdate(GX_FALSE);
    Mtx m; guMtxIdentity(m); m[2][3] = -z; gx_quad(0, 0, 0, 0, 0, false); GX_LoadPosMtxImm(m, GX_PNMTX0);
    GX_Begin(GX_QUADS, GX_VTXFMT5, 4); GX_Position2f32(0, 0); GX_Color1u32(0); GX_Position2f32(640, 0); GX_Color1u32(0); GX_Position2f32(640, GH); GX_Color1u32(0); GX_Position2f32(0, GH); GX_Color1u32(0); GX_End();
}
static void big_depth(const u8 *k) { int o = Z(5); (void)o; big_depth_z(k); (void)Z(o); }
static void big_zclear(const u8 *k, float z) { chunk_end(); TRACE("ZCLEAR %p %f (edb %p)\n", k, z, s_edb); int i = 0; while (i < 4 && s_zc[i].key != k) i++; if (i == 4) { for (i = 0; i < 3 && s_zc[i].key; i++); if (i == 3) i = s_skipd & 3; } s_zc[i].key = k; s_zc[i].z = z; s_zc[i].todo = true; }
static void big_clear(const Surf *s, const float *c) { chunk_end(); TRACE("CLEAR %p %.2f %.2f %.2f\n", s->img, c[0], c[1], c[2]);
    Big *b = big_get(s); big_tv(b); u32 v = 0; for (int i = 0; i < 4; i++) v = v << 8 | (i < 3 && s->flags & 4 ? s_enc[c[i] <= 0 ? 0 : c[i] >= 1 ? 1024 : (int)(c[i] * 1024)] : clamp255(c[i]));
    if (!s_own || (b == s_own && !s_same)) { s_own = b; big_new(b); b->layer = b->empty = c[3] <= 0; big_pf(big_al(b)); GX_SetZMode(GX_FALSE, GX_ALWAYS, GX_FALSE); GX_SetColorUpdate(GX_TRUE); gx_quad(0, 0, 640, GH, v, false); return; }
    if (b == s_own) { s_own = s_same; s_same = NULL; } else if (b == s_same) s_same = NULL;
    big_new(b); b->pend = true; b->clr = v; b->layer = b->empty = c[3] <= 0;
}
// The code above wants to read one: it gets a small copy.
static Target *big_pull(const Surf *s) { if (big_find(s->img)) TRACE("PULL %p\n", s->img);
    Big *b = big_find(s->img); if (!b) return NULL; Target *t = finds(s); if (t && b->pulled == b->ver) return t;
    if ((b == s_own || b == s_same) && !big_keep(b, true)) return NULL; if (!big_fill(b)) { b->skip = false; return NULL; } b->read = true; Surf q = *s; q.w = b->w; q.h = b->h; q.fmt = 0x1a; q.flags = 0; if (!(t = target(&q, false))) return NULL; if (!b->saved) return NULL;
    b->pulled = b->ver; t->lazy = b - s_big + 1; return t;
}
static void big_decode(Target *t) {
    Big *b = &s_big[t->lazy - 1]; t->lazy = 0; if (b->key != t->key || !b->saved) return; u64 t0 = PPCGetTickCount();
    GX_DrawDone(); s_gsync = s_skipd; const u16 *px = b->save; u32 *d = t->px, tw = b->fs ? 640 : 320, th = b->fs ? GH : GH / 2;
    static u16 at[1280]; if (t->sw > 1280) return; for (u32 x = 0; x < t->sw; x++) { u32 u = (x * 2 + 1) * tw / (t->sw * 2); at[x] = (u >> 2) * 16 + (u & 3); }
    for (u32 y = 0; y < t->sh; y++) { u32 v = (y * 2 + 1) * th / (t->sh * 2); const u16 *r = px + (v >> 2) * tw * 4 + (v & 3) * 4; for (u32 x = 0; x < t->sw; x++) { u32 c = r[at[x]]; if (b->sa) *d++ = c & 0x8000 ? (c >> 10 & 31) * 255 / 31 << 24 | (c >> 5 & 31) * 255 / 31 << 16 | (c & 31) * 255 / 31 << 8 | 255 : (c >> 8 & 15) * 17 << 24 | (c >> 4 & 15) * 17 << 16 | (c & 15) * 17 << 8 | (c >> 12 & 7) * 255 / 7; else *d++ = (c >> 11) * 255 / 31 << 24 | (c >> 5 & 63) * 255 / 63 << 16 | (c & 31) * 255 / 31 << 8 | 255; } }
    s_gpull += PPCGetTickCount() - t0;
}

// ---- textures ---------------------------------------------------------------------
static u32 gt_sum(const Surf *s) { u32 n = s->w * s->h * bits(s->fmt) / 8, h = 1; if (bc(s->fmt)) n /= 16; const u32 *p = (const u32 *)s->img; n /= 4; for (u32 i = 0; i < 16; i++) h = (h << 5 | h >> 27) * 5 + p[n / 16 * i]; return h; }
// All of a texture's first level: titles hand in the same picture again and again.
static u32 gt_full(const Surf *s) { u32 n = s->pitch * s->h * bits(s->fmt) / 8, h = 1; if (bc(s->fmt)) n /= 16; const u32 *p = (const u32 *)s->img; if ((u32)p & 3) return 0; for (n /= 16; n--; p += 4) h = (h << 5 | h >> 27) + (p[0] ^ (p[1] << 7 | p[1] >> 25)) * 5 + (p[2] ^ (p[3] << 13 | p[3] >> 19)); return h | 1; }
static u16 rgb5a3(const u8 *c) { return c[3] >= 0xf0 ? 0x8000 | c[0] >> 3 << 10 | c[1] >> 3 << 5 | c[2] >> 3 : c[3] >> 5 << 12 | c[0] >> 4 << 8 | c[1] >> 4 << 4 | c[2] >> 4; }
// One texel, swizzled. z: layer; bits 8..10: the one channel wanted + 1; bit 11: resampled to a power of two, which the GPU needs to repeat it.
#define GZ_POT 0x800
static void gt_px(Tx *t, const Lv *l, u32 sx, u32 sy, u32 z, u8 *r) {
    u8 c[6]; const u8 *q; u32 ch = z >> 8 & 7; z &= 255;
    switch (t->kind) {
    case K_BC: q = tiled(t, l, sx >> 2, sy >> 2); if (z) q += texel_off(t->s, sx >> 2, sy >> 2, z, t->bpp) - (q - l->img); q = bcfetch(q, t->s->fmt, (sx & 3) | (sy & 3) << 2, t->s->flags & 2); break;
    case K_RGBA: q = tiled(t, l, sx, sy); break;
    case K_R8: q = tiled(t, l, sx, sy); c[0] = q[0]; c[1] = c[2] = 0; c[3] = 255; q = c; break;
    case K_RG8: q = tiled(t, l, sx, sy); c[0] = q[0]; c[1] = q[1]; c[2] = 0; c[3] = 255; q = c; break;
    case K_T8: q = px8(t->t) + (sy * t->t->sw + sx) * 4; break;
    default: { float f[4]; fetch(t, l, sx, sy, 0, f); for (int k = 0; k < 4; k++) c[k] = clamp255(f[k]); q = c; }
    }
    u8 a[6]; memcpy(a, q, 4); a[4] = 0; a[5] = 255; for (int k = 0; k < 4; k++) r[k] = a[t->m[k]]; if (ch) r[0] = r[1] = r[2] = r[3] = r[ch - 1];
}
static inline bool gt_lin(const Tx *t) { const Surf *s = t->s; return t->kind == K_ANY && !t->t && s->fmt == 0x1a && (s->tile <= 1 || s->tile == 16) && s->dim == 1; }      // rows one after the other
static inline const u8 *plain(const Tx *t, const Lv *l, u32 x, u32 y) { return t->kind == K_ANY ? l->img + (y * (t->s->pitch ? t->s->pitch : t->s->w) + x) * 4 : tiled(t, l, x, y); }
static void gt_level(Tx *t, const Lv *l, u8 fmt, u32 gw, u32 gh, u32 step, u8 *o, bool aonly, u32 z) {
    if (fmt == GX_TF_CMPR) {
        for (u32 y = 0; y < gh; y += 8) for (u32 x = 0; x < gw; x += 8) for (int k = 0; k < 4; k++, o += 8) {
            u32 bx = x / 4 + (k & 1), by = y / 4 + (k >> 1); if (bx * 4 >= (u32)l->w) bx = (l->w - 1) / 4; if (by * 4 >= (u32)l->h) by = (l->h - 1) / 4; const u8 *q = tiled(t, l, bx, by);
            o[0] = q[1]; o[1] = q[0]; o[2] = q[3]; o[3] = q[2]; u32 v = *(const u32 *)(q + 4); v = (v & 0x33333333) << 2 | (v >> 2 & 0x33333333); *(u32 *)(o + 4) = (v & 0x0f0f0f0f) << 4 | (v >> 4 & 0x0f0f0f0f); }
        return;
    }
    if (t->kind == K_T8 && fmt == GX_TF_RGB5A3 && step == 1 && !(z & 0xf00) && t->m[0] < 4 && t->m[1] < 4 && t->m[2] < 4) {        // our own pictures
        const u8 *px = px8(t->t); u32 sw = t->t->sw, m0 = t->m[0], m1 = t->m[1], m2 = t->m[2], m3 = t->m[3]; u16 *d = (u16 *)o;
        for (u32 y = 0; y < gh; y += 4) for (u32 x = 0; x < gw; x += 4) for (u32 j = 0; j < 4; j++) { u32 sy = y + j < (u32)l->h ? y + j : (u32)l->h - 1; const u8 *row = px + sy * sw * 4; for (u32 i = 0; i < 4; i++) { u32 sx = x + i < (u32)l->w ? x + i : (u32)l->w - 1; const u8 *c = row + sx * 4; u32 a = m3 < 4 ? c[m3] : m3 == 5 ? 255 : 0;
            *d++ = a >= 0xf0 ? 0x8000 | c[m0] >> 3 << 10 | c[m1] >> 3 << 5 | c[m2] >> 3 : a >> 5 << 12 | c[m0] >> 4 << 8 | c[m1] >> 4 << 4 | c[m2] >> 4; } }
        return;
    }
    u32 bw = fmt == GX_TF_I8 || fmt == GX_TF_I4 ? 8 : 4, th = fmt == GX_TF_I4 ? 8 : 4;
    // Plain texels: the 64 of an 8x8 tile lie the same way in every tile, so only the tile has to be looked up.
    if ((t->kind == K_R8 || t->kind == K_RG8 || t->kind == K_RGBA || gt_lin(t)) && step == 1 && !(z & (GZ_POT | 255)) && l->w >= 8 && l->h >= 8 && fmt != GX_TF_I4) {
        int off[64]; const u8 *b0 = plain(t, l, 0, 0); for (u32 i = 0; i < 64; i++) off[i] = plain(t, l, i & 7, i >> 3) - b0;
        u32 nb = t->kind == K_R8 ? 1 : t->kind == K_RG8 ? 2 : 4, m[4]; u8 a[6] = { 0, 0, 0, 255, 0, 255 }; for (int k = 0; k < 4; k++) m[k] = t->m[k];
        u32 ch = z >> 8 & 7; if (ch) m[0] = m[1] = m[2] = m[3] = m[ch - 1]; if (aonly) m[0] = m[3];
        for (u32 y = 0; y < gh; y += 4) for (u32 x = 0; x < gw; x += bw) {
            bool in = x + bw <= (u32)l->w && y + 4 <= (u32)l->h; const u8 *b = in ? plain(t, l, x & ~7, y & ~7) : NULL; const int *of = off + (y & 4) * 8 + (x & 4);
            for (u32 j = 0; j < 4; j++, of += 8) for (u32 i = 0; i < bw; i++) {
                const u8 *q; if (in) q = b + of[i]; else { u32 sx = x + i < (u32)l->w ? x + i : (u32)l->w - 1, sy = y + j < (u32)l->h ? y + j : (u32)l->h - 1; q = plain(t, l, sx, sy); }
                if (fmt == GX_TF_I8 && m[0] < nb) { *o++ = q[m[0]]; continue; }
                if (nb == 4) { a[0] = q[0]; a[1] = q[1]; a[2] = q[2]; a[3] = q[3]; } else { a[0] = q[0]; if (nb == 2) a[1] = q[1]; }
                if (fmt == GX_TF_I8) *o++ = a[m[0]]; else if (fmt == GX_TF_IA8) { *o++ = a[m[3]]; *o++ = a[m[0]]; }
                else { u32 r = a[m[0]], g = a[m[1]], bl = a[m[2]], al = a[m[3]]; *(u16 *)o = al >= 0xf0 ? 0x8000 | r >> 3 << 10 | g >> 3 << 5 | bl >> 3 : al >> 5 << 12 | r >> 4 << 8 | g >> 4 << 4 | bl >> 4; o += 2; }
            } }
        return;
    }
    for (u32 y = 0; y < gh; y += th) for (u32 x = 0; x < gw; x += bw) for (u32 j = 0; j < th; j++) for (u32 i = 0; i < bw; i++) {
        u8 r[4];
        if (z & GZ_POT) {                                       // between the four nearest, going round at the edges
            u32 fx = ((x + i) * 2 + 1) * l->w * 128 / gw + l->w * 256 - 128, fy = ((y + j) * 2 + 1) * l->h * 128 / gh + l->h * 256 - 128, x0 = (fx >> 8) % l->w, y0 = (fy >> 8) % l->h, x1 = (x0 + 1) % l->w, y1 = (y0 + 1) % l->h; fx &= 255; fy &= 255; u8 n[4][4];
            gt_px(t, l, x0, y0, z, n[0]); gt_px(t, l, x1, y0, z, n[1]); gt_px(t, l, x0, y1, z, n[2]); gt_px(t, l, x1, y1, z, n[3]);
            for (int k = 0; k < 4; k++) r[k] = ((n[0][k] * (256 - fx) + n[1][k] * fx) * (256 - fy) + (n[2][k] * (256 - fx) + n[3][k] * fx) * fy + 32768) >> 16;
        } else {
            u32 sx = (x + i) * step, sy = (y + j) * step; if (sx >= (u32)l->w) sx = l->w - 1; if (sy >= (u32)l->h) sy = l->h - 1;
            if (step == 2 && aonly && t->kind == K_BC) { const u8 *q = tiled(t, l, sx >> 2, sy >> 2); if (z) q += texel_off(t->s, sx >> 2, sy >> 2, z & 255, t->bpp) - (q - l->img); q = bcfetch(q, t->s->fmt, 0, false); u32 k = (sx & 2) | (sy & 2) << 2, ch = t->m[3]; r[3] = (q[k * 4 + ch] + q[k * 4 + 4 + ch] + q[k * 4 + 16 + ch] + q[k * 4 + 20 + ch] + 2) >> 2; }
            else gt_px(t, l, sx, sy, z, r);
        }
        if (aonly) r[0] = r[3];
        if (fmt == GX_TF_I8) *o++ = r[0]; else if (fmt == GX_TF_I4) { if (i & 1) *o++ |= r[0] >> 4; else *o = r[0] & 0xf0; } else if (fmt == GX_TF_IA8) { *o++ = r[3]; *o++ = r[0]; } else { *(u16 *)o = rgb5a3(r); o += 2; }
    }
}
static void stats(Tx *x, float *lo, float *hi);
// Big plain textures of which the title keeps changing a few places (water and fire among all blocks): each tile of 8 x 8
// texels has a fingerprint, and only those that changed are converted again. For the two used last.
#define NTI 2048
static struct { const void *gx; u32 used, sum[NTI]; } *s_ti;
static u32 ti_sum(const u8 *b, u32 row) { u32 h = 1; for (int j = 0; j < 8; j++, b += row) for (const u32 *p = (const u32 *)b, *e = p + 8; p < e; p += 4) h = (h << 5 | h >> 27) + (p[0] ^ (p[1] << 7 | p[1] >> 25)) * 5 + (p[2] ^ (p[3] << 13 | p[3] >> 19)); return h; }
static bool gt_tiles(GTex *t, const Tx *x, bool fresh) {
    const Lv *l = &x->l[0]; if (x->t || (x->kind != K_RGBA && !gt_lin(x)) || (u32)x->s->img & 3 || t->fmt != GX_TF_RGB5A3 || t->mips != 1 || t->z || t->gw != l->w || t->gh != l->h || (t->gw | t->gh) & 7 || t->gw * t->gh < 128 * 128 || t->gw * t->gh > NTI * 64 || x->s->dim != 1) return false;
    int m[4]; for (int k = 0; k < 4; k++) if ((m[k] = x->m[k]) > 3) return false;
    int off[64]; const u8 *b0 = plain(x, l, 0, 0); for (u32 i = 0; i < 64; i++) { off[i] = plain(x, l, i & 7, i >> 3) - b0; if (x->kind != K_ANY && (off[i] < 0 || off[i] > 252)) return false; } const u32 row = x->kind == K_ANY ? off[8] : 32;
    if (!s_ti) { if (!fresh) return false; s_ti = xheap_alloc(s_heap, 2 * sizeof *s_ti, 32); if (!s_ti) return false; memset(s_ti, 0, 2 * sizeof *s_ti); }
    int w = s_ti[0].gx == t->gx ? 0 : s_ti[1].gx == t->gx ? 1 : -1; if (!fresh && w < 0) return false; if (w < 0) w = s_ti[1].used < s_ti[0].used; s_ti[w].gx = t->gx; s_ti[w].used = ++s_skipd;
    if (!fresh && t->used > s_gsync) { GX_DrawDone(); s_gsync = s_skipd; } u32 n = 0; bool any = false;
    for (u32 ty = 0; ty < t->gh; ty += 8) for (u32 tx = 0; tx < t->gw; tx += 8, n++) {
        const u8 *b = plain(x, l, tx, ty); u32 h = ti_sum(b, row); if (s_ti[w].sum[n] == h && !fresh) continue; s_ti[w].sum[n] = h; if (fresh) continue; any = true;
        for (int k = 0; k < 4; k++) { u8 *o = (u8 *)t->gx + ((ty / 4 + (k >> 1)) * (t->gw / 4) + tx / 4 + (k & 1)) * 32; u16 *d = (u16 *)o; const int *of = off + (k >> 1) * 32 + (k & 1) * 4;
            for (int j = 0; j < 4; j++, of += 8) for (int i = 0; i < 4; i++) { const u8 *q = b + of[i]; u32 r = q[m[0]], g = q[m[1]], bl = q[m[2]], al = q[m[3]]; *d++ = al >= 0xf0 ? 0x8000 | r >> 3 << 10 | g >> 3 << 5 | bl >> 3 : al >> 5 << 12 | r >> 4 << 8 | g >> 4 << 4 | bl >> 4; }
            DCFlushRange(o, 32); }
    }
    if (any) GX_InvalidateTexAll(); return true;
}
static void tg_seen(Target *t) { t->seen = t->ver; t->whole = false; t->bx[0] = t->bx[1] = 32767; t->bx[2] = t->bx[3] = 0; }
// A picture the title makes itself and hands over as rows (an emulator of an older console): converted in one pass. Such pictures
// are often doubled both ways; as long as every pair of dots is the same, half the size holds all of it.
static bool gt_video_as(const Surf *s, u16 *d, u32 w, u32 h, u32 st) {        // false: pairs that differ
    const u32 row = (s->pitch ? s->pitch : s->w) * st; u32 odd = 0;
    for (u32 y = 0; y < h; y += 4) {
        const u32 *r0 = (const u32 *)s->img + y * row; if (y + 8 < h) for (u32 j = 4; j < 8; j++) __asm__ volatile("dcbt 0,%0" : : "r"(r0 + j * row));
        for (u32 x = 0; x < w; x += 4, r0 += 4 * st) { const u32 *q = r0; __asm__ volatile("dcbz 0,%0" : : "r"(d) : "memory");
            for (u32 j = 0; j < 4; j++, q += row, d += 4) for (u32 i = 0; i < 4; i++) { u32 c = q[i * st]; if (st == 2) odd |= c ^ q[i * 2 + 1]; d[i] = 0x8000 | (c >> 27) << 10 | (c >> 19 & 31) << 5 | (c >> 11 & 31); } }
    }
    return !(odd >> 8);
}
static GTex *gt_video(const Surf *s) {
    static u32 fine; static const u8 *of;                         // pictures left at full size, since pairs differed
    if (of != s->img) of = s->img, fine = 0;
    GTex *t = NULL, *fr = NULL; for (int i = 0; i < NGT; i++) { GTex *q = &s_gt[i]; if (!q->gx) { fr = q; continue; } if (q->img == s->img && q->map == s->map && q->w == s->w && q->h == s->h && !q->z && q->sfmt == s->fmt) { t = q; break; } }
    s_solid++; s_video = true; if (t && !t->check && !t->stale) { t->used = ++s_skipd; return t; }
    u64 t0 = PPCGetTickCount();
    for (;;) {
        u32 st = fine ? 1 : 2, w = s->w / st, h = s->h / st, n = w * h * 2;
        if (t && (t->gw != w || t->gh != h || t->fmt != GX_TF_RGB5A3 || t->mips != 1)) { gt_drop(t); fr = t; t = NULL; }
        if (t && t->used > s_gsync) { GX_DrawDone(); s_gsync = s_skipd; }
        if (!t) { if (!fr) { gt_oldest(); for (int i = 0; i < NGT; i++) if (!s_gt[i].gx) fr = &s_gt[i]; if (!fr) return NULL; } u8 *p = g_room(n); if (!p) return NULL;
            *(t = fr) = (GTex){ .img = s->img, .map = s->map, .size = n, .w = s->w, .h = s->h, .gw = w, .gh = h, .fmt = GX_TF_RGB5A3, .mips = 1, .sfmt = s->fmt, .gx = p, .hi = { 1, 1, 1, 1 } }; gt_mark(fr); }
        bool ok = gt_video_as(s, t->gx, w, h, st); if (st == 2 && !ok) { fine = 120; continue; }
        if (fine) fine--; DCFlushRange(t->gx, n); break;
    }
    GX_InvalidateTexAll(); t->used = ++s_skipd; t->check = t->stale = false; s_gtex += PPCGetTickCount() - t0; return t;
}
static GTex *gt_get_z(u32 unit, u32 z) {
    Surf *s = &L.tex[1][unit]; Tx *x = &s_tx[1][unit]; if (!x->ok) tx_bind(1, unit); if (!s->img) return NULL;
    if (s_nrows && !z && !x->t && s->fmt == 0x1a && s->map == 0x10203 && s->tile <= 1 && s->dim == 1 && !((s->w | s->h) & 7) && s->w <= 1024 && s->h <= 1024 && !((u32)s->img & 3) && rows_at(s->img)) { GTex *t = gt_video(s); if (t) return t; }
    const Target *tg = x->t; u32 ver = tg ? tg->ver : 0; GTex *t = NULL, *fr = NULL;
    for (int i = 0; i < NGT; i++) { GTex *q = &s_gt[i]; if (!q->gx) { fr = q; continue; } if (q->img == s->img && q->map == s->map && q->w == s->w && q->h == s->h && q->z == z && q->sfmt == s->fmt) { t = q; break; } }
#ifdef PROF
    const char *why = !t ? "new" : t->stale ? "stale" : t->ver != ver ? "drawn" : "changed";
#endif
    if (t && t->check) { t->check = false; if (gt_sum(s) != t->sum) t->stale = true; }
    if (t && t->stale && !tg && t->ver == ver && s_ti && gt_tiles(t, x, false)) { t->stale = false; t->sum = gt_sum(s); }
    if (t && t->stale && !tg && t->full && t->ver == ver && gt_full(s) == t->full) t->stale = false;
    if (t && !t->stale && t->ver == ver) { t->used = ++s_skipd; return t; }
    if (t && tg && !tg->whole && !tg->lazy && x->kind == K_T8 && t->ver == tg->seen && t->fmt == GX_TF_RGB5A3 && t->mips == 1 && !(z & (0xf00 | GZ_POT)) && t->gw == tg->sw && t->gh == tg->sh && x->m[0] < 4 && x->m[1] < 4 && x->m[2] < 4) {       // a sheet of little pictures, one of them new
        const u8 *px = px8(tg); int x0 = tg->bx[0] & ~3, y0 = tg->bx[1] & ~3, tw = (t->gw + 3) & ~3; u32 m0 = x->m[0], m1 = x->m[1], m2 = x->m[2], m3 = x->m[3];
        for (int y = y0; y < tg->bx[3]; y += 4) { u16 *d = (u16 *)t->gx + y * tw + x0 * 4, *d0 = d; for (int a = x0; a < tg->bx[2]; a += 4) for (int j = 0; j < 4; j++) { int sy = y + j < t->gh ? y + j : t->gh - 1, last = t->gw - 1 - a; const u8 *c0 = px + (sy * tg->sw + a) * 4; for (int i = 0; i < 4; i++) { const u8 *c = c0 + (i < last ? i : last) * 4; u32 al = m3 < 4 ? c[m3] : m3 == 5 ? 255 : 0;
            *d++ = al >= 0xf0 ? 0x8000 | c[m0] >> 3 << 10 | c[m1] >> 3 << 5 | c[m2] >> 3 : al >> 5 << 12 | c[m0] >> 4 << 8 | c[m1] >> 4 << 4 | c[m2] >> 4; } } if (d > d0) DCFlushRange(d0, (u32)d - (u32)d0); }
#ifdef PROF
        { static u32 told; if (told++ < 40) SYS_Report("PART %08x: %d %d %d %d of %ux%u\n", (unsigned)s->img, tg->bx[0], tg->bx[1], tg->bx[2], tg->bx[3], (unsigned)tg->sw, (unsigned)tg->sh); }
#endif
        GX_InvalidateTexAll(); tg_seen((Target *)tg); t->ver = ver; t->stale = false; t->used = ++s_skipd; return t; }
    u64 t0 = PPCGetTickCount(); if (t) { gt_drop(t); fr = t; }
    if (!fr) { gt_oldest(); for (int i = 0; i < NGT; i++) if (!s_gt[i].gx) fr = &s_gt[i]; if (!fr) return NULL; }
    u32 ch = z >> 8 & 7; bool mono = ch || (x->m[0] == x->m[1] && x->m[1] == x->m[2]), aonly = !ch && mono && x->m[0] == 5 && x->m[3] < 4, one = ch || aonly || (mono && x->m[3] == x->m[0]);
    u8 fmt = tg ? GX_TF_RGB5A3 : s->fmt == 0x31 && x->ident && x->kind == K_BC && !(z & 0xf00) ? GX_TF_CMPR : one ? GX_TF_I8 : mono ? GX_TF_IA8 : s->fmt == 1 || s->fmt == 0x34 ? GX_TF_I8 : s->fmt == 7 || s->fmt == 0x35 ? GX_TF_IA8 : GX_TF_RGB5A3;
    #define BYTES(w, h) (fmt == GX_TF_CMPR || fmt == GX_TF_I4 ? (w) * (h) / 2 : fmt == GX_TF_I8 ? (w) * (h) : (w) * (h) * 2)
    #define PADW(w) (fmt == GX_TF_CMPR || fmt == GX_TF_I8 || fmt == GX_TF_I4 ? ((w) + 7) & ~7 : ((w) + 3) & ~3)
    #define PADH(h) (fmt == GX_TF_CMPR || fmt == GX_TF_I4 ? ((h) + 7) & ~7 : ((h) + 3) & ~3)
    int l0 = 0; u32 step = 1, w0 = s->w; bool ui = (s->w & (s->w - 1)) || (s->h & (s->h - 1));        // odd sizes: menus and backgrounds, shown one to one on a 1280 wide screen
    while (l0 + 1 < x->nlev && (ui ? x->l[l0].w > 640 || x->l[l0].h > 480 || BYTES(x->l[l0].w, x->l[l0].h) > 470000 : x->l[l0].w > 256 || x->l[l0].h > 256 || BYTES(x->l[l0].w, x->l[l0].h) > 70000)) l0++;
    if (fmt == GX_TF_I8 && BYTES(x->l[l0].w, x->l[l0].h) > 270000) fmt = GX_TF_I4;       // fonts
    if (s->dim == 5 && aonly && w0 >= 1024) step = 2;
    while (fmt != GX_TF_CMPR && fmt != GX_TF_I4 && BYTES(x->l[l0].w / step, x->l[l0].h / step) > (ui ? 470000 : 270000)) step *= 2; if (x->l[l0].w > 1024 || x->l[l0].h > 1024) { if (fmt == GX_TF_CMPR) fmt = GX_TF_RGB5A3; while (x->l[l0].w / step > 1024 || x->l[l0].h / step > 1024 || BYTES(x->l[l0].w / step, x->l[l0].h / step) > 540000) step *= 2; }
    u32 w = x->l[l0].w / step, h = x->l[l0].h / step; if (!w) w = 1; if (!h) h = 1; if (z & GZ_POT) { step = 1; u32 a = 1, b = 1; while (a < w && a < 512) a *= 2; while (b < h && b < 512) b *= 2; while (BYTES(a, b) > 140000) if (a > b) a /= 2; else b /= 2; w = a; h = b; } bool pot = !(z & GZ_POT) && !(w & (w - 1)) && !(h & (h - 1)); u32 n = 0; int k = 0;
    do { u32 a = w >> k, b = h >> k; if (!a) a = 1; if (!b) b = 1; n += (BYTES(PADW(a), PADH(b)) + 31) & ~31; k++; } while (pot && step == 1 && l0 + k < x->nlev && k < 5 && w >> k && h >> k);
    if (fr->gx) gt_drop(fr); u8 *p = g_room(n); if (!p) return NULL; if (!x->ok) tx_bind(1, unit);
    *fr = (GTex){ .img = s->img, .ver = ver, .map = s->map, .used = ++s_skipd, .size = n, .w = s->w, .h = s->h, .gw = w, .gh = h, .fmt = fmt, .mips = k, .aonly = aonly, .sfmt = s->fmt, .z = z, .sum = tg ? 0 : gt_sum(s), .full = !tg && s->dim == 1 ? gt_full(s) : 0, .gx = p }; gt_mark(fr);
    u8 *o = p; for (int i = 0; i < k; i++) { u32 a = w >> i, b = h >> i; if (!a) a = 1; if (!b) b = 1; a = PADW(a); b = PADH(b); gt_level(x, &x->l[l0 + i], fmt, a, b, step, o, aonly, z); o += (BYTES(a, b) + 31) & ~31; }
#ifdef FTRACE
    if (s->fmt == 1) { u32 nz = 0, ff = 0; for (u32 i = 0; i < s->pitch * s->h; i++) nz += !!s->img[i], ff += s->img[i] == 255; SYS_Report("FONT %p %ux%u pitch %u tile %u swz %x map %08x: %u set %u full\n", s->img, s->w, s->h, s->pitch, s->tile, s->swz, (unsigned)s->map, (unsigned)nz, (unsigned)ff);
        for (u32 y = 0; y < 16; y++) { char b[100]; for (u32 q = 0; q < 96; q++) { u32 v = p[(y / 4 * (w / 8) + q / 8) * 32 + (y & 3) * 8 + (q & 7)]; b[q] = " .:-=+*#%@"[v * 9 / 255]; } b[96] = 0; SYS_Report("FONT |%s|\n", b); } }
#endif
    if (!x->ok) tx_bind(1, unit); stats(x, fr->lo, fr->hi); if (!tg) gt_tiles(fr, x, true); else tg_seen((Target *)tg); DCFlushRange(p, n); GX_InvalidateTexAll(); s_gtex += PPCGetTickCount() - t0;
#ifdef PROF
    static u32 told; if (told++ < 1500) SYS_Report("GTEX %s %08x %ux%u f%02x k%d z%u -> %ux%u f%x mips %d, %u KB, %u us\n", why, (unsigned)s->img, s->w, s->h, s->fmt, x->kind, (unsigned)z, (unsigned)w, (unsigned)h, fmt, k, (unsigned)n >> 10, (unsigned)PPCTicksToUs(PPCGetTickCount() - t0));
#endif
    return fr;
}
static GTex * gt_get(u32 unit, u32 z) { int o = Z(4); (void)o; GTex * r_ = gt_get_z(unit, z); (void)Z(o); return r_; }
static void gt_wrote(const u8 *p, u32 n) { bool all = n > 64u << 20 || !p; for (int i = 0; i < NGT; i++) if (s_gt[i].gx) { if (all) s_gt[i].check = true; else if ((s_gt[i].sfmt == 7 && s_gt[i].map - (u32)p < n) /* a sprite: its sheet */ || (s_gt[i].img >= p ? (u32)(s_gt[i].img - p) < n : (u32)(p - s_gt[i].img) < s_gt[i].w * s_gt[i].h * bits(s_gt[i].sfmt) / (bc(s_gt[i].sfmt) ? 128u : 8u))) s_gt[i].stale = true; } }

static void stats(Tx *x, float *lo, float *hi);
// ---- corners -------------------------------------------------------------------------
static bool s_gsrgb, s_gcut, s_gorth, s_gfa, s_gneg; static float s_ga, s_gb, s_gconst; static double s_za, s_zb; static u32 s_gfit; static bool s_gdiv; static float s_gz, s_zr;      // z = a * w + b; blend factor that is a constant
static inline float genc(float v) { return s_gsrgb ? s_enc[v <= 0 ? 0 : v >= 1 ? 1024 : (int)(v * 1024)] * (1 / 255.f) : v; }
static const float k_white[4] = { 1, 1, 1, 1 }, k_black[4] = { 0 }; static const GTex *s_gtx;
static void corner(const PVtx *v, const float *raw, float *o) {  // the pixel shader at a corner, s_pick returning `raw`
    V (*R)[4] = s_R[1]; for (u32 i = 0; i < s_npar; i++) memcpy(R[i], v->par[i], 16);
    u32 ic = L.ps.in0; if (ic >> 8 & 1) { V *p = R[ic >> 10 & 31]; p[0].f = v->s.x * L.cb[0].w / 640; p[1].f = v->s.y * L.cb[0].h / GH; p[2].f = v->s.z; p[3].f = v->p[3]; }
    s_raw = raw; s_npix++; s_kill = false; s_bake = true; go(s_psh); s_bake = false;
    for (int i = 0; i < 4; i++) { float f = s_kill ? 0 : s_out[0][i].f; if (!(f > 0)) f = 0; if (f > 4) f = 4; o[i] = i < 3 ? genc(f) : f; }
}
// Two answers at once: for the textures reading a and a2, and for b and b2. See twins in latte_jit.inc.
static u32 s_twrun[2];
static bool corner2(const PVtx *v, const float *a, const float *a2, float *oa, const float *b, const float *b2, float *ob) {
    void (*f)(void) = s_pick ? twin(s_psh) : NULL; if (!f) { s_twrun[1]++; return false; } s_twrun[0]++;
    V (*R)[4] = s_R[1]; for (u32 i = 0; i < s_npar; i++) memcpy(R[i], v->par[i], 16);
    u32 ic = L.ps.in0; if (ic >> 8 & 1) { V *p = R[ic >> 10 & 31]; p[0].f = v->s.x * L.cb[0].w / 640; p[1].f = v->s.y * L.cb[0].h / GH; p[2].f = v->s.z; p[3].f = v->p[3]; }
    const Tex *t[2] = { s_pick, s_pick2 }; const float *raw[2][2] = { { a, b }, { a2, b2 } };
    for (int w = 0; w < 2; w++) if (t[w]) { Tx *x = &s_tx[1][t[w]->unit]; if (!x->ok) tx_bind(1, t[w]->unit); for (int e = 0; e < 4; e++) for (int l = 0; l < 2; l++) s_rawp[w][e][l].f = x->m[e] < 4 ? raw[w][l][e] : x->m[e] == 5; }
    s_npix++; s_kill = false; s_killp[0].f = s_killp[1].f = 0; s_bake = true; f(); s_bake = false;
    for (int l = 0; l < 2; l++) { float *o = l ? ob : oa; bool k = s_kill || s_killp[l].f > 0; for (int i = 0; i < 4; i++) { float q = k ? 0 : s_op[i][l].f; if (!(q > 0)) q = 0; if (q > 4) q = 4; o[i] = i < 3 ? genc(q) : q; } }
#ifdef TWCHECK
    static u32 n, bad; float ra[4], rb[4], pu[5] = { s_pu, s_pv_, s_pz, s_pu2, s_pv2 }; s_raw2 = a2; corner(v, a, ra); s_raw2 = b2; corner(v, b, rb); float pw_[5] = { s_pu, s_pv_, s_pz, s_pu2, s_pv2 };
    bool off = false; for (int i = 0; i < 5; i++) if (fabsf(pu[i] - pw_[i]) > 1e-5f * (1 + fabsf(pw_[i]))) off = true; for (int i = 0; i < 4; i++) if (fabsf(ra[i] - oa[i]) > 2e-3f || fabsf(rb[i] - ob[i]) > 2e-3f) off = true; n++;
    if (off && bad++ < 40) SYS_Report("TWIN OFF %p: %g %g %g %g | %g %g %g %g want %g %g %g %g | %g %g %g %g uv %g %g want %g %g\n", s_psh->key, oa[0], oa[1], oa[2], oa[3], ob[0], ob[1], ob[2], ob[3], ra[0], ra[1], ra[2], ra[3], rb[0], rb[1], rb[2], rb[3], pu[0], pu[1], pw_[0], pw_[1]);
    if (n % 20000 == 0) SYS_Report("TWINCHECK %u compared, %u off; made %u not %u; ran %u not %u (%u %u %u %u)\n", (unsigned)n, (unsigned)bad, (unsigned)s_twst[0], (unsigned)s_twst[1], (unsigned)s_twrun[0], (unsigned)s_twrun[1], (unsigned)s_twwhy[0], (unsigned)s_twwhy[1], (unsigned)s_twwhy[2], (unsigned)s_twwhy[3]);
#endif
    return true;
}
static u32 pack(const float *f) { return clamp255(f[0]) << 24 | clamp255(f[1]) << 16 | clamp255(f[2]) << 8 | clamp255(f[3]); }
// Two textures at once. Six formulas the GPU can work out from two textures and two colours per
// corner; which one fits a shader is found by trying real texels (choose_two).
//   0: T1 * mix(a, b, T2)    2: a + b * T1 * T2    3: a * T1 + b * T2    4: mix(a, b * T1, T2)    5: mix(a * T1, b, T2)
// and for alpha also 8: a    9: a * T1    10: a * T2. The colours follow from two runs of the shader.
static float s_gl1[4], s_gh1[4], s_gl2[4], s_gh2[4];           // what the textures are said to read
static void probes(bool bent, const float *lo1, const float *hi1, int sel1, const float *lo2, const float *hi2, int sel2) {     // where one channel counts, the others stay at their average
    for (int k = 0; k < 4; k++) {
        float m1 = (lo1[k] + hi1[k]) / 2, m2 = (lo2[k] + hi2[k]) / 2; bool a = sel1 && k != sel1 - 1, b = sel2 && k != sel2 - 1;
        s_gl1[k] = a ? m1 : bent ? lo1[k] : 0; s_gh1[k] = a ? m1 : bent ? hi1[k] : 1; s_gl2[k] = b ? m2 : bent ? lo2[k] : 0; s_gh2[k] = b ? m2 : bent ? hi2[k] : 1;
    }
}
static void run2(const PVtx *v, const float *r1, const float *r2, float *o) { s_raw2 = r2; corner(v, r1, o); }
static void solve(int m, const float *x, const float *y, int k, int c1, int c2, float *a, float *b) {
    float l1 = s_gl1[c1], h1 = s_gh1[c1], l2 = s_gl2[c2], h2 = s_gh2[c2], d = h2 - l2, q = h1 * h2 - l1 * l2, X = x[k], Y = y[k], s;
    switch (m) {
    case 0: s = (Y - X) / (d * h1); *a = X / h1 - s * l2; *b = *a + s; break;
    case 2: *b = (Y - X) / q; *a = X - *b * l1 * l2; break;
    case 3: *a = (X * h2 - Y * l2) / q; *b = (Y * h1 - X * l1) / q; break;
    case 4: *a = (X * h2 - Y * l2) / d; *b = ((1 - l2) * Y - (1 - h2) * X) / (h1 * d); break;
    case 5: *a = (X * h2 - Y * l2) / (h1 * d); *b = ((1 - l2) * Y - (1 - h2) * X) / d; break;
    case 8: *a = Y; *b = 0; break;
    case 9: *a = Y / h1; *b = 0; break;
    default: *a = Y / h2; *b = 0;
    }
    if (!(*a > 0)) *a = 0; if (!(*b > 0)) *b = 0; if (*a > 2) *a = 2; if (*b > 2) *b = 2;
}
static float tmix(int m, float a, float b, float t1, float t2) { switch (m) { case 0: return t1 * (a + (b - a) * t2); case 2: return a + b * t1 * t2; case 3: return a * t1 + b * t2; case 4: return a + (b * t1 - a) * t2; case 5: return a * t1 + (b - a * t1) * t2; case 8: return a; case 9: return a * t1; default: return a * t2; } }
static void two(const PVtx *v, int m, float *x, float *y) { if (corner2(v, m == 2 ? s_gl1 : s_gh1, s_gl2, x, m == 3 ? s_gl1 : s_gh1, s_gh2, y)) return; if (m == 2) run2(v, s_gl1, s_gl2, x); else run2(v, s_gh1, s_gl2, x); if (m == 3) run2(v, s_gl1, s_gh2, y); else run2(v, s_gh1, s_gh2, y); }
static void tev_two(int m, int am) {
    enum { C0 = GX_COLOR0A0, C1 = GX_COLOR1A1 }; int n = m ? 2 : 3; GX_SetNumTevStages(n); GX_SetNumTexGens(2); GX_SetTexCoordGen(GX_TEXCOORD1, GX_TG_MTX2x4, GX_TG_TEX1, GX_IDENTITY);
    const u8 Z = GX_CC_ZERO, T = GX_CC_TEXC, R = GX_CC_RASC, P = GX_CC_CPREV, z = GX_CA_ZERO, t = GX_CA_TEXA, r = GX_CA_RASA, p = GX_CA_APREV;
    // stage: texture, colour, a, b, c, d
    static const u8 k_tx[6][3] = { { 1, 1, 0 }, { 0 }, { 0, 1 }, { 0, 1 }, { 0, 1 }, { 0, 1 } }, k_co[6][3] = { { 0, 1, 0 }, { 0 }, { 1, 0 }, { 0, 1 }, { 1, 0 }, { 0, 1 } };
    const u8 cc[6][3][4] = { { { R, Z, T, Z }, { Z, R, T, P }, { Z, T, P, Z } }, { { 0 } }, { { Z, T, R, Z }, { Z, T, P, R } }, { { Z, T, R, Z }, { Z, T, R, P } }, { { Z, T, R, Z }, { R, P, T, Z } }, { { Z, T, R, Z }, { P, R, T, Z } } };
    const u8 ca[6][3][4] = { { { r, z, t, z }, { z, r, t, p }, { z, t, p, z } }, { { 0 } }, { { z, t, r, z }, { z, t, p, r } }, { { z, t, r, z }, { z, t, r, p } }, { { z, t, r, z }, { r, p, t, z } }, { { z, t, r, z }, { p, r, t, z } } };
    bool seen = false;                                          // plain alpha: its factor is in both colours
    for (int i = 0; i < n; i++) {
        int g = GX_TEVSTAGE0 + i, u = k_tx[m][i]; bool e = i == n - 1; GX_SetTevOrder(g, GX_TEXCOORD0 + u, GX_TEXMAP0 + u, k_co[m][i] ? C1 : C0); const u8 *c = cc[m][i], *a = ca[m][i]; u8 q[4] = { z, z, z, i ? p : z };
        if (am == 8 && !i) q[3] = r; else if (am > 8 && u == am - 9 && !seen) { seen = true; q[1] = t; q[2] = r; q[3] = z; }
        if (am >= 8) a = q;
        GX_SetTevColorIn(g, c[0], c[1], c[2], c[3]); GX_SetTevAlphaIn(g, a[0], a[1], a[2], a[3]);
        GX_SetTevColorOp(g, GX_TEV_ADD, GX_TB_ZERO, e ? GX_CS_SCALE_2 : GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV); GX_SetTevAlphaOp(g, GX_TEV_ADD, GX_TB_ZERO, e ? GX_CS_SCALE_2 : GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
    }
}
static void light_(PVtx *v) {
    v->lit = true; float a[4], b[4];
    if (s_pick2) {
        float x[4], y[4]; int m = s_psh->p.mode & 7; s_pu = s_pv_ = s_pu2 = s_pv2 = 0; two(v, m, x, y); v->u = s_pu; v->v = s_pv_; v->u2 = s_pu2; v->v2 = s_pv2; v->layer = 0;
        for (int k = 0; k < 4; k++) solve(k == 3 ? s_psh->p.amode : m, x, y, k, s_psh->p.sel ? s_psh->p.sel - 1 : k, s_psh->p.sel2 ? s_psh->p.sel2 - 1 : k, &a[k], &b[k]);
        if (s_gcut) a[3] = 1; if (s_gfa) a[3] = s_gconst; if (s_gfa || s_psh->p.amode >= 8) b[3] = a[3]; for (int i = 0; i < 4; i++) { a[i] *= .5f; b[i] *= .5f; } v->cm = pack(a); v->ca = pack(b); return;
    } bool bent = s_pick && s_psh->p.bent && s_gtx && !s_gtx->aonly && !s_gcut; float k = bent && s_psh->p.wide ? 4 : 2; s_pu = s_pv_ = s_pz = 0; bool lone = !s_pick || (s_psh->p.pure && !s_gcut && !bent), both = !lone && corner2(v, bent ? s_gtx->hi : k_white, k_ones, b, bent ? s_gtx->lo : k_black, k_ones, a); if (!both) corner(v, bent ? s_gtx->hi : k_white, b); v->u = s_pu; v->v = s_pv_; v->layer = s_pick && L.tex[1][s_pick->unit].dim == 5 && s_pz > 0 ? (int)(s_pz + .5f) : 0; if (v->layer && v->layer >= L.tex[1][s_pick->unit].depth) v->layer = 0;
    if (s_pick && s_psh->p.pure && !s_gcut && !bent) memset(a, 0, 16);     // bent: `a` is for the dark end of the texture, not for black
    else if (s_pick) { if (!both) corner(v, bent ? s_gtx->lo : k_black, a); if (s_gcut) { a[3] = 0; b[3] = 1; } } else { memcpy(a, b, 16); memset(b, 0, 16); goto out; }
    if (bent) { for (int i = 0; i < 4; i++) { int c = s_gtx->fmt == GX_TF_I8 || s_psh->p.one ? 0 : i; float l = s_gtx->lo[c], h = s_gtx->hi[c], m = (l + h) / 2, o = (a[i] + b[i]) / 2; b[i] = (b[i] - a[i]) / (h - l); if (b[i] < 0) b[i] = 0; if (b[i] > (i < 3 ? k : 2)) b[i] = i < 3 ? k : 2; a[i] = o - b[i] * m; if (a[i] < 0) { a[i] = 0; b[i] = o / m; } } }
    else for (int i = 0; i < 4; i++) { b[i] = i < 3 && s_gneg ? a[i] - b[i] : b[i] - a[i]; if (b[i] < 0) { a[i] += b[i] * .5f; b[i] = 0; } }
    out: for (int i = 0; i < 4; i++) { float f = i < 3 ? 1 / k : .5f; a[i] *= f; b[i] *= f; } if (s_gfa) { a[3] = s_gconst * .5f; b[3] = 0; } v->cm = pack(b); v->ca = pack(a);
}
// Corners of 3D things are remembered. One whose inputs are what they were gives what it gave; for
// the others each draw works its colours out in one picture and takes them from here in the next,
// half of the draws at a time. A draw's place among draws alike tells them apart.
typedef struct { u32 tag, in, cm, ca; float u, v, u2, v2; } Cc;
static Cc *s_cc; static u32 s_ckey, s_ckey0, s_cin, s_gpic, s_chit, s_csame, s_cmiss; static bool s_cold, s_csoft; static u8 s_nth[256];
#define NCC 8192                 // a corner has four places
static inline u32 cmix(u32 h, const void *p, u32 n) { const u32 *q = p; for (n /= 4; n--; ) h = (h << 5 | h >> 27) * 5 + *q++; return h; }
// Corner values: distances (64 and up) count to about 3%, all else exactly. The camera is never quite still.
static inline u32 cnear(u32 h, const void *p, u32 n) { const u32 *q = p; for (n /= 4; n--; ) { u32 w = *q++; if ((w & 0x7fffffff) >= 0x42800000) w &= ~0x3ffff; h = (h << 5 | h >> 27) * 5 + w; } return h; }
static void cc_draw_z(const void *ix, u32 base, u32 count) {
    static u32 was; static bool tried; if (was != s_frame) { was = s_frame; s_gpic++; memset(s_nth, 0, sizeof s_nth); }
    s_ckey = s_ckey0 = 0; bool keep = !s_gorth && s_pick && s_gtx && L.tex[1][s_pick->unit].dim == 1; if (count <= 6 || (!keep && (count < 36 || (s_pick && !s_gtx)))) return;
    if (!tried) { tried = true; if ((s_cc = xheap_alloc(s_heap, NCC * sizeof(Cc), 32))) memset(s_cc, 0, NCC * sizeof(Cc)); } if (!s_cc) keep = false;
    u32 k = ((u32)ix * 31 + base) * 31 + count; k = (k ^ (u32)L.ps.prog) * 0x9E3779B1; k = (k ^ (s_pick ? (u32)L.tex[1][s_pick->unit].img : 0) ^ (s_pick2 ? (u32)L.tex[1][s_pick2->unit].img >> 3 : 0) ^ s_psh->p.mode) * 0x85EBCA6B;
    u32 n = s_nth[k >> 24]++; s_ckey0 = (k ^ n * 0x01000193) | 1; s_ckey = keep ? s_ckey0 : 0; s_cold = !((s_ckey0 >> 7 ^ s_gpic) & 1);
#ifdef PROF
    { static u32 told; if ((u32)L.ps.prog == 0x68fcab00 && told++ < 400) SYS_Report("KEY ix %08x base %u count %u pick %08x pick2 %08x mode %x n %u -> %08x ab %08x\n", (unsigned)ix, (unsigned)base, (unsigned)count, s_pick ? (unsigned)L.tex[1][s_pick->unit].img : 0, s_pick2 ? (unsigned)L.tex[1][s_pick2->unit].img : 0, (unsigned)s_psh->p.mode, (unsigned)n, (unsigned)s_ckey, (unsigned)L.ab[0].p); }
#endif
    // everything the shader reads besides the corner itself
    u32 h = cmix(0x811c9dc5, &s_psh->p, sizeof s_psh->p); h = h * 31 + s_psh->sum; h = h * 31 + (s_gsrgb | s_gcut << 1 | s_gfa << 2); h = cmix(h, &s_gconst, 4); if (s_gtx) { h = cmix(h, s_gtx->lo, 16); h = cmix(h, s_gtx->hi, 16); } if (s_pick2) { h = cmix(h, s_gl2, 16); h = cmix(h, s_gh2, 16); }
    s_csoft = false; bool ok = !s_psh->rel; for (u32 i = 0; i < 256; i++) if (s_psh->ur[i >> 5] >> (i & 31) & 1) h = cmix(h, L.ur[1][i], 16);
    for (int i = 0; i < s_psh->ncf; i++) { const Cf *c = &s_psh->cf[i]; if (c->type == C_VTX) ok = false; for (int q = 0; q < 2; q++) if (c->kc && c->km[q]) h = cmix(h, &c->kc[q * 128], c->km[q] == 1 ? 256 : 512);
        if (c->type == C_TEX) for (u32 q = 0; q < c->n; q++) { const Tex *t = &c->t[q]; Tx *x = &s_tx[1][t->unit]; if (t->op < 2) { ok = false; continue; } if (!x->ok) tx_bind(1, t->unit); h = cmix(h, &L.tex[1][t->unit], sizeof(Surf)); h = cmix(h, L.smp[1][t->su], 12); if (x->t && x->t->depth) s_csoft = true; else if (x->t) h = h * 31 + (x->t->sum ? x->t->sum : x->t->ver); } }
    s_cin = ok ? h | 1 : 0;
}
static void cc_draw(const void *ix, u32 base, u32 count) { int o = Z(6); (void)o; cc_draw_z(ix, base, count); (void)Z(o); }
static void tsample(Tex *t, float u, float v, float *o) { Tx *x = &s_tx[1][t->unit]; if (!x->ok) tx_bind(1, t->unit); const Lv *l = &x->l[x->nlev > 2 ? 2 : x->nlev - 1]; float f[6]; fetch(x, l, (u - floorf(u)) * l->w, (v - floorf(v)) * l->h, 0, f); f[4] = 0; f[5] = 1; for (int k = 0; k < 4; k++) o[k] = f[x->m[k]]; }
#ifdef PROF
static void verify(PVtx *v) {                                   // the shader itself against what the GPU will make of it
    static u32 n, told; if (++n % 397 || told > 200) return; Tex *p = s_pick, *q = s_pick2; if (!p || !q || s_psh->p.sel == 9) return; PVtx w = *v; w.lit = false; light_(&w); float t1[4], t2[4], r[4], m[4], e = 0; tsample(p, w.u, w.v, t1); tsample(q, w.u2, w.v2, t2);
    s_pick = s_pick2 = NULL; corner(v, k_white, r); s_pick = p; s_pick2 = q; float same[4]; run2(v, t1, t2, same);
    for (int k = 0; k < 3; k++) { float a = (w.cm >> (24 - 8 * k) & 255) / 127.5f, b = (w.ca >> (24 - 8 * k) & 255) / 127.5f; m[k] = tmix(s_psh->p.mode & 7, a, b, t1[s_psh->p.sel ? s_psh->p.sel - 1 : k], t2[s_psh->p.sel2 ? s_psh->p.sel2 - 1 : k]); e += fabsf(m[k] - r[k]); }
    if (e > .15f || n % 9700 == 0) { told++; float X[4], Y[4]; two(v, s_psh->p.mode & 7, X, Y); SYS_Report("OFF %p u%d.%d u%d.%d mode %d: t1 %.2f %.2f %.2f t2 %.2f %.2f %.2f %.2f; real %.2f %.2f %.2f, given both %.2f %.2f %.2f, model %.2f %.2f %.2f; X %.2f %.2f %.2f Y %.2f %.2f %.2f\n", L.ps.prog, p->unit, s_psh->p.sel, q->unit, s_psh->p.sel2, s_psh->p.mode, t1[0], t1[1], t1[2], t2[0], t2[1], t2[2], t2[3], r[0], r[1], r[2], same[0], same[1], same[2], m[0], m[1], m[2], X[0], X[1], X[2], Y[0], Y[1], Y[2]); }
}
#endif
#ifdef PROF
static void verify1(PVtx *v) {                                  // the same for one texture: sums by shader, real against drawn
    static struct { u32 ps, n; float r[3], m[3], e; } w[40]; static u32 fr, say, c; if (fr != s_frame) { fr = s_frame; if (++say % 6 == 0) { for (int i = 0; i < 40; i++) if (w[i].n > 8) SYS_Report("ONE %08x n%u: real %.3f %.3f %.3f drawn %.3f %.3f %.3f, off %.3f\n", (unsigned)w[i].ps, (unsigned)w[i].n, w[i].r[0] / w[i].n, w[i].r[1] / w[i].n, w[i].r[2] / w[i].n, w[i].m[0] / w[i].n, w[i].m[1] / w[i].n, w[i].m[2] / w[i].n, w[i].e / w[i].n / 3); memset(w, 0, sizeof w); } }
    if (++c % 11 || !s_pick || !s_gtx || s_gtx->aonly || L.tex[1][s_pick->unit].dim != 1) return; Tex *p = s_pick; PVtx x = *v; x.lit = false; light_(&x); float t[4], r[4]; tsample(p, x.u, x.v, t); s_pick = NULL; corner(v, k_white, r); s_pick = p;
    float k = s_psh->p.bent && !s_gcut && s_psh->p.wide ? 4 : 2; int i = 0; while (i < 39 && w[i].ps && w[i].ps != (u32)L.ps.prog) i++; w[i].ps = (u32)L.ps.prog; w[i].n++;
    for (int q = 0; q < 3; q++) { float m = ((x.cm >> (24 - 8 * q) & 255) * t[s_gtx->fmt == GX_TF_I8 ? 0 : q] + (x.ca >> (24 - 8 * q) & 255)) * k / 255, o = r[q] > 1 ? 1 : r[q]; if (m > 1) m = 1; w[i].r[q] += o; w[i].m[q] += m; w[i].e += fabsf(o - m); }
}
#endif
static void light(PVtx *v) {
#ifdef PROF
    if (!v->lit && s_pick2) verify(v); else if (!v->lit) verify1(v);
#endif
    if (v->lit) return; if (!s_ckey) { light_(v); return; }
    u32 h = (s_ckey ^ v->idx) * 0x9E3779B1, tag = (s_ckey * 0x85EBCA6B ^ v->idx * 0x01000193) & ~255u, in = 0; Cc *a = &s_cc[(h >> 21) * 4], *c = NULL; for (int i = 0; i < 4; i++) if ((a[i].tag ^ tag) < 256) { c = &a[i]; break; }
    if (s_cin) { in = cnear(s_cin, v->par, s_npar * 16); if (L.ps.in0 >> 8 & 1) in = cmix(in, v->p, 16); in |= 1; }
    bool due = s_csoft && !((h >> 5 ^ s_gpic) & 3);              // shadow maps are new in every picture: a quarter of the corners look again each time
    if (c && ((in && c->in == in && !due) || ((u8)(s_gpic - c->tag) < 6 && ((h >> 5 ^ s_gpic) & 3)))) {
        if (c->in == in && in && !due) { c->tag = tag | (s_gpic & 255); s_csame++; } else s_chit++;
        v->lit = true; v->cm = c->cm; v->ca = c->ca; v->u = c->u; v->v = c->v; v->u2 = c->u2; v->v2 = c->v2; v->layer = 0; return;
    }
#ifdef PROF
    { static struct { u32 ps, no, in, due, off; } w[24]; static u32 fr, say; static u32 cin[4096][2]; u32 q = (h >> 8) & 4095;
      if (fr != s_frame) { fr = s_frame; if (say++ % 3 == 2) for (int i = 0; i < 24; i++) if (w[i].no + w[i].in + w[i].due + w[i].off > 300) SYS_Report("MISS %08x: not there %u, state moved %u, corner moved %u, due %u\n", (unsigned)w[i].ps, (unsigned)w[i].no, (unsigned)w[i].off, (unsigned)w[i].in, (unsigned)w[i].due); memset(w, 0, sizeof w); }
      int i = 0; while (i < 23 && w[i].ps && w[i].ps != (u32)L.ps.prog) i++; w[i].ps = (u32)L.ps.prog;
      if (!c) w[i].no++; else if (in && c->in == in) w[i].due++; else if (!in || (cin[q][0] == tag && cin[q][1] != s_cin)) w[i].off++; else w[i].in++;
      cin[q][0] = tag; cin[q][1] = s_cin; }
#endif
    light_(v); s_cmiss++; if (!c) { c = a; for (int i = 1; i < 4; i++) if ((u8)(s_gpic - a[i].tag) > (u8)(s_gpic - c->tag)) c = &a[i]; }        // the place unused for longest
    *c = (Cc){ tag | (s_gpic & 255), in, v->cm, v->ca, v->u, v->v, v->u2, v->v2 };
}
// The queue to the GPU holds 256 KB. libogc stops a full one by pausing the thread that
// started GX, which is not the one that draws: so look before it fills.
static u64 s_gwait;
static u32 fifo_fill(void) { volatile u16 *cp = (volatile u16 *)0xCC000000; return cp[25] << 16 | cp[24]; }
static void fifo_wait(void) { if (fifo_fill() < 150 * 1024) return; u64 t = PPCGetTickCount(); while (fifo_fill() >= 100 * 1024) for (int i = 0; i < 500; i++) asm volatile("nop"); s_gwait += PPCGetTickCount() - t; }
// The GPU counts 65536 texels either way and then starts over. A title that shrinks a picture to nothing (the circle that closes
// over a scene) gets there.
static float s_uvm = 58; static inline float uvin(float f) { return f < s_uvm ? f > -s_uvm ? f : -s_uvm : s_uvm; }
static inline void emit(PVtx *v) {
    if (s_gdiv) { float iw = 1 / v->p[3]; wgPipe->F32 = v->p[0] * iw; wgPipe->F32 = v->p[1] * iw; wgPipe->F32 = v->p[2] * iw + s_gz; wgPipe->U32 = v->cm; wgPipe->U32 = v->ca; wgPipe->F32 = uvin(v->u); wgPipe->F32 = uvin(v->v); if (s_pick2) { wgPipe->F32 = uvin(v->u2); wgPipe->F32 = uvin(v->v2); } return; }
    if (!s_gorth && fabsf(v->p[3] * s_ga + s_gb - v->p[2]) > 1e-3f * fabsf(v->p[3])) s_gbad++; wgPipe->F32 = v->p[0]; wgPipe->F32 = v->p[1]; wgPipe->F32 = s_gorth ? v->p[2] : -v->p[3]; wgPipe->U32 = v->cm; wgPipe->U32 = v->ca; wgPipe->F32 = uvin(v->u); wgPipe->F32 = uvin(v->v); if (s_pick2) { wgPipe->F32 = uvin(v->u2); wgPipe->F32 = uvin(v->v2); } }
static int s_layer = -1; static bool s_begin;                  // fonts: many sheets in one texture, GX gets those in use
static u32 gt_key(const Tex *t, u32 sel, u32 layer) {           // odd sizes that repeat need another form
    const Surf *f = &L.tex[1][t->unit]; u32 sm = L.smp[1][t->su][0]; return layer | sel << 8 | (((f->w & (f->w - 1) && (sm & 7) < 2) || (f->h & (f->h - 1) && (sm >> 3 & 7) < 2)) && f->dim == 1 ? GZ_POT : 0);
}
static void gt_load(const GTex *gt, const Tex *tx, u8 map) {
    static const u8 wm[8] = { GX_REPEAT, GX_MIRROR, GX_CLAMP, GX_MIRROR, GX_CLAMP, GX_MIRROR, GX_CLAMP, GX_MIRROR }; u32 sm = L.smp[1][tx->su][0]; GXTexObj o; bool px = !(gt->gw & (gt->gw - 1)), py = !(gt->gh & (gt->gh - 1)), mip = gt->mips > 1;
    GX_InitTexObj(&o, gt->gx, gt->gw, gt->gh, gt->fmt, px ? wm[sm & 7] : GX_CLAMP, py ? wm[sm >> 3 & 7] : GX_CLAMP, mip); GX_InitTexObjLOD(&o, mip ? GX_LIN_MIP_LIN : GX_LINEAR, GX_LINEAR, 0, mip ? gt->mips - 1 : 0, 0, GX_FALSE, mip, GX_ANISO_1); GX_LoadTexObj(&o, map); s_begin = true;
}
static void gtri(const PVtx *a, const PVtx *b, const PVtx *c) {
#ifdef FTRACE
    if (s_trace) for (int i = 0; i < 3; i++) { const PVtx *v = i ? i == 1 ? b : c : a; TRACE("   v%d p %.3f %.3f %.3f %.3f par %.3f %.3f %.3f %.3f / %.3f %.3f %.3f %.3f\n", i, v->p[0], v->p[1], v->p[2], v->p[3], v->par[0][0], v->par[0][1], v->par[0][2], v->par[0][3], v->par[1][0], v->par[1][1], v->par[1][2], v->par[1][3]); }
#endif
    VN(0);
    float aw = a->p[3], bw = b->p[3], cw = c->p[3];
    for (int k = 0; k < 2; k++) if ((a->p[k] > aw && b->p[k] > bw && c->p[k] > cw) || (a->p[k] < -aw && b->p[k] < -bw && c->p[k] < -cw)) { VN(1); return; }
    if ((a->p[2] > aw && b->p[2] > bw && c->p[2] > cw) || (a->p[2] < -aw && b->p[2] < -bw && c->p[2] < -cw)) return;
    if (aw > EPS && bw > EPS && cw > EPS) {
        const SV *p = &a->s, *q = &b->s, *r = &c->s; float ar = (q->x - p->x) * (r->y - p->y) - (r->x - p->x) * (q->y - p->y); if (!(fabsf(ar) > 1e-6f)) return;
        bool ccw = ar < 0, front = (L.poly >> 2 & 1) ? !ccw : ccw; if (front ? L.poly & 1 : L.poly & 2) { VN(2); return; }
        float x0 = fminf(p->x, fminf(q->x, r->x)), x1 = fmaxf(p->x, fmaxf(q->x, r->x)), y0 = fminf(p->y, fminf(q->y, r->y)), y1 = fmaxf(p->y, fmaxf(q->y, r->y));
        if (x0 >= s_x1 || y0 >= s_y1 || x1 <= s_x0 || y1 <= s_y0) return; if (x0 > -9999 && x1 < 9999 && y0 > -9999 && y1 < 9999 && (ifloor(x0 - .65f) == ifloor(x1 - .45f) || ifloor(y0 - .65f) == ifloor(y1 - .45f))) { VN(3); return; }       // between the pixels
    }
    else if (s_gdiv) return;
    TIMED(2, light((PVtx *)a); light((PVtx *)b); light((PVtx *)c)); if (!(++s_gtris & 127)) fifo_wait();
#ifdef FTRACE
    if (s_trace) TRACE("   cm %08x ca %08x uv %.3f %.3f\n", (unsigned)a->cm, (unsigned)a->ca, a->u, a->v);
#endif
    if (a->layer != s_layer) { GTex *t = gt_get(s_pick->unit, a->layer); if (!t) return; s_layer = a->layer; gt_load(t, s_pick, GX_TEXMAP0); }
    if (s_begin) { GX_Begin(GX_TRIANGLES, GX_VTXFMT6, 3); s_begin = false; } else { wgPipe->U8 = GX_TRIANGLES | GX_VTXFMT6; wgPipe->U16 = 3; } emit((PVtx *)a); emit((PVtx *)b); emit((PVtx *)c);
}
// Which texture is the picture, and which only light? The one whose black and white
// make the biggest difference, weighted by how much it varies.
static void stats(Tx *x, float *lo, float *hi) {                 // the range most of the texture lies in
    const Lv *l = &x->l[x->nlev > 2 ? 2 : x->nlev - 1]; float m[4] = { 0 }, q[4] = { 0 }, f[6]; f[4] = 0; f[5] = 1; for (int i = 0; i < 64; i++) { fetch(x, l, l->w * ((i & 7) * 2 + 1) / 16, l->h * ((i >> 3) * 2 + 1) / 16, 0, f); f[4] = 0; f[5] = 1; for (int k = 0; k < 4; k++) { float v = f[x->m[k]]; m[k] += v / 64; q[k] += v * v / 64; } }
    for (int k = 0; k < 4; k++) { float d = q[k] - m[k] * m[k]; d = d > 0 ? sqrtf(d) : 0; if (d < .06f) d = .06f; lo[k] = m[k] - d; hi[k] = m[k] + d; if (lo[k] < 0) { lo[k] = 0; if (hi[k] < .12f) hi[k] = .12f; } if (hi[k] > 1) { hi[k] = 1; if (lo[k] > .88f) lo[k] = .88f; } }
}
static float vary(Tex *t) { Tx *x = &s_tx[1][t->unit]; const Lv *l = &x->l[x->nlev > 2 ? 2 : x->nlev - 1]; float lo[4] = { 9, 9, 9, 9 }, hi[4] = { -9, -9, -9, -9 }, s = 0, f[4]; for (int i = 0; i < 16; i++) { fetch(x, l, l->w * ((i & 3) * 2 + 1) / 8, l->h * ((i >> 2) * 2 + 1) / 8, 0, f); for (int k = 0; k < 4; k++) { lo[k] = fminf(lo[k], f[k]); hi[k] = fmaxf(hi[k], f[k]); } } for (int k = 0; k < 4; k++) s += hi[k] - lo[k]; return s + .05f; }
static bool deep(const Surf *s) { return s->img && (s->img == s_edb || s->img == L.db.img); }
static bool s_sure;                                             // not while everything is faded out
static bool choose_z(const PVtx *v[3]) {                           // false: a pass over the depth picture, which is not to be had
    s_flatby = s_psh->p.flat = NULL; s_pick2 = NULL; s_psh->p.pick2 = NULL; Tex *best = NULL, *first = NULL; float bs = 0; bool cut = false; int n = 0; float b0[4];
    for (int i = 0; i < s_psh->ncf; i++) if (s_psh->cf[i].type == C_TEX) for (u32 k = 0; k < s_psh->cf[i].n; k++) {
        Tex *t = &s_psh->cf[i].t[k]; Surf *f = &L.tex[1][t->unit]; if (deep(f) && L.db.img && big_ok(&L.cb[0]) && f->w >= 960) return false; if (!t->simple || !f->img || (f->dim != 1 && f->dim != 5)) continue;
        Tx *x = &s_tx[1][t->unit]; if (!x->ok) tx_bind(1, t->unit); if (x->kind == K_TZ || x->kind == K_TW) continue; n++; if (!first) first = t;
        float s = 0, a[4], b[4]; bool c = false; s_pick = t; for (int j = 0; j < 3; j++) { corner(v[j], k_white, a); bool k1 = s_kill; corner(v[j], k_black, b); if (!k1 && s_kill) c = true; for (int q = 0; q < 4; q++) s += fabsf(a[q] - b[q]) * (q == 3 ? .5f : 1); if (c) s += 1; }
        if (s > 0) s *= vary(t); if (s > bs) { bs = s; best = t; cut = c; }
    }
    s_sure = bs > .05f; if (!best) best = first; s_pick = best; s_psh->p.pick = best; s_psh->p.cut = cut; s_psh->p.pure = best && bs > .05f; if (best) for (int j = 0; j < 3; j++) { corner(v[j], k_black, b0); for (int q = 0; q < 4; q++) if (b0[q] > .012f) s_psh->p.pure = false; }
    s_psh->p.one = 0; if (best && !cut) { Tx *x = &s_tx[1][best->unit]; const Surf *f = &L.tex[1][best->unit]; if (f->dim == 1 && x->kind != K_ANY && !finds(f) && !big_find(f->img) && x->m[0] < 4 && x->m[1] >= 4 && x->m[2] >= 4) s_psh->p.one = 1; }    // red alone: the GPU takes it for all three
    s_psh->p.bent = s_psh->p.wide = false; if (best) { Tx *x = &s_tx[1][best->unit]; if (x->kind != K_ANY) { float lo[4], hi[4], w[4], a[4], b[4]; stats(x, lo, hi); for (int j = 0; j < 3; j++) { corner(v[j], k_white, w); corner(v[j], k_black, b0); corner(v[j], lo, a); corner(v[j], hi, b); for (int q = 0; q < 4; q++) if (fabsf(a[q] - b0[q] - (w[q] - b0[q]) * lo[q]) > .04f || fabsf(b[q] - b0[q] - (w[q] - b0[q]) * hi[q]) > .04f) s_psh->p.bent = true; else ; for (int q = 0; q < 3; q++) if (b[q] - a[q] > 2 * (hi[q] - lo[q])) s_psh->p.wide = true; } } }
    return true;
}
static bool choose(const PVtx *v[3]) { int o = Z(15); (void)o; s_trying = true; bool r_ = choose_z(v); s_trying = false; (void)Z(o); return r_; }
// The pair of textures and the formula that come closest to the shader, tried with real texels.
static u32 s_two[2];
#define NH 4
static void choose_two_z(const PVtx *v[NH], bool alpha) {
    Sh *q = s_psh; q->p.pick2 = NULL; q->p.sel = q->p.sel2 = 0; Tex *c[5]; float sc[5]; int n = 0; Tex *one = q->p.pick; if (!one || L.tex[1][one->unit].dim != 1 || finds(&L.tex[1][one->unit]) || big_find(L.tex[1][one->unit].img)) return;
    for (int i = 0; i < q->ncf; i++) if (q->cf[i].type == C_TEX) for (u32 k = 0; k < q->cf[i].n; k++) {
        Tex *t = &q->cf[i].t[k]; Surf *f = &L.tex[1][t->unit]; if (!t->simple || !f->img || f->dim != 1 || finds(f) || big_find(f->img)) continue; int j = 0; while (j < n && c[j]->unit != t->unit) j++; if (j < n) continue;
        Tx *x = &s_tx[1][t->unit]; if (!x->ok) tx_bind(1, t->unit); if (x->kind == K_TZ || x->kind == K_TW) continue;
        float s = 0, a[4], b[4]; s_pick = t; s_pick2 = NULL; for (j = 0; j < NH; j++) { corner(v[j], k_white, a); corner(v[j], k_black, b); for (int z = 0; z < 4; z++) s += fabsf(a[z] - b[z]) * (z == 3 ? alpha : 1); } s *= vary(t); if (t == one) s = 99; if (s < .02f) continue;
        if (n == 5) { int w = 0; for (j = 1; j < 5; j++) if (sc[j] < sc[w]) w = j; if (sc[w] >= s) continue; c[w] = t; sc[w] = s; } else { c[n] = t; sc[n++] = s; }
    }
    if (n < 2) return;
    #define ND 5
    #define PA(a, b, d) (a < b ? d : (d + h) % ND)            // the same pairs of texels whichever comes first
    static float tx[5][ND][4], lo[5][4], hi[5][4]; u8 sel[5]; u32 rnd = 7;
    for (int i = 0; i < n; i++) {
        Tx *x = &s_tx[1][c[i]->unit]; const Lv *l = &x->l[x->nlev > 1 ? 1 : 0]; float f[6]; for (int d = 0; d < ND; d++) { rnd = rnd * 1664525 + 1013904223; fetch(x, l, (rnd >> 8 & 0xfff) * l->w >> 12, (rnd >> 20) * l->h >> 12, 0, f); f[4] = 0; f[5] = 1; for (int k = 0; k < 4; k++) tx[i][d][k] = f[x->m[k]]; }
        stats(x, lo[i], hi[i]); sel[i] = 0; s_pick = c[i]; s_pick2 = NULL; float in[4] = { 0 }, same = 0, all = 0;      // is one of its channels all that counts?
        for (int k = 0; k < 4; k++) for (int h = 0; h < NH; h++) { float p[4], a[4], b[4]; memcpy(p, lo[i], 16); corner(v[h], p, a); p[k] = hi[i][k]; corner(v[h], p, b); for (int z = 0; z < 3; z++) { float e = fabsf(a[z] - b[z]); in[k] += e; all += e; if (z == k) same += e; } if (alpha) { float e = fabsf(a[3] - b[3]); in[k] += e; all += e; if (k == 3) same += e; } }
        if (same < .7f * all) for (int k = 0; k < 4; k++) if (in[k] > .85f * all) sel[i] = k + 1;
    }
    float best = 0, g1 = 0, be = 0; int ba = 0, bb = 0, bm = 0, bam = 0;
    for (int i = 0; i < n; i++) for (int j = 0; j < n; j++) if (i != j) {       // i is T1, j is T2
        float gone = 0, err[16] = { 0 }, ea[16][3] = { { 0 } }, tr[ND][4], x[4], y[4]; s_pick = c[i]; s_pick2 = c[j];
        for (int h = 0; h < NH; h++) {
            for (int d = 0; d < ND; d++) run2(v[h], tx[i][PA(i, j, d)], tx[j][PA(j, i, d)], tr[d]);
            for (int d = 0; d < ND; d++) for (int k = 0; k < (alpha ? 4 : 3); k++) gone += fabsf(tr[d][k] - tr[(d + 1) % ND][k]);
            for (int m = 0; m < 14; m++) { int mm = m & 7; if (mm == 1 || mm > 5) continue; probes(m & 8, lo[i], hi[i], sel[i], lo[j], hi[j], sel[j]);
                two(v[h], mm, x, y); for (int k = 0; k < (alpha ? 4 : 3); k++) { int c1 = sel[i] ? sel[i] - 1 : k, c2 = sel[j] ? sel[j] - 1 : k; for (int am = 7; am < (k == 3 ? 11 : 8); am++) { float a, b; int um = am == 7 ? mm : am; solve(um, x, y, k, c1, c2, &a, &b); for (int d = 0; d < ND; d++) { float e = fabsf(tmix(um, a, b, tx[i][PA(i, j, d)][c1], tx[j][PA(j, i, d)][c2]) - tr[d][k]); if (k < 3) err[m] += e; else if (am == 7) ea[m][0] += e; else if (am == 8) ea[m][1] += e; else if (am == 9) ea[m][2] += e; } } } }
        }
        for (int m = 0; m < 14; m++) { int mm = m & 7; if (mm == 1 || mm > 5) continue; int am = 0; float e = err[m]; if (alpha) { for (int z = 1; z < 3; z++) if (ea[m][z] < ea[m][am]) am = z; e += ea[m][am]; } e *= 2; if (gone - e > best + .01f) { best = gone - e; be = e; ba = i; bb = j; bm = m; bam = am ? am + 7 : mm; } }
    }
    { int i = 0; while (c[i] != one) i++; s_pick = one; s_pick2 = NULL; for (int h = 0; h < NH; h++) { float tr[ND][4]; for (int d = 0; d < ND; d++) corner(v[h], tx[i][d], tr[d]); for (int d = 0; d < ND; d++) for (int k = 0; k < (alpha ? 4 : 3); k++) g1 += fabsf(tr[d][k] - tr[(d + 1) % ND][k]); } }
    if (q->p.cut && c[ba] != one) best = 0;
    bool yes = best > g1 && best > be;                            // the second one costs next to nothing s_two[yes]++;
#ifdef PROF
    SYS_Report("TWO %p: %d textures, one keeps %.2f, two %.2f (off by %.2f): unit %d ch %d %ux%u with %d ch %d %ux%u mode %d alpha %d %s\n", L.ps.prog, n, g1, best, be, c[ba]->unit, sel[ba], L.tex[1][c[ba]->unit].w, L.tex[1][c[ba]->unit].h, c[bb]->unit, sel[bb], L.tex[1][c[bb]->unit].w, L.tex[1][c[bb]->unit].h, bm, bam, yes ? "yes" : "no");
#endif
    if (yes) { q->p.pick = c[ba]; q->p.pick2 = c[bb]; q->p.mode = bm; q->p.amode = q->p.cut ? 9 : alpha ? bam : 8; q->p.sel = sel[ba]; q->p.sel2 = sel[bb]; }
}
static void choose_two(const PVtx *v[NH], bool alpha) { int o = Z(15); (void)o; s_trying = true; choose_two_z(v, alpha); s_trying = false; (void)Z(o); }
// Answers are kept per shader and set of textures: many surfaces share a shader.
typedef struct { const void *prog; u32 key, at; Choice p; float err; u32 used; u8 wait, tries; } Pick;           // err: how far off it was when new
static Pick s_pk[256], *s_pkc;
#ifdef PROF
static u32 s_pkn[4];
#define PKN(i) s_pkn[i]++
#else
#define PKN(i) (void)0
#endif
static Pick *pick_get(bool bl) {
    static u32 gen; if (gen != s_shgen) { memset(s_pk, 0, sizeof s_pk); gen = s_shgen; }
    u32 h = (u32)L.ps.prog ^ bl; for (int i = 0; i < s_psh->ncf; i++) if (s_psh->cf[i].type == C_TEX) for (u32 k = 0; k < s_psh->cf[i].n; k++) h = (h << 7 | h >> 25) * 31 + (u32)L.tex[1][s_psh->cf[i].t[k].unit].img;
    Pick *w = &s_pk[(h ^ h >> 9 ^ h >> 18) & 252], *q = w; for (int i = 0; i < 4; i++) { if (w[i].prog == L.ps.prog && w[i].key == h) { w[i].used = s_frame; if (!w[i].at) PKN(2); return &w[i]; } if (s_frame - w[i].used > s_frame - q->used || (!w[i].prog && q->prog)) q = &w[i]; }
    PKN(q->prog ? 1 : 0); *q = (Pick){ .prog = L.ps.prog, .key = h, .used = s_frame }; return q;
}
// A shader's constants move on: what fitted when it was chosen (say, while a glow was off) may not
// fit now. Every few draws a choice is held against the shader, and made again if it slipped.
static u32 s_again;
static bool audit_z(const PVtx *c, bool bl) {
    Pick *k = s_pkc; if (!k || !k->at || !s_pick || s_gcut || s_gfa || L.tex[1][s_pick->unit].dim != 1 || k->tries > 30) return false;
    if (k->wait) { k->wait--; return false; } float e = 0; k->wait = 13 + k->tries * 5;
    for (int n = 0; n < 2; n++) {
        PVtx v = c[0]; v.lit = false; v.s.par = (const float (*)[4])v.par; if (!n) for (u32 j = 0; j < s_npar; j++) for (int q = 0; q < 4; q++) v.par[j][q] = (c[0].par[j][q] + c[1].par[j][q] + c[2].par[j][q]) / 3;
        float t1[4], t2[4] = { 0 }, r[4]; light_(&v); Tex *p1 = s_pick, *p2 = s_pick2; tsample(p1, v.u, v.v, t1); if (p2) tsample(p2, v.u2, v.v2, t2);
        s_pick = s_pick2 = NULL; corner(&v, k_white, r); s_pick = p1; s_pick2 = p2; float w = bl ? r[3] < 1 ? r[3] : 1 : 1; int s1 = p2 ? s_psh->p.sel : s_psh->p.one, s2 = s_psh->p.sel2;
        for (int q = 0; q < (bl ? 4 : 3); q++) {
            float f = (q < 3 && !p2 && s_psh->p.bent && !s_gtx->aonly && s_psh->p.wide ? 4 : 2) / 255.f, a = (v.cm >> (24 - 8 * q) & 255) * f, b = (v.ca >> (24 - 8 * q) & 255) * f, x = t1[s1 ? s1 - 1 : q];
            float m = p2 ? tmix(q == 3 ? s_psh->p.amode : s_psh->p.mode & 7, a, b, x, t2[s2 ? s2 - 1 : q]) : a * x + b, h = r[q] > 1 ? 1 : r[q]; if (m > 1) m = 1; e += fabsf(m - h) * (q < 3 ? w : 1);
        }
    }
    if (k->err < 0) { k->err = e; return false; } if (e < k->err + .4f) return false;
#ifdef PROF
    if (s_again < 200) SYS_Report("AGAIN ps %08x: off by %.2f, was %.2f; try %d\n", (unsigned)L.ps.prog, e, k->err, k->tries);
#endif
    k->at = 0; k->tries++; s_again++; return true;
}
static bool audit(const PVtx *c, bool bl) { int o = Z(15); (void)o; bool r_ = audit_z(c, bl); (void)Z(o); return r_; }
static const u8 k_cmp[8] = { GX_NEVER, GX_LESS, GX_EQUAL, GX_LEQUAL, GX_GREATER, GX_NEQUAL, GX_GEQUAL, GX_ALWAYS };
static u8 k_fac(u32 m, bool src) { switch (m) { case 0: case 7: return GX_BL_ZERO; case 4: case 19: return GX_BL_SRCALPHA; case 5: case 20: return GX_BL_INVSRCALPHA; case 2: return src ? GX_BL_ONE : GX_BL_SRCCLR; case 3: return src ? GX_BL_ZERO : GX_BL_INVSRCCLR; case 8: return src ? GX_BL_DSTCLR : GX_BL_ONE; case 9: return src ? GX_BL_INVDSTCLR : GX_BL_ZERO; default: return GX_BL_ONE; } }
// ---- things that stay what they are -------------------------------------------------
// Most of a scene is the same corners in every picture, seen through another matrix. Such a draw is
// kept the way the GPU likes it: corners with their colours, and a display list. From then on the
// CPU finds the matrix (lin_fit), looks at a few corners, and the GPU does the rest. Colours follow
// in turn, some corners a picture; all at once if those looked at have changed much.
typedef struct __attribute__((packed)) { u32 cm, ca; s16 p[3], t[4]; } RV;      // places in steps of the thing's size; the last two only with two textures
#define RST(two) ((two) ? 22 : 18)
typedef struct { const void *ix, *vs, *fs, *ps, *pos; u32 base, count, mode, nth, how, in, sum, nv, lo, used, seen, cur, dln, ext, psum; u8 *v, *dl; u16 *src; float bb[2][3], pk[3], to[4], tk[4]; u8 st, bad; bool wrote, soft, hot; u32 full; u8 *gid; float gs; u32 greg; u8 ng, gat, gkind; bool calm; } Rep;      // soft: a figure, its places are worked out anew in every picture
#define NREP 384
static Rep s_rp[NREP]; static u32 s_rkey[NREP]; static void *s_rheap; static bool s_rno; static u32 s_rpic, s_rbuild, s_rfresh, s_rst[6];      // st: drawn, off the screen, built, corners worked out, no room, triangles
typedef struct { u32 cm, ca; s16 t[4]; float p[3]; } SV_;                    // a soft one's corner
static bool in_gpu(const void *p) { return g_gpu.size && (u32)p - (u32)g_gpu.base < g_gpu.size; }
static void rep_free(void *p) { if (p) xheap_free(in_gpu(p) ? s_gheap : s_rheap, p); }
static void rep_drop(Rep *r) { rep_free(r->v); rep_free(r->dl); rep_free(r->src); rep_free(r->gid); r->v = r->dl = r->gid = NULL; r->src = NULL; r->ng = 0; }
static inline u32 rep_at(const Rep *r, u32 i) { return r->lo + (r->src ? r->src[i] : i); }        // corner i's place in the title's buffer
static bool rep_old(void) { Rep *o = NULL; for (int i = 0; i < NREP; i++) { Rep *r = &s_rp[i]; if (r->v && s_gpic - r->used > 2 && (!o || r->used < o->used)) o = r; } if (!o) return false; rep_drop(o); return true; }
static u32 s_rban;                                            // textures needed the room just now: keep off it for a while
static void *rep_room(u32 n) {                                   // our own, then what textures leave free, then in place of the oldest
    for (;;) { void *p = xheap_alloc(s_rheap, n, 32); if (p) return p; unsigned all; if (in_gpu(s_gheap) && s_gpic >= s_rban) { u32 used = xheap_used(s_gheap, &all); if (all - used > n + 200 * 1024 && (p = xheap_alloc(s_gheap, n, 32))) return p;
            GTex *o = NULL; for (int i = 0; i < NGT; i++) { GTex *t = &s_gt[i]; if (t->gx && t->used <= s_pic[1] && (!o || t->used < o->used)) o = t; } if (o) { gt_drop(o); continue; } }        // textures not seen in two pictures
        if (!rep_old()) return NULL; }
}
static bool rep_yield(void) { Rep *o = NULL; for (int i = 0; i < NREP; i++) { Rep *r = &s_rp[i]; if (r->v && r->used != s_gpic && (in_gpu(r->v) || in_gpu(r->dl)) && (!o || r->used < o->used)) o = r; } if (!o) return false; rep_drop(o); s_rban = s_gpic + 60; return true; }
// Where in memory anything lies that is kept, as one stretch: titles report every little thing they write, mostly elsewhere.
static u32 s_rlo, s_rhi; static bool s_rnew = true;
static bool rep_near(const u8 *p, u32 n) {
    if (s_rnew) { s_rnew = false; s_rlo = ~0u; s_rhi = 0; for (int i = 0; i < NREP; i++) { const Rep *r = &s_rp[i]; if (!r->v) continue; u32 a = (u32)r->pos, b = (u32)r->ix; if (a < s_rlo) s_rlo = a; if (a + r->ext + 1 > s_rhi) s_rhi = a + r->ext + 1; if (b) { if (b < s_rlo) s_rlo = b; if (b + r->count * 4 + 1 > s_rhi) s_rhi = b + r->count * 4 + 1; } } }
    return !p || ((u32)p < s_rhi && (n > s_rlo || (u32)p + n >= s_rlo));
}
static void rep_wrote(const u8 *p, u32 n) { if (!rep_near(p, n)) return; for (int i = 0; i < NREP; i++) { Rep *r = &s_rp[i]; if (r->v && (!p || (u32)((const u8 *)r->pos - p) < n || (u32)((const u8 *)r->ix - p) < n || (u32)(p - (const u8 *)r->pos) < r->ext || (u32)(p - (const u8 *)r->ix) < r->count * 4)) r->wrote = true; } }
// The bytes of every corner's place, as they lie in memory (a little more where a place is shorter than 16 bytes).
static u32 rep_bytes(const Rep *r) {
    const u32 st = s_at[s_lin.at].stride, size = s_at[s_lin.at].size, by = (u32)s_at[s_lin.at].p; u32 h = 7;
    for (u32 i = 0; i < r->nv; i++) { u32 o = rep_at(r, i) * st; const u32 *q = (const u32 *)((by + o) & ~3); u32 n = (by + o) & 3 ? 5 : 4; if (o + 16 > size) return 0; do h = (h << 5 | h >> 27) * 5 + *q++; while (--n); }
    return h | 1;
}
static u32 rep_sum(const Rep *r, u32 type, bool all) {
    u32 h = 7, step = all ? 1 : r->nv / 8 + 1; float q[3]; if (r->soft) { for (u32 i = 0; i < r->nv; i += r->nv / 16 + 1) { u32 o = rep_at(r, i) * s_at[0].stride, n = s_at[0].stride & ~3; if (o + n <= s_at[0].size) h = cmix(h, (const u8 *)((u32)(s_at[0].p + o) & ~3), n); } } else for (u32 i = 0; i < r->nv; i += step) if (lin_pos(rep_at(r, i), q)) h = cmix(h, q, 12);
    if (r->ix) { step = all ? 1 : r->count / 8 + 1; for (u32 i = 0; i < r->count; i += step) h = h * 31 + index_at(r->ix, type, i); } return h;
}
static inline void rep_pos(const Rep *r, const float *p, s16 *o) { for (int k = 0; k < 3; k++) o[k] = r->pk[k] > 0 ? (int)((p[k] - r->bb[0][k]) / r->pk[k] + .5f) - 32767 : 0; }
static inline bool rep_tex(const Rep *r, const float *t, s16 *o, int n) { for (int k = 0; k < n; k++) { float f = (t[k] - r->to[k]) / r->tk[k]; if (!(f > -32700 && f < 32700)) return false; o[k] = (int)(f + (f < 0 ? -.5f : .5f)); } return true; }
static bool rep_corner(Rep *r, u32 i) {                          // one corner's colours and texture places
    PVtx *v = (PVtx *)vertex(rep_at(r, i), 0); if (!s_lin.on) return false; light_(v); s_rst[3]++; RV *o = (RV *)(r->v + i * r->st); o->cm = v->cm; o->ca = v->ca; return rep_tex(r, &v->u, o->t, s_pick2 ? 4 : 2);
}
// Triangles in a row that share an edge become a strip.
static u8 *s_ro, *s_re; static bool s_rwide;
static bool s_rdry;                                            // only to see how long the list gets
static inline void rput(u32 i) { int n = s_pick2 ? 5 : 4; if (s_rdry) { s_ro += s_rwide ? n * 2 : n; return; } if (s_ro + 12 > s_re) { s_ro = s_re + 1; return; } if (s_rwide) for (; n--; s_ro += 2) *(u16 *)s_ro = i; else while (n--) *s_ro++ = i; }
static u8 *s_rhead; static u32 s_rn;
static void rhead(u8 kind) { if (s_ro + 3 > s_re) { s_ro = s_re + 1; return; } if (s_rdry) { s_ro += 3; s_rn = 0; return; } s_ro[0] = kind | GX_VTXFMT6; s_rhead = s_ro + 1; s_ro += 3; s_rn = 0; }
static void rclose(void) { if (s_rhead) { s_rhead[0] = s_rn >> 8; s_rhead[1] = s_rn; } s_rhead = NULL; }
static u16 *s_rmap;
static u32 rep_list(const Rep *r, u32 type) {
    #define RI(i) ({ u32 z_ = (r->ix ? index_at(r->ix, type, (i)) + r->base : (i) + r->base) - r->lo; s_rmap ? s_rmap[z_] : z_; })
    s_rhead = NULL;
    if (r->mode != 4) { u32 cut = type == 4 ? 0xffff : L.restart; bool on = false; for (u32 i = 0; i < r->count && s_ro <= s_re; i++) { if (r->ix && index_at(r->ix, type, i) == cut) { rclose(); on = false; continue; } if (!on) { rhead(r->mode == 5 ? GX_TRIANGLEFAN : GX_TRIANGLESTRIP); on = true; } rput(RI(i)); s_rn++; } rclose(); return 0; }
    // The triangle that goes on may be among the next few, unless the order counts (see-through things).
    u32 n = r->count / 3, k = 0, win = L.colorc >> 8 & 1 ? 1 : 48; bool loose = false; static u8 used_[8192]; if (n > 65536) { s_ro = s_re + 1; return 0; } memset(used_, 0, (n + 7) / 8);
    #define EH(x, y) (((x) * 37 ^ (y) * 5) & 1023)
    #define USED(i) (used_[(i) >> 3] >> ((i) & 7) & 1)
    #define TAKE_(i) (used_[(i) >> 3] |= 1 << ((i) & 7))
    // Each triangle's corners once, and for every edge the triangles that have it, first to last: no search.
    u16 *tc = NULL, *tn = NULL, *th = NULL; if (n < 21000 && n > 2) { tc = xheap_alloc(s_rheap, n * 12 + 2048, 32); if (tc) { tn = tc + n * 3; th = tn + n * 3; memset(th, 255, 2048); for (u32 i = 0; i < n * 3; i++) tc[i] = RI(i); for (int i = n * 3 - 1; i >= 0; i--) { u32 o_ = i % 3, h_ = EH(tc[i], tc[o_ == 2 ? i - 2 : i + 1]); tn[i] = th[h_]; th[h_] = i; } } }
    #define RT(i) (tc ? tc[i] : RI(i))
    #define NEXT(x, y) ({ int q_ = -1; u32 x_ = (x), y_ = (y); if (tc) { u16 *l_ = &th[EH(x_, y_)]; while (*l_ != 0xffff && *l_ / 3 < k) *l_ = tn[*l_]; for (u32 i_ = *l_; i_ != 0xffff && i_ / 3 <= k + win; i_ = tn[i_]) { u32 o_ = i_ % 3, b_ = i_ - o_; if (tc[i_] == x_ && tc[b_ + (o_ + 1) % 3] == y_ && !USED(b_ / 3)) { q_ = b_ / 3; d = tc[b_ + (o_ + 2) % 3]; break; } } } \
        else for (u32 i_ = k; i_ < n && i_ <= k + win && q_ < 0; i_++) if (!USED(i_)) { u32 e_[3] = { RI(i_ * 3), RI(i_ * 3 + 1), RI(i_ * 3 + 2) }; for (int j_ = 0; j_ < 3; j_++) if (e_[j_] == x_ && e_[(j_ + 1) % 3] == y_) { q_ = i_; d = e_[(j_ + 2) % 3]; } } q_; })
    for (; k < n && s_ro <= s_re; k++) {
        if (USED(k)) continue; TAKE_(k); u32 t[3] = { RT(k * 3), RT(k * 3 + 1), RT(k * 3 + 2) }; int turn = -1; u32 d = 0;
        for (int j = 0; j < 3 && turn < 0; j++) if (NEXT(t[(j + 2) % 3], t[(j + 1) % 3]) >= 0) turn = j;
        if (turn < 0) { if (!loose || s_rn > 60000) { rclose(); rhead(GX_TRIANGLES); loose = true; } for (int j = 0; j < 3; j++) rput(t[j]); s_rn += 3; continue; }
        rclose(); rhead(GX_TRIANGLESTRIP); loose = false; u32 a = t[(turn + 1) % 3], b = t[(turn + 2) % 3]; rput(t[turn]); rput(a); rput(b); s_rn = 3; bool odd = true; int q;
        while (s_ro <= s_re && s_rn < 60000 && (q = odd ? NEXT(b, a) : NEXT(a, b)) >= 0) { TAKE_(q); rput(d); s_rn++; a = b; b = d; odd = !odd; while (win == 1 && k + 1 < n && USED(k + 1)) k++; }
    }
    rep_free(tc); rclose(); return 0;
}
#ifdef PROF
#define WHYBAD(i) do { static u32 told_; if (told_++ < 60) SYS_Report("BAD %d: ps %08x vs %08x n%u nv %u\n", i, (unsigned)r->ps, (unsigned)r->vs, (unsigned)r->count, (unsigned)r->nv); } while (0)
#else
#define WHYBAD(i) (void)0
#endif
static bool rep_build_z(Rep *r, u32 type) {
    u32 lo = ~0u, hi = 0, cut = type == 4 ? 0xffff : L.restart; if (r->ix) { for (u32 i = 0; i < r->count; i++) { u32 q = index_at(r->ix, type, i); if (r->mode == 6 && q == cut) continue; if (q < lo) lo = q; if (q > hi) hi = q; } } else { lo = 0; hi = r->count - 1; }
    if (hi < lo || hi - lo >= 65535) { WHYBAD(1); r->bad = 255; return false; } r->lo = lo + r->base; r->nv = hi - lo + 1; if (s_rbuild < 1000) return false;
    // Only a part of a big buffer: just the corners in use, and where they are.
    s_rmap = NULL; if (r->ix) { static u8 on[8192]; memset(on, 0, sizeof on); u32 n = 0; for (u32 i = 0; i < r->count; i++) { u32 q = index_at(r->ix, type, i); if (r->mode == 6 && q == cut) continue; q -= lo; if (!(on[q >> 3] >> (q & 7) & 1)) { on[q >> 3] |= 1 << (q & 7); n++; } }
        if (n < r->nv - r->nv / 8) { if (!(s_rmap = rep_room(r->nv * 2)) || !(r->src = rep_room(n * 2))) { rep_free(s_rmap); s_rmap = NULL; s_rst[4]++; WHYBAD(8); r->bad = 25; return false; } u32 k = 0; for (u32 q = 0; q < r->nv; q++) if (on[q >> 3] >> (q & 7) & 1) { s_rmap[q] = k; r->src[k++] = q; } r->nv = n; } }
    if (r->nv > s_rbuild && s_rbuild < 6000) { rep_free(s_rmap); s_rmap = NULL; rep_drop(r); return false; } r->st = r->soft ? sizeof(SV_) : RST(s_pick2); s_rwide = r->nv > 256;
    if (!(r->v = rep_room(r->nv * r->st))) { rep_free(s_rmap); s_rmap = NULL; s_rst[4]++; WHYBAD(8); rep_drop(r); r->bad = 25; return false; } u32 most = r->count * (s_pick2 ? 5 : 4) * (s_rwide ? 2 : 1) + 1024; { u32 all = most; if (most > 30000) { s_rdry = true; s_ro = (u8 *)4096; s_re = (u8 *)0x70000000; rep_list(r, type); s_rdry = false; u32 n = (u32)s_ro - 4096 + 128; if (n < most) most = n; } again: if (!(r->dl = rep_room(most))) { rep_free(s_rmap); s_rmap = NULL; s_rst[4]++; WHYBAD(8); rep_drop(r); r->bad = 25; return false; }
    s_ro = r->dl; s_re = r->dl + most - 32; rep_list(r, type); if (s_ro > s_re && most < all) { rep_free(r->dl); r->dl = NULL; most = all; goto again; } } rep_free(s_rmap); s_rmap = NULL; if (s_ro > s_re) { WHYBAD(2); r->bad += 60; rep_drop(r); return false; } while ((u32)s_ro & 31) *s_ro++ = 0; r->dln = s_ro - r->dl;
    { void *p = xheap_alloc(s_rheap, r->dln, 32); if (p) { memcpy(p, r->dl, r->dln); rep_free(r->dl); r->dl = p; } } DCFlushRange(r->dl, r->dln);
    if (!r->soft) {
    for (int k = 0; k < 3; k++) { r->bb[0][k] = 1e30f; r->bb[1][k] = -1e30f; }
    for (u32 i = 0; i < r->nv; i++) { float q[3]; if (!lin_pos(rep_at(r, i), q)) goto no; for (int k = 0; k < 3; k++) { if (q[k] < r->bb[0][k]) r->bb[0][k] = q[k]; if (q[k] > r->bb[1][k]) r->bb[1][k] = q[k]; } }
    for (int k = 0; k < 3; k++) r->pk[k] = (r->bb[1][k] - r->bb[0][k]) / 65534; }
    { int nt = s_pick2 ? 4 : 2; float lo[4] = { 1e30f, 1e30f, 1e30f, 1e30f }, hi[4] = { -1e30f, -1e30f, -1e30f, -1e30f }, *t = rep_room(r->nv * nt * 4); if (!t) { s_rst[4]++; WHYBAD(8); rep_drop(r); r->bad = 25; return false; }
      for (u32 i = 0; i < r->nv; i++) { RV *o = (RV *)(r->v + i * r->st); float q[3]; const PVtx *v = vertex(rep_at(r, i), 0); if (!s_lin.on && !r->soft) { rep_free(t); goto no; } light_((PVtx *)v); s_rst[3]++; if (!r->soft) { lin_pos(rep_at(r, i), q); rep_pos(r, q, o->p); } o->cm = v->cm; o->ca = v->ca; for (int k = 0; k < nt; k++) { float f = (&v->u)[k]; if (!(f > -1e6f && f < 1e6f)) f = 0; t[i * nt + k] = f; if (f < lo[k]) lo[k] = f; if (f > hi[k]) hi[k] = f; } }
      for (int k = 0; k < nt; k++) { r->to[k] = (lo[k] + hi[k]) / 2; r->tk[k] = ((hi[k] - lo[k]) * 1.5f + 1) / 65400; } for (u32 i = 0; i < r->nv; i++) rep_tex(r, &t[i * nt], r->soft ? ((SV_ *)(r->v + i * r->st))->t : ((RV *)(r->v + i * r->st))->t, nt); rep_free(t); }
#ifdef PROF
    SYS_Report("KEEP ps %08x mode %u n%u: %u corners, list %u, %u KB\n", (unsigned)r->ps, (unsigned)r->mode, (unsigned)r->count, (unsigned)r->nv, (unsigned)r->dln, (unsigned)(r->nv * r->st + r->dln) >> 10);
#endif
    DCFlushRange(r->v, r->nv * r->st); GX_InvVtxCache(); s_rbuild = s_rbuild > r->nv ? s_rbuild - r->nv : 0; r->sum = rep_sum(r, type, false); r->in = s_cin; r->cur = 0; r->psum = 0; r->wrote = false; r->ext = s_at[r->soft ? 0 : s_lin.at].size; s_rnew = true; s_rst[2]++; return true;
    no: WHYBAD(3); r->bad = 60; rep_drop(r); return false;
}
// Corners of a figure that hang on the same bones in the same way share one matrix. Who belongs together is found once: whatever the
// shader reads for the place, but for the corner's own place, is the same. In each picture four runs for each such group give its
// matrix, as in lin_try, and its corners only go through that. Groups of a few corners are not worth it and go the old way.
#define NGRP 96
static float s_gm[NGRP][4][4] __attribute__((aligned(32)));      // by column
static void grp_mat(const Rep *r, int g) {
    u32 idx = rep_at(r, ((u16 *)(r->gid + ((r->nv + 1) & ~1)))[g]); const float S = r->gs, k = 1 / S; float (*m)[4] = s_gm[g];
    for (int c = 0; c < 4; c++) { float v[3]; for (int i = 0; i < 3; i++) v[i] = i == c ? S : 0; where(idx, r->gat, v); for (int i = 0; i < 4; i++) m[c][i] = s_poso[i].f; }
    for (int c = 0; c < 3; c++) for (int i = 0; i < 4; i++) m[c][i] = (m[c][i] - m[3][i]) * k;
}
static inline void grp_pos(const float (*m)[4], const float *p, float *o) {
    asm volatile("psq_l 0,0(%1),0,0; lfs 1,8(%1); psq_l 2,48(%0),0,0; psq_l 3,56(%0),0,0; psq_l 4,0(%0),0,0; psq_l 5,8(%0),0,0; psq_l 6,16(%0),0,0; psq_l 7,24(%0),0,0;"
        "ps_madds0 2,4,0,2; ps_madds0 3,5,0,3; psq_l 4,32(%0),0,0; psq_l 5,40(%0),0,0; ps_madds1 2,6,0,2; ps_madds1 3,7,0,3; ps_madds0 2,4,1,2; ps_madds0 3,5,1,3; psq_st 2,0(%2),0,0; psq_st 3,8(%2),0,0"
        : : "b"(m), "b"(p), "b"(o) : "memory", "fr0", "fr1", "fr2", "fr3", "fr4", "fr5", "fr6", "fr7");
}
static bool grp_near(const float *a, const float *b) { float e = 5e-4f * fabsf(b[3]) + 1e-3f; for (int c = 0; c < 4; c++) if (!(fabsf(a[c] - b[c]) <= e)) return false; return true; }
static void grp_find(Rep *r) {
    Sh *s = s_vsh; r->ng = 0; if (!s->pos || s->preg & 1 || r->nv < 48) return; const u32 T = 1024; struct Gt { u32 key; u16 n, id; } *tb = rep_room(T * 8 + r->nv * 8); if (!tb) return; u32 *key = (u32 *)(tb + T), *bk = key + r->nv, best = 0, bn = 0; int ba = -1; s_lin.at = 0;
    for (u32 a = 0; a < s_nat; a++) {                            // which input is the place? The one that leaves the largest groups
        if (s_at[a].n < 3 || s_at[a].gpr > 31 || !(s->preg >> s_at[a].gpr & 1) || s_at[a].src[0] || s_at[a].src[1] != 1 || s_at[a].src[2] != 2 || !s_at[a].p || s_at[a].a->type || (s_at[a].kind != A_F32 && s_at[a].kind != A_HALF)) continue;
        memset(tb, 0, T * 8); u32 used_ = 0, reg = s->preg & ~(1u << s_at[a].gpr), got = 0, ng = 0;
        for (u32 i = 0; i < r->nv; i++) {
            s_areg = s->preg; attrs(rep_at(r, i), 0); s_areg = ~0u; u32 h = 7 + s_R[0][s_at[a].gpr][3].u; for (u32 q = reg; q; q &= q - 1) h = cmix(h, s_R[0][__builtin_ctz(q)], 16); if (!h) h = 1; key[i] = h;
            u32 x = h ^ h >> 11; x &= T - 1; while (tb[x].key && tb[x].key != h) x = (x + 1) & (T - 1); if (!tb[x].key) { if (used_ > T * 3 / 4) continue; used_++; tb[x].key = h; } tb[x].n++; }
        for (u32 x = 0; x < T; x++) if (tb[x].n >= 7 && ng < NGRP) { got += tb[x].n - 4; ng++; }
        if (got > best) { best = got; bn = ng; ba = a; memcpy(bk, key, r->nv * 4); }
    }
#ifdef PROF
    SYS_Report("GROUPS ps %08x nv %u: %u groups, %u runs saved, place is input %d of %u (regs %x)\n", (unsigned)r->ps, (unsigned)r->nv, (unsigned)bn, (unsigned)best, ba, (unsigned)s_nat, (unsigned)s->preg);
#endif
    if (ba < 0 || best < r->nv / 4 || !(r->gid = rep_room(((r->nv + 1) & ~1) + NGRP * 2))) { rep_free(tb); return; }
    memset(tb, 0, T * 8); u32 used_ = 0, ng = 0; u16 *first = (u16 *)(r->gid + ((r->nv + 1) & ~1)); float S = 1e-3f, p[3]; s_lin.at = ba;
    for (int pass = 0; pass < 2; pass++) for (u32 i = 0; i < r->nv; i++) {
        u32 h = bk[i], x = (h ^ h >> 11) & (T - 1); while (tb[x].key && tb[x].key != h) x = (x + 1) & (T - 1);
        if (!pass) { if (!tb[x].key) { if (used_ > T * 3 / 4) continue; used_++; tb[x].key = h; } tb[x].n++; if (lin_pos(rep_at(r, i), p)) for (int k = 0; k < 3; k++) if (fabsf(p[k]) > S) S = fabsf(p[k]); continue; }
        if (tb[x].key && tb[x].n >= 7 && !tb[x].id && ng < NGRP) { first[ng++] = i; tb[x].id = ng; } r->gid[i] = tb[x].key && tb[x].id ? tb[x].id - 1 : 255;
    }
    rep_free(tb); if (!(S < 1e6f)) { rep_free(r->gid); r->gid = NULL; return; } r->gs = S; r->gat = ba; r->gkind = s_at[ba].kind; r->greg = s->preg; r->ng = ng;
}
static bool rep_build(Rep *r, u32 type) { int o = Z(11); (void)o; bool r_ = rep_build_z(r, type); (void)Z(o); return r_; }
static int far8(u32 a, u32 b) { int m = 0; for (int i = 0; i < 32; i += 8) { int d = (int)(a >> i & 255) - (int)(b >> i & 255); if (d < 0) d = -d; if (d > m) m = d; } return m; }
// True: drawn, or nothing of it to be seen. The state is all set but for matrix, corners and culling.
#ifdef PROF
static u32 s_no[32][2], s_nocount;
#define NO(i) (s_no[i][0]++, s_no[i][1] += s_nocount, false)
#else
#define NO(i) false
#endif
#define LOOK(r) (!((s_npic + (u32)((r) - s_rp)) & 3))            // is it still what was kept? Each in turn, every fourth picture: what the title says it wrote comes as r->wrote
static void soft_put(const Rep *r, PVtx *v, SV_ *o) {
    if (s_gdiv) { float iw = 1 / v->p[3]; o->p[0] = v->p[0] * iw; o->p[1] = v->p[1] * iw; o->p[2] = v->p[2] * iw + s_gz; } else { o->p[0] = v->p[0]; o->p[1] = v->p[1]; o->p[2] = s_gorth ? v->p[2] : -v->p[3]; }
}
// A figure: every corner follows its own bones, so there is no one matrix. The shader still runs for
// each corner once, but the list of triangles, the texture places and most colours are kept.
static u32 s_gbad;
static bool soft_draw(Rep *r, u32 type, u32 how) {
    r->pos = s_at[0].p; if (r->v && (r->how != how || r->st != sizeof(SV_) || (LOOK(r) && rep_sum(r, type, false) != r->sum))) rep_drop(r);
    bool fresh = false, all = r->hot; if (!r->v) { r->how = how; if (!rep_build(r, type)) return NO(12); fresh = true; r->hot = all = false; grp_find(r); } r->wrote = false; int nt = s_pick2 ? 4 : 2; (void)Z(10);
    u64 ts = PPCGetTickCount(); (void)ts; u32 out; again: out = 63; int off = 0; bool moved = false; memset(s_vi, 255, sizeof s_vi); const u32 turn = r->calm ? 15 : 7;      // colours: each corner in turn, less often if they hardly change
    const bool grp = r->ng && !fresh && s_vsh->pos && s_vsh->preg == r->greg && s_at[r->gat].kind == r->gkind; if (grp) for (int g = 0; g < r->ng; g++) grp_mat(r, g);
    const u8 *gp = grp ? s_at[r->gat].p : NULL; const u32 gst = s_at[r->gat].stride, gsz = s_at[r->gat].size;
    for (u32 i = 0; i < r->nv; i++) {
        SV_ *o = (SV_ *)(r->v + i * sizeof(SV_)); PVtx pp, *v = &pp; bool due = fresh || all || !((i + s_gpic) & turn); u32 ix_ = rep_at(r, i), po = ix_ * gst; const float (*gm)[4] = grp && r->gid[i] != 255 && po + 12 <= gsz ? s_gm[r->gid[i]] : NULL; if (gm) { const float *q = (const float *)(gp + po); float h[3]; if (r->gkind == A_HALF) { const u16 *b = (const u16 *)q; for (int k = 0; k < 3; k++) h[k] = half(b[k]); q = h; } grp_pos(gm, q, pp.p); }
        if (due) { v = (PVtx *)vertex(ix_, 0); if (gm && !grp_near(pp.p, v->p)) { s_gbad++; r->ng = 0; goto again; } } else if (!gm) { where(ix_, 0, NULL); for (int k = 0; k < 4; k++) pp.p[k] = s_poso[k].f; } const float *c = v->p; float w = c[3]; soft_put(r, v, o);
        if (out) out &= (c[0] > w) | (c[0] < -w) << 1 | (c[1] > w) << 2 | (c[1] < -w) << 3 | (c[2] > w) << 4 | (c[2] < -w) << 5;
        if (fresh || !due) continue; light_(v); s_rst[3]++; int e = far8(o->cm, v->cm); if (e > off) off = e; e = far8(o->ca, v->ca); if (e > off) off = e; s16 t[4] = { 0 }; if (!rep_tex(r, &v->u, t, nt)) { rep_drop(r); return NO(14); }
        for (int k = 0; k < nt; k++) if (fabsf((t[k] - o->t[k]) * r->tk[k]) > .004f) moved = true; memcpy(o->t, t, nt * 2); o->cm = v->cm; o->ca = v->ca; }
#ifdef PROF
    { static u32 told; if (told++ < 3000 && !fresh) SYS_Report("SOFT ps %08x n%u nv %u all %d moved %d hot %d off %d grp %d bad %u in %u us; uv step %f dim %d\n", (unsigned)r->ps, (unsigned)r->count, (unsigned)r->nv, all, moved, r->hot, off, r->ng, (unsigned)s_gbad, (unsigned)PPCTicksToUs(PPCGetTickCount() - ts), r->tk[0], s_pick ? L.tex[1][s_pick->unit].dim : 0); }
#endif
    if (moved && !all) { all = true; goto again; } if (!fresh) { r->hot = moved; r->calm = off < 10; }
    if (out) { s_rst[1]++; return true; }
    DCFlushRange(r->v, r->nv * sizeof(SV_)); GX_InvVtxCache(); (void)Z(7);
    Mtx tm; for (int k = 0; k < nt / 2; k++) { memset(tm, 0, sizeof tm); tm[0][0] = r->tk[k * 2]; tm[1][1] = r->tk[k * 2 + 1]; tm[0][3] = r->to[k * 2]; tm[1][3] = r->to[k * 2 + 1]; GX_LoadTexMtxImm(tm, k ? GX_TEXMTX1 : GX_TEXMTX0, GX_MTX2x4); GX_SetTexCoordGen(k ? GX_TEXCOORD1 : GX_TEXCOORD0, GX_TG_MTX2x4, k ? GX_TG_TEX1 : GX_TG_TEX0, k ? GX_TEXMTX1 : GX_TEXMTX0); }
    GX_SetVtxAttrFmt(GX_VTXFMT6, GX_VA_TEX0, GX_TEX_ST, GX_S16, 0); if (s_pick2) GX_SetVtxAttrFmt(GX_VTXFMT6, GX_VA_TEX1, GX_TEX_ST, GX_S16, 0);
    bool cw = L.poly >> 2 & 1, cf = L.poly & 1, cb = L.poly & 2; GX_SetCullMode(cf && cb ? GX_CULL_ALL : !cf && !cb ? GX_CULL_NONE : cf == cw ? GX_CULL_FRONT : GX_CULL_BACK);
    u8 in = r->nv > 256 ? GX_INDEX16 : GX_INDEX8, st = sizeof(SV_); GX_SetVtxDesc(GX_VA_POS, in); GX_SetVtxDesc(GX_VA_CLR0, in); GX_SetVtxDesc(GX_VA_CLR1, in); GX_SetVtxDesc(GX_VA_TEX0, in); if (s_pick2) GX_SetVtxDesc(GX_VA_TEX1, in);
    GX_SetArray(GX_VA_CLR0, r->v, st); GX_SetArray(GX_VA_CLR1, r->v + 4, st); GX_SetArray(GX_VA_TEX0, r->v + 8, st); if (s_pick2) GX_SetArray(GX_VA_TEX1, r->v + 12, st); GX_SetArray(GX_VA_POS, r->v + 16, st);
    GX_CallDispList(r->dl, r->dln); u32 n = r->mode == 4 ? r->count / 3 : r->count - 2; s_rst[0]++; s_rst[5] += n; s_gtris += n; return true;
}
static bool rep_draw(u32 mode, u32 count, u32 type, const void *ix, u32 base, u32 inst, float w0, float z0, float w1, float z1) {
#ifdef PROF
    s_nocount = count;
#endif
    if (s_rno || count < 36 || inst > 1 || (mode != 4 && mode != 5 && mode != 6) || !s_ckey0 || (s_pick && L.tex[1][s_pick->unit].dim != 1)) return NO(1);
    if (!s_rheap) { u32 n = (g_gpu.size >= 6 << 20 ? 700 : 1000) * 1024; void *p = NULL; while (n >= 400 * 1024 && !(p = xheap_alloc(s_heap, n, 32))) n -= 100 * 1024; if (!p) { s_rno = true; return NO(2); } s_rheap = xheap_create(p, n); if (!s_rheap) { s_rno = true; return NO(3); } LOG("kept geometry: %u KB", (unsigned)n >> 10); }
    if (s_rpic != s_gpic) { s_rpic = s_gpic; s_rbuild = 6000; s_rfresh = s_slow ? 350 : 300; }
    (void)Z(8);
    // The same one as before?
    u32 how = cmix(7, &s_psh->p, sizeof s_psh->p) * 31 + (s_gcut | s_gsrgb << 1); if (s_gtx) { how = cmix(how, s_gtx->lo, 16); how = cmix(how, s_gtx->hi, 16); } if (s_pick2) { how = cmix(how, s_gl2, 16); how = cmix(how, s_gh2, 16); }
    Rep *r = NULL, *fr = NULL; for (int i = 0; i < NREP; i++) if (s_rkey[i] == s_ckey0) { Rep *q = &s_rp[i]; if (q->ix == ix && q->base == base && q->count == count && q->vs == L.vs.prog && q->ps == L.ps.prog && q->fs == L.fs && q->mode == mode) { r = q; break; } }
    if (!r) for (int i = 0; i < NREP; i++) { Rep *q = &s_rp[i]; if (!q->v && (!fr || q->used < fr->used)) fr = q; }
    if (!r) { if (!fr) return NO(4); s_rkey[fr - s_rp] = s_ckey0; *fr = (Rep){ .ix = ix, .vs = L.vs.prog, .fs = L.fs, .ps = L.ps.prog, .base = base, .count = count, .mode = mode, .nth = s_ckey0, .used = s_gpic }; return NO(5); }      // only what is seen again is kept
    if (r->used == s_gpic) return NO(6); r->used = s_gpic; if (r->bad) { r->bad--; return NO(7); }
    s_lfew = r->v && !r->soft; lin_start(count, type, ix, base, inst, true); s_lfew = false; if (!s_lin.on) { if (!r->soft) rep_drop(r); r->soft = true; return soft_draw(r, type, how); } if (r->soft) { rep_drop(r); r->soft = false; } const float (*m)[4] = (const float (*)[4])s_lin.m;
    float a = s_ga, b = s_gb; if (s_gdiv) { double dz = s_gz; if (!s_za) return NO(9); a = s_za + dz; b = z0 - s_za * w0; if (fabs(z1 - (s_za * w1 + b)) > 2e-5 * fabsf(w1)) return NO(10); }
    s_rnew |= r->pos != s_at[s_lin.at].p; r->pos = s_at[s_lin.at].p;
    if (r->v && (r->how != how || r->st != RST(s_pick2) || (LOOK(r) && rep_sum(r, type, false) != r->sum))) rep_drop(r);
    u32 ps = 0; if (r->v && r->wrote && (ps = rep_bytes(r)) && ps == r->psum) r->wrote = false;      // written, but with what was there before
    if (r->v && r->wrote) { r->wrote = false; r->psum = ps; bool same = true; float q[3]; for (u32 i = 0; i < r->nv && same; i++) { s16 o[3]; same = lin_pos(rep_at(r, i), q); if (same) rep_pos(r, q, o); same = same && !memcmp(o, ((RV *)(r->v + i * r->st))->p, 6); } if (!same) { rep_drop(r); WHYBAD(5); r->bad = 20; return NO(11); } }
    bool fresh = false; if (!r->v) { r->how = how; if (!rep_build(r, type)) return NO(12); fresh = true; }
    u32 out = 63; for (int i = 0; i < 8; i++) { float c[4]; for (int k = 0; k < 4; k++) c[k] = r->bb[i & 1][0] * m[k][0] + r->bb[i >> 1 & 1][1] * m[k][1] + r->bb[i >> 2][2] * m[k][2] + m[k][3]; float w = c[3]; out &= (c[0] > w) | (c[0] < -w) << 1 | (c[1] > w) << 2 | (c[1] < -w) << 3 | (c[2] > w) << 4 | (c[2] < -w) << 5; }
    if (out) { s_rst[1]++; return true; }
    // Has anything changed? Two corners, others each time.
    Mtx tm[2]; bool slide = false; float sl[4] = { 0 };
    if (!fresh) {
        (void)Z(9); float d[2][4]; int off = 0; bool wild = false; u32 pr[2] = { (s_gpic * 37) % r->nv, (s_gpic * 37 + r->nv / 2) % r->nv }; u32 lo = ~0u, hi = 0;
        for (int i = 0; i < 2; i++) { const RV was = *(RV *)(r->v + pr[i] * r->st); s_vi[(rep_at(r, pr[i])) & (NVC - 1)] = ~0u; PVtx *v = (PVtx *)vertex(rep_at(r, pr[i]), 0); if (!s_lin.on) { rep_drop(r); WHYBAD(6); r->bad = 60; return NO(13); } light_(v); s_rst[3]++; int e = far8(was.cm, v->cm); if (e > off) off = e; e = far8(was.ca, v->ca); if (e > off) off = e; for (int k = 0; k < 4; k++) d[i][k] = k > 1 && !s_pick2 ? 0 : (&v->u)[k] - (was.t[k] * r->tk[k] + r->to[k]); }
        for (int k = 0; k < 4; k++) { if (fabsf(d[0][k] - d[1][k]) > .004f) wild = true; if (fabsf(d[0][k]) > .0005f + r->tk[k]) slide = true; }
        // moving textures: the matrix of the texture does it, until the corners have their turn
        bool same = r->in == s_cin && s_cin && !off && !slide && !wild; u32 n = 0;
        if (wild || (slide && off > 24)) { n = r->nv; slide = false; } else if (slide) { memcpy(sl, d[0], 16); if (off > 3) { n = r->nv; slide = false; memset(sl, 0, 16); } }
        else if (off > 40) n = r->nv; else if (off > 12) n = r->nv / 3 + 1; else if (!same) n = r->nv / (s_csoft ? 10 : 24) + 1;
        if (n && slide) n = 0; if (n < r->nv && n > s_rfresh) n = s_rfresh;
        if (n == r->nv && n > 60) { if (r->full + 1 == s_npic || (r->full + 2 == s_npic && !(s_npic & 1))) n = 0; else r->full = s_npic; }        // (on the pictures for which held() has less drawn)        // colours and reflections of large things: every other picture (where the thing is comes from the matrix, always)
        (void)Z(10); for (u32 left = r->nv; n && left; left--) { u32 i = r->cur; if (++r->cur >= r->nv) { r->cur = 0; r->in = s_cin; } const LVtx *q = lin_vtx(rep_at(r, i)); if (q->out & 63 && n < r->nv) continue; if (!rep_corner(r, i)) { rep_drop(r); if (!s_lin.on) { WHYBAD(7); r->bad = 60; } return NO(14); } if (i < lo) lo = i; if (i > hi) hi = i; n--; if (s_rfresh) s_rfresh--; }
        if (lo <= hi) { DCFlushRange((void *)((u32)(r->v + lo * r->st) & ~31), (hi - lo + 1) * r->st + 64); GX_InvVtxCache(); }
    }
    (void)Z(7); Mtx44 p; Mtx e; memset(p, 0, sizeof p); p[0][0] = p[1][1] = 1; for (int i = 0; i < 3; i++) { const float *q = i < 2 ? m[i] : s_gorth ? m[2] : m[3]; float sg = i == 2 && !s_gorth ? -1 : 1, t = q[3]; for (int k = 0; k < 3; k++) { e[i][k] = q[k] * r->pk[k] * sg; t += q[k] * (r->bb[0][k] + 32767 * r->pk[k]); } e[i][3] = t * sg; }
    if (s_gorth) { e[2][3] += s_gz; p[2][2] = .5f; p[2][3] = -.5f; p[3][3] = 1; GX_LoadProjectionMtx(p, GX_ORTHOGRAPHIC); } else { p[2][2] = (1 - a) / 2; p[2][3] = b / 2; p[3][2] = -1; GX_LoadProjectionMtx(p, GX_PERSPECTIVE); }
    GX_LoadPosMtxImm(e, GX_PNMTX0);
    for (int k = 0; k < (s_pick2 ? 2 : 1); k++) { memset(tm[k], 0, sizeof tm[k]); tm[k][0][0] = r->tk[k * 2]; tm[k][1][1] = r->tk[k * 2 + 1]; tm[k][0][3] = r->to[k * 2] + sl[k * 2]; tm[k][1][3] = r->to[k * 2 + 1] + sl[k * 2 + 1]; GX_LoadTexMtxImm(tm[k], k ? GX_TEXMTX1 : GX_TEXMTX0, GX_MTX2x4); GX_SetTexCoordGen(k ? GX_TEXCOORD1 : GX_TEXCOORD0, GX_TG_MTX2x4, k ? GX_TG_TEX1 : GX_TG_TEX0, k ? GX_TEXMTX1 : GX_TEXMTX0); }
    GX_SetVtxAttrFmt(GX_VTXFMT6, GX_VA_POS, GX_POS_XYZ, GX_S16, 0); GX_SetVtxAttrFmt(GX_VTXFMT6, GX_VA_TEX0, GX_TEX_ST, GX_S16, 0); if (s_pick2) GX_SetVtxAttrFmt(GX_VTXFMT6, GX_VA_TEX1, GX_TEX_ST, GX_S16, 0);
    bool cw = L.poly >> 2 & 1, cf = L.poly & 1, cb = L.poly & 2; GX_SetCullMode(cf && cb ? GX_CULL_ALL : !cf && !cb ? GX_CULL_NONE : cf == cw ? GX_CULL_FRONT : GX_CULL_BACK);
    u8 in = r->nv > 256 ? GX_INDEX16 : GX_INDEX8; GX_SetVtxDesc(GX_VA_POS, in); GX_SetVtxDesc(GX_VA_CLR0, in); GX_SetVtxDesc(GX_VA_CLR1, in); GX_SetVtxDesc(GX_VA_TEX0, in); if (s_pick2) GX_SetVtxDesc(GX_VA_TEX1, in);
    GX_SetArray(GX_VA_CLR0, r->v, r->st); GX_SetArray(GX_VA_CLR1, r->v + 4, r->st); GX_SetArray(GX_VA_POS, r->v + 8, r->st); GX_SetArray(GX_VA_TEX0, r->v + 14, r->st); if (s_pick2) GX_SetArray(GX_VA_TEX1, r->v + 18, r->st);
    GX_CallDispList(r->dl, r->dln); s_rst[0]++; s_rst[5] += mode == 4 ? count / 3 : count - 2; s_gtris += mode == 4 ? count / 3 : count - 2; return true;
}
// Text with its shadow: the picture's own alpha, moved a little and in one colour, and the picture on top.
static bool shadow_is(void) { static const u32 *p; static u32 sum; static bool is; if (p != L.ps.prog || sum != s_psh->sum) { p = L.ps.prog; sum = s_psh->sum; is = L.ps.size >= 512 && cmix(7, p, 512) == 0x58c7ee9c; } return is && L.tex[1][0].img == L.tex[1][1].img; }
static void shadow_draw(Big *sb, const PVtx *c) {
    const V (*K)[4] = L.ur[1]; float x[4], y[4], u[4], v[4]; for (int i = 0; i < 3; i++) { x[i] = c[i].p[0] * s_vsx + s_vox; y[i] = c[i].p[1] * s_vsy + s_voy; u[i] = c[i].par[0][0]; v[i] = c[i].par[0][1]; }
    #define E2(a, b) ((x[a] - x[b]) * (x[a] - x[b]) + (y[a] - y[b]) * (y[a] - y[b]))
    float ab = E2(0, 1), bc = E2(1, 2), ca = E2(2, 0); int o = bc > ab && bc > ca ? 0 : ab > bc && ab > ca ? 2 : 1;          // the corner across from the longest edge goes in the middle
    if (o != 1) { float *q[4] = { x, y, u, v }; for (int i = 0; i < 4; i++) { float h = q[i][o]; q[i][o] = q[i][1]; q[i][1] = h; } }
    x[3] = x[0] + x[2] - x[1]; y[3] = y[0] + y[2] - y[1]; u[3] = u[0] + u[2] - u[1]; v[3] = v[0] + v[2] - v[1];
    gx_quad(0, 0, 0, 0, 0, true); big_tex(sb, GX_CLAMP); GX_SetZMode(GX_FALSE, GX_ALWAYS, GX_FALSE); GX_SetScissor(s_x0, s_y0, s_x1 - s_x0, s_y1 - s_y0); GX_SetAlphaUpdate(s_pf); float s = K[8][2].f; GXColor k = { clamp255(K[6][0].f * s), clamp255(K[6][1].f * s), clamp255(K[6][2].f * s), clamp255(K[6][3].f * s) };
    GX_SetTevKColor(GX_KCOLOR0, k); GX_SetTevKColorSel(GX_TEVSTAGE0, GX_TEV_KCSEL_K0); GX_SetTevKAlphaSel(GX_TEVSTAGE0, GX_TEV_KASEL_K0_A); GX_SetTevColorIn(GX_TEVSTAGE0, GX_CC_ZERO, GX_CC_KONST, GX_CC_TEXA, GX_CC_ZERO); GX_SetTevAlphaIn(GX_TEVSTAGE0, GX_CA_ZERO, GX_CA_KONST, GX_CA_TEXA, GX_CA_ZERO);
    for (int pass = 0; pass < 2; pass++) {
        GX_Begin(GX_QUADS, GX_VTXFMT5, 4); for (int i = 0; i < 4; i++) { GX_Position2f32(x[i], y[i]); GX_Color1u32(~0u); GX_TexCoord2f32(u[i] + (pass ? 0 : K[8][0].f), v[i] + (pass ? 0 : K[8][1].f)); } GX_End();
        if (!pass) { GX_SetTevOp(GX_TEVSTAGE0, GX_REPLACE); GX_SetBlendMode(GX_BM_BLEND, GX_BL_ONE, GX_BL_INVSRCALPHA, GX_LO_COPY); }
    }
    s_gdraws++; s_gtris += 4;
}
#define VX(i) ((PVtx *)vertex(ix ? index_at(ix, type, i) + base : (i) + base, in))
#include "latte_chunk.inc"
static void gx_draw(u32 mode, u32 count, u32 type, const void *ix, u32 base, u32 inst) {
    const bool lay = ly_reads(); if (!lay && chunk_draw(mode, count, ix, base, inst)) return; chunk_end();
    TRACE("GXD n%u cb %p %ux%u f%02x db %p ps %p mask %x dc %x cc %x bl %x at %x vp %.0f %.0f %.0f %.0f sc %u %u %u %u ver %u own %p same %p\n", (unsigned)count, L.cb[0].img, L.cb[0].w, L.cb[0].h, L.cb[0].fmt, L.depthc & 6 ? L.db.img : NULL, L.ps.prog, (unsigned)L.mask & 15, (unsigned)L.depthc, (unsigned)L.colorc, (unsigned)L.blend[0], (unsigned)L.atest, L.vp[0], L.vp[1], L.vp[2], L.vp[3], (unsigned)L.sc[0], (unsigned)L.sc[1], (unsigned)L.sc[2], (unsigned)L.sc[3], (unsigned)s_gver, s_own ? s_own->key : NULL, s_same ? s_same->key : NULL);
#ifdef PSDUMP
    { static const void *seen[60]; static int n; int k = 0; while (k < n && seen[k] != L.ps.prog) k++; if (k == n && n < 60) { seen[n++] = L.ps.prog; for (u32 i = 0; i < L.ps.size / 4 && i < 600; i += 8) { const u32 *w = L.ps.prog + i; SYS_Report("PSD %p %03x: %08x %08x %08x %08x %08x %08x %08x %08x\n", L.ps.prog, (unsigned)i, (unsigned)w[0], (unsigned)w[1], (unsigned)w[2], (unsigned)w[3], (unsigned)w[4], (unsigned)w[5], (unsigned)w[6], (unsigned)w[7]); } } }
#endif
#ifdef VSDUMP
    static const void *seen[40]; static int n; int k = 0; while (k < n && seen[k] != L.vs.prog) k++; if (k == n && n < 40 && count > 36) { SYS_Report("VSNEW ps %p n %u\n", L.ps.prog, (unsigned)count); SYS_Report("  mode %u type %u base %u ix %p inst %u vs %p size %u nsem %u outn %u fs %p nat %u\n", (unsigned)mode, (unsigned)type, (unsigned)base, ix, (unsigned)inst, L.vs.prog, (unsigned)L.vs.size, (unsigned)L.vs.nsem, (unsigned)L.vs.outn, L.fs, (unsigned)s_nat);
        for (u32 i = 0; i < s_nat; i++) SYS_Report("   at%u gpr %u loc %u buf %u off %u fmt %x kind %u p %p stride %u size %u: %08x %08x %08x\n", (unsigned)i, s_at[i].gpr, (unsigned)s_at[i].a->location, (unsigned)s_at[i].a->buffer, (unsigned)s_at[i].a->offset, (unsigned)s_at[i].a->format, s_at[i].kind, s_at[i].p, (unsigned)s_at[i].stride, (unsigned)s_at[i].size, s_at[i].p ? (unsigned)((u32 *)s_at[i].p)[0] : 0, s_at[i].p ? (unsigned)((u32 *)s_at[i].p)[1] : 0, s_at[i].p ? (unsigned)((u32 *)s_at[i].p)[2] : 0); 
        { seen[n++] = L.vs.prog; for (u32 i = 0; i < L.vs.size / 4 && i < 200; i += 8) { const u32 *w = L.vs.prog + i; SYS_Report("   VS %p %03x: %08x %08x %08x %08x %08x %08x %08x %08x\n", L.vs.prog, (unsigned)i, (unsigned)w[0], (unsigned)w[1], (unsigned)w[2], (unsigned)w[3], (unsigned)w[4], (unsigned)w[5], (unsigned)w[6], (unsigned)w[7]); } } }
#endif
    // What turned out to be off the screen, or facing away, is not looked at again for two pictures. The
    // place among all draws is part of who it is: if anything comes or goes before it, it is looked at.
    static struct { u32 key; u8 rest; } s_zz[1024], *zz; zz = &s_zz[s_ndraw & 1023]; { u32 h = ((((u32)ix * 31 + base) * 31 + count) * 31 + (u32)L.ps.prog) * 31 + (u32)L.vs.prog + s_ndraw; if (zz->key != h) { zz->key = h; zz->rest = 0; } if (zz->rest) { zz->rest--; return; } }
    if (L.cb[0].fmt == 1) return;                                // brightness for FXAA: not needed
    bool depth = L.db.img && L.depthc & 6, color = (L.colorc >> 4 & 7) != 1 && (L.mask & 15) && (L.ps.cbmask & 15); if (!count || (!color && !depth)) return;
    for (int i = 0; i < 18; i++) if (big_find(L.tex[1][i].img)) { for (int c = 0; c < s_psh->ncf; c++) if (s_psh->cf[c].type == C_TEX) for (u32 k = 0; k < s_psh->cf[c].n; k++) if (s_psh->cf[c].t[k].unit == i) used(L.tex[1][i].img, L.tex[1][i].w, true); }
    s_vsx = L.vp[2] / 2 * 640 / L.cb[0].w; s_vox = (L.vp[0] + L.vp[2] / 2) * 640 / L.cb[0].w; s_vsy = -L.vp[3] / 2 * GH / L.cb[0].h; s_voy = (L.vp[1] + L.vp[3] / 2) * GH / L.cb[0].h; s_vsz = (L.vp[5] - L.vp[4]) / 2; s_voz = (L.vp[5] + L.vp[4]) / 2;
    s_x0 = L.sc[0] * 640 / L.cb[0].w; s_y0 = L.sc[1] * GH / L.cb[0].h; s_x1 = ((L.sc[0] + L.sc[2]) * 640 + L.cb[0].w - 1) / L.cb[0].w; s_y1 = ((L.sc[1] + L.sc[3]) * GH + L.cb[0].h - 1) / L.cb[0].h; if (s_x1 > 640) s_x1 = 640; if (s_y1 > GH) s_y1 = GH; if (s_x0 < 0) s_x0 = 0; if (s_y0 < 0) s_y0 = 0; if (s_x0 >= s_x1 || s_y0 >= s_y1) return;
    if (color && !depth && inst < 2 && mode == 19 && sp_gx(mode, count, type, ix, base)) return;
    if (lay) { ly_lost(mode, count, depth); return; }
    s_gsrgb = L.cb[0].flags & 4; u32 in = 0; memset(s_vi, 255, sizeof s_vi);
    // Perspective or flat, and how depth follows from distance: from a few corners.
    s_gorth = true; float w0 = 0, z0 = 0, w1 = 0, z1 = 0; PVtx c3[3]; for (u32 i = 0; i < 9 && i < count; i++) { u32 at = i < 3 ? i : count * i / 9; if (ix && index_at(ix, type, at) == (type == 4 ? 0xffff : L.restart)) continue; const PVtx *v = VX(at); if (i < 3) c3[i] = *v; float w = v->p[3]; if (fabsf(w - 1) > 1e-5f) s_gorth = false; if (!i) { w0 = w1 = w; z0 = z1 = v->p[2]; } else if (fabsf(w - w0) > fabsf(w1 - w0)) { w1 = w; z1 = v->p[2]; } }
    if (count < 3) return; for (int i = 0; i < 3; i++) c3[i].s.par = (const float (*)[4])c3[i].par;
    // Hardly any perspective within the draw (a figure): divided here, and depth is exact.
    double dz = s_vsz ? s_poff / s_vsz : 0; s_gz = dz;
    s_gdiv = !s_gorth && w0 > 1 && fabsf(w1 - w0) < .02f * w0;
    if (!s_gorth && !s_gdiv) {                                               // one formula for the whole scene, plus this draw's own nudge towards the eye
        double r0 = z0 - (s_za * w0 + s_zb), r1 = z1 - (s_za * w1 + s_zb); float zr = fabsf(w1 - w0) / (fabsf(w0) + fabsf(w1)); bool other = fabs(r0) > 1e-2 * fabsf(w0) || fabs(r1) > 1e-2 * fabsf(w1) || fabs(r0 - r1) > 1e-5 * (fabsf(w0) + fabsf(w1)); if (other || zr > s_zr * 1.5f) { s_zr = zr; if (fabsf(w1 - w0) > 1e-3f * fabsf(w0)) s_za = ((double)z1 - z0) / ((double)w1 - w0); s_zb = z0 - s_za * w0; r0 = r1 = 0; s_gfit++; }
        s_ga = s_za + dz; s_gb = s_zb + (r0 + r1) / 2; }                  // the widest range so far gives the most exact formula
    // A pass over the whole picture that reads another one whole: a copy.
    bool bl = L.colorc >> 8 & 1; int ns; again: s_pick = s_pick2 = NULL; s_flatby = NULL; s_gcut = s_gfa = false; ns = 0; if (color) { for (int i = 0; i < s_psh->ncf; i++) if (s_psh->cf[i].type == C_TEX) ns += s_psh->cf[i].n; }
    const PVtx *cv[3] = { &c3[0], &c3[1], &c3[2] };
    s_pkc = NULL; if (ns) { Pick *k = s_pkc = pick_get(bl); if (!k->at || s_frame - k->at > 3600) { if (!choose(cv)) return;
            if (s_pick && !s_psh->p.cut && !s_gorth && L.tex[1][s_pick->unit].dim == 1 && !finds(&L.tex[1][s_pick->unit]) && !big_find(L.tex[1][s_pick->unit].img)) {       // how much of its texture does a triangle span?
                float w = 0, u[3], v[3], o[4]; int n = 0; u32 mid = mode == 4 ? count / 6 * 3 : count / 2; if (mid + 3 > count) mid = 0;
                for (int j = 0; j < 2; j++) { bool ok = true; for (u32 i = 0; i < 3 && ok; i++) { if (j) { if (ix && index_at(ix, type, mid + i) == (type == 4 ? 0xffff : L.restart)) { ok = false; break; } PVtx t = *VX(mid + i); t.s.par = (const float (*)[4])t.par; corner(&t, k_white, o); } else corner(cv[i], k_white, o); u[i] = s_pu; v[i] = s_pv_; }
                    if (ok) { float a = fmaxf(fmaxf(u[0], u[1]), u[2]) - fminf(fminf(u[0], u[1]), u[2]), b = fmaxf(fmaxf(v[0], v[1]), v[2]) - fminf(fminf(v[0], v[1]), v[2]); w += fmaxf(a, b); n++; } }
#ifdef PROF
                SYS_Report("SPAN ps %08x: %.3f\n", (unsigned)L.ps.prog, n ? w / n : 0);
#endif
                if (n && w / n > .25f) s_flatby = s_psh->p.flat = s_pick; }
            if (s_sure && ns > 1) {               // corners from all over the thing
                static PVtx far[NH]; const PVtx *fv[NH]; for (int i = 0; i < NH; i++) { u32 at = count * (2 * i + 1) / (2 * NH); if (ix && index_at(ix, type, at) == (type == 4 ? 0xffff : L.restart)) at = i % 3; far[i] = *VX(at); far[i].s.par = (const float (*)[4])far[i].par; fv[i] = &far[i]; }
                choose_two(fv, bl || L.atest & 8); } k->at = !s_sure ? 0 : s_frame ? s_frame : 1; k->p = s_psh->p; k->err = -1; k->wait = 0; if (k->tries) k->p.pure = s_psh->p.pure = false; } else s_psh->p = k->p; s_pick = s_psh->p.pick; s_pick2 = s_psh->p.pick2; if (s_pick2 && (!L.tex[1][s_pick2->unit].img || !s_tx[1][s_pick2->unit].s || big_find(L.tex[1][s_pick2->unit].img) || finds(&L.tex[1][s_pick2->unit]))) s_pick2 = NULL; s_gcut = s_psh->p.cut; s_flatby = s_psh->p.flat; if (s_pick && !L.tex[1][s_pick->unit].img) s_pick = NULL; }
    Big *sb = s_pick ? big_find(L.tex[1][s_pick->unit].img) : NULL; if (sb) s_pick2 = NULL;
    if (sb && count <= 6 && !bl && !depth && (sb == s_own || sb == s_same)) {
        float a[4], b[4], lx = 9, hx = -9, e = 0; for (int i = 0; i < 3; i++) { corner(cv[i], k_white, b); float u = s_pu, v = s_pv_; corner(cv[i], k_black, a); lx = fminf(lx, c3[i].p[0]); hx = fmaxf(hx, c3[i].p[0]); e += fabsf(u * 640 - c3[i].s.x) + fabsf(v * GH - c3[i].s.y); for (int k = 0; k < 3; k++) e += 9 * (fabsf(b[k] - 1) + fabsf(a[k])); }
        if (e < 6 && lx <= -.99f && hx >= .99f) { Big *d = big_get(&L.cb[0]); TRACE("  copy %p -> %p\n", sb->key, d->key); if (d == sb) return; if (d == s_own || d == s_same) { if (d == s_own) s_own = sb; s_same = NULL; } if (s_same && s_same != d) big_keep(s_same == sb ? s_own : s_same, false); s_own = sb; s_same = d; big_new(d); d->layer = sb->layer; d->empty = sb->empty; s_gdraws++; return; }
    }
    if (sb) { const Big *d = big_find(L.cb[0].img); if (bl || (d && d->layer)) big_want(sb->key); }
    if (sb && bl && sb->empty) return;                            // a see-through layer with nothing on it
    GTex *gt = NULL; if (sb) { if (sb != s_own && sb != s_same && !big_fill(sb)) { sb->skip = false; return; } if (!big_keep(sb, true)) return; } else if (s_pick && !(gt = gt_get(s_pick->unit, gt_key(s_pick, s_pick2 ? s_psh->p.sel : s_psh->p.one, 0)))) s_pick = NULL; s_gtx = gt; if (!s_pick) s_pick2 = NULL;
    GTex *gt2 = NULL; if (s_pick2 && !(gt2 = gt_get(s_pick2->unit, gt_key(s_pick2, s_psh->p.sel2, 0)))) s_pick2 = NULL;
    if (s_pick2) { probes(s_psh->p.mode & 8, gt->lo, gt->hi, s_psh->p.sel, gt2->lo, gt2->hi, s_psh->p.sel2); }
    if (!s_gorth && count > 6 && audit(c3, bl)) goto again;
    s_gneg = false; if (s_gorth && gt && !s_pick2 && !s_gcut && !s_psh->p.bent && !s_psh->p.pure) { float w[4], k[4]; corner(cv[0], k_white, w); corner(cv[0], k_black, k); s_gneg = w[0] <= k[0] && w[1] <= k[1] && w[2] <= k[2] && w[0] + w[1] + w[2] < k[0] + k[1] + k[2] - .02f; }     // the brighter the texture, the darker the picture
    for (int i = 0; i < 18; i++) if (big_find(L.tex[1][i].img) && s_tx[1][i].ok) s_tx[1][i].ok = false;
    TRACE("  pick %d of tex %p sb %p saved %d\n", s_pick ? s_pick->unit : -1, s_pick ? L.tex[1][s_pick->unit].img : NULL, sb ? sb->key : NULL, sb ? sb->saved : -1);
    if (color && !ns && !bl && count <= 6 && s_gorth) { float a[4]; corner(cv[0], k_black, a); Big *d = big_get(&L.cb[0]); if (a[3] < .01f && a[0] + a[1] + a[2] < .01f) d->layer = true; else if (a[3] > .99f && fabsf(c3[0].p[0]) + fabsf(c3[1].p[0]) + fabsf(c3[2].p[0]) >= 2.99f) d->layer = false; }     // a clear made by drawing
    big_bind(&L.cb[0]); if (sb && !sb->saved) return; if (sb && sb->sa && mode == 17 && count == 3 && color && !bl && !depth && shadow_is()) { shadow_draw(sb, c3); return; } if (depth) big_depth(L.db.img);
    (void)Z(7); Mtx44 p; Mtx m; memset(p, 0, sizeof p); p[0][0] = p[1][1] = 1; if (s_gorth || s_gdiv) { p[2][2] = .5f; p[2][3] = -.5f; p[3][3] = 1; GX_LoadProjectionMtx(p, GX_ORTHOGRAPHIC); } else { p[2][2] = (1 - s_ga) / 2; p[2][3] = s_gb / 2; p[3][2] = -1; GX_LoadProjectionMtx(p, GX_PERSPECTIVE); }
    guMtxIdentity(m); GX_LoadPosMtxImm(m, GX_PNMTX0); GX_SetCurrentMtx(GX_PNMTX0); GX_SetViewport(s_vox - s_vsx, s_voy + s_vsy, s_vsx * 2, -s_vsy * 2, L.vp[4], L.vp[5]); GX_SetScissor(s_x0, s_y0, s_x1 - s_x0, s_y1 - s_y0); GX_SetCullMode(GX_CULL_NONE);
    bool test = depth && L.depthc & 2, wr = depth && L.depthc & 4; if (wr && color && count > 6) { s_solid++; s_deep += !s_gorth; } GX_SetZMode(test || wr, test ? k_cmp[L.depthc >> 4 & 7] : GX_ALWAYS, wr); GX_SetColorUpdate(color); GX_SetAlphaUpdate(s_pf && color);
    u32 b0 = L.blend[0], cs = b0 & 31, cd = b0 >> 8 & 31; if (bl) { if (cs == 19 || cs == 20 || cd == 19 || cd == 20) { s_gfa = true; s_gconst = L.bcol[3]; } if ((b0 >> 5 & 7) == 4) GX_SetBlendMode(GX_BM_SUBTRACT, GX_BL_ONE, GX_BL_ONE, GX_LO_COPY); else GX_SetBlendMode(GX_BM_BLEND, k_fac(cs, true), k_fac(cd, false), GX_LO_COPY); } else GX_SetBlendMode(GX_BM_NONE, GX_BL_ONE, GX_BL_ZERO, GX_LO_COPY);
    if (sb && bl && sb->layer && !sb->sa) GX_SetBlendMode(GX_BM_BLEND, GX_BL_ONE, GX_BL_INVSRCCLR, GX_LO_COPY);       // black stands for see-through
    bool at = L.atest & 8; if (s_gcut) GX_SetAlphaCompare(GX_GEQUAL, 128, GX_AOP_AND, GX_ALWAYS, 0); else if (at) GX_SetAlphaCompare(k_cmp[L.atest & 7], clamp255(L.aref), GX_AOP_AND, GX_ALWAYS, 0); else GX_SetAlphaCompare(GX_ALWAYS, 0, GX_AOP_AND, GX_ALWAYS, 0); GX_SetZCompLoc(!(s_gcut || at));
    GX_SetNumChans(2); GX_SetNumIndStages(0); GX_SetNumTevStages(2); GX_SetChanCtrl(GX_COLOR0A0, GX_DISABLE, GX_SRC_REG, GX_SRC_VTX, GX_LIGHTNULL, GX_DF_NONE, GX_AF_NONE); GX_SetChanCtrl(GX_COLOR1A1, GX_DISABLE, GX_SRC_REG, GX_SRC_VTX, GX_LIGHTNULL, GX_DF_NONE, GX_AF_NONE);
    GX_SetNumTexGens(1); GX_SetTexCoordGen(GX_TEXCOORD0, GX_TG_MTX2x4, GX_TG_TEX0, GX_IDENTITY); GX_SetTevOrder(GX_TEVSTAGE0, GX_TEXCOORD0, s_pick ? GX_TEXMAP0 : GX_TEXMAP_NULL, GX_COLOR0A0); GX_SetTevOrder(GX_TEVSTAGE1, GX_TEXCOORDNULL, GX_TEXMAP_NULL, GX_COLOR1A1);
    GX_SetTevColorIn(GX_TEVSTAGE0, GX_CC_ZERO, s_pick ? GX_CC_TEXC : GX_CC_ZERO, GX_CC_RASC, GX_CC_ZERO); GX_SetTevAlphaIn(GX_TEVSTAGE0, GX_CA_ZERO, s_pick ? GX_CA_TEXA : GX_CA_ZERO, GX_CA_RASA, GX_CA_ZERO); GX_SetTevColorOp(GX_TEVSTAGE0, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV); GX_SetTevAlphaOp(GX_TEVSTAGE0, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
    GX_SetTevColorIn(GX_TEVSTAGE1, s_gneg ? GX_CC_CPREV : GX_CC_RASC, GX_CC_ZERO, GX_CC_ZERO, s_gneg ? GX_CC_RASC : GX_CC_CPREV); GX_SetTevAlphaIn(GX_TEVSTAGE1, GX_CA_RASA, GX_CA_ZERO, GX_CA_ZERO, GX_CA_APREV); GX_SetTevColorOp(GX_TEVSTAGE1, s_gneg ? GX_TEV_SUB : GX_TEV_ADD, GX_TB_ZERO, s_pick && s_gtx && !s_gtx->aonly && !s_gcut && s_psh->p.bent && s_psh->p.wide ? GX_CS_SCALE_4 : GX_CS_SCALE_2, GX_TRUE, GX_TEVPREV); GX_SetTevAlphaOp(GX_TEVSTAGE1, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_2, GX_TRUE, GX_TEVPREV);
    s_layer = 0; if (sb) big_tex(sb, GX_CLAMP); else if (s_pick) { gt_load(gt, s_pick, GX_TEXMAP0); if (s_pick2) { gt_load(gt2, s_pick2, GX_TEXMAP1); tev_two(s_psh->p.mode & 7, s_gfa ? 8 : s_psh->p.amode); } }
    { u32 m = 8; if (gt && s_pick) { m = gt->gw > gt->gh ? gt->gw : gt->gh; if (s_pick2 && gt2->gw > m) m = gt2->gw; if (s_pick2 && gt2->gh > m) m = gt2->gh; } else if (sb) m = 640; s_uvm = 60000.f / m; }
    GX_ClearVtxDesc(); GX_SetVtxDesc(GX_VA_POS, GX_DIRECT); GX_SetVtxDesc(GX_VA_CLR0, GX_DIRECT); GX_SetVtxDesc(GX_VA_CLR1, GX_DIRECT); GX_SetVtxDesc(GX_VA_TEX0, GX_DIRECT);
    GX_SetVtxAttrFmt(GX_VTXFMT6, GX_VA_POS, GX_POS_XYZ, GX_F32, 0); GX_SetVtxAttrFmt(GX_VTXFMT6, GX_VA_CLR0, GX_CLR_RGBA, GX_RGBA8, 0); GX_SetVtxAttrFmt(GX_VTXFMT6, GX_VA_CLR1, GX_CLR_RGBA, GX_RGBA8, 0); GX_SetVtxAttrFmt(GX_VTXFMT6, GX_VA_TEX0, GX_TEX_ST, GX_F32, 0); if (s_pick2) { GX_SetVtxDesc(GX_VA_TEX1, GX_DIRECT); GX_SetVtxAttrFmt(GX_VTXFMT6, GX_VA_TEX1, GX_TEX_ST, GX_F32, 0); }
#ifdef PROF
    if (ns && !s_sure) { static const void *was[32]; static int nw; int k = 0; while (k < nw && was[k] != L.ps.prog) k++; if (k == nw && nw < 32) { was[nw++] = L.ps.prog; for (int i = 0; i < s_psh->ncf; i++) if (s_psh->cf[i].type == C_TEX) for (u32 q = 0; q < s_psh->cf[i].n; q++) { Tex *t = &s_psh->cf[i].t[q]; Surf *f = &L.tex[1][t->unit]; SYS_Report("UNSURE %p n%u: op %x simple %d unit %d in %d%d%d%d out %d%d%d%d %08x %ux%u f%02x dim %d depth %d map %08x\n", L.ps.prog, (unsigned)count, t->op, t->simple, t->unit, t->in[0], t->in[1], t->in[2], t->in[3], t->out[0], t->out[1], t->out[2], t->out[3], (unsigned)f->img, f->w, f->h, f->fmt, f->dim, f->depth, (unsigned)f->map); } } }
    { static const void *seen[96]; static int ns; int k = 0; while (k < ns && seen[k] != L.ps.prog) k++; if (k == ns && ns < 96 && s_sure && color && s_pick) { seen[ns++] = L.ps.prog; Surf *f = s_pick ? &L.tex[1][s_pick->unit] : NULL; float a[4] = { 0 }, b[4] = { 0 }; if (s_pick) { corner(cv[0], k_white, b); corner(cv[0], k_black, a); }
        SYS_Report("PICK %p n%u of %d reads: unit %d %ux%u f%02x map %08x -> gx %ux%u f%x mips %d; cut %d pure %d bent %d flat %d a %.3f b %.3f; white %.2f %.2f %.2f %.2f black %.2f %.2f %.2f %.2f\n", L.ps.prog, (unsigned)count, ns, s_pick ? s_pick->unit : -1, f ? f->w : 0, f ? f->h : 0, f ? f->fmt : 0, f ? (unsigned)f->map : 0, gt ? gt->gw : 0, gt ? gt->gh : 0, gt ? gt->fmt : 0, gt ? gt->mips : 0, s_gcut, s_psh->p.pure, s_psh->p.bent, s_gorth, s_ga, s_gb, b[0], b[1], b[2], b[3], a[0], a[1], a[2], a[3]); } }
#endif
    cc_draw(ix, base, count); fifo_wait(); s_gdraws++; memset(s_vi, 255, sizeof s_vi);
    u32 tr0 = s_gtris; if (rep_draw(mode, count, type, ix, base, inst, w0, z0, w1, z1)) { s_lin.on = false; if (s_gtris == tr0 && !s_gorth) zz->rest = s_slow ? 1 : 2; return; } s_lin.on = false; memset(s_vi, 255, sizeof s_vi);
    GX_Begin(GX_TRIANGLES, GX_VTXFMT6, 3); for (int i = s_pick2 ? 27 : 21; i--; ) wgPipe->U32 = 0; GX_End();       // sends the state; no area
    (void)Z(12); lin_start(count, type, ix, base, inst, true);
    s_tri = gtri; TIMED(3, primitives(mode, count, type, ix, base, inst)); s_tri = tri; s_lin.on = false;
#ifdef FTRACE
    probe("draw", L.cb[0].img);
#endif
    if (s_gtris == tr0 && !s_gorth) zz->rest = s_slow ? 1 : 2;
#ifdef PROF
    if (s_pick2 && s_psh->p.sel2) { static u32 told; static const void *seen[40]; u32 q = 0; while (q < told && seen[q] != gt2->img) q++; if (q == told && told < 40) { seen[told++] = gt2->img;
        PVtx w = c3[0]; w.lit = false; light_(&w); Tx *x = &s_tx[1][s_pick2->unit]; if (!x->ok) tx_bind(1, s_pick2->unit); const Lv *l = &x->l[0]; float fu = w.u2 - floorf(w.u2), fv = w.v2 - floorf(w.v2), f[6]; fetch(x, l, fu * l->w, fv * l->h, 0, f); f[4] = 0; f[5] = 1;
        u32 gu = fu * gt2->gw, gv = fv * gt2->gh, off = gt2->fmt == GX_TF_I8 ? (gv >> 2) * ((gt2->gw + 7) & ~7) * 4 + (gu >> 3) * 32 + (gv & 3) * 8 + (gu & 7) : 0;
        SYS_Report("SEE2 %p mode %d sel %d: tex %08x f%02x map %08x kind %d gx f%x %ux%u mips %d lo %.2f hi %.2f; uv %.3f %.3f: soft %.2f %.2f %.2f %.2f gx %.2f; cm %08x ca %08x uv1 %.3f %.3f; srgb %d\n", L.ps.prog, s_psh->p.mode, s_psh->p.sel2, (unsigned)gt2->img, gt2->sfmt, (unsigned)gt2->map, x->kind, gt2->fmt, gt2->gw, gt2->gh, gt2->mips, gt2->lo[s_psh->p.sel2 - 1], gt2->hi[s_psh->p.sel2 - 1], w.u2, w.v2, f[x->m[0]], f[x->m[1]], f[x->m[2]], f[x->m[3]], ((u8 *)gt2->gx)[off] / 255.f, (unsigned)w.cm, (unsigned)w.ca, w.u, w.v, s_gsrgb); } }
    TRACE("  drawn %u of %u: flat %d div %d a %f b %f nudge %g; p %f %f %f %f; cut %d bent %d\n", (unsigned)(s_gtris - tr0), (unsigned)count, s_gorth, s_gdiv, s_ga, s_gb, s_gz, c3[0].p[0], c3[0].p[1], c3[0].p[2], c3[0].p[3], s_gcut, s_psh->p.bent);
#endif
#ifdef PROF
    { static u32 was, told; if (s_gbad > was && told++ < 24) SYS_Report("OFFZ %p n%u: %u corners, a %f b %f w %f..%f z %f..%f\n", L.ps.prog, (unsigned)count, (unsigned)(s_gbad - was), s_ga, s_gb, w0, w1, z0, z1); was = s_gbad; }
#endif
}
static void gx_stat(void) {
#ifdef PROF
    SYS_Report("PICKS new %u pushed out %u undecided %u, shaders new %u\n", (unsigned)s_pkn[0], (unsigned)s_pkn[1], (unsigned)s_pkn[2], (unsigned)s_shgen); memset(s_pkn, 0, sizeof s_pkn);
#endif
#ifdef PROF
    if (s_gdraws) { char b[400]; int k = 0; b[0] = 0; for (int i = 0; i < 32; i++) if (s_no[i][0]) k += snprintf(b + k, sizeof b - k, " %d:%u/%u", i, (unsigned)s_no[i][0], (unsigned)s_no[i][1]); SYS_Report("NOT KEPT why:draws/corners%s; room %u KB\n", b, s_rheap ? (unsigned)xheap_used(s_rheap, &(unsigned){ 0 }) >> 10 : 0); memset(s_no, 0, sizeof s_no); }
    if (s_gdraws) SYS_Report("VTIME fetch %u shader %u light %u ms, gtri draws %u ms; %u vertices; triangles %u: outside %u, backs %u, tiny %u; early %u\n", (unsigned)PPCTicksToMs(s_vt[0]), (unsigned)PPCTicksToMs(s_vt[1]), (unsigned)PPCTicksToMs(s_vt[2]), (unsigned)PPCTicksToMs(s_vt[3]), (unsigned)s_nvs, (unsigned)s_vn[0], (unsigned)s_vn[1], (unsigned)s_vn[2], (unsigned)s_vn[3], (unsigned)s_nout); s_nout = 0; memset(s_vt, 0, sizeof s_vt); memset(s_vn, 0, sizeof s_vn);
#endif
#ifdef PROF
    for (int i = 0; i < 32; i++) if (s_cno[i]) { SYS_Report("CHUNK no %d: %u\n", i, (unsigned)s_cno[i]); s_cno[i] = 0; }
#endif
    if (s_ckn) LOG("  terrain: %u corners in %u pages", (unsigned)s_ckn, (unsigned)s_ckp); s_ckn = s_ckp = 0;
    u32 n = 0, b = 0, sv = 0; for (int i = 0; i < NGT; i++) if (s_gt[i].gx) n++, b += s_gt[i].size; for (int i = 0; i < 6; i++) sv += s_big[i].save != NULL; if (s_gdraws) LOG("  GX: %u draws, %u triangles, %u off depth, %u formulas, textures %u ms, read back %u ms, waited for the GPU %u ms, %u corners; holds %u textures %u KB, %u copies; colours %u same %u kept %u new; kept: %u drawn %u unseen %u made %u corners %u no room %u triangles", (unsigned)s_gdraws, (unsigned)s_gtris, (unsigned)s_gbad, (unsigned)s_gfit, (unsigned)PPCTicksToMs(s_gtex), (unsigned)PPCTicksToMs(s_gpull), (unsigned)PPCTicksToMs(s_gwait), (unsigned)s_nvs, (unsigned)n, (unsigned)b >> 10, (unsigned)sv, (unsigned)s_csame, (unsigned)s_chit, (unsigned)s_cmiss, (unsigned)s_rst[0], (unsigned)s_rst[1], (unsigned)s_rst[2], (unsigned)s_rst[3], (unsigned)s_rst[4], (unsigned)s_rst[5]); memset(s_rst, 0, sizeof s_rst); s_csame = s_chit = s_cmiss = 0; s_gdraws = s_gtris = s_gbad = s_gfit = 0; s_gtex = s_gpull = s_gwait = 0; s_nvs = 0; }

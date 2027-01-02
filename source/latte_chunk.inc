// ---- terrain straight from the title's memory ------------------------------------------------
// Minecraft keeps its landscape as corners of 16 bytes, which the Wii's GPU can read as they lie there:
//    0 s16 x, y, z in 1/1024    6 u16 colour 5-6-5 with the top bit flipped    8 s16 u, v in 1/8192
//   12 u8  light of the sky, of lamps (where in the light map)    14 s16 to be added to x, the same all over a chunk
// Red comes from a ramp: the colour read as a signed number is a straight line in it, which is how the title's own
// shader gets it, too. So nothing is worked out per corner here; the GPU is told, page by page, where they are.
// Its other things (clouds, animals, what one holds; 32 bytes a corner: f32 x, y, z, u, v, colour, normal, s16 light) it
// makes up anew for each picture: those are sent along, and the GPU does the rest, the light from two sides included.
static struct { u32 key, frame; bool on; Mtx e; int xo; } s_ck; static int s_ckk; static u32 s_ckn, s_ckp;      // which of the three; the state the GPU is in; corners and pages so far
static struct { const u8 *img; u32 sum; u8 px[16 * 16 * 4] __attribute__((aligned(32))); } *s_lmap; static u8 *s_ramp; static u32 s_lmn;
static u8 *s_ckdl; enum { CKFULL = 252, CKDL = (3 + CKFULL * 5 + 31) & ~31 };                      // a whole page's worth of quads, as a list the GPU fetches itself
static u32 s_ckidx[320] __attribute__((aligned(32)));                                          // the numbers 0-255, five times each
static void chunk_end(void) {
    if (!s_ck.on) return; s_ck.on = false; GXColor k = { 0, 0, 0, 0 };
    GX_SetFog(GX_FOG_NONE, 0, 1, .1f, 1, k); GX_SetNumTexGens(1); GX_SetChanCtrl(GX_COLOR0A0, GX_DISABLE, GX_SRC_REG, GX_SRC_VTX, GX_LIGHTNULL, GX_DF_NONE, GX_AF_NONE); GX_ClearVtxDesc();
}
static int chunk_is(void) {                                      // the shaders this is made for? 0 terrain, 1 other things, 2 those with light from the side; -1 none
    static const Sh *v, *p; static u32 vs, ps; static int is; if (v == s_vsh && p == s_psh && vs == s_vsh->sum && ps == s_psh->sum) return is;
    v = s_vsh; p = s_psh; vs = v->sum; ps = p->sum; is = -1; if (L.ps.size < 0x220 || cmix(7, L.ps.prog, 0x220) != 0x2468ec45) return is;
    if (L.vs.size == 1056) { u32 h = cmix(7, L.vs.prog, 1024); is = h == 0x5954e87e ? 0 : h == 0xac23d402 ? 1 : -1; } else if (L.vs.size == 1440 && cmix(7, L.vs.prog, 1408) == 0xafeb4d6b) is = 2; return is;
}
static void *chunk_light(void) {                                 // the light map, 16 x 16; the last few stay, the GPU may still read them
    const Surf *s = &L.tex[0][0]; if (!s->img || s->w != 16 || s->h != 16) return NULL; u32 h = cmix(7, s->img, 16 * s->pitch * 4);
    for (int i = 0; i < 4; i++) if (s_lmap[i].img == s->img && s_lmap[i].sum == h) return s_lmap[i].px;
    if (!s_tx[0][0].ok) tx_bind(0, 0); const Tx *x = &s_tx[0][0]; int n = s_lmn++ & 3; s_lmap[n].img = s->img; s_lmap[n].sum = h; u8 *d = s_lmap[n].px;
    for (int j = 0; j < 16; j++) for (int i = 0; i < 16; i++) { float f[6]; fetch(x, &x->l[0], i, j, 0, f); f[4] = 0; f[5] = 1; u8 *q = d + ((j >> 2) * 4 + (i >> 2)) * 64 + ((j & 3) * 4 + (i & 3)) * 2; q[0] = 255; q[1] = clamp255(f[x->m[0]]); q[32] = clamp255(f[x->m[1]]); q[33] = clamp255(f[x->m[2]]); }
    DCFlushRange(d, 1024); GX_InvalidateTexAll(); return d;
}
static void chunk_mtx(int xo) {
    Mtx e; memcpy(e, s_ck.e, sizeof e); for (int i = 0; i < 3; i++) e[i][3] += e[i][0] * xo; GX_LoadPosMtxImm(e, GX_PNMTX0); s_ck.xo = xo;
}
#ifdef PROF
static u32 s_cno[32]; static bool cno(int i) { s_cno[i]++; static u32 told; if (i > 20 && told++ < 12) { for (u32 k = 0; k < s_nat; k++) SYS_Report("CNO at %u buffer %u type %u format %x mask %x\n", (unsigned)s_at[k].a->offset, (unsigned)s_at[k].a->buffer, (unsigned)s_at[k].a->type, (unsigned)s_at[k].a->format, (unsigned)s_at[k].a->mask); SYS_Report("CNO %d: vs %p size %u ps %p size %u nat %u; p %p stride %u size %u\n", i, L.vs.prog, (unsigned)L.vs.size, L.ps.prog, (unsigned)L.ps.size, (unsigned)s_nat, L.ab[0].p, (unsigned)L.ab[0].stride, (unsigned)L.ab[0].size); } return false; }
#define CNO(i) cno(i)
#else
#define CNO(i) false
#endif
// Light from two sides: the GPU's own.
static void chunk_lamps(const V (*C)[4], const float (*mv)[4]) {
    Mtx n; memset(n, 0, sizeof n); float l = 0; for (int r = 0; r < 3; r++) l += mv[r][0] * mv[r][0]; l = l > 0 ? 1 / sqrtf(l) : 1; for (int r = 0; r < 3; r++) for (int c = 0; c < 3; c++) n[r][c] = mv[r][c] * l; GX_LoadNrmMtxImm(n, GX_PNMTX0);
    static u32 was; u32 h = cmix(7, C[18], 80); if (h == was && s_ck.on) return; was = h;
    for (int i = 0; i < 2; i++) { GXLightObj o; const V *d = C[18 + i], *c = C[20 + i]; GXColor k = { clamp255(c[0].f), clamp255(c[1].f), clamp255(c[2].f), clamp255(c[3].f) }; GX_InitLightPos(&o, d[0].f * 1e6f, d[1].f * 1e6f, d[2].f * 1e6f); GX_InitLightColor(&o, k); GX_InitLightAttn(&o, 1, 0, 0, 1, 0, 0); GX_LoadLightObj(&o, GX_LIGHT0 << i); }
    GXColor a = { clamp255(C[22][0].f), clamp255(C[22][1].f), clamp255(C[22][2].f), clamp255(C[22][3].f) }; GX_SetChanAmbColor(GX_COLOR0A0, a);
}
static bool chunk_state(void) {
    const V (*C)[4] = L.ur[0], (*K)[4] = L.ur[1]; float m[4][4];
    bool flat = C[11][3].f == 1 && !C[10][3].f && !C[9][3].f && !C[8][3].f;          // no perspective: figures in menus
    if (K[3][3].f != 0 || (!flat && (fabsf(C[11][3].f) > 1e-6f || fabsf(C[10][3].f) < 1e-6f)) || !s_nat) return CNO(1);
    float mv[4][4]; int kd = s_ckk;
    for (int r = 0; r < 4; r++) for (int c = 0; c < 4; c++) { if (!kd) mv[r][c] = C[c][r].f; else { float q = 0; for (int k = 0; k < 4; k++) q += C[k][r].f * C[4 + c][k].f; mv[r][c] = q; } }
    if (kd && (C[16][0].f > 0 || C[16][1].f > 0)) return CNO(7);                                    // more light than the corners say
    for (int r = 0; r < 4; r++) for (int c = 0; c < 4; c++) { float q = 0; for (int k = 0; k < 4; k++) q += C[8 + k][r].f * mv[k][c]; m[r][c] = q; }
    if (!kd) for (int r = 0; r < 4; r++) m[r][3] += m[r][1] * C[18][1].f + m[r][2] * C[18][2].f;
    for (int k = 0; k < 4; k++) { s_ck.e[0][k] = m[0][k]; s_ck.e[1][k] = m[1][k]; s_ck.e[2][k] = flat ? m[2][k] : -m[3][k]; }
    // All else is the same for hundreds of draws in a row.
    u32 h = cmix(7 + kd, &L.cb[0], sizeof(Surf)); if (kd) h = cmix(h, C[12], 64); h = cmix(h, &L.db, sizeof(Surf)); h = cmix(h, C[8], 64); h = cmix(h, C[17], 16); h = cmix(h, K[0], 32); h = cmix(h, L.vp, 24); h = cmix(h, L.sc, 16);
    h = cmix(h, L.blend, 4); h = cmix(h, &L.colorc, 4); h = cmix(h, &L.atest, 4); h = cmix(h, &L.aref, 4); h = cmix(h, &L.poly, 4); h = cmix(h, &L.depthc, 4); h = cmix(h, &L.mask, 4); h = cmix(h, L.poff, 16); h = cmix(h, &L.tex[1][0], sizeof(Surf)); h = cmix(h, L.smp[1][0], 12); h = cmix(h, &L.tex[0][0], sizeof(Surf));
    if (s_ck.on && s_ck.key == h && s_ck.frame == s_frame) { if (kd == 2) chunk_lamps(C, mv); return true; }
    bool depth = L.db.img && L.depthc & 6, color = (L.colorc >> 4 & 7) != 1 && (L.mask & 15) && (L.ps.cbmask & 15), bl = L.colorc >> 8 & 1; if (!depth && !color) return CNO(2);
    const Tex *tx = NULL; for (int i = 0; i < s_psh->ncf && !tx; i++) if (s_psh->cf[i].type == C_TEX && s_psh->cf[i].n) tx = &s_psh->cf[i].t[0]; if (!tx || tx->unit || big_find(L.tex[1][0].img)) return CNO(3);
    if (!s_lmap) {
        s_lmap = xheap_alloc(s_heap, 4 * sizeof *s_lmap + 1056 + CKDL, 32); if (!s_lmap) return CNO(4); memset(s_lmap, 0, 4 * sizeof *s_lmap); s_ramp = (u8 *)(((u32)(s_lmap + 4) + 31) & ~31);
        for (int y = 0; y < 4; y++) for (int x = 0; x < 256; x++) s_ramp[(x >> 3) * 32 + y * 8 + (x & 7)] = x; DCFlushRange(s_ramp, 1024);
        u8 *q = (u8 *)s_ckidx; for (int i = 0; i < 256; i++) for (int k = 0; k < 5; k++) *q++ = i;
        s_ckdl = s_ramp + 1024; memset(s_ckdl, 0, CKDL); s_ckdl[0] = GX_QUADS | GX_VTXFMT3; s_ckdl[2] = CKFULL; memcpy(s_ckdl + 3, s_ckidx, CKFULL * 5); DCFlushRange(s_ckdl, CKDL);
    }
    void *lm = chunk_light(); GTex *gt = lm ? gt_get(0, gt_key(tx, 0, 0)) : NULL; if (!gt || gt->aonly) return CNO(5);
    if (s_ck.frame != s_frame) { s_ck.frame = s_frame; GX_DrawDone(); vm_gpu_done(); }
    s_vsx = L.vp[2] / 2 * 640 / L.cb[0].w; s_vox = (L.vp[0] + L.vp[2] / 2) * 640 / L.cb[0].w; s_vsy = -L.vp[3] / 2 * GH / L.cb[0].h; s_voy = (L.vp[1] + L.vp[3] / 2) * GH / L.cb[0].h; s_vsz = (L.vp[5] - L.vp[4]) / 2;
    int x0 = L.sc[0] * 640 / L.cb[0].w, y0 = L.sc[1] * GH / L.cb[0].h, x1 = ((L.sc[0] + L.sc[2]) * 640 + L.cb[0].w - 1) / L.cb[0].w, y1 = ((L.sc[1] + L.sc[3]) * GH + L.cb[0].h - 1) / L.cb[0].h; if (x1 > 640) x1 = 640; if (y1 > GH) y1 = GH; if (x0 >= x1 || y0 >= y1) return CNO(6);
    big_bind(&L.cb[0]); if (depth) big_depth(L.db.img); s_gsrgb = L.cb[0].flags & 4;
    float a = flat ? 0 : C[10][2].f / C[10][3].f, b = C[11][2].f; a += s_vsz ? s_poff / s_vsz : 0; Mtx44 p; memset(p, 0, sizeof p); p[0][0] = p[1][1] = 1; p[2][2] = (1 - a) / 2; p[2][3] = b / 2; p[3][2] = -1; if (flat) { p[2][2] = .5f; p[2][3] = (s_vsz ? s_poff / s_vsz : 0) / 2 - .5f; p[3][2] = 0; p[3][3] = 1; } GX_LoadProjectionMtx(p, flat ? GX_ORTHOGRAPHIC : GX_PERSPECTIVE);
    GX_SetCurrentMtx(GX_PNMTX0); GX_SetViewport(s_vox - s_vsx, s_voy + s_vsy, s_vsx * 2, -s_vsy * 2, L.vp[4], L.vp[5]); GX_SetScissor(x0, y0, x1 - x0, y1 - y0);
    bool cw = L.poly >> 2 & 1, cf = L.poly & 1, cb = L.poly & 2; GX_SetCullMode(cf && cb ? GX_CULL_ALL : !cf && !cb ? GX_CULL_NONE : cf == cw ? GX_CULL_FRONT : GX_CULL_BACK);
    bool test = depth && L.depthc & 2, wr = depth && L.depthc & 4, at = L.atest & 8; GX_SetZMode(test || wr, test ? k_cmp[L.depthc >> 4 & 7] : GX_ALWAYS, wr); GX_SetColorUpdate(color); GX_SetAlphaUpdate(s_pf && color);
    if (at) GX_SetAlphaCompare(k_cmp[L.atest & 7], clamp255(L.aref), GX_AOP_AND, GX_ALWAYS, 0); else GX_SetAlphaCompare(GX_ALWAYS, 0, GX_AOP_AND, GX_ALWAYS, 0); GX_SetZCompLoc(!at);
    u32 b0 = L.blend[0]; if (bl) GX_SetBlendMode(GX_BM_BLEND, k_fac(b0 & 31, true), k_fac(b0 >> 8 & 31, false), GX_LO_COPY); else GX_SetBlendMode(GX_BM_NONE, GX_BL_ONE, GX_BL_ZERO, GX_LO_COPY);
    GX_SetNumChans(1); GX_SetNumIndStages(0); GX_SetChanCtrl(GX_COLOR0A0, GX_DISABLE, GX_SRC_REG, GX_SRC_VTX, GX_LIGHTNULL, GX_DF_NONE, GX_AF_NONE);
    if (kd == 2) { s_ck.on = false; chunk_lamps(C, mv); GX_SetChanCtrl(GX_COLOR0A0, GX_ENABLE, GX_SRC_REG, GX_SRC_VTX, GX_LIGHT0 | GX_LIGHT1, GX_DF_CLAMP, GX_AF_NONE); }
    if (kd) { Mtx t; memset(t, 0, sizeof t); for (int r = 0; r < 2; r++) { t[r][0] = C[12][r].f; t[r][1] = C[13][r].f; t[r][3] = C[15][r].f; } GX_LoadTexMtxImm(t, GX_TEXMTX0, GX_MTX2x4); GX_SetTexCoordGen(GX_TEXCOORD0, GX_TG_MTX2x4, GX_TG_TEX0, GX_TEXMTX0); }
    GX_SetNumTexGens(kd ? 2 : 3); for (int i = kd ? 1 : 0; i < 2; i++) GX_SetTexCoordGen(GX_TEXCOORD0 + i, GX_TG_MTX2x4, GX_TG_TEX0 + i, GX_IDENTITY);
    Mtx r; memset(r, 0, sizeof r); r[0][0] = 127.5f / 256; r[0][3] = 128 / 256.f; r[1][3] = .5f; GX_LoadTexMtxImm(r, GX_TEXMTX2, GX_MTX2x4); GX_SetTexCoordGen(GX_TEXCOORD2, GX_TG_MTX2x4, GX_TG_TEX2, GX_TEXMTX2);
    gt_load(gt, tx, GX_TEXMAP0); u32 sm = L.smp[1][tx->su][0]; GXTexObj o;
    if (!(sm >> 9 & 7)) { static const u8 wm[8] = { GX_REPEAT, GX_MIRROR, GX_CLAMP, GX_MIRROR, GX_CLAMP, GX_MIRROR, GX_CLAMP, GX_MIRROR }; bool mip = gt->mips > 1; GX_InitTexObj(&o, gt->gx, gt->gw, gt->gh, gt->fmt, wm[sm & 7], wm[sm >> 3 & 7], mip); GX_InitTexObjLOD(&o, mip ? GX_NEAR_MIP_LIN : GX_NEAR, GX_NEAR, 0, mip ? gt->mips - 1 : 0, 0, GX_FALSE, mip, GX_ANISO_1); GX_LoadTexObj(&o, GX_TEXMAP0); }      // blocks have hard texels
    GX_InitTexObj(&o, lm, 16, 16, GX_TF_RGBA8, GX_REPEAT, GX_REPEAT, GX_FALSE); GX_LoadTexObj(&o, GX_TEXMAP1); GX_InitTexObj(&o, s_ramp, 256, 4, GX_TF_I8, GX_CLAMP, GX_CLAMP, GX_FALSE); GX_LoadTexObj(&o, GX_TEXMAP2); s_begin = true;
    // colour, red from the ramp; times texture; times light; times the title's own factor
    GXColor k0 = { clamp255(K[0][0].f), clamp255(K[0][1].f), clamp255(K[0][2].f), clamp255(K[0][3].f) }, k1 = { 255, 0, 0, 0 }; bool mul = *(u32 *)&k0 != ~0u; GX_SetTevKColor(GX_KCOLOR0, k0); GX_SetTevKColor(GX_KCOLOR1, k1); GX_SetNumTevStages(mul ? 4 : 3);
    GX_SetTevOrder(GX_TEVSTAGE0, GX_TEXCOORD2, GX_TEXMAP2, GX_COLOR0A0); GX_SetTevKColorSel(GX_TEVSTAGE0, GX_TEV_KCSEL_K1); GX_SetTevColorIn(GX_TEVSTAGE0, GX_CC_RASC, GX_CC_TEXC, GX_CC_KONST, GX_CC_ZERO); GX_SetTevAlphaIn(GX_TEVSTAGE0, GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO);
    if (kd) {
        GX_SetTevOrder(GX_TEVSTAGE0, GX_TEXCOORDNULL, GX_TEXMAP_NULL, GX_COLOR0A0); GX_SetTevColorIn(GX_TEVSTAGE0, GX_CC_ZERO, GX_CC_ZERO, GX_CC_ZERO, GX_CC_RASC); GX_SetTevAlphaIn(GX_TEVSTAGE0, GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_RASA);
    }
    GX_SetTevOrder(GX_TEVSTAGE1, GX_TEXCOORD0, GX_TEXMAP0, GX_COLORNULL); GX_SetTevColorIn(GX_TEVSTAGE1, GX_CC_ZERO, GX_CC_TEXC, GX_CC_CPREV, GX_CC_ZERO); if (kd) GX_SetTevAlphaIn(GX_TEVSTAGE1, GX_CA_ZERO, GX_CA_TEXA, GX_CA_APREV, GX_CA_ZERO); else GX_SetTevAlphaIn(GX_TEVSTAGE1, GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_TEXA);
    GX_SetTevOrder(GX_TEVSTAGE2, GX_TEXCOORD1, GX_TEXMAP1, GX_COLORNULL); GX_SetTevColorIn(GX_TEVSTAGE2, GX_CC_ZERO, GX_CC_TEXC, GX_CC_CPREV, GX_CC_ZERO); GX_SetTevAlphaIn(GX_TEVSTAGE2, GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_APREV);
    GX_SetTevOrder(GX_TEVSTAGE3, GX_TEXCOORDNULL, GX_TEXMAP_NULL, GX_COLORNULL); GX_SetTevKColorSel(GX_TEVSTAGE3, GX_TEV_KCSEL_K0); GX_SetTevKAlphaSel(GX_TEVSTAGE3, GX_TEV_KASEL_K0_A); GX_SetTevColorIn(GX_TEVSTAGE3, GX_CC_ZERO, GX_CC_KONST, GX_CC_CPREV, GX_CC_ZERO); GX_SetTevAlphaIn(GX_TEVSTAGE3, GX_CA_ZERO, GX_CA_KONST, GX_CA_APREV, GX_CA_ZERO);
    for (int i = 0; i < 4; i++) { GX_SetTevColorOp(GX_TEVSTAGE0 + i, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV); GX_SetTevAlphaOp(GX_TEVSTAGE0 + i, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV); }
    // Fog: the shader mixes by a straight line, or a power of e, of the distance; the GPU has both.
    GXColor fc = { clamp255(K[1][0].f), clamp255(K[1][1].f), clamp255(K[1][2].f), 0 }; float n = p[2][3] / (p[2][2] - 1), f = fabsf(p[2][2]) > 1e-7f ? p[2][3] / p[2][2] : 1e6f, fx = C[17][0].f, fy = C[17][1].f, md = C[17][2].f, un = fabsf(C[10][3].f);
    if (flat) GX_SetFog(GX_FOG_NONE, 0, 1, .1f, 1, fc); else if (md == 1 && fy > 0) GX_SetFog(GX_FOG_PERSP_LIN, (fx - 1 / fy) * un, fx * un, n, f, fc); else if (md == 2 && fx > 0) GX_SetFog(GX_FOG_PERSP_EXP, 0, 5.5452f / fx * un, n, f, fc); else GX_SetFog(GX_FOG_NONE, 0, 1, .1f, 1, fc);
    GX_ClearVtxDesc();
    GX_SetVtxAttrFmt(GX_VTXFMT3, GX_VA_POS, GX_POS_XYZ, GX_S16, 10); GX_SetVtxAttrFmt(GX_VTXFMT3, GX_VA_CLR0, GX_CLR_RGB, GX_RGB565, 0); GX_SetVtxAttrFmt(GX_VTXFMT3, GX_VA_TEX0, GX_TEX_ST, GX_S16, 13); GX_SetVtxAttrFmt(GX_VTXFMT3, GX_VA_TEX1, GX_TEX_ST, GX_U8, 8); GX_SetVtxAttrFmt(GX_VTXFMT3, GX_VA_TEX2, GX_TEX_S, GX_S16, 15);
    if (kd) {
        GX_SetVtxDesc(GX_VA_POS, GX_DIRECT); GX_SetVtxDesc(GX_VA_CLR0, GX_DIRECT); GX_SetVtxDesc(GX_VA_TEX0, GX_DIRECT); GX_SetVtxDesc(GX_VA_TEX1, GX_DIRECT); if (kd == 2) GX_SetVtxDesc(GX_VA_NRM, GX_DIRECT);
        GX_SetVtxAttrFmt(GX_VTXFMT4, GX_VA_POS, GX_POS_XYZ, GX_F32, 0); GX_SetVtxAttrFmt(GX_VTXFMT4, GX_VA_NRM, GX_NRM_XYZ, GX_S8, 0); GX_SetVtxAttrFmt(GX_VTXFMT4, GX_VA_CLR0, GX_CLR_RGBA, GX_RGBA8, 0); GX_SetVtxAttrFmt(GX_VTXFMT4, GX_VA_TEX0, GX_TEX_ST, GX_F32, 0); GX_SetVtxAttrFmt(GX_VTXFMT4, GX_VA_TEX1, GX_TEX_ST, GX_S16, 8);
    }
    GX_InvVtxCache(); s_ck.on = true; s_ck.key = h; s_gver++; return true;
}
static const u8 k_ckva[5] = { GX_VA_POS, GX_VA_CLR0, GX_VA_TEX0, GX_VA_TEX1, GX_VA_TEX2 }, k_ckof[5] = { 0, 6, 8, 12, 6 };
static void chunk_loose(const u8 (*q)[64], u32 n) {             // quads that lie across two pages: sent as they are
    if (!n) return; for (int i = 0; i < 5; i++) GX_SetVtxDesc(k_ckva[i], GX_DIRECT); GX_Begin(GX_QUADS, GX_VTXFMT3, n * 4);
    for (u32 i = 0; i < n * 4; i++) { const u16 *v = (const u16 *)(q[0] + i * 16); wgPipe->U32 = *(u32 *)v; wgPipe->U32 = *(u32 *)(v + 2); wgPipe->U32 = *(u32 *)(v + 4); wgPipe->U16 = v[6]; wgPipe->U16 = v[3]; } GX_End();
}
static bool chunk_at(void) {                                     // are the corners laid out as above?
    static const u8 of[5] = { 0, 12, 20, 24, 28 }, ty[5] = { 0x11, 0x0d, 0x0a, 0x0a, 0x07 }; if (s_nat != 4 + (s_ckk == 2)) return false;
    for (u32 i = 0; i < s_nat; i++) { const GX2AttribStream *a = s_at[i].a; int k = 0; while (k < 5 && of[k] != a->offset) k++; if (k == 5 || a->buffer || a->type || ((a->format & 31) != ty[k] && (k || (a->format & 31) != 0x13))) return false; } return true;
}
// A piece of terrain is a cube of 16 blocks. About one in six handed in lies wholly outside the picture: not sent, and
// its corners need not even be in memory.
static bool chunk_out(const u8 *p, u32 count) {
    int x = *(const s16 *)(p + 14); if (*(const s16 *)(p + count * 16 - 2) != x || *(const s16 *)(p + (count / 2 & ~3) * 16 + 14) != x) return false;
    bool persp = fabsf(L.ur[0][11][3].f) < 1e-6f; u32 f = 31;
    for (int i = 0; i < 8; i++) { float q[3] = { x + (i & 1 ? 17 : -1), i & 2 ? 17 : -1, i & 4 ? 17 : -1 }, c[3]; for (int r = 0; r < 3; r++) c[r] = s_ck.e[r][0] * q[0] + s_ck.e[r][1] * q[1] + s_ck.e[r][2] * q[2] + s_ck.e[r][3];
        float w = persp ? -c[2] : 1; f &= (c[0] > w) | (c[0] < -w) << 1 | (c[1] > w) << 2 | (c[1] < -w) << 3 | (w < 0) << 4; }
    return f != 0;
}
static void chunk_pages(const u8 *p, u32 count) {
    if (chunk_out(p, count)) return; fifo_wait(); s_solid++; s_deep++; s_gdraws++; s_gtris += count / 2; s_ckn += count;
    static u8 loose[32][64]; u32 nl = 0, at[33]; int xo = *(const s16 *)(p + 14); chunk_mtx(xo); bool idx = false;
    while (count) {                                              // 32 pages at a time
        u32 off = (u32)p & 4095, n = (32 * 4096 - off) / 16 & ~3; if (n > count) n = count; s_ckp += (off + n * 16 + 4095) / 4096;
        if (!vm_gpu(p, n * 16, at)) { GX_DrawDone(); vm_gpu_done(); GX_InvVtxCache(); if (!vm_gpu(p, n * 16, at)) return; }
        for (u32 a = off & ~31, e = off + n * 16; a < e; a += 32) asm volatile("dcbst 0,%0" :: "r"(at[a >> 12] + (a & 4095))); asm volatile("sync");
        for (u32 i = 0; i < n; ) {
            u32 o = off + i * 16, pg = o >> 12, r = (4096 - (o & 4095)) / 16; if (r > n - i) r = n - i; if (r > 252) r = 252; r &= ~3;      // number 255 tells the GPU to leave a corner out
             const u8 *v = p + i * 16; int x = *(const s16 *)(v + 14);
            if (r && *(const s16 *)(v + r * 16 - 2) != x) { u32 k = 4; while (k < r && *(const s16 *)(v + k * 16 + 14) == x) k += 4; r = k; }      // two chunks in one page
            if (x != xo) { chunk_loose(loose, nl); idx = idx && !nl; nl = 0; chunk_mtx(xo = x); }
            if (!r) { memcpy(loose[nl++], v, 64); i += 4; if (nl == 32) { chunk_loose(loose, nl); nl = 0; idx = false; } continue; }
            if (!idx) { idx = true; for (int k = 0; k < 5; k++) GX_SetVtxDesc(k_ckva[k], GX_INDEX8); }
            u8 *q = (u8 *)at[pg] + (o & 4095); for (int k = 0; k < 5; k++) GX_SetArray(k_ckva[k], q + k_ckof[k], 16);
            i += r; if (r == CKFULL) { GX_CallDispList(s_ckdl, CKDL); continue; }
            GX_Begin(GX_QUADS, GX_VTXFMT3, r); for (u32 k = 0, e = r / 4 * 5; k < e; k++) wgPipe->U32 = s_ckidx[k]; GX_End();
        }
        p += n * 16; count -= n;
    }
    chunk_loose(loose, nl);
}
// The next piece of terrain, with nothing changed but where it stands and where its corners are: hundreds of times in a row.
static bool chunk_next(u32 mode, u32 count, u32 base, u32 inst) {
#if defined(CKTEST) || defined(INVLOG)
    if (s_swaps & 64) return false;
#endif
    if (!s_cksame || !s_ck.on || s_ck.frame != s_frame || mode != 19 || inst > 1 || L.ab[0].stride != 16) return false; count &= ~3;
    const u8 *p = L.ab[0].p + base * 16; if (!L.ab[0].p || (u32)p & 3 || (base + count) * 16 > L.ab[0].size + 15) return false;
    const V (*C)[4] = L.ur[0]; bool flat = C[11][3].f == 1 && !C[10][3].f && !C[9][3].f && !C[8][3].f;
    for (int i = 0; i < 3; i++) {
        int r = i < 2 ? i : flat ? 2 : 3; float *e = s_ck.e[i], a = C[8][r].f, b = C[9][r].f, c = C[10][r].f, d = C[11][r].f; if (r == 3) a = -a, b = -b, c = -c, d = -d;
        for (int k = 0; k < 4; k++) e[k] = a * C[k][0].f + b * C[k][1].f + c * C[k][2].f + d * C[k][3].f; e[3] += e[1] * C[18][1].f + e[2] * C[18][2].f;
    }
#ifdef PROF
    s_fastn++;
#endif
#if defined(CKTEST) || defined(INVLOG)
    { Mtx was; memcpy(was, s_ck.e, sizeof was); u32 k = s_ck.key; s_ckk = 0; bool ok = chunk_state(); float off = 0; for (int i = 0; i < 12; i++) { float q = fabsf(((float *)was)[i] - ((float *)s_ck.e)[i]); if (q > off) off = q; } static u32 told, all; all++; if ((!ok || k != s_ck.key || off > .01f) && told++ < 40) SYS_Report("CKTEST frame %u of %u: ok %d key %08x %08x off %f n %u base %u\n", (unsigned)s_frame, (unsigned)all, ok, (unsigned)k, (unsigned)s_ck.key, off, (unsigned)count, (unsigned)base); }
#endif
    s_ndraw++; if (count) chunk_pages(p, count); return true;
}
static bool chunk_draw(u32 mode, u32 count, const void *ix, u32 base, u32 inst) {
    if (mode != 19 || ix || inst > 1 || !s_vsh || !s_psh || (s_ckk = chunk_is()) < 0) return CNO(20); count &= ~3; if (!count) return true;
    if (s_ckk) {
        const u32 *p = (const u32 *)(L.ab[0].p + base * 32); if (!L.ab[0].p || L.ab[0].stride != 32 || (u32)p & 3 || (base + count) * 32 > L.ab[0].size + 31 || !chunk_at()) return CNO(22);
#ifdef PROF
        { static u8 told[3]; if (!told[s_ckk]++) { for (u32 k = 0; k < s_nat; k++) SYS_Report("KIND %d: r%u at %u format %x mask %x swap %x\n", s_ckk, s_at[k].gpr, (unsigned)s_at[k].a->offset, (unsigned)s_at[k].a->format, (unsigned)s_at[k].a->mask, (unsigned)s_at[k].a->endianSwap); for (int k = 0; k < 24; k += 8) SYS_Report("KIND %08x %08x %08x %08x  %08x %08x %08x %08x\n", (unsigned)p[k], (unsigned)p[k+1], (unsigned)p[k+2], (unsigned)p[k+3], (unsigned)p[k+4], (unsigned)p[k+5], (unsigned)p[k+6], (unsigned)p[k+7]); } }
#endif
        if (!chunk_state()) return false; fifo_wait(); s_solid++; s_deep++; s_gdraws++; s_gtris += count / 2; chunk_mtx(0); bool nr = s_ckk == 2, turn = false; for (u32 i = 0; i < s_nat; i++) if (s_at[i].a->offset == 24) turn = s_at[i].src[0] == 3;
        while (count) {
            u32 n = count > 1024 ? 1024 : count; count -= n; GX_Begin(GX_QUADS, GX_VTXFMT4, n);
            for (; n--; p += 8) { wgPipe->U32 = p[0]; wgPipe->U32 = p[1]; wgPipe->U32 = p[2]; if (nr) { u32 v = p[6]; if (turn) v = __builtin_bswap32(v); wgPipe->U16 = v >> 16; wgPipe->U8 = v >> 8; } wgPipe->U32 = p[5]; wgPipe->U32 = p[3]; wgPipe->U32 = p[4]; wgPipe->U32 = p[7]; } GX_End();
        }
        return true;
    }
    const u8 *p = L.ab[0].p + base * 16; if (!L.ab[0].p || L.ab[0].stride != 16 || (u32)p & 3 || (base + count) * 16 > L.ab[0].size + 15 || s_nat != 2 || s_at[0].a->offset || s_at[1].a->offset != 8) return CNO(21);
    if (!chunk_state()) return false; chunk_pages(p, count); s_cksame = true; return true;
}

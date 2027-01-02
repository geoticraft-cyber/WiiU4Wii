// Worlds made of small upright rectangles (Terraria: thousands of tiles in one draw). The picture holds places in a table of
// colours, and what comes out is that colour times the light at the corners. Whether a draw is that is found by running the
// shaders on made-up values; then it is done with whole numbers, without running them again.
static struct { const Tx *a, *b; u32 sm; int ap, au, ac, cu, cv; float kx, ky, ox, oy; u32 bf, ba; bool bl, one; } s_sp;      // one: letters; no table, the picture itself
// Sheets of letters or of parts of the scenery, larger than the GPU takes: only the part that is drawn counts, and nothing beside it may shine through at its edges.
static bool sp_sheet(const Surf *s) { return (s->w >= 1000 || s->h >= 1000) && (s->fmt == 0x0b || s->fmt == 0x31 || s->fmt == 0x33) && !finds(s); }
static void *ly_find_(const void *img); static bool s_splay;      // s_splay: into a layer, where one picture will do
static bool sp_find(bool gx, u32 mode, u32 count, u32 type, const void *ix, u32 base) {
    if (mode != 19 || count < 4 || (L.mask & 15) != 15 || L.atest & 8 || (L.colorc >> 4 & 7) == 1 || L.poly & 3 || L.ps.in0 >> 8 & 1 || s_npar > 12 || s_vsh->st < 0) return false;
    bool bl = L.colorc >> 8 & 1; u32 bf = s_bl[0].cs << 8 | s_bl[0].cd, ba = s_bl[0].as << 8 | s_bl[0].ad; if (bl && (!s_bl[0].easy || (bf != 0x0105 && bf != 0x0405) || (ba != 0x0105 && ba != 0x0405))) return false;
    const Tex *tx[2]; int nt = 0; for (int i = 0; i < s_psh->ncf; i++) { const Cf *c = &s_psh->cf[i]; if (c->type != C_TEX && c->type != C_ALU && c->type != C_EXP) return false; if (c->type == C_TEX) for (u32 k = 0; k < c->n; k++) { if (nt == 2 || !c->t[k].simple) return false; tx[nt++] = &c->t[k]; } }
    if (nt != 2 && !(nt == 1 && s_splay) && !(gx && nt == 1 && (sp_sheet(&L.tex[1][tx[0]->unit]) || ly_find_(L.tex[1][tx[0]->unit].img)))) return false; const bool one = nt == 1; if (one) tx[1] = tx[0]; for (int i = 0; i < 2; i++) if (!s_tx[1][tx[i]->unit].ok) tx_bind(1, tx[i]->unit);
    const Tx *a = &s_tx[1][tx[0]->unit], *b = &s_tx[1][tx[1]->unit]; const bool r8 = !one && a->kind == K_R8;      // one byte: a table of a single row
    if (one ? a->t || !a->ident || a->s->dim != 1 || a->s->flags & 6 : (r8 ? b->l[0].h != 1 || a->m[0] != 0 : a->kind != K_RG8 || a->m[0] != 0 || a->m[1] != 1) || b->t || !b->ident || a->s->dim != 1 || b->s->dim != 1 || (b->kind != K_RGBA && !(b->kind == K_ANY && b->s->fmt == 0x1a && (b->s->tile <= 1 || b->s->tile == 16))) || b->s->flags & 6) return false;
    // the pixels
    u32 up = (tx[0]->r - s_R[1][0]) / 4, cp = 99, r = 99; if (up >= s_npar || tx[0]->in[0] > 3 || tx[0]->in[1] > 3) return false; static float g[12][4][3];
    for (int q = 0; q < 3; q++) {
        #define RND ((r = r * 1664525 + 1013904223) >> 8 & 0xffff) / 65536.f
        for (u32 i = 0; i < s_npar; i++) for (int k = 0; k < 4; k++) { g[i][k][0] = RND; g[i][k][1] = g[i][k][2] = 0; } for (int i = 0; i < 2; i++) for (int k = 0; k < 4; k++) s_fpv[i][k] = RND;
        if (!filter_run(0, 0, (const float (*)[4][3])g, nt) || fabsf(s_fpu[0][0] - g[up][tx[0]->in[0]][0]) > 1e-4f || fabsf(s_fpu[0][1] - g[up][tx[0]->in[1]][0]) > 1e-4f || (!one && (fabsf(s_fpu[1][0] - s_fpv[0][0]) > 1e-3f || fabsf(s_fpu[1][1] - (r8 ? 0 : s_fpv[0][1])) > 1e-3f))) return false;
        for (u32 i = q ? cp : 0; i < (q ? cp + 1 : s_npar); i++) { bool ok = true; for (int k = 0; k < 4; k++) ok &= fabsf(s_out[0][k].f - s_fpv[nt - 1][k] * g[i][k][0]) < 1e-3f; if (ok) { cp = i; break; } if (q) return false; } if (cp == 99) return false;
    }
    if (s_flat[up] || s_flat[cp]) return false;
    // the corners
    #define ID(i) ((ix ? index_at(ix, type, i) : (i)) + base)
    memset(s_vi, 255, sizeof s_vi); int ap = -1, au = -1, ac = -1, cu = 0, cv = 0;
    // Which attribute is which was found once: in the next draw two may have the same value at the first corner.
    static struct { const void *vs, *ps, *fs; s8 ap, au, ac, cu, cv; } s_was[8]; static u32 s_wasn; for (int i = 0; i < 8; i++) if (s_was[i].vs == L.vs.prog && s_was[i].ps == L.ps.prog && s_was[i].fs == L.fs && L.fs) { ap = s_was[i].ap; au = s_was[i].au; ac = s_was[i].ac; cu = s_was[i].cu; cv = s_was[i].cv; break; } const bool known = au >= 0;
    float X[3], Y[3], sx[3], sy[3], kx = 0, ky = 0, ox = 0, oy = 0;
    for (int q = 0; q < 8; q++) {
        u32 id = ID(q < 3 ? (u32)q : q * (count - 1) / 7); PVtx v = *vertex(id, 0); if (fabsf(v.p[3] - 1) > 1e-4f) return false; const float *uv = v.par[up], *co = v.par[cp];
        #define RAW(i) (s_at[i].p + id * s_at[i].stride)
        for (u32 i = 0; i < s_nat; i++) if (!s_at[i].kind || s_at[i].a->type || id * s_at[i].stride + 16 > s_at[i].size + 12) return false;
        float want[2] = { uv[tx[0]->in[0]], uv[tx[0]->in[1]] };
        for (u32 i = 0; i < s_nat; i++) {
            if (s_at[i].kind == A_TAB && (q || known ? ac == (int)i : ac < 0)) { const u8 *p = RAW(i); bool ok = s_at[i].tab == s_unit; for (int k = 0; k < 4; k++) ok &= s_at[i].src[k] == k && fabsf(co[k] * 255 - p[k]) < .6f; if (ok) ac = i; else if (q) return false; }
            if (s_at[i].kind == A_F32 && (q || known ? au == (int)i : au < 0)) { const float *p = (const float *)RAW(i); int x = -1, y = -1; if (q || known) x = cu, y = cv; else { for (u32 k = 0; k < s_at[i].n; k++) { if (x < 0 && p[k] == want[0]) x = k; if ((int)k != x && y < 0 && p[k] == want[1]) y = k; } } if (x >= 0 && y >= 0 && fabsf(p[x] - want[0]) < 1e-5f && fabsf(p[y] - want[1]) < 1e-5f) au = i, cu = x, cv = y; else if (q) return false; }
        }
        if (au < 0 || ac < 0) return false; if (!q && !known) for (u32 i = 0; i < s_nat; i++) if ((int)i != au && s_at[i].kind == A_F32 && s_at[i].n >= 2) ap = i; if (ap < 0) return false;
        const float *p = (const float *)RAW(ap); if (q < 3) { X[q] = p[0]; Y[q] = p[1]; sx[q] = v.s.x; sy[q] = v.s.y; }
        if (q == 2) { int e = X[1] != X[0] ? 1 : 2, f = Y[1] != Y[0] ? 1 : 2; if (X[e] == X[0] || Y[f] == Y[0]) return false; kx = (sx[e] - sx[0]) / (X[e] - X[0]); ky = (sy[f] - sy[0]) / (Y[f] - Y[0]); ox = sx[0] - kx * X[0]; oy = sy[0] - ky * Y[0]; }
        if (q >= 2 && (fabsf(p[0] * kx + ox - v.s.x) > .02f || fabsf(p[1] * ky + oy - v.s.y) > .02f)) return false;
    }
    if (!known) { u32 i = s_wasn++ & 7; s_was[i].vs = L.vs.prog; s_was[i].ps = L.ps.prog; s_was[i].fs = L.fs; s_was[i].ap = ap; s_was[i].au = au; s_was[i].ac = ac; s_was[i].cu = cu; s_was[i].cv = cv; }
    s_sp.a = a; s_sp.b = b; s_sp.sm = L.smp[1][tx[0]->su][0]; s_sp.ap = ap; s_sp.au = au; s_sp.ac = ac; s_sp.cu = cu; s_sp.cv = cv; s_sp.kx = kx; s_sp.ky = ky; s_sp.ox = ox; s_sp.oy = oy; s_sp.bf = bf; s_sp.ba = ba; s_sp.bl = bl; s_sp.one = one; return true;
}
static void sp_look(s16 *lx, s16 *ly) { const Tx *b = s_sp.b; for (int i = 0; i < 256; i++) { lx[i] = wrapf(ifloor(i / 255.f * .99999f * b->l[0].fw), b->l[0].w, 2, 0); ly[i] = wrapf(ifloor(i / 255.f * .99999f * b->l[0].fh), b->l[0].h, 2, 0); } }
static bool sp_quads(Target *m, u32 mode, u32 count, u32 type, const void *ix, u32 base) {
    if (count < 16 || m != s_ct[0] || s_nct != 1 || s_dt || m->wide || m->depth || s_srgb[0] || !sp_find(false, mode, count, type, ix, base)) return false;
    const Tx *a = s_sp.a, *b = s_sp.b; const int ap = s_sp.ap, au = s_sp.au, ac = s_sp.ac, cu = s_sp.cu, cv = s_sp.cv; const float kx = s_sp.kx, ky = s_sp.ky, ox = s_sp.ox, oy = s_sp.oy; const u32 bf = s_sp.bf, ba = s_sp.ba, sm = s_sp.sm; const bool bl = s_sp.bl;
    s16 lx[256], ly[256]; sp_look(lx, ly);
    const Lv *la = &a->l[0], *lb = &b->l[0]; float fw = la->fw * 65536, fh = la->fh * 65536; u32 aw = la->w, ah = la->h, np = 0, last = ~0u; const u8 *c = NULL; u8 *px = m->px; bool mul = bf == 0x0405;
    if (!(fw < 4e8f && fh < 4e8f)) return false;
    for (u32 i = 0; i + 3 < count; i += 4) {
        const float *P[4], *U[4]; const u8 *C[4]; u32 n = 0; for (u32 k = 0; k < 4; k++) { u32 id = ID(i + k); if (id * s_at[ap].stride + 8 <= s_at[ap].size && id * s_at[au].stride + 8 <= s_at[au].size && id * s_at[ac].stride + 4 <= s_at[ac].size) n++; P[k] = (const float *)RAW(ap); U[k] = (const float *)RAW(au); C[k] = RAW(ac); } if (n < 4) break;
        int B = 1, D = 3; if (P[0][1] == P[1][1] && P[1][0] == P[2][0] && P[2][1] == P[3][1] && P[3][0] == P[0][0]) ; else if (P[0][0] == P[1][0] && P[1][1] == P[2][1] && P[2][0] == P[3][0] && P[3][1] == P[0][1]) B = 3, D = 1; else B = 0;
        float u0 = U[0][cu], v0 = U[0][cv], ux = U[B][cu] - u0, vx = U[B][cv] - v0, uy = U[D][cu] - u0, vy = U[D][cv] - v0;
        if (!B || fabsf(u0 + ux + uy - U[2][cu]) > 1e-4f || fabsf(v0 + vx + vy - U[2][cv]) > 1e-4f || !(fabsf(u0) < 2 && fabsf(v0) < 2 && fabsf(ux) < 2 && fabsf(vx) < 2 && fabsf(uy) < 2 && fabsf(vy) < 2)) {
            primitives(19, 4, type, ix ? (const u8 *)ix + i * (type == 4 || type == 0 ? 2 : 4) : NULL, ix ? base : base + i, 1); continue; }
        float ax = P[0][0] * kx + ox, bx = P[B][0] * kx + ox, ay = P[0][1] * ky + oy, by = P[D][1] * ky + oy; float l = fminf(ax, bx), h = fmaxf(ax, bx), t = fminf(ay, by), o = fmaxf(ay, by); s_ntri += 2;
        if (!(l < s_x1 && h > s_x0 && t < s_y1 && o > s_y0)) continue;
        int x0 = l < s_x0 ? s_x0 : -ifloor(.5f - l), x1 = h >= s_x1 ? s_x1 : -ifloor(.5f - h), y0 = t < s_y0 ? s_y0 : -ifloor(.5f - t), y1 = o >= s_y1 ? s_y1 : -ifloor(.5f - o); if (x0 >= x1 || y0 >= y1) continue;
        float iw = 1 / (bx - ax), ih = 1 / (by - ay), fx = (x0 + .5f - ax) * iw, fy = (y0 + .5f - ay) * ih;
        s32 dux = ux * iw * fw, dvx = vx * iw * fh, duy = uy * ih * fw, dvy = vy * ih * fh, us = (u0 + ux * fx + uy * fy) * fw, vs = (v0 + vx * fx + vy * fy) * fh;
        u32 c0 = *(const u32 *)C[0]; bool flat = c0 == *(const u32 *)C[1] && c0 == *(const u32 *)C[2] && c0 == *(const u32 *)C[3]; s32 cs[4], cx[4], cy[4], cc[4], cxy[4], k[4]; for (int q = 0; q < 4; q++) k[q] = C[0][q];
        if (!flat) for (int q = 0; q < 4; q++) { float e = C[0][q], ex = C[B][q] - e, ey = C[D][q] - e, exy = C[2][q] - e - ex - ey; cs[q] = (e + ex * fx + ey * fy + exy * fx * fy) * 65536; cx[q] = (ex + exy * fy) * iw * 65536; cy[q] = (ey + exy * fx) * ih * 65536; cxy[q] = exy * iw * ih * 65536; }
        for (int y = y0; y < y1; y++, us += duy, vs += dvy) {
            s32 u = us, v = vs; u8 *d = px + (y * m->sw + x0) * 4; if (!flat) { memcpy(cc, cs, sizeof cc); for (int q = 0; q < 4; q++) cs[q] += cy[q]; }
            for (int x = x0; x < x1; x++, d += 4, u += dux, v += dvx) {
                if (!flat) for (int q = 0; q < 4; q++) { s32 w = cc[q] >> 16; k[q] = w < 0 ? 0 : w > 255 ? 255 : w; cc[q] += cx[q]; }
                s32 tu = u >> 16, tv = v >> 16; if ((u32)tu >= aw) tu = wrapf(tu, aw, sm & 7, a->mw); if ((u32)tv >= ah) tv = wrapf(tv, ah, sm >> 3 & 7, a->mh);
                const u8 *e = tiled(a, la, tu, tv); u32 w = e[0] | e[1] << 8; if (w != last) { last = w; c = plain(b, lb, lx[e[0]], ly[e[1]]); } if (bl && !*(const u32 *)c) continue;
                #define M8(x, y) (((x) * (y) + 128) * 257 >> 16)
                u32 r_ = M8(c[0], k[0]), g_ = M8(c[1], k[1]), b_ = M8(c[2], k[2]), al = M8(c[3], k[3]);
                if (bl) { if (mul) { r_ = M8(r_, al); g_ = M8(g_, al); b_ = M8(b_, al); } u32 i_ = 255 - al, aa = ba == 0x0405 ? M8(al, al) : al; if (i_) { r_ += M8(d[0], i_); g_ += M8(d[1], i_); b_ += M8(d[2], i_); aa += M8(d[3], i_); } if (r_ > 255) r_ = 255; if (g_ > 255) g_ = 255; if (b_ > 255) b_ = 255; al = aa > 255 ? 255 : aa; }
                *(u32 *)d = r_ << 24 | g_ << 16 | b_ << 8 | al;
            }
            if (!flat) for (int q = 0; q < 4; q++) cx[q] += cxy[q];
        }
        np += (x1 - x0) * (y1 - y0);
    }
    s_npix += np;
#ifdef PROF
    { static u32 told; if (told++ < 8) SYS_Report("SPRITES ps %p: %u corners, %u px\n", L.ps.prog, (unsigned)count, (unsigned)np); }
#endif
    return true;
}
// The same for the picture the GPU draws (the player, things lying about, the menus): each rectangle of places becomes a small
// texture of colours the first time it is seen, and the GPU does the rest.
#include "layers.inc"
static void *ly_find_(const void *img) { return ly_find(img); }
static bool sp_gx(u32 mode, u32 count, u32 type, const void *ix, u32 base) {
    if (L.cb[0].flags & 4 || s_psh->ncf > 8 || !sp_find(true, mode, count, type, ix, base)) return false;
    const Tx *a = s_sp.a, *b = s_sp.b; const bool one = s_sp.one; const int ap = s_sp.ap, au = s_sp.au, ac = s_sp.ac, cu = s_sp.cu, cv = s_sp.cv; const Lv *la = &a->l[0], *lb = &b->l[0]; s16 lx[256], ly[256]; bool look = false;
    static u32 pic, psum; static const u8 *pal; if (pic != s_npic || pal != b->s->img) { pic = s_npic; pal = b->s->img; psum = gt_sum(b->s) ^ (u32)pal * 0x9e3779b1u; } u16 z = 0x8000 | (psum ^ psum >> 15) & 0x7fff;
    big_bind(&L.cb[0]); chunk_end(); gx_quad(0, 0, 0, 0, 0, true);
    GX_SetTevOp(GX_TEVSTAGE0, GX_MODULATE); GX_SetScissor(s_x0, s_y0, s_x1 - s_x0, s_y1 - s_y0); GX_SetZMode(GX_FALSE, GX_ALWAYS, GX_FALSE); GX_SetColorUpdate(GX_TRUE); GX_SetAlphaUpdate(s_pf); GX_SetZCompLoc(GX_TRUE);
    if (s_sp.bl) GX_SetBlendMode(GX_BM_BLEND, s_sp.bf == 0x0405 ? GX_BL_SRCALPHA : GX_BL_ONE, GX_BL_INVSRCALPHA, GX_LO_COPY); else GX_SetBlendMode(GX_BM_NONE, GX_BL_ONE, GX_BL_ZERO, GX_LO_COPY);
    if (one) { Layer *l = ly_find(a->s->img); if (l) { bool ok = ly_show(l, count, type, ix, base); fifo_wait(); s_gdraws++; memset(s_vi, 255, sizeof s_vi); return ok; } }
    const GTex *on = NULL;
    for (u32 i = 0; i + 3 < count; i += 4) {
        float X[4], Y[4], U[4], V_[4]; u32 C[4], n = 0; for (u32 k = 0; k < 4; k++) { u32 id = ID(i + k); if (id * s_at[ap].stride + 8 > s_at[ap].size || id * s_at[au].stride + 8 > s_at[au].size || id * s_at[ac].stride + 4 > s_at[ac].size) break; n++; const float *p = (const float *)RAW(ap), *u = (const float *)RAW(au); X[k] = p[0] * s_sp.kx + s_sp.ox; Y[k] = p[1] * s_sp.ky + s_sp.oy; U[k] = u[cu] * la->fw; V_[k] = u[cv] * la->fh; C[k] = *(const u32 *)RAW(ac); } if (n < 4) break;
        #define LO4(v) fminf(fminf(v[0], v[1]), fminf(v[2], v[3]))
        #define HI4(v) fmaxf(fmaxf(v[0], v[1]), fmaxf(v[2], v[3]))
        float u0 = LO4(U), u1 = HI4(U), v0 = LO4(V_), v1 = HI4(V_); if (LO4(X) >= s_x1 || HI4(X) <= s_x0 || LO4(Y) >= s_y1 || HI4(Y) <= s_y0 || (s_sp.bl && !(C[0] | C[1] | C[2] | C[3]))) continue; if (!(u0 > -1 && v0 > -1 && u1 < la->w + 1 && v1 < la->h + 1)) continue;
        int x0 = ifloor(u0 + .5f), y0 = ifloor(v0 + .5f), x1 = ifloor(u1 + .5f), y1 = ifloor(v1 + .5f); if (x0 >= la->w) x0 = la->w - 1; if (y0 >= la->h) y0 = la->h - 1; if (x1 <= x0) x1 = x0 + 1; if (y1 <= y0) y1 = y0 + 1; u32 w = x1 - x0, h = y1 - y0;
        const bool vast = bc(a->s->fmt) || w * h > 300000; u32 st = 1; float ex = fabsf(X[1] - X[0]) + fabsf(Y[1] - Y[0]), ey = fabsf(X[2] - X[1]) + fabsf(Y[2] - Y[1]); if (w * h > 1.7f * 1.7f * ex * ey) st = 2; while (w / st > 1000 || h / st > 1000 || w / st * (h / st) > (vast ? 240000 : 120000)) st *= 2; u32 gw = (w + st - 1) / st, gh = (h + st - 1) / st;
        const u8 *key = a->s->img + (y0 * la->w + x0) * 2; GTex *t = NULL, *fr = NULL; for (int q = 0; q < NGT; q++) { GTex *e = &s_gt[q]; if (!e->gx) { fr = e; continue; } if (e->img == key && e->z == z && e->w == w && e->h == h && e->gw == gw && e->map == (u32)a->s->img) { t = e; break; } }
        const u32 gap = vast ? (w > h ? w : h) / 5 | 2 : 2;      // (looking at all of a large packed sheet again and again would keep it in memory)
        if (t && (t->stale || (t->check && (gap == 2 || !((s_npic + (u32)(t - s_gt)) & 15))))) { u32 f = 1; for (u32 y = y0; y < (u32)y1; y += gap) for (u32 x = x0; x < (u32)x1; x += gap) { u8 e[4]; if (one) gt_px((Tx *)a, la, x, y, 0, e), e[0] ^= e[3]; else memcpy(e, tiled(a, la, x, y), 2); f = (f << 5 | f >> 27) * 5 + (e[0] | e[1] << 8); } t->check = t->stale = false; if (f != t->sum) { gt_drop(t); fr = t; t = NULL; } }
        if (!t) {
            if (!look) { sp_look(lx, ly); look = true; } if (!fr) { gt_oldest(); for (int q = 0; q < NGT; q++) if (!s_gt[q].gx) fr = &s_gt[q]; if (!fr) return true; }
            u32 pw_ = (gw + 3) & ~3, ph = (gh + 3) & ~3, sz = pw_ * ph * 2, f = 1; u16 *o = g_room((sz + 31) & ~31); if (!o) return true; if (fr->gx) gt_drop(fr);
            for (u32 y = y0; y < (u32)y1; y += gap) for (u32 x = x0; x < (u32)x1; x += gap) { u8 e[4]; u32 tx = x < (u32)la->w ? x : (u32)la->w - 1, ty = y < (u32)la->h ? y : (u32)la->h - 1; if (one) gt_px((Tx *)a, la, tx, ty, 0, e), e[0] ^= e[3]; else memcpy(e, tiled(a, la, tx, ty), 2); f = (f << 5 | f >> 27) * 5 + (e[0] | e[1] << 8); }
            u16 *d = o; for (u32 y = 0; y < ph; y += 4) for (u32 x = 0; x < pw_; x += 4) for (u32 j = 0; j < 4; j++) for (u32 k = 0; k < 4; k++) {
                u32 gx_ = x + k < gw ? x + k : gw - 1, gy = y + j < gh ? y + j : gh - 1, s[4] = { 0 }, c = vast ? 1 : st > 2 ? 2 : st, hs = st / c; for (u32 v = 0; v < c; v++) for (u32 u = 0; u < c; u++) { u32 tx = x0 + gx_ * st + u * hs, ty = y0 + gy * st + v * hs; if (tx >= (u32)x1) tx = x1 - 1; if (ty >= (u32)y1) ty = y1 - 1; if (tx >= (u32)la->w) tx = la->w - 1; if (ty >= (u32)la->h) ty = la->h - 1; u8 one_[4]; const u8 *q = one_; if (one) gt_px((Tx *)a, la, tx, ty, 0, one_); else { const u8 *e = tiled(a, la, tx, ty); q = plain(b, lb, lx[e[0]], ly[e[1]]); } for (int m = 0; m < 4; m++) s[m] += q[m]; }
                u8 q[4]; for (int m = 0; m < 4; m++) q[m] = s[m] / (c * c); *d++ = rgb5a3(q); }
            DCFlushRange(o, sz); GX_InvalidateTexAll(); *fr = (GTex){ .img = key, .map = (u32)a->s->img, .size = sz, .w = w, .h = h, .gw = gw, .gh = gh, .fmt = GX_TF_RGB5A3, .mips = 1, .sfmt = 7, .z = z, .sum = f, .gx = o }; t = fr; on = NULL;
#ifdef PROF
            static u32 told; if (told++ < 40) SYS_Report("SPRITE %d %d %ux%u -> %ux%u for %.1f x %.1f; palette %dx%d\n", x0, y0, (unsigned)w, (unsigned)h, (unsigned)gw, (unsigned)gh, ex, ey, lb->w, lb->h);
#endif
        }
        t->used = ++s_skipd; if (t != on) { on = t; GXTexObj ob; GX_InitTexObj(&ob, t->gx, gw, gh, GX_TF_RGB5A3, GX_CLAMP, GX_CLAMP, GX_FALSE); GX_LoadTexObj(&ob, GX_TEXMAP0); }
        float iw = 1.f / (gw * st), ih = 1.f / (gh * st); GX_Begin(GX_QUADS, GX_VTXFMT5, 4); for (int k = 0; k < 4; k++) { GX_Position2f32(X[k], Y[k]); GX_Color1u32(C[k]); GX_TexCoord2f32((U[k] - x0) * iw, (V_[k] - y0) * ih); } GX_End(); s_gtris += 2;
    }
    fifo_wait(); s_gdraws++; memset(s_vi, 255, sizeof s_vi); return true;
}

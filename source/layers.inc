// The layers of a world made of tiles (Terraria: walls, tiles, water ..., 1536x912 each, kept by the title and laid over each
// other in every picture). One dot of the TV is one dot here, in blocks of 64x64 in the GPU's own form: what is empty takes
// no memory, and nothing has to be converted before it is shown. If a title does something else with them, they are ordinary
// targets from then on.
#define LYX 12
#define PGSZ 4096u
#define LYN (LYX * 8)
#define LYB (64 * 64 * 2)
typedef struct { const void *key; u32 used; u16 *b[LYN]; u8 live[LYN], dirty[LYN]; } Layer;      // live: drawn on since the last clear
static Layer *s_ly; static bool s_lyoff; static u32 s_lybytes; static Target s_lyt;
#define NLY 10
static bool ly_ok(const Surf *s) { return USE_GX && !s_lyoff && s->w == 1536 && s->h == 912 && (s->fmt & 63) == 0x1a && !(s->flags & 4) && !s->map && g_opt.width >= 432; }
static Layer *ly_find(const void *img) { if (!s_ly || !img) return NULL; for (int i = 0; i < NLY; i++) if (s_ly[i].key == img) return &s_ly[i]; return NULL; }
static void ly_idle(Layer *l) { if (l->used > s_gsync) { GX_DrawDone(); s_gsync = s_skipd; } }
static void ly_drop(Layer *l) { ly_idle(l); for (int i = 0; i < LYN; i++) if (l->b[i]) { tg_free(l->b[i]); s_lybytes -= LYB; } memset(l, 0, sizeof *l); }
static void ly_off(const char *why) { if (s_lyoff) return; s_lyoff = true; LOG("sharp layers off: %s (%u KB)", why, (unsigned)s_lybytes >> 10); if (s_ly) { for (int i = 0; i < NLY; i++) ly_drop(&s_ly[i]); xheap_free(s_heap, s_ly); s_ly = NULL; } }
static Layer *ly_get(const void *img) {
    Layer *l = ly_find(img), *o = NULL; if (l) return l; if (!s_ly) { if (!(s_ly = xheap_alloc(s_heap, NLY * sizeof *s_ly, 32))) return NULL; memset(s_ly, 0, NLY * sizeof *s_ly); }
    for (int i = 0; i < NLY; i++) { if (!s_ly[i].key) { o = &s_ly[i]; break; } if (!o || s_ly[i].used < o->used) o = &s_ly[i]; } ly_drop(o); o->key = img; o->used = ++s_skipd; return o;
}
static u16 *ly_block(Layer *l, u32 i) {
    if (!l->b[i]) { void *p = NULL; for (int q = 0; q < 2 && !p; q++) if (s_hx[q]) p = xheap_alloc(s_hx[q], LYB, 32); while (!p && !(p = xheap_alloc(s_heap, LYB, 32))) if (!tg_stale(NULL) && !lm_drop(false)) return NULL; l->b[i] = p; l->live[i] = 0; s_lybytes += LYB; }
    if (!l->live[i]) { memset(l->b[i], 0, LYB); l->live[i] = 1; } l->dirty[i] = 1; return l->b[i];
}
static bool ly_clear(const Surf *s, const float *c) {
    if (c[0] != 0 || c[1] != 0 || c[2] != 0 || c[3] != 0) { ly_off("cleared to a colour"); return false; } Layer *l = ly_get(s->img); if (!l) { ly_off("no memory"); return false; }
    ly_idle(l); for (int i = 0; i < LYN; i++) { if (l->b[i] && !l->live[i]) { tg_free(l->b[i]); l->b[i] = NULL; s_lybytes -= LYB; } l->live[i] = 0; } return true;      // not needed last time: given back
}
// Is a layer among the pictures this draw reads?
static Layer *ly_read(void) { if (!s_ly) return NULL; for (int i = 0; i < s_psh->ncf; i++) if (s_psh->cf[i].type == C_TEX) for (u32 k = 0; k < s_psh->cf[i].n; k++) { Layer *l = ly_find(L.tex[1][s_psh->cf[i].t[k].unit].img); if (l) return l; } return NULL; }
static inline u32 ly_wide(u32 c) { return c & 0x8000 ? (c >> 10 & 31) * 0x21 >> 2 << 24 | (c >> 5 & 31) * 0x21 >> 2 << 16 | (c & 31) * 0x21 >> 2 << 8 | 255 : (c >> 8 & 15) * 17 << 24 | (c >> 4 & 15) * 17 << 16 | (c & 15) * 17 << 8 | (c >> 12 & 7) * 0x49 >> 1; }
#ifdef PROF
static u32 s_lyn[2];
#define FASTN(i) s_lyn[i]++
#else
#define FASTN(i) (void)0
#endif
// The tiles themselves, as in sp_quads.
static bool ly_quads(Layer *ly, u32 mode, u32 count, u32 type, const void *ix, u32 base) {
    s_splay = true; const bool ok = sp_find(false, mode, count, type, ix, base); s_splay = false; if (!ok) return false; const bool one = s_sp.one; u8 own[4];
    const Tx *a = s_sp.a, *b = s_sp.b; const int ap = s_sp.ap, au = s_sp.au, ac = s_sp.ac, cu = s_sp.cu, cv = s_sp.cv; const float kx = s_sp.kx, ky = s_sp.ky, ox = s_sp.ox, oy = s_sp.oy; const u32 bf = s_sp.bf, ba = s_sp.ba, sm = s_sp.sm; const bool bl = s_sp.bl, mul = bf == 0x0405;
    s16 lx[256], ly_[256]; if (!one) sp_look(lx, ly_); const Lv *la = &a->l[0], *lb = &b->l[0]; float fw = la->fw * 65536, fh = la->fh * 65536; u32 aw = la->w, ah = la->h, np = 0, last = ~0u; const u8 *c = NULL; if (!(fw < 4e8f && fh < 4e8f)) return false; ly_idle(ly);
    static u32 pk[256], pv[256]; memset(pk, 0, sizeof pk); static s32 rec[65]; if (!rec[1]) for (int i = 1; i < 65; i++) rec[i] = 65536 / i; float qw = 0, qu = 0, qdu = 0, qh = 0, qv = 0, qdv = 0;
    for (u32 i = 0; i + 3 < count; i += 4) {
        const float *P[4], *U[4]; const u8 *C[4]; u32 n = 0; for (u32 k = 0; k < 4; k++) { u32 id = ID(i + k); if (id * s_at[ap].stride + 8 <= s_at[ap].size && id * s_at[au].stride + 8 <= s_at[au].size && id * s_at[ac].stride + 4 <= s_at[ac].size) n++; P[k] = (const float *)RAW(ap); U[k] = (const float *)RAW(au); C[k] = RAW(ac); } if (n < 4) break;
        int B = 1, D = 3; if (P[0][1] == P[1][1] && P[1][0] == P[2][0] && P[2][1] == P[3][1] && P[3][0] == P[0][0]) ; else if (P[0][0] == P[1][0] && P[1][1] == P[2][1] && P[2][0] == P[3][0] && P[3][1] == P[0][1]) B = 3, D = 1; else continue;      // (turned: not among tiles)
        float u0 = U[0][cu], v0 = U[0][cv], ux = U[B][cu] - u0, vx = U[B][cv] - v0, uy = U[D][cu] - u0, vy = U[D][cv] - v0;
        if (!(fabsf(u0) < 2 && fabsf(v0) < 2 && fabsf(ux) < 2 && fabsf(vx) < 2 && fabsf(uy) < 2 && fabsf(vy) < 2)) continue;
        float ax = P[0][0] * kx + ox, bx = P[B][0] * kx + ox, ay = P[0][1] * ky + oy, by = P[D][1] * ky + oy; float l = fminf(ax, bx), h = fmaxf(ax, bx), t = fminf(ay, by), o = fmaxf(ay, by); s_ntri += 2;
        if (!(l < s_x1 && h > s_x0 && t < s_y1 && o > s_y0)) continue;
        int x0 = l < s_x0 ? s_x0 : -ifloor(.5f - l), x1 = h >= s_x1 ? s_x1 : -ifloor(.5f - h), y0 = t < s_y0 ? s_y0 : -ifloor(.5f - t), y1 = o >= s_y1 ? s_y1 : -ifloor(.5f - o); if (x0 >= x1 || y0 >= y1) continue;
        u32 c0 = *(const u32 *)C[0]; bool flat = c0 == *(const u32 *)C[1] && c0 == *(const u32 *)C[2] && c0 == *(const u32 *)C[3]; if (bl && flat && !c0) continue;
        // Nearly all of them: upright, not mirrored, all of it inside, the light without an alpha of its own. There can be ten thousand, a few dots each.
        if (!one && vx == 0 && uy == 0 && bx > ax && by > ay && x1 - x0 <= 64 && y1 - y0 <= 64 && l >= s_x0 && h < s_x1 && t >= s_y0 && o < s_y1 && (C[0][3] & C[1][3] & C[2][3] & C[3][3]) == 255) {
            if (bx - ax != qw || ux != qu) { qw = bx - ax; qu = ux; qdu = ux * fw / qw; } if (by - ay != qh || vy != qv) { qh = by - ay; qv = vy; qdv = vy * fh / qh; }
            const s32 du = qdu, dv = qdv, us = u0 * fw + qdu * (x0 + .5f - ax), vs = v0 * fh + qdv * (y0 + .5f - ay); const int n_ = x1 - x0, m_ = y1 - y0;
            if (us >= 0 && vs >= 0 && du >= 0 && dv >= 0 && (u32)(us + (n_ - 1) * du) >> 16 < aw && (u32)(vs + (m_ - 1) * dv) >> 16 < ah) {
                s32 L_[3], R_[3], dL[3], dR[3]; for (int q = 0; q < 3; q++) { s32 e0 = C[0][q], e1 = C[B][q]; L_[q] = e0 << 16; R_[q] = e1 << 16; if (flat) dL[q] = dR[q] = 0; else { dL[q] = (C[D][q] - e0) * rec[m_]; dR[q] = (C[2][q] - e1) * rec[m_]; L_[q] += dL[q] >> 1; R_[q] += dR[q] >> 1; } }
                u16 *bk = NULL; int bx_ = -1, by_ = -1; s32 v = vs;
                for (int y = y0; y < y1; y++, v += dv) {
                    s32 k0 = L_[0], k1 = L_[1], k2 = L_[2], s0 = 0, s1 = 0, s2 = 0; if (!flat) { const s32 r_ = rec[n_]; s0 = ((R_[0] - k0) >> 10) * r_ >> 6; s1 = ((R_[1] - k1) >> 10) * r_ >> 6; s2 = ((R_[2] - k2) >> 10) * r_ >> 6; k0 += s0 >> 1; k1 += s1 >> 1; k2 += s2 >> 1; for (int q = 0; q < 3; q++) L_[q] += dL[q], R_[q] += dR[q]; }
                    const u32 tv = v >> 16, ty = a->ty[tv & 7]; u32 mt = ~0u; const u8 *mb = NULL; s32 u = us; const u32 in = ((y & 63) >> 2) * 256 + (y & 3) * 4;
                    for (int x = x0; x < x1; x++, u += du, k0 += s0, k1 += s1, k2 += s2) {
                        const u32 tu = u >> 16; if (tu >> 3 != mt) { mt = tu >> 3; mb = tiled(a, la, tu & ~7u, tv & ~7u); } const u8 *e = mb + (a->tx[tu & 7] | ty); const u32 w = e[0] | e[1] << 8, at = (w ^ w >> 6) & 255; u32 p = pv[at]; if (pk[at] != (w | 0x10000)) { pk[at] = w | 0x10000; pv[at] = p = *(const u32 *)plain(b, lb, lx[e[0]], ly_[e[1]]); } if (bl && !p) continue;
                        if (x >> 6 != bx_ || y >> 6 != by_) { bx_ = x >> 6; by_ = y >> 6; if (!(bk = ly_block(ly, by_ * LYX + bx_))) { ly_off("no memory"); return true; } } u16 *d = bk + in + ((x & 63) >> 2) * 16 + (x & 3);
                        u32 r_ = (p >> 24) * ((k0 >> 16) + 1) >> 8, g_ = (p >> 16 & 255) * ((k1 >> 16) + 1) >> 8, b_ = (p >> 8 & 255) * ((k2 >> 16) + 1) >> 8, al = p & 255;
                        if (al < 0xf0) { if (bl) { u32 o_ = ly_wide(*d), i_ = 255 - al; if (mul) { r_ = M8(r_, al); g_ = M8(g_, al); b_ = M8(b_, al); } u32 aa = ba == 0x0405 ? M8(al, al) : al; r_ += M8(o_ >> 24, i_); g_ += M8(o_ >> 16 & 255, i_); b_ += M8(o_ >> 8 & 255, i_); aa += M8(o_ & 255, i_); if (r_ > 255) r_ = 255; if (g_ > 255) g_ = 255; if (b_ > 255) b_ = 255; al = aa > 255 ? 255 : aa; }
                            if (al < 0xf0) { *d = al >> 5 << 12 | r_ >> 4 << 8 | g_ >> 4 << 4 | b_ >> 4; continue; } }
                        *d = 0x8000 | r_ >> 3 << 10 | g_ >> 3 << 5 | b_ >> 3;
                    }
                }
                np += n_ * m_; FASTN(0); continue;
            }
        }
        FASTN(1);
        float iw = 1 / (bx - ax), ih = 1 / (by - ay); s32 dux = ux * iw * fw, dvx = vx * iw * fh, duy = uy * ih * fw, dvy = vy * ih * fh; u32 k[4]; for (int q = 0; q < 4; q++) k[q] = C[0][q];
        for (int yb = y0 >> 6; yb <= (y1 - 1) >> 6; yb++) for (int xb = x0 >> 6; xb <= (x1 - 1) >> 6; xb++) {
            int xs = xb * 64 > x0 ? xb * 64 : x0, xe = xb * 64 + 64 < x1 ? xb * 64 + 64 : x1, ys = yb * 64 > y0 ? yb * 64 : y0, ye = yb * 64 + 64 < y1 ? yb * 64 + 64 : y1; u16 *px = ly_block(ly, yb * LYX + xb); if (!px) { ly_off("no memory"); return true; }
            float fx = (xs + .5f - ax) * iw, fy = (ys + .5f - ay) * ih; s32 us = (u0 + ux * fx + uy * fy) * fw, vs = (v0 + vx * fx + vy * fy) * fh, cs[4], cx[4], cy[4], cc[4], cxy[4];
            if (!flat) for (int q = 0; q < 4; q++) { float e = C[0][q], ex = C[B][q] - e, ey = C[D][q] - e, exy = C[2][q] - e - ex - ey; cs[q] = (e + ex * fx + ey * fy + exy * fx * fy) * 65536; cx[q] = (ex + exy * fy) * iw * 65536; cy[q] = (ey + exy * fx) * ih * 65536; cxy[q] = exy * iw * ih * 65536; }
            for (int y = ys; y < ye; y++, us += duy, vs += dvy) {
                s32 u = us, v = vs; u16 *row = px + ((y & 63) >> 2) * 256 + (y & 3) * 4; if (!flat) for (int q = 0; q < 4; q++) { cc[q] = cs[q]; cs[q] += cy[q]; }
                for (int x = xs; x < xe; x++, u += dux, v += dvx) {
                    if (!flat) for (int q = 0; q < 4; q++) { s32 w = cc[q] >> 16; k[q] = w < 0 ? 0 : w > 255 ? 255 : w; cc[q] += cx[q]; }
                    s32 tu = u >> 16, tv = v >> 16; if ((u32)tu >= aw) tu = wrapf(tu, aw, sm & 7, a->mw); if ((u32)tv >= ah) tv = wrapf(tv, ah, sm >> 3 & 7, a->mh);
                    if (one) { u32 w = tu << 16 | tv; if (w != last) { last = w; gt_px((Tx *)a, la, tu, tv, 0, own); c = own; } } else { const u8 *e = tiled(a, la, tu, tv); u32 w = e[0] | e[1] << 8; if (w != last) { last = w; c = plain(b, lb, lx[e[0]], ly_[e[1]]); } } if (bl && !*(const u32 *)c) continue;
                    u32 r_ = M8(c[0], k[0]), g_ = M8(c[1], k[1]), b_ = M8(c[2], k[2]), al = M8(c[3], k[3]); u16 *d = row + ((x & 63) >> 2) * 16 + (x & 3);
                    if (bl && al < 0xf0) { u32 o_ = ly_wide(*d), i_ = 255 - al; if (mul) { r_ = M8(r_, al); g_ = M8(g_, al); b_ = M8(b_, al); } u32 aa = ba == 0x0405 ? M8(al, al) : al; r_ += M8(o_ >> 24, i_); g_ += M8(o_ >> 16 & 255, i_); b_ += M8(o_ >> 8 & 255, i_); aa += M8(o_ & 255, i_); if (r_ > 255) r_ = 255; if (g_ > 255) g_ = 255; if (b_ > 255) b_ = 255; al = aa > 255 ? 255 : aa; }
                    *d = al >= 0xf0 ? 0x8000 | r_ >> 3 << 10 | g_ >> 3 << 5 | b_ >> 3 : al >> 5 << 12 | r_ >> 4 << 8 | g_ >> 4 << 4 | b_ >> 4;
                }
                if (!flat) for (int q = 0; q < 4; q++) cx[q] += cxy[q];
            }
        }
        np += (x1 - x0) * (y1 - y0);
    }
#ifdef PROF
    { static u32 n; if (++n % 50 == 0) { SYS_Report("LAYERS: %u quick, %u slow; %u KB\n", (unsigned)s_lyn[0], (unsigned)s_lyn[1], (unsigned)s_lybytes >> 10); s_lyn[0] = s_lyn[1] = 0; } }
#endif
    s_npix += np; return true;
}
// Shown: the GPU's state is set up by sp_gx. Dots fall on dots from left to right.
static bool ly_show(Layer *l, u32 count, u32 type, const void *ix, u32 base) {
    const Lv *la = &s_sp.a->l[0]; const int ap = s_sp.ap, au = s_sp.au, ac = s_sp.ac; bool fresh = false;
    for (int i = 0; i < LYN; i++) if (l->b[i] && l->dirty[i]) { DCFlushRange(l->b[i], LYB); l->dirty[i] = 0; fresh = true; } if (fresh) GX_InvalidateTexAll();
    for (u32 i = 0; i + 3 < count; i += 4) {
        float X[4], Y[4], U[4], V_[4]; u32 C[4]; for (u32 k = 0; k < 4; k++) { u32 id = ID(i + k); if (id * s_at[ap].stride + 8 > s_at[ap].size || id * s_at[au].stride + 8 > s_at[au].size || id * s_at[ac].stride + 4 > s_at[ac].size) return true; const float *p = (const float *)RAW(ap), *u = (const float *)RAW(au); X[k] = p[0] * s_sp.kx + s_sp.ox; Y[k] = p[1] * s_sp.ky + s_sp.oy; U[k] = u[s_sp.cu] * la->fw / 2; V_[k] = u[s_sp.cv] * la->fh / 2; C[k] = *(const u32 *)RAW(ac); }
        if (C[0] != C[1] || C[0] != C[2] || C[0] != C[3]) return false; float du = U[2] - U[0], dv = V_[2] - V_[0]; if (fabsf(du) < 1 || fabsf(dv) < 1 || !((U[0] == U[1] && V_[1] == V_[2]) || (V_[0] == V_[1] && U[1] == U[2]))) return false;
        float sx = (X[2] - X[0]) / du, sy = (Y[2] - Y[0]) / dv, x_ = X[0] - U[0] * sx, y_ = Y[0] - V_[0] * sy; if (fabsf(sx - 1) < .002f) { sx = 1; x_ = ifloor(x_ + .5f); }
        float ua = fminf(U[0], U[2]), ub = fmaxf(U[0], U[2]), va = fminf(V_[0], V_[2]), vb = fmaxf(V_[0], V_[2]); if (ua < 0) ua = 0; if (va < 0) va = 0; if (ub > 768) ub = 768; if (vb > 456) vb = 456;
        for (int yb = 0; yb < 8; yb++) for (int xb = 0; xb < LYX; xb++) {
            int at = yb * LYX + xb; if (!l->b[at] || !l->live[at]) continue; float a = fmaxf(ua, xb * 64), b = fminf(ub, xb * 64 + 64), c = fmaxf(va, yb * 64), d = fminf(vb, yb * 64 + 64); if (a >= b || c >= d) continue;
            float xa = x_ + a * sx, xz = x_ + b * sx, ya = y_ + c * sy, yz = y_ + d * sy; if (fmaxf(xa, xz) <= s_x0 || fminf(xa, xz) >= s_x1 || fmaxf(ya, yz) <= s_y0 || fminf(ya, yz) >= s_y1) continue;
            GXTexObj ob; GX_InitTexObj(&ob, l->b[at], 64, 64, GX_TF_RGB5A3, GX_CLAMP, GX_CLAMP, GX_FALSE); GX_LoadTexObj(&ob, GX_TEXMAP0); float s0 = (a - xb * 64) / 64, s1 = (b - xb * 64) / 64, t0 = (c - yb * 64) / 64, t1 = (d - yb * 64) / 64;
            GX_Begin(GX_QUADS, GX_VTXFMT5, 4); GX_Position2f32(xa, ya); GX_Color1u32(C[0]); GX_TexCoord2f32(s0, t0); GX_Position2f32(xz, ya); GX_Color1u32(C[0]); GX_TexCoord2f32(s1, t0); GX_Position2f32(xz, yz); GX_Color1u32(C[0]); GX_TexCoord2f32(s1, t1); GX_Position2f32(xa, yz); GX_Color1u32(C[0]); GX_TexCoord2f32(s0, t1); GX_End(); s_gtris += 2;
        }
    }
    l->used = ++s_skipd; s_solid++;                          // a game, not a loading screen, though nothing has depth
    // The layers take less than what is set aside for pictures: some of it goes to the title. Once, when they have been there for a while.
    static u32 shows; static bool given; if (!given && ++shows > 60) { given = true; u32 n = 1536 * 1024; void *p = xheap_alloc(s_heap, n + PGSZ, 32); if (p) { u32 k = vm_more((void *)((u32)p + PGSZ - 1 & ~(PGSZ - 1)), n); LOG("%u KB of picture memory for the title", (unsigned)k >> 10); if (!k) xheap_free(s_heap, p); } }
    return true;
}
static bool ly_reads(void) { return ly_read() != NULL; }
static void ly_lost(u32 mode, u32 count, bool depth) {
    // One draw that was not understood is left out; only if there are more and more of them the layers are not what they seem.
    static u32 lost, pic; if (s_npic - pic > 120) lost = 0; pic = s_npic;
#ifdef PROF
    static u32 told; if (told++ < 30) { SYS_Report("LYLOST m%u n%u depth %d blend %08x: to %p %ux%u, tex %p %ux%u f%x, %u attributes\n", (unsigned)mode, (unsigned)count, depth, (unsigned)L.blend[0], L.cb[0].img, L.cb[0].w, L.cb[0].h, L.tex[1][0].img, L.tex[1][0].w, L.tex[1][0].h, L.tex[1][0].fmt, (unsigned)s_nat);
        for (u32 i = 0; i < s_nat; i++) { const float *p = (const float *)s_at[i].p; SYS_Report("  at%u kind %d stride %u size %u: %f %f %f %f\n", (unsigned)i, s_at[i].kind, (unsigned)s_at[i].stride, (unsigned)s_at[i].size, p ? p[0] : 0, p ? p[1] : 0, p ? p[2] : 0, p ? p[3] : 0); } }
#endif
    if (++lost > 40) { char l[64]; sprintf(l, "draw m%u n%u depth %d", (unsigned)mode, (unsigned)count, depth); ly_off(l); }
}

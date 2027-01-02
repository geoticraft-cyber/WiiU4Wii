// R700 ALU clauses -> PowerPC. Included by latte.c. One group at a time: load
// its operands, compute, then let the results take their names. A group using
// anything not handled here calls the interpreter for just that group.
//   r3 predicate, r31 = GPR file, r30 = uniform registers, r9/r0/r12 int operands, r4-r8 int results
//   f0-f2 changed operands, f30 = 0, f31 = 1, f10-f13 scratch
//   f14-f29 values kept for later: each register carries the names (addresses)
//   its value goes by, and is only stored if someone outside the code reads them.
// This file's C code is compiled not to touch f14-f31, so they survive calls into it;
// draw() saves them for the title. Shaders without branches become one function,
// texture fetches and exports included; others go through exec(), a clause at a time.
static u32 *s_jp, *s_je; static u32 s_jgroups, s_jslow;
static void J(u32 w) { if (s_jp < s_je) *s_jp++ = w; }
// Twins: a pixel shader is asked twice at a corner, for a black and for a white texture. Broadway's registers hold two
// numbers and its paired instructions have the numbers of the plain ones, so that one run answers both. What differs
// between the two is `var`; only that is kept in memory as a pair (s_PR), all else where it always is.
static bool s_tw, s_tfail, s_ov; static V s_PR[520][2] __attribute__((aligned(32))), s_op[4][2] __attribute__((aligned(8))), s_rawp[2][4][2] __attribute__((aligned(8))), s_killp[2] __attribute__((aligned(8)));
static u32 s_tb[17], s_tm[17]; static const Tex *s_tp[2]; static int s_tline;
#define TFAIL() (s_tfail = true, s_tline = s_tline ? s_tline : __LINE__)         // which of s_PR count, and which of these are masks (0 or all ones)
#define FOP(x) (s_tw ? 4u : x ## u)
#define PSX(d, a, b, x) (4u << 26 | (d) << 21 | (a) << 16 | (b) << 11 | (x) << 1)
#define NABS(d, b) PSX(d, 0, b, 136)
#define DFORM(op, d, a, i) ((op) << 26 | (d) << 21 | (a) << 16 | ((i) & 0xffff))
#define XF(d, a, b, x) (31u << 26 | (d) << 21 | (a) << 16 | (b) << 11 | (x) << 1)
#define FA(d, a, c, b, x) (FOP(59) << 26 | (d) << 21 | (a) << 16 | (b) << 11 | (c) << 6 | (x) << 1)      // single precision A-form
#define FD(d, a, c, b, x) (FOP(63) << 26 | (d) << 21 | (a) << 16 | (b) << 11 | (c) << 6 | (x) << 1)
#define FMR(d, b) (FOP(63) << 26 | (d) << 21 | (b) << 11 | 72 << 1)
#define FCMP(a, b) (63u << 26 | (a) << 16 | (b) << 11)
#define BC(bo, bi, off) (16u << 26 | (bo) << 21 | (bi) << 16 | ((off) & 0xfffc))
static u32 s_jb0, s_jb1;
static void jmem(u32 op, u32 d, const void *p) {                      // op: 48 lfs, 52 stfs, 32 lwz, 36 stw
    u32 a = (u32)p; s32 o = a - s_jb0; if (o >= -32768 && o < 32768) { J(DFORM(op, d, 31, o)); return; }
    o = a - s_jb1; if (o >= -32768 && o < 32768) { J(DFORM(op, d, 30, o)); return; }
    J(DFORM(15, 12, 0, (a + 0x8000) >> 16)); J(DFORM(op, d, 12, a));
}
static void jbase(void) { J(DFORM(15, 31, 0, s_jb0 >> 16)); J(DFORM(24, 31, 31, s_jb0)); J(DFORM(15, 30, 0, s_jb1 >> 16)); J(DFORM(24, 30, 30, s_jb1)); }
#define NR 16
#define F0 30
#define F1 31
#define NNM 6
static struct { const V *nm[NNM]; u8 dirty; u8 pin; bool var, mask; u32 age; } s_rg[NR]; static u32 s_age; static bool s_whole;
static int tix(const V *p) { u32 i = p - &s_R[1][0][0]; if (i < 512) return i; i = p - s_pv; return i < 5 ? 512 + (int)i : -1; }
static bool tin(const V *p) { int i = s_tw ? tix(p) : -1; return i >= 0 && s_tb[i >> 5] >> (i & 31) & 1; }
static void jpsq(u32 op, u32 d, const void *p) {                      // op: 56 psq_l, 60 psq_st; the kind in register 0 is plain floats
    s32 o = (u32)p - s_jb0; if (o >= -2048 && o < 2048) { J(op << 26 | d << 21 | 31 << 16 | (o & 0xfff)); return; } u32 a = (u32)p; J(DFORM(15, 12, 0, (a + 0x8000) >> 16)); J(DFORM(14, 12, 12, a)); J(op << 26 | d << 21 | 12 << 16);
}
static void jst(int i, const V *p) {                          // register i of the cache -> p
    int x = s_tw ? tix(p) : -1; if (!s_tw || !s_rg[i].var) { if (x >= 0) s_tb[x >> 5] &= ~(1u << (x & 31)); jmem(52, 14 + i, p); return; }
    if (x < 0) { TFAIL();
#ifdef PROF
        SYS_Report("TWINAT %d of R, %d of out\n", p - &s_R[1][0][0], p - &s_out[0][0]);
#endif
        return; } s_tb[x >> 5] |= 1u << (x & 31); if (s_rg[i].mask) s_tm[x >> 5] |= 1u << (x & 31); else s_tm[x >> 5] &= ~(1u << (x & 31)); jpsq(60, 14 + i, s_PR[x]);
}
static void jld(int i, const V *p) {
    if (!tin(p)) { jmem(48, 14 + i, p); s_rg[i].var = s_rg[i].mask = false; return; } int x = tix(p); jpsq(56, 14 + i, s_PR[x]); s_rg[i].var = true; s_rg[i].mask = s_tm[x >> 5] >> (x & 31) & 1;
}
static void tplain(const V *p) { int x = s_tw ? tix(p) : -1; if (x >= 0) s_tb[x >> 5] &= ~(1u << (x & 31)); }         // somebody else writes it, as one number
static bool alive(const V *p, int st) { u32 i = p - &s_R[st][0][0]; return i >= 640 || s_live[i >> 5] >> (i & 31) & 1; }
static int rfind(const V *p) { for (int i = 0; i < NR; i++) for (int k = 0; k < NNM; k++) if (s_rg[i].nm[k] == p) return i; return -1; }
static void rspill(int i, bool all) {                         // write back what has to be in memory; all: also what only this clause needs
    for (int k = 0; k < NNM; k++) if (s_rg[i].nm[k] && s_rg[i].dirty >> k & 1 && (all || s_rg[i].nm[k] < s_pv || s_rg[i].nm[k] >= s_pv + 5)) jst(i, s_rg[i].nm[k]);
    s_rg[i].dirty = 0;
}
static void rdrop(int i) { memset(&s_rg[i], 0, sizeof s_rg[i]); }
static void rkill(const V *p) { int i = rfind(p); if (i >= 0) for (int k = 0; k < NNM; k++) if (s_rg[i].nm[k] == p) { s_rg[i].nm[k] = NULL; s_rg[i].dirty &= ~(1 << k); } }
static int rnew(void) {
    int b = -1; for (int i = 0; i < NR; i++) if (!s_rg[i].pin && s_rg[i].age != s_age) { bool e = true; for (int k = 0; k < NNM; k++) if (s_rg[i].nm[k]) e = false; if (e) { b = i; break; } u32 v = s_rg[i].age + (s_rg[i].dirty ? 6 : 0); if (b < 0 || v < s_rg[b].age + (s_rg[b].dirty ? 6 : 0)) b = i; }
    rspill(b, true); rdrop(b); s_rg[b].age = s_age; return b;
}
static void rname(int i, const V *p) {                        // the value in i is now also p
    rkill(p); for (int k = 0; k < NNM; k++) if (!s_rg[i].nm[k]) { s_rg[i].nm[k] = p; s_rg[i].dirty |= 1 << k; return; }
    jst(i, p);
}
static void rflush(int st, bool end) {                        // before the interpreter (everything) or at the end (what others read)
    for (int i = 0; i < NR; i++) { if (end) for (int k = 0; k < NNM; k++) if (s_rg[i].nm[k] && !alive(s_rg[i].nm[k], st)) { s_rg[i].nm[k] = NULL; s_rg[i].dirty &= ~(1 << k); } rspill(i, !end); rdrop(i); }
}
static int s_jar;                                             // which index r10 holds, in bytes; -1: none
static void jrel(u32 op, u32 d, const Src *s) {               // a uniform picked by an index register
    u32 i = s->rel - 1, a = (u32)s->p; if (s_jar != (int)i) { u32 x = (u32)&s_ar[i]; J(DFORM(15, 12, 0, (x + 0x8000) >> 16)); J(DFORM(32, 10, 12, x)); J(21u << 26 | 10 << 21 | 10 << 16 | 4 << 11 | 27 << 1); s_jar = i; }
    J(DFORM(15, 11, 10, (a + 0x8000) >> 16)); J(DFORM(op, d, 11, a));
}
static bool tvar(const Src *s) { if (!s_tw || s->rel) return false; int i = rfind(s->p); return i >= 0 ? s_rg[i].var : tin(s->p); }
static int jraw(const Src *s) {                               // operand as it is, in a register
    if (s->rel) { int i = rnew(); jrel(48, 14 + i, s); return 14 + i; }
    int i = rfind(s->p); if (i < 0) { if (s->p == &k_const[0]) return F0; if (s->p == &k_const[1]) return F1; i = rnew(); jld(i, s->p); s_rg[i].nm[0] = s->p; } s_rg[i].age = s_age; s_ov |= s_rg[i].var; return 14 + i;
}
static u32 jf(u32 t, const Src *s) {                          // t: where it may go if it has to be changed first
    u32 r = jraw(s); if (s->abs) { J(FMR(t, r) - (72 << 1) + (264 << 1)); r = t; } if (s->neg) { J(FMR(t, r) - (72 << 1) + (40 << 1)); r = t; } return r;
}
static void ji(u32 r, const Src *s) {
    if (tvar(s)) TFAIL();
    int i = s->rel ? -1 : rfind(s->p); if (i >= 0 && s_rg[i].dirty) for (int k = 0; k < NNM; k++) if (s_rg[i].nm[k] == s->p && s_rg[i].dirty >> k & 1) { jst(i, s->p); s_rg[i].dirty &= ~(1 << k); }
    if (s->rel) jrel(32, r, s); else jmem(32, r, s->p); if (s->abs) J(21u << 26 | r << 21 | r << 16 | 1 << 6 | 31 << 1); if (s->neg) J(DFORM(27, r, r, 0x8000));
}
static void jmods(const Alu *q, u32 r) {
    if (q->omod == 1 || q->omod == 2) J(FA(r, r, 0, r, 21)); if (q->omod == 2) J(FA(r, r, 0, r, 21));
    if (q->omod == 3) { jmem(48, 10, &k_const[4]); J(FA(r, r, 10, 0, 25)); }
    if (q->clamp) { J(FD(r, r, r, F0, 23)); J(FA(10, F1, 0, r, 20)); J(FD(r, 10, r, F1, 23)); }
}
static bool predop(u32 op) { return (op >= 0x20 && op <= 0x23) || (op >= 0x42 && op <= 0x45); }
static bool jok(const Alu *q) {
    if (q->drel) return false; for (int i = 0; i < q->n; i++) if (q->s[i].rel && ((u32)(q->s[i].p - &s_R[0][0][0]) < 1280 || (u32)(q->s[i].p - s_pv) < 5)) return false;
    if (q->op3) return (q->op >= 0x10 && q->op <= 0x1a) || (q->op >= 0x1c && q->op <= 0x1e);
    if (predop(q->op) || (q->op >= 0x2c && q->op <= 0x2f)) return true;
    if (q->exec) return false; if (q->op == 0x18 || q->op == 0x60) return !q->clamp && !q->omod;
    if (q->op <= 0x0f || q->op == 0x19 || q->op == 0x1a || (q->op >= 0x30 && q->op <= 0x35) || (q->op >= 0x3a && q->op <= 0x3d) || q->op == 0x50 || q->op == 0x51) return true;
    return q->op == 0x10 || q->op == 0x13 || q->op == 0x14 || (q->op >= 0x61 && q->op <= 0x6a) || q->op == 0x6b || q->op == 0x6c || (q->op >= 0x6e && q->op <= 0x73) || q->op == 0x75;
}
// cond: 0 eq, 1 gt, 2 ge, 3 ne -> branch around the "true" instruction
static void jbtrue(u32 c) { static const u8 bo[4] = { 4, 4, 12, 12 }, bi[4] = { 2, 1, 0, 2 }; J(BC(bo[c], bi[c], 8)); }
static const u32 k_nan = 0xffffffff; static u32 s_scr[2] ATTRIBUTE_ALIGN(8); static const double k_i2d = 4503601774854144.0; static const float k_big = 3.4e38f, k_half = .5f, k_1p5 = 1.5f, k_2p23 = 8388608.f;
static float jsin(float a) { return sinf(a * 6.2831853f); } static float jcos(float a) { return cosf(a * 6.2831853f); }
// 2^x and log2 x from small tables: within 1e-6 and 2e-6
static float s_e2[65], s_l2[129];
static float jexp(float a) { if (!(a > -126)) return 0; if (a > 127.9f) return 3.4e38f; int i = ifloor(a * 64); float f = (a - i * (1 / 64.f)) * .69314718f; V v = { .f = s_e2[i & 63] * (1 + f * (1 + f * (.5f + f * (1 / 6.f)))) }; v.u += (i >> 6) << 23; return v.f; }
static float jlog(float a) { if (!(a > 0)) return -3.4e38f; V v = { .f = a }; int e = (int)(v.u >> 23) - 127, i = (v.u >> 16 & 127); if (e == -127 || e == 128) return log2f(a); v.u = (v.u & 0x7fffff) | 0x3f800000; float c = 1 + i * (1 / 128.f), t = (v.f - c) / (v.f + c); return e + s_l2[i] + t * (2.8853901f + t * t * .96179669f); }
static void jcall(const void *f) { J(18u << 26 | (((u32)f - (u32)s_jp) & 0x03fffffc) | 1); s_jar = -1; }
static u32 *jstart(int st) {
    u32 *start = s_jpool; if (s_je0 - s_jpool < 256) return NULL; if (!s_tw) s_tfail = false; s_jp = start; s_je = s_je0; s_jb0 = s_tw ? (u32)s_PR[256] : (u32)s_R[st]; s_jb1 = (u32)L.ur[st]; memset(s_rg, 0, sizeof s_rg); s_age = 1; s_jar = -1;
    J(DFORM(37, 1, 1, -24)); J(0x7c0802a6); J(DFORM(36, 0, 1, 28)); J(DFORM(36, 30, 1, 16)); J(DFORM(36, 31, 1, 20)); jbase(); if (s_tw) { J(PSX(30, 30, 30, 528)); J(PSX(31, 31, 31, 528)); } return start;
}
static void *jend(u32 *start) {
    J(DFORM(32, 0, 1, 28)); J(DFORM(32, 30, 1, 16)); J(DFORM(32, 31, 1, 20)); J(0x7c0803a6); J(DFORM(14, 1, 1, 24)); J(0x4e800020);
    if (s_jp >= s_je) return NULL;
    s_jpool = s_jp; DCFlushRange(start, (u32)s_jp - (u32)start); ICInvalidateRange(start, (u32)s_jp - (u32)start); return start;
}
// A name nobody reads again before it is written: scan ahead from (clause, instruction).
static const Sh *s_jsh; static int s_jcf;
static bool dead(const V *p, const Alu *q, const Alu *e) {
    for (int c = q || s_jcf >= s_jsh->ncf ? s_jcf : s_jcf - 1;; ) {
        while (q < e) { bool wr = false; for (;; q++) { for (int j = 0; j < q->n; j++) if (q->s[j].p == p) return false; if (q->wm && q->d == p) wr = true; if (q->last) break; } q++; if (wr) return true; }
        if (++c >= s_jsh->ncf) return true;
        const Cf *f = &s_jsh->cf[c]; if (f->type == C_ALU) { q = f->a; e = q + f->n; continue; } q = e = NULL;
        if (f->type == C_TEX) for (u32 i = 0; i < f->n; i++) { const Tex *t = &f->t[i]; for (int j = 0; j < 4; j++) if (t->in[j] < 4 && t->r + t->in[j] == p) return false; if (t->op < 2) return false; if ((u32)(p - t->d) < 4 && t->out[p - t->d] < 6) return true; }
        if (f->type == C_VTX) return false;
        if (f->type == C_EXP) for (u32 i = 0; i < f->n; i++) for (int j = 0; j < 4; j++) if (f->x[i].d && f->x[i].m >> j & 1 && f->x[i].s[j] == p) return false;
    }
}
static void rpurge(const Alu *q, const Alu *e) { for (int i = 0; i < NR; i++) for (int k = 0; k < NNM; k++) { const V *p = s_rg[i].nm[k]; if (p && (u32)(p - &s_R[0][0][0]) < 1280 && dead(p, q, e)) { s_rg[i].nm[k] = NULL; s_rg[i].dirty &= ~(1 << k); } } }
static void tset(u32 f, u32 A, u32 B, int c, u32 yes) {       // a comparison (0 eq, 1 gt, 2 ge, 3 ne) without a branch: yes or 0
    if (c == 1) { J(FA(10, B, 0, A, 20)); J(FD(f, 10, F0, yes, 23)); return; } J(FA(10, A, 0, B, 20)); if (c != 2) J(NABS(10, 10)); if (c == 3) J(FD(f, 10, F0, yes, 23)); else J(FD(f, 10, yes, F0, 23));
}
static void jclause(const Alu *q, u32 n, int st) {
    const Alu *e = q + n;
    while (q < e) {
        const Alu *g = q, *l = q; while (!l->last) l++; bool ok = true; int calls = 0, ints = 0; for (const Alu *k = g; k <= l; k++) { if (!jok(k)) ok = false; if (k->op3) continue; if ((k->op >= 0x61 && k->op <= 0x63) || k->op == 0x6e || k->op == 0x6f) calls++; if ((k->op >= 0x0c && k->op <= 0x0f) || (k->op >= 0x18 && k->op <= 0x19) || k->op == 0x60 || (k->op >= 0x42 && k->op <= 0x45) || (k->op >= 0x30 && k->op <= 0x3d) || k->op == 0x6b || k->op >= 0x70) ints++; }
        if (calls && ints) ok = false;                                         // a call would lose the integer results
        s_jgroups++; q = l + 1;
        if (!ok && s_tw) { TFAIL();
#ifdef PROF
            for (const Alu *k = g; k <= l; k++) if (!jok(k)) SYS_Report("TWINOP %02x op3 %d exec %d\n", k->op, k->op3, k->exec);
#endif
            return; }
        if (!ok) {
            { Alu *c = take((l - g + 1) * sizeof *c); if (!c) { s_jp = s_je; return; } memcpy(c, g, (l - g + 1) * sizeof *c); l = c + (l - g); g = c; }      // the decoded shader is thrown away, these are still needed
#ifdef PROF
            { static u32 seen[64]; static int ns; for (const Alu *k = g; k <= l; k++) if (!jok(k)) { bool gp = false; for (int j = 0; j < k->n; j++) if (k->s[j].rel) gp = true; u32 w = k->op | k->op3 << 8 | k->exec << 9 | k->drel << 11 | gp << 12 | st << 13 | k->clamp << 14; int i = 0; while (i < ns && (seen[i] & 0xffff) != w) i++; if (i == ns && ns < 64) seen[ns++] = w; if (i < 64) { seen[i] += 1 << 16; if ((seen[i] >> 16) == 1 || (seen[i] >> 16) == 50) SYS_Report("SLOWOP %02x op3 %d exec %d drel %d rel %d st %d clamp %d x%u calls %d ints %d\n", k->op, k->op3, k->exec, k->drel, gp, st, k->clamp, (unsigned)(seen[i] >> 16), calls, ints); } } }
#endif
            rflush(st, false); s_jslow++; J(DFORM(14, 5, 3, 0)); J(DFORM(15, 3, 0, (u32)g >> 16)); J(DFORM(24, 3, 3, (u32)g)); J(DFORM(14, 4, 0, l - g + 1));
            jcall(alu); continue;
        }
        s8 rr[5] = { -1, -1, -1, -1, -1 }; bool isf[5] = { 0 };                // result: cache register, or integer register
        const Alu *pr = NULL;
        for (const Alu *k = g; k <= l; k++) {
            u32 u = k->unit, r = 4 + u, f, A, B, C; bool fl = true, mk = false; const Src *s = k->s; s_age++; s_ov = false;
            #define RES() (rr[u] = rnew(), s_rg[rr[u]].pin = 1, f = 14 + rr[u])
            if (k->op3) {
                if (k->op >= 0x1c && tvar(&s[0])) { A = jraw(&s[0]); if (A < 14 || A >= F0 || !s_rg[A - 14].mask || k->op == 0x1d || s[0].neg || s[0].abs) TFAIL(); B = jf(1, &s[1]); C = jf(2, &s[2]); RES(); J(FD(f, A, B, C, 23)); }
                else if (k->op >= 0x1c) { ji(9, &s[0]); B = jf(1, &s[1]); C = jf(2, &s[2]); RES(); J(DFORM(11, 0, 9, 0)); J(FMR(f, C)); jbtrue(k->op - 0x1c); J(FMR(f, B)); }
                else if (k->op >= 0x18) { A = jf(0, &s[0]); B = jf(1, &s[1]); C = jf(2, &s[2]); RES(); if (k->op == 0x1a) J(FD(f, A, B, C, 23)); else if (s_tw) { if (k->op == 0x18) { J(NABS(10, A)); J(FD(f, 10, B, C, 23)); } else { J(PSX(10, 0, A, 40)); J(FD(f, 10, C, B, 23)); } } else { J(FCMP(A, F0)); J(FMR(f, C)); jbtrue(k->op - 0x18); J(FMR(f, B)); } }
                else {
                    A = jraw(&s[0]); B = jraw(&s[1]); C = jraw(&s[2]); RES(); bool np = s[0].neg ^ s[1].neg, nc = s[2].neg; J(FA(f, A, B, C, np ? nc ? 31 : 30 : nc ? 28 : 29));
                    if (k->op & 3) { static const u8 om[4] = { 0, 1, 2, 3 }; Alu m = { .omod = om[k->op & 3] }; jmods(&m, f); }
                }
            } else switch (k->op) {
            case 0x00: if (!s[1].abs && s[1].neg) { A = jf(0, &s[0]); B = jraw(&s[1]); RES(); J(FA(f, A, 0, B, 20)); } else if (!s[0].abs && s[0].neg) { A = jraw(&s[0]); B = jf(1, &s[1]); RES(); J(FA(f, B, 0, A, 20)); } else { A = jf(0, &s[0]); B = jf(1, &s[1]); RES(); J(FA(f, A, 0, B, 21)); } break;
            case 0x01: case 0x02: A = jf(0, &s[0]); B = jf(1, &s[1]); RES(); J(FA(f, A, B, 0, 25)); break;
            case 0x03: case 0x05: A = jf(0, &s[0]); B = jf(1, &s[1]); RES(); J(FA(10, A, 0, B, 20)); J(FD(f, 10, A, B, 23)); break;
            case 0x04: case 0x06: A = jf(0, &s[0]); B = jf(1, &s[1]); RES(); J(FA(10, A, 0, B, 20)); J(FD(f, 10, B, A, 23)); break;
            case 0x08 ... 0x0b: A = jf(0, &s[0]); B = jf(1, &s[1]); RES(); if (s_tw) { tset(f, A, B, k->op & 3, F1); break; } J(FCMP(A, B)); J(FMR(f, F0)); jbtrue(k->op & 3); J(FMR(f, F1)); break;
            case 0x0c ... 0x0f: A = jf(0, &s[0]); B = jf(1, &s[1]); if (s_ov) { RES(); jmem(48, 11, &k_nan); tset(f, A, B, k->op & 3, 11); mk = true; break; } J(FCMP(A, B)); J(DFORM(14, r, 0, 0)); jbtrue(k->op & 3); J(DFORM(14, r, 0, -1)); fl = false; break;
            case 0x10: case 0x13: case 0x14:                               // floor: round with 2^23, then correct; big values are whole already
                A = jf(0, &s[0]); RES(); jmem(48, 10, &k_2p23); J(FMR(11, A) - (72 << 1) + (264 << 1)); J(FA(12, 11, 0, 10, 20)); J(FA(13, 11, 0, 10, 21)); J(FA(13, 13, 0, 10, 20));   // |x| rounded
                J(FD(13, 12, 11, 13, 23)); J(FMR(12, 13) - (72 << 1) + (40 << 1)); J(FD(13, A, 13, 12, 23));                      // restore the sign
                if (k->op == 0x13) { J(FMR(f, 13)); break; }
                J(FA(12, A, 0, 13, 20)); J(FA(11, 13, 0, F1, 20)); J(FD(13, 12, 13, 11, 23));                                      // x < rounded: one less
                if (k->op == 0x14) J(FMR(f, 13)); else J(FA(f, A, 0, 13, 20)); break;
            case 0x19: if (s[0].abs | s[0].neg | k->clamp | k->omod) { A = jf(0, &s[0]); RES(); J(FMR(f, A)); }
                else { A = jraw(&s[0]); if (A < 14 || A >= F0 || s_rg[A - 14].pin) { RES(); J(FMR(f, A)); } else { rr[u] = A - 14; s_rg[A - 14].pin = 1; mk = s_rg[A - 14].mask; } } break;     // just another name for it
            case 0x18: case 0x60: ji(r, &s[0]); fl = false; break;
            case 0x1a: RES(); J(FMR(f, F0)); break;
            case 0x42 ... 0x45: case 0x20 ... 0x23: if (tvar(&s[0]) || tvar(&s[1])) TFAIL(); if (k->op >= 0x42) { ji(9, &s[0]); ji(0, &s[1]); RES(); J(XF(0, 9, 0, 0)); } else { A = jf(0, &s[0]); B = jf(1, &s[1]); RES(); J(FCMP(A, B)); } J(FMR(f, F1)); if (k->exec & 1) J(DFORM(14, 9, 0, 0)); { static const u8 bo[4] = { 4, 4, 12, 12 }, bi[4] = { 2, 1, 0, 2 }; J(BC(bo[(k->op - (k->op >= 0x42 ? 2 : 0)) & 3], bi[(k->op - (k->op >= 0x42 ? 2 : 0)) & 3], k->exec & 1 ? 12 : 8)); } J(FMR(f, F0)); if (k->exec & 1) { J(DFORM(14, 9, 0, 1)); J(DFORM(36, 9, 1, 8)); pr = k; } break;
            case 0x2c ... 0x2f: A = jf(0, &s[0]); B = jf(1, &s[1]); RES(); if (s_ov) { tset(11, A, B, k->op & 3, F1); jpsq(56, 12, s_killp); J(FA(12, 12, 0, 11, 21)); jpsq(60, 12, s_killp); J(FMR(f, F0)); s_ov = false; break; } J(DFORM(14, 9, 0, 1)); J(DFORM(15, 12, 0, ((u32)&s_kill + 0x8000) >> 16)); J(FCMP(A, B)); J(FMR(f, F0)); jbtrue(k->op & 3); J(DFORM(38, 9, 12, (u32)&s_kill)); break;
            case 0x30 ... 0x35: if (tvar(&s[0]) || (k->op != 0x33 && tvar(&s[1]))) {
                    A = jraw(&s[0]); B = k->op == 0x33 ? A : (u32)jraw(&s[1]); bool ma = A >= 14 && A < F0 && s_rg[A - 14].mask, mb = B >= 14 && B < F0 && s_rg[B - 14].mask; RES();
                    if (s[0].neg | s[0].abs | (k->op != 0x33 && (s[1].neg | s[1].abs))) TFAIL();
                    if (k->op == 0x33 && ma) { jmem(48, 11, &k_nan); J(FD(f, A, 11, F0, 23)); mk = true; } else if (k->op == 0x30 && ma) { J(FD(f, A, F0, B, 23)); mk = mb; } else if (k->op == 0x30 && mb) J(FD(f, B, F0, A, 23)); else TFAIL(); break; }
                ji(9, &s[0]); if (k->op != 0x33) ji(0, &s[1]);
                J(k->op == 0x30 ? XF(9, r, 0, 28) : k->op == 0x31 ? XF(9, r, 0, 444) : k->op == 0x32 ? XF(9, r, 0, 316) : k->op == 0x33 ? XF(9, r, 9, 124) : k->op == 0x34 ? XF(r, 9, 0, 266) : XF(r, 0, 9, 40)); fl = false; break;
            case 0x3a ... 0x3d: ji(9, &s[0]); ji(0, &s[1]); J(XF(0, 9, 0, 0)); J(DFORM(14, r, 0, 0)); jbtrue(k->op - 0x3a); J(DFORM(14, r, 0, -1)); fl = false; break;
            case 0x50: case 0x51: {
                const Alu *d = k; A = jf(0, &d->s[0]); B = jf(1, &d->s[1]); RES(); J(FA(f, A, B, 0, 25));
                while (!d->last && !d[1].op3 && d[1].op == k->op && d[1].unit < 4) { d++; s_age++; if (!d->s[0].abs && !d->s[1].abs) { A = jraw(&d->s[0]); B = jraw(&d->s[1]); J(FA(f, A, B, f, d->s[0].neg ^ d->s[1].neg ? 30 : 29)); } else { A = jf(0, &d->s[0]); B = jf(1, &d->s[1]); J(FA(f, A, B, f, 29)); } }
                s_rg[rr[u]].var = s_ov; for (const Alu *m = k; m <= d; m++) { isf[m->unit] = true; if (m != k && (m->clamp | m->omod | k->clamp | k->omod)) { if (!m->wm) { isf[m->unit] = false; rr[m->unit] = -1; continue; } s_age++; int x = rnew(); s_rg[x].pin = 1; s_rg[x].var = s_ov; J(FMR(14 + x, f)); rr[m->unit] = x; } else rr[m->unit] = rr[u]; }
                for (const Alu *m = k; m <= d; m++) if (rr[m->unit] >= 0 && (m->clamp | m->omod) && (m == k || rr[m->unit] != rr[u])) jmods(m, 14 + rr[m->unit]);
                k = d; continue; }
            case 0x61: case 0x62: case 0x63: case 0x6e: case 0x6f: A = jf(1, &s[0]); if (s_ov) {                    // one after the other
                    u32 g2; if (A < 14) { int x = rnew(); s_rg[x].pin = 1; J(FMR(14 + x, A)); g2 = 14 + x; } else g2 = A; RES(); const void *fn = k->op == 0x61 ? jexp : k->op < 0x64 ? jlog : k->op == 0x6e ? jsin : jcos;
                    J(DFORM(36, 3, 1, 12)); J(FMR(1, g2)); jcall(fn); J(FMR(f, 1)); J(PSX(1, g2, g2, 624)); jcall(fn); J(PSX(f, f, 1, 528)); J(DFORM(32, 3, 1, 12)); break; }
                if (A != 1) J(FMR(1, A)); RES(); J(DFORM(36, 3, 1, 12)); jcall(k->op == 0x61 ? jexp : k->op < 0x64 ? jlog : k->op == 0x6e ? jsin : jcos); J(DFORM(32, 3, 1, 12)); if (s_tw) J(PSX(f, 1, 1, 528)); else J(FMR(f, 1)); break;
            case 0x64 ... 0x66: A = jf(0, &s[0]); RES(); if (s_tw) { jmem(48, 11, &k_big); J(NABS(10, A)); J(FA(12, F1, 0, A, 18)); J(FD(f, 10, 11, 12, 23)); break; } J(FCMP(A, F0)); jmem(48, f, &k_big); J(BC(12, 2, 8)); J(FA(f, F1, 0, A, 18)); break;
            case 0x67 ... 0x69: case 0x6a:                           // estimate and two Newton steps
                A = jf(0, &s[0]); RES(); if (s_tw) {
                    jmem(48, 11, &k_half); jmem(48, 12, &k_1p5); J(FD(10, 0, 0, A, 26)); J(FA(11, A, 11, 0, 25)); for (int i = 0; i < 2; i++) { J(FA(13, 10, 10, 0, 25)); J(FA(13, 11, 13, 12, 30)); J(FA(10, 10, 13, 0, 25)); }
                    if (k->op == 0x6a) J(FA(10, A, 10, 0, 25)); else jmem(48, 12, &k_big); J(PSX(13, 0, A, 40)); J(FD(f, 13, k->op == 0x6a ? F0 : 12, 10, 23)); break; }
                J(FCMP(A, F0)); if (k->op == 0x6a) J(FMR(f, F0)); else jmem(48, f, &k_big);
                { u32 *b = s_jp; J(0); jmem(48, 11, &k_half); jmem(48, 12, &k_1p5); J(FD(10, 0, 0, A, 26)); J(FA(11, A, 11, 0, 25));
                  for (int i = 0; i < 2; i++) { J(FA(13, 10, 10, 0, 25)); J(FA(13, 11, 13, 12, 30)); J(FA(10, 10, 13, 0, 25)); }
                  if (k->op == 0x6a) J(FA(f, A, 10, 0, 25)); else J(FMR(f, 10)); if (b < s_je) *b = BC(4, 1, (s_jp - b) * 4); } break;
            case 0x6b: A = jf(0, &s[0]); if (s_ov) TFAIL(); J(63u << 26 | 10 << 21 | A << 11 | 15 << 1); jmem(54, 10, s_scr); jmem(32, r, &s_scr[1]); fl = false; break;
            case 0x6c: ji(9, &s[0]); RES(); J(DFORM(27, 9, 9, 0x8000)); J(DFORM(15, 0, 0, 0x4330)); jmem(36, 0, &s_scr[0]); jmem(36, 9, &s_scr[1]); jmem(50, 10, s_scr); jmem(50, 11, &k_i2d); J(63u << 26 | 10 << 21 | 10 << 16 | 11 << 11 | 20 << 1); J(63u << 26 | f << 21 | 10 << 11 | 12 << 1); if (s_tw) J(PSX(f, f, f, 528)); break;
            case 0x73: case 0x75: ji(9, &s[0]); ji(0, &s[1]); J(XF(r, 9, 0, 235)); fl = false; break;
            case 0x70 ... 0x72: ji(9, &s[0]); ji(0, &s[1]); J(21u << 26 | 0 << 21 | 0 << 16 | 27 << 6 | 31 << 1); J(k->op == 0x70 ? XF(9, r, 0, 792) : k->op == 0x71 ? XF(9, r, 0, 536) : XF(9, r, 0, 24)); fl = false; break;
            }
            if (fl && !(k->op == 0x19 && !k->op3 && s_rg[rr[u]].nm[0])) { s_rg[rr[u]].var = s_ov; s_rg[rr[u]].mask = mk; } if (!fl && s_ov) TFAIL();
            if (fl && (k->clamp | k->omod)) jmods(k, 14 + rr[u]);
            isf[u] = fl;
        }
        if (pr) J(DFORM(32, 3, 1, 8));
        bool pv[5] = { 0 }; if (q < e) { bool nok = true; const Alu *m = q; do { if (!jok(m)) nok = false; for (int i = 0; i < m->n; i++) if (m->s[i].p >= s_pv && m->s[i].p < s_pv + 5) pv[m->s[i].p - s_pv] = true; } while (!(m++)->last); if (!nok) memset(pv, 1, 5); }
        for (int u = 0; u < 5; u++) rkill(&s_pv[u]);
        for (const Alu *k = g; k <= l; k++) {
            u32 u = k->unit;
            if (isf[u]) { if (k->wm) rname(rr[u], k->d); if (pv[u]) rname(rr[u], &s_pv[u]); }
            else if (rr[u] < 0 && !k->op3 && (k->op == 0x50 || k->op == 0x51)) continue;
            else { if (k->wm) { rkill(k->d); jmem(36, 4 + u, k->d); tplain(k->d); } if (pv[u]) { jmem(36, 4 + u, &s_pv[u]); tplain(&s_pv[u]); } }
        }
        if (!g->op3 && (g->op == 0x50 || g->op == 0x51)) for (int u = 0; u < 4; u++) if (pv[u] && !isf[u]) rname(rr[g->unit], &s_pv[u]);
        for (const Alu *k = g; k <= l; k++) if (!k->op3 && (k->op == 0x18 || k->op == 0x60)) { jmem(36, 4 + k->unit, &s_ar[k->chan]); s_jar = -1; }
        for (int i = 0; i < NR; i++) s_rg[i].pin = 0;
        if (s_whole) rpurge(q, e);
    }
}
static u32 (*jit(const Alu *q, u32 n, int st))(u32) { u32 *s = jstart(st); if (!s) return NULL; s_whole = false; jclause(q, n, st); rflush(st, true); return jend(s); }
static void rsave(const V *p) { int i = rfind(p); if (i >= 0) for (int k = 0; k < NNM; k++) if (s_rg[i].nm[k] == p && s_rg[i].dirty >> k & 1) { jst(i, p); s_rg[i].dirty &= ~(1 << k); } }
static void rsync(const V *p) { rsave(p); if (tin(p)) TFAIL(); }
#ifdef PROF
#define WHYJ(n) SYS_Report("  not whole: %d\n", n)
#else
#define WHYJ(n) (void)0
#endif
// A texture read at a place that itself depends on the texture that is black and white (water, hot air): read twice.
static void texrun2(Tex *t, u32 m) {
    V was[4], *R = (V *)t->r; memcpy(was, R, 16); u32 o = t->d - &s_R[1][0][0], r = t->r - &s_R[1][0][0];
    for (int l = 0; l < 2; l++) { memcpy(R, was, 16); for (int k = 0; k < 4; k++) if (m >> k & 1) R[t->in[k]] = s_PR[r + t->in[k]][l]; texrun(t); for (int k = 0; k < 4; k++) if (t->out[k] < 6) s_PR[o + k][l] = t->d[k]; }
}
static void (*jitall(Sh *s))(void) {
    for (int i = 0; i < s->ncf; i++) { const Cf *c = &s->cf[i];                // only straight lines
        if (c->type == C_CTL && c->op && c->op != 19) { WHYJ(1); return NULL; } if (c->type != C_ALU) continue; if (c->op != 8) { WHYJ(2); return NULL; }
        for (u32 k = 0; k < c->n; k++) { if (c->a[k].drel || (!s->fork && !c->a[k].op3 && c->a[k].exec & 1)) { WHYJ(3); return NULL; } for (int j = 0; j < c->a[k].n; j++) if (c->a[k].s[j].rel && INGPR(c->a[k].s[j].p, s->st)) { WHYJ(4); return NULL; } } }
    u32 *start = jstart(s->st); if (!start) return NULL; s_whole = true; s_jsh = s;
    for (s_jcf = 0; s_jcf < s->ncf; s_jcf++) { const Cf *c = &s->cf[s_jcf];
        if (c->type == C_ALU) { for (int u = 0; u < 5; u++) rkill(&s_pv[u]); J(DFORM(14, 3, 0, 1)); jclause(c->a, c->n, s->st); }
        else if (c->type == C_TEX || c->type == C_VTX) for (u32 i = 0; i < c->n; i++) {
            u32 at = 2 * (c->addr + 2 * i); const Tex *t = c->type == C_TEX ? &c->t[i] : NULL;
            if (!t || t->op < 2) {
                u32 w0 = pw(s->key, at), w1 = pw(s->key, at + 1); rsync(&s_R[s->st][w0 >> 16 & 127][w0 >> 24 & 3]); for (int k = 0; k < 4; k++) if ((w1 >> (9 + 3 * k) & 7) < 6) { rkill(&s_R[s->st][w1 & 127][k]); tplain(&s_R[s->st][w1 & 127][k]); }
                u32 *slow[3], ns = 0, *over; u32 w2 = pw(s->key, at + 2), id = w0 >> 8 & 255; if (id >= 128) id -= 128; id &= 15;
                // the usual case here and now: a block that is there, and a place within it. All else: buf_fetch
                jmem(32, 9, &s_R[s->st][w0 >> 16 & 127][w0 >> 24 & 3]); jmem(32, 10, &L.ub[s->st][id]); jmem(32, 11, &L.ublen[s->st][id]); J(21u << 26 | 9 << 21 | 9 << 16 | 4 << 11 | 27 << 1);        // times 16
                { u32 o = w2 & 0xffff; if (o + 0x8000 >= 0x10000) J(DFORM(15, 9, 9, (o + 0x8000) >> 16)); if (o) J(DFORM(14, 9, 9, o)); } J(DFORM(11, 0, 10, 0)); slow[ns++] = s_jp; J(0); J(DFORM(14, 0, 9, 16)); J(XF(0, 0, 11, 32)); slow[ns++] = s_jp; J(0);
                J(XF(10, 10, 9, 266)); for (int k = 0; k < 4; k++) { u32 e = w1 >> (9 + 3 * k) & 7; const V *d = &s_R[s->st][w1 & 127][k]; if (e > 5) continue; if (e > 3) { J(DFORM(15, 0, 0, e == 5 ? 0x3f80 : 0)); } else if (!e) J(XF(0, 0, 10, 534)); else { J(DFORM(14, 9, 0, 4 * e)); J(XF(0, 9, 10, 534)); } jmem(36, 0, d); }
                over = s_jp; J(0); if (s_jp >= s_je) return NULL; *slow[0] = BC(12, 2, (s_jp - slow[0]) * 4); *slow[1] = BC(12, 1, (s_jp - slow[1]) * 4);
                J(DFORM(14, 3, 0, s->st)); J(DFORM(15, 4, 0, (u32)s->key >> 16)); J(DFORM(24, 4, 4, (u32)s->key)); J(DFORM(14, 5, 0, at)); jcall(buf_fetch); if (s_jp >= s_je) return NULL; *over = 18u << 26 | (s_jp - over) * 4; continue;
            }
            int w = !s_tw || !t->st || !t->simple ? -1 : s_tp[1] && t->unit == s_tp[1]->unit ? 1 : s_tp[0] && t->unit == s_tp[0]->unit ? 0 : -1;
            if (w >= 0) {                                            // the texture that is black and white: only where it would have been read is noted
                static float *const to[2][3] = { { &s_pu, &s_pv_, &s_pz }, { &s_pu2, &s_pv2, NULL } }; s_age++; s_ov = false;
                if (t == s_tp[w]) for (int k = 0; k < 3; k++) if (to[w][k] && t->in[k] < 4) { Src v = { .p = t->r + t->in[k] }; jmem(52, jraw(&v), to[w][k]); } if (s_ov) TFAIL();
                for (int k = 0; k < 4; k++) { u32 e = t->out[k]; if (e > 5) continue; s_age++; int x = rnew(); if (e < 4) jpsq(56, 14 + x, s_rawp[w][e]); else J(FMR(14 + x, e == 5 ? F1 : F0)); s_rg[x].var = e < 4; s_rg[x].mask = false; rname(x, t->d + k); } continue;
            }
            if (s_tw) { u32 m = 0; for (int k = 0; k < 4; k++) if (t->in[k] < 4) { const V *p = t->r + t->in[k]; rsave(p); if (tin(p)) { m |= 1 << k; int x = tix(p); if (s_tm[x >> 5] >> (x & 31) & 1) TFAIL(); } }
                if (m) { for (int k = 0; k < 4; k++) if (t->out[k] < 6) { const V *p = t->d + k; rkill(p); int x = tix(p); s_tb[x >> 5] |= 1u << (x & 31); s_tm[x >> 5] &= ~(1u << (x & 31)); }
                    J(DFORM(15, 3, 0, (u32)t >> 16)); J(DFORM(24, 3, 3, (u32)t)); J(DFORM(14, 4, 0, m)); jcall(texrun2); continue; } }
            for (int k = 0; k < 4; k++) if (t->in[k] < 4) rsync(t->r + t->in[k]); for (int k = 0; k < 4; k++) if (t->out[k] < 6) { rkill(t->d + k); tplain(t->d + k); }
            J(DFORM(15, 3, 0, (u32)t >> 16)); J(DFORM(24, 3, 3, (u32)t)); jcall(texrun);
        }
        else if (c->type == C_EXP) for (u32 i = 0; i < c->n; i++) for (int k = 0; k < 4; k++) if (c->x[i].d && c->x[i].m >> k & 1) { s_age++; Src v = { .p = c->x[i].s[k] }; if (!s_tw) jmem(52, jraw(&v), &c->x[i].d[k]); else if (c->x[i].d == s_out[0]) jpsq(60, jraw(&v), s_op[k]); }
        if (s_jp >= s_je || s_tfail) { WHYJ(5); return NULL; }
        s_jcf++; rpurge(NULL, NULL); s_jcf--;
    }
    return jend(start);
}
#define jrun(f, act) (f)(act)

// The twin of a pixel shader for the texture(s) the GPU draws with.
#ifdef TWCHECK
static u32 s_twwhy[4];                                               // not at once: no code at all, forked, cannot, only tried out
#define TWWHY(i) s_twwhy[i]++
#else
#define TWWHY(i) (void)0
#endif
static u32 s_twst[3]; static bool s_trying;
static void (*twin(Sh *s))(void) {
    if (!s->all || s->fork || s->ncf > 255) { TWWHY(!s->all ? 0 : 1); return NULL; } Tex *a = s_pick, *b = s_pick2;
    for (int i = 0; i < s->twn; i++) if (s->twa[i] == a && s->twb[i] == b) { if (!s->tw[i]) TWWHY(2); return s->tw[i]; } 
if (s->twn == NTW || s_trying) { TWWHY(3); return NULL; }        // pairs are also only tried out: not worth it
    void (*f)(void) = NULL; static Cf cf[256]; u8 *top = s_are; Sh t = *s; t.cf = cf; bool ok = true;
    for (int i = 0; i < s->ncf && ok; i++) { cf[i] = s->cf[i]; Cf *c = &cf[i]; if (c->type != C_ALU) continue; u32 k = 0; c->a = dec_alu(s->key, c->w0 & 0x3fffff, (c->w1 >> 18 & 127) + 1, s->st, c->kc, &k); c->n = k; if (!c->a) ok = false; }
    if (ok) { s_tw = true; s_tfail = false; s_tline = 0; s_tp[0] = a; s_tp[1] = b; memset(s_tb, 0, sizeof s_tb); f = jitall(&t); s_tw = false; if (s_tfail) f = NULL; } s_are = top; s_twst[!f]++; int i = s->twn++; s->twa[i] = a; s->twb[i] = b; s->tw[i] = f;
#ifdef PROF
    SYS_Report("TWIN %p (%d): %s %d\n", s->key, s->twn, f ? "yes" : "no", s_tline);
#endif
    return f;
}

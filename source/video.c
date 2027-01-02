// Host video: framebuffers, 2D helpers and the built-in font.
#include "cafe.h"
#include "opt.h"
#include <malloc.h>
#include <ogc/cache.h>
#include <tuxedo/ppc/exception.h>
#include <stdarg.h>
#include "vm.h"
#ifdef ARMBOOT
#include "starlet_io.h"
#endif

GXRModeObj *g_rmode;
bool g_show_drc, g_quit, g_prog; u32 g_frames; bool g_in_menu = true;
static void *s_xfb[2], *s_fifo; static u8 *s_xbase; static u32 s_xh = 480;      // lines each picture has room for
static int s_cur;
static u8 s_font[128 * 256 / 2] ATTRIBUTE_ALIGN(32);          // I4, 16x16 glyphs of 8x16
extern unsigned char console_font_8x16[];

// ---- when it stops: a red screen with everything a photo should show --------------------------------
static int s_row;
static void put(const char *f, ...) {                       // straight into the picture: the GPU may be stuck
    char b[80]; va_list a; va_start(a, f); vsnprintf(b, 77, f, a); va_end(a); if (s_row >= (int)(s_xh - 20) / 16) return;
    u32 y0 = 14 + s_row++ * 16;
    for (int i = 0; b[i] && b[i] != '\n'; i++) for (int y = 0; y < 16; y++) {
        u8 g0 = console_font_8x16[(u8)b[i] * 16 + y]; for (int f = 0; f < 2; f++) { vu32 *p = (vu32 *)s_xfb[f] + (y0 + y) * 320 + (16 + i * 8) / 2;
        u8 g = g0; for (int x = 0; x < 4; x++, g <<= 2) { u32 l = g & 0x80 ? 235 : 60, r = g & 0x40 ? 235 : 60; p[x] = l << 24 | 105 << 16 | r << 8 | 190; } }
    }
}
extern Region g_text;
static const char *where(u32 a) {                            // addresses in the title as in its file
    static char b[4][20]; static int n; char *o = b[n++ & 3];
    u32 at = (u32)g_text.base; if (a >= at && a < at + g_text.size) snprintf(o, 20, "title+%x", (unsigned)(a - at)); else snprintf(o, 20, "%08x", (unsigned)a); return o;
}
static bool mapped(u32 a) { return !(a & 3) && ((a >= 0x80000000 && a < 0x81800000) || (a >= 0x90000000 && a < 0x94000000)); }
static u32 s_bad; static char s_badt[3][80]; static u64 s_badat;
void fatal_show(const char *why, void *ctx) {
    static bool again; if (again) for (;;); again = true;
#ifdef ARMBOOT
    extern bool g_leaving; if (g_leaving) { PPCIrqLockByMsr(); g_dead = true; mail_final(MB_RELOAD); }     // it was on its way out anyway
#endif
    PPCIrqLockByMsr(); PPCContext *c = ctx;                // no more retrace interrupts, so no change of picture: it goes into both
    for (int f = 0; f < 2; f++) for (int i = 0; i < 640 * (int)s_xh / 2; i++) ((vu32 *)s_xfb[f])[i] = 0x3c693cbe;
    s_row = 0; put("WiiU4Wii has stopped. A photo of this screen helps to find out why."); put("%s", why); s_row++;
    if (c) {
        put("PC %s  LR %s  title at %08x", where(c->pc), where(c->lr), (unsigned)(u32)g_text.base);
        for (int i = 0; i < 32; i += 8) put("r%-2d %08x %08x %08x %08x %08x %08x %08x %08x", i, (unsigned)c->gpr[i], (unsigned)c->gpr[i + 1], (unsigned)c->gpr[i + 2], (unsigned)c->gpr[i + 3], (unsigned)c->gpr[i + 4], (unsigned)c->gpr[i + 5], (unsigned)c->gpr[i + 6], (unsigned)c->gpr[i + 7]);
        char b[96] = "called from"; u32 sp = c->gpr[1], n = 11;       // paged stacks lie in real memory all the time, but at an address that needs the page table
        for (int i = 0; i < 6; i++) { u32 *p = vm_peek(sp); if (!p && mapped(sp)) p = (u32 *)sp; if (!p) break; u32 up = *p; p = vm_peek(up + 4); if (!p && mapped(up)) p = (u32 *)(up + 4); if (!p || up <= sp) break; n += snprintf(b + n, sizeof b - n, " %s", where(*p)); if (n > 76) break; sp = up; }
        put("%s", b);
    }
#ifdef ARMBOOT
    vu32 *s = (vu32 *)(PAD_AT | 0xC0000000);
    put("USB: %u repeated, %u short, flush %04x. Swap: %u in, %u out, %u wrong", (unsigned)s[USB_BAD], (unsigned)s[USB_SHORT], (unsigned)s[USB_FLUSH], (unsigned)g_vm.disk_in, (unsigned)g_vm.blk_out, (unsigned)g_vm.bad);
#endif
    if (s_bad) { put("%u bad reads before", (unsigned)s_bad); for (int i = 0; i < 3; i++) put("%s", s_badt[i]); }
    s_row++; for (u32 i = g_lastn > NLAST ? g_lastn - NLAST : 0; i < g_lastn && s_row < 26; i++) put("%s", g_last[i % NLAST]);
    s_row = 27; put("RESET: back to the menu");
#ifdef ARMBOOT
#ifdef AUTORESET                                           // for tests: the button presses itself after 5 s
    for (u64 t = PPCGetTickCount(); PPCGetTickCount() - t < PPCMsToTicks(5000);) ;
#else
    while (*(vu32 *)0xCC003000 & 0x10000) ;
#endif
    g_dead = true; mail_final(MB_RELOAD);
#endif
    for (;;);
}
// A title that reads from an address where nothing is gets a 0 and goes on. What it was about is kept for a photo: the
// first 512 words from the base register on, as Minecraft's tables of small numbers, and which of them are not small.
#ifdef BADTEST
#define BADMAX 2000000000
#else
#define BADMAX 100000
#endif
static bool bad_read(PPCContext *c, u32 dar) {
    u32 at = (u32)g_text.base; if (!g_text.size || c->pc < at || c->pc - at >= g_text.size || s_bad >= BADMAX) return false;
    u32 *ip = vm_peek(c->pc); if (!ip && mapped(c->pc)) ip = (u32 *)c->pc; if (!ip) return false;
    u32 w = *ip, op = w >> 26, x = w >> 1 & 1023, a = w >> 16 & 31, b = w >> 11 & 31;
    if (!(op == 32 || op == 34 || op == 40 || op == 42 || (op == 31 && (x == 23 || x == 87 || x == 279 || x == 343)))) return false;      // whole registers, nothing else changes
    if (!s_bad++) {
        u32 odd = 0, seen = 0, first = 0, v[3] = { 0 }; for (u32 i = 0; i < 512; i++) { u32 q = c->gpr[a] + i * 4, *p = vm_peek(q); if (!p && mapped(q)) p = (u32 *)q; if (!p) continue; seen++; if (*p > 0xffff) { if (!odd) first = i; if (odd < 3) v[odd] = *p; odd++; } }
        snprintf(s_badt[0], 80, "Bad read at %s from %s: %08x", where(c->pc), where(c->lr), (unsigned)dar);
        snprintf(s_badt[1], 80, "r%u %08x r%u %08x r12 %08x r0 %08x", (unsigned)a, (unsigned)c->gpr[a], (unsigned)b, (unsigned)c->gpr[b], (unsigned)c->gpr[12], (unsigned)c->gpr[0]);
        snprintf(s_badt[2], 80, "table: %u of %u odd, from %u: %08x %08x %08x", (unsigned)odd, (unsigned)seen, (unsigned)first, (unsigned)v[0], (unsigned)v[1], (unsigned)v[2]);
        s_badat = PPCGetTickCount();
    }
    c->gpr[w >> 21 & 31] = 0; c->pc += 4; return true;
}
static void bad_show(void) {                             // for half a minute
    if (!s_bad || PPCGetTickCount() - s_badat > PPCMsToTicks(30000)) return;
    char b[80]; snprintf(b, sizeof b, "WiiU4Wii went on after %u bad reads. Please take a photo.", (unsigned)s_bad); gfx_begin2d(640, 480); gfx_quad(0, 24, 640, 76, 0x301020ff); gfx_text(8, 28, 8, 16, 0xffffffff, b);
    for (int i = 0; i < 3; i++) gfx_text(8, 46 + i * 17, 8, 16, 0xffffffff, s_badt[i]);
}
static void panic(unsigned id, PPCContext *c) {
    static const char *const N[] = { [1] = "Reset", [2] = "Machine check", [3] = "Bad memory access", [4] = "Jump to nowhere", [6] = "Alignment", [7] = "Illegal instruction", [8] = "FPU" };
    char b[80]; u32 dar, dsisr; __asm__("mfspr %0,19; mfspr %1,18" : "=r"(dar), "=r"(dsisr)); if (id == 3 && bad_read(c, dar)) return; snprintf(b, sizeof b, "%s (%u), address %08x, reason %08x", id < 9 && N[id] ? N[id] : "Exception", id, (unsigned)dar, (unsigned)dsisr); fatal_show(b, c);
}

// The GPU's 1 MB of texture memory. The library gives every texture that is loaded the next 32 KB, even the one that was
// there a moment ago, and holds half of the memory for palettes, which nothing here has. So: four places of 128 KB (and
// as much again for every other mip level), and a texture finds the place it had, with what was read of it.
static GXTexRegion s_reg[4];
static GXTexRegion *tex_place(const GXTexObj *o, u8 map) {
    static const void *img[4]; static u32 used[4], n; static u8 at[8] = { 255, 255, 255, 255, 255, 255, 255, 255 }; const void *p = GX_GetTexObjData(o); int r = -1;
    for (int i = 0; i < 4; i++) { bool other = false; for (int m = 0; m < 3; m++) if (m != map && at[m] == i) other = true; if (other) continue; if (img[i] == p && p) { r = i; break; } if (r < 0 || used[i] < used[r]) r = i; }
    if (r < 0) r = map & 3; img[r] = p; used[r] = ++n; at[map & 7] = r; return &s_reg[r];
}
bool g_cable;
static void pick(void) {
    // 480p with a component cable, else 480i; also on PAL consoles, which would start in 576i.
    // 640 pixels stay 640 of the 720 of a TV line: no widening.
    u32 tv = VIDEO_GetCurrentTvMode(); g_cable = VIDEO_HaveComponentCable(); g_prog = g_cable && !g_480i;
    static GXRModeObj mode; g_rmode = &mode;
    mode = tv == VI_PAL || tv == VI_EURGB60 ? (g_prog ? TVEurgb60Hz480Prog : TVEurgb60Hz480IntDf) : tv == VI_MPAL ? (g_prog ? TVMpal480Prog : TVMpal480IntDf) : (g_prog ? TVNtsc480Prog : TVNtsc480IntDf);
    mode.viWidth = 640; mode.viXOrigin = 40;
}
static void filter(void) { GX_SetCopyFilter(g_rmode->aa, g_rmode->sample_pattern, GX_TRUE, g_rmode->vfilter); GX_SetFieldMode(g_rmode->field_rendering, ((g_rmode->viHeight == 2 * g_rmode->xfbHeight) ? GX_ENABLE : GX_DISABLE)); }
void video_mode(void) {
    bool was = g_prog; pick(); if (was == g_prog) return; GX_DrawDone(); filter();
    VIDEO_SetBlack(true); VIDEO_Flush(); VIDEO_WaitVSync(); VIDEO_Configure(g_rmode); VIDEO_SetNextFramebuffer(s_xfb[s_cur]); VIDEO_Flush(); VIDEO_WaitVSync(); VIDEO_WaitVSync(); VIDEO_SetBlack(false); VIDEO_Flush();
}
void video_init(void) {
    VIDEO_Init(); pick();
    s_xbase = (u8 *)SYS_GetArena1Hi() - 2 * 640 * 480 * 2; SYS_SetArena1Hi(s_xbase); s_xfb[0] = MEM_K0_TO_K1(s_xbase); s_xfb[1] = MEM_K0_TO_K1(s_xbase + 640 * 480 * 2);      // at the top: see video_shrink()
    for (int i = 0; i < 2; i++) VIDEO_ClearFrameBuffer(g_rmode, s_xfb[i], COLOR_BLACK);
    VIDEO_Configure(g_rmode); VIDEO_SetNextFramebuffer(s_xfb[0]); VIDEO_SetBlack(false); VIDEO_Flush(); VIDEO_WaitVSync();
    s_fifo = memalign(32, 256 * 1024); memset(s_fifo, 0, 256 * 1024);
    ((vu32 *)0xCC003000)[6] = 1; for (u64 t = PPCGetTickCount(); PPCGetTickCount() - t < PPCUsToTicks(100);) ; ((vu32 *)0xCC003000)[6] = 0;      // the GPU does not notice a restart of the processor: it may be in the middle of a command
    GX_Init(s_fifo, 256 * 1024);
    for (int i = 0; i < 4; i++) GX_InitTexCacheRegion(&s_reg[i], GX_FALSE, i << 17, GX_TEXCACHE_128K, 0x80000 + (i << 17), GX_TEXCACHE_128K);
    GX_SetTexRegionCallback((GXTexRegionCallback)tex_place);
    GX_SetCopyClear((GXColor){ 0, 0, 0, 255 }, GX_MAX_Z24);
    GX_SetDispCopyYScale(GX_GetYScaleFactor(g_rmode->efbHeight, g_rmode->xfbHeight));
    GX_SetDispCopySrc(0, 0, g_rmode->fbWidth, g_rmode->efbHeight);
    GX_SetDispCopyDst(g_rmode->fbWidth, g_rmode->xfbHeight);
    filter();
    GX_SetPixelFmt(GX_PF_RGB8_Z24, GX_ZC_LINEAR);
    GX_SetCullMode(GX_CULL_NONE); GX_SetDispCopyGamma(GX_GM_1_0);
    GX_CopyDisp(s_xfb[1], GX_TRUE); GX_DrawDone();
    for (int c = 0; c < 256; c++) for (int y = 0; y < 16; y++) for (int x = 0; x < 8; x++) {
        if (!(console_font_8x16[c * 16 + y] & (0x80 >> x))) continue;
        int px = (c & 15) * 8 + x, py = (c >> 4) * 16 + y;
        s_font[(py / 8) * (128 / 8) * 32 + (px / 8) * 32 + (py & 7) * 4 + (px & 7) / 2] |= px & 1 ? 0x0f : 0xf0;
    }
    DCFlushRange(s_font, sizeof s_font);
    PPCExcptCurPanicFn = panic;
}
// How high the picture is. The Wii U's is 16:9. 640 of a TV line's 704 pixels are used, one for one, which is sharp; so that
// shapes are right, 432 lines go with that on a 16:9 screen and 328 on a 4:3 one, between black bars. 480 fills the height.
u32 g_gh = 480;
static const u16 H_[4] = { 432, 328, 480, 480 };
// A frame buffer is never wider than 640, so a picture that reaches the sides of a 16:9 screen has to be widened by the TV chip, which softens it.
static void wide(void) { if (g_opt.tv != 3) return; g_rmode->viWidth = 704; g_rmode->viXOrigin = 8; VIDEO_Configure(g_rmode); VIDEO_Flush(); VIDEO_WaitVSync(); }
static void black(void) { for (int i = 0; i < 2; i++) for (u32 k = 0; k < 320 * s_xh; k++) ((vu32 *)s_xfb[i])[k] = 0x10801080; }
void video_shape(void) { g_gh = H_[g_opt.tv]; black(); GX_SetDispCopySrc(0, 0, 640, g_gh); GX_SetDispCopyDst(640, g_gh); }
// A retail title starts: the two pictures keep only the lines that are drawn, the TV chip makes the black bars. They move
// to the end of what they had; returns how many bytes are free in front of them now.
u32 video_shrink(void) {
    wide(); u32 h = H_[g_opt.tv]; if (h == s_xh) return 0;
    VIDEO_SetBlack(true); VIDEO_Flush(); VIDEO_WaitVSync(); GX_DrawDone();
    u32 was = s_xh, n = 2 * 1280 * (was - h); s_xh = h; s_cur = 0; for (int i = 0; i < 2; i++) s_xfb[i] = MEM_K0_TO_K1(s_xbase + n + i * 1280 * h);
    black();
    g_rmode->viYOrigin += (was - h) / 2; g_rmode->viHeight = g_rmode->xfbHeight = g_rmode->efbHeight = h;
    VIDEO_Configure(g_rmode); VIDEO_SetNextFramebuffer(s_xfb[0]); VIDEO_SetBlack(false); VIDEO_Flush(); VIDEO_WaitVSync(); video_shape(); return n;
}
static void fps(void) {                                     // frames of the title, drawn or not
    static u64 t0; static u32 n0; static char s[48] = "FPS --"; static int w = 6; u64 t = PPCGetTickCount(); u32 ms = PPCTicksToMs(t - t0);
    if (!t0) { t0 = t; n0 = g_frames; }
    else if (ms >= 1000) { u32 f = (g_frames - n0) * 100000ull / ms; w = snprintf(s, sizeof s, "FPS %u.%02u", (unsigned)f / 100, (unsigned)f % 100); if (g_vm.blk_out) w += snprintf(s + w, sizeof s - w, "  %u MB written", (unsigned)g_vm.blk_out / 16); t0 = t; n0 = g_frames; }
    gfx_begin2d(640, g_gh); gfx_quad(16, 18, w * 8 + 8, 20, 0x000000ff); gfx_text(20, 20, 8, 16, 0xffff00ff, s);
}
void video_copy(void) {                                     // the frame buffer as it is now will be the next picture
    if (!g_in_menu) bad_show();
    if (g_opt.fps && !g_in_menu) fps();
    GX_DrawDone(); GX_CopyDisp((u8 *)s_xfb[s_cur ^ 1] + (s_xh - g_gh) / 2 * 1280, GX_FALSE); GX_DrawDone();
}
void video_present(bool vsync) { video_copy(); video_flip(vsync); }
void video_flip(bool vsync) {
    g_frames++; s_cur ^= 1;
    VIDEO_SetNextFramebuffer(s_xfb[s_cur]); VIDEO_Flush();
    static u64 last; u64 now = PPCGetTickCount(); if (vsync && now - last < PPCMsToTicks(34)) VIDEO_WaitVSync(); last = now;       // a slow picture has nothing to wait for
}
static void vtx(bool tex) {
    GX_ClearVtxDesc();
    GX_SetVtxDesc(GX_VA_POS, GX_DIRECT); GX_SetVtxDesc(GX_VA_CLR0, GX_DIRECT);
    GX_SetVtxAttrFmt(GX_VTXFMT7, GX_VA_POS, GX_POS_XY, GX_F32, 0); GX_SetVtxAttrFmt(GX_VTXFMT7, GX_VA_CLR0, GX_CLR_RGBA, GX_RGBA8, 0);
    if (tex) { GX_SetVtxDesc(GX_VA_TEX0, GX_DIRECT); GX_SetVtxAttrFmt(GX_VTXFMT7, GX_VA_TEX0, GX_TEX_ST, GX_F32, 0); }
    GX_SetNumTexGens(tex ? 1 : 0);
    GX_SetTexCoordGen(GX_TEXCOORD0, GX_TG_MTX2x4, GX_TG_TEX0, GX_IDENTITY);
    GX_SetTevOp(GX_TEVSTAGE0, tex ? GX_MODULATE : GX_PASSCLR);
    GX_SetTevOrder(GX_TEVSTAGE0, tex ? GX_TEXCOORD0 : GX_TEXCOORDNULL, tex ? GX_TEXMAP0 : GX_TEXMAP_NULL, GX_COLOR0A0);
}
void gfx_begin2d(float w, float h) {
    Mtx44 p; Mtx m;
    GX_SetViewport(0, 0, g_rmode->fbWidth, g_gh, 0, 1);
    GX_SetScissor(0, 0, g_rmode->fbWidth, g_gh);
    float cut = h == 480 && g_gh == 432 ? 24 : 0;              // the menu's pages are made for 480 lines: nothing is in the outer ones
    guOrtho(p, cut, h - cut, 0, w, 0, 1); GX_LoadProjectionMtx(p, GX_ORTHOGRAPHIC);
    guMtxIdentity(m); GX_LoadPosMtxImm(m, GX_PNMTX0); GX_SetCurrentMtx(GX_PNMTX0);
    GX_SetZMode(GX_FALSE, GX_ALWAYS, GX_FALSE); GX_SetCullMode(GX_CULL_NONE);
    GX_SetAlphaCompare(GX_ALWAYS, 0, GX_AOP_AND, GX_ALWAYS, 0);
    GX_SetNumChans(1); GX_SetNumTevStages(1); GX_SetNumIndStages(0);
    GX_SetChanCtrl(GX_COLOR0A0, GX_DISABLE, GX_SRC_REG, GX_SRC_VTX, GX_LIGHTNULL, GX_DF_NONE, GX_AF_NONE);
    GX_SetColorUpdate(GX_TRUE); GX_SetAlphaUpdate(GX_TRUE);
    GX_SetBlendMode(GX_BM_BLEND, GX_BL_SRCALPHA, GX_BL_INVSRCALPHA, GX_LO_CLEAR);
}
static void quad(float x, float y, float w, float h, u32 c, bool t, float u0, float v0, float u1, float v1) {
    GX_Position2f32(x, y); GX_Color1u32(c); if (t) GX_TexCoord2f32(u0, v0);
    GX_Position2f32(x + w, y); GX_Color1u32(c); if (t) GX_TexCoord2f32(u1, v0);
    GX_Position2f32(x + w, y + h); GX_Color1u32(c); if (t) GX_TexCoord2f32(u1, v1);
    GX_Position2f32(x, y + h); GX_Color1u32(c); if (t) GX_TexCoord2f32(u0, v1);
}
void gfx_quad(float x, float y, float w, float h, u32 c) {
    vtx(false); GX_Begin(GX_QUADS, GX_VTXFMT7, 4); quad(x, y, w, h, c, false, 0, 0, 0, 0); GX_End();
}
void gfx_tex2d(void *tex, u16 w, u16 h, u8 fmt, float dw, float dh) {
    GXTexObj o; GX_InitTexObj(&o, tex, w, h, fmt, GX_CLAMP, GX_CLAMP, GX_FALSE);
    GX_InitTexObjLOD(&o, GX_LINEAR, GX_LINEAR, 0, 0, 0, GX_FALSE, GX_FALSE, GX_ANISO_1);
    GX_InvalidateTexAll(); GX_LoadTexObj(&o, GX_TEXMAP0);
    vtx(true); GX_Begin(GX_QUADS, GX_VTXFMT7, 4); quad(0, 0, dw, dh, 0xffffffff, true, 0, 0, 1, 1); GX_End();
}
void gfx_text(float x, float y, float cw, float ch, u32 rgba, const char *s) {
    int n = 0; for (const char *p = s; *p; p++) n += *p != ' ' && *p != '\n';
    if (!n) return;
    GXTexObj o; GX_InitTexObj(&o, s_font, 128, 256, GX_TF_I4, GX_CLAMP, GX_CLAMP, GX_FALSE);
    GX_InitTexObjLOD(&o, GX_LINEAR, GX_LINEAR, 0, 0, 0, GX_FALSE, GX_FALSE, GX_ANISO_1);
    GX_LoadTexObj(&o, GX_TEXMAP0);
    vtx(true); GX_Begin(GX_QUADS, GX_VTXFMT7, n * 4);
    for (float cx = x; *s; s++) {
        u8 c = *s;
        if (c == '\n') { cx = x; y += ch; continue; }
        if (c != ' ') quad(cx, y, cw, ch, rgba, true, (c & 15) / 16.0f, (c >> 4) / 16.0f, ((c & 15) + 1) / 16.0f, ((c >> 4) + 1) / 16.0f);
        cx += cw;
    }
    GX_End();
}

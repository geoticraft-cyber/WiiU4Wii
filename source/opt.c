// Settings, one "name=value" per line. /wiiu/wiiu4wii.cfg on the start-up disk
// holds those for every title; /wiiu/config/<title>.cfg is written by the menu
// when they are changed for one title.
//   swap=auto|off|force   use /wiiu/swap.bin when memory runs out / never / for every allocation (testing)
//   fast=1|0              translate shaders to PowerPC code, keep fonts across unchanged sizes, reuse textures
//   draw=N                titles with shaders: draw one frame in N, 0: as time allows (the game's logic runs for all of them)
//   width=N               widest shadow or reflection (432, 320 or 216)
// Only in development builds (make SOFTDRAW=1):
//   gx=0                  draw everything in software
//   shade=0|1|2           software GPU: every pixel, 2x1 or 2x2 pixels of a 3D triangle share a shader run
//   aa=0|1                software GPU: run the title's own edge smoothing (FXAA) too; slow
//   tv=0|1|2|3            the TV is 16:9, 4:3, the picture fills its height, or all of a 16:9 TV (softer)
//   stick=0|1|2           Nunchuk: 0 as the title needs it, 1 walks, 2 moves the camera
//   drc fps ab dpad catchup = 0|1    as in the menu
//   storage=sd|usb  swapdisk=sd|usb           only in wiiu4wii.cfg
//   video=auto|480i       480i even with a component cable, for a TV that takes nothing else; only in wiiu4wii.cfg
#include "cafe.h"
#include <ogc/cache.h>
#include <sys/stat.h>
#include "opt.h"
#ifndef TVDEF
#define TVDEF 0
#endif
Options g_opt = { .tv = TVDEF, .swap = SWAP_AUTO, .fast = true, .every = 0, .width = 432, .catchup = true,
#ifdef SOFTDRAW
    .shade = 1, .gx = true
#endif
}, g_opt_all;
bool g_store_usb, g_swap_sd, g_480i;
static Options s_was; static bool s_own;
static char s_root[8];
static const struct { const char *name; bool *v; } BOOLS[] = {
    { "fast", &g_opt.fast }, { "drc", &g_opt.drc }, { "fps", &g_opt.fps },
    { "ab", &g_opt.ab }, { "dpad", &g_opt.dpad }, { "catchup", &g_opt.catchup },
#ifdef SOFTDRAW
    { "aa", &g_opt.aa }, { "gx", &g_opt.gx }
#endif
};
static bool rd_cfg(const char *path) {
    FILE *f = fopen(path, "r"); char l[80]; if (!f) return false;
    while (fgets(l, sizeof l, f)) {
        char *v = strchr(l, '='); if (!v) continue; *v++ = 0;
        if (!strcmp(l, "swap")) g_opt.swap = *v == 'o' ? SWAP_OFF : *v == 'f' ? SWAP_FORCE : SWAP_AUTO;
        bool old = !strcmp(l, "drawevery");               // up to 0.7, where 30 was what everybody had
        if (old || !strcmp(l, "draw")) { g_opt.every = atoi(v); if (g_opt.every < 0 || (old && g_opt.every == 30)) g_opt.every = 0; }
        if (!strcmp(l, "width")) { g_opt.width = atoi(v); if (g_opt.width < 64 || g_opt.width > 432) g_opt.width = 432; }
        if (!strcmp(l, "tv")) { g_opt.tv = atoi(v); if (g_opt.tv < 0 || g_opt.tv > 3) g_opt.tv = 0;
#ifdef TVFORCE
            g_opt.tv = TVFORCE;             // for measuring: whatever was saved
#endif
        }
        if (!strcmp(l, "stick")) { g_opt.stick = atoi(v); if (g_opt.stick < 0 || g_opt.stick > 2) g_opt.stick = 0; }
#ifdef SOFTDRAW
        if (!strcmp(l, "shade")) { g_opt.shade = atoi(v); if (g_opt.shade < 0 || g_opt.shade > 2) g_opt.shade = 1; }
#endif
        if (!strcmp(l, "storage")) g_store_usb = *v == 'u';
        if (!strcmp(l, "swapdisk")) g_swap_sd = *v == 's';
        if (!strcmp(l, "video")) g_480i = *v == '4';
        for (int i = 0; i < sizeof BOOLS / sizeof *BOOLS; i++) if (!strcmp(l, BOOLS[i].name)) *BOOLS[i].v = *v == '1';
    }
    fclose(f); return true;
}
static bool wr_cfg(const char *path, bool menu) {
    FILE *f = fopen(path, "w"); if (!f) return false;
    fprintf(f, "swap=%s\ndraw=%d\nwidth=%d\ntv=%d\nstick=%d\n", g_opt.swap == SWAP_OFF ? "off" : g_opt.swap == SWAP_FORCE ? "force" : "auto", g_opt.every, g_opt.width, g_opt.tv, g_opt.stick);
#ifdef SOFTDRAW
    fprintf(f, "shade=%d\n", g_opt.shade);
#endif
    for (int i = 0; i < sizeof BOOLS / sizeof *BOOLS; i++) fprintf(f, "%s=%d\n", BOOLS[i].name, *BOOLS[i].v);
    if (menu) fprintf(f, "storage=%s\nswapdisk=%s\nvideo=%s\n", g_store_usb ? "usb" : "sd", g_swap_sd ? "sd" : "usb", g_480i ? "480i" : "auto");
    return !fclose(f);
}
void opt_load(const char *root) {
    char p[64]; snprintf(s_root, sizeof s_root, "%s", root);
    snprintf(p, sizeof p, "%s/wiiu/wiiu4wii.cfg", root);
    if (!rd_cfg(p)) { snprintf(p, sizeof p, "%s/wiiu/wiicafe.cfg", root); rd_cfg(p); }     // its name up to 0.5
    g_opt_all = g_opt; video_mode();
}
void opt_save_menu(void) {
    char p[64]; if (!*s_root) return;
    Options o = g_opt; g_opt = g_opt_all;
    snprintf(p, sizeof p, "%s/wiiu", s_root); mkdir(p, 0777);
    snprintf(p, sizeof p, "%s/wiiu/wiiu4wii.cfg", s_root); wr_cfg(p, true);
    g_opt = o;
}
static void title_path(char *p, u32 n, const char *title) {
    int k = snprintf(p, n, "%s/wiiu/config/", s_root);
    for (; *title && k < 60; title++) {
        char c = *title; bool ok = (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
        if (ok || p[k - 1] != '_') p[k++] = ok ? c : '_';
    }
    strcpy(p + k, ".cfg");
}
bool opt_title(const char *title) {
    char p[80]; title_path(p, sizeof p, title); bool usb = g_store_usb, sd = g_swap_sd;
    g_opt = g_opt_all; s_own = rd_cfg(p); s_was = g_opt; g_store_usb = usb; g_swap_sd = sd; return s_own;
}
void opt_save_title(const char *title) {
    char p[80]; if (!*s_root || !memcmp(&s_was, &g_opt, sizeof g_opt)) return;
    snprintf(p, sizeof p, "%s/wiiu", s_root); mkdir(p, 0777); strcat(p, "/config"); mkdir(p, 0777);
    title_path(p, sizeof p, title); if (wr_cfg(p, false)) s_was = g_opt; else LOG("cannot write %s", p);
}

// SDL_ttf throws all rendered glyphs away in TTF_SetFontSizeDPI, even when the
// size is the one already set. Titles that set the size before every string
// then rasterise all their text every frame. Skip such calls.
typedef int (*SetSize)(void *font, int pt, u32 h, u32 v); typedef void (*Close)(void *font);
static struct { void *font; int pt; u32 h, v; } s_font[16];
static u32 s_thunk[2][2] ATTRIBUTE_ALIGN(32); u32 g_font_skips;
static int set_size(void *font, int pt, u32 h, u32 v) {
    int k = -1; for (int i = 0; i < 16; i++) { if (s_font[i].font == font) { k = i; break; } if (!s_font[i].font) k = i; }
    if (font && k >= 0 && s_font[k].font == font && s_font[k].pt == pt && s_font[k].h == h && s_font[k].v == v) { g_font_skips++; return 0; }
    int r = ((SetSize)s_thunk[0])(font, pt, h, v);
    if (k >= 0) { s_font[k].font = r ? NULL : font; s_font[k].pt = pt; s_font[k].h = h; s_font[k].v = v; }
    return r;
}
static void close_font(void *font) {
    for (int i = 0; i < 16; i++) if (s_font[i].font == font) s_font[i].font = NULL;
    ((Close)s_thunk[1])(font);
}
static bool movable(u32 op) { u32 p = op >> 26; return p != 16 && p != 18 && p != 19; }   // not a branch
static void hook(u32 *f, void *to, u32 *thunk) {
    thunk[0] = f[0]; thunk[1] = 0x48000000 | (((u32)(f + 1) - (u32)(thunk + 1)) & 0x03fffffc);
    f[0] = 0x48000000 | (((u32)to - (u32)f) & 0x03fffffc);
    DCFlushRange(thunk, 32); ICInvalidateRange(thunk, 32); DCFlushRange(f, 4); ICInvalidateRange(f, 4);
}
void opt_patch(u32 *setsize, u32 *close) {
    if (!g_opt.fast || !setsize || !close || !movable(*setsize)) return;
    if (!movable(*close)) {                                // CloseFont often starts with a test and a tail call
        LOG("font cache: not applicable"); return;
    }
    hook(setsize, set_size, s_thunk[0]); hook(close, close_font, s_thunk[1]);
    LOG("font cache: kept across unchanged sizes");
}

#pragma once
enum { SWAP_OFF, SWAP_AUTO, SWAP_FORCE };
typedef struct {
    int swap; bool fast; int every;                            // see opt.c
    int width;                                                 // widest shadow, reflection (or software picture)
#ifdef SOFTDRAW
    bool gx;                                                   // the Wii's GPU draws the big picture (latte_gx.inc)
    int shade;                                                 // software GPU: 0 every pixel, 1 2x1, 2 2x2 pixels share a shader run
    bool aa;                                                   // software GPU: the title's own FXAA
#endif
    int tv;                                                    // shape of the TV: 0 16:9, 1 4:3, 2 fill the height, 3 all of 16:9
    int stick;                                                 // the Nunchuk: 0 by title, 1 walks, 2 moves the camera
    bool drc, fps, ab, dpad, catchup;
} Options;
// Drawing everything in software is a reference for development only (make SOFTDRAW=1).
#ifdef SOFTDRAW
#define USE_GX g_opt.gx
#define SHADE g_opt.shade
#define USE_AA g_opt.aa
#else
#define USE_GX true
#define SHADE 0
#define USE_AA false
#endif
extern Options g_opt, g_opt_all;                               // for this title; for titles without settings
extern bool g_480i;                                            // not 480p, whatever the cable
extern bool g_store_usb, g_swap_sd;                            // what the menu shows; where the swap file is looked for first
extern u32 g_font_skips;
void opt_load(const char *root);
void opt_save_menu(void);
bool opt_title(const char *title);                             // g_opt for one title; true if it has settings of its own
void opt_save_title(const char *title);
void opt_patch(u32 *setsize, u32 *close);

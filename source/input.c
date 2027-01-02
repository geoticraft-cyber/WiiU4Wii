// Controllers -> GamePad. Wii Remote (sideways, +Nunchuk, Classic) and GameCube pad.
#include "cafe.h"
#include "opt.h"
#ifndef ARMBOOT                 // without IOS there is no Bluetooth stack: GameCube pad only
#include <wiiuse/wpad.h>
#endif
#include <vpad/input.h>
#ifdef ARMBOOT
#include "starlet_io.h"
#endif
#include <math.h>

// Drawing a frame can take longer than a button is held. Look at the pad on
// every retrace, so that such a press still reaches the title once.
static vu32 s_seen; vu8 g_pad; volatile bool g_pad_on;        // the first port with a controller in it
#ifdef ARMBOOT                  // Wii Remote and Nunchuk, as starlet/bt.c leaves them
enum { R_LEFT = 0x100, R_RIGHT = 0x200, R_DOWN = 0x400, R_UP = 0x800, R_PLUS = 0x1000, R_Z = 0x2000, R_C = 0x4000,
       R_2 = 1, R_1 = 2, R_B = 4, R_A = 8, R_MINUS = 16, R_HOME = 128 };
static vu32 s_seen3, s_tap; static vu8 s_tapn[4]; static u32 s_tapf[4]; extern u32 g_latte_pics; static bool s_gc;          // tap: directions pressed lately: each lasts a quarter of a second and two of the title's pictures, but not over half a second
bool g_fw_other;                 // armboot.bin of another version: what lies there is not ours
int remote(u32 *in) { vu32 *s = (vu32 *)(PAD_AT | 0xC0000000); u32 st = g_fw_other ? 0 : s[0]; if (st > 3) st = 0; u32 v = st >= 2 ? s[1] : 0; if (in) *in = v; return st; }
// Classic Controller (Pro), Wii U Pro Controller: all the buttons of the GamePad, as they send them. 0: none there.
enum { P_RIGHT = 0x8000, P_DOWN = 0x4000, P_L = 0x2000, P_MINUS = 0x1000, P_HOME = 0x800, P_PLUS = 0x400, P_R = 0x200, P_ZL = 0x80, P_B = 0x40, P_Y = 0x20, P_A = 0x10, P_X = 8, P_ZR = 4,
       P_LEFT = 2, P_UP = 1, P_L3 = 0x20000, P_R3 = 0x10000 };
static vu32 s_seen4;
int input_kind(void) { vu32 *s = (vu32 *)(PAD_AT | 0xC0000000); return remote(NULL) == 3 && s[3] < 3 ? s[3] : 0; }
static u32 held4(float v[4]) {
    vu32 *s = (vu32 *)(PAD_AT | 0xC0000000); u32 lv = IRQ_Disable(), b = s_seen4, k = input_kind(), t = k ? s[5] : 0; if (k) b |= s[4]; s_seen4 = 0; IRQ_Restore(lv);
    for (int i = 0; i < 4; i++) v[i] = (s8)(t >> (24 - 8 * i)) / 110.f; return b;
}
bool input_ready(void) { return s_gc || remote(NULL) == 3; }
static u32 held3(float *x, float *y) {
    u32 v, lv = IRQ_Disable(); remote(&v); u32 b = v >> 16 | s_seen3; s_seen3 = 0; IRQ_Restore(lv);
    *x = (s8)(v >> 8) / 110.f; *y = (s8)v / 110.f; return b;
}
#endif
static void look(u32 n) { PADStatus st[PAD_CHANMAX]; u32 on = PAD_Read(st); if (!(on & PAD_CHAN0_BIT >> g_pad)) for (int i = 0; i < 4; i++) if (on & PAD_CHAN0_BIT >> i) { g_pad = i; break; } bool gc = on & PAD_CHAN0_BIT >> g_pad; g_pad_on = gc; if (gc) s_seen |= st[g_pad].button;
#ifdef ARMBOOT
    u32 v; remote(&v); s_seen3 |= v >> 16; s_gc = gc; if (input_kind()) s_seen4 |= ((vu32 *)(PAD_AT | 0xC0000000))[4];
    u32 t = 0; for (int i = 0; i < 4; i++) { static u8 was; u8 m = 1 << i; if (v >> 24 & m) { if (!(was & m)) { s_tapf[i] = g_latte_pics; s_tapn[i] = 30; } was |= m; } else was &= ~m; if (s_tapn[i]) { s_tapn[i]--; if (s_tapn[i] < 15 && g_latte_pics - s_tapf[i] > 2) s_tapn[i] = 0; else t |= 0x100 << i; } } s_tap = t;
#endif
}
void input_init(void) {
    PAD_Init(); VIDEO_SetPostRetraceCallback(look);
#ifndef ARMBOOT
    WPAD_Init();
    WPAD_SetDataFormat(WPAD_CHAN_0, WPAD_FMT_BTNS_ACC_IR);
    WPAD_SetVRes(WPAD_CHAN_0, 1280, 720);
#endif
}
static float clampf(float v) { return v > 1 ? 1 : v < -1 ? -1 : fabsf(v) < 0.15f ? 0 : v; }
#ifndef ARMBOOT
static void stick(const joystick_t *j, float *x, float *y) {
    float m = j->mag > 1 ? 1 : j->mag, a = j->ang * (float)M_PI / 180.0f;
    if (!(m > 0.15f)) return;
    *x = m * sinf(a); *y = m * cosf(a);
}
#endif
#define M(have, bit, to) if ((have) & (bit)) p->hold |= VPAD_BUTTON_##to
void input_read(Pad *p) {
    static u32 prev;
    memset(p, 0, sizeof *p);
    PAD_ScanPads();
    u32 lv = IRQ_Disable(), g = PAD_ButtonsHeld(g_pad) | s_seen; s_seen = 0; IRQ_Restore(lv);
    M(g, PAD_BUTTON_A, A); M(g, PAD_BUTTON_B, B); M(g, PAD_BUTTON_X, X); M(g, PAD_BUTTON_Y, Y);
    M(g, PAD_BUTTON_LEFT, LEFT); M(g, PAD_BUTTON_RIGHT, RIGHT); M(g, PAD_BUTTON_UP, UP); M(g, PAD_BUTTON_DOWN, DOWN);
    M(g, PAD_BUTTON_START, PLUS); M(g, PAD_TRIGGER_L, ZL); M(g, PAD_TRIGGER_R, ZR);
    p->lx = clampf(PAD_StickX(g_pad) / 80.0f); p->ly = clampf(PAD_StickY(g_pad) / 80.0f);
    p->rx = clampf(PAD_SubStickX(g_pad) / 70.0f); p->ry = clampf(PAD_SubStickY(g_pad) / 70.0f);
    u32 sys = g & PAD_TRIGGER_Z ? 1 : 0; if (sys && g & (PAD_TRIGGER_L | PAD_TRIGGER_R)) { p->hold &= ~(VPAD_BUTTON_ZL | VPAD_BUTTON_ZR); M(g, PAD_TRIGGER_L, L); M(g, PAD_TRIGGER_R, R); sys = 0; }      // with Z held: the upper pair

#ifdef ARMBOOT
    // Ten fingers' worth of GamePad on a remote and a Nunchuk. Titles played from the side need the stick to walk and
    // buttons to run and jump. Those with a camera of their own get it on the Nunchuk, walk with the D-pad, and dig and
    // build with the two triggers.
    float x, y; u32 q = held3(&x, &y), both = R_PLUS | R_MINUS; x = clampf(x); y = clampf(y);
    bool cam = g_opt.stick ? g_opt.stick == 2 : g_title.camera;
    if ((q & both) == both) { q &= ~both; sys |= 1; }
    M(q, R_A, A); M(q, R_PLUS, PLUS);
    if (cam) {
        q |= s_tap;                                      // Minecraft looks for the stick so seldom that it misses a short press
        M(q, R_B, ZR); M(q, R_Z, ZL); M(q, R_C, X); M(q, R_1, B); M(q, R_2, R); M(q, R_MINUS, Y);
        if (x) p->rx = x; if (y) p->ry = y;
        int dx = !!(q & R_RIGHT) - !!(q & R_LEFT), dy = !!(q & R_UP) - !!(q & R_DOWN); float k = dx && dy ? .71f : 1; if (dx) p->lx = dx * k; if (dy) p->ly = dy * k;
    } else {
        M(q, R_B, B); M(q, R_Z, Y); M(q, R_C, R); M(q, R_1, X); M(q, R_2, ZR); M(q, R_MINUS, MINUS);
        M(q, R_LEFT, LEFT); M(q, R_RIGHT, RIGHT); M(q, R_UP, UP); M(q, R_DOWN, DOWN);
        if (x) p->lx = x; if (y) p->ly = y;
    }
    if (q & R_HOME) sys |= 2;
    float v[4]; q = held4(v);
    if ((q & (P_PLUS | P_MINUS)) == (P_PLUS | P_MINUS)) { q &= ~(P_PLUS | P_MINUS); sys |= 1; }
    M(q, P_A, A); M(q, P_B, B); M(q, P_X, X); M(q, P_Y, Y); M(q, P_L, L); M(q, P_R, R); M(q, P_ZL, ZL); M(q, P_ZR, ZR); M(q, P_PLUS, PLUS); M(q, P_MINUS, MINUS);
    M(q, P_LEFT, LEFT); M(q, P_RIGHT, RIGHT); M(q, P_UP, UP); M(q, P_DOWN, DOWN); M(q, P_L3, STICK_L); M(q, P_R3, STICK_R);
    float *to[4] = { &p->lx, &p->ly, &p->rx, &p->ry }; for (int i = 0; i < 4; i++) if ((v[i] = clampf(v[i]))) *to[i] = v[i];
    if (q & P_HOME) sys |= 2;
#else
    WPAD_ScanPads();
    WPADData *w = WPAD_Data(0); u32 b = WPAD_ButtonsHeld(0), type;
    if (WPAD_Probe(0, &type) == WPAD_ERR_NONE && w) {
        if (w->exp.type == WPAD_EXP_CLASSIC) {
            M(b, WPAD_CLASSIC_BUTTON_A, A); M(b, WPAD_CLASSIC_BUTTON_B, B); M(b, WPAD_CLASSIC_BUTTON_X, X); M(b, WPAD_CLASSIC_BUTTON_Y, Y);
            M(b, WPAD_CLASSIC_BUTTON_LEFT, LEFT); M(b, WPAD_CLASSIC_BUTTON_RIGHT, RIGHT); M(b, WPAD_CLASSIC_BUTTON_UP, UP); M(b, WPAD_CLASSIC_BUTTON_DOWN, DOWN);
            M(b, WPAD_CLASSIC_BUTTON_PLUS, PLUS); M(b, WPAD_CLASSIC_BUTTON_MINUS, MINUS); M(b, WPAD_CLASSIC_BUTTON_FULL_L, L); M(b, WPAD_CLASSIC_BUTTON_FULL_R, R);
            M(b, WPAD_CLASSIC_BUTTON_ZL, ZL); M(b, WPAD_CLASSIC_BUTTON_ZR, ZR);
            stick(&w->exp.classic.ljs, &p->lx, &p->ly); stick(&w->exp.classic.rjs, &p->rx, &p->ry);
            if (b & WPAD_CLASSIC_BUTTON_HOME) sys |= 2;
        } else if (w->exp.type == WPAD_EXP_NUNCHUK) {
            M(b, WPAD_BUTTON_A, A); M(b, WPAD_BUTTON_1, X); M(b, WPAD_NUNCHUK_BUTTON_Z, B); M(b, WPAD_NUNCHUK_BUTTON_C, Y);
            M(b, WPAD_BUTTON_LEFT, LEFT); M(b, WPAD_BUTTON_RIGHT, RIGHT); M(b, WPAD_BUTTON_UP, UP); M(b, WPAD_BUTTON_DOWN, DOWN);
            stick(&w->exp.nunchuk.js, &p->lx, &p->ly);
        } else {                                                    // sideways
            M(b, WPAD_BUTTON_2, A); M(b, WPAD_BUTTON_1, B); M(b, WPAD_BUTTON_A, X);
            M(b, WPAD_BUTTON_UP, LEFT); M(b, WPAD_BUTTON_DOWN, RIGHT); M(b, WPAD_BUTTON_RIGHT, UP); M(b, WPAD_BUTTON_LEFT, DOWN);
        }
        M(b, WPAD_BUTTON_PLUS, PLUS); M(b, WPAD_BUTTON_MINUS, MINUS);
        if (b & WPAD_BUTTON_HOME) sys |= 2;
        if (w->exp.type == WPAD_EXP_NUNCHUK && (b & WPAD_BUTTON_2)) sys |= 1;
        if (w->ir.valid && (b & WPAD_BUTTON_B)) { p->touch = true; p->tx = w->ir.x / 1280.0f; p->ty = w->ir.y / 720.0f; }
    }
#endif
    if ((g & (PAD_BUTTON_START | PAD_TRIGGER_Z)) == (PAD_BUTTON_START | PAD_TRIGGER_Z)) sys = 2;
    if (g_opt.ab) {                                                 // Xbox order: A and B, X and Y trade places
        u32 h = p->hold; p->hold &= ~(VPAD_BUTTON_A | VPAD_BUTTON_B | VPAD_BUTTON_X | VPAD_BUTTON_Y);
        M(h, VPAD_BUTTON_A, B); M(h, VPAD_BUTTON_B, A); M(h, VPAD_BUTTON_X, Y); M(h, VPAD_BUTTON_Y, X);
    }
    if (g_opt.dpad) {
        if (p->hold & VPAD_BUTTON_LEFT) p->lx = -1; if (p->hold & VPAD_BUTTON_RIGHT) p->lx = 1;
        if (p->hold & VPAD_BUTTON_DOWN) p->ly = -1; if (p->hold & VPAD_BUTTON_UP) p->ly = 1;
    }
    u32 down = sys & ~prev; prev = sys;
    if (down & 1) g_show_drc = !g_show_drc;                         // Z / 2: swap TV and GamePad picture
    if (down & 2) g_quit = true;                                    // HOME / Start+Z: leave the title
}

// The menu has its own names for the buttons: those of an upright Wii Remote.
#undef M
#define M(have, bit, to) if ((have) & (bit)) k |= K_##to
u32 input_menu(void) {
    u32 k = 0; PAD_ScanPads();
    u32 lv = IRQ_Disable(), g = PAD_ButtonsHeld(g_pad) | s_seen; s_seen = 0; IRQ_Restore(lv);
    M(g, PAD_BUTTON_UP, UP); M(g, PAD_BUTTON_DOWN, DOWN); M(g, PAD_BUTTON_LEFT, LEFT); M(g, PAD_BUTTON_RIGHT, RIGHT);
    M(g, PAD_BUTTON_A, A); M(g, PAD_BUTTON_B, B); M(g, PAD_BUTTON_Y, ONE); M(g, PAD_BUTTON_X, TWO); M(g, PAD_TRIGGER_L, MINUS); M(g, PAD_TRIGGER_R, PLUS);
    if ((g & (PAD_BUTTON_START | PAD_TRIGGER_Z)) == (PAD_BUTTON_START | PAD_TRIGGER_Z)) k |= K_EXIT;
    int x = PAD_StickX(g_pad), y = PAD_StickY(g_pad); if (x < -40) k |= K_LEFT; if (x > 40) k |= K_RIGHT; if (y < -40) k |= K_DOWN; if (y > 40) k |= K_UP;
#ifdef ARMBOOT
    float fx, fy; u32 q = held3(&fx, &fy);
    M(q, R_UP, UP); M(q, R_DOWN, DOWN); M(q, R_LEFT, LEFT); M(q, R_RIGHT, RIGHT); M(q, R_A, A); M(q, R_B, B); M(q, R_1, ONE); M(q, R_2, TWO); M(q, R_MINUS, MINUS); M(q, R_PLUS, PLUS); M(q, R_HOME, EXIT);
    float v[4]; q = held4(v); if (v[0]) fx = v[0]; if (v[1]) fy = v[1];
    M(q, P_UP, UP); M(q, P_DOWN, DOWN); M(q, P_LEFT, LEFT); M(q, P_RIGHT, RIGHT); M(q, P_A, A); M(q, P_B, B); M(q, P_Y, ONE); M(q, P_X, TWO); M(q, P_MINUS, MINUS); M(q, P_PLUS, PLUS); M(q, P_HOME, EXIT);
    if (fx < -.5f) k |= K_LEFT; if (fx > .5f) k |= K_RIGHT; if (fy < -.5f) k |= K_DOWN; if (fy > .5f) k |= K_UP;
#else
    WPAD_ScanPads(); u32 b = WPAD_ButtonsHeld(0), type;
    if (WPAD_Probe(0, &type) == WPAD_ERR_NONE) {
        M(b, WPAD_BUTTON_UP, UP); M(b, WPAD_BUTTON_DOWN, DOWN); M(b, WPAD_BUTTON_LEFT, LEFT); M(b, WPAD_BUTTON_RIGHT, RIGHT);
        M(b, WPAD_BUTTON_A, A); M(b, WPAD_BUTTON_B, B); M(b, WPAD_BUTTON_1, ONE); M(b, WPAD_BUTTON_2, TWO); M(b, WPAD_BUTTON_MINUS, MINUS); M(b, WPAD_BUTTON_PLUS, PLUS); M(b, WPAD_BUTTON_HOME, EXIT);
        if (type == WPAD_EXP_CLASSIC) {
            M(b, WPAD_CLASSIC_BUTTON_UP, UP); M(b, WPAD_CLASSIC_BUTTON_DOWN, DOWN); M(b, WPAD_CLASSIC_BUTTON_LEFT, LEFT); M(b, WPAD_CLASSIC_BUTTON_RIGHT, RIGHT);
            M(b, WPAD_CLASSIC_BUTTON_A, A); M(b, WPAD_CLASSIC_BUTTON_B, B); M(b, WPAD_CLASSIC_BUTTON_Y, ONE); M(b, WPAD_CLASSIC_BUTTON_X, TWO);
            M(b, WPAD_CLASSIC_BUTTON_MINUS, MINUS); M(b, WPAD_CLASSIC_BUTTON_PLUS, PLUS); M(b, WPAD_CLASSIC_BUTTON_HOME, EXIT);
        }
    }
#endif
    if ((k & (K_MINUS | K_PLUS)) == (K_MINUS | K_PLUS)) k |= K_EXIT;
    return k;
}
bool camera_title(const char *s) { for (; *s; s++) if (!strncasecmp(s, "minecraft", 9)) return true; return false; }

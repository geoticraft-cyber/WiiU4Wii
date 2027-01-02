// The menu: a text screen laid out like the one of nullDC4Wii (MIT licence,
// (c) BenoitAdam94, https://github.com/BenoitAdam94/nullDC4Wii).
// Titles -> options -> controls -> start.
#include "cafe.h"
#include <fat.h>
#include <dirent.h>
#include <sys/stat.h>
#include <ogc/cache.h>
#include <ogc/lwp_watchdog.h>
#ifdef ARMBOOT
#include "starlet_io.h"
#endif
#include "menu.h"
#include "opt.h"

#define NAME "WiiU4Wii"
#define VERSION "0.003.1"
VmExtent g_ext[256] ATTRIBUTE_ALIGN(32); int g_next, g_swapdev; u32 g_ram;

// ---- the text screen ------------------------------------------------------
// 77 x 28 characters at (20,20). The bytes 1-7 in a text choose the colour of what follows.
#define COLS 77
#define ROWS 28
#define GREEN  "\2"
#define RED    "\3"
#define YELLOW "\4"
#define CYAN   "\5"
#define OCHRE  "\6"
#define WHITE  "\7"
#define B_A(s) GREEN s WHITE
#define B_B(s) RED s WHITE
#define B_(s)  YELLOW s WHITE
#define N_1 "1"
#define N_2 "2"
#define N_M "(-)"
#define N_P "(+)"
#define N_QUIT "HOME"
static const u32 COLOUR[8] = { 0, 0, 0x55ff55ff, 0xff5555ff, 0xffff55ff, 0x55ffffff, 0xaaaa00ff, 0xffffffff };
static char s_ch[ROWS][COLS + 1]; static u8 s_col[ROWS][COLS]; static int s_x, s_y, s_c;
static void clear(void) { memset(s_ch, 0, sizeof s_ch); s_x = s_y = 0; s_c = 7; }
static void at(int row) { s_y = row; s_x = 0; s_c = 7; }
static void say(const char *f, ...) __attribute__((format(printf, 1, 2)));
static void say(const char *f, ...) {
    char b[256]; va_list a; va_start(a, f); vsnprintf(b, sizeof b, f, a); va_end(a);
    for (const char *p = b; *p; p++) {
        if (*p == '\n') { s_y++; s_x = 0; continue; }
        if (*p < 8) { s_c = *p; continue; }
        if (s_y < ROWS && s_x < COLS) { while (s_x && !s_ch[s_y][s_x - 1]) s_x--; s_ch[s_y][s_x] = *p; s_col[s_y][s_x++] = s_c; }
    }
}
static void show(void) {
    gfx_begin2d(640, 480); gfx_quad(0, 0, 640, 480, 0x000000ff);
    for (int y = 0; y < ROWS; y++) for (int x = 0, e; s_ch[y][x]; x = e) {      // one text per colour
        for (e = x; s_ch[y][e] && s_col[y][e] == s_col[y][x]; ) e++;
        char t = s_ch[y][e]; s_ch[y][e] = 0; gfx_text(20 + x * 8, 20 + y * 16, 8, 16, COLOUR[s_col[y][x]], s_ch[y] + x); s_ch[y][e] = t;
    }
    video_present(true);
}
static u32 s_held = ~0u;
static u32 pressed(void) {                             // up and down repeat while held
    static u32 rep; u32 k = input_menu(), d = k & ~s_held;
    if (g_quit) k |= K_EXIT, d |= K_EXIT;
    if (d || !(k & (K_UP | K_DOWN))) rep = 0; else if (++rep > 24 && rep % 5 == 0) d = k & (K_UP | K_DOWN);
    s_held = k; return d;
}
static void released(void) {                           // what is still held must not count on the next screen, nor what left the last title
    for (int up = 0, n = 0; up < 3 && n < 600; n++) { Pad p; g_quit = false; input_read(&p); up = input_menu() || g_quit ? 0 : up + 1; VIDEO_WaitVSync(); }
    g_quit = false; s_held = ~0u;
}
void menu_say(const char *title, const char *msg) { clear(); say("\n" CYAN NAME WHITE " - " VERSION "\n\n    %.70s\n\n%s\n", title, msg); show(); }

// ---- titles ---------------------------------------------------------------
#define MAXT 64
static struct { char path[256], name[72]; } s_list[MAXT];
static int s_n; static bool s_sd, s_usb;
static void plain(char *d, u32 n, const char *s) {     // the font has no UTF-8
    static const char L[] = "AAAAAAACEEEEIIIIDNOOOOOxOUUUUYPsaaaaaaaceeeeiiiidnooooo/ouuuuypy"; u32 k = 0;
    for (; *s && k < n - 1; s++) {
        u8 c = *s;
        if (c < 0x80) { if (c < 32) c = ' '; if (c != ' ' || (k && d[k - 1] != ' ')) d[k++] = c; }
        else if (c == 0xc3 && (s[1] & 0xc0) == 0x80) d[k++] = L[*++s & 63];
        else while ((s[1] & 0xc0) == 0x80) s++;        // (tm) and the like
    }
    d[k] = 0;
}
static void scan(const char *dir, int depth) {
    DIR *d = opendir(dir); struct dirent *e;
    if (!d) return;
    while ((e = readdir(d)) && s_n < MAXT) {
        if (e->d_name[0] == '.') continue;
        char p[256]; struct stat st;
        if (snprintf(p, sizeof p, "%s/%s", dir, e->d_name) >= (int)sizeof p || stat(p, &st)) continue;
        if (S_ISDIR(st.st_mode)) { if (depth >= 0 && depth < 2) scan(p, depth + 1); continue; }
        const char *x = strrchr(p, '.');
        if (!x || (!disc_is(p) && (depth < 0 || (strcasecmp(x, ".wuhb") && strcasecmp(x, ".rpx"))))) continue;
        Title t;
        if (!title_open(&t, p)) {                      // a game that cannot be read is shown too, with the reason
            if (!disc_is(p)) continue;
            LOG("%s: %s", p, g_disc_why); char w[160]; snprintf(w, sizeof w, "%.40s (%s)", e->d_name, g_disc_why); strcpy(s_list[s_n].path, p); plain(s_list[s_n++].name, sizeof s_list->name, w); continue;
        }
        strcpy(s_list[s_n].path, p); plain(s_list[s_n++].name, sizeof s_list->name, t.title);
        title_close(&t);
    }
    closedir(d);
}
static const char *dir(void) { return g_store_usb ? "usb:/wiiu/apps" : "sd:/wiiu/apps"; }
static int by_name(const void *a, const void *b) { return strcasecmp((const char *)a + 256, (const char *)b + 256); }
static void rescan(void) { s_n = 0; scan(dir(), 0); scan(g_store_usb ? "usb:/wiiu" : "sd:/wiiu", -1); scan(g_store_usb ? "usb:/wiiu/games" : "sd:/wiiu/games", -1); qsort(s_list, s_n, sizeof *s_list, by_name); LOG("%d titles in %s", s_n, dir()); }

// ---- the swap file ----------------------------------------------------------
#ifdef ARMBOOT
static u32 swap_mb(void) { u32 n = 0; for (int i = 0; i < g_next; i++) n += g_ext[i].count; return n >> 11; }
#endif
static void swap_find(void) {
#ifdef ARMBOOT
    for (int k = 0; k < 2; k++) {
        g_swapdev = k ^ !g_swap_sd; DCInvalidateRange(g_ext, sizeof g_ext);
        g_next = mail_call(NULL, MB_MAP, g_swapdev, 0, 256, MEM_VIRTUAL_TO_PHYSICAL(g_ext)); DCInvalidateRange(g_ext, sizeof g_ext);
        if (g_next > 0) return;
    }
#endif
    g_next = 0;
}
#ifdef ARMBOOT
static const int SIZES[] = { 80, 160, 512, 1024, 1536 };
static bool swap_make(bool usb, u32 mb) {              // reserves the space, contents do not matter
    char p[24]; snprintf(p, sizeof p, "%s:/wiiu", usb ? "usb" : "sd"); mkdir(p, 0777); strcat(p, "/swap.bin"); remove(p);
    FILE *f = fopen(p, "wb"); if (!f) return false;
    bool ok = !fseek(f, (mb << 20) - 1, SEEK_SET) && fputc(0, f) != EOF; ok = !fclose(f) && ok;
    if (!ok) remove(p);
    return ok;
}
static bool swap_there(bool usb) { struct stat st; return !stat(usb ? "usb:/wiiu/swap.bin" : "sd:/wiiu/swap.bin", &st); }
#endif
static void swap_state(char *b, u32 n) {
#ifdef ARMBOOT
    if (g_next) snprintf(b, n, "%u MB on %s", (unsigned)swap_mb(), g_swapdev ? "USB" : "SD CARD"); else snprintf(b, n, "NONE  (make it in the title list: " N_1 ")");
#else
    snprintf(b, n, "ONLY IN THE BOOTMII VERSION");
#endif
}

// ---- rows with a value --------------------------------------------------------
static int s_sel;
static void cursor(int row) { say("%s ", row == s_sel ? OCHRE ">" : WHITE " "); }
static void value(int row, const char *label, const char *val, const char *hint) { cursor(row); say("%-15s: [< %-18s>] %s\n", label, val, hint); }
static int turn(int i, int n, int by) { return (i + n + by) % n; }
static int find(const int *t, int n, int v) { for (int i = 0; i < n; i++) if (t[i] == v) return i; return 0; }
static void footer(const char *s) { at(ROWS - 1); say("%s", s); }

enum { BACK, NEXT, LEAVE };
#ifdef ARMBOOT
static void swap_screen(void) {                        // device, size, make
    s_sel = 0; int size = 3; bool usb = s_usb && !(s_sd && g_swap_sd); const char *msg = ""; released();
    for (;;) {
        char st[64], v[24]; swap_state(st, sizeof st);
        clear(); cursor(0); say("MAKE SWAP FILE\n" WHITE "    /wiiu/swap.bin on the disk below\n    * In use now: %s\n\n    " CYAN "-- SWAP FILE --" WHITE "\n\n", g_next ? st : "NONE");
        value(1, "DISK", usb ? "USB" : "SD CARD", "USB is usually faster");
        snprintf(v, sizeof v, "%d MB", SIZES[size]); value(2, "SIZE", v, "games need 1024, homebrew 160");
        say(WHITE "\n    A Wii has 88 MB of memory, a Wii U has 2048 MB. What does not fit is\n    compressed, and what still does not fit goes to this file.\n    Retail games need it, most homebrew does not.\n\n");
        if (swap_there(usb)) say("    " RED "There is a swap file on this disk: it will be replaced." WHITE "\n");
        say("\n    %s\n", msg);
        footer(B_A("A") ": Make | " B_B("B") ": Back"); show();
        u32 k = pressed();
        if (k & (K_B | K_EXIT)) return;
        if (k & K_UP) s_sel = turn(s_sel, 3, -1); if (k & K_DOWN) s_sel = turn(s_sel, 3, 1);
        if (k & (K_LEFT | K_RIGHT)) {
            if (s_sel == 1 && s_sd && s_usb) usb = !usb;
            if (s_sel == 2) size = turn(size, 5, k & K_LEFT ? -1 : 1);
        }
        if ((k & K_A) && s_sel == 0) {
            menu_say("Swap file", "Making the swap file. 1024 MB can take some minutes, please wait ...");
            bool ok = swap_make(usb, SIZES[size]); fatUnmount(usb ? "usb:" : "sd:"); fatMount(usb ? "usb" : "sd", usb ? &g_disk_usb : &g_disk_sd, 0, FAT_CACHE);   // on the disk before it is looked up
            g_swap_sd = !usb; swap_find(); if (ok) { opt_save_menu(); if (g_next <= 0) ok = false; }
            msg = ok ? GREEN "Done." WHITE : RED "ERROR:" WHITE " no room for it, or the disk cannot be written."; released();
        }
    }
}
#endif

// ---- options of one title ---------------------------------------------------------
static const char *const PAGE[] = { "GENERAL", "GRAPHICS", "MEMORY", "CORE" };
#define NPAGE 4
#ifdef SOFTDRAW
#define SOFT 1
#else
#define SOFT 0
#endif
static const int NROW[NPAGE] = { 4, 2 + 3 * SOFT, 1, 2 };
static int s_page;                                    // kept when B on the controls screen comes back here
static const int EVERY[] = { 0, 1, 2, 5, 10, 30, 60, 300 }, WIDTH[] = { 432, 320, 216 };
static const char *const SWAP[] = { "OFF", "AUTO", "FORCE (FOR TESTS)" }, *const ONOFF[] = { "OFF", "ON" };
static int options(const char *name, bool own) {
    s_sel = 0; released();
    for (;;) {
        char b[64]; clear();
        cursor(0); say("LAUNCH GAME\n" WHITE "    %.60s\n    %s\n\n    " CYAN "-- %s (PAGE %d/%d) --" WHITE "\n\n", name, own ? "* Saved settings applied" : "(no saved settings for this title)", PAGE[s_page], s_page + 1, NPAGE);
        switch (s_page) {
        case 0:
            value(1, "SCREEN", g_opt.drc ? "WII U GAMEPAD" : "TV", "which picture is shown");
            value(2, "SHOW FPS", ONOFF[g_opt.fps], "frames of the title per second");
            value(3, "TV SHAPE", g_opt.tv == 0 ? "16:9 (SHARP)" : g_opt.tv == 1 ? "4:3 (BLACK BARS)" : g_opt.tv == 2 ? "FILL HEIGHT" : "16:9 FULL (SOFTER)", "how your TV shows the Wii");
            value(4, "VIDEO", !g_cable ? "480I (AV CABLE)" : g_480i ? "480I" : "480P", !g_cable ? "480p needs a component cable" : "for every title; 480I for old TVs");
            break;
        case 1:
#ifdef SOFTDRAW
            value(1, "3D DRAWING", g_opt.gx ? "WII GPU (FASTER)" : "SOFTWARE", "SOFTWARE if a title looks wrong");
#endif
            snprintf(b, sizeof b, !g_opt.every ? "AUTO" : g_opt.every == 1 ? "EVERY FRAME" : "1 FRAME IN %d", g_opt.every); value(1 + SOFT, "DRAW", b, "the game runs on in between");
            value(2 + SOFT, "RESOLUTION", g_opt.width >= 432 ? "427x240 (BEST)" : g_opt.width >= 320 ? "320x180" : "213x120 (FASTEST)", "of shadows and reflections");
#ifdef SOFTDRAW
            value(4, "SHADING", g_opt.shade == 0 ? "EVERY PIXEL (BEST)" : g_opt.shade == 1 ? "2x1 (FASTER)" : "2x2 (FASTEST)", "3D surfaces only, edges stay");
            value(5, "EDGE SMOOTHING", ONOFF[g_opt.aa], "the game's own FXAA, slow");
#endif
            say(WHITE "\n    Only for titles with shaders (retail games).\n");
            break;
        case 2:
            value(1, "SWAP", SWAP[g_opt.swap], "AUTO: what does not fit in RAM");
            swap_state(b, sizeof b); say(WHITE "\n    SWAP FILE      : %s\n", b);
            say("    FREE MEMORY    : %u MB before the title is loaded\n", (unsigned)(g_ram >> 20));
            break;
        case 3:
            value(1, "SPEED-UPS", ONOFF[g_opt.fast], "OFF if a title looks wrong");
            value(2, "CATCH UP", ONOFF[g_opt.catchup], "do not wait for the TV when late");
            say(WHITE "\n    CPU            : runs natively, 3 cores share the one of the Wii\n    SYSTEM         : replaced by our own (OS, GX2, AX, VPAD, FS)\n    SPEED-UPS      : shaders become PowerPC code, fonts and textures are kept\n");
            break;
        }
        footer(B_(N_1) ": Previous | " B_(N_2) ": Next | " B_B("B") ": Back | " NAME " " VERSION); show();
        u32 k = pressed(); int n = NROW[s_page] + 1;
        if (k & K_EXIT) return LEAVE; if (k & K_B) return BACK;
        if (k & (K_ONE | K_MINUS)) { s_page = turn(s_page, NPAGE, -1); s_sel = 0; }
        if (k & (K_TWO | K_PLUS)) { s_page = turn(s_page, NPAGE, 1); s_sel = 0; }
        if (k & K_UP) s_sel = turn(s_sel, n, -1); if (k & K_DOWN) s_sel = turn(s_sel, n, 1);
        if ((k & K_A) && !s_sel) return NEXT;
        if (!(k & (K_LEFT | K_RIGHT)) || !s_sel) continue;
        int by = k & K_LEFT ? -1 : 1;
        switch (s_page * 10 + s_sel + (s_page == 1 && !SOFT)) {
        case 1: g_opt.drc = !g_opt.drc; break;
        case 2: g_opt.fps = !g_opt.fps; break;
        case 3: g_opt.tv = turn(g_opt.tv, 4, by); break;
        case 4: if (g_cable) { g_480i = !g_480i; video_mode(); opt_save_menu(); } break;
#ifdef SOFTDRAW
        case 11: g_opt.gx = !g_opt.gx; break;
        case 14: g_opt.shade = turn(g_opt.shade, 3, by); break;
        case 15: g_opt.aa = !g_opt.aa; break;
#endif
        case 12: g_opt.every = EVERY[turn(find(EVERY, 8, g_opt.every), 8, by)]; break;
        case 13: g_opt.width = WIDTH[turn(find(WIDTH, 3, g_opt.width), 3, by)]; break;
        case 21: g_opt.swap = turn(g_opt.swap, 3, by); break;
        case 31: g_opt.fast = !g_opt.fast; break;
        case 32: g_opt.catchup = !g_opt.catchup; break;
        }
    }
}
#ifdef ARMBOOT
#define NCTL 4
#else
#define NCTL 3
#endif
static int controls(const char *name) {
    s_sel = 0; released();
    for (;;) {
        clear(); cursor(0); say("LAUNCH GAME      (" B_A("A") "%s: Launch | " B_B("B") "%s: Back)\n" WHITE "    %.60s\n\n    " CYAN "-- CONTROLS --" WHITE "\n\n", s_sel ? "" : OCHRE, s_sel ? "" : OCHRE, name);
        value(1, "BUTTONS", g_opt.ab ? "A/B X/Y SWAPPED" : "STANDARD", "swapped: A acts as B, X as Y");
        value(2, "D-PAD", g_opt.dpad ? "ALSO LEFT STICK" : "STANDARD", "if a title only reads the stick");
#ifdef ARMBOOT
        static const char *const STICK[] = { "BY TITLE", "WALK", "CAMERA" }; bool cam = g_opt.stick ? g_opt.stick == 2 : camera_title(name);
        value(3, "NUNCHUK STICK", STICK[g_opt.stick], cam ? "now: camera, D-pad walks" : "now: walks");
#endif
        say(WHITE "\n    " CYAN "%-20s %-20s" WHITE "\n", "WII U GAMEPAD", "GAMECUBE PAD");
        static const char *const M[][2] = { { "A B X Y", "A B X Y" }, { "D-pad, left stick", "D-pad, stick" }, { "Right stick", "C-stick" }, { "ZL ZR (L R)", "L R (with Z held)" }, { "+", "Start" }, { "Swap TV / GamePad", "Z" }, { "Leave the title", "Start + Z" } };
#ifdef ARMBOOT
        static const char *const R[2][11] = { { "A", "B", "1", "Z", "C", "-", "2", "-", "+", "D-pad", "Nunchuk stick" }, { "A", "1", "C", "-", "2", "-", "B", "Z", "+", "-", "D-pad" } };
        static const char *const W[11] = { "A", "B", "X", "Y", "R", "L", "ZR", "ZL", "+  (- is -)", "D-pad", "Left stick" }, *const G[11] = { "A", "B", "X", "Y", "Z + R", "Z + L", "R", "L", "Start", "D-pad", "Stick" };
        s_y--; memset(s_ch[s_y], 0, COLS); s_x = 0; say(CYAN "    %-16s %-24s %s" WHITE "\n", "WII U GAMEPAD", "WII REMOTE + NUNCHUK", "GAMECUBE PAD");
        for (int i = 0; i < 11; i++) say("    %-16s %-24s %s\n", i == 8 && cam ? "+" : W[i], R[cam][i], G[i]);
        say("    %-16s %-24s %s\n    %-16s %-24s %s\n", "Right stick", cam ? "Nunchuk stick" : "-", "C-stick", "TV / GamePad", "- and + together", "Z");
#else
        static const char *const R[] = { "2 1 A -", "D-pad", "-", "-", "+", "2 with a Nunchuk", "HOME" };
        s_y--; s_x = 45; memset(s_ch[s_y] + 4, ' ', 41); s_x = 4; say(CYAN "%-20s %-20s %s" WHITE "\n", "WII U GAMEPAD", "GAMECUBE PAD", "WII REMOTE, SIDEWAYS");
        for (int i = 0; i < 7; i++) say("    %-20s %-20s %s\n", M[i][0], M[i][1], R[i]);
        say("\n    Nunchuk and Classic Controller work too.\n    TOUCH SCREEN: point the Wii Remote and hold B.\n");
#endif
        footer("INGAME: Press " B_(N_QUIT) " to leave the title"); show();
        u32 k = pressed();
        if (k & K_EXIT) return LEAVE; if (k & K_B) return BACK;
        if (k & K_UP) s_sel = turn(s_sel, NCTL, -1); if (k & K_DOWN) s_sel = turn(s_sel, NCTL, 1);
#ifdef ARMBOOT
        if ((k & K_A) && !s_sel && !input_ready()) { menu_say("Controller", RED "    Please plug a Nunchuk into the Wii Remote." WHITE " Games need it."); for (int i = 0; i < 150 && !input_ready(); i++) VIDEO_WaitVSync(); released(); continue; }
        if (s_sel == 3 && k & (K_LEFT | K_RIGHT)) g_opt.stick = turn(g_opt.stick, 3, k & K_LEFT ? -1 : 1);
#endif
        if ((k & K_A) && !s_sel) return NEXT;
        if (k & (K_LEFT | K_RIGHT)) { if (s_sel == 1) g_opt.ab = !g_opt.ab; if (s_sel == 2) g_opt.dpad = !g_opt.dpad; }
    }
}

// ---- the list ------------------------------------------------------------------------
#define FOOT 9
#define PER (ROWS - 5 - FOOT - 1)
#ifdef ARMBOOT
static char s_check[78];
static u32 usb_sum(u8 *a, u32 K, int N, u32 lba, u32 *sum, bool *ok, u32 *bad, bool cmp) {     // KB/s
    u64 t = 0; for (int i = 0; i < N; i++) { u64 t0 = gettime(); *ok &= g_disk_usb.readSectors(lba + i * (K / 512), K / 512, a); t += gettime() - t0; u32 h = 0; for (int k = 0; k < K / 4; k++) h = (h << 1 | h >> 31) ^ ((u32 *)a)[k]; if (cmp) *bad += sum[i] != h; else sum[i] = h; }
    return N * (K / 1024) * 1000ull / (ticks_to_millisecs(t) + 1);
}
static void usb_check(void) {                          // 2 MB read twice; 1 to 3 MB written to the swap file, whose content means nothing now, and read back
    enum { K = 128 * 1024, N = 16 }; s_check[0] = 0; if (!s_usb) return;
    // In MEM2, as most of what is swapped: the USB controller takes it from there as it is, in large pieces.
    u8 *own = g_disc_size ? NULL : aligned_alloc(32, K), *a = own ? own : g_disc_mem + g_disc_size; if (!own && !g_disc_size) return; u32 sum[N], bad = 0, w = 0, low = 0, lba = 8192; bool ok = true;
    mail_call(NULL, MB_TURBO, 1, 0, 0, 0); u64 t; u32 rd = usb_sum(a, K, N, lba, sum, &ok, &bad, false), r2 = usb_sum(a, K, N, lba, sum, &ok, &bad, true); bool turbo = false; if (r2 > rd) rd = r2;
    if (ok && !bad && mail_call(NULL, MB_TURBO, 1, 0, 1, 0) == 1) {       // faster, if this controller and this drive get on with it: four times the same data, or not at all
        bool fine = true; u32 wrong = 0; r2 = 0; for (int i = 0; i < 4; i++) { u32 r = usb_sum(a, K, N, lba, sum, &fine, &wrong, true); if (r > r2) r2 = r; }
        turbo = fine && !wrong && r2 > rd && mail_call(NULL, MB_TURBO, 1, 0, 1, 0) == 1; LOG("USB park mode: %u KB/s, %u without, %u wrong", (unsigned)r2, (unsigned)rd, (unsigned)wrong);
        if (turbo) rd = r2; else mail_call(NULL, MB_TURBO, 1, 0, 0, 0);
    }
    if (g_next > 0 && g_swapdev && g_ext[0].count >= N * (K / 512)) {
        u32 at = g_ext[0].lba, seed = (u32)gettime() | 1; t = 0;
        // Up to three times, 1 MB each: a stick that was idle or is tidying up can hold up the first one.
        for (int r = 0; r < 3; r++) {
            t = 0; for (int i = 0; i < 8; i++) { u32 v = seed + i * 77777; for (int k = 0; k < K / 4; k++) ((u32 *)a)[k] = v = v * 1664525 + 1013904223; u64 t0 = gettime(); for (int h = 0; h < 2; h++) ok &= g_disk_usb.writeSectors(at + (i * 2 + h) * (K / 1024), K / 1024, a + h * (K / 2)); t += gettime() - t0; }
            u32 s = 8 * (K / 1024) * 1000ull / (ticks_to_millisecs(t) + 1); if (s > w) w = s; if (!low || s < low) low = s;
            LOG("USB write test %d: %u KB/s, buffer at %08x", r + 1, (unsigned)s, (unsigned)MEM_VIRTUAL_TO_PHYSICAL(a)); if (s > 8192) break;
        }
        for (int i = 0; i < 8; i++) { memset(a, 0, K); ok &= g_disk_usb.readSectors(at + i * (K / 512), K / 512, a); u32 v = seed + i * 77777, d = 0; for (int k = 0; k < K / 4; k++) { v = v * 1664525 + 1013904223; d |= ((u32 *)a)[k] ^ v; } bad += !!d; }
    }
    free(own); char b[40] = ""; if (w) snprintf(b, sizeof b, ", writes %u.%u", (unsigned)w / 1024, (unsigned)(w % 1024) * 10 / 1024); if (w > low * 3 / 2) snprintf(b + strlen(b), sizeof b - strlen(b), " (at worst %u.%u)", (unsigned)low / 1024, (unsigned)(low % 1024) * 10 / 1024);
    if (!ok || bad) snprintf(s_check, sizeof s_check, RED "USB check: %s, %u blocks wrong. Do not play, send a photo" WHITE, ok ? "BAD DATA" : "ERRORS", (unsigned)bad);
    else snprintf(s_check, sizeof s_check, "USB: reads %u.%u%s MB/s%s, data check OK", (unsigned)rd / 1024, (unsigned)(rd % 1024) * 10 / 1024, b, turbo ? " (fast mode)" : "");
    LOG("%s", s_check);
}
#endif
void menu_init(bool sd, bool usb) {
    s_sd = sd; s_usb = usb; swap_find();
#ifdef ARMBOOT
    usb_check();
#endif
    if (g_store_usb ? !usb : !sd) g_store_usb = usb;
    rescan();
    if (!s_n && sd && usb) { g_store_usb = !g_store_usb; rescan(); if (!s_n) { g_store_usb = !g_store_usb; } }   // start where the titles are
}
#ifdef ARMBOOT
static char s_log[2048] ATTRIBUTE_ALIGN(32);
// The firmware may hang on USB hardware that does not answer. Ask it nothing meanwhile: the answer would never come, and
// the menu would stop with it, for the GameCube controller too.
static bool fw_well(void) { return !((vu32 *)(PAD_AT | 0xC0000000))[FW_BUSY]; }
static int fw_log(void) {                              // the firmware's messages; not for every picture
    static int n; static u32 t; static char keep[2048];
    if (!t || (gettick() - t > secs_to_ticks(1) / 2 && fw_well())) { t = gettick() | 1; n = mail_call(NULL, MB_LOG, 0, 0, sizeof s_log, MEM_VIRTUAL_TO_PHYSICAL(s_log)); DCInvalidateRange(s_log, sizeof s_log); if (n < 0) n = 0; if (n > (int)sizeof s_log - 1) n = sizeof s_log - 1; memcpy(keep, s_log, n); }
    memcpy(s_log, keep, n); s_log[n] = 0; return n;
}
static u32 drive_changes(void) { Mail m; return mail_call(&m, MB_INFO, 0, 0, 0, 0) > 0 ? m.pad[0] : 0; }
static void drives_again(bool all) {
    Mail m; menu_say("Looking for drives ...", "");
    if (s_usb) fatUnmount("usb:"); if (all) { if (s_sd) fatUnmount("sd:"); mail_call(NULL, MB_RESCAN, 0, 0, 0, 0); }
    mail_call(NULL, MB_RESCAN, 1, 0, 0, 0); mail_call(&m, MB_INFO, 0, 0, 0, 0);
    bool sd = all ? m.arg[0] && fatMount("sd", &g_disk_sd, 0, FAT_CACHE) : s_sd, usb = m.arg[1] && fatMount("usb", &g_disk_usb, 0, FAT_CACHE);
    if (!sd && usb) fs_saves_on_usb();
    if (sd || usb) opt_load(sd ? "sd:" : "usb:");
    menu_init(sd, usb); released();
}
#endif
bool menu_run(char *path, u32 size) {
    int sel = 0; released();
#ifdef ARMBOOT
    u32 changes = drive_changes(), ticks = 0;
#endif
    for (;;) {
        int pages = s_n ? (s_n + PER - 1) / PER : 1, page = sel / PER;
        clear(); say("\n" CYAN NAME WHITE " - " VERSION "   Current directory: %s\nSelect a Wii U title: (WUA/WUX/WUHB/RPX/game folders)\n\n", s_sd || s_usb ? dir() : "none");
        for (int i = page * PER; i < s_n && i < (page + 1) * PER; i++) say("%s %s\n" WHITE, i == sel ? OCHRE ">" : " ", s_list[i].name);
        if (!s_n) {
            if (s_sd || s_usb) {
                say("  No titles found. Copy a game (.wua or .wux) to %.*s,\n  homebrew to %s\n", (int)strlen(dir()) - 5, dir(), dir());
                char d[16]; snprintf(d, sizeof d, "%.*s", (int)strlen(dir()) - 5, dir()); DIR *f = opendir(d); int n = 0, len = 0;
                if (!f) say("  There is no folder %s on this drive.\n", d);
                else { say("  In %s:", d); for (struct dirent *e; (e = readdir(f)) && len < 50 && n < 5;) if (e->d_name[0] != '.') { say(" %.24s%s", e->d_name, "  "); len += strlen(e->d_name) + 3; n++; } say(n ? "\n" : " nothing\n"); closedir(f); }
            } else say("  " RED "No SD card and no USB drive that can be read." WHITE "\n");
#ifdef ARMBOOT
            int i = fw_log(), l = 0;                                      // what the firmware saw: its last lines
            while (i > 0) if (s_log[--i] == '\n' && ++l > 10) { i++; break; }
            say("\n"); for (char *p = s_log + i, *e; *p; p = e) { e = strchr(p, '\n'); if (e) *e++ = 0; else e = p + strlen(p); say("%.76s\n", p); }
            say("\n  " B_A("A") ": Look again\n");
#endif
        }
        at(ROWS - FOOT);
        say("--- Page %02d/%02d ---  " B_(N_M) ": Prev page | " B_(N_P) ": Next page\n\n", page + 1, pages);
        char b[64]; swap_state(b, sizeof b);
#ifdef ARMBOOT
        say("%s\n", *s_check ? s_check : "Runs Wii U games and homebrew on your Wii");
#else
        say("Runs Wii U games and homebrew on your Wii\n");
#endif
#ifdef ARMBOOT
        say("Swap file: %s%s\n", g_next ? b : "none", !g_next ? "  (retail games need one of 1024 MB)" : swap_mb() < 1000 ? "  (too small for retail games: 1024 MB)" : "");
#else
        say("Swap file: only in the BootMii version, which retail games need\n");
#endif
#ifdef ARMBOOT
        static const char *const ST[] = { "Bluetooth does not answer yet", "press a button on it (or 1 and 2)", OCHRE "connected, please plug in the Nunchuk" WHITE, "connected, with Nunchuk" };
        extern bool g_fw_other; static const char *const KIND[] = { "", "Classic Controller: connected", "Wii U Pro Controller: connected" };
        int st = remote(NULL), kd = input_kind(); if (st < 0 || st > 3) st = 0; if (g_fw_other) say(RED "armboot.bin is from another version. Copy BOTH files from the same release." WHITE); else if (kd == 1 || kd == 2) say("%s", KIND[kd]); else say("Wii Remote: %s", ST[st]);
        // What the firmware last said about it, for when it does not work.
        if (st < 2 && !g_fw_other) { const char *w = st ? "remote: " : "bluetooth: "; int l = strlen(w), i = fw_log(); for (; i > 0; i--) if (!strncmp(s_log + i - 1, w, l) && (i == 1 || s_log[i - 2] == '\n')) { say("\n  last: %.*s", (int)strcspn(s_log + i - 1 + l, "\n"), s_log + i - 1 + l); break; } }
#endif
        extern vu8 g_pad; extern volatile bool g_pad_on; char gp[40]; snprintf(gp, sizeof gp, g_pad_on ? "   GameCube controller: port %d" : "   GameCube controller: none", g_pad + 1);
        say("\nStorage: %s%s\n", !g_store_usb ? "[SD CARD]  (" N_2 ": Switch to USB)" : "[USB]      (" N_2 ": Switch to SD)", gp);
#ifdef ARMBOOT
        say(B_A("A") ": Select | " B_(N_1) ": Swap file | " B_(N_M " + " N_P) ": Exit\n");
#else
        say(B_A("A") ": Select | " B_(N_M " + " N_P) ": Exit\n");
#endif
        say("INGAME: Press " B_(N_QUIT) " to leave the title"); show();
        u32 k = pressed();
        if (k & K_EXIT) return false;
#ifdef ARMBOOT
        if (k & K_ONE) { swap_screen(); released(); continue; }
#endif
        if (k & K_TWO) {
            if (g_store_usb ? s_sd : s_usb) { menu_say(g_store_usb ? "Switching to the SD card ..." : "Switching to USB ...", ""); g_store_usb = !g_store_usb; rescan(); sel = 0; opt_save_menu(); }
            else { menu_say("Storage", g_store_usb ? RED "ERROR:" WHITE " No SD card mounted." : RED "ERROR:" WHITE " Could not mount USB device."); for (int i = 0; i < 90; i++) VIDEO_WaitVSync(); }
            released(); continue;
        }
#ifdef ARMBOOT
        if ((!s_n && k & K_A) || (++ticks >= 30 && fw_well() && (ticks = 0, drive_changes() != changes))) { drives_again(k & K_A); changes = drive_changes(); sel = 0; continue; }
#endif
        if (!s_n) continue;
        if ((k & K_UP) && sel) sel--;
        if ((k & K_DOWN) && sel < s_n - 1) sel++;
        if ((k & (K_LEFT | K_MINUS)) && page) sel = (page - 1) * PER;
        if ((k & (K_RIGHT | K_PLUS)) && page < pages - 1) sel = (page + 1) * PER;
        if (!(k & K_A)) continue;
        const char *name = s_list[sel].name; bool own = opt_title(name); s_page = 0; int r;
        while ((r = options(name, own)) == NEXT && (r = controls(name)) == BACK) ;
        if (r == LEAVE) return false;
        if (r == BACK) { released(); continue; }
        opt_save_title(name); released(); snprintf(path, size, "%s", s_list[sel].path); return true;
    }
}

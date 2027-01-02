// WiiU4Wii - shared declarations. Every HLE file sees both the Wii (libogc) and
// the Wii U (wut) headers, so HLE functions are type-checked against wut.
#pragma once
#define BOOL ogcBOOL            // libogc and wut disagree on BOOL's signedness
#include <stdarg.h>
#include <gccore.h>
#include <tuxedo/thread.h>
#include <tuxedo/tick.h>
#undef BOOL
#include <wut_types.h>
#include <wut_structsize.h>
#undef WUT_ALIGNAS
#define WUT_ALIGNAS(n) __attribute__((aligned(n)))   // _Alignas is invalid on C struct tags
#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// Both SDKs declare IOS_*; only libogc's are real here.
#define IOS_Open wut_IOS_Open
#define IOS_OpenAsync wut_IOS_OpenAsync
#define IOS_Close wut_IOS_Close
#define IOS_CloseAsync wut_IOS_CloseAsync
#define IOS_Ioctl wut_IOS_Ioctl
#define IOS_IoctlAsync wut_IOS_IoctlAsync
#define IOS_Ioctlv wut_IOS_Ioctlv
#define IOS_IoctlvAsync wut_IOS_IoctlvAsync

// --- log ---------------------------------------------------------------
void cafe_vlog(const char *pre, const char *f, va_list a);          // atomic across threads and interrupts
void cafe_log(const char *f, ...) __attribute__((format(printf, 1, 2)));
#define LOG cafe_log

// --- HLE symbol table --------------------------------------------------
typedef struct { const char *name; void *addr; } HleSym;
#define F(n)     { #n, (void *)n }
#define H(n)     { #n, (void *)hle_##n }      // host libc/libogc already owns the name
#define D(n)     { #n, (void *)&hle_##n }     // data import: address of the variable
extern const HleSym sym_os[], sym_fs[], sym_gx2[], sym_screen[], sym_ax[], sym_misc[];
void *hle_find(const char *name);

// --- memory ------------------------------------------------------------
typedef struct { void *base; u32 size; } Region;
extern Region g_text; extern Region g_mem1, g_fg, g_mem2, g_tex, g_spare, g_gpu;   // spare: MEM1 the texture cache does not need
extern bool g_spare_paged;                    // spare is the paged window
void  heaps_init(void);
void *xheap_create(void *base, u32 size);
unsigned xheap_used(void *heap, unsigned *total);
void *xheap_alloc(void *heap, u32 size, s32 align);
void  xheap_free(void *heap, void *p);
u32   xheap_largest(void *heap, u32 align);

// --- loader / files ----------------------------------------------------
typedef struct { char *path; u64 off; u32 size, hash; u16 cl; bool dir; } PakEntry;     // cl: which part of a disc
typedef struct {
    char path[256], title[96], author[64];
    char root[200]; bool retail, camera; /* camera: played with a camera of its own, see input.c */        // dumped folder: root holds code/, content/, meta/
    FILE *f; bool wuhb, disc;           // wuhb: files come from ent; disc: a .wua, .wux or .wud (disc.c)
    const PakEntry *rpx;
    u32 rpx_off; PakEntry *ent; int nent;
} Title;
bool title_open(Title *t, const char *path);
void title_close(Title *t);
extern Title g_title;
bool camera_title(const char *name);                   // played with a camera of its own: the Nunchuk moves it (input.c)
void fs_saves_on_usb(void);
void fat_with_exfat(void); unsigned fat_map(int fd, unsigned *table, unsigned words);     // fat/fat_driver.c
bool disc_is(const char *path);                // by its name
bool disc_open(Title *t, const char *path); void disc_close(void);
bool disc_read(const PakEntry *e, u32 off, void *p, u32 n); bool disc_page(const PakEntry *e, u32 off, void *p, u32 n);
u32  disc_used(void);                          // bytes of g_disc_mem that must stay
extern u8 *g_disc_mem; extern u32 g_disc_size; extern const char *g_disc_why; extern char g_disc_has[160];
u32  pak_hash(const char *path); PakEntry *pak_find(Title *t, const char *path);
typedef struct { u32 entry, preinit, stack; } Module;
bool rpx_load(Title *t, Module *m);
u32  rpx_image_size(Title *t, u32 *text);

// --- threads -----------------------------------------------------------
void sched_init(void);
size_t sched_fread(void *p, size_t n, FILE *f);  // fread that tells sched_vsync that the title is loading
void sched_note_read(u32 bytes);               // the same for reads that do not go through it
void sched_vsync(void);                        // wait for the next frame, or not, if late
int  sched_run_main(const Module *m);          // returns when the title exits
void *sched_host_thread(void (*fn)(void), int prio, const char *name);
extern u32 g_core_slices[3];

// --- video / input -----------------------------------------------------
extern GXRModeObj *g_rmode;
extern bool g_show_drc, g_quit, g_in_menu, g_prog;     // g_prog: 480p, not 480i
extern u32 g_frames;                          // frames the title has finished
void video_init(void); void video_mode(void); extern bool g_cable;     // mode: again, after the option has changed (menu only); cable: a component cable
void fatal_show(const char *why, void *ctx) __attribute__((noreturn));   // red screen with what is known; ctx: PPCContext or NULL
#define NLAST 16
extern char g_last[NLAST][78]; extern u32 g_lastn;
void video_present(bool vsync); void video_copy(void); void video_flip(bool vsync);
void gfx_begin2d(float w, float h);
void video_shape(void);  u32 video_shrink(void); extern u32 g_gh;                      // lines of the picture of a retail title, from the option "tv"
void gfx_quad(float x, float y, float w, float h, u32 rgba);
void gfx_text(float x, float y, float cw, float ch, u32 rgba, const char *s);
void gfx_tex2d(void *tex, u16 w, u16 h, u8 fmt, float dw, float dh);
typedef struct { u32 hold; float lx, ly, rx, ry; bool touch; float tx, ty; } Pad;
void input_init(void);
u32  input_menu(void);                         // held buttons for the menu
enum { K_UP = 1, K_DOWN = 2, K_LEFT = 4, K_RIGHT = 8, K_A = 16, K_B = 32, K_ONE = 64, K_TWO = 128, K_MINUS = 256, K_PLUS = 512, K_EXIT = 1024 };
extern u32 g_keys;                             // counts changes of the buttons
void input_read(Pad *p);                       // hold uses VPAD_BUTTON_* bits

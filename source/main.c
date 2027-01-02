// WiiU4Wii: sets the machine up, asks the menu for a title (menu.c) and boots it.
#include "cafe.h"
#include <fat.h>
#include <sys/stat.h>
#ifdef ARMBOOT
#include "starlet_io.h"
#endif
#include "opt.h"
#include "menu.h"

static void more_memory(void) {                        // spare MEM1 is heap, or page frames for a much larger paged heap
#ifdef ARMBOOT
    if (g_opt.swap == SWAP_OFF || !g_next) return;
    g_vm_sparse = g_title.retail;
    if (g_title.retail) {                                                // everything the title allocates is paged: all of MEM2 goes to what is in use now
        u32 n = vm_init(g_mem2.base, g_mem2.size, 1020 << 20, g_swapdev, g_ext, g_next); if (!n) return;
        if (g_text.size) { n -= g_text.size; g_text.base = (void *)(VM_BASE + n); } n -= 72 << 20; g_mem1 = (Region){ (void *)(VM_BASE + n), 32 << 20 }; g_fg = (Region){ (void *)(VM_BASE + n + (32 << 20)), 40 << 20 };
        g_mem2 = (Region){ (void *)VM_BASE, n }; return;
    }
    if (g_opt.swap == SWAP_AUTO) {                     // 48 MB of MEM2 as it is, the rest of it backs the window
        if ((u32)g_mem2.base != 0x90000000 || g_mem2.size < 56 << 20 || !vm_map_fast()) return;
        u32 n = vm_init((void *)0x93000000, g_mem2.size - (48 << 20), 128 << 20, g_swapdev, g_ext, g_next);
        if (n) g_mem2 = (Region){ (void *)VM_FAST, (48 << 20) + n };
        return;
    }
    if (g_spare.size < 3 << 20) return;
    u32 n = vm_init(g_spare.base, g_spare.size, 128 << 20, g_swapdev, g_ext, g_next);
    if (n) { g_spare = (Region){ (void *)VM_BASE, n }; g_spare_paged = true; }
#endif
}
bool g_leaving; void fs_leave(void);
void app_leave(void) {
    AUDIO_StopDMA(); fs_leave(); g_leaving = true;
#ifdef ARMBOOT                                         // libogc's exit() looks for a loader stub that is not there
    fflush(NULL); fatUnmount("sd:"); fatUnmount("usb:");
    VIDEO_SetBlack(true); VIDEO_Flush(); VIDEO_WaitVSync();
    extern void mail_quiet(void); mail_quiet();            // first: a thread that still draws would leave the GPU with half a command
    GX_AbortFrame();
    WII_ReturnToMenu();
#endif
    exit(0);
}
extern Region g_image, g_text;
static u32 take(u32 *lo, u32 hi, Region *r, u32 size) { *lo = (*lo + 0xfff) & ~0xfff; if (*lo + size > hi) return 0; r->base = (void *)*lo; r->size = size; *lo += size; return 1; }

#ifndef GPU_MEM
#define GPU_MEM (5 << 20)                            // textures and kept geometry for the GPU, when it draws a retail title. Measured: 6.5 MB is no faster, with 4 the world map of Mario no longer fits
#endif
int main(int argc, char **argv) {
    // Claim guest memory before the C library's heap grows into it. MEM1 keeps
    // the executable image, "MEM1" and the texture cache; all of MEM2 becomes
    // the guest's main heap.
    u32 lo = (u32)SYS_GetArena1Lo(), hi = (u32)SYS_GetArena1Hi(), lo2 = (u32)SYS_GetArena2Lo(), hi2 = (u32)SYS_GetArena2Hi();
    u32 host = lo; lo += 3u << 20;                            // first 3 MB: host malloc
    SYS_SetArena1Hi((void *)lo); SYS_SetArena2Lo((void *)hi2);
    SYS_STDIO_Report(true);
    video_init(); input_init();
    LOG("MEM1 %08x-%08x, MEM2 %08x-%08x", (unsigned)host, (unsigned)hi, (unsigned)lo2, (unsigned)hi2);
    g_ram = hi - lo + hi2 - lo2; bool sd = false, usb = false;
#ifdef ARMBOOT
    Mail info; int fw = mail_call(&info, MB_INFO, 0, 0, 0, 0);
    LOG("Starlet firmware %d, SD %u MB, USB %u MB, MEM2 free up to %08x", fw, info.arg[0] >> 11, info.arg[1] >> 11, info.arg[2]);
    { extern bool g_fw_other; g_fw_other = fw != MB_VERSION; }
    fat_with_exfat();
    if (info.arg[0] && fatMount("sd", &g_disk_sd, 0, FAT_CACHE)) sd = true;
    if (info.arg[1] && fatMount("usb", &g_disk_usb, 0, FAT_CACHE)) usb = true;
#else
    fat_with_exfat(); if (fatInitDefault()) { struct stat st; sd = !stat("sd:/", &st); usb = !stat("usb:/", &st); }
#endif
    g_disc_mem = (u8 *)((lo2 + 31) & ~31); g_disc_size = 8 << 20; if (hi2 - lo2 < 48 << 20) g_disc_size = 0;       // for games in one file (disc.c); most of it is given back
    if (!sd && usb) fs_saves_on_usb();
    opt_load(sd ? "sd:" : "usb:"); menu_init(sd, usb);
    if (!(argc > 1 && title_open(&g_title, argv[1]))) {
        char path[256];
        if (!menu_run(path, sizeof path)) {
#ifdef ARMBOOT
            mail_final(MB_RESET);              // leave the menu: restart the console
#endif
            return 0;
        }
        if (!title_open(&g_title, path)) { static char w[260]; snprintf(w, sizeof w, "%.70s%s%.70s%s%.70s", g_disc_why, *g_disc_has ? "\n\nIn it: " : "", g_disc_has, strlen(g_disc_has) > 70 ? "\n" : "", strlen(g_disc_has) > 70 ? g_disc_has + 70 : ""); menu_say(strrchr(path, '/') + 1, w); KThreadSleepMs(*g_disc_has ? 20000 : 6000); return 1; }
    }
    if (g_title.disc) { lo2 = ((u32)g_disc_mem + disc_used() + 0xfff) & ~0xfff; LOG("%d files in one, %u KB for reading them", g_title.nent, (unsigned)disc_used() >> 10); }
    g_show_drc = g_opt.drc; g_title.camera = camera_title(g_title.title);
    menu_say(g_title.title, "Loading ...");

#ifdef ARMBOOT
    #define LOW (920u << 10)                              // of the 3 MB, never needed once a title runs: the swap's tables
    if (g_title.retail && USE_GX) {
        u32 top = (u32)SYS_GetArena1Hi(), more = video_shrink(); menu_say(g_title.title, "Loading ...");
        if ((u32)SYS_GetArena1Lo() + LOW + 0x30000 < top) { SYS_SetArena1Hi((void *)(top - LOW)); g_vm_low = (u8 *)top - LOW; g_vm_lowsize = LOW + more; }
    }
    LOG("host memory: %u KB left", (unsigned)((u32)SYS_GetArena1Hi() - (u32)SYS_GetArena1Lo()) >> 10);
#endif
    u32 text = 0, img = rpx_image_size(&g_title, &text); Module m; bool big = g_title.retail;     // big: MEM1 and the foreground bucket go to paged memory
#ifdef ARMBOOT
    if (big && img && g_next && g_opt.swap != SWAP_OFF) { g_text.size = img; img = 0; }            // most of a retail title's code and tables rest at any time: they are paged like its heap
#endif
    bool ok = (img || g_text.size) && take(&lo, hi, &g_image, img) && (big || (take(&lo, hi, &g_mem1, 0x200000) && take(&lo, hi, &g_fg, 0x40000)));
    if (ok) { lo = (lo + 0xfff) & ~0xfff; u32 tx = (hi - lo) & ~31, cap = g_text.size ? (USE_GX ? 5697 : 6593) << 10 : 8 << 20; if (tx > cap + 0x100000) { g_spare = (Region){ (void *)(lo + cap), tx - cap }; tx = cap; } g_tex = (Region){ (void *)lo, tx }; g_mem2 = (Region){ (void *)((lo2 + 0xfff) & ~0xfff), (hi2 & ~0xfff) - ((lo2 + 0xfff) & ~0xfff) }; }
    if (ok && big && USE_GX && g_mem2.size > 40 << 20) { g_mem2.size -= GPU_MEM; g_gpu = (Region){ (u8 *)g_mem2.base + g_mem2.size, GPU_MEM };
#ifdef ARMBOOT
        #define LOW2 ((512u << 10) + 64)                        // compiled shaders take less than the software renderer's budget: packed pages go here
        if (g_next && g_opt.swap != SWAP_OFF && g_tex.size > (5u << 20) + LOW2 / 2) { g_tex.size -= LOW2; g_vm_low2 = (u8 *)g_tex.base + g_tex.size; g_vm_low2size = LOW2; }
#endif
    }
    if (g_text.size) { g_vm_fr1 = g_spare.base; g_vm_fr1size = g_spare.size; g_spare = (Region){ 0 }; }
    more_memory();
    LOG("image %uK in RAM, MEM1 heap %uK, texture cache %uK, MEM2 heap %uK, %s %uK", (unsigned)g_image.size >> 10, (unsigned)g_mem1.size >> 10, (unsigned)g_tex.size >> 10, (unsigned)g_mem2.size >> 10, g_spare_paged ? "swap window" : "spare MEM1", (unsigned)g_spare.size >> 10);
    if (big && !g_mem1.size) { LOG("retail titles need a swap file"); ok = false; }
    ok = ok && rpx_load(&g_title, &m);
    if (!ok) { menu_say(g_title.title, big && !g_mem1.size ? "\3ERROR:\7 this title needs a swap file. Make one in the title list (1)." : "\3ERROR:\7 this title could not be loaded (damaged, or too large for a Wii)."); KThreadSleepMs(5000); return 1; }
    g_in_menu = false; heaps_init(); sched_init();
    return sched_run_main(&m);
}

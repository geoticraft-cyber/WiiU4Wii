// WiiU4Wii Starlet firmware: shared declarations.
#pragma once
#include "types.h"
#include "utils.h"
#include "string.h"
#include "hollywood.h"
#include "memory.h"
#include <stdbool.h>
void _drain_write_buffer(void);
#define _drain _drain_write_buffer

void con_init(void);
void con_printf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));    // kept in memory for the menu (MB_LOG); a USB Gecko gets it too if DEBUG
extern char g_log[]; extern u32 g_logn;
#define LOG_SIZE 2048

// The only main memory this firmware keeps: the last 32 KB of MEM2 (USB
// descriptors, a bounce buffer). Everything else lives in on-chip SRAM. The
// whole top megabyte is mapped uncached on this side.
#define DMA_TOP   0x14000000
#define DMA_SIZE  0x8000
#define DMA_BASE  (DMA_TOP - DMA_SIZE)
#define OHCI_MEM  (DMA_BASE + 0x7000)   // its last 4 KB: the Bluetooth driver's (bt.c)
// Bytes and halfwords written to MEM2 past the cache are said to get lost on a real Wii (Linux
// keeps all fields of its USB descriptors 32 bits wide for that reason): words only, both ways.
static inline void put32(u32 to, const void *from, u32 len) { const u32 *s = from; for (u32 i = 0; i < (len + 3) / 4; i++) ((volatile u32 *)to)[i] = s[i]; }
static inline void get32(void *to, u32 from, u32 len) { u32 *d = to; for (u32 i = 0; i < (len + 3) / 4; i++) d[i] = ((volatile u32 *)from)[i]; }
static inline void zero32(u32 to, u32 len) { for (u32 i = 0; i < len / 4; i++) ((volatile u32 *)to)[i] = 0; }

// The USB controllers' registers are plain words, but what they read and write in memory is little-endian.
static inline u32 le(u32 v) { return __builtin_bswap32(v); }
// Main memory is behind a bus with buffers of its own: without these the controllers do not see what
// was written here, and what they wrote is not seen here.
void ahb_flush_all(void); u32 ahb_flush_bits(void);
static inline void sync_out(void) { _drain(); ahb_flush_from(AHB_1); }
static inline void sync_in(void) { ahb_flush_to(AHB_STARLET); }

typedef struct {                // block device
    const char *name;
    u32 sectors;                // 0 = nothing there
    int (*read)(u32 lba, u32 count, u32 phys);
    int (*write)(u32 lba, u32 count, u32 phys);
} Disk;
extern Disk g_sd, g_usb;
bool sd_init(void);
bool usb_init(void);
bool usb_power(bool again);       // what IOS would have done; false: it has
bool usb_turbo(bool on);           // true: it is on now
bool usb_swap(void);              // two disks: use the other one, false: there is none
bool has_wiiu(Disk *d);
int boot_again(void);            // the program that ran last, if it is still whole in memory
int boot_ram(void);              // the ppcboot.elf that ArmbootNow left in memory, once
void bt_init(void);
void bt_poll(void);               // takes in what the remote sent; quick, also called while a disk is at work
bool bt_there(u32 ms);            // is there anything on the inner ports
void bt_plug(void);               // starts the Bluetooth adapter when it shows up
void bt_off(void);                // turns the remote off
void usb_inner(bool again);
void usb_watch(void);             // plugging in and out; hands ports with full-speed devices to the other controller
extern u32 g_usb_changes;
int boot_load(Disk *d);         // load /bootmii/ppcboot.elf; Broadway is held in reset from then on
void boot_start(void);          // start it
int map_swap(Disk *d, volatile u32 *out, u32 max);
void ppc_hold(void);
static inline u32 ticks(void) { return read32(HW_TIMER); }  // 1.898 MHz unless overclocked
extern u32 g_ms;                // ticks of it in a millisecond
#define MS g_ms
extern u32 g_bus;               // system clock in Hz
u32 overclock(void);

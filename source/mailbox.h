// Requests from Broadway to the Starlet firmware (starlet/main.c).
// One request at a time: post its physical address, wait for the reply.
#pragma once
#define MB_VERSION 4
enum { MB_INFO = 1, MB_READ, MB_WRITE, MB_RESCAN, MB_RELOAD, MB_RESET, MB_OFF, MB_MAP, MB_AES, MB_LOG, MB_TURBO };
typedef struct {
    unsigned op, dev;            // dev: 0 SD, 1 USB
    unsigned lba, count, buf;    // 512-byte sectors; physical, 32-byte aligned
    int status;                  // 0 or negative error (INFO: firmware version)
    unsigned arg[4];             // INFO: SD sectors, USB sectors, top of free MEM2, I/O ticks
    unsigned pad[6];             // INFO: how often a USB drive was plugged in or out
                                 // MAP: where /wiiu/swap.bin lies: count pairs {lba, sectors} go to buf, status = how many
                                 // AES: decrypts count 16-byte blocks at buf; key in arg, start value in pad
} __attribute__((aligned(32))) Mail;
// TURBO: park mode of the USB controller on or off (count); status 1 if it is on now.
// LOG: the firmware's messages go to buf (count bytes), status = how many there are.
// ArmbootNow leaves ppcboot.elf at RAM_ELF and { magic, size, sum of its words } before it (physical addresses).
#define RAM_ELF 0x11200000
#define RAM_MAGIC 0x57345731
// Back to the menu without a drive: the program is still in memory when a title ends. What a run changes of it, from `from`
// to `to`, the firmware copies to `keep` before the start, and back for the next one (starlet/boot.c, boot_again()). It
// finds this record in the loaded program by its first three words.
#define AGAIN_MAGIC { 0x57345741, 0x4741494e, 0x52455354 }
typedef struct { unsigned magic[3], from, to, keep, room; } Again;
// The Wii Remote, at a fixed place at the end of MEM2. state: 0 no Bluetooth yet, 1 looking for a remote, 2 connected
// without a Nunchuk, 3 all there. in: buttons << 16 (as the remote sends them, 0x2000 Z, 0x4000 C), stick x << 8, y (signed).
#define PAD_AT 0x13ffff00
#define FW_BUSY 12               // not 0 while the firmware is at the USB hardware for its own purposes
// Other controllers (firmware built with PADS=1) count as all there. kind: 1 Classic Controller (Pro), 2 Wii U Pro
// Controller. pad: buttons as both of them send them, 1 for down, the two sticks' own at 0x20000 and 0x10000. sticks: lx ly rx ry, signed bytes.
typedef struct { unsigned state, in, battery, kind, pad, sticks; } PadShare;
// Behind it: how many USB transfers had to be repeated, how many came back short.
#define USB_BAD 8
#define USB_SHORT 9
#define USB_FLUSH 10                         // the flush requests that the memory controller answers (starlet/mini/memory.c)

// Paged memory beyond the console's 88 MB: compressed pool in RAM, then USB.
#pragma once
#include <gctypes.h>
#include <stdbool.h>
#define VM_BASE 0x40000000u
#define VM_IS(p) ((u32)(p) >> 30 == 1)
typedef struct { u32 lba, count; } VmExtent;
typedef struct {
    u32 faults, soft, zero, pool_in, disk_in, evict, clean, packed, raw, uniform, blk_out, blk_in, compact, one_in, direct, discard, ahead, tables, early, code, in_kb, file_in, file_n, unfile;     // one_in: read alone; direct: evictions a fault had to wait for
    u64 in_bytes, out_bytes, pack_ticks, unpack_ticks, disk_ticks, wait_ticks, file_ticks;
    u32 bad;                                              // pages the disk returned wrongly
} VmStats;
extern VmStats g_vm;
extern u32 g_vm_size;                              // bytes in the window, 0 = off
// ram: memory for tables, page frames and the pool. ext/n: the swap file's
// place on disk `dev`; n = 0 runs from the pool alone, with a window that
// always fits. Returns the size of the window.
extern u8 *g_vm_low; extern u32 g_vm_lowsize; extern u8 *g_vm_low2; extern u32 g_vm_low2size;   // low2: another, for packed pages
                                                // optional piece of MEM1 for the tables, so that all of `ram` goes to pages
extern bool g_vm_sparse;                          // window may be larger than the swap file: most of it is never touched
u32  vm_init(void *ram, u32 size, u32 want, int dev, const VmExtent *ext, int n);
// The 48 MB below the window can be plain MEM2 (block-mapped, never paged), so
// that one heap runs from fast memory straight into paged memory.
#define VM_FAST 0x3D000000u
bool vm_map_fast(void);
static inline const void *vm_linear(const void *p) {        // MEM2 address the hardware understands
    u32 a = (u32)p; return a - VM_FAST >= VM_BASE - VM_FAST ? p : (const void *)(a < 0x3E000000 ? a - 0x3D000000 + 0x92000000 : a - 0x3E000000 + 0x90000000);
}
void vm_filed(void *d, u32 len, const void *e, u32 off); void vm_unfile(void *d, u32 len); bool vm_lazy(void *d, u32 len, const void *e, u32 off);      // what a title read from its files (hle_fs.c)
u32 vm_more(void *p, u32 len);                     // memory that turned out to be left over, for good; returns what was taken
void vm_discard(void *d, u32 len);                 // contents are about to be overwritten
extern u8 *g_vm_fr1; extern u32 g_vm_fr1size;     // optional piece of MEM1 for more page frames
void vm_code(void *p, u32 len);                    // instructions lie here: written, not run yet
bool vm_gpu(const void *p, u32 len, u32 *at); void vm_gpu_done(void);      // real addresses for the GPU, one per page of 4 KB
void vm_pin(void *p, u32 len);                     // keep resident (thread stacks)
u32 *vm_peek(u32 a);                                   // where a word of the window is right now, NULL: not in memory

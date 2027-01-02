// Guest memory: arenas carved out of Wii RAM, plus Cafe's expanded and frame heaps.
#include "cafe.h"
#include "opt.h"
#include <coreinit/memheap.h>
#include <coreinit/memexpheap.h>
#include <coreinit/memblockheap.h>
#include <coreinit/memfrmheap.h>
#include <ogc/cache.h>

Region g_mem1, g_fg, g_mem2, g_tex, g_image, g_text, g_spare, g_gpu;
bool g_spare_paged;
static void *s_more;                             // second part of the default heap
void *g_guest_heaps[3];

// ---- expanded heap: address-ordered block list, first fit ---------------
typedef struct Blk { struct Blk *next, *prev; u32 size; u32 used; } Blk;    // size excludes header
typedef struct { u32 tag; Blk *first; u32 end; KThrQueue q; void *owner; u32 pad[2]; } XHeap;
#define XTAG 0x45585048
#define UP(x, a) (((u32)(x) + (a) - 1) & ~((a) - 1))

static void lock(XHeap *h)   { PPCIrqState s = PPCIrqLockByMsr(); while (h->owner) KThrQueueBlock(&h->q, 1); h->owner = KThreadGetSelf(); PPCIrqUnlockByMsr(s); }
static void unlock(XHeap *h) { PPCIrqState s = PPCIrqLockByMsr(); h->owner = NULL; KThrQueueUnblockOneByValue(&h->q, 1); PPCIrqUnlockByMsr(s); }

void *xheap_create(void *base, u32 size) {
    u32 b = UP(base, 32), e = ((u32)base + size) & ~31;
    if (e < b + 128) return NULL;
    XHeap *h = (XHeap *)b;
    memset(h, 0, sizeof *h);
    h->tag = XTAG; h->end = e;
    h->first = (Blk *)UP(h + 1, 16);
    *h->first = (Blk){ NULL, NULL, e - (u32)(h->first + 1), 0 };
    return h;
}
void *xheap_alloc(void *heap, u32 size, s32 align) {
    XHeap *h = heap;
    if (!h || h->tag != XTAG) return NULL;
    bool tail = align < 0;                       // negative alignment = allocate from the end
    u32 a = tail ? -align : align;
    if (a < 16) a = 16;
    size = UP(size ? size : 1, 16);
    lock(h);
    Blk *hit = NULL; u32 at = 0;
    for (Blk *b = h->first; b; b = b->next) {
        if (b->used) continue;
        u32 lo = (u32)(b + 1), hi = lo + b->size, p = tail ? (hi - size) & ~(a - 1) : UP(lo, a);
        if (hi < size || p < lo || p + size > hi) continue;
        if (p != lo && p - lo < sizeof(Blk) + 16) { // no room to split off the front
            if (tail) continue;
            p = UP(lo + sizeof(Blk) + 16, a);
            if (p + size > hi) continue;
        }
        hit = b; at = p;
        if (!tail) break;
    }
    if (hit) {
        if (at != (u32)(hit + 1)) {                 // split off the front
            Blk *n = (Blk *)at - 1;
            *n = (Blk){ hit->next, hit, (u32)(hit + 1) + hit->size - at, 0 };
            if (hit->next) hit->next->prev = n;
            hit->next = n; hit->size = (u32)n - (u32)(hit + 1);
            hit = n;
        }
        if (hit->size >= size + sizeof(Blk) + 32) { // split off the back
            Blk *n = (Blk *)(at + size);
            *n = (Blk){ hit->next, hit, hit->size - size - sizeof(Blk), 0 };
            if (hit->next) hit->next->prev = n;
            hit->next = n; hit->size = size;
        }
        hit->used = 1;
    }
    unlock(h);
    return hit ? (void *)at : NULL;
}
static void join(Blk *a) {
    Blk *n = a->next;
    if (!n || n->used || a->used) return;
    a->size += sizeof(Blk) + n->size; a->next = n->next;
    if (n->next) n->next->prev = a;
}
void xheap_free(void *heap, void *p) {
    XHeap *h = heap;
    if (!h || h->tag != XTAG || !p) return;
    lock(h);
    Blk *b = (Blk *)p - 1;
#ifdef VMTRACE
    if (b->used == 1) { void vm_freed(void *, u32); vm_freed(p, b->size); }
#endif
    if (b->used == 1) { b->used = 0; join(b); if (b->prev) join(b->prev); }
    else LOG("bad free %p", p);
    unlock(h);
}
unsigned xheap_used(void *heap, unsigned *total) { XHeap *h = heap; u32 n = 0; *total = 0; if (!h) return 0; lock(h); for (Blk *b = h->first; b; b = b->next) if (b->used) n += b->size + sizeof(Blk); *total = h->end - (u32)h; unlock(h); return n; }
u32 xheap_largest(void *heap, u32 align) {
    XHeap *h = heap; u32 best = 0;
    if (!h || h->tag != XTAG) return 0;
    if (align < 16) align = 16;
    lock(h);
    for (Blk *b = h->first; b; b = b->next) {
        if (b->used) continue;
        u32 lo = (u32)(b + 1), hi = lo + b->size, p = UP(lo, align);
        if (p != lo) p = UP(lo + sizeof(Blk) + 16, align);
        if (p < hi && ((hi - p) & ~15) > best) best = (hi - p) & ~15;
    }
    unlock(h);
    return best;
}

// ---- frame heap ----------------------------------------------------------
typedef struct FState { struct FState *prev; u32 tag, lo, hi; } FState;
typedef struct { u32 tag, lo, hi, base, end; FState *st; } FHeap;
#define FTAG 0x46524D48
static void *fheap_create(void *base, u32 size) {
    FHeap *h = (FHeap *)UP(base, 32);
    h->tag = FTAG; h->base = h->lo = UP(h + 1, 32); h->hi = h->end = ((u32)base + size) & ~31; h->st = NULL;
    return h;
}
static void *MEMAllocFromFrmHeapEx_(FHeap *h, u32 size, int align) {
    if (!h || h->tag != FTAG) return NULL;
    u32 a = align < 0 ? -align : align; if (a < 4) a = 4;
    if (align < 0) { u32 p = (h->hi - size) & ~(a - 1); if (size > h->hi || p < h->lo) return NULL; h->hi = p; return (void *)p; }
    u32 p = UP(h->lo, a);
    if (p + size > h->hi || p + size < p) return NULL;
    h->lo = p + size; return (void *)p;
}
static u32 MEMGetAllocatableSizeForFrmHeapEx_(FHeap *h, int align) {
    if (!h || h->tag != FTAG) return 0;
    u32 p = UP(h->lo, align < 4 ? 4 : align);
    return p < h->hi ? h->hi - p : 0;
}
#ifdef PROF
u32 g_hp[8];
#define HP(i, n) (g_hp[i]++, g_hp[(i) + 1] += (n))
#else
#define HP(i, n)
#endif
static void MEMFreeToFrmHeap_(FHeap *h, u32 mode) {
    if (!h || h->tag != FTAG) return;
    if (mode & 1) { h->lo = h->base; h->st = NULL; }
    if (mode & 2) h->hi = h->end;
}
static BOOL MEMRecordStateForFrmHeap_(FHeap *h, u32 tag) {
    u32 lo = h->lo, hi = h->hi;
    FState *s = MEMAllocFromFrmHeapEx_(h, sizeof *s, 4);
    if (!s) return FALSE;
    *s = (FState){ h->st, tag, lo, hi }; h->st = s;
    return TRUE;
}
static BOOL MEMFreeByStateToFrmHeap_(FHeap *h, u32 tag) {
    for (FState *s = h->st; s; s = s->prev)
        if (!tag || s->tag == tag) { h->lo = s->lo; h->hi = s->hi; h->st = s->prev; return TRUE; }
    return FALSE;
}

static void *frm_create(void *b, u32 n, u32 fl) { return fheap_create(b, n); }
static void *frm_destroy(FHeap *h) { if (h) h->tag = 0; return h; }

// ---- coreinit ------------------------------------------------------------
static void *MEMCreateExpHeapEx_(void *b, u32 n, u32 fl) { return xheap_create(b, n); }
static void *MEMDestroyExpHeap_(XHeap *h) { if (h) h->tag = 0; return h; }
static bool in_more(void *p) { return s_more && (u32)p - (u32)g_spare.base < g_spare.size; }
static void *def_alloc_ex(u32 n, s32 a) {
    static u32 told; bool force = g_spare_paged && g_opt.swap == SWAP_FORCE;
    void *p = force ? NULL : xheap_alloc(g_guest_heaps[2], n, a);
    if (!p && s_more && (p = xheap_alloc(s_more, n, a)) && !told++) LOG("default heap: now using %s", g_spare_paged ? "swap" : "spare MEM1");
    return p || !force ? p : xheap_alloc(g_guest_heaps[2], n, a);
}
static void *def_alloc(u32 n) { return def_alloc_ex(n, 64); }
static void  def_free(void *p) { xheap_free(in_more(p) ? s_more : g_guest_heaps[2], p); }
static void *MEMAllocFromExpHeapEx_(void *h, u32 n, int a) { HP(2, n >> 10); if (n > 1 << 20) LOG("HEAP alloc %u KB of %p", (unsigned)n >> 10, h); return h && h == g_guest_heaps[2] ? def_alloc_ex(n, a) : xheap_alloc(h, n, a); }
static void  MEMFreeToExpHeap_(void *h, void *p) { if (p) HP(0, ((Blk *)p - 1)->size >> 10); if (p && ((Blk *)p - 1)->size > 1 << 20) LOG("HEAP free %p %u KB", p, (unsigned)((Blk *)p - 1)->size >> 10); if (h && h == g_guest_heaps[2]) def_free(p); else xheap_free(h, p); }
static u32   MEMGetAllocatableSizeForExpHeapEx_(void *h, int a) {
    u32 n = xheap_largest(h, a < 0 ? -a : a), m = h && h == g_guest_heaps[2] && s_more ? xheap_largest(s_more, a < 0 ? -a : a) : 0; return n > m ? n : m;
}
static u32   MEMGetSizeForMBlockExpHeap_(void *p) { return ((Blk *)p - 1)->size; }
static u32   MEMGetTotalFreeSizeForExpHeap_(XHeap *h) { u32 n = 0; for (Blk *b = h->first; b; b = b->next) if (!b->used) n += b->size; return n; }
static void *MEMGetBaseHeapHandle_(u32 arena) { return arena == 0 ? g_guest_heaps[0] : arena == 1 ? g_guest_heaps[2] : arena == 8 ? g_guest_heaps[1] : NULL; }
static void MEMVisitAllocatedForExpHeap_(XHeap *h, void (*f)(void *, void *, void *), void *u) { if (h && h->tag == XTAG && f) for (Blk *b = h->first, *n; b; b = n) { n = b->next; if (b->used) f(b + 1, h, u); } }

// ---- block heap: all its bookkeeping is in arrays the title hands over -----
// The list holds every block by address; records not in use hang on firstFreeBlock.
typedef MEMBlockHeapBlock BB;
#define BHT 0x424C4B48
static bool bh_ok(MEMBlockHeap *h) { return h && *(u32 *)h == BHT; }
static int MEMAddBlockHeapTracking_(MEMBlockHeap *h, MEMBlockHeapTracking *t, u32 size) {
    if (!bh_ok(h) || !t || size < sizeof *t + sizeof(BB)) return -4;
    BB *b = (BB *)(t + 1); u32 n = (size - sizeof *t) / sizeof *b;
    memset(t, 0, sizeof *t); t->blocks = b; t->blockCount = n;
    PPCIrqState s = PPCIrqLockByMsr();
    for (u32 i = 0; i < n; i++) { memset(&b[i], 0, sizeof *b); b[i].next = h->firstFreeBlock; h->firstFreeBlock = &b[i]; }
    h->numFreeBlocks += n; PPCIrqUnlockByMsr(s);
    return 0;
}
static void *MEMInitBlockHeap_(MEMBlockHeap *h, void *start, void *end, MEMBlockHeapTracking *t, u32 size, u32 flags) {
    if (!h || !start || !end || start >= end) return NULL;
    memset(h, 0, sizeof *h); *(u32 *)h = BHT;
    h->defaultBlock = (BB){ .start = start, .end = end, .isFree = TRUE };
    h->firstBlock = h->lastBlock = &h->defaultBlock;
    if (t) MEMAddBlockHeapTracking_(h, t, size);
    return h;
}
static void *MEMDestroyBlockHeap_(MEMBlockHeap *h) { if (bh_ok(h)) *(u32 *)h = 0; return h; }
static BB *bh_rec(MEMBlockHeap *h) { BB *b = h->firstFreeBlock; h->firstFreeBlock = b->next; h->numFreeBlocks--; return b; }
static void bh_after(MEMBlockHeap *h, BB *b, BB *n) { n->prev = b; n->next = b->next; if (b->next) b->next->prev = n; else h->lastBlock = n; b->next = n; }
static void *bh_take(MEMBlockHeap *h, BB *b, u32 p, u32 size) {     // [p, p + size) out of the free block b
    u32 lo = (u32)b->start, hi = (u32)b->end;
    if ((p != lo) + (p + size != hi) > h->numFreeBlocks) return NULL;
    if (p != lo) { BB *n = bh_rec(h); *n = (BB){ .start = (void *)p, .end = (void *)hi, .isFree = TRUE }; bh_after(h, b, n); b->end = (void *)p; b = n; }
    if (p + size != hi) { BB *n = bh_rec(h); *n = (BB){ .start = (void *)(p + size), .end = (void *)hi, .isFree = TRUE }; bh_after(h, b, n); b->end = (void *)(p + size); }
    b->isFree = FALSE; return (void *)p;
}
static void *MEMAllocFromBlockHeapEx_(MEMBlockHeap *h, u32 size, int align) {
    if (!bh_ok(h) || !size) return NULL;
    u32 a = align < 0 ? -align : align; if (a < 4) a = 4;
    size = UP(size, 4); void *r = NULL;
    PPCIrqState s = PPCIrqLockByMsr();
    for (BB *b = align < 0 ? h->lastBlock : h->firstBlock; b && !r; b = align < 0 ? b->prev : b->next) {
        u32 lo = (u32)b->start, hi = (u32)b->end;
        if (!b->isFree || hi - lo < size) continue;
        u32 p = align < 0 ? (hi - size) & ~(a - 1) : UP(lo, a);
        if (p >= lo && p <= hi - size) r = bh_take(h, b, p, size);
    }
    PPCIrqUnlockByMsr(s); return r;
}
static void *MEMAllocFromBlockHeapAt_(MEMBlockHeap *h, void *at, u32 size) {
    if (!bh_ok(h) || !size) return NULL;
    void *r = NULL; PPCIrqState s = PPCIrqLockByMsr();
    for (BB *b = h->firstBlock; b; b = b->next) if (at >= b->start && at < b->end) { if (b->isFree && (u32)b->end - (u32)at >= size) r = bh_take(h, b, (u32)at, size); break; }
    PPCIrqUnlockByMsr(s); return r;
}
static void bh_join(MEMBlockHeap *h, BB *b) {                  // b swallows the one after it
    BB *n = b ? b->next : NULL; if (!n || !b->isFree || !n->isFree) return;
    if (n == &h->defaultBlock) { BB *p = b->prev; n->start = b->start; n->prev = p; if (p) p->next = n; else h->firstBlock = n; n = b; }   // the built-in record is never handed back
    else { b->end = n->end; b->next = n->next; if (n->next) n->next->prev = b; else h->lastBlock = b; }
    memset(n, 0, sizeof *n); n->next = h->firstFreeBlock; h->firstFreeBlock = n; h->numFreeBlocks++;
}
static void MEMFreeToBlockHeap_(MEMBlockHeap *h, void *p) {
    if (!bh_ok(h) || !p) return;
    PPCIrqState s = PPCIrqLockByMsr(); BB *b = h->firstBlock;
    while (b && (b->start != p || b->isFree)) b = b->next;
    if (b) { BB *q = b->prev; b->isFree = TRUE; bh_join(h, b); bh_join(h, q); }
    PPCIrqUnlockByMsr(s); if (!b) LOG("bad free %p (block heap)", p);
}
static u32 MEMGetAllocatableSizeForBlockHeapEx_(MEMBlockHeap *h, int align) {
    u32 best = 0, a = align < 0 ? -align : align; if (a < 4) a = 4;
    if (!bh_ok(h)) return 0;
    PPCIrqState s = PPCIrqLockByMsr();
    for (BB *b = h->firstBlock; b; b = b->next) if (b->isFree) { u32 p = UP(b->start, a); if (p < (u32)b->end && (u32)b->end - p > best) best = (u32)b->end - p; }
    PPCIrqUnlockByMsr(s); return best;
}
static u32 MEMGetTotalFreeSizeForBlockHeap_(MEMBlockHeap *h) { u32 n = 0; if (!bh_ok(h)) return 0; PPCIrqState s = PPCIrqLockByMsr(); for (BB *b = h->firstBlock; b; b = b->next) if (b->isFree) n += (u32)b->end - (u32)b->start; PPCIrqUnlockByMsr(s); return n; }
static u32 MEMGetTrackingLeftInBlockHeap_(MEMBlockHeap *h) { return bh_ok(h) ? h->numFreeBlocks : 0; }
static void *(*hle_MEMAllocFromDefaultHeap)(u32) = def_alloc;
static void *(*hle_MEMAllocFromDefaultHeapEx)(u32, s32) = def_alloc_ex;
static void  (*hle_MEMFreeToDefaultHeap)(void *) = def_free;

void *title_alloc(u32 n, s32 align) { return hle_MEMAllocFromDefaultHeapEx(n, align); }      // the title may have put its own there
void title_free(void *p) { hle_MEMFreeToDefaultHeap(p); }

void heaps_init(void) {
    g_guest_heaps[0] = fheap_create(g_mem1.base, g_mem1.size);
    g_guest_heaps[1] = fheap_create(g_fg.base, g_fg.size);
    g_guest_heaps[2] = xheap_create(g_mem2.base, g_mem2.size);
    if (g_spare.size) s_more = xheap_create(g_spare.base, g_spare.size);
}

#define U(n) { #n, (void *)n##_ }
const HleSym sym_mem[] = {
    U(MEMCreateExpHeapEx), U(MEMDestroyExpHeap), U(MEMAllocFromExpHeapEx), U(MEMFreeToExpHeap), U(MEMGetAllocatableSizeForExpHeapEx),
    U(MEMGetSizeForMBlockExpHeap), U(MEMGetTotalFreeSizeForExpHeap), U(MEMGetBaseHeapHandle),
    { "MEMCreateFrmHeapEx", (void *)frm_create }, { "MEMDestroyFrmHeap", (void *)frm_destroy }, U(MEMAllocFromFrmHeapEx), U(MEMGetAllocatableSizeForFrmHeapEx), U(MEMFreeToFrmHeap), U(MEMRecordStateForFrmHeap), U(MEMFreeByStateToFrmHeap),
    U(MEMVisitAllocatedForExpHeap), U(MEMInitBlockHeap), U(MEMDestroyBlockHeap), U(MEMAddBlockHeapTracking), U(MEMAllocFromBlockHeapEx), U(MEMAllocFromBlockHeapAt), U(MEMFreeToBlockHeap), U(MEMGetAllocatableSizeForBlockHeapEx),
    U(MEMGetTotalFreeSizeForBlockHeap), U(MEMGetTrackingLeftInBlockHeap),
    D(MEMAllocFromDefaultHeap), D(MEMAllocFromDefaultHeapEx), D(MEMFreeToDefaultHeap), { NULL, NULL }
};

// Three virtual Espresso cores on one Broadway.
//
// Core 1 (the Wii U's main core) normally owns the CPU and runs guest code
// natively. Cores 0 and 2 are emulated by time-multiplexing: each virtual core
// has its own set of guest threads and its own strict-priority run queue, and a
// 1 ms timer decides which core is "in front". Threads of the front core sit in
// a higher host priority band than the rest, so
//   - inside a core, Cafe priorities behave as on hardware (strict, preemptive);
//   - across cores, every runnable core makes progress every few ms;
//   - an idle core costs nothing: its slice falls through to the others.
// Cores that stay busy get 3 ms at a time, as every turn costs cache contents and
// a reordering of the kernel's thread list. A core that was idle and has work again
// gets its turn at the next tick: it usually only wants to run a short job.
#include "cafe.h"
#include "vm.h"
#include "opt.h"
#include <coreinit/thread.h>
#include <coreinit/mutex.h>
#include <coreinit/fastmutex.h>
#include <coreinit/fastcondition.h>
#include <coreinit/condition.h>
#include <coreinit/semaphore.h>
#include <coreinit/event.h>
#include <coreinit/spinlock.h>
#include <coreinit/alarm.h>
#include <coreinit/time.h>
#include <coreinit/core.h>
#include <coreinit/messagequeue.h>
#include <coreinit/rendezvous.h>

#define BAND_FRONT 0x40
#define BAND_BACK  0x60
#define MAXTHR 64

typedef struct HThread {
    KThread kt;                 // must stay first
    OSThread *g;
    s8 core, prio;
    bool used, host, reap, live;     // live: known to the kernel
    u64 since; u8 hungry;                  // waits for a mutex from then on, 0: does not
    OSThread dummy;             // backing OSThread for host-side threads
    bool began; u32 lo, hi;                                    // the stack; kept here, as the page fault code must not look into the title's memory
    u8 *tls;                                       // its own variables, once it has asked for them
} HThread;

static HThread s_thr[MAXTHR];
static int s_front = 1;
#define SLICE 3                 // ms
#ifndef MAINX
#define MAINX 4                 // the core that makes the picture (1) gets this many slices at a time while a scene is on screen
#endif
static u32 s_readt;                             // the same by the clock: not every title calls GX2WaitForVsync
static u32 s_readsum; static int s_crowded;      // is the title loading? see sched_vsync
static HThread *s_last; static u64 s_last_end;   // runs after all others until then, see sched_vsync
static u8 s_on[3][MAXTHR], s_non[3];   // slots of the guest threads of each core, so that the timer looks at few records
u32 g_core_slices[3];
static KThrQueue s_reapq;
static KTickTask s_tick;
static OSThread s_main_g, s_def_g[3];
enum { OS_ALARM_STATE_NONE, OS_ALARM_STATE_SET };
static u64 s_alarm_next = ~0ull;  // when the first alarm is due
static KThrQueue s_alarmq;

#define LOCK()   PPCIrqState _st = PPCIrqLockByMsr()
#define UNLOCK() PPCIrqUnlockByMsr(_st)
#define KQ(q)    ((KThrQueue *)&(q))
_Static_assert(sizeof(KThrQueue) == 8, "KThrQueue must fit in Cafe's queue structs");

static HThread *H_(OSThread *t) { return t ? (HThread *)t->reserved[0] : NULL; }
static HThread *self(void) { return (HThread *)KThreadGetSelf(); }
static bool is_ours(HThread *h) { return h >= s_thr && h < s_thr + MAXTHR; }
static void core_lists(void) {      // IRQs off; after a thread comes, goes or moves
    memset(s_non, 0, sizeof s_non);
    for (int i = 0; i < MAXTHR; i++) if (s_thr[i].used && !s_thr[i].host && s_thr[i].g) s_on[s_thr[i].core][s_non[s_thr[i].core]++] = i;
}
static bool core_ready(int c) { for (int i = 0; i < s_non[c]; i++) if (s_thr[s_on[c][i]].kt.state == KTHR_STATE_RUNNING) return true; return false; }
static u16 hostprio(HThread *h) { return (h->core == s_front ? BAND_FRONT : BAND_BACK) + h->prio; }
// The kernel sorts a sleeping thread in again among those that wait with it. The head of that list lies in the title's
// memory, which may be swapped out just now, and tick() cannot wait for it: such a thread keeps its place there.
static void setprio(KThread *t, u16 p) {
    extern KThread *s_firstThread; u32 lv = IRQ_Disable();
    if (t->state != KTHR_STATE_WAITING || !VM_IS(t->wait.queue)) { IRQ_Restore(lv); KThreadSetPrio(t, p); return; }
    t->baseprio = p; if (t->waiters.next && t->waiters.next->prio < p) p = t->waiters.next->prio;
    if (t->prio != p) {                                              // the list of all threads is in order of this number
        KThread **q = &s_firstThread; while (*q && *q != t) q = &(*q)->next; if (*q) *q = t->next;
        t->prio = p; q = &s_firstThread; while (*q && (*q)->prio <= p) q = &(*q)->next; t->next = *q; *q = t;
    }
    IRQ_Restore(lv);
}

#ifdef CORES    // make CORES=1: every 5 s, where did the time of each core go?
static struct { u64 core[3], host, idle, tick; u32 sw, cross, ticks, moves, yield, sleep, spin, tryf, time, skipped, waited; } s_c;
static u64 s_since; static KThread *s_cur;
#define STAT(f) (s_c.f++)
static KThread *on_switch(KThread *next) {
    static int last = 1; u64 now = PPCGetTickCount(), d = now - s_since; s_since = now;
    HThread *h = (HThread *)s_cur; u64 *to = &s_c.host;
    if (s_cur && s_cur->prio > KTHR_MIN_PRIO) to = &s_c.idle; else if (is_ours(h) && !h->host) to = &s_c.core[h->core];
    *to += d; s_cur = next; s_c.sw++; h = (HThread *)next;
    if (is_ours(h) && !h->host) { if (h->core != last) s_c.cross++; last = h->core; }
    return next;
}
static void core_report(void) { for (;;) {     // a thread: logging from the timer can block the log for good
    KThreadSleepMs(5000);
    u64 all = s_c.core[0] + s_c.core[1] + s_c.core[2] + s_c.host + s_c.idle; if (!all) all = 1; int thr = 0, run = 0; for (int i = 0; i < MAXTHR; i++) { thr += s_thr[i].used; run += s_thr[i].used && s_thr[i].kt.state == KTHR_STATE_RUNNING; }
    #define PM(x) (unsigned)((x) * 1000 / all)
    LOG("CORES permille c0 %u c1 %u c2 %u host %u idle %u; tick %u us/s; switches/s %u, cross %u, moves %u; yield %u sleep %u spin %u tryfail %u gettime %u; vsync skipped %u waited %u, read %u KB crowded %d; threads %d ready %d; frames %u", PM(s_c.core[0]), PM(s_c.core[1]), PM(s_c.core[2]), PM(s_c.host), PM(s_c.idle),
        (unsigned)PPCTicksToUs(s_c.tick) / 5, (unsigned)s_c.sw / 5, (unsigned)s_c.cross / 5, (unsigned)s_c.moves / 5, (unsigned)s_c.yield / 5, (unsigned)s_c.sleep / 5, (unsigned)s_c.spin / 5, (unsigned)s_c.tryf / 5, (unsigned)s_c.time / 5, (unsigned)s_c.skipped / 5, (unsigned)s_c.waited / 5, (unsigned)s_readsum >> 10, s_crowded, thr, run, (unsigned)g_frames);
    memset(&s_c, 0, sizeof s_c);
} }
void stat_time(void) { STAT(time); }
#else
#define STAT(f) (void)0
#endif
#ifdef PROF     // make PROF=1: sample the interrupted PC every tick, dump every 8 s
static u32 s_prof[2000]; static int s_nprof;
#endif
// Setting the priority of a thread the kernel does not know (not prepared yet, or
// already finished) links it into the run list, and a second link makes a loop.
#define LIVE(h) ((h)->used && (h)->live && !(h)->host && (h)->kt.state >= KTHR_STATE_RUNNING)
// A thread off the main core that has had something to do for most of a second with
// hardly a pause: with no 3D on screen that is a loading screen which computes (Minecraft's worlds).
bool g_latte_computes; static u16 s_run[MAXTHR];
#ifdef PROF
u16 g_thr_ms[2][MAXTHR + 1];
#endif
static void tick(KTickTask *t) {
#ifdef CORES
    u64 t0 = PPCGetTickCount();
#endif
#ifdef PROF
    extern u32 g_latte_skip, g_prof_lv, g_prof_c[2][2]; u32 pc_ = *(vu32 *)0x800000D0; { bool idle = pc_ >> 28 == 8 && *(u32 *)pc_ == 0x48000000; g_prof_c[!!g_latte_skip][idle]++; }
    extern u16 g_thr_ms[2][MAXTHR + 1]; { KThread *k_ = KThreadGetSelf(); int i_ = 0; while (i_ < MAXTHR && &s_thr[i_].kt != k_) i_++; g_thr_ms[!!g_latte_skip][i_]++; }
    if (g_prof_lv) s_prof[s_nprof++] = pc_ & ~3 | !!g_latte_skip;
    if (s_nprof == 2000) { s_nprof = 0; for (int i = 0; i < 2000; i += 8) SYS_Report("PROF %08x %08x %08x %08x %08x %08x %08x %08x\n", (unsigned)s_prof[i], (unsigned)s_prof[i+1], (unsigned)s_prof[i+2], (unsigned)s_prof[i+3], (unsigned)s_prof[i+4], (unsigned)s_prof[i+5], (unsigned)s_prof[i+6], (unsigned)s_prof[i+7]); }
#endif
#if WATCH > 1   // -DWATCH=2: every 8 s, where is each guest thread? (Printing from the timer can block the log.)
    static u32 s_w; if (++s_w % 8000 == 0) {
        extern void latte_stat(void); latte_stat();
        for (int i = 0; i < MAXTHR; i++) if (s_thr[i].used && !s_thr[i].host) {
            KThread *k = &s_thr[i].kt; u32 *sp = (u32 *)k->ctx.gpr[1], bt[8] = { 0 };
            for (int j = 0; j < 8 && (u32)sp >= 0x80000000 && (u32)sp < 0x94000000 && !((u32)sp & 3); j++) { sp = (u32 *)sp[0]; if ((u32)sp < 0x80000000 || (u32)sp >= 0x94000000) break; bt[j] = sp[1]; }
            SYS_Report("WATCH thr %d core %d prio %d state %d pc %08x lr %08x sp %08x | %08x %08x %08x %08x %08x %08x %08x %08x\n", i, s_thr[i].core, s_thr[i].prio, k->state, (unsigned)k->ctx.pc, (unsigned)k->ctx.lr, (unsigned)k->ctx.gpr[1], (unsigned)bt[0], (unsigned)bt[1], (unsigned)bt[2], (unsigned)bt[3], (unsigned)bt[4], (unsigned)bt[5], (unsigned)bt[6], (unsigned)bt[7]);
        }
    }
#endif
    static bool was[3]; static int age;
    bool now[3]; int next = s_front; age++;
    for (int c = 0; c < 3; c++) now[c] = core_ready(c);
    bool comp = false; for (int c = 0; c < 3; c += 2) for (int i = 0; i < s_non[c]; i++) { int h = s_on[c][i]; if (s_thr[h].kt.state != KTHR_STATE_RUNNING) s_run[h] -= s_run[h] < 3 ? s_run[h] : 3; else if (s_run[h] < 1200) s_run[h]++; comp |= s_run[h] >= 900; }
    g_latte_computes = comp;
    extern bool g_latte_solid; static u8 dec; if (!(++dec & 15)) s_readt -= s_readt >> 5; extern bool g_latte_computes; bool scene = g_latte_solid && g_latte_computes && s_readt < 1 << 20; int most = scene && s_front == 1 ? SLICE * MAINX : SLICE;
    for (int i = 1; i < 3 && next == s_front; i++) {
        int c = (s_front + i) % 3;
        if (now[c] && (!now[s_front] || (!was[c] && !(scene && s_front == 1)) || age >= most)) next = c;
    }
    memcpy(was, now, sizeof was);
    g_core_slices[next]++;
    if (next != s_front) {
        int old = s_front;
        s_front = next; age = 0; STAT(moves);
        for (int j = 0; j < 2; j++) {         // raise first, then demote: never an empty front band
            int c = j ? old : next;
            for (int i = 0; i < s_non[c]; i++) { HThread *h = &s_thr[s_on[c][i]]; if (LIVE(h) && h != s_last) setprio(&h->kt, hostprio(h)); }
        }
    }
    if (s_last && PPCGetTickCount() >= s_last_end) { HThread *h = s_last; s_last = NULL; setprio(&h->kt, hostprio(h)); }
    if (s_alarm_next <= PPCGetTickCount()) KThrQueueUnblockAllByValue(&s_alarmq, 0);
#ifdef CORES
    s_c.tick += PPCGetTickCount() - t0; s_c.ticks++;
#endif
}

// Cafe's default paired-single formats: u8, u16, s8, s16 in GQR2-5. The kernel
// reloads them from the saved context of whatever thread an interrupt returns
// to, so every thread, ours included, must carry the same values.
static void gqr_set(KThread *t) {
    static const u32 v[4] = { 0x00040004, 0x00050005, 0x00060006, 0x00070007 };
    if (t) { memcpy(&t->ctx.gqr[2], v, 16); return; }
    __asm__ volatile("mtspr 914,%0; mtspr 915,%1; mtspr 916,%2; mtspr 917,%3; isync" :: "r"(v[0]), "r"(v[1]), "r"(v[2]), "r"(v[3]));
}
static void gqr_all(void) {
    extern KThread *s_firstThread; LOCK();
    for (KThread *t = s_firstThread; t; t = t->next) gqr_set(t);
    gqr_set(NULL); UNLOCK();
}

u32 sched_stackleft(u32 sp) { HThread *h = self(); return is_ours(h) && sp > h->lo && sp <= h->hi ? sp - h->lo : ~0u; }
static HThread *slot(void) {
    LOCK();
    HThread *h = NULL;
    for (int i = 0; i < MAXTHR && !h; i++) if (!s_thr[i].used) h = &s_thr[i];
    if (h) { memset(h, 0, sizeof *h); h->used = true; }
    UNLOCK();
    return h;
}

void *sched_host_thread(void (*fn)(void), int prio, const char *name) {
    HThread *h = slot();
    void *stack = aligned_alloc(32, 32768);
    if (!h || !stack) return NULL;
    h->host = true; h->g = &h->dummy; h->core = 1; h->prio = prio;
    h->dummy.reserved[0] = (u32)h; h->dummy.name = name; h->dummy.attr = 2;
    KThreadPrepare(&h->kt, (KThreadFn)fn, NULL, (u8 *)stack + 32768, prio); gqr_set(&h->kt);
    KThreadResume(&h->kt);
    return h;
}

// Waits for the next frame of the TV, by the clock. A title that is late because a
// picture took long to draw only lets all other threads finish what they have to do
// (jobs on cores 0 and 2, loading, the swap's cleaner), for one frame at most, and
// runs on until it has caught up. It never catches up more than half a second.
// While the title loads it waits as on a Wii U: running on would only redraw the loading
// screen more often and take that time from the loader. "Loads" is: over 256 KB read in
// about the last 32 frames (music alone needs some 60 KB), or the others had more to do
// than fits in that one frame, in the last 15. Counted in frames, not in time: one slow
// picture, during which the loader cannot run, would outlast any short time. A loading
// screen that only computes shows by g_latte_computes, see tick().
size_t sched_fread(void *p, size_t n, FILE *f) {
    size_t r = fread(p, 1, n, f);
    LOCK(); s_readt += r; s_readsum += r; if (s_readsum > 1 << 20) s_readsum = 1 << 20; UNLOCK();
    return r;
}
void sched_note_read(u32 r) { LOCK(); s_readt += r; s_readsum += r; if (s_readsum > 1 << 20) s_readsum = 1 << 20; UNLOCK(); }
#ifdef PROF
void sched_runs(void) { { char b[300]; int k = 0; for (int f = 0; f < 2; f++) { k += snprintf(b + k, sizeof b - k, f ? " | steps" : "pic"); if (!f) { extern bool g_latte_solid; k += snprintf(b + k, sizeof b - k, " [solid %d read %u KB]", g_latte_solid, (unsigned)s_readt >> 10); } for (int i = 0; i <= MAXTHR && k < 280; i++) if (g_thr_ms[f][i]) k += snprintf(b + k, sizeof b - k, " %d/%d:%u", i, i < MAXTHR ? s_thr[i].core : 9, g_thr_ms[f][i]); } SYS_Report("TIMES %s\n", b); memset(g_thr_ms, 0, sizeof g_thr_ms); }
    char b[200]; int k = 0; b[0] = 0; for (int i = 0; i < MAXTHR; i++) if (s_run[i]) k += snprintf(b + k, sizeof b - k, " %d:%u", i, s_run[i]); SYS_Report("RUNS%s%s\n", b, g_latte_computes ? " computes" : ""); }
void sched_dump(void) {                                           // where is each of the title's threads?
    for (int i = 0; i < MAXTHR; i++) if (s_thr[i].used && !s_thr[i].host) {
        KThread *k = &s_thr[i].kt; u32 sp = k->ctx.gpr[1], bt[10] = { 0 };
        for (int j = 0; j < 10 && ((sp >= 0x80000000 && sp < 0x81800000) || (sp >= 0x40000000 && sp < 0x80000000)) && !(sp & 3); j++) { u32 *q_ = sp >= 0x80000000 ? (u32 *)sp : vm_peek(sp); if (!q_) break; sp = *q_; if (sp < 0x40000000 || sp >= 0x81800000 || sp & 3) break; q_ = sp >= 0x80000000 ? (u32 *)sp : vm_peek(sp); if (!q_) break; bt[j] = q_[1]; }
        SYS_Report("THR %d core %d kprio %d state %d pc %08x lr %08x on %08x | %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x\n", i, s_thr[i].core, (int)k->prio, k->state, (unsigned)k->ctx.pc, (unsigned)k->ctx.lr, (unsigned)k->wait.queue, (unsigned)bt[0], (unsigned)bt[1], (unsigned)bt[2], (unsigned)bt[3], (unsigned)bt[4], (unsigned)bt[5], (unsigned)bt[6], (unsigned)bt[7], (unsigned)bt[8], (unsigned)bt[9]);
    }
}
#endif
extern u32 g_latte_skip; bool latte_begin(void); bool g_latte_due, g_latte_solid, g_latte_deep, g_latte_late; u8 g_latte_new;         // new: frames since a picture was drawn, during which the others have work left over
void sched_vsync(void) {
    static u64 due; const u32 frame = PPCUsToTicks(16683), most = PPCMsToTicks(500);
    u64 now = PPCGetTickCount(); HThread *me = self();
    { LOCK(); s_readsum -= s_readsum >> 5; UNLOCK(); }
    bool loads = ((s_readsum > 256 << 10 || s_crowded) && !g_latte_solid) || (g_latte_computes && !g_latte_deep); if (s_crowded) s_crowded--; if (g_latte_new) g_latte_new--;
    if (g_opt.catchup && due && !loads && is_ours(me)) {
        due += frame; g_latte_late = now > due + frame / 2; if (now > due + most) due = now - most;
        if (now >= due && !s_last) {
            STAT(skipped); LOCK(); s_last = me; s_last_end = now + frame;
            KThreadSetPrio(&me->kt, KTHR_MIN_PRIO);          // comes back when nobody else can run, or by tick()
            if (s_last == me) s_last = NULL; else if (!g_latte_new) s_crowded = 15;     // tick() took us back: the others are still busy
            KThreadSetPrio(&me->kt, hostprio(me)); UNLOCK(); return;
        }
    }
    // In time again after a picture: the next one starts here, or if something of this frame has been drawn already,
    // with the frame after. This frame does not wait: the picture, or the wait after a quick one, makes up for it.
    if (!loads && now < due && g_latte_skip && !g_latte_due) { if (!latte_begin()) g_latte_due = true; return; }
    int n = 0; do VIDEO_WaitVSync(); while (g_opt.catchup && !loads && is_ours(me) && PPCGetTickCount() + frame / 2 < due && ++n < 3);
    STAT(waited); due = PPCGetTickCount();
}

// ---- alarms ------------------------------------------------------------
// All that matters about an alarm is kept here: the title's own record of it may be swapped out just when the timer looks.
typedef struct { OSAlarm *a; OSTime next, period; OSAlarmCallback cb; } Alarm;
static Alarm s_al[128]; static int s_nal;
static void alarm_first(void) { u64 m = ~0ull; for (int i = 0; i < s_nal; i++) if ((u64)s_al[i].next < m) m = s_al[i].next; s_alarm_next = m; }     // IRQs off
static bool alarm_drop(OSAlarm *a) { for (int i = 0; i < s_nal; i++) if (s_al[i].a == a) { s_al[i] = s_al[--s_nal]; alarm_first(); return true; } return false; }
#ifdef THREADS
static void dumper(void) { extern void vm_fst_say(void); vm_fst_say(); for (;;) { KThreadSleepMs(6000); vm_fst_say(); sched_dump(); { extern void ax_say(void); ax_say(); } { char b[260]; int n = 0; b[0] = 0; for (int i = 0; i < MAXTHR; i++) if (s_thr[i].used && !s_thr[i].host && s_thr[i].g) { u32 *lo = (u32 *)s_thr[i].lo, *hi = (u32 *)s_thr[i].hi, *p = lo; while (p < hi && !*p) p++; n += snprintf(b + n, sizeof b - n, " %d:%u/%u", i, (unsigned)((u32)hi - (u32)p), (unsigned)((u32)hi - (u32)lo)); } SYS_Report("STACKS used%s\n", b); } SYS_Report("THRV faults %u soft %u zero %u pool %u disk %u evict %u code %u; front %d\n", (unsigned)g_vm.faults, (unsigned)g_vm.soft, (unsigned)g_vm.zero, (unsigned)g_vm.pool_in, (unsigned)g_vm.disk_in, (unsigned)g_vm.evict, (unsigned)g_vm.code, s_front); { extern KThread *s_firstThread; for (KThread *k = s_firstThread; k; k = k->next) if (k->state == KTHR_STATE_WAITING_MUTEX) { KThread *o = *(KThread **)k->wait.token; if (!o) { SYS_Report("LOCK %08x: %p waits, no owner\n", (unsigned)k->wait.token, k); continue; }
        u32 sp = o->ctx.gpr[1], bt[12] = { 0 }; for (int j = 0; j < 12 && ((sp >= 0x80000000 && sp < 0x81800000) || (sp >= 0x40000000 && sp < 0x80000000) || (sp >= 0x90000000 && sp < 0x94000000)) && !(sp & 3); j++) { u32 *q_ = sp >= 0x80000000 ? (u32 *)sp : vm_peek(sp); if (!q_) break; sp = *q_; if (sp < 0x40000000 || sp & 3) break; q_ = sp >= 0x80000000 ? (u32 *)sp : vm_peek(sp); if (!q_) break; bt[j] = q_[1]; }
        SYS_Report("LOCK %08x: %p waits, owner %p (slot %d) state %d prio %d pc %08x on %08x/%08x sp %08x | %08x %08x %08x %08x %08x %08x %08x %08x\n", (unsigned)k->wait.token, k, o, (int)((HThread *)o - s_thr), o->state, (int)o->prio, (unsigned)o->ctx.pc, (unsigned)o->wait.queue, (unsigned)o->wait.token, (unsigned)o->ctx.gpr[1], (unsigned)bt[0], (unsigned)bt[1], (unsigned)bt[2], (unsigned)bt[3], (unsigned)bt[4], (unsigned)bt[5], (unsigned)bt[6], (unsigned)bt[7]); } }
    for (int i = 0; i < MAXTHR; i++) if (s_thr[i].used && s_thr[i].host) { KThread *k = &s_thr[i].kt; SYS_Report("HOST %d state %d prio %d pc %08x lr %08x msr %08x\n", i, k->state, (int)k->prio, (unsigned)k->ctx.pc, (unsigned)k->ctx.lr, (unsigned)k->ctx.msr); } } }
#endif
static void alarm_main(void) {
    for (;;) {
        LOCK();
        int k = -1; for (int i = 0; i < s_nal; i++) if (k < 0 || s_al[i].next < s_al[k].next) k = i;
        if (k < 0 || s_al[k].next > (OSTime)PPCGetTickCount()) {
            KThrQueueBlock(&s_alarmq, 0);
            UNLOCK();
            continue;
        }
        Alarm f = s_al[k]; if (f.period) s_al[k].next += f.period; else s_al[k] = s_al[--s_nal];
        alarm_first();
        UNLOCK();
        if (f.period) f.a->nextFire = f.next + f.period; else f.a->state = OS_ALARM_STATE_NONE;
        if (f.cb) f.cb(f.a, &self()->g->context);
    }
}
static void OSCreateAlarmEx_(OSAlarm *a, const char *name) { memset(a, 0, sizeof *a); a->tag = OS_ALARM_TAG; a->name = name; }
static void OSCreateAlarm_(OSAlarm *a) { OSCreateAlarmEx_(a, NULL); }
static BOOL set_alarm(OSAlarm *a, OSTime when, OSTime period, OSAlarmCallback cb) {
    a->callback = cb; a->period = period; a->nextFire = when; a->state = OS_ALARM_STATE_SET;
    LOCK();
    alarm_drop(a); bool ok = s_nal < 128; if (ok) { s_al[s_nal++] = (Alarm){ a, when, period, cb }; alarm_first(); }
    UNLOCK();
    if (!ok) LOG("too many alarms"); return ok;
}
static BOOL OSSetAlarm_(OSAlarm *a, OSTime t, OSAlarmCallback cb) { return set_alarm(a, PPCGetTickCount() + t, 0, cb); }
static BOOL OSSetPeriodicAlarm_(OSAlarm *a, OSTime start, OSTime per, OSAlarmCallback cb) { return set_alarm(a, start, per, cb); }
static BOOL OSCancelAlarm_(OSAlarm *a) {
    LOCK(); BOOL was = alarm_drop(a); UNLOCK(); a->state = OS_ALARM_STATE_NONE; return was;
}
static void  OSSetAlarmUserData_(OSAlarm *a, void *d) { a->userData = d; }
static void *OSGetAlarmUserData_(OSAlarm *a) { return a->userData; }

// ---- threads -----------------------------------------------------------
static void reaper(void) {
    for (;;) {
        KThrQueueBlock(&s_reapq, 1);
        for (int i = 0; i < MAXTHR; i++) {
            HThread *h = &s_thr[i];
            if (!h->used || !h->reap) continue;
            KThreadJoin(&h->kt);
            OSThread *g = h->g; OSThreadDeallocatorFn d = g->deallocator; void *st = g->stackEnd;
            g->state = OS_THREAD_STATE_NONE;
            { LOCK(); h->used = false; core_lists(); UNLOCK(); }
            if (d) d(g, st);
        }
    }
}
static void thread_exit(int rc) {
    HThread *h = self(); OSThread *g = h->g;
    if (g->cleanupCallback) g->cleanupCallback(g, g->stackEnd);
    LOCK();
    g->exitValue = rc; g->state = OS_THREAD_STATE_MORIBUND;
    if (g->attr & OS_THREAD_ATTRIB_DETACHED) { h->reap = true; KThrQueueUnblockAllByValue(&s_reapq, 1); }
    UNLOCK();
    KThreadExit(rc);
}
static sptr thread_main(void *arg) {
    gqr_set(NULL);
    HThread *h = arg; OSThread *g = h->g; h->began = true;
    g->state = OS_THREAD_STATE_RUNNING;
    thread_exit(g->entryPoint((int)g->context.gpr[3], (void *)g->context.gpr[4]));
    return 0;
}
// ---- thread-local variables, and the C library's locks ------------------
u8 *g_tls; u32 g_tls_init, g_tls_size;             // first values of the title's thread-local variables; set by the loader
static u8 *s_tls[MAXTHR]; static bool s_tlsnew[MAXTHR];
void *title_alloc(u32 n, s32 align); void title_free(void *p);
static void *__tls_get_addr_(const u32 *ix) {
    HThread *h = self(); if (is_ours(h) && h->tls) return h->tls + ix[1]; int i = is_ours(h) ? h - s_thr : 0;
    if (!s_tls[i]) { if (!(s_tls[i] = title_alloc(g_tls_size + 32, 32))) return NULL; s_tlsnew[i] = true; }
    if (s_tlsnew[i]) { s_tlsnew[i] = false; memset(s_tls[i], 0, g_tls_size); memcpy(s_tls[i], g_tls, g_tls_init); }
    if (is_ours(h)) h->tls = s_tls[i]; return s_tls[i] + ix[1];
}
static void ghs_mtx_lock(OSMutex **m), ghs_mtx_unlock(OSMutex **m);
static void ghs_mtx_init(OSMutex **m) { *m = title_alloc(sizeof(OSMutex), 8); if (*m) { memset(*m, 0, sizeof **m); (*m)->tag = OS_MUTEX_TAG; } }
static void ghs_mtx_dst(OSMutex **m) { if (*m) title_free(*m); *m = NULL; }
// A title starts a worker again, with the same OSThread and the same stack, as soon as the worker says it is done. On the
// Wii U that one has long left by then; here it may still wait for its turn. Two threads on one stack end badly: wait.
static bool gone(OSThread *t, u32 lo, u32 hi) {
    HThread *me = self();
    for (int ms = 0; ms < 200; ms++) {
        bool there = false; LOCK();
        for (int i = 0; i < MAXTHR; i++) { HThread *h = &s_thr[i]; if (!h->used || h->host || !h->live || h == me || !(h->g == t || (h->lo < hi && lo < h->hi))) continue;
            if (h->kt.state == KTHR_STATE_FINISHED && !h->reap) { h->used = false; core_lists(); } else there = true; }        // finished, and nobody will ask for it any more
        UNLOCK();
        if (!there) { if (ms) LOG("waited %d ms for the thread that had this stack before", ms); return true; }
        KThreadSleepMs(1);
    }
    LOG("not started: a thread that runs still uses the stack at %08x", (unsigned)lo); return false;
}
static BOOL OSCreateThread_(OSThread *t, OSThreadEntryPointFn entry, int32_t argc, void *argv, void *stack,
                            uint32_t size, int32_t prio, OSThreadAttributes attr) {
    if (!gone(t, (u32)stack - size, (u32)stack)) return FALSE;
    HThread *h = slot();
    vm_pin((u8 *)stack - size, size);              // exceptions run on the thread's stack
    if (!h) { LOG("out of thread slots"); return FALSE; }
    s_tlsnew[h - s_thr] = true; h->tls = NULL;
    memset(t, 0, sizeof *t);
    int aff = attr & 7;
    if (!aff) aff = 1 << self()->core;
    // A thread allowed on several cores lands on the least loaded one.
    int best = -1, load = 1000;
    static const u8 order[3] = { 2, 0, 1 };
    for (int i = 0; i < 3; i++) {
        int c = order[i], n = c == 1;         // keep the main core clear unless asked for
        if (!(aff & (1 << c))) continue;
        for (int k = 0; k < MAXTHR; k++) n += s_thr[k].used && !s_thr[k].host && s_thr[k].g && s_thr[k].core == c;
        if (n < load) { load = n; best = c; }
    }
    t->tag = 0x74487244; t->state = OS_THREAD_STATE_READY; t->attr = (attr & ~7) | aff;
    t->suspendCounter = 1; t->priority = t->basePriority = prio;
    t->stackStart = stack; t->stackEnd = (u8 *)stack - size;
    t->entryPoint = entry; t->context.gpr[3] = argc; t->context.gpr[4] = (u32)argv;
    t->reserved[0] = (u32)h; t->id = h - s_thr;
    h->hi = (u32)stack; h->lo = h->hi - size; h->g = t; h->core = best; h->prio = prio & 31;
    { LOCK(); KThreadPrepare(&h->kt, thread_main, h, stack, hostprio(h)); gqr_set(&h->kt); h->live = true; core_lists(); UNLOCK(); }
    LOG("thread %d on virtual core %d, prio %d, stack %uK at %p, entry %p", t->id, best, (int)prio, (unsigned)size >> 10, (u8 *)stack - size, entry);
    return TRUE;
}
static int32_t OSResumeThread_(OSThread *t) {
    HThread *h = H_(t); LOCK();
    int32_t old = t->suspendCounter;
    if (old > 0) t->suspendCounter--;
    UNLOCK();
    if (old > 0 && h) KThreadResume(&h->kt);
    // A new thread for another core begins at once on the Wii U, and titles count on it: Terraria's menu starts the
    // thread that loads the world a second time if that one has not changed the menu by the next frame. Let it have its turn.
    HThread *me = self(); if (old == 1 && h && !h->began && is_ours(me) && !me->host && me->core != h->core) { for (int i = 0; i < 30 && h->used && h->g == t && !h->began; i++) KThreadSleepMs(1); KThreadSleepMs(4); }
    return old;
}
static uint32_t OSSuspendThread_(OSThread *t) {
    HThread *h = H_(t); uint32_t old = t->suspendCounter++;
    if (h) KThreadSuspend(&h->kt);
    return old;
}
static BOOL OSJoinThread_(OSThread *t, int *res) {
    HThread *h = H_(t);
    if (!h || (t->attr & OS_THREAD_ATTRIB_DETACHED) || t->state == OS_THREAD_STATE_NONE) return FALSE;
    KThreadJoin(&h->kt);
    if (res) *res = t->exitValue;
    OSThreadDeallocatorFn d = t->deallocator; void *st = t->stackEnd;
    t->state = OS_THREAD_STATE_NONE; t->reserved[0] = 0; { LOCK(); h->used = false; core_lists(); UNLOCK(); }
    if (d) d(t, st);
    return TRUE;
}
static void OSDetachThread_(OSThread *t) {
    LOCK();
    t->attr |= OS_THREAD_ATTRIB_DETACHED;
    if (t->state == OS_THREAD_STATE_MORIBUND && H_(t)) { H_(t)->reap = true; KThrQueueUnblockAllByValue(&s_reapq, 1); }
    UNLOCK();
}
static OSThread *OSGetCurrentThread_(void) { HThread *h = self(); return is_ours(h) ? h->g : &s_main_g; }
static OSThread *OSGetDefaultThread_(uint32_t c) { return c == 1 ? &s_main_g : c < 3 ? &s_def_g[c] : NULL; }
static BOOL OSRunThread_(OSThread *t, OSThreadEntryPointFn fn, int argc, const char **argv) {
    // Default threads of cores 0 and 2: start a fresh one on a private stack.
    int c = t - s_def_g;
    if (c != 0 && c != 2) return FALSE;
    void *st = aligned_alloc(32, 65536);
    if (!st || !OSCreateThread_(t, fn, argc, argv, (u8 *)st + 65536, 65536, 16, 1 << c)) return FALSE;
    OSResumeThread_(t);
    return TRUE;
}
static BOOL OSSetThreadPriority_(OSThread *t, int32_t p) {
    HThread *h = H_(t);
    if (p < 0 || p > 31 || !h) return FALSE;
    t->priority = t->basePriority = p; h->prio = p;
    if (LIVE(h)) setprio(&h->kt, hostprio(h));
    return TRUE;
}
static BOOL OSSetThreadAffinity_(OSThread *t, uint32_t a) {
    HThread *h = H_(t); a &= 7;
    if (!a || !h) return FALSE;
    t->attr = (t->attr & ~7) | a;
    if (!(a & (1 << h->core))) { LOCK(); h->core = a & 4 ? 2 : a & 1 ? 0 : 1; core_lists(); if (LIVE(h)) setprio(&h->kt, hostprio(h)); UNLOCK(); }
    return TRUE;
}
static int32_t  OSGetThreadPriority_(OSThread *t) { return t->priority; }
static uint32_t OSGetThreadAffinity_(OSThread *t) { return t->attr & 7; }
static void     OSSetThreadName_(OSThread *t, const char *n) { t->name = n; }
static const char *OSGetThreadName_(OSThread *t) { return t->name; }
static void *OSGetThreadSpecific_(OSThreadSpecificID i) { return OSGetCurrentThread_()->specific[i & 15]; }
static void  OSSetThreadSpecific_(OSThreadSpecificID i, void *v) { OSGetCurrentThread_()->specific[i & 15] = v; }
static BOOL  OSIsThreadTerminated_(OSThread *t) { return t->state == OS_THREAD_STATE_MORIBUND || t->state == OS_THREAD_STATE_NONE; }
static BOOL  OSIsThreadSuspended_(OSThread *t) { return t->suspendCounter > 0; }
static OSThreadCleanupCallbackFn OSSetThreadCleanupCallback_(OSThread *t, OSThreadCleanupCallbackFn f) { OSThreadCleanupCallbackFn o = t->cleanupCallback; t->cleanupCallback = f; return o; }
static OSThreadDeallocatorFn OSSetThreadDeallocator_(OSThread *t, OSThreadDeallocatorFn f) { OSThreadDeallocatorFn o = t->deallocator; t->deallocator = f; return o; }
static void OSSleepTicks_(OSTime t) { STAT(sleep); if (t > 0) KThreadSleepTicks(t); else KThreadYield(); }
static void OSYieldThread_(void) { STAT(yield); KThreadYield(); }
static uint32_t OSGetCoreId_(void) { HThread *h = self(); return is_ours(h) ? h->core : 1; }
u32 cafe_core(void) { return OSGetCoreId_(); }
static uint32_t OSGetCoreCount_(void) { return 3; }
static uint32_t OSGetMainCoreId_(void) { return 1; }
static BOOL OSIsMainCore_(void) { return OSGetCoreId_() == 1; }
static void OSSleepThread_(OSThreadQueue *q) { KThrQueueBlock(KQ(*q), 1); }
static void OSWakeupThread_(OSThreadQueue *q) { KThrQueueUnblockAllByValue(KQ(*q), 1); }
static void OSInitThreadQueue_(OSThreadQueue *q) { memset(q, 0, sizeof *q); }

// ---- sync: Cafe's wait queues double as tuxedo KThrQueues --------------
typedef struct { KThrQueue *q; OSThread **owner; int32_t *count; } Mx;
static Mx mx(OSMutex *m) { return (Mx){ KQ(m->queue), &m->owner, &m->count }; }
static Mx fmx(OSFastMutex *m) { u32 *w = (u32 *)m; return (Mx){ KQ(m->queue), (OSThread **)&w[5], (int32_t *)&w[6] }; }

static u64 s_fed, s_nap;                       // when a starved thread was last handed a lock, when another last made room for it
static void mx_lock(Mx m, int32_t n) {          // IRQs off
    OSThread *me = OSGetCurrentThread_(); HThread *h = self();
    if (*m.owner && *m.owner != me) {
        if (is_ours(h)) h->since = PPCGetTickCount();
        do {
            KThrQueueBlock(m.q, 1);
            // The one that starved has just had the lock, and wants it again and again: leave it some time.
            if (is_ours(h) && !h->hungry && !g_latte_solid && PPCGetTickCount() - s_fed < PPCMsToTicks(20) && PPCGetTickCount() - s_nap > PPCMsToTicks(16)) { s_nap = PPCGetTickCount(); h->since = 0; KThreadSleepMs(3); h->since = PPCGetTickCount(); }
        } while (*m.owner && *m.owner != me);
        if (is_ours(h)) h->since = 0;
    } else if (is_ours(h) && h->hungry) h->hungry--;
    *m.owner = me; *m.count += n;
}
static bool mx_try(Mx m) {
    OSThread *me = OSGetCurrentThread_();
    if (*m.owner && *m.owner != me) { STAT(tryf); return false; }
    *m.owner = me; ++*m.count; return true;
}
static void mx_unlock(Mx m, bool all) {
    if (*m.owner != OSGetCurrentThread_()) return;
    if (all) *m.count = 0; else --*m.count;
    if (*m.count) return;
    // Who has waited for long gets it right here. A main thread that lets go of its lock only to take it again,
    // and sleeps while it holds it, would otherwise keep all others out for good.
    // Once that has happened to a thread, it does not wait that long again, unless a game is on: there the picture comes first.
    HThread *w = (HThread *)m.q->next; *m.owner = NULL;
    if (is_ours(w) && w->g && w->since && ((w->hungry && !g_latte_solid) || PPCGetTickCount() - w->since > PPCMsToTicks(50))) { *m.owner = w->g; w->hungry = 200; s_fed = PPCGetTickCount(); }
    KThrQueueUnblockOneByValue(m.q, 1);
}
static void OSInitMutexEx_(OSMutex *m, const char *n) { memset(m, 0, sizeof *m); m->tag = OS_MUTEX_TAG; m->name = n; }
static void OSInitMutex_(OSMutex *m) { OSInitMutexEx_(m, NULL); }
static void OSLockMutex_(OSMutex *m) { LOCK(); mx_lock(mx(m), 1); UNLOCK(); }
static void ghs_mtx_lock(OSMutex **m) { if (!*m) ghs_mtx_init(m); if (*m) OSLockMutex_(*m); }
static BOOL OSTryLockMutex_(OSMutex *m) { LOCK(); BOOL r = mx_try(mx(m)); UNLOCK(); return r; }
static void OSUnlockMutex_(OSMutex *m) { LOCK(); mx_unlock(mx(m), false); UNLOCK(); }
static void ghs_mtx_unlock(OSMutex **m) { if (*m) OSUnlockMutex_(*m); }
static void OSFastMutex_Init_(OSFastMutex *m, const char *n) { memset(m, 0, sizeof *m); m->tag = OS_FAST_MUTEX_TAG; m->name = n; }
static void OSFastMutex_Lock_(OSFastMutex *m) { LOCK(); mx_lock(fmx(m), 1); UNLOCK(); }
static BOOL OSFastMutex_TryLock_(OSFastMutex *m) { LOCK(); BOOL r = mx_try(fmx(m)); UNLOCK(); return r; }
static void OSFastMutex_Unlock_(OSFastMutex *m) { LOCK(); mx_unlock(fmx(m), false); UNLOCK(); }

static void cond_wait(KThrQueue *q, Mx m) {
    LOCK();
    int32_t n = *m.count;
    mx_unlock(m, true);
    KThrQueueBlock(q, 1);
    mx_lock(m, n);
    UNLOCK();
}
static void OSInitCond_(OSCondition *c) { memset(c, 0, sizeof *c); c->tag = OS_CONDITION_TAG; }
static void OSInitCondEx_(OSCondition *c, const char *n) { OSInitCond_(c); c->name = n; }
static void OSWaitCond_(OSCondition *c, OSMutex *m) { cond_wait(KQ(c->queue), mx(m)); }
static void OSSignalCond_(OSCondition *c) { KThrQueueUnblockAllByValue(KQ(c->queue), 1); }
static void OSFastCond_Init_(OSFastCondition *c, const char *n) { memset(c, 0, sizeof *c); c->tag = OS_FAST_CONDITION_TAG; c->name = n; }
static void OSFastCond_Wait_(OSFastCondition *c, OSFastMutex *m) { cond_wait(KQ(c->queue), fmx(m)); }
static void OSFastCond_Signal_(OSFastCondition *c) { KThrQueueUnblockAllByValue(KQ(c->queue), 1); }

static void OSInitSemaphoreEx_(OSSemaphore *s, int32_t n, const char *nm) { memset(s, 0, sizeof *s); s->tag = OS_SEMAPHORE_TAG; s->count = n; s->name = nm; }
static void OSInitSemaphore_(OSSemaphore *s, int32_t n) { OSInitSemaphoreEx_(s, n, NULL); }
static int32_t OSWaitSemaphore_(OSSemaphore *s) {
    LOCK();
    while (s->count <= 0) KThrQueueBlock(KQ(s->queue), 1);
    int32_t r = s->count--;
    UNLOCK(); return r;
}
static int32_t OSTryWaitSemaphore_(OSSemaphore *s) { LOCK(); int32_t r = s->count; if (r > 0) s->count--; UNLOCK(); return r; }
static int32_t OSSignalSemaphore_(OSSemaphore *s) {
    LOCK(); int32_t r = s->count++; KThrQueueUnblockOneByValue(KQ(s->queue), 1); UNLOCK(); return r;
}
static void OSInitEventEx_(OSEvent *e, BOOL v, OSEventMode m, char *n) { memset(e, 0, sizeof *e); e->tag = OS_EVENT_TAG; e->value = v; e->mode = m; e->name = n; }
static void OSInitEvent_(OSEvent *e, BOOL v, OSEventMode m) { OSInitEventEx_(e, v, m, NULL); }
static void OSSignalEvent_(OSEvent *e) { LOCK(); e->value = TRUE; KThrQueueUnblockAllByValue(KQ(e->queue), 1); UNLOCK(); }
static void OSResetEvent_(OSEvent *e) { e->value = FALSE; }
static void OSWaitEvent_(OSEvent *e) {
    LOCK();
    while (!e->value) KThrQueueBlock(KQ(e->queue), 1);
    if (e->mode == OS_EVENT_MODE_AUTO) e->value = FALSE;
    UNLOCK();
}

static BOOL OSWaitEventWithTimeout_(OSEvent *e, OSTime ns) {
    u64 end = PPCGetTickCount() + ns * 243 / 4000; LOCK();
    while (!e->value) { s64 left = end - PPCGetTickCount(); if (left <= 0) { UNLOCK(); return FALSE; } UNLOCK(); KThreadSleepTicks(left > g_tbms ? g_tbms : left); _st = PPCIrqLockByMsr(); }
    if (e->mode == OS_EVENT_MODE_AUTO) e->value = FALSE;
    UNLOCK(); return TRUE;
}
static void OSInitMessageQueue_(OSMessageQueue *q, OSMessage *m, int32_t n) { memset(q, 0, sizeof *q); q->tag = OS_MESSAGE_QUEUE_TAG; q->messages = m; q->size = n; }
static BOOL OSSendMessage_(OSMessageQueue *q, OSMessage *m, OSMessageFlags f) {
    LOCK();
    while (q->used == q->size) { if (!(f & 1)) { UNLOCK(); return FALSE; } KThrQueueBlock(KQ(q->sendQueue), 1); }
    if (f & 2) { q->first = (q->first + q->size - 1) % q->size; q->messages[q->first] = *m; } else q->messages[(q->first + q->used) % q->size] = *m;
    q->used++; KThrQueueUnblockOneByValue(KQ(q->recvQueue), 1); UNLOCK(); return TRUE;
}
static BOOL OSReceiveMessage_(OSMessageQueue *q, OSMessage *m, OSMessageFlags f) {
    LOCK();
    while (!q->used) { if (!(f & 1)) { UNLOCK(); return FALSE; } KThrQueueBlock(KQ(q->recvQueue), 1); }
    *m = q->messages[q->first]; q->first = (q->first + 1) % q->size; q->used--; KThrQueueUnblockOneByValue(KQ(q->sendQueue), 1); UNLOCK(); return TRUE;
}
static void OSInitRendezvous_(OSRendezvous *r) { memset(r, 0, sizeof *r); }
static BOOL OSWaitRendezvous_(OSRendezvous *r, uint32_t mask) {
    volatile u32 *c = r->core; c[OSGetCoreId_()] = 1;
    for (int i = 0; i < 3; i++) while ((mask >> i & 1) && !c[i]) KThreadSleepUs(100);
    return TRUE;
}
static BOOL OSDisableInterrupts_(void) { return PPCIrqLockByMsr(); }
static BOOL OSRestoreInterrupts_(BOOL s) { BOOL o = PPCIrqLockByMsr(); PPCIrqUnlockByMsr(s); return o; }

// Spinlocks: with one physical CPU a contended lock means the holder is
// preempted on another virtual core, so back off instead of spinning.
static void OSInitSpinLock_(OSSpinLock *l) { memset(l, 0, sizeof *l); }
static BOOL spin_acquire(OSSpinLock *l) {
    uint32_t me = (uint32_t)OSGetCurrentThread_();
    LOCK();
    while (l->owner && l->owner != me) { UNLOCK(); STAT(spin); KThreadSleepUs(50); _st = PPCIrqLockByMsr(); }
    if (l->owner == me) l->recursion++; else l->owner = me;
    UNLOCK();
    return TRUE;
}
static BOOL spin_release(OSSpinLock *l) {
    LOCK();
    if (l->owner == (uint32_t)OSGetCurrentThread_()) { if (l->recursion) l->recursion--; else l->owner = 0; }
    UNLOCK();
    return TRUE;
}

// ---- entry -------------------------------------------------------------
void sched_init(void) {
    static bool done;
    if (done) return;
    done = true;
    sched_host_thread(alarm_main, 0x18, "alarm");
    sched_host_thread(reaper, 0x19, "reaper");
#ifdef THREADS
    sched_host_thread(dumper, 0x19, "dump");
#endif
}
static HThread *s_main_h;
void title_exit(int rc) {
    // exit() ends the whole process whichever guest thread calls it; the
    // launcher then resets into the loader, which reclaims every thread.
    LOG("title exited with %d", rc);
    KTickTaskStop(&s_tick);
    extern void app_leave(void);
    app_leave();
}
int sched_run_main(const Module *m) {
    memset(&s_main_g, 0, sizeof s_main_g);
    for (int i = 0; i < 3; i++) { s_def_g[i].attr = 1 << i; s_def_g[i].priority = 16; }
    u32 size = m->stack < 0x20000 ? 0x20000 : m->stack;
    if (g_title.retail && size < 0x40000) size = 0x40000;
    u8 *stack = aligned_alloc(32, size);
    if (!stack) return -1;
    extern int guest_main(int, void *);
    OSCreateThread_(&s_main_g, guest_main, 0, (void *)m, stack + size, size, 16, OS_THREAD_ATTRIB_AFFINITY_CPU1);
    s_main_h = H_(&s_main_g);
    gqr_all();
#ifdef CORES
    s_since = PPCGetTickCount(); s_cur = KThreadGetSelf(); KThreadSetSwitchCallback(on_switch); sched_host_thread(core_report, 0x19, "report");
#endif
    KTickTaskStart(&s_tick, tick, PPCUsToTicks(1000), PPCUsToTicks(1000));
    OSResumeThread_(&s_main_g);
    KThreadJoin(&s_main_h->kt);
    return 0;
}
int guest_main(int argc, void *arg) {
    const Module *m = arg;
    static char *argv[2] = { "title.rpx", NULL };
    extern void *g_guest_heaps[3];
    if (m->preinit) ((void (*)(void **, void **, void **))m->preinit)(&g_guest_heaps[0], &g_guest_heaps[1], &g_guest_heaps[2]);
    title_exit(((int (*)(int, char **))m->entry)(1, argv));
    return 0;
}

#define U(n) { #n, (void *)n##_ }
const HleSym sym_os[] = {
    { "__tls_get_addr", (void *)__tls_get_addr_ }, { "__ghs_mtx_init", (void *)ghs_mtx_init }, { "__ghs_mtx_dst", (void *)ghs_mtx_dst }, { "__ghs_mtx_lock", (void *)ghs_mtx_lock }, { "__ghs_mtx_unlock", (void *)ghs_mtx_unlock }, { "__ghs_flock_create", (void *)ghs_mtx_init }, { "__ghs_flock_destroy", (void *)ghs_mtx_dst },
    U(OSCreateAlarm), U(OSCreateAlarmEx), U(OSSetAlarm), U(OSSetPeriodicAlarm), U(OSCancelAlarm), U(OSSetAlarmUserData), U(OSGetAlarmUserData),
    U(OSCreateThread), U(OSResumeThread), U(OSSuspendThread), U(OSJoinThread), U(OSDetachThread), U(OSGetCurrentThread),
    U(OSGetDefaultThread), U(OSRunThread), U(OSSetThreadPriority), U(OSGetThreadPriority), U(OSSetThreadAffinity), U(OSGetThreadAffinity),
    U(OSSetThreadName), U(OSGetThreadName), U(OSGetThreadSpecific), U(OSSetThreadSpecific), U(OSIsThreadTerminated), U(OSIsThreadSuspended),
    U(OSSetThreadCleanupCallback), U(OSSetThreadDeallocator), U(OSSleepTicks), U(OSYieldThread), U(OSGetCoreId), U(OSGetCoreCount),
    U(OSGetMainCoreId), U(OSIsMainCore), U(OSSleepThread), U(OSWakeupThread), U(OSInitThreadQueue), { "OSExitThread", (void *)thread_exit },
    U(OSInitMutex), U(OSInitMutexEx), U(OSLockMutex), U(OSTryLockMutex), U(OSUnlockMutex),
    U(OSFastMutex_Init), U(OSFastMutex_Lock), U(OSFastMutex_TryLock), U(OSFastMutex_Unlock),
    U(OSInitCond), U(OSInitCondEx), U(OSWaitCond), U(OSSignalCond), U(OSFastCond_Init), U(OSFastCond_Wait), U(OSFastCond_Signal),
    U(OSInitSemaphore), U(OSInitSemaphoreEx), U(OSWaitSemaphore), U(OSTryWaitSemaphore), U(OSSignalSemaphore),
    U(OSWaitEventWithTimeout), U(OSInitMessageQueue), U(OSSendMessage), U(OSReceiveMessage), U(OSInitRendezvous), U(OSWaitRendezvous), U(OSDisableInterrupts), U(OSRestoreInterrupts),
    U(OSInitEvent), U(OSInitEventEx), U(OSSignalEvent), { "OSSignalEventAll", (void *)OSSignalEvent_ }, U(OSResetEvent), U(OSWaitEvent), U(OSInitSpinLock),
    { "OSAcquireSpinLock", (void *)spin_acquire }, { "OSReleaseSpinLock", (void *)spin_release },
    { "OSUninterruptibleSpinLock_Acquire", (void *)spin_acquire }, { "OSUninterruptibleSpinLock_Release", (void *)spin_release },
    { NULL, NULL }
};

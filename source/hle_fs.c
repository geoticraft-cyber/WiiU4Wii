// FSA (file system) HLE.
//   /vol/content     -> /content inside the WUHB, or "content/" beside a bare RPX
//   /vol/external01  -> SD card root
//   /vol/save        -> sd:/wiiu/save, or usb: without an SD card
#include "cafe.h"
#include "vm.h"
#include <ogc/lwp_watchdog.h>
#include <coreinit/filesystem_fsa.h>
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>
#include <errno.h>

#define RA 16384
typedef struct { bool used, pak; FILE *f; const PakEntry *e; u32 base, size, pos; u8 *buf; u32 bpos, blen; } Fil;
typedef struct { bool used, pak; DIR *d; int idx; char path[256]; } Dirh;
static const char *s_disk = "sd";
void fs_saves_on_usb(void) { s_disk = "usb"; }
static Fil s_fil[48]; static Dirh s_dir[16];
static KThrQueue s_q; static void *s_own; static int s_cnt;
static char s_cwd[256] = "/vol/external01";

static void lk(void)  { PPCIrqState s = PPCIrqLockByMsr(); while (s_own && s_own != KThreadGetSelf()) KThrQueueBlock(&s_q, 1); s_own = KThreadGetSelf(); s_cnt++; PPCIrqUnlockByMsr(s); }
static void ulk(void) { PPCIrqState s = PPCIrqLockByMsr(); if (!--s_cnt) { s_own = NULL; KThrQueueUnblockOneByValue(&s_q, 1); } PPCIrqUnlockByMsr(s); }
// The title ends: from here on no other thread of it gets at the drives, which are about to be unmounted. For good.
void fs_leave(void) {
    for (int i = 0; i < 200; i++) { PPCIrqState s = PPCIrqLockByMsr(); bool mine = !s_own || s_own == KThreadGetSelf(); if (mine) { s_own = KThreadGetSelf(); s_cnt += 1000; } PPCIrqUnlockByMsr(s); if (mine) return; KThreadSleepMs(10); }
}
#define RET(x) do { FSError _r = (x); ulk(); return _r; } while (0)

// Returns true if the path lives in the WUHB. out gets the pak path or host path.
static bool mapp(const char *p, char *out, int n) {
    char full[512];
    if (*p != '/') { snprintf(full, sizeof full, "%s/%s", s_cwd, p); p = full; }
    if (!strncmp(p, "/vol/content", 12)) {
        if (g_title.wuhb) { snprintf(out, n, "/content%s", p + 12); goto pak; }
        const char *b = strrchr(g_title.path, '/');
        if (*g_title.root) snprintf(out, n, "%s/content%s", g_title.root, p + 12);
        else snprintf(out, n, "%.*s/content%s", (int)(b - g_title.path), g_title.path, p + 12);
    } else if (!strncmp(p, "/vol/external01", 15)) snprintf(out, n, "sd:%s", p[15] ? p + 15 : "/");
    else if (!strncmp(p, "/vol/save", 9)) snprintf(out, n, "%s:/wiiu/save%s", s_disk, p + 9);
    else snprintf(out, n, "sd:/__none__%s", p);
    for (int l = strlen(out); l > 4 && out[l - 1] == '/'; l--) out[l - 1] = 0;
    return false;
pak:
    for (int l = strlen(out); l > 1 && out[l - 1] == '/'; l--) out[l - 1] = 0;
    return true;
}
static PakEntry *pfind(const char *p) { return pak_find(&g_title, p); }
// Music is streamed in compressed samples (DSP ADPCM) that are not heard yet (see mix in hle_ax.c). Reading and decrypting them all
// the time cost a fifth of the CPU in some titles: they get silence, which is all zeros, without the drive. Headers are read as they are.
static struct { const PakEntry *e; u32 lo, hi; } s_mute[16]; static u32 s_nmute;
static bool get_it(Fil *f, u32 at, void *p, u32 n);
static bool mute(const Fil *f, u32 n) { if (f->pak) for (int i = 0; i < 16; i++) if (s_mute[i].e == f->e && f->pos >= s_mute[i].lo && f->pos + n <= s_mute[i].hi) return true; return false; }
static void stream_seen(Fil *f, const u8 *p, u32 n) {
    if (!f->pak || n < 64 || ((u32)p & 3) || *(const u32 *)p != 0x4653544d) return;       // "FSTM"
    const u32 *w = (const u32 *)p; u32 size = w[3], nb = p[16] << 8 | p[17], info = 0, data = 0; if (nb > 4 || w[1] >> 16 != 0xfeff) return;
    for (u32 i = 0; i < nb; i++) { const u32 *b = w + 5 + i * 3; if (b[0] >> 16 == 0x4000) info = b[1]; if (b[0] >> 16 == 0x4002) data = b[1]; }
    static u32 h[16] __attribute__((aligned(32))); if (!info || data <= info || size <= data + 32 || f->pos + size > f->size || !get_it(f, f->pos + info, h, 64) || h[0] != 0x494e464f) return;
    u32 o = 8 + h[3]; if (h[2] >> 16 != 0x4100 || o > 60 || ((u8 *)h)[o] != 2) return;                                    // the first byte of its description: how the samples are stored
    u32 lo = f->pos + data + 32, hi = f->pos + size; for (int i = 0; i < 16; i++) if (s_mute[i].e == f->e && s_mute[i].lo == lo) return;
    s_mute[s_nmute & 15].e = f->e; s_mute[s_nmute & 15].lo = lo; s_mute[s_nmute++ & 15].hi = hi; LOG("music at %x of %s: %u KB of compressed samples, not read", (unsigned)f->pos, f->e->path, (unsigned)(hi - lo) >> 10);
}
static bool get_(Fil *f, u8 *p, u32 n);
static bool get(Fil *f, u8 *p, u32 n) { if (mute(f, n)) { memset(p, 0, n); return true; } if (!get_(f, p, n)) return false; stream_seen(f, p, n); return true; }
static bool get_it(Fil *f, u32 at, void *p, u32 n) { u32 was = f->pos; f->pos = at; bool ok = get_(f, p, n); f->pos = was; return ok; }
static bool get_(Fil *f, u8 *p, u32 n) {
#ifdef READLOG
    { static u32 k; if (k++ < 60000 && f->pak && (n > 4096 || strstr(f->e->path, "bfsar"))) { u64 t_ = gettime(); bool ok_ = g_title.disc && disc_read(f->e, f->pos, p, n); SYS_Report("READ %s %x +%x in %u us: %08x\n", f->e->path + (strlen(f->e->path) > 20 ? strlen(f->e->path) - 20 : 0), (unsigned)f->pos, (unsigned)n, (unsigned)PPCTicksToUs(gettime() - t_), (unsigned)((u32 *)p)[0]); if (g_title.disc) return ok_; } }
#endif
    if (f->pak && g_title.disc) { sched_note_read(n); return disc_read(f->e, f->pos, p, n); }
    return !fseek(f->f, f->base + f->pos, SEEK_SET) && sched_fread(p, n, f->f) == n;
}
bool vm_file_read(const void *e, u32 off, void *p, u32 n) { return disc_page(e, off, p, n); }
static FSError err(void) {
    switch (errno) {
    case ENOENT: return FS_ERROR_NOT_FOUND; case EEXIST: return FS_ERROR_ALREADY_EXISTS; case ENOTDIR: return FS_ERROR_NOT_DIR;
    case EISDIR: return FS_ERROR_NOT_FILE; case EACCES: case EROFS: return FS_ERROR_PERMISSION_ERROR; case ENOSPC: return FS_ERROR_STORAGE_FULL; default: return FS_ERROR_NOT_FOUND;
    }
}
static void fill(FSAStat *s, bool dir, u32 size) {
    memset(s, 0, sizeof *s);
    s->flags = dir ? FS_STAT_DIRECTORY : FS_STAT_FILE; s->mode = 0x666; s->size = s->allocSize = size;
}
static FSError dostat(const char *path, FSAStat *st) {
    char p[512];
    if (mapp(path, p, sizeof p)) { PakEntry *e = pfind(p); if (!e) return FS_ERROR_NOT_FOUND; fill(st, e->dir, e->size); return FS_ERROR_OK; }
    struct stat h; if (stat(p, &h)) return err();
    fill(st, S_ISDIR(h.st_mode), h.st_size); return FS_ERROR_OK;
}
static Fil *fh(u32 h) { return h && h <= 48 && s_fil[h - 1].used ? &s_fil[h - 1] : NULL; }
static Dirh *dh(u32 h) { return h && h <= 16 && s_dir[h - 1].used ? &s_dir[h - 1] : NULL; }

static FSError FSAInit_(void) { return FS_ERROR_OK; }
static FSAClientHandle FSAAddClient_(void *a) { return 0x100; }
static FSError ok1(void) { return FS_ERROR_OK; }
static FSError FSAChangeDir_(FSAClientHandle c, const char *p) { snprintf(s_cwd, sizeof s_cwd, "%s", p); return FS_ERROR_OK; }
static FSError FSAGetStat_(FSAClientHandle c, const char *p, FSAStat *st) { lk(); RET(dostat(p, st)); }
static FSError FSAGetStatFile_(FSAClientHandle c, u32 h, FSAStat *st) { Fil *f = fh(h); if (!f) return FS_ERROR_INVALID_FILEHANDLE; fill(st, false, f->size); return FS_ERROR_OK; }

static FSError FSAOpenFileEx_(FSAClientHandle c, const char *path, const char *mode, FSMode cm, FSOpenFileFlags fl, u32 pre, u32 *out) {
    char p[512]; lk();
    int i = 0; while (i < 48 && s_fil[i].used) i++;
    if (i == 48) RET(FS_ERROR_MAX_FILES);
    Fil *f = &s_fil[i]; memset(f, 0, sizeof *f);
    if (mapp(path, p, sizeof p)) {
        PakEntry *e = pfind(p);
        if (!e) RET(FS_ERROR_NOT_FOUND);
        if (e->dir) RET(FS_ERROR_NOT_FILE);
        if (*mode != 'r' || mode[1] == '+') RET(FS_ERROR_PERMISSION_ERROR);
        f->pak = true; f->f = g_title.f; f->e = e; f->base = e->off; f->size = e->size;
    } else {
        struct stat st;
        char m[4] = { mode[0], 'b', mode[1] == '+' ? '+' : 0, 0 };
        if (!(f->f = fopen(p, m))) RET(err());
        if (*mode == 'r' && mode[1] != '+') setvbuf(f->f, NULL, _IONBF, 0);      // straight to the disk: small reads have a buffer of ours
        if (*mode != 'w' && !fstat(fileno(f->f), &st)) { if (S_ISDIR(st.st_mode)) { fclose(f->f); RET(FS_ERROR_NOT_FILE); } f->size = st.st_size; }
    }
    f->used = true; *out = i + 1;
    LOG("open %s (%u bytes)", path, (unsigned)f->size);
#ifdef PROF
    { static VmStats o; static u64 t0; u64 t = gettime(); if (g_vm_size) { SYS_Report("LOAD %u ms: wait %u (disk %u) blocks in %u out %u, alone %u, faults %u zero %u evict %u clean %u direct %u discard %u, pack %u unpack %u; ratio %u%%\n", (unsigned)PPCTicksToMs(t - t0), (unsigned)PPCTicksToMs(g_vm.wait_ticks - o.wait_ticks), (unsigned)PPCTicksToMs(g_vm.disk_ticks - o.disk_ticks), (unsigned)(g_vm.blk_in - o.blk_in), (unsigned)(g_vm.blk_out - o.blk_out), (unsigned)(g_vm.one_in - o.one_in), (unsigned)(g_vm.faults - o.faults), (unsigned)(g_vm.zero - o.zero), (unsigned)(g_vm.evict - o.evict), (unsigned)(g_vm.clean - o.clean), (unsigned)(g_vm.direct - o.direct), (unsigned)(g_vm.discard - o.discard), (unsigned)PPCTicksToMs(g_vm.pack_ticks - o.pack_ticks), (unsigned)PPCTicksToMs(g_vm.unpack_ticks - o.unpack_ticks), (unsigned)((g_vm.out_bytes - o.out_bytes) * 100 / (g_vm.in_bytes - o.in_bytes + 1))); o = g_vm; t0 = t; } }
#endif
    RET(FS_ERROR_OK);
}
static FSError FSACloseFile_(FSAClientHandle c, u32 h) {
    lk(); Fil *f = fh(h); if (!f) RET(FS_ERROR_INVALID_FILEHANDLE);
    if (!f->pak) fclose(f->f);
    free(f->buf); memset(f, 0, sizeof *f); RET(FS_ERROR_OK);
}
// Sound archives: titles load banks of many MB, all their samples with them, which are not heard yet. Only what is looked at is read.
static bool lazy(const Fil *f, u32 n) { if (!f->pak || !g_title.disc || n < 128 << 10) return false; const char *x = strrchr(f->e->path, '.'); return x && !strcasecmp(x, ".bfsar"); }
static bool lazy_read(Fil *f, u8 *b, u32 n) {
    u32 h = -(u32)b & 4095, m = (n - h) & ~4095u, r = n - h - m;
    if (!vm_lazy(b + h, m, f->e, f->pos + h)) return get(f, b, n);
    return (!h || get_it(f, f->pos, b, h)) && (!r || get_it(f, f->pos + h + m, b + h + m, r));
}
static FSError rdwr(u32 h, void *buf, u32 size, u32 count, bool wr) {
    lk(); Fil *f = fh(h); if (!f) RET(FS_ERROR_INVALID_FILEHANDLE);
    u32 n = size * count, done = 0;
    if (!n) RET(0);
    if (wr) {
        if (f->pak) RET(FS_ERROR_PERMISSION_ERROR);
        fseek(f->f, f->pos, SEEK_SET); static u8 b[4096]; while (done < n) { u32 k = n - done < sizeof b ? n - done : sizeof b; memcpy(b, (u8 *)buf + done, k); u32 w = fwrite(b, 1, k, f->f); done += w; if (w < k) break; }       // (no page may be missed while the disk is busy)
        f->pos += done; f->blen = 0;
        if (f->pos > f->size) f->size = f->pos;
        RET(done / size);
    }
    if (n > f->size - f->pos) n = f->size - f->pos;
    while (done < n) {
        // The guest C library reads in 64-byte crumbs; serve those from a read-ahead buffer.
        if (f->pos >= f->bpos && f->pos < f->bpos + f->blen) {
            u32 a = f->bpos + f->blen - f->pos; if (a > n - done) a = n - done;
            memcpy((u8 *)buf + done, f->buf + (f->pos - f->bpos), a); done += a; f->pos += a;
        } else if (n - done >= RA) {
            u32 a = (n - done) & ~31;
            vm_unfile((u8 *)buf + done, a); vm_discard((u8 *)buf + done, a);
            if (!(lazy(f, a) ? lazy_read(f, (u8 *)buf + done, a) : get(f, (u8 *)buf + done, a))) { LOG("read error: %u bytes at %u of %s", (unsigned)n, (unsigned)f->pos, f->e ? f->e->path : "a file"); RET(FS_ERROR_MEDIA_ERROR); }
            if (f->pak && g_title.disc && !mute(f, a) && !lazy(f, a)) vm_filed((u8 *)buf + done, a, f->e, f->pos);
            done += a; f->pos += a;
        } else {
            if (!f->buf && !(f->buf = aligned_alloc(32, RA))) RET(FS_ERROR_OUT_OF_RESOURCES);
            u32 a = f->size - f->pos; if (a > RA) a = RA;
            f->blen = 0;
            if (!get(f, f->buf, a)) { LOG("read error: %u bytes at %u of %s", (unsigned)n, (unsigned)f->pos, f->e ? f->e->path : "a file"); RET(FS_ERROR_MEDIA_ERROR); }
            f->bpos = f->pos; f->blen = a;
        }
    }
    RET(done / size);
}
static FSError FSAReadFile_(FSAClientHandle c, void *b, u32 s, u32 n, u32 h, u32 fl) { return rdwr(h, b, s, n, false); }
static FSError FSAWriteFile_(FSAClientHandle c, void *b, u32 s, u32 n, u32 h, u32 fl) { return rdwr(h, b, s, n, true); }
static FSError FSASetPosFile_(FSAClientHandle c, u32 h, u32 pos) { Fil *f = fh(h); if (!f) return FS_ERROR_INVALID_FILEHANDLE; f->pos = pos > f->size ? f->size : pos; return FS_ERROR_OK; }
static FSError FSAGetPosFile_(FSAClientHandle c, u32 h, u32 *o) { Fil *f = fh(h); if (!f) return FS_ERROR_INVALID_FILEHANDLE; *o = f->pos; return FS_ERROR_OK; }
static FSError FSAFlushFile_(FSAClientHandle c, u32 h) { lk(); Fil *f = fh(h); if (f && !f->pak) fflush(f->f); RET(FS_ERROR_OK); }
static FSError FSATruncateFile_(FSAClientHandle c, u32 h) {
    lk(); Fil *f = fh(h); if (!f || f->pak) RET(FS_ERROR_INVALID_FILEHANDLE);
    fflush(f->f); if (ftruncate(fileno(f->f), f->pos)) RET(err()); f->size = f->pos; f->blen = 0; RET(FS_ERROR_OK);
}
static FSError FSAMakeDir_(FSAClientHandle c, const char *path, FSMode m) { char p[512]; lk(); if (mapp(path, p, sizeof p)) RET(FS_ERROR_PERMISSION_ERROR); RET(mkdir(p, 0777) ? err() : FS_ERROR_OK); }
static FSError FSARemove_(FSAClientHandle c, const char *path) { char p[512]; lk(); if (mapp(path, p, sizeof p)) RET(FS_ERROR_PERMISSION_ERROR); RET(remove(p) ? err() : FS_ERROR_OK); }
static FSError FSARename_(FSAClientHandle c, const char *a, const char *b) { char p[512], q[512]; lk(); if (mapp(a, p, sizeof p) | mapp(b, q, sizeof q)) RET(FS_ERROR_PERMISSION_ERROR); RET(rename(p, q) ? err() : FS_ERROR_OK); }
static FSError FSAOpenDir_(FSAClientHandle c, const char *path, u32 *out) {
    lk(); int i = 0; while (i < 16 && s_dir[i].used) i++;
    if (i == 16) RET(FS_ERROR_MAX_DIRS);
    Dirh *d = &s_dir[i]; memset(d, 0, sizeof *d);
    char p[512];
    d->pak = mapp(path, p, sizeof p); snprintf(d->path, sizeof d->path, "%s", p);
    if (d->pak) { PakEntry *e = pfind(p); if (!e) RET(FS_ERROR_NOT_FOUND); if (!e->dir) RET(FS_ERROR_NOT_DIR); }
    else if (!(d->d = opendir(p))) RET(err());
    d->used = true; *out = i + 1; RET(FS_ERROR_OK);
}
static FSError FSAReadDir_(FSAClientHandle c, u32 h, FSADirectoryEntry *o) {
    lk(); Dirh *d = dh(h); if (!d) RET(FS_ERROR_INVALID_DIRHANDLE);
    if (d->pak) {
        u32 l = strlen(d->path);
        while (d->idx < g_title.nent) {
            PakEntry *e = &g_title.ent[d->idx++];
            if (strncasecmp(e->path, d->path, l) || e->path[l] != '/' || !e->path[l + 1] || strchr(e->path + l + 1, '/')) continue;
            fill(&o->info, e->dir, e->size); snprintf(o->name, sizeof o->name, "%s", e->path + l + 1); RET(FS_ERROR_OK);
        }
        RET(FS_ERROR_END_OF_DIR);
    }
    struct dirent *e;
    while ((e = readdir(d->d)) && e->d_name[0] == '.' && (!e->d_name[1] || !strcmp(e->d_name, "..")));
    if (!e) RET(FS_ERROR_END_OF_DIR);
    char p[600]; struct stat st; snprintf(p, sizeof p, "%s/%s", d->path, e->d_name);
    if (stat(p, &st)) memset(&st, 0, sizeof st);
    fill(&o->info, S_ISDIR(st.st_mode), st.st_size); snprintf(o->name, sizeof o->name, "%s", e->d_name); RET(FS_ERROR_OK);
}
static FSError FSARewindDir_(FSAClientHandle c, u32 h) { lk(); Dirh *d = dh(h); if (d) { d->idx = 0; if (d->d) rewinddir(d->d); } RET(FS_ERROR_OK); }
static FSError FSACloseDir_(FSAClientHandle c, u32 h) { lk(); Dirh *d = dh(h); if (d) { if (d->d) closedir(d->d); d->used = false; } RET(FS_ERROR_OK); }
static FSError FSAGetFreeSpaceSize_(FSAClientHandle c, const char *p, u64 *o) { *o = 256u << 20; return FS_ERROR_OK; }
static FSError FSAGetDeviceInfo_(FSAClientHandle c, const char *p, FSADeviceInfo *i) { memset(i, 0, sizeof *i); i->deviceSizeInSectors = 1 << 21; i->deviceSectorSize = 512; return FS_ERROR_OK; }
static const char *FSAGetStatusStr_(FSError e) { static char b[24]; snprintf(b, sizeof b, "FSError %d", (int)e); return b; }

// ---- FS: the older interface, one command block per call ------------------
static int s_fserr;
static int st(FSError e) {                                       // FSError -> FSStatus
    s_fserr = e;
    switch ((int)e) {
    case FS_ERROR_NOT_FOUND: return -6; case FS_ERROR_NOT_FILE: return -7; case FS_ERROR_NOT_DIR: return -8; case FS_ERROR_ALREADY_EXISTS: return -5;
    case FS_ERROR_END_OF_DIR: return -2; case FS_ERROR_MAX_FILES: case FS_ERROR_MAX_DIRS: return -3; case FS_ERROR_PERMISSION_ERROR: return -10; case FS_ERROR_STORAGE_FULL: return -12;
    default: return (int)e >= 0 ? (int)e : -6;
    }
}
static int FSOpenFile_(void *c, void *b, const char *p, const char *m, u32 *h, u32 fl) { return st(FSAOpenFileEx_(0, p, m, 0, 0, 0, h)); }
static int FSCloseFile_(void *c, void *b, u32 h, u32 fl) { return st(FSACloseFile_(0, h)); }
static int FSReadFile_(void *c, void *b, void *d, u32 s, u32 n, u32 h, u32 u, u32 fl) { return st(rdwr(h, d, s, n, false)); }
static int FSWriteFile_(void *c, void *b, void *d, u32 s, u32 n, u32 h, u32 u, u32 fl) { return st(rdwr(h, d, s, n, true)); }
static int FSReadFileWithPos_(void *c, void *b, void *d, u32 s, u32 n, u32 pos, u32 h, u32 u) { lk(); FSASetPosFile_(0, h, pos); int r = st(rdwr(h, d, s, n, false)); ulk(); return r; }
static int FSSetPosFile_(void *c, void *b, u32 h, u32 pos, u32 fl) { return st(FSASetPosFile_(0, h, pos)); }
static int FSGetStat_(void *c, void *b, const char *p, FSAStat *s, u32 fl) { return st(FSAGetStat_(0, p, s)); }
static int FSGetStatFile_(void *c, void *b, u32 h, FSAStat *s, u32 fl) { return st(FSAGetStatFile_(0, h, s)); }
static int FSOpenDir_(void *c, void *b, const char *p, u32 *h, u32 fl) { return st(FSAOpenDir_(0, p, h)); }
static int FSReadDir_(void *c, void *b, u32 h, FSADirectoryEntry *o, u32 fl) { return st(FSAReadDir_(0, h, o)); }
static int FSCloseDir_(void *c, void *b, u32 h, u32 fl) { return st(FSACloseDir_(0, h)); }
static int FSChangeDir_(void *c, void *b, const char *p, u32 fl) { return st(FSAChangeDir_(0, p)); }
static int FSGetCwd_(void *c, void *b, char *o, u32 n, u32 fl) { snprintf(o, n, "%s", s_cwd); return 0; }
static int FSGetVolumeState_(void *c) { return 1; }                 // ready
static int FSGetLastError_(void *c) { return s_fserr; }
static const char *savep(u32 slot, const char *p, char *o) { snprintf(o, 300, "/vol/save/%s%u/%s", g_title.retail ? strrchr(g_title.root, '/') + 1 : "", (unsigned)(slot & 0xff), p); return o; }
static int SAVEOpenFile_(void *c, void *b, u32 slot, const char *p, const char *m, u32 *h, u32 fl) { char o[300]; return FSOpenFile_(c, b, savep(slot, p, o), m, h, fl); }
static int SAVEGetStat_(void *c, void *b, u32 slot, const char *p, FSAStat *s, u32 fl) { char o[300]; return FSGetStat_(c, b, savep(slot, p, o), s, fl); }
static int SAVEOpenDir_(void *c, void *b, u32 slot, const char *p, u32 *h, u32 fl) { char o[300]; return FSOpenDir_(c, b, savep(slot, p, o), h, fl); }
static int SAVEInitSaveDir_(u32 slot) { char o[300], h[512]; mapp(savep(slot, "", o), h, sizeof h); char d[24]; snprintf(d, sizeof d, "%s:/wiiu", s_disk); mkdir(d, 0777); strcat(d, "/save"); mkdir(d, 0777); mkdir(h, 0777); return 0; }
static int SAVERemove_(void *c, void *b, u32 slot, const char *p, u32 fl) { char o[300]; return st(FSARemove_(0, savep(slot, p, o))); }
static int FSMakeDir_(void *c, void *b, const char *p, u32 fl) { return st(FSAMakeDir_(0, p, 0)); }
static int FSGetPosFile_(void *c, void *b, u32 h, u32 *o, u32 fl) { return st(FSAGetPosFile_(0, h, o)); }
static int FSFlushFile_(void *c, void *b, u32 h, u32 fl) { return st(FSAFlushFile_(0, h)); }
static int FSTruncateFile_(void *c, void *b, u32 h, u32 fl) { return st(FSATruncateFile_(0, h)); }
static int FSRemove_(void *c, void *b, const char *p, u32 fl) { return st(FSARemove_(0, p)); }
static int FSRename_(void *c, void *b, const char *p, const char *q, u32 fl) { return st(FSARename_(0, p, q)); }
static int SAVEMakeDir_(void *c, void *b, u32 slot, const char *p, u32 fl) { char o[300]; return FSMakeDir_(c, b, savep(slot, p, o), fl); }
static int SAVEGetFreeSpaceSize_(void *c, void *b, u32 slot, u64 *o, u32 fl) { *o = 256u << 20; return 0; }
static int nopath(u64 id, const char *p, char *o, u32 n) { snprintf(o, n, "/vol/none/%s", p); return 0; }

#define U(n) { #n, (void *)n##_ }
#define K(n) { #n, (void *)ok1 }
const HleSym sym_fs[] = {
    U(FSOpenFile), U(FSCloseFile), U(FSReadFile), U(FSWriteFile), U(FSReadFileWithPos), U(FSSetPosFile), U(FSGetStat), U(FSGetStatFile), U(FSOpenDir), U(FSReadDir), U(FSCloseDir),
    U(FSChangeDir), U(FSGetCwd), U(FSGetPosFile), U(FSFlushFile), U(FSTruncateFile), U(FSRemove), U(FSRename), U(SAVEMakeDir), U(SAVEGetFreeSpaceSize), K(FSGetErrorCodeForViewer), U(FSGetVolumeState), U(FSGetLastError), { "FSGetLastErrorCodeForViewer", (void *)FSGetLastError_ }, K(FSInitCmdBlock), K(FSSetStateChangeNotification),
    U(SAVEOpenFile), U(SAVEGetStat), U(SAVEOpenDir), U(SAVERemove), U(FSMakeDir), K(FSFlushQuota), U(SAVEInitSaveDir), K(SAVEInit), K(SAVEShutdown), K(SAVEFlushQuota), { "SAVEGetSharedDataTitlePath", (void *)nopath }, { "SAVEGetSharedSaveDataPath", (void *)nopath },
    U(FSAInit), U(FSAAddClient), U(FSAChangeDir), U(FSAGetStat), U(FSAGetStatFile), U(FSAOpenFileEx), U(FSACloseFile), U(FSAReadFile), U(FSAWriteFile),
    U(FSASetPosFile), U(FSAGetPosFile), U(FSAFlushFile), U(FSATruncateFile), U(FSAMakeDir), U(FSARemove), U(FSARename), U(FSAOpenDir), U(FSAReadDir),
    U(FSARewindDir), U(FSACloseDir), U(FSAGetFreeSpaceSize), U(FSAGetDeviceInfo), U(FSAGetStatusStr),
    K(FSAShutdown), K(FSADelClient), K(FSAMount), K(FSAUnmount), K(FSAChangeMode), K(FSInit), K(FSShutdown), K(FSAddClient), K(FSDelClient), { NULL, NULL }
};

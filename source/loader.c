// RPX (Cafe OS ELF) loader and WUHB (romfs bundle) reader.
//
// Broadway and Espresso share the PowerPC 750 user-mode ISA, so guest code is
// not translated: it is relocated to wherever there is free Wii RAM and run
// as is. Every import becomes a small stub that jumps to a native HLE function.
#include "cafe.h"
#include "opt.h"
#include <zlib.h>
#include <ogc/cache.h>

Title g_title;

bool szs_hook(u32 *w, u32 n);
static bool rd(Title *t, u32 off, void *p, u32 n) {
    if (t->disc) return disc_read(t->rpx, off, p, n);
    return fseek(t->f, off, SEEK_SET) == 0 && fread(p, 1, n, t->f) == n;
}

// ---- WUHB --------------------------------------------------------------
typedef struct { u32 magic, hdr; u64 dho, dhs, dto, dts, fho, fhs, fto, fts, data; } WuhbHdr;
typedef struct { u32 parent, sibling, child, file, hash, nlen; } WDir;
typedef struct { u32 parent, sibling; u64 off, size; u32 hash, nlen; } WFile;
#define NIL 0xffffffffu

static void add_entry(Title *t, const char *dir, const char *name, u32 nlen, u32 off, u32 size, bool d) {
    if ((t->nent & 31) == 0) t->ent = realloc(t->ent, (t->nent + 32) * sizeof(PakEntry));
    PakEntry *e = &t->ent[t->nent++];
    e->path = malloc(strlen(dir) + nlen + 2);
    sprintf(e->path, "%s%s%.*s", dir, nlen ? "/" : "", (int)nlen, name);
    e->off = off; e->size = size; e->dir = d; e->cl = 0; e->hash = pak_hash(e->path);
}

static void walk(Title *t, const WuhbHdr *h, const u8 *dt, const u8 *ft, u32 o, const char *parent, int depth) {
    while (o != NIL && o + sizeof(WDir) <= h->dts && depth < 16) {
        const WDir *d = (const WDir *)(dt + o);
        if (o + sizeof(WDir) + d->nlen > h->dts) return;
        add_entry(t, parent, (const char *)(d + 1), d->nlen, 0, 0, true);
        const char *me = t->ent[t->nent - 1].path;
        for (u32 f = d->file; f != NIL && f + sizeof(WFile) <= h->fts;) {
            const WFile *w = (const WFile *)(ft + f);
            if (f + sizeof(WFile) + w->nlen > h->fts) break;
            add_entry(t, me, (const char *)(w + 1), w->nlen, (u32)(h->data + w->off), (u32)w->size, false);
            f = w->sibling;
        }
        walk(t, h, dt, ft, d->child, me, depth + 1);
        if (!depth) return;
        o = d->sibling;
    }
}

static void read_meta(Title *t, u32 off, u32 size) {
    char buf[1024], *save, *l;
    if (size > sizeof buf - 1) size = sizeof buf - 1;
    if (!rd(t, off, buf, size)) return;
    buf[size] = 0;
    for (l = strtok_r(buf, "\r\n", &save); l; l = strtok_r(NULL, "\r\n", &save)) {
        if (!strncmp(l, "longname=", 9)) snprintf(t->title, sizeof t->title, "%s", l + 9);
        if (!strncmp(l, "author=", 7)) snprintf(t->author, sizeof t->author, "%s", l + 7);
    }
}

static void dumped(Title *t); static bool packed(Title *t);
bool title_open(Title *t, const char *path) {
    memset(t, 0, sizeof *t);
    snprintf(t->path, sizeof t->path, "%s", path);
    const char *b = strrchr(path, '/');
    snprintf(t->title, sizeof t->title, "%s", b ? b + 1 : path);
    if (disc_is(path)) return disc_open(t, path) && packed(t);
    if (!(t->f = fopen(path, "rb"))) return false;
    WuhbHdr h;
    if (!rd(t, 0, &h, sizeof h)) { title_close(t); return false; }
    if (h.magic == 0x7f454c46) { dumped(t); return true; }                    // bare RPX
    if (h.magic != 0x57554842 || h.dts > 1 << 20 || h.fts > 1 << 20) { title_close(t); return false; }
    t->wuhb = true;
    u8 *dt = malloc(h.dts), *ft = malloc(h.fts);
    bool ok = dt && ft && rd(t, h.dto, dt, h.dts) && rd(t, h.fto, ft, h.fts);
    if (ok) walk(t, &h, dt, ft, 0, "", 0);
    free(dt); free(ft);
    for (int i = 0; i < t->nent; i++) {
        const char *p = t->ent[i].path;
        if (!strcmp(p, "/code/root.rpx")) t->rpx_off = t->ent[i].off;
        if (!strcmp(p, "/meta/meta.ini")) read_meta(t, t->ent[i].off, t->ent[i].size);
    }
    if (!t->rpx_off) { title_close(t); return false; }
    return true;
}

static void meta_line(Title *t, char *l) {
    char *a = strchr(l, '>'), *e = a ? strstr(a, "</") : NULL; if (!e) return; *e = 0;
    if (!a[1 + strspn(a + 1, " ")]) return;                             // Minecraft leaves these empty
    if (strstr(l, "<shortname_en ")) snprintf(t->title, sizeof t->title, "%s", a + 1);
    if (strstr(l, "<publisher_en ")) snprintf(t->author, sizeof t->author, "%s", a + 1);
}
// A game in one file: the same three folders, inside it.
static bool packed(Title *t) {
    static char b[1024]; PakEntry *m = pak_find(t, "/meta/meta.xml"), *c = pak_find(t, "/code/cos.xml"); u32 cn = 0; static char cos[2048]; const char *why = "no program in it";
    if (c) { cn = c->size < sizeof cos - 1 ? c->size : sizeof cos - 1; if (!disc_read(c, 0, cos, cn)) cn = 0; } cos[cn] = 0;
    for (int i = 0; i < t->nent; i++) {
        const char *p = t->ent[i].path, *x = strrchr(p, '.'); if (strncmp(p, "/code/", 6) || !x || strcasecmp(x, ".rpx")) continue;
        if (!t->rpx || strstr(cos, p + 6)) t->rpx = &t->ent[i];
    }
    if (!m || !t->rpx) { g_disc_why = why; title_close(t); return false; }
    u32 k = 0, n = 0;                                                  // meta.xml, line by line
    for (u32 at = 0; at < m->size || n; ) {
        if (n < sizeof b - 1 && at < m->size) { k = sizeof b - 1 - n; if (k > m->size - at) k = m->size - at; if (!disc_read(m, at, b + n, k)) break; at += k; n += k; }
        b[n] = 0; char *e = strchr(b, '\n'); k = e ? e - b + 1 : n; if (e) *e = 0; meta_line(t, b); memmove(b, b + k, n - k); n -= k;
    }
    const char *s = strrchr(t->path, '/'), *x = strrchr(t->path, '.'); snprintf(t->root, sizeof t->root, "/%.*s", (int)(x - s - 1), s + 1);     // names the folder for saves
    t->wuhb = t->retail = true; return true;
}

// <title>/code/x.rpx with <title>/content and <title>/meta beside it, as dumped.
static void dumped(Title *t) {
    char p[300], l[256]; char *c = strstr(t->path, "/code/"); if (!c) return;
    snprintf(t->root, sizeof t->root, "%.*s", (int)(c - t->path), t->path);
    snprintf(p, sizeof p, "%s/meta/meta.xml", t->root); FILE *f = fopen(p, "r"); if (!f) return;
    t->retail = true;
    while (fgets(l, sizeof l, f)) {
        meta_line(t, l);
    }
    fclose(f);
}
void title_close(Title *t) {
    if (t->disc) { disc_close(); t->disc = false; t->rpx = NULL; t->ent = NULL; t->nent = 0; return; }
    if (t->f) fclose(t->f);
    for (int i = 0; i < t->nent; i++) free(t->ent[i].path);
    free(t->ent);
    t->f = NULL; t->ent = NULL; t->nent = 0;
}

// ---- RPX ---------------------------------------------------------------
typedef struct { u32 name, type, flags, addr, off, size, link, info, align, esize; } Shdr;
typedef struct { u32 name, value, size; u8 info, other; u16 shndx; } Sym;
typedef struct { u32 off, info; s32 add; } Rela;
enum { SHT_RELA = 4, SHT_NOBITS = 8, SHT_SYMTAB = 2,
       SHT_RPL_IMPORTS = 0x80000002, SHT_RPL_FILEINFO = 0x80000004,
       SHF_ALLOC = 2, SHF_EXEC = 4, SHF_DEFLATED = 0x08000000, SHF_TLS = 0x04000000 };
#define STUB_WORDS 6

// Reads one section front to back, inflating on the fly.
typedef struct { Title *t; u32 off, left; bool z; z_stream s; u8 in[8192]; } Stream;

static u32 sec_size(Title *t, const Shdr *s) {
    u32 n = s->size;
    if ((s->flags & SHF_DEFLATED) && s->type != SHT_NOBITS && !rd(t, t->rpx_off + s->off, &n, 4)) return 0;
    return n;
}
static bool st_open(Stream *st, Title *t, const Shdr *s) {
    memset(&st->s, 0, sizeof st->s);
    st->t = t; st->off = t->rpx_off + s->off; st->left = s->size; st->z = s->flags & SHF_DEFLATED;
    if (st->z) { st->off += 4; st->left -= 4; return inflateInit(&st->s) == Z_OK; }
    return true;
}
static u32 st_read(Stream *st, void *p, u32 n) {
    if (!st->z) {
        if (n > st->left) n = st->left;
        if (!rd(st->t, st->off, p, n)) return 0;
        st->off += n; st->left -= n;
        return n;
    }
    st->s.next_out = p; st->s.avail_out = n;
    while (st->s.avail_out) {
        if (!st->s.avail_in) {
            u32 c = st->left < sizeof st->in ? st->left : sizeof st->in;
            if (!c || !rd(st->t, st->off, st->in, c)) break;
            st->off += c; st->left -= c; st->s.next_in = st->in; st->s.avail_in = c;
        }
        int r = inflate(&st->s, Z_NO_FLUSH);
        if (r != Z_OK) break;
    }
    return n - st->s.avail_out;
}
static void st_close(Stream *st) { if (st->z) inflateEnd(&st->s); }

static void *sec_load(Stream *st, Title *t, const Shdr *s, void *dst, u32 *out) {
    u32 n = sec_size(t, s);
    void *p = dst ? dst : malloc(n + 1);
    if (!p || !st_open(st, t, s)) return NULL;
    u32 got = st_read(st, p, n);
    st_close(st);
    if (got != n) { if (!dst) free(p); return NULL; }
    if (!dst) ((u8 *)p)[n] = 0;
    if (out) *out = n;
    return p;
}

static __attribute__((used)) u32 unresolved(const char *name) {
    static const char *seen[64]; static int n;
    for (int i = 0; i < n; i++) if (seen[i] == name) return 0;
    if (n < 64) seen[n++] = name;
    LOG("call to unimplemented import %s (returning 0)", name);
    return 0;
}
extern char unresolved_thunk[];
__asm__(".text\n.globl unresolved_thunk\nunresolved_thunk:\n mr 3,11\n b unresolved\n");

// Retail titles come with up to 20 MB of names. Only those of the imports are needed: they are picked out as the section goes by.
typedef struct { u32 off; char *s; } Name;
static Name *s_nm; static u32 s_nnm, s_preinit;
// Functions of the title that are replaced. Nintendo's face library needs a parts file from console storage, which no game dump
// holds; titles do not expect it to fail. Players get a name and no portrait.
static int ffl_ok(void) { return 1; }
static int ffl_none(void) { return 0; }
static int ffl_info(u16 *o, int src, const void *buf, int i) { static const char n[] = "Player"; memset(o, 0, 64); for (int k = 0; n[k]; k++) o[k] = n[k]; for (int k = 0; k < 10; k++) ((u8 *)o)[44 + k] = src * 16 + i + k + 1; return 0; }
static struct { const char *name; void *fn; u32 off; } s_rep[] = {
    { "InitFFL__8RendererFv", ffl_ok }, { "ShutdownFFL__8RendererFv", ffl_none }, { "FFLGetAdditionalInfo", ffl_info }, { "FFLGetAvailableOfficialDataNum", ffl_none },
    { "CreateMiiIconTexture__8RendererF13FFLDataSourceP12FFLStoreDataiPi", ffl_none },
};
#define NREP (sizeof s_rep / sizeof *s_rep)
static int ncmp(const void *a, const void *b) { u32 x = ((const Name *)a)->off, y = ((const Name *)b)->off; return x < y ? -1 : x > y; }
static const char *nm(u32 off) {
    if (off == s_preinit && off) return "__preinit_user";
    u32 a = 0, b = s_nnm; while (a < b) { u32 m = (a + b) / 2; if (s_nm[m].off < off) a = m + 1; else b = m; } return a < s_nnm && s_nm[a].off == off && s_nm[a].s ? s_nm[a].s : "";
}
static bool names(Stream *st, Title *t, Shdr *sh, int n, Shdr *s) {
    static Sym y[128]; static char b[4096]; static const char key[] = "__preinit_user"; u32 cap = 0, pos = 0, c, k = 0, run = 0; s_nnm = s_preinit = 0; s_nm = NULL;
    if (!st_open(st, t, s)) return false;
    while ((c = st_read(st, y, sizeof y) / sizeof(Sym))) for (u32 i = 0; i < c; i++) if (y[i].shndx && y[i].shndx < n && sh[y[i].shndx].type == SHT_RPL_IMPORTS) {
        if (s_nnm == cap) { Name *p = realloc(s_nm, (cap += 512) * sizeof(Name)); if (!p) return false; s_nm = p; }
        s_nm[s_nnm++] = (Name){ y[i].name, NULL };
    }
    st_close(st); qsort(s_nm, s_nnm, sizeof(Name), ncmp);
    char cur[200]; u32 len = 0, start = 0; if (!st_open(st, t, &sh[s->link])) return false;
    while ((c = st_read(st, b, sizeof b))) { for (u32 i = 0; i < c; i++) {
        if (len < sizeof cur - 1) cur[len] = b[i]; len++;
        if (b[i]) continue;
        cur[sizeof cur - 1] = 0;
        for (u32 r = 0; r < NREP; r++) if (*cur == *s_rep[r].name && !strcmp(cur, s_rep[r].name)) s_rep[r].off = start;
        if (len == sizeof key && !memcmp(cur, key, sizeof key)) s_preinit = start;
        while (k < s_nnm && s_nm[k].off < start + len) { if (!s_nm[k].s) s_nm[k].s = strdup(cur + (s_nm[k].off - start < sizeof cur ? s_nm[k].off - start : 0)); k++; }
        len = 0; start = pos + i + 1;
    } pos += c; }
    st_close(st); return true;
}
typedef struct { u8 *text, *data; } Bases;
static u8 *xlat(const Bases *b, u32 a) {
    if (a >= 0x02000000 && a < 0x10000000) return b->text + (a - 0x02000000);
    if (a >= 0x10000000 && a < 0xC0000000) return b->data + (a - 0x10000000);
    return NULL;
}
static Shdr *read_shdrs(Title *t, u32 *entry, int *n) {
    u8 eh[52];
    if (!rd(t, t->rpx_off, eh, 52) || *(u32 *)eh != 0x7f454c46 || eh[4] != 1 || eh[5] != 2 ||
        *(u16 *)(eh + 18) != 20 || *(u16 *)(eh + 16) != 0xFE01) return NULL;
    *entry = *(u32 *)(eh + 24); *n = *(u16 *)(eh + 48);
    Shdr *sh = malloc(*n * sizeof(Shdr));
    if (sh && !rd(t, t->rpx_off + *(u32 *)(eh + 32), sh, *n * sizeof(Shdr))) { free(sh); return NULL; }
    return sh;
}
static void extents(Title *t, Shdr *sh, int n, u32 *text, u32 *data) {
    u32 te = 0, de = 0, nimp = 0;
    for (int i = 0; i < n; i++) {
        if (sh[i].type == SHT_RPL_IMPORTS) nimp += sec_size(t, &sh[i]) / 8;
        if (!(sh[i].flags & SHF_ALLOC)) continue;
        u32 end = sh[i].addr + sec_size(t, &sh[i]);
        if (sh[i].addr >= 0x02000000 && sh[i].addr < 0x10000000) { if (end - 0x02000000 > te) te = end - 0x02000000; }
        else if (sh[i].addr >= 0x10000000 && sh[i].addr < 0xC0000000) { if (end - 0x10000000 > de) de = end - 0x10000000; }
    }
    *text = ((te + 31) & ~31) + (nimp + 1) * STUB_WORDS * 4;
    *data = de;
}
u32 rpx_image_size(Title *t, u32 *text) {
    u32 e, a, b; int n;
    Shdr *sh = read_shdrs(t, &e, &n);
    if (!sh) return 0;
    extents(t, sh, n, &a, &b);
    free(sh);
    *text = (a + 0xfff) & ~0xfff; return *text + ((b + 0xfff) & ~0xfff);
}

extern Region g_image, g_text; extern u8 *g_tls; extern u32 g_tls_init, g_tls_size;
#include "vm.h"
bool rpx_load(Title *t, Module *m) {
    int n; u32 entry, tsz, dsz, symn = 0;
    Shdr *sh = read_shdrs(t, &entry, &n);
    if (!sh) { LOG("not a Cafe RPX"); return false; }
    Stream *st = malloc(sizeof *st);
    extents(t, sh, n, &tsz, &dsz);
    Bases b = { g_image.base, (u8 *)g_image.base + ((tsz + 0xfff) & ~0xfff) }; if (g_text.size) b = (Bases){ g_text.base, (u8 *)g_text.base + ((tsz + 0xfff) & ~0xfff) };     // it may lie in paged memory
    memset(g_image.base, 0, g_image.size);
    m->stack = 0x10000; m->preinit = 0;

    u32 *val = NULL; char *str = NULL; int symi = -1;      // only the final value of each symbol is kept
    for (int i = 0; i < n; i++) {
        Shdr *s = &sh[i];
        if (s->type == SHT_SYMTAB) {
            symn = sec_size(t, s) / sizeof(Sym); symi = i;
            bool big = sec_size(t, &sh[s->link]) > 1 << 20;
            if (big ? !names(st, t, sh, n, s) : !(str = sec_load(st, t, &sh[s->link], NULL, NULL))) { LOG("no room for the names"); return false; }
            val = symn * 4 < 0x40000 ? malloc(symn * 4) : symn * 4 <= g_tex.size ? g_tex.base : NULL;   // retail tables are huge; no texture lives there yet
        } else if (s->type == SHT_RPL_FILEINFO) {
            u32 fi[24]; rd(t, t->rpx_off + s->off, fi, sizeof fi);
            if (fi[11] > m->stack) m->stack = fi[11];
        } else if (s->flags & SHF_TLS) {               // data first, then the zeros
            u32 e = s->addr + sec_size(t, s); if (!g_tls) g_tls = (u8 *)s->addr; if (s->type == 1) { g_tls_init = sec_size(t, s); sec_load(st, t, s, xlat(&b, s->addr), NULL); } if (e - (u32)g_tls > g_tls_size) g_tls_size = e - (u32)g_tls;
        } else if ((s->flags & SHF_ALLOC) && s->type == 1 && xlat(&b, s->addr)) {
            if (!sec_load(st, t, s, xlat(&b, s->addr), NULL)) { LOG("section %d failed to inflate", i); return false; }
        }
    }
    if (!val) { LOG("no usable symbol table"); return false; }
    if (g_tls) { g_tls = xlat(&b, (u32)g_tls); }

    // Turn every symbol into its final Wii address, binding imports as we go.
    u32 *stub = (u32 *)(b.text + tsz), nres = 0, nmiss = 0, *setsize = NULL, *closefont = NULL;
    static Sym chunk[256]; u32 *rep[NREP] = { 0 }; st_open(st, t, &sh[symi]);
    for (u32 i = 0; i < symn; val[i] = chunk[i & 255].value, i++) {
        if (!(i & 255) && !st_read(st, chunk, sizeof chunk)) return false;
        Sym *y = &chunk[i & 255];
        const char *name = str ? str + y->name : nm(y->name);
        if (y->shndx && y->shndx < n && sh[y->shndx].type == SHT_RPL_IMPORTS) {
            if ((y->info & 15) == 3 || !*name || (y->value & 7) || y->value < sh[y->shndx].addr + 8) { y->value = 0; continue; }
            void *fn = hle_find(name);
            if (!(sh[y->shndx].flags & SHF_EXEC)) {
                if (!fn) LOG("missing data import %s", name);
                y->value = (u32)fn;
                continue;
            }
            u32 target = (u32)fn, tag = 0;
            if (!fn) { target = (u32)unresolved_thunk; tag = (u32)strdup(name); nmiss++; LOG("no HLE for %s", name); }
            stub -= STUB_WORDS;
            stub[0] = 0x3D800000 | target >> 16;        // lis  r12, target@h
            stub[1] = 0x618C0000 | (target & 0xffff);   // ori  r12, r12, target@l
            stub[2] = 0x7D8903A6;                       // mtctr r12
            stub[3] = 0x3D600000 | tag >> 16;           // lis  r11, name@h
            stub[4] = 0x616B0000 | (tag & 0xffff);      // ori  r11, r11, name@l
            stub[5] = 0x4E800420;                       // bctr
            y->value = (u32)stub; nres++;
        } else {
            u8 *p = xlat(&b, y->value);
            if (!strcmp(name, "__preinit_user") && p) m->preinit = (u32)p;
            if (p) y->value = (u32)p;
            if (p && !str && (y->info & 15) == 2) for (u32 r = 0; r < NREP; r++) if (s_rep[r].off && s_rep[r].off == y->name && y->size >= 16) s_rep[r].off = 0, rep[r] = (u32 *)p;
            if (p && !strcmp(name, "TTF_SetFontSizeDPI")) setsize = (u32 *)p;
            if (p && !strcmp(name, "TTF_CloseFont")) closefont = (u32 *)p;
        }
    }

    st_close(st);
    u32 nrel = 0;
    Rela *r = malloc(1024 * sizeof(Rela));
    for (int i = 0; i < n; i++) {
        if (sh[i].type != SHT_RELA || !xlat(&b, sh[sh[i].info].addr)) continue;
        u32 left = sec_size(t, &sh[i]) / sizeof(Rela);
        st_open(st, t, &sh[i]);
        while (left) {
            u32 c = left < 1024 ? left : 1024;
            if (st_read(st, r, c * sizeof(Rela)) != c * sizeof(Rela)) { LOG("bad relocs"); return false; }
            for (u32 k = 0; k < c; k++) {
                u32 type = r[k].info & 255, si = r[k].info >> 8;
                u8 *p = xlat(&b, r[k].off);
                if (!type) continue;
                if (!p || si >= symn) { LOG("bad reloc @%08x", (unsigned)r[k].off); return false; }
                u32 v = val[si] + r[k].add, d = v - (u32)p;
                switch (type) {
                case 1:   *(u32 *)p = v; break;                            // ADDR32
                case 4:   *(u16 *)p = v; break;                            // ADDR16_LO
                case 5:   *(u16 *)p = v >> 16; break;                      // ADDR16_HI
                case 6:   *(u16 *)p = (v + 0x8000) >> 16; break;           // ADDR16_HA
                case 10:  *(u32 *)p = (*(u32 *)p & 0xfc000003) | (d & 0x03fffffc); break;  // REL24
                case 11:  *(u32 *)p = (*(u32 *)p & 0xffff0003) | (d & 0xfffc); break;      // REL14
                case 68:  *(u32 *)p = 1; break;                            // DTPMOD32: the only module
                case 78:  *(u32 *)p = v; break;                            // DTPREL32
                case 251: *(u16 *)p = (d + 0x8000) >> 16; break;           // GHS_REL16_HA
                case 252: *(u16 *)p = d >> 16; break;                      // GHS_REL16_HI
                case 253: *(u16 *)p = d; break;                            // GHS_REL16_LO (addend is pre-biased by 2)
                default:  LOG("unsupported reloc type %u", (unsigned)type); return false;
                }
                nrel++;
            }
            left -= c;
        }
        st_close(st);
    }
    // libgcc's __eabi() repoints r13/r2 at the title's own small-data areas. RPX
    // code never uses them, but libogc addresses its globals (also from
    // interrupts) through r13, so those two loads must not happen.
    u32 neabi = 0;
    for (int i = 0; i < n; i++) if ((sh[i].flags & SHF_EXEC) && sh[i].type == 1) {
        u32 *w = (u32 *)xlat(&b, sh[i].addr), c = sec_size(t, &sh[i]) / 4;
        for (u32 k = 0; w && k + 8 < c; k++) if (w[k] == 0x81AB0004)                 // lwz r13,4(r11)
            for (u32 j = k + 1; j < k + 8; j++) if (w[j] == 0x804B0010) { w[k] = w[j] = 0x60000000; neabi++; break; }   // lwz r2,16(r11)
    }
    for (u32 r = 0; r < NREP; r++) if (rep[r]) { u32 *w = rep[r], f = (u32)s_rep[r].fn; w[0] = 0x3D800000 | f >> 16; w[1] = 0x618C0000 | (f & 0xffff); w[2] = 0x7D8903A6; w[3] = 0x4E800420; LOG("replaced %s", s_rep[r].name); }
    LOG("%u small-data setups neutralised", (unsigned)neabi);
    for (int i = 0; i < n; i++) if ((sh[i].flags & SHF_EXEC) && sh[i].type == 1) { u32 *w = (u32 *)xlat(&b, sh[i].addr); if (w && szs_hook(w, sec_size(t, &sh[i]) / 4)) LOG("replaced the SZS decoder"); }
    // New Super Mario Bros. U draws the player's Mii from Nintendo's face parts file
    // in console storage, which no game dump holds. Without it there is no model, and
    // the menu uses model 0 unchecked: leave an icon without a model out.
    if (g_title.retail) for (int i = 0; i < n; i++) if ((sh[i].flags & SHF_EXEC) && sh[i].type == 1) {
        u32 *w = (u32 *)xlat(&b, sh[i].addr), c = sec_size(t, &sh[i]) / 4, got = 0;
        for (u32 k = 0; w && k + 8 < c; k++) if ((w[k] & 0xffe0ffff) == 0x80A00CA4)          // lwz r5,3236(rX)
            for (u32 j = k + 1; j < k + 8; j++) if ((w[j] & 0xfc000003) == 0x48000001) {
                s32 o = (s32)(w[j] << 6) >> 6 & ~3; extern u32 mii_draw; extern char mii_guard[]; u32 to = (u32)&w[j] + o; if (got && to != mii_draw) break;
                if (!got) { stub -= STUB_WORDS; stub[0] = 0x3D800000 | (u32)mii_guard >> 16; stub[1] = 0x618C0000 | ((u32)mii_guard & 0xffff); stub[2] = 0x7D8903A6; stub[3] = 0x4E800420; }
                mii_draw = to; w[j] = 18u << 26 | (((u32)stub - (u32)&w[j]) & 0x3fffffc) | 1; got++; break; }
        if (got) LOG("%u Mii icon draws guarded", (unsigned)got);
    }
    free(r); if (val != g_tex.base) free(val); free(str); free(s_nm); s_nm = NULL; s_nnm = 0; free(sh); free(st);
    DCFlushRange(g_image.base, g_image.size);
    ICInvalidateRange(g_image.base, g_image.size);
#ifdef BADTEST                    // the register goes wrong as it did on a real Wii
    if (g_text.size > 0x10ebc80) { u32 *t = (u32 *)((u8 *)g_text.base + 0x10ebc7c); LOG("BADTEST %08x", (unsigned)*t); if (*t == 0x7e8cba14) *t = 0x3e80157e; }
#endif
    if (g_text.size) vm_code(g_text.base, (tsz + 0xfff) & ~0xfff);
    opt_patch(setsize, closefont);
    m->entry = (u32)xlat(&b, entry);
    LOG("%s: text %p data %p, %u relocs, %u imports (%u missing), entry %08x", t->title, b.text, b.data,
        (unsigned)nrel, (unsigned)nres, (unsigned)nmiss, (unsigned)m->entry);
    return true;
}
u32 mii_draw;
asm(".globl mii_guard\nmii_guard: cmpwi 5,0\nbeqlr\nlis 12,mii_draw@ha\nlwz 12,mii_draw@l(12)\nmtctr 12\nbctr");

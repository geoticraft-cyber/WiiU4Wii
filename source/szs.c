// Nintendo's SZS files (Yaz0) are unpacked by the title itself, piece by piece, by a routine that loads and stores its whole
// state for every byte. It is in many titles; the loader knows it by its code and puts this one in its place.
#include <string.h>
#include "cafe.h"
typedef struct { u8 *d; s32 left, most; u8 mask, flags, hi, pad; s32 step; u16 dist; u8 head; } Szs;      // the title's own record of it

static const u8 *header(Szs *z, const u8 *s, s32 *n) {                        // 16 bytes: "Yaz0", the size, 8 of nothing
    while (z->head && *n > 0) {
        u32 i = --z->head; u8 c = *s;
        if ((i == 15 && c != 'Y') || (i == 14 && c != 'a') || (i == 13 && c != 'z') || (i == 12 && c != '0')) return NULL;
        if (i >= 8 && i < 12) z->left |= c << (i * 8 - 64);
        s++; --*n;
    }
    if (!z->head && z->most > 0 && z->most < z->left) z->left = z->most;
    return s;
}
static inline u8 *copy(u8 *d, u32 dist, u32 n) {
    const u8 *s = d - dist;
    if (dist >= 4) { for (; n >= 4; n -= 4, d += 4, s += 4) *(u32 *)d = *(const u32 *)s; }
    else if (dist == 1 && n >= 8) { u32 v = *s * 0x01010101u; for (; n >= 4; n -= 4, d += 4) *(u32 *)d = v; s = d - 1; }
    while (n--) *d++ = *s++;
    return d;
}
// Returns what is still to come, or below 0 for an error.
s32 szs_part(Szs *z, const u8 *s, s32 n) {
    if (z->head) { s = header(z, s, &n); if (!s) return -1; if (!n) return z->head ? -1 : z->left; }
    if (z->left <= 0) return z->left < 0 ? z->left : z->most || (u32)n <= 32 ? 0 : -1;
    u8 *d = z->d; s32 left = z->left; u32 mask = z->mask, flags = z->flags; s32 step = z->step; const u8 *e = s + n; u32 len;
    while (left > 0 && s < e) {
        if (step == 2) { len = *s++ + 18; goto run; }
        if (step == 1) { u32 v = z->hi << 8 | *s++; z->dist = (v & 0xfff) + 1; len = v >> 12; if (!len) { step = 2; continue; } len += 2; goto run; }
        if (!mask) { flags = *s++; mask = 0x80; if (s == e) break; }
        // The usual case: all that one flag byte can ask for (8 times 3 bytes, 8 times 273) is there and has room.
        if (e - s >= 24 && left >= 8 * 273) {
            u8 *d0 = d;
            do {
                if (flags & mask) *d++ = *s++;
                else { u32 v = s[0] << 8 | s[1]; s += 2; len = v >> 12; if (len) len += 2; else len = *s++ + 18; d = copy(d, (v & 0xfff) + 1, len); }
            } while (mask >>= 1);
            left -= d - d0; continue;
        }
        if (flags & mask) { *d++ = *s++; left--; } else { z->hi = *s++; step = 1; }
        mask >>= 1; continue;
    run:
        if (len > (u32)left) { if (!z->most) { z->d = d; z->left = left; z->mask = mask; z->flags = flags; z->step = step; return -2; } len = left & 0xffff; }
        d = copy(d, z->dist, len); left -= len; step = 0;
    }
    z->d = d; z->left = left; z->mask = mask; z->flags = flags; z->step = step;
    return left || z->most || e - s <= 32 ? left : -1;
}
// Finds the routine in a title's code: by its header check and the inner loop.
bool szs_hook(u32 *w, u32 n) {
    static const u32 A[] = { 0x9421ffe0, 0xbf410008, 0x7c0802a6, 0x90010024, 0x7c7e1b78, 0x7cbf2b78, 0x88be0016, 0x2c050000, 0x7c862378 };
    for (u32 i = 0; i + 180 < n; i++) if (w[i] == A[0] && w[i + 1] == A[1] && !memcmp(w + i, A, sizeof A) && w[i + 32] == 0x815e0010 && w[i + 34] == 0x40820078) {
        u32 f = (u32)szs_part; w[i] = 0x3d800000 | f >> 16; w[i + 1] = 0x618c0000 | (f & 0xffff); w[i + 2] = 0x7d8903a6; w[i + 3] = 0x4e800420; return true; }
    return false;
}

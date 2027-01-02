// Wii U test title: asks for the console's four fonts and writes a line with each.
// Needs stb_truetype.h (public domain, github.com/nothings/stb) in this folder.
#include <coreinit/screen.h>
#include <coreinit/debug.h>
#include <coreinit/memdefaultheap.h>
#include <whb/proc.h>
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#define STB_TRUETYPE_IMPLEMENTATION
#include "stb_truetype.h"
BOOL OSGetSharedData(unsigned type, unsigned flags, void **data, unsigned *size);
int main(void) {
    static const char *N[] = { "Chinese", "Korean", "Standard", "Taiwanese" }; static stbtt_fontinfo f[4]; int ok[4]; unsigned n[4]; void *p[4];
    WHBProcInit(); OSScreenInit(); unsigned n0 = OSScreenGetBufferSizeEx(SCREEN_TV), n1 = OSScreenGetBufferSizeEx(SCREEN_DRC);
    char *buf = MEMAllocFromDefaultHeapEx(n0 + n1, 256); OSScreenSetBufferEx(SCREEN_TV, buf); OSScreenSetBufferEx(SCREEN_DRC, buf + n0); OSScreenEnableEx(SCREEN_TV, 1); OSScreenEnableEx(SCREEN_DRC, 1);
    for (int i = 0; i < 4; i++) { p[i] = 0; n[i] = 0; ok[i] = OSGetSharedData(i, 0, &p[i], &n[i]) && p[i] && stbtt_InitFont(&f[i], p[i], stbtt_GetFontOffsetForIndex(p[i], 0)); OSReport("FONT %s: %u bytes: %s\n", N[i], n[i], ok[i] ? "PASS" : "FAIL"); }
    while (WHBProcIsRunning()) {
        for (int s = 0; s < 2; s++) { OSScreenClearBufferEx(s, 0x10203000);
            for (int i = 0; i < 4; i++) { if (!ok[i]) continue; char l[64]; snprintf(l, sizeof l, "%s font: H\xe4lth & Safety 123", N[i]); float k = stbtt_ScaleForPixelHeight(&f[i], 48), x = 40;
                for (char *c = l; *c; c++) { int w, h, ox, oy, adv, lsb; unsigned char *b = stbtt_GetCodepointBitmap(&f[i], k, k, (unsigned char)*c, &w, &h, &ox, &oy); stbtt_GetCodepointHMetrics(&f[i], (unsigned char)*c, &adv, &lsb);
                    for (int y = 0; y < h; y++) for (int q = 0; q < w; q++) if (b[y * w + q] > 40) { unsigned v = b[y * w + q]; OSScreenPutPixelEx(s, (int)x + ox + q, 100 + i * 80 + oy + y, v << 24 | v << 16 | v << 8 | 255); }
                    stbtt_FreeBitmap(b, 0); x += adv * k; } }
            OSScreenFlipBuffersEx(s); }
    }
    OSScreenShutdown(); WHBProcShutdown(); return 0;
}

// sndcore2 (AX): 48 kHz software voice mixer feeding the Wii's AI DMA.
#include "cafe.h"
#include <sndcore2/core.h>
#include <sndcore2/voice.h>
#include <sndcore2/device.h>
#include <ogc/audio.h>
#include <ogc/cache.h>

#define FRAME 144               // 3 ms at 48 kHz
#define FPB   4                 // AX frames per DMA buffer
#define NBUF  3
#define NV    96
typedef struct { AXVoice v; bool used; u32 step, frac, loops; u16 vl, vr; } V;
static V s_v[NV];
static AXFrameCallback s_cb[4];
static bool s_init, s_run;
static s16 s_buf[NBUF][FRAME * FPB * 2] ATTRIBUTE_ALIGN(32);
static volatile u32 s_play, s_fill;
static KThrQueue s_q;

static void mix(V *v, s32 *out) {
    AXVoiceOffsets *o = &v->v.offsets;
    u32 vol = v->v.volume, l = (vol * v->vl) >> 15, r = (vol * v->vr) >> 15;    // 0x8000 = unity
    u32 pos = o->currentOffset, frac = v->frac, step = v->step;
    const s16 *p16 = o->data; const s8 *p8 = o->data;
    if (!o->data) return;
    if (o->dataType == AX_VOICE_FORMAT_ADPCM) {                // silent, but a sound that plays once has to end: titles wait for it. 2 of 16 nibbles are a header.
        if (o->loopingEnabled) return;
        frac += step * FRAME; u32 n = frac >> 16; n += ((pos & 15) - 2 + n) / 14 * 2;
        if (pos > o->endOffset || o->endOffset - pos <= n) { o->currentOffset = o->endOffset; v->v.state = AX_VOICE_STATE_STOPPED; v->frac = 0; }
        else { o->currentOffset = pos + n; v->frac = frac & 0xffff; }
        return;
    }
    for (int i = 0; i < FRAME; i++) {
        u32 nx = pos != o->endOffset ? pos + 1 : o->loopingEnabled ? o->loopOffset : pos;
        s32 a, b;
        if (o->dataType == AX_VOICE_FORMAT_LPCM8) { a = p8[pos] << 8; b = p8[nx] << 8; } else { a = p16[pos]; b = p16[nx]; }
        s32 s = a + (((b - a) * (s32)(frac >> 2)) >> 14);
        out[i * 2] += (s * (s32)l) >> 15; out[i * 2 + 1] += (s * (s32)r) >> 15;
        frac += step;
        // Like the DSP, loop when the end sample itself is stepped over. Titles
        // chain ring buffers by pointing the loop beyond the current end, so
        // merely being past endOffset must not trigger a jump.
        for (u32 k = frac >> 16; k; k--) {
            if (pos != o->endOffset) { pos++; continue; }
            if (!o->loopingEnabled) { v->v.state = AX_VOICE_STATE_STOPPED; v->frac = 0; return; }
            pos = o->loopOffset; v->loops++;
        }
        frac &= 0xffff;
    }
    o->currentOffset = pos; v->frac = frac;
}
static void dma_done(void) {                                // IRQ: queue the next buffer
    s_play++;
    AUDIO_InitDMA((u32)s_buf[(s_play + 1) % NBUF], sizeof s_buf[0]);
    KThrQueueUnblockAllByValue(&s_q, 1);
}
static void ax_main(void) {
    static s32 acc[FRAME * 2];
    AUDIO_Init(NULL); AUDIO_SetDSPSampleRate(AI_SAMPLERATE_48KHZ);
    AUDIO_RegisterDMACallback(dma_done);
    s_play = 0; s_fill = 2;                                  // 0 playing, 1 queued, fill 2 next
    AUDIO_InitDMA((u32)s_buf[0], sizeof s_buf[0]); AUDIO_StartDMA();
    for (;;) {
        PPCIrqState st = PPCIrqLockByMsr();
        while ((s32)(s_fill - s_play) >= NBUF) KThrQueueBlock(&s_q, 1);
        if ((s32)(s_fill - s_play) < 1) s_fill = s_play + 1; // underrun: resync
        PPCIrqUnlockByMsr(st);
        s16 *dst = s_buf[s_fill % NBUF];
        for (int f = 0; f < FPB; f++, dst += FRAME * 2) {
            if (s_run) for (int i = 0; i < 4; i++) if (s_cb[i]) s_cb[i]();
            memset(acc, 0, sizeof acc);
            if (s_run) for (int i = 0; i < NV; i++) if (s_v[i].used && s_v[i].v.state == AX_VOICE_STATE_PLAYING) mix(&s_v[i], acc);
            for (int i = 0; i < FRAME * 2; i++) { s32 s = acc[i]; dst[i] = s > 32767 ? 32767 : s < -32768 ? -32768 : s; }
        }
        DCFlushRange(s_buf[s_fill % NBUF], sizeof s_buf[0]);
        s_fill++;
    }
}

#ifdef THREADS
void ax_say(void) { SYS_Report("THRA play %u fill %u\n", (unsigned)s_play, (unsigned)s_fill); }
#endif
static void AXInitWithParams_(AXInitParams *p) {
    s_run = true;
    if (!s_init) { s_init = true; sched_host_thread(ax_main, 0x20, "AX"); }
}
static void AXInit_(void) { AXInitWithParams_(NULL); }
static void AXQuit_(void) { s_run = false; memset(s_v, 0, sizeof s_v); memset(s_cb, 0, sizeof s_cb); }
static BOOL AXIsInit_(void) { return s_run; }
static uint32_t AXGetInputSamplesPerFrame_(void) { return FRAME; }
static uint32_t AXGetInputSamplesPerSec_(void) { return 48000; }
static AXResult AXRegisterAppFrameCallback_(AXFrameCallback cb) { for (int i = 0; i < 4; i++) if (!s_cb[i]) { s_cb[i] = cb; return 0; } return -1; }
// The title gets the function that was there before, and may call it from its own.
static AXFrameCallback AXRegisterFrameCallback_(AXFrameCallback cb) { static AXFrameCallback o; AXFrameCallback was = o; for (int i = 0; i < 4; i++) if (o && s_cb[i] == o) s_cb[i] = NULL; if ((o = cb)) AXRegisterAppFrameCallback_(cb); return was; }
static AXResult AXDeregisterAppFrameCallback_(AXFrameCallback cb) { for (int i = 0; i < 4; i++) if (s_cb[i] == cb) s_cb[i] = NULL; return 0; }
static AXVoice *AXAcquireVoice_(uint32_t prio, AXVoiceCallbackFn cb, void *ctx) {
    for (int i = 0; i < NV; i++) if (!s_v[i].used) {
        V *v = &s_v[i]; memset(v, 0, sizeof *v);
        v->v.index = i; v->v.priority = prio; v->v.callback = cb; v->v.userContext = ctx; v->step = 0x10000; v->used = true;
        return &v->v;
    }
    return NULL;
}
#define VV(v) ((V *)(v))
static void AXFreeVoice_(AXVoice *v) { if (v) VV(v)->used = false; }
static int32_t AXVoiceBegin_(AXVoice *v) { return 0; }
static int32_t AXVoiceEnd_(AXVoice *v) { return 0; }
static uint32_t AXGetVoiceLoopCount_(AXVoice *v) { return VV(v)->loops; }
static void AXGetVoiceOffsets_(AXVoice *v, AXVoiceOffsets *o) { *o = v->offsets; }
static void AXSetVoiceOffsets_(AXVoice *v, AXVoiceOffsets *o) { PPCIrqState s = PPCIrqLockByMsr(); v->offsets = *o; VV(v)->frac = 0; PPCIrqUnlockByMsr(s); }
static void AXSetVoiceCurrentOffset_(AXVoice *v, uint32_t o) { v->offsets.currentOffset = o; }
static void AXSetVoiceEndOffset_(AXVoice *v, uint32_t o) { v->offsets.endOffset = o; }
static void AXSetVoiceLoopOffset_(AXVoice *v, uint32_t o) { v->offsets.loopOffset = o; }
static void AXSetVoiceLoop_(AXVoice *v, AXVoiceLoop l) { v->offsets.loopingEnabled = l; }
static void AXSetVoiceState_(AXVoice *v, AXVoiceState s) { v->state = s; }
static BOOL AXIsVoiceRunning_(AXVoice *v) { return v->state == AX_VOICE_STATE_PLAYING; }
static void AXSetVoiceType_(AXVoice *v, AXVoiceType t) {}
static void AXSetVoiceSrcType_(AXVoice *v, AXVoiceSrcType t) {}
static AXVoiceSrcRatioResult AXSetVoiceSrcRatio_(AXVoice *v, float r) { if (r < 0) return -1; VV(v)->step = (u32)(r * 65536.0f); return 0; }
static void AXSetVoiceVe_(AXVoice *v, AXVoiceVeData *d) { v->volume = d->volume; }
static AXResult AXSetVoiceDeviceMix_(AXVoice *v, AXDeviceType t, uint32_t id, AXVoiceDeviceMixData *m) {
    if (t == AX_DEVICE_TYPE_TV) { VV(v)->vl = m[0].bus[0].volume; VV(v)->vr = m[1].bus[0].volume; }
    return 0;
}
// The older names and forms. An offset "Ex" counts from an address that comes with it.
static s32 from(AXVoice *v, const void *base) { s32 d = (u32)v->offsets.data - (u32)base; return v->offsets.dataType == AX_VOICE_FORMAT_LPCM16 ? d / 2 : v->offsets.dataType == AX_VOICE_FORMAT_ADPCM ? d * 2 : d; }
static u32 AXGetVoiceCurrentOffsetEx_(AXVoice *v, const void *base) { return v->offsets.currentOffset + from(v, base); }
static void AXSetVoiceEndOffsetEx_(AXVoice *v, u32 o, const void *base) { v->offsets.endOffset = o - from(v, base); }
static void AXSetVoiceLoopOffsetEx_(AXVoice *v, u32 o, const void *base) { v->offsets.loopOffset = o - from(v, base); }
static void AXSetVoiceSrc_(AXVoice *v, const u16 *s) { PPCIrqState i = PPCIrqLockByMsr(); VV(v)->step = (u32)s[0] << 16 | s[1]; VV(v)->frac = s[2]; PPCIrqUnlockByMsr(i); }
static void AXSetVoicePriority_(AXVoice *v, u32 p) { v->priority = p; }
static int lpf(u32 f, u16 *a, u16 *b) { *a = 0x7fff; *b = 0; return 0; }
static int decode(const void *s, s16 *d, int n, void *c) { if (n > 0) memset(d, 0, n * 2); return 0; }        // no ADPCM sound yet
static int out2(u32 a, u32 *o) { if (o) *o = 0; return 0; }
static int zero(void) { return 0; }
static int one(void) { return 1; }
#define U(n) { #n, (void *)n##_ }
#define R(n, f) { #n, (void *)(f) }
const HleSym sym_ax[] = {
    U(AXInit), U(AXInitWithParams), U(AXQuit), U(AXIsInit), U(AXGetInputSamplesPerFrame), U(AXGetInputSamplesPerSec), U(AXRegisterAppFrameCallback), U(AXRegisterFrameCallback),
    U(AXDeregisterAppFrameCallback), U(AXAcquireVoice), U(AXFreeVoice), U(AXVoiceBegin), U(AXVoiceEnd), U(AXGetVoiceLoopCount), U(AXGetVoiceOffsets),
    U(AXSetVoiceOffsets), U(AXSetVoiceCurrentOffset), U(AXSetVoiceEndOffset), U(AXSetVoiceLoopOffset), U(AXSetVoiceLoop), U(AXSetVoiceState),
    U(AXIsVoiceRunning), U(AXSetVoiceType), U(AXSetVoiceSrcType), U(AXSetVoiceSrcRatio), U(AXSetVoiceVe), U(AXSetVoiceDeviceMix),
    R(AXAcquireVoiceEx, AXAcquireVoice_), R(AXRegisterCallback, AXRegisterFrameCallback_), R(AXCheckVoiceOffsets, one), R(AXComputeLpfCoefs, lpf), R(AXDecodeAdpcmData, decode), R(AXGetDeviceFinalMixCallback, out2), R(AXGetDeviceMode, out2),
    U(AXGetVoiceCurrentOffsetEx), U(AXSetVoiceEndOffsetEx), U(AXSetVoiceLoopOffsetEx), U(AXSetVoiceSrc), U(AXSetVoicePriority),
    R(AXGetSwapProfile, zero), R(AXInitProfile, zero), R(AXRegisterAuxCallback, zero), R(AXRegisterDRCCallback, zero), R(AXRmtAdvancePtr, zero), R(AXRmtGetSamples, zero), R(AXRmtGetSamplesLeft, zero), R(AXSetAuxReturnVolume, zero), R(AXSetDRCVSMode, zero), R(AXSetMode, zero), R(AXSetVoiceAdpcm, zero), R(AXSetVoiceBiquad, zero), R(AXSetVoiceBiquadCoefs, zero), R(AXSetVoiceLpf, zero), R(AXSetVoiceLpfCoefs, zero), R(AXSetVoiceMix, zero), R(AXSetVoiceMixerSelect, zero), R(AXSetVoiceRmtIIR, zero), R(AXSetVoiceRmtIIRCoefs, zero), R(AXSetVoiceRmtOn, zero), R(AXUserIsProtected, zero), R(MIXSetInput, zero),
    { NULL, NULL }
};

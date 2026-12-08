/* DirectSound -> SDL3 audio. The game mixes everything itself into the primary buffer (DSSCL_WRITEPRIMARY), so the
 * primary buffer is a guest-memory ring that an SDL audio callback drains, advancing the play cursor like real hardware.
 * Secondary buffers are kept as memory only (not mixed) until something uses them. */
#define _GNU_SOURCE
#include "com.h"
#include <SDL3/SDL.h>

struct dsb { u32 data, bytes, flags; int primary, playing, looping; u32 fmt_rate, fmt_ch, fmt_bits, fmt_align; volatile u32 play; };
static struct dsb *prim;
static SDL_AudioStream *stream;
static int audio_off;

static void SDLCALL feed(void *ud, SDL_AudioStream *s, int additional, int total) {
    (void)ud; (void)total;
    struct dsb *b = prim; if (!b || additional <= 0) return;
    static u8 *tmp; static int tmpn; if (additional > tmpn) tmp = realloc(tmp, tmpn = additional);
    if (!b->playing || !b->bytes) { memset(tmp, b->fmt_bits == 8 ? 0x80 : 0, additional); SDL_PutAudioStreamData(s, tmp, additional); return; }
    u32 p = b->play;
    for (int done = 0; done < additional;) {
        u32 n = b->bytes - p; if (n > (u32)(additional - done)) n = additional - done;
        memcpy(tmp + done, G + b->data + p, n); done += n; p += n; if (p >= b->bytes) p = 0;
    }
    __atomic_store_n(&b->play, p, __ATOMIC_RELEASE);
    SDL_PutAudioStreamData(s, tmp, additional);
    static FILE *wav; static int wav_init;
    if (!wav_init) { wav_init = 1; const char *f = getenv("VIPER_WAV"); if (f) wav = fopen(f, "wb"); }
    if (wav) fwrite(tmp, 1, additional, wav);
}

static void open_audio(struct dsb *b) {
    if (stream || audio_off) return;
    if (getenv("VIPER_NOSOUND")) { audio_off = 1; return; }
    SDL_SetHint(SDL_HINT_AUDIO_DEVICE_SAMPLE_FRAMES, "512");
    if (!SDL_InitSubSystem(SDL_INIT_AUDIO)) { fprintf(stderr, "[audio] SDL audio init failed: %s\n", SDL_GetError()); audio_off = 1; return; }
    SDL_AudioSpec spec = { b->fmt_bits == 8 ? SDL_AUDIO_U8 : SDL_AUDIO_S16LE, (int)b->fmt_ch, (int)b->fmt_rate };
    stream = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, feed, NULL);
    if (!stream) { fprintf(stderr, "[audio] open failed: %s\n", SDL_GetError()); audio_off = 1; return; }
    SDL_ResumeAudioStreamDevice(stream);
    fprintf(stderr, "[audio] %u Hz, %u ch, %u bit, primary ring %u bytes (driver %s)\n", b->fmt_rate, b->fmt_ch, b->fmt_bits, b->bytes, SDL_GetCurrentAudioDriver());
}

static void set_format(struct dsb *b, u32 wfx) {             /* WAVEFORMATEX: tag ch rate avgbytes align bits */
    b->fmt_ch = R16(wfx + 2); b->fmt_rate = R32(wfx + 4); b->fmt_align = R16(wfx + 12); b->fmt_bits = R16(wfx + 14);
    if (!b->fmt_align) b->fmt_align = b->fmt_ch * b->fmt_bits / 8;
}

COM(IDirectSound, SetCooperativeLevel) { return 0; }
COM(IDirectSound, GetCaps) { u32 sz = R32(A(1)); memset(GS(A(1) + 4), 0, sz - 4); W32(A(1) + 4, 0x2 | 0x4 | 0x8 | 0x10 | 0x20 | 0x40); return 0; }
COM(IDirectSound, CreateSoundBuffer) {          /* (DSBUFFERDESC*, IDirectSoundBuffer**, outer): dwSize, dwFlags, dwBufferBytes, dwReserved, lpwfxFormat */
    u32 d = A(1); struct dsb *b = calloc(1, sizeof *b); b->flags = R32(d + 4); b->bytes = R32(d + 8);
    b->fmt_rate = 22050; b->fmt_ch = 2; b->fmt_bits = 8; b->fmt_align = 2;              /* DirectSound's default primary format */
    if (b->flags & 1) b->primary = 1;
    if (R32(d + 16)) set_format(b, R32(d + 16));
    if (b->bytes) b->data = gh_alloc(b->bytes, 1);
    if (b->primary) prim = b;
    if (trace_imports) fprintf(stderr, "[ds] CreateSoundBuffer flags=%x bytes=%u\n", b->flags, b->bytes);
    struct comobj *o2 = com_new(K_DSB, "SoundBuffer", b); W32(A(2), com_make(o2, "IDirectSoundBuffer")); return 0;
}
COM(IDirectSound, DuplicateSoundBuffer) {
    struct dsb *s = com_obj(A(1))->priv, *b = calloc(1, sizeof *b); *b = *s; b->primary = 0; b->playing = 0; b->play = 0;
    b->data = gh_alloc(s->bytes, 0); memcpy(G + b->data, G + s->data, s->bytes);
    struct comobj *o2 = com_new(K_DSB, "SoundBuffer", b); W32(A(2), com_make(o2, "IDirectSoundBuffer")); return 0;
}
COM(IDirectSoundBuffer, SetFormat) {
    struct dsb *b = o->priv; set_format(b, A(1));
    if (b->primary && !b->bytes) {                 /* size the primary ring at ~1/4 s, block aligned */
        u32 n = b->fmt_rate * b->fmt_align / 4; n -= n % (b->fmt_align * 64); if (!n) n = 4096;
        b->bytes = n; b->data = gh_alloc(n, 1);
        memset(G + b->data, b->fmt_bits == 8 ? 0x80 : 0, n);
    }
    return 0;
}
COM(IDirectSoundBuffer, GetFormat) {               /* (WAVEFORMATEX*, size, *written) */
    struct dsb *b = o->priv; u32 p = A(1);
    if (p && A(2) >= 16) { W16(p, 1); W16(p + 2, b->fmt_ch); W32(p + 4, b->fmt_rate); W32(p + 8, b->fmt_rate * b->fmt_align); W16(p + 12, b->fmt_align); W16(p + 14, b->fmt_bits); if (A(2) >= 18) W16(p + 16, 0); }
    if (A(3)) W32(A(3), 18); return 0;
}
COM(IDirectSoundBuffer, Lock) {                 /* (off, bytes, p1*, n1*, p2*, n2*, flags): flags 1 = FROMWRITECURSOR, 2 = ENTIREBUFFER */
    struct dsb *b = o->priv; u32 off = A(1), n = A(2);
    if (!b->bytes) { W32(A(3), 0); W32(A(4), 0); if (A(5)) W32(A(5), 0); if (A(6)) W32(A(6), 0); return 0x88780032u; }
    if (A(7) & 2) { off = 0; n = b->bytes; }
    if (A(7) & 1) off = b->play;
    off %= b->bytes; if (n > b->bytes) n = b->bytes;
    u32 n1 = off + n > b->bytes ? b->bytes - off : n;
    W32(A(3), b->data + off); W32(A(4), n1);
    if (A(5)) W32(A(5), n1 < n ? b->data : 0);
    if (A(6)) W32(A(6), n - n1);
    return 0;
}
COM(IDirectSoundBuffer, Unlock) { return 0; }
COM(IDirectSoundBuffer, Play) {                    /* (reserved, priority, flags: 1 = LOOPING) */
    struct dsb *b = o->priv; b->looping = A(3) & 1;
    if (b->primary) { open_audio(b); if (stream) { SDL_LockAudioStream(stream); b->playing = 1; SDL_UnlockAudioStream(stream); } else b->playing = 1; }
    else b->playing = 1;
    return 0;
}
COM(IDirectSoundBuffer, Stop) { struct dsb *b = o->priv; b->playing = 0; return 0; }
COM(IDirectSoundBuffer, GetStatus) { struct dsb *b = o->priv; W32(A(1), b->playing ? (1 | (b->primary || b->looping ? 4 : 0)) : 0); return 0; }
COM(IDirectSoundBuffer, GetCurrentPosition) {      /* (*play, *write): write cursor a little ahead of play, like hardware */
    struct dsb *b = o->priv; u32 p = __atomic_load_n(&b->play, __ATOMIC_ACQUIRE);
    if (!stream && b->playing && b->bytes) {      /* no audio device: advance by wall clock so the game's mixer keeps running */
        static u64 t0; u64 t = SDL_GetTicksNS(); if (!t0) t0 = t;
        p = (u32)(((t - t0) / 1000 * (u64)b->fmt_rate / 1000000) * b->fmt_align % b->bytes); b->play = p;
    }
    u32 lead = b->fmt_rate / 100 * b->fmt_align;   /* 10 ms */
    if (A(1)) W32(A(1), p);
    if (A(2)) W32(A(2), b->bytes ? (p + lead) % b->bytes : 0);
    return 0;
}
COM(IDirectSoundBuffer, SetCurrentPosition) { struct dsb *b = o->priv; if (b->bytes) b->play = A(1) % b->bytes; return 0; }
COM(IDirectSoundBuffer, GetCaps) {                 /* DSBCAPS: size, flags, bufferbytes, ... */
    u32 sz = R32(A(1)); struct dsb *b = o->priv; memset(GS(A(1) + 4), 0, sz - 4);
    W32(A(1) + 4, b->flags | 0x100 /*LOCHARDWARE*/); W32(A(1) + 8, b->bytes); return 0;
}

/* AIR (爆笑出擊) sound: forked from pevil/runtime/sound.c
 * (PEVIL Phase 3; Creative ADPCM decode Phase 5), so OPL2/SB/
 * DMA/IRQ, ADPCM, DC blocker and audio pacing carry over.
 * Phase 5 divergence: the OPL rhythm section now keys the real
 * channel 6-8 operators (TL/envelope/MULT/F-number) with shaped
 * noise instead of PEVIL's fixed-level white-noise drums, which
 * were the 破音 Chang heard in AIR's RIX songs (see the rhythm
 * notes at noise_lp_fast and work/phase5_audio/AUDIO_FIX.md).
 * PEVIL still has the old drums; port this back if it crackles.
 *
 * Why this exists: with the Phase 2 logging stub, every sound-capable
 * PEVIL module ran its SOUNDER init, failed both
 * hardware probes and stayed silent:
 *   - AdLib probe: OPL reg 04h=60h, 04h=80h, reg 02h=FFh, reg 04h=21h,
 *     then ~7,985 status reads of port 388h expecting timer-1 overflow
 *     (0C0h); the stub always returned 00h, so detection timed out,
 *     all OPL registers were cleared (181 writes/module) and no key-on
 *     (B0h-B8h bit 5) was ever written.
 *   - Sound Blaster probe: DSP speaker-off (D3h), reset via 226h, then
 *     16 polls of 22Eh/22Ah expecting 0AAh; the stub returned 0FFh.
 *     Six attempts per module, then silence.  No DMA port (000h-00Fh,
 *     081h-083h) was ever touched in that state.
 * Correct timer-status and DSP-reset behaviour therefore decides
 * whether the game enables music/SFX at all; both are implemented here
 * together with the synthesis/playback behind them.
 *
 * OPL2 note: the ymfm copy in rusty-bin/third_party/ymfm (read-only
 * checked) contains only the OPN family (ym2203/ym2608/ym2610/ym2612/
 * ymf288) -- there is no ymfm_opl / YM3812 core to copy.  The OPL2
 * below is a clean-room implementation from the YM3812 register map:
 * 9 channels x 2 operators, waveform select, feedback/additive modes,
 * ADSR envelopes, rhythm mode, timers.  Envelope/KSL curves are
 * approximations of the datasheet rates, not bit-exact ymfm output;
 * pitch (F-number/block), register semantics and key-on/off are exact.
 *
 * Timing: everything is driven by emulated time (Cpu.icount at
 * 25,000,000 icounts/s, the machine's rate), never the host clock.
 * Audio is rendered at 44,100 Hz mono 16-bit when a WAV capture
 * (--wav FILE / PAL_WAV=FILE) and/or realtime SDL output
 * (--sdl / --audio, PAL_AUDIO=1; --no-audio / PAL_AUDIO=0 to
 * disable) is requested; with neither, the OPL sample loop is skipped
 * but timers, DSP and DMA/IRQ timing still run.  WAV and SDL share
 * the same rendered buffer, so enabling SDL output does not change
 * the WAV bytes.  The shared mix output stage (mix_render_sample)
 * runs a 25 Hz one-pole DC blocker -- OPL half/abs/quarter-sine
 * waveforms are unipolar and otherwise sit on a huge DC offset
 * (measured mean +7078, min -2887 on music alone), which wasted
 * headroom and hard-clipped asymmetrically -- then a soft-knee
 * limiter instead of hard clamping.  SDL output paces emulation
 * to realtime with a narrow queue band (fix5: ~0.30-0.35 s,
 * estimated in input samples from the host clock, because
 * SDL_GetAudioStreamQueued byte counts are in the converted
 * device format on some drivers and understated the real water
 * level several-fold on Windows, and the old 0.25-0.5 s sawtooth
 * plus pause-and-reprime on starvation turned small underruns
 * into audible gaps; PAL_AUDIO_PACING=0 disables pacing and
 * drops samples over the cap instead, for fast scripted runs); a
 * device that stops consuming disables pacing rather than
 * hanging the guest.  The SDL device starts paused and is only
 * resumed once ~0.35 s is queued (priming), so startup/host
 * jitter does not underrun into crackle; later starvation is
 * logged but never pauses the device.  No audio device / no SDL
 * in the build degrades
 * to silent (WAV capture still works).  WAV files contain
 * game-music derivatives: local verification only.
 */
#include "sound.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#ifdef PAL_SDL
#include <SDL3/SDL.h>
#endif

#define ICOUNTS_PER_SECOND 25000000ull
#define SAMPLE_RATE 44100u
/* OPL rendered 2x oversampled + FIR decimation (sync SWDA
 * 2026-12-13 hiss fix): abs-sine/FM harmonics above Nyquist
 * alias into broadband 破音/echo-like roughness at 44.1 kHz
 * (Chang AIR: 奇妙 ECHO 像喇叭破掉). */
#define OPL_OVERSAMPLE 2
#define OPL_RATE (SAMPLE_RATE * OPL_OVERSAMPLE)

/* ---------------- statistics / sequence log ---------------- */
static unsigned long long stat_port_rd[1024], stat_port_wr[1024];
static unsigned long long stat_opl_reg_wr[256];
static unsigned long long stat_opl_keyon_wr, stat_opl_keyoff_wr;
static unsigned long long stat_opl_keyon_edge, stat_rhythm_triggers;
static unsigned long long stat_sb_cmd[256], stat_sb_unknown_cmd;
static unsigned long long stat_dma_wr[32], stat_speaker_wr, stat_speaker_on_wr;
static unsigned long long stat_sb_bytes_played, stat_sb_irqs, stat_direct_dac;
static unsigned long long stat_sb_samples_played;
/* Creative ADPCM, indexed 0=4-bit, 1=2.6-bit, 2=2-bit. */
static unsigned long long stat_adpcm_bytes[3], stat_adpcm_samples[3];
static FILE *seq_log;
static int seq_log_tried;

static void note_port(Cpu *c, int write, uint16_t port, uint8_t value)
{
    if (port < 1024) {
        if (write) stat_port_wr[port]++;
        else stat_port_rd[port]++;
    }
    /* fix7: cache the getenv (called on every sound port access). */
    static const char *path;
    static int path_tried;
    if (!path_tried) { path_tried = 1; path = getenv("PAL_SOUND_LOG"); }
    if (!path) return;
    if (!seq_log_tried) {
        seq_log_tried = 1;
        seq_log = fopen(path, "w");
        if (!seq_log) rt_log("sound: cannot open PAL_SOUND_LOG %s", path);
    }
    if (seq_log) {
        fprintf(seq_log, "frame %llu icount %llu module %s %s port %04x value %02x\n",
                (unsigned long long)machine_frame_count(),
                (unsigned long long)c->icount,
                c->module ? c->module->name : "(none)",
                write ? "wr" : "rd", port, value);
    }
}

/* ---------------- WAV capture ---------------- */
static FILE *wav_file;
static char wav_path[512];
static uint64_t wav_samples, wav_nonzero;
static int wav_peak;
static uint64_t samples_rendered; /* total, whether captured or not */

static void wav_write_header(uint32_t data_bytes)
{
    uint8_t header[44];
    memcpy(header, "RIFF", 4);
    uint32_t riff_size = 36 + data_bytes;
    memcpy(header + 4, &riff_size, 4);
    memcpy(header + 8, "WAVEfmt ", 8);
    uint32_t fmt_size = 16;
    memcpy(header + 16, &fmt_size, 4);
    uint16_t audio_format = 1, channels = 1, bits = 16;
    uint32_t rate = SAMPLE_RATE, byte_rate = SAMPLE_RATE * 2;
    uint16_t block_align = 2;
    memcpy(header + 20, &audio_format, 2);
    memcpy(header + 22, &channels, 2);
    memcpy(header + 24, &rate, 4);
    memcpy(header + 28, &byte_rate, 4);
    memcpy(header + 32, &block_align, 2);
    memcpy(header + 34, &bits, 2);
    memcpy(header + 36, "data", 4);
    memcpy(header + 40, &data_bytes, 4);
    fseek(wav_file, 0, SEEK_SET);
    fwrite(header, 1, sizeof(header), wav_file);
}

/* ---------------- realtime SDL audio output ----------------
 * Same 44,100 Hz mono 16-bit samples as the WAV capture, queued to an
 * SDL audio device stream.  The queue cap doubles as the realtime
 * throttle: the machine has no other frame pacing, so without it the
 * guest would run as fast as the host and audio would either pile up
 * unbounded latency or be mostly dropped. */
/* fix5 queue management, all in input samples (44.1 kHz mono).
 * The old code compared SDL_GetAudioStreamQueued() bytes against
 * input-format thresholds; on Windows/WASAPI the queued byte
 * count is in the converted device format (typically 48 kHz
 * stereo float, ~4.35x the input bytes), so the real water level
 * was ~0.06-0.12 s instead of the intended 0.25-0.5 s and any
 * host jitter underran, after which pause-and-reprime inserted
 * a further deliberate gap -- music audibly chopped even with
 * no video filter.  The water level is now estimated ourselves:
 * samples put minus samples the device must have consumed since
 * resume (host clock; device/host clock drift is ppm-scale and
 * the 0.35 s buffer absorbs hours of it).  Pacing uses a narrow
 * band so the guest sleeps a few ms per frame instead of
 * bursting 0.25 s of emulation between 0.25 s sleeps. */
/* fix6: default buffer 140 ms (was 350 ms in fix5 -- absorbed
 * jitter but SFX audibly lagged the action by ~0.35 s).
 * PAL_AUDIO_BUFFER_MS overrides, clamped 60..500: raise it if
 * a slow host underruns, lower it for less latency.  Pacing
 * sleeps use SDL_DelayPrecise: plain SDL_Delay on Windows has
 * ~15.6 ms timer granularity, so fix5's 2 ms sleeps overshot
 * badly, draining the queue then bursting -- audible as intro
 * stutter even with a large buffer. */
#define SDL_QUEUE_MAX_SAMPLES (SAMPLE_RATE * 2)           /* safety */
static int64_t sdl_queue_target_samples = SAMPLE_RATE * 260 / 1000;
static int64_t sdl_queue_high_samples = SAMPLE_RATE * 290 / 1000;
static int sdl_audio_buffer_ms = 260; /* 2026-12-13: 140 starved on interpreted bursts (Chang斷音); sync EVILAND 260 */
#ifdef PAL_SDL
static int sdl_audio_started; /* device resumed (primed) */
static uint64_t sdl_resume_ticks; /* SDL_GetTicks at resume */
static int64_t sdl_queue_min_samples = -1;
static uint64_t sdl_pacing_wait_ms;
static unsigned sdl_starves;
static int sdl_was_starved;
static uint64_t sdl_last_queue_ticks, sdl_max_queue_gap_ms;
#endif
static int mpu_live; /* MIDI out live: audio pacing sleep off, wall pacing smooths */
static unsigned sdl_reprimes; /* kept for stats line; fix5 never reprimes */
static int sdl_audio_wanted;
static int sdl_audio_pacing = 1;
static uint64_t sdl_samples_queued, sdl_samples_dropped;
static unsigned sdl_put_failures, sdl_pacing_stalls;
#ifdef PAL_SDL
static SDL_AudioStream *sdl_stream;

static void sdl_audio_open(void)
{
    if (!SDL_InitSubSystem(SDL_INIT_AUDIO)) {
        rt_log("sound: SDL audio init failed: %s (continuing silent)",
               SDL_GetError());
        return;
    }
    SDL_AudioSpec spec = {SDL_AUDIO_S16, 1, (int)SAMPLE_RATE};
    sdl_stream = SDL_OpenAudioDeviceStream(
        SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, NULL, NULL);
    if (!sdl_stream) {
        rt_log("sound: SDL audio device open failed: %s "
               "(continuing silent)", SDL_GetError());
        SDL_QuitSubSystem(SDL_INIT_AUDIO);
        return;
    }
    const char *buf = getenv("PAL_AUDIO_BUFFER_MS");
    if (buf && buf[0]) {
        int ms = atoi(buf);
        if (ms < 60) ms = 60;
        if (ms > 500) ms = 500;
        sdl_audio_buffer_ms = ms;
        sdl_queue_target_samples = (int64_t)SAMPLE_RATE * ms / 1000;
        sdl_queue_high_samples = (int64_t)SAMPLE_RATE * (ms + 30) / 1000;
    }
    /* Stay paused until sdl_audio_queue has primed the queue. */
    sdl_audio_started = 0;
    rt_log("sound: SDL audio output %u Hz mono 16-bit driver %s pacing %s "
           "buffer %d ms (PAL_AUDIO_BUFFER_MS to tune)",
           SAMPLE_RATE, SDL_GetCurrentAudioDriver(),
           sdl_audio_pacing ? "on" : "off (drop over queue cap)",
           sdl_audio_buffer_ms);
}

/* Estimated queued input samples.  Before resume everything put
 * is still queued; after resume the device consumes SAMPLE_RATE
 * per host second.  Clamped at 0; a device that runs dry simply
 * plays silence until the next chunk, which is shorter than any
 * deliberate pause-and-reprime gap. */
static int64_t sdl_queue_estimate(void)
{
    if (!sdl_audio_started)
        return (int64_t)sdl_samples_queued;
    uint64_t elapsed_ms = SDL_GetTicks() - sdl_resume_ticks;
    int64_t consumed = (int64_t)(elapsed_ms * SAMPLE_RATE / 1000);
    /* Everything put before resume was still queued then (device
     * paused), so total put minus consumed since resume. */
    int64_t queued = (int64_t)sdl_samples_queued - consumed;
    return queued > 0 ? queued : 0;
}

/* Queue one rendered chunk.  With pacing, sleep in small steps
 * while the estimated water level is above the high mark, so
 * production tracks consumption frame by frame; if the level
 * does not fall within 3 s the device is not consuming
 * (broken/paused), so pacing is disabled for the rest of the
 * run and over-cap chunks are dropped instead of hanging the
 * guest.  Starvation (level hits 0 after priming) is counted
 * and logged once, never paused: refilling at once is the
 * shortest possible gap. */
static void sdl_audio_queue(const int16_t *buffer, uint64_t samples)
{
    if (!sdl_stream) return;
    int bytes = (int)(samples * sizeof(int16_t));
    if (sdl_audio_started && sdl_last_queue_ticks) {
        uint64_t gap = SDL_GetTicks() - sdl_last_queue_ticks;
        if (gap > sdl_max_queue_gap_ms) sdl_max_queue_gap_ms = gap;
    }
    sdl_last_queue_ticks = SDL_GetTicks();
    int64_t queued = sdl_queue_estimate();
    if (sdl_audio_started) {
        if (sdl_queue_min_samples < 0 || queued < sdl_queue_min_samples)
            sdl_queue_min_samples = queued;
        if (queued > sdl_queue_target_samples / 4)
            sdl_was_starved = 0; /* next starve is a new episode */
        if (queued == 0) {
            /* fix6 adaptive buffer: a starve episode (production
             * stall, e.g. intro module load) grows the target by
             * 40 ms up to 320 ms, trading latency only on hosts
             * that need it; fast hosts stay at the low default. */
            if (!sdl_was_starved && sdl_audio_buffer_ms < 450) {
                sdl_audio_buffer_ms += 40;
                if (sdl_audio_buffer_ms > 450) sdl_audio_buffer_ms = 450;
                sdl_queue_target_samples =
                    (int64_t)SAMPLE_RATE * sdl_audio_buffer_ms / 1000;
                sdl_queue_high_samples =
                    (int64_t)SAMPLE_RATE * (sdl_audio_buffer_ms + 30) / 1000;
                rt_log("sound: SDL audio buffer raised to %d ms "
                       "after starve at frame %llu",
                       sdl_audio_buffer_ms,
                       (unsigned long long)machine_frame_count());
            }
            sdl_was_starved = 1;
            if (sdl_starves < 5)
                rt_log("sound: SDL audio starved at frame %llu "
                       "(host %.1f s after resume, max queue gap "
                       "%llu ms); continuing without re-prime pause",
                       (unsigned long long)machine_frame_count(),
                       (double)(SDL_GetTicks() - sdl_resume_ticks) / 1000.0,
                       (unsigned long long)sdl_max_queue_gap_ms);
            sdl_starves++;
        }
    }
    if (sdl_audio_pacing && sdl_audio_started && !mpu_live &&
        queued > sdl_queue_high_samples) {
        Uint64 start = SDL_GetTicks();
        Uint64 deadline = start + 3000;
        while (sdl_queue_estimate() > sdl_queue_target_samples &&
               SDL_GetTicks() < deadline)
            SDL_DelayPrecise(1000000); /* 1 ms, no 15.6 ms overshoot */
        sdl_pacing_wait_ms += SDL_GetTicks() - start;
        sdl_last_queue_ticks = SDL_GetTicks(); /* sleep is not a gap */
        if (sdl_queue_estimate() > SDL_QUEUE_MAX_SAMPLES) {
            sdl_audio_pacing = 0;
            sdl_pacing_stalls++;
            rt_log("sound: SDL audio device not draining "
                   "(est queued %lld samples); pacing off, "
                   "dropping over-cap samples",
                   (long long)sdl_queue_estimate());
        }
    }
    if (!sdl_audio_pacing &&
        sdl_queue_estimate() > SDL_QUEUE_MAX_SAMPLES) {
        sdl_samples_dropped += samples;
        return;
    }
    if (SDL_PutAudioStreamData(sdl_stream, buffer, bytes)) {
        sdl_samples_queued += samples;
        if (!sdl_audio_started &&
            (int64_t)sdl_samples_queued >= sdl_queue_target_samples) {
            if (SDL_ResumeAudioStreamDevice(sdl_stream)) {
                sdl_audio_started = 1;
                sdl_resume_ticks = SDL_GetTicks();
            } else
                rt_log("sound: SDL audio resume failed: %s",
                       SDL_GetError());
        }
    } else {
        sdl_put_failures++;
        sdl_samples_dropped += samples;
        if (sdl_put_failures == 1)
            rt_log("sound: SDL audio queue failed: %s", SDL_GetError());
    }
}

static void sdl_audio_close(void)
{
    if (!sdl_stream) return;
    rt_log("sound: SDL audio queued %llu samples dropped %llu "
           "put-failures %u pacing-stalls %u reprimes %u "
           "starves %u queue-min %lld samples (%.0f ms) "
           "pacing-wait %llu ms still-queued est %lld samples buffer %d ms",
           (unsigned long long)sdl_samples_queued,
           (unsigned long long)sdl_samples_dropped, sdl_put_failures,
           sdl_pacing_stalls, sdl_reprimes, sdl_starves,
           (long long)sdl_queue_min_samples,
           sdl_queue_min_samples >= 0
               ? (double)sdl_queue_min_samples * 1000.0 / SAMPLE_RATE
               : -1.0,
           (unsigned long long)sdl_pacing_wait_ms,
           (long long)sdl_queue_estimate(), sdl_audio_buffer_ms);
    if (!sdl_audio_started) {
        /* Never reached the prime threshold (short run): play the
         * tail out instead of discarding it paused. */
        if (SDL_ResumeAudioStreamDevice(sdl_stream)) {
            sdl_audio_started = 1;
            sdl_resume_ticks = SDL_GetTicks();
        }
    }
    /* Let the tail play out (bounded) instead of cutting it off. */
    if (sdl_audio_pacing) {
        Uint64 deadline = SDL_GetTicks() + 2000;
        while (sdl_queue_estimate() > 0 &&
               SDL_GetTicks() < deadline)
            SDL_Delay(5);
    }
    SDL_DestroyAudioStream(sdl_stream);
    sdl_stream = NULL;
    SDL_QuitSubSystem(SDL_INIT_AUDIO);
}
#else
static void sdl_audio_open(void)
{
    rt_log("sound: SDL audio requested but this build has no SDL "
           "support (continuing silent; WAV capture unaffected)");
}
static void sdl_audio_queue(const int16_t *buffer, uint64_t samples)
{
    (void)buffer;
    sdl_samples_dropped += samples;
}
static void sdl_audio_close(void)
{
    if (sdl_audio_wanted)
        rt_log("sound: SDL audio unavailable in this build; "
               "%llu samples not output (queued %llu, failures %u, "
               "stalls %u)",
               (unsigned long long)sdl_samples_dropped,
               (unsigned long long)sdl_samples_queued,
               sdl_put_failures, sdl_pacing_stalls);
}
#endif

/* Synthesis runs when either sink is live; both sinks get the exact
 * same buffer, which is what keeps WAV bytes identical with SDL
 * audio on or off. */
static int sound_rendering(void)
{
#ifdef PAL_SDL
    return wav_file != NULL || sdl_stream != NULL;
#else
    return wav_file != NULL;
#endif
}

/* ---------------- OPL2 state ---------------- */
typedef struct {
    double phase;       /* cycles */
    double env;         /* 0..1 */
    int env_state;      /* 0 idle, 1 attack, 2 decay, 3 sustain, 4 release */
    double prev_out[2]; /* feedback history */
} OplOp;

static uint8_t opl_regs[256];
static uint8_t opl_addr;
static OplOp opl_ops[18];
static int opl_key[9];
static double opl_lfo_phase;      /* tremolo/vibrato */
static uint32_t noise_lfsr = 0xACE1u;
/* Rhythm noise shaping state.  The hardware HH/SD/CYM voices are
 * phase-generator XOR products through their operator TL/envelope,
 * i.e. band-limited metallic noise, not full-band white noise.
 * Two one-pole lowpasses (9 kHz / 3.5 kHz) differenced give the
 * HH/CYM band; a 5 kHz lowpass gives the SD body.  The previous
 * implementation ignored the rhythm operator registers entirely
 * and played fixed-level (0.48-0.80) white noise / pitch-swept
 * sines: in AIR's RIX songs (TL=16 on HH/SD/CYM, i.e. amp 0.25,
 * fast decay to SL=11) that put ~16x too much energy above 8 kHz
 * and drums ~2.4x a melodic note's peak -- the audible 破音
 * (measured 2026-12-13, work/phase5_audio/). */
static double noise_lp_fast, noise_lp_fast2, noise_lp_slow;
static double noise_lp_sd, noise_lp_sd2;
/* Timers: overflow deadlines in icounts, 0 = not running. */
static uint64_t opl_timer_deadline[2];
static int opl_timer_flag[2];

static const int opl_op_offset[18] = {
    0, 1, 2, 3, 4, 5, 8, 9, 10, 11, 12, 13, 16, 17, 18, 19, 20, 21
};
/* channel -> modulator op index (carrier is +3 in offset space) */
static const int opl_chan_mod_op[9] = {0, 1, 2, 6, 7, 8, 12, 13, 14};
static const int opl_chan_car_op[9] = {3, 4, 5, 9, 10, 11, 15, 16, 17};

static double opl_channel_freq(int channel)
{
    unsigned fnum = opl_regs[0xA0 + channel] |
                    ((opl_regs[0xB0 + channel] & 0x03) << 8);
    unsigned block = (opl_regs[0xB0 + channel] >> 2) & 0x07;
    /* f = Fnum * 2^block * (3.579545MHz/72) / 2^20 */
    return (double)fnum * (double)(1u << block) * 49715.9 / 1048576.0;
}

static const double opl_mult[16] = {
    0.5, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 10, 12, 12, 15, 15
};

static void opl_key_on(int channel)
{
    opl_key[channel] = 1;
    int ops[2] = {opl_chan_mod_op[channel], opl_chan_car_op[channel]};
    for (int i = 0; i < 2; i++) {
        OplOp *op = &opl_ops[ops[i]];
        op->phase = 0;
        op->prev_out[0] = op->prev_out[1] = 0;
        op->env_state = 1; /* attack (env keeps current level, as hardware) */
    }
}

static void opl_key_off(int channel)
{
    opl_key[channel] = 0;
    int ops[2] = {opl_chan_mod_op[channel], opl_chan_car_op[channel]};
    for (int i = 0; i < 2; i++)
        if (opl_ops[ops[i]].env_state != 0) opl_ops[ops[i]].env_state = 4;
}

/* Rhythm key bits (BDh bits 4..0 = BD SD TOM CYM HH) drive the
 * channel 6-8 operators directly, as on YM3812: BD is the ch6
 * FM pair, HH = ch7 modulator, SD = ch7 carrier, TOM = ch8
 * modulator, CYM = ch8 carrier.  TL/AR/DR/SL/RR/MULT/waveform
 * and the ch6-8 F-numbers therefore all take effect. */
static const int opl_drum_ops[5][2] = {
    {12, 15}, /* BD: ch6 mod+car */
    {16, -1}, /* SD: ch7 car */
    {14, -1}, /* TOM: ch8 mod */
    {17, -1}, /* CYM: ch8 car */
    {13, -1}, /* HH: ch7 mod */
};

static void opl_drum_key(int which, int on)
{
    for (int i = 0; i < 2; i++) {
        int idx = opl_drum_ops[which][i];
        if (idx < 0) continue;
        OplOp *op = &opl_ops[idx];
        if (on) {
            op->phase = 0;
            op->prev_out[0] = op->prev_out[1] = 0;
            op->env_state = 1; /* attack, env keeps level */
        } else if (op->env_state != 0) {
            op->env_state = 4; /* release */
        }
    }
    if (on) stat_rhythm_triggers++;
}

static void opl_write_reg(Cpu *c, uint8_t reg, uint8_t value)
{
    uint8_t old = opl_regs[reg];
    opl_regs[reg] = value;
    stat_opl_reg_wr[reg]++;
    if (reg >= 0xB0 && reg <= 0xB8) {
        int channel = reg - 0xB0;
        /* In rhythm mode channels 6-8 key from BDh, not B6-B8
         * (the F-number/block bits here still set drum pitch). */
        if (channel >= 6 && (opl_regs[0xBD] & 0x20)) {
            /* pitch only */
        } else if (value & 0x20) {
            stat_opl_keyon_wr++;
            if (!opl_key[channel]) {
                stat_opl_keyon_edge++;
                opl_key_on(channel);
            }
        } else {
            stat_opl_keyoff_wr++;
            if (opl_key[channel]) opl_key_off(channel);
        }
    } else if (reg == 0xBD) {
        /* Effective drum keys: bits count only in rhythm mode, so
         * enabling rhythm with bits set keys on, disabling it
         * releases every drum. */
        unsigned was = (old & 0x20) ? (old & 0x1F) : 0;
        unsigned now = (value & 0x20) ? (value & 0x1F) : 0;
        static const uint8_t bits[5] = {0x10, 0x08, 0x04, 0x02, 0x01};
        for (int i = 0; i < 5; i++) {
            if ((now & bits[i]) && !(was & bits[i])) opl_drum_key(i, 1);
            else if (!(now & bits[i]) && (was & bits[i])) opl_drum_key(i, 0);
        }
    } else if (reg == 0x04) {
        if (value & 0x80) { /* reset timer flags */
            opl_timer_flag[0] = opl_timer_flag[1] = 0;
        }
        for (int t = 0; t < 2; t++) {
            int start = (value >> t) & 1;
            int was = (old >> t) & 1;
            if (start && !was) {
                unsigned count = 256u - opl_regs[0x02 + t];
                uint64_t period_us = count * (t == 0 ? 80u : 320u);
                opl_timer_deadline[t] =
                    c->icount + period_us * (ICOUNTS_PER_SECOND / 1000000u);
                opl_timer_flag[t] = 0;
            } else if (!start) {
                opl_timer_deadline[t] = 0;
            }
        }
    }
}

static uint8_t opl_status(Cpu *c)
{
    for (int t = 0; t < 2; t++) {
        if (opl_timer_deadline[t] && c->icount >= opl_timer_deadline[t]) {
            opl_timer_flag[t] = 1;
            opl_timer_deadline[t] = 0; /* one-shot until restarted */
        }
    }
    uint8_t status = 0;
    if (opl_timer_flag[0]) status |= 0x40;
    if (opl_timer_flag[1]) status |= 0x20;
    /* IRQ bit: set when an unmasked timer has overflowed.  Reg 04h
     * bits 6/5 mask timer 1/2.  The AdLib probe (04h=21h: timer 2
     * masked, timer 1 started) expects 0C0h after >80us. */
    if ((opl_timer_flag[0] && !(opl_regs[0x04] & 0x40)) ||
        (opl_timer_flag[1] && !(opl_regs[0x04] & 0x20)))
        status |= 0x80;
    return status;
}

/* Envelope rate -> seconds, datasheet-style doubling steps. */
static double opl_attack_seconds(unsigned rate)
{
    if (rate == 0) return 1e9;
    if (rate >= 15) return 0.0002;
    return 2.826 / (double)(1u << (rate - 1)); /* 2.83s .. 0.35ms */
}
static double opl_decay_seconds(unsigned rate)
{
    if (rate == 0) return 1e9;
    return 39.28 / (double)(1u << (rate - 1)); /* to ~-93dB */
}

static double opl_waveform(int wave, double phase_cycles)
{
    double frac = phase_cycles - floor(phase_cycles);
    double sine = sin(2.0 * M_PI * frac);
    if (!(opl_regs[0x01] & 0x20)) wave = 0; /* waveform select disabled */
    switch (wave & 3) {
    case 1: return frac < 0.5 ? sine : 0.0;          /* half sine */
    case 2: return fabs(sine);                       /* abs sine */
    case 3: return frac < 0.25 ? sin(4.0 * M_PI * frac) : 0.0;
    default: return sine;
    }
}

/* Precomputed envelope/TL curves: the per-sample pow()/exp()
 * calls these replace were the render hot spot (up to 18 ops x
 * 44,100 samples/s); values are identical, computed once. */
static double opl_tl_amp[64], opl_sustain[16];
static double opl_attack_step[16], opl_decay_coeff[16];
static int opl_tables_ready;
static void opl_init_tables(void)
{
    if (opl_tables_ready) return;
    opl_tables_ready = 1;
    for (int i = 0; i < 64; i++)
        opl_tl_amp[i] = pow(10.0, -0.75 * i / 20.0);
    for (int i = 0; i < 16; i++) {
        opl_sustain[i] = i == 15 ? 0.0 : pow(10.0, -3.0 * i / 20.0);
        opl_attack_step[i] =
            1.0 / (opl_attack_seconds((unsigned)i) * OPL_RATE);
        opl_decay_coeff[i] =
            exp(-4.6 / (opl_decay_seconds((unsigned)i) * OPL_RATE));
    }
}

/* Step one operator's envelope; returns its level. */
static double opl_env_step(int op_index)
{
    int offset = opl_op_offset[op_index];
    uint8_t r20 = opl_regs[0x20 + offset];
    uint8_t r60 = opl_regs[0x60 + offset];
    uint8_t r80 = opl_regs[0x80 + offset];
    OplOp *op = &opl_ops[op_index];
    double sustain = opl_sustain[r80 >> 4];
    switch (op->env_state) {
    case 1: { /* attack */
        double step = opl_attack_step[r60 >> 4];
        op->env += step + op->env * step * 4.0; /* fast-rising curve */
        if (op->env >= 1.0) { op->env = 1.0; op->env_state = 2; }
        break;
    }
    case 2: { /* decay to sustain */
        double coeff = opl_decay_coeff[r60 & 0x0F];
        op->env = sustain + (op->env - sustain) * coeff;
        if (op->env <= sustain + 0.001) {
            op->env = sustain;
            op->env_state = (r20 & 0x20) ? 3 : 4; /* EG type: sustain/hold */
        }
        break;
    }
    case 3: /* sustain until key-off */
        op->env = sustain;
        break;
    case 4: { /* release */
        op->env *= opl_decay_coeff[r80 & 0x0F];
        if (op->env < 0.0005) { op->env = 0; op->env_state = 0; }
        break;
    }
    default:
        op->env = 0;
        break;
    }
    return op->env;
}

static double opl_op_amp(int op_index, double tremolo)
{
    int offset = opl_op_offset[op_index];
    double amp = opl_env_step(op_index) *
                 opl_tl_amp[opl_regs[0x40 + offset] & 0x3F];
    if (opl_regs[0x20 + offset] & 0x80) amp *= tremolo; /* AM */
    return amp;
}

static double opl_op_output(int op_index, double freq, double mod_radians,
                            double tremolo)
{
    int offset = opl_op_offset[op_index];
    uint8_t r20 = opl_regs[0x20 + offset];
    OplOp *op = &opl_ops[op_index];
    double amp = opl_op_amp(op_index, tremolo);
    if (op->env_state == 0) return 0.0;

    double mult = opl_mult[r20 & 0x0F];
    double f = freq * mult;
    if (r20 & 0x40) f *= 1.0 + 0.0035 * sin(opl_lfo_phase);
    op->phase += f / OPL_RATE;

    double out = opl_waveform(opl_regs[0xE0 + offset] & 3,
                              op->phase + mod_radians / (2.0 * M_PI)) * amp;
    op->prev_out[1] = op->prev_out[0];
    op->prev_out[0] = out;
    return out;
}

/* HH/CYM: shaped noise through the operator's own TL/envelope. */
static double opl_noise_op_output(int op_index, double noise, double tremolo)
{
    double amp = opl_op_amp(op_index, tremolo);
    if (opl_ops[op_index].env_state == 0) return 0.0;
    return noise * amp;
}

/* SD: shaped noise plus the operator's tone (MULT x ch7 freq). */
static double opl_sd_output(double freq, double noise, double tremolo)
{
    const int op_index = 16; /* ch7 carrier */
    int offset = opl_op_offset[op_index];
    uint8_t r20 = opl_regs[0x20 + offset];
    OplOp *op = &opl_ops[op_index];
    double amp = opl_op_amp(op_index, tremolo);
    if (op->env_state == 0) return 0.0;
    op->phase += freq * opl_mult[r20 & 0x0F] / OPL_RATE;
    double tone = opl_waveform(opl_regs[0xE0 + offset] & 3, op->phase);
    return amp * (0.65 * noise + 0.35 * tone);
}

static double opl_render_subsample(void)
{
    opl_lfo_phase += 2.0 * M_PI * 6.1 / OPL_RATE;
    if (opl_lfo_phase > 2.0 * M_PI) opl_lfo_phase -= 2.0 * M_PI;
    double tremolo_depth = (opl_regs[0xBD] & 0x80) ? 0.045 : 0.012;
    double tremolo = 1.0 - tremolo_depth *
        (0.5 + 0.5 * sin(opl_lfo_phase * 3.7 / 6.1));
    int rhythm = (opl_regs[0xBD] & 0x20) != 0;
    double mix = 0.0;
    static const double feedback_scale[8] = {
        0, 0.2, 0.4, 0.8, 1.6, 3.2, 6.4, 12.8
    };
    opl_init_tables();
    for (int ch = 0; ch < 9; ch++) {
        /* Rhythm: ch6 stays an FM pair (BD); ch7/8 operators are
         * the single-op drums rendered below. */
        if (rhythm && ch >= 7) continue;
        int mod_op = opl_chan_mod_op[ch], car_op = opl_chan_car_op[ch];
        if (opl_ops[mod_op].env_state == 0 && opl_ops[car_op].env_state == 0)
            continue;
        double freq = opl_channel_freq(ch);
        uint8_t rc0 = opl_regs[0xC0 + ch];
        double fb = feedback_scale[(rc0 >> 1) & 7];
        double fb_mod = fb * 0.5 *
            (opl_ops[mod_op].prev_out[0] + opl_ops[mod_op].prev_out[1]);
        double mod = opl_op_output(mod_op, freq, fb_mod, tremolo);
        if (rc0 & 0x01) { /* additive */
            mix += mod + opl_op_output(car_op, freq, 0, tremolo);
        } else {          /* FM: modulator swings carrier phase */
            mix += opl_op_output(car_op, freq, mod * 4.0, tremolo);
        }
    }
    if (rhythm) {
        /* Single-operator drums through their own TL/envelope:
         * HH (op13) and CYM (op17) are band-shaped noise, SD
         * (op16) shaped noise + tone, TOM (op14) a plain tone at
         * the ch8 pitch.  Noise shaping coefficients are one-pole
         * lowpasses a = 1-exp(-2*pi*fc/fs): 8 kHz 0.680 (two
         * cascaded stages; one pole rolls off too slowly and
         * left ~9% of drum energy above 12 kHz), 3.5 kHz 0.393
         * (differenced = HH/CYM band), 5 kHz 0.510 x2 (SD).
         * Band gain 1.9 / SD gain 1.4 restore the level the
         * shaping removes, so peak drum level stays ~TL amp. */
        noise_lfsr = (noise_lfsr >> 1) ^
                     ((uint32_t)(-(int)(noise_lfsr & 1u)) & 0xB400u);
        double noise = ((noise_lfsr & 0xFF) / 127.5) - 1.0;
        noise_lp_fast += 0.435 * (noise - noise_lp_fast);
        noise_lp_fast2 += 0.435 * (noise_lp_fast - noise_lp_fast2);
        noise_lp_slow += 0.221 * (noise - noise_lp_slow);
        noise_lp_sd += 0.300 * (noise - noise_lp_sd);
        noise_lp_sd2 += 0.300 * (noise_lp_sd - noise_lp_sd2);
        double band = (noise_lp_fast2 - noise_lp_slow) * 1.9;
        if (opl_ops[13].env_state) /* HH */
            mix += opl_noise_op_output(13, band, tremolo);
        if (opl_ops[17].env_state) /* CYM */
            mix += opl_noise_op_output(17, band, tremolo);
        if (opl_ops[16].env_state) /* SD */
            mix += opl_sd_output(opl_channel_freq(7),
                                 noise_lp_sd2 * 1.4, tremolo);
        if (opl_ops[14].env_state) /* TOM */
            mix += opl_op_output(14, opl_channel_freq(8), 0, tremolo);
    }
    return mix * 0.055;
}

static double opl_render_sample(void)
{
    /* Binomial FIR [1,2,1]/4 across subsamples, decimate 2x. */
    static double prev_sub;
    double sub0 = opl_render_subsample();
    double sub1 = opl_render_subsample();
    double out = (prev_sub + 2.0 * sub0 + sub1) / 4.0;
    prev_sub = sub1;
    return out;
}

/* ---------------- 8237 DMA + Sound Blaster DSP ---------------- */
typedef struct {
    uint16_t addr, count;       /* current */
    uint16_t addr0, count0;     /* as programmed (auto-init reload) */
    uint8_t page, mode;
    int masked;
} DmaChannel;
static DmaChannel dma_chan[4];
static int dma_flipflop;
static uint8_t dma_status_tc;   /* terminal-count bits, cleared on read */

static uint8_t sb_mixer_addr, sb_mixer_regs[256];
static uint8_t sb_read_queue[16];
static int sb_read_head, sb_read_tail;
static int sb_resetting;
static uint8_t sb_cmd;          /* command collecting parameters */
static uint8_t sb_params[2];
static int sb_params_wanted, sb_params_got;
static unsigned sb_sample_rate = 11025;
static int sb_speaker_on;
static double sb_pcm_level;     /* -1..1, sample-and-hold */
/* Direct-DAC (10h) hold window: the level counts as live output
 * only until this emulated time.  50 ms is far longer than the
 * interval between writes of any direct-DAC playback loop (even
 * a 100 Hz update rate), yet short enough that a stopped writer
 * does not leave a permanent DC level in the mix -- the old
 * "stat_direct_dac ever happened" gate did exactly that.  After
 * the window (or at DMA block end) the level decays to zero in
 * mix_render_sample instead of being held forever. */
static uint64_t sb_direct_dac_until_icount;
#define SB_DIRECT_DAC_HOLD_ICOUNTS (ICOUNTS_PER_SECOND / 20) /* 50 ms */
static int sb_playing, sb_auto_init, sb_halted, sb_pending_start;
static uint32_t sb_block_remaining, sb_block_length; /* DMA bytes */
static uint64_t sb_next_sample_icount;
static int sb_irq_asserted, sb_irq_delivered_flag;
static uint8_t sb_test_register;

/* DMA playback format.  The time constant sets the *decoded* sample
 * rate for every format: a Creative ADPCM byte expands to 2 (4-bit),
 * 3 (2.6-bit) or 4 (2-bit) samples, so DMA bytes are consumed at
 * rate/samples-per-byte and a block of N bytes lasts N*spb/rate.
 * (Phase 4 consumed ADPCM bytes as raw PCM at the sample rate --
 * 4x too fast for this game's 2-bit SFX -- and treated the
 * reference-byte commands 17h/75h/77h as auto-init, so a block
 * looped until the next command instead of ending with its IRQ.
 * The odd commands are single-cycle *with reference byte*, the
 * even ones single-cycle without; the auto-init ADPCM commands
 * are 1Fh/7Dh/7Fh.  The game's DMA mode 49h is single-cycle
 * read channel 1 with no 8237 auto-init (bit 4 clear), matching
 * the single-cycle DSP command.) */
enum { SB_FMT_PCM8, SB_FMT_ADPCM4, SB_FMT_ADPCM26, SB_FMT_ADPCM2 };
static int sb_format = SB_FMT_PCM8;
static int sb_ref_pending;     /* next DMA byte is a reference byte */
static int sb_auto_ref;        /* auto-init blocks restart on a reference */
static int adpcm_predictor = 128; /* unsigned 8-bit sample */
static int adpcm_step_row;        /* index into the unit table */
static uint8_t sb_subsamples[4];  /* decoded samples from one DMA byte */
static int sb_sub_count, sb_sub_pos;

static int sb_samples_per_byte(void)
{
    switch (sb_format) {
    case SB_FMT_ADPCM4: return 2;
    case SB_FMT_ADPCM26: return 3;
    case SB_FMT_ADPCM2: return 4;
    default: return 1;
    }
}

/* Creative ADPCM decode (the SoX/DOSBox rule; Creative's guide
 * publishes no algorithm).  Each code is a sign bit plus magnitude
 * m; the step is ((2m+1)*unit)>>1 added to (or, sign set,
 * subtracted from) the predictor, clamped to 0..255.  The unit
 * row then moves up when m reaches the format's limit and down
 * when m is 0.  Tables: 4-bit units 1,2,4,8 (up at m>=5);
 * 2.6-bit units 1,2,4,8,16 (up at m==3; the third code in a byte
 * is a 2-bit code in bits 1-0, so it can never move the row up);
 * 2-bit units 1,2,4,8,16,32 (up at m==1).  Two known slips in
 * other decoders are not reproduced: DOSBox has 6 for the 2-bit
 * last row's m=0 step where the rule gives 16, and SoX/DOSBox
 * use unit 10 (and a shifted third code) for 2.6-bit, which
 * measurably drifts on real 2.6-bit data.  This game only uses
 * 2-bit (17h); 4/2.6-bit are implemented for completeness and
 * unit-tested, but not exercised by the game. */
static int adpcm_decode_code(int sign, int magnitude)
{
    static const int units[3][6] = {
        {1, 2, 4, 8, 0, 0},       /* 4-bit */
        {1, 2, 4, 8, 16, 0},      /* 2.6-bit */
        {1, 2, 4, 8, 16, 32},     /* 2-bit */
    };
    static const int rows[3] = {4, 5, 6};
    static const int up_at[3] = {5, 3, 1};
    int fmt = sb_format - SB_FMT_ADPCM4;
    int step = ((2 * magnitude + 1) * units[fmt][adpcm_step_row]) >> 1;
    adpcm_predictor += sign ? -step : step;
    if (adpcm_predictor < 0) adpcm_predictor = 0;
    if (adpcm_predictor > 255) adpcm_predictor = 255;
    if (magnitude >= up_at[fmt]) {
        if (adpcm_step_row < rows[fmt] - 1) adpcm_step_row++;
    } else if (magnitude == 0 && adpcm_step_row > 0) {
        adpcm_step_row--;
    }
    return adpcm_predictor;
}

/* Expand one DMA byte into sb_subsamples; returns the count. */
static int sb_expand_byte(uint8_t byte)
{
    if (sb_format == SB_FMT_PCM8) {
        sb_subsamples[0] = byte;
        return 1;
    }
    int fmt = sb_format - SB_FMT_ADPCM4;
    if (sb_ref_pending) {
        /* Reference byte: an actual unsigned 8-bit sample, also
         * the first sample played; step row restarts at 0. */
        sb_ref_pending = 0;
        adpcm_predictor = byte;
        adpcm_step_row = 0;
        sb_subsamples[0] = byte;
        stat_adpcm_bytes[fmt]++;
        stat_adpcm_samples[fmt]++;
        return 1;
    }
    int count;
    switch (sb_format) {
    case SB_FMT_ADPCM4: /* high nibble first */
        sb_subsamples[0] = (uint8_t)adpcm_decode_code(byte & 0x80,
                                                      (byte >> 4) & 7);
        sb_subsamples[1] = (uint8_t)adpcm_decode_code(byte & 0x08,
                                                      byte & 7);
        count = 2;
        break;
    case SB_FMT_ADPCM26: /* bits 7-5, 4-2, then 2-bit code in 1-0 */
        sb_subsamples[0] = (uint8_t)adpcm_decode_code(byte & 0x80,
                                                      (byte >> 5) & 3);
        sb_subsamples[1] = (uint8_t)adpcm_decode_code(byte & 0x10,
                                                      (byte >> 2) & 3);
        sb_subsamples[2] = (uint8_t)adpcm_decode_code(byte & 0x02,
                                                      byte & 1);
        count = 3;
        break;
    default: /* SB_FMT_ADPCM2: bits 7-6 first */
        for (int i = 0; i < 4; i++) {
            int code = (byte >> (6 - 2 * i)) & 3;
            sb_subsamples[i] = (uint8_t)adpcm_decode_code(code & 2,
                                                          code & 1);
        }
        count = 4;
        break;
    }
    stat_adpcm_bytes[fmt]++;
    stat_adpcm_samples[fmt] += (unsigned)count;
    return count;
}

static int sb_irq_number_value(void)
{
    switch (sb_mixer_regs[0x80] & 0x0F) {
    case 1: return 2;
    case 2: return 5;
    case 4: return 7;
    case 8: return 10;
    default: return 5;
    }
}
static int sb_dma_channel(void)
{
    switch (sb_mixer_regs[0x81] & 0x0F) {
    case 1: return 0;
    case 2: return 1;
    case 4: return 3;
    default: return 1;
    }
}

static void sb_queue(uint8_t value)
{
    int next = (sb_read_tail + 1) & 15;
    if (next != sb_read_head) {
        sb_read_queue[sb_read_tail] = value;
        sb_read_tail = next;
    }
}

static void sb_raise_irq(void)
{
    if (!sb_irq_asserted) {
        sb_irq_asserted = 1;
        sb_irq_delivered_flag = 0;
        stat_sb_irqs++;
        /* Wake the machine at the next loop/STI poll instead of the
         * next frame check; a guest spinning on the IRQ flag (SFX
         * driver probe) times out long before a frame elapses. */
        rt_interrupt_waiting = 1;
    }
}

/* Pull the machine's next event check in to this block's IRQ
 * deadline (see sound_next_irq_icount): the check time was planned
 * before playback started/resumed, and a spinning guest would
 * otherwise not poll again until the next frame. */
static void sb_pull_next_check(Cpu *c)
{
    uint64_t deadline = sound_next_irq_icount();
    if (deadline && deadline < rt_next_check_icount)
        rt_next_check_icount = deadline > c->icount ? deadline
                                                    : c->icount + 1000;
}

static void sb_start_playback(Cpu *c, int auto_init, uint32_t length,
                              int format, int reference)
{
    if (!length)
        length = (uint32_t)dma_chan[sb_dma_channel()].count0 + 1;
    sb_auto_init = auto_init;
    sb_block_length = length;
    sb_block_remaining = length;
    sb_format = format;
    sb_ref_pending = reference;
    sb_auto_ref = auto_init && reference;
    sb_sub_count = sb_sub_pos = 0;
    sb_halted = 0;
    if (dma_chan[sb_dma_channel()].masked) {
        sb_pending_start = 1;
        sb_playing = 0;
    } else {
        sb_pending_start = 0;
        sb_playing = 1;
        sb_next_sample_icount = c->icount;
        sb_pull_next_check(c);
    }
}

static void sb_dsp_command(Cpu *c, uint8_t cmd, const uint8_t *params)
{
    switch (cmd) {
    case 0x14: /* 8-bit single-cycle DMA output */
        sb_start_playback(c, 0, (uint32_t)(params[0] | (params[1] << 8)) + 1,
                          SB_FMT_PCM8, 0);
        break;
    case 0x1C: /* 8-bit auto-init DMA output; no parameter bytes,
                * block size from 48h (or the DMA count) */
        sb_start_playback(c, 1, sb_block_length, SB_FMT_PCM8, 0);
        break;
    case 0x16: case 0x17: /* 2-bit ADPCM single-cycle, 17h with ref */
    case 0x74: case 0x75: /* 4-bit ADPCM single-cycle, 75h with ref */
    case 0x76: case 0x77: /* 2.6-bit ADPCM single-cycle, 77h with ref */
    case 0x1F: case 0x7D: case 0x7F: { /* ADPCM auto-init with ref;
                * no parameter bytes, block size from 48h/DMA count.
                * The game's SFX driver uses only 17h (2-bit with
                * reference, TC 0xBD = 14925 Hz decoded rate, DMA1
                * mode 49h, block 0x5BB+1 bytes); the rest are
                * implemented from the DSP command map and
                * unit-tested, not observed from the game. */
        int format = (cmd == 0x16 || cmd == 0x17 || cmd == 0x1F)
                         ? SB_FMT_ADPCM2
                     : (cmd == 0x74 || cmd == 0x75 || cmd == 0x7D)
                         ? SB_FMT_ADPCM4
                         : SB_FMT_ADPCM26;
        int auto_init = cmd == 0x1F || cmd == 0x7D || cmd == 0x7F;
        int reference = auto_init || (cmd & 1);
        static int adpcm_logged[3];
        if (!adpcm_logged[format - SB_FMT_ADPCM4]) {
            adpcm_logged[format - SB_FMT_ADPCM4] = 1;
            rt_log("sound: SB ADPCM command %02xh: %s-bit decode, "
                   "%s, %s, rate %u Hz", cmd,
                   format == SB_FMT_ADPCM2 ? "2"
                   : format == SB_FMT_ADPCM4 ? "4" : "2.6",
                   reference ? "reference byte" : "no reference",
                   auto_init ? "auto-init" : "single-cycle",
                   sb_sample_rate);
        }
        sb_start_playback(c, auto_init,
                          auto_init ? sb_block_length
                                    : (uint32_t)(params[0] |
                                                 (params[1] << 8)) + 1,
                          format, reference);
        break;
    }
    case 0x48: /* set DMA block size */
        sb_block_length = (uint32_t)(params[0] | (params[1] << 8)) + 1;
        break;
    case 0x40: /* time constant */
        sb_sample_rate = 1000000u / (256u - params[0]);
        break;
    case 0x41: /* SB16 output sample rate */
        sb_sample_rate = (unsigned)(params[0] << 8) | params[1];
        if (!sb_sample_rate) sb_sample_rate = 11025;
        break;
    case 0x10: /* direct 8-bit DAC */
        sb_pcm_level = ((int)params[0] - 128) / 128.0;
        sb_direct_dac_until_icount =
            c->icount + SB_DIRECT_DAC_HOLD_ICOUNTS;
        stat_direct_dac++;
        break;
    case 0xD0: sb_halted = 1; break;
    case 0xD4: /* continue DMA */
        sb_halted = 0;
        sb_next_sample_icount = c->icount;
        sb_pull_next_check(c);
        break;
    case 0xDA: sb_auto_init = 0; break; /* exit auto-init after block */
    case 0xD1: sb_speaker_on = 1; break;
    case 0xD3: sb_speaker_on = 0; break;
    case 0xE1: sb_queue(3); sb_queue(1); break; /* DSP version 3.01 */
    case 0xE0: sb_queue((uint8_t)~params[0]); break;
    case 0xE2: { /* DMA identification: DSP DMA-writes the byte to guest
                  * memory through the programmed channel, then IRQs.
                  * The game programs DMA1 addr/count=2/mode 45h and
                  * sends E2 06 E2 6B during SOUNDER init. */
        DmaChannel *ch = &dma_chan[sb_dma_channel()];
        uint32_t linear = ((uint32_t)ch->page << 16) | ch->addr;
        c->mem[linear & 0xFFFFF] = params[0];
        ch->addr = (uint16_t)(ch->addr + ((ch->mode & 0x20) ? -1 : 1));
        if (ch->count == 0) dma_status_tc |= (uint8_t)(1u << sb_dma_channel());
        else ch->count--;
        sb_raise_irq();
        break;
    }
    case 0xE3: { /* copyright string */
        const char *text = "COPYRIGHT (C) CREATIVE TECHNOLOGY LTD, 1992.";
        for (const char *t = text; *t; t++) sb_queue((uint8_t)*t);
        break;
    }
    case 0xE4: sb_test_register = params[0]; break; /* write test reg */
    case 0xE8: sb_queue(sb_test_register); break;   /* read test reg */
    case 0xD8: sb_queue(sb_speaker_on ? 0xFF : 0x00); break;
    case 0xF2: sb_raise_irq(); break;
    default:
        stat_sb_unknown_cmd++;
        rt_log("sound: unhandled SB DSP command %02xh", cmd);
        break;
    }
}

static int sb_params_for(uint8_t cmd)
{
    switch (cmd) {
    /* 1Ch/1Fh/7Dh/7Fh auto-init take no parameters (48h sets the
     * block size); treating them as 2-parameter commands would
     * swallow the next two DSP writes. */
    case 0x14: case 0x48: case 0x41:
    case 0x16: case 0x17: case 0x74: case 0x75: case 0x76: case 0x77:
        return 2;
    case 0x40: case 0x10: case 0xE0: case 0x38: case 0xE2: case 0xE4:
        return 1;
    default: return 0;
    }
}

static void sb_dsp_write(Cpu *c, uint8_t value)
{
    if (sb_params_wanted > 0) {
        sb_params[sb_params_got++] = value;
        if (sb_params_got >= sb_params_wanted) {
            sb_params_wanted = 0;
            sb_dsp_command(c, sb_cmd, sb_params);
        }
        return;
    }
    sb_cmd = value;
    stat_sb_cmd[value]++;
    sb_params_got = 0;
    sb_params_wanted = sb_params_for(value);
    if (sb_params_wanted == 0) sb_dsp_command(c, value, sb_params);
}

/* Output decoded samples whose emulated time has arrived, fetching
 * a DMA byte whenever the previous byte's sub-samples run out.
 * The block IRQ fires on the sample tick after the last sample,
 * not when the last byte is fetched (for ADPCM those differ by up
 * to 3 sample periods).  A masked DMA channel stalls playback:
 * the DSP's DMA requests are simply not serviced. */
static void sb_advance(Cpu *c, uint64_t upto_icount)
{
    if (!sb_playing || sb_halted) return;
    DmaChannel *ch = &dma_chan[sb_dma_channel()];
    if (ch->masked) return;
    uint64_t sample_period =
        ICOUNTS_PER_SECOND / (sb_sample_rate ? sb_sample_rate : 11025);
    if (!sample_period) sample_period = 1;
    long guard = 0;
    while (sb_next_sample_icount <= upto_icount && guard++ < 1000000) {
        if (sb_sub_pos >= sb_sub_count) {
            if (sb_block_remaining == 0) { /* block finished */
                sb_raise_irq();
                if (!sb_auto_init) {
                    sb_playing = 0;
                    break;
                }
                sb_block_remaining = sb_block_length;
                if (sb_auto_ref) sb_ref_pending = 1;
                if (sb_block_remaining == 0) { sb_playing = 0; break; }
            }
            uint32_t linear = ((uint32_t)ch->page << 16) | ch->addr;
            uint8_t byte = c->mem[linear & 0xFFFFF];
            stat_sb_bytes_played++;
            sb_block_remaining--;
            ch->addr = (uint16_t)(ch->addr + ((ch->mode & 0x20) ? -1 : 1));
            if (ch->count == 0) {
                dma_status_tc |= (uint8_t)(1u << sb_dma_channel());
                /* 8237 auto-init (mode bit 4) reloads addr/count;
                 * independent of the DSP transfer mode. */
                if (ch->mode & 0x10) {
                    ch->addr = ch->addr0;
                    ch->count = ch->count0;
                }
            } else {
                ch->count--;
            }
            sb_sub_count = sb_expand_byte(byte);
            sb_sub_pos = 0;
        }
        sb_pcm_level = ((int)sb_subsamples[sb_sub_pos++] - 128) / 128.0;
        stat_sb_samples_played++;
        sb_next_sample_icount += sample_period;
    }
    if (guard >= 1000000) sb_next_sample_icount = upto_icount;
}

/* ---------------- PC speaker ---------------- */
static uint8_t speaker_port61;
static uint16_t speaker_pit2_divisor;
static double speaker_phase;

static double speaker_render_sample(void)
{
    if ((speaker_port61 & 0x03) != 0x03 || !speaker_pit2_divisor) return 0;
    double freq = 1193182.0 / speaker_pit2_divisor;
    speaker_phase += freq / SAMPLE_RATE;
    return (speaker_phase - floor(speaker_phase) < 0.5) ? 0.12 : -0.12;
}

/* ---------------- SS logo bulb power-on SFX (synthesized) ----------------
 * Chang remembers a power-on sound when the DOMO bulb lights in
 * the opening SS logo animation, but this copy of SS.EXE cannot
 * produce one: traced 2026-12-13, SS (frames ~0-2544; grey bulb
 * ~f1200, lightning f1250-1300, lit f1300-1350) opens only
 * SS.RSK/DOMO.RSK/DOMO3.RSK and makes zero sound-port accesses
 * (no OPL, no SB/DMA, no PC-speaker writes; WAV peak 0 through
 * f2700).  Its only speaker code (ss_5795) is a file-error beep,
 * and the SS.MIX filename strings in its data are never loaded
 * by any code path.  LIT.VOC is not the bulb sound either: it
 * appears only in GO.EXE's gameplay SFX table, is never opened
 * during the intro, and is all-zero (3113 bytes) in Chang's
 * copy, like 9 other VOC files -- the original sample data is
 * lost, so it cannot be replayed or honestly reconstructed.
 *
 * What follows is therefore an engine-synthesized approximation,
 * NOT the original sound: lightning crackle while the bolt
 * strikes the grey bulb, a descending zap chirp as it lights,
 * then a soft filament hum/ping while it glows.  Triggered once
 * when the SS module reaches the lightning frames; skipped if
 * the logo is skipped before then.  PAL_NO_BULB_SFX=1 disables
 * it (restoring the as-traced silence). */
#define BULB_TRIGGER_FRAME 1240
#define BULB_DURATION_SAMPLES (SAMPLE_RATE * 22 / 10) /* 2.2 s */
static int bulb_triggered;
static uint64_t bulb_start_sample;
static uint32_t bulb_noise_state = 0x2545F491u;
static double bulb_noise_lp, bulb_chirp_phase, bulb_hum_phase;

static int bulb_sfx_enabled(void)
{
    static int enabled = -1;
    if (enabled < 0)
        enabled = getenv("PAL_NO_BULB_SFX") == NULL;
    return enabled;
}

/* Called from sound_poll before rendering advances, so the
 * start sample is the current emulated time. */
static void bulb_maybe_trigger(Cpu *c)
{
    if (bulb_triggered || !bulb_sfx_enabled()) return;
    if (!c->module || strcmp(c->module->name, "SS") != 0) return;
    if (machine_frame_count() < BULB_TRIGGER_FRAME) return;
    bulb_triggered = 1;
    bulb_start_sample = c->icount * SAMPLE_RATE / ICOUNTS_PER_SECOND;
    rt_log("sound: bulb power-on SFX (synthesized approximation, "
           "PAL_NO_BULB_SFX=1 disables) at frame %llu",
           (unsigned long long)machine_frame_count());
}

static double bulb_render_sample(uint64_t sample_index)
{
    if (!bulb_triggered || sample_index < bulb_start_sample)
        return 0.0;
    uint64_t pos = sample_index - bulb_start_sample;
    if (pos >= BULB_DURATION_SAMPLES) return 0.0;
    double t = (double)pos / SAMPLE_RATE; /* seconds since trigger */

    /* Deterministic noise (own LCG: must not perturb OPL drums). */
    bulb_noise_state = bulb_noise_state * 1664525u + 1013904223u;
    double noise = ((bulb_noise_state >> 9) & 0x7FFF) / 16383.5 - 1.0;
    bulb_noise_lp += 0.18 * (noise - bulb_noise_lp);
    double crackle_hp = noise - bulb_noise_lp; /* bright hiss */

    double out = 0.0;
    if (t < 0.85) {
        /* Lightning crackle: irregular bursts, swelling toward
         * the strike.  Gate from a slower noise tap so bursts
         * last a few ms instead of chattering per-sample. */
        double gate_src = ((bulb_noise_state >> 24) & 0xFF) / 255.0;
        double gate = gate_src > 0.55 ? (gate_src - 0.55) / 0.45 : 0.0;
        double swell = 0.35 + 0.65 * (t / 0.85);
        out += crackle_hp * gate * swell * 0.16;
    }
    if (t >= 0.80 && t < 1.15) {
        /* Power-on zap: chirp sweeping 1600 -> 240 Hz with a
         * noise edge, decaying over ~0.35 s. */
        double u = (t - 0.80) / 0.35;
        double freq = 1600.0 * pow(240.0 / 1600.0, u);
        bulb_chirp_phase += freq / SAMPLE_RATE;
        double env = sin(M_PI * (u < 1.0 ? u : 1.0));
        out += sin(2.0 * M_PI * bulb_chirp_phase) * env * 0.10;
        out += crackle_hp * env * 0.05;
    }
    if (t >= 0.90) {
        /* Filament hum (120 + 240 Hz) and a soft glow ping,
         * swelling in then fading as the bulb zooms away. */
        double u = t - 0.90;
        bulb_hum_phase += 120.0 / SAMPLE_RATE;
        double env = (1.0 - exp(-u / 0.18)) * exp(-u / 0.85);
        out += (sin(2.0 * M_PI * bulb_hum_phase) * 0.045 +
                sin(4.0 * M_PI * bulb_hum_phase) * 0.020) * env;
        out += sin(2.0 * M_PI * 880.0 * u) * exp(-u / 0.35) * 0.035;
    }
    return out;
}

/* ---------------- rendering driver ---------------- */
/* Shared mix output stage, used by both sound_advance and the
 * sound_finish tail so the two can never diverge again.
 *
 * DC blocker: one-pole high-pass y = x - x[-1] + R*y[-1] with
 * R = exp(-2*pi*fc/fs), fc = 25 Hz (R = 0.99644).  25 Hz sits
 * below the lowest intentional content (rhythm BD/TOM floor at
 * 45 Hz, attenuated ~1 dB; musical fundamentals well above) yet
 * removes the steady DC from unipolar OPL waveforms with a
 * ~6 ms time constant, fast enough that note-onset DC steps do
 * not thump for long.  Lower (10 Hz) would let DC steps ring
 * ~16 ms; higher (50+ Hz) would eat bass-drum body.
 *
 * Gain/limiter: with DC removed the music is far quieter than
 * the old numbers suggested (stage1.wav: RMS 7971 -> 1660 at
 * 36000 scale, most of the old RMS was DC wander; music peak
 * ~9.8k), while a full-scale SB sample at the old 0.5 gain is
 * 18k -- SFX would sit ~20 dB over the music and its onset step
 * alone drove the limiter to 29882.  So the scale rises to
 * 40000 (+3.1 dB vs the old 28000; music peak ~11k) and the SB
 * gain drops to 0.35 (full-scale SFX 14k, still clearly over
 * the music without swamping it); PC speaker 0.12 -> 4.8k.
 * Coincident music+SFX peaks can still exceed full scale; a
 * soft knee at 0.70 FS (tanh approach to 1.0) absorbs them
 * without the harsh harmonics of the old hard clamp (2.0%
 * clipped samples in smoke700.wav).  Limiter engagement is
 * counted for the stats dump.
 *
 * SB level: contributed only while DMA playback is live or the
 * direct-DAC hold window is open, through a ~1.5 ms gate slew
 * (no click on speaker on/off or block start/end); when neither
 * is live the held level itself decays to zero with a 5 ms time
 * constant instead of lingering as DC. */
#define MIX_OUTPUT_SCALE 40000.0
#define MIX_LIMIT_KNEE 0.70
static double mix_dc_prev_in, mix_dc_prev_out;
static double mix_sb_gate;
static int mix_sb_tail_decay; /* sound_finish: no Cpu, decay SB */
static unsigned long long stat_mix_limited, stat_mix_samples;

static int16_t mix_render_sample(uint64_t sample_index)
{
    double mix = opl_render_sample() + speaker_render_sample() +
                 bulb_render_sample(sample_index);
    uint64_t now_icount =
        sample_index * ICOUNTS_PER_SECOND / SAMPLE_RATE;
    int sb_live = !mix_sb_tail_decay &&
                  ((sb_playing && !sb_halted) ||
                   now_icount < sb_direct_dac_until_icount);
    if (!sb_live) {
        /* exp(-1/(0.005*44100)) = 0.99548 per sample. */
        sb_pcm_level *= 0.99548;
        if (fabs(sb_pcm_level) < 0.0001) sb_pcm_level = 0;
    }
    double gate_target = (sb_speaker_on && sb_live) ? 1.0 : 0.0;
    /* 1-exp(-1/(0.0015*44100)) = 0.0150 per sample. */
    mix_sb_gate += (gate_target - mix_sb_gate) * 0.0150;
    mix += sb_pcm_level * 0.35 * mix_sb_gate;
    double y = mix - mix_dc_prev_in + 0.99644 * mix_dc_prev_out;
    mix_dc_prev_in = mix;
    mix_dc_prev_out = y;
    double v = y * (MIX_OUTPUT_SCALE / 32768.0);
    double a = fabs(v);
    if (a > MIX_LIMIT_KNEE) {
        stat_mix_limited++;
        v = copysign(MIX_LIMIT_KNEE +
                     (1.0 - MIX_LIMIT_KNEE) *
                         tanh((a - MIX_LIMIT_KNEE) /
                              (1.0 - MIX_LIMIT_KNEE)),
                     v);
    }
    stat_mix_samples++;
    long out = lrint(v * 32768.0);
    if (out > 32767) out = 32767;
    if (out < -32768) out = -32768;
    if (wav_file) {
        if (out) wav_nonzero++;
        if (labs(out) > wav_peak) wav_peak = (int)labs(out);
    }
    return (int16_t)out;
}

static void sound_advance(Cpu *c, uint64_t upto_icount)
{
    uint64_t target = upto_icount * SAMPLE_RATE / ICOUNTS_PER_SECOND;
    if (!sound_rendering() || target <= samples_rendered) {
        /* Timing only (or nothing to render): advance DMA/IRQ
         * state without synthesis.  When rendering, DMA is
         * stepped per output sample below instead -- advancing
         * it to upto_icount first would freeze sb_pcm_level at
         * the chunk-end value for the whole chunk. */
        sb_advance(c, upto_icount);
        if (target > samples_rendered) samples_rendered = target;
        return;
    }
    static int16_t buffer[2048];
    while (samples_rendered < target) {
        uint64_t chunk = target - samples_rendered;
        if (chunk > 2048) chunk = 2048;
        for (uint64_t i = 0; i < chunk; i++) {
            /* Step DMA PCM at its own emulated rate, not once per chunk. */
            sb_advance(c, (samples_rendered + i) * ICOUNTS_PER_SECOND / SAMPLE_RATE);
            buffer[i] = mix_render_sample(samples_rendered + i);
        }
        if (wav_file) {
            fwrite(buffer, sizeof(int16_t), (size_t)chunk, wav_file);
            wav_samples += chunk;
        }
        sdl_audio_queue(buffer, chunk);
        samples_rendered += chunk;
    }
}

/* ---------------- MPU-401 UART -> host MIDI out ----------------
 * PRINCE2 music device GM/MT-32 (Type 41/40) loads MMPU401.DRV,
 * which resets the MPU-401 (FFh), enters UART mode (3Fh), waits
 * for the FEh ACK, then polls status port 331h (bit6 = output
 * ready, bit7 = input pending) and streams raw MIDI bytes to
 * data port 330h (analysis/MIDI_RETRODOS.md 1.6, disassembly
 * proven).  We emulate exactly that UART surface and forward the
 * assembled messages to the host: on Windows via WinMM midiOut,
 * device chosen by name substring from RETRODOS_MIDI_DEVICE
 * (RetroDOS F2 setting; PRINCE2_MIDI_DEVICE overrides), empty =
 * MIDI Mapper, "None" = silent.  Name-not-ID and explicit
 * fallback logging follow the otvdm lesson: USB device IDs drift
 * with plug order, and silently picking the wrong device is the
 * failure mode Chang hit with SESSION/SC-8850.  On non-Windows
 * builds messages are counted (and optionally dumped raw via
 * PAL_MIDI_DUMP=FILE) so headless runs can verify the stream.
 * Broderbund's custom SysEx (F0 00 00 34 ...) is dropped unless
 * RETRODOS_MIDI_SYSEX=1; standard SysEx is forwarded. */
#ifdef _WIN32
#include <windows.h>
#include <mmsystem.h>
static HMIDIOUT mpu_out;
#endif
static int mpu_opened;          /* backend open attempted */
static int mpu_silent;          /* None / open failed / non-Windows */
static uint8_t mpu_rx[16];      /* ACK bytes waiting for guest read */
static int mpu_rx_head, mpu_rx_tail;
static uint8_t mpu_running;     /* running status */
static uint8_t mpu_msg[3];
static int mpu_have, mpu_need;
static uint8_t mpu_sysex[4096];
static int mpu_sysex_len;       /* >0 while collecting, incl. F0 */
static FILE *mpu_dump;
static unsigned long long stat_mpu_bytes, stat_mpu_msgs, stat_mpu_noteon,
    stat_mpu_sysex, stat_mpu_sysex_dropped, stat_mpu_cmds;
static char mpu_chosen_name[128] = "(not opened)"; /* full WinMM name */
/* Hanging-note watchdog (Chang 2026-12-13): PAL's music sequencer
 * is ticked from the game loop, so while a dialogue box waits for
 * Space the stream stops mid-note and an external module (SC-8850)
 * drones the last note forever.  Track active notes; if no MIDI
 * byte arrives for PAL_MIDI_HANG_MS (default 3000 ms of guest
 * time, 0 disables) while notes are active, release them
 * (pedal up + note-offs + CC123).  When the player advances the
 * dialogue the sequencer resumes and re-triggers normally. */
static uint8_t mpu_active[16][128];
static uint8_t mpu_pedal[16];
static uint64_t mpu_last_icount;   /* guest time of last MIDI byte */
static uint64_t mpu_now_icount;    /* updated by poll/port write */
static uint64_t mpu_max_gap;       /* longest inter-byte gap, icounts */
static unsigned long long stat_mpu_hangfix;


/* Host MIDI scheduler (Chang 2026-12-13, option-wait lag): guest
 * time is correct in dialogue/option waits (headless trace: tick
 * median 130 ms guest, max note gap 260 ms while waiting), but
 * delivery was coupled to guest execution bursts and wall-pacing
 * sleeps on the emulation thread, so tempo still felt laggy on
 * the SC-8850.  Decouple: messages are queued with their guest
 * timestamp and a host thread delivers them on a wall-clock
 * schedule mapped from guest time (100 ms lead).  Wall pacing
 * allowance in MIDI mode is 200 ms so the queue stays fed.
 * PAL_MIDI_SCHED=0 restores direct delivery. */
#ifdef _WIN32
typedef struct {
    uint64_t guest_ms;
    uint16_t len;
    uint8_t data[3];
    uint8_t *sysex; /* heap copy when len > 3 */
} MpuSchedMsg;
#define MPU_SCHED_CAP 8192
static MpuSchedMsg mpu_sched_q[MPU_SCHED_CAP];
static unsigned mpu_sched_head, mpu_sched_tail;
static CRITICAL_SECTION mpu_sched_cs;
static HANDLE mpu_sched_event, mpu_sched_thread;
static volatile int mpu_sched_stop;
static int mpu_sched_on;
static unsigned long long stat_sched_enq, stat_sched_delivered,
    stat_sched_rebase, stat_sched_late_max, stat_sched_dropped;

static void mpu_deliver_short(const uint8_t *m, int len)
{
    if (mpu_silent || !mpu_out) return;
    DWORD v = m[0] | (len > 1 ? (DWORD)m[1] << 8 : 0) |
              (len > 2 ? (DWORD)m[2] << 16 : 0);
    midiOutShortMsg(mpu_out, v);
}
static void mpu_deliver_sysex(const uint8_t *m, int len)
{
    if (mpu_silent || !mpu_out) return;
    static uint8_t buf[4096];
    if (len > (int)sizeof buf) len = (int)sizeof buf;
    memcpy(buf, m, (size_t)len);
    MIDIHDR hdr;
    memset(&hdr, 0, sizeof hdr);
    hdr.lpData = (LPSTR)buf;
    hdr.dwBufferLength = (DWORD)len;
    if (midiOutPrepareHeader(mpu_out, &hdr, sizeof hdr) ==
        MMSYSERR_NOERROR) {
        midiOutLongMsg(mpu_out, &hdr, sizeof hdr);
        for (int i = 0; i < 200 && !(hdr.dwFlags & MHDR_DONE); i++)
            Sleep(1);
        midiOutUnprepareHeader(mpu_out, &hdr, sizeof hdr);
    }
}
static DWORD WINAPI mpu_sched_main(LPVOID unused)
{
    (void)unused;
    uint64_t anchor_guest = 0, anchor_wall = 0;
    while (!mpu_sched_stop) {
        MpuSchedMsg msg;
        int have = 0;
        EnterCriticalSection(&mpu_sched_cs);
        if (mpu_sched_head != mpu_sched_tail) {
            msg = mpu_sched_q[mpu_sched_head];
            have = 1;
        }
        LeaveCriticalSection(&mpu_sched_cs);
        if (!have) {
            WaitForSingleObject(mpu_sched_event, 20);
            continue;
        }
        uint64_t now = GetTickCount64();
        if (!anchor_wall || msg.guest_ms + 500 < anchor_guest ||
            msg.guest_ms > anchor_guest + 10000) {
            /* First message, guest fell far behind (pause/load),
             * or a long guest-time jump: rebase so this message
             * plays after the lead instead of bursting/piling. */
            anchor_guest = msg.guest_ms;
            anchor_wall = now;
            stat_sched_rebase++;
        }
        uint64_t deadline = anchor_wall +
            (msg.guest_ms - anchor_guest) + 100; /* lead ms */
        if (deadline > now) {
            DWORD wait = (DWORD)(deadline - now);
            if (wait > 10) wait = 10;
            WaitForSingleObject(mpu_sched_event, wait);
            continue; /* re-check stop/queue, then deliver */
        }
        EnterCriticalSection(&mpu_sched_cs);
        if (mpu_sched_head != mpu_sched_tail &&
            mpu_sched_q[mpu_sched_head].guest_ms == msg.guest_ms) {
            mpu_sched_head = (mpu_sched_head + 1) % MPU_SCHED_CAP;
        } else {
            have = 0; /* queue flushed under us */
        }
        LeaveCriticalSection(&mpu_sched_cs);
        if (!have) { free(msg.sysex); continue; }
        if (now > deadline && now - deadline > stat_sched_late_max)
            stat_sched_late_max = now - deadline;
        if (msg.sysex) {
            mpu_deliver_sysex(msg.sysex, msg.len);
            free(msg.sysex);
        } else {
            mpu_deliver_short(msg.data, msg.len);
        }
        stat_sched_delivered++;
    }
    return 0;
}
static void mpu_sched_start(void)
{
    const char *e = getenv("PAL_MIDI_SCHED");
    if (e && strcmp(e, "0") == 0) {
        rt_log("mpu401: MIDI scheduler disabled (PAL_MIDI_SCHED=0), "
               "direct delivery");
        return;
    }
    InitializeCriticalSection(&mpu_sched_cs);
    mpu_sched_event = CreateEventA(NULL, FALSE, FALSE, NULL);
    mpu_sched_stop = 0;
    mpu_sched_thread = CreateThread(NULL, 0, mpu_sched_main, NULL,
                                    0, NULL);
    if (mpu_sched_thread) {
        mpu_sched_on = 1;
        rt_log("mpu401: MIDI scheduler thread on (guest-timestamp "
               "queue, 100 ms lead; PAL_MIDI_SCHED=0 for direct)");
    } else {
        rt_log("mpu401: MIDI scheduler thread failed, direct delivery");
    }
}
static int mpu_sched_enqueue(const uint8_t *m, int len)
{
    if (!mpu_sched_on) return 0;
    MpuSchedMsg msg;
    memset(&msg, 0, sizeof msg);
    msg.guest_ms = mpu_now_icount / (ICOUNTS_PER_SECOND / 1000);
    msg.len = (uint16_t)len;
    if (len > 3) {
        msg.sysex = malloc((size_t)len);
        if (!msg.sysex) return 0;
        memcpy(msg.sysex, m, (size_t)len);
    } else {
        memcpy(msg.data, m, (size_t)len);
    }
    EnterCriticalSection(&mpu_sched_cs);
    unsigned next = (mpu_sched_tail + 1) % MPU_SCHED_CAP;
    if (next == mpu_sched_head) {
        LeaveCriticalSection(&mpu_sched_cs);
        free(msg.sysex);
        stat_sched_dropped++;
        return 1; /* dropped, counted; never block the guest */
    }
    mpu_sched_q[mpu_sched_tail] = msg;
    mpu_sched_tail = next;
    stat_sched_enq++;
    LeaveCriticalSection(&mpu_sched_cs);
    SetEvent(mpu_sched_event);
    return 1;
}
static void mpu_sched_stop_thread(void)
{
    if (!mpu_sched_on) return;
    mpu_sched_stop = 1;
    SetEvent(mpu_sched_event);
    WaitForSingleObject(mpu_sched_thread, 2000);
    CloseHandle(mpu_sched_thread);
    CloseHandle(mpu_sched_event);
    /* Free anything undelivered (exit tail). */
    EnterCriticalSection(&mpu_sched_cs);
    while (mpu_sched_head != mpu_sched_tail) {
        free(mpu_sched_q[mpu_sched_head].sysex);
        mpu_sched_head = (mpu_sched_head + 1) % MPU_SCHED_CAP;
    }
    LeaveCriticalSection(&mpu_sched_cs);
    DeleteCriticalSection(&mpu_sched_cs);
    mpu_sched_on = 0;
    rt_log("mpu401: scheduler enqueued %llu delivered %llu "
           "rebases %llu max-late %llu ms dropped %llu",
           stat_sched_enq, stat_sched_delivered, stat_sched_rebase,
           stat_sched_late_max, stat_sched_dropped);
}
#endif /* _WIN32 */

static int mpu_ci_contains(const char *hay, const char *needle)
{
    size_t n = strlen(needle);
    if (!n) return 1;
    for (const char *p = hay; *p; p++) {
        size_t i = 0;
        while (i < n && p[i] &&
               tolower((uint8_t)p[i]) == tolower((uint8_t)needle[i])) i++;
        if (i == n) return 1;
    }
    return 0;
}

static void mpu_open(void)
{
    if (mpu_opened) return;
    mpu_opened = 1;
    const char *dump = getenv("PAL_MIDI_DUMP");
    if (dump && dump[0]) {
        mpu_dump = fopen(dump, "wb");
        rt_log("mpu401: raw MIDI dump %s", dump);
    }
    const char *want = getenv("PRINCE2_MIDI_DEVICE");
    if (!want) want = getenv("RETRODOS_MIDI_DEVICE");
    if (!want) want = "";
    /* Explicit request log (2026-12-13 PAL/SC-8850 diagnosis): empty
     * means MIDI Mapper, so an external module stays dark unless F2
     * MIDI device row also names it. */
    rt_log("mpu401: MIDI device request \"%s\"%s", want,
           want[0] ? " (case-insensitive substring match)"
                   : " (empty = MIDI Mapper/system default; external "
                     "module will NOT sound)");
    if (mpu_ci_contains(want, "none") && strlen(want) == 4) {
        mpu_silent = 1;
        snprintf(mpu_chosen_name, sizeof mpu_chosen_name, "None (silent)");
        rt_log("mpu401: MIDI out disabled (device=None)");
        return;
    }
#ifdef _WIN32
    UINT n = midiOutGetNumDevs();
    UINT chosen = (UINT)-1; /* MIDI_MAPPER */
    char chosen_name[128] = "MIDI Mapper (system default)";
    for (UINT i = 0; i < n; i++) {
        MIDIOUTCAPSA caps;
        if (midiOutGetDevCapsA(i, &caps, sizeof caps) != MMSYSERR_NOERROR)
            continue;
        rt_log("mpu401: WinMM device %u: %s", i, caps.szPname);
        if (want[0] && chosen == (UINT)-1 &&
            mpu_ci_contains(caps.szPname, want)) {
            chosen = i;
            snprintf(chosen_name, sizeof chosen_name, "%s", caps.szPname);
        }
    }
    if (want[0] && chosen == (UINT)-1)
        rt_log("mpu401: WARNING device matching \"%s\" not found, "
               "falling back to MIDI Mapper", want);
    snprintf(mpu_chosen_name, sizeof mpu_chosen_name, "%s", chosen_name);
    MMRESULT r = midiOutOpen(&mpu_out, chosen, 0, 0, CALLBACK_NULL);
    if (r != MMSYSERR_NOERROR) {
        mpu_silent = 1;
        mpu_out = NULL;
        rt_log("mpu401: midiOutOpen(%s) failed error %u, MIDI silent",
               chosen_name, (unsigned)r);
        return;
    }
    mpu_live = 1;
    rt_log("mpu401: MIDI out -> %s (330h UART forwarding live; audio pacing sleep off, wall-clock pacing smooths MIDI)",
           chosen_name);
    mpu_sched_start();
#else
    mpu_silent = 1;
    snprintf(mpu_chosen_name, sizeof mpu_chosen_name,
             "(non-Windows, counted only; want \"%s\")", want);
    rt_log("mpu401: non-Windows build, MIDI counted%s (want \"%s\")",
           mpu_dump ? " + dumped" : "", want);
#endif
}

static void mpu_send_short(const uint8_t *m, int len)
{
    stat_mpu_msgs++;
    if (len == 3 && (m[0] & 0xF0) == 0x90 && m[2]) {
        if (mpu_active[m[0] & 0x0F][m[1] & 0x7F] < 255)
            mpu_active[m[0] & 0x0F][m[1] & 0x7F]++;
    } else if (len == 3 && ((m[0] & 0xF0) == 0x80 ||
               ((m[0] & 0xF0) == 0x90 && !m[2]))) {
        if (mpu_active[m[0] & 0x0F][m[1] & 0x7F])
            mpu_active[m[0] & 0x0F][m[1] & 0x7F]--;
    } else if (len == 3 && (m[0] & 0xF0) == 0xB0) {
        if (m[1] == 64) mpu_pedal[m[0] & 0x0F] = m[2] >= 64;
        if (m[1] == 120 || m[1] == 123)
            memset(mpu_active[m[0] & 0x0F], 0, 128);
    }
    { static int trace = -1;
      if (trace < 0) trace = getenv("PAL_MIDI_TRACE") != NULL;
      if (trace && len == 3 && ((m[0] & 0xF0) == 0x90 || (m[0] & 0xF0) == 0x80))
          rt_log("mpu401-trace guest_ms %llu frame %llu %02x %d %d",
                 (unsigned long long)(mpu_now_icount / (ICOUNTS_PER_SECOND / 1000)),
                 (unsigned long long)machine_frame_count(), m[0], m[1], m[2]); }
    if ((m[0] & 0xF0) == 0x90 && len == 3 && m[2]) {
        stat_mpu_noteon++;
        if (stat_mpu_noteon == 1)
            rt_log("mpu401: first note-on (ch %d note %d vel %d) -> %s",
                   (m[0] & 0x0F) + 1, m[1], m[2], mpu_chosen_name);
    }
    if (mpu_dump) fwrite(m, 1, (size_t)len, mpu_dump);
#ifdef _WIN32
    if (!mpu_sched_enqueue(m, len)) mpu_deliver_short(m, len);
#endif
}

static void mpu_send_sysex(const uint8_t *m, int len)
{
    stat_mpu_sysex++;
    const char *fwd = getenv("RETRODOS_MIDI_SYSEX");
    int custom = len > 1 && m[1] == 0x00; /* Broderbund 00 00 34.. */
    if (custom && !(fwd && strcmp(fwd, "1") == 0)) {
        stat_mpu_sysex_dropped++;
        return;
    }
    if (mpu_dump) fwrite(m, 1, (size_t)len, mpu_dump);
#ifdef _WIN32
    if (!mpu_sched_enqueue(m, len)) mpu_deliver_sysex(m, len);
#endif
}

static void mpu_watchdog(void)
{
    if (!mpu_opened || !mpu_last_icount) return;
    static long hang_ms = -1;
    if (hang_ms < 0) {
        const char *e = getenv("PAL_MIDI_HANG_MS");
        hang_ms = e ? atol(e) : 3000;
    }
    if (!hang_ms) return;
    uint64_t limit = (uint64_t)hang_ms * (ICOUNTS_PER_SECOND / 1000);
    if (mpu_now_icount - mpu_last_icount < limit) return;
    int released = 0;
    for (int ch = 0; ch < 16; ch++) {
        int any = 0;
        for (int n = 0; n < 128; n++) if (mpu_active[ch][n]) any = 1;
        if (!any && !mpu_pedal[ch]) continue;
        if (mpu_pedal[ch]) {
            uint8_t m[3] = { (uint8_t)(0xB0 | ch), 64, 0 };
            mpu_send_short(m, 3);
        }
        for (int n = 0; n < 128; n++) {
            if (!mpu_active[ch][n]) continue;
            uint8_t m[3] = { (uint8_t)(0x80 | ch), (uint8_t)n, 0 };
            mpu_send_short(m, 3);
            released++;
        }
        uint8_t m[3] = { (uint8_t)(0xB0 | ch), 123, 0 };
        mpu_send_short(m, 3);
    }
    if (released) {
        stat_mpu_hangfix++;
        rt_log("mpu401: dialogue-pause watchdog released %d hanging "
               "note(s) after %llu ms without MIDI bytes",
               released, (unsigned long long)
               ((mpu_now_icount - mpu_last_icount) /
                (ICOUNTS_PER_SECOND / 1000)));
    }
    /* Do not re-fire until the guest streams again. */
    mpu_last_icount = mpu_now_icount;
}

static void mpu_data_write(uint8_t v)
{
    mpu_open();
    if (mpu_last_icount && mpu_now_icount > mpu_last_icount &&
        mpu_now_icount - mpu_last_icount > mpu_max_gap)
        mpu_max_gap = mpu_now_icount - mpu_last_icount;
    mpu_last_icount = mpu_now_icount;
    stat_mpu_bytes++;
    if (v >= 0xF8) { /* realtime: forward, does not disturb state */
        mpu_send_short(&v, 1);
        return;
    }
    if (mpu_sysex_len > 0) {
        if (mpu_sysex_len < (int)sizeof mpu_sysex)
            mpu_sysex[mpu_sysex_len++] = v;
        if (v == 0xF7) {
            mpu_send_sysex(mpu_sysex, mpu_sysex_len);
            mpu_sysex_len = 0;
        }
        return;
    }
    if (v & 0x80) {
        if (v == 0xF0) {
            mpu_sysex[0] = v;
            mpu_sysex_len = 1;
            mpu_running = 0;
            return;
        }
        if (v >= 0xF1) { /* system common */
            mpu_running = 0;
            mpu_msg[0] = v;
            mpu_have = 1;
            mpu_need = (v == 0xF2) ? 3 : (v == 0xF6 || v == 0xF7) ? 1 : 2;
            if (mpu_need == 1) mpu_send_short(mpu_msg, 1);
            return;
        }
        mpu_running = v;
        mpu_msg[0] = v;
        mpu_have = 1;
        mpu_need = ((v & 0xF0) == 0xC0 || (v & 0xF0) == 0xD0) ? 2 : 3;
        return;
    }
    if (!mpu_running && mpu_have == 0) return; /* stray data byte */
    if (mpu_have == 0) { mpu_msg[0] = mpu_running; mpu_have = 1; }
    if (mpu_have < 3) mpu_msg[mpu_have++] = v;
    if (mpu_have >= mpu_need) {
        mpu_send_short(mpu_msg, mpu_need);
        mpu_have = 0; /* running status persists */
    }
}

static void mpu_cmd_write(uint8_t v)
{
    mpu_open();
    stat_mpu_cmds++;
    if (v == 0xFF || v == 0x3F) { /* reset / UART mode */
        mpu_running = 0;
        mpu_have = 0;
        mpu_sysex_len = 0;
    }
    /* Every command is ACKed FEh; the driver polls status bit7
     * then reads the ACK from 330h. */
    mpu_rx[mpu_rx_tail] = 0xFE;
    mpu_rx_tail = (mpu_rx_tail + 1) & 15;
}

static uint8_t mpu_status_read(void)
{
    /* bit7: 0 = input pending; bit6: 0 = output ready. */
    return mpu_rx_head != mpu_rx_tail ? 0x00 : 0x80;
}

static uint8_t mpu_data_read(void)
{
    if (mpu_rx_head == mpu_rx_tail) return 0xFE;
    uint8_t v = mpu_rx[mpu_rx_head];
    mpu_rx_head = (mpu_rx_head + 1) & 15;
    return v;
}

static void mpu_close(void)
{
    if (!mpu_opened) return;
#ifdef _WIN32
    mpu_sched_stop_thread();
    if (!mpu_silent && mpu_out) {
        for (int ch = 0; ch < 16; ch++) { /* no stuck notes on exit */
            midiOutShortMsg(mpu_out, 0xB0 | ch | (123u << 8));
            midiOutShortMsg(mpu_out, 0xB0 | ch | (121u << 8));
        }
        midiOutReset(mpu_out);
        midiOutClose(mpu_out);
        mpu_out = NULL;
    }
#endif
    if (mpu_dump) { fclose(mpu_dump); mpu_dump = NULL; }
    rt_log("mpu401: device %s | bytes %llu msgs %llu noteon %llu sysex %llu "
           "(dropped custom %llu) cmds %llu", mpu_chosen_name,
           stat_mpu_bytes, stat_mpu_msgs, stat_mpu_noteon,
           stat_mpu_sysex, stat_mpu_sysex_dropped, stat_mpu_cmds);
    rt_log("mpu401: max inter-byte gap %llu ms, watchdog releases %llu",
           (unsigned long long)(mpu_max_gap / (ICOUNTS_PER_SECOND / 1000)),
           stat_mpu_hangfix);
}

/* ---------------- public interface ---------------- */
int sound_is_port(uint16_t port)
{
    return port <= 0x0F || (port >= 0x80 && port <= 0x8F) ||
           (port >= 0x220 && port <= 0x22F) || port == 0x388 || port == 0x389 || port == 0x330 || port == 0x331;
}

void sound_init(Cpu *c)
{
    (void)c;
    for (int i = 0; i < 4; i++) dma_chan[i].masked = 1;
    /* Card IRQ/DMA jumper defaults: base 220h / IRQ7 / DMA1, matching
     * AIR's SET.TXT ("Y13": SB 220h, IRQ table index 3 = IRQ7).
     * Milestone 2 battle tracing (work/m2battle/BATTLE_VOC.md)
     * confirmed the driver takes its IRQ from SET.TXT: with the old
     * SWD2 IRQ5 default VOC playback delivered only probe bytes,
     * with IRQ7 a battle played 48,433 bytes.
     * PAL_SB_IRQ=2|5|7|10 still overrides the IRQ (the guest can
     * also reprogram mixer reg 80h; base/DMA are not overridable). */
    sb_mixer_regs[0x80] = 0x02; /* IRQ5: AIR SETUP.VSK; IRQ7 broke OPEN far return, IRQ5 reaches D1.LMF (2026-12-13) */
    sb_mixer_regs[0x81] = 0x02; /* DMA1 */
    const char *irq = getenv("PAL_SB_IRQ");
    if (irq && irq[0]) {
        switch (atoi(irq)) {
        case 2: sb_mixer_regs[0x80] = 0x01; break;
        case 5: sb_mixer_regs[0x80] = 0x02; break;
        case 7: sb_mixer_regs[0x80] = 0x04; break;
        case 10: sb_mixer_regs[0x80] = 0x08; break;
        default:
            rt_log("sound: ignoring PAL_SB_IRQ=%s (want 2/5/7/10)", irq);
            break;
        }
    }
    rt_log("sound: SB base 220h IRQ%d DMA1 (PAL_SB_IRQ to override)",
           sb_irq_number_value());
    const char *audio = getenv("PAL_AUDIO");
    sdl_audio_wanted = audio && audio[0] && strcmp(audio, "0") != 0;
    const char *pacing = getenv("PAL_AUDIO_PACING");
    if (pacing && strcmp(pacing, "0") == 0) sdl_audio_pacing = 0;
    if (sdl_audio_wanted) sdl_audio_open();
    const char *path = getenv("PAL_WAV");
    if (path && path[0]) {
        snprintf(wav_path, sizeof(wav_path), "%s", path);
        wav_file = fopen(wav_path, "wb");
        if (!wav_file) {
            rt_log("sound: cannot open WAV capture %s", wav_path);
        } else {
            wav_write_header(0);
            rt_log("sound: WAV capture %s at %u Hz mono 16-bit (emulated time)",
                   wav_path, SAMPLE_RATE);
        }
    }
}

void sound_poll(Cpu *c)
{
    mpu_now_icount = c->icount;
    mpu_watchdog();
    bulb_maybe_trigger(c);
    sound_advance(c, c->icount);
}

int sound_irq_pending(void)
{
    return sb_irq_asserted && !sb_irq_delivered_flag;
}
int sound_irq_number(void) { return sb_irq_number_value(); }
void sound_irq_delivered(void) { sb_irq_delivered_flag = 1; }

uint64_t sound_next_irq_icount(void)
{
    if (!sb_playing || sb_halted ||
        dma_chan[sb_dma_channel()].masked)
        return 0;
    uint64_t sample_period =
        ICOUNTS_PER_SECOND / (sb_sample_rate ? sb_sample_rate : 11025);
    if (!sample_period) sample_period = 1;
    /* Sample ticks until the completion tick: queued sub-samples
     * plus the expansion of every unfetched byte (a pending
     * reference byte yields 1 sample, not a full expansion). */
    uint64_t ticks = (uint64_t)(sb_sub_count - sb_sub_pos);
    if (sb_block_remaining) {
        uint64_t bytes = sb_block_remaining;
        if (sb_ref_pending) {
            ticks += 1 + (bytes - 1) * (uint64_t)sb_samples_per_byte();
        } else {
            ticks += bytes * (uint64_t)sb_samples_per_byte();
        }
    }
    return sb_next_sample_icount + ticks * sample_period;
}

void sound_set_speaker(Cpu *c, uint8_t port61)
{
    sound_advance(c, c->icount);
    speaker_port61 = port61;
    stat_speaker_wr++;
    if ((port61 & 0x03) == 0x03) stat_speaker_on_wr++;
}
void sound_set_pit2_divisor(uint16_t divisor)
{
    speaker_pit2_divisor = divisor;
}

int sound_port_read(Cpu *c, uint16_t port, uint8_t *value)
{
    if (!sound_is_port(port)) return 0;
    sound_advance(c, c->icount);
    /* ISA I/O cycle ~1us.  The guest's AdLib probe delays by reading
     * status 238 times after starting timer 1 and expects overflow
     * (80us); charging bus time is what makes that delay real in
     * emulated time (the icount model alone charges ~2/read). */
    c->icount += ICOUNTS_PER_SECOND / 1000000u;
    uint8_t result = 0xFF;
    if (port == 0x330) {
        result = mpu_data_read();
    } else if (port == 0x331) {
        result = mpu_status_read();
    } else if (port == 0x388 || port == 0x228) {
        result = opl_status(c);
    } else if (port == 0x389 || port == 0x229) {
        result = 0xFF;
    } else if (port >= 0x220 && port <= 0x22F) {
        switch (port & 0x0F) {
        case 0x04: result = sb_mixer_regs[sb_mixer_addr]; break;
        case 0x0A: /* DSP read data */
            if (sb_read_head != sb_read_tail) {
                result = sb_read_queue[sb_read_head];
                sb_read_head = (sb_read_head + 1) & 15;
            }
            break;
        case 0x0C: result = 0x00; break; /* DSP write status: ready */
        case 0x0E: /* DSP read status; reading acknowledges 8-bit IRQ */
            result = sb_read_head != sb_read_tail ? 0x80 : 0x00;
            sb_irq_asserted = 0;
            sb_irq_delivered_flag = 0;
            break;
        default: result = 0xFF; break;
        }
    } else if (port <= 0x0F) { /* 8237 */
        if (port == 0x08) {
            result = dma_status_tc;
            dma_status_tc = 0;
        } else if (port < 0x08) {
            DmaChannel *ch = &dma_chan[port >> 1];
            uint16_t v = (port & 1) ? ch->count : ch->addr;
            result = dma_flipflop ? (uint8_t)(v >> 8) : (uint8_t)v;
            dma_flipflop ^= 1;
        } else {
            result = 0xFF;
        }
    } else { /* DMA page registers 80h-8Fh */
        result = 0xFF;
        for (int i = 0; i < 4; i++) {
            static const uint8_t page_port[4] = {0x87, 0x83, 0x81, 0x82};
            if (port == page_port[i]) result = dma_chan[i].page;
        }
    }
    note_port(c, 0, port, result);
    *value = result;
    return 1;
}

int sound_port_write(Cpu *c, uint16_t port, uint8_t value)
{
    if (!sound_is_port(port)) return 0;
    sound_advance(c, c->icount);
    c->icount += ICOUNTS_PER_SECOND / 1000000u; /* ISA I/O cycle, above */
    note_port(c, 1, port, value);
    mpu_now_icount = c->icount;
    if (port == 0x330) {
        mpu_data_write(value);
    } else if (port == 0x331) {
        mpu_cmd_write(value);
    } else if (port == 0x388 || port == 0x228) {
        opl_addr = value;
    } else if (port == 0x389 || port == 0x229) {
        opl_write_reg(c, opl_addr, value);
    } else if (port >= 0x220 && port <= 0x22F) {
        switch (port & 0x0F) {
        case 0x04: sb_mixer_addr = value; break;
        case 0x05: sb_mixer_regs[sb_mixer_addr] = value; break;
        case 0x06: /* DSP reset */
            if (value & 1) {
                sb_resetting = 1;
            } else if (sb_resetting) {
                sb_resetting = 0;
                sb_read_head = sb_read_tail = 0;
                sb_params_wanted = 0;
                sb_playing = 0;
                sb_pending_start = 0;
                sb_direct_dac_until_icount = 0;
                sb_format = SB_FMT_PCM8;
                sb_ref_pending = 0;
                sb_sub_count = sb_sub_pos = 0;
                adpcm_predictor = 128;
                adpcm_step_row = 0;
                sb_irq_asserted = 0;
                sb_irq_delivered_flag = 0;
                sb_queue(0xAA);
            }
            break;
        case 0x08: case 0x09: /* SB OPL address/data (228h/229h) */
            if ((port & 0x0F) == 0x08) opl_addr = value;
            else opl_write_reg(c, opl_addr, value);
            break;
        case 0x0C: sb_dsp_write(c, value); break;
        default: break;
        }
    } else if (port <= 0x0F) { /* 8237 */
        int was_masked = dma_chan[sb_dma_channel()].masked;
        stat_dma_wr[port]++;
        if (port < 0x08) {
            DmaChannel *ch = &dma_chan[port >> 1];
            uint16_t *reg = (port & 1) ? &ch->count : &ch->addr;
            if (!dma_flipflop) *reg = (uint16_t)((*reg & 0xFF00) | value);
            else *reg = (uint16_t)((*reg & 0x00FF) | (value << 8));
            dma_flipflop ^= 1;
            ch->addr0 = ch->addr;
            ch->count0 = ch->count;
        } else {
            switch (port) {
            case 0x08: break; /* command register: accepted */
            case 0x09: break; /* request register */
            case 0x0A: {      /* mask single channel */
                int ch = value & 3;
                dma_chan[ch].masked = (value & 0x04) != 0;
                break;
            }
            case 0x0B: dma_chan[value & 3].mode = value; break;
            case 0x0C: dma_flipflop = 0; break;
            case 0x0D: /* master clear */
                for (int i = 0; i < 4; i++) dma_chan[i].masked = 1;
                dma_flipflop = 0;
                dma_status_tc = 0;
                break;
            case 0x0E:
                for (int i = 0; i < 4; i++) dma_chan[i].masked = 0;
                break;
            case 0x0F:
                for (int i = 0; i < 4; i++)
                    dma_chan[i].masked = (value >> i) & 1;
                break;
            default: break;
            }
        }
        if (sb_pending_start && !dma_chan[sb_dma_channel()].masked) {
            sb_pending_start = 0;
            sb_playing = 1;
            sb_next_sample_icount = c->icount;
            sb_pull_next_check(c);
        } else if (sb_playing && was_masked &&
                   !dma_chan[sb_dma_channel()].masked) {
            /* Unmasking resumes a stalled block from now, not with
             * a catch-up burst for the masked interval. */
            sb_next_sample_icount = c->icount;
            sb_pull_next_check(c);
        }
    } else { /* DMA page registers */
        stat_dma_wr[16 + (port & 0x0F)]++;
        for (int i = 0; i < 4; i++) {
            static const uint8_t page_port[4] = {0x87, 0x83, 0x81, 0x82};
            if (port == page_port[i]) dma_chan[i].page = value;
        }
    }
    return 1;
}

static int sound_finished;
void sound_finish(uint64_t icount)
{
    if (sound_finished) return;
    sound_finished = 1;
    /* Render up to the final emulated time.  sb_advance only reads
     * guest memory through the real Cpu, which sound_poll already
     * advanced during the run; here we only flush the sample tail
     * computed from icount. */
    uint64_t target = icount * SAMPLE_RATE / ICOUNTS_PER_SECOND;
    if (sound_rendering() && target > samples_rendered) {
        /* No Cpu handy for DMA bytes; OPL/speaker tail through the
         * shared mix stage, with the SB level decaying out rather
         * than held (mix_sb_tail_decay). */
        static int16_t buffer[2048];
        mix_sb_tail_decay = 1;
        while (samples_rendered < target) {
            uint64_t chunk = target - samples_rendered;
            if (chunk > 2048) chunk = 2048;
            for (uint64_t i = 0; i < chunk; i++)
                buffer[i] = mix_render_sample(samples_rendered + i);
            if (wav_file) {
                fwrite(buffer, sizeof(int16_t), (size_t)chunk, wav_file);
                wav_samples += chunk;
            }
            sdl_audio_queue(buffer, chunk);
            samples_rendered += chunk;
        }
    }
    if (wav_file) {
        wav_write_header((uint32_t)(wav_samples * 2));
        fclose(wav_file);
        wav_file = NULL;
        rt_log("sound: WAV %s samples %llu duration %.3fs rate %u peak %d "
               "nonzero %llu (%.1f%%)", wav_path,
               (unsigned long long)wav_samples,
               (double)wav_samples / SAMPLE_RATE, SAMPLE_RATE, wav_peak,
               (unsigned long long)wav_nonzero,
               wav_samples ? 100.0 * (double)wav_nonzero / (double)wav_samples : 0.0);
    }
    mpu_close();
    sdl_audio_close();
    if (seq_log) { fclose(seq_log); seq_log = NULL; }
}

void sound_dump_stats(void)
{
    unsigned long long opl_wr = stat_port_wr[0x388] + stat_port_wr[0x228];
    rt_log("sound: opl addr-writes %llu data-writes %llu keyon-writes %llu "
           "keyon-edges %llu keyoff-writes %llu rhythm-triggers %llu",
           opl_wr, stat_port_wr[0x389] + stat_port_wr[0x229],
           stat_opl_keyon_wr, stat_opl_keyon_edge, stat_opl_keyoff_wr,
           stat_rhythm_triggers);
    unsigned long long sb_wr = 0, dma_wr = 0;
    for (int p = 0x220; p <= 0x22F; p++) sb_wr += stat_port_wr[p];
    for (int i = 0; i < 32; i++) dma_wr += stat_dma_wr[i];
    rt_log("sound: sb port-writes %llu dsp-cmds-unknown %llu dma-writes %llu "
           "sb-bytes-played %llu sb-irqs %llu direct-dac %llu speaker-writes %llu "
           "speaker-on-writes %llu",
           sb_wr, stat_sb_unknown_cmd, dma_wr, stat_sb_bytes_played,
           stat_sb_irqs, stat_direct_dac, stat_speaker_wr, stat_speaker_on_wr);
    rt_log("sound: mix samples %llu limiter-engaged %llu (%.3f%%) "
           "sdl-reprimes %u",
           stat_mix_samples, stat_mix_limited,
           stat_mix_samples
               ? 100.0 * (double)stat_mix_limited / (double)stat_mix_samples
               : 0.0,
           sdl_reprimes);
    rt_log("sound: sb-samples-played %llu adpcm4 bytes %llu samples %llu "
           "adpcm2.6 bytes %llu samples %llu adpcm2 bytes %llu samples %llu",
           stat_sb_samples_played,
           stat_adpcm_bytes[0], stat_adpcm_samples[0],
           stat_adpcm_bytes[1], stat_adpcm_samples[1],
           stat_adpcm_bytes[2], stat_adpcm_samples[2]);
    if (!getenv("PAL_SOUND_STATS")) return;
    for (int port = 0; port < 1024; port++)
        if (stat_port_rd[port] || stat_port_wr[port])
            rt_log("sound-stats port %04xh read %llu write %llu", port,
                   stat_port_rd[port], stat_port_wr[port]);
    for (int r = 0; r < 256; r++)
        if (stat_opl_reg_wr[r])
            rt_log("sound-stats opl-reg %02xh writes %llu", r, stat_opl_reg_wr[r]);
    for (int v = 0; v < 256; v++)
        if (stat_sb_cmd[v])
            rt_log("sound-stats sb-dsp-cmd %02xh count %llu", v, stat_sb_cmd[v]);
    for (int i = 0; i < 32; i++)
        if (stat_dma_wr[i])
            rt_log("sound-stats dma-reg %02xh writes %llu",
                   i < 16 ? i : 0x80 + (i - 16), stat_dma_wr[i]);
}

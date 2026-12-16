/* Host display and keyboard. With -DRUSTY_SDL: SDL3 window; the GPU path (gpu.c: decode and the F10
 * display filters as shaders) is the default, the CPU frame (video_render + filters.c in an SDL
 * renderer) is the fallback when no GPU device can be used, and RUSTY_RENDERER=cpu forces the CPU
 * path (RUSTY_RENDERER=gpu is the old spelling of the default). PC-98 key codes come from host keys.
 * Without RUSTY_SDL (tests, headless runs) all functions are empty. The 640x400 frame is shown at
 * 4:3 always (STRICT 4:3 RULE 2026-12-15; 16:10 retired), letterboxed with coffee 26,17,11 bars; RUSTY_SCALE sets the
 * window scale (default 2, so 1280x960). Sound goes to an SDL audio stream (the emulation keeps
 * about 70 ms queued, at most 0.2 s; RUSTY_MUTE=1 disables it). F5 saves and F4 loads a snapshot in
 * the current slot, F6/F7 select the slot (state.c), G or Caps Lock switches god mode, F8 sets MP
 * to max (cheats.c), F11 switches full screen.
 * P (keyboard) and Back/Select (gamepad) are the host pause (pc98.c): a press pauses at once and
 * shows PAUSE, the next press resumes. ESC is not intercepted: it goes to the game as a tap (TMix's
 * own pause/save menu, Rusty's own pause), with no host PAUSE over the game's menu. Gamepads (SDL3
 * gamepad API, hot plug) press the same PC-98 keys: D-pad and left stick = arrows, A (south) = Z
 * (jump), X (west) = X (whip), Y (north) = Z+X (special weapon, both keys in the same frame),
 * B (east) + left/right = run (the game runs on up+left / up+right), Start = Return,
 * Back/Select = pause (above), RB/LB = F1/F3 (game speed faster/slower; F2 resets the speed). Messages (display_message: missing
 * ROMs, saves, god mode, MP max, game speed, gamepads) are drawn over the game frame with the SDL
 * debug font for some seconds on the CPU path, and shown in the window title on the GPU path (not
 * in frame dumps); a fatal error also opens a message window (display_fatal).
 * The host mouse feeds the KOEI INT 33h state (bios.c): motion and buttons are mapped from window
 * coordinates through the letterbox (CPU renderer logical presentation, or the GPU viewport) to
 * guest 640x400, left = btnA, right = btnB, with press/release counts and positions as the driver
 * records them. The software cursor (AL01/02 show count, AL09/0ah masks, hotspot) is a host overlay:
 * drawn into a copy of the CPU frame before upload, and by the present shader on the GPU path; guest
 * VRAM is never touched, so there is no background save/restore and dumps stay cursor-free. The OS
 * cursor is hidden while the guest cursor is shown inside the window, and shown otherwise. A button
 * press in the letterbox bars is ignored; leaving the window releases both buttons.
 * Test hooks (frame = display_frame calls, which keep counting while paused): RUSTY_TEST_KEYS=
 * "frame:KEY,..." (KEY = P, ESC, F1, F2, F3, F8, F10, F12, Z, X, RETURN) pushes real SDL key events, and
 * RUSTY_SCREENSHOT="frame:path.ppm,..." writes the presented window (CPU path; with RUSTY_FAST only
 * the screenshot frames are rendered, so a dummy-driver run can check keys, filters and 4:3).
 * RUSTY_TEST_MOUSE="frame:x,y,btn;..." (guest coordinates, btn bit0=left/btnA, bit1=right/btnB)
 * pushes real SDL mouse motion/button events at those frames.
 */
#include "rt.h"
#include "sound.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_MESSAGES 4
#define MESSAGE_SIZE 256

typedef struct {
    char text[MESSAGE_SIZE];
    int seconds;
    uint64_t until_ms;
} Message;

/* Waiting or shown messages; the time of a message starts when it is first drawn (it can come before the window). */
static Message messages[MAX_MESSAGES];
static int message_count;

void display_message(const char *text, int seconds)
{
    if (message_count == MAX_MESSAGES) {
        memmove(messages, messages + 1, sizeof(messages[0]) * (MAX_MESSAGES - 1));
        message_count--;
    }
    Message *message = &messages[message_count++];
    snprintf(message->text, sizeof(message->text), "%s", text);
    message->seconds = seconds;
    message->until_ms = 0;
}

/* The host pause overlay (pc98.c): PAUSE stays on screen while paused, unlike the timed messages.
 * The CPU renderer draws it (draw_pause), the GPU present shader draws it too (present.frag). */
static int pause_overlay;

void display_set_pause(int on)
{
    pause_overlay = on != 0;
}

int display_pause_shown(void)
{
    return pause_overlay;
}

static uint8_t key_down[128];
static uint8_t key_queue[32];
static int queue_head;
static int queue_tail;

int display_key_down(uint8_t code)
{
    return code < 128 && key_down[code];
}

int display_key_queued(uint8_t *code, int remove)
{
    if (queue_head == queue_tail) return 0;
    *code = key_queue[queue_head];
    if (remove) queue_head = (queue_head + 1) % 32;
    return 1;
}

void display_key_push(uint8_t code)
{
    if ((queue_tail + 1) % 32 != queue_head) {
        key_queue[queue_tail] = code;
        queue_tail = (queue_tail + 1) % 32;
    }
}

void display_key_set(uint8_t code, int down)
{
    if (code >= 128) return;
    /* Modifiers (SHIFT 70h, CAPS 71h, KANA 72h, GRPH 73h, CTRL 74h) only
     * update the key matrix; queueing them would block the INT 18h queue
     * head with a character-less code (name entry / Yes-No prompts). */
    if (down && !key_down[code] && !(code >= 0x70 && code <= 0x74) &&
        (queue_tail + 1) % 32 != queue_head) {
        key_queue[queue_tail] = code;
        queue_tail = (queue_tail + 1) % 32;
    }
    key_down[code] = (uint8_t)down;
}

/* A key held or released without a key press in the queue (after a load: input_after_load). */
void display_key_hold(uint8_t code, int down)
{
    if (code < 128) key_down[code] = (uint8_t)down;
}

/* Snapshot: the PC-98 keyboard (keys down and the key queue). */
void display_snapshot(StateStream *s)
{
    STATE(s, key_down);
    STATE(s, key_queue);
    STATE(s, queue_head);
    STATE(s, queue_tail);
}

#ifdef RUSTY_SDL
#include "filters.h"
#include "gpu.h"

#define SRC_W 640
#define SRC_H 400
#define FRAME_PERIOD_MS (1000.0 / 56.4206)

static SDL_Window *window;
static SDL_Renderer *renderer;
static SDL_Texture *texture_src;      /* 640x400, FILTER_NONE */
static SDL_Texture *texture_filtered; /* 1280x800, the F10 filters */
static SDL_AudioStream *audio;
static unsigned long audio_put_frames, audio_dropped_frames;
static int audio_peak;
static unsigned audio_stat_calls;
static int gpu_output;
static int filter_mode = FILTER_NONE;
static uint8_t filtered[1280 * 800 * 3];
static uint8_t previous_src[SRC_W * SRC_H * 3];
static int texture_mode = -1; /* the filter mode the textures hold, -1 = nothing yet */

#define PC98_RETURN 0x1C
#define PC98_Z 0x29
#define PC98_X 0x2A
#define PC98_UP 0x43
#define PC98_LEFT 0x46
#define PC98_RIGHT 0x48
#define PC98_DOWN 0x4B
#define PC98_F1 0x62
#define PC98_F10 0x6B
#define STICK_THRESHOLD 16000
#define SOURCE_STICK (1u << 31)
#define SOURCE_RUN (1u << 30)

/* The gamepad inputs that hold each PC-98 key (a bit per button, SOURCE_STICK for the left stick): the key goes up
 * when the last one is released, so the D-pad and the stick (or A and Y, both Z) do not cancel each other. */
static uint32_t gamepad_sources[128];
static int run_button;

#define TEXT_COLUMNS 78
#define LINE_HEIGHT 10.0f
#define TEXT_LEFT 8.0f

/* Game identity for the window title: the launcher passes
 * RETRO_GAME_TITLE / RETRO_GAME_ID; the compile-time default is set
 * per project in CMake (TMix / Rusty). Never hardcode one game here:
 * this runtime is shared, and TMix must not show "Rusty". */
#ifndef RETRO_GAME_NAME
#define RETRO_GAME_NAME "RetroPC98"
#endif
static const char *game_title(void)
{
    const char *t = getenv("RETRO_GAME_TITLE");
    if (t && *t) return t;
    t = getenv("RETRO_GAME_ID");
    if (t && *t) return t;
    return RETRO_GAME_NAME;
}

static int logical_height(void)
{
    return 480; /* 640x480 logical = 4:3 */
}


/* Drop expired messages (their time starts at the first frame that shows them); returns the count left. */
static int prune_messages(void)
{
    uint64_t now = SDL_GetTicks();
    int kept = 0;
    for (int i = 0; i < message_count; i++) {
        if (!messages[i].until_ms) messages[i].until_ms = now + (uint64_t)messages[i].seconds * 1000;
        if (messages[i].until_ms > now) messages[kept++] = messages[i];
    }
    message_count = kept;
    return kept;
}

/* The next line of text (at most TEXT_COLUMNS characters, broken at a space or a newline); returns its length and
 * sets *next to the start of the following line. */
static int next_line(const char *text, const char **next)
{
    int length = 0, space = -1;
    while (text[length] && text[length] != '\n' && length < TEXT_COLUMNS) {
        if (text[length] == ' ') space = length;
        length++;
    }
    if (text[length] && text[length] != '\n' && space > 0) length = space;
    *next = text + length + (text[length] == ' ' || text[length] == '\n');
    return length;
}

static void draw_messages(void)
{
    prune_messages();
    float y = 6.0f;
    SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_BLEND);
    for (int i = 0; i < message_count; i++) {
        const char *text = messages[i].text;
        while (*text) {
            const char *next;
            char line[TEXT_COLUMNS + 1];
            int length = next_line(text, &next);
            memcpy(line, text, (size_t)length);
            line[length] = 0;
            SDL_FRect box = {TEXT_LEFT - 4.0f, y - 1.0f, (float)length * 8.0f + 8.0f, LINE_HEIGHT};
            SDL_SetRenderDrawColor(renderer, 0, 0, 0, 200);
            SDL_RenderFillRect(renderer, &box);
            SDL_SetRenderDrawColor(renderer, 255, 255, 160, 255);
            SDL_RenderDebugText(renderer, TEXT_LEFT, y, line);
            y += LINE_HEIGHT;
            text = next;
        }
        y += 4.0f;
    }
}

static void draw_pause(void)
{
    if (!pause_overlay) return;
    float centre_y = (float)logical_height() / 2.0f;
    SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_BLEND);
    SDL_FRect box = {320.0f - 44.0f, centre_y - 12.0f, 88.0f, 24.0f};
    SDL_SetRenderDrawColor(renderer, 0, 0, 0, 200);
    SDL_RenderFillRect(renderer, &box);
    SDL_SetRenderDrawColor(renderer, 255, 255, 160, 255);
    /* The debug font is 8x8: draw PAUSE three times, offset by a pixel, for a bolder look. */
    SDL_RenderDebugText(renderer, 320.0f - 20.0f, centre_y - 4.0f, "PAUSE");
    SDL_RenderDebugText(renderer, 320.0f - 19.0f, centre_y - 4.0f, "PAUSE");
    SDL_RenderDebugText(renderer, 320.0f - 20.0f, centre_y - 3.0f, "PAUSE");
}

void display_after_load(void)
{
    if (audio) SDL_ClearAudioStream(audio);
    texture_mode = -1; /* the loaded frame may differ from the texture even if it matches previous_src */
}

void display_fatal(const char *text)
{
    if (getenv("RUSTY_HEADLESS") || getenv("RUSTY_FAST")) return;
    SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, game_title(), text, window);
}

/* Host key -> PC-98 key code. Full main keyboard (大航海時代1 needs Y/N
 * and name entry; the old map only had arrows/Z/X/space/return, so the
 * Yes/No prompt was unanswerable). Arrows keep the tenkey-direction codes
 * the C-Lab games already use. Position mapping for punctuation follows
 * the PC-98 layout (@ [ ; : ]), not the host legend. */
/* Keyboard/mouse strategy games (KOEI + Kogado): real cursor keys
 * 3Ah-3Dh and every letter belongs to the game. */
static int is_koukai_game(void)
{
    static const char *const ids[] = {
        "KOUKAI1", "KOUKAI2", "PD2D", "TAIKOU2", "TEK", "KOURYUUKI",
        "LIBERTY", "BANDIT", "KHAN", "SAN", "MACROSS", "MAHJONG", 0};
    const char *id = getenv("RETRO_GAME_ID");
    if (!id) return 0;
    for (int i = 0; ids[i]; i++)
        if (strcmp(id, ids[i]) == 0) return 1;
    return 0;
}

static int pc98_code(SDL_Scancode scancode)
{
    /* KOEI menus read the real cursor keys (3Ah-3Dh, mapped by the game to
     * 1Eh/1Dh/1Ch/1Fh); the C-Lab games use the tenkey-direction codes. */
    if (is_koukai_game()) {
        switch (scancode) {
        case SDL_SCANCODE_UP: return 0x3A;
        case SDL_SCANCODE_LEFT: return 0x3B;
        case SDL_SCANCODE_RIGHT: return 0x3C;
        case SDL_SCANCODE_DOWN: return 0x3D;
        default: break;
        }
    }
    switch (scancode) {
    case SDL_SCANCODE_UP: return 0x43;
    case SDL_SCANCODE_DOWN: return 0x4B;
    case SDL_SCANCODE_LEFT: return 0x46;
    case SDL_SCANCODE_RIGHT: return 0x48;
    case SDL_SCANCODE_KP_8: return 0x43;
    case SDL_SCANCODE_KP_2: return 0x4B;
    case SDL_SCANCODE_KP_4: return 0x46;
    case SDL_SCANCODE_KP_6: return 0x48;
    case SDL_SCANCODE_1: return 0x01;
    case SDL_SCANCODE_2: return 0x02;
    case SDL_SCANCODE_3: return 0x03;
    case SDL_SCANCODE_4: return 0x04;
    case SDL_SCANCODE_5: return 0x05;
    case SDL_SCANCODE_6: return 0x06;
    case SDL_SCANCODE_7: return 0x07;
    case SDL_SCANCODE_8: return 0x08;
    case SDL_SCANCODE_9: return 0x09;
    case SDL_SCANCODE_0: return 0x0A;
    case SDL_SCANCODE_MINUS: return 0x0B;
    case SDL_SCANCODE_EQUALS: return 0x0C; /* PC-98 ^ key position */
    case SDL_SCANCODE_BACKSLASH: return 0x0D;
    case SDL_SCANCODE_BACKSPACE: return 0x0E;
    case SDL_SCANCODE_TAB: return 0x0F;
    case SDL_SCANCODE_Q: return 0x10;
    case SDL_SCANCODE_W: return 0x11;
    case SDL_SCANCODE_E: return 0x12;
    case SDL_SCANCODE_R: return 0x13;
    case SDL_SCANCODE_T: return 0x14;
    case SDL_SCANCODE_Y: return 0x15;
    case SDL_SCANCODE_U: return 0x16;
    case SDL_SCANCODE_I: return 0x17;
    case SDL_SCANCODE_O: return 0x18;
    case SDL_SCANCODE_P: return 0x19;
    case SDL_SCANCODE_LEFTBRACKET: return 0x1B;
    case SDL_SCANCODE_RETURN: return 0x1C;
    case SDL_SCANCODE_KP_ENTER: return 0x1C;
    case SDL_SCANCODE_A: return 0x1D;
    case SDL_SCANCODE_S: return 0x1E;
    case SDL_SCANCODE_D: return 0x1F;
    case SDL_SCANCODE_F: return 0x20;
    case SDL_SCANCODE_G: return 0x21;
    case SDL_SCANCODE_H: return 0x22;
    case SDL_SCANCODE_J: return 0x23;
    case SDL_SCANCODE_K: return 0x24;
    case SDL_SCANCODE_L: return 0x25;
    case SDL_SCANCODE_SEMICOLON: return 0x26;
    case SDL_SCANCODE_APOSTROPHE: return 0x27; /* PC-98 : key position */
    case SDL_SCANCODE_RIGHTBRACKET: return 0x28;
    case SDL_SCANCODE_Z: return 0x29;
    case SDL_SCANCODE_X: return 0x2A;
    case SDL_SCANCODE_C: return 0x2B;
    case SDL_SCANCODE_V: return 0x2C;
    case SDL_SCANCODE_B: return 0x2D;
    case SDL_SCANCODE_N: return 0x2E;
    case SDL_SCANCODE_M: return 0x2F;
    case SDL_SCANCODE_COMMA: return 0x30;
    case SDL_SCANCODE_PERIOD: return 0x31;
    case SDL_SCANCODE_SLASH: return 0x32;
    case SDL_SCANCODE_SPACE: return 0x34;
    case SDL_SCANCODE_LSHIFT: return 0x70;
    case SDL_SCANCODE_RSHIFT: return 0x70;
    case SDL_SCANCODE_LALT: return 0x73; /* GRPH */
    case SDL_SCANCODE_LCTRL: return 0x74;
    case SDL_SCANCODE_RCTRL: return 0x74;
    case SDL_SCANCODE_F1: return 0x62;
    case SDL_SCANCODE_F9: return 0x6A;
    case SDL_SCANCODE_F10: return 0x6B;
    default: return -1;
    }
}

/* Keyboard-driven games (KOUKAI1/2): every letter belongs to the game
 * (Y/N prompts, name entry), so the host G=godmode / P=pause shortcuts
 * must not swallow them. */
static int letters_belong_to_game(void)
{
    return is_koukai_game();
}

double display_audio_queued_seconds(void)
{
    if (!audio) return -1;
    return (double)SDL_GetAudioStreamQueued(audio) / (4.0 * sound_output_rate());
}

void display_audio(const int16_t *samples, int frames)
{
    if (!audio) return;
    for (int i = 0; i < frames * 2; i++) {
        int v = samples[i] < 0 ? -samples[i] : samples[i];
        if (v > audio_peak) audio_peak = v;
    }
    int queued = SDL_GetAudioStreamQueued(audio);
    int limit = (int)(sound_output_rate() * 4); /* 1 second of stereo s16 */
    if (queued > limit) {
        /* The device is not draining (wrong/paused device): drop the stale queue and
         * resume instead of silently discarding every new chunk forever. */
        rt_log("SDL audio: queue stuck at %d bytes, clearing and resuming", queued);
        SDL_ClearAudioStream(audio);
        SDL_ResumeAudioStreamDevice(audio);
        audio_dropped_frames += (unsigned long)frames;
        return;
    }
    if (SDL_PutAudioStreamData(audio, samples, frames * 4)) audio_put_frames += (unsigned long)frames;
    else audio_dropped_frames += (unsigned long)frames;
    if (++audio_stat_calls % 600 == 0)
        rt_log("SDL audio stats: put %lu frames, dropped %lu, peak %d, queued %d bytes, paused %d",
               audio_put_frames, audio_dropped_frames, audio_peak, SDL_GetAudioStreamQueued(audio),
               SDL_AudioStreamDevicePaused(audio) ? 1 : 0);
}

/* Open the audio stream before any window/renderer/GPU work (display_init), so a renderer
 * failure can never silence the game: fix1 made the GPU path the default and open_audio sat
 * after it, so any GPU/renderer failure path returned before audio was opened, with no log
 * line to show it. Idempotent; every outcome is logged with the driver and device name. */
static void open_audio(void)
{
    if (audio) return;
    if (getenv("RUSTY_MUTE")) {
        rt_log("SDL audio: RUSTY_MUTE set (no sound)");
        return;
    }
    if (!SDL_InitSubSystem(SDL_INIT_AUDIO)) {
        rt_log("SDL audio init: %s (no sound)", SDL_GetError());
        return;
    }
    SDL_SetHint(SDL_HINT_AUDIO_DEVICE_SAMPLE_FRAMES, "1024");
    SDL_AudioSpec spec = {SDL_AUDIO_S16, 2, (int)sound_output_rate()};
    audio = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, 0, 0);
    if (!audio) {
        rt_log("SDL audio: %s (no sound)", SDL_GetError());
        return;
    }
    if (!SDL_ResumeAudioStreamDevice(audio)) rt_log("SDL audio resume: %s", SDL_GetError());
    sound_set_audio_output(1);
    const char *driver = SDL_GetCurrentAudioDriver();
    const char *device = SDL_GetAudioDeviceName(SDL_GetAudioStreamDevice(audio));
    rt_log("build RetroPC98 2026-12-15 KOUKAI1 engine (INT18 ASCII Yes/No fix; full host keyboard map; KOUKAI2 runtime base; CRT five params RETRO_CRT_* merged with KOEI software-cursor present shader, real glslc; Alt+Enter/F11; title identity)");
    { const CrtParams *crt = crt_params(); rt_log("CRT params: scan=%d curve=%d mask=%d glow=%d vignette=%d (RETRO_CRT_*)", crt->scan, crt->curve, crt->mask, crt->glow, crt->vignette); }
    rt_log("SDL audio: %d Hz stereo, driver %s, device %s", spec.freq, driver ? driver : "?",
           device ? device : "?");
}

/* The CPU filter workers: the frame is split into row bands (filters.h filter_apply_rows), one band
 * on the main thread and one per worker, so a filter costs about 1/(cores) of the single-thread
 * time. The pool is created on the first filtered frame; RUSTY_FILTER_THREADS=<n> sets the total
 * band count (1 = no workers). If thread creation fails the frame is filtered on the main thread. */
#define FILTER_WORKERS_MAX 7

typedef struct {
    SDL_Thread *thread;
    SDL_Semaphore *go;
    SDL_Semaphore *done;
    int mode;
    const uint8_t *src;
    uint8_t *dst;
    int dst_stride;
    int y0;
    int y1;
} FilterWorker;

static FilterWorker filter_workers[FILTER_WORKERS_MAX];
static int filter_worker_count = -1; /* -1 = pool not created yet */

static int filter_worker_main(void *data)
{
    FilterWorker *worker = data;
    for (;;) {
        SDL_WaitSemaphore(worker->go);
        filter_apply_rows(worker->mode, worker->src, SRC_W, SRC_H, worker->dst, worker->dst_stride,
                          worker->y0, worker->y1);
        SDL_SignalSemaphore(worker->done);
    }
    return 0;
}

static void create_filter_workers(void)
{
    int bands;
    const char *setting = getenv("RUSTY_FILTER_THREADS");
    if (setting) {
        bands = atoi(setting);
    } else {
        bands = SDL_GetNumLogicalCPUCores();
        if (bands > FILTER_WORKERS_MAX + 1) bands = FILTER_WORKERS_MAX + 1;
    }
    filter_worker_count = 0;
    for (int i = 0; i + 1 < bands && i < FILTER_WORKERS_MAX; i++) {
        FilterWorker *worker = &filter_workers[i];
        worker->go = SDL_CreateSemaphore(0);
        worker->done = SDL_CreateSemaphore(0);
        worker->thread = worker->go && worker->done ? SDL_CreateThread(filter_worker_main, "filter", worker) : 0;
        if (!worker->thread) break;
        filter_worker_count++;
    }
    rt_log("display: CPU filters on %d thread(s)", filter_worker_count + 1);
}

/* Filter src into dst (rows of dst_stride bytes), split over the worker pool. */
static void apply_filter(int mode, const uint8_t *src, uint8_t *dst, int dst_stride)
{
    if (filter_worker_count < 0) create_filter_workers();
    int bands = filter_worker_count + 1;
    if (bands == 1) {
        filter_apply_rows(mode, src, SRC_W, SRC_H, dst, dst_stride, 0, SRC_H);
        return;
    }
    for (int i = 0; i < filter_worker_count; i++) {
        FilterWorker *worker = &filter_workers[i];
        worker->mode = mode;
        worker->src = src;
        worker->dst = dst;
        worker->dst_stride = dst_stride;
        worker->y0 = SRC_H * (i + 1) / bands;
        worker->y1 = SRC_H * (i + 2) / bands;
        SDL_SignalSemaphore(worker->go);
    }
    filter_apply_rows(mode, src, SRC_W, SRC_H, dst, dst_stride, 0, SRC_H / bands);
    for (int i = 0; i < filter_worker_count; i++) SDL_WaitSemaphore(filter_workers[i].done);
}

static int open_cpu_renderer(void)
{
    renderer = SDL_CreateRenderer(window, 0);
    if (!renderer) {
        rt_log("SDL renderer: %s", SDL_GetError());
        return 0;
    }
    /* BUG 4 FIX: do NOT vsync. The game runs at the PC-98 rate 56.42 Hz
     * (FRAME_RATE 56.4206) and is paced to wall clock by the audio queue
     * (keep_to_wall_clock). A 60 Hz display vsync fights that pacing:
     * SDL_RenderPresent blocks up to a full 16.7 ms waiting for vsync, and
     * the 56.42-vs-60 mismatch repeats/skips frames (judder). With many
     * sprites a frame that overruns 16.7 ms misses a whole vsync slot, so
     * input feels delayed exactly when the screen is busy. Presenting
     * immediately (vsync off) shows each game frame at its own 56.42 Hz
     * pace with minimal latency; the cost is possible tearing, which is
     * far less noticeable than the judder/latency here. Override with
     * RUSTY_VSYNC=1 to re-enable vsync. */
    {
        const char *vsync = getenv("RUSTY_VSYNC");
        SDL_SetRenderVSync(renderer, (vsync && atoi(vsync) != 0) ? 1 : 0);
    }
    SDL_SetRenderLogicalPresentation(renderer, SRC_W, logical_height(), SDL_LOGICAL_PRESENTATION_LETTERBOX);
    texture_src = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGB24, SDL_TEXTUREACCESS_STREAMING, SRC_W, SRC_H);
    texture_filtered = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGB24, SDL_TEXTUREACCESS_STREAMING,
                                          2 * SRC_W, 2 * SRC_H);
    if (!texture_src || !texture_filtered) {
        rt_log("SDL texture: %s", SDL_GetError());
        return 0;
    }
    /* At 4:3 the 400 lines stretch to 480, so nearest would make uneven rows: linear evens them out
     * (the GPU path's sharp bilinear does the same job). Square pixels keep exact nearest. */
    SDL_SetTextureScaleMode(texture_src, SDL_SCALEMODE_LINEAR);
    SDL_SetTextureScaleMode(texture_filtered, SDL_SCALEMODE_LINEAR);
    rt_log("display: CPU frame with SDL renderer %s", SDL_GetRendererName(renderer));
    return 1;
}

static void parse_test_hooks(void);

int display_init(void)
{
    parse_test_hooks();
    /* F2 starting filter: every F10 mode selectable before launch (CPU path;
     * gpu.c reads the same RUSTY_FILTER for the GPU path). */
    const char *start_filter = getenv("RUSTY_FILTER");
    if (start_filter) {
        if (strcmp(start_filter, "original") == 0) filter_mode = FILTER_NONE;
        else if (strcmp(start_filter, "xbrz") == 0) filter_mode = FILTER_XBRZ;
        else if (strcmp(start_filter, "hqx") == 0) filter_mode = FILTER_HQX;
        else if (strcmp(start_filter, "supereagle") == 0) filter_mode = FILTER_SUPEREAGLE;
        else if (strcmp(start_filter, "crt") == 0) filter_mode = FILTER_CRT;
        else if (strcmp(start_filter, "scalefx") == 0) filter_mode = FILTER_SCALEFX;
    }
    /* STRICT 4:3 RULE: RUSTY_ASPECT / saved aspect=16:10 retired, ignored. */
    if (getenv("RUSTY_HEADLESS")) {
        if (!getenv("RUSTY_GPU_CHECK") || !SDL_Init(SDL_INIT_VIDEO)) return 0;
        gpu_output = gpu_init(0);
        return 0;
    }
    if (!SDL_Init(SDL_INIT_VIDEO)) {
        rt_log("SDL init failed: %s (headless)", SDL_GetError());
        open_audio(); /* audio does not need the video subsystem */
        return 0;
    }
    open_audio(); /* before window/GPU/renderer: their failures must not silence the game */
    int scale = getenv("RUSTY_SCALE") ? atoi(getenv("RUSTY_SCALE")) : 2;
    if (scale < 1) scale = 1;
    int win_w = getenv("RUSTY_WINDOW_W") ? atoi(getenv("RUSTY_WINDOW_W")) : SRC_W * scale;
    int win_h = getenv("RUSTY_WINDOW_H") ? atoi(getenv("RUSTY_WINDOW_H")) : logical_height() * scale;
    if (!getenv("RUSTY_WINDOW_W") && !getenv("RUSTY_WINDOW_H")) {
        /* STRICT 4:3 RULE: the window itself is 4:3 by default. Fit the
         * scale-derived size into the usable display area (minus title
         * bar) shrinking both axes together; never let the OS clamp one
         * axis and leave a non-4:3 window with in-window bars. */
        SDL_Rect usable = {0, 0, 0, 0};
        SDL_DisplayID disp = SDL_GetPrimaryDisplay();
        if (disp && SDL_GetDisplayUsableBounds(disp, &usable) &&
            usable.w > 0 && usable.h > 0) {
            int max_w = usable.w, max_h = usable.h - 48; /* title bar */
            if (max_h < 240) max_h = usable.h;
            int num = 4, den = 3;
            if (win_w > max_w || win_h > max_h) {
                win_h = max_h;
                win_w = win_h * num / den;
                if (win_w > max_w) { win_w = max_w; win_h = win_w * den / num; }
                rt_log("display: window fitted to usable area %dx%d (scale %d)",
                       win_w, win_h, scale);
            }
        }
    }
    char win_title[512];
    snprintf(win_title, sizeof(win_title), "%s (recompiled)", game_title());
    window = SDL_CreateWindow(win_title, win_w, win_h, SDL_WINDOW_RESIZABLE);
    if (!window) {
        rt_log("SDL window: %s (headless)", SDL_GetError());
        return 0;
    }
    /* The GPU path (shader filters, no per-frame CPU filter or texture upload) is the default;
     * RUSTY_RENDERER=cpu forces the CPU path, and any GPU failure falls back to it. */
    const char *choice = getenv("RUSTY_RENDERER");
    if (!choice || strcmp(choice, "cpu") != 0) gpu_output = gpu_init(window);
    if (gpu_output) {
        rt_log("display: GPU renderer (RUSTY_RENDERER=cpu for the CPU path)");
    } else if (!open_cpu_renderer()) {
        return 0;
    }
    rt_log("display: SDL window %dx%d (%s, scale %d)", win_w, win_h,
           "4:3", scale);
    rt_log("display: host mouse -> INT 33h (left=btnA, right=btnB, guest 640x400), software cursor overlay");
    if (!SDL_InitSubSystem(SDL_INIT_GAMEPAD)) rt_log("SDL gamepad: %s (no gamepads)", SDL_GetError());
    return 1;
}

static void gamepad_hold(uint8_t code, uint32_t source, int down)
{
    uint32_t before = gamepad_sources[code];
    uint32_t after = down ? before | source : before & ~source;
    gamepad_sources[code] = after;
    if (!before != !after) pc98_host_key(code, after != 0);
}

static int gamepad_button_keys(SDL_GamepadButton button, uint8_t *keys)
{
    switch (button) {
    case SDL_GAMEPAD_BUTTON_DPAD_UP: keys[0] = PC98_UP; return 1;
    case SDL_GAMEPAD_BUTTON_DPAD_DOWN: keys[0] = PC98_DOWN; return 1;
    case SDL_GAMEPAD_BUTTON_DPAD_LEFT: keys[0] = PC98_LEFT; return 1;
    case SDL_GAMEPAD_BUTTON_DPAD_RIGHT: keys[0] = PC98_RIGHT; return 1;
    case SDL_GAMEPAD_BUTTON_SOUTH: keys[0] = PC98_Z; return 1;
    case SDL_GAMEPAD_BUTTON_WEST: keys[0] = PC98_X; return 1;
    case SDL_GAMEPAD_BUTTON_NORTH: keys[0] = PC98_Z; keys[1] = PC98_X; return 2;
    case SDL_GAMEPAD_BUTTON_START: keys[0] = PC98_RETURN; return 1;
    /* Back/Select is the host pause, handled in handle_gamepad_button, not a PC-98 key. */
    case SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER: keys[0] = PC98_F1; return 1;
    case SDL_GAMEPAD_BUTTON_LEFT_SHOULDER: keys[0] = PC98_F10; return 1;
    default: return 0;
    }
}

/* Run: the game runs on up+left / up+right, so B with a horizontal direction also holds up. */
static void update_run(void)
{
    int horizontal = gamepad_sources[PC98_LEFT] || gamepad_sources[PC98_RIGHT];
    gamepad_hold(PC98_UP, SOURCE_RUN, run_button && horizontal);
}

static void handle_gamepad_button(const SDL_GamepadButtonEvent *event)
{
    if (event->button == SDL_GAMEPAD_BUTTON_BACK) {
        pc98_pause_key(event->down);
        return;
    }
    if (event->button == SDL_GAMEPAD_BUTTON_EAST) run_button = event->down;
    uint8_t keys[2];
    int count = gamepad_button_keys((SDL_GamepadButton)event->button, keys);
    for (int i = 0; i < count; i++) gamepad_hold(keys[i], 1u << event->button, event->down);
    update_run();
}

static void handle_gamepad_axis(const SDL_GamepadAxisEvent *event)
{
    if (event->axis == SDL_GAMEPAD_AXIS_LEFTX) {
        gamepad_hold(PC98_LEFT, SOURCE_STICK, event->value < -STICK_THRESHOLD);
        gamepad_hold(PC98_RIGHT, SOURCE_STICK, event->value > STICK_THRESHOLD);
    } else if (event->axis == SDL_GAMEPAD_AXIS_LEFTY) {
        gamepad_hold(PC98_UP, SOURCE_STICK, event->value < -STICK_THRESHOLD);
        gamepad_hold(PC98_DOWN, SOURCE_STICK, event->value > STICK_THRESHOLD);
    }
    update_run();
}

static void handle_gamepad_device(const SDL_GamepadDeviceEvent *event)
{
    if (event->type == SDL_EVENT_GAMEPAD_ADDED) {
        SDL_Gamepad *gamepad = SDL_OpenGamepad(event->which);
        rt_log("gamepad: %s", gamepad ? SDL_GetGamepadName(gamepad) : SDL_GetError());
        if (gamepad) {
            char text[MESSAGE_SIZE];
            snprintf(text, sizeof(text), "Gamepad connected: %s", SDL_GetGamepadName(gamepad));
            display_message(text, 3);
        }
        return;
    }
    SDL_Gamepad *gamepad = SDL_GetGamepadFromID(event->which);
    if (gamepad) SDL_CloseGamepad(gamepad);
    run_button = 0;
    for (int code = 0; code < 128; code++) {
        if (gamepad_sources[code]) gamepad_hold((uint8_t)code, gamepad_sources[code], 0);
    }
    rt_log("gamepad removed");
    display_message("Gamepad removed", 3);
}

/* The host mouse -> KOEI INT 33h (bios.c). Window coordinates map through the letterbox to
 * guest 640x400: on the CPU path SDL_RenderCoordinatesFromWindow gives logical coordinates
 * (640x480 at 4:3, so y scales 480->400); on the GPU path the present viewport is recomputed
 * the same way gpu.c letterboxes it. Returns 0 when the point is in the letterbox bars. */
static long display_frames;
static int mouse_in_window;
static int os_cursor_hidden;

static int window_to_guest(float window_x, float window_y, int *guest_x, int *guest_y)
{
    float x, y;
    *guest_x = 0;
    *guest_y = 0;
    if (!gpu_output && renderer) {
        if (!SDL_RenderCoordinatesFromWindow(renderer, window_x, window_y, &x, &y)) return 0;
        y = y * (float)SRC_H / (float)logical_height();
    } else {
        int width = 0, height = 0, pixel_width = 0, pixel_height = 0;
        SDL_GetWindowSize(window, &width, &height);
        SDL_GetWindowSizeInPixels(window, &pixel_width, &pixel_height);
        if (width <= 0 || height <= 0) return 0;
        /* The GPU viewport is in swapchain pixels; mouse events are in window
         * coordinates. Scale between them (HiDPI), then letterbox in pixels. */
        if (pixel_width > 0 && pixel_height > 0) {
            window_x *= (float)pixel_width / (float)width;
            window_y *= (float)pixel_height / (float)height;
            width = pixel_width;
            height = pixel_height;
        }
        float aspect = 4.0f / 3.0f;
        float view_w = (float)width, view_h = view_w / aspect;
        if (view_h > (float)height) {
            view_h = (float)height;
            view_w = view_h * aspect;
        }
        float view_x = ((float)width - view_w) / 2.0f;
        float view_y = ((float)height - view_h) / 2.0f;
        x = (window_x - view_x) / view_w * (float)SRC_W;
        y = (window_y - view_y) / view_h * (float)SRC_H;
    }
    int inside = x >= 0.0f && x < (float)SRC_W && y >= 0.0f && y < (float)SRC_H;
    *guest_x = x < 0.0f ? 0 : x >= (float)SRC_W ? SRC_W - 1 : (int)x;
    *guest_y = y < 0.0f ? 0 : y >= (float)SRC_H ? SRC_H - 1 : (int)y;
    return inside;
}

/* Inverse of window_to_guest (guest pixel centre), for RUSTY_TEST_MOUSE. */
static void guest_to_window(int guest_x, int guest_y, float *window_x, float *window_y)
{
    float logical_x = (float)guest_x + 0.5f;
    float logical_y = ((float)guest_y + 0.5f) * (float)logical_height() / (float)SRC_H;
    if (!gpu_output && renderer) {
        SDL_RenderCoordinatesToWindow(renderer, logical_x, logical_y, window_x, window_y);
        return;
    }
    int width = 0, height = 0, pixel_width = 0, pixel_height = 0;
    SDL_GetWindowSize(window, &width, &height);
    SDL_GetWindowSizeInPixels(window, &pixel_width, &pixel_height);
    float scale_x = pixel_width > 0 && width > 0 ? (float)pixel_width / (float)width : 1.0f;
    float scale_y = pixel_height > 0 && height > 0 ? (float)pixel_height / (float)height : 1.0f;
    if (pixel_width > 0 && pixel_height > 0) {
        width = pixel_width;
        height = pixel_height;
    }
    float aspect = 4.0f / 3.0f;
    float view_w = (float)width, view_h = view_w / aspect;
    if (view_h > (float)height) {
        view_h = (float)height;
        view_w = view_h * aspect;
    }
    *window_x = (((float)width - view_w) / 2.0f + ((float)guest_x + 0.5f) / (float)SRC_W * view_w) / scale_x;
    *window_y = (((float)height - view_h) / 2.0f + ((float)guest_y + 0.5f) / (float)SRC_H * view_h) / scale_y;
}

/* Direct-8255 bus mouse (PM2 and other direct-read games): the guest draws
 * its own cursor and reads deltas, so the host pointer is captured in SDL
 * relative mode while the window has focus (Alt+Tab / focus loss releases
 * it). RETRO_8255_MOUSE_MODE=absolute keeps absolute feeding. */
static int mouse_relative;
static float mouse_rel_acc_x, mouse_rel_acc_y;

static int want_relative_mouse(void)
{
    const char *mode = getenv("RETRO_8255_MOUSE_MODE");
    if (mode && strcmp(mode, "absolute") == 0) return 0;
    return mouse_8255_active() &&
           (SDL_GetWindowFlags(window) & SDL_WINDOW_INPUT_FOCUS) != 0;
}

static void handle_mouse_motion(const SDL_MouseMotionEvent *event)
{
    mouse_in_window = 1;
    if (mouse_relative) {
        int width = 0, height = 0;
        SDL_GetWindowSize(window, &width, &height);
        float aspect = 4.0f / 3.0f;
        float view_w = (float)width;
        if (view_w / aspect > (float)height) view_w = (float)height * aspect;
        float scale = view_w > 0 ? (float)SRC_W / view_w : 1.0f;
        mouse_rel_acc_x += event->xrel * scale;
        mouse_rel_acc_y += event->yrel * scale * (float)SRC_H / (float)SRC_W * aspect;
        int dx = (int)mouse_rel_acc_x, dy = (int)mouse_rel_acc_y;
        mouse_rel_acc_x -= (float)dx;
        mouse_rel_acc_y -= (float)dy;
        if (dx || dy) mouse_host_delta(dx, dy);
        mouse_host_button(0, (event->state & SDL_BUTTON_LMASK) != 0);
        mouse_host_button(1, (event->state & SDL_BUTTON_RMASK) != 0);
        return;
    }
    int guest_x, guest_y;
    window_to_guest(event->x, event->y, &guest_x, &guest_y);
    mouse_host_move(guest_x, guest_y);
    /* Reconcile with the event's button mask: a release outside the window (or a
     * missed event) must not leave a button stuck down in the guest. */
    mouse_host_button(0, (event->state & SDL_BUTTON_LMASK) != 0);
    mouse_host_button(1, (event->state & SDL_BUTTON_RMASK) != 0);
}

static void handle_mouse_button(const SDL_MouseButtonEvent *event)
{
    mouse_in_window = 1;
    int button = event->button == SDL_BUTTON_LEFT ? 0 : event->button == SDL_BUTTON_RIGHT ? 1 : -1;
    if (button < 0) return;
    int guest_x, guest_y;
    int inside = window_to_guest(event->x, event->y, &guest_x, &guest_y);
    if (event->down && !inside && !mouse_relative) return; /* a press in the letterbox bars is not a game click */
    if (!mouse_relative)
        mouse_host_move(guest_x, guest_y); /* the press/release position is where it happened */
    mouse_host_button(button, event->down);
    rt_log("mouse: btn%c %s at guest %d,%d (display frame %ld)", button == 0 ? 'A' : 'B',
           event->down ? "press" : "release", guest_x, guest_y, display_frames);
}

static void handle_mouse_leave(void)
{
    mouse_in_window = 0;
    mouse_host_release_all();
}

/* Hide the OS cursor only while the guest software cursor replaces it inside the
 * window; when the game hides its cursor (or the pointer leaves), the user keeps
 * a visible pointer. The guest position is not warped to the host pointer: AL04
 * parks it (OPEN: 639,399) until the first host motion, as on the real driver. */
static void update_os_cursor(void)
{
    MouseCursor cursor;
    mouse_cursor_state(&cursor);
    int want_rel = want_relative_mouse();
    if (want_rel != mouse_relative) {
        mouse_relative = want_rel;
        SDL_SetWindowRelativeMouseMode(window, mouse_relative);
        mouse_rel_acc_x = mouse_rel_acc_y = 0;
        rt_log("mouse: 8255 bus mouse %s", mouse_relative
                   ? "relative capture on (guest cursor, Alt+Tab releases)"
                   : "relative capture off");
    }
    int hide = (cursor.visible || mouse_8255_active()) && mouse_in_window;
    if (hide == os_cursor_hidden) return;
    os_cursor_hidden = hide;
    if (hide) SDL_HideCursor();
    else SDL_ShowCursor();
}

/* Draw the software cursor into a 640x400 RGB frame (a copy; guest VRAM and the
 * video_render buffer are untouched). Per pixel, as the driver computes it per
 * plane: (background AND and_mask) XOR xor_mask, XOR only on plane_mask planes.
 * On RGB that is: AND=1,XOR=0 transparent; AND=0,XOR=0 black; AND=0,XOR=1 white
 * (palette index 7 with the default plane mask 7); AND=1,XOR=1 invert. With
 * plane_mask 0 the XOR never applies, so AND=0 is black and AND=1 transparent.
 * Returns 1 when the cursor is visible. */
static int draw_cursor_overlay(uint8_t *frame)
{
    MouseCursor cursor;
    mouse_cursor_state(&cursor);
    if (!cursor.visible) return 0;
    for (int row = 0; row < 24; row++) {
        int y = cursor.y - cursor.hot_y + row;
        if (y < 0 || y >= SRC_H) continue;
        for (int col = 0; col < 24; col++) {
            int x = cursor.x - cursor.hot_x + col;
            if (x < 0 || x >= SRC_W) continue;
            int byte = row * 3 + col / 8;
            uint8_t bit = (uint8_t)(0x80 >> (col % 8));
            int and_bit = (cursor.and_mask[byte] & bit) != 0;
            int xor_bit = (cursor.xor_mask[byte] & bit) != 0 && cursor.plane_mask != 0;
            uint8_t *pixel = frame + ((size_t)y * SRC_W + (size_t)x) * 3;
            if (!and_bit) {
                pixel[0] = pixel[1] = pixel[2] = xor_bit ? 255 : 0;
            } else if (xor_bit) {
                pixel[0] = (uint8_t)~pixel[0];
                pixel[1] = (uint8_t)~pixel[1];
                pixel[2] = (uint8_t)~pixel[2];
            }
        }
    }
    return 1;
}

/* Test hooks: RUSTY_TEST_KEYS / RUSTY_SCREENSHOT, parsed in display_init. */
#define TEST_HOOKS_MAX 16
static struct { long frame; SDL_Scancode scancode; int done; } test_keys[TEST_HOOKS_MAX];
static int test_key_count;
static struct { long frame; int x, y, btn, done; } test_mouse[TEST_HOOKS_MAX];
static int test_mouse_count, test_mouse_btn;
static struct { long frame; char path[256]; int done; } screenshots[TEST_HOOKS_MAX];
static int screenshot_count;

static void parse_test_hooks(void)
{
    static const struct { const char *name; SDL_Scancode scancode; } names[] = {
        {"P", SDL_SCANCODE_P}, {"ESC", SDL_SCANCODE_ESCAPE}, {"F1", SDL_SCANCODE_F1},
        {"F2", SDL_SCANCODE_F2}, {"F3", SDL_SCANCODE_F3}, {"F8", SDL_SCANCODE_F8},
        {"F10", SDL_SCANCODE_F10}, {"F12", SDL_SCANCODE_F12}, {"Z", SDL_SCANCODE_Z},
        {"X", SDL_SCANCODE_X}, {"RETURN", SDL_SCANCODE_RETURN},
    };
    const char *text = getenv("RUSTY_TEST_KEYS");
    while (text && *text && test_key_count < TEST_HOOKS_MAX) {
        char *end;
        long frame = strtol(text, &end, 10);
        if (*end != ':') break;
        text = end + 1;
        for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
            size_t length = strlen(names[i].name);
            if (strncmp(text, names[i].name, length) == 0 &&
                (text[length] == ',' || text[length] == 0)) {
                test_keys[test_key_count].frame = frame;
                test_keys[test_key_count].scancode = names[i].scancode;
                test_keys[test_key_count].done = 0;
                test_key_count++;
                text += length;
                break;
            }
        }
        if (*text == ',') text++;
    }
    text = getenv("RUSTY_TEST_MOUSE");
    while (text && *text && test_mouse_count < TEST_HOOKS_MAX) {
        long frame; int x, y, btn, adv = 0;
        if (sscanf(text, "%ld:%d,%d,%d%n", &frame, &x, &y, &btn, &adv) != 4) break;
        test_mouse[test_mouse_count].frame = frame;
        test_mouse[test_mouse_count].x = x;
        test_mouse[test_mouse_count].y = y;
        test_mouse[test_mouse_count].btn = btn & 3;
        test_mouse[test_mouse_count].done = 0;
        test_mouse_count++;
        text += adv;
        if (*text == ';') text++;
    }
    text = getenv("RUSTY_SCREENSHOT");
    while (text && *text && screenshot_count < TEST_HOOKS_MAX) {
        char *end;
        long frame = strtol(text, &end, 10);
        if (*end != ':') break;
        text = end + 1;
        const char *comma = strchr(text, ',');
        size_t length = comma ? (size_t)(comma - text) : strlen(text);
        if (length >= sizeof(screenshots[0].path)) length = sizeof(screenshots[0].path) - 1;
        screenshots[screenshot_count].frame = frame;
        memcpy(screenshots[screenshot_count].path, text, length);
        screenshots[screenshot_count].path[length] = 0;
        screenshots[screenshot_count].done = 0;
        screenshot_count++;
        text = comma ? comma + 1 : text + length;
    }
}

static void push_test_keys(void)
{
    for (int i = 0; i < test_key_count; i++) {
        if (test_keys[i].done || display_frames < test_keys[i].frame) continue;
        test_keys[i].done = 1;
        for (int down = 1; down >= 0; down--) {
            SDL_Event event = {0};
            event.type = down ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP;
            event.key.scancode = test_keys[i].scancode;
            event.key.down = down != 0;
            SDL_PushEvent(&event);
        }
        rt_log("test key at display frame %ld: scancode %d", display_frames, (int)test_keys[i].scancode);
    }
}

/* Push real SDL mouse events for RUSTY_TEST_MOUSE: motion first (with the previous
 * button mask, so the button handler, not motion reconciliation, makes the edge),
 * then a button event per changed button. */
static void push_test_mouse(void)
{
    for (int i = 0; i < test_mouse_count; i++) {
        if (test_mouse[i].done || display_frames < test_mouse[i].frame) continue;
        test_mouse[i].done = 1;
        float window_x, window_y;
        guest_to_window(test_mouse[i].x, test_mouse[i].y, &window_x, &window_y);
        SDL_Event event = {0};
        event.type = SDL_EVENT_MOUSE_MOTION;
        event.motion.windowID = SDL_GetWindowID(window);
        event.motion.state = (test_mouse_btn & 1 ? SDL_BUTTON_LMASK : 0) |
                             (test_mouse_btn & 2 ? SDL_BUTTON_RMASK : 0);
        event.motion.x = window_x;
        event.motion.y = window_y;
        SDL_PushEvent(&event);
        for (int button = 0; button < 2; button++) {
            int down = (test_mouse[i].btn >> button) & 1;
            if (down == ((test_mouse_btn >> button) & 1)) continue;
            SDL_Event button_event = {0};
            button_event.type = down ? SDL_EVENT_MOUSE_BUTTON_DOWN : SDL_EVENT_MOUSE_BUTTON_UP;
            button_event.button.windowID = SDL_GetWindowID(window);
            button_event.button.button = button == 0 ? SDL_BUTTON_LEFT : SDL_BUTTON_RIGHT;
            button_event.button.down = down != 0;
            button_event.button.clicks = 1;
            button_event.button.x = window_x;
            button_event.button.y = window_y;
            SDL_PushEvent(&button_event);
        }
        test_mouse_btn = test_mouse[i].btn;
        rt_log("test mouse at display frame %ld: guest %d,%d btn %d (window %.1f,%.1f)",
               display_frames, test_mouse[i].x, test_mouse[i].y, test_mouse[i].btn,
               (double)window_x, (double)window_y);
    }
}

static int screenshot_due(void)
{
    for (int i = 0; i < screenshot_count; i++) {
        if (!screenshots[i].done && display_frames >= screenshots[i].frame) return 1;
    }
    return 0;
}

/* Write the renderer's current output (window pixels, letterbox included) as a PPM. */
static void take_screenshots(void)
{
    for (int i = 0; i < screenshot_count; i++) {
        if (screenshots[i].done || display_frames < screenshots[i].frame) continue;
        screenshots[i].done = 1;
        /* Full window incl. letterbox bars: logical presentation
         * would crop the readback to the viewport. */
        int ww = 0, wh = 0;
        SDL_GetWindowSizeInPixels(window, &ww, &wh);
        SDL_Rect full = {0, 0, ww, wh};
        SDL_SetRenderLogicalPresentation(renderer, 0, 0,
                                         SDL_LOGICAL_PRESENTATION_DISABLED);
        SDL_Surface *surface = SDL_RenderReadPixels(renderer, &full);
        SDL_SetRenderLogicalPresentation(renderer, SRC_W, logical_height(),
                                         SDL_LOGICAL_PRESENTATION_LETTERBOX);
        SDL_Surface *rgb = surface ? SDL_ConvertSurface(surface, SDL_PIXELFORMAT_RGB24) : 0;
        FILE *file = rgb ? fopen(screenshots[i].path, "wb") : 0;
        if (file) {
            fprintf(file, "P6\n%d %d\n255\n", rgb->w, rgb->h);
            for (int y = 0; y < rgb->h; y++) {
                fwrite((const uint8_t *)rgb->pixels + (size_t)y * (size_t)rgb->pitch, 1, (size_t)rgb->w * 3, file);
            }
            fclose(file);
            rt_log("screenshot %s (%dx%d) at display frame %ld", screenshots[i].path, rgb->w, rgb->h, display_frames);
        } else {
            rt_log("screenshot %s failed: %s", screenshots[i].path, SDL_GetError());
        }
        SDL_DestroySurface(rgb);
        SDL_DestroySurface(surface);
    }
}

static void handle_key(const SDL_KeyboardEvent *key)
{
    /* Alt+Enter: host fullscreen toggle (same as F11, kept);
     * never sent to the guest, and release the Alt the guest
     * already saw so it cannot stick. */
    if (key->down && !key->repeat &&
        (key->scancode == SDL_SCANCODE_RETURN ||
         key->scancode == SDL_SCANCODE_KP_ENTER) &&
        (key->mod & SDL_KMOD_ALT)) {
        int fs = (SDL_GetWindowFlags(window) & SDL_WINDOW_FULLSCREEN) != 0;
        SDL_SetWindowFullscreen(window, !fs);
        int alt = pc98_code(SDL_SCANCODE_LALT);
        if (alt >= 0) pc98_host_key((uint8_t)alt, 0);
        display_message(fs ? "Windowed" : "Fullscreen", 2);
        rt_log("fullscreen: %s (Alt+Enter)", fs ? "off" : "on");
        return;
    }
    /* ESC belongs to the game (its pause/save menu), P is the host pause. */
    if (key->scancode == SDL_SCANCODE_ESCAPE) {
        if (key->down && !key->repeat) pc98_esc_key(1);
        return;
    }
    if (key->scancode == SDL_SCANCODE_P && !letters_belong_to_game()) {
        if (!key->repeat) pc98_pause_key(key->down);
        return;
    }
    if (key->scancode == SDL_SCANCODE_F3 && !key->down) { pc98_host_key(PC98_F10, 0); return; }
    if (key->down && !key->repeat) {
        switch (key->scancode) {
        case SDL_SCANCODE_F5: state_request(0); return;
        case SDL_SCANCODE_F4: state_request(1); return;
        case SDL_SCANCODE_F10:
            filter_mode = filter_cycle(filter_mode);
            if (gpu_output) gpu_set_filter(filter_mode);
            display_message(filter_name(filter_mode), 2);
            rt_log("filter: %s", filter_name(filter_mode));
            return;
        case SDL_SCANCODE_F6: state_change_slot(-1); return;
        case SDL_SCANCODE_F7: state_change_slot(1); return;
        case SDL_SCANCODE_G: if (!letters_belong_to_game()) { pc98_toggle_godmode(); return; } break;
        case SDL_SCANCODE_CAPSLOCK: pc98_toggle_godmode(); return;
        case SDL_SCANCODE_F8: pc98_mp_max(); return;
        case SDL_SCANCODE_F12: pc98_stage_clear(); return;
        case SDL_SCANCODE_F2: pc98_speed_reset(); return; /* F2: game speed back to normal */
        case SDL_SCANCODE_F3: pc98_host_key(PC98_F10, 1); return; /* F3: game speed slower (PC-98 F10) */
        case SDL_SCANCODE_F11: {
            int fs = (SDL_GetWindowFlags(window) & SDL_WINDOW_FULLSCREEN) != 0;
            SDL_SetWindowFullscreen(window, !fs);
            display_message(fs ? "Windowed" : "Fullscreen", 2);
            rt_log("fullscreen: %s (F11)", fs ? "off" : "on");
            return;
        }
        default: break;
        }
    }
    int code = pc98_code(key->scancode);
    if (code >= 0) pc98_host_key((uint8_t)code, key->down);
}

/* The window title: filter, PAUSE, and on the GPU path the current message (the CPU path draws
 * messages over the frame instead). */
static void update_title(void)
{
    static char shown[512];
    char title[512];
    const char *message = "";
    if (gpu_output && prune_messages() > 0) message = messages[message_count - 1].text;
    char filter_label[64];
    if (filter_mode == FILTER_CRT)
        snprintf(filter_label, sizeof(filter_label), "CRT (curve %d%%)", crt_params()->curve);
    else
        snprintf(filter_label, sizeof(filter_label), "%s", filter_name(filter_mode));
    snprintf(title, sizeof(title), "%s (recompiled) - %s%s%s%s", game_title(), filter_label,
             pause_overlay ? " - PAUSE" : "", message[0] ? " - " : "", message);
    if (strcmp(title, shown) != 0) {
        snprintf(shown, sizeof(shown), "%s", title);
        SDL_SetWindowTitle(window, title);
    }
}

/* Upload the frame to its texture, unless it is unchanged since the last upload in the same mode
 * (menus, the game's pause screen: the filter and the upload are skipped, the present still runs
 * so messages and PAUSE stay live). FILTER_NONE uploads the 640x400 frame itself; a filter writes
 * straight into the locked 1280x800 texture, with no intermediate copy. */
static void upload_frame(const uint8_t *src)
{
    if (texture_mode == filter_mode && memcmp(src, previous_src, sizeof(previous_src)) == 0) return;
    memcpy(previous_src, src, sizeof(previous_src));
    texture_mode = filter_mode;
    if (filter_mode == FILTER_NONE) {
        SDL_UpdateTexture(texture_src, 0, src, SRC_W * 3);
        return;
    }
    void *pixels;
    int pitch;
    if (SDL_LockTexture(texture_filtered, 0, &pixels, &pitch)) {
        apply_filter(filter_mode, src, pixels, pitch);
        SDL_UnlockTexture(texture_filtered);
    } else {
        apply_filter(filter_mode, src, filtered, 2 * SRC_W * 3);
        SDL_UpdateTexture(texture_filtered, 0, filtered, 2 * SRC_W * 3);
    }
}

void display_frame(void)
{
    if (!window) {
        if (gpu_output) gpu_frame();
        return;
    }
    display_frames++;
    push_test_keys();
    push_test_mouse();
    SDL_Event event;
    while (SDL_PollEvent(&event)) {
        if (event.type == SDL_EVENT_QUIT) {
            rt_log("window closed: stop");
            exit(0);
        }
        switch (event.type) {
        case SDL_EVENT_KEY_DOWN:
        case SDL_EVENT_KEY_UP: handle_key(&event.key); break;
        case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
        case SDL_EVENT_GAMEPAD_BUTTON_UP: handle_gamepad_button(&event.gbutton); break;
        case SDL_EVENT_GAMEPAD_AXIS_MOTION: handle_gamepad_axis(&event.gaxis); break;
        case SDL_EVENT_GAMEPAD_ADDED:
        case SDL_EVENT_GAMEPAD_REMOVED: handle_gamepad_device(&event.gdevice); break;
        case SDL_EVENT_MOUSE_MOTION: handle_mouse_motion(&event.motion); break;
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
        case SDL_EVENT_MOUSE_BUTTON_UP: handle_mouse_button(&event.button); break;
        case SDL_EVENT_WINDOW_MOUSE_ENTER: mouse_in_window = 1; break;
        case SDL_EVENT_WINDOW_MOUSE_LEAVE: handle_mouse_leave(); break;
        default: break;
        }
    }
    update_title();
    update_os_cursor();
    {
        static int last_w, last_h, last_fs;
        int cw = 0, ch = 0;
        SDL_GetWindowSizeInPixels(window, &cw, &ch);
        int fs = (SDL_GetWindowFlags(window) & SDL_WINDOW_FULLSCREEN) != 0;
        if (cw > 0 && (cw != last_w || ch != last_h || fs != last_fs)) {
            last_w = cw; last_h = ch; last_fs = fs;
            int num = 4, den = 3;
            int vw = cw, vh = vw * den / num;
            if (vh > ch) { vh = ch; vw = vh * num / den; }
            rt_log("display: %s %dx%d game viewport %d,%d %dx%d (%s) "
                   "side bars %d/%d top/bottom %d/%d",
                   fs ? "fullscreen" : "window", cw, ch,
                   (cw - vw) / 2, (ch - vh) / 2, vw, vh,
                   "4:3",
                   (cw - vw) / 2, cw - vw - (cw - vw) / 2,
                   (ch - vh) / 2, ch - vh - (ch - vh) / 2);
        }
    }
    if (!gpu_output && !renderer) return; /* renderer failed: events polled, sound already open */
    if (gpu_output) {
        if (screenshot_due()) rt_log("screenshot: GPU path not supported, use RUSTY_RENDERER=cpu");
        gpu_frame();
        return;
    }
    /* With RUSTY_FAST the window exists only for the screenshot hook: render those frames only. */
    if (getenv("RUSTY_FAST") && screenshot_count && !screenshot_due() && !pause_overlay) return;
    /* If rendering a frame costs more than the frame period (a slow CPU filter on a weak machine),
     * the audio-queue pacing would turn the overrun into slow motion. Skip presenting instead, one
     * frame per period of accumulated overrun, so the emulation catches up and the game keeps its
     * speed; input above is still polled every frame. Never while paused (PAUSE must show). */
    static double render_debt_ms;
    static long skipped_frames;
    if (!pause_overlay && !screenshot_due() && render_debt_ms > FRAME_PERIOD_MS) {
        render_debt_ms -= FRAME_PERIOD_MS;
        if (++skipped_frames % 600 == 0) rt_log("display: %ld frames not presented (rendering too slow)", skipped_frames);
        return;
    }
    uint64_t render_start = SDL_GetTicksNS();
    {
        /* The software cursor goes into a copy of the frame, so video_render's
         * buffer (and the frame dumps from it) stay cursor-free. upload_frame's
         * unchanged check then also re-uploads when only the cursor moved. */
        static uint8_t cursor_frame[SRC_W * SRC_H * 3];
        const uint8_t *src = video_render();
        MouseCursor cursor;
        mouse_cursor_state(&cursor);
        if (cursor.visible) {
            memcpy(cursor_frame, src, sizeof(cursor_frame));
            draw_cursor_overlay(cursor_frame);
            upload_frame(cursor_frame);
        } else {
            upload_frame(src);
        }
    }
    SDL_SetRenderDrawColor(renderer, 26, 17, 11, 255); /* coffee side bars (RetroDOS 26,17,11); SDL letterbox bars take this clear colour */
    SDL_RenderClear(renderer);
    SDL_FRect dst = {0.0f, 0.0f, (float)SRC_W, (float)logical_height()};
    SDL_RenderTexture(renderer, filter_mode == FILTER_NONE ? texture_src : texture_filtered, 0, &dst);
    draw_messages();
    draw_pause();
    take_screenshots();
    SDL_RenderPresent(renderer);
    double render_ms = (double)(SDL_GetTicksNS() - render_start) / 1e6;
    render_debt_ms += render_ms - FRAME_PERIOD_MS;
    if (render_debt_ms < 0) render_debt_ms = 0;
    if (render_debt_ms > 4 * FRAME_PERIOD_MS) render_debt_ms = 4 * FRAME_PERIOD_MS;
    if (pause_overlay) render_debt_ms = 0;
}

#else

double display_audio_queued_seconds(void)
{
    return -1;
}

void display_audio(const int16_t *samples, int frames)
{
    (void)samples;
    (void)frames;
}

int display_init(void)
{
    return 0;
}

void display_fatal(const char *text)
{
    (void)text;
}

void display_after_load(void)
{
}

void display_frame(void)
{
}

#endif

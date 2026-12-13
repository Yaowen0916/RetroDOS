/* DIF (幻象雷電 DIF-2) native recompilation: entry point.
 * Forked from pevil/runtime/main.c.
 *
 * Usage: dif [--sdl] [--audio|--no-audio] [--frames N]
 *             [--screenshot FILE.ppm] [--keys "120:space,240:enter"]
 *             [--mouse "20500:right:click,22000:left:click"]
 *             [--pad "20500:y:click,22000:a:click"]
 *             [--program DIF-2.EXE] [--game-dir DIR] [--overlay DIR]
 *             [--wav FILE.wav]
 * --wav (or DIF2_WAV=FILE) captures mixed OPL2/SB/speaker audio at
 * 44,100 Hz, driven by emulated time; DIF2_SOUND_STATS=1 dumps port
 * histograms and DIF2_SOUND_LOG=FILE logs every sound-port access.
 * Realtime SDL audio output is on by default with --sdl (or alone
 * with --audio, no window); --no-audio / DIF2_AUDIO=0 disables it,
 * DIF2_AUDIO_PACING=0 disables its realtime pacing (samples over
 * the queue cap are dropped instead).  Headless runs stay silent
 * unless --audio/DIF2_AUDIO=1 is given.
 *
 * Keyboard (verified 2026-12-13): password Enter x4 (any colours),
 * Enter skips the opening, at the title Enter shows the cursor and
 * Enter again on START GAME starts (one press then waiting falls
 * back to the attract animation; F1/Space/Alt/Ctrl/Shift do not
 * confirm).  In game: arrows move, Alt (either side) fires,
 * Ctrl/Shift are the other weapons, Enter pauses.
 * Mouse (SDL window or scripted --mouse/DIF2_MOUSE): INT 33h driver
 * plus JOYMOUSE-style keyboard emulation -- left=Alt (fire),
 * right=Ctrl, middle=Enter (confirm/pause), wheel/motion=arrows.
 * Gamepad (XInput/SDL, hot plug, or scripted --pad/DIF2_PAD):
 * D-pad/left stick=arrows, A/LB=Alt fire, X=Shift, B=Ctrl,
 * Y/Start=Enter confirm/pause, Select=Esc,
 * RT=god mode toggle (F7), LT=resources once (F8: bombs 99,
 * lives 9, health max), RB=display filter.
 * The colouring password screen (arrows choose a palette
 * colour, Enter paints/confirms x3, then Enter on OK) is
 * bypassed by default: any colours pass.  Restore the
 * original check with DIF2_SKIP_PASSWORD=0 or DIF2_PASSWORD=1.
 * Headless by default: runs DIF-2.EXE (per PLAY.BAT; JGAME JOYMOUSE
 * front-end replaced by the mapping above) from the game folder, which is
 * mounted as the guest's \DIF directory (see dos.c mount_strip);
 * logs module EXEC/file/unknown-service evidence to stderr, and can
 * dump the planar VGA framebuffer (X-mode, height derived from
 * the CRTC: title 320x200, possibly 320x240 in game) as a PPM.  DIF2_SCREENSHOT_AT="600:a.ppm"
 * dumps at a frame; DIF2_HEIGHT=N forces the render height.
 *
 * Environment variables use the DIF2_ prefix; the old PEVIL_ names
 * are still honoured as a fallback (copied over at startup when the
 * DIF2_ name is unset), so PEVIL-era scripts keep working. */
#include "rt.h"
#include "sound.h"

#include <setjmp.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
static int setenv(const char *name, const char *value, int overwrite)
{
    if (!overwrite && getenv(name)) return 0;
    return _putenv_s(name, value);
}
#endif

extern jmp_buf rt_stop_jmp;
extern int rt_stop_armed;

/* PEVIL_ -> DIF2_ environment compatibility shim.  Runs before any
 * other getenv in the runtime (machine_init/sound_init/dos_init and
 * the lazy getenv caches in cpu.c/interp.c/rt.h). */
static void env_compat_shim(void)
{
    static const char *const names[] = {
        "AUDIO", "AUDIO_BUFFER_MS", "AUDIO_PACING", "DEBUG_EXEC",
        "DEBUG_IO", "FILTER", "HEIGHT", "KEYS", "LOOP_SKIP",
        "MAX_FRAMES", "MISSING", "MOUSE", "MOUSE_SELFTEST", "PAD",
        "PAD_SELFTEST",
        "NO_INTERPRETER", "PASSWORD", "PROGRESS", "SKIP_PASSWORD",
        "SB_IRQ", "SCREENSHOT_AT", "SOUND_LOG", "SOUND_STATS",
        "TRACE_MODULE", "WATCH", "WAV",
    };
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        char dif_name[64], pevil_name[64];
        snprintf(dif_name, sizeof(dif_name), "DIF2_%s", names[i]);
        snprintf(pevil_name, sizeof(pevil_name), "PEVIL_%s", names[i]);
        const char *value = getenv(pevil_name);
        if (value && !getenv(dif_name)) setenv(dif_name, value, 1);
    }
}

int main(int argc, char **argv)
{
    env_compat_shim();
    const char *game_dir = "files";
    const char *overlay_dir = "work/save_overlay";
    static const char *program = "DIF-2.EXE";
    static const char *screenshot = NULL;
    int sdl = 0;
    int audio = -1; /* -1 = default (on with --sdl), 0/1 = explicit */
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--sdl") == 0) {
            sdl = 1;
        } else if (strcmp(argv[i], "--audio") == 0) {
            audio = 1;
        } else if (strcmp(argv[i], "--no-audio") == 0) {
            audio = 0;
        } else if (strcmp(argv[i], "--frames") == 0 && i + 1 < argc) {
            setenv("DIF2_MAX_FRAMES", argv[++i], 1);
        } else if (strcmp(argv[i], "--screenshot") == 0 && i + 1 < argc) {
            screenshot = argv[++i];
        } else if (strcmp(argv[i], "--keys") == 0 && i + 1 < argc) {
            setenv("DIF2_KEYS", argv[++i], 1);
        } else if (strcmp(argv[i], "--mouse") == 0 && i + 1 < argc) {
            setenv("DIF2_MOUSE", argv[++i], 1);
        } else if (strcmp(argv[i], "--pad") == 0 && i + 1 < argc) {
            setenv("DIF2_PAD", argv[++i], 1);
        } else if (strcmp(argv[i], "--program") == 0 && i + 1 < argc) {
            program = argv[++i];
        } else if (strcmp(argv[i], "--game-dir") == 0 && i + 1 < argc) {
            game_dir = argv[++i];
        } else if (strcmp(argv[i], "--overlay") == 0 && i + 1 < argc) {
            overlay_dir = argv[++i];
        } else if (strcmp(argv[i], "--wav") == 0 && i + 1 < argc) {
            setenv("DIF2_WAV", argv[++i], 1);
        } else {
            fprintf(stderr, "unknown argument: %s\n", argv[i]);
            return 2;
        }
    }

    if (audio >= 0) {
        setenv("DIF2_AUDIO", audio ? "1" : "0", 1);
    } else if (sdl && !getenv("DIF2_AUDIO")) {
        setenv("DIF2_AUDIO", "1", 1);
    }

    Cpu cpu;
    memset(&cpu, 0, sizeof(cpu));
    cpu.mem = calloc(1, RT_MEMORY_SIZE);
    if (!cpu.mem) return 1;
    cpu.flags = F_IF | 0x0002;
    machine_set_sdl(sdl);
    machine_init(&cpu);
    rt_install_bios_stubs(&cpu);
    dos_init(&cpu, game_dir, overlay_dir);

    int code = 0;
    rt_stop_armed = 1;
    if (setjmp(rt_stop_jmp) == 0) {
        code = dos_run(&cpu, program, "");
    } else {
        rt_log("run stopped at frame %llu, icount %llu",
               (unsigned long long)machine_frame_count(),
               (unsigned long long)cpu.icount);
    }
    rt_stop_armed = 0;
    { const char *dump = getenv("DIF2_DUMP");
      if (dump) { FILE *f = fopen(dump, "wb"); if (f) { fwrite(cpu.mem, 1, RT_MEMORY_SIZE, f); fclose(f); } } }
    sound_finish(cpu.icount);
    if (screenshot) machine_write_screenshot(screenshot);
    machine_log_unknowns();
    dos_log_unknowns();
    rt_log("done: exit %d, frame %llu, icount %llu", code,
           (unsigned long long)machine_frame_count(),
           (unsigned long long)cpu.icount);
    free(cpu.mem);
    return code;
}

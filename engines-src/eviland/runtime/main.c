/* YMD (軒轅劍2) native recompilation: entry point.
 * Forked from pevil/runtime/main.c.
 *
 * Usage: ymd [--sdl] [--audio|--no-audio] [--frames N]
 *             [--screenshot FILE.ppm] [--keys "120:space,240:enter"]
 *             [--mouse "20500:right:click,22000:left:click"]
 *             [--pad "20500:y:click,22000:a:click"]
 *             [--program YMD.EXE] [--game-dir DIR] [--overlay DIR]
 *             [--wav FILE.wav]
 * --wav (or YMD_WAV=FILE) captures mixed OPL2/SB/speaker audio at
 * 44,100 Hz, driven by emulated time; YMD_SOUND_STATS=1 dumps port
 * histograms and YMD_SOUND_LOG=FILE logs every sound-port access.
 * Realtime SDL audio output is on by default with --sdl (or alone
 * with --audio, no window); --no-audio / YMD_AUDIO=0 disables it,
 * YMD_AUDIO_PACING=0 disables its realtime pacing (samples over
 * the queue cap are dropped instead).  Headless runs stay silent
 * unless --audio/YMD_AUDIO=1 is given.
 *
 * Mouse (SDL window or scripted --mouse/YMD_MOUSE): INT 33h driver
 * plus JOYMOUSE-style keyboard emulation -- left=Space
 * (confirm/action), right=Enter (main menu), middle=Ctrl (cancel),
 * wheel/motion=arrows.  The game itself never calls INT 33h.
 * Gamepad (XInput/SDL, hot plug, or scripted --pad/YMD_PAD):
 * D-pad/left stick=arrows, A/X=Space, Y/Start=Enter (main menu),
 * B=Ctrl (cancel), Select=Esc, RT=god mode toggle, LT=money/exp
 * max, RB=display filter, LB=guest F10.  See
 * work/phase4_pad/GAMEPAD.md.
 * Headless by default: runs YMD.EXE (the launcher that selects the
 * RPG+FIG module pair, per PLAY.BAT) from the game folder, which is
 * mounted as the guest's \YMD directory (see dos.c mount_strip);
 * logs module EXEC/file/unknown-service evidence to stderr, and can
 * dump the planar VGA framebuffer (X-mode, height derived from
 * the CRTC: title 320x200, possibly 320x240 in game) as a PPM.  YMD_SCREENSHOT_AT="600:a.ppm"
 * dumps at a frame; YMD_HEIGHT=N forces the render height.
 *
 * Environment variables use the YMD_ prefix internally (inherited
 * from the YMD runtime this fork came from); EVILAND_ names -- the
 * prefix RetroDOS actually sets (EVILAND_FILTER, EVILAND_GOD, ...) --
 * and the old PEVIL_ names are honoured as fallbacks, copied over
 * at startup when the YMD_ name is unset (EVILAND_ wins over
 * PEVIL_).  Before 2026-12-13 only PEVIL_ was shimmed, so every
 * EVILAND_* setting from RetroDOS silently did nothing. */
#include "rt.h"
#include "sound.h"

#include <setjmp.h>
#include <stdlib.h>
#include <string.h>

extern jmp_buf rt_stop_jmp;
extern int rt_stop_armed;

/* EVILAND_/PEVIL_ -> YMD_ environment compatibility shim.  Runs
 * before any other getenv in the runtime (machine_init/sound_init/
 * dos_init and the lazy getenv caches in cpu.c/interp.c/rt.h).
 * The name list covers every YMD_* variable the runtime reads;
 * keep it in sync when adding one (GOD and DAC_TRACE were missing,
 * which is why RetroDOS's EVILAND_GOD never took effect). */
static void env_compat_shim(void)
{
    static const char *const names[] = {
        "AUDIO", "AUDIO_BUFFER_MS", "AUDIO_PACING", "AUDIO_TRACE",
        "DAC_TRACE", "DEBUG_EXEC", "DEBUG_IO", "DUMP_VRAM",
        "FILTER", "GOD", "HEIGHT", "KEYS", "LOOP_SKIP",
        "MAX_FRAMES", "MISSING", "MOUSE", "MOUSE_SELFTEST", "PAD",
        "PAD_SELFTEST",
        "NO_INTERPRETER", "PROGRESS",
        "SB_IRQ", "SCREENSHOT_AT", "SKIP_PASSWORD", "SOUND_LOG",
        "SOUND_STATS",
        "TRACE_INT", "TRACE_MODULE", "TRACE_RING", "VGA_STATS",
        "WATCH", "WAV", "X87_STATS", "X87_TRACE",
    };
    static const char *const prefixes[] = {"EVILAND_", "PEVIL_"};
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        char ymd_name[64];
        snprintf(ymd_name, sizeof(ymd_name), "YMD_%s", names[i]);
        if (getenv(ymd_name)) continue;
        for (size_t p = 0; p < sizeof(prefixes) / sizeof(prefixes[0]); p++) {
            char alias_name[64];
            snprintf(alias_name, sizeof(alias_name), "%s%s",
                     prefixes[p], names[i]);
            const char *value = getenv(alias_name);
            if (value) {
                setenv(ymd_name, value, 1);
                break;
            }
        }
    }
}

int main(int argc, char **argv)
{
    env_compat_shim();
    const char *game_dir = "work/ymd-src";
    const char *overlay_dir = "work/save_overlay";
    static const char *program = "GO.EXE";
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
            setenv("YMD_MAX_FRAMES", argv[++i], 1);
        } else if (strcmp(argv[i], "--screenshot") == 0 && i + 1 < argc) {
            screenshot = argv[++i];
        } else if (strcmp(argv[i], "--keys") == 0 && i + 1 < argc) {
            setenv("YMD_KEYS", argv[++i], 1);
        } else if (strcmp(argv[i], "--mouse") == 0 && i + 1 < argc) {
            setenv("YMD_MOUSE", argv[++i], 1);
        } else if (strcmp(argv[i], "--pad") == 0 && i + 1 < argc) {
            setenv("YMD_PAD", argv[++i], 1);
        } else if (strcmp(argv[i], "--program") == 0 && i + 1 < argc) {
            program = argv[++i];
        } else if (strcmp(argv[i], "--game-dir") == 0 && i + 1 < argc) {
            game_dir = argv[++i];
        } else if (strcmp(argv[i], "--overlay") == 0 && i + 1 < argc) {
            overlay_dir = argv[++i];
        } else if (strcmp(argv[i], "--wav") == 0 && i + 1 < argc) {
            setenv("YMD_WAV", argv[++i], 1);
        } else {
            fprintf(stderr, "unknown argument: %s\n", argv[i]);
            return 2;
        }
    }

    if (audio >= 0) {
        setenv("YMD_AUDIO", audio ? "1" : "0", 1);
    } else if (sdl && !getenv("YMD_AUDIO")) {
        setenv("YMD_AUDIO", "1", 1);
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

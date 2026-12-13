/* DOR (失落的封印) native recompilation: entry point.
 * Forked from pevil/runtime/main.c.
 *
 * Usage: dor [--sdl] [--audio|--no-audio] [--frames N]
 *             [--screenshot FILE.ppm] [--keys "120:space,240:enter"]
 *             [--mouse "20500:right:click,22000:left:click"]
 *             [--pad "20500:y:click,22000:a:click"]
 *             [--program DOR.EXE] [--game-dir DIR] [--overlay DIR]
 *             [--wav FILE.wav]
 * --wav (or DOR_WAV=FILE) captures mixed OPL2/SB/speaker audio at
 * 44,100 Hz, driven by emulated time; DOR_SOUND_STATS=1 dumps port
 * histograms and DOR_SOUND_LOG=FILE logs every sound-port access.
 * Realtime SDL audio output is on by default with --sdl (or alone
 * with --audio, no window); --no-audio / DOR_AUDIO=0 disables it,
 * DOR_AUDIO_PACING=0 disables its realtime pacing (samples over
 * the queue cap are dropped instead).  Headless runs stay silent
 * unless --audio/DOR_AUDIO=1 is given.
 *
 * Mouse (SDL window or scripted --mouse/DOR_MOUSE): INT 33h driver
 * plus JOYMOUSE-style keyboard emulation -- left=Space
 * (confirm/dialogue), right=Ctrl (cancel), middle=Enter (main
 * menu), wheel/motion=arrows.  The game itself never calls INT 33h.
 * Gamepad (XInput/SDL, hot plug, or scripted --pad/DOR_PAD):
 * D-pad/sticks=arrows, A/X=Space, Y/Start=Enter (main menu),
 * B/LB=Ctrl (cancel), Select=Esc (system menu), RT=god mode
 * toggle, LT=money/exp cheat, RB=display filter.  See
 * analysis/CHEAT_PAD.md.
 * Headless by default: runs MEO.EXE (opening) then DOR.EXE (main),
 * the PLAY.BAT chain (JGAME/JS3 lines are remmed out in the BAT and
 * JS3 joystick is skipped per Chang); --program DOR.EXE skips the
 * opening.  The game folder is
 * mounted as the guest's \DOR directory (see dos.c mount_strip);
 * logs module EXEC/file/unknown-service evidence to stderr, and can
 * dump the planar VGA framebuffer (X-mode, height derived from
 * the CRTC: title 320x200, possibly 320x240 in game) as a PPM.  DOR_SCREENSHOT_AT="600:a.ppm"
 * dumps at a frame; DOR_HEIGHT=N forces the render height.
 *
 * Environment variables use the DOR_ prefix; the old PEVIL_ names
 * are still honoured as a fallback (copied over at startup when the
 * DOR_ name is unset), so PEVIL-era scripts keep working. */
#include "rt.h"
#include "sound.h"

#include <setjmp.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

extern jmp_buf rt_stop_jmp;
extern int rt_stop_armed;

/* PEVIL_ -> DOR_ environment compatibility shim.  Runs before any
 * other getenv in the runtime (machine_init/sound_init/dos_init and
 * the lazy getenv caches in cpu.c/interp.c/rt.h). */
static void env_compat_shim(void)
{
    static const char *const names[] = {
        "AUDIO", "AUDIO_BUFFER_MS", "AUDIO_PACING", "DEBUG_EXEC",
        "DEBUG_IO", "FILTER", "HEIGHT", "KEYS", "LOOP_SKIP",
        "MAX_FRAMES", "MISSING", "MOUSE", "MOUSE_SELFTEST", "PAD",
        "PAD_SELFTEST",
        "NO_INTERPRETER", "PROGRESS",
        "SB_IRQ", "SCREENSHOT_AT", "SOUND_LOG", "SOUND_STATS",
        "TRACE_MODULE", "WATCH", "WAV",
    };
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        char dor_name[64], pevil_name[64];
        snprintf(dor_name, sizeof(dor_name), "DOR_%s", names[i]);
        snprintf(pevil_name, sizeof(pevil_name), "PEVIL_%s", names[i]);
        const char *value = getenv(pevil_name);
        if (value && !getenv(dor_name)) setenv(dor_name, value, 1);
    }
}

int main(int argc, char **argv)
{
    env_compat_shim();
    const char *game_dir = "files";
    const char *overlay_dir = "work/save_overlay";
    static const char *program = "MEO.EXE";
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
            setenv("DOR_MAX_FRAMES", argv[++i], 1);
        } else if (strcmp(argv[i], "--screenshot") == 0 && i + 1 < argc) {
            screenshot = argv[++i];
        } else if (strcmp(argv[i], "--keys") == 0 && i + 1 < argc) {
            setenv("DOR_KEYS", argv[++i], 1);
        } else if (strcmp(argv[i], "--mouse") == 0 && i + 1 < argc) {
            setenv("DOR_MOUSE", argv[++i], 1);
        } else if (strcmp(argv[i], "--pad") == 0 && i + 1 < argc) {
            setenv("DOR_PAD", argv[++i], 1);
        } else if (strcmp(argv[i], "--program") == 0 && i + 1 < argc) {
            program = argv[++i];
        } else if (strcmp(argv[i], "--game-dir") == 0 && i + 1 < argc) {
            game_dir = argv[++i];
        } else if (strcmp(argv[i], "--overlay") == 0 && i + 1 < argc) {
            overlay_dir = argv[++i];
        } else if (strcmp(argv[i], "--wav") == 0 && i + 1 < argc) {
            setenv("DOR_WAV", argv[++i], 1);
        } else {
            fprintf(stderr, "unknown argument: %s\n", argv[i]);
            return 2;
        }
    }

    if (audio >= 0) {
        setenv("DOR_AUDIO", audio ? "1" : "0", 1);
    } else if (sdl && !getenv("DOR_AUDIO")) {
        setenv("DOR_AUDIO", "1", 1);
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
        /* PLAY.BAT chain: MEO (opening) exits, then DOR (main) runs
         * in the same machine, as under DOS. */
        if (strcasecmp(program, "MEO.EXE") == 0) {
            rt_log("chain: MEO.EXE exited (%d), running DOR.EXE", code);
            code = dos_run(&cpu, "DOR.EXE", "");
        }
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

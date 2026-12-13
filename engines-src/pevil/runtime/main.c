/* Prince of Evil native recompilation: entry point.
 *
 * Usage: pevil [--sdl] [--audio|--no-audio] [--frames N]
 *              [--screenshot FILE.ppm] [--keys "120:space,240:enter"]
 *              [--pad "400:a:click,700:y:click"]
 *              [--program PLAY.EXE] [--game-dir DIR] [--overlay DIR]
 *              [--wav FILE.wav]
 * --wav (or PEVIL_WAV=FILE) captures mixed OPL2/SB/speaker audio at
 * 44,100 Hz, driven by emulated time; PEVIL_SOUND_STATS=1 dumps port
 * histograms and PEVIL_SOUND_LOG=FILE logs every sound-port access.
 * Realtime SDL audio output is on by default with --sdl (or alone
 * with --audio, no window); --no-audio / PEVIL_AUDIO=0 disables it,
 * PEVIL_AUDIO_PACING=0 disables its realtime pacing (samples over
 * the queue cap are dropped instead).  Headless runs stay silent
 * unless --audio/PEVIL_AUDIO=1 is given.
 *
 * Gamepad (XInput/SDL, hot plug, or scripted --pad/PEVIL_PAD):
 * D-pad/left stick=arrows, A=Space attack, X=Alt select weapons,
 * Y=Enter special/confirm, B=Shift special, Select=Esc options,
 * Start=P pause, LB=M map, L3/R3=Y/N (CONTINUE), RT=god mode
 * toggle, LT=ammo/lives max, RB=display filter.  See
 * GAMEPAD_UPDATE.md.
 *
 * Headless by default: runs PLAY.EXE from the game folder, logs module
 * EXEC/file/unknown-service evidence to stderr, and can dump the planar
 * VGA framebuffer as a PPM screenshot.  PEVIL_SCREENSHOT_AT="600:a.ppm"
 * dumps at a frame; PEVIL_CRACK_INTRO=1 runs PLAY's crack intro instead of
 * skipping to the launcher main.  PEVIL_VERBOSE=1 lists every interpreted
 * fallback address and save-slot probe (summarised by default). */
#include "rt.h"
#include "sound.h"

#include <setjmp.h>
#include <stdlib.h>
#include <string.h>

extern jmp_buf rt_stop_jmp;
extern int rt_stop_armed;

int main(int argc, char **argv)
{
    const char *game_dir = "files/PEVIL";
    const char *overlay_dir = "work/save_overlay";
    static const char *program = "PLAY.EXE";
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
            setenv("PEVIL_MAX_FRAMES", argv[++i], 1);
        } else if (strcmp(argv[i], "--screenshot") == 0 && i + 1 < argc) {
            screenshot = argv[++i];
        } else if (strcmp(argv[i], "--keys") == 0 && i + 1 < argc) {
            setenv("PEVIL_KEYS", argv[++i], 1);
        } else if (strcmp(argv[i], "--pad") == 0 && i + 1 < argc) {
            setenv("PEVIL_PAD", argv[++i], 1);
        } else if (strcmp(argv[i], "--program") == 0 && i + 1 < argc) {
            program = argv[++i];
        } else if (strcmp(argv[i], "--game-dir") == 0 && i + 1 < argc) {
            game_dir = argv[++i];
        } else if (strcmp(argv[i], "--overlay") == 0 && i + 1 < argc) {
            overlay_dir = argv[++i];
        } else if (strcmp(argv[i], "--wav") == 0 && i + 1 < argc) {
            setenv("PEVIL_WAV", argv[++i], 1);
        } else {
            fprintf(stderr, "unknown argument: %s\n", argv[i]);
            return 2;
        }
    }

    if (audio >= 0) {
        setenv("PEVIL_AUDIO", audio ? "1" : "0", 1);
    } else if (sdl && !getenv("PEVIL_AUDIO")) {
        setenv("PEVIL_AUDIO", "1", 1);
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
    rt_log_interpreted_summary();
    rt_log("done: exit %d%s, frame %llu, icount %llu", code,
           code == 76 ? " (normal: game exits with AX=4C4Ch)" : "",
           (unsigned long long)machine_frame_count(),
           (unsigned long long)cpu.icount);
    free(cpu.mem);
    return code;
}

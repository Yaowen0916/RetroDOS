/* MG2 (妖魔道) native recompilation: entry point.
 * Forked from pevil/runtime/main.c.
 *
 * Usage: mg2 [--sdl] [--audio|--no-audio] [--frames N]
 *             [--screenshot FILE.ppm] [--keys "120:space,240:enter"]
 *             [--mouse "20500:right:click,22000:left:click"]
 *             [--pad "20500:y:click,22000:a:click"]
 *             [--program MG2.EXE] [--game-dir DIR] [--overlay DIR]
 *             [--wav FILE.wav]
 * --wav (or MG2_WAV=FILE) captures mixed OPL2/SB/speaker audio at
 * 44,100 Hz, driven by emulated time; MG2_SOUND_STATS=1 dumps port
 * histograms and MG2_SOUND_LOG=FILE logs every sound-port access.
 * Realtime SDL audio output is on by default with --sdl (or alone
 * with --audio, no window); --no-audio / MG2_AUDIO=0 disables it,
 * MG2_AUDIO_PACING=0 disables its realtime pacing (samples over
 * the queue cap are dropped instead).  Headless runs stay silent
 * unless --audio/MG2_AUDIO=1 is given.
 *
 * Mouse (SDL window or scripted --mouse/MG2_MOUSE): INT 33h driver
 * plus JOYMOUSE-style keyboard emulation -- left=Space
 * (confirm/action), right=Enter (main menu), middle=Ctrl (cancel),
 * wheel/motion=arrows.  The game itself never calls INT 33h.
 * Gamepad (XInput/SDL, hot plug, or scripted --pad/MG2_PAD):
 * D-pad/left stick=arrows, A/X=Space, Y/Start=Enter, B=Ctrl,
 * Select=Esc, RT=god mode toggle (CAPS), LT=resources once (F8:
 * money 65535, exp=threshold, HP/MP refill), RB=display filter,
 * LB unmapped (MG2 has no guest F10 trick).  See work/CHEAT_PAD.md.
 * Headless by default: runs MG2.EXE (the launcher that chains
 * MARK/ST/RPG/T/CNAME/ATTACK, per PLAY.BAT) from the game folder, which is
 * mounted as the guest's \MG2 directory (see dos.c mount_strip);
 * logs module EXEC/file/unknown-service evidence to stderr, and can
 * dump the planar VGA framebuffer (X-mode, height derived from
 * the CRTC: title 320x200, possibly 320x240 in game) as a PPM.  MG2_SCREENSHOT_AT="600:a.ppm"
 * dumps at a frame; MG2_HEIGHT=N forces the render height.
 *
 * Environment variables use the MG2_ prefix; the old PEVIL_ names
 * are still honoured as a fallback (copied over at startup when the
 * MG2_ name is unset), so PEVIL-era scripts keep working. */
#include "rt.h"
#include "sound.h"

#include <setjmp.h>
#include <stdlib.h>
#include <string.h>

extern jmp_buf rt_stop_jmp;
extern int rt_stop_armed;

/* PEVIL_ -> MG2_ environment compatibility shim.  Runs before any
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
        char mg2_name[64], pevil_name[64];
        snprintf(mg2_name, sizeof(mg2_name), "MG2_%s", names[i]);
        snprintf(pevil_name, sizeof(pevil_name), "PEVIL_%s", names[i]);
        const char *value = getenv(pevil_name);
        if (value && !getenv(mg2_name)) setenv(mg2_name, value, 1);
    }
}

int main(int argc, char **argv)
{
    env_compat_shim();
    const char *game_dir = "files";
    const char *overlay_dir = "work/save_overlay";
    static const char *program = "MG2.EXE";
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
            setenv("MG2_MAX_FRAMES", argv[++i], 1);
        } else if (strcmp(argv[i], "--screenshot") == 0 && i + 1 < argc) {
            screenshot = argv[++i];
        } else if (strcmp(argv[i], "--keys") == 0 && i + 1 < argc) {
            setenv("MG2_KEYS", argv[++i], 1);
        } else if (strcmp(argv[i], "--mouse") == 0 && i + 1 < argc) {
            setenv("MG2_MOUSE", argv[++i], 1);
        } else if (strcmp(argv[i], "--pad") == 0 && i + 1 < argc) {
            setenv("MG2_PAD", argv[++i], 1);
        } else if (strcmp(argv[i], "--program") == 0 && i + 1 < argc) {
            program = argv[++i];
        } else if (strcmp(argv[i], "--game-dir") == 0 && i + 1 < argc) {
            game_dir = argv[++i];
        } else if (strcmp(argv[i], "--overlay") == 0 && i + 1 < argc) {
            overlay_dir = argv[++i];
        } else if (strcmp(argv[i], "--wav") == 0 && i + 1 < argc) {
            setenv("MG2_WAV", argv[++i], 1);
        } else {
            fprintf(stderr, "unknown argument: %s\n", argv[i]);
            return 2;
        }
    }

    if (audio >= 0) {
        setenv("MG2_AUDIO", audio ? "1" : "0", 1);
    } else if (sdl && !getenv("MG2_AUDIO")) {
        setenv("MG2_AUDIO", "1", 1);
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
    { const char *dump = getenv("MG2_DUMP");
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

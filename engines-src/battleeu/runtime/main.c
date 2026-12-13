/* BATTLEEU 坦克大決戰 (Battle Europe) native recompilation: entry.
 * Forked from angel/runtime/main.c (latest runtime 2026-12-13:
 * INT6 #UD delivery ported from dif2, IRQ longjmp trampoline,
 * BDA tick, wall/audio pacing, RETRODOS_MOUSE F2 gate,
 * RETRODOS_MIDI_DEVICE MPU-401 WinMM forwarding).
 * Private research; Chang's files only, never distributed.
 *
 * Usage: battleeu [--sdl] [--audio|--no-audio] [--frames N]
 *             [--screenshot FILE.ppm] [--keys "120:space,240:enter"]
 *             [--mouse "20500:move:160:90,20600:left:click"]
 *             [--pad "20500:a:click,22000:dpad_down:down"]
 *             [--program SHOWTANK.EXE] [--args "..."]
 *             [--game-dir DIR] [--overlay DIR] [--wav FILE.wav]
 * Default launch is the TANK.BAT chain in one process:
 * TANKTTL.EXE (title/MIDI) then SHOWTANK.EXE (menu/game), each
 * receiving the same tail args (TANK.BAT %1 %2 %3; meaning of the
 * args is UNCONFIRMED, default empty).  --program runs one module
 * only; BATTLEEU_CHAIN="A.EXE,B.EXE" overrides the chain.
 * Frame numbers (max frames, scripted input, screenshot-at) are
 * absolute across the chain: the title takes ~1228 frames.
 *
 * Mouse: the game calls INT 33h itself (hand cursor in the menu),
 * so SDL/scripted mouse feeds the INT 33h driver only -- no
 * JOYMOUSE keyboard emulation.  SDL mouse is gated by the
 * RetroDOS F2 switch RETRODOS_MOUSE (Chang: mouse OFF by
 * default, F2 to enable; this is a mouse-primary game, so F2
 * may enable it; menu/gameplay are fully keyboard-playable).
 * Scripted --mouse always works headless for verification.
 * Gamepad (controls evidenced in-engine + web description;
 * Esc/pause semantics still UNCONFIRMED): D-pad/left stick=
 * arrows, A/X=Space fire, B/LB=Alt air support, Y/Start=Enter,
 * Select=Esc, RB=display filter, RT/LT=cheat placeholder
 * (CAPS/F8, no addresses located, honest no-op).  Menu works
 * with arrows+Enter, so pad play does not need the mouse.
 * MIDI: MPU-401 UART 330/331h forwarded to WinMM device chosen
 * by RETRODOS_MIDI_DEVICE (F2) / BATTLEEU_MIDI_DEVICE override;
 * headless counted + BATTLEEU_MIDI_DUMP=FILE.
 * Env prefix BATTLEEU_; PEVIL_ fallback kept from the fork. */
#include "rt.h"
#include "sound.h"

#include <setjmp.h>
#include <stdlib.h>
#include <string.h>
/* Windows: setenv comes from win_compat.h (_putenv_s macro). */

extern jmp_buf rt_stop_jmp;
extern int rt_stop_armed;

/* PEVIL_ -> BATTLEEU_ environment compatibility shim.  Runs before any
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
        char battleeu_name[64], pevil_name[64];
        snprintf(battleeu_name, sizeof(battleeu_name), "BATTLEEU_%s", names[i]);
        snprintf(pevil_name, sizeof(pevil_name), "PEVIL_%s", names[i]);
        const char *value = getenv(pevil_name);
        if (value && !getenv(battleeu_name)) setenv(battleeu_name, value, 1);
    }
}

int main(int argc, char **argv)
{
    env_compat_shim();
    const char *game_dir = "files";
    const char *overlay_dir = "work/save_overlay";
    static const char *program = NULL; /* NULL = TANK.BAT chain */
    const char *tail_args = NULL;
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
            setenv("BATTLEEU_MAX_FRAMES", argv[++i], 1);
        } else if (strcmp(argv[i], "--screenshot") == 0 && i + 1 < argc) {
            screenshot = argv[++i];
        } else if (strcmp(argv[i], "--keys") == 0 && i + 1 < argc) {
            setenv("BATTLEEU_KEYS", argv[++i], 1);
        } else if (strcmp(argv[i], "--mouse") == 0 && i + 1 < argc) {
            setenv("BATTLEEU_MOUSE", argv[++i], 1);
        } else if (strcmp(argv[i], "--pad") == 0 && i + 1 < argc) {
            setenv("BATTLEEU_PAD", argv[++i], 1);
        } else if (strcmp(argv[i], "--program") == 0 && i + 1 < argc) {
            program = argv[++i];
        } else if (strcmp(argv[i], "--args") == 0 && i + 1 < argc) {
            tail_args = argv[++i];
        } else if (strcmp(argv[i], "--game-dir") == 0 && i + 1 < argc) {
            game_dir = argv[++i];
        } else if (strcmp(argv[i], "--overlay") == 0 && i + 1 < argc) {
            overlay_dir = argv[++i];
        } else if (strcmp(argv[i], "--wav") == 0 && i + 1 < argc) {
            setenv("BATTLEEU_WAV", argv[++i], 1);
        } else {
            fprintf(stderr, "unknown argument: %s\n", argv[i]);
            return 2;
        }
    }

    if (audio >= 0) {
        setenv("BATTLEEU_AUDIO", audio ? "1" : "0", 1);
    } else if (sdl && !getenv("BATTLEEU_AUDIO")) {
        setenv("BATTLEEU_AUDIO", "1", 1);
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
        /* TANK.BAT chain: tankttl %1 %2 %3 then showtank %1 %2 %3,
         * run sequentially in one process (resident/EMS state and
         * the frame clock persist, as under DOS COMMAND.COM).
         * BATTLEEU_CHAIN overrides; --program runs a single module. */
        if (!tail_args) tail_args = getenv("BATTLEEU_ARGS");
        if (!tail_args) {
            /* RetroDOS F2 music choice -> TANK.BAT arg (evidenced:
             * no arg/M = MIDI .MID via MPU-401, A = Adlib .MUS/.SND
             * OPL, S = MIDI loaded but silent -- likely SB mode
             * needing further args, UNCONFIRMED; map SB to S so
             * the choice is at least honoured, AUTO/MIDI to the
             * native MIDI default). */
            const char *music = getenv("RETRODOS_MUSIC");
            tail_args = music && strcmp(music, "OPL") == 0 ? "A"
                      : music && strcmp(music, "SB") == 0 ? "S" : "";
            if (music && music[0])
                rt_log("music: RETRODOS_MUSIC=%s -> TANK.BAT arg \"%s\"",
                       music, tail_args);
        }
        const char *chain = getenv("BATTLEEU_CHAIN");
        /* RetroDOS frontend always passes --program <entry>; for
         * this title the entry is the TANK.BAT chain, so accept
         * TANK.BAT / CHAIN as the chain alias (integrator: set
         * program="TANK.BAT", detect="TANKTTL.EXE"). */
        if (program && (strcmp(program, "TANK.BAT") == 0 ||
                        strcmp(program, "CHAIN") == 0))
            program = NULL;
        if ((!chain || !chain[0]) && !program)
            chain = "TANKTTL.EXE,SHOWTANK.EXE";
        if (chain && chain[0]) {
            char buf[512];
            char *items[16];
            int nitems = 0;
            snprintf(buf, sizeof(buf), "%s", chain);
            /* Parse fully first: dos_run uses strtok internally. */
            for (char *tok = strtok(buf, ","); tok && nitems < 16; tok = strtok(NULL, ","))
                items[nitems++] = tok;
            for (int i = 0; i < nitems; i++) {
                char *sp = strchr(items[i], ' ');
                const char *tail = tail_args;
                if (sp) { *sp = 0; tail = sp + 1; }
                rt_log("chain: running %s %s", items[i], tail);
                code = dos_run(&cpu, items[i], tail);
                rt_log("chain: %s exit %d", items[i], code);
                if (i + 1 < nitems) {
                    /* Sequential foreground programs, no TSRs in
                     * TANK.BAT: a stage that exits via the IRQ
                     * longjmp path (TANKTTL Adlib mode INT 08h)
                     * never restores its vectors, and the stale
                     * handler HLTs the next stage.  Reset IVT to
                     * BIOS stubs + IF between stages, as a clean
                     * COMMAND.COM prompt would present. */
                    for (int n = 0; n < 256; n++) {
                        uint16_t off = (uint16_t)(0x100 + n * 4);
                        cpu.mem[n * 4] = (uint8_t)off;
                        cpu.mem[n * 4 + 1] = (uint8_t)(off >> 8);
                        cpu.mem[n * 4 + 2] = 0x00;
                        cpu.mem[n * 4 + 3] = 0xF0;
                    }
                    cpu.flags |= F_IF;
                    rt_log("chain: interrupt vectors reset between stages");
                }
            }
        } else {
            code = dos_run(&cpu, program, tail_args);
        }
    } else {
        rt_log("run stopped at frame %llu, icount %llu",
               (unsigned long long)machine_frame_count(),
               (unsigned long long)cpu.icount);
    }
    rt_stop_armed = 0;
    { const char *dump = getenv("BATTLEEU_DUMP");
      if (dump) { FILE *f = fopen(dump, "wb"); if (f) { fwrite(cpu.mem, 1, RT_MEMORY_SIZE, f); fclose(f); } } }
    sound_finish(cpu.icount);
    if (screenshot) machine_write_screenshot(screenshot);
    machine_log_unknowns();
    dos_log_unknowns();
    /* SHOWTANK's normal quit (menu 離開) exits DOS with code 1
     * (verified headless: down,down,enter -> EXIT SHOWTANK code 1,
     * video mode 03h restored).  That is not an engine error --
     * rt_fatal exits 3, HLT exits 2 -- so normalize guest 1 to
     * host 0, otherwise the RetroDOS frontend pops an error box
     * (錯誤碼 1) after every normal quit (Chang 2026-12-13). */
    rt_log("done: exit %d%s, frame %llu, icount %llu", code,
           code == 1 ? " (normal: SHOWTANK menu quit exits with code 1)" : "",
           (unsigned long long)machine_frame_count(),
           (unsigned long long)cpu.icount);
    free(cpu.mem);
    return code == 1 ? 0 : code;
}

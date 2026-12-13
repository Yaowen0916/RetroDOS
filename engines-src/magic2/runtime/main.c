/* MAGIC2 魔法世紀2 (Softstar, 1994) native recompilation: entry.
 * Forked from battleeu/runtime/main.c (latest runtime 2026-12-13:
 * INT6 #UD delivery ported from dif2, IRQ longjmp trampoline,
 * BDA tick, wall/audio pacing, RETRODOS_MOUSE F2 gate,
 * RETRODOS_MIDI_DEVICE MPU-401 WinMM forwarding).
 * Interpreter-only (gen_stub empty module table).
 * Private research; Chang's files only, never distributed.
 *
 * Usage: magic2 [--sdl] [--audio|--no-audio] [--frames N]
 *             [--screenshot FILE.ppm] [--keys "120:space,240:enter"]
 *             [--mouse "20500:move:160:90,20600:left:click"]
 *             [--pad "20500:a:click,22000:dpad_down:down"]
 *             [--program MG2.EXE] [--args "..."]
 *             [--game-dir DIR] [--overlay DIR] [--wav FILE.wav]
 * Default launch follows PLAY.BAT: MG2.EXE (3,440 B launcher;
 * MM2.EXE 244,880 B is the main program, MARK.EXE the logo
 * module -- chain to be confirmed by boot trace).  --program
 * PLAY.BAT is accepted as an alias for MG2.EXE (RetroDOS
 * frontend convention); MAGIC2_CHAIN="A.EXE,B.EXE" overrides.
 *
 * Controls: no public manual/key table found on the web
 * (2026-12-13 search; only genre/series info).  Keyboard/mouse
 * semantics are therefore UNCONFIRMED until evidenced
 * in-engine; see MILESTONE1.md.  SDL mouse is gated by the
 * RetroDOS F2 switch RETRODOS_MOUSE (Chang: mouse OFF by
 * default, F2 to enable); scripted --mouse always works
 * headless.  Gamepad mapping is provisional/unconfirmed.
 * Cheats: no addresses located; CAPS/RT/F8/LT honest no-op
 * placeholder with overlay note.
 * MIDI: MPU-401 UART 330/331h forwarded to WinMM device chosen
 * by RETRODOS_MIDI_DEVICE (F2) / MAGIC2_MIDI_DEVICE override;
 * headless counted + MAGIC2_MIDI_DUMP=FILE.
 * Env prefix MAGIC2_; PEVIL_ fallback kept from the fork. */
#include "rt.h"
#include "sound.h"

#include <setjmp.h>
#include <stdlib.h>
#include <string.h>
/* Windows: setenv comes from win_compat.h (_putenv_s macro). */

extern jmp_buf rt_stop_jmp;
extern int rt_stop_armed;

/* PEVIL_ -> MAGIC2_ environment compatibility shim.  Runs before any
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
        char magic2_name[64], pevil_name[64];
        snprintf(magic2_name, sizeof(magic2_name), "MAGIC2_%s", names[i]);
        snprintf(pevil_name, sizeof(pevil_name), "PEVIL_%s", names[i]);
        const char *value = getenv(pevil_name);
        if (value && !getenv(magic2_name)) setenv(magic2_name, value, 1);
    }
}

int main(int argc, char **argv)
{
    env_compat_shim();
    const char *game_dir = "files";
    const char *overlay_dir = "work/save_overlay";
    static const char *program = "MG2.EXE"; /* PLAY.BAT entry */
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
            setenv("MAGIC2_MAX_FRAMES", argv[++i], 1);
        } else if (strcmp(argv[i], "--screenshot") == 0 && i + 1 < argc) {
            screenshot = argv[++i];
        } else if (strcmp(argv[i], "--keys") == 0 && i + 1 < argc) {
            setenv("MAGIC2_KEYS", argv[++i], 1);
        } else if (strcmp(argv[i], "--mouse") == 0 && i + 1 < argc) {
            setenv("MAGIC2_MOUSE", argv[++i], 1);
        } else if (strcmp(argv[i], "--pad") == 0 && i + 1 < argc) {
            setenv("MAGIC2_PAD", argv[++i], 1);
        } else if (strcmp(argv[i], "--program") == 0 && i + 1 < argc) {
            program = argv[++i];
        } else if (strcmp(argv[i], "--args") == 0 && i + 1 < argc) {
            tail_args = argv[++i];
        } else if (strcmp(argv[i], "--game-dir") == 0 && i + 1 < argc) {
            game_dir = argv[++i];
        } else if (strcmp(argv[i], "--overlay") == 0 && i + 1 < argc) {
            overlay_dir = argv[++i];
        } else if (strcmp(argv[i], "--wav") == 0 && i + 1 < argc) {
            setenv("MAGIC2_WAV", argv[++i], 1);
        } else {
            fprintf(stderr, "unknown argument: %s\n", argv[i]);
            return 2;
        }
    }

    if (audio >= 0) {
        setenv("MAGIC2_AUDIO", audio ? "1" : "0", 1);
    } else if (sdl && !getenv("MAGIC2_AUDIO")) {
        setenv("MAGIC2_AUDIO", "1", 1);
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
        if (!tail_args) tail_args = getenv("MAGIC2_ARGS");
        if (!tail_args) tail_args = "";
        const char *chain = getenv("MAGIC2_CHAIN");
        /* RetroDOS frontend passes --program <entry>; accept
         * PLAY.BAT as alias for the MG2.EXE launcher it runs. */
        if (program && strcmp(program, "PLAY.BAT") == 0)
            program = "MG2.EXE";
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
    { const char *dump = getenv("MAGIC2_DUMP");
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

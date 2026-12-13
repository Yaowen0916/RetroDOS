/* AIR (爆笑出擊) native recompilation: entry point.
 * Forked from pevil/runtime/main.c.
 *
 * Usage: pms [--sdl] [--audio|--no-audio] [--frames N]
 *             [--screenshot FILE.ppm] [--keys "120:space,240:enter"]
 *             [--mouse "20500:right:click,22000:left:click"]
 *             [--pad "20500:y:click,22000:a:click"]
 *             [--program AIR.EXE] [--game-dir DIR] [--overlay DIR]
 *             [--wav FILE.wav]
 * --wav (or PMS_WAV=FILE) captures mixed OPL2/SB/speaker audio at
 * 44,100 Hz, driven by emulated time; PMS_SOUND_STATS=1 dumps port
 * histograms and PMS_SOUND_LOG=FILE logs every sound-port access.
 * Realtime SDL audio output is on by default with --sdl (or alone
 * with --audio, no window); --no-audio / PMS_AUDIO=0 disables it,
 * PMS_AUDIO_PACING=0 disables its realtime pacing (samples over
 * the queue cap are dropped instead).  Headless runs stay silent
 * unless --audio/PMS_AUDIO=1 is given.
 *
 * Mouse (SDL window or scripted --mouse/PMS_MOUSE): INT 33h driver
 * plus JOYMOUSE-style keyboard emulation -- left=Space
 * (confirm/action), right=Enter (main menu), middle=Ctrl (cancel),
 * wheel/motion=arrows.  The game itself never calls INT 33h.
 * Gamepad (XInput/SDL, hot plug, or scripted --pad/PMS_PAD):
 * D-pad/left stick=arrows, A/X=Space, Y/Start=Enter, B=Ctrl,
 * Select=Esc, RT=secret shop (CAPS: PM2 Q+R+N+F12 + held guest
 * F10, click town/shop street; PM1 held guest F10 for clothing
 * secret), LT=money (F8: PM2 top-up 999999, PM1 F10 pulse for
 * clothing money secret), RB=display filter, LB=Alt.
 * Headless by default: runs AIR.EXE (the launcher that chains
 * MARK/ST/RPG/T/CNAME/ATTACK, per PLAY.BAT) from the game folder, which is
 * mounted as the guest's \AIR directory (see dos.c mount_strip);
 * logs module EXEC/file/unknown-service evidence to stderr, and can
 * dump the planar VGA framebuffer (X-mode, height derived from
 * the CRTC: title 320x200, possibly 320x240 in game) as a PPM.  PMS_SCREENSHOT_AT="600:a.ppm"
 * dumps at a frame; PMS_HEIGHT=N forces the render height.
 *
 * Environment variables use the PMS_ prefix; the old PEVIL_ names
 * are still honoured as a fallback (copied over at startup when the
 * PMS_ name is unset), so PEVIL-era scripts keep working. */
#include "rt.h"
#include "sound.h"

#include <setjmp.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#ifdef _WIN32
static int setenv(const char *n, const char *v, int o) { (void)o; char b[4096]; snprintf(b,sizeof b,"%s=%s",n,v); return _putenv(b); }
#endif

extern jmp_buf rt_stop_jmp;
extern int rt_stop_armed;

/* PEVIL_ -> PMS_ environment compatibility shim.  Runs before any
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
        char air_name[64], pevil_name[64];
        snprintf(air_name, sizeof(air_name), "PMS_%s", names[i]);
        snprintf(pevil_name, sizeof(pevil_name), "PEVIL_%s", names[i]);
        const char *value = getenv(pevil_name);
        if (value && !getenv(air_name)) setenv(air_name, value, 1);
    }
}

int main(int argc, char **argv)
{
    env_compat_shim();
    const char *game_dir = "files";
    const char *overlay_dir = "work/save_overlay";
    static const char *program = "PM2.EXE";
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
            setenv("PMS_MAX_FRAMES", argv[++i], 1);
        } else if (strcmp(argv[i], "--screenshot") == 0 && i + 1 < argc) {
            screenshot = argv[++i];
        } else if (strcmp(argv[i], "--keys") == 0 && i + 1 < argc) {
            setenv("PMS_KEYS", argv[++i], 1);
        } else if (strcmp(argv[i], "--mouse") == 0 && i + 1 < argc) {
            setenv("PMS_MOUSE", argv[++i], 1);
        } else if (strcmp(argv[i], "--pad") == 0 && i + 1 < argc) {
            setenv("PMS_PAD", argv[++i], 1);
        } else if (strcmp(argv[i], "--program") == 0 && i + 1 < argc) {
            program = argv[++i];
        } else if (strcmp(argv[i], "--game-dir") == 0 && i + 1 < argc) {
            game_dir = argv[++i];
        } else if (strcmp(argv[i], "--overlay") == 0 && i + 1 < argc) {
            overlay_dir = argv[++i];
        } else if (strcmp(argv[i], "--wav") == 0 && i + 1 < argc) {
            setenv("PMS_WAV", argv[++i], 1);
        } else {
            fprintf(stderr, "unknown argument: %s\n", argv[i]);
            return 2;
        }
    }

    /* The --program argument is authoritative for PM1 vs PM2
     * (Chang 2026-12-13: PM1 window showed the PM2 title).
     * PMS_CODE from the frontend could be missing/stale when an
     * older frontend or a direct engine launch is used, and the
     * title/cheat/CNF-overlay logic all key off it -- derive it
     * from the program actually being run instead. */
    if (strcasecmp(program, "AUTOEXEC.EXE") == 0)
        setenv("PMS_CODE", "PM", 1);
    else if (strcasecmp(program, "PM2.EXE") == 0)
        setenv("PMS_CODE", "PM2", 1);
    rt_log("pms: program %s code %s", program,
           getenv("PMS_CODE") ? getenv("PMS_CODE") : "(unset)");

    if (audio >= 0) {
        setenv("PMS_AUDIO", audio ? "1" : "0", 1);
    } else if (sdl && !getenv("PMS_AUDIO")) {
        setenv("PMS_AUDIO", "1", 1);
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
        /* PMS_CHAIN="R_EMS.EXE,GO.EXE": run programs sequentially in
         * one process so EMS handles / resident state persist
         * (the DOMO chain manager does the same via EXEC). */
        const char *chain = getenv("PMS_CHAIN");
        if (!chain && strcmp(program, "AUTOEXEC.EXE") == 0)
            chain = "DRVKANJI.COM SET,HANDRV.EXE,MUSDRV.EXE,AUTOEXEC.EXE"; /* PM.BAT */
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
                const char *tail = "";
                if (sp) { *sp = 0; tail = sp + 1; }
                rt_log("chain: running %s %s", items[i], tail);
                code = dos_run(&cpu, items[i], tail);
                rt_log("chain: %s exit %d", items[i], code);
            }
        } else {
            code = dos_run(&cpu, program, "");
        }
    } else {
        rt_log("run stopped at frame %llu, icount %llu",
               (unsigned long long)machine_frame_count(),
               (unsigned long long)cpu.icount);
    }
    rt_stop_armed = 0;
    { const char *dump = getenv("PMS_DUMP");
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

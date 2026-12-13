/* IBM PC machine for Prince of Evil: planar VGA, ports, BIOS, PIC/PIT,
 * keyboard, headless framebuffer dump and optional SDL presentation.
 * SDL presentation is 4:3 (960x720 resizable window, 320x240 logical
 * letterbox, so the 320x200 graphics frame and the 640x400 text frame
 * are both stretched to 4:3 as on a period CRT); F10 cycles the display
 * filters in filters.c (Original/xBRZ/hqx/Super Eagle/CRT/ScaleFX,
 * PEVIL_FILTER=name|0-5 picks the initial mode) and is not sent to the
 * guest.  Host cheats (also intercepted, never sent to the guest):
 * CAPS LOCK toggles god mode, F8 refills ammo/lives; see the cheat
 * block below machine_write_screenshot.  Gamepad (XInput/SDL, hot
 * plug, or scripted --pad/PEVIL_PAD): D-pad/left stick=arrows,
 * A=Space attack, X=Alt select weapons, Y=Enter special/confirm,
 * B=Shift special, Select=Esc options, Start=P pause, LB=M map,
 * L3/R3=Y/N (CONTINUE), RT=god mode toggle, LT=ammo/lives max,
 * RB=display filter; see the gamepad section after the cheats and
 * GAMEPAD_UPDATE.md.  PEVIL_PAD_SELFTEST=1 exercises the mapping.
 *
 * Sound lives in sound.c (AdLib/OPL2 388h/389h, Sound Blaster
 * 220h-22Fh, 8237 DMA, PC speaker, WAV capture).  Unknown ports and
 * interrupts are logged once and counted, never silently faked as success
 * beyond returning a documented idle value. */
#include "rt.h"
#include "sound.h"

#include <ctype.h>
#include <setjmp.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

#ifdef PEVIL_SDL
#include <SDL3/SDL.h>

#include "filters.h"
#endif

#define ICOUNTS_PER_SECOND 25000000ull
#define VGA_FRAME_ICOUNTS (ICOUNTS_PER_SECOND / 70)

extern jmp_buf rt_stop_jmp;
extern int rt_stop_armed;

/* ---- VGA state ---- */
static uint8_t vga_planes[4][65536];
static uint8_t vga_latch[4];
static uint8_t seq_regs[32], gc_regs[16], crtc_regs[32], attr_regs[32];
static uint8_t seq_index, gc_index, crtc_index, attr_index;
static int attr_flipflop;
static uint8_t misc_output = 0x63;
static uint8_t pel_mask = 0xFF;
static uint8_t dac[256][3];
static uint8_t dac_write_index, dac_read_index;
static int dac_write_component, dac_read_component;
static int video_mode = 3;
static int text_mode = 1;
static int graphics_active;
static uint64_t frame_count;
static uint64_t next_frame_icount;
static int sdl_enabled;
static uint64_t max_frames;
static char screenshot_schedule[1024];

/* ---- PIC / PIT / keyboard ---- */
static uint8_t pic_mask = 0xB8;
static uint8_t pic_in_service;
static uint8_t pit_divisor_lo[3];
static int pit_flipflop[3];
static uint16_t pit_divisor[3] = {0, 0, 0};
static uint64_t next_timer_icount;
static uint8_t keyboard_queue[256];
static int keyboard_head, keyboard_tail;
static uint8_t keyboard_last_scancode;
static uint8_t port61_state;
static uint16_t bios_keys[64];
static int bios_key_head, bios_key_tail;
static uint8_t shift_state;
static int exit_requested;

/* ---- unknown port / interrupt accounting ---- */
static unsigned unknown_port_reads[65536 / 32];
static unsigned unknown_port_writes[65536 / 32];
static unsigned unknown_ints[256];

static void note_unknown_port(int write, uint16_t port)
{
    unsigned *table = write ? unknown_port_writes : unknown_port_reads;
    unsigned bit = 1u << (port & 31);
    if (!(table[port >> 5] & bit)) {
        table[port >> 5] |= bit;
        rt_log("unknown port %s %04xh", write ? "write" : "read", port);
    }
}

void machine_log_unknowns(void)
{
    int reads = 0, writes = 0;
    for (int i = 0; i < 65536 / 32; i++) {
        reads += __builtin_popcount(unknown_port_reads[i]);
        writes += __builtin_popcount(unknown_port_writes[i]);
    }
    sound_dump_stats();
    rt_log("unknown ports: %d read, %d write (listed above at first use)", reads, writes);
    for (int n = 0; n < 256; n++) {
        if (unknown_ints[n]) rt_log("unknown/unhandled INT %02xh x%u", n, unknown_ints[n]);
    }
}

void machine_set_exit_requested(void) { exit_requested = 1; }
int machine_exit_requested(void) { return exit_requested; }
uint64_t machine_frame_count(void) { return frame_count; }
void machine_set_sdl(int enabled) { sdl_enabled = enabled; }
uint8_t machine_pic_mask(void) { return pic_mask; }

static void stop_run(const char *reason)
{
    rt_log("stop: %s (frame %llu)", reason, (unsigned long long)frame_count);
    if (rt_stop_armed) longjmp(rt_stop_jmp, 1);
    exit(0);
}

/* ---- planar VGA memory ---- */
static int vga_chain4(void) { return (seq_regs[4] & 0x08) != 0; }

static uint8_t rotate_byte(uint8_t value, int count)
{
    count &= 7;
    return count ? (uint8_t)((value >> count) | (value << (8 - count))) : value;
}

static uint8_t apply_function(uint8_t data, uint8_t latch)
{
    switch ((gc_regs[3] >> 3) & 3) {
    case 1: return data & latch;
    case 2: return data | latch;
    case 3: return data ^ latch;
    default: return data;
    }
}

uint8_t machine_mmio_read8(Cpu *c, uint32_t linear)
{
    (void)c;
    uint32_t offset = linear - 0xA0000;
    uint32_t address = vga_chain4() ? (offset >> 2) : (offset & 0xFFFF);
    for (int plane = 0; plane < 4; plane++) vga_latch[plane] = vga_planes[plane][address];
    rt_changes++;
    if ((gc_regs[5] & 0x08) == 0) { /* read mode 0 */
        return vga_planes[gc_regs[4] & 3][address];
    }
    /* read mode 1: colour compare */
    uint8_t result = 0xFF;
    for (int plane = 0; plane < 4; plane++) {
        if (!(gc_regs[7] & (1 << plane))) continue;
        uint8_t compare = (gc_regs[2] & (1 << plane)) ? 0xFF : 0x00;
        result &= (uint8_t)~(vga_planes[plane][address] ^ compare);
    }
    return result;
}

void machine_mmio_write8(Cpu *c, uint32_t linear, uint8_t value)
{
    (void)c;
    uint32_t offset = linear - 0xA0000;
    uint32_t address = vga_chain4() ? (offset >> 2) : (offset & 0xFFFF);
    graphics_active = 1;
    uint8_t map_mask = seq_regs[2] & 0x0F;
    if (vga_chain4()) map_mask = (uint8_t)(1u << (offset & 3));
    int write_mode = gc_regs[5] & 3;
    uint8_t rotated = rotate_byte(value, gc_regs[3] & 7);
    rt_changes++;
    for (int plane = 0; plane < 4; plane++) {
        if (!(map_mask & (1 << plane))) continue;
        uint8_t data;
        uint8_t bit_mask = gc_regs[8];
        switch (write_mode) {
        case 1:
            data = vga_latch[plane];
            bit_mask = 0xFF;
            break;
        case 2:
            data = apply_function((value & (1 << plane)) ? 0xFF : 0x00, vga_latch[plane]);
            break;
        case 3:
            data = gc_regs[0] & (1 << plane) ? 0xFF : 0x00;
            bit_mask &= rotated;
            break;
        default:
            data = (gc_regs[1] & (1 << plane)) ? (gc_regs[0] & (1 << plane) ? 0xFF : 0x00) : rotated;
            data = apply_function(data, vga_latch[plane]);
            break;
        }
        vga_planes[plane][address] =
            (uint8_t)((data & bit_mask) | (vga_latch[plane] & (uint8_t)~bit_mask));
    }
}

uint16_t machine_mmio_read16(Cpu *c, uint32_t linear)
{
    return (uint16_t)(machine_mmio_read8(c, linear) | (machine_mmio_read8(c, linear + 1) << 8));
}

void machine_mmio_write16(Cpu *c, uint32_t linear, uint16_t value)
{
    machine_mmio_write8(c, linear, (uint8_t)value);
    machine_mmio_write8(c, linear + 1, (uint8_t)(value >> 8));
}

/* ---- rendering ---- */
static const uint8_t text_palette[16][3] = {
    {0, 0, 0},       {0, 0, 170},   {0, 170, 0},   {0, 170, 170},
    {170, 0, 0},     {170, 0, 170}, {170, 85, 0},  {170, 170, 170},
    {85, 85, 85},    {85, 85, 255}, {85, 255, 85}, {85, 255, 255},
    {255, 85, 85},   {255, 85, 255},{255, 255, 85},{255, 255, 255},
};

static void render_rgb(uint8_t *rgb, int *width, int *height, const uint8_t *mem)
{
    if (text_mode && !graphics_active) {
        *width = 640;
        *height = 400;
        /* Text glyphs are not rendered (no ROM font); cells are drawn as
         * foreground/background blocks and the text is logged by
         * machine_write_screenshot.  Graphics mode is fully rendered. */
        for (int row = 0; row < 25; row++) {
            for (int col = 0; col < 80; col++) {
                uint8_t ch = mem[0xB8000 + (row * 80 + col) * 2];
                uint8_t attr = mem[0xB8000 + (row * 80 + col) * 2 + 1];
                const uint8_t *fg = text_palette[attr & 0x0F];
                const uint8_t *bg = text_palette[(attr >> 4) & 0x07];
                for (int y = 0; y < 16; y++) {
                    for (int x = 0; x < 8; x++) {
                        int on = ch != ' ' && ch != 0 && x > 0 && x < 7 && y > 2 && y < 13;
                        const uint8_t *colour = on ? fg : bg;
                        uint8_t *pixel = rgb + ((row * 16 + y) * 640 + col * 8 + x) * 3;
                        pixel[0] = colour[0];
                        pixel[1] = colour[1];
                        pixel[2] = colour[2];
                    }
                }
            }
        }
        return;
    }
    *width = 320;
    *height = 200;
    uint32_t start = ((uint32_t)crtc_regs[0x0C] << 8) | crtc_regs[0x0D];
    uint32_t pitch = crtc_regs[0x13] ? (uint32_t)crtc_regs[0x13] * 2 : 80;
    for (int y = 0; y < 200; y++) {
        for (int x = 0; x < 320; x++) {
            uint32_t address = (start + (uint32_t)y * pitch + (uint32_t)(x >> 2)) & 0xFFFF;
            uint8_t index = vga_planes[x & 3][address] & pel_mask;
            uint8_t *pixel = rgb + (y * 320 + x) * 3;
            for (int component = 0; component < 3; component++) {
                uint8_t value = dac[index][component] & 0x3F;
                pixel[component] = (uint8_t)((value << 2) | (value >> 4));
            }
        }
    }
}

int machine_write_screenshot(const char *path)
{
    static uint8_t rgb[640 * 400 * 3];
    int width = 0, height = 0;
    /* mem is reachable through the global CPU memory set in machine_init */
    extern uint8_t *machine_cpu_memory;
    render_rgb(rgb, &width, &height, machine_cpu_memory);
    FILE *file = fopen(path, "wb");
    if (!file) {
        rt_log("screenshot: cannot write %s", path);
        return 0;
    }
    fprintf(file, "P6\n%d %d\n255\n", width, height);
    fwrite(rgb, 1, (size_t)width * height * 3, file);
    fclose(file);
    unsigned nonzero = 0;
    for (int i = 0; i < width * height * 3; i++) nonzero += rgb[i] != 0;
    rt_log("screenshot %s: %dx%d mode %02xh start %04xh nonzero %u/%d bytes", path, width, height,
           video_mode, (crtc_regs[0x0C] << 8) | crtc_regs[0x0D], nonzero, width * height * 3);
    if (text_mode && !graphics_active) {
        for (int row = 0; row < 25; row++) {
            char line[81];
            int any = 0;
            for (int col = 0; col < 80; col++) {
                uint8_t ch = machine_cpu_memory[0xB8000 + (row * 80 + col) * 2];
                line[col] = ch >= 0x20 && ch < 0x7F ? (char)ch : ' ';
                any |= line[col] != ' ';
            }
            line[80] = 0;
            if (any) rt_log("text|%s|", line);
        }
    }
    return 1;
}

uint8_t *machine_cpu_memory;

/* ---- host cheats: CAPS LOCK god mode, F8 ammo/lives refill ----
 * Prince of Evil has no MP.  Its resources are HP, weapon ammo and
 * continues, all in the 0x5D7-byte shared state each LEVEL/BOSS module
 * copies in via INT 61h BX=0 (and back out with BX=2, so cheat writes
 * persist across module changes and into saves):
 *   +0x2C word  HP, max 0x77=119 (heal cap / continue reset in every
 *               LEVEL/BOSS module; damage subtracts here, death at 0)
 *   +0x2E word  HP display value, animated down toward +0x2C
 *   +0x30 word  poison flag (1 = periodic damage), +0x32 its timer
 *   +0x6E word  ammo for weapon 0x52, BCD, cap 0x999 (pickup 0x55)
 *   +0x72 word  ammo for weapon 0x54, BCD, cap 0x999 (pickup 0x56);
 *               weapon 0x53 is melee and uses no ammo
 *   +0x74 word  current weapon (0x52/0x53/0x54, Alt cycles)
 *   +0x76 word  current weapon's ammo (mirror of its slot above)
 *   +0x5D0 word invincibility timer: while nonzero the damage entry
 *               point ignores hits and poison (continue sets 0x1F4)
 *   +0x5D2 byte continues left (initial 3, one digit shown)
 * God mode rewrites HP to max every frame, clears poison and keeps
 * the invincibility timer topped up, so a hit cannot kill between
 * the damage write and the game's death check in the same loop.
 * F8 sets both ammo types to 999 and continues to 9.
 * The shared copy lives at DS:base in each module, where DS is the
 * module's relocated data segment (load_seg + the placeholder below,
 * the "mov ax, imm / mov ds, ax" at each module entry). */
static const struct {
    const char *module;
    uint16_t ds_placeholder;
    uint16_t shared_base;
} cheat_modules[] = {
    {"LEVEL0", 0x12F1, 0x3198}, {"LEVEL1", 0x1492, 0x3194},
    {"LEVEL2", 0x1492, 0x3194}, {"LEVEL3", 0x1492, 0x3194},
    {"LEVEL4", 0x1492, 0x3194}, {"LEVEL5", 0x1492, 0x3194},
    {"LEVEL6", 0x1492, 0x3194}, {"BOSS1", 0x0FDD, 0x2A72},
    {"BOSS2", 0x0FBA, 0x2A78},  {"BOSS3", 0x0FE8, 0x2A76},
    {"BOSS4", 0x0FB6, 0x2A72},  {"BOSS5", 0x0FD5, 0x2A74},
    {"BOSS6", 0x1031, 0x2A7E},  {"BOSS7", 0x1035, 0x2A7E},
};

#define CHEAT_HP_MAX 0x77
#define CHEAT_AMMO_MAX 0x999 /* BCD 999 */
#define CHEAT_LIVES_MAX 9

static int cheat_god_mode;
static int cheat_caps_down, cheat_f8_down; /* edge detect vs key repeat */
static Cpu *cheat_cpu;                     /* set by machine_poll_events */
static char cheat_overlay_text[48];
static uint64_t cheat_overlay_until_frame;

static void cheat_announce(const char *text)
{
    snprintf(cheat_overlay_text, sizeof(cheat_overlay_text), "%s", text);
    cheat_overlay_until_frame = frame_count + 140; /* ~2 s at 70 Hz */
}

/* Linear address of the shared state in the running LEVEL/BOSS module,
 * or 0 when another module (menus, cutscenes) is running. */
static uint32_t cheat_shared_linear(Cpu *c)
{
    if (!c || !c->module) return 0;
    for (size_t i = 0; i < sizeof(cheat_modules) / sizeof(cheat_modules[0]); i++) {
        if (strcmp(c->module->name, cheat_modules[i].module) == 0) {
            uint16_t ds = (uint16_t)(c->load_seg + cheat_modules[i].ds_placeholder);
            return ((uint32_t)ds << 4) + cheat_modules[i].shared_base;
        }
    }
    return 0;
}

static uint16_t cheat_rd16(Cpu *c, uint32_t shared, uint16_t offset)
{
    return (uint16_t)(c->mem[shared + offset] | (c->mem[shared + offset + 1] << 8));
}

static void cheat_wr16(Cpu *c, uint32_t shared, uint16_t offset, uint16_t value)
{
    if (cheat_rd16(c, shared, offset) != value) rt_changes++;
    c->mem[shared + offset] = (uint8_t)value;
    c->mem[shared + offset + 1] = (uint8_t)(value >> 8);
}

/* Per-frame god-mode upkeep plus optional PEVIL_CHEAT_TRACE=1 state
 * logging (HP/ammo/lives every 100 frames in a stage) for headless
 * verification. */
static void cheat_frame(Cpu *c)
{
    uint32_t shared = cheat_shared_linear(c);
    if (!shared) return;
    if (cheat_god_mode) {
        cheat_wr16(c, shared, 0x2C, CHEAT_HP_MAX);
        cheat_wr16(c, shared, 0x2E, CHEAT_HP_MAX);
        cheat_wr16(c, shared, 0x30, 0); /* poison off */
        if (cheat_rd16(c, shared, 0x5D0) < 4) cheat_wr16(c, shared, 0x5D0, 4);
    }
    static int trace = -1;
    if (trace < 0) trace = getenv("PEVIL_CHEAT_TRACE") != NULL;
    if (trace && frame_count % 100 == 0) {
        rt_log("cheat-trace frame %llu module %s god %d HP %u/%u weapon %02xh "
               "ammo %03xh/%03xh cur %03xh lives %u poison %u invuln %u",
               (unsigned long long)frame_count, c->module->name, cheat_god_mode,
               cheat_rd16(c, shared, 0x2C), cheat_rd16(c, shared, 0x2E),
               cheat_rd16(c, shared, 0x74), cheat_rd16(c, shared, 0x6E),
               cheat_rd16(c, shared, 0x72), cheat_rd16(c, shared, 0x76),
               c->mem[shared + 0x5D2], cheat_rd16(c, shared, 0x30),
               cheat_rd16(c, shared, 0x5D0));
    }
}

static void cheat_toggle_god(void)
{
    cheat_god_mode = !cheat_god_mode;
    cheat_announce(cheat_god_mode ? "God mode on" : "God mode off");
    uint32_t shared = cheat_shared_linear(cheat_cpu);
    if (shared && cheat_god_mode) cheat_frame(cheat_cpu);
    rt_log("cheat: God mode %s (frame %llu, module %s, HP %u)",
           cheat_god_mode ? "on" : "off", (unsigned long long)frame_count,
           cheat_cpu && cheat_cpu->module ? cheat_cpu->module->name : "(none)",
           shared ? cheat_rd16(cheat_cpu, shared, 0x2C) : 0);
}

static void cheat_refill(void)
{
    uint32_t shared = cheat_shared_linear(cheat_cpu);
    if (!shared) {
        cheat_announce("Ammo/lives max (in stage only)");
        rt_log("cheat: F8 ignored outside a stage (frame %llu, module %s)",
               (unsigned long long)frame_count,
               cheat_cpu && cheat_cpu->module ? cheat_cpu->module->name : "(none)");
        return;
    }
    Cpu *c = cheat_cpu;
    uint16_t weapon = cheat_rd16(c, shared, 0x74);
    rt_log("cheat: F8 ammo/lives max (frame %llu, module %s, weapon %02xh, "
           "ammo slots %03xh/%03xh cur %03xh -> 999/999, lives %u -> %d)",
           (unsigned long long)frame_count, c->module->name, weapon,
           cheat_rd16(c, shared, 0x6E), cheat_rd16(c, shared, 0x72),
           cheat_rd16(c, shared, 0x76), c->mem[shared + 0x5D2], CHEAT_LIVES_MAX);
    cheat_wr16(c, shared, 0x6E, CHEAT_AMMO_MAX);
    cheat_wr16(c, shared, 0x72, CHEAT_AMMO_MAX);
    if (weapon == 0x52 || weapon == 0x54) cheat_wr16(c, shared, 0x76, CHEAT_AMMO_MAX);
    c->mem[shared + 0x5D2] = CHEAT_LIVES_MAX;
    rt_changes++;
    cheat_announce("Ammo/Lives max");
}

/* ---- gamepad: XInput/SDL pad -> keyboard scancodes ----
 * Design (GAMEPAD_UPDATE.md): DOS has no XInput, so the runtime adds
 * it the JOYMOUSE way -- the pad presses the same keyboard scancodes
 * the game already polls.  PEVIL is a top-down action RPG (no jump);
 * its keys (DSPOEDOX.DOX in Chang's files + LEVEL0 handler 0x7CAB
 * disassembly, MILESTONE3.md): arrows move, Space attack/action
 * (most pressed), Alt select weapons, Enter use special weapon /
 * menu confirm, Esc options menu (3 items: items/status/system --
 * a MENU key, not cancel), P pause, M map, Shift/Insert special,
 * Ctrl+S sound toggle, Y/N at the CONTINUE prompt.  Mapping puts
 * the frequent combat keys under the thumb: A (south) = Space
 * attack, X (west) = Alt weapon switch (thumb-roll from A), Y
 * (north) = Enter special weapon/confirm (Chang: Enter on Y feels
 * better than on Start), B (east) = Shift special.  Esc goes to
 * Select/Back (Chang: Esc is a menu key, keep it off the face
 * buttons); Start = P, the game's own pause.  LB = M map.  Cheats
 * hide on the triggers: RT toggles god mode (CAPS LOCK), LT refills
 * ammo/lives (F8).  RB cycles the display filter (host F10).
 * L3/R3 send the letters Y/N so a pad-only player can answer the
 * CONTINUE (Y/N) death prompt.  Insert special and Ctrl+S stay
 * keyboard-only (Shift covers the special action; see
 * GAMEPAD_UPDATE.md).  Esc and Enter get a 30-frame minimum hold:
 * the Esc menu loop redraws the whole screen and polls slowly, so
 * a short tap can fall between polls and be missed (MILESTONE4.md
 * needed 800-frame scripted holds); other keys are plain holds so
 * Space attack mashing is not stretched.
 * This section is SDL-free (own button/axis numbering mirroring
 * SDL_GamepadButton/SDL_GamepadAxis) so headless scripted events
 * (--pad / PEVIL_PAD) and PEVIL_PAD_SELFTEST exercise the exact
 * mapping logic; machine_sdl_frame only forwards SDL events. */
enum {
    PAD_SOUTH = 0, PAD_EAST, PAD_WEST, PAD_NORTH, PAD_BACK, PAD_GUIDE,
    PAD_START, PAD_LEFT_STICK, PAD_RIGHT_STICK, PAD_LEFT_SHOULDER,
    PAD_RIGHT_SHOULDER, PAD_DPAD_UP, PAD_DPAD_DOWN, PAD_DPAD_LEFT,
    PAD_DPAD_RIGHT, PAD_BUTTON_COUNT
};
enum {
    PAD_AXIS_LEFTX = 0, PAD_AXIS_LEFTY, PAD_AXIS_RIGHTX, PAD_AXIS_RIGHTY,
    PAD_AXIS_LEFT_TRIGGER, PAD_AXIS_RIGHT_TRIGGER
};
#define PAD_STICK_THRESHOLD 16000 /* as tmix-bin display.c / SWD2 */
#define PAD_TRIGGER_ON 20000      /* hysteresis: on >20000, off <10000, */
#define PAD_TRIGGER_OFF 10000     /* so a held trigger fires once */
#define PAD_MIN_HOLD_FRAMES 30    /* Esc/Enter only; see above */
#define PAD_SOURCE_STICK_X (1u << 30)
#define PAD_SOURCE_STICK_Y (1u << 31)

/* Which pad inputs hold each guest scancode (bit per button, plus the
 * stick sources): the key goes up when the last holder releases, so
 * D-pad+stick never cancel each other.  Same scheme as tmix-bin
 * gamepad_sources / SWD2. */
static uint32_t pad_sources[128];
static uint64_t pad_min_down_frame[128];
static int pad_release_pending[128]; /* deferred Esc/Enter release */
static uint64_t pad_release_frame[128];
static int pad_trigger_held[2];       /* 0 = LT, 1 = RT */
static int pad_filter_cycle_pending;  /* RB: consumed by SDL frame */

static int pad_min_hold(uint8_t code)
{
    return code == 0x01 || code == 0x1C; /* Esc options, Enter confirm */
}

static void pad_hold(uint8_t code, uint32_t source, int down)
{
    uint32_t before = pad_sources[code];
    uint32_t after = down ? before | source : before & ~source;
    pad_sources[code] = after;
    if (!before == !after) return;
    if (after) {
        if (pad_min_hold(code)) {
            pad_min_down_frame[code] = frame_count;
            pad_release_pending[code] = 0;
        }
        machine_key_scancode(code, 1);
    } else if (pad_min_hold(code) &&
               frame_count < pad_min_down_frame[code] + PAD_MIN_HOLD_FRAMES) {
        /* Too short for the menu loop to see: keep the key down until
         * the minimum hold elapses (pad_poll_frame releases it). */
        pad_release_pending[code] = 1;
        pad_release_frame[code] = pad_min_down_frame[code] + PAD_MIN_HOLD_FRAMES;
    } else {
        machine_key_scancode(code, 0);
    }
}

static void pad_poll_frame(void)
{
    for (int code = 0; code < 128; code++) {
        if (pad_release_pending[code] && frame_count >= pad_release_frame[code] &&
            !pad_sources[code]) {
            pad_release_pending[code] = 0;
            machine_key_scancode((uint8_t)code, 0);
        }
    }
}

/* Button -> guest scancode, 0 = host action / unmapped. */
static uint8_t pad_button_scancode(int button)
{
    switch (button) {
    case PAD_DPAD_UP: return 0x48;
    case PAD_DPAD_DOWN: return 0x50;
    case PAD_DPAD_LEFT: return 0x4B;
    case PAD_DPAD_RIGHT: return 0x4D;
    case PAD_SOUTH: return 0x39;          /* A = Space (attack) */
    case PAD_WEST: return 0x38;           /* X = Alt (select weapons) */
    case PAD_NORTH: return 0x1C;          /* Y = Enter (special/confirm) */
    case PAD_EAST: return 0x2A;           /* B = Shift (special) */
    case PAD_BACK: return 0x01;           /* Select = Esc (options menu) */
    case PAD_START: return 0x19;          /* Start = P (pause) */
    case PAD_LEFT_SHOULDER: return 0x32;  /* LB = M (map) */
    case PAD_LEFT_STICK: return 0x15;     /* L3 = Y (CONTINUE yes) */
    case PAD_RIGHT_STICK: return 0x31;    /* R3 = N (CONTINUE no) */
    default: return 0;                    /* RB host filter; Guide free */
    }
}

static const char *pad_button_name(int button)
{
    static const char *const names[PAD_BUTTON_COUNT] = {
        "A", "B", "X", "Y", "Select", "Guide", "Start", "L3", "R3",
        "LB", "RB", "DpadUp", "DpadDown", "DpadLeft", "DpadRight",
    };
    return button >= 0 && button < PAD_BUTTON_COUNT ? names[button] : "?";
}

static void pad_button_event(int button, int down, const char *source)
{
    if (button < 0 || button >= PAD_BUTTON_COUNT) return;
    rt_log("pad: %s %s (frame %llu, %s)", pad_button_name(button),
           down ? "down" : "up", (unsigned long long)frame_count, source);
    if (button == PAD_RIGHT_SHOULDER) {
        if (down) pad_filter_cycle_pending = 1; /* host F10 filter */
        return;
    }
    uint8_t code = pad_button_scancode(button);
    if (code) pad_hold(code, 1u << button, down);
}

static void pad_axis_event(int axis, int value, const char *source)
{
    switch (axis) {
    case PAD_AXIS_LEFTX:
        pad_hold(0x4B, PAD_SOURCE_STICK_X, value < -PAD_STICK_THRESHOLD);
        pad_hold(0x4D, PAD_SOURCE_STICK_X, value > PAD_STICK_THRESHOLD);
        break;
    case PAD_AXIS_LEFTY:
        pad_hold(0x48, PAD_SOURCE_STICK_Y, value < -PAD_STICK_THRESHOLD);
        pad_hold(0x50, PAD_SOURCE_STICK_Y, value > PAD_STICK_THRESHOLD);
        break;
    case PAD_AXIS_LEFT_TRIGGER:
    case PAD_AXIS_RIGHT_TRIGGER: {
        int which = axis == PAD_AXIS_RIGHT_TRIGGER;
        if (!pad_trigger_held[which] && value > PAD_TRIGGER_ON) {
            pad_trigger_held[which] = 1;
            rt_log("pad: %s trigger (value %d, frame %llu, %s) -> %s",
                   which ? "RT" : "LT", value,
                   (unsigned long long)frame_count, source,
                   which ? "god mode toggle (CAPS)" : "ammo/lives max (F8)");
            /* Reuse the host cheat keys so there is one cheat path:
             * CAPS LOCK toggles god, F8 refills ammo/lives. */
            machine_key_scancode(which ? 0x3A : 0x42, 1);
            machine_key_scancode(which ? 0x3A : 0x42, 0);
        } else if (pad_trigger_held[which] && value < PAD_TRIGGER_OFF) {
            pad_trigger_held[which] = 0;
        }
        break;
    }
    default:
        break; /* right stick unmapped: no camera to move */
    }
}

/* Pad removed: release everything it held (Esc/Enter still honour
 * the minimum hold via pad_poll_frame). */
static void pad_release_all(const char *source)
{
    for (int button = 0; button < PAD_BUTTON_COUNT; button++) {
        uint8_t code = pad_button_scancode(button);
        if (code && (pad_sources[code] & (1u << button)))
            pad_hold(code, 1u << button, 0);
    }
    pad_hold(0x4B, PAD_SOURCE_STICK_X, 0);
    pad_hold(0x4D, PAD_SOURCE_STICK_X, 0);
    pad_hold(0x48, PAD_SOURCE_STICK_Y, 0);
    pad_hold(0x50, PAD_SOURCE_STICK_Y, 0);
    pad_trigger_held[0] = pad_trigger_held[1] = 0;
    rt_log("pad: released all (frame %llu, %s)",
           (unsigned long long)frame_count, source);
}

/* PEVIL_PAD_SELFTEST=1: drive the mapping logic headlessly and check
 * the scancodes it emits, by observing pad_sources and the keyboard
 * queue tail.  Runs at machine_init, restores clean state after. */
static void pad_selftest(void)
{
    if (!getenv("PEVIL_PAD_SELFTEST")) return;
    int failures = 0;
#define PAD_CHECK(cond, what)                                               \
    do {                                                                    \
        if (!(cond)) { failures++; rt_log("pad selftest: FAIL %s", what); } \
    } while (0)
    /* Face buttons + Select/Start/LB/L3/R3 mapping table. */
    PAD_CHECK(pad_button_scancode(PAD_SOUTH) == 0x39, "A=Space");
    PAD_CHECK(pad_button_scancode(PAD_WEST) == 0x38, "X=Alt");
    PAD_CHECK(pad_button_scancode(PAD_NORTH) == 0x1C, "Y=Enter");
    PAD_CHECK(pad_button_scancode(PAD_EAST) == 0x2A, "B=Shift");
    PAD_CHECK(pad_button_scancode(PAD_BACK) == 0x01, "Select=Esc");
    PAD_CHECK(pad_button_scancode(PAD_START) == 0x19, "Start=P");
    PAD_CHECK(pad_button_scancode(PAD_LEFT_SHOULDER) == 0x32, "LB=M");
    PAD_CHECK(pad_button_scancode(PAD_LEFT_STICK) == 0x15, "L3=Y");
    PAD_CHECK(pad_button_scancode(PAD_RIGHT_STICK) == 0x31, "R3=N");
    PAD_CHECK(pad_button_scancode(PAD_DPAD_UP) == 0x48 &&
              pad_button_scancode(PAD_DPAD_DOWN) == 0x50 &&
              pad_button_scancode(PAD_DPAD_LEFT) == 0x4B &&
              pad_button_scancode(PAD_DPAD_RIGHT) == 0x4D, "D-pad=arrows");
    /* D-pad and stick both hold Left: centring the stick alone must
     * not lift Left, and the down scancode is queued once. */
    int tail0 = keyboard_tail;
    pad_axis_event(PAD_AXIS_LEFTX, -8000, "selftest");
    PAD_CHECK(pad_sources[0x4B] == 0, "stick inside deadzone");
    pad_axis_event(PAD_AXIS_LEFTX, -30000, "selftest");
    pad_button_event(PAD_DPAD_LEFT, 1, "selftest");
    pad_axis_event(PAD_AXIS_LEFTX, 0, "selftest");
    PAD_CHECK(pad_sources[0x4B] != 0, "D-pad still holds Left");
    PAD_CHECK(keyboard_tail == (tail0 + 1) % 256, "Left down queued once");
    pad_button_event(PAD_DPAD_LEFT, 0, "selftest");
    PAD_CHECK(pad_sources[0x4B] == 0, "Left released");
    /* Esc/Enter minimum hold: a same-frame tap stays down 30 frames
     * (menu loop polls slowly); Space has no minimum hold. */
    uint64_t saved_frame = frame_count;
    frame_count = 1000;
    pad_button_event(PAD_BACK, 1, "selftest");
    pad_button_event(PAD_BACK, 0, "selftest");
    PAD_CHECK(pad_release_pending[0x01], "Esc tap deferred");
    pad_button_event(PAD_NORTH, 1, "selftest");
    pad_button_event(PAD_NORTH, 0, "selftest");
    PAD_CHECK(pad_release_pending[0x1C], "Enter tap deferred");
    pad_button_event(PAD_SOUTH, 1, "selftest");
    pad_button_event(PAD_SOUTH, 0, "selftest");
    PAD_CHECK(!pad_release_pending[0x39], "Space tap not deferred");
    frame_count = 1029;
    pad_poll_frame();
    PAD_CHECK(pad_release_pending[0x01] && pad_release_pending[0x1C],
              "Esc/Enter still held at +29");
    frame_count = 1030;
    pad_poll_frame();
    PAD_CHECK(!pad_release_pending[0x01] && !pad_release_pending[0x1C],
              "Esc/Enter released at +30");
    frame_count = saved_frame;
    /* Triggers: edge + hysteresis (held trigger fires once).  The
     * cheat keys are intercepted, so watch pad_trigger_held and the
     * god toggle (RT pull turns god on, state restored below). */
    pad_axis_event(PAD_AXIS_RIGHT_TRIGGER, 32767, "selftest");
    PAD_CHECK(pad_trigger_held[1], "RT latched");
    PAD_CHECK(cheat_god_mode, "RT toggled god on");
    pad_axis_event(PAD_AXIS_RIGHT_TRIGGER, 15000, "selftest");
    PAD_CHECK(pad_trigger_held[1], "RT hysteresis holds at 15000");
    pad_axis_event(PAD_AXIS_RIGHT_TRIGGER, 0, "selftest");
    PAD_CHECK(!pad_trigger_held[1], "RT released below 10000");
    pad_axis_event(PAD_AXIS_LEFT_TRIGGER, 32767, "selftest");
    PAD_CHECK(pad_trigger_held[0], "LT latched");
    pad_axis_event(PAD_AXIS_LEFT_TRIGGER, 0, "selftest");
    /* RB is the host filter, not a guest key. */
    pad_filter_cycle_pending = 0;
    pad_button_event(PAD_RIGHT_SHOULDER, 1, "selftest");
    PAD_CHECK(pad_filter_cycle_pending, "RB requests filter cycle");
    pad_filter_cycle_pending = 0;
    /* Removal releases everything (incl. Shift state via B). */
    pad_button_event(PAD_SOUTH, 1, "selftest");
    pad_button_event(PAD_EAST, 1, "selftest");
    pad_axis_event(PAD_AXIS_LEFTY, 30000, "selftest");
    pad_release_all("selftest");
    PAD_CHECK(pad_sources[0x39] == 0 && pad_sources[0x50] == 0 &&
              pad_sources[0x2A] == 0 && !(shift_state & 2),
              "release-all clears holds");
#undef PAD_CHECK
    /* Selftest queued real scancodes and fired both cheats; reset
     * input + cheat state so the run is clean. */
    cheat_god_mode = 0;
    cheat_caps_down = cheat_f8_down = 0;
    cheat_overlay_text[0] = 0;
    keyboard_head = keyboard_tail = 0;
    bios_key_head = bios_key_tail = 0;
    shift_state = 0;
    memset(pad_sources, 0, sizeof(pad_sources));
    memset(pad_release_pending, 0, sizeof(pad_release_pending));
    rt_log("pad selftest: %s", failures ? "FAIL" : "PASS");
}

#ifdef PEVIL_SDL
static SDL_Window *sdl_window;
static SDL_Renderer *sdl_renderer;
static SDL_Texture *sdl_texture;
static int sdl_texture_width, sdl_texture_height; /* filtered (2x) size */
static int sdl_filter_mode = FILTER_NONE;
static uint64_t sdl_filter_overlay_until_ms; /* SDL_GetTicks() deadline, 0 = hidden */

/* PEVIL_FILTER picks the initial filter: a mode number 0-5 or a name
 * (original/none, xbrz, hqx/hq2x, super eagle/supereagle/eagle, crt,
 * scalefx; case-insensitive).  Returns 1 when a valid value was given. */
static int sdl_filter_from_env(void)
{
    const char *setting = getenv("PEVIL_FILTER");
    if (!setting || !*setting) return 0;
    char *end = NULL;
    long number = strtol(setting, &end, 10);
    if (end != setting && *end == 0 && number >= 0 && number < FILTER_COUNT) {
        sdl_filter_mode = (int)number;
        return 1;
    }
    static const struct {
        const char *alias;
        int mode;
    } aliases[] = {
        {"original", FILTER_NONE}, {"none", FILTER_NONE}, {"nearest", FILTER_NONE},
        {"xbrz", FILTER_XBRZ},     {"hqx", FILTER_HQX},   {"hq2x", FILTER_HQX},
        {"super eagle", FILTER_SUPEREAGLE}, {"supereagle", FILTER_SUPEREAGLE},
        {"super-eagle", FILTER_SUPEREAGLE}, {"eagle", FILTER_SUPEREAGLE},
        {"crt", FILTER_CRT},       {"scalefx", FILTER_SCALEFX},
    };
    for (size_t i = 0; i < sizeof(aliases) / sizeof(aliases[0]); i++) {
        if (strcasecmp(setting, aliases[i].alias) == 0) {
            sdl_filter_mode = aliases[i].mode;
            return 1;
        }
    }
    rt_log("PEVIL_FILTER=%s not recognised (want 0-5 or original/xbrz/hqx/super eagle/crt/scalefx); "
           "using Original",
           setting);
    return 0;
}

static void sdl_filter_announce(void)
{
    char title[128];
    snprintf(title, sizeof(title), "Prince of Evil (recompiled) - %s", filter_name(sdl_filter_mode));
    if (sdl_window) SDL_SetWindowTitle(sdl_window, title);
    if (sdl_texture) {
        SDL_SetTextureScaleMode(sdl_texture,
                                sdl_filter_mode == FILTER_NONE ? SDL_SCALEMODE_NEAREST : SDL_SCALEMODE_LINEAR);
    }
    sdl_filter_overlay_until_ms = SDL_GetTicks() + 2000;
    rt_log("filter: %s (F10 cycles)", filter_name(sdl_filter_mode));
}

/* Filter name overlay, top-left in 320x240 logical coordinates, drawn
 * with the SDL debug font (8x8) over a dark box, as in tmix-bin. */
static void sdl_draw_filter_overlay(void)
{
    if (!sdl_filter_overlay_until_ms || SDL_GetTicks() >= sdl_filter_overlay_until_ms) return;
    const char *name = filter_name(sdl_filter_mode);
    SDL_FRect box = {4.0f, 4.0f, (float)strlen(name) * 8.0f + 8.0f, 12.0f};
    SDL_SetRenderDrawBlendMode(sdl_renderer, SDL_BLENDMODE_BLEND);
    SDL_SetRenderDrawColor(sdl_renderer, 0, 0, 0, 200);
    SDL_RenderFillRect(sdl_renderer, &box);
    SDL_SetRenderDrawColor(sdl_renderer, 255, 255, 160, 255);
    SDL_RenderDebugText(sdl_renderer, 8.0f, 6.0f, name);
}

/* Cheat announcement overlay ("God mode on/off", "Ammo/Lives max"),
 * below the filter overlay when both are visible. */
static void sdl_draw_cheat_overlay(void)
{
    if (!cheat_overlay_text[0] || frame_count >= cheat_overlay_until_frame) return;
    int filter_visible =
        sdl_filter_overlay_until_ms && SDL_GetTicks() < sdl_filter_overlay_until_ms;
    float y = filter_visible ? 18.0f : 4.0f;
    SDL_FRect box = {4.0f, y, (float)strlen(cheat_overlay_text) * 8.0f + 8.0f, 12.0f};
    SDL_SetRenderDrawBlendMode(sdl_renderer, SDL_BLENDMODE_BLEND);
    SDL_SetRenderDrawColor(sdl_renderer, 0, 0, 0, 200);
    SDL_RenderFillRect(sdl_renderer, &box);
    SDL_SetRenderDrawColor(sdl_renderer, 160, 255, 160, 255);
    SDL_RenderDebugText(sdl_renderer, 8.0f, y + 2.0f, cheat_overlay_text);
}

static uint8_t sdl_scancode(SDL_Scancode code)
{
    switch (code) {
    case SDL_SCANCODE_ESCAPE: return 0x01;
    case SDL_SCANCODE_1: return 0x02;
    case SDL_SCANCODE_2: return 0x03;
    case SDL_SCANCODE_3: return 0x04;
    case SDL_SCANCODE_4: return 0x05;
    case SDL_SCANCODE_5: return 0x06;
    case SDL_SCANCODE_6: return 0x07;
    case SDL_SCANCODE_7: return 0x08;
    case SDL_SCANCODE_8: return 0x09;
    case SDL_SCANCODE_9: return 0x0A;
    case SDL_SCANCODE_0: return 0x0B;
    case SDL_SCANCODE_MINUS: return 0x0C;
    case SDL_SCANCODE_EQUALS: return 0x0D;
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
    case SDL_SCANCODE_LEFTBRACKET: return 0x1A;
    case SDL_SCANCODE_RIGHTBRACKET: return 0x1B;
    case SDL_SCANCODE_RETURN: return 0x1C;
    case SDL_SCANCODE_LCTRL: return 0x1D;
    case SDL_SCANCODE_A: return 0x1E;
    case SDL_SCANCODE_S: return 0x1F;
    case SDL_SCANCODE_D: return 0x20;
    case SDL_SCANCODE_F: return 0x21;
    case SDL_SCANCODE_G: return 0x22;
    case SDL_SCANCODE_H: return 0x23;
    case SDL_SCANCODE_J: return 0x24;
    case SDL_SCANCODE_K: return 0x25;
    case SDL_SCANCODE_L: return 0x26;
    case SDL_SCANCODE_SEMICOLON: return 0x27;
    case SDL_SCANCODE_APOSTROPHE: return 0x28;
    case SDL_SCANCODE_GRAVE: return 0x29;
    case SDL_SCANCODE_LSHIFT: return 0x2A;
    case SDL_SCANCODE_BACKSLASH: return 0x2B;
    case SDL_SCANCODE_Z: return 0x2C;
    case SDL_SCANCODE_X: return 0x2D;
    case SDL_SCANCODE_C: return 0x2E;
    case SDL_SCANCODE_V: return 0x2F;
    case SDL_SCANCODE_B: return 0x30;
    case SDL_SCANCODE_N: return 0x31;
    case SDL_SCANCODE_M: return 0x32;
    case SDL_SCANCODE_COMMA: return 0x33;
    case SDL_SCANCODE_PERIOD: return 0x34;
    case SDL_SCANCODE_SLASH: return 0x35;
    case SDL_SCANCODE_RSHIFT: return 0x36;
    case SDL_SCANCODE_LALT: return 0x38;
    case SDL_SCANCODE_SPACE: return 0x39;
    /* CAPS LOCK (0x3A, god mode) and F8 (0x42, ammo/lives) are host
     * cheats; machine_key_scancode intercepts them. */
    case SDL_SCANCODE_CAPSLOCK: return 0x3A;
    case SDL_SCANCODE_F1: return 0x3B;
    case SDL_SCANCODE_F2: return 0x3C;
    case SDL_SCANCODE_F3: return 0x3D;
    case SDL_SCANCODE_F4: return 0x3E;
    case SDL_SCANCODE_F5: return 0x3F;
    case SDL_SCANCODE_F6: return 0x40;
    case SDL_SCANCODE_F7: return 0x41;
    case SDL_SCANCODE_F8: return 0x42;
    case SDL_SCANCODE_F9: return 0x43;
    /* F10 (guest 0x44) is the host filter cycle; intercepted in
     * machine_sdl_frame and never sent to the guest. */
    case SDL_SCANCODE_UP: return 0x48;
    case SDL_SCANCODE_LEFT: return 0x4B;
    case SDL_SCANCODE_RIGHT: return 0x4D;
    case SDL_SCANCODE_DOWN: return 0x50;
    default: return 0;
    }
}

int machine_sdl_frame(void)
{
    if (!sdl_enabled) return 1;
    if (!sdl_window) {
        if (!SDL_Init(SDL_INIT_VIDEO)) {
            rt_log("SDL init failed: %s (continuing headless)", SDL_GetError());
            sdl_enabled = 0;
            return 1;
        }
        /* Gamepad (XInput etc. via SDL's mapping database, hot plug):
         * events are forwarded to the SDL-free pad section above,
         * whose button/axis numbering mirrors SDL's. */
        _Static_assert((int)PAD_SOUTH == (int)SDL_GAMEPAD_BUTTON_SOUTH &&
                       PAD_BACK == (int)SDL_GAMEPAD_BUTTON_BACK &&
                       PAD_START == (int)SDL_GAMEPAD_BUTTON_START &&
                       PAD_LEFT_SHOULDER == (int)SDL_GAMEPAD_BUTTON_LEFT_SHOULDER &&
                       PAD_RIGHT_SHOULDER == (int)SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER &&
                       PAD_DPAD_RIGHT == (int)SDL_GAMEPAD_BUTTON_DPAD_RIGHT &&
                       PAD_AXIS_LEFTX == (int)SDL_GAMEPAD_AXIS_LEFTX &&
                       PAD_AXIS_RIGHT_TRIGGER == (int)SDL_GAMEPAD_AXIS_RIGHT_TRIGGER,
                       "pad numbering must mirror SDL gamepad enums");
        if (!SDL_InitSubSystem(SDL_INIT_GAMEPAD))
            rt_log("SDL gamepad: %s (no gamepads)", SDL_GetError());
        /* 4:3 window (960x720, resizable); the 320x240 logical
         * presentation letterboxes to 4:3 at any window size, so the
         * 320x200 graphics frame (and the 640x400 text frame) is
         * stretched vertically to 4:3 as on a period CRT. */
        sdl_window = SDL_CreateWindow("Prince of Evil (recompiled)", 960, 720, SDL_WINDOW_RESIZABLE);
        sdl_renderer = SDL_CreateRenderer(sdl_window, NULL);
        if (!sdl_window || !sdl_renderer) {
            rt_log("SDL window failed: %s (continuing headless)", SDL_GetError());
            sdl_enabled = 0;
            return 1;
        }
        /* Audio queue pacing is the realtime master clock (the
         * guest frame is 70 Hz, displays are usually 60 Hz);
         * never let present block on vsync, which would slow
         * emulation below realtime and starve the audio queue. */
        SDL_SetRenderVSync(sdl_renderer, SDL_RENDERER_VSYNC_DISABLED);
        SDL_SetRenderLogicalPresentation(sdl_renderer, 320, 240, SDL_LOGICAL_PRESENTATION_LETTERBOX);
        if (sdl_filter_from_env()) sdl_filter_announce();
    }
    SDL_Event event;
    while (SDL_PollEvent(&event)) {
        if (event.type == SDL_EVENT_QUIT) {
            machine_set_exit_requested();
            stop_run("SDL quit");
        }
        if (event.type == SDL_EVENT_KEY_DOWN || event.type == SDL_EVENT_KEY_UP) {
            if (event.key.scancode == SDL_SCANCODE_F10) {
                /* Host filter cycle: intercepted, never sent to the guest. */
                if (event.type == SDL_EVENT_KEY_DOWN && !event.key.repeat) {
                    sdl_filter_mode = filter_cycle(sdl_filter_mode);
                    sdl_filter_announce();
                }
                continue;
            }
            uint8_t code = sdl_scancode(event.key.scancode);
            if (code) machine_key_scancode(code, event.type == SDL_EVENT_KEY_DOWN);
        }
        if (event.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN ||
            event.type == SDL_EVENT_GAMEPAD_BUTTON_UP) {
            pad_button_event(event.gbutton.button,
                             event.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN, "SDL");
        } else if (event.type == SDL_EVENT_GAMEPAD_AXIS_MOTION) {
            pad_axis_event(event.gaxis.axis, event.gaxis.value, "SDL");
        } else if (event.type == SDL_EVENT_GAMEPAD_ADDED) {
            SDL_Gamepad *gamepad = SDL_OpenGamepad(event.gdevice.which);
            rt_log("pad: connected %s",
                   gamepad ? SDL_GetGamepadName(gamepad) : SDL_GetError());
        } else if (event.type == SDL_EVENT_GAMEPAD_REMOVED) {
            SDL_Gamepad *gamepad = SDL_GetGamepadFromID(event.gdevice.which);
            if (gamepad) SDL_CloseGamepad(gamepad);
            pad_release_all("SDL removed");
        }
    }
    if (pad_filter_cycle_pending) { /* RB = host F10 filter cycle */
        pad_filter_cycle_pending = 0;
        sdl_filter_mode = filter_cycle(sdl_filter_mode);
        sdl_filter_announce();
    }
    static uint8_t rgb[640 * 400 * 3];
    static uint8_t filtered[1280 * 800 * 3]; /* 2x of the largest frame (text) */
    int width = 0, height = 0;
    render_rgb(rgb, &width, &height, machine_cpu_memory);
    filter_apply(sdl_filter_mode, rgb, width, height, filtered);
    if (!sdl_texture || 2 * width != sdl_texture_width || 2 * height != sdl_texture_height) {
        if (sdl_texture) SDL_DestroyTexture(sdl_texture);
        sdl_texture = SDL_CreateTexture(sdl_renderer, SDL_PIXELFORMAT_RGB24,
                                        SDL_TEXTUREACCESS_STREAMING, 2 * width, 2 * height);
        SDL_SetTextureScaleMode(sdl_texture,
                                sdl_filter_mode == FILTER_NONE ? SDL_SCALEMODE_NEAREST : SDL_SCALEMODE_LINEAR);
        sdl_texture_width = 2 * width;
        sdl_texture_height = 2 * height;
    }
    SDL_UpdateTexture(sdl_texture, NULL, filtered, 2 * width * 3);
    SDL_RenderClear(sdl_renderer);
    SDL_RenderTexture(sdl_renderer, sdl_texture, NULL, NULL);
    sdl_draw_filter_overlay();
    sdl_draw_cheat_overlay();
    SDL_RenderPresent(sdl_renderer);
    return 1;
}
#else
int machine_sdl_frame(void)
{
    if (sdl_enabled) {
        rt_log("SDL requested but this build has no SDL support");
        sdl_enabled = 0;
    }
    return 1;
}
#endif

/* ---- keyboard ---- */
static uint8_t scancode_ascii(uint8_t code)
{
    static const char *rows = "\0\0331234567890-=\b\tqwertyuiop[]\r\0asdfghjkl;\'`\0\\zxcvbnm,./\0*\0 ";
    if (code < 0x3B && rows[code]) {
        char ch = rows[code];
        if (shift_state & 3) {
            if (ch >= 'a' && ch <= 'z') return (uint8_t)toupper(ch);
            const char *shifted = "!@#$%^&*()_+";
            if (ch >= '1' && ch <= '9') return (uint8_t)shifted[ch - '1'];
            if (ch == '0') return ')';
            if (ch == '-') return '_';
            if (ch == '=') return '+';
        }
        return (uint8_t)ch;
    }
    return 0;
}

void machine_key_scancode(uint8_t code, int down)
{
    /* Host cheats: intercepted here so SDL keys and scripted keys
     * (PEVIL_KEYS caps/f8) behave the same; never queued to the guest.
     * Edge-triggered so SDL key repeat cannot flip god mode back. */
    if (code == 0x3A) { /* CAPS LOCK */
        if (down && !cheat_caps_down) cheat_toggle_god();
        cheat_caps_down = down;
        return;
    }
    if (code == 0x42) { /* F8 */
        if (down && !cheat_f8_down) cheat_refill();
        cheat_f8_down = down;
        return;
    }
    if (code == 0x2A || code == 0x36) {
        if (down) shift_state |= code == 0x2A ? 2 : 1;
        else shift_state &= (uint8_t)~(code == 0x2A ? 2 : 1);
    }
    if (code == 0x1D) shift_state = down ? shift_state | 4 : shift_state & (uint8_t)~4;
    if (code == 0x38) shift_state = down ? shift_state | 8 : shift_state & (uint8_t)~8;
    int next = (keyboard_tail + 1) & 0xFF;
    if (next != keyboard_head) {
        keyboard_queue[keyboard_tail] = down ? code : (uint8_t)(code | 0x80);
        keyboard_tail = next;
    }
    if (down) {
        uint8_t ascii = scancode_ascii(code);
        int bios_next = (bios_key_tail + 1) & 63;
        if (bios_next != bios_key_head) {
            bios_keys[bios_key_tail] = (uint16_t)((code << 8) | ascii);
            bios_key_tail = bios_next;
        }
    }
    rt_interrupt_waiting = 1;
    rt_changes++;
}

/* ---- BIOS ---- */
static uint16_t bios_tick_count;

static void set_video_mode(Cpu *c, uint8_t mode)
{
    int clear = !(mode & 0x80);
    video_mode = mode & 0x7F;
    text_mode = video_mode != 0x13 && video_mode != 0x0D && video_mode != 0x10 && video_mode != 0x12;
    graphics_active = !text_mode;
    c->mem[0x449] = (uint8_t)video_mode;
    uint16_t columns = text_mode ? (video_mode == 1 || video_mode == 0 ? 40 : 80) : 40;
    c->mem[0x44A] = (uint8_t)columns;
    c->mem[0x44B] = (uint8_t)(columns >> 8);
    c->mem[0x484] = 24;
    if (clear) {
        if (text_mode) {
            for (int i = 0; i < 80 * 25; i++) {
                c->mem[0xB8000 + i * 2] = ' ';
                c->mem[0xB8000 + i * 2 + 1] = 0x07;
            }
        } else {
            memset(vga_planes, 0, sizeof(vga_planes));
        }
    }
    if (video_mode == 0x13) {
        seq_regs[2] = 0x0F;
        seq_regs[4] = 0x0E; /* chain-4 until the game unchains it (X-mode) */
        gc_regs[5] = 0x40;
        gc_regs[6] = 0x05;
        gc_regs[8] = 0xFF;
        crtc_regs[0x13] = 40;
        crtc_regs[0x0C] = crtc_regs[0x0D] = 0;
    }
    rt_log("BIOS set video mode %02xh%s", video_mode, clear ? "" : " (no clear)");
}

int machine_bios_int(Cpu *c, uint8_t number)
{
    uint8_t ah = c->ax.b.h;
    switch (number) {
    case 0x10:
        switch (ah) {
        case 0x00:
            set_video_mode(c, c->ax.b.l);
            return 1;
        case 0x01: /* cursor shape */
        case 0x05: /* active page */
            c->mem[0x462] = c->ax.b.l;
            return 1;
        case 0x02: { /* set cursor position */
            uint8_t page = c->bx.b.h & 7;
            c->mem[0x450 + page * 2] = c->dx.b.l;
            c->mem[0x451 + page * 2] = c->dx.b.h;
            return 1;
        }
        case 0x03: {
            uint8_t page = c->bx.b.h & 7;
            c->dx.b.l = c->mem[0x450 + page * 2];
            c->dx.b.h = c->mem[0x451 + page * 2];
            c->cx.x = 0x0607;
            return 1;
        }
        case 0x06:
        case 0x07: { /* scroll / clear window */
            uint8_t lines = c->ax.b.l;
            uint8_t attr = c->bx.b.h;
            int top = c->cx.b.h, left = c->cx.b.l, bottom = c->dx.b.h, right = c->dx.b.l;
            if (bottom > 24) bottom = 24;
            if (right > 79) right = 79;
            for (int row = top; row <= bottom; row++) {
                for (int col = left; col <= right; col++) {
                    int source = ah == 0x06 ? row + lines : row - lines;
                    uint32_t dest = 0xB8000 + (uint32_t)(row * 80 + col) * 2;
                    if (lines == 0 || source < top || source > bottom) {
                        c->mem[dest] = ' ';
                        c->mem[dest + 1] = attr;
                    } else {
                        uint32_t src = 0xB8000 + (uint32_t)(source * 80 + col) * 2;
                        c->mem[dest] = c->mem[src];
                        c->mem[dest + 1] = c->mem[src + 1];
                    }
                }
            }
            return 1;
        }
        case 0x08: { /* read char/attr at cursor */
            int row = c->mem[0x451], col = c->mem[0x450];
            uint32_t address = 0xB8000 + (uint32_t)(row * 80 + col) * 2;
            c->ax.b.l = c->mem[address];
            c->ax.b.h = c->mem[address + 1];
            return 1;
        }
        case 0x09:
        case 0x0A: { /* write char (and attr) at cursor, CX times */
            int row = c->mem[0x451], col = c->mem[0x450];
            for (int i = 0; i < c->cx.x; i++) {
                uint32_t address = 0xB8000 + (uint32_t)(row * 80 + col + i) * 2;
                if (address + 1 < 0xB8000 + 80 * 25 * 2) {
                    c->mem[address] = c->ax.b.l;
                    if (ah == 0x09) c->mem[address + 1] = c->bx.b.l;
                }
            }
            return 1;
        }
        case 0x0E: { /* teletype */
            uint8_t ch = c->ax.b.l;
            int row = c->mem[0x451], col = c->mem[0x450];
            if (ch == '\r') col = 0;
            else if (ch == '\n') row++;
            else if (ch == '\b') col = col > 0 ? col - 1 : 0;
            else if (ch == 7) { /* bell: stub */ }
            else {
                uint32_t address = 0xB8000 + (uint32_t)(row * 80 + col) * 2;
                c->mem[address] = ch;
                c->mem[address + 1] = 0x07;
                if (++col >= 80) { col = 0; row++; }
            }
            if (row > 24) row = 24;
            c->mem[0x450] = (uint8_t)col;
            c->mem[0x451] = (uint8_t)row;
            return 1;
        }
        case 0x0F:
            c->ax.b.h = text_mode ? 80 : 40;
            c->ax.b.l = (uint8_t)video_mode;
            c->bx.b.h = 0;
            return 1;
        case 0x10: /* palette/DAC services */
            if (c->ax.b.l == 0x10) {
                uint8_t index = c->bx.b.l;
                dac[index][0] = c->dx.b.h & 0x3F;
                dac[index][1] = c->cx.b.h & 0x3F;
                dac[index][2] = c->cx.b.l & 0x3F;
            } else if (c->ax.b.l == 0x12) {
                uint16_t segment = c->es, offset = c->dx.x;
                for (int i = 0; i < c->cx.x && c->bx.x + i < 256; i++) {
                    for (int component = 0; component < 3; component++) {
                        dac[c->bx.x + i][component] = rd8(c, segment, offset++) & 0x3F;
                    }
                }
            } else if (c->ax.b.l == 0x15) {
                uint8_t index = c->bx.b.l;
                c->dx.b.h = dac[index][0];
                c->cx.b.h = dac[index][1];
                c->cx.b.l = dac[index][2];
            } else if (c->ax.b.l == 0x00) {
                attr_regs[0x10] = c->bx.b.l;
            }
            return 1;
        case 0x11: /* font services: report a dummy 8x16 font in BIOS area */
            if (c->ax.b.l == 0x30) {
                c->es = 0xF000;
                c->bp = 0x1000;
                c->cx.x = 16;
                c->dx.b.l = 24;
            }
            return 1;
        case 0x12:
            c->bx.b.l = 0; /* colour */
            c->bx.b.h = 3; /* 256K VGA */
            return 1;
        case 0x13: { /* write string */
            uint16_t segment = c->es, offset = c->bp;
            int row = c->dx.b.h, col = c->dx.b.l;
            for (int i = 0; i < c->cx.x; i++) {
                uint8_t ch = rd8(c, segment, offset++);
                uint8_t attr = c->bx.b.l;
                if (c->ax.b.l & 2) attr = rd8(c, segment, offset++);
                uint32_t address = 0xB8000 + (uint32_t)(row * 80 + col + i) * 2;
                if (address + 1 < 0xB8000 + 80 * 25 * 2) {
                    c->mem[address] = ch;
                    c->mem[address + 1] = attr;
                }
            }
            return 1;
        }
        case 0x1A:
            c->bx.x = 0x0008; /* VGA colour */
            c->ax.b.l = 0x1A;
            return 1;
        default:
            break;
        }
        break;
    case 0x11: /* equipment */
        c->ax.x = 0x0021;
        return 1;
    case 0x12: /* memory size */
        c->ax.x = 640;
        return 1;
    case 0x15:
        if (ah == 0x86) { /* wait CX:DX microseconds: advance time */
            uint32_t micros = ((uint32_t)c->cx.x << 16) | c->dx.x;
            c->icount += (uint64_t)micros * ICOUNTS_PER_SECOND / 1000000;
            c->flags &= ~F_CF;
            return 1;
        }
        if (ah == 0x88) { c->ax.x = 0; return 1; }
        break;
    case 0x16:
        if (ah == 0x00 || ah == 0x10) {
            while (bios_key_head == bios_key_tail) {
                /* Block like BIOS: advance time and poll events (scripted
                 * keys and SDL input arrive through machine_poll_events). */
                c->icount += VGA_FRAME_ICOUNTS;
                machine_poll_events(c);
                if (exit_requested) stop_run("exit requested while waiting for key");
            }
            c->ax.x = bios_keys[bios_key_head];
            bios_key_head = (bios_key_head + 1) & 63;
            return 1;
        }
        if (ah == 0x01 || ah == 0x11) {
            if (bios_key_head == bios_key_tail) c->flags |= F_ZF;
            else {
                c->flags &= ~F_ZF;
                c->ax.x = bios_keys[bios_key_head];
            }
            return 1;
        }
        if (ah == 0x02 || ah == 0x12) {
            c->ax.b.l = shift_state;
            c->ax.b.h = shift_state;
            return 1;
        }
        if (ah == 0x03) return 1; /* typematic rate */
        break;
    case 0x1A:
        if (ah == 0x00) {
            c->cx.x = (uint16_t)(bios_tick_count >> 16);
            c->dx.x = (uint16_t)bios_tick_count;
            c->ax.b.l = 0;
            return 1;
        }
        if (ah == 0x02 || ah == 0x04) {
            time_t now = time(NULL);
            struct tm *local = localtime(&now);
            if (ah == 0x02) {
                c->cx.b.h = (uint8_t)(((local->tm_hour / 10) << 4) | local->tm_hour % 10);
                c->cx.b.l = (uint8_t)(((local->tm_min / 10) << 4) | local->tm_min % 10);
                c->dx.b.h = (uint8_t)(((local->tm_sec / 10) << 4) | local->tm_sec % 10);
                c->dx.b.l = 0;
            } else {
                int year = local->tm_year + 1900;
                c->cx.b.h = (uint8_t)(((year / 1000) << 4) | (year / 100) % 10);
                c->cx.b.l = (uint8_t)((((year % 100) / 10) << 4) | year % 10);
                c->dx.b.h = (uint8_t)((((local->tm_mon + 1) / 10) << 4) | (local->tm_mon + 1) % 10);
                c->dx.b.l = (uint8_t)(((local->tm_mday / 10) << 4) | local->tm_mday % 10);
            }
            c->flags &= ~F_CF;
            return 1;
        }
        break;
    case 0x33: /* mouse: report absent */
        c->ax.x = 0;
        c->bx.x = 0;
        return 1;
    default:
        break;
    }
    if (unknown_ints[number]++ == 0) {
        rt_log("unhandled INT %02xh AH=%02xh AX=%04xh", number, ah, c->ax.x);
    }
    return 0;
}

/* ---- interrupts from hardware ---- */
void machine_end_of_interrupt(int slave)
{
    (void)slave;
    pic_in_service = 0;
}

static int irq_pending(void)
{
    if (keyboard_head != keyboard_tail && !(pic_mask & 0x02)) return 1;
    return 0;
}

static void deliver_irq(Cpu *c, int irq)
{
    pic_in_service |= (uint8_t)(1u << irq);
    rt_call_interrupt(c, (uint8_t)(8 + irq));
    pic_in_service &= (uint8_t)~(1u << irq);
}

/* Scripted keys: PEVIL_KEYS="120:space,240:enter,300:z:down,360:z:up" */
typedef struct { uint64_t frame; uint8_t code; int down; int done; } ScriptedKey;
static ScriptedKey scripted_keys[256];
static int scripted_key_count;

static uint8_t key_name_scancode(const char *name)
{
    static const struct { const char *name; uint8_t code; } names[] = {
        {"esc", 0x01}, {"enter", 0x1C}, {"ctrl", 0x1D}, {"shift", 0x2A},
        {"alt", 0x38}, {"space", 0x39}, {"caps", 0x3A}, {"up", 0x48},
        {"left", 0x4B}, {"right", 0x4D}, {"down", 0x50}, {"tab", 0x0F},
        {"backspace", 0x0E},
    };
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        if (strcasecmp(name, names[i].name) == 0) return names[i].code;
    }
    if (name[0] && !name[1]) {
        const char *rows = "1234567890";
        const char *hit = strchr(rows, name[0]);
        if (hit) return (uint8_t)(0x02 + (hit - rows));
        const char *letters = "qwertyuiopasdfghjklzxcvbnm";
        static const uint8_t codes[] = {
            0x10,0x11,0x12,0x13,0x14,0x15,0x16,0x17,0x18,0x19,
            0x1E,0x1F,0x20,0x21,0x22,0x23,0x24,0x25,0x26,
            0x2C,0x2D,0x2E,0x2F,0x30,0x31,0x32};
        hit = strchr(letters, tolower((uint8_t)name[0]));
        if (hit) return codes[hit - letters];
    }
    if ((name[0] == 'f' || name[0] == 'F') && name[1]) {
        int number = atoi(name + 1);
        if (number >= 1 && number <= 10) return (uint8_t)(0x3A + number);
    }
    return 0;
}

static void parse_scripted_keys(void)
{
    const char *spec = getenv("PEVIL_KEYS");
    if (!spec) return;
    char copy[4096];
    snprintf(copy, sizeof(copy), "%s", spec);
    for (char *token = strtok(copy, ","); token && scripted_key_count < 250;
         token = strtok(NULL, ",")) {
        char *colon = strchr(token, ':');
        if (!colon) continue;
        *colon = 0;
        uint64_t frame = strtoull(token, NULL, 10);
        char *name = colon + 1;
        char *action = strchr(name, ':');
        int down = -1;
        if (action) {
            *action = 0;
            down = strcmp(action + 1, "down") == 0 ? 1 : 0;
        }
        uint8_t code = key_name_scancode(name);
        if (!code) {
            rt_log("scripted key: unknown name %s", name);
            continue;
        }
        if (down < 0) {
            scripted_keys[scripted_key_count++] = (ScriptedKey){frame, code, 1, 0};
            scripted_keys[scripted_key_count++] = (ScriptedKey){frame + 6, code, 0, 0};
        } else {
            scripted_keys[scripted_key_count++] = (ScriptedKey){frame, code, down, 0};
        }
    }
    rt_log("scripted keys: %d events", scripted_key_count);
}

static void run_scripted_keys(void)
{
    for (int i = 0; i < scripted_key_count; i++) {
        if (!scripted_keys[i].done && frame_count >= scripted_keys[i].frame) {
            scripted_keys[i].done = 1;
            rt_log("scripted key frame %llu scancode %02xh %s",
                   (unsigned long long)frame_count, scripted_keys[i].code,
                   scripted_keys[i].down ? "down" : "up");
            machine_key_scancode(scripted_keys[i].code, scripted_keys[i].down);
        }
    }
}

/* Scripted gamepad: PEVIL_PAD="400:a:click,700:y:click,2100:rt:pull,
 * 2400:stick_right,2700:stick_center"
 * Buttons a/b/x/y/select/start/lb/rb/l3/r3/dpad_up/dpad_down/
 * dpad_left/dpad_right with down/up/click (click = down plus up 10
 * frames later; Esc/Enter's 30-frame minimum hold still applies).
 * lt:pull / rt:pull = trigger to full then back to 0 ten frames
 * later; stick_<dir> pushes the left stick fully that way,
 * stick_center centres it.  Events go through
 * pad_button_event/pad_axis_event, the same path SDL events take. */
typedef enum { PAD_EV_BUTTON, PAD_EV_AXIS } PadEventKind;
typedef struct {
    uint64_t frame;
    PadEventKind kind;
    int a; /* button or axis */
    int b; /* down, or axis value */
    int done;
} ScriptedPad;
static ScriptedPad scripted_pad[512];
static int scripted_pad_count;

static int pad_button_by_name(const char *name)
{
    static const struct { const char *name; int button; } names[] = {
        {"a", PAD_SOUTH}, {"b", PAD_EAST}, {"x", PAD_WEST},
        {"y", PAD_NORTH}, {"select", PAD_BACK}, {"back", PAD_BACK},
        {"start", PAD_START}, {"lb", PAD_LEFT_SHOULDER},
        {"rb", PAD_RIGHT_SHOULDER}, {"l3", PAD_LEFT_STICK},
        {"r3", PAD_RIGHT_STICK}, {"dpad_up", PAD_DPAD_UP},
        {"dpad_down", PAD_DPAD_DOWN}, {"dpad_left", PAD_DPAD_LEFT},
        {"dpad_right", PAD_DPAD_RIGHT},
    };
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++)
        if (strcasecmp(name, names[i].name) == 0) return names[i].button;
    return -1;
}

static void parse_scripted_pad(void)
{
    const char *spec = getenv("PEVIL_PAD");
    if (!spec) return;
    char copy[8192];
    snprintf(copy, sizeof(copy), "%s", spec);
    for (char *token = strtok(copy, ","); token && scripted_pad_count < 500;
         token = strtok(NULL, ",")) {
        char *colon = strchr(token, ':');
        if (!colon) continue;
        *colon = 0;
        uint64_t frame = strtoull(token, NULL, 10);
        char *name = colon + 1;
        char *action = strchr(name, ':');
        if (action) *action++ = 0;
        int button = pad_button_by_name(name);
        if (button >= 0 && action) {
            if (strcmp(action, "click") == 0) {
                scripted_pad[scripted_pad_count++] =
                    (ScriptedPad){frame, PAD_EV_BUTTON, button, 1, 0};
                scripted_pad[scripted_pad_count++] =
                    (ScriptedPad){frame + 10, PAD_EV_BUTTON, button, 0, 0};
            } else {
                scripted_pad[scripted_pad_count++] = (ScriptedPad){
                    frame, PAD_EV_BUTTON, button, strcmp(action, "down") == 0, 0};
            }
        } else if ((strcmp(name, "lt") == 0 || strcmp(name, "rt") == 0) &&
                   action && strcmp(action, "pull") == 0) {
            int axis = name[0] == 'r' ? PAD_AXIS_RIGHT_TRIGGER
                                      : PAD_AXIS_LEFT_TRIGGER;
            scripted_pad[scripted_pad_count++] =
                (ScriptedPad){frame, PAD_EV_AXIS, axis, 32767, 0};
            scripted_pad[scripted_pad_count++] =
                (ScriptedPad){frame + 10, PAD_EV_AXIS, axis, 0, 0};
        } else if (strncmp(name, "stick_", 6) == 0) {
            const char *dir = name + 6;
            if (strcmp(dir, "center") == 0) {
                scripted_pad[scripted_pad_count++] =
                    (ScriptedPad){frame, PAD_EV_AXIS, PAD_AXIS_LEFTX, 0, 0};
                scripted_pad[scripted_pad_count++] =
                    (ScriptedPad){frame, PAD_EV_AXIS, PAD_AXIS_LEFTY, 0, 0};
            } else if (strcmp(dir, "left") == 0 || strcmp(dir, "right") == 0) {
                scripted_pad[scripted_pad_count++] = (ScriptedPad){
                    frame, PAD_EV_AXIS, PAD_AXIS_LEFTX,
                    dir[0] == 'l' ? -32768 : 32767, 0};
            } else if (strcmp(dir, "up") == 0 || strcmp(dir, "down") == 0) {
                scripted_pad[scripted_pad_count++] = (ScriptedPad){
                    frame, PAD_EV_AXIS, PAD_AXIS_LEFTY,
                    dir[0] == 'u' ? -32768 : 32767, 0};
            } else {
                rt_log("scripted pad: unknown event %s", name);
            }
        } else {
            rt_log("scripted pad: unknown event %s", name);
        }
    }
    rt_log("scripted pad: %d events", scripted_pad_count);
}

static void run_scripted_pad(void)
{
    for (int i = 0; i < scripted_pad_count; i++) {
        if (scripted_pad[i].done || frame_count < scripted_pad[i].frame) continue;
        scripted_pad[i].done = 1;
        if (scripted_pad[i].kind == PAD_EV_BUTTON)
            pad_button_event(scripted_pad[i].a, scripted_pad[i].b, "scripted");
        else
            pad_axis_event(scripted_pad[i].a, scripted_pad[i].b, "scripted");
    }
}

static void check_screenshot_schedule(void)
{
    if (!screenshot_schedule[0]) return;
    char copy[sizeof(screenshot_schedule)];
    snprintf(copy, sizeof(copy), "%s", screenshot_schedule);
    for (char *token = strtok(copy, ","); token; token = strtok(NULL, ",")) {
        char *colon = strchr(token, ':');
        if (!colon) continue;
        *colon = 0;
        if ((uint64_t)strtoull(token, NULL, 10) == frame_count) {
            machine_write_screenshot(colon + 1);
        }
    }
}

void rt_poll_events(Cpu *c)
{
    machine_poll_events(c);
}

void machine_poll_events(Cpu *c)
{
    static int polling;
    if (polling) return;
    polling = 1;
    cheat_cpu = c;
    sound_poll(c);
    uint64_t now = c->icount;
    while (now >= next_frame_icount) {
        next_frame_icount += VGA_FRAME_ICOUNTS;
        frame_count++;
        if (getenv("PEVIL_PROGRESS") && frame_count % 500 == 0) {
            rt_log("progress frame %llu module %s cs %04x load %04x icount %llu "
                   "ax %04x bx %04x cx %04x dx %04x si %04x di %04x ds %04x es %04x ss:sp %04x:%04x stack %04x %04x %04x",
                   (unsigned long long)frame_count,
                   c->module ? c->module->name : "(none)", c->cs, c->load_seg,
                   (unsigned long long)c->icount, c->ax.x, c->bx.x, c->cx.x, c->dx.x,
                   c->si, c->di, c->ds, c->es, c->ss, c->sp,
                   rd16(c, c->ss, c->sp), rd16(c, c->ss, (uint16_t)(c->sp + 2)),
                   rd16(c, c->ss, (uint16_t)(c->sp + 4)));
        }
        run_scripted_keys();
        run_scripted_pad();
        pad_poll_frame();
        cheat_frame(c);
        check_screenshot_schedule();
        machine_sdl_frame();
        if (max_frames && frame_count >= max_frames) {
            polling = 0;
            stop_run("max frames reached");
        }
    }
    while (now >= next_timer_icount) {
        uint32_t divisor = pit_divisor[0] ? pit_divisor[0] : 65536;
        next_timer_icount += ICOUNTS_PER_SECOND * divisor / 1193182;
        bios_tick_count++;
        c->mem[0x46C] = (uint8_t)bios_tick_count;
        c->mem[0x46D] = (uint8_t)(bios_tick_count >> 8);
        c->mem[0x46E] = (uint8_t)(bios_tick_count >> 16);
        c->mem[0x46F] = (uint8_t)(bios_tick_count >> 24);
        if ((c->flags & F_IF) && !(pic_mask & 0x01) && !(pic_in_service & 0x01)) {
            /* A handler may DOS-exit via longjmp; do not leave the
             * reentrancy guard set if it never returns. */
            polling = 0;
            deliver_irq(c, 0);
            polling = 1;
        }
    }
    if ((c->flags & F_IF) && irq_pending() && !(pic_in_service & 0x02)) {
        if (rt_vector_is_recompiled(c, 9)) {
            polling = 0;
            deliver_irq(c, 1);
            polling = 1;
        } else {
            /* BIOS keyboard handler: consume one scancode into the buffer
             * (machine_key_scancode already queued the BIOS key). */
            if (keyboard_head != keyboard_tail) {
                keyboard_last_scancode = keyboard_queue[keyboard_head];
                keyboard_head = (keyboard_head + 1) & 0xFF;
            }
            machine_end_of_interrupt(0);
        }
    }
    if ((c->flags & F_IF) && sound_irq_pending() &&
        !(pic_mask & (1u << sound_irq_number())) &&
        !(pic_in_service & (1u << sound_irq_number()))) {
        sound_irq_delivered();
        polling = 0;
        deliver_irq(c, sound_irq_number());
        polling = 1;
    }
    /* fix7: a PIC-masked SB IRQ must not count as waiting.  The
     * driver probes IRQ7 unmasked, then restores the mask with the
     * IRQ still asserted; counting it here pinned
     * rt_interrupt_waiting at 1 forever, which disabled loop-skip
     * and forced a full poll at every backward jump -- segments
     * whose spin loops were interpreted (START intro) ran in slow
     * motion while recompiled segments (MARK logo) looked normal.
     * The asserted flag itself is kept for the DSP status read. */
    rt_interrupt_waiting = irq_pending() ||
                           (sound_irq_pending() &&
                            !(pic_mask & (1u << sound_irq_number()))) ||
                           now >= next_timer_icount;
    uint64_t next = next_frame_icount < next_timer_icount ? next_frame_icount : next_timer_icount;
    /* SB DMA block IRQ deadline (audio scheduling only): a guest
     * spinning on the driver's IRQ flag must be woken at the block
     * end, not at the next frame/timer check. */
    uint64_t sound_next = sound_next_irq_icount();
    if (sound_next && sound_next < next) next = sound_next;
    if (next <= now) next = now + 1000;
    rt_next_check_icount = next;
    polling = 0;
}

/* ---- ports ---- */
uint8_t rt_in8(Cpu *c, uint16_t port)
{
    rt_changes++;
    switch (port) {
    case 0x20: return pic_in_service;
    case 0x21: return pic_mask;
    case 0x40: case 0x41: case 0x42: {
        int channel = port - 0x40;
        uint32_t divisor = pit_divisor[channel] ? pit_divisor[channel] : 65536;
        uint64_t period = ICOUNTS_PER_SECOND * divisor / 1193182;
        uint64_t phase = period ? c->icount % period : 0;
        uint16_t count = (uint16_t)(divisor - phase * divisor / (period ? period : 1));
        pit_flipflop[channel] ^= 1;
        return pit_flipflop[channel] ? (uint8_t)count : (uint8_t)(count >> 8);
    }
    case 0x60:
        if (keyboard_head != keyboard_tail) {
            keyboard_last_scancode = keyboard_queue[keyboard_head];
            keyboard_head = (keyboard_head + 1) & 0xFF;
        }
        return keyboard_last_scancode;
    case 0x61: return port61_state;
    case 0x64: return keyboard_head != keyboard_tail ? 0x01 : 0x00;
    case 0x70: case 0x71: return 0;
    case 0x201: return 0xFF; /* joystick: no buttons, axes timed out */
    case 0x3C0: return attr_index;
    case 0x3C1: return attr_regs[attr_index & 0x1F];
    case 0x3C2: return 0x00;
    case 0x3C4: return seq_index;
    case 0x3C5: return seq_regs[seq_index & 0x1F];
    case 0x3C6: return pel_mask;
    case 0x3C7: return dac_read_component ? 0x03 : 0x00;
    case 0x3C8: return dac_write_index;
    case 0x3C9: {
        uint8_t value = dac[dac_read_index][dac_read_component];
        if (++dac_read_component == 3) {
            dac_read_component = 0;
            dac_read_index++;
        }
        return value;
    }
    case 0x3CA: return 0;
    case 0x3CC: return misc_output;
    case 0x3CE: return gc_index;
    case 0x3CF: return gc_regs[gc_index & 0x0F];
    case 0x3B4: case 0x3D4: return crtc_index;
    case 0x3B5: case 0x3D5: return crtc_regs[crtc_index & 0x1F];
    case 0x3BA: case 0x3DA: {
        attr_flipflop = 0;
        uint64_t phase = c->icount % VGA_FRAME_ICOUNTS;
        int retrace = phase > VGA_FRAME_ICOUNTS * 92 / 100;
        int display_enable_off = phase > VGA_FRAME_ICOUNTS * 95 / 100;
        return (uint8_t)((retrace ? 0x08 : 0) | (display_enable_off ? 0x01 : 0));
    }
    default: {
        uint8_t sound_value;
        if (sound_port_read(c, port, &sound_value)) return sound_value;
        note_unknown_port(0, port);
        return 0xFF;
    }
    }
}

uint16_t rt_in16(Cpu *c, uint16_t port)
{
    return (uint16_t)(rt_in8(c, port) | (rt_in8(c, (uint16_t)(port + 1)) << 8));
}

void rt_out8(Cpu *c, uint16_t port, uint8_t value)
{
    rt_changes++;
    switch (port) {
    case 0x20:
        if (value == 0x20) machine_end_of_interrupt(0);
        return;
    case 0x21:
        pic_mask = value;
        rt_interrupt_waiting = 1;
        return;
    case 0x40: case 0x41: case 0x42: {
        int channel = port - 0x40;
        if (!pit_flipflop[channel]) {
            pit_divisor_lo[channel] = value;
            pit_flipflop[channel] = 1;
        } else {
            pit_divisor[channel] = (uint16_t)(pit_divisor_lo[channel] | (value << 8));
            pit_flipflop[channel] = 0;
            if (channel == 0) {
                uint32_t divisor = pit_divisor[0] ? pit_divisor[0] : 65536;
                next_timer_icount = c->icount + ICOUNTS_PER_SECOND * divisor / 1193182;
            }
            if (channel == 2) sound_set_pit2_divisor(pit_divisor[2]);
        }
        return;
    }
    case 0x43:
        pit_flipflop[(value >> 6) & 3] = 0;
        return;
    case 0x60: case 0x64:
        return; /* keyboard controller commands: accepted, no effect */
    case 0x61:
        port61_state = value;
        sound_set_speaker(c, value);
        return;
    case 0x70: case 0x71:
        return;
    case 0x201:
        return;
    case 0x3C0:
        if (!attr_flipflop) attr_index = value;
        else attr_regs[attr_index & 0x1F] = value;
        attr_flipflop ^= 1;
        return;
    case 0x3C2:
        misc_output = value;
        return;
    case 0x3C4: seq_index = value; return;
    case 0x3C5: seq_regs[seq_index & 0x1F] = value; return;
    case 0x3C6: pel_mask = value; return;
    case 0x3C7:
        dac_read_index = value;
        dac_read_component = 0;
        return;
    case 0x3C8:
        dac_write_index = value;
        dac_write_component = 0;
        return;
    case 0x3C9:
        dac[dac_write_index][dac_write_component] = value & 0x3F;
        if (++dac_write_component == 3) {
            dac_write_component = 0;
            dac_write_index++;
        }
        return;
    case 0x3CE: gc_index = value; return;
    case 0x3CF: gc_regs[gc_index & 0x0F] = value; return;
    case 0x3B4: case 0x3D4: crtc_index = value; return;
    case 0x3B5: case 0x3D5: crtc_regs[crtc_index & 0x1F] = value; return;
    default:
        if (sound_port_write(c, port, value)) return;
        note_unknown_port(1, port);
        return;
    }
}

void rt_out16(Cpu *c, uint16_t port, uint16_t value)
{
    rt_out8(c, port, (uint8_t)value);
    rt_out8(c, (uint16_t)(port + 1), (uint8_t)(value >> 8));
}

void machine_init(Cpu *c)
{
    machine_cpu_memory = c->mem;
    memset(vga_planes, 0, sizeof(vga_planes));
    memset(seq_regs, 0, sizeof(seq_regs));
    memset(gc_regs, 0, sizeof(gc_regs));
    memset(crtc_regs, 0, sizeof(crtc_regs));
    seq_regs[2] = 0x0F;
    gc_regs[8] = 0xFF;
    crtc_regs[0x13] = 40;
    for (int i = 0; i < 256; i++) {
        dac[i][0] = dac[i][1] = dac[i][2] = (uint8_t)(i & 0x3F);
    }
    /* BIOS data area */
    c->mem[0x410] = 0x21;
    c->mem[0x413] = 0x80; /* 640K */
    c->mem[0x414] = 0x02;
    c->mem[0x417] = 0;
    c->mem[0x41A] = 0x1E;
    c->mem[0x41C] = 0x1E;
    c->mem[0x480] = 0x1E;
    c->mem[0x482] = 0x3E;
    set_video_mode(c, 3);
    next_frame_icount = VGA_FRAME_ICOUNTS;
    next_timer_icount = ICOUNTS_PER_SECOND / 18;
    rt_next_check_icount = next_frame_icount;
    const char *schedule = getenv("PEVIL_SCREENSHOT_AT");
    if (schedule) snprintf(screenshot_schedule, sizeof(screenshot_schedule), "%s", schedule);
    sound_init(c);
    parse_scripted_keys();
    parse_scripted_pad();
    pad_selftest();
    const char *frames = getenv("PEVIL_MAX_FRAMES");
    if (frames) max_frames = strtoull(frames, NULL, 10);
}

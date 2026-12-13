/* IBM PC machine for AIR (爆笑出擊): planar VGA, ports, BIOS, PIC/PIT,
 * keyboard, headless framebuffer dump and optional SDL presentation.
 * Forked from pevil/runtime/machine.c; the AIR difference is the X-mode
 * frame height: render height is derived from the CRTC (vertical display
 * end / max scanline / double-scan, see crtc_display_height) instead of
 * PEVIL's hard 320x200, with pel panning / preset row scan / line-compare
 * split support in render_rgb.  The assessment expected 320x240; the
 * title screen boot-traced as 320x200 (09h=C0h double-scan), so both
 * heights must work.  SDL presentation stays 4:3 (960x720 resizable
 * window, 320x240 logical letterbox): a 320x240 frame fills it exactly
 * with square pixels (320x240 is itself 4:3), a 320x200 frame is
 * stretched to 4:3 as on a period CRT, as is the 640x400 text frame.
 * F10 cycles the display filters in filters.c
 * (Original/xBRZ/hqx/Super Eagle/CRT/ScaleFX, PAL_FILTER=name|0-5
 * picks the initial mode) and is not sent to the guest.  Cheats:
 * CAPS LOCK / RT toggles god mode (stage lives held at 9+ every
 * frame, so a hit or wall crash never ends the stage), F8 / LT
 * gives all six weapons and lives 9 once; both are intercepted
 * host keys, never sent to the guest, PAL_GOD=1 starts with god
 * mode on.  See the cheats section for the address evidence.
 *
 * Gamepad: XInput/SDL pad mapped to keyboard scancodes (A/X=Space,
 * Y/Start=Enter, B=Ctrl, Select=Esc, RT god, LT resources,
 * RB filter, LB unmapped -- AIR has no guest F10 trick; see the
 * gamepad section below and work/CHEAT_PAD.md).  PAL_PAD scripts
 * headless pad events, PAL_PAD_SELFTEST=1 exercises the mapping.
 *
 * Mouse: INT 33h driver plus JOYMOUSE-style keyboard emulation
 * (left=Space, right=Enter, middle=Ctrl, wheel/motion=arrows);
 * the game itself never calls INT 33h, see the mouse section below
 * and work/phase3_mouse/MOUSE.md.  PAL_MOUSE scripts headless
 * mouse events, PAL_MOUSE_SELFTEST=1 exercises INT 33h.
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

#ifdef PAL_SDL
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
/* PAL_VGA_STATS=1: histogram of planar access modes (Phase 3 debug) */
static uint64_t vga_wr_stats[4][16], vga_rd_stats[2][4];
static uint64_t vga_gc3_stats[256], vga_gc58_stats[256];
static uint64_t vga_seq_wr[32][256], vga_gc_wr[16][256], vga_crtc_wr[32][256];
static int vga_stats_on(void){static int v=-1; if(v<0)v=getenv("PAL_VGA_STATS")!=NULL; return v;}
static uint64_t frame_count;
static uint64_t next_frame_icount;
/* AIR speed calibration (2026-12-13, Chang: 進到遊戲後速度太快
 * 眼睛跟不上): stage logic is retrace-locked (measured: lowering
 * virtual CPU 25M->10M icounts/s left module frame timing
 * unchanged), so at a full 70 Hz retrace the shooter runs at
 * twice the effective rate a period 386SX/VGA could sustain.
 * Stage modules therefore get a 35 Hz guest frame (double frame
 * icounts); PIT/music tempo and audio pacing are icount-based
 * and unchanged.  Menus/intro keep 70 Hz.  PAL_NO_SPEED_CAL=1
 * restores 70 Hz everywhere. */
static uint64_t frame_period_icounts(Cpu *c)
{
    static int enabled = -1;
    if (enabled < 0) enabled = getenv("PAL_NO_SPEED_CAL") == NULL;
    if (!enabled || !c->module || !c->module->name)
        return VGA_FRAME_ICOUNTS;
    const char *n = c->module->name;
    if (strncmp(n, "AIR1_", 5) == 0 || strcmp(n, "AIR4") == 0 ||
        strcmp(n, "AIR6") == 0 || strcmp(n, "AIR7") == 0 ||
        strcmp(n, "SPC") == 0 || strcmp(n, "SWORD") == 0)
        return VGA_FRAME_ICOUNTS * 2;
    return VGA_FRAME_ICOUNTS;
}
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
    if (vga_stats_on()) {
        for (int m=0;m<4;m++) for(int k=0;k<16;k++) if(vga_wr_stats[m][k]) rt_log("vga: write mode %d mapmask %x count %llu",m,k,(unsigned long long)vga_wr_stats[m][k]);
        for (int m=0;m<2;m++) for(int k=0;k<4;k++) if(vga_rd_stats[m][k]) rt_log("vga: read mode %d readmap %d count %llu",m,k,(unsigned long long)vga_rd_stats[m][k]);
        for (int i=0;i<256;i++) if(vga_gc3_stats[i]) rt_log("vga: gc3=%02x writes %llu",i,(unsigned long long)vga_gc3_stats[i]);
        for (int i=0;i<256;i++) if(vga_gc58_stats[i]) rt_log("vga: gc5=%02x writes %llu",i,(unsigned long long)vga_gc58_stats[i]);
        for (int r=0;r<32;r++) for(int i=0;i<256;i++) if(vga_seq_wr[r][i]) rt_log("vga: seq[%d]=%02x x%llu",r,i,(unsigned long long)vga_seq_wr[r][i]);
        for (int r=0;r<16;r++) for(int i=0;i<256;i++) if(vga_gc_wr[r][i]) rt_log("vga: gc[%d]=%02x x%llu",r,i,(unsigned long long)vga_gc_wr[r][i]);
        for (int r=0;r<32;r++) for(int i=0;i<256;i++) if(vga_crtc_wr[r][i]) rt_log("vga: crtc[%02x]=%02x x%llu",r,i,(unsigned long long)vga_crtc_wr[r][i]);
        rt_log("vga: final seq2=%02x seq4=%02x gc0=%02x gc1=%02x gc3=%02x gc4=%02x gc5=%02x gc6=%02x gc8=%02x crtc13=%02x crtc14=%02x crtc17=%02x start=%04x",
          seq_regs[2],seq_regs[4],gc_regs[0],gc_regs[1],gc_regs[3],gc_regs[4],gc_regs[5],gc_regs[6],gc_regs[8],crtc_regs[0x13],crtc_regs[0x14],crtc_regs[0x17],(crtc_regs[0x0c]<<8)|crtc_regs[0x0d]);
    }
    sound_dump_stats();
    rt_log("unknown ports: %d read, %d write (listed above at first use)", reads, writes);
    for (int n = 0; n < 256; n++) {
        if (unknown_ints[n]) rt_log("unknown/unhandled INT %02xh x%u", n, unknown_ints[n]);
    }
}


/* ---- mouse: INT 33h driver + JOYMOUSE-style keyboard emulation ----
 * Phase 3 analysis (work/phase3_mouse/MOUSE.md): no AIR program
 * module (AIR/RPG/FIG/DEMO/LEGO/MEO, nor RPG2/3, FIG2/3) contains
 * an INT 33h (CD 33h) instruction, and none reads the joystick port
 * 201h either.  The original input path is the keyboard IRQ handler
 * filling a scancode state array (RPG DS:6915h+scancode); the
 * JOYMOUSE card (JGAME.EXE sets it from JOYMOUSE.CFG, mapping in
 * AIR.JOY: buttons Ctrl/Space/Esc/Enter, directions
 * Up/Down/Left/Right) and JS3.EXE are external devices that
 * synthesise those scancodes.  JS3 joystick support is explicitly
 * out of scope (Chang), so this runtime instead:
 *   1. implements a real INT 33h mouse driver (position in the
 *      usual 640x200 virtual coordinates, buttons, show/hide cursor
 *      counter, ranges, press/release counters, mickeys, cursor
 *      shapes, event handler callback, sensitivity, version), fed
 *      by SDL mouse events or scripted headless events; and
 *   2. emulates the JOYMOUSE keyboard mapping from the mouse so it
 *      is usable in the game itself: left button = Space
 *      (confirm/action), right button = Enter (main menu/confirm),
 *      middle button = Ctrl (cancel), wheel = Up/Down arrows, and
 *      accumulated mouse motion = arrow taps (32 guest pixels per
 *      tap).  A quick click is held for at least 30 guest frames:
 *      the map loop polls the Enter state slowly enough that the
 *      6-frame scripted taps of Phase 2 were missed, which is why
 *      the system menu was not found then (Enter opens the main
 *      menu, whose initial item is the system menu; see MOUSE.md).
 * Scripted headless events: PAL_MOUSE / --mouse, e.g.
 * "20500:right:down,20510:right:up,22000:left:click,23500:wheel:down,
 *  24000:move:160:100" (move coordinates are 320x200 guest pixels). */
#define MOUSE_MIN_HOLD_FRAMES 30
static int mouse_x = 320, mouse_y = 100; /* INT 33h virtual coords */
static int mouse_buttons;                /* bit0 left, bit1 right, bit2 middle */
static int mouse_min_x, mouse_max_x = 639, mouse_min_y, mouse_max_y = 199;
static int mouse_cursor_counter;         /* visible when >= 0 */
static int mouse_cursor_visible = 1;
static int mouse_enabled = 1;
static int mouse_press_count[3], mouse_release_count[3];
static int mouse_press_x[3], mouse_press_y[3];
static int mouse_release_x[3], mouse_release_y[3];
static int mouse_mickey_x, mouse_mickey_y;
static int mouse_ratio_x = 8, mouse_ratio_y = 16;
static int mouse_sens_x = 50, mouse_sens_y = 50, mouse_double_speed = 64;
static int mouse_interrupt_rate = 1, mouse_language;
static uint16_t mouse_handler_mask, mouse_handler_seg, mouse_handler_off;
static uint16_t mouse_alt_mask, mouse_alt_seg, mouse_alt_off;
static uint16_t mouse_pending_event;     /* handler mask bits awaiting delivery */
static int mouse_gfx_hot_x, mouse_gfx_hot_y;
static uint16_t mouse_gfx_masks[32];
static int mouse_text_type, mouse_text_screen_mask, mouse_text_cursor_mask;
static int mouse_exclude_x1, mouse_exclude_y1, mouse_exclude_x2, mouse_exclude_y2;
static uint64_t mouse_button_down_frame[3];
static int mouse_motion_acc_x, mouse_motion_acc_y;
static struct {
    uint8_t code;
    uint64_t frame;
    int active;
} mouse_key_releases[16];

static void mouse_schedule_key_release(uint8_t code, uint64_t frame)
{
    for (int i = 0; i < 16; i++) {
        if (mouse_key_releases[i].active && mouse_key_releases[i].code == code) {
            if (frame > mouse_key_releases[i].frame) mouse_key_releases[i].frame = frame;
            return;
        }
    }
    for (int i = 0; i < 16; i++) {
        if (!mouse_key_releases[i].active) {
            mouse_key_releases[i].code = code;
            mouse_key_releases[i].frame = frame;
            mouse_key_releases[i].active = 1;
            return;
        }
    }
}

static void mouse_key_tap(uint8_t code)
{
    machine_key_scancode(code, 1);
    mouse_schedule_key_release(code, frame_count + MOUSE_MIN_HOLD_FRAMES);
}

static void mouse_poll_frame(void)
{
    for (int i = 0; i < 16; i++) {
        if (mouse_key_releases[i].active && frame_count >= mouse_key_releases[i].frame) {
            mouse_key_releases[i].active = 0;
            machine_key_scancode(mouse_key_releases[i].code, 0);
        }
    }
}

static void mouse_queue_event(uint16_t event_bit)
{
    if (mouse_enabled && mouse_handler_seg && (mouse_handler_mask & event_bit))
        mouse_pending_event |= event_bit;
    rt_changes++;
}

static void mouse_move_virtual(int x, int y, int emit_arrows)
{
    if (x < mouse_min_x) x = mouse_min_x;
    if (x > mouse_max_x) x = mouse_max_x;
    if (y < mouse_min_y) y = mouse_min_y;
    if (y > mouse_max_y) y = mouse_max_y;
    int dx = x - mouse_x, dy = y - mouse_y;
    if (!dx && !dy) return;
    mouse_x = x;
    mouse_y = y;
    mouse_mickey_x += dx * mouse_ratio_x / 8;
    mouse_mickey_y += dy * mouse_ratio_y / 8;
    mouse_queue_event(0x01);
    if (!emit_arrows) return;
    /* Guest pixels: virtual x is doubled (640 vs 320). */
    mouse_motion_acc_x += dx / 2;
    mouse_motion_acc_y += dy;
    while (mouse_motion_acc_x >= 32 || mouse_motion_acc_x <= -32 ||
           mouse_motion_acc_y >= 32 || mouse_motion_acc_y <= -32) {
        if (abs(mouse_motion_acc_x) >= abs(mouse_motion_acc_y)) {
            mouse_key_tap(mouse_motion_acc_x > 0 ? 0x4D : 0x4B); /* right/left */
            mouse_motion_acc_x += mouse_motion_acc_x > 0 ? -32 : 32;
        } else {
            mouse_key_tap(mouse_motion_acc_y > 0 ? 0x50 : 0x48); /* down/up */
            mouse_motion_acc_y += mouse_motion_acc_y > 0 ? -32 : 32;
        }
    }
}

/* Guest-pixel position (320x200), as scripted events and SDL give. */
static void mouse_move_guest(int guest_x, int guest_y, int emit_arrows)
{
    if (guest_x < 0) guest_x = 0;
    if (guest_x > 319) guest_x = 319;
    if (guest_y < 0) guest_y = 0;
    if (guest_y > 199) guest_y = 199;
    mouse_move_virtual(guest_x * 2, guest_y, emit_arrows);
}

static const char *mouse_button_name(int button)
{
    return button == 0 ? "left" : button == 1 ? "right" : "middle";
}

static void mouse_button_event(int button, int down, int emit_key, const char *source)
{
    if (button < 0 || button > 2) return;
    int bit = 1 << button;
    if (down == !!(mouse_buttons & bit)) return;
    static const uint8_t key_for_button[3] = {0x39, 0x01, 0x38}; /* AIR: space confirm / esc cancel / alt */
    if (down) {
        mouse_buttons |= bit;
        mouse_press_count[button]++;
        mouse_press_x[button] = mouse_x;
        mouse_press_y[button] = mouse_y;
        mouse_button_down_frame[button] = frame_count;
        mouse_motion_acc_x = mouse_motion_acc_y = 0;
        if (emit_key) machine_key_scancode(key_for_button[button], 1);
    } else {
        mouse_buttons &= ~bit;
        mouse_release_count[button]++;
        mouse_release_x[button] = mouse_x;
        mouse_release_y[button] = mouse_y;
        if (emit_key) {
            uint64_t earliest = mouse_button_down_frame[button] + MOUSE_MIN_HOLD_FRAMES;
            if (frame_count >= earliest)
                machine_key_scancode(key_for_button[button], 0);
            else
                mouse_schedule_key_release(key_for_button[button], earliest);
        }
    }
    /* Handler mask bits: 2/4 left press/release, 8/16 right, 32/64 middle. */
    mouse_queue_event((uint16_t)(down ? (2 << (button * 2)) : (4 << (button * 2))));
    rt_log("mouse: %s %s at guest %d,%d (virtual %d,%d, buttons %d, frame %llu, %s)",
           mouse_button_name(button), down ? "down" : "up", mouse_x / 2, mouse_y,
           mouse_x, mouse_y, mouse_buttons, (unsigned long long)frame_count, source);
}

static void mouse_wheel_event(int direction, const char *source)
{
    /* direction +1 = wheel up, -1 = wheel down. */
    mouse_key_tap(direction > 0 ? 0x48 : 0x50);
    rt_log("mouse: wheel %s at guest %d,%d (frame %llu, %s)",
           direction > 0 ? "up" : "down", mouse_x / 2, mouse_y,
           (unsigned long long)frame_count, source);
}

static void mouse_reset_state(int hide_cursor)
{
    mouse_x = (mouse_min_x = 0, mouse_max_x = 639, 320);
    mouse_y = (mouse_min_y = 0, mouse_max_y = 199, 100);
    mouse_buttons = 0;
    mouse_cursor_counter = hide_cursor ? -1 : 0;
    mouse_cursor_visible = mouse_cursor_counter >= 0;
    mouse_enabled = 1;
    mouse_mickey_x = mouse_mickey_y = 0;
    mouse_handler_mask = mouse_handler_seg = mouse_handler_off = 0;
    mouse_pending_event = 0;
    memset(mouse_press_count, 0, sizeof(mouse_press_count));
    memset(mouse_release_count, 0, sizeof(mouse_release_count));
}

/* INT 33h mouse driver.  Returns 1 when handled. */
static int mouse_int33(Cpu *c)
{
    switch (c->ax.x) {
    case 0x0000: /* reset: AX=FFFFh installed, BX=button count */
    case 0x0021: /* software reset */
        mouse_reset_state(1);
        c->ax.x = 0xFFFF;
        c->bx.x = 2;
        rt_log("mouse: INT 33h reset, 2 buttons, cursor hidden until AX=0001h");
        return 1;
    case 0x0001: /* show cursor */
        if (++mouse_cursor_counter > 0) mouse_cursor_counter = 0;
        mouse_cursor_visible = mouse_cursor_counter >= 0;
        return 1;
    case 0x0002: /* hide cursor */
        mouse_cursor_counter--;
        mouse_cursor_visible = mouse_cursor_counter >= 0;
        return 1;
    case 0x0003: /* position and buttons */
        c->bx.x = (uint16_t)mouse_buttons;
        c->cx.x = (uint16_t)mouse_x;
        c->dx.x = (uint16_t)mouse_y;
        return 1;
    case 0x0004: /* set position */
        mouse_move_virtual(c->cx.x, c->dx.x, 0);
        return 1;
    case 0x0005: /* button press info: BX=button in, count/pos out */
    case 0x0006: { /* button release info */
        int button = c->bx.x & 3;
        if (button > 2) button = 2;
        int press = c->ax.x == 0x0005;
        c->ax.x = (uint16_t)mouse_buttons;
        c->bx.x = (uint16_t)(press ? mouse_press_count[button] : mouse_release_count[button]);
        c->cx.x = (uint16_t)(press ? mouse_press_x[button] : mouse_release_x[button]);
        c->dx.x = (uint16_t)(press ? mouse_press_y[button] : mouse_release_y[button]);
        if (press) mouse_press_count[button] = 0;
        else mouse_release_count[button] = 0;
        return 1;
    }
    case 0x0007: /* set horizontal range */
        rt_log("mouse: set x range %d..%d", c->cx.x, c->dx.x);
        mouse_min_x = c->cx.x;
        mouse_max_x = c->dx.x;
        mouse_move_virtual(mouse_x, mouse_y, 0);
        return 1;
    case 0x0008: /* set vertical range */
        rt_log("mouse: set y range %d..%d", c->cx.x, c->dx.x);
        mouse_min_y = c->cx.x;
        mouse_max_y = c->dx.x;
        mouse_move_virtual(mouse_x, mouse_y, 0);
        return 1;
    case 0x0009: /* define graphics cursor: BX/CX hotspot, ES:DX masks */
        mouse_gfx_hot_x = (int16_t)c->bx.x;
        mouse_gfx_hot_y = (int16_t)c->cx.x;
        for (int i = 0; i < 32; i++)
            mouse_gfx_masks[i] = rd16(c, c->es, (uint16_t)(c->dx.x + i * 2));
        return 1;
    case 0x000A: /* define text cursor */
        mouse_text_type = c->bx.x;
        mouse_text_screen_mask = c->cx.x;
        mouse_text_cursor_mask = c->dx.x;
        return 1;
    case 0x000B: /* motion counters (mickeys since last call) */
        c->cx.x = (uint16_t)mouse_mickey_x;
        c->dx.x = (uint16_t)mouse_mickey_y;
        mouse_mickey_x = mouse_mickey_y = 0;
        return 1;
    case 0x000C: /* set event handler: CX=mask, ES:DX=handler */
        mouse_handler_mask = c->cx.x;
        mouse_handler_seg = c->es;
        mouse_handler_off = c->dx.x;
        return 1;
    case 0x000D: /* light-pen emulation on */
    case 0x000E: /* light-pen emulation off */
        return 1;
    case 0x000F: /* set mickey/pixel ratio */
        mouse_ratio_x = c->cx.x;
        mouse_ratio_y = c->dx.x;
        return 1;
    case 0x0010: /* set exclusion area */
        mouse_exclude_x1 = c->cx.x;
        mouse_exclude_y1 = c->dx.x;
        mouse_exclude_x2 = c->si;
        mouse_exclude_y2 = c->di;
        return 1;
    case 0x0013: /* set double-speed threshold */
        mouse_double_speed = c->dx.x;
        return 1;
    case 0x0014: { /* swap event handlers */
        uint16_t mask = mouse_handler_mask, seg = mouse_handler_seg, off = mouse_handler_off;
        mouse_handler_mask = c->cx.x;
        mouse_handler_seg = c->es;
        mouse_handler_off = c->dx.x;
        c->cx.x = mask;
        c->es = seg;
        c->dx.x = off;
        return 1;
    }
    case 0x0015: /* get state save buffer size */
        c->bx.x = 64;
        return 1;
    case 0x0016: /* save driver state to ES:DX */
    case 0x0017: { /* restore driver state from ES:DX */
        uint16_t state[32] = {0};
        if (c->ax.x == 0x0016) {
            state[0] = (uint16_t)mouse_x;
            state[1] = (uint16_t)mouse_y;
            state[2] = (uint16_t)mouse_buttons;
            state[3] = (uint16_t)mouse_min_x;
            state[4] = (uint16_t)mouse_max_x;
            state[5] = (uint16_t)mouse_min_y;
            state[6] = (uint16_t)mouse_max_y;
            state[7] = (uint16_t)mouse_cursor_counter;
            state[8] = mouse_handler_mask;
            state[9] = mouse_handler_seg;
            state[10] = mouse_handler_off;
            for (int i = 0; i < 32; i++)
                wr16(c, c->es, (uint16_t)(c->dx.x + i * 2), state[i]);
        } else {
            for (int i = 0; i < 32; i++)
                state[i] = rd16(c, c->es, (uint16_t)(c->dx.x + i * 2));
            mouse_x = state[0];
            mouse_y = state[1];
            mouse_buttons = state[2] & 7;
            mouse_min_x = state[3];
            mouse_max_x = state[4];
            mouse_min_y = state[5];
            mouse_max_y = state[6];
            mouse_cursor_counter = (int16_t)state[7];
            mouse_cursor_visible = mouse_cursor_counter >= 0;
            mouse_handler_mask = state[8];
            mouse_handler_seg = state[9];
            mouse_handler_off = state[10];
        }
        return 1;
    }
    case 0x0018: /* set alternate event handler */
        mouse_alt_mask = c->cx.x;
        mouse_alt_seg = c->es;
        mouse_alt_off = c->dx.x;
        return 1;
    case 0x0019: /* get alternate event handler */
        c->cx.x = mouse_alt_mask;
        c->es = mouse_alt_seg;
        c->dx.x = mouse_alt_off;
        return 1;
    case 0x001A: /* set sensitivity */
        mouse_sens_x = c->bx.x;
        mouse_sens_y = c->cx.x;
        mouse_double_speed = c->dx.x;
        return 1;
    case 0x001B: /* get sensitivity */
        c->bx.x = (uint16_t)mouse_sens_x;
        c->cx.x = (uint16_t)mouse_sens_y;
        c->dx.x = (uint16_t)mouse_double_speed;
        return 1;
    case 0x001C: /* set interrupt rate */
        mouse_interrupt_rate = c->bx.x;
        return 1;
    case 0x001F: /* disable driver */
        mouse_enabled = 0;
        mouse_pending_event = 0;
        c->ax.x = 0xFFFF;
        return 1;
    case 0x0020: /* enable driver */
        mouse_enabled = 1;
        return 1;
    case 0x0022: /* set language */
        mouse_language = c->bx.x;
        return 1;
    case 0x0023: /* get language */
        c->bx.x = (uint16_t)mouse_language;
        return 1;
    case 0x0024: /* get version/type/IRQ: BX=version, CH=type, CL=IRQ */
        c->bx.x = 0x0800;
        c->cx.x = 0x040C;
        return 1;
    default:
        if (unknown_ints[0x33]++ == 0)
            rt_log("mouse: unhandled INT 33h AX=%04xh", c->ax.x);
        return 1;
    }
}

/* Deliver a queued INT 33h event-handler callback (AX=event mask,
 * BX=buttons, CX/DX=position, SI/DI=mickeys), preserving guest
 * registers as a real driver would.  Called from machine_poll_events
 * with the reentrancy guard released, like IRQ delivery. */
static void mouse_deliver_callback(Cpu *c)
{
    if (!mouse_pending_event || !mouse_handler_seg) return;
    uint16_t event = mouse_pending_event;
    mouse_pending_event = 0;
    Cpu saved = *c;
    c->ax.x = event;
    c->bx.x = (uint16_t)mouse_buttons;
    c->cx.x = (uint16_t)mouse_x;
    c->dx.x = (uint16_t)mouse_y;
    c->si = (uint16_t)mouse_mickey_x;
    c->di = (uint16_t)mouse_mickey_y;
    push16(c, saved.cs);
    push16(c, 0xFFFF);
    rt_call_far(c, mouse_handler_seg, mouse_handler_off);
    uint16_t ret_ip = c->ret_ip, ret_cs = c->ret_cs;
    uint64_t icount = c->icount;
    *c = saved;
    c->icount = icount;
    c->ret_ip = ret_ip;
    c->ret_cs = ret_cs;
}

/* PAL_MOUSE_SELFTEST=1: exercise the INT 33h driver headlessly
 * (the game itself never calls it) and log PASS/FAIL, then restore
 * a clean visible-cursor state so the run is unaffected. */
static void mouse_selftest(Cpu *c)
{
    if (!getenv("PAL_MOUSE_SELFTEST")) return;
    int failures = 0;
#define MOUSE_CHECK(cond, what)                                                  \
    do {                                                                         \
        if (!(cond)) {                                                           \
            failures++;                                                          \
            rt_log("mouse selftest: FAIL %s", what);                             \
        }                                                                        \
    } while (0)
    c->ax.x = 0x0000;
    mouse_int33(c);
    MOUSE_CHECK(c->ax.x == 0xFFFF && c->bx.x == 2, "reset reports installed/2 buttons");
    MOUSE_CHECK(!mouse_cursor_visible, "reset hides cursor");
    c->ax.x = 0x0001;
    mouse_int33(c);
    MOUSE_CHECK(mouse_cursor_visible, "AX=0001h shows cursor");
    c->ax.x = 0x0004;
    c->cx.x = 200;
    c->dx.x = 50;
    mouse_int33(c);
    mouse_button_event(0, 1, 0, "selftest");
    c->ax.x = 0x0003;
    mouse_int33(c);
    MOUSE_CHECK(c->bx.x == 1 && c->cx.x == 200 && c->dx.x == 50,
                "AX=0003h position/buttons");
    c->ax.x = 0x0005;
    c->bx.x = 0;
    mouse_int33(c);
    MOUSE_CHECK(c->bx.x == 1 && c->cx.x == 200 && c->dx.x == 50,
                "AX=0005h left press count/pos");
    mouse_button_event(0, 0, 0, "selftest");
    c->ax.x = 0x0006;
    c->bx.x = 0;
    mouse_int33(c);
    MOUSE_CHECK(c->ax.x == 0 && c->bx.x == 1, "AX=0006h left release count");
    c->ax.x = 0x0007;
    c->cx.x = 0;
    c->dx.x = 319;
    mouse_int33(c);
    c->ax.x = 0x0004;
    c->cx.x = 639;
    c->dx.x = 199;
    mouse_int33(c);
    c->ax.x = 0x0003;
    mouse_int33(c);
    MOUSE_CHECK(c->cx.x == 319 && c->dx.x == 199, "AX=0007h range clamps x");
    c->ax.x = 0x000B;
    mouse_int33(c);
    MOUSE_CHECK(c->cx.x != 0 || c->dx.x != 0, "AX=000Bh mickeys nonzero after move");
    c->ax.x = 0x0024;
    mouse_int33(c);
    MOUSE_CHECK(c->bx.x == 0x0800 && c->cx.x == 0x040C, "AX=0024h version/type/IRQ");
    c->ax.x = 0x0002;
    mouse_int33(c);
    MOUSE_CHECK(!mouse_cursor_visible, "AX=0002h hides cursor");
#undef MOUSE_CHECK
    mouse_reset_state(0);
    rt_log("mouse selftest: %s", failures ? "FAIL" : "PASS");
}

/* Cheat state (defined in the cheats section below); declared here
 * so the gamepad selftest can save/restore it.  All host-side, so
 * god mode survives the stage-to-stage EXEC chain. */
static int cheat_god;
static int cheat_god_dump_pending;
static int cheat_max_pending;
static int cheat_key_held[2]; /* 0=CAPS, 1=F8: down latch, so key
                               * repeat / synthetic focus-gain keydowns
                               * without an intervening key-up cannot
                               * re-toggle god mode (Chang 2026-12-13:
                               * god mode triggered repeatedly at
                               * startup with no keyboard input) */
static int cheat_max_deferred_logged; /* deferral reason last logged, 0=none */
static int cheat_overlay_god = -1;    /* -1 none, else god on/off to show */
static const char *cheat_overlay_text = "Cheat not located yet";
/* Built-in secret sequence synthesis (Chang 2026-12-13: SLG cheats
 * are hard to locate, but Angel Empire 1/2 ship built-in secrets;
 * the numpad sequences are impossible on a laptop, so CAPS/RT and
 * F8/LT type them for the player, spaced so the guest keyboard
 * handler sees each key).  Angel1 (web guides): at stage start
 * numpad 8,8,2,2,4,6,4,6,A unlocks O=next stage, F2 terrain edit,
 * F3 unit edit, F4 level up, F5 heal all, F10 computer control
 * (F10 is the host filter here).  Angel2: hold numpad 1,3,5,
 * release, S,W,F, then CapsLock+F1..F10/M/J/U etc. */
void machine_key_scancode(uint8_t code, int down);
static uint8_t secret_queue[32];
static int secret_queue_len, secret_queue_pos;
static uint64_t secret_next_frame;
static int secret_key_down; /* code currently held by the sequencer */
static int secret_bypass; /* sequencer keys go to guest, not host cheats */
static void secret_queue_keys(const uint8_t *codes, int count)
{
    if (secret_queue_pos < secret_queue_len) return; /* busy */
    if (count > (int)sizeof(secret_queue)) count = sizeof(secret_queue);
    memcpy(secret_queue, codes, count);
    secret_queue_len = count;
    secret_queue_pos = 0;
    secret_next_frame = frame_count + 2;
}
static void secret_poll_frame(void)
{
    if (frame_count < secret_next_frame) return;
    if (secret_key_down) {
        secret_bypass = 1;
        machine_key_scancode((uint8_t)secret_key_down, 0);
        secret_bypass = 0;
        secret_key_down = 0;
        secret_next_frame = frame_count + 8;
        return;
    }
    if (secret_queue_pos >= secret_queue_len) return;
    secret_key_down = secret_queue[secret_queue_pos++];
    secret_bypass = 1;
    machine_key_scancode((uint8_t)secret_key_down, 1);
    secret_bypass = 0;
    secret_next_frame = frame_count + 8;
}

/* ---- gamepad: XInput/SDL pad -> keyboard scancodes ----
 * Design (work/CHEAT_PAD.md, Chang's principles): DOS has no
 * XInput, so the runtime adds it the JOYMOUSE way -- the pad presses
 * the same keyboard scancodes the game already polls.  The original
 * AIR.JOY table is exactly Enter/Space/Esc/Ctrl + arrows (A-grade
 * evidence), so the mapping follows it: A (south) = Space (dialogue /
 * action, the most-pressed key), X (west) = Space again (thumb-roll
 * dialogue mashing), Y (north) = Enter (Chang: Enter on Y, not only
 * on Start), Start = Enter duplicate, B (east) = Ctrl (JOYMOUSE
 * parity only: no Ctrl reference found in RPG/ATTACK, semantics
 * unverified, C-grade), Select/Back = Esc (a menu/leave key in
 * Softstar games, not cancel, so it sits away from the face buttons).
 * Cheats hide on the triggers: RT toggles god mode (CAPS LOCK),
 * LT gives resources once (F8: all weapons, lives 9).  RB cycles
 * the display filter (host F10); LB is
 * unmapped -- unlike SWD2, AIR has no guest F10 trick (no F10
 * keyboard-state reference in RPG/ATTACK), so LB sends nothing.
 * Enter keeps the 30-frame minimum hold inherited from SWD2: AIR
 * need is unverified (CHEAT_PAD.md suggested not stretching it
 * first), but AIR's keyboard state array is read-and-clear and the
 * pad path generates no typematic repeats, so a longer hold cannot
 * re-trigger a menu -- it can only stop a short tap being missed
 * between polls.  Kept for that asymmetry; drop it if real-machine
 * play ever shows Enter double-advancing.  Other keys are plain
 * holds -- dialogue Space must not be stretched.
 * This section is SDL-free (own button/axis numbering mirroring
 * SDL_GamepadButton/SDL_GamepadAxis) so headless scripted events
 * (--pad / PAL_PAD) and PAL_PAD_SELFTEST exercise the exact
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
#define PAD_STICK_THRESHOLD 16000 /* as tmix-bin display.c */
#define PAD_TRIGGER_ON 20000      /* hysteresis: on >20000, off <10000, */
#define PAD_TRIGGER_OFF 10000     /* so a held trigger fires once */
#define PAD_ENTER_MIN_HOLD_FRAMES 30
#define PAD_SOURCE_STICK_X (1u << 30)
#define PAD_SOURCE_STICK_Y (1u << 31)

/* Which pad inputs hold each guest scancode (bit per button, plus the
 * stick sources): the key goes up when the last holder releases, so
 * A+X (both Space), Y+Start (both Enter) and D-pad+stick never
 * cancel each other.  Same scheme as tmix-bin gamepad_sources. */
static uint32_t pad_sources[128];
static uint64_t pad_enter_down_frame;
static int pad_enter_release_pending; /* deferred Enter release frame */
static uint64_t pad_enter_release_frame;
static int pad_trigger_held[2];       /* 0 = LT, 1 = RT */
/* Startup calibration (Chang 2026-12-13: his gamepad board
 * auto-fires trigger axes at startup with nothing pressed):
 * a trigger starts DISARMED and only arms after its axis has
 * been seen resting below PAD_TRIGGER_OFF continuously for
 * PAD_TRIGGER_REST_FRAMES.  The initial axis value SDL reports
 * on open -- resting-high on some boards, or jitter crossing
 * both hysteresis thresholds -- therefore cannot fire the
 * cheat; only a real pull after a stable rest (an edge) can.
 * After firing, the trigger must rest stably again to re-arm. */
#define PAD_TRIGGER_REST_FRAMES 10
static int pad_trigger_armed[2];      /* rest-calibrated, may fire */
static int pad_trigger_resting[2];    /* axis currently below OFF */
static uint64_t pad_trigger_rest_since[2];
static int pad_trigger_suppressed_logged[2];
static int pad_filter_cycle_pending;  /* RB: consumed by SDL frame */

static void pad_hold(uint8_t code, uint32_t source, int down)
{
    uint32_t before = pad_sources[code];
    uint32_t after = down ? before | source : before & ~source;
    pad_sources[code] = after;
    if (!before == !after) return;
    if (after) {
        if (code == 0x1C) { /* Enter: start the minimum-hold clock */
            pad_enter_down_frame = frame_count;
            pad_enter_release_pending = 0;
        }
        machine_key_scancode(code, 1);
    } else if (code == 0x1C &&
               frame_count < pad_enter_down_frame + PAD_ENTER_MIN_HOLD_FRAMES) {
        /* Too short for the map loop to see: keep Enter down until
         * the minimum hold elapses (pad_poll_frame releases it). */
        pad_enter_release_pending = 1;
        pad_enter_release_frame = pad_enter_down_frame + PAD_ENTER_MIN_HOLD_FRAMES;
    } else {
        machine_key_scancode(code, 0);
    }
}

static void pad_poll_frame(void)
{
    secret_poll_frame();
    for (int i = 0; i < 2; i++) {
        if (pad_trigger_resting[i] && !pad_trigger_armed[i] &&
            frame_count >= pad_trigger_rest_since[i] + PAD_TRIGGER_REST_FRAMES) {
            pad_trigger_armed[i] = 1;
            pad_trigger_suppressed_logged[i] = 0;
            rt_log("pad: %s trigger armed (rest calibration ok)",
                   i ? "RT" : "LT");
        }
    }
    if (pad_enter_release_pending && frame_count >= pad_enter_release_frame &&
        !pad_sources[0x1C]) {
        pad_enter_release_pending = 0;
        machine_key_scancode(0x1C, 0);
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
    /* PAL controls (public DOS manual summaries, verified
     * 2026-12-13): arrows move (Home/End/PgUp/PgDn diagonals),
     * Space/Enter/Ctrl confirm, Esc/Alt menu+cancel; hotkeys
     * S status, W equip, E use item, F magic, Q quit/flee,
     * R repeat, A auto-attack, D defend.  ESC is the menu key,
     * so it sits on Select (and B for cancel feel); Enter on Y. */
    case PAD_SOUTH: return 0x39;          /* A = Space (confirm/talk) */
    case PAD_WEST: return 0x39;           /* X = Space (confirm duplicate) */
    case PAD_EAST: return 0x01;           /* B = Esc (menu/cancel) */
    case PAD_NORTH: return 0x1C;          /* Y = Enter (confirm) */
    case PAD_START: return 0x1C;          /* Start = Enter duplicate */
    case PAD_BACK: return 0x01;           /* Select = Esc (menu) */
    case PAD_LEFT_SHOULDER: return 0x1F;  /* LB = S (status) */
    case PAD_LEFT_STICK: return 0x12;     /* L3 = E (use item) */
    case PAD_RIGHT_STICK: return 0x11;    /* R3 = W (equip) */
    default: return 0;                    /* RB host filter; rest free */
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
        if (value < PAD_TRIGGER_OFF) {
            if (!pad_trigger_resting[which]) {
                pad_trigger_resting[which] = 1;
                pad_trigger_rest_since[which] = frame_count;
            }
            pad_trigger_held[which] = 0;
        } else if (value > PAD_TRIGGER_ON) {
            pad_trigger_resting[which] = 0;
            if (!pad_trigger_armed[which]) {
                /* Startup / resting-high / jitter axis that never
                 * rested stably: not a real pull, never fire. */
                if (!pad_trigger_suppressed_logged[which]) {
                    pad_trigger_suppressed_logged[which] = 1;
                    rt_log("pad: %s trigger axis %d ignored (not "
                           "rest-calibrated yet, frame %llu, %s)",
                           which ? "RT" : "LT", value,
                           (unsigned long long)frame_count, source);
                }
            } else if (!pad_trigger_held[which]) {
                pad_trigger_held[which] = 1;
                pad_trigger_armed[which] = 0; /* must rest to re-arm */
            rt_log("pad: %s trigger (value %d, frame %llu, %s) -> %s",
                   which ? "RT" : "LT", value,
                   (unsigned long long)frame_count, source,
                   which ? "god mode toggle (CAPS)"
                         : "resources: all weapons, lives 9 (F8)");
            /* Reuse the host cheat keys so there is one cheat path:
             * CAPS LOCK toggles god, F8 gives resources once. */
            machine_key_scancode(which ? 0x3A : 0x42, 1);
            machine_key_scancode(which ? 0x3A : 0x42, 0);
            }
        } else {
            /* Hysteresis band: neither rest nor pull; a resting
             * calibration in progress is interrupted. */
            pad_trigger_resting[which] = 0;
        }
        break;
    }
    default:
        break; /* right stick unmapped: no camera to move */
    }
}

/* Pad removed: release everything it held (Enter still honours the
 * minimum hold via pad_poll_frame). */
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
    pad_trigger_armed[0] = pad_trigger_armed[1] = 0;
    pad_trigger_resting[0] = pad_trigger_resting[1] = 0;
    pad_trigger_suppressed_logged[0] =
        pad_trigger_suppressed_logged[1] = 0;
    rt_log("pad: released all (frame %llu, %s)",
           (unsigned long long)frame_count, source);
}

/* PAL_PAD_SELFTEST=1: drive the mapping logic headlessly and check
 * the scancodes it emits, by observing pad_sources and the keyboard
 * queue tail.  Runs at machine_init, restores clean state after. */
static void pad_selftest(void)
{
    if (!getenv("PAL_PAD_SELFTEST")) return;
    int failures = 0;
#define PAD_CHECK(cond, what)                                               \
    do {                                                                    \
        if (!(cond)) { failures++; rt_log("pad selftest: FAIL %s", what); } \
    } while (0)
    /* Face buttons + Select/Start/LB mapping table. */
    PAD_CHECK(pad_button_scancode(PAD_SOUTH) == 0x39, "A=Space");
    PAD_CHECK(pad_button_scancode(PAD_WEST) == 0x39, "X=Space");
    PAD_CHECK(pad_button_scancode(PAD_EAST) == 0x01, "B=Esc");
    PAD_CHECK(pad_button_scancode(PAD_NORTH) == 0x1C, "Y=Enter");
    PAD_CHECK(pad_button_scancode(PAD_START) == 0x1C, "Start=Enter");
    PAD_CHECK(pad_button_scancode(PAD_BACK) == 0x01, "Select=Esc");
    PAD_CHECK(pad_button_scancode(PAD_LEFT_SHOULDER) == 0x1F, "LB=S");
    /* LB press queues F2 (0x3C) and releases it. */
    {
        pad_button_event(PAD_LEFT_SHOULDER, 1, "selftest");
        PAD_CHECK(pad_sources[0x1F] != 0, "LB holds S");
        pad_button_event(PAD_LEFT_SHOULDER, 0, "selftest");
        PAD_CHECK(pad_sources[0x1F] == 0, "LB releases S");
    }
    PAD_CHECK(pad_button_scancode(PAD_DPAD_UP) == 0x48 &&
              pad_button_scancode(PAD_DPAD_DOWN) == 0x50 &&
              pad_button_scancode(PAD_DPAD_LEFT) == 0x4B &&
              pad_button_scancode(PAD_DPAD_RIGHT) == 0x4D, "D-pad=arrows");
    /* A holds Space. */
    int tail0 = keyboard_tail;
    pad_button_event(PAD_SOUTH, 1, "selftest");
    PAD_CHECK(pad_sources[0x39] != 0, "A holds Space");
    PAD_CHECK(keyboard_tail == (tail0 + 1) % 256, "Space down queued once");
    pad_button_event(PAD_SOUTH, 0, "selftest");
    PAD_CHECK(pad_sources[0x39] == 0, "Space released with last holder");
    /* Stick: threshold, and D-pad/stick overlap on Left. */
    pad_axis_event(PAD_AXIS_LEFTX, -8000, "selftest");
    PAD_CHECK(pad_sources[0x4B] == 0, "stick inside deadzone");
    pad_axis_event(PAD_AXIS_LEFTX, -30000, "selftest");
    pad_button_event(PAD_DPAD_LEFT, 1, "selftest");
    pad_axis_event(PAD_AXIS_LEFTX, 0, "selftest");
    PAD_CHECK(pad_sources[0x4B] != 0, "D-pad still holds Left");
    pad_button_event(PAD_DPAD_LEFT, 0, "selftest");
    PAD_CHECK(pad_sources[0x4B] == 0, "Left released");
    /* Enter minimum hold: a same-frame tap stays down 30 frames. */
    uint64_t saved_frame = frame_count;
    frame_count = 1000;
    pad_button_event(PAD_NORTH, 1, "selftest");
    pad_button_event(PAD_NORTH, 0, "selftest");
    PAD_CHECK(pad_enter_release_pending, "Enter tap deferred");
    frame_count = 1029;
    pad_poll_frame();
    PAD_CHECK(pad_enter_release_pending, "Enter still held at +29");
    frame_count = 1030;
    pad_poll_frame();
    PAD_CHECK(!pad_enter_release_pending, "Enter released at +30");
    frame_count = saved_frame;
    /* Triggers: startup calibration + edge + hysteresis.  A
     * resting-high axis at startup (Chang's pad board auto-fires
     * with nothing pressed) must NOT fire: the trigger starts
     * disarmed and only arms after a stable rest below OFF, so
     * only a real pull after rest toggles god mode. */
    {
        uint64_t trig_saved_frame = frame_count;
        frame_count = 2000;
        pad_axis_event(PAD_AXIS_RIGHT_TRIGGER, 32767, "selftest");
        PAD_CHECK(!pad_trigger_held[1] && !cheat_god,
                  "RT startup-high ignored (not rest-calibrated)");
        pad_axis_event(PAD_AXIS_RIGHT_TRIGGER, 0, "selftest");
        frame_count = 2000 + PAD_TRIGGER_REST_FRAMES;
        pad_poll_frame();
        PAD_CHECK(pad_trigger_armed[1], "RT armed after stable rest");
        pad_axis_event(PAD_AXIS_RIGHT_TRIGGER, 32767, "selftest");
        PAD_CHECK(pad_trigger_held[1], "RT latched");
        pad_axis_event(PAD_AXIS_RIGHT_TRIGGER, 15000, "selftest");
        PAD_CHECK(pad_trigger_held[1], "RT hysteresis holds at 15000");
        pad_axis_event(PAD_AXIS_RIGHT_TRIGGER, 0, "selftest");
        PAD_CHECK(!pad_trigger_held[1], "RT released below 10000");
        pad_axis_event(PAD_AXIS_LEFT_TRIGGER, 32767, "selftest");
        PAD_CHECK(!pad_trigger_held[0],
                  "LT startup-high ignored (not rest-calibrated)");
        pad_axis_event(PAD_AXIS_LEFT_TRIGGER, 0, "selftest");
        frame_count += PAD_TRIGGER_REST_FRAMES;
        pad_poll_frame();
        PAD_CHECK(pad_trigger_armed[0], "LT armed after stable rest");
        pad_axis_event(PAD_AXIS_LEFT_TRIGGER, 32767, "selftest");
        PAD_CHECK(pad_trigger_held[0], "LT latched");
        pad_axis_event(PAD_AXIS_LEFT_TRIGGER, 0, "selftest");
        frame_count = trig_saved_frame;
    }
    /* RB is the host filter, not a guest key. */
    pad_filter_cycle_pending = 0;
    pad_button_event(PAD_RIGHT_SHOULDER, 1, "selftest");
    PAD_CHECK(pad_filter_cycle_pending, "RB requests filter cycle");
    pad_filter_cycle_pending = 0;
    /* Removal releases everything. */
    pad_button_event(PAD_SOUTH, 1, "selftest");
    pad_axis_event(PAD_AXIS_LEFTY, 30000, "selftest");
    pad_release_all("selftest");
    PAD_CHECK(pad_sources[0x39] == 0 && pad_sources[0x50] == 0,
              "release-all clears holds");
#undef PAD_CHECK
    /* Selftest queued real scancodes (Space/Left/Enter...) and fired
     * both cheats; reset input + cheat state so the run is clean
     * (PAL_GOD=1 is applied later by cheat_apply, unaffected). */
    cheat_god = 0;
    cheat_god_dump_pending = 0;
    cheat_max_pending = 0;
    cheat_max_deferred_logged = 0;
    cheat_overlay_god = -1;
    keyboard_head = keyboard_tail = 0;
    bios_key_head = bios_key_tail = 0;
    memset(pad_sources, 0, sizeof(pad_sources));
    pad_trigger_held[0] = pad_trigger_held[1] = 0;
    pad_trigger_armed[0] = pad_trigger_armed[1] = 0;
    pad_trigger_resting[0] = pad_trigger_resting[1] = 0;
    pad_trigger_suppressed_logged[0] =
        pad_trigger_suppressed_logged[1] = 0;
    cheat_key_held[0] = cheat_key_held[1] = 0;
    pad_enter_release_pending = 0;
    rt_log("pad selftest: %s", failures ? "FAIL" : "PASS");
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
    /* Chain-4 (mode 13h): GC4 Read Map Select is ignored, the
     * address low bits select the plane (mirrors the write path).
     * Using GC4 here made every VRAM read-back return the plane-3
     * pixel (GC4 is left at 3 by plane-by-plane drawing) for all
     * four columns, shredding the opening panorama's first image
     * into black blocks (Chang 2026-12-13).  Same latent bug RICH2
     * fixed in its Milestone 2; synced here. */
    int read_plane = vga_chain4() ? (int)(offset & 3) : (gc_regs[4] & 3);
    if (vga_stats_on()) vga_rd_stats[(gc_regs[5]>>3)&1][read_plane]++;
    if ((gc_regs[5] & 0x08) == 0) { /* read mode 0 */
        return vga_planes[read_plane][address];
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
    if (vga_chain4()) map_mask &= (uint8_t)(1u << (offset & 3));
    int write_mode = gc_regs[5] & 3;
    if (vga_stats_on()) { vga_wr_stats[write_mode][map_mask&15]++; vga_gc3_stats[gc_regs[3]]++; vga_gc58_stats[gc_regs[5]]++; }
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

/* CP437 8x16 text-mode font, generated from DejaVu Sans Mono (free license). */
static const uint8_t text_font_8x16[256][16] = {
    {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0xff, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xff, 0x00, 0x00, 0x00},
    {0x00, 0xff, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xff, 0x00, 0x00, 0x00},
    {0x00, 0xff, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xff, 0x00, 0x00, 0x00},
    {0x00, 0xff, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xff, 0x00, 0x00, 0x00},
    {0x00, 0xff, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xff, 0x00, 0x00, 0x00},
    {0x00, 0xff, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xff, 0x00, 0x00, 0x00},
    {0x00, 0xff, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xff, 0x00, 0x00, 0x00},
    {0x00, 0xff, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xff, 0x00, 0x00, 0x00},
    {0x00, 0xff, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xff, 0x00, 0x00, 0x00},
    {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0xff, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xff, 0x00, 0x00, 0x00},
    {0x00, 0xff, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xff, 0x00, 0x00, 0x00},
    {0x00, 0xff, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xff, 0x00, 0x00, 0x00},
    {0x00, 0xff, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xff, 0x00, 0x00, 0x00},
    {0x00, 0xff, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xff, 0x00, 0x00, 0x00},
    {0x00, 0xff, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xff, 0x00, 0x00, 0x00},
    {0x00, 0xff, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xff, 0x00, 0x00, 0x00},
    {0x00, 0xff, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xff, 0x00, 0x00, 0x00},
    {0x00, 0xff, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xff, 0x00, 0x00, 0x00},
    {0x00, 0xff, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xff, 0x00, 0x00, 0x00},
    {0x00, 0xff, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xff, 0x00, 0x00, 0x00},
    {0x00, 0xff, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xff, 0x00, 0x00, 0x00},
    {0x00, 0xff, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xff, 0x00, 0x00, 0x00},
    {0x00, 0xff, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xff, 0x00, 0x00, 0x00},
    {0x00, 0xff, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xff, 0x00, 0x00, 0x00},
    {0x00, 0xff, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xff, 0x00, 0x00, 0x00},
    {0x00, 0xff, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xff, 0x00, 0x00, 0x00},
    {0x00, 0xff, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xff, 0x00, 0x00, 0x00},
    {0x00, 0xff, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xff, 0x00, 0x00, 0x00},
    {0x00, 0xff, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xff, 0x00, 0x00, 0x00},
    {0x00, 0xff, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xff, 0x00, 0x00, 0x00},
    {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x1c, 0x1c, 0x1c, 0x1c, 0x1c, 0x1c, 0x00, 0x00, 0x1c, 0x1c, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x3e, 0x3e, 0x3e, 0x3e, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x3f, 0x3e, 0x3e, 0xff, 0x7e, 0x7c, 0xff, 0xfc, 0xfc, 0xf8, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x0c, 0x0c, 0x3f, 0x7f, 0x7c, 0x7c, 0x3f, 0x0f, 0x0f, 0x7f, 0x3f, 0x0c, 0x0c, 0x00, 0x00},
    {0x00, 0xf0, 0xf8, 0xf8, 0xf7, 0x1c, 0x70, 0xff, 0x1b, 0x1b, 0x1f, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x7c, 0xe0, 0xe0, 0x70, 0xf0, 0xfb, 0xdf, 0xcf, 0xef, 0x7f, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x1c, 0x1c, 0x1c, 0x1c, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x0e, 0x0e, 0x1c, 0x1c, 0x1c, 0x1c, 0x1c, 0x1c, 0x1c, 0x1c, 0x0e, 0x0e, 0x00, 0x00, 0x00},
    {0x00, 0x38, 0x1c, 0x1c, 0x0c, 0x0e, 0x0e, 0x0e, 0x0e, 0x0c, 0x1c, 0x1c, 0x38, 0x00, 0x00, 0x00},
    {0x00, 0x0c, 0x7f, 0x3e, 0x3e, 0x7f, 0x0c, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x1c, 0x1c, 0x1c, 0xff, 0x1c, 0x1c, 0x1c, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x1c, 0x1c, 0x1c, 0x18, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x3e, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x1c, 0x1c, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x03, 0x07, 0x07, 0x0e, 0x0e, 0x1c, 0x1c, 0x38, 0x38, 0x30, 0x70, 0x60, 0x00, 0x00, 0x00},
    {0x00, 0x3e, 0x7f, 0x73, 0x73, 0x73, 0x7f, 0x73, 0x73, 0x7f, 0x3e, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x3e, 0x7e, 0x0e, 0x0e, 0x0e, 0x0e, 0x0e, 0x0e, 0x0e, 0x3f, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x3e, 0x77, 0x07, 0x07, 0x07, 0x0e, 0x1c, 0x38, 0x70, 0x7f, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x3e, 0x77, 0x07, 0x07, 0x3e, 0x07, 0x03, 0x03, 0x67, 0x7e, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x0f, 0x1f, 0x1f, 0x3f, 0x77, 0x67, 0xff, 0x07, 0x07, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x7f, 0x70, 0x70, 0x7e, 0x77, 0x07, 0x03, 0x07, 0x67, 0x7e, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x3e, 0x3b, 0x70, 0x70, 0x7f, 0x77, 0x73, 0x73, 0x77, 0x3f, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x7f, 0x07, 0x07, 0x07, 0x0e, 0x0e, 0x1c, 0x1c, 0x1c, 0x38, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x3f, 0x77, 0x73, 0x77, 0x3e, 0x77, 0x73, 0x73, 0x77, 0x3f, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x3e, 0x77, 0x73, 0x73, 0x77, 0x3f, 0x03, 0x07, 0x77, 0x3e, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x1c, 0x1c, 0x00, 0x00, 0x00, 0x1c, 0x1c, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x1c, 0x1c, 0x00, 0x00, 0x00, 0x1c, 0x1c, 0x1c, 0x18, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x03, 0x1f, 0x7c, 0xf0, 0x7c, 0x1f, 0x03, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0xff, 0x00, 0x00, 0xff, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0xe0, 0x7c, 0x1f, 0x07, 0x1f, 0x7c, 0xe0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x3e, 0x77, 0x07, 0x07, 0x0e, 0x1c, 0x1c, 0x00, 0x1c, 0x1c, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x7e, 0xf7, 0xc3, 0xdf, 0xff, 0xf3, 0x33, 0xff, 0xdf, 0xe0, 0xf0, 0x3e, 0x00, 0x00, 0x00},
    {0x00, 0x38, 0x3c, 0x7c, 0x7c, 0x6e, 0xee, 0xfe, 0xe7, 0xc7, 0xc7, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x7f, 0x77, 0x73, 0x77, 0x7f, 0x77, 0x73, 0x73, 0x77, 0x7f, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x1f, 0x3b, 0x70, 0x70, 0x70, 0x70, 0x70, 0x70, 0x3b, 0x1f, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x7e, 0x7f, 0x77, 0x73, 0x73, 0x73, 0x73, 0x77, 0x7f, 0x7e, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x7f, 0x70, 0x70, 0x70, 0x7f, 0x70, 0x70, 0x70, 0x70, 0x7f, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x7f, 0x70, 0x70, 0x70, 0x7f, 0x70, 0x70, 0x70, 0x70, 0x70, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x3f, 0x7b, 0x70, 0x70, 0xe0, 0xef, 0x73, 0x73, 0x7b, 0x3f, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x73, 0x73, 0x73, 0x73, 0x7f, 0x73, 0x73, 0x73, 0x73, 0x73, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x7f, 0x1c, 0x1c, 0x1c, 0x1c, 0x1c, 0x1c, 0x1c, 0x1c, 0x7f, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x3f, 0x07, 0x07, 0x07, 0x07, 0x07, 0x07, 0x07, 0xfe, 0x7e, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0xe7, 0xee, 0xfc, 0xf8, 0xf8, 0xfc, 0xfc, 0xee, 0xef, 0xe7, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x70, 0x70, 0x70, 0x70, 0x70, 0x70, 0x70, 0x70, 0x70, 0x7f, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0xf3, 0xf7, 0xff, 0xff, 0xff, 0xff, 0xe3, 0xe3, 0xe3, 0xe3, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x73, 0x7b, 0x7b, 0x7b, 0x7f, 0x7f, 0x7f, 0x7f, 0x77, 0x77, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x3e, 0x77, 0x73, 0x73, 0x73, 0x73, 0x73, 0x73, 0x77, 0x3e, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x7f, 0x77, 0x73, 0x73, 0x77, 0x7f, 0x70, 0x70, 0x70, 0x70, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x3e, 0x77, 0x73, 0x73, 0x73, 0x73, 0x73, 0x73, 0x77, 0x3e, 0x07, 0x07, 0x00, 0x00, 0x00},
    {0x00, 0xfc, 0xee, 0xe6, 0xe6, 0xee, 0xfc, 0xee, 0xee, 0xe7, 0xe7, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x3e, 0x77, 0x70, 0x70, 0x7e, 0x1f, 0x03, 0x03, 0x77, 0x3f, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0xff, 0x38, 0x38, 0x38, 0x38, 0x38, 0x38, 0x38, 0x38, 0x38, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x73, 0x73, 0x73, 0x73, 0x73, 0x73, 0x73, 0x73, 0x77, 0x3e, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0xc7, 0xc7, 0xe7, 0xee, 0xee, 0x7e, 0x7c, 0x7c, 0x3c, 0x38, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0xc3, 0xc3, 0xc3, 0xff, 0xff, 0xff, 0xff, 0xff, 0xee, 0xee, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0xe7, 0xee, 0x7e, 0x3c, 0x38, 0x3c, 0x7c, 0xee, 0xe7, 0xc7, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0xc7, 0xe7, 0xee, 0x7c, 0x3c, 0x38, 0x38, 0x38, 0x38, 0x38, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x7f, 0x03, 0x07, 0x0e, 0x0e, 0x1c, 0x38, 0x38, 0x70, 0x7f, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x1e, 0x1c, 0x1c, 0x1c, 0x1c, 0x1c, 0x1c, 0x1c, 0x1c, 0x1c, 0x1c, 0x1e, 0x00, 0x00, 0x00},
    {0x00, 0x60, 0x70, 0x30, 0x38, 0x38, 0x1c, 0x1c, 0x0e, 0x0e, 0x07, 0x07, 0x03, 0x00, 0x00, 0x00},
    {0x00, 0x3e, 0x0e, 0x0e, 0x0e, 0x0e, 0x0e, 0x0e, 0x0e, 0x0e, 0x0e, 0x0e, 0x3e, 0x00, 0x00, 0x00},
    {0x00, 0x1c, 0x3e, 0x77, 0x63, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x00, 0x00, 0xff, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x38, 0x18, 0x1c, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x3e, 0x77, 0x03, 0x3f, 0x73, 0x67, 0x77, 0x3f, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x70, 0x70, 0x70, 0x7f, 0x7f, 0x73, 0x73, 0x73, 0x73, 0x7f, 0x7f, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x1f, 0x3b, 0x70, 0x70, 0x70, 0x70, 0x3b, 0x1f, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x03, 0x03, 0x03, 0x3f, 0x77, 0x77, 0x63, 0x63, 0x77, 0x77, 0x3f, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x3f, 0x77, 0x73, 0x7f, 0x60, 0x70, 0x7b, 0x3f, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x0f, 0x1c, 0x1c, 0x7f, 0x1c, 0x1c, 0x1c, 0x1c, 0x1c, 0x1c, 0x1c, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x3f, 0x77, 0x77, 0x63, 0x63, 0x77, 0x77, 0x3f, 0x07, 0x77, 0x3e, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x70, 0x70, 0x70, 0x7f, 0x7f, 0x73, 0x73, 0x73, 0x73, 0x73, 0x73, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x1c, 0x1c, 0x00, 0x7c, 0x1c, 0x1c, 0x1c, 0x1c, 0x1c, 0x1c, 0x7f, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x0e, 0x0e, 0x00, 0x3e, 0x0e, 0x0e, 0x0e, 0x0e, 0x0e, 0x0e, 0x0e, 0x0e, 0x1c, 0x7c, 0x00},
    {0x00, 0xe0, 0xe0, 0xe0, 0xef, 0xfe, 0xfc, 0xf8, 0xfc, 0xee, 0xee, 0xe7, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x7c, 0x1c, 0x1c, 0x1c, 0x1c, 0x1c, 0x1c, 0x1c, 0x1c, 0x1c, 0x0f, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x7f, 0x7f, 0x73, 0x73, 0x73, 0x73, 0x73, 0x73, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x3e, 0x77, 0x73, 0x73, 0x73, 0x73, 0x77, 0x3e, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x7f, 0x7f, 0x73, 0x73, 0x73, 0x73, 0x7f, 0x7f, 0x70, 0x70, 0x70, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x3f, 0x77, 0x77, 0x73, 0x73, 0x77, 0x77, 0x3f, 0x03, 0x03, 0x03, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x3f, 0x3c, 0x38, 0x38, 0x38, 0x38, 0x38, 0x38, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x3e, 0x77, 0x70, 0x3e, 0x1f, 0x07, 0x77, 0x3e, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x18, 0x18, 0x7f, 0x18, 0x18, 0x18, 0x18, 0x18, 0x1c, 0x1f, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x73, 0x73, 0x73, 0x73, 0x73, 0x73, 0x77, 0x3f, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x63, 0x73, 0x77, 0x37, 0x3e, 0x3e, 0x1e, 0x1c, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0xc3, 0xc3, 0xff, 0xff, 0xff, 0xfe, 0xfe, 0xee, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x73, 0x3f, 0x3e, 0x1c, 0x1e, 0x3e, 0x77, 0x73, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x63, 0x73, 0x77, 0x3f, 0x3e, 0x1e, 0x1e, 0x1c, 0x1c, 0x1c, 0x78, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x7f, 0x07, 0x0e, 0x0e, 0x1c, 0x38, 0x70, 0x7f, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x0f, 0x1c, 0x1c, 0x1c, 0x1c, 0x1c, 0x78, 0x1c, 0x1c, 0x1c, 0x1c, 0x1c, 0x0f, 0x00, 0x00},
    {0x00, 0x1c, 0x1c, 0x1c, 0x1c, 0x1c, 0x1c, 0x1c, 0x1c, 0x1c, 0x1c, 0x1c, 0x1c, 0x1c, 0x1c, 0x00},
    {0x00, 0x78, 0x1c, 0x1c, 0x1c, 0x1c, 0x1c, 0x0f, 0x1e, 0x1c, 0x1c, 0x1c, 0x1c, 0x78, 0x00, 0x00},
    {0x00, 0x7d, 0xef, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0xff, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xe1, 0xff, 0x00, 0x00, 0x00},
    {0x00, 0x1f, 0x3b, 0x70, 0x70, 0x70, 0x70, 0x70, 0x70, 0x3b, 0x1f, 0x06, 0x06, 0x1e, 0x00, 0x00},
    {0x00, 0x3e, 0x00, 0x00, 0x73, 0x73, 0x73, 0x73, 0x73, 0x73, 0x77, 0x3f, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x07, 0x0e, 0x1c, 0x00, 0x3f, 0x77, 0x73, 0x7f, 0x60, 0x70, 0x7b, 0x3f, 0x00, 0x00, 0x00},
    {0x00, 0x1c, 0x1e, 0x3e, 0x3e, 0x77, 0x03, 0x3f, 0x73, 0x67, 0x77, 0x3f, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x3e, 0x00, 0x00, 0x3e, 0x77, 0x03, 0x3f, 0x73, 0x67, 0x77, 0x3f, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x38, 0x18, 0x1c, 0x00, 0x3e, 0x77, 0x03, 0x3f, 0x73, 0x67, 0x77, 0x3f, 0x00, 0x00, 0x00},
    {0x00, 0x1e, 0x3e, 0x3e, 0x1e, 0x00, 0x3e, 0x77, 0x03, 0x3f, 0x73, 0x67, 0x77, 0x3f, 0x00, 0x00},
    {0x00, 0x1f, 0x3b, 0x70, 0x70, 0x70, 0x70, 0x3b, 0x1f, 0x06, 0x06, 0x1e, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x1c, 0x1e, 0x3e, 0x3f, 0x77, 0x73, 0x7f, 0x60, 0x70, 0x7b, 0x3f, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x3f, 0x00, 0x00, 0x3f, 0x77, 0x73, 0x7f, 0x60, 0x70, 0x7b, 0x3f, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x38, 0x1c, 0x0c, 0x00, 0x3f, 0x77, 0x73, 0x7f, 0x60, 0x70, 0x7b, 0x3f, 0x00, 0x00, 0x00},
    {0x00, 0x3f, 0x00, 0x00, 0x7c, 0x1c, 0x1c, 0x1c, 0x1c, 0x1c, 0x1c, 0x7f, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x1c, 0x1e, 0x3e, 0x7c, 0x1c, 0x1c, 0x1c, 0x1c, 0x1c, 0x1c, 0x7f, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x38, 0x18, 0x1c, 0x00, 0x7c, 0x1c, 0x1c, 0x1c, 0x1c, 0x1c, 0x1c, 0x7f, 0x00, 0x00, 0x00},
    {0x00, 0x7c, 0x00, 0x00, 0x38, 0x3c, 0x7c, 0x7c, 0x6e, 0xee, 0xfe, 0xe7, 0xc7, 0xc7, 0x00, 0x00},
    {0x00, 0x3c, 0x7c, 0x7c, 0x3c, 0x3c, 0x7c, 0x7c, 0x6e, 0xee, 0xfe, 0xe7, 0xc7, 0xc7, 0x00, 0x00},
    {0x00, 0x0e, 0x1c, 0x00, 0x00, 0x7f, 0x70, 0x70, 0x70, 0x7f, 0x70, 0x70, 0x70, 0x70, 0x7f, 0x00},
    {0x00, 0xff, 0xff, 0x3b, 0xff, 0xf8, 0xf8, 0xff, 0xff, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x7f, 0x7c, 0x7c, 0x7c, 0xff, 0xfc, 0xfc, 0xdc, 0xdc, 0xdf, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x1c, 0x1e, 0x3e, 0x3e, 0x77, 0x73, 0x73, 0x73, 0x73, 0x77, 0x3e, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x3e, 0x00, 0x00, 0x3e, 0x77, 0x73, 0x73, 0x73, 0x73, 0x77, 0x3e, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x38, 0x18, 0x1c, 0x00, 0x3e, 0x77, 0x73, 0x73, 0x73, 0x73, 0x77, 0x3e, 0x00, 0x00, 0x00},
    {0x00, 0x1c, 0x1e, 0x3e, 0x73, 0x73, 0x73, 0x73, 0x73, 0x73, 0x77, 0x3f, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x38, 0x18, 0x1c, 0x00, 0x73, 0x73, 0x73, 0x73, 0x73, 0x73, 0x77, 0x3f, 0x00, 0x00, 0x00},
    {0x00, 0x3e, 0x00, 0x00, 0x63, 0x73, 0x77, 0x3f, 0x3e, 0x1e, 0x1e, 0x1c, 0x1c, 0x1c, 0x78, 0x00},
    {0x00, 0x3e, 0x00, 0x00, 0x3e, 0x77, 0x73, 0x73, 0x73, 0x73, 0x73, 0x73, 0x77, 0x3e, 0x00, 0x00},
    {0x00, 0x3e, 0x00, 0x00, 0x73, 0x73, 0x73, 0x73, 0x73, 0x73, 0x73, 0x73, 0x77, 0x3e, 0x00, 0x00},
    {0x00, 0x06, 0x06, 0x1f, 0x3f, 0x76, 0x76, 0x76, 0x76, 0x3f, 0x1f, 0x06, 0x06, 0x00, 0x00, 0x00},
    {0x00, 0x1f, 0x1f, 0x38, 0x38, 0x38, 0x7f, 0x38, 0x38, 0x38, 0x7f, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0xc7, 0xee, 0x7e, 0xff, 0x38, 0xff, 0x38, 0x38, 0x38, 0x38, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x00, 0xf0, 0x70, 0x7f, 0x7f, 0xfc, 0xfe, 0x37, 0x33, 0x3f, 0x1f, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x0f, 0x1f, 0x1c, 0x7f, 0x3f, 0x1c, 0x1c, 0x1c, 0x1c, 0x1c, 0x1c, 0x1c, 0x1c, 0x38, 0x00},
    {0x00, 0x06, 0x0e, 0x1c, 0x00, 0x3e, 0x77, 0x03, 0x3f, 0x73, 0x67, 0x77, 0x3f, 0x00, 0x00, 0x00},
    {0x00, 0x06, 0x0e, 0x1c, 0x00, 0x7c, 0x1c, 0x1c, 0x1c, 0x1c, 0x1c, 0x1c, 0x7f, 0x00, 0x00, 0x00},
    {0x00, 0x06, 0x0e, 0x1c, 0x00, 0x3e, 0x77, 0x73, 0x73, 0x73, 0x73, 0x77, 0x3e, 0x00, 0x00, 0x00},
    {0x00, 0x06, 0x0e, 0x1c, 0x00, 0x73, 0x73, 0x73, 0x73, 0x73, 0x73, 0x77, 0x3f, 0x00, 0x00, 0x00},
    {0x00, 0x3f, 0x3e, 0x00, 0x7f, 0x7f, 0x73, 0x73, 0x73, 0x73, 0x73, 0x73, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x3f, 0x3e, 0x00, 0x00, 0x73, 0x7b, 0x7b, 0x7b, 0x7f, 0x7f, 0x7f, 0x7f, 0x77, 0x77, 0x00},
    {0x00, 0x3e, 0x07, 0x3f, 0x37, 0x37, 0x3f, 0x00, 0x3f, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x3e, 0x3f, 0x77, 0x77, 0x3f, 0x3e, 0x00, 0x3f, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x1c, 0x1c, 0x00, 0x1c, 0x1c, 0x1c, 0x38, 0x70, 0x70, 0x77, 0x3e, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0xff, 0xff, 0xe0, 0x60, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0xff, 0x03, 0x03, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0xf0, 0x30, 0x30, 0x30, 0x30, 0xff, 0x7f, 0xff, 0x03, 0x03, 0x06, 0x0c, 0x1f, 0x00, 0x00},
    {0x00, 0xf0, 0x30, 0x30, 0x30, 0x30, 0xff, 0x7f, 0xf7, 0x0f, 0x0f, 0x1f, 0x1f, 0x07, 0x00, 0x00},
    {0x00, 0x1c, 0x1c, 0x00, 0x00, 0x1c, 0x1c, 0x1c, 0x1c, 0x1c, 0x1c, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x1b, 0x3f, 0x7e, 0x7e, 0x3f, 0x1b, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x6c, 0x7f, 0x3f, 0x3f, 0x7f, 0x6c, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0xce, 0xcc, 0x33, 0x33, 0xcc, 0xcc, 0x33, 0x33, 0xcc, 0xce, 0x33, 0x33, 0xc0, 0xce, 0xc0},
    {0x00, 0xfe, 0xff, 0xff, 0xff, 0xfe, 0xff, 0xff, 0xfe, 0xff, 0xff, 0xfe, 0xff, 0xff, 0xfe, 0xff},
    {0x00, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff},
    {0x00, 0x00, 0x1c, 0x1c, 0x1c, 0x1c, 0x1c, 0x1c, 0x1c, 0x1c, 0x1c, 0x1c, 0x1c, 0x1c, 0x1c, 0x1c},
    {0x00, 0x00, 0x1c, 0x1c, 0x1c, 0x1c, 0x1c, 0x1c, 0x1c, 0xfc, 0xfc, 0x1c, 0x1c, 0x1c, 0x1c, 0x1c},
    {0x00, 0x00, 0x1c, 0x1c, 0x1c, 0x1c, 0x1c, 0x1c, 0xfc, 0xfc, 0x1c, 0xfc, 0x1c, 0x1c, 0x1c, 0x1c},
    {0x00, 0x00, 0x3e, 0x3e, 0x3e, 0x3e, 0x3e, 0x3e, 0x3e, 0xfe, 0xfe, 0x3e, 0x3e, 0x3e, 0x3e, 0x3e},
    {0x00, 0xfe, 0xfe, 0x3e, 0x3e, 0x3e, 0x3e, 0x3e, 0x3e, 0x3e, 0x1e, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0xfc, 0xfc, 0x1c, 0xfc, 0x1c, 0x1c, 0x1c, 0x1c, 0x1c, 0x1c, 0x0c, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x00, 0x3e, 0x3e, 0x3e, 0x3e, 0x3e, 0x3e, 0xfe, 0xfe, 0x06, 0xfe, 0x3e, 0x3e, 0x3e, 0x3e},
    {0x00, 0x00, 0x3e, 0x3e, 0x3e, 0x3e, 0x3e, 0x3e, 0x3e, 0x3e, 0x3e, 0x3e, 0x3e, 0x3e, 0x3e, 0x3e},
    {0x00, 0xfe, 0xfe, 0x06, 0xfe, 0x3e, 0x3e, 0x3e, 0x3e, 0x3e, 0x3e, 0x1e, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x00, 0x3e, 0x3e, 0x3e, 0x3e, 0x3e, 0x3e, 0xfe, 0xfe, 0x0e, 0xfe, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x00, 0x3e, 0x3e, 0x3e, 0x3e, 0x3e, 0x3e, 0x3e, 0xfe, 0xfe, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x00, 0x1c, 0x1c, 0x1c, 0x1c, 0x1c, 0x1c, 0xfc, 0xfc, 0x1c, 0xfc, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0xfc, 0xfc, 0x1c, 0x1c, 0x1c, 0x1c, 0x1c, 0x1c, 0x1c, 0x0c, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x00, 0x38, 0x38, 0x38, 0x38, 0x38, 0x38, 0x38, 0x3f, 0x3f, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x00, 0x1c, 0x1c, 0x1c, 0x1c, 0x1c, 0x1c, 0x1c, 0xff, 0xff, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0xff, 0xff, 0x1c, 0x1c, 0x1c, 0x1c, 0x1c, 0x1c, 0x1c, 0x0c, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x00, 0x38, 0x38, 0x38, 0x38, 0x38, 0x38, 0x38, 0x3f, 0x3f, 0x38, 0x38, 0x38, 0x38, 0x38},
    {0x00, 0xff, 0xff, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x00, 0x1c, 0x1c, 0x1c, 0x1c, 0x1c, 0x1c, 0x1c, 0xff, 0xff, 0x1c, 0x1c, 0x1c, 0x1c, 0x1c},
    {0x00, 0x00, 0x38, 0x38, 0x38, 0x38, 0x38, 0x38, 0x3f, 0x3f, 0x38, 0x3f, 0x38, 0x38, 0x38, 0x38},
    {0x00, 0x00, 0x7c, 0x7c, 0x7c, 0x7c, 0x7c, 0x7c, 0x7c, 0x7f, 0x7f, 0x7c, 0x7c, 0x7c, 0x7c, 0x7c},
    {0x00, 0x00, 0x7c, 0x7c, 0x7c, 0x7c, 0x7c, 0x7c, 0x7f, 0x7f, 0x70, 0x7f, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x7f, 0x7f, 0x70, 0x7f, 0x7c, 0x7c, 0x7c, 0x7c, 0x7c, 0x7c, 0x3c, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x00, 0x3e, 0x3e, 0x3e, 0x3e, 0x3e, 0x3e, 0xff, 0xff, 0x00, 0xff, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0xff, 0xff, 0x00, 0xff, 0x3e, 0x3e, 0x3e, 0x3e, 0x3e, 0x3e, 0x1e, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x00, 0x7c, 0x7c, 0x7c, 0x7c, 0x7c, 0x7c, 0x7f, 0x7f, 0x70, 0x7f, 0x7c, 0x7c, 0x7c, 0x7c},
    {0x00, 0xff, 0xff, 0x00, 0xff, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x00, 0x3e, 0x3e, 0x3e, 0x3e, 0x3e, 0x3e, 0xff, 0xff, 0x00, 0xff, 0x3e, 0x3e, 0x3e, 0x3e},
    {0x00, 0x00, 0x1c, 0x1c, 0x1c, 0x1c, 0x1c, 0x1c, 0xff, 0xff, 0x00, 0xff, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x00, 0x3e, 0x3e, 0x3e, 0x3e, 0x3e, 0x3e, 0x3e, 0xff, 0xff, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0xff, 0xff, 0x00, 0xff, 0x1c, 0x1c, 0x1c, 0x1c, 0x1c, 0x1c, 0x0c, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0xff, 0xff, 0x3e, 0x3e, 0x3e, 0x3e, 0x3e, 0x3e, 0x3e, 0x1e, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x00, 0x7c, 0x7c, 0x7c, 0x7c, 0x7c, 0x7c, 0x7c, 0x7f, 0x7f, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x00, 0x38, 0x38, 0x38, 0x38, 0x38, 0x38, 0x3f, 0x3f, 0x38, 0x3f, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x1f, 0x3f, 0x38, 0x3f, 0x38, 0x38, 0x38, 0x38, 0x38, 0x38, 0x18, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x3f, 0x7f, 0x7c, 0x7c, 0x7c, 0x7c, 0x7c, 0x7c, 0x7c, 0x3c, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x00, 0x3e, 0x3e, 0x3e, 0x3e, 0x3e, 0x3e, 0x3e, 0xff, 0xff, 0x3e, 0x3e, 0x3e, 0x3e, 0x3e},
    {0x00, 0x00, 0x1c, 0x1c, 0x1c, 0x1c, 0x1c, 0x1c, 0xff, 0xff, 0x1c, 0xff, 0x1c, 0x1c, 0x1c, 0x1c},
    {0x00, 0x00, 0x1c, 0x1c, 0x1c, 0x1c, 0x1c, 0x1c, 0x1c, 0xfc, 0xfc, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x1f, 0x3f, 0x38, 0x38, 0x38, 0x38, 0x38, 0x38, 0x38, 0x18, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x00, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff},
    {0x00, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x00, 0xf8, 0xf8, 0xf8, 0xf8, 0xf8, 0xf8, 0xf8, 0xf8, 0xf8, 0xf8, 0xf8, 0xf8, 0xf8, 0xf8},
    {0x00, 0x00, 0x1f, 0x1f, 0x1f, 0x1f, 0x1f, 0x1f, 0x1f, 0x1f, 0x1f, 0x1f, 0x1f, 0x1f, 0x1f, 0x1f},
    {0x00, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x7f, 0xff, 0xce, 0xce, 0xce, 0xce, 0xfe, 0xff, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x3e, 0x77, 0x77, 0x7e, 0x7c, 0x7c, 0x7f, 0x77, 0x73, 0x73, 0x7f, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x7f, 0x70, 0x70, 0x70, 0x70, 0x70, 0x70, 0x70, 0x70, 0x70, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0xff, 0xff, 0xee, 0xee, 0xee, 0xee, 0xee, 0xe7, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x7f, 0x70, 0x38, 0x38, 0x1c, 0x1c, 0x38, 0x38, 0x70, 0x7f, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x3f, 0x77, 0x77, 0x73, 0x73, 0x73, 0x77, 0x3e, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0xe6, 0xe6, 0xe6, 0xe6, 0xe6, 0xe6, 0xef, 0xff, 0xe0, 0xe0, 0xe0, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x7f, 0x1c, 0x1c, 0x1c, 0x1c, 0x1c, 0x0c, 0x0f, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x3e, 0x1c, 0x3f, 0x7f, 0x7f, 0x7f, 0x7f, 0x3f, 0x1c, 0x3e, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x3e, 0x77, 0x73, 0x73, 0x7f, 0x73, 0x73, 0x73, 0x77, 0x3e, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x3e, 0x77, 0x73, 0xe3, 0xe3, 0xe3, 0x63, 0x73, 0x37, 0xff, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x3e, 0x7f, 0x70, 0x3e, 0x7f, 0x73, 0x73, 0x73, 0x73, 0x77, 0x3f, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0xff, 0xff, 0x3b, 0xff, 0xff, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x3f, 0x7f, 0xff, 0xff, 0xff, 0xff, 0x7f, 0x3f, 0x1c, 0x1c, 0x1c, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x3f, 0x70, 0x70, 0x3e, 0x70, 0x70, 0x73, 0x3f, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x00, 0x3f, 0x77, 0x73, 0x73, 0x73, 0x73, 0x73, 0x73, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x7f, 0xff, 0x00, 0xff, 0x00, 0x7f, 0xff, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x1c, 0x1c, 0xff, 0x1c, 0x1c, 0x00, 0x00, 0xff, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0xf0, 0x7e, 0x0f, 0x0f, 0x7e, 0xf0, 0xff, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x03, 0x1f, 0xfc, 0xfc, 0x1f, 0x03, 0xff, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x07, 0x0f, 0x0c, 0x0c, 0x1c, 0x1c, 0x1c, 0x1c, 0x1c, 0x1c, 0x1c, 0x1c, 0x1c, 0x1c, 0x1c},
    {0x00, 0x00, 0x1c, 0x1c, 0x1c, 0x1c, 0x1c, 0x1c, 0x1c, 0x1c, 0x1c, 0x1c, 0x1c, 0x1c, 0x1c, 0x1c},
    {0x00, 0x1c, 0x1c, 0x00, 0xff, 0x00, 0x1c, 0x1c, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x7d, 0xef, 0x7d, 0xef, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x1e, 0x37, 0x37, 0x3e, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x1e, 0x3e, 0x3e, 0x1e, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x1c, 0x1c, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x03, 0x07, 0x07, 0x06, 0x0e, 0xee, 0xec, 0x6c, 0x7c, 0x78, 0x38, 0x38, 0x00, 0x00, 0x00},
    {0x00, 0x3e, 0x3e, 0x36, 0x36, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x3e, 0x06, 0x0e, 0x1c, 0x38, 0x3e, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
};

/* Scanlines per displayed line: (max scanline CRTC 09h bits 0-4, +1),
 * doubled again when the double-scan bit (09h bit 7) is set.
 * Mode 13h defaults (09h=41h) and the 320x240 X-mode tweak use
 * max-scanline 1 (each line shown twice: 400 resp. 480 scanlines);
 * AIR's title screen instead writes 09h=C0h (max-scanline 0 +
 * double-scan, boot-traced 2026-12-12), which renders identically
 * to 320x200 -- so at least the title is 200 lines, not 240, and
 * whether gameplay switches to a 240-line tweak is still open. */
static int crtc_scanline_divisor(void)
{
    return ((crtc_regs[0x09] & 0x1F) + 1) * ((crtc_regs[0x09] & 0x80) ? 2 : 1);
}

/* Displayed graphics height in lines, derived from the CRTC vertical
 * display end (12h, plus overflow 07h bit 1 = bit 8 and bit 6 = bit 9)
 * divided by the scanline divisor: Mode 13h defaults give
 * (0x18F+1)/2 = 200, AIR's title tweak (09h=C0h, rest unchanged)
 * also gives 200, and the usual 320x240 X-mode tweak (12h=DFh,
 * 07h=3Eh, 09h=41h) would give (0x1DF+1)/2 = 240.  PAL_HEIGHT=N forces a
 * height (boot debugging before the game's CRTC writes are known).
 * Before the game programs the CRTC at all (12h still 0) the AIR
 * default is 240.  Clamped to 400 so the 640x400 frame buffers in
 * machine_write_screenshot/machine_sdl_frame always hold the frame. */
static int crtc_display_height(void)
{
    static int forced = -1;
    if (forced < 0) {
        const char *setting = getenv("PAL_HEIGHT");
        forced = setting ? atoi(setting) : 0;
        if (forced) rt_log("display: PAL_HEIGHT=%d forces render height", forced);
    }
    if (forced > 0) return forced > 400 ? 400 : forced;
    if (crtc_regs[0x12] == 0 && crtc_regs[0x07] == 0) return 240;
    int vde = crtc_regs[0x12] | ((crtc_regs[0x07] & 0x02) << 7) |
              ((crtc_regs[0x07] & 0x40) << 3);
    int height = (vde + 1) / crtc_scanline_divisor();
    if (height < 1) height = 240;
    if (height > 400) height = 400;
    return height;
}

/* Line-compare scanline (split screen): CRTC 18h plus overflow 07h
 * bit 4 as bit 8 and max-scanline 09h bit 6 as bit 9. */
static int crtc_line_compare(void)
{
    return crtc_regs[0x18] | ((crtc_regs[0x07] & 0x10) << 4) |
           ((crtc_regs[0x09] & 0x40) << 3);
}

/* Boot-trace evidence for the assessment's open questions (pel pan /
 * split screen / final height): log the display state whenever it
 * changes, checked once per frame from machine_poll_events so headless
 * runs record it too, not only SDL/screenshot runs. */
static void log_display_state(void)
{
    static int last_height = -1, last_pan = -1, last_preset = -1, last_split = -1;
    int height = crtc_display_height();
    int pan = attr_regs[0x13] & 0x0F;
    int preset = crtc_regs[0x08] & 0x1F;
    int split = crtc_line_compare();
    if (height == last_height && pan == last_pan && preset == last_preset &&
        split == last_split)
        return;
    /* The first frame is the BIOS text-mode state; only report once
     * graphics are actually being drawn, or on later changes. */
    if (last_height < 0 && !graphics_active) return;
    last_height = height;
    last_pan = pan;
    last_preset = preset;
    last_split = split;
    rt_log("display: height %d pel-pan %d preset-row-scan %d line-compare %d "
           "(split line %d) start %04xh pitch %u chain4 %d "
           "crtc06=%02x 07=%02x 09=%02x 12=%02x 18=%02x frame %llu",
           height, pan, preset, split, split / crtc_scanline_divisor(),
           (crtc_regs[0x0C] << 8) | crtc_regs[0x0D],
           crtc_regs[0x13] ? (unsigned)crtc_regs[0x13] * 2 : 80u,
           vga_chain4(), crtc_regs[0x06], crtc_regs[0x07], crtc_regs[0x09],
           crtc_regs[0x12], crtc_regs[0x18],
           (unsigned long long)frame_count);
}

static void render_rgb(uint8_t *rgb, int *width, int *height, const uint8_t *mem)
{
    if (text_mode && !graphics_active) {
        *width = 640;
        *height = 400;
        /* 80x25 text mode with embedded CP437 8x16 font (SETUP screens). */
        for (int row = 0; row < 25; row++) {
            for (int col = 0; col < 80; col++) {
                uint8_t ch = mem[0xB8000 + (row * 80 + col) * 2];
                uint8_t attr = mem[0xB8000 + (row * 80 + col) * 2 + 1];
                const uint8_t *fg = text_palette[attr & 0x0F];
                const uint8_t *bg = text_palette[(attr >> 4) & 0x07];
                for (int y = 0; y < 16; y++) {
                    for (int x = 0; x < 8; x++) {
                        int on = (text_font_8x16[ch][y] >> (7 - x)) & 1;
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
    uint32_t start = ((uint32_t)crtc_regs[0x0C] << 8) | crtc_regs[0x0D];
    uint32_t pitch = crtc_regs[0x13] ? (uint32_t)crtc_regs[0x13] * 2 : 80;
    /* 256-colour (GC5 bit6, mode 13h/X-mode): pitch*4 pixels.
     * 16-colour bitplane (mode 10h SHOP menu, 640x350): pitch*8
     * pixels, index bits across the four planes.  Rendering the
     * SHOP menu through the 256-colour path (plus zeroed CRTC
     * line-compare, see set_video_mode) was Chang's black menu. */
    *width = (int)pitch * ((gc_regs[5] & 0x40) ? 4 : 8);
    if (*width < 320) *width = 320;
    if (*width > 640) *width = 640;
    *height = crtc_display_height();
    /* Horizontal pel panning (attribute controller 13h bits 0-3): in
     * unchained X-mode one pel-pan step is one pixel (0-3, then the
     * game advances the start address by one byte = 4 pixels for
     * smooth scrolling); in chain-4 Mode 13h the dot clock is halved
     * and the register counts half-pixels (0,2,4,6).  Which values
     * AIR actually writes is a boot-trace unknown (logged by
     * log_display_state); if the picture is shifted by half the pan,
     * this is the first place to look. */
    int pan = attr_regs[0x13] & 0x0F;
    if (vga_chain4()) pan /= 2;
    /* Preset row scan (CRTC 08h bits 0-4) shifts the first character
     * row up by that many scanlines; with max-scanline doubling one
     * displayed line is (maxscan+1) scanlines, so only the whole-line
     * part is representable in this frame (a 1-scanline preset in
     * 240-line mode is a half-line shift and is dropped). */
    int preset_lines = (crtc_regs[0x08] & 0x1F) / crtc_scanline_divisor();
    /* Line compare (CRTC 18h + overflow 07h bit 4 + max-scanline 09h
     * bit 6): below that scanline the display restarts at address 0
     * with pan/preset reset (split-screen status bar).  The BIOS
     * Mode 13h defaults installed by set_video_mode put it at 1023,
     * i.e. no split, until the game programs it. */
    int split_line = crtc_line_compare() / crtc_scanline_divisor();
    for (int y = 0; y < *height; y++) {
        uint32_t row_start;
        int row_pan;
        if (y >= split_line) {
            row_start = (uint32_t)(y - split_line) * pitch;
            row_pan = 0;
        } else {
            row_start = start + (uint32_t)(y + preset_lines) * pitch;
            row_pan = pan;
        }
        for (int x = 0; x < *width; x++) {
            int source_x = x + row_pan;
            uint8_t index;
            if (gc_regs[5] & 0x40) {
                uint32_t address = (row_start + (uint32_t)(source_x >> 2)) & 0xFFFF;
                index = vga_planes[source_x & 3][address] & pel_mask;
            } else {
                uint32_t address = (row_start + (uint32_t)(source_x >> 3)) & 0xFFFF;
                int bit = 7 - (source_x & 7);
                index = 0;
                for (int plane = 0; plane < 4; plane++)
                    if ((vga_planes[plane][address] >> bit) & 1)
                        index |= (uint8_t)(1 << plane);
                index = attr_regs[index & 0x0F] & pel_mask;
            }
            uint8_t *pixel = rgb + (y * *width + x) * 3;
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
    if (getenv("PAL_DUMP_VRAM")) {
        char dump_path[1024];
        snprintf(dump_path, sizeof(dump_path), "%s.vram", path);
        FILE *dump = fopen(dump_path, "wb");
        if (dump) { fwrite(vga_planes, 1, sizeof(vga_planes), dump); fwrite(dac, 1, sizeof(dac), dump); fclose(dump); }
        snprintf(dump_path, sizeof(dump_path), "%s.mem", path);
        dump = fopen(dump_path, "wb");
        if (dump) { fwrite(machine_cpu_memory, 1, 0x110000, dump); fclose(dump); }
    }
    if (getenv("PAL_DUMP_VRAM"))
        rt_log("regs seq2=%02x seq4=%02x gc0=%02x gc1=%02x gc3=%02x gc4=%02x gc5=%02x gc8=%02x attr10=%02x attr12=%02x pel=%02x",
               seq_regs[2], seq_regs[4], gc_regs[0], gc_regs[1], gc_regs[3], gc_regs[4], gc_regs[5], gc_regs[8], attr_regs[0x10], attr_regs[0x12], pel_mask);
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

#ifdef PAL_SDL
static SDL_Window *sdl_window;
static SDL_JoystickID sdl_pad_primary; /* first opened pad only:
    other boards (flight sticks etc.) must not drive the game
    or its cheat triggers */
static SDL_Renderer *sdl_renderer;
static SDL_Texture *sdl_texture;
static int sdl_texture_width, sdl_texture_height; /* filtered (2x) size */
static int sdl_filter_mode = FILTER_NONE;
static uint64_t sdl_overlay_until_ms; /* SDL_GetTicks() deadline, 0 = hidden */
static char sdl_overlay_text[64];     /* filter name or God mode on/off */
static int sdl_cursor_applied = -1; /* last mouse_cursor_visible pushed to SDL */

/* PAL_FILTER picks the initial filter: a mode number 0-5 or a name
 * (original/none, xbrz, hqx/hq2x, super eagle/supereagle/eagle, crt,
 * scalefx; case-insensitive).  Returns 1 when a valid value was given. */
static int sdl_filter_from_env(void)
{
    const char *setting = getenv("PAL_FILTER");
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
    rt_log("PAL_FILTER=%s not recognised (want 0-5 or original/xbrz/hqx/super eagle/crt/scalefx); "
           "using Original",
           setting);
    return 0;
}

/* Transient top-left message (filter name, God mode on/off). */
static void sdl_overlay_show(const char *text)
{
    snprintf(sdl_overlay_text, sizeof(sdl_overlay_text), "%s", text);
    sdl_overlay_until_ms = SDL_GetTicks() + 2000;
}

static void sdl_filter_announce(void)
{
    char title[128];
    snprintf(title, sizeof(title), "仙劍奇俠傳 (RetroDOS) - %s", filter_name(sdl_filter_mode));
    if (sdl_window) SDL_SetWindowTitle(sdl_window, title);
    if (sdl_texture) {
        SDL_SetTextureScaleMode(sdl_texture,
                                sdl_filter_mode == FILTER_NONE ? SDL_SCALEMODE_NEAREST : SDL_SCALEMODE_LINEAR);
    }
    sdl_overlay_show(filter_name(sdl_filter_mode));
    rt_log("filter: %s (F10 cycles)", filter_name(sdl_filter_mode));
}

/* Message overlay, top-left in 320x240 logical coordinates, drawn
 * with the SDL debug font (8x8) over a dark box, as in tmix-bin. */
static void sdl_draw_overlay(void)
{
    if (!sdl_overlay_until_ms || SDL_GetTicks() >= sdl_overlay_until_ms) return;
    const char *name = sdl_overlay_text;
    SDL_FRect box = {8.0f, 8.0f, (float)strlen(name) * 16.0f + 16.0f, 24.0f};
    SDL_SetRenderDrawBlendMode(sdl_renderer, SDL_BLENDMODE_BLEND);
    SDL_SetRenderDrawColor(sdl_renderer, 0, 0, 0, 200);
    SDL_RenderFillRect(sdl_renderer, &box);
    SDL_SetRenderDrawColor(sdl_renderer, 255, 255, 160, 255);
    SDL_SetRenderScale(sdl_renderer, 2.0f, 2.0f);
    SDL_RenderDebugText(sdl_renderer, 8.0f, 6.0f, name);
    SDL_SetRenderScale(sdl_renderer, 1.0f, 1.0f);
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
    /* Numpad (built-in secret sequences need it; laptops use
     * CAPS/F8 synthesis instead): guest scancodes without E0. */
    case SDL_SCANCODE_KP_7: return 0x47;
    case SDL_SCANCODE_KP_8: return 0x48;
    case SDL_SCANCODE_KP_9: return 0x49;
    case SDL_SCANCODE_KP_MINUS: return 0x4A;
    case SDL_SCANCODE_KP_4: return 0x4B;
    case SDL_SCANCODE_KP_5: return 0x4C;
    case SDL_SCANCODE_KP_6: return 0x4D;
    case SDL_SCANCODE_KP_PLUS: return 0x4E;
    case SDL_SCANCODE_KP_1: return 0x4F;
    case SDL_SCANCODE_KP_2: return 0x50;
    case SDL_SCANCODE_KP_3: return 0x51;
    case SDL_SCANCODE_KP_0: return 0x52;
    case SDL_SCANCODE_KP_PERIOD: return 0x53;
    case SDL_SCANCODE_KP_MULTIPLY: return 0x37;
    case SDL_SCANCODE_KP_ENTER: return 0x1C;
    default: return 0;
    }
}

/* RetroDOS F2 mouse switch (2026-12-13, Chang: all games
 * mouse OFF by default, F2 to enable): RETRODOS_MOUSE=0
 * disables all SDL mouse control (motion/buttons/wheel, both
 * INT 33h position and JOYMOUSE-style key emulation).  Unset
 * or any other value keeps previous behaviour (direct engine
 * launch without RetroDOS). */
static int retrodos_mouse_enabled(void)
{
    static int enabled = -1;
    if (enabled < 0) {
        const char *setting = getenv("RETRODOS_MOUSE");
        enabled = !(setting && strcmp(setting, "0") == 0);
        if (!enabled)
            rt_log("mouse: disabled by RetroDOS F2 setting (RETRODOS_MOUSE=0)");
    }
    return enabled;
}

int machine_sdl_frame(void){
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
         * presentation letterboxes to 4:3 at any window size.  The
         * 320x240 X-mode frame fills it exactly (square pixels); a
         * 320x200 frame or the 640x400 text frame is stretched
         * vertically to 4:3 as on a period CRT. */
        sdl_window = SDL_CreateWindow("仙劍奇俠傳 (RetroDOS)", 960, 720, SDL_WINDOW_RESIZABLE);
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
        /* PAL frame is 640x350 mode 10h; logical presentation matches
         * it 1:1 so SDL mouse coordinates are INT 33h virtual coords
         * directly.  The old 320x240 logical (AIR fork) squeezed the
         * frame and mouse mapping through 320-wide guest coords, and
         * Chang reported the right fifth of the screen unclickable
         * (2026-12-13). */
        SDL_SetRenderLogicalPresentation(sdl_renderer, 320, 240, SDL_LOGICAL_PRESENTATION_LETTERBOX);
        if (sdl_filter_from_env()) sdl_filter_announce();
        /* If Caps Lock is already toggled on, SDL may deliver a
         * synthetic CAPS keydown on window focus; latch it as
         * already-held so that alone cannot toggle god mode.
         * A real press after a key-up still toggles. */
        if (SDL_GetModState() & SDL_KMOD_CAPS)
            cheat_key_held[0] = 1;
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
            /* Host cheat keys (CAPS/F8) fire on a real press only:
             * typematic repeat must not re-toggle god mode. */
            if (code && !((code == 0x3A || code == 0x42) &&
                          event.type == SDL_EVENT_KEY_DOWN &&
                          event.key.repeat))
                machine_key_scancode(code, event.type == SDL_EVENT_KEY_DOWN);
        }
        if (event.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN ||
            event.type == SDL_EVENT_GAMEPAD_BUTTON_UP) {
            if (!sdl_pad_primary) sdl_pad_primary = event.gbutton.which;
            if (event.gbutton.which == sdl_pad_primary)
                pad_button_event(event.gbutton.button,
                                 event.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN, "SDL");
        } else if (event.type == SDL_EVENT_GAMEPAD_AXIS_MOTION) {
            if (!sdl_pad_primary) sdl_pad_primary = event.gaxis.which;
            if (event.gaxis.which == sdl_pad_primary)
                pad_axis_event(event.gaxis.axis, event.gaxis.value, "SDL");
        } else if (event.type == SDL_EVENT_GAMEPAD_ADDED) {
            SDL_Gamepad *gamepad = SDL_OpenGamepad(event.gdevice.which);
            rt_log("pad: connected %s",
                   gamepad ? SDL_GetGamepadName(gamepad) : SDL_GetError());
            if (!sdl_pad_primary) {
                sdl_pad_primary = event.gdevice.which;
                /* Fresh device: triggers must rest-calibrate before
                 * they can fire (startup axis values are not pulls). */
                pad_trigger_armed[0] = pad_trigger_armed[1] = 0;
                pad_trigger_resting[0] = pad_trigger_resting[1] = 0;
                pad_trigger_held[0] = pad_trigger_held[1] = 0;
            }
        } else if (event.type == SDL_EVENT_GAMEPAD_REMOVED) {
            SDL_Gamepad *gamepad = SDL_GetGamepadFromID(event.gdevice.which);
            if (gamepad) SDL_CloseGamepad(gamepad);
            if (event.gdevice.which == sdl_pad_primary) {
                sdl_pad_primary = 0;
                pad_release_all("SDL removed");
            }
        }
        if (retrodos_mouse_enabled() &&
            (event.type == SDL_EVENT_MOUSE_MOTION ||
             event.type == SDL_EVENT_MOUSE_BUTTON_DOWN ||
             event.type == SDL_EVENT_MOUSE_BUTTON_UP ||
             event.type == SDL_EVENT_MOUSE_WHEEL)) {
            /* Window -> 640x350 logical (letterboxed) = INT 33h
             * virtual coordinates directly (game sets range
             * 0..639 x 0..349).  No JOYMOUSE arrow/key emulation:
             * PAL is mouse game, extra arrow taps and
             * Space/Esc button keys only fight the real cursor. */
            float wx = event.type == SDL_EVENT_MOUSE_MOTION ? event.motion.x
                     : event.type == SDL_EVENT_MOUSE_WHEEL ? event.wheel.mouse_x
                                                           : event.button.x;
            float wy = event.type == SDL_EVENT_MOUSE_MOTION ? event.motion.y
                     : event.type == SDL_EVENT_MOUSE_WHEEL ? event.wheel.mouse_y
                                                           : event.button.y;
            float lx = 0, ly = 0;
            SDL_RenderCoordinatesFromWindow(sdl_renderer, wx, wy, &lx, &ly);
            mouse_move_guest((int)lx, (int)(ly * 200 / 240), 0);
            if (event.type == SDL_EVENT_MOUSE_BUTTON_DOWN ||
                event.type == SDL_EVENT_MOUSE_BUTTON_UP) {
                int button = event.button.button == SDL_BUTTON_LEFT ? 0
                           : event.button.button == SDL_BUTTON_RIGHT ? 1
                           : event.button.button == SDL_BUTTON_MIDDLE ? 2 : -1;
                if (button >= 0)
                    mouse_button_event(button, event.type == SDL_EVENT_MOUSE_BUTTON_DOWN,
                                       0, "SDL");
            } else if (event.type == SDL_EVENT_MOUSE_WHEEL) {
                float wy_amount = event.wheel.y;
                float wx_amount = event.wheel.x;
                if (event.wheel.direction == SDL_MOUSEWHEEL_FLIPPED) {
                    wy_amount = -wy_amount;
                    wx_amount = -wx_amount;
                }
                if (wy_amount > 0) mouse_wheel_event(1, "SDL");
                else if (wy_amount < 0) mouse_wheel_event(-1, "SDL");
                else if (wx_amount > 0) mouse_key_tap(0x4D);
                else if (wx_amount < 0) mouse_key_tap(0x4B);
            }
        }
    }
    if (cheat_overlay_god >= 0) { /* CAPS/RT god toggle (or PAL_GOD=1) */
        sdl_overlay_show(cheat_overlay_text);
        cheat_overlay_god = -1;
    }
    if (pad_filter_cycle_pending) { /* RB = host F10 filter cycle */
        pad_filter_cycle_pending = 0;
        sdl_filter_mode = filter_cycle(sdl_filter_mode);
        sdl_filter_announce();
    }
    if (sdl_cursor_applied != mouse_cursor_visible) {
        sdl_cursor_applied = mouse_cursor_visible;
        if (mouse_cursor_visible) SDL_ShowCursor();
        else SDL_HideCursor();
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
    sdl_draw_overlay();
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

/* ---- cheats: PAL money located; HP/MP/level not yet ----
 * Evidence (2026-12-13, headless): loading Chang's 1.RPG shows
 * money 500 on the menu screenshot (work/status7200.png), and the
 * only dword 500 in the DS region of the matching memory dump is
 * at DS:0E08h (DS = load_seg + 2F2Dh; load 0810h, DS 373Dh).
 * The same value is at save-file offset 40 in 1.RPG (dword cash
 * 500), 0 in 0.RPG, and a new game menu shows money 0
 * (work/m17200.png), consistent with the public save-layout
 * concept (header ... dwCash at +40).  Before writing, the DS
 * signature string "SETUP.DAT" at DS:0EA8h must match, so a
 * different load layout writes nothing.
 *
 * F8 / LT: one-shot money = 999999 (pending until the signature
 * is present, e.g. pressed during the title fade).  CAPS / RT
 * god mode is NOT located yet: HP/MP/level live in the player
 * role structure (save offset 128+, copied to a heap buffer;
 * the menu showed HP 150/150 MP 100/100 for 1.RPG but no
 * matching 150/100 word pair exists in conventional memory, so
 * the live fields are computed and/or XMS-resident and were not
 * pinned down).  CAPS/RT therefore remain an honest no-op with
 * overlay text saying so; do not claim invincibility. */
#define PAL_DS_DELTA 0x2F2D
#define PAL_CASH_OFF 0x0E08
#define PAL_CASH_MAX 999999u

static int pal_ds_valid(Cpu *c, uint16_t *ds_out)
{
    uint16_t ds = (uint16_t)(c->load_seg + PAL_DS_DELTA);
    static const char sig[] = "SETUP.DAT";
    for (int i = 0; sig[i]; i++)
        if (rd8(c, ds, (uint16_t)(0x0EA8 + i)) != (uint8_t)sig[i])
            return 0;
    *ds_out = ds;
    return 1;
}

static void cheat_apply(Cpu *c)
{
    static int env_checked;
    if (!env_checked) {
        env_checked = 1;
        const char *god = getenv("PAL_GOD");
        if (god && god[0] == '1') {
            cheat_god = 1;
            cheat_overlay_god = 1;
            cheat_overlay_text = "HP/MP cheat not located yet";
            rt_log("cheat: PAL_GOD=1 but HP/MP god mode not located yet (no-op)");
        }
    }
    if (!cheat_max_pending) return;
    uint16_t ds;
    if (!pal_ds_valid(c, &ds)) {
        if (cheat_max_deferred_logged != 1) {
            cheat_max_deferred_logged = 1;
            rt_log("cheat: F8/LT money pending (PAL DS signature not present yet)");
        }
        return;
    }
    uint32_t cash = (uint32_t)rd16(c, ds, PAL_CASH_OFF) |
                    ((uint32_t)rd16(c, ds, PAL_CASH_OFF + 2) << 16);
    if (cash > 100000000u) {
        rt_log("cheat: F8/LT money sanity gate: cash %u implausible, not writing", cash);
        cheat_max_pending = 0;
        return;
    }
    wr16(c, ds, PAL_CASH_OFF, (uint16_t)PAL_CASH_MAX);
    wr16(c, ds, PAL_CASH_OFF + 2, (uint16_t)(PAL_CASH_MAX >> 16));
    cheat_max_pending = 0;
    cheat_max_deferred_logged = 0;
    rt_log("cheat: F8/LT money %u -> %u (DS %04xh:%04xh frame %llu)",
           cash, PAL_CASH_MAX, ds, PAL_CASH_OFF,
           (unsigned long long)frame_count);
}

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
    if (!secret_bypass && (code == 0x3A || code == 0x42)) {
        /* Host cheat keys (CAPS LOCK god toggle, F8 one-shot
         * resources): intercepted like F10, never sent to the guest.
         * Pad RT/LT reuse these scancodes, so there is one path. */
        int cheat_which = code == 0x42;
        if (!down) {
            cheat_key_held[cheat_which] = 0;
        } else if (cheat_key_held[cheat_which]) {
            /* Repeat / synthetic keydown with no key-up:
             * not a new press, do not re-toggle. */
        } else if (code == 0x3A) {
            cheat_key_held[cheat_which] = 1;
            cheat_god = !cheat_god;
            cheat_overlay_god = cheat_god;
            cheat_overlay_text = "HP/MP cheat not located yet";
            rt_log("cheat: CAPS/RT placeholder, HP/MP god mode not located yet");
        } else {
            cheat_key_held[cheat_which] = 1;
            cheat_max_pending = 1;
            cheat_overlay_god = 1;
            cheat_overlay_text = "Money max (F8)";
            rt_log("cheat: F8/LT money max requested");
        }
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
        /* BIOS Mode 13h CRTC defaults, so crtc_display_height derives
         * 200 and line-compare sits at 1023 (no split) until the game
         * tweaks the registers into 320x240 X-mode (typically 06h,
         * 07h, 09h, 10h, 11h, 12h, 15h, 16h).  PEVIL only set the pitch
         * and start address because its height was hard-coded. */
        static const uint8_t mode13_crtc[0x19] = {
            0x5F, 0x4F, 0x50, 0x82, 0x54, 0x80, 0xBF, 0x1F, /* 00-07 */
            0x00, 0x41, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, /* 08-0F */
            0x9C, 0x0E, 0x8F, 0x28, 0x40, 0x96, 0xB9, 0xA3, /* 10-17 */
            0xFF,                                           /* 18 */
        };
        memcpy(crtc_regs, mode13_crtc, sizeof(mode13_crtc));
        attr_regs[0x13] = 0; /* pel pan off */
    }
    if (video_mode == 0x10 || video_mode == 0x12) {
        /* SHOP menu: BIOS mode 10h (640x350 16-colour planar).
         * The game relies on BIOS defaults and only sets the
         * start address (8000h); without defaults CRTC line-
         * compare stayed 0, so render restarted every row at
         * address 0 and the menu was black (Chang 2026-12-13).
         * Install the standard register set (mode 12h variant:
         * vertical display end DFh -> 479). */
        seq_regs[1] = 0x00;
        seq_regs[2] = 0x0F;
        seq_regs[4] = 0x06; /* unchained, odd/even disabled */
        gc_regs[0] = 0x00;
        gc_regs[1] = 0x00;
        gc_regs[3] = 0x00;
        gc_regs[4] = 0x00;
        gc_regs[5] = 0x00; /* 16-colour, write/read mode 0 */
        gc_regs[6] = 0x05; /* A000h 64K */
        gc_regs[7] = 0x0F;
        gc_regs[8] = 0xFF;
        for (int i = 0; i < 16; i++) attr_regs[i] = (uint8_t)i;
        attr_regs[0x10] = 0x01; /* graphics, colour */
        attr_regs[0x11] = 0x00;
        attr_regs[0x12] = 0x0F;
        attr_regs[0x13] = 0;
        attr_regs[0x14] = 0x00;
        static const uint8_t mode10_crtc[0x19] = {
            0x5F, 0x4F, 0x50, 0x82, 0x54, 0x80, 0x0B, 0x3E, /* 00-07 */
            0x00, 0x40, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, /* 08-0F */
            0xEA, 0x8C, 0x5D, 0x28, 0x00, 0xE7, 0x04, 0xE3, /* 10-17 */
            0xFF,                                           /* 18 */
        };
        memcpy(crtc_regs, mode10_crtc, sizeof(mode10_crtc));
        if (video_mode == 0x12) crtc_regs[0x12] = 0xDF;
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
            } else if (c->ax.b.l == 0x17) { /* read DAC block to ES:DX */
                uint16_t segment = c->es, offset = c->dx.x;
                for (int i = 0; i < c->cx.x && c->bx.x + i < 256; i++) {
                    for (int component = 0; component < 3; component++) {
                        wr8(c, segment, offset++, dac[c->bx.x + i][component]);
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
        case 0x1B: /* VGA functionality/state info -> ES:DI buffer */
            c->ax.b.l = 0x1B;
            for (int i = 0; i < 64; i++) wr8(c, c->es, (uint16_t)(c->di + i), 0);
            wr8(c, c->es, c->di, (uint8_t)video_mode);
            wr16(c, c->es, (uint16_t)(c->di + 1), text_mode ? 80 : 40);
            wr8(c, c->es, (uint16_t)(c->di + 0x22), 25);
            return 1;
        case 0x1A:
            c->bx.x = 0x0008; /* VGA colour */
            c->ax.b.l = 0x1A;
            return 1;
        default:
            break;
        }
        break;
    case 0x11: /* equipment */
        c->ax.x = 0x0023; /* + math coprocessor (Borland FP patching, PAL) */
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
                c->icount += frame_period_icounts(c);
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
    case 0x33: /* mouse driver (see mouse section above) */
        return mouse_int33(c);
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

/* Scripted keys: PAL_KEYS="120:space,240:enter,300:z:down,360:z:up" */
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
    const char *spec = getenv("PAL_KEYS");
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


/* Scripted mouse: PAL_MOUSE="20500:right:down,20510:right:up,
 * 22000:left:click,23500:wheel:down,24000:move:160:100"
 * Buttons left/right/middle with down/up/click (click = down plus
 * up 10 frames later; the minimum-hold logic still applies),
 * wheel up/down, move to 320x200 guest coordinates. */
typedef enum { MOUSE_EV_BUTTON, MOUSE_EV_WHEEL, MOUSE_EV_MOVE } MouseEventKind;
typedef struct {
    uint64_t frame;
    MouseEventKind kind;
    int a, b, done;
} ScriptedMouse;
static ScriptedMouse scripted_mouse[256];
static int scripted_mouse_count;

static void parse_scripted_mouse(void)
{
    const char *spec = getenv("PAL_MOUSE");
    if (!spec) return;
    char copy[4096];
    snprintf(copy, sizeof(copy), "%s", spec);
    for (char *token = strtok(copy, ","); token && scripted_mouse_count < 250;
         token = strtok(NULL, ",")) {
        uint64_t frame;
        char action[32] = "", arg1[32] = "", arg2[32] = "";
        int fields = sscanf(token, "%llu:%31[^:]:%31[^:]:%31s",
                            (unsigned long long *)&frame, action, arg1, arg2);
        if (fields < 2) continue;
        if (strcmp(action, "move") == 0 && fields >= 4) {
            scripted_mouse[scripted_mouse_count++] =
                (ScriptedMouse){frame, MOUSE_EV_MOVE, atoi(arg1), atoi(arg2), 0};
        } else if (strcmp(action, "wheel") == 0 && fields >= 3) {
            scripted_mouse[scripted_mouse_count++] = (ScriptedMouse){
                frame, MOUSE_EV_WHEEL, strcmp(arg1, "up") == 0 ? 1 : -1, 0, 0};
        } else {
            int button = strcmp(action, "left") == 0 ? 0
                       : strcmp(action, "right") == 0 ? 1
                       : strcmp(action, "middle") == 0 ? 2 : -1;
            if (button < 0 || fields < 3) {
                rt_log("scripted mouse: unknown event %s", token);
                continue;
            }
            if (strcmp(arg1, "click") == 0) {
                scripted_mouse[scripted_mouse_count++] =
                    (ScriptedMouse){frame, MOUSE_EV_BUTTON, button, 1, 0};
                scripted_mouse[scripted_mouse_count++] =
                    (ScriptedMouse){frame + 10, MOUSE_EV_BUTTON, button, 0, 0};
            } else {
                scripted_mouse[scripted_mouse_count++] = (ScriptedMouse){
                    frame, MOUSE_EV_BUTTON, button, strcmp(arg1, "down") == 0, 0};
            }
        }
    }
    rt_log("scripted mouse: %d events", scripted_mouse_count);
}

static void run_scripted_mouse(void)
{
    for (int i = 0; i < scripted_mouse_count; i++) {
        if (scripted_mouse[i].done || frame_count < scripted_mouse[i].frame) continue;
        scripted_mouse[i].done = 1;
        switch (scripted_mouse[i].kind) {
        case MOUSE_EV_MOVE:
            mouse_move_guest(scripted_mouse[i].a, scripted_mouse[i].b, 0);
            rt_log("mouse: move to guest %d,%d (virtual %d,%d, frame %llu, scripted)",
                   scripted_mouse[i].a, scripted_mouse[i].b, mouse_x, mouse_y,
                   (unsigned long long)frame_count);
            break;
        case MOUSE_EV_WHEEL:
            mouse_wheel_event(scripted_mouse[i].a, "scripted");
            break;
        case MOUSE_EV_BUTTON:
            mouse_button_event(scripted_mouse[i].a, scripted_mouse[i].b, 1, "scripted");
            break;
        }
    }
}

/* Scripted gamepad: PAL_PAD="20500:y:click,22000:a:click,
 * 23500:dpad_down:click,25000:lt:pull,26000:rt:pull,
 * 27000:stick_left,28000:stick_center"
 * Buttons a/b/x/y/select/start/lb/rb/dpad_up/dpad_down/dpad_left/
 * dpad_right with down/up/click (click = down plus up 10 frames
 * later; Enter's 30-frame minimum hold still applies, so a Y/Start
 * click opens the menu like the mouse right-click).  lt:pull /
 * rt:pull = trigger to full then back to 0 ten frames later;
 * stick_<dir> pushes the left stick fully that way, stick_center
 * centres it.  Events go through pad_button_event/pad_axis_event,
 * the same path SDL events take. */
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
        {"rb", PAD_RIGHT_SHOULDER}, {"dpad_up", PAD_DPAD_UP},
        {"dpad_down", PAD_DPAD_DOWN}, {"dpad_left", PAD_DPAD_LEFT},
        {"dpad_right", PAD_DPAD_RIGHT},
    };
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++)
        if (strcasecmp(name, names[i].name) == 0) return names[i].button;
    return -1;
}

static void parse_scripted_pad(void)
{
    const char *spec = getenv("PAL_PAD");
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

/* AIR speed calibration (2026-12-13, Chang: 走太快/瞬間移動):
 * sync of the EVILAND fix.  Realtime pacing normally comes
 * from the SDL audio queue; that is a single point of
 * failure (device not open / not draining / no samples
 * produced) and then the guest runs at host speed.  This
 * wall-clock backstop caps guest time at realtime: 600 ms
 * allowance stays above the audio queue's legitimate lead
 * (260 ms target, adaptive to 450+30 ms), so normal
 * audio-paced running never engages it.  >2 s behind
 * rebases instead of bursting to catch up.
 * PAL_NO_WALL_PACING=1 disables it for diagnosis. */
static void wall_pacing_backstop(Cpu *c)
{
#ifdef PAL_SDL
    static int enabled = -1;
    static uint64_t start_ticks, start_icount;
    static int engaged_logged;
    if (!sdl_enabled) return;
    if (enabled < 0)
        enabled = getenv("PAL_NO_WALL_PACING") == NULL;
    if (!enabled) return;
    uint64_t host_ms = SDL_GetTicks();
    if (!start_ticks) {
        start_ticks = host_ms;
        start_icount = c->icount;
        return;
    }
    uint64_t guest_ms = (c->icount - start_icount) * 1000 /
                        ICOUNTS_PER_SECOND;
    uint64_t host_elapsed = host_ms - start_ticks;
    if (host_elapsed > guest_ms + 2000) {
        start_ticks = host_ms;
        start_icount = c->icount;
        return;
    }
    /* MIDI mode: tight allowance so guest time tracks wall time
     * smoothly; audio-queue pacing sleep is off then (sound.c),
     * otherwise MIDI bytes burst after each pacing sleep and
     * dialogue tempo feels laggy (Chang 2026-12-13). */
    static int midi_smooth = -1;
    if (midi_smooth < 0) {
        const char *m = getenv("PAL_MUSIC");
        if (!m || !m[0]) m = getenv("RETRODOS_MUSIC");
        midi_smooth = m && (strstr(m, "MIDI") || strstr(m, "midi"));
        if (midi_smooth) rt_log("pacing: MIDI smooth wall pacing (200 ms allowance, scheduler queue lead)");
    }
    uint64_t allowance = midi_smooth ? 200 : 600;
    if (guest_ms > host_elapsed + allowance) {
        if (!engaged_logged) {
            engaged_logged = 1;
            rt_log("pacing: wall-clock backstop engaged "
                   "(guest %llu ms ahead of host; audio pacing "
                   "not throttling)",
                   (unsigned long long)(guest_ms - host_elapsed));
        }
        uint64_t wait = guest_ms - host_elapsed - allowance;
        if (wait > 100) wait = 100;
        SDL_DelayPrecise(wait * 1000000ull);
    }
    {   /* Periodic drift evidence (option-wait lag diagnosis):
         * guest-vs-host lead and cumulative pacing sleep. */
        static uint64_t last_log_host, sleep_total;
        if (guest_ms > host_elapsed + allowance)
            sleep_total += guest_ms - host_elapsed - allowance > 100
                               ? 100
                               : guest_ms - host_elapsed - allowance;
        if (host_elapsed - last_log_host >= 10000) {
            last_log_host = host_elapsed;
            rt_log("pacing: guest %llu ms host %llu ms lead %lld ms "
                   "sleep-total~%llu ms midi_smooth %d",
                   (unsigned long long)guest_ms,
                   (unsigned long long)host_elapsed,
                   (long long)guest_ms - (long long)host_elapsed,
                   (unsigned long long)sleep_total, midi_smooth);
        }
    }
#else
    (void)c;
#endif
}

void machine_poll_events(Cpu *c)
{
    static int polling;
    if (polling) return;
    polling = 1;
    wall_pacing_backstop(c);
    if (mouse_pending_event) {
        polling = 0;
        mouse_deliver_callback(c);
        polling = 1;
    }
    sound_poll(c);
    uint64_t now = c->icount;
    while (now >= next_frame_icount) {
        next_frame_icount += frame_period_icounts(c);
        frame_count++;
        if (getenv("PAL_PROGRESS") && frame_count % 500 == 0) {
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
        run_scripted_mouse();
        run_scripted_pad();
        mouse_poll_frame();
        pad_poll_frame();
        cheat_apply(c);
        check_screenshot_schedule();
        log_display_state();
        /* Pacing: when behind (several guest frames due at
         * once after a stall) present only the newest frame;
         * rendering every catch-up frame deepens the stall and
         * starves audio.  Logic/input/screenshots still run
         * for every frame above. */
        if (now < next_frame_icount)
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
    if (port == 0x330 || port == 0x331 || port == 0x60 ||
        port == 0x64 || port == 0x3DA || port == 0x61 ||
        (port >= 0x40 && port <= 0x42))
        rt_last_poll_icount = c->icount;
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
        uint64_t period = frame_period_icounts(c);
        uint64_t phase = c->icount % period;
        int retrace = phase > period * 92 / 100;
        /* Bit0 is display-enable-off: it toggles every scanline
         * (hblank), not only in vblank.  Modelling it as vblank-only
         * (pre-EVILAND-fix) makes per-scanline wait loops (FD
         * title draw) burn a whole frame per pixel row.  ~400 total
         * lines for mode 10h/13h; hblank is the last ~20% of a line,
         * and the whole vblank interval. */
        uint64_t line_period = period / 400;
        int display_enable_off = retrace ||
            (line_period && (phase % line_period) > line_period * 80 / 100);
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
    case 0x3C5: if(vga_stats_on())vga_seq_wr[seq_index&31][value]++; seq_regs[seq_index & 0x1F] = value; return;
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
    case 0x3CF: if(vga_stats_on())vga_gc_wr[gc_index&15][value]++; gc_regs[gc_index & 0x0F] = value; return;
    case 0x3B4: case 0x3D4: crtc_index = value; return;
    case 0x3B5: case 0x3D5: if(vga_stats_on())vga_crtc_wr[crtc_index&31][value]++; crtc_regs[crtc_index & 0x1F] = value; return;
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
    const char *schedule = getenv("PAL_SCREENSHOT_AT");
    if (schedule) snprintf(screenshot_schedule, sizeof(screenshot_schedule), "%s", schedule);
    sound_init(c);
    parse_scripted_keys();
    parse_scripted_mouse();
    parse_scripted_pad();
    mouse_selftest(c);
    pad_selftest();
    const char *frames = getenv("PAL_MAX_FRAMES");
    if (frames) max_frames = strtoull(frames, NULL, 10);
}

/* ---- EMS (LIM 4.0 subset) for AIR ----
 * GO/RPG/ATTACK/T/CNAME share data through EMS: GO preloads the
 * .LCH/.RSA archives, child modules map pages at E000h.  1024 pages
 * (16 MB), 64 handles, 4 physical pages at E000h. */
#define EMS_PAGES 1024
#define EMS_HANDLES 64
static uint8_t *ems_pool;
static int ems_handle_pages[EMS_HANDLES]; /* -1 free, else page count */
static int ems_handle_base[EMS_HANDLES];  /* first pool page */
static int ems_map[4] = {-1, -1, -1, -1}; /* pool page or -1 */
static int ems_saved_map[4] = {-1, -1, -1, -1};
static int ems_next_page;
static void ems_ensure(void)
{
    if (!ems_pool) {
        ems_pool = calloc(EMS_PAGES, 16384);
        for (int i = 0; i < EMS_HANDLES; i++) ems_handle_pages[i] = -1;
    }
}
uint8_t ems_read8(uint32_t linear)
{
    ems_ensure();
    int phys = (int)((linear - 0xE0000) >> 14);
    if (phys < 0 || phys > 3 || ems_map[phys] < 0) return 0xFF;
    return ems_pool[(size_t)ems_map[phys] * 16384 + (linear & 0x3FFF)];
}
void ems_write8(uint32_t linear, uint8_t value)
{
    ems_ensure();
    int phys = (int)((linear - 0xE0000) >> 14);
    if (phys < 0 || phys > 3 || ems_map[phys] < 0) return;
    ems_pool[(size_t)ems_map[phys] * 16384 + (linear & 0x3FFF)] = value;
    rt_changes++;
}
int ems_int67(Cpu *c)
{
    ems_ensure();
    uint8_t ah = c->ax.b.h;
    c->ax.b.h = 0;
    switch (ah) {
    case 0x40: break; /* status */
    case 0x41: c->bx.x = 0xE000; break; /* page frame segment */
    case 0x42: c->bx.x = (uint16_t)(EMS_PAGES - ems_next_page); c->dx.x = EMS_PAGES; break;
    case 0x43: { /* allocate BX pages -> DX handle */
        int pages = c->bx.x;
        if (pages == 0 || ems_next_page + pages > EMS_PAGES) { c->ax.b.h = 0x88; break; }
        int h = -1;
        for (int i = 0; i < EMS_HANDLES; i++) if (ems_handle_pages[i] < 0) { h = i; break; }
        if (h < 0) { c->ax.b.h = 0x85; break; }
        ems_handle_pages[h] = pages;
        ems_handle_base[h] = ems_next_page;
        ems_next_page += pages;
        c->dx.x = (uint16_t)h;
        rt_log("EMS alloc %d pages handle %d (used %d/%d)", pages, h, ems_next_page, EMS_PAGES);
        break;
    }
    case 0x44: { /* map: AL phys, BX logical (FFFF unmap), DX handle */
        int phys = c->ax.b.l, h = c->dx.x;
        if (phys > 3 || h >= EMS_HANDLES || ems_handle_pages[h] < 0) { c->ax.b.h = 0x83; break; }
        if (c->bx.x == 0xFFFF) ems_map[phys] = -1;
        else if (c->bx.x < ems_handle_pages[h]) ems_map[phys] = ems_handle_base[h] + c->bx.x;
        else c->ax.b.h = 0x8A;
        break;
    }
    case 0x45: { /* deallocate DX (pages not reclaimed; bump allocator) */
        int h = c->dx.x;
        if (h < EMS_HANDLES) ems_handle_pages[h] = -1;
        break;
    }
    case 0x46: c->ax.b.l = 0x40; break; /* version 4.0 */
    case 0x47: memcpy(ems_saved_map, ems_map, sizeof(ems_map)); break;
    case 0x48: memcpy(ems_map, ems_saved_map, sizeof(ems_map)); break;
    case 0x4B: { int n = 0; for (int i = 0; i < EMS_HANDLES; i++) if (ems_handle_pages[i] >= 0) n++; c->bx.x = (uint16_t)n; break; }
    case 0x4C: { int h = c->dx.x; c->bx.x = (h < EMS_HANDLES && ems_handle_pages[h] >= 0) ? (uint16_t)ems_handle_pages[h] : 0; break; }
    case 0x4D: { /* all handle pages to ES:DI, BX=count */
        int n = 0;
        for (int i = 0; i < EMS_HANDLES; i++) if (ems_handle_pages[i] >= 0) {
            wr16(c, c->es, (uint16_t)(c->di + n * 4), (uint16_t)i);
            wr16(c, c->es, (uint16_t)(c->di + n * 4 + 2), (uint16_t)ems_handle_pages[i]);
            n++;
        }
        c->bx.x = (uint16_t)n;
        break;
    }
    case 0x4E: /* get/set page map */
        if (c->ax.b.l == 0) { for (int i = 0; i < 4; i++) wr16(c, c->es, (uint16_t)(c->di + i * 2), (uint16_t)ems_map[i]); }
        else if (c->ax.b.l == 1) { for (int i = 0; i < 4; i++) ems_map[i] = (int16_t)rd16(c, c->ds, (uint16_t)(c->si + i * 2)); }
        else if (c->ax.b.l == 3) c->ax.b.l = 8;
        break;
    case 0x57: { /* move/exchange memory region DS:SI */
        uint32_t len = rd16(c, c->ds, c->si) | ((uint32_t)rd16(c, c->ds, (uint16_t)(c->si + 2)) << 16);
        uint8_t src_type = rd8(c, c->ds, (uint16_t)(c->si + 4));
        uint16_t src_handle = rd16(c, c->ds, (uint16_t)(c->si + 5));
        uint16_t src_off = rd16(c, c->ds, (uint16_t)(c->si + 7));
        uint16_t src_page = rd16(c, c->ds, (uint16_t)(c->si + 9));
        uint8_t dst_type = rd8(c, c->ds, (uint16_t)(c->si + 11));
        uint16_t dst_handle = rd16(c, c->ds, (uint16_t)(c->si + 12));
        uint16_t dst_off = rd16(c, c->ds, (uint16_t)(c->si + 14));
        uint16_t dst_page = rd16(c, c->ds, (uint16_t)(c->si + 16));
        for (uint32_t i = 0; i < len; i++) {
            uint8_t v;
            if (src_type) { uint32_t o = (uint32_t)src_page * 16384 + src_off + i; v = ems_pool[(size_t)(ems_handle_base[src_handle]) * 16384 + o]; }
            else v = rd8(c, src_page, (uint16_t)(src_off + i));
            if (dst_type) { uint32_t o = (uint32_t)dst_page * 16384 + dst_off + i; ems_pool[(size_t)(ems_handle_base[dst_handle]) * 16384 + o] = v; }
            else wr8(c, dst_page, (uint16_t)(dst_off + i), v);
        }
        rt_log("EMS move len %u src %d/%u dst %d/%u", len, src_type, src_handle, dst_type, dst_handle);
        break;
    }
    default:
        rt_log("EMS INT67 AH=%02xh unimplemented (AX=%04xh BX=%04xh DX=%04xh)", ah, c->ax.x, c->bx.x, c->dx.x);
        c->ax.b.h = 0x84;
        break;
    }
    return 1;
}

/* ---- XMS (HIMEM) driver: PAL requires 830k XMS ("Error: XMS is
 * not enough 830k" and exits without it).  INT 2Fh AX=4300h/4310h
 * (dos.c) hands out entry F000:0500, a BIOS-stub far-call target
 * dispatched to xms_entry below.  EMBs are host malloc buffers;
 * moves copy between buffers and conventional memory.  16 MB pool
 * accounting for query/alloc limits. ---- */
#define XMS_TOTAL_KB 16384
#define XMS_HANDLES 128
static struct { uint8_t *buf; uint32_t kb; int lock; } xms_handles[XMS_HANDLES];
static uint32_t xms_used_kb;
static int xms_log_left = 40;
void xms_entry(Cpu *c)
{
    uint8_t ah = c->ax.b.h;
    if (xms_log_left-- > 0) rt_log("XMS entry AH=%02xh BX=%04xh DX=%04xh DS:SI=%04x:%04x", ah, c->bx.x, c->dx.x, c->ds, c->si);
    c->ret_ip = pop16(c);
    c->ret_cs = pop16(c);
    c->ax.b.l = 0; /* BL carries error on failure paths below */
    switch (ah) {
    case 0x00: /* get version: AX=3.00 BX=revision DX=HMA exists */
        c->ax.x = 0x0300; c->bx.x = 0x0300; c->dx.x = 1; break;
    case 0x01: case 0x02: /* request/release HMA */
    case 0x03: case 0x04: case 0x05: case 0x06: /* A20 enable/disable */
        c->ax.x = 1; break;
    case 0x07: c->ax.x = 1; break; /* query A20: enabled */
    case 0x08: { /* query free: AX largest KB, DX total free KB */
        uint32_t free_kb = XMS_TOTAL_KB - xms_used_kb;
        c->ax.x = (uint16_t)(free_kb > 0xFFFF ? 0xFFFF : free_kb);
        c->dx.x = (uint16_t)(free_kb > 0xFFFF ? 0xFFFF : free_kb);
        c->bx.b.l = 0;
        break;
    }
    case 0x09: { /* alloc EMB: DX=KB -> AX=1 DX=handle */
        uint32_t kb = c->dx.x;
        int h = -1;
        for (int i = 1; i < XMS_HANDLES; i++) if (!xms_handles[i].buf) { h = i; break; }
        if (h < 0 || kb == 0 || xms_used_kb + kb > XMS_TOTAL_KB) {
            c->ax.x = 0; c->bx.b.l = h < 0 ? 0xA1 : 0xA0; break;
        }
        xms_handles[h].buf = calloc(kb, 1024);
        xms_handles[h].kb = kb; xms_handles[h].lock = 0;
        xms_used_kb += kb;
        c->ax.x = 1; c->dx.x = (uint16_t)h;
        if (xms_log_left-- > 0) rt_log("XMS alloc %u KB handle %d (used %u/%d KB)", kb, h, xms_used_kb, XMS_TOTAL_KB);
        break;
    }
    case 0x0A: { /* free EMB DX=handle */
        int h = c->dx.x;
        if (h <= 0 || h >= XMS_HANDLES || !xms_handles[h].buf) { c->ax.x = 0; c->bx.b.l = 0xA2; break; }
        if (xms_handles[h].lock) { c->ax.x = 0; c->bx.b.l = 0xAB; break; }
        free(xms_handles[h].buf); xms_handles[h].buf = NULL;
        xms_used_kb -= xms_handles[h].kb; xms_handles[h].kb = 0;
        c->ax.x = 1;
        break;
    }
    case 0x0B: { /* move EMB: DS:SI struct {len32, srcH16, srcOff32, dstH16, dstOff32} */
        uint16_t si = c->si;
        uint32_t len = rd16(c, c->ds, si) | ((uint32_t)rd16(c, c->ds, (uint16_t)(si + 2)) << 16);
        uint16_t sh = rd16(c, c->ds, (uint16_t)(si + 4));
        uint32_t soff = rd16(c, c->ds, (uint16_t)(si + 6)) | ((uint32_t)rd16(c, c->ds, (uint16_t)(si + 8)) << 16);
        uint16_t dh = rd16(c, c->ds, (uint16_t)(si + 10));
        uint32_t doff = rd16(c, c->ds, (uint16_t)(si + 12)) | ((uint32_t)rd16(c, c->ds, (uint16_t)(si + 14)) << 16);
        if ((sh && (sh >= XMS_HANDLES || !xms_handles[sh].buf || soff + len > xms_handles[sh].kb * 1024u)) ||
            (dh && (dh >= XMS_HANDLES || !xms_handles[dh].buf || doff + len > xms_handles[dh].kb * 1024u))) {
            c->ax.x = 0; c->bx.b.l = 0xA3;
            rt_log("XMS move bad handle/range len %u src %u:%u dst %u:%u", len, sh, soff, dh, doff);
            break;
        }
        /* handle 0: offset field is seg:off far pointer */
        uint32_t slin = (soff >> 16) * 16 + (soff & 0xFFFF);
        uint32_t dlin = (doff >> 16) * 16 + (doff & 0xFFFF);
        if (sh && dh) {
            memmove(xms_handles[dh].buf + doff, xms_handles[sh].buf + soff, len);
        } else if (sh) {
            for (uint32_t i = 0; i < len; i++) {
                uint32_t a = dlin + i;
                if (a < 0xA0000) c->mem[a] = xms_handles[sh].buf[soff + i];
                else wr8(c, (uint16_t)(a >> 4), (uint16_t)(a & 0xF), xms_handles[sh].buf[soff + i]);
            }
            rt_changes++;
        } else if (dh) {
            for (uint32_t i = 0; i < len; i++) {
                uint32_t a = slin + i;
                xms_handles[dh].buf[doff + i] = a < 0xA0000 ? c->mem[a]
                    : rd8(c, (uint16_t)(a >> 4), (uint16_t)(a & 0xF));
            }
        } else {
            memmove(c->mem + dlin, c->mem + slin, len);
            rt_changes++;
        }
        c->ax.x = 1; c->bx.b.l = 0;
        break;
    }
    case 0x0C: { /* lock EMB DX -> AX=1 DX:BX linear (fake, move-API games) */
        int h = c->dx.x;
        if (h <= 0 || h >= XMS_HANDLES || !xms_handles[h].buf) { c->ax.x = 0; c->bx.b.l = 0xA2; break; }
        xms_handles[h].lock++;
        uint32_t lin = 0x100000u + (uint32_t)h * 0x10000u;
        c->ax.x = 1; c->dx.x = (uint16_t)(lin >> 16); c->bx.x = (uint16_t)lin;
        break;
    }
    case 0x0D: { /* unlock EMB DX */
        int h = c->dx.x;
        if (h <= 0 || h >= XMS_HANDLES || !xms_handles[h].buf) { c->ax.x = 0; c->bx.b.l = 0xA2; break; }
        if (xms_handles[h].lock > 0) xms_handles[h].lock--;
        c->ax.x = 1;
        break;
    }
    case 0x0E: { /* handle info DX -> AX=1 BH=lock BL=free handles DX=KB */
        int h = c->dx.x;
        if (h <= 0 || h >= XMS_HANDLES || !xms_handles[h].buf) { c->ax.x = 0; c->bx.b.l = 0xA2; break; }
        int free_h = 0;
        for (int i = 1; i < XMS_HANDLES; i++) if (!xms_handles[i].buf) free_h++;
        c->ax.x = 1; c->bx.b.h = (uint8_t)xms_handles[h].lock;
        c->bx.b.l = (uint8_t)(free_h > 255 ? 255 : free_h);
        c->dx.x = (uint16_t)xms_handles[h].kb;
        break;
    }
    case 0x0F: { /* realloc EMB DX=handle BX=new KB */
        int h = c->dx.x; uint32_t kb = c->bx.x;
        if (h <= 0 || h >= XMS_HANDLES || !xms_handles[h].buf) { c->ax.x = 0; c->bx.b.l = 0xA2; break; }
        if (xms_handles[h].lock) { c->ax.x = 0; c->bx.b.l = 0xAB; break; }
        if (xms_used_kb - xms_handles[h].kb + kb > XMS_TOTAL_KB) { c->ax.x = 0; c->bx.b.l = 0xA0; break; }
        uint8_t *nb = realloc(xms_handles[h].buf, kb ? kb * 1024 : 1);
        if (!nb) { c->ax.x = 0; c->bx.b.l = 0xA0; break; }
        if (kb > xms_handles[h].kb)
            memset(nb + xms_handles[h].kb * 1024, 0, (kb - xms_handles[h].kb) * 1024);
        xms_used_kb = xms_used_kb - xms_handles[h].kb + kb;
        xms_handles[h].buf = nb; xms_handles[h].kb = kb;
        c->ax.x = 1;
        break;
    }
    case 0x10: /* request UMB: none available */
        c->ax.x = 0; c->bx.b.l = 0xB1; c->dx.x = 0; break;
    case 0x11: c->ax.x = 1; break; /* release UMB */
    default:
        if (xms_log_left-- > 0) rt_log("XMS AH=%02xh unimplemented (BX=%04xh DX=%04xh)", ah, c->bx.x, c->dx.x);
        c->ax.x = 0; c->bx.b.l = 0x80;
        break;
    }
}

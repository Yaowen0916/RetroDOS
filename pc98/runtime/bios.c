/* PC-98 BIOS (INT 18h), console (INT DCh) and driver stubs: PMD (INT 60h), PDR (INT 63h), PPSDRV (INT 64h).
 * The stubs only answer what the game asks (no sound); they are used when the recompiled drivers are not loaded. */
#include "rt.h"
#include <time.h>
#include <time.h>

#include <stdlib.h>
#include <string.h>

#define PMD_BUFFER_PARAGRAPHS 0x0400
#define PPS_BUFFER_PARAGRAPHS 0x0800

static uint16_t pmd_buffer;
static uint16_t pps_buffer;
static int logged[256];

int pc98_key_pressed(uint8_t code);

static int drivers_linked(void)
{
    for (const RtModule *const *module = rt_modules; *module; module++) {
        if (strcmp((*module)->name, "PMDB2.COM") == 0) return 1;
    }
    return 0;
}

void bios_init(Cpu *c)
{
    if (rt_vector_is_recompiled(c, 0x60) || drivers_linked()) return;
    pmd_buffer = dos_reserve(PMD_BUFFER_PARAGRAPHS);
    pps_buffer = dos_reserve(PPS_BUFFER_PARAGRAPHS);
    rt_log("bios: PMD song buffer %04x:0000, PPS buffer %04x:0000", pmd_buffer, pps_buffer);
}

static void log_once(uint8_t number, uint8_t function)
{
    int key = (number == 0x18 ? 0 : number == 0x60 ? 1 : 2) * 64 + (function & 63);
    if (!logged[key]) {
        logged[key] = 1;
        rt_log("INT %02xh AH=%02xh (first call)", number, function);
    }
}

/* INT 18h AH=00h/01h return AH=key code, AL=character code (real BIOS).
 * The character half matters: 大航海時代1's "マウスを使用しますか Yes/No"
 * polls AH=01h and waits for AL='y'/'n'; with AL=0 it never advances.
 * PC-98 main-key layout, unshifted/shifted; SHIFT=70h, CAPS=71h. */
static uint8_t key_ascii(uint8_t code)
{
    static const char plain[] =
        "\x1b" "1234567890-^\\\b\t" "qwertyuiop@[\r" "asdfghjkl;:]" "zxcvbnm,./\0 ";
    static const char shifted[] =
        "\x1b" "!\"#$%&'()\0=~|\b\t" "QWERTYUIOP`{\r" "ASDFGHJKL+*}" "ZXCVBNM<>?_ ";
    if (code >= sizeof(plain) - 1) return 0;
    int shift = pc98_key_pressed(0x70);
    int caps = pc98_key_pressed(0x71);
    char ch = plain[code];
    if (ch >= 'a' && ch <= 'z') return (uint8_t)((shift ^ caps) ? shifted[code] : ch);
    return (uint8_t)(shift ? shifted[code] : ch);
}

static void bios_int18(Cpu *c)
{
    uint8_t function = c->ax.b.h;
    log_once(0x18, function);
    if (getenv("RUSTY_TRACE_VIDEO"))
        rt_log("INT 18h AH=%02xh AX=%04xh BX=%04xh CX=%04xh DX=%04xh DS:SI=%04x:%04x ES:DI=%04x:%04x frame %ld",
               function, c->ax.x, c->bx.x, c->cx.x, c->dx.x, c->ds, c->si, c->es, c->di, pc98_frame());
    switch (function) {
    case 0x00: {
        uint8_t code = 0;
        while (!display_key_queued(&code, 1)) pc98_idle(c);
        c->ax.x = (uint16_t)(code << 8 | key_ascii(code));
        break;
    }
    case 0x01: {
        uint8_t code;
        int queued = display_key_queued(&code, 0);
        c->bx.b.h = queued ? 1 : 0;
        if (queued) c->ax.x = (uint16_t)(code << 8 | key_ascii(code));
        break;
    }
    case 0x04: {
        uint8_t bits = 0;
        for (int bit = 0; bit < 8; bit++) {
            if (pc98_key_pressed((uint8_t)(c->ax.b.l * 8 + bit))) bits |= (uint8_t)(1 << bit);
        }
        c->ax.b.h = bits;
        break;
    }
    case 0x0C:
        video_set_text_on(1);
        break;
    case 0x0D:
        video_set_text_on(0);
        break;
    case 0x40:
        video_set_graphics_on(1);
        break;
    case 0x41:
        video_set_graphics_on(0);
        break;
    case 0x42:
        video_set_graphics_mode(c->cx.b.h);
        break;
    default:
        break;
    }
}

static void pmd_int60(Cpu *c)
{
    uint8_t function = c->ax.b.h;
    log_once(0x60, function);
    switch (function) {
    case 0x06:
        c->ds = pmd_buffer;
        c->dx.x = 0;
        break;
    case 0x09:
        c->ax.b.l = 1;
        break;
    case 0x16:
        c->ax.b.l = 0xFF;
        break;
    default:
        break;
    }
}

static void pps_int64(Cpu *c)
{
    uint8_t function = c->ax.b.h;
    log_once(0x64, function);
    if (function == 0x04) {
        c->ds = pps_buffer;
        c->dx.x = 0;
    }
}

/* KOEI MOUSEDRV state (INT 33h below), at file scope so the host mouse (display.c)
 * can feed it between guest calls. The original driver samples the 8255 on IRQ13
 * and applies the pending sample after the next INT 33h handler; the native state
 * is simply always current, which polling games cannot tell apart. */
static struct {
    int x, y, btn; /* btn: bit0 btnA, bit1 btnB (script/host view of btn_down) */
    int xmin, xmax, ymin, ymax, show_count;
    int btn_down[2], press_cnt[2], release_cnt[2];
    int press_x[2], press_y[2], release_x[2], release_y[2];
    int motion_x, motion_y, hot_x, hot_y;
    int ratio_x, ratio_y, plane_mask;
    uint16_t cb_mask, cb_off, cb_seg, irq_off, irq_seg;
    int excl_x1, excl_x2, excl_y1, excl_y2, excl_set;
    int has_shape;
    uint8_t and_mask[72], xor_mask[72];
} ms = {320, 200, 0, 0, 639, 0, 399, -1,
        {0, 0}, {0, 0}, {0, 0}, {0, 0}, {0, 0}, {0, 0}, {0, 0},
        0, 0, 1, 1, 8, 8, 7, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, {0}, {0}};

static void mouse_clamp_pos(void)
{
    if (ms.x < ms.xmin) ms.x = ms.xmin;
    if (ms.x > ms.xmax) ms.x = ms.xmax;
    if (ms.y < ms.ymin) ms.y = ms.ymin;
    if (ms.y > ms.ymax) ms.y = ms.ymax;
}

/* One button edge at the current position, as the driver's sample-apply step
 * (10f0h->0afdh) would record it: press/release count and position. */
static void mouse_button_edge(int button, int down)
{
    if (button < 0 || button > 1 || ms.btn_down[button] == !!down) return;
    ms.btn_down[button] = !!down;
    if (down) {
        ms.press_cnt[button]++;
        ms.press_x[button] = ms.x;
        ms.press_y[button] = ms.y;
    } else {
        ms.release_cnt[button]++;
        ms.release_x[button] = ms.x;
        ms.release_y[button] = ms.y;
    }
    ms.btn = ms.btn_down[0] | (ms.btn_down[1] << 1);
}

/* Pending host delta for the direct-8255 bus mouse (pc98.c 7FD9h): every
 * host motion also queues its delta here, so a guest that samples the
 * hardware counters (PM2) sees the same movement an INT 33h guest sees as
 * an absolute position. Drained by mouse_take_delta at each HC latch. */
static int delta_pending_x, delta_pending_y;
static int host_seen; /* first absolute move after entry syncs, no delta jump */

void mouse_host_move(int x, int y)
{
    int nx = x, ny = y;
    if (nx < ms.xmin) nx = ms.xmin;
    if (nx > ms.xmax) nx = ms.xmax;
    if (ny < ms.ymin) ny = ms.ymin;
    if (ny > ms.ymax) ny = ms.ymax;
    if (host_seen) {
        delta_pending_x += nx - ms.x;
        delta_pending_y += ny - ms.y;
    }
    host_seen = 1;
    ms.motion_x += nx - ms.x;
    ms.motion_y += ny - ms.y;
    ms.x = nx;
    ms.y = ny;
}

/* Relative motion (SDL relative capture for the 8255 bus mouse, and the
 * scripted delta hook): queue the delta and move the absolute position by
 * the same amount, clamped to the INT 33h range. */
void mouse_host_delta(int dx, int dy)
{
    host_seen = 1;
    delta_pending_x += dx;
    delta_pending_y += dy;
    ms.motion_x += dx;
    ms.motion_y += dy;
    ms.x += dx;
    ms.y += dy;
    mouse_clamp_pos();
}

void mouse_take_delta(int *dx, int *dy)
{
    *dx = delta_pending_x;
    *dy = delta_pending_y;
    delta_pending_x = delta_pending_y = 0;
}

int mouse_buttons(void)
{
    return ms.btn;
}

void mouse_host_button(int button, int down)
{
    mouse_button_edge(button, down);
}

void mouse_host_release_all(void)
{
    mouse_button_edge(0, 0);
    mouse_button_edge(1, 0);
    host_seen = 0; /* re-entry syncs the absolute position, no delta jump */
}

void mouse_cursor_state(MouseCursor *cursor)
{
    int excluded = ms.excl_set && ms.x >= ms.excl_x1 && ms.x <= ms.excl_x2 &&
                   ms.y >= ms.excl_y1 && ms.y <= ms.excl_y2;
    cursor->visible = ms.show_count >= 0 && !excluded;
    cursor->x = ms.x;
    cursor->y = ms.y;
    cursor->hot_x = ms.hot_x;
    cursor->hot_y = ms.hot_y;
    cursor->has_shape = ms.has_shape;
    cursor->plane_mask = ms.plane_mask;
    if (ms.has_shape) {
        memcpy(cursor->and_mask, ms.and_mask, sizeof(cursor->and_mask));
        memcpy(cursor->xor_mask, ms.xor_mask, sizeof(cursor->xor_mask));
    } else {
        /* No AL09/0ah shape yet (the driver would show its built-in cursor):
         * a host fallback arrow, hotspot at the tip. 'X' = black outline
         * (AND 0, XOR 0), '#' = white fill (AND 0, XOR 1), '.' = transparent. */
        static const char *const arrow[] = {
            "X", "XX", "X#X", "X##X", "X###X", "X####X", "X#####X", "X######X",
            "X#######X", "X########X", "X#####XXXXX", "X##X#X", "X#X.X#X",
            "XX..X#X", "X....X#X", ".....X#X", "......XX",
        };
        memset(cursor->and_mask, 0xFF, sizeof(cursor->and_mask));
        memset(cursor->xor_mask, 0, sizeof(cursor->xor_mask));
        for (int row = 0; row < (int)(sizeof(arrow) / sizeof(arrow[0])); row++) {
            for (int col = 0; arrow[row][col] && col < 24; col++) {
                char pixel = arrow[row][col];
                if (pixel == '.') continue;
                int byte = row * 3 + col / 8;
                uint8_t bit = (uint8_t)(0x80 >> (col % 8));
                cursor->and_mask[byte] &= (uint8_t)~bit;
                if (pixel == '#') cursor->xor_mask[byte] |= bit;
            }
        }
        cursor->hot_x = 0;
        cursor->hot_y = 0;
    }
}


/* INT 1Ch calendar + interval timer BIOS. AH=00 read date/time (6 BCD
 * bytes to ES:BX: year, month<<4|weekday, day, hour, minute, second),
 * AH=01 set (ignored), AH=02/04 interval timer (CX = period in 10ms,
 * ES:BX = handler; called from the frame loop), AH=03 cancel. */
static uint16_t itimer_seg, itimer_off, itimer_period_ms;
static int itimer_acc_ms;
void bios_interval_frame(Cpu *c)
{
    if (!itimer_period_ms || !itimer_seg) return;
    itimer_acc_ms += 17; /* ~60Hz frame */
    while (itimer_acc_ms >= itimer_period_ms) {
        itimer_acc_ms -= itimer_period_ms;
        uint16_t caller_cs = c->cs;
        push16(c, c->flags);
        push16(c, c->cs);
        push16(c, 0xFFFE);
        rt_call_far(c, itimer_seg, itimer_off);
        c->cs = caller_cs; /* rt_call_far leaves cs at the callee segment */
    }
}
static int bios_int1c(Cpu *c)
{
    uint8_t ah = c->ax.b.h;
    if (ah == 0x00) {
        time_t t = time(0);
        struct tm *tm = localtime(&t);
        int year = tm ? (tm->tm_year % 100) : 95;
        int mon = tm ? tm->tm_mon + 1 : 1, day = tm ? tm->tm_mday : 1;
        int hour = tm ? tm->tm_hour : 0, min = tm ? tm->tm_min : 0, sec = tm ? tm->tm_sec : 0;
        int wday = tm ? tm->tm_wday : 0;
        uint8_t b[6];
        b[0] = (uint8_t)(((year / 10) << 4) | (year % 10));
        b[1] = (uint8_t)((mon << 4) | wday);
        b[2] = (uint8_t)(((day / 10) << 4) | (day % 10));
        b[3] = (uint8_t)(((hour / 10) << 4) | (hour % 10));
        b[4] = (uint8_t)(((min / 10) << 4) | (min % 10));
        b[5] = (uint8_t)(((sec / 10) << 4) | (sec % 10));
        for (int i = 0; i < 6; i++) wr8(c, c->es, (uint16_t)(c->bx.x + i), b[i]);
        c->ax.b.h = 0;
    } else if (ah == 0x01) {
        c->ax.b.h = 0;
    } else if (ah == 0x02 || ah == 0x04) {
        itimer_seg = c->es;
        itimer_off = c->bx.x;
        itimer_period_ms = (uint16_t)(c->cx.x * 10);
        if (!itimer_period_ms) itimer_period_ms = 10;
        itimer_acc_ms = 0;
        rt_log("INT 1Ch interval timer %dms handler %04x:%04x", itimer_period_ms, itimer_seg, itimer_off);
        c->ax.b.h = 0;
    } else if (ah == 0x03) {
        itimer_period_ms = 0;
        c->ax.b.h = 0;
    } else {
        rt_log("INT 1Ch AH=%02xh (ignored)", ah);
        c->ax.b.h = 0;
    }
    return 1;
}

int rt_bios_int(Cpu *c, uint8_t number)
{
    switch (number) {
    case 0x18:
        bios_int18(c);
        return 1;
    case 0x2F: /* multiplex: XMS (AH=43h) and friends report not installed */
        log_once(0x2F, c->ax.b.h);
        c->ax.b.l = 0;
        return 1;
    case 0xDC:
        log_once(0xDC, c->ax.b.h);
        return 1;
    case 0x60:
        pmd_int60(c);
        return 1;
    case 0x63:
        log_once(0x63, c->ax.b.h);
        if (c->ax.b.h == 0x02) c->ax.b.l = 0;
        return 1;
    case 0x64:
        pps_int64(c);
        return 1;
    case 0x7E: {
        /* KOUKAI2.COM shell common area (handler 094Ah), NOT FM/music: the shell
         * installs INT 7Eh before EXEC-ing OPEN/MAIN/END so state survives across
         * programs. Running KOUKAI2.COM installs the real handler (rt_int
         * routes there first); this native copy is the fallback for running
         * OPEN/MAIN directly, mirroring its
         * data layout in a reserved segment:
         *   AH=00: AX = word [053Bh] HDD/single-drive flag (shell sets 1 when DOS
         *          version != 3.03; games then patch filename drive letters to
         *          the current drive). Default 0 = two-floppy A:/B: layout as
         *          before; KOUKAI_INT7E_HDD=1 selects the HDD path.
         *   AH=01: copy 41 bytes from CX:BX to [0675h] (MAIN -> END transfer
         *          struct); AX = handler segment on return, as in the original.
         *   AH=02: CX:BX = pointer to that 41-byte buffer; AX = caller's BX
         *          (original pops the saved BX into AX).
         *   AH=03..08: word slots at [069Eh+2*(AH-3)]; AL=0 writes BX, AL!=0
         *          reads AX. Games use 3/4/5 with a ((s3<<7)|s4)^1565h==s5 check.
         *   AH>=09: no-op. BX/CX/SI/ES preserved except as noted. */
        static uint16_t shell_seg;
        static int logged7e[16];
        if (!shell_seg) {
            shell_seg = dos_reserve(0x70);
            const char *hdd = getenv("KOUKAI_INT7E_HDD");
            wr16(c, shell_seg, 0x053B, (uint16_t)(hdd && hdd[0] == '1' ? 1 : 0));
            rt_log("INT 7Eh shell common area at %04x (HDD flag %d)", shell_seg,
                   rd16(c, shell_seg, 0x053B));
        }
        uint8_t ah = c->ax.b.h;
        if (ah < 16 && !logged7e[ah]) {
            logged7e[ah] = 1;
            rt_log("INT 7Eh AH=%02xh AL=%02xh BX=%04xh CX=%04xh frame %ld",
                   ah, c->ax.b.l, c->bx.x, c->cx.x, pc98_frame());
        }
        if (ah == 0x00) {
            c->ax.x = rd16(c, shell_seg, 0x053B);
        } else if (ah == 0x01) {
            for (int i = 0; i < 0x29; i++)
                wr8(c, shell_seg, (uint16_t)(0x0675 + i),
                    rd8(c, c->cx.x, (uint16_t)(c->bx.x + i)));
            c->ax.x = shell_seg;
        } else if (ah == 0x02) {
            c->ax.x = c->bx.x;
            c->bx.x = 0x0675;
            c->cx.x = shell_seg;
        } else if (ah >= 0x03 && ah < 0x09) {
            uint16_t slot = (uint16_t)(0x069E + 2 * (ah - 3));
            if (c->ax.b.l == 0) wr16(c, shell_seg, slot, c->bx.x);
            else c->ax.x = rd16(c, shell_seg, slot);
        }
        return 1;
    }
    case 0x7F:
        /* FMDRV (INT 7Fh) not resident: rt_int routes to the recompiled FMDRV
         * handler when loaded, so this is only the no-board path of that
         * handler (flag [010Eh]=0): AH=FFh uninstall probe returns ES=0,
         * AH=FEh returns AX=0031h, everything else AX=FFFFh. */
        { static int n; if (n++ < 30) rt_log("INT 7Fh AX=%04xh BX=%04xh CX=%04xh DX=%04xh frame %ld (FMDRV not resident)", c->ax.x, c->bx.x, c->cx.x, c->dx.x, pc98_frame()); }
        if (c->ax.b.h == 0xFF) c->es = 0;
        else if (c->ax.b.h == 0xFE) c->ax.x = 0x0031;
        else c->ax.x = 0xFFFF;
        return 1;
    case 0x1C:
        return bios_int1c(c);
    case 0x1B:
        /* PC-98 disk BIOS: log + success stub (KOUKAI2 probe). */
        { static int n; if (n++ < 20) rt_log("INT 1Bh AH=%02xh AL=%02xh BX=%04xh CX=%04xh DX=%04xh frame %ld", c->ax.b.h, c->ax.b.l, c->bx.x, c->cx.x, c->dx.x, pc98_frame()); }
        c->ax.b.h = 0;
        return 1;
    case 0x33: {
        /* KOEI MOUSEDRV (MOUSE.COM, "KOEI MOUSEDRV" at 06bfh): INT 33h, AL=function
         * 00h-17h (AH ignored), jump table at 068fh, dispatcher 06d4h.  The dispatcher
         * pushes AX/BX/CX/DX/SI/DI/BP/DS/ES and handlers return values ONLY by writing
         * the stack slots ([bp+10h]=AX, +0eh=BX, +0ch=CX, +0ah=DX, +00h=ES); every
         * register a handler does not write there is preserved for the caller.
         * Reverse-engineered semantics (handler addresses in MOUSE.COM):
         *  00 071b reset: AX=FFFFh only (BX/CX/DX preserved, no button count!);
         *     hidden (show count=-1), pos centre 320,200, range 0..639/0..399,
         *     button/count/press-pos state zeroed, callback cleared, hotspot 1,1,
         *     ratio 8,8.  (Motion counters 681h/683h are NOT cleared by reset.)
         *  01 074d show (count++, draw at 0) / 02 0783 hide (count--, erase at -1).
         *  03 07a5 AX=btnA state, BX=btnB state (each FFFFh down / 0000h up, NOT a
         *     bitmask), CX=x, DX=y.
         *  04 07be set position CX=x, DX=y, clamped to the range.  (Not "set max".)
         *  05 07db AX=btnA, BX=btnA press count since last AL05 (cleared by reading),
         *     CX/DX=position of last btnA press.  Input BX/CX/DX are ignored.
         *  06 07f7 same for btnA release.  07 0813 btnB press, 08 082f btnB release.
         *     (btnA = 8255 bit7-low button, first polled by the game; btnB = bit5-low.
         *     Script btn bit0 drives btnA, bit1 drives btnB.)
         *  09 084b cursor shape: BX=hotspot x, CX=hotspot y, ES:DX=72-byte XOR mask
         *     (AND mask forced FFh).  0a 0879 ES:DX=two 72-byte masks: the first is
         *     stored at 1dbh (the XOR mask, expanded at 283h with 00h fill by 0dae),
         *     the second at 193h (the AND mask, expanded at 223h with FFh fill);
         *     the draw loop 0ea7 computes (background AND and) XOR xor per plane,
         *     XOR only on planes selected by the plane mask (0e5c: AND only).
         *     Native: the masks are copied here and drawn as a host overlay
         *     (display.c / gpu.c), never into guest VRAM, so no background
         *     save/restore, page or scroll handling can corrupt the game screen.
         *  0b 08ad CX/DX=accumulated raw motion counters (cleared by reading).
         *  0c 08c0 event callback: CX=mask (1=move,2=pressA,4=releaseA,8=pressB,
         *     10h=releaseB), ES:DX=handler (called with AX=events, BL=btnA, BH=btnB,
         *     CX=x, DX=y).  Stored here, not invoked (native polling only for now).
         *  0d/0e 0a8b no-op.  0f 08cd ratio CX,DX (both >0; default 8,8 = 1:1).
         *  10 08e0 set X range CX=min, DX=max (sorted); 11 08fe set Y range.
         *     (Not AL07/08 as in the Microsoft API.)
         *  12 091c BL=plane index -> plane mask 1<<BL & 0fh; 13 0922 BL=plane mask.
         *  14 0931 conditional hide: exclusion rect CX/SI = x1/x2, DX/DI = y1/y2.
         *  15 097e swap IRQ callback ES:DX, returns old DX/ES.
         *  16 09a2 hide + save cursor background; 17 09ef show + vsync + restore
         *     background planes (DX=display/plane select).  Native: show count
         *     only; the host overlay needs no background save/restore.  The AL0c
         *     callback is still stored, not invoked.
         *  FF uninstall (restore INT 15h, ES=driver segment); >17h: no-op.
         * Scripted mouse (edge-triggered, so press/release counts are generated):
         * KOUKAI_MOUSE="frame:x,y,btn;..." or KOUKAI_MOUSE_CALLS="calls:x,y,btn;..."
         * btn bit0=btnA, bit1=btnB; each entry applies once when its threshold is
         * reached, moving to x,y and generating press/release transitions.
         * The SDL window feeds the same state through mouse_host_move/button
         * (display.c: left=btnA, right=btnB); script and host can be combined,
         * the later edge wins.
         * Display-select common component (2026-12-15): a second KOEI driver
         * variant (TAIKOU2 MMOUSE.COM) speaks the Microsoft INT 33h API
         * instead: AL00 returns BX=button count, AL03 returns BX=button
         * bitmask (bit0=left), AL05/06 take the button number in BX, and
         * AL07/08 set the X/Y range (CX=min, DX=max).  Under KOEI semantics
         * such a game never sees a click (it polls BX, we wrote AX), so it
         * stops forever on its display-select screen.  RETRO_MOUSE_API=ms
         * or =koei forces a variant; unset = auto-detect: AL07 with
         * DX=639/640 followed by AL08 with DX=399/400 (a range-set pair a
         * KOEI btnB query does not make; LIBERTY queries with DX=0) switches
         * to Microsoft semantics and logs "mouse-api: ms" for Builder logs.
         * Default remains KOEI, so existing titles are unchanged. */
        static int parsed = 0, applied = -1, script_n = 0, by_calls = 0, interesting_logs = 0;
        static int mouse_api_ms = -1, mouse_api_forced = 0, saw_range_x = 0; /* -1 unknown, 0 KOEI, 1 Microsoft */
        static long calls = 0;
        static struct { long frame; int x, y, btn; } script[64];
        if (!parsed) {
            parsed = 1;
            const char *t = getenv("KOUKAI_MOUSE_CALLS"); by_calls = t != 0; if (!t) t = getenv("KOUKAI_MOUSE");
            while (t && *t && script_n < 64) {
                long f; int x, y, b, adv = 0;
                if (sscanf(t, "%ld:%d,%d,%d%n", &f, &x, &y, &b, &adv) != 4) break;
                script[script_n].frame=f; script[script_n].x=x; script[script_n].y=y; script[script_n].btn=b; script_n++;
                t += adv; if (*t == ';') t++;
            }
        }
        long now = by_calls ? calls : pc98_frame();
        int want = -1;
        for (int i = 0; i < script_n; i++) if (now >= script[i].frame) want = i;
        if (want != applied && want >= 0) {
            applied = want;
            mouse_host_move(script[want].x, script[want].y);
            int nb = script[want].btn & 3;
            for (int b = 0; b < 2; b++) mouse_button_edge(b, (nb >> b) & 1);
            rt_log("INT 33h script[%d] applied at call %ld frame %ld: x=%d y=%d btn=%d pressA=%d pressB=%d",
                   want, calls, pc98_frame(), ms.x, ms.y, ms.btn, ms.press_cnt[0], ms.press_cnt[1]);
        }
        uint8_t fn = c->ax.b.l;
        uint16_t in_ax = c->ax.x, in_bx = c->bx.x, in_cx = c->cx.x, in_dx = c->dx.x;
        if (mouse_api_ms < 0) {
            const char *api = getenv("RETRO_MOUSE_API");
            if (api && strcmp(api, "ms") == 0) { mouse_api_ms = 1; mouse_api_forced = 1; }
            else if (api && strcmp(api, "koei") == 0) { mouse_api_ms = 0; mouse_api_forced = 1; }
            else mouse_api_ms = 0; /* KOEI until the range-set pair proves Microsoft */
            if (mouse_api_forced)
                rt_log("mouse-api: %s (RETRO_MOUSE_API forced)", mouse_api_ms ? "ms" : "koei");
        }
        switch (fn) {
        case 0x00:
            ms.show_count = -1; ms.x = 320; ms.y = 200;
            ms.xmin = 0; ms.xmax = 639; ms.ymin = 0; ms.ymax = 399;
            for (int b = 0; b < 2; b++)
                ms.btn_down[b] = ms.press_cnt[b] = ms.release_cnt[b] =
                ms.press_x[b] = ms.press_y[b] = ms.release_x[b] = ms.release_y[b] = 0;
            ms.btn = 0; ms.hot_x = ms.hot_y = 1; ms.ratio_x = ms.ratio_y = 8; ms.plane_mask = 7;
            ms.cb_mask = ms.cb_off = ms.cb_seg = 0;
            /* The driver restores its built-in shape (0103h -> 193h, 90h bytes);
             * natively that is the overlay fallback arrow until AL09/0ah. */
            ms.has_shape = 0; ms.excl_set = 0;
            c->ax.x = 0xFFFF;
            if (mouse_api_ms) c->bx.x = 2; /* Microsoft: BX = number of buttons */
            break;
        case 0x01: ms.show_count++; break;
        case 0x02: ms.show_count--; break;
        case 0x03:
            if (mouse_api_ms) { /* Microsoft: BX = button bitmask */
                c->ax.x = (uint16_t)ms.btn; c->bx.x = (uint16_t)ms.btn;
            } else {
                c->ax.x = ms.btn_down[0] ? 0xFFFF : 0;
                c->bx.x = ms.btn_down[1] ? 0xFFFF : 0;
            }
            c->cx.x = (uint16_t)ms.x; c->dx.x = (uint16_t)ms.y; break;
        case 0x04: ms.x = (int16_t)c->cx.x; ms.y = (int16_t)c->dx.x; break;
        case 0x05: case 0x06: case 0x07: case 0x08: {
            /* Microsoft AL07/08 = set X/Y range; also the auto-detect pair. */
            int range_set = (fn == 0x07 && (in_dx == 639 || in_dx == 640)) ||
                            (fn == 0x08 && (in_dx == 399 || in_dx == 400));
            if ((mouse_api_ms || (!mouse_api_forced && range_set)) && fn >= 0x07) {
                int a = (int16_t)in_cx, b = (int16_t)in_dx;
                if (fn == 0x07) { ms.xmin = a < b ? a : b; ms.xmax = a < b ? b : a; saw_range_x = range_set; }
                else {
                    ms.ymin = a < b ? a : b; ms.ymax = a < b ? b : a;
                    if (!mouse_api_ms && saw_range_x && range_set) {
                        mouse_api_ms = 1;
                        rt_log("mouse-api: ms (auto-detected AL07/08 range-set pair, frame %ld)", pc98_frame());
                    }
                }
                break;
            }
            if (mouse_api_ms) { /* Microsoft AL05/06: BX in = button, AX = bitmask */
                int b = in_bx & 1, rel = (fn == 0x06);
                c->ax.x = (uint16_t)ms.btn;
                c->bx.x = (uint16_t)(rel ? ms.release_cnt[b] : ms.press_cnt[b]);
                c->cx.x = (uint16_t)(rel ? ms.release_x[b] : ms.press_x[b]);
                c->dx.x = (uint16_t)(rel ? ms.release_y[b] : ms.press_y[b]);
                if (rel) ms.release_cnt[b] = 0; else ms.press_cnt[b] = 0;
                break;
            }
            int b = (fn >= 0x07) ? 1 : 0, rel = (fn == 0x06 || fn == 0x08);
            c->ax.x = ms.btn_down[b] ? 0xFFFF : 0;
            c->bx.x = (uint16_t)(rel ? ms.release_cnt[b] : ms.press_cnt[b]);
            c->cx.x = (uint16_t)(rel ? ms.release_x[b] : ms.press_x[b]);
            c->dx.x = (uint16_t)(rel ? ms.release_y[b] : ms.press_y[b]);
            if (rel) ms.release_cnt[b] = 0; else ms.press_cnt[b] = 0;
            break;
        }
        case 0x09: case 0x0A: {
            ms.hot_x = (int16_t)c->bx.x; ms.hot_y = (int16_t)c->cx.x;
            uint8_t xor_mask[72], and_mask[72];
            for (int i = 0; i < 72; i++)
                xor_mask[i] = rd8(c, c->es, (uint16_t)(c->dx.x + i));
            if (fn == 0x09) {
                memset(and_mask, 0xFF, sizeof(and_mask));
            } else {
                for (int i = 0; i < 72; i++)
                    and_mask[i] = rd8(c, c->es, (uint16_t)(c->dx.x + 72 + i));
            }
            if (!ms.has_shape || memcmp(ms.xor_mask, xor_mask, 72) != 0 ||
                memcmp(ms.and_mask, and_mask, 72) != 0) {
                int xor_bits = 0, and_clear = 0;
                for (int i = 0; i < 72; i++) {
                    xor_bits += __builtin_popcount(xor_mask[i]);
                    and_clear += __builtin_popcount((uint8_t)~and_mask[i]);
                }
                rt_log("INT 33h AL=%02xh cursor shape hotspot %d,%d xor_bits %d and_clear_bits %d frame %ld",
                       fn, ms.hot_x, ms.hot_y, xor_bits, and_clear, pc98_frame());
            }
            memcpy(ms.xor_mask, xor_mask, 72);
            memcpy(ms.and_mask, and_mask, 72);
            ms.has_shape = 1;
            break;
        }
        case 0x0B:
            c->cx.x = (uint16_t)ms.motion_x; c->dx.x = (uint16_t)ms.motion_y;
            ms.motion_x = ms.motion_y = 0; break;
        case 0x0C: ms.cb_mask = c->cx.x; ms.cb_off = c->dx.x; ms.cb_seg = c->es; break;
        case 0x0D: case 0x0E: break;
        case 0x0F:
            if ((int16_t)c->cx.x > 0 && (int16_t)c->dx.x > 0) {
                ms.ratio_x = (int16_t)c->cx.x; ms.ratio_y = (int16_t)c->dx.x;
            } break;
        case 0x10: {
            if (mouse_api_ms) { /* Microsoft: conditional-off rect CX/DX/SI/DI */
                int x1 = (int16_t)c->cx.x, x2 = (int16_t)c->si;
                int y1 = (int16_t)c->dx.x, y2 = (int16_t)c->di;
                if (ms.x >= (x1 < x2 ? x1 : x2) && ms.x <= (x1 < x2 ? x2 : x1) &&
                    ms.y >= (y1 < y2 ? y1 : y2) && ms.y <= (y1 < y2 ? y2 : y1))
                    ms.show_count--;
                break;
            }
            int a = (int16_t)c->cx.x, b = (int16_t)c->dx.x;
            ms.xmin = a < b ? a : b; ms.xmax = a < b ? b : a; break;
        }
        case 0x11: {
            if (mouse_api_ms) break; /* no KOEI Y-range in Microsoft API */
            int a = (int16_t)c->cx.x, b = (int16_t)c->dx.x;
            ms.ymin = a < b ? a : b; ms.ymax = a < b ? b : a; break;
        }
        case 0x12: ms.plane_mask = (1 << (c->bx.b.l & 7)) & 0x0F; break;
        case 0x13: ms.plane_mask = c->bx.b.l & 0x0F; break;
        case 0x14: {
            int x1 = (int16_t)c->cx.x, x2 = (int16_t)c->si;
            int y1 = (int16_t)c->dx.x, y2 = (int16_t)c->di;
            ms.excl_x1 = x1 < x2 ? x1 : x2; ms.excl_x2 = x1 < x2 ? x2 : x1;
            ms.excl_y1 = y1 < y2 ? y1 : y2; ms.excl_y2 = y1 < y2 ? y2 : y1;
            ms.excl_set = 1;
            ms.show_count--; break;
        }
        case 0x15: {
            uint16_t old_off = ms.irq_off, old_seg = ms.irq_seg;
            ms.irq_off = c->dx.x; ms.irq_seg = c->es;
            c->dx.x = old_off; c->es = old_seg; break;
        }
        case 0x16: ms.show_count--; break;
        case 0x17: ms.show_count++; break;
        default: break; /* FF uninstall / >17h: preserved-register no-op */
        }
        mouse_clamp_pos();
        int interesting = (fn >= 0x03 && fn <= 0x08 && (c->ax.x == 0xFFFF || c->bx.x != 0 || (mouse_api_ms && c->ax.x != 0))) || fn > 0x17;
        if (calls < 30 || (interesting && interesting_logs++ < 60))
            rt_log("INT 33h AL=%02xh in AX=%04xh BX=%04xh CX=%04xh DX=%04xh -> AX=%04xh BX=%04xh CX=%04xh DX=%04xh x=%d y=%d btn=%d call %ld frame %ld",
                   fn, in_ax, in_bx, in_cx, in_dx, c->ax.x, c->bx.x, c->cx.x, c->dx.x,
                   ms.x, ms.y, ms.btn, calls, pc98_frame());
        calls++;
        return 1;
    }
    default:
        return 0;
    }
}

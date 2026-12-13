/* Fallback interpreter for code that is not recompiled (8086/80186 real mode, the instruction set of the game).
 * rt_interpret runs the original instructions from CS:IP on the same Cpu and memory, with the same ALU/flag helpers
 * as the generated code, the instruction count (time) and interrupt checks at backward jumps and after STI/POPF.
 * It returns like a recompiled function: when a RET/RETF/IRET lifts SP above the entry SP (c->ret_ip/ret_cs hold
 * the return address). Calls go to recompiled functions when the target has one, otherwise they are interpreted
 * too. Unknown call targets are logged (missing.txt), so the next build recompiles them. */
#include "rt.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    uint16_t ip;
    int segment_override;
    uint16_t override;
    int rep;
    int op32;
    uint8_t modrm;
    int mod, reg, rm;
    uint16_t ea_seg, ea_off;
} Decode;

static uint8_t fetch8(Cpu *c, Decode *d)
{
    return rd8(c, c->cs, d->ip++);
}

static uint16_t fetch16(Cpu *c, Decode *d)
{
    uint16_t value = rd16(c, c->cs, d->ip);
    d->ip += 2;
    return value;
}

static uint16_t *reg16(Cpu *c, int index)
{
    switch (index & 7) {
    case 0: return &c->ax.x;
    case 1: return &c->cx.x;
    case 2: return &c->dx.x;
    case 3: return &c->bx.x;
    case 4: return &c->sp;
    case 5: return &c->bp;
    case 6: return &c->si;
    default: return &c->di;
    }
}

static uint16_t *reg16h(Cpu *c, int index)
{
    switch (index & 7) {
    case 0: return &c->axh; case 1: return &c->cxh;
    case 2: return &c->dxh; case 3: return &c->bxh;
    case 4: return &c->sph; case 5: return &c->bph;
    case 6: return &c->sih; default: return &c->dih;
    }
}
static uint32_t get_reg32(Cpu *c, int i){ return *reg16(c,i) | ((uint32_t)*reg16h(c,i)<<16); }
static void set_reg32(Cpu *c, int i, uint32_t v){ *reg16(c,i)=(uint16_t)v; *reg16h(c,i)=(uint16_t)(v>>16); }
static uint32_t get_rm32(Cpu *c, Decode *d){
    if (d->mod==3) return get_reg32(c,d->rm);
    return rd16(c,d->ea_seg,d->ea_off) | ((uint32_t)rd16(c,d->ea_seg,(uint16_t)(d->ea_off+2))<<16);
}
static void set_rm32(Cpu *c, Decode *d, uint32_t v){
    if (d->mod==3) { set_reg32(c,d->rm,v); return; }
    wr16(c,d->ea_seg,d->ea_off,(uint16_t)v);
    wr16(c,d->ea_seg,(uint16_t)(d->ea_off+2),(uint16_t)(v>>16));
}
static uint32_t alu32(Cpu *c, int op, uint32_t a, uint32_t b){
    uint32_t r=0; int cf=FLAG_CF(c)?1:0;
    switch(op){
    case 0: r=a+b; c->flags=(uint16_t)((c->flags&~F_CF)|(r<a?F_CF:0)); break;
    case 1: r=a|b; c->flags&=~(F_CF|F_OF); break;
    case 2: r=a+b+cf; c->flags=(uint16_t)((c->flags&~F_CF)|((r<a||(cf&&r==a))?F_CF:0)); break;
    case 3: r=a-b-cf; c->flags=(uint16_t)((c->flags&~F_CF)|((a<b+ (uint32_t)cf)?F_CF:0)); break;
    case 4: r=a&b; c->flags&=~(F_CF|F_OF); break;
    case 5: case 7: r=a-b; c->flags=(uint16_t)((c->flags&~F_CF)|(a<b?F_CF:0)); break;
    default: r=a^b; c->flags&=~(F_CF|F_OF); break;
    }
    c->flags&=~(F_ZF|F_SF|F_PF);
    if(!r)c->flags|=F_ZF; if(r>>31)c->flags|=F_SF;
    if(!__builtin_parity(r&0xFF))c->flags|=F_PF;
    return r;
}
static uint8_t *reg8(Cpu *c, int index)
{
    switch (index & 7) {
    case 0: return &c->ax.b.l;
    case 1: return &c->cx.b.l;
    case 2: return &c->dx.b.l;
    case 3: return &c->bx.b.l;
    case 4: return &c->ax.b.h;
    case 5: return &c->cx.b.h;
    case 6: return &c->dx.b.h;
    default: return &c->bx.b.h;
    }
}

static uint16_t *sreg(Cpu *c, int index)
{
    switch (index & 7) {
    case 0: return &c->es;
    case 1: return &c->cs;
    case 2: return &c->ss;
    case 4: return &c->fs;
    case 5: return &c->gs;
    default: return &c->ds;
    }
}

static uint16_t data_segment(Cpu *c, Decode *d)
{
    return d->segment_override ? d->override : c->ds;
}

static void decode_modrm(Cpu *c, Decode *d)
{
    d->modrm = fetch8(c, d);
    d->mod = d->modrm >> 6;
    d->reg = (d->modrm >> 3) & 7;
    d->rm = d->modrm & 7;
    if (d->mod == 3) return;
    uint16_t offset = 0;
    int stack = 0;
    switch (d->rm) {
    case 0: offset = (uint16_t)(c->bx.x + c->si); break;
    case 1: offset = (uint16_t)(c->bx.x + c->di); break;
    case 2: offset = (uint16_t)(c->bp + c->si); stack = 1; break;
    case 3: offset = (uint16_t)(c->bp + c->di); stack = 1; break;
    case 4: offset = c->si; break;
    case 5: offset = c->di; break;
    case 6:
        if (d->mod == 0) {
            offset = fetch16(c, d);
        } else {
            offset = c->bp;
            stack = 1;
        }
        break;
    default: offset = c->bx.x; break;
    }
    if (d->mod == 1) offset = (uint16_t)(offset + (int8_t)fetch8(c, d));
    if (d->mod == 2) offset = (uint16_t)(offset + fetch16(c, d));
    d->ea_off = offset;
    d->ea_seg = d->segment_override ? d->override : (stack ? c->ss : c->ds);
}

static uint8_t get_rm8(Cpu *c, Decode *d)
{
    return d->mod == 3 ? *reg8(c, d->rm) : rd8(c, d->ea_seg, d->ea_off);
}

static uint16_t get_rm16(Cpu *c, Decode *d)
{
    return d->mod == 3 ? *reg16(c, d->rm) : rd16(c, d->ea_seg, d->ea_off);
}

static void set_rm8(Cpu *c, Decode *d, uint8_t value)
{
    if (d->mod == 3) {
        *reg8(c, d->rm) = value;
    } else {
        wr8(c, d->ea_seg, d->ea_off, value);
    }
}

static void set_rm16(Cpu *c, Decode *d, uint16_t value)
{
    if (d->mod == 3) {
        *reg16(c, d->rm) = value;
    } else {
        wr16(c, d->ea_seg, d->ea_off, value);
    }
}

static uint8_t alu8(Cpu *c, int op, uint8_t a, uint8_t b)
{
    switch (op) {
    case 0: return alu_add8(c, a, b);
    case 1: return alu_or8(c, a, b);
    case 2: return alu_adc8(c, a, b);
    case 3: return alu_sbb8(c, a, b);
    case 4: return alu_and8(c, a, b);
    case 5: return alu_sub8(c, a, b);
    case 6: return alu_xor8(c, a, b);
    default: alu_sub8(c, a, b); return a;
    }
}

static uint16_t alu16(Cpu *c, int op, uint16_t a, uint16_t b)
{
    switch (op) {
    case 0: return alu_add16(c, a, b);
    case 1: return alu_or16(c, a, b);
    case 2: return alu_adc16(c, a, b);
    case 3: return alu_sbb16(c, a, b);
    case 4: return alu_and16(c, a, b);
    case 5: return alu_sub16(c, a, b);
    case 6: return alu_xor16(c, a, b);
    default: alu_sub16(c, a, b); return a;
    }
}

static uint8_t shift8(Cpu *c, int op, uint8_t a, uint8_t count)
{
    switch (op) {
    case 0: return alu_rol8(c, a, count);
    case 1: return alu_ror8(c, a, count);
    case 2: return alu_rcl8(c, a, count);
    case 3: return alu_rcr8(c, a, count);
    case 5: return alu_shr8(c, a, count);
    case 7: return alu_sar8(c, a, count);
    default: return alu_shl8(c, a, count);
    }
}

static uint16_t shift16(Cpu *c, int op, uint16_t a, uint8_t count)
{
    switch (op) {
    case 0: return alu_rol16(c, a, count);
    case 1: return alu_ror16(c, a, count);
    case 2: return alu_rcl16(c, a, count);
    case 3: return alu_rcr16(c, a, count);
    case 5: return alu_shr16(c, a, count);
    case 7: return alu_sar16(c, a, count);
    default: return alu_shl16(c, a, count);
    }
}

static int condition(Cpu *c, int code)
{
    int result;
    switch (code >> 1) {
    case 0: result = FLAG_OF(c); break;
    case 1: result = FLAG_CF(c); break;
    case 2: result = FLAG_ZF(c); break;
    case 3: result = FLAG_CF(c) || FLAG_ZF(c); break;
    case 4: result = FLAG_SF(c); break;
    case 5: result = FLAG_PF(c); break;
    case 6: result = FLAG_SF(c) != FLAG_OF(c); break;
    default: result = FLAG_ZF(c) || FLAG_SF(c) != FLAG_OF(c); break;
    }
    return (code & 1) ? !result : result;
}

/* One string instruction step; returns 0 when a REPE/REPNE condition ends the loop. */
static void string_op(Cpu *c, Decode *d, uint8_t op)
{
    int wide = op & 1;
    int size = d->op32 && wide ? 4 : wide ? 2 : 1;
    int step = (c->flags & F_DF) ? -size : size;
    int compare = op == 0xA6 || op == 0xA7 || op == 0xAE || op == 0xAF;
    for (;;) {
        if (d->rep && c->cx.x == 0) return;
        if (d->rep) c->icount++;
        uint16_t source_seg = data_segment(c, d);
        switch (op) {
        case 0xA4: wr8(c, c->es, c->di, rd8(c, source_seg, c->si)); c->si += step; c->di += step; break;
        case 0xA5: if (size==4) { wr16(c,c->es,c->di,rd16(c,source_seg,c->si)); wr16(c,c->es,(uint16_t)(c->di+2),rd16(c,source_seg,(uint16_t)(c->si+2))); }
            else wr16(c, c->es, c->di, rd16(c, source_seg, c->si)); c->si += step; c->di += step; break;
        case 0xA6: alu_sub8(c, rd8(c, source_seg, c->si), rd8(c, c->es, c->di)); c->si += step; c->di += step; break;
        case 0xA7: alu_sub16(c, rd16(c, source_seg, c->si), rd16(c, c->es, c->di)); c->si += step; c->di += step; break;
        case 0xAA: wr8(c, c->es, c->di, c->ax.b.l); c->di += step; break;
        case 0xAB: wr16(c, c->es, c->di, c->ax.x); if(size==4) wr16(c,c->es,(uint16_t)(c->di+2),c->axh); c->di += step; break;
        case 0xAC: c->ax.b.l = rd8(c, source_seg, c->si); c->si += step; break;
        case 0xAD: c->ax.x = rd16(c, source_seg, c->si); if(size==4) c->axh=rd16(c,source_seg,(uint16_t)(c->si+2)); c->si += step; break;
        case 0xAE: alu_sub8(c, c->ax.b.l, rd8(c, c->es, c->di)); c->di += step; break;
        case 0xAF: alu_sub16(c, c->ax.x, rd16(c, c->es, c->di)); c->di += step; break;
        case 0x6E: rt_out8(c, c->dx.x, rd8(c, source_seg, c->si)); c->si += step; break;
        case 0x6F: rt_out16(c, c->dx.x, rd16(c, source_seg, c->si)); c->si += step; break;
        case 0x6C: wr8(c, c->es, c->di, rt_in8(c, c->dx.x)); c->di += step; break;
        default: wr16(c, c->es, c->di, rt_in16(c, c->dx.x)); c->di += step; break;
        }
        if (!d->rep) return;
        c->cx.x--;
        if (compare) {
            if (d->rep == 0xF3 && !FLAG_ZF(c)) return;
            if (d->rep == 0xF2 && FLAG_ZF(c)) return;
        }
    }
}

static void interp_daa(Cpu *c, int subtract)
{
    uint8_t old = c->ax.b.l;
    int carry = FLAG_CF(c);
    uint16_t flags = c->flags & ~(F_CF | F_AF);
    if ((old & 0x0F) > 9 || (c->flags & F_AF)) {
        c->ax.b.l = (uint8_t)(subtract ? c->ax.b.l - 6 : c->ax.b.l + 6);
        flags |= F_AF;
        if (subtract ? old < 6 : old > 0xF9) carry = 1;
    }
    if (old > 0x99 || carry) {
        c->ax.b.l = (uint8_t)(subtract ? c->ax.b.l - 0x60 : c->ax.b.l + 0x60);
        flags |= F_CF;
    }
    c->flags = flags;
    uint8_t v = c->ax.b.l;
    c->flags &= ~(F_ZF | F_SF | F_PF);
    if (!v) c->flags |= F_ZF;
    if (v & 0x80) c->flags |= F_SF;
    if (!__builtin_parity(v)) c->flags |= F_PF;
}

static void set_szp8_flags(Cpu *c, uint8_t v)
{
    c->flags &= ~(F_ZF | F_SF | F_PF);
    if (!v) c->flags |= F_ZF;
    if (v & 0x80) c->flags |= F_SF;
    if (!__builtin_parity(v)) c->flags |= F_PF;
}

static struct { uint16_t cs, ip, ax, bx, cx, dx, ds, es, ss, sp, si, di; uint8_t op; } trace_ring[8192];
/* BATTLEEU_PC_HIST=1: per-IP instruction histogram (debug, cs-agnostic
 * top list printed at exit) -- locates busy loops in interpreted
 * EMS modules where no module name exists. */
static uint64_t pc_hist[65536];
static int pc_hist_on = -1;
static void pc_hist_dump(void)
{
    for (int rank = 0; rank < 24; rank++) {
        uint64_t best = 0; int bi = -1;
        for (int i = 0; i < 65536; i++)
            if (pc_hist[i] > best) { best = pc_hist[i]; bi = i; }
        if (bi < 0 || !best) break;
        rt_log("pc_hist ip %04x count %llu", bi, (unsigned long long)best);
        pc_hist[bi] = 0;
    }
}
static unsigned trace_ring_pos;
static void unsupported(Cpu *c, uint16_t ip, uint8_t op)
{
    for (unsigned i = 0; i < 8192; i++) {
        unsigned j = (trace_ring_pos + i) & 8191;
        if (trace_ring[j].cs || trace_ring[j].ip)
            rt_log("ring %04x:%04x op %02x ax %04x bx %04x cx %04x dx %04x ds %04x es %04x ss:sp %04x:%04x",
                   trace_ring[j].cs, trace_ring[j].ip, trace_ring[j].op, trace_ring[j].ax,
                   trace_ring[j].bx, trace_ring[j].cx, trace_ring[j].dx, trace_ring[j].ds,
                   trace_ring[j].es, trace_ring[j].ss, trace_ring[j].sp);
            rt_log("ring2 si %04x di %04x", trace_ring[j].si, trace_ring[j].di);
    }
    rt_fatal("interpreter: unsupported instruction %02x %02x %02x %02x %02x at %04x:%04x ax=%04x bx=%04x cx=%04x dx=%04x si=%04x di=%04x ds=%04x es=%04x", op, rd8(c,c->cs,(uint16_t)(ip+1)), rd8(c,c->cs,(uint16_t)(ip+2)), rd8(c,c->cs,(uint16_t)(ip+3)), rd8(c,c->cs,(uint16_t)(ip+4)), c->cs, ip, c->ax.x,c->bx.x,c->cx.x,c->dx.x,c->si,c->di,c->ds,c->es);
}

/* A call from interpreted code: to the recompiled function when there is one, else interpreted. */
static void interpreted_call_near(Cpu *c, uint16_t target)
{
    RtFunc func = c->module ? rt_find_function(c->module, (uint16_t)(c->cs - c->load_seg), target) : 0;
    if (func) {
        func(c);
    } else {
        rt_interpret(c, target);
    }
}

/* The interpreted function has returned when SP is above its entry SP on the same stack (a handler can switch to
 * its own stack, such as PMD's). */
/* Signed difference: AIR's STA stack sits near SP=0, PUSHA wraps
 * SP below zero; unsigned compare then falsely reports left-frame. */
#define LEFT_FRAME() (c->ss == entry_ss && (int16_t)(c->sp - entry_sp) > 0)

void rt_interpret(Cpu *c, uint16_t ip)
{
    uint16_t entry_sp = c->sp;
    uint16_t entry_ss = c->ss;
    /* Phase 4A: explicit SS:SP reset (script battle handler jmp to the
     * battle-exit path, which resets SS:SP to the initial stack before
     * exit cleanup) starts a new frame base; otherwise the first retf
     * after the reset lifts SP above entry SP and LEFT_FRAME unwraps
     * RPG without DOS exit/vector restore, crashing FIG. */
    int stack_reset = 0;
    uint16_t entry_cs = c->cs;
    const RtModule *entry_module = c->module;
    uint16_t entry_load = c->load_seg;
    for (;;) {
        /* PM2 (2026-12-13): guest INT 8 handler chains to the old
         * BIOS handler by pushf/push cs/push ax + retf to
         * F000:0120.  RETF only set cs, so the interpreter walked
         * F000 zeros forever.  Dispatch BIOS stubs here. */
        if (c->cs == 0xF000) {
            if (getenv("BATTLEEU_DEBUG_LEFT")) rt_log("F000 dispatch %04x sp %04x entry_sp %04x ss %04x entry_ss %04x", ip, c->sp, entry_sp, c->ss, entry_ss);
            rt_call_far(c, 0xF000, ip);
            if (getenv("BATTLEEU_DEBUG_LEFT")) rt_log("F000 returned ret %04x:%04x sp %04x entry_sp %04x", c->ret_cs, c->ret_ip, c->sp, entry_sp);
            if (LEFT_FRAME()) return;
            c->cs = c->ret_cs;
            ip = c->ret_ip;
            continue;
        }
        Decode d = {.ip = ip};
        uint16_t start = ip;
        uint8_t op;
        for (;;) {
            op = fetch8(c, &d);
            if (op == 0x26 || op == 0x2E || op == 0x36 || op == 0x3E || op == 0x64 || op == 0x65) {
                d.segment_override = 1;
                d.override = op == 0x64 ? c->fs : op == 0x65 ? c->gs : *sreg(c, (op >> 3) & 3);
            } else if (op == 0x66) {
                d.op32 = 1;
            } else if (op == 0xF2 || op == 0xF3) {
                d.rep = op;
            } else if (op != 0xF0) {
                break;
            }
        }
        c->icount++;
        /* AIR pacing (2026-12-13, Chang: too fast / music
         * broken): sync of the EVILAND fix.  Interpreted stretches
         * only polled at backward jumps, so long call-heavy runs
         * overshot frame/timer deadlines: audio rendered in late
         * bursts (queue starve =斷音) and guest logic burst past
         * realtime.  Poll on a fixed instruction cadence; the
         * check is one counter + compare, rt_poll_events only
         * runs when a deadline is actually due. */
        {
            static unsigned poll_cadence;
            if (++poll_cadence >= 2048) {
                poll_cadence = 0;
                { static long long ring_at = -2;
                  if (ring_at == -2) { const char *e = getenv("BATTLEEU_RING_ICOUNT"); ring_at = e ? atoll(e) : -1; }
                  if (ring_at > 0 && (long long)c->icount >= ring_at) unsupported(c, start, op); }
                if (c->icount >= rt_next_check_icount || rt_interrupt_waiting)
                    rt_poll_events(c);
            }
        }
        if (c->cs == 0xF000 && getenv("BATTLEEU_TRAP_F000")) unsupported(c, start, op);
        if (pc_hist_on < 0) { pc_hist_on = getenv("BATTLEEU_PC_HIST") != NULL; if (pc_hist_on) atexit(pc_hist_dump); }
        if (pc_hist_on) pc_hist[start]++;
        trace_ring[trace_ring_pos & 8191] = (typeof(trace_ring[0])){c->cs, start, c->ax.x, c->bx.x, c->cx.x, c->dx.x, c->ds, c->es, c->ss, c->sp, c->si, c->di, op};
        trace_ring_pos++;
        /* Cache the getenv -- per-instruction getenv cost ~69 ns,
         * comparable to the whole interpreted instruction (PEVIL fix7).
         * BATTLEEU_TRACE_MODULE=NAME logs every interpreted instruction of
         * that module (PEVIL's BATTLEEU_TRACE_PLAY/PLAY special case,
         * generalised; the value "1" traces every module). */
        static const char *trace_module;
        static int trace_checked;
        if (!trace_checked) { trace_checked = 1; trace_module = getenv("BATTLEEU_TRACE_MODULE"); }
        if (trace_module && (strcmp(trace_module, "1") == 0 || (entry_module && strcmp(trace_module, entry_module->name) == 0))) {
            rt_log("%s %04x:%04x op %02x ax %04x bx %04x cx %04x dx %04x ds %04x es %04x ss:sp %04x:%04x",
                   entry_module ? entry_module->name : "-", c->cs, start, op, c->ax.x, c->bx.x, c->cx.x, c->dx.x, c->ds, c->es, c->ss, c->sp);
        }
        uint16_t next;
        switch (op) {
        case 0x00: case 0x08: case 0x10: case 0x18: case 0x20: case 0x28: case 0x30: case 0x38:
            decode_modrm(c, &d);
            {
                uint8_t r = alu8(c, op >> 3, get_rm8(c, &d), *reg8(c, d.reg));
                if (op != 0x38) set_rm8(c, &d, r);
            }
            break;
        case 0x01: case 0x09: case 0x11: case 0x19: case 0x21: case 0x29: case 0x31: case 0x39:
            decode_modrm(c, &d);
            {
                if (d.op32) { uint32_t r = alu32(c, op >> 3, get_rm32(c, &d), get_reg32(c, d.reg));
                    if (op != 0x39) set_rm32(c, &d, r); }
                else { uint16_t r = alu16(c, op >> 3, get_rm16(c, &d), *reg16(c, d.reg));
                    if (op != 0x39) set_rm16(c, &d, r); }
            }
            break;
        case 0x02: case 0x0A: case 0x12: case 0x1A: case 0x22: case 0x2A: case 0x32: case 0x3A:
            decode_modrm(c, &d);
            {
                uint8_t r = alu8(c, op >> 3, *reg8(c, d.reg), get_rm8(c, &d));
                if (op != 0x3A) *reg8(c, d.reg) = r;
            }
            break;
        case 0x03: case 0x0B: case 0x13: case 0x1B: case 0x23: case 0x2B: case 0x33: case 0x3B:
            decode_modrm(c, &d);
            {
                if (d.op32) { uint32_t r = alu32(c, op >> 3, get_reg32(c, d.reg), get_rm32(c, &d));
                    if (op != 0x3B) set_reg32(c, d.reg, r); }
                else { uint16_t r = alu16(c, op >> 3, *reg16(c, d.reg), get_rm16(c, &d));
                    if (op != 0x3B) *reg16(c, d.reg) = r; }
            }
            break;
        case 0x04: case 0x0C: case 0x14: case 0x1C: case 0x24: case 0x2C: case 0x34: case 0x3C: {
            uint8_t r = alu8(c, op >> 3, c->ax.b.l, fetch8(c, &d));
            if (op != 0x3C) c->ax.b.l = r;
            break;
        }
        case 0x05: case 0x0D: case 0x15: case 0x1D: case 0x25: case 0x2D: case 0x35: case 0x3D: {
            if (d.op32) { uint32_t imm = fetch16(c,&d) | ((uint32_t)fetch16(c,&d)<<16);
                uint32_t r = alu32(c, op >> 3, get_reg32(c,0), imm);
                if (op != 0x3D) set_reg32(c, 0, r); }
            else { uint16_t r = alu16(c, op >> 3, c->ax.x, fetch16(c, &d));
                if (op != 0x3D) c->ax.x = r; }
            break;
        }
        case 0x06: case 0x0E: case 0x16: case 0x1E:
            push16(c, *sreg(c, op >> 3));
            break;
        case 0x07: case 0x17: case 0x1F:
            *sreg(c, op >> 3) = pop16(c);
            break;
        case 0x27: interp_daa(c, 0); break;
        case 0x2F: interp_daa(c, 1); break;
        case 0x37: case 0x3F: {
            int subtract = op == 0x3F;
            if ((c->ax.b.l & 0x0F) > 9 || (c->flags & F_AF)) {
                c->ax.b.l = (uint8_t)(subtract ? c->ax.b.l - 6 : c->ax.b.l + 6);
                c->ax.b.h = (uint8_t)(subtract ? c->ax.b.h - 1 : c->ax.b.h + 1);
                c->flags |= F_AF | F_CF;
            } else {
                c->flags &= ~(F_AF | F_CF);
            }
            c->ax.b.l &= 0x0F;
            break;
        }
        case 0x40: case 0x41: case 0x42: case 0x43: case 0x44: case 0x45: case 0x46: case 0x47:
            if (d.op32) set_reg32(c, op, alu32(c,0,get_reg32(c,op),1)); else *reg16(c, op) = alu_inc16(c, *reg16(c, op));
            break;
        case 0x48: case 0x49: case 0x4A: case 0x4B: case 0x4C: case 0x4D: case 0x4E: case 0x4F:
            if (d.op32) set_reg32(c, op, alu32(c,5,get_reg32(c,op),1)); else *reg16(c, op) = alu_dec16(c, *reg16(c, op));
            break;
        case 0x50: case 0x51: case 0x52: case 0x53: case 0x54: case 0x55: case 0x56: case 0x57:
            if (d.op32) { uint32_t v=get_reg32(c,op); push16(c,(uint16_t)(v>>16)); push16(c,(uint16_t)v); }
            else push16(c, *reg16(c, op));
            break;
        case 0x58: case 0x59: case 0x5A: case 0x5B: case 0x5C: case 0x5D: case 0x5E: case 0x5F:
            if (d.op32) { uint32_t v=pop16(c); v|=((uint32_t)pop16(c))<<16; set_reg32(c,op,v); }
            else *reg16(c, op) = pop16(c);
            break;
        case 0x60: op_pusha(c); break;
        case 0x61: op_popa(c); break;
        case 0x68: push16(c, fetch16(c, &d)); break;
        case 0x6A: push16(c, (uint16_t)(int8_t)fetch8(c, &d)); break;
        case 0x69: case 0x6B:
            decode_modrm(c, &d);
            {
                if (d.op32) {
                    uint32_t a = get_rm32(c, &d);
                    uint32_t b = op == 0x69 ? (fetch16(c,&d) | ((uint32_t)fetch16(c,&d)<<16))
                                            : (uint32_t)(int32_t)(int8_t)fetch8(c, &d);
                    set_reg32(c, d.reg, a * b);
                } else {
                    uint16_t a = get_rm16(c, &d);
                    uint16_t b = op == 0x69 ? fetch16(c, &d) : (uint16_t)(int8_t)fetch8(c, &d);
                    *reg16(c, d.reg) = op_imul_trunc16(c, a, b);
                }
            }
            break;
        case 0x6C: case 0x6D: case 0x6E: case 0x6F:
        case 0xA4: case 0xA5: case 0xA6: case 0xA7: case 0xAA: case 0xAB: case 0xAC: case 0xAD: case 0xAE: case 0xAF:
            string_op(c, &d, op);
            break;
        case 0x0F: { /* 386 two-byte opcodes (AIR STA/ATT use them) */
            uint8_t op2 = fetch8(c, &d);
            if (op2 >= 0x80 && op2 <= 0x8F) { /* Jcc rel16 */
                int16_t displacement = (int16_t)fetch16(c, &d);
                if (condition(c, op2 & 0x0F)) {
                    d.ip = (uint16_t)(d.ip + displacement);
                    if (displacement < 0) rt_poll_loop(c, d.ip);
                }
            } else if (op2 == 0xB6 || op2 == 0xB7 || op2 == 0xBE || op2 == 0xBF) {
                decode_modrm(c, &d);
                uint16_t v = (op2 & 1) ? get_rm16(c, &d) : get_rm8(c, &d);
                if (op2 >= 0xBE) v = (op2 & 1) ? v : (uint16_t)(int8_t)v;
                *reg16(c, d.reg) = v;
            } else if (op2 == 0xAF) { /* IMUL r16, r/m16 */
                decode_modrm(c, &d);
                *reg16(c, d.reg) = op_imul_trunc16(c, *reg16(c, d.reg), get_rm16(c, &d));
            } else if (op2 == 0xA0 || op2 == 0xA1 || op2 == 0xA8 || op2 == 0xA9) {
                uint16_t *seg = (op2 & 8) ? &c->gs : &c->fs;
                if (op2 & 1) *seg = pop16(c); else push16(c, *seg);
            } else if (op2 == 0xB2 || op2 == 0xB4 || op2 == 0xB5) { /* LSS/LFS/LGS */
                decode_modrm(c, &d);
                *reg16(c, d.reg) = rd16(c, d.ea_seg, d.ea_off);
                uint16_t segv = rd16(c, d.ea_seg, (uint16_t)(d.ea_off + 2));
                if (op2 == 0xB2) { c->ss = segv; stack_reset = 1; }
                else if (op2 == 0xB4) c->fs = segv; else c->gs = segv;
            } else if (op2 == 0x20 || op2 == 0x21 || op2 == 0x22 || op2 == 0x23) {
                /* MOV r32,CRn/DRn and reverse (PM CPU detection).
                 * Real mode: CR0 PE=0, ET=1; writes ignored. */
                decode_modrm(c, &d);
                if (op2 == 0x20 || op2 == 0x21)
                    set_reg32(c, d.rm, (op2 == 0x20 && d.reg == 0) ? 0x10u : 0u);
            } else if (op2 >= 0x90 && op2 <= 0x9F) { /* SETcc r/m8 */
                decode_modrm(c, &d);
                set_rm8(c, &d, condition(c, op2 & 0x0F) ? 1 : 0);
            } else {
                unsupported(c, (uint16_t)(d.ip - 2), 0x0F);
            }
            break;
        }
        case 0x70: case 0x71: case 0x72: case 0x73: case 0x74: case 0x75: case 0x76: case 0x77:
        case 0x78: case 0x79: case 0x7A: case 0x7B: case 0x7C: case 0x7D: case 0x7E: case 0x7F: {
            int8_t displacement = (int8_t)fetch8(c, &d);
            if (condition(c, op & 0x0F)) {
                d.ip = (uint16_t)(d.ip + displacement);
                if (displacement < 0) rt_poll_loop(c, d.ip);
            }
            break;
        }
        case 0x80: case 0x82: case 0x83: case 0x81:
            decode_modrm(c, &d);
            if (op == 0x81 && d.op32) {
                uint32_t imm = fetch16(c,&d) | ((uint32_t)fetch16(c,&d)<<16);
                uint32_t r = alu32(c, d.reg, get_rm32(c, &d), imm);
                if (d.reg != 7) set_rm32(c, &d, r);
            } else if (op == 0x83 && d.op32) {
                uint32_t imm = (uint32_t)(int32_t)(int8_t)fetch8(c, &d);
                uint32_t r = alu32(c, d.reg, get_rm32(c, &d), imm);
                if (d.reg != 7) set_rm32(c, &d, r);
            } else if (op == 0x81) {
                uint16_t imm = fetch16(c, &d);
                uint16_t r = alu16(c, d.reg, get_rm16(c, &d), imm);
                if (d.reg != 7) set_rm16(c, &d, r);
            } else if (op == 0x83) {
                uint16_t imm = (uint16_t)(int8_t)fetch8(c, &d);
                uint16_t r = alu16(c, d.reg, get_rm16(c, &d), imm);
                if (d.reg != 7) set_rm16(c, &d, r);
            } else {
                uint8_t imm = fetch8(c, &d);
                uint8_t r = alu8(c, d.reg, get_rm8(c, &d), imm);
                if (d.reg != 7) set_rm8(c, &d, r);
            }
            break;
        case 0x84: decode_modrm(c, &d); alu_and8(c, get_rm8(c, &d), *reg8(c, d.reg)); break;
        case 0x85: decode_modrm(c, &d); if (d.op32) alu32(c,4,get_rm32(c,&d),get_reg32(c,d.reg)); else alu_and16(c, get_rm16(c, &d), *reg16(c, d.reg)); break;
        case 0x86:
            decode_modrm(c, &d);
            {
                uint8_t t = get_rm8(c, &d);
                set_rm8(c, &d, *reg8(c, d.reg));
                *reg8(c, d.reg) = t;
            }
            break;
        case 0x87:
            decode_modrm(c, &d);
            {
                if (d.op32) { uint32_t t=get_rm32(c,&d); set_rm32(c,&d,get_reg32(c,d.reg)); set_reg32(c,d.reg,t); }
                else { uint16_t t = get_rm16(c, &d);
                set_rm16(c, &d, *reg16(c, d.reg));
                *reg16(c, d.reg) = t; }
            }
            break;
        case 0x88: decode_modrm(c, &d); set_rm8(c, &d, *reg8(c, d.reg)); break;
        case 0x89:
            decode_modrm(c, &d); if (d.op32) set_rm32(c,&d,get_reg32(c,d.reg)); else set_rm16(c, &d, *reg16(c, d.reg));
            if (stack_reset && d.mod == 3 && d.rm == 4) {
                entry_ss = c->ss; entry_sp = c->sp; stack_reset = 0;
            }
            break;
        case 0x8A: decode_modrm(c, &d); *reg8(c, d.reg) = get_rm8(c, &d); break;
        case 0x8B:
            decode_modrm(c, &d); if (d.op32) set_reg32(c,d.reg,get_rm32(c,&d)); else *reg16(c, d.reg) = get_rm16(c, &d);
            if (stack_reset && d.reg == 4) { /* mov sp, ... */
                entry_ss = c->ss; entry_sp = c->sp; stack_reset = 0;
            }
            break;
        case 0x8C: decode_modrm(c, &d); set_rm16(c, &d, *sreg(c, d.reg)); break;
        case 0x8D: decode_modrm(c, &d); *reg16(c, d.reg) = d.ea_off; break;
        case 0x8E:
            decode_modrm(c, &d);
            if (d.reg == 1) unsupported(c, start, op);
            *sreg(c, d.reg) = get_rm16(c, &d);
            if (d.reg == 2) stack_reset = 1; /* mov ss, ... */
            break;
        case 0x8F: {
            uint16_t value = pop16(c);
            decode_modrm(c, &d);
            set_rm16(c, &d, value);
            break;
        }
        case 0x90: break;
        case 0x91: case 0x92: case 0x93: case 0x94: case 0x95: case 0x96: case 0x97: {
            uint16_t t = c->ax.x;
            c->ax.x = *reg16(c, op);
            *reg16(c, op) = t;
            break;
        }
        case 0x98: op_cbw(c); break;
        case 0x99: op_cwd(c); break;
        case 0x9A: {
            uint16_t offset = fetch16(c, &d);
            uint16_t segment = fetch16(c, &d);
            uint16_t caller_cs = c->cs;
            push16(c, c->cs);
            push16(c, d.ip);
            rt_call_far(c, segment, offset);
            c->cs = caller_cs;
            if (LEFT_FRAME()) return;
            c->cs = c->ret_cs;
            d.ip = c->ret_ip;
            break;
        }
        case 0x9B: break;
        case 0x9C: op_pushf(c); break;
        case 0x9D: op_popf(c); rt_poll_interrupts(c); break;
        case 0x9E: op_sahf(c); break;
        case 0x9F: op_lahf(c); break;
        case 0xA0: c->ax.b.l = rd8(c, data_segment(c, &d), fetch16(c, &d)); break;
        case 0xA1: { uint16_t a=fetch16(c,&d); if(d.op32) set_reg32(c,0, rd16(c,data_segment(c,&d),a)|((uint32_t)rd16(c,data_segment(c,&d),(uint16_t)(a+2))<<16)); else c->ax.x = rd16(c, data_segment(c, &d), a); break; }
        case 0xA2: wr8(c, data_segment(c, &d), fetch16(c, &d), c->ax.b.l); break;
        case 0xA3: { uint16_t a=fetch16(c,&d); wr16(c, data_segment(c, &d), a, c->ax.x); if(d.op32) wr16(c,data_segment(c,&d),(uint16_t)(a+2),c->axh); break; }
        case 0xA8: alu_and8(c, c->ax.b.l, fetch8(c, &d)); break;
        case 0xA9: if(d.op32){uint32_t imm=fetch16(c,&d)|((uint32_t)fetch16(c,&d)<<16); alu32(c,4,get_reg32(c,0),imm);} else alu_and16(c, c->ax.x, fetch16(c, &d)); break;
        case 0xB0: case 0xB1: case 0xB2: case 0xB3: case 0xB4: case 0xB5: case 0xB6: case 0xB7:
            *reg8(c, op) = fetch8(c, &d);
            break;
        case 0xB8: case 0xB9: case 0xBA: case 0xBB: case 0xBC: case 0xBD: case 0xBE: case 0xBF:
            if (d.op32) { uint32_t v=fetch16(c,&d)|((uint32_t)fetch16(c,&d)<<16); set_reg32(c,op,v); }
            else *reg16(c, op) = fetch16(c, &d);
            break;
        case 0xC0: case 0xC1: case 0xD0: case 0xD1: case 0xD2: case 0xD3:
            decode_modrm(c, &d);
            {
                uint8_t count = (op == 0xC0 || op == 0xC1) ? fetch8(c, &d) : (op <= 0xD1 ? 1 : c->cx.b.l);
                if (op & 1) {
                    set_rm16(c, &d, shift16(c, d.reg, get_rm16(c, &d), count));
                } else {
                    set_rm8(c, &d, shift8(c, d.reg, get_rm8(c, &d), count));
                }
            }
            break;
        case 0xC2: case 0xC3: {
            uint16_t extra = op == 0xC2 ? fetch16(c, &d) : 0;
            c->ret_ip = pop16(c);
            c->sp += extra;
            if (LEFT_FRAME()) return;
            d.ip = c->ret_ip;
            break;
        }
        case 0xC4: case 0xC5:
            decode_modrm(c, &d);
            *reg16(c, d.reg) = rd16(c, d.ea_seg, d.ea_off);
            if (op == 0xC4) {
                c->es = rd16(c, d.ea_seg, (uint16_t)(d.ea_off + 2));
            } else {
                c->ds = rd16(c, d.ea_seg, (uint16_t)(d.ea_off + 2));
            }
            break;
        case 0xC6: decode_modrm(c, &d); set_rm8(c, &d, fetch8(c, &d)); break;
        case 0xC7: decode_modrm(c, &d); if(d.op32){uint32_t v=fetch16(c,&d)|((uint32_t)fetch16(c,&d)<<16); set_rm32(c,&d,v);} else set_rm16(c, &d, fetch16(c, &d)); break;
        case 0xC8: {
            uint16_t size = fetch16(c, &d);
            uint8_t level = fetch8(c, &d);
            op_enter(c, size, level);
            break;
        }
        case 0xC9: c->sp = c->bp; c->bp = pop16(c); break;
        case 0xCA: case 0xCB: {
            uint16_t extra = op == 0xCA ? fetch16(c, &d) : 0;
            c->ret_ip = pop16(c);
            c->ret_cs = pop16(c);
            c->sp += extra;
            if (LEFT_FRAME()) return;
            c->cs = c->ret_cs;
            d.ip = c->ret_ip;
            break;
        }
        case 0xCC: case 0xCD: case 0xCE: {
            uint8_t number = op == 0xCC ? 3 : op == 0xCD ? fetch8(c, &d) : 4;
            if (op == 0xCE && !FLAG_OF(c)) break;
            rt_int(c, number);
            break;
        }
        case 0xCF:
            c->ret_ip = pop16(c);
            c->ret_cs = pop16(c);
            c->flags = pop16(c);
            if (LEFT_FRAME()) return;
            c->cs = c->ret_cs;
            d.ip = c->ret_ip;
            break;
        case 0xD4: {
            uint8_t base = fetch8(c, &d);
            if (!base) rt_fatal("interpreter: AAM 0 at %04x:%04x", c->cs, start);
            c->ax.b.h = c->ax.b.l / base;
            c->ax.b.l = c->ax.b.l % base;
            set_szp8_flags(c, c->ax.b.l);
            break;
        }
        case 0xD5: {
            uint8_t base = fetch8(c, &d);
            c->ax.b.l = (uint8_t)(c->ax.b.h * base + c->ax.b.l);
            c->ax.b.h = 0;
            set_szp8_flags(c, c->ax.b.l);
            break;
        }
        case 0xD7: {
            uint16_t segment = data_segment(c, &d);
            c->ax.b.l = rd8(c, segment, (uint16_t)(c->bx.x + c->ax.b.l));
            break;
        }
        case 0xE0: case 0xE1: case 0xE2: {
            int8_t displacement = (int8_t)fetch8(c, &d);
            c->cx.x--;
            int taken = c->cx.x != 0;
            if (op == 0xE0) taken = taken && !FLAG_ZF(c);
            if (op == 0xE1) taken = taken && FLAG_ZF(c);
            if (taken) {
                d.ip = (uint16_t)(d.ip + displacement);
                if (displacement < 0) rt_poll_loop(c, d.ip);
            }
            break;
        }
        case 0xE3: {
            int8_t displacement = (int8_t)fetch8(c, &d);
            if (c->cx.x == 0) d.ip = (uint16_t)(d.ip + displacement);
            break;
        }
        case 0xE4: c->ax.b.l = rt_in8(c, fetch8(c, &d)); break;
        case 0xE5: c->ax.x = rt_in16(c, fetch8(c, &d)); break;
        case 0xE6: rt_out8(c, fetch8(c, &d), c->ax.b.l); break;
        case 0xE7: rt_out16(c, fetch8(c, &d), c->ax.x); break;
        case 0xEC: c->ax.b.l = rt_in8(c, c->dx.x); break;
        case 0xED: c->ax.x = rt_in16(c, c->dx.x); break;
        case 0xEE: rt_out8(c, c->dx.x, c->ax.b.l); break;
        case 0xEF: rt_out16(c, c->dx.x, c->ax.x); break;
        case 0xE8: {
            int16_t displacement = (int16_t)fetch16(c, &d);
            uint16_t target = (uint16_t)(d.ip + displacement);
            push16(c, d.ip);
            interpreted_call_near(c, target);
            if (getenv("BATTLEEU_DEBUG_LEFT")) rt_log("E8 at %04x ret %04x sp %04x entry_sp %04x ss %04x entry_ss %04x", start, c->ret_ip, c->sp, entry_sp, c->ss, entry_ss);
            if (LEFT_FRAME()) return;
            d.ip = c->ret_ip;
            break;
        }
        case 0xE9: case 0xEB: {
            int16_t displacement = op == 0xE9 ? (int16_t)fetch16(c, &d) : (int8_t)fetch8(c, &d);
            d.ip = (uint16_t)(d.ip + displacement);
            if (displacement < 0) rt_poll_loop(c, d.ip);
            break;
        }
        case 0xEA: {
            uint16_t offset = fetch16(c, &d);
            uint16_t segment = fetch16(c, &d);
            rt_jump_far(c, segment, offset);
            return;
        }
        case 0xF4: rt_halt(c); break;
        case 0xF5: c->flags ^= F_CF; break;
        case 0xF6: case 0xF7:
            decode_modrm(c, &d);
            if (op == 0xF6) {
                uint8_t v = get_rm8(c, &d);
                switch (d.reg) {
                case 0: case 1: alu_and8(c, v, fetch8(c, &d)); break;
                case 2: set_rm8(c, &d, (uint8_t)~v); break;
                case 3: set_rm8(c, &d, alu_neg8(c, v)); break;
                case 4: op_mul8(c, v); break;
                case 5: op_imul8(c, v); break;
                case 6: op_div8(c, v); break;
                default: op_idiv8(c, v); break;
                }
            } else {
                uint16_t v = get_rm16(c, &d);
                switch (d.reg) {
                case 0: case 1: alu_and16(c, v, fetch16(c, &d)); break;
                case 2: set_rm16(c, &d, (uint16_t)~v); break;
                case 3: set_rm16(c, &d, alu_neg16(c, v)); break;
                case 4: op_mul16(c, v); break;
                case 5: op_imul16(c, v); break;
                case 6: op_div16(c, v); break;
                default: op_idiv16(c, v); break;
                }
            }
            break;
        case 0xF8: c->flags &= ~F_CF; break;
        case 0xF9: c->flags |= F_CF; break;
        case 0xFA: c->flags &= ~F_IF; break;
        case 0xFB: c->flags |= F_IF; rt_poll_interrupts(c); break;
        case 0xFC: c->flags &= ~F_DF; break;
        case 0xFD: c->flags |= F_DF; break;
        case 0xFE:
            decode_modrm(c, &d);
            if (d.reg == 0) {
                set_rm8(c, &d, alu_inc8(c, get_rm8(c, &d)));
            } else if (d.reg == 1) {
                set_rm8(c, &d, alu_dec8(c, get_rm8(c, &d)));
            } else {
                unsupported(c, start, op);
            }
            break;
        case 0xFF:
            decode_modrm(c, &d);
            switch (d.reg) {
            case 0: if(d.op32) set_rm32(c,&d,alu32(c,0,get_rm32(c,&d),1)); else set_rm16(c, &d, alu_inc16(c, get_rm16(c, &d))); break;
            case 1: if(d.op32) set_rm32(c,&d,alu32(c,5,get_rm32(c,&d),1)); else set_rm16(c, &d, alu_dec16(c, get_rm16(c, &d))); break;
            case 2: {
                uint16_t target = get_rm16(c, &d);
                push16(c, d.ip);
                interpreted_call_near(c, target);
                if (LEFT_FRAME()) return;
                d.ip = c->ret_ip;
                break;
            }
            case 3: {
                uint16_t offset = rd16(c, d.ea_seg, d.ea_off);
                uint16_t segment = rd16(c, d.ea_seg, (uint16_t)(d.ea_off + 2));
                uint16_t caller_cs = c->cs;
                push16(c, c->cs);
                push16(c, d.ip);
                rt_call_far(c, segment, offset);
                c->cs = caller_cs;
                if (LEFT_FRAME()) return;
                c->cs = c->ret_cs;
                d.ip = c->ret_ip;
                break;
            }
            case 4: {
                uint16_t target = get_rm16(c, &d);
                RtFunc func = c->module ? rt_find_function(c->module, (uint16_t)(c->cs - c->load_seg), target) : 0;
                if (func) {
                    func(c);
                    return;
                }
                d.ip = target;
                break;
            }
            case 5: {
                uint16_t offset = rd16(c, d.ea_seg, d.ea_off);
                uint16_t segment = rd16(c, d.ea_seg, (uint16_t)(d.ea_off + 2));
                rt_jump_far(c, segment, offset);
                /* PM1: MUSDRV INT 8 handler tail-jumps to the old
                 * BIOS handler (F000 stub), whose iret lands back in
                 * the game's handler epilogue (pop regs / iret).
                 * Returning here unwound the whole interrupt frame. */
                if (segment == 0xF000 && !LEFT_FRAME()) {
                    c->cs = c->ret_cs;
                    d.ip = c->ret_ip;
                    break;
                }
                return;
            }
            case 6: push16(c, get_rm16(c, &d)); break;
            case 7: {
                /* FF FF (UDW) #UD trap, ported from dif2 (DIF-2
                 * installs an INT 6 handler that blits and skips
                 * the FF FF).  Deliver exactly like a CPU #UD:
                 * push flags/CS/IP-of-FF-FF, clear IF/TF, far-call
                 * the IVT[6] handler; its iret lands at start+2.
                 * BATTLEEU use of FF FF is unconfirmed; this keeps
                 * the runtime semantics correct either way. */
                uint16_t offset = rd16(c, 0, 6 * 4);
                uint16_t segment = rd16(c, 0, 6 * 4 + 2);
                uint16_t caller_cs = c->cs;
                push16(c, c->flags);
                push16(c, c->cs);
                push16(c, start);
                c->flags &= ~(F_IF | F_TF);
                rt_call_far(c, segment, offset);
                c->cs = caller_cs;
                if (LEFT_FRAME()) return;
                c->cs = c->ret_cs;
                d.ip = c->ret_ip;
                break;
            }
            default: unsupported(c, start, op);
            }
            break;
        default:
            unsupported(c, start, op);
        }
        next = d.ip;
        ip = next;
        (void)entry_cs;
        (void)entry_module;
        (void)entry_load;
    }
}

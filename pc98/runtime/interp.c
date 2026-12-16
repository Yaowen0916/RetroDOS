/* Fallback interpreter for code that is not recompiled (8086/80186 real mode, the instruction set of the game).
 * rt_interpret runs the original instructions from CS:IP on the same Cpu and memory, with the same ALU/flag helpers
 * as the generated code, the instruction count (time) and interrupt checks at backward jumps and after STI/POPF.
 * It returns like a recompiled function: when a RET/RETF/IRET lifts SP above the entry SP (c->ret_ip/ret_cs hold
 * the return address). Calls go to recompiled functions when the target has one, otherwise they are interpreted
 * too. Unknown call targets are logged (build/recomp/missing.txt), so the next build recompiles them. */
#include "rt.h"

#include <stdio.h>
#include <stdlib.h>

typedef struct {
    uint16_t ip;
    int segment_override;
    uint16_t override;
    int rep;
    int op32;   /* 66h operand-size prefix */
    int addr32; /* 67h address-size prefix */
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
    switch (index & 3) {
    case 0: return &c->es;
    case 1: return &c->cs;
    case 2: return &c->ss;
    default: return &c->ds;
    }
}

static uint16_t data_segment(Cpu *c, Decode *d)
{
    return d->segment_override ? d->override : c->ds;
}

static uint32_t get_reg32(Cpu *c, int index);
static uint32_t fetch32(Cpu *c, Decode *d);
static void decode_modrm(Cpu *c, Decode *d)
{
    d->modrm = fetch8(c, d);
    d->mod = d->modrm >> 6;
    d->reg = (d->modrm >> 3) & 7;
    d->rm = d->modrm & 7;
    if (d->mod == 3) return;
    if (d->addr32) {
        uint32_t offset = 0;
        int stack = 0;
        if (d->rm == 4) { /* SIB */
            uint8_t sib = fetch8(c, d);
            int scale = sib >> 6, index = (sib >> 3) & 7, base = sib & 7;
            if (index != 4) offset += get_reg32(c, index) << scale;
            if (base == 5 && d->mod == 0) {
                offset += fetch32(c, d);
            } else {
                offset += get_reg32(c, base);
                if (base == 4 || base == 5) stack = 1;
            }
        } else if (d->rm == 5 && d->mod == 0) {
            offset = fetch32(c, d);
        } else {
            offset = get_reg32(c, d->rm);
            if (d->rm == 4 || d->rm == 5) stack = 1;
        }
        if (d->mod == 1) offset = (uint32_t)((int32_t)offset + (int8_t)fetch8(c, d));
        if (d->mod == 2) offset += fetch32(c, d);
        d->ea_off = (uint16_t)offset;
        d->ea_seg = d->segment_override ? d->override : (stack ? c->ss : c->ds);
        return;
    }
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


/* ---- 386 subset (FMDRV/KOEI 1993+ code): 32-bit regs via reg_hi ---- */
static uint32_t get_reg32(Cpu *c, int index)
{
    return ((uint32_t)c->reg_hi[index & 7] << 16) | *reg16(c, index);
}
static void set_reg32(Cpu *c, int index, uint32_t value)
{
    *reg16(c, index) = (uint16_t)value;
    c->reg_hi[index & 7] = (uint16_t)(value >> 16);
}
static uint32_t fetch32(Cpu *c, Decode *d)
{
    uint32_t v = fetch16(c, d);
    return v | ((uint32_t)fetch16(c, d) << 16);
}
static uint32_t get_rm32(Cpu *c, Decode *d)
{
    if (d->mod == 3) return get_reg32(c, d->rm);
    return rd16(c, d->ea_seg, d->ea_off) |
           ((uint32_t)rd16(c, d->ea_seg, (uint16_t)(d->ea_off + 2)) << 16);
}
static void set_rm32(Cpu *c, Decode *d, uint32_t value)
{
    if (d->mod == 3) {
        set_reg32(c, d->rm, value);
    } else {
        wr16(c, d->ea_seg, d->ea_off, (uint16_t)value);
        wr16(c, d->ea_seg, (uint16_t)(d->ea_off + 2), (uint16_t)(value >> 16));
    }
}
static void alu_szp32(Cpu *c, uint32_t r)
{
    c->flags |= alu_parity((uint8_t)r) | (r == 0 ? F_ZF : 0) | ((r & 0x80000000u) ? F_SF : 0);
}
static uint32_t alu32(Cpu *c, int op, uint32_t a, uint32_t b)
{
    uint32_t r;
    c->flags &= ~F_ARITH;
    switch (op) {
    case 0: r = a + b; c->flags |= (r < a ? F_CF : 0) | (((a ^ b ^ r) & 0x10) ? F_AF : 0) |
                                   (((a ^ r) & (b ^ r) & 0x80000000u) ? F_OF : 0); break;
    case 1: r = a | b; break;
    case 2: { unsigned carry = FLAG_CF(c) ? 1 : 0; r = a + b + carry;
              c->flags |= ((uint64_t)a + b + carry > 0xFFFFFFFFu ? F_CF : 0) |
                          (((a ^ b ^ r) & 0x10) ? F_AF : 0) |
                          (((a ^ r) & (b ^ r) & 0x80000000u) ? F_OF : 0); break; }
    case 3: { unsigned borrow = FLAG_CF(c) ? 1 : 0; r = a - b - borrow;
              c->flags |= ((uint64_t)a < (uint64_t)b + borrow ? F_CF : 0) |
                          (((a ^ b ^ r) & 0x10) ? F_AF : 0) |
                          (((a ^ b) & (a ^ r) & 0x80000000u) ? F_OF : 0); break; }
    case 4: r = a & b; break;
    case 5: case 7: r = a - b;
              c->flags |= (a < b ? F_CF : 0) | (((a ^ b ^ r) & 0x10) ? F_AF : 0) |
                          (((a ^ b) & (a ^ r) & 0x80000000u) ? F_OF : 0); break;
    default: r = a ^ b; break;
    }
    alu_szp32(c, r);
    return op == 7 ? a : r;
}
static uint32_t shift32(Cpu *c, int op, uint32_t a, uint8_t count)
{
    count &= 31;
    if (!count) return a;
    uint32_t r = a;
    switch (op) {
    case 0: r = (a << count) | (a >> (32 - count)); if (r & 1) c->flags |= F_CF; else c->flags &= ~F_CF; return r;
    case 1: r = (a >> count) | (a << (32 - count)); if (r & 0x80000000u) c->flags |= F_CF; else c->flags &= ~F_CF; return r;
    case 2: { uint64_t v = ((uint64_t)(FLAG_CF(c) ? 1 : 0) << 32) | a;
              v = (v << count) | (v >> (33 - count)); if (v & 0x100000000ull) c->flags |= F_CF; else c->flags &= ~F_CF;
              return (uint32_t)v; }
    case 3: { uint64_t v = ((uint64_t)(FLAG_CF(c) ? 1 : 0) << 32) | a;
              v = (v >> count) | (v << (33 - count)); if (v & 0x100000000ull) c->flags |= F_CF; else c->flags &= ~F_CF;
              return (uint32_t)v; }
    case 5: if (count) { if ((a >> (count - 1)) & 1) c->flags |= F_CF; else c->flags &= ~F_CF; } r = a >> count; break;
    case 7: if (count) { if (((int32_t)a >> (count - 1)) & 1) c->flags |= F_CF; else c->flags &= ~F_CF; }
            r = (uint32_t)((int32_t)a >> count); break;
    default: if (count) { if ((a << (count - 1)) & 0x80000000u) c->flags |= F_CF; else c->flags &= ~F_CF; }
             r = a << count; break;
    }
    c->flags &= ~(F_ZF | F_SF | F_PF | F_OF);
    alu_szp32(c, r);
    if (count == 1) {
        int of = (op == 4 || op == 6) ? (FLAG_CF(c) != FLAG_SF(c)) : (op == 7 ? 0 : FLAG_SF(c));
        if (of) c->flags |= F_OF;
    }
    return r;
}
static void push32(Cpu *c, uint32_t value)
{
    c->sp -= 4;
    wr16(c, c->ss, c->sp, (uint16_t)value);
    wr16(c, c->ss, (uint16_t)(c->sp + 2), (uint16_t)(value >> 16));
}
static uint32_t pop32(Cpu *c)
{
    uint32_t v = rd16(c, c->ss, c->sp) | ((uint32_t)rd16(c, c->ss, (uint16_t)(c->sp + 2)) << 16);
    c->sp += 4;
    return v;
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
    int step = (c->flags & F_DF) ? -(d->op32 && wide ? 4 : wide ? 2 : 1)
                                 : (d->op32 && wide ? 4 : wide ? 2 : 1);
    int compare = op == 0xA6 || op == 0xA7 || op == 0xAE || op == 0xAF;
    for (;;) {
        if (d->rep && c->cx.x == 0) return;
        if (d->rep) c->icount++;
        uint16_t source_seg = data_segment(c, d);
        switch (op) {
        case 0xA4: wr8(c, c->es, c->di, rd8(c, source_seg, c->si)); c->si += step; c->di += step; break;
        case 0xA5: if (d->op32) { uint32_t v = rd16(c, source_seg, c->si) | ((uint32_t)rd16(c, source_seg, (uint16_t)(c->si + 2)) << 16);
                        wr16(c, c->es, c->di, (uint16_t)v); wr16(c, c->es, (uint16_t)(c->di + 2), (uint16_t)(v >> 16)); }
                   else wr16(c, c->es, c->di, rd16(c, source_seg, c->si));
                   c->si += step; c->di += step; break;
        case 0xA6: alu_sub8(c, rd8(c, source_seg, c->si), rd8(c, c->es, c->di)); c->si += step; c->di += step; break;
        case 0xA7: alu_sub16(c, rd16(c, source_seg, c->si), rd16(c, c->es, c->di)); c->si += step; c->di += step; break;
        case 0xAA: wr8(c, c->es, c->di, c->ax.b.l); c->di += step; break;
        case 0xAB: if (d->op32) { wr16(c, c->es, c->di, c->ax.x); wr16(c, c->es, (uint16_t)(c->di + 2), c->reg_hi[0]); }
                   else wr16(c, c->es, c->di, c->ax.x);
                   c->di += step; break;
        case 0xAC: c->ax.b.l = rd8(c, source_seg, c->si); c->si += step; break;
        case 0xAD: c->ax.x = rd16(c, source_seg, c->si);
                   if (d->op32) c->reg_hi[0] = rd16(c, source_seg, (uint16_t)(c->si + 2));
                   c->si += step; break;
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

static void op_daa(Cpu *c, int subtract)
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

static uint64_t trace_ring[128];
static int trace_ring_pos;
static void unsupported(Cpu *c, uint16_t ip, uint8_t op)
{
    for (int i = 0; i < 128; i++) {
        uint64_t v = trace_ring[(trace_ring_pos + i) & 127];
        if (v) rt_log("ring %04x:%04x op %02x", (unsigned)(v >> 24), (unsigned)((v >> 8) & 0xFFFF), (unsigned)(v & 0xFF));
    }
    rt_fatal("interpreter: unsupported instruction %02x at %04x:%04x", op, c->cs, ip);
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
#define LEFT_FRAME() (c->ss == entry_ss && (int16_t)(c->sp - entry_sp) > 0)

void rt_interpret(Cpu *c, uint16_t ip)
{
    uint16_t entry_sp = c->sp;
    uint16_t entry_ss = c->ss;
    uint16_t entry_cs = c->cs;
    const RtModule *entry_module = c->module;
    uint16_t entry_load = c->load_seg;
    if (getenv("RETRO_INTERP_DBG"))
        rt_log("interp entry dbg cs %04x ip %04x sp %04x ss %04x ds %04x es %04x ax %04x bx %04x cx %04x dx %04x si %04x di %04x bp %04x stk %04x %04x %04x %04x",
               c->cs, ip, c->sp, c->ss, c->ds, c->es, c->ax.x, c->bx.x, c->cx.x, c->dx.x, c->si, c->di, c->bp,
               rd16(c,c->ss,c->sp), rd16(c,c->ss,(uint16_t)(c->sp+2)), rd16(c,c->ss,(uint16_t)(c->sp+4)), rd16(c,c->ss,(uint16_t)(c->sp+6)));
    for (;;) {
        Decode d = {.ip = ip};
        uint16_t start = ip;
        {
            static int trace_seg = -2, trace_ip = -1;
            if (trace_seg == -2) {
                const char *e = getenv("RETRO_TRACE_IP");
                trace_seg = -1;
                if (e) sscanf(e, "%x:%x", &trace_seg, &trace_ip);
            }
            if (trace_seg >= 0 && (uint16_t)(c->cs - c->load_seg) == (uint16_t)trace_seg &&
                ip == (uint16_t)trace_ip) {
                rt_log("trace %04x:%04x ax %04x bx %04x cx %04x dx %04x si %04x di %04x bp %04x sp %04x ds %04x es %04x ss %04x stk %04x %04x %04x %04x %04x %04x %04x %04x %04x %04x",
                       c->cs, ip, c->ax.x, c->bx.x, c->cx.x, c->dx.x, c->si, c->di, c->bp, c->sp,
                       c->ds, c->es, c->ss,
                       rd16(c,c->ss,c->sp), rd16(c,c->ss,(uint16_t)(c->sp+2)), rd16(c,c->ss,(uint16_t)(c->sp+4)),
                       rd16(c,c->ss,(uint16_t)(c->sp+6)), rd16(c,c->ss,(uint16_t)(c->sp+8)), rd16(c,c->ss,(uint16_t)(c->sp+10)),
                       rd16(c,c->ss,(uint16_t)(c->sp+12)), rd16(c,c->ss,(uint16_t)(c->sp+14)), rd16(c,c->ss,(uint16_t)(c->sp+16)),
                       rd16(c,c->ss,(uint16_t)(c->sp+18)));
            }
        }
        uint8_t op;
        for (;;) {
            op = fetch8(c, &d);
            if (op == 0x26 || op == 0x2E || op == 0x36 || op == 0x3E) {
                d.segment_override = 1;
                d.override = *sreg(c, (op >> 3) & 3);
            } else if (op == 0x64 || op == 0x65) {
                d.segment_override = 1;
                d.override = op == 0x64 ? c->fs : c->gs;
            } else if (op == 0x66) {
                d.op32 = 1;
            } else if (op == 0x67) {
                d.addr32 = 1;
            } else if (op == 0xF2 || op == 0xF3) {
                d.rep = op;
            } else if (op != 0xF0) {
                break;
            }
        }
        c->icount++;
        uint16_t next;
        trace_ring[trace_ring_pos & 127] = ((uint64_t)c->cs << 24) | ((uint64_t)start << 8) | op; trace_ring_pos++;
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
            if (d.op32) {
                uint32_t r = alu32(c, op >> 3, get_rm32(c, &d), get_reg32(c, d.reg));
                if (op != 0x39) set_rm32(c, &d, r);
            } else {
                uint16_t r = alu16(c, op >> 3, get_rm16(c, &d), *reg16(c, d.reg));
                if (op != 0x39) set_rm16(c, &d, r);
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
            if (d.op32) {
                uint32_t r = alu32(c, op >> 3, get_reg32(c, d.reg), get_rm32(c, &d));
                if (op != 0x3B) set_reg32(c, d.reg, r);
            } else {
                uint16_t r = alu16(c, op >> 3, *reg16(c, d.reg), get_rm16(c, &d));
                if (op != 0x3B) *reg16(c, d.reg) = r;
            }
            break;
        case 0x04: case 0x0C: case 0x14: case 0x1C: case 0x24: case 0x2C: case 0x34: case 0x3C: {
            uint8_t r = alu8(c, op >> 3, c->ax.b.l, fetch8(c, &d));
            if (op != 0x3C) c->ax.b.l = r;
            break;
        }
        case 0x05: case 0x0D: case 0x15: case 0x1D: case 0x25: case 0x2D: case 0x35: case 0x3D: {
            if (d.op32) {
                uint32_t r = alu32(c, op >> 3, get_reg32(c, 0), fetch32(c, &d));
                if (op != 0x3D) set_reg32(c, 0, r);
            } else {
                uint16_t r = alu16(c, op >> 3, c->ax.x, fetch16(c, &d));
                if (op != 0x3D) c->ax.x = r;
            }
            break;
        }
        case 0x06: case 0x0E: case 0x16: case 0x1E:
            push16(c, *sreg(c, op >> 3));
            break;
        case 0x07: case 0x17: case 0x1F:
            *sreg(c, op >> 3) = pop16(c);
            break;
        case 0x27: op_daa(c, 0); break;
        case 0x2F: op_daa(c, 1); break;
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
            if (d.op32) { uint32_t r = get_reg32(c, op) + 1; c->flags &= ~F_ARITH; alu_szp32(c, r);
                          if (r == 0x80000000u) c->flags |= F_OF; set_reg32(c, op, r); }
            else *reg16(c, op) = alu_inc16(c, *reg16(c, op));
            break;
        case 0x48: case 0x49: case 0x4A: case 0x4B: case 0x4C: case 0x4D: case 0x4E: case 0x4F:
            if (d.op32) { uint32_t r = get_reg32(c, op) - 1; c->flags &= ~F_ARITH; alu_szp32(c, r);
                          if (r == 0x7FFFFFFFu) c->flags |= F_OF; set_reg32(c, op, r); }
            else *reg16(c, op) = alu_dec16(c, *reg16(c, op));
            break;
        case 0x50: case 0x51: case 0x52: case 0x53: case 0x54: case 0x55: case 0x56: case 0x57:
            if (d.op32) push32(c, get_reg32(c, op)); else push16(c, *reg16(c, op));
            break;
        case 0x58: case 0x59: case 0x5A: case 0x5B: case 0x5C: case 0x5D: case 0x5E: case 0x5F:
            if (d.op32) set_reg32(c, op, pop32(c)); else *reg16(c, op) = pop16(c);
            break;
        case 0x60:
            if (d.op32) { uint32_t sp0 = get_reg32(c, 4);
                for (int i = 0; i < 8; i++) push32(c, i == 4 ? sp0 : get_reg32(c, i)); }
            else op_pusha(c);
            break;
        case 0x61:
            if (d.op32) { for (int i = 7; i >= 0; i--) { uint32_t v = pop32(c); if (i != 4) set_reg32(c, i, v); } }
            else op_popa(c);
            break;
        case 0x68: if (d.op32) push32(c, fetch32(c, &d)); else push16(c, fetch16(c, &d)); break;
        case 0x6A: if (d.op32) push32(c, (uint32_t)(int8_t)fetch8(c, &d));
                   else push16(c, (uint16_t)(int8_t)fetch8(c, &d)); break;
        case 0x69: case 0x6B:
            decode_modrm(c, &d);
            if (d.op32) {
                int32_t a = (int32_t)get_rm32(c, &d);
                int32_t b = op == 0x69 ? (int32_t)fetch32(c, &d) : (int8_t)fetch8(c, &d);
                int64_t r = (int64_t)a * b;
                set_reg32(c, d.reg, (uint32_t)r);
                c->flags &= ~(F_CF | F_OF);
                if (r != (int32_t)r) c->flags |= F_CF | F_OF;
            } else {
                uint16_t a = get_rm16(c, &d);
                uint16_t b = op == 0x69 ? fetch16(c, &d) : (uint16_t)(int8_t)fetch8(c, &d);
                *reg16(c, d.reg) = op_imul_trunc16(c, a, b);
            }
            break;
        case 0x6C: case 0x6D: case 0x6E: case 0x6F:
        case 0xA4: case 0xA5: case 0xA6: case 0xA7: case 0xAA: case 0xAB: case 0xAC: case 0xAD: case 0xAE: case 0xAF:
            string_op(c, &d, op);
            break;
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
                uint32_t r = alu32(c, d.reg, get_rm32(c, &d), fetch32(c, &d));
                if (d.reg != 7) set_rm32(c, &d, r);
            } else if (op == 0x83 && d.op32) {
                uint32_t r = alu32(c, d.reg, get_rm32(c, &d), (uint32_t)(int8_t)fetch8(c, &d));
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
        case 0x85: decode_modrm(c, &d); if (d.op32) alu32(c, 4, get_rm32(c, &d), get_reg32(c, d.reg)); else alu_and16(c, get_rm16(c, &d), *reg16(c, d.reg)); break;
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
            if (d.op32) {
                uint32_t t = get_rm32(c, &d);
                set_rm32(c, &d, get_reg32(c, d.reg));
                set_reg32(c, d.reg, t);
            } else {
                uint16_t t = get_rm16(c, &d);
                set_rm16(c, &d, *reg16(c, d.reg));
                *reg16(c, d.reg) = t;
            }
            break;
        case 0x88: decode_modrm(c, &d); set_rm8(c, &d, *reg8(c, d.reg)); break;
        case 0x89: decode_modrm(c, &d); if (d.op32) set_rm32(c, &d, get_reg32(c, d.reg)); else set_rm16(c, &d, *reg16(c, d.reg)); break;
        case 0x8A: decode_modrm(c, &d); *reg8(c, d.reg) = get_rm8(c, &d); break;
        case 0x8B: decode_modrm(c, &d); if (d.op32) set_reg32(c, d.reg, get_rm32(c, &d)); else *reg16(c, d.reg) = get_rm16(c, &d); break;
        case 0x8C: decode_modrm(c, &d); set_rm16(c, &d, *sreg(c, d.reg)); break;
        case 0x8D: decode_modrm(c, &d); if (d.op32) set_reg32(c, d.reg, d.ea_off); else *reg16(c, d.reg) = d.ea_off; break;
        case 0x8E:
            decode_modrm(c, &d);
            if ((d.reg & 3) == 1) unsupported(c, start, op);
            *sreg(c, d.reg) = get_rm16(c, &d);
            break;
        case 0x8F: {
            if (d.op32) {
                uint32_t value = pop32(c);
                decode_modrm(c, &d);
                set_rm32(c, &d, value);
            } else {
                uint16_t value = pop16(c);
                decode_modrm(c, &d);
                set_rm16(c, &d, value);
            }
            break;
        }
        case 0x90: break;
        case 0x91: case 0x92: case 0x93: case 0x94: case 0x95: case 0x96: case 0x97: {
            if (d.op32) {
                uint32_t t = get_reg32(c, 0);
                set_reg32(c, 0, get_reg32(c, op));
                set_reg32(c, op, t);
            } else {
                uint16_t t = c->ax.x;
                c->ax.x = *reg16(c, op);
                *reg16(c, op) = t;
            }
            break;
        }
        case 0x98:
            if (d.op32) set_reg32(c, 0, (uint32_t)(int16_t)c->ax.x); else op_cbw(c);
            break;
        case 0x99:
            if (d.op32) set_reg32(c, 2, (int32_t)get_reg32(c, 0) < 0 ? 0xFFFFFFFFu : 0);
            else op_cwd(c);
            break;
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
        case 0x9C: if (d.op32) push32(c, c->flags); else op_pushf(c); break;
        case 0x9D: if (d.op32) c->flags = (uint16_t)pop32(c); else op_popf(c);
                   rt_poll_interrupts(c); break;
        case 0x9E: op_sahf(c); break;
        case 0x9F: op_lahf(c); break;
        case 0xA0: c->ax.b.l = rd8(c, data_segment(c, &d), fetch16(c, &d)); break;
        case 0xA1: { uint16_t a = fetch16(c, &d); c->ax.x = rd16(c, data_segment(c, &d), a);
                   if (d.op32) c->reg_hi[0] = rd16(c, data_segment(c, &d), (uint16_t)(a + 2)); break; }
        case 0xA2: wr8(c, data_segment(c, &d), fetch16(c, &d), c->ax.b.l); break;
        case 0xA3: { uint16_t a = fetch16(c, &d); wr16(c, data_segment(c, &d), a, c->ax.x);
                   if (d.op32) wr16(c, data_segment(c, &d), (uint16_t)(a + 2), c->reg_hi[0]); break; }
        case 0xA8: alu_and8(c, c->ax.b.l, fetch8(c, &d)); break;
        case 0xA9: if (d.op32) alu32(c, 4, get_reg32(c, 0), fetch32(c, &d)); else alu_and16(c, c->ax.x, fetch16(c, &d)); break;
        case 0xB0: case 0xB1: case 0xB2: case 0xB3: case 0xB4: case 0xB5: case 0xB6: case 0xB7:
            *reg8(c, op) = fetch8(c, &d);
            break;
        case 0xB8: case 0xB9: case 0xBA: case 0xBB: case 0xBC: case 0xBD: case 0xBE: case 0xBF:
            if (d.op32) set_reg32(c, op, fetch32(c, &d)); else *reg16(c, op) = fetch16(c, &d);
            break;
        case 0xC0: case 0xC1: case 0xD0: case 0xD1: case 0xD2: case 0xD3:
            decode_modrm(c, &d);
            {
                uint8_t count = (op == 0xC0 || op == 0xC1) ? fetch8(c, &d) : (op <= 0xD1 ? 1 : c->cx.b.l);
                if ((op & 1) && d.op32) {
                    set_rm32(c, &d, shift32(c, d.reg, get_rm32(c, &d), count));
                } else if (op & 1) {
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
        case 0xC7: decode_modrm(c, &d); if (d.op32) set_rm32(c, &d, fetch32(c, &d)); else set_rm16(c, &d, fetch16(c, &d)); break;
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
            if (getenv("RETRO_IRET_DBG"))
                rt_log("iret dbg cs %04x entry_sp %04x entry_ss %04x sp %04x ss %04x stk %04x %04x %04x",
                       c->cs, entry_sp, entry_ss, c->sp, c->ss,
                       rd16(c,c->ss,c->sp), rd16(c,c->ss,(uint16_t)(c->sp+2)), rd16(c,c->ss,(uint16_t)(c->sp+4)));
            c->ret_ip = pop16(c);
            c->ret_cs = pop16(c);
            c->flags = pop16(c);
            if (getenv("RETRO_IRET_DBG"))
                rt_log("iret result ret %04x:%04x sp %04x entry_sp %04x left %d",
                       c->ret_cs, c->ret_ip, c->sp, entry_sp, LEFT_FRAME());
            if (LEFT_FRAME()) return;
            c->cs = c->ret_cs;
            d.ip = c->ret_ip;
            break;
        case 0xD8: case 0xD9: case 0xDA: case 0xDB:
        case 0xDC: case 0xDD: case 0xDE: case 0xDF: {
            /* x87 stub: no FPU state; control word reads as the reset value,
             * status as zero, stores write zero. Enough for FPU detection and
             * for code that only probes; real FP math would need an FPU. */
            decode_modrm(c, &d);
            if (d.mod != 3) {
                if (op == 0xD9 && d.reg == 7) set_rm16(c, &d, 0x037F);      /* fnstcw */
                else if (op == 0xDB && d.reg == 2) set_rm16(c, &d, 0);       /* fist */
                else if (op == 0xDB && d.reg == 3) set_rm32(c, &d, 0);       /* fistp */
                else if (op == 0xDF && d.reg == 2) set_rm16(c, &d, 0);
                else if (op == 0xDF && d.reg == 3) set_rm16(c, &d, 0);
                else if (op == 0xDF && d.reg == 4) { /* fbld/fbstp area: zero 10 bytes */
                    for (int i = 0; i < 10; i++) wr8(c, d.ea_seg, (uint16_t)(d.ea_off + i), 0);
                }
                else if (op == 0xD9 && d.reg == 6) { /* fnstenv: 14 bytes zero */
                    for (int i = 0; i < 14; i++) wr8(c, d.ea_seg, (uint16_t)(d.ea_off + i), 0);
                }
                else if (op == 0xDD && d.reg == 6) { /* fnsave: 94 bytes zero */
                    for (int i = 0; i < 94; i++) wr8(c, d.ea_seg, (uint16_t)(d.ea_off + i), 0);
                }
                else if ((op == 0xD9 && (d.reg == 2 || d.reg == 3)) ||
                         (op == 0xDD && (d.reg == 2 || d.reg == 3))) {
                    set_rm32(c, &d, 0); /* fst/fstp float/double low half zero */
                    if (op == 0xDD) set_rm32(c, &d, 0);
                }
            } else if (op == 0xDF && d.modrm == 0xE0) {
                c->ax.x = 0; /* fnstsw ax */
            }
            break;
        }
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
            } else if (d.op32) {
                uint32_t v = get_rm32(c, &d);
                switch (d.reg) {
                case 0: case 1: alu32(c, 4, v, fetch32(c, &d)); break;
                case 2: set_rm32(c, &d, ~v); break;
                case 3: set_rm32(c, &d, alu32(c, 5, 0, v)); break;
                case 4: { uint64_t r = (uint64_t)get_reg32(c, 0) * v;
                          set_reg32(c, 0, (uint32_t)r); set_reg32(c, 2, (uint32_t)(r >> 32));
                          c->flags &= ~(F_CF | F_OF); if (r >> 32) c->flags |= F_CF | F_OF; break; }
                case 5: { int64_t r = (int64_t)(int32_t)get_reg32(c, 0) * (int32_t)v;
                          set_reg32(c, 0, (uint32_t)r); set_reg32(c, 2, (uint32_t)(r >> 32));
                          c->flags &= ~(F_CF | F_OF); if (r != (int32_t)r) c->flags |= F_CF | F_OF; break; }
                case 6: { if (!v) rt_fatal("interpreter: div32 by zero at %04x:%04x", c->cs, start);
                          uint64_t n = ((uint64_t)get_reg32(c, 2) << 32) | get_reg32(c, 0);
                          set_reg32(c, 0, (uint32_t)(n / v)); set_reg32(c, 2, (uint32_t)(n % v)); break; }
                default: { if (!v) rt_fatal("interpreter: idiv32 by zero at %04x:%04x", c->cs, start);
                          int64_t n = (int64_t)(((uint64_t)get_reg32(c, 2) << 32) | get_reg32(c, 0));
                          set_reg32(c, 0, (uint32_t)(n / (int32_t)v));
                          set_reg32(c, 2, (uint32_t)(n % (int32_t)v)); break; }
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
            case 0: if (d.op32) { uint32_t r = get_rm32(c, &d) + 1; c->flags &= ~F_ARITH; alu_szp32(c, r);
                                   if (r == 0x80000000u) c->flags |= F_OF; set_rm32(c, &d, r); }
                    else set_rm16(c, &d, alu_inc16(c, get_rm16(c, &d))); break;
            case 1: if (d.op32) { uint32_t r = get_rm32(c, &d) - 1; c->flags &= ~F_ARITH; alu_szp32(c, r);
                                   if (r == 0x7FFFFFFFu) c->flags |= F_OF; set_rm32(c, &d, r); }
                    else set_rm16(c, &d, alu_dec16(c, get_rm16(c, &d))); break;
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
                return;
            }
            case 6: if (d.op32) push32(c, get_rm32(c, &d)); else push16(c, get_rm16(c, &d)); break;
            default: unsupported(c, start, op);
            }
            break;
        case 0x0F: {
            uint8_t op2 = fetch8(c, &d);
            if (op2 >= 0x80 && op2 <= 0x8F) { /* jcc rel16 */
                int16_t displacement = (int16_t)fetch16(c, &d);
                if (condition(c, op2 & 0x0F)) {
                    d.ip = (uint16_t)(d.ip + displacement);
                    if (displacement < 0) rt_poll_loop(c, d.ip);
                }
            } else if (op2 >= 0x90 && op2 <= 0x9F) { /* setcc r/m8 */
                decode_modrm(c, &d);
                set_rm8(c, &d, condition(c, op2 & 0x0F) ? 1 : 0);
            } else switch (op2) {
            case 0x01: /* group7: smsm/lmsw/clts... */
                decode_modrm(c, &d);
                if (d.reg == 4) { if (d.op32) set_rm32(c, &d, 0x10); else set_rm16(c, &d, 0x10); }
                else if (d.reg == 6) { /* lmsw: ignore */ }
                break;
            case 0x02: case 0x03: case 0x00: /* lar/lsl/lldt/str...: zero, no fault */
                decode_modrm(c, &d);
                if (op2 != 0x00) { if (d.op32) set_reg32(c, d.reg, 0); else *reg16(c, d.reg) = 0; }
                break;
            case 0x06: break; /* clts */
            case 0x0B: break; /* ud2 treated as nop in probes */
            case 0xA2: /* cpuid: report 486-ish zero features */
                set_reg32(c, 0, 0); set_reg32(c, 3, 0); set_reg32(c, 1, 0); set_reg32(c, 2, 0);
                break;
            case 0xA3: case 0xAB: case 0xB3: case 0xBB: { /* bt/bts/btr/btc r/m,reg */
                decode_modrm(c, &d);
                if (d.op32) {
                    uint32_t v = get_rm32(c, &d); int bit = get_reg32(c, d.reg) & 31;
                    if ((v >> bit) & 1) c->flags |= F_CF; else c->flags &= ~F_CF;
                    if (op2 == 0xAB) set_rm32(c, &d, v | (1u << bit));
                    if (op2 == 0xB3) set_rm32(c, &d, v & ~(1u << bit));
                    if (op2 == 0xBB) set_rm32(c, &d, v ^ (1u << bit));
                } else {
                    uint16_t v = get_rm16(c, &d); int bit = *reg16(c, d.reg) & 15;
                    if ((v >> bit) & 1) c->flags |= F_CF; else c->flags &= ~F_CF;
                    if (op2 == 0xAB) set_rm16(c, &d, (uint16_t)(v | (1u << bit)));
                    if (op2 == 0xB3) set_rm16(c, &d, (uint16_t)(v & ~(1u << bit)));
                    if (op2 == 0xBB) set_rm16(c, &d, (uint16_t)(v ^ (1u << bit)));
                }
                break;
            }
            case 0xA4: case 0xA5: case 0xAC: case 0xAD: { /* shld/shrd */
                decode_modrm(c, &d);
                uint8_t count = (op2 == 0xA4 || op2 == 0xAC) ? fetch8(c, &d) : c->cx.b.l;
                count &= 31;
                if (count) {
                    if (d.op32) {
                        uint32_t a = get_rm32(c, &d), b = get_reg32(c, d.reg), r;
                        if (op2 <= 0xA5) r = (uint32_t)(((uint64_t)a << count) | (b >> (32 - count)));
                        else r = (uint32_t)(((uint64_t)b << (32 - count)) | (a >> count));
                        set_rm32(c, &d, r);
                        c->flags &= ~(F_ZF | F_SF | F_PF); alu_szp32(c, r);
                    } else {
                        uint16_t a = get_rm16(c, &d), b = *reg16(c, d.reg), r;
                        count &= 15;
                        if (count) {
                            if (op2 <= 0xA5) r = (uint16_t)((a << count) | (b >> (16 - count)));
                            else r = (uint16_t)((b << (16 - count)) | (a >> count));
                            set_rm16(c, &d, r);
                            c->flags &= ~(F_ZF | F_SF | F_PF); alu_szp16(c, r);
                        }
                    }
                }
                break;
            }
            case 0xA0: push16(c, c->fs); break;
            case 0xA1: c->fs = pop16(c); break;
            case 0xA8: push16(c, c->gs); break;
            case 0xA9: c->gs = pop16(c); break;
            case 0xB0: case 0xB1: { /* cmpxchg */
                decode_modrm(c, &d);
                if (op2 == 0xB0) {
                    uint8_t v = get_rm8(c, &d);
                    alu_sub8(c, c->ax.b.l, v);
                    if (FLAG_ZF(c)) set_rm8(c, &d, *reg8(c, d.reg)); else c->ax.b.l = v;
                } else if (d.op32) {
                    uint32_t v = get_rm32(c, &d);
                    alu32(c, 7, get_reg32(c, 0), v);
                    if (FLAG_ZF(c)) set_rm32(c, &d, get_reg32(c, d.reg)); else set_reg32(c, 0, v);
                } else {
                    uint16_t v = get_rm16(c, &d);
                    alu_sub16(c, c->ax.x, v);
                    if (FLAG_ZF(c)) set_rm16(c, &d, *reg16(c, d.reg)); else c->ax.x = v;
                }
                break;
            }
            case 0xB6: case 0xB7: case 0xBE: case 0xBF: { /* movzx/movsx */
                decode_modrm(c, &d);
                uint32_t v;
                if (op2 == 0xB6) v = get_rm8(c, &d);
                else if (op2 == 0xB7) v = get_rm16(c, &d);
                else if (op2 == 0xBE) v = (uint32_t)(int8_t)get_rm8(c, &d);
                else v = (uint32_t)(int16_t)get_rm16(c, &d);
                if (d.op32) set_reg32(c, d.reg, v); else *reg16(c, d.reg) = (uint16_t)v;
                break;
            }
            case 0xAF: { /* imul reg, r/m */
                decode_modrm(c, &d);
                if (d.op32) {
                    int64_t r = (int64_t)(int32_t)get_reg32(c, d.reg) * (int32_t)get_rm32(c, &d);
                    set_reg32(c, d.reg, (uint32_t)r);
                    c->flags &= ~(F_CF | F_OF); if (r != (int32_t)r) c->flags |= F_CF | F_OF;
                } else {
                    *reg16(c, d.reg) = op_imul_trunc16(c, *reg16(c, d.reg), get_rm16(c, &d));
                }
                break;
            }
            case 0xBA: { /* bt/bts/btr/btc r/m, imm8 */
                decode_modrm(c, &d);
                int bit = fetch8(c, &d);
                if (d.op32) {
                    uint32_t v = get_rm32(c, &d); bit &= 31;
                    if ((v >> bit) & 1) c->flags |= F_CF; else c->flags &= ~F_CF;
                    if (d.reg == 5) set_rm32(c, &d, v | (1u << bit));
                    if (d.reg == 6) set_rm32(c, &d, v & ~(1u << bit));
                    if (d.reg == 7) set_rm32(c, &d, v ^ (1u << bit));
                } else {
                    uint16_t v = get_rm16(c, &d); bit &= 15;
                    if ((v >> bit) & 1) c->flags |= F_CF; else c->flags &= ~F_CF;
                    if (d.reg == 5) set_rm16(c, &d, (uint16_t)(v | (1u << bit)));
                    if (d.reg == 6) set_rm16(c, &d, (uint16_t)(v & ~(1u << bit)));
                    if (d.reg == 7) set_rm16(c, &d, (uint16_t)(v ^ (1u << bit)));
                }
                break;
            }
            case 0xBC: case 0xBD: { /* bsf/bsr */
                decode_modrm(c, &d);
                uint32_t v = d.op32 ? get_rm32(c, &d) : get_rm16(c, &d);
                if (!v) { c->flags |= F_ZF; break; }
                c->flags &= ~F_ZF;
                int i = op2 == 0xBC ? __builtin_ctz(v) : 31 - __builtin_clz(v);
                if (d.op32) set_reg32(c, d.reg, (uint32_t)i); else *reg16(c, d.reg) = (uint16_t)i;
                break;
            }
            case 0xC0: case 0xC1: { /* xadd */
                decode_modrm(c, &d);
                if (op2 == 0xC0) {
                    uint8_t a = get_rm8(c, &d), b = *reg8(c, d.reg);
                    set_rm8(c, &d, alu_add8(c, a, b)); *reg8(c, d.reg) = a;
                } else if (d.op32) {
                    uint32_t a = get_rm32(c, &d), b = get_reg32(c, d.reg);
                    set_rm32(c, &d, alu32(c, 0, a, b)); set_reg32(c, d.reg, a);
                } else {
                    uint16_t a = get_rm16(c, &d), b = *reg16(c, d.reg);
                    set_rm16(c, &d, alu_add16(c, a, b)); *reg16(c, d.reg) = a;
                }
                break;
            }
            case 0xC8: case 0xC9: case 0xCA: case 0xCB:
            case 0xCC: case 0xCD: case 0xCE: case 0xCF: { /* bswap */
                uint32_t v = get_reg32(c, op2);
                set_reg32(c, op2, (v >> 24) | ((v >> 8) & 0xFF00) | ((v << 8) & 0xFF0000) | (v << 24));
                break;
            }
            default:
                rt_fatal("interpreter: unsupported instruction 0f %02x at %04x:%04x", op2, c->cs, start);
            }
            break;
        }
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

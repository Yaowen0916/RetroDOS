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
    int addr32;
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
    if (d->addr32) {
        /* 386 32-bit addressing (67h prefix, PAL render code):
         * r/m is a 32-bit register, rm=4 means SIB follows. */
        uint32_t offset = 0;
        int stack = 0;
        if (d->rm == 4) {
            uint8_t sib = fetch8(c, d);
            int scale = sib >> 6, index = (sib >> 3) & 7, base = sib & 7;
            if (index != 4) offset += get_reg32(c, index) << scale;
            if (base == 5 && d->mod == 0) {
                offset += fetch16(c, d) | ((uint32_t)fetch16(c, d) << 16);
            } else {
                offset += get_reg32(c, base);
                if (base == 4 || base == 5) stack = 1;
            }
        } else if (d->rm == 5 && d->mod == 0) {
            offset = fetch16(c, d) | ((uint32_t)fetch16(c, d) << 16);
        } else {
            offset = get_reg32(c, d->rm);
            if (d->rm == 5) stack = 1;
        }
        if (d->mod == 1) offset += (int8_t)fetch8(c, d);
        if (d->mod == 2) offset += (int32_t)(fetch16(c, d) | ((uint32_t)fetch16(c, d) << 16));
        d->ea_seg = (uint16_t)((d->segment_override ? d->override
                                : (stack ? c->ss : c->ds)) + (offset >> 4));
        d->ea_off = (uint16_t)(offset & 0xF);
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
static uint32_t shift32(Cpu *c, int op, uint32_t a, uint8_t count)
{
    count &= 31;
    if (!count) return a;
    uint32_t r;
    int cf;
    switch (op) {
    case 0: r = (a << count) | (a >> (32 - count)); cf = r & 1; break; /* ROL */
    case 1: r = (a >> count) | (a << (32 - count)); cf = (r >> 31) & 1; break; /* ROR */
    case 2: { /* RCL through carry, count mod 33 simplified to <=32 */
        uint64_t v = ((uint64_t)(FLAG_CF(c) ? 1 : 0) << 32) | a;
        v = (v << count) | (v >> (33 - count));
        r = (uint32_t)v; cf = (int)((v >> 32) & 1); break;
    }
    case 3: {
        uint64_t v = ((uint64_t)(FLAG_CF(c) ? 1 : 0) << 32) | a;
        v = (v >> count) | (v << (33 - count));
        r = (uint32_t)v; cf = (int)((v >> 32) & 1); break;
    }
    case 5: r = a >> count; cf = (a >> (count - 1)) & 1; break; /* SHR */
    case 7: r = (uint32_t)((int32_t)a >> count); cf = (a >> (count - 1)) & 1; break; /* SAR */
    default: r = a << count; cf = (a >> (32 - count)) & 1; break; /* SHL */
    }
    c->flags = (uint16_t)((c->flags & ~F_CF) | (cf ? F_CF : 0));
    if (op >= 4) {
        c->flags &= ~(F_ZF | F_SF | F_PF);
        if (!r) c->flags |= F_ZF; if (r >> 31) c->flags |= F_SF;
        if (!__builtin_parity(r & 0xFF)) c->flags |= F_PF;
    }
    return r;
}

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
/* PAL_PC_HIST=1: per-IP instruction histogram (debug, cs-agnostic
 * top list printed at exit) -- locates busy loops in interpreted
 * EMS modules where no module name exists. */
static uint64_t pc_hist[65536];
static uint16_t pc_hist_cs[65536];
static int pc_hist_on = -1;
static void pc_hist_dump(void)
{
    for (int rank = 0; rank < 24; rank++) {
        uint64_t best = 0; int bi = -1;
        for (int i = 0; i < 65536; i++)
            if (pc_hist[i] > best) { best = pc_hist[i]; bi = i; }
        if (bi < 0 || !best) break;
        rt_log("pc_hist %04x:%04x count %llu", pc_hist_cs[bi], bi, (unsigned long long)best);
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

/* ---- x87 FPU minimal model (PAL (from EVILAND F.3) compiler float code) ----
 * Register stack of doubles (ST(0) = fpu_st[fpu_sp-1]), control word
 * (rounding mode honoured for FIST/FBSTP, exceptions always masked),
 * status word condition codes C0/C1/C2/C3.  80-bit loads/stores go
 * through the host long double (same format on x86-64).  Statistics:
 * PAL_X87_STATS=1 prints per-opcode/modrm counts at exit;
 * PAL_X87_TRACE=1 logs every x87 instruction. */
#include <math.h>

static uint64_t x87_counts[8][256];
static uint16_t x87_first_cs[8][256];
static uint16_t x87_first_ip[8][256];
static int x87_stats_armed;

static void x87_dump_stats(void)
{
    if (!getenv("PAL_X87_STATS")) return;
    uint64_t total = 0;
    for (int op = 0; op < 8; op++)
        for (int m = 0; m < 256; m++) total += x87_counts[op][m];
    rt_log("x87 stats: total %llu", (unsigned long long)total);
    for (int op = 0; op < 8; op++)
        for (int m = 0; m < 256; m++)
            if (x87_counts[op][m])
                rt_log("x87 stats: %02x %02x count %llu first %04x:%04x",
                       0xD8 + op, m, (unsigned long long)x87_counts[op][m],
                       x87_first_cs[op][m], x87_first_ip[op][m]);
}

static void x87_ensure(Cpu *c)
{
    if (!c->fpu_started) {
        c->fpu_started = 1;
        c->fpu_sp = 0;
        c->fpu_cw = 0x037F;
        c->fpu_sw = 0;
    }
    if (!x87_stats_armed) {
        x87_stats_armed = 1;
        atexit(x87_dump_stats);
    }
}

static void x87_init(Cpu *c)
{
    c->fpu_started = 1;
    c->fpu_sp = 0;
    c->fpu_cw = 0x037F;
    c->fpu_sw = 0;
}

static double x87_st(Cpu *c, int i)
{
    if (i < 0 || i >= c->fpu_sp) return NAN;
    return c->fpu_st[c->fpu_sp - 1 - i];
}

static void x87_set_st(Cpu *c, int i, double v)
{
    if (i < 0 || i >= c->fpu_sp) {
        /* Writing an empty register: materialise the stack up to it. */
        while (c->fpu_sp <= i && c->fpu_sp < 8) c->fpu_st[c->fpu_sp++] = 0;
        if (i >= c->fpu_sp) return;
    }
    c->fpu_st[c->fpu_sp - 1 - i] = v;
}

static void x87_push(Cpu *c, double v)
{
    if (c->fpu_sp >= 8) {
        /* Stack overflow: real hardware raises invalid; keep the
         * newest value on top rather than wedging the guest. */
        memmove(&c->fpu_st[0], &c->fpu_st[1], 7 * sizeof(double));
        c->fpu_sp = 7;
    }
    c->fpu_st[c->fpu_sp++] = v;
}

static double x87_pop(Cpu *c)
{
    if (c->fpu_sp <= 0) return NAN;
    return c->fpu_st[--c->fpu_sp];
}

static uint16_t x87_status(Cpu *c)
{
    int top = (8 - c->fpu_sp) & 7;
    return (uint16_t)((c->fpu_sw & 0xC7FF) | (top << 11));
}

static void x87_set_cc(Cpu *c, int c3, int c2, int c1, int c0)
{
    c->fpu_sw &= ~(0x4000 | 0x0400 | 0x0200 | 0x0100);
    if (c3) c->fpu_sw |= 0x4000;
    if (c2) c->fpu_sw |= 0x0400;
    if (c1) c->fpu_sw |= 0x0200;
    if (c0) c->fpu_sw |= 0x0100;
}

/* FCOM-style compare of ST(0) against v: sets C3/C2/C0. */
static void x87_compare(Cpu *c, double v)
{
    double a = x87_st(c, 0);
    if (isnan(a) || isnan(v)) x87_set_cc(c, 1, 1, 0, 1);
    else if (a > v) x87_set_cc(c, 0, 0, 0, 0);
    else if (a < v) x87_set_cc(c, 0, 0, 0, 1);
    else x87_set_cc(c, 1, 0, 0, 0);
}

/* FCOMI-style: also mirror into EFLAGS ZF/PF/CF. */
static void x87_compare_eflags(Cpu *c, double v)
{
    x87_compare(c, v);
    c->flags &= ~(F_ZF | F_PF | F_CF);
    if (c->fpu_sw & 0x4000) c->flags |= F_ZF;
    if (c->fpu_sw & 0x0400) c->flags |= F_PF;
    if (c->fpu_sw & 0x0100) c->flags |= F_CF;
}

static double x87_arith(int reg, double a, double b)
{
    /* reg: 0 add, 1 mul, 4 sub (a-b), 5 subr (b-a), 6 div (a/b),
     * 7 divr (b/a).  2/3 are compares, handled by callers. */
    switch (reg) {
    case 0: return a + b;
    case 1: return a * b;
    case 4: return a - b;
    case 5: return b - a;
    case 6: return a / b;
    default: return b / a;
    }
}

static uint64_t x87_rd_mem(Cpu *c, Decode *d, int bytes)
{
    uint64_t v = 0;
    for (int i = bytes - 1; i >= 0; i--)
        v = (v << 8) | rd8(c, d->ea_seg, (uint16_t)(d->ea_off + i));
    return v;
}

static void x87_wr_mem(Cpu *c, Decode *d, uint64_t v, int bytes)
{
    for (int i = 0; i < bytes; i++) {
        wr8(c, d->ea_seg, (uint16_t)(d->ea_off + i), (uint8_t)v);
        v >>= 8;
    }
}

static double x87_rd_f32(Cpu *c, Decode *d)
{
    uint32_t bits = (uint32_t)x87_rd_mem(c, d, 4);
    float f;
    memcpy(&f, &bits, 4);
    return f;
}

static double x87_rd_f64(Cpu *c, Decode *d)
{
    uint64_t bits = x87_rd_mem(c, d, 8);
    double v;
    memcpy(&v, &bits, 8);
    return v;
}

static double x87_rd_f80(Cpu *c, Decode *d)
{
    unsigned char buf[16] = {0};
    for (int i = 0; i < 10; i++)
        buf[i] = rd8(c, d->ea_seg, (uint16_t)(d->ea_off + i));
    long double v;
    memcpy(&v, buf, sizeof(v));
    return (double)v;
}

static void x87_wr_f32(Cpu *c, Decode *d, double v)
{
    float f = (float)v;
    uint32_t bits;
    memcpy(&bits, &f, 4);
    x87_wr_mem(c, d, bits, 4);
}

static void x87_wr_f64(Cpu *c, Decode *d, double v)
{
    uint64_t bits;
    memcpy(&bits, &v, 8);
    x87_wr_mem(c, d, bits, 8);
}

static void x87_wr_f80(Cpu *c, Decode *d, double v)
{
    long double lv = v;
    unsigned char buf[16];
    memcpy(buf, &lv, sizeof(buf));
    for (int i = 0; i < 10; i++)
        wr8(c, d->ea_seg, (uint16_t)(d->ea_off + i), buf[i]);
}

/* Round per control-word rounding mode (bits 10-11). */
static double x87_round(Cpu *c, double v)
{
    switch ((c->fpu_cw >> 10) & 3) {
    case 1: return floor(v);
    case 2: return ceil(v);
    case 3: return trunc(v);
    default: return nearbyint(v);
    }
}

static int64_t x87_to_int(Cpu *c, double v, int bytes)
{
    double r = x87_round(c, v);
    int64_t lo = bytes == 2 ? -32768LL : bytes == 4 ? -2147483648LL
                                                     : INT64_MIN;
    int64_t hi = bytes == 2 ? 32767LL : bytes == 4 ? 2147483647LL
                                                    : INT64_MAX;
    if (isnan(r)) return lo; /* integer indefinite */
    if (r < (double)lo) return lo;
    if (r > (double)hi) return bytes == 8 ? lo : hi;
    return (int64_t)r;
}

static void x87_wr_bcd(Cpu *c, Decode *d, double v)
{
    double r = x87_round(c, fabs(v));
    uint64_t n = r >= 1e18 ? 999999999999999999ULL : (uint64_t)r;
    for (int i = 0; i < 9; i++) {
        int pair = (int)(n % 100);
        n /= 100;
        wr8(c, d->ea_seg, (uint16_t)(d->ea_off + i),
            (uint8_t)(((pair / 10) << 4) | (pair % 10)));
    }
    wr8(c, d->ea_seg, (uint16_t)(d->ea_off + 9),
        signbit(v) ? 0x80 : 0x00);
}

static double x87_rd_bcd(Cpu *c, Decode *d)
{
    uint64_t n = 0;
    for (int i = 8; i >= 0; i--) {
        uint8_t b = rd8(c, d->ea_seg, (uint16_t)(d->ea_off + i));
        n = n * 100 + (b >> 4) * 10 + (b & 0xF);
    }
    double v = (double)n;
    if (rd8(c, d->ea_seg, (uint16_t)(d->ea_off + 9)) & 0x80) v = -v;
    return v;
}

/* 14-byte environment (16-bit protected/real layout used by DOS code):
 * cw, sw, tag, ip, cs/opcode, operand offset, operand segment. */
static void x87_wr_env(Cpu *c, Decode *d, uint16_t ip)
{
    uint16_t tag = 0xFFFF;
    for (int i = 0; i < c->fpu_sp; i++) tag &= (uint16_t)~(3u << (2 * i));
    x87_wr_mem(c, d, c->fpu_cw, 2);
    Decode t = *d; t.ea_off += 2; x87_wr_mem(c, &t, x87_status(c), 2);
    t.ea_off += 2; x87_wr_mem(c, &t, tag, 2);
    t.ea_off += 2; x87_wr_mem(c, &t, ip, 2);
    t.ea_off += 2; x87_wr_mem(c, &t, c->cs, 2);
    t.ea_off += 2; x87_wr_mem(c, &t, 0, 2);
    t.ea_off += 2; x87_wr_mem(c, &t, 0, 2);
}

static void x87_rd_env(Cpu *c, Decode *d)
{
    c->fpu_cw = (uint16_t)x87_rd_mem(c, d, 2);
    Decode t = *d; t.ea_off += 2;
    c->fpu_sw = (uint16_t)(x87_rd_mem(c, &t, 2) & 0xC7FF);
}

static void x87_fsave(Cpu *c, Decode *d, uint16_t ip)
{
    x87_wr_env(c, d, ip);
    for (int i = 0; i < 8; i++) {
        Decode t = *d;
        t.ea_off = (uint16_t)(d->ea_off + 14 + i * 10);
        x87_wr_f80(c, &t, i < c->fpu_sp ? x87_st(c, i) : 0);
    }
    x87_init(c);
}

static void x87_frstor(Cpu *c, Decode *d)
{
    x87_rd_env(c, d);
    Decode t = *d; t.ea_off += 2;
    uint16_t sw = (uint16_t)x87_rd_mem(c, &t, 2);
    int top = (sw >> 11) & 7;
    t = *d; t.ea_off += 4;
    uint16_t tag = (uint16_t)x87_rd_mem(c, &t, 2);
    double vals[8];
    int count = 0;
    for (int i = 0; i < 8; i++) {
        int phys = (top + i) & 7;
        if (((tag >> (2 * phys)) & 3) == 3) break;
        Decode s = *d;
        s.ea_off = (uint16_t)(d->ea_off + 14 + i * 10);
        vals[count++] = x87_rd_f80(c, &s);
    }
    c->fpu_sp = 0;
    for (int i = count - 1; i >= 0; i--) x87_push(c, vals[i]);
}

/* Execute one x87 escape.  start = IP of the escape byte. */
static void x87_exec(Cpu *c, Decode *d, uint8_t op, uint16_t start)
{
    x87_ensure(c);
    decode_modrm(c, d);
    int idx = op - 0xD8;
    if (!x87_counts[idx][d->modrm]) {
        x87_first_cs[idx][d->modrm] = c->cs;
        x87_first_ip[idx][d->modrm] = start;
    }
    x87_counts[idx][d->modrm]++;
    static int trace = -1;
    if (trace < 0) trace = getenv("PAL_X87_TRACE") ? 1 : 0;
    if (trace)
        rt_log("x87 %04x:%04x %02x %02x sp %d st0 %.17g ax %04x",
               c->cs, start, op, d->modrm, c->fpu_sp, x87_st(c, 0),
               c->ax.x);
    int reg = d->reg, rm = d->rm;
    if (d->mod != 3) {
        switch (op) {
        case 0xD8: { /* m32 float arith/compare */
            double v = x87_rd_f32(c, d);
            if (reg == 2) x87_compare(c, v);
            else if (reg == 3) { x87_compare(c, v); x87_pop(c); }
            else x87_set_st(c, 0, x87_arith(reg, x87_st(c, 0), v));
            break;
        }
        case 0xD9:
            switch (reg) {
            case 0: x87_push(c, x87_rd_f32(c, d)); break;
            case 2: x87_wr_f32(c, d, x87_st(c, 0)); break;
            case 3: x87_wr_f32(c, d, x87_pop(c)); break;
            case 4: x87_rd_env(c, d); break; /* FLDENV */
            case 5: c->fpu_cw = (uint16_t)x87_rd_mem(c, d, 2); break;
            case 6: x87_wr_env(c, d, start); break;
            case 7: x87_wr_mem(c, d, c->fpu_cw, 2); break;
            default: break; /* /1 undefined */
            }
            break;
        case 0xDA: { /* m32 int arith/compare */
            double v = (double)(int32_t)x87_rd_mem(c, d, 4);
            if (reg == 2) x87_compare(c, v);
            else if (reg == 3) { x87_compare(c, v); x87_pop(c); }
            else x87_set_st(c, 0, x87_arith(reg, x87_st(c, 0), v));
            break;
        }
        case 0xDB:
            switch (reg) {
            case 0: x87_push(c, (double)(int32_t)x87_rd_mem(c, d, 4)); break;
            case 2: x87_wr_mem(c, d, (uint64_t)(uint32_t)
                        x87_to_int(c, x87_st(c, 0), 4), 4); break;
            case 3: x87_wr_mem(c, d, (uint64_t)(uint32_t)
                        x87_to_int(c, x87_pop(c), 4), 4); break;
            case 5: x87_push(c, x87_rd_f80(c, d)); break;
            case 7: x87_wr_f80(c, d, x87_pop(c)); break;
            default: break;
            }
            break;
        case 0xDC: { /* m64 double arith/compare */
            double v = x87_rd_f64(c, d);
            if (reg == 2) x87_compare(c, v);
            else if (reg == 3) { x87_compare(c, v); x87_pop(c); }
            else x87_set_st(c, 0, x87_arith(reg, x87_st(c, 0), v));
            break;
        }
        case 0xDD:
            switch (reg) {
            case 0: x87_push(c, x87_rd_f64(c, d)); break;
            case 2: x87_wr_f64(c, d, x87_st(c, 0)); break;
            case 3: x87_wr_f64(c, d, x87_pop(c)); break;
            case 4: x87_frstor(c, d); break;
            case 6: x87_fsave(c, d, start); break;
            case 7: x87_wr_mem(c, d, x87_status(c), 2); break;
            default: break;
            }
            break;
        case 0xDE: { /* m16 int arith/compare */
            double v = (double)(int16_t)x87_rd_mem(c, d, 2);
            if (reg == 2) x87_compare(c, v);
            else if (reg == 3) { x87_compare(c, v); x87_pop(c); }
            else x87_set_st(c, 0, x87_arith(reg, x87_st(c, 0), v));
            break;
        }
        default: /* 0xDF */
            switch (reg) {
            case 0: x87_push(c, (double)(int16_t)x87_rd_mem(c, d, 2)); break;
            case 2: x87_wr_mem(c, d, (uint64_t)(uint16_t)
                        x87_to_int(c, x87_st(c, 0), 2), 2); break;
            case 3: x87_wr_mem(c, d, (uint64_t)(uint16_t)
                        x87_to_int(c, x87_pop(c), 2), 2); break;
            case 4: x87_push(c, x87_rd_bcd(c, d)); break;
            case 5: x87_push(c, (double)(int64_t)x87_rd_mem(c, d, 8)); break;
            case 6: x87_wr_bcd(c, d, x87_pop(c)); break;
            case 7: x87_wr_mem(c, d, (uint64_t)
                        x87_to_int(c, x87_pop(c), 8), 8); break;
            default: break;
            }
            break;
        }
        return;
    }
    /* mod == 3: register forms */
    switch (op) {
    case 0xD8: /* FADD/FMUL/FCOM/FCOMP/FSUB/FSUBR/FDIV/FDIVR ST,ST(i) */
        if (reg == 2) x87_compare(c, x87_st(c, rm));
        else if (reg == 3) { x87_compare(c, x87_st(c, rm)); x87_pop(c); }
        else x87_set_st(c, 0, x87_arith(reg, x87_st(c, 0), x87_st(c, rm)));
        break;
    case 0xD9:
        if (reg == 0) x87_push(c, x87_st(c, rm));          /* FLD ST(i) */
        else if (reg == 1) {                               /* FXCH */
            double a = x87_st(c, 0), b = x87_st(c, rm);
            x87_set_st(c, 0, b); x87_set_st(c, rm, a);
        } else if (d->modrm == 0xD0) {                     /* FNOP */
        } else if (reg == 4) {
            switch (rm) {
            case 0: x87_set_st(c, 0, -x87_st(c, 0)); break;      /* FCHS */
            case 1: x87_set_st(c, 0, fabs(x87_st(c, 0))); break; /* FABS */
            case 4: x87_compare(c, 0); break;                    /* FTST */
            case 5: {                                            /* FXAM */
                double a = x87_st(c, 0);
                int c1 = signbit(a) ? 1 : 0;
                if (c->fpu_sp == 0) x87_set_cc(c, 1, 0, c1, 1);
                else if (isnan(a)) x87_set_cc(c, 0, 0, c1, 1);
                else if (isinf(a)) x87_set_cc(c, 0, 1, c1, 1);
                else if (a == 0) x87_set_cc(c, 1, 0, c1, 0);
                else x87_set_cc(c, 0, 1, c1, 0);
                break;
            }
            default: break;
            }
        } else if (reg == 5) {
            static const double consts[8] = {
                1.0, 3.32192809488736234787, 1.44269504088896340736,
                3.14159265358979323846, 0.30102999566398119521,
                0.69314718055994530942, 0.0, 0.0
            };
            if (rm < 7) x87_push(c, consts[rm]); /* FLD1..FLDZ */
        } else if (reg == 6) {
            double a = x87_st(c, 0);
            switch (rm) {
            case 0: x87_set_st(c, 0, exp2(a) - 1.0); break;     /* F2XM1 */
            case 1: {                                            /* FYL2X */
                double b = x87_pop(c);
                x87_set_st(c, 0, b * log2(a));
                break;
            }
            case 2: x87_push(c, 1.0);                           /* FPTAN */
                    x87_set_st(c, 1, tan(a)); break;
            case 3: {                                            /* FPATAN */
                double b = x87_pop(c);
                x87_set_st(c, 0, atan2(b, a));
                break;
            }
            case 4: {                                            /* FXTRACT */
                int e;
                double m = frexp(a, &e);
                x87_set_st(c, 0, m * 2.0);
                x87_push(c, (double)(e - 1));
                break;
            }
            case 5: case 6: break; /* FPREM1/FDECSTP: approx below */
            case 7: break;         /* FINCSTP */
            }
            if (rm == 5) { /* FPREM1 */
                double b = x87_st(c, 1);
                if (b != 0) x87_set_st(c, 0, remainder(a, b));
            }
        } else if (reg == 7) {
            double a = x87_st(c, 0);
            switch (rm) {
            case 0: {                                            /* FPREM */
                double b = x87_st(c, 1);
                if (b != 0) x87_set_st(c, 0, fmod(a, b));
                break;
            }
            case 1: {                                            /* FYL2XP1 */
                double b = x87_pop(c);
                x87_set_st(c, 0, b * log2(a + 1.0));
                break;
            }
            case 2: x87_set_st(c, 0, sqrt(a)); break;            /* FSQRT */
            case 3: {                                            /* FSINCOS */
                x87_set_st(c, 0, sin(a));
                x87_push(c, cos(a));
                break;
            }
            case 4: x87_set_st(c, 0, x87_round(c, a)); break;    /* FRNDINT */
            case 5: x87_set_st(c, 0, a * exp2(trunc(x87_st(c, 1)))); break;
            case 6: x87_set_st(c, 0, sin(a)); break;             /* FSIN */
            case 7: x87_set_st(c, 0, cos(a)); break;             /* FCOS */
            }
        }
        break;
    case 0xDA:
        if (d->modrm == 0xE9) { /* FUCOMPP */
            x87_compare(c, x87_st(c, 1));
            x87_pop(c); x87_pop(c);
        }
        break;
    case 0xDB:
        if (reg == 4) {
            if (rm == 2) c->fpu_sw &= ~0x80FF;      /* FNCLEX */
            else if (rm == 3) x87_init(c);          /* FNINIT */
            /* FENI/FDISI/FSETPM: no-ops */
        } else if (reg == 5) x87_compare_eflags(c, x87_st(c, rm)); /* FUCOMI */
        else if (reg == 6) x87_compare_eflags(c, x87_st(c, rm));   /* FCOMI */
        break;
    case 0xDC: /* FADD/FMUL ST(i),ST; FSUBR/FSUB/FDIVR/FDIV ST(i),ST */
        if (reg == 0) x87_set_st(c, rm, x87_st(c, rm) + x87_st(c, 0));
        else if (reg == 1) x87_set_st(c, rm, x87_st(c, rm) * x87_st(c, 0));
        else if (reg == 4) x87_set_st(c, rm, x87_st(c, 0) - x87_st(c, rm));
        else if (reg == 5) x87_set_st(c, rm, x87_st(c, rm) - x87_st(c, 0));
        else if (reg == 6) x87_set_st(c, rm, x87_st(c, 0) / x87_st(c, rm));
        else if (reg == 7) x87_set_st(c, rm, x87_st(c, rm) / x87_st(c, 0));
        break;
    case 0xDD:
        if (reg == 0) { /* FFREE ST(i): approximate by zeroing tag only
                           for ST(0); deeper frees are rare in DOS code */
            if (rm == 0) x87_pop(c);
        } else if (reg == 2) x87_set_st(c, rm, x87_st(c, 0));       /* FST */
        else if (reg == 3) { x87_set_st(c, rm, x87_st(c, 0)); x87_pop(c); }
        else if (reg == 4) x87_compare(c, x87_st(c, rm));           /* FUCOM */
        else if (reg == 5) { x87_compare(c, x87_st(c, rm)); x87_pop(c); }
        break;
    case 0xDE: /* popping arith ST(i),ST */
        if (d->modrm == 0xD9) { /* FCOMPP */
            x87_compare(c, x87_st(c, 1));
            x87_pop(c); x87_pop(c);
        } else if (reg == 0 || reg == 1 || reg >= 4) {
            double a = x87_st(c, rm), b = x87_st(c, 0), r;
            if (reg == 0) r = a + b;
            else if (reg == 1) r = a * b;
            else if (reg == 4) r = b - a;      /* FSUBRP */
            else if (reg == 5) r = a - b;      /* FSUBP */
            else if (reg == 6) r = b / a;      /* FDIVRP */
            else r = a / b;                    /* FDIVP */
            x87_set_st(c, rm, r);
            x87_pop(c);
        }
        break;
    default: /* 0xDF */
        if (reg == 0) { if (rm == 0) x87_pop(c); }        /* FFREEP */
        else if (reg == 4 && rm == 0) c->ax.x = x87_status(c); /* FNSTSW AX */
        else if (reg == 5) { x87_compare_eflags(c, x87_st(c, rm)); x87_pop(c); }
        else if (reg == 6) { x87_compare_eflags(c, x87_st(c, rm)); x87_pop(c); }
        break;
    }
}



/* Instruction ring buffer for wrong-return diagnosis (YMD_TRACE_RING). */
static struct { uint16_t cs, ip, ax, bx, ss, sp; uint8_t op; } interp_ring[256];
static unsigned interp_ring_pos;
void interp_dump_ring(void)
{
    if (!getenv("YMD_TRACE_RING")) return;
    unsigned n = interp_ring_pos < 256 ? interp_ring_pos : 256;
    for (unsigned i = 0; i < n; i++) {
        unsigned j = (interp_ring_pos - n + i) & 255;
        rt_log("ring %04x:%04x op %02x ax %04x bx %04x ss:sp %04x:%04x",
               interp_ring[j].cs, interp_ring[j].ip, interp_ring[j].op,
               interp_ring[j].ax, interp_ring[j].bx,
               interp_ring[j].ss, interp_ring[j].sp);
    }
}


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
            if (getenv("PAL_DEBUG_LEFT")) rt_log("F000 dispatch %04x sp %04x entry_sp %04x ss %04x entry_ss %04x", ip, c->sp, entry_sp, c->ss, entry_ss);
            rt_call_far(c, 0xF000, ip);
            if (getenv("PAL_DEBUG_LEFT")) rt_log("F000 returned ret %04x:%04x sp %04x entry_sp %04x", c->ret_cs, c->ret_ip, c->sp, entry_sp);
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
            } else if (op == 0x67) {
                d.addr32 = 1;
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
                  if (ring_at == -2) { const char *e = getenv("PAL_RING_ICOUNT"); ring_at = e ? atoll(e) : -1; }
                  if (ring_at > 0 && (long long)c->icount >= ring_at) unsupported(c, start, op); }
                if (c->icount >= rt_next_check_icount || rt_interrupt_waiting)
                    rt_poll_events(c);
            }
        }
        if (c->cs == 0xF000 && getenv("PAL_TRAP_F000")) unsupported(c, start, op);
        if (pc_hist_on < 0) { pc_hist_on = getenv("PAL_PC_HIST") != NULL; if (pc_hist_on) atexit(pc_hist_dump); }
        if (pc_hist_on) { pc_hist[start]++; pc_hist_cs[start] = c->cs; }
        trace_ring[trace_ring_pos & 8191] = (typeof(trace_ring[0])){c->cs, start, c->ax.x, c->bx.x, c->cx.x, c->dx.x, c->ds, c->es, c->ss, c->sp, c->si, c->di, op};
        trace_ring_pos++;
        /* Cache the getenv -- per-instruction getenv cost ~69 ns,
         * comparable to the whole interpreted instruction (PEVIL fix7).
         * PAL_TRACE_MODULE=NAME logs every interpreted instruction of
         * that module (PEVIL's PAL_TRACE_PLAY/PLAY special case,
         * generalised; the value "1" traces every module). */
        static const char *trace_module;
        static int trace_checked;
        if (!trace_checked) { trace_checked = 1; trace_module = getenv("PAL_TRACE_MODULE"); }
        if (trace_module && (strcmp(trace_module, "1") == 0 || (entry_module && strcmp(trace_module, entry_module->name) == 0))) {
            rt_log("%s %04x:%04x op %02x ax %04x bx %04x cx %04x dx %04x ds %04x es %04x ss:sp %04x:%04x",
                   entry_module ? entry_module->name : "-", c->cs, start, op, c->ax.x, c->bx.x, c->cx.x, c->dx.x, c->ds, c->es, c->ss, c->sp);
        }
        uint16_t next;
        switch (op) {
        case 0xD8: case 0xD9: case 0xDA: case 0xDB:
        case 0xDC: case 0xDD: case 0xDE: case 0xDF:
            x87_exec(c, &d, op, start);
            break;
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
            } else if (op2 == 0xA4 || op2 == 0xA5 || op2 == 0xAC || op2 == 0xAD) {
                /* SHLD/SHRD r/m, r, imm8/CL (PAL font/render code) */
                decode_modrm(c, &d);
                unsigned count = (op2 & 1) ? (c->cx.b.l & 31) : (fetch8(c, &d) & 31);
                if (count) {
                    if (d.op32) {
                        uint32_t dst = get_rm32(c, &d), src = get_reg32(c, d.reg), r;
                        if (op2 < 0xAC) { r = (dst << count) | (count >= 32 ? 0 : src >> (32 - count));
                            c->flags = (uint16_t)((c->flags & ~F_CF) | ((dst >> (32 - count)) & 1 ? F_CF : 0)); }
                        else { r = (dst >> count) | (count >= 32 ? 0 : src << (32 - count));
                            c->flags = (uint16_t)((c->flags & ~F_CF) | ((dst >> (count - 1)) & 1 ? F_CF : 0)); }
                        set_rm32(c, &d, r);
                        c->flags &= ~(F_ZF | F_SF | F_PF);
                        if (!r) c->flags |= F_ZF; if (r >> 31) c->flags |= F_SF;
                        if (!__builtin_parity(r & 0xFF)) c->flags |= F_PF;
                    } else {
                        uint16_t dst = get_rm16(c, &d), src = *reg16(c, d.reg);
                        unsigned n = count & 15;
                        if (n) {
                            uint16_t r;
                            if (op2 < 0xAC) { r = (uint16_t)((dst << n) | (src >> (16 - n)));
                                c->flags = (uint16_t)((c->flags & ~F_CF) | ((dst >> (16 - n)) & 1 ? F_CF : 0)); }
                            else { r = (uint16_t)((dst >> n) | (src << (16 - n)));
                                c->flags = (uint16_t)((c->flags & ~F_CF) | ((dst >> (n - 1)) & 1 ? F_CF : 0)); }
                            set_rm16(c, &d, r);
                            c->flags &= ~(F_ZF | F_SF | F_PF);
                            if (!r) c->flags |= F_ZF; if (r & 0x8000) c->flags |= F_SF;
                            if (!__builtin_parity(r & 0xFF)) c->flags |= F_PF;
                        }
                    }
                }
            } else if (op2 == 0xBC || op2 == 0xBD) { /* BSF/BSR r, r/m */
                decode_modrm(c, &d);
                uint32_t v = d.op32 ? get_rm32(c, &d) : get_rm16(c, &d);
                if (!v) { c->flags |= F_ZF; }
                else {
                    c->flags &= ~F_ZF;
                    int bit = op2 == 0xBC ? __builtin_ctz(v) : 31 - __builtin_clz(v);
                    if (d.op32) set_reg32(c, d.reg, (uint32_t)bit);
                    else *reg16(c, d.reg) = (uint16_t)bit;
                }
            } else if (op2 == 0xA3 || op2 == 0xAB || op2 == 0xB3 || op2 == 0xBB || op2 == 0xBA) {
                /* BT/BTS/BTR/BTC r/m, r/imm8 */
                decode_modrm(c, &d);
                unsigned bit = op2 == 0xBA ? fetch8(c, &d)
                    : (d.op32 ? get_reg32(c, d.reg) : *reg16(c, d.reg));
                int kind = op2 == 0xBA ? d.reg : (op2 >> 3) & 3; /* 4 BT 5 BTS 6 BTR 7 BTC (BA) */
                if (d.op32) {
                    uint32_t v = get_rm32(c, &d); bit &= 31;
                    c->flags = (uint16_t)((c->flags & ~F_CF) | ((v >> bit) & 1 ? F_CF : 0));
                    if (op2 != 0xA3) {
                        if (kind == 5 || op2 == 0xAB) v |= 1u << bit;
                        else if (kind == 6 || op2 == 0xB3) v &= ~(1u << bit);
                        else if (kind == 7 || op2 == 0xBB) v ^= 1u << bit;
                        if (op2 != 0xBA || kind >= 5) set_rm32(c, &d, v);
                    }
                } else {
                    uint16_t v = get_rm16(c, &d); bit &= 15;
                    c->flags = (uint16_t)((c->flags & ~F_CF) | ((v >> bit) & 1 ? F_CF : 0));
                    if (op2 != 0xA3) {
                        if (kind == 5 || op2 == 0xAB) v |= (uint16_t)(1u << bit);
                        else if (kind == 6 || op2 == 0xB3) v &= (uint16_t)~(1u << bit);
                        else if (kind == 7 || op2 == 0xBB) v ^= (uint16_t)(1u << bit);
                        if (op2 != 0xBA || kind >= 5) set_rm16(c, &d, v);
                    }
                }
            } else if (op2 == 0xC0 || op2 == 0xC1) { /* XADD r/m, r */
                decode_modrm(c, &d);
                if (op2 == 0xC0) {
                    uint8_t a = get_rm8(c, &d), b = *reg8(c, d.reg);
                    set_rm8(c, &d, alu8(c, 0, a, b)); *reg8(c, d.reg) = a;
                } else if (d.op32) {
                    uint32_t a = get_rm32(c, &d), b = get_reg32(c, d.reg);
                    set_rm32(c, &d, alu32(c, 0, a, b)); set_reg32(c, d.reg, a);
                } else {
                    uint16_t a = get_rm16(c, &d), b = *reg16(c, d.reg);
                    set_rm16(c, &d, alu16(c, 0, a, b)); *reg16(c, d.reg) = a;
                }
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
            {
                uint16_t saved_return_ip = c->int_return_ip;
                c->int_return_ip = d.ip;
                rt_int(c, number);
                /* Guest FP-emulator handlers advance the return IP
                 * past inline FP bytes; honour that as the next IP. */
                if (c->int_return_ip != d.ip) d.ip = c->int_return_ip;
                c->int_return_ip = saved_return_ip;
            }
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
            if (getenv("PAL_DEBUG_LEFT")) rt_log("E8 at %04x ret %04x sp %04x entry_sp %04x ss %04x entry_ss %04x", start, c->ret_ip, c->sp, entry_sp, c->ss, entry_ss);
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
                case 0: case 1: alu32(c, 4, v, fetch16(c, &d) | ((uint32_t)fetch16(c, &d) << 16)); break;
                case 2: set_rm32(c, &d, ~v); break;
                case 3: { uint32_t r = alu32(c, 5, 0, v); set_rm32(c, &d, r);
                          c->flags = (uint16_t)((c->flags & ~F_CF) | (v ? F_CF : 0)); break; }
                case 4: { uint64_t r = (uint64_t)get_reg32(c, 0) * v;
                          set_reg32(c, 0, (uint32_t)r); set_reg32(c, 2, (uint32_t)(r >> 32));
                          c->flags = (uint16_t)((c->flags & ~(F_CF | F_OF)) | ((r >> 32) ? F_CF | F_OF : 0)); break; }
                case 5: { int64_t r = (int64_t)(int32_t)get_reg32(c, 0) * (int32_t)v;
                          set_reg32(c, 0, (uint32_t)r); set_reg32(c, 2, (uint32_t)((uint64_t)r >> 32));
                          c->flags = (uint16_t)((c->flags & ~(F_CF | F_OF)) |
                              (r != (int32_t)r ? F_CF | F_OF : 0)); break; }
                case 6: { uint64_t dvd = ((uint64_t)get_reg32(c, 2) << 32) | get_reg32(c, 0);
                          if (!v || dvd / v > 0xFFFFFFFFull) rt_fatal("interpreter: DIV32 overflow");
                          set_reg32(c, 0, (uint32_t)(dvd / v)); set_reg32(c, 2, (uint32_t)(dvd % v)); break; }
                default: { int64_t dvd = (int64_t)(((uint64_t)get_reg32(c, 2) << 32) | get_reg32(c, 0));
                          if (!(int32_t)v) rt_fatal("interpreter: IDIV32 by zero");
                          int64_t q = dvd / (int32_t)v;
                          if (q > 0x7FFFFFFFll || q < -0x80000000ll) rt_fatal("interpreter: IDIV32 overflow");
                          set_reg32(c, 0, (uint32_t)q); set_reg32(c, 2, (uint32_t)(dvd % (int32_t)v)); break; }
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

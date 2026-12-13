/* Runtime for recompiled real-mode x86 code: AIR (爆笑出擊, IBM PC).
 *
 * Forked from pevil/runtime/rt.h (derived from rusty-bin/runtime/rt.h:
 * generic CPU core: Cpu struct, flags, ALU helpers, memory accessors),
 * adapted for IBM PC: the VGA
 * aperture A0000h-AFFFFh is MMIO (planar VGA in machine.c), text memory at
 * B8000h is plain memory rendered by machine.c, and DOS/BIOS services live
 * in dos.c/machine.c.  Decimal-adjust helpers op_daa/op_das/op_aaa/op_aas/
 * op_aam/op_aad are static inline because the recompiler emits calls. */
#ifndef RUSTY_RT_H
#define RUSTY_RT_H

#include <stddef.h>
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>

typedef union {
    uint16_t x;
    struct {
        uint8_t l;
        uint8_t h;
    } b;
} Reg16;

struct RtModule;
void rt_log(const char *format, ...);

typedef struct Cpu {
    Reg16 ax, bx, cx, dx;
    uint16_t si, di, bp, sp;
    uint16_t axh, bxh, cxh, dxh, sih, dih, bph, sph; /* 386 high halves (66h) */
    uint16_t cs, ds, es, ss, fs, gs;
    uint16_t flags;
    uint16_t ret_ip, ret_cs;
    /* x87 model (interp.c): register stack as doubles, st[fpu_sp-1]
     * is ST(0); fpu_sw holds condition-code bits C0..C3. */
    double fpu_st[8];
    int fpu_sp;
    uint16_t fpu_cw;
    uint16_t fpu_sw;
    int fpu_started;
    /* Software-INT return frame (interp.c sets before rt_int):
     * Borland Pascal's FPU patch handlers (INT 34h-3Eh) read and
     * rewrite the return address on the stack, so a guest handler
     * must see the real CS:IP, not FAKE_RETURN_IP.  int_resume_*
     * carries the (possibly rewritten) iret target back to the
     * interpreter loop. */
    uint16_t int_ret_cs, int_ret_ip;
    int int_ret_valid;
    uint16_t int_resume_cs, int_resume_ip;
    int int_resume_valid;
    uint8_t *mem;
    const struct RtModule *module;
    uint16_t load_seg;
    uint64_t icount;
} Cpu;

typedef void (*RtFunc)(Cpu *c);

/* The binary keeps no original bytes, only FNV-1a 64 hashes of them. "print_hash" = hash of the first code bytes
 * of the function in the image (only its own instructions, print_length bytes, at most 8): identifies the module
 * when its signature bytes (data at the image start) have changed. */
typedef struct {
    uint16_t segment;
    uint16_t offset;
    RtFunc func;
    uint64_t print_hash;
    uint8_t print_length;
} RtEntry;

/* A recompiled module: its image starts at offset "base" of its segment. "signature_hash" = hash of the first 32
 * image bytes, where a byte with a clear bit in "mask" counts as 0 (the module writes it itself: CS variables such
 * as overlay entry slots). */
#define RT_SIGNATURE_SIZE 32

typedef struct RtModule {
    const char *name;
    uint16_t base;
    uint64_t signature_hash;
    uint32_t mask;
    const RtEntry *entries;
} RtModule;

/* The link table: all recompiled modules, the program named on the command line, and the resident drivers that
 * the loader runs first ("FILE.COM options"). */
extern const RtModule *const rt_modules[];
extern const RtModule *const rt_main_module;
extern const char *const rt_drivers[];

/* The original file of a module and the FNV-1a 64 hash of its bytes: at start the runtime hashes the game files and
 * uses only the modules whose file matches (the Japanese and English code files share their first bytes). */
typedef struct {
    const RtModule *module;
    const char *file;
    uint64_t hash;
} RtModuleFile;

extern const RtModuleFile rt_module_files[];

#define F_CF 0x0001
#define F_PF 0x0004
#define F_AF 0x0010
#define F_ZF 0x0040
#define F_SF 0x0080
#define F_TF 0x0100
#define F_IF 0x0200
#define F_DF 0x0400
#define F_OF 0x0800

#define F_ARITH (F_CF | F_PF | F_AF | F_ZF | F_SF | F_OF)

#define FLAG_CF(c) (((c)->flags & F_CF) != 0)
#define FLAG_PF(c) (((c)->flags & F_PF) != 0)
#define FLAG_ZF(c) (((c)->flags & F_ZF) != 0)
#define FLAG_SF(c) (((c)->flags & F_SF) != 0)
#define FLAG_OF(c) (((c)->flags & F_OF) != 0)
#define STEP(n) ((c->flags & F_DF) ? -(n) : (n))

#define RT_MEMORY_SIZE 0x110000

static inline uint32_t rt_linear(uint16_t seg, uint16_t off)
{
    return (((uint32_t)seg << 4) + off) & 0xFFFFF;
}

uint8_t machine_mmio_read8(Cpu *c, uint32_t linear);
uint8_t ems_read8(uint32_t linear);
void ems_write8(uint32_t linear, uint8_t value);
int ems_int67(Cpu *c);
void machine_mmio_write8(Cpu *c, uint32_t linear, uint8_t value);

static inline uint8_t rd8(Cpu *c, uint16_t seg, uint16_t off)
{
    uint32_t linear = rt_linear(seg, off);
    if (linear >= 0xA0000 && linear < 0xB0000) return machine_mmio_read8(c, linear);
    if (linear >= 0xE0000 && linear < 0xF0000) return ems_read8(linear);
    return c->mem[linear];
}

uint16_t machine_mmio_read16(Cpu *c, uint32_t linear);
void machine_mmio_write16(Cpu *c, uint32_t linear, uint16_t value);

static inline uint16_t rd16(Cpu *c, uint16_t seg, uint16_t off)
{
    uint32_t linear = rt_linear(seg, off);
    if (linear >= 0xA0000 && linear < 0xB0000 && !(off & 1)) return machine_mmio_read16(c, linear);
    return (uint16_t)(rd8(c, seg, off) | (rd8(c, seg, (uint16_t)(off + 1)) << 8));
}

/* Counts every event that can change the machine state or depend on the time: a memory write that changes a byte,
 * VRAM/EGC accesses, port I/O, interrupt calls, event checks. rt_poll_loop uses it to find idle loops. */
extern uint64_t rt_changes;
extern uint16_t rt_current_ip;

static inline void wr8(Cpu *c, uint16_t seg, uint16_t off, uint8_t value)
{
    uint32_t linear = rt_linear(seg, off);
    if (linear >= 0xA0000 && linear < 0xB0000) {
        machine_mmio_write8(c, linear, value);
        return;
    }
    if (linear >= 0xE0000 && linear < 0xF0000) {
        ems_write8(linear, value);
        return;
    }
    if (c->mem[linear] != value) rt_changes++;
    {
        static long watch = -2;
        if (watch == -2) {
            const char *env = getenv("MAGIC_WATCH");
            watch = env ? strtol(env, 0, 0) : -1;
        }
        if (watch >= 0 && linear >= (uint32_t)watch && linear < (uint32_t)watch + 2)
            rt_log("watch %05x (%04x:%04x) <- %02x module %s cs:ip %04x:%04x ret %04x ss:sp %04x:%04x bp %04x "
                   "ax %04x bx %04x cx %04x dx %04x si %04x di %04x ds %04x es %04x icount %llu",
                   linear, seg, off, value, c->module ? c->module->name : "(none)", c->cs,
                   rt_current_ip, c->ret_ip, c->ss, c->sp, c->bp, c->ax.x, c->bx.x, c->cx.x, c->dx.x,
                   c->si, c->di, c->ds, c->es, (unsigned long long)c->icount);
    }
    c->mem[linear] = value;
}

static inline void wr16(Cpu *c, uint16_t seg, uint16_t off, uint16_t value)
{
    uint32_t linear = rt_linear(seg, off);
    if (linear >= 0xA0000 && linear < 0xB0000 && !(off & 1)) {
        machine_mmio_write16(c, linear, value);
        return;
    }
    wr8(c, seg, off, (uint8_t)value);
    wr8(c, seg, (uint16_t)(off + 1), (uint8_t)(value >> 8));
}

static inline void push16(Cpu *c, uint16_t value)
{
    c->sp -= 2;
    wr16(c, c->ss, c->sp, value);
}

static inline uint16_t pop16(Cpu *c)
{
    uint16_t value = rd16(c, c->ss, c->sp);
    c->sp += 2;
    return value;
}

/* Flags of the ALU operations, inline: the generated code calls them often. */
static inline uint16_t alu_parity(uint8_t value)
{
    value ^= value >> 4;
    value ^= value >> 2;
    value ^= value >> 1;
    return (value & 1) ? 0 : F_PF;
}

static inline void alu_szp8(Cpu *c, uint8_t r)
{
    c->flags |= alu_parity(r) | (r == 0 ? F_ZF : 0) | ((r & 0x80) ? F_SF : 0);
}

static inline void alu_szp16(Cpu *c, uint16_t r)
{
    c->flags |= alu_parity((uint8_t)r) | (r == 0 ? F_ZF : 0) | ((r & 0x8000) ? F_SF : 0);
}

static inline uint8_t alu_add8c(Cpu *c, uint8_t a, uint8_t b, unsigned carry)
{
    unsigned r = (unsigned)a + b + carry;
    uint8_t v = (uint8_t)r;
    c->flags &= ~F_ARITH;
    c->flags |= (r > 0xFF ? F_CF : 0) | (((a ^ b ^ v) & 0x10) ? F_AF : 0) | (((a ^ v) & (b ^ v) & 0x80) ? F_OF : 0);
    alu_szp8(c, v);
    return v;
}

static inline uint16_t alu_add16c(Cpu *c, uint16_t a, uint16_t b, unsigned carry)
{
    uint32_t r = (uint32_t)a + b + carry;
    uint16_t v = (uint16_t)r;
    c->flags &= ~F_ARITH;
    c->flags |= (r > 0xFFFF ? F_CF : 0) | (((a ^ b ^ v) & 0x10) ? F_AF : 0) | (((a ^ v) & (b ^ v) & 0x8000) ? F_OF : 0);
    alu_szp16(c, v);
    return v;
}

static inline uint8_t alu_sub8c(Cpu *c, uint8_t a, uint8_t b, unsigned borrow)
{
    unsigned r = (unsigned)a - b - borrow;
    uint8_t v = (uint8_t)r;
    c->flags &= ~F_ARITH;
    c->flags |= (((unsigned)b + borrow > a) ? F_CF : 0) | (((a ^ b ^ v) & 0x10) ? F_AF : 0) | (((a ^ b) & (a ^ v) & 0x80) ? F_OF : 0);
    alu_szp8(c, v);
    return v;
}

static inline uint16_t alu_sub16c(Cpu *c, uint16_t a, uint16_t b, unsigned borrow)
{
    uint32_t r = (uint32_t)a - b - borrow;
    uint16_t v = (uint16_t)r;
    c->flags &= ~F_ARITH;
    c->flags |= (((uint32_t)b + borrow > a) ? F_CF : 0) | (((a ^ b ^ v) & 0x10) ? F_AF : 0) | (((a ^ b) & (a ^ v) & 0x8000) ? F_OF : 0);
    alu_szp16(c, v);
    return v;
}

static inline uint8_t alu_add8(Cpu *c, uint8_t a, uint8_t b) { return alu_add8c(c, a, b, 0); }
static inline uint16_t alu_add16(Cpu *c, uint16_t a, uint16_t b) { return alu_add16c(c, a, b, 0); }
static inline uint8_t alu_adc8(Cpu *c, uint8_t a, uint8_t b) { return alu_add8c(c, a, b, FLAG_CF(c)); }
static inline uint16_t alu_adc16(Cpu *c, uint16_t a, uint16_t b) { return alu_add16c(c, a, b, FLAG_CF(c)); }
static inline uint8_t alu_sub8(Cpu *c, uint8_t a, uint8_t b) { return alu_sub8c(c, a, b, 0); }
static inline uint16_t alu_sub16(Cpu *c, uint16_t a, uint16_t b) { return alu_sub16c(c, a, b, 0); }
static inline uint8_t alu_sbb8(Cpu *c, uint8_t a, uint8_t b) { return alu_sub8c(c, a, b, FLAG_CF(c)); }
static inline uint16_t alu_sbb16(Cpu *c, uint16_t a, uint16_t b) { return alu_sub16c(c, a, b, FLAG_CF(c)); }

static inline uint8_t alu_logic8(Cpu *c, uint8_t v)
{
    c->flags &= ~F_ARITH;
    alu_szp8(c, v);
    return v;
}

static inline uint16_t alu_logic16(Cpu *c, uint16_t v)
{
    c->flags &= ~F_ARITH;
    alu_szp16(c, v);
    return v;
}

static inline uint8_t alu_and8(Cpu *c, uint8_t a, uint8_t b) { return alu_logic8(c, a & b); }
static inline uint16_t alu_and16(Cpu *c, uint16_t a, uint16_t b) { return alu_logic16(c, a & b); }
static inline uint8_t alu_or8(Cpu *c, uint8_t a, uint8_t b) { return alu_logic8(c, a | b); }
static inline uint16_t alu_or16(Cpu *c, uint16_t a, uint16_t b) { return alu_logic16(c, a | b); }
static inline uint8_t alu_xor8(Cpu *c, uint8_t a, uint8_t b) { return alu_logic8(c, a ^ b); }
static inline uint16_t alu_xor16(Cpu *c, uint16_t a, uint16_t b) { return alu_logic16(c, a ^ b); }

static inline uint8_t alu_inc8(Cpu *c, uint8_t a)
{
    uint16_t carry = c->flags & F_CF;
    uint8_t v = alu_add8c(c, a, 1, 0);
    c->flags = (c->flags & ~F_CF) | carry;
    return v;
}

static inline uint16_t alu_inc16(Cpu *c, uint16_t a)
{
    uint16_t carry = c->flags & F_CF;
    uint16_t v = alu_add16c(c, a, 1, 0);
    c->flags = (c->flags & ~F_CF) | carry;
    return v;
}

static inline uint8_t alu_dec8(Cpu *c, uint8_t a)
{
    uint16_t carry = c->flags & F_CF;
    uint8_t v = alu_sub8c(c, a, 1, 0);
    c->flags = (c->flags & ~F_CF) | carry;
    return v;
}

static inline uint16_t alu_dec16(Cpu *c, uint16_t a)
{
    uint16_t carry = c->flags & F_CF;
    uint16_t v = alu_sub16c(c, a, 1, 0);
    c->flags = (c->flags & ~F_CF) | carry;
    return v;
}

static inline uint8_t alu_neg8(Cpu *c, uint8_t a) { return alu_sub8c(c, 0, a, 0); }
static inline uint16_t alu_neg16(Cpu *c, uint16_t a) { return alu_sub16c(c, 0, a, 0); }

uint8_t alu_shl8(Cpu *c, uint8_t a, uint8_t count);
uint16_t alu_shl16(Cpu *c, uint16_t a, uint8_t count);
uint8_t alu_shr8(Cpu *c, uint8_t a, uint8_t count);
uint16_t alu_shr16(Cpu *c, uint16_t a, uint8_t count);
uint8_t alu_sar8(Cpu *c, uint8_t a, uint8_t count);
uint16_t alu_sar16(Cpu *c, uint16_t a, uint8_t count);
uint8_t alu_rol8(Cpu *c, uint8_t a, uint8_t count);
uint16_t alu_rol16(Cpu *c, uint16_t a, uint8_t count);
uint8_t alu_ror8(Cpu *c, uint8_t a, uint8_t count);
uint16_t alu_ror16(Cpu *c, uint16_t a, uint8_t count);
uint8_t alu_rcl8(Cpu *c, uint8_t a, uint8_t count);
uint16_t alu_rcl16(Cpu *c, uint16_t a, uint8_t count);
uint8_t alu_rcr8(Cpu *c, uint8_t a, uint8_t count);
uint16_t alu_rcr16(Cpu *c, uint16_t a, uint8_t count);

void op_mul8(Cpu *c, uint8_t v);
void op_mul16(Cpu *c, uint16_t v);
void op_imul8(Cpu *c, uint8_t v);
void op_imul16(Cpu *c, uint16_t v);
uint16_t op_imul_trunc16(Cpu *c, uint16_t a, uint16_t b);
void op_div8(Cpu *c, uint8_t v);
void op_div16(Cpu *c, uint16_t v);
void op_idiv8(Cpu *c, uint8_t v);
void op_idiv16(Cpu *c, uint16_t v);
void op_pusha(Cpu *c);
void op_popa(Cpu *c);
void op_pushf(Cpu *c);
void op_popf(Cpu *c);
void op_cbw(Cpu *c);
void op_cwd(Cpu *c);
void op_lahf(Cpu *c);
void op_sahf(Cpu *c);
void op_xlatb(Cpu *c);
void op_enter(Cpu *c, uint16_t size, uint8_t level);

/* Decimal-adjust helpers (DAA/DAS/AAA/AAS/AAM/AAD), adapted from the
 * interpreter in rusty-bin/runtime/interp.c. The recompiler emits calls
 * to these (see tools/recomp/lift.py); they are static inline here so the
 * generated C compiles without linking the interpreter. */
void rt_fatal(const char *format, ...); /* forward decl; also declared below */
static inline void op_daa_sub(Cpu *c, int subtract)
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
    c->flags &= ~(F_ZF | F_SF | F_PF);
    alu_szp8(c, c->ax.b.l);
}
static inline void op_daa(Cpu *c) { op_daa_sub(c, 0); }
static inline void op_das(Cpu *c) { op_daa_sub(c, 1); }
static inline void op_aaa_sub(Cpu *c, int subtract)
{
    if ((c->ax.b.l & 0x0F) > 9 || (c->flags & F_AF)) {
        c->ax.b.l = (uint8_t)(subtract ? c->ax.b.l - 6 : c->ax.b.l + 6);
        c->ax.b.h = (uint8_t)(subtract ? c->ax.b.h - 1 : c->ax.b.h + 1);
        c->flags |= F_AF | F_CF;
    } else {
        c->flags &= ~(F_AF | F_CF);
    }
    c->ax.b.l &= 0x0F;
}
static inline void op_aaa(Cpu *c) { op_aaa_sub(c, 0); }
static inline void op_aas(Cpu *c) { op_aaa_sub(c, 1); }
static inline void op_aam(Cpu *c, uint8_t base)
{
    if (!base) rt_fatal("AAM 0");
    c->ax.b.h = c->ax.b.l / base;
    c->ax.b.l = c->ax.b.l % base;
    c->flags &= ~(F_ZF | F_SF | F_PF);
    alu_szp8(c, c->ax.b.l);
}
static inline void op_aad(Cpu *c, uint8_t base)
{
    c->ax.b.l = (uint8_t)(c->ax.b.h * base + c->ax.b.l);
    c->ax.b.h = 0;
    c->flags &= ~(F_ZF | F_SF | F_PF);
    alu_szp8(c, c->ax.b.l);
}

void rt_int(Cpu *c, uint8_t number);
int rt_module_interpret_only(const RtModule *module);

/* IBM PC machine (machine.c): ports, planar VGA, BIOS, keyboard, timer. */
void machine_init(Cpu *c);
void machine_poll_events(Cpu *c);
uint8_t machine_mmio_read8(Cpu *c, uint32_t linear);
uint8_t ems_read8(uint32_t linear);
void ems_write8(uint32_t linear, uint8_t value);
int ems_int67(Cpu *c);
void machine_mmio_write8(Cpu *c, uint32_t linear, uint8_t value);
int machine_bios_int(Cpu *c, uint8_t number);
void machine_end_of_interrupt(int slave);
#include <setjmp.h>
extern jmp_buf rt_irq_longjmp_jmp;
extern int rt_irq_longjmp_armed;
extern uint16_t rt_irq_longjmp_cs, rt_irq_longjmp_ip;
void machine_key_scancode(uint8_t code, int down);
void machine_flush_keyboard(Cpu *c);
void machine_set_exit_requested(void);
int machine_exit_requested(void);
uint64_t machine_frame_count(void);
int machine_write_screenshot(const char *path);
void machine_log_unknowns(void);
uint8_t machine_pic_mask(void);
void rt_install_bios_stubs(Cpu *c);
void machine_set_sdl(int enabled);
int machine_sdl_frame(void);

/* DOS (dos.c): MCB arena, EXEC loader, INT 21h file/memory services. */
void dos_init(Cpu *c, const char *game_dir, const char *overlay_dir);
int dos_run(Cpu *c, const char *name, const char *tail);
int dos_int21(Cpu *c);
uint16_t dos_current_psp(void);
void dos_log_unknowns(void);

/* Called at every backward jump: the full event check runs only when the instruction count reaches the next
 * planned event or an unmasked interrupt waits. */
void rt_poll_events(Cpu *c);
extern uint64_t rt_next_check_icount;
extern int rt_interrupt_waiting;
static inline void rt_poll(Cpu *c)
{
    if (c->icount >= rt_next_check_icount || rt_interrupt_waiting) rt_poll_events(c);
}

/* Before each backward jump. A pass of a loop that ends at the same jump with the same registers and flags as the
 * pass before, and changed nothing in between (rt_changes), repeats exactly until the next event: rt_loop_repeat
 * then adds the instruction count of the passes up to that event at once, as if they ran. */
extern uint32_t rt_loop_site;
extern uint64_t rt_loop_changes;
extern int rt_loop_saved;
void rt_loop_repeat(Cpu *c);
void rt_loop_sample(Cpu *c, uint32_t site);

static inline void rt_poll_loop(Cpu *c, uint16_t address)
{
    uint32_t site = ((uint32_t)c->cs << 16) | address;
    rt_loop_sample(c, site);
    if (site == rt_loop_site && rt_changes == rt_loop_changes) {
        rt_loop_repeat(c);
    } else {
        rt_loop_site = site;
        rt_loop_changes = rt_changes;
        rt_loop_saved = 0;
    }
    rt_poll(c);
}

/* After STI / POPF: a waiting interrupt is taken at once, as the CPU does after the next instruction. */
static inline void rt_poll_interrupts(Cpu *c)
{
    if (rt_interrupt_waiting && (c->flags & F_IF)) rt_poll_events(c);
}
uint8_t rt_in8(Cpu *c, uint16_t port);
uint16_t rt_in16(Cpu *c, uint16_t port);
void rt_out8(Cpu *c, uint16_t port, uint8_t value);
void rt_out16(Cpu *c, uint16_t port, uint16_t value);
void rt_halt(Cpu *c);
void rt_call_near(Cpu *c, uint16_t target);
void rt_jump_near(Cpu *c, uint16_t target);
int rt_check_return(Cpu *c, uint16_t expected);
void rt_call_far(Cpu *c, uint16_t segment, uint16_t offset);
void rt_jump_far(Cpu *c, uint16_t segment, uint16_t offset);
void rt_check_far_return(Cpu *c, uint16_t segment, uint16_t offset);
void rt_register_instance(const RtModule *module, uint16_t load_seg, uint16_t paragraphs);
void rt_unregister_instance(uint16_t load_seg);
void rt_resize_instance(uint16_t load_seg, uint16_t paragraphs);
const RtModule *rt_find_module(Cpu *c, uint16_t load_seg);
int rt_instance_segment(const char *name, uint16_t *load_seg);
int rt_vector_is_recompiled(Cpu *c, uint8_t number);
void rt_call_interrupt(Cpu *c, uint8_t number);
void rt_start(Cpu *c, uint16_t segment, uint16_t offset);
void rt_fell_off(Cpu *c, uint16_t address);
void rt_interpret(Cpu *c, uint16_t ip);
RtFunc rt_find_function(const RtModule *module, uint16_t image_segment, uint16_t offset);
void rt_fatal(const char *format, ...);
void rt_log(const char *format, ...);
#endif

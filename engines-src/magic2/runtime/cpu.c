/* CPU helpers and recompiled-module dispatch for AIR (爆笑出擊, IBM PC).
 * Forked from pevil/runtime/cpu.c (itself adapted from rusty-bin/runtime/rt.c):
 * module selection by file hash, snapshot state and PC-98 display hooks
 * removed; instances are registered explicitly by the DOS EXEC loader
 * (including EXEC AL=03h overlay loads, see dos.c).  Which modules are
 * interpret-only is decided by the generated table (rt_module_interpret_only
 * in work/gen/modules.c, or runtime/gen_stub.c before gen exists). */
#include "rt.h"

#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

uint64_t rt_changes;
jmp_buf rt_stop_jmp;
jmp_buf rt_irq_longjmp_jmp;
int rt_irq_longjmp_armed;
uint16_t rt_irq_longjmp_cs, rt_irq_longjmp_ip;
uint64_t rt_next_check_icount;
int rt_interrupt_waiting;
int rt_stop_armed;
uint32_t rt_loop_site;
uint64_t rt_loop_changes;
int rt_loop_saved;
static Cpu loop_registers;
static uint64_t loop_icount;

/* The registers and flags (the fields before ret_cs, and ret_cs): the state a pass of a loop works on. */
#define LOOP_STATE_SIZE (offsetof(Cpu, ret_cs) + sizeof(uint16_t))

/* MAGIC2_LOOP_SKIP=0 runs every pass (for the test that compares both ways). */
static int loop_skip = -1;

void rt_loop_repeat(Cpu *c)
{
    if (loop_skip < 0) {
        const char *setting = getenv("MAGIC2_LOOP_SKIP");
        loop_skip = !(setting && strcmp(setting, "0") == 0);
    }
    if (!loop_skip) return;
    if (!rt_loop_saved || memcmp(c, &loop_registers, LOOP_STATE_SIZE) != 0) {
        memcpy(&loop_registers, c, LOOP_STATE_SIZE);
        loop_icount = c->icount;
        rt_loop_saved = 1;
        return;
    }
    uint64_t pass = c->icount - loop_icount;
    if (pass > 0 && !rt_interrupt_waiting && c->icount < rt_next_check_icount)
        c->icount += (rt_next_check_icount - c->icount + pass - 1) / pass * pass;
    loop_icount = c->icount;
}

/* The 80186 and later mask the shift count to 5 bits; a count of 0 changes nothing. */
#define SHIFT_PREPARE() \
    count &= 0x1F;      \
    if (count == 0) return a;

uint8_t alu_shl8(Cpu *c, uint8_t a, uint8_t count)
{
    SHIFT_PREPARE()
    unsigned r = (unsigned)a << count;
    uint8_t v = (uint8_t)r;
    c->flags &= ~F_ARITH;
    c->flags |= ((r & 0x100) ? F_CF : 0);
    alu_szp8(c, v);
    if (((v & 0x80) != 0) != FLAG_CF(c)) c->flags |= F_OF;
    return v;
}

uint16_t alu_shl16(Cpu *c, uint16_t a, uint8_t count)
{
    SHIFT_PREPARE()
    uint32_t r = (uint32_t)a << count;
    uint16_t v = (uint16_t)r;
    c->flags &= ~F_ARITH;
    c->flags |= ((r & 0x10000) ? F_CF : 0);
    alu_szp16(c, v);
    if (((v & 0x8000) != 0) != FLAG_CF(c)) c->flags |= F_OF;
    return v;
}

uint8_t alu_shr8(Cpu *c, uint8_t a, uint8_t count)
{
    SHIFT_PREPARE()
    uint8_t v = (uint8_t)(count > 8 ? 0 : a >> count);
    c->flags &= ~F_ARITH;
    c->flags |= ((count <= 8 && ((a >> (count - 1)) & 1)) ? F_CF : 0) | ((a & 0x80) ? F_OF : 0);
    alu_szp8(c, v);
    return v;
}

uint16_t alu_shr16(Cpu *c, uint16_t a, uint8_t count)
{
    SHIFT_PREPARE()
    uint16_t v = (uint16_t)(count > 16 ? 0 : a >> count);
    c->flags &= ~F_ARITH;
    c->flags |= ((count <= 16 && ((a >> (count - 1)) & 1)) ? F_CF : 0) | ((a & 0x8000) ? F_OF : 0);
    alu_szp16(c, v);
    return v;
}

uint8_t alu_sar8(Cpu *c, uint8_t a, uint8_t count)
{
    SHIFT_PREPARE()
    int8_t s = (int8_t)a;
    unsigned n = count > 7 ? 7 : count;
    uint8_t v = (uint8_t)(s >> n);
    c->flags &= ~F_ARITH;
    c->flags |= (((s >> (count > 8 ? 7 : count - 1)) & 1) ? F_CF : 0);
    alu_szp8(c, v);
    return v;
}

uint16_t alu_sar16(Cpu *c, uint16_t a, uint8_t count)
{
    SHIFT_PREPARE()
    int16_t s = (int16_t)a;
    unsigned n = count > 15 ? 15 : count;
    uint16_t v = (uint16_t)(s >> n);
    c->flags &= ~F_ARITH;
    c->flags |= (((s >> (count > 16 ? 15 : count - 1)) & 1) ? F_CF : 0);
    alu_szp16(c, v);
    return v;
}

uint8_t alu_rol8(Cpu *c, uint8_t a, uint8_t count)
{
    SHIFT_PREPARE()
    unsigned n = count & 7;
    uint8_t v = (uint8_t)((a << n) | (a >> ((8 - n) & 7)));
    c->flags = (c->flags & ~(F_CF | F_OF)) | ((v & 1) ? F_CF : 0);
    if (((v & 0x80) != 0) != FLAG_CF(c)) c->flags |= F_OF;
    return v;
}

uint16_t alu_rol16(Cpu *c, uint16_t a, uint8_t count)
{
    SHIFT_PREPARE()
    unsigned n = count & 15;
    uint16_t v = (uint16_t)((a << n) | (a >> ((16 - n) & 15)));
    c->flags = (c->flags & ~(F_CF | F_OF)) | ((v & 1) ? F_CF : 0);
    if (((v & 0x8000) != 0) != FLAG_CF(c)) c->flags |= F_OF;
    return v;
}

uint8_t alu_ror8(Cpu *c, uint8_t a, uint8_t count)
{
    SHIFT_PREPARE()
    unsigned n = count & 7;
    uint8_t v = (uint8_t)((a >> n) | (a << ((8 - n) & 7)));
    c->flags = (c->flags & ~(F_CF | F_OF)) | ((v & 0x80) ? F_CF : 0);
    if (((v ^ (v << 1)) & 0x80) != 0) c->flags |= F_OF;
    return v;
}

uint16_t alu_ror16(Cpu *c, uint16_t a, uint8_t count)
{
    SHIFT_PREPARE()
    unsigned n = count & 15;
    uint16_t v = (uint16_t)((a >> n) | (a << ((16 - n) & 15)));
    c->flags = (c->flags & ~(F_CF | F_OF)) | ((v & 0x8000) ? F_CF : 0);
    if (((v ^ (v << 1)) & 0x8000) != 0) c->flags |= F_OF;
    return v;
}

uint8_t alu_rcl8(Cpu *c, uint8_t a, uint8_t count)
{
    SHIFT_PREPARE()
    unsigned carry = FLAG_CF(c);
    for (unsigned i = 0; i < count % 9; i++) {
        unsigned out = a >> 7;
        a = (uint8_t)((a << 1) | carry);
        carry = out;
    }
    c->flags = (c->flags & ~(F_CF | F_OF)) | (carry ? F_CF : 0);
    if (((a & 0x80) != 0) != (carry != 0)) c->flags |= F_OF;
    return a;
}

uint16_t alu_rcl16(Cpu *c, uint16_t a, uint8_t count)
{
    SHIFT_PREPARE()
    unsigned carry = FLAG_CF(c);
    for (unsigned i = 0; i < count % 17; i++) {
        unsigned out = a >> 15;
        a = (uint16_t)((a << 1) | carry);
        carry = out;
    }
    c->flags = (c->flags & ~(F_CF | F_OF)) | (carry ? F_CF : 0);
    if (((a & 0x8000) != 0) != (carry != 0)) c->flags |= F_OF;
    return a;
}

uint8_t alu_rcr8(Cpu *c, uint8_t a, uint8_t count)
{
    SHIFT_PREPARE()
    unsigned carry = FLAG_CF(c);
    uint16_t of = (uint16_t)((((a >> 7) & 1) != carry) ? F_OF : 0);
    for (unsigned i = 0; i < count % 9; i++) {
        unsigned out = a & 1;
        a = (uint8_t)((a >> 1) | (carry << 7));
        carry = out;
    }
    c->flags = (c->flags & ~(F_CF | F_OF)) | (carry ? F_CF : 0) | of;
    return a;
}

uint16_t alu_rcr16(Cpu *c, uint16_t a, uint8_t count)
{
    SHIFT_PREPARE()
    unsigned carry = FLAG_CF(c);
    uint16_t of = (uint16_t)((((a >> 15) & 1) != carry) ? F_OF : 0);
    for (unsigned i = 0; i < count % 17; i++) {
        unsigned out = a & 1;
        a = (uint16_t)((a >> 1) | (carry << 15));
        carry = out;
    }
    c->flags = (c->flags & ~(F_CF | F_OF)) | (carry ? F_CF : 0) | of;
    return a;
}

void op_mul8(Cpu *c, uint8_t v)
{
    c->ax.x = (uint16_t)(c->ax.b.l * v);
    c->flags = (c->flags & ~(F_CF | F_OF)) | (c->ax.b.h ? (F_CF | F_OF) : 0);
}

void op_mul16(Cpu *c, uint16_t v)
{
    uint32_t r = (uint32_t)c->ax.x * v;
    c->ax.x = (uint16_t)r;
    c->dx.x = (uint16_t)(r >> 16);
    c->flags = (c->flags & ~(F_CF | F_OF)) | (c->dx.x ? (F_CF | F_OF) : 0);
}

void op_imul8(Cpu *c, uint8_t v)
{
    int16_t r = (int16_t)((int8_t)c->ax.b.l * (int8_t)v);
    c->ax.x = (uint16_t)r;
    c->flags = (c->flags & ~(F_CF | F_OF)) | (r != (int8_t)r ? (F_CF | F_OF) : 0);
}

void op_imul16(Cpu *c, uint16_t v)
{
    int32_t r = (int32_t)(int16_t)c->ax.x * (int16_t)v;
    c->ax.x = (uint16_t)r;
    c->dx.x = (uint16_t)((uint32_t)r >> 16);
    c->flags = (c->flags & ~(F_CF | F_OF)) | (r != (int16_t)r ? (F_CF | F_OF) : 0);
}

uint16_t op_imul_trunc16(Cpu *c, uint16_t a, uint16_t b)
{
    int32_t r = (int32_t)(int16_t)a * (int16_t)b;
    c->flags = (c->flags & ~(F_CF | F_OF)) | (r != (int16_t)r ? (F_CF | F_OF) : 0);
    return (uint16_t)r;
}

void op_div8(Cpu *c, uint8_t v)
{
    if (v == 0 || c->ax.x / v > 0xFF) rt_fatal("divide error (div8)");
    uint16_t a = c->ax.x;
    c->ax.b.l = (uint8_t)(a / v);
    c->ax.b.h = (uint8_t)(a % v);
}

void op_div16(Cpu *c, uint16_t v)
{
    uint32_t a = ((uint32_t)c->dx.x << 16) | c->ax.x;
    if (v == 0 && getenv("MAGIC2_NO_DIV0_GUARD") == NULL) {
        /* Safety net only: MAGIC2 OPTION.MID/.MUS are all-zero
         * in Chang's copy and dos.c substitutes a TITLE donor, so
         * this should not fire in normal play.  If the donor is
         * disabled/missing, guard instead of faulting: log once,
         * return a 60 Hz PIT divisor.  (Menu may still be black
         * in that path -- the zero song derails the driver.) */
        static int logged;
        if (!logged) { logged = 1; rt_log("div16 by zero guarded (zeroed music file?) cs %04x module %s", c->cs, c->module ? c->module->name : "(none)"); }
        const char *axv = getenv("MAGIC2_DIV0_AX");
        c->ax.x = axv ? (uint16_t)strtoul(axv, 0, 0) : 19886; /* 60 Hz PIT divisor */
        c->dx.x = 0; return;
    }
    if (v == 0 || a / v > 0xFFFF) rt_fatal("divide error (div16) cs %04x ds %04x es %04x ax %04x bx %04x cx %04x dx %04x si %04x di %04x ss:sp %04x:%04x module %s", c->cs, c->ds, c->es, c->ax.x, c->bx.x, c->cx.x, c->dx.x, c->si, c->di, c->ss, c->sp, c->module ? c->module->name : "(none)");
    c->ax.x = (uint16_t)(a / v);
    c->dx.x = (uint16_t)(a % v);
}

void op_idiv8(Cpu *c, uint8_t v)
{
    int16_t a = (int16_t)c->ax.x;
    if (v == 0) rt_fatal("divide error (idiv8)");
    int16_t q = (int16_t)(a / (int8_t)v);
    if (q != (int8_t)q) rt_fatal("divide error (idiv8 overflow)");
    c->ax.b.l = (uint8_t)q;
    c->ax.b.h = (uint8_t)(a % (int8_t)v);
}

void op_idiv16(Cpu *c, uint16_t v)
{
    int32_t a = (int32_t)(((uint32_t)c->dx.x << 16) | c->ax.x);
    if (v == 0) rt_fatal("divide error (idiv16)");
    int32_t q = a / (int16_t)v;
    if (q != (int16_t)q) rt_fatal("divide error (idiv16 overflow)");
    c->ax.x = (uint16_t)q;
    c->dx.x = (uint16_t)(a % (int16_t)v);
}

void op_pusha(Cpu *c)
{
    uint16_t sp = c->sp;
    push16(c, c->ax.x);
    push16(c, c->cx.x);
    push16(c, c->dx.x);
    push16(c, c->bx.x);
    push16(c, sp);
    push16(c, c->bp);
    push16(c, c->si);
    push16(c, c->di);
}

void op_popa(Cpu *c)
{
    c->di = pop16(c);
    c->si = pop16(c);
    c->bp = pop16(c);
    pop16(c);
    c->bx.x = pop16(c);
    c->dx.x = pop16(c);
    c->cx.x = pop16(c);
    c->ax.x = pop16(c);
}

void op_pushf(Cpu *c) { push16(c, (uint16_t)(c->flags | 0xF002)); }
void op_popf(Cpu *c) { c->flags = (uint16_t)((pop16(c) & 0x0FD5) | 0x0002); }
void op_cbw(Cpu *c) { c->ax.x = (uint16_t)(int16_t)(int8_t)c->ax.b.l; }
void op_cwd(Cpu *c) { c->dx.x = (c->ax.x & 0x8000) ? 0xFFFF : 0; }
void op_lahf(Cpu *c) { c->ax.b.h = (uint8_t)(c->flags | 0x02); }
void op_sahf(Cpu *c) { c->flags = (uint16_t)((c->flags & 0xFF00) | (c->ax.b.h & 0xD5) | 0x02); }
void op_xlatb(Cpu *c) { c->ax.b.l = rd8(c, c->ds, (uint16_t)(c->bx.x + c->ax.b.l)); }

void op_enter(Cpu *c, uint16_t size, uint8_t level)
{
    level &= 0x1F;
    push16(c, c->bp);
    uint16_t frame = c->sp;
    if (level > 0) {
        for (uint8_t i = 1; i < level; i++) {
            c->bp -= 2;
            push16(c, rd16(c, c->ss, c->bp));
        }
        push16(c, frame);
    }
    c->bp = frame;
    c->sp -= size;
}

static const RtEntry *find_entry_record(const RtModule *module, uint16_t segment, uint16_t offset)
{
    for (const RtEntry *entry = module->entries; entry->func; entry++) {
        if (entry->segment == segment && entry->offset == offset) return entry;
    }
    return 0;
}

static RtFunc find_entry(const RtModule *module, uint16_t segment, uint16_t offset)
{
    if (!module) return 0;
    const RtEntry *entry = find_entry_record(module, segment, offset);
    return entry ? entry->func : 0;
}

#define BIOS_SEGMENT 0xF000
/* AIR registers the launcher/main/fig modules plus up to 14 reloc=0
 * overlay modules (CHNA0-6, DATE2, ITEM/ITEM2, MAP0, MAPA, MON, ORC);
 * PEVIL's 16 slots are too few once overlays stay resident. */
#define MAX_INSTANCES 64
#define FAKE_RETURN_IP 0xFFFE

typedef struct {
    const RtModule *module;
    uint16_t load_seg;
    uint16_t paragraphs;
} Instance;

static Instance instances[MAX_INSTANCES];
static int instance_count;

void rt_register_instance(const RtModule *module, uint16_t load_seg, uint16_t paragraphs)
{
    /* Overlay modules are reloaded into the same segment as the game
     * swaps chapters/maps; replace the stale entry instead of leaking
     * a slot (and shadowing the new module) on every reload. */
    for (int i = 0; i < instance_count; i++) {
        if (instances[i].load_seg == load_seg) {
            instances[i] = (Instance){module, load_seg, paragraphs};
            return;
        }
    }
    if (instance_count < MAX_INSTANCES) instances[instance_count++] = (Instance){module, load_seg, paragraphs};
    else rt_log("rt_register_instance: table full (%d), %s at %04xh not registered",
                MAX_INSTANCES, module->name, load_seg);
}

void rt_resize_instance(uint16_t load_seg, uint16_t paragraphs)
{
    for (int i = 0; i < instance_count; i++) {
        if (instances[i].load_seg == load_seg) instances[i].paragraphs = paragraphs;
    }
}

void rt_unregister_instance(uint16_t load_seg)
{
    for (int i = 0; i < instance_count; i++) {
        if (instances[i].load_seg == load_seg) {
            instances[i] = instances[--instance_count];
            return;
        }
    }
}

int rt_instance_segment(const char *name, uint16_t *load_seg)
{
    for (int i = instance_count - 1; i >= 0; i--) {
        if (strcmp(instances[i].module->name, name) == 0) {
            *load_seg = instances[i].load_seg;
            return 1;
        }
    }
    return 0;
}

int rt_vector_is_recompiled(Cpu *c, uint8_t number);
void rt_call_interrupt(Cpu *c, uint8_t number);

static void bios_iret(Cpu *c)
{
    c->ret_ip = pop16(c);
    c->ret_cs = pop16(c);
    c->flags = pop16(c);
}

static void bios_irq_master(Cpu *c)
{
    machine_end_of_interrupt(0);
    bios_iret(c);
}

/* BIOS INT 8 (IRQ0) stub: a real BIOS increments the BDA tick (done
 * by machine.c before delivering IRQ0) and then calls INT 1Ch, the
 * user timer hook.  MAGIC2's music driver hooks INT 8 and chains
 * here at 18.2 Hz; the game hooks INT 1Ch (331c:1a6e) to advance
 * its delay counter DS:DF5Ah, and its delay routine (331c:20e4)
 * spins until that counter reaches the argument.  Without the
 * INT 1Ch call the password screen froze forever (keys/mouse dead,
 * BDA tick advancing, DS:DF5Ah stuck at 0). */
static void bios_timer_irq(Cpu *c)
{
    if (rt_vector_is_recompiled(c, 0x1C))
        rt_call_interrupt(c, 0x1C);
    machine_end_of_interrupt(0);
    bios_iret(c);
}

static void bios_irq_slave(Cpu *c)
{
    machine_end_of_interrupt(1);
    bios_iret(c);
}

static RtEntry bios_entries[257];
static const char bios_signature[] = "RUSTY BIOS";
static const RtModule bios_module = {"BIOS stub", 0x0000, 0, 0, bios_entries};

void rt_install_bios_stubs(Cpu *c)
{
    for (int n = 0; n < 256; n++) {
        bios_entries[n].segment = 0;
        bios_entries[n].offset = (uint16_t)(0x100 + n * 4);
        bios_entries[n].func = n == 0x08 ? bios_timer_irq : n > 0x08 && n < 0x10 ? bios_irq_master : n >= 0x10 && n < 0x18 ? bios_irq_slave : bios_iret;
        if (rd16(c, 0, (uint16_t)(n * 4)) == 0 && rd16(c, 0, (uint16_t)(n * 4 + 2)) == 0) {
            wr16(c, 0, (uint16_t)(n * 4), (uint16_t)(0x100 + n * 4));
            wr16(c, 0, (uint16_t)(n * 4 + 2), BIOS_SEGMENT);
        }
    }
    for (int i = 0; bios_signature[i]; i++) wr8(c, BIOS_SEGMENT, (uint16_t)i, (uint8_t)bios_signature[i]);
    /* EMS driver presence signature at INT 67h handler segment:000Ah */
    for (int i = 0; i < 8; i++) wr8(c, BIOS_SEGMENT, (uint16_t)(0x0A + i), (uint8_t)"EMMXXXX0"[i]);
}

static const RtModule *module_at(Cpu *c, uint16_t segment, uint16_t *load_seg)
{
    (void)c;
    if (segment == BIOS_SEGMENT) {
        *load_seg = BIOS_SEGMENT;
        return &bios_module;
    }
    for (int i = instance_count - 1; i >= 0; i--) {
        if (segment >= instances[i].load_seg && segment < instances[i].load_seg + instances[i].paragraphs) {
            *load_seg = instances[i].load_seg;
            return instances[i].module;
        }
    }
    return 0;
}

static void record_missing(const RtModule *module, uint16_t image_segment, uint16_t offset);

RtFunc rt_find_function(const RtModule *module, uint16_t image_segment, uint16_t offset)
{
    if (!module || rt_module_interpret_only(module)) return 0;
    return find_entry(module, image_segment, offset);
}

static int interpreter_enabled(void)
{
    static int enabled = -1;
    if (enabled < 0) enabled = getenv("MAGIC2_NO_INTERPRETER") == 0;
    return enabled;
}

/* Code without a recompiled function: log it once (and into the missing log, so the next build recompiles it),
 * then interpret it. */
static void interpret_missing(Cpu *c, uint16_t offset, const char *what)
{
    uint16_t image_segment = (uint16_t)(c->cs - c->load_seg);
    const char *name = c->module ? c->module->name : "unknown code";
    if (!interpreter_enabled()) {
        if (c->module) record_missing(c->module, image_segment, offset);
        rt_fatal("%s: %s unknown address %04x:%04x", name, what, c->cs, offset);
    }
    /* Hash dedup (sync PAL tempo fix): MAGIC2 is interpreter-only,
     * so every far call (mouse wrapper per INT 33h poll, music IRQ
     * chain) lands here; the old linear scan over up to 4096 seen
     * targets taxed every call and starved audio/mouse on slow
     * hosts.  8192-slot open addressing, full table stays quiet. */
    static uint32_t seen[8192];
    static int seen_count;
    uint32_t key = ((uint32_t)image_segment << 16 | offset) + 1;
    unsigned slot = (key * 2654435761u) >> 19;
    int known = 0;
    for (int i = 0; i < 8192; i++) {
        unsigned at = (slot + i) & 8191;
        if (seen[at] == key) { known = 1; break; }
        if (!seen[at]) {
            if (seen_count < 8192) { seen[at] = key; seen_count++; }
            break;
        }
    }
    if (!known && seen_count < 8192) {
        rt_log("%s: %s %04x:%04x is not recompiled: interpreted", name, what, image_segment, offset);
        if (c->module) record_missing(c->module, image_segment, offset);
    }
    rt_interpret(c, offset);
}

void rt_call_near(Cpu *c, uint16_t target)
{
    RtFunc func = rt_module_interpret_only(c->module)
                      ? 0
                      : find_entry(c->module, (uint16_t)(c->cs - c->load_seg), target);
    if (!func) {
        interpret_missing(c, target, "indirect call to");
        return;
    }
    func(c);
}

void rt_jump_near(Cpu *c, uint16_t target)
{
    RtFunc func = rt_module_interpret_only(c->module)
                      ? 0
                      : find_entry(c->module, (uint16_t)(c->cs - c->load_seg), target);
    if (!func) {
        interpret_missing(c, target, "indirect jump to");
        return;
    }
    func(c);
}

/* Missing functions go to MAGIC2_MISSING (default ./missing.txt), so the next
 * build can recompile them. */
static void record_missing(const RtModule *module, uint16_t image_segment, uint16_t offset)
{
    const char *path = getenv("MAGIC2_MISSING");
#ifdef RUSTY_RELEASE
    if (!path) return;
#endif
    char default_path[600];
    snprintf(default_path, sizeof(default_path), "missing.txt");
    FILE *file = fopen(path ? path : default_path, "a");
    if (!file) return;
    fprintf(file, "%s %04x:%04x\n", module->name, image_segment, offset);
    fclose(file);
}

static RtFunc resolve_far(Cpu *c, uint16_t segment, uint16_t offset, const RtModule **module, uint16_t *load_seg)
{
    *module = module_at(c, segment, load_seg);
    if (!*module) {
        /* AIR: dedup log spam (SS animation far-calls the same
         * delay routine every frame; logging each one starves the
         * interpreter). Log each distinct target once. */
        static uint32_t logged[8192];
        static int logged_n;
        uint32_t key = (((uint32_t)segment << 16) | offset) + 1;
        unsigned slot = (key * 2654435761u) >> 19;
        int seen = 0;
        for (int i = 0; i < 8192; i++) {
            unsigned at = (slot + i) & 8191;
            if (logged[at] == key) { seen = 1; break; }
            if (!logged[at]) {
                if (logged_n < 8192) { logged[at] = key; logged_n++; }
                break;
            }
        }
        if (!seen && logged_n < 8192) {
            rt_log("far call to %04x:%04x: no registered module there", segment, offset);
        }
        if (!interpreter_enabled()) rt_fatal("far call to %04x:%04x: no recompiled module is loaded there", segment, offset);
        *load_seg = segment;
        return 0;
    }
    if (rt_module_interpret_only(*module)) return 0;
    return find_entry(*module, (uint16_t)(segment - *load_seg), offset);
}

void rt_call_far(Cpu *c, uint16_t segment, uint16_t offset)
{
    const RtModule *module;
    uint16_t load_seg;
    RtFunc func = resolve_far(c, segment, offset, &module, &load_seg);
    const RtModule *caller = c->module;
    uint16_t caller_load = c->load_seg;
    c->cs = segment;
    c->module = module;
    c->load_seg = load_seg;
    if (func) {
        func(c);
    } else {
        interpret_missing(c, offset, "far call to");
    }
    c->module = caller;
    c->load_seg = caller_load;
}

void rt_jump_far(Cpu *c, uint16_t segment, uint16_t offset)
{
    rt_call_far(c, segment, offset);
}

void rt_start(Cpu *c, uint16_t segment, uint16_t offset)
{
    const RtModule *module;
    uint16_t load_seg;
    RtFunc func = resolve_far(c, segment, offset, &module, &load_seg);
    c->cs = segment;
    c->module = module;
    c->load_seg = load_seg;
    if (func) {
        func(c);
    } else {
        interpret_missing(c, offset, "start at");
    }
}

int rt_vector_is_recompiled(Cpu *c, uint8_t number)
{
    uint16_t segment = rd16(c, 0, (uint16_t)(number * 4 + 2));
    uint16_t offset = rd16(c, 0, (uint16_t)(number * 4));
    return segment != BIOS_SEGMENT && (segment || offset);
}

void rt_call_interrupt(Cpu *c, uint8_t number)
{
    uint16_t offset = rd16(c, 0, (uint16_t)(number * 4));
    uint16_t segment = rd16(c, 0, (uint16_t)(number * 4 + 2));
    uint16_t caller_cs = c->cs;
    push16(c, c->flags);
    push16(c, c->cs);
    push16(c, FAKE_RETURN_IP);
    c->flags &= ~(F_IF | F_TF);
    /* Cached: getenv per INT (mouse poll + timer IRQ) is a lock
     * and a linear env scan on Windows, on the hot path. */
    static int debug_int = -1;
    if (debug_int < 0) debug_int = getenv("MAGIC2_DEBUG_INT") != NULL;
    if (debug_int) rt_log("INT %02x -> %04x:%04x ss:sp %04x:%04x caller %04x", number, segment, offset, c->ss, c->sp, caller_cs);
    rt_call_far(c, segment, offset);
    if (debug_int) rt_log("INT %02x returned ret %04x:%04x ss:sp %04x:%04x", number, c->ret_cs, c->ret_ip, c->ss, c->sp);
    /* PM2 INT 6 handler skips the faulting 2-byte instruction:
     * pop ax / add ax,2 / push ax / iret, so FAKE+2 wraps to 0. */
    if (!((c->ret_ip == FAKE_RETURN_IP || c->ret_ip == 0) && c->ret_cs == caller_cs)) {
        /* Guest longjmp (DIF INT 09h / PM1 INT 08h scheduler): the
         * handler restored a saved stack and far-jumped to a
         * continuation instead of iret-ing.  Resume there via the
         * EXEC-level trampoline; clear PIC in-service first. */
        if (!rt_irq_longjmp_armed) {
            rt_fatal("INT %02xh handler returned to %04x:%04x, expected %04x:%04x", number, c->ret_cs, c->ret_ip,
                     caller_cs, FAKE_RETURN_IP);
        }
        rt_log("INT %02xh handler longjmp to %04x:%04x (saved-stack continuation)",
               number, c->ret_cs, c->ret_ip);
        rt_irq_longjmp_cs = c->ret_cs;
        rt_irq_longjmp_ip = c->ret_ip;
        c->ret_cs = 0;
        c->ret_ip = 0;
        machine_end_of_interrupt(0);
        longjmp(rt_irq_longjmp_jmp, 1);
    }
    c->cs = caller_cs;
}

/* A near call returned to another address: the callee removed its return address and returned to an outer
 * caller (PMD command handlers do this). Nonzero = return from this C function too; the caller whose return
 * address matches continues. If no caller matches, the far call or interrupt that started the chain stops. */
int rt_check_return(Cpu *c, uint16_t expected)
{
    return c->ret_ip != expected;
}

void rt_check_far_return(Cpu *c, uint16_t segment, uint16_t offset)
{
    if (c->ret_ip != offset || c->ret_cs != segment) {
        rt_fatal("%s: far return to %04x:%04x, expected %04x:%04x", c->module->name, c->ret_cs, c->ret_ip, segment, offset);
    }
}

void rt_fell_off(Cpu *c, uint16_t address)
{
    interpret_missing(c, address, "execution continues at");
}

void rt_halt(Cpu *c)
{
    (void)c;
    rt_log("HLT executed: stop");
    exit(2);
}

void rt_fatal(const char *format, ...)
{
    char text[1024];
    va_list args;
    va_start(args, format);
    vsnprintf(text, sizeof(text), format, args);
    va_end(args);
    fprintf(stderr, "rt fatal: %s\n", text);
    exit(3);
}

void rt_log(const char *format, ...)
{
    va_list args;
    va_start(args, format);
    fprintf(stderr, "[rt] ");
    vfprintf(stderr, format, args);
    fprintf(stderr, "\n");
    va_end(args);
}

/* AIR diagnostic: MAGIC2_LOOP_SAMPLE=1 logs hottest backward-jump sites. */
void rt_loop_sample(Cpu *c, uint32_t site)
{
    static int enabled = -1;
    static uint32_t sites[256];
    static uint64_t counts[256];
    static int n;
    static uint64_t total;
    if (enabled < 0) enabled = getenv("MAGIC2_LOOP_SAMPLE") != NULL;
    if (!enabled) return;
    total++;
    for (int i = 0; i < n; i++) if (sites[i] == site) { counts[i]++; goto done; }
    if (n < 256) { sites[n] = site; counts[n++] = 1; }
done:
    if (total % 2000000 == 0) {
        rt_log("loop sample total %llu frame-icount %llu", (unsigned long long)total, (unsigned long long)c->icount);
        for (int k = 0; k < 8; k++) {
            int best = -1;
            for (int i = 0; i < n; i++) if (counts[i] && (best < 0 || counts[i] > counts[best])) best = i;
            if (best < 0) break;
            rt_log("  site %04x:%04x count %llu", sites[best] >> 16, sites[best] & 0xffff, (unsigned long long)counts[best]);
            counts[best] = 0;
        }
        n = 0;
    }
}

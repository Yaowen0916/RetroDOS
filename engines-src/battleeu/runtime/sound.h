/* AIR (爆笑出擊) sound: AdLib/OPL2 (YM3812), Sound Blaster DSP + 8237 DMA,
 * PC speaker, WAV capture, realtime SDL audio output and port
 * statistics.  See sound.c. */
#ifndef BATTLEEU_SOUND_H
#define BATTLEEU_SOUND_H

#include "rt.h"

/* Open the WAV capture named by BATTLEEU_WAV (or --wav) if set, and the
 * realtime SDL audio output if BATTLEEU_AUDIO is set and nonzero
 * (--sdl defaults it on, --audio/--no-audio override; see main.c). */
void sound_init(Cpu *c);

/* Port ranges owned by sound: 000h-00Fh + 080h-08Fh (8237 DMA + page
 * registers), 220h-22Fh (Sound Blaster, incl. OPL at 228h/229h),
 * 388h/389h (AdLib).  Return 1 when handled. */
int sound_is_port(uint16_t port);
int sound_port_read(Cpu *c, uint16_t port, uint8_t *value);
int sound_port_write(Cpu *c, uint16_t port, uint8_t value);

/* Advance audio/DMA to c->icount (emulated time, 25M icounts/s). */
void sound_poll(Cpu *c);

/* Sound Blaster IRQ (default IRQ7 per SET.TXT, mixer-selectable).  Pending stays set
 * until the guest acknowledges by reading DSP read-status (22Eh); the
 * machine delivers it once per assertion. */
int sound_irq_pending(void);
int sound_irq_number(void);
void sound_irq_delivered(void);

/* Emulated time the current SB DMA block will raise its IRQ, or 0
 * when no block is playing.  The machine folds this into its next
 * event check: without it a guest spinning on an IRQ flag (the SFX
 * driver's probe waits 0x2000 loop iterations, far less than a
 * frame) never gets the interrupt delivered in time. */
uint64_t sound_next_irq_icount(void);

/* PC speaker: port 61h state and PIT channel-2 divisor from machine.c. */
void sound_set_speaker(Cpu *c, uint8_t port61);
void sound_set_pit2_divisor(uint16_t divisor);

/* Flush WAV capture up to the given icount and patch its header. */
void sound_finish(uint64_t icount);

/* Summary always; full histograms with BATTLEEU_SOUND_STATS=1. */
void sound_dump_stats(void);

#endif

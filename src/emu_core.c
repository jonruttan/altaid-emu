/* SPDX-License-Identifier: MIT */

#include "emu_core.h"

#include "altaid_hw.h"
#include "tape.h"
#include "i8080.h"
#include "serial.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

static void txbuf_clear(struct EmuCore *core)
{
	core->tx_r = 0;
	core->tx_w = 0;
}

static void txbuf_putch_cb(int ch, void *u)
{
	struct EmuCore *core = (struct EmuCore *)u;
	uint32_t next;

	if (!core) return;

	next = (core->tx_w + 1u) % EMU_TXBUF_SIZE;
	if (next == core->tx_r) {
		/* Drop on overflow (best-effort). */
		return;
	}

	core->tx_buf[core->tx_w] = (uint8_t)ch;
	core->tx_w = next;
}

size_t emu_core_tx_pop(struct EmuCore *core, uint8_t *dst, size_t cap)
{
	size_t n;

	if (!core || !dst || cap == 0) return 0;

	n = 0;
	while (core->tx_r != core->tx_w && n < cap) {
		dst[n++] = core->tx_buf[core->tx_r];
		core->tx_r = (core->tx_r + 1u) % EMU_TXBUF_SIZE;
	}
	return n;
}

void emu_core_init(struct EmuCore *core, uint32_t cpu_hz, uint32_t baud)
{
	if (!core) return;

	core->cfg.cpu_hz = cpu_hz;
	core->cfg.baud = baud;
	core->trace = NULL;
	core->trace_user = NULL;

	altaid_hw_init(&core->hw);

	i8080_reset(&core->cpu);
	core->cpu.pc = 0x0000;

	core->bus.user = &core->hw;
	core->bus.mem_read = altaid_mem_read;
	core->bus.mem_write = altaid_mem_write;
	core->bus.io_in = altaid_io_in;
	core->bus.io_out = altaid_io_out;

	serial_init(&core->ser, cpu_hz, baud);
	tape_init(&core->cas, cpu_hz);
	core->cas_attached = false;

	core->timer_period = cpu_hz / 1000u;
	if (core->timer_period == 0)
	core->timer_period = 1;
	core->next_timer_tick = 0;

	txbuf_clear(core);
}

bool emu_core_load_rom64k(struct EmuCore *core, const char *rom_path)
{
	if (!core) return false;
	return altaid_hw_load_rom64k(&core->hw, rom_path);
}

void emu_core_reset(struct EmuCore *core)
{
	if (!core) return;

	i8080_reset(&core->cpu);
	core->cpu.pc = 0x0000;
	altaid_hw_reset_runtime(&core->hw);

	serial_init(&core->ser, core->cfg.cpu_hz, core->cfg.baud);
	txbuf_clear(core);

	core->next_timer_tick = 0;

	if (core->cas_attached)
	tape_stop(&core->cas);
}

static char *put_hex(char *p, uint32_t v, int digits)
{
	static const char hex[] = "0123456789ABCDEF";
	int i;

	for (i = digits - 1; i >= 0; i--)
		*p++ = hex[(v >> (4 * i)) & 0x0Fu];
	return p;
}

static char *put_str(char *p, const char *s)
{
	while (*s)
		*p++ = *s++;
	return p;
}

size_t emu_core_trace_line(const struct EmuCore *core, char *dst, size_t cap)
{
	const I8080 *c;
	char dec[24];
	char *p;
	uint64_t tick;
	uint8_t op;
	int n;

	if (!core || !dst || cap < 80) return 0;

	c = &core->cpu;
	/* A memory read has no side effects in this machine. */
	op = altaid_mem_read((I8080Bus *)&core->bus, c->pc);

	tick = core->ser.tick;
	n = 0;
	do {
		dec[n++] = (char)('0' + (int)(tick % 10u));
		tick /= 10u;
	} while (tick != 0);

	p = dst;
	while (n > 0)
		*p++ = dec[--n];
	p = put_str(p, " PC=");
	p = put_hex(p, c->pc, 4);
	p = put_str(p, " OP=");
	p = put_hex(p, op, 2);
	p = put_str(p, " A=");
	p = put_hex(p, c->a, 2);
	p = put_str(p, " F=");
	p = put_hex(p, i8080_flags(c), 2);
	p = put_str(p, " BC=");
	p = put_hex(p, (uint32_t)(c->b << 8) | c->c, 4);
	p = put_str(p, " DE=");
	p = put_hex(p, (uint32_t)(c->d << 8) | c->e, 4);
	p = put_str(p, " HL=");
	p = put_hex(p, (uint32_t)(c->h << 8) | c->l, 4);
	p = put_str(p, " SP=");
	p = put_hex(p, c->sp, 4);
	*p = '\0';
	return (size_t)(p - dst);
}

static void set_hw_lines(struct EmuCore *core)
{
	bool rx_level;
	bool cas_level;
	bool timer_pulse;
	bool timer_level;

	rx_level = (serial_current_rx_level(&core->ser) != 0);
	cas_level = false;
	if (core->cas_attached)
	cas_level = tape_in_level_at(&core->cas, core->ser.tick);

	/*
	* Timer is modeled as a single-tick active-low pulse at a fixed period.
	* If the host runs in big batches, we may skip over multiple periods;
	* catch up so the next pulse occurs in the future.
	*/
	timer_pulse = false;
	if (core->timer_period != 0) {
		while (core->ser.tick >= core->next_timer_tick) {
			timer_pulse = true;
			core->next_timer_tick += core->timer_period;
		}
	}

	/* Timer is active-low pulse when enabled; otherwise idle high. */
	timer_level = true;
	if (core->hw.timer_en)
	timer_level = !timer_pulse;

	core->hw.rx_level = rx_level;
	core->hw.tape_in_level = cas_level;
	core->hw.timer_level = timer_level;
}

void emu_core_run_batch(struct EmuCore *core, uint64_t batch_cycles)
{
	uint64_t batch_end;

	if (!core) return;

	batch_end = core->ser.tick + batch_cycles;
	while (core->ser.tick < batch_end) {
		int t;

		/*
		 * Mirror the CPU's interrupt-enable state so the UART only pops
		 * new RX frames from the queue when the ROM can actually receive
		 * them (see serial.c).
		 */
		core->ser.gate_inte = core->cpu.inte;

		set_hw_lines(core);

		if (core->trace)
			core->trace(core->trace_user, core);

		t = i8080_step(&core->cpu, &core->bus);
		serial_advance(&core->ser, (uint32_t)t);

		/* Service pending interrupt (RST7) on RX start-bit edge. */
		if (core->ser.rx_irq_latched && core->cpu.inte) {
			core->ser.rx_irq_latched = false;
			t = i8080_intr_service(&core->cpu, &core->bus, 7);
			serial_advance(&core->ser, (uint32_t)t);
		}

		/* TX: decode into the core TX buffer. */
		serial_tick_tx(&core->ser, altaid_hw_tx_level(&core->hw),
		txbuf_putch_cb, core);

		/* Tape record: capture edges driven by OUT 0x44. */
		if (core->cas_attached && core->hw.tape_out_dirty) {
			core->hw.tape_out_dirty = false;
			tape_on_out_change(&core->cas, core->ser.tick,
			core->hw.tape_out_level);
		}

		/* Front panel key auto-release. */
		altaid_hw_panel_tick(&core->hw, core->ser.tick);
	}
}

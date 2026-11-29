/* SPDX-License-Identifier: MIT */

/*
 * emu_core.spec.c
 *
 * Unit tests for the deterministic core: the TX byte buffer, batch
 * execution, the RX interrupt, the timer line and the trace hook.
 *
 * Includes the core and its devices directly so file-static helpers are
 * visible and nothing needs linking.
 */

#include "emu_core.c"
#include "altaid_hw.c"
#include "i8080.c"
#include "serial.c"
#include "tape.c"

#include "test-runner.h"

#include <string.h>

void log_printf(const char *fmt, ...)
{
	(void)fmt;
}

/* The core is ~600 KiB (ROM + 512 KiB RAM): keep it off the stack. */
static struct EmuCore g_core;

static struct EmuCore *fresh_core(void)
{
	memset(&g_core, 0xA5, sizeof(g_core));
	emu_core_init(&g_core, 2000000u, 9600u);
	return &g_core;
}

static void load_program(struct EmuCore *core, uint16_t addr,
			 const uint8_t *code, size_t n)
{
	memcpy(&core->hw.rom[0][addr], code, n);
}

static char *test_emu_core_txbuf_clear(void)
{
	struct EmuCore *core = fresh_core();
	uint8_t out[4];

	txbuf_putch_cb('x', core);
	txbuf_clear(core);

	_it_should(
		"clear drops buffered bytes",
		0u == emu_core_tx_pop(core, out, sizeof(out))
	);

	return NULL;
}

static char *test_emu_core_txbuf_putch_cb(void)
{
	struct EmuCore *core = fresh_core();
	static uint8_t out[EMU_TXBUF_SIZE + 8];
	size_t n;
	int i;

	for (i = 0; i < EMU_TXBUF_SIZE + 100; i++)
		txbuf_putch_cb(i & 0xFF, core);

	n = emu_core_tx_pop(core, out, sizeof(out));

	_it_should(
		"a full buffer drops new bytes and keeps the oldest",
		(size_t)(EMU_TXBUF_SIZE - 1) == n
		&& 0x00 == out[0]
		&& 0x01 == out[1]
	);

	return NULL;
}

static char *test_emu_core_emu_core_tx_pop(void)
{
	struct EmuCore *core = fresh_core();
	uint8_t out[2];

	txbuf_putch_cb('a', core);
	txbuf_putch_cb('b', core);
	txbuf_putch_cb('c', core);

	_it_should(
		"pop returns at most cap bytes, in order",
		2u == emu_core_tx_pop(core, out, sizeof(out))
		&& 'a' == out[0]
		&& 'b' == out[1]
	);

	_it_should(
		"pop returns the remainder, then nothing",
		1u == emu_core_tx_pop(core, out, sizeof(out))
		&& 'c' == out[0]
		&& 0u == emu_core_tx_pop(core, out, sizeof(out))
	);

	_it_should(
		"pop tolerates a null core or destination",
		0u == emu_core_tx_pop(NULL, out, sizeof(out))
		&& 0u == emu_core_tx_pop(core, NULL, 1)
	);

	return NULL;
}

static char *test_emu_core_emu_core_init(void)
{
	struct EmuCore *core = fresh_core();

	_it_should(
		"init sets the cpu, clocks and trace hook to power-on values",
		0x0000 == core->cpu.pc
		&& false == core->cpu.inte
		&& 2000000u == core->cfg.cpu_hz
		&& 9600u == core->cfg.baud
		&& 2000u == core->timer_period
		&& 0u == core->ser.tick
		&& false == core->cas_attached
		&& NULL == core->trace
		&& true == core->hw.rom_low_mapped
	);

	return NULL;
}

static char *test_emu_core_emu_core_load_rom64k(void)
{
	struct EmuCore *core = fresh_core();

	_it_should(
		"loading a missing rom fails",
		false == emu_core_load_rom64k(core, "tests/no-such-rom.bin")
		&& false == emu_core_load_rom64k(NULL, "tests/no-such-rom.bin")
	);

	return NULL;
}

static char *test_emu_core_emu_core_reset(void)
{
	struct EmuCore *core = fresh_core();
	static const uint8_t prog[] = {
		0x3E, 0x5A,		/* MVI A,5Ah */
		0x32, 0x00, 0x90,	/* STA 9000h */
		0xD3, 0x41,		/* OUT 41h (A != 0: ROM out of 0000h) */
		0x76,			/* HLT */
	};
	uint8_t out[1];

	load_program(core, 0, prog, sizeof(prog));
	emu_core_run_batch(core, 23);
	txbuf_putch_cb('x', core);

	_it_should(
		"the program unmapped the low ROM before reset",
		false == core->hw.rom_low_mapped
	);

	emu_core_reset(core);

	_it_should(
		"reset restarts the cpu and clock and remaps the ROM",
		0x0000 == core->cpu.pc
		&& 0x00 == core->cpu.a
		&& 0u == core->ser.tick
		&& true == core->hw.rom_low_mapped
		&& 0u == emu_core_tx_pop(core, out, sizeof(out))
	);

	_it_should(
		"reset keeps RAM contents",
		0x5A == core->hw.ram[0][0x9000]
	);

	return NULL;
}

static char *test_emu_core_set_hw_lines(void)
{
	struct EmuCore *core = fresh_core();

	core->hw.timer_en = true;
	core->ser.tick = 0;
	set_hw_lines(core);

	_it_should(
		"the timer line pulses low on a period boundary",
		false == core->hw.timer_level
		&& 2000u == core->next_timer_tick
	);

	core->ser.tick = 1;
	set_hw_lines(core);

	_it_should(
		"the timer line idles high between pulses",
		true == core->hw.timer_level
	);

	core->ser.tick = 10000;
	set_hw_lines(core);

	_it_should(
		"a batch that skips periods catches the timer up",
		false == core->hw.timer_level
		&& 12000u == core->next_timer_tick
	);

	core->hw.timer_en = false;
	core->ser.tick = 12000;
	set_hw_lines(core);

	_it_should(
		"a disabled timer never pulses",
		true == core->hw.timer_level
	);

	_it_should(
		"an idle serial line and no tape read as high and low",
		true == core->hw.rx_level
		&& false == core->hw.tape_in_level
	);

	return NULL;
}

static char *test_emu_core_emu_core_run_batch(void)
{
	struct EmuCore *core = fresh_core();
	static const uint8_t prog[] = {
		0x3E, 0x05,		/* MVI A,05h	 7 */
		0x3C,			/* INR A	 5 */
		0x76,			/* HLT		 7 */
	};

	load_program(core, 0, prog, sizeof(prog));
	emu_core_run_batch(core, 12);

	_it_should(
		"a batch runs whole instructions up to the cycle count",
		0x06 == core->cpu.a
		&& 0x0003 == core->cpu.pc
		&& 12u == core->ser.tick
	);

	emu_core_run_batch(core, 1);

	_it_should(
		"an instruction that starts inside the batch runs to its end",
		true == core->cpu.halted
		&& 19u == core->ser.tick
	);

	emu_core_run_batch(core, 8);

	_it_should(
		"a halted cpu still advances the clock",
		27u == core->ser.tick
		&& 0x0004 == core->cpu.pc
	);

	emu_core_run_batch(NULL, 8);

	return NULL;
}

static char *test_emu_core_rx_interrupt(void)
{
	struct EmuCore *core = fresh_core();
	static const uint8_t prog[] = {
		0x31, 0x00, 0xA0,	/* LXI SP,A000h	10 */
		0xFB,			/* EI		 4 */
		0x00,			/* NOP		 4 */
		0x00,			/* NOP		 4 */
		0x76,			/* HLT */
	};
	static const uint8_t isr[] = {
		0x76,			/* HLT */
	};

	load_program(core, 0, prog, sizeof(prog));
	load_program(core, 0x38, isr, sizeof(isr));
	serial_host_enqueue(&core->ser, 'A');

	emu_core_run_batch(core, 14);

	_it_should(
		"no RX frame starts while interrupts are disabled",
		false == core->ser.rx_active
		&& 0x0004 == core->cpu.pc
	);

	emu_core_run_batch(core, 200);

	_it_should(
		"the start bit vectors the cpu through RST 7",
		0x0039 == core->cpu.pc
		&& 0x9FFE == core->cpu.sp
		&& false == core->cpu.inte
		&& false == core->ser.rx_irq_latched
	);

	return NULL;
}

static unsigned g_trace_calls;
static char g_trace_first[96];

static void count_trace(void *user, const struct EmuCore *core)
{
	(void)user;
	if (g_trace_calls == 0)
		(void)emu_core_trace_line(core, g_trace_first,
					  sizeof(g_trace_first));
	g_trace_calls++;
}

static char *test_emu_core_trace(void)
{
	struct EmuCore *core = fresh_core();
	static const uint8_t prog[] = {
		0x31, 0x80, 0xFF,	/* LXI SP,FF80h	10 */
		0x01, 0x34, 0x12,	/* LXI B,1234h	10 */
		0x3E, 0x80,		/* MVI A,80h	 7 */
		0xB7,			/* ORA A	 4 */
		0x76,			/* HLT */
	};
	char line[96];
	char small[16];

	load_program(core, 0, prog, sizeof(prog));
	g_trace_calls = 0;
	core->trace = count_trace;

	emu_core_run_batch(core, 31);

	_it_should(
		"the trace hook runs once before each instruction",
		4u == g_trace_calls
	);

	_it_should(
		"the first line is the reset state",
		0 == strcmp(g_trace_first,
			"0 PC=0000 OP=31 A=00 F=02 BC=0000 DE=0000 "
			"HL=0000 SP=0000")
	);

	(void)emu_core_trace_line(core, line, sizeof(line));

	_it_should(
		"a line shows the tick, the next opcode and the registers",
		0 == strcmp(line,
			"31 PC=0009 OP=76 A=80 F=82 BC=1234 DE=0000 "
			"HL=0000 SP=FF80")
	);

	_it_should(
		"a buffer too small for a line gets nothing",
		0u == emu_core_trace_line(core, small, sizeof(small))
		&& 0u == emu_core_trace_line(NULL, line, sizeof(line))
	);

	return NULL;
}

static char *run_tests(void)
{
	_run_test(test_emu_core_txbuf_clear);
	_run_test(test_emu_core_txbuf_putch_cb);
	_run_test(test_emu_core_emu_core_tx_pop);
	_run_test(test_emu_core_emu_core_init);
	_run_test(test_emu_core_emu_core_load_rom64k);
	_run_test(test_emu_core_emu_core_reset);
	_run_test(test_emu_core_set_hw_lines);
	_run_test(test_emu_core_emu_core_run_batch);
	_run_test(test_emu_core_rx_interrupt);
	_run_test(test_emu_core_trace);
	return NULL;
}

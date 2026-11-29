/* SPDX-License-Identifier: MIT */

/*
 * i8080.spec.c
 *
 * Unit tests for a small opcode micro-test set.
 */

#include "i8080.c"

#include "test-runner.h"

#include <string.h>

typedef struct {
	uint8_t mem[65536];
	uint8_t last_out_port;
	uint8_t last_out_val;
	bool out_seen;
} TestBus;

static uint8_t test_mem_read(I8080Bus *bus, uint16_t addr)
{
	TestBus *tb = bus->user;
	return tb->mem[addr];
}

static void test_mem_write(I8080Bus *bus, uint16_t addr, uint8_t v)
{
	TestBus *tb = bus->user;
	tb->mem[addr] = v;
}

static uint8_t test_io_in(I8080Bus *bus, uint8_t port)
{
	(void)bus;
	(void)port;
	return 0;
}

static void test_io_out(I8080Bus *bus, uint8_t port, uint8_t v)
{
	TestBus *tb = bus->user;
	tb->last_out_port = port;
	tb->last_out_val = v;
	tb->out_seen = true;
}

static void init_bus(I8080Bus *bus, TestBus *tb)
{
	memset(tb, 0, sizeof(*tb));
	memset(bus, 0, sizeof(*bus));
	bus->user = tb;
	bus->mem_read = test_mem_read;
	bus->mem_write = test_mem_write;
	bus->io_in = test_io_in;
	bus->io_out = test_io_out;
}

static char *test_nop_increments_pc(void)
{
	I8080 cpu;
	I8080Bus bus;
	TestBus tb;

	i8080_reset(&cpu);
	init_bus(&bus, &tb);

	tb.mem[0x0000] = 0x00; /* NOP */

	(void)i8080_step(&cpu, &bus);

	_it_should(
		"nop increments pc",
		1u == cpu.pc
	);

	return NULL;
}

static char *test_mvi_b_sets_register(void)
{
	I8080 cpu;
	I8080Bus bus;
	TestBus tb;

	i8080_reset(&cpu);
	init_bus(&bus, &tb);

	tb.mem[0x0000] = 0x06; /* MVI B, d8 */
	tb.mem[0x0001] = 0x42;

	(void)i8080_step(&cpu, &bus);

	_it_should(
		"mvi b loads immediate",
		0x42 == cpu.b
		&& 2u == cpu.pc
	);

	return NULL;
}

static char *test_inr_preserves_cy(void)
{
	I8080 cpu;
	I8080Bus bus;
	TestBus tb;

	i8080_reset(&cpu);
	init_bus(&bus, &tb);

	cpu.b = 0x0f;
	cpu.cy = true;
	tb.mem[0x0000] = 0x04; /* INR B */

	(void)i8080_step(&cpu, &bus);

	_it_should(
		"inr sets flags and preserves cy",
		0x10 == cpu.b
		&& true == cpu.ac
		&& false == cpu.z
		&& false == cpu.s
		&& false == cpu.p
		&& true == cpu.cy
	);

	return NULL;
}

static char *test_dcr_sets_flags(void)
{
	I8080 cpu;
	I8080Bus bus;
	TestBus tb;

	i8080_reset(&cpu);
	init_bus(&bus, &tb);

	cpu.b = 0x10;
	cpu.cy = false;
	tb.mem[0x0000] = 0x05; /* DCR B */

	(void)i8080_step(&cpu, &bus);

	_it_should(
		"dcr updates flags",
		0x0f == cpu.b
		&& false == cpu.ac
		&& false == cpu.z
		&& false == cpu.s
		&& true == cpu.p
		&& false == cpu.cy
	);

	return NULL;
}

static char *test_add_b_updates_accumulator(void)
{
	I8080 cpu;
	I8080Bus bus;
	TestBus tb;

	i8080_reset(&cpu);
	init_bus(&bus, &tb);

	cpu.a = 0x10;
	cpu.b = 0x22;
	tb.mem[0x0000] = 0x80; /* ADD B */

	(void)i8080_step(&cpu, &bus);

	_it_should(
		"add b updates a and flags",
		0x32 == cpu.a
		&& false == cpu.cy
		&& false == cpu.ac
		&& false == cpu.z
		&& false == cpu.s
		&& false == cpu.p
	);

	return NULL;
}

static char *test_mvi_m_writes_memory(void)
{
	I8080 cpu;
	I8080Bus bus;
	TestBus tb;

	i8080_reset(&cpu);
	init_bus(&bus, &tb);

	cpu.h = 0x20;
	cpu.l = 0x00;
	tb.mem[0x0000] = 0x36; /* MVI M, d8 */
	tb.mem[0x0001] = 0x5a;

	(void)i8080_step(&cpu, &bus);

	_it_should(
		"mvi m writes to memory at hl",
		0x5a == tb.mem[0x2000]
	);

	return NULL;
}

static char *test_jmp_sets_pc(void)
{
	I8080 cpu;
	I8080Bus bus;
	TestBus tb;

	i8080_reset(&cpu);
	init_bus(&bus, &tb);

	tb.mem[0x0000] = 0xc3; /* JMP 0x1234 */
	tb.mem[0x0001] = 0x34;
	tb.mem[0x0002] = 0x12;

	(void)i8080_step(&cpu, &bus);

	_it_should(
		"jmp loads target pc",
		0x1234 == cpu.pc
	);

	return NULL;
}

static char *test_hlt_sets_halted(void)
{
	I8080 cpu;
	I8080Bus bus;
	TestBus tb;

	i8080_reset(&cpu);
	init_bus(&bus, &tb);

	tb.mem[0x0000] = 0x76; /* HLT */

	(void)i8080_step(&cpu, &bus);

	_it_should(
		"hlt sets halted flag",
		true == cpu.halted
	);

	return NULL;
}

static char *test_adc_b_with_carry(void)
{
	I8080 cpu;
	I8080Bus bus;
	TestBus tb;

	i8080_reset(&cpu);
	init_bus(&bus, &tb);

	cpu.a = 0x0f;
	cpu.b = 0x01;
	cpu.cy = true;
	tb.mem[0x0000] = 0x88; /* ADC B */

	(void)i8080_step(&cpu, &bus);

	_it_should(
		"adc b uses carry and updates flags",
		0x11 == cpu.a
		&& false == cpu.cy
		&& true == cpu.ac
		&& false == cpu.z
		&& false == cpu.s
		&& true == cpu.p
	);

	return NULL;
}

static char *test_sbb_b_with_borrow(void)
{
	I8080 cpu;
	I8080Bus bus;
	TestBus tb;

	i8080_reset(&cpu);
	init_bus(&bus, &tb);

	cpu.a = 0x10;
	cpu.b = 0x01;
	cpu.cy = true;
	tb.mem[0x0000] = 0x98; /* SBB B */

	(void)i8080_step(&cpu, &bus);

	_it_should(
		"sbb b uses borrow and updates flags",
		0x0e == cpu.a
		&& false == cpu.cy
		&& false == cpu.ac
		&& false == cpu.z
		&& false == cpu.s
		&& false == cpu.p
	);

	return NULL;
}

static char *test_cmp_b_sets_flags(void)
{
	I8080 cpu;
	I8080Bus bus;
	TestBus tb;

	i8080_reset(&cpu);
	init_bus(&bus, &tb);

	cpu.a = 0x20;
	cpu.b = 0x20;
	tb.mem[0x0000] = 0xB8; /* CMP B */

	(void)i8080_step(&cpu, &bus);

	_it_should(
		"cmp b sets flags without changing a",
		0x20 == cpu.a
		&& true == cpu.z
		&& false == cpu.cy
		&& false == cpu.s
		&& true == cpu.p
		&& true == cpu.ac
	);

	return NULL;
}

static char *test_daa_adjusts_bcd(void)
{
	I8080 cpu;
	I8080Bus bus;
	TestBus tb;

	i8080_reset(&cpu);
	init_bus(&bus, &tb);

	cpu.a = 0x9b;
	cpu.cy = false;
	cpu.ac = false;
	tb.mem[0x0000] = 0x27; /* DAA */

	(void)i8080_step(&cpu, &bus);

	_it_should(
		"daa adjusts and sets carry",
		0x01 == cpu.a
		&& true == cpu.cy
		&& true == cpu.ac
		&& false == cpu.z
		&& false == cpu.s
		&& false == cpu.p
	);

	return NULL;
}

/*
 * 8080 auxiliary carry: subtraction is a + ~x + !borrow, so AC is set
 * when the low nibble does not borrow.
 */
static char *test_sub_ac_is_inverted_borrow(void)
{
	I8080 cpu;
	I8080Bus bus;
	TestBus tb;

	i8080_reset(&cpu);
	init_bus(&bus, &tb);

	cpu.a = 0x35;
	tb.mem[0x0000] = 0x97; /* SUB A */
	tb.mem[0x0001] = 0xD6; /* SUI 01h */
	tb.mem[0x0002] = 0x01;

	(void)i8080_step(&cpu, &bus);

	_it_should(
		"sub a sets ac (no borrow from bit 4)",
		0x00 == cpu.a && true == cpu.ac && false == cpu.cy
	);

	(void)i8080_step(&cpu, &bus);

	_it_should(
		"0 - 1 clears ac (borrow from bit 4)",
		0xff == cpu.a && false == cpu.ac && true == cpu.cy
	);

	return NULL;
}

static char *test_adc_ac_counts_carry_in(void)
{
	I8080 cpu;
	I8080Bus bus;
	TestBus tb;

	i8080_reset(&cpu);
	init_bus(&bus, &tb);

	cpu.a = 0x00;
	cpu.cy = true;
	tb.mem[0x0000] = 0xCE; /* ACI 0Fh */
	tb.mem[0x0001] = 0x0F;

	(void)i8080_step(&cpu, &bus);

	_it_should(
		"0 + 0Fh + carry sets ac",
		0x10 == cpu.a && true == cpu.ac && false == cpu.cy
	);

	return NULL;
}

static char *test_sbb_ac_counts_borrow_in(void)
{
	I8080 cpu;
	I8080Bus bus;
	TestBus tb;

	i8080_reset(&cpu);
	init_bus(&bus, &tb);

	cpu.a = 0x05;
	cpu.cy = true;
	tb.mem[0x0000] = 0xDE; /* SBI FFh */
	tb.mem[0x0001] = 0xFF;

	(void)i8080_step(&cpu, &bus);

	_it_should(
		"5 - FFh - borrow: result 5, borrow out, no nibble carry",
		0x05 == cpu.a && false == cpu.ac && true == cpu.cy
	);

	return NULL;
}

static char *test_ana_ac_is_or_of_bit3(void)
{
	I8080 cpu;
	I8080Bus bus;
	TestBus tb;

	i8080_reset(&cpu);
	init_bus(&bus, &tb);

	cpu.a = 0x08;
	cpu.cy = true;
	tb.mem[0x0000] = 0xE6; /* ANI 00h */
	tb.mem[0x0001] = 0x00;
	tb.mem[0x0002] = 0xE6; /* ANI 07h */
	tb.mem[0x0003] = 0x07;

	(void)i8080_step(&cpu, &bus);

	_it_should(
		"ana sets ac when either operand has bit 3",
		0x00 == cpu.a && true == cpu.ac && false == cpu.cy
	);

	(void)i8080_step(&cpu, &bus);

	_it_should(
		"ana clears ac when neither operand has bit 3",
		0x00 == cpu.a && false == cpu.ac
	);

	return NULL;
}

static char *test_dcr_ac(void)
{
	I8080 cpu;
	I8080Bus bus;
	TestBus tb;

	i8080_reset(&cpu);
	init_bus(&bus, &tb);

	cpu.b = 0x01;
	tb.mem[0x0000] = 0x05; /* DCR B */
	tb.mem[0x0001] = 0x05; /* DCR B */

	(void)i8080_step(&cpu, &bus);

	_it_should(
		"dcr 1 -> 0 sets ac and z",
		0x00 == cpu.b && true == cpu.ac && true == cpu.z
	);

	(void)i8080_step(&cpu, &bus);

	_it_should(
		"dcr 0 -> ff clears ac",
		0xff == cpu.b && false == cpu.ac && true == cpu.s
	);

	return NULL;
}

static char *test_undocumented_opcodes_are_duplicates(void)
{
	I8080 cpu;
	I8080Bus bus;
	TestBus tb;
	int t;

	i8080_reset(&cpu);
	init_bus(&bus, &tb);
	cpu.sp = 0x2000;

	tb.mem[0x0000] = 0xCB; /* JMP 0010h */
	tb.mem[0x0001] = 0x10;
	tb.mem[0x0002] = 0x00;
	tb.mem[0x0010] = 0xDD; /* CALL 0020h */
	tb.mem[0x0011] = 0x20;
	tb.mem[0x0012] = 0x00;
	tb.mem[0x0020] = 0xD9; /* RET */

	t = i8080_step(&cpu, &bus);

	_it_should(
		"CBh is JMP",
		0x0010 == cpu.pc && 10 == t
	);

	t = i8080_step(&cpu, &bus);

	_it_should(
		"DDh is CALL",
		0x0020 == cpu.pc && 0x1ffe == cpu.sp && 17 == t
		&& 0x13 == tb.mem[0x1ffe] && 0x00 == tb.mem[0x1fff]
	);

	t = i8080_step(&cpu, &bus);

	_it_should(
		"D9h is RET",
		0x0013 == cpu.pc && 0x2000 == cpu.sp && 10 == t
	);

	return NULL;
}

static char *test_intr_service_vectors_and_counts_cycles(void)
{
	I8080 cpu;
	I8080Bus bus;
	TestBus tb;
	int t;

	i8080_reset(&cpu);
	init_bus(&bus, &tb);
	cpu.sp = 0x2000;
	cpu.pc = 0x1234;
	cpu.inte = true;
	cpu.halted = true;

	t = i8080_intr_service(&cpu, &bus, 7);

	_it_should(
		"interrupt pushes pc, vectors to RST 7, clears INTE and HALT",
		0x0038 == cpu.pc && 0x1ffe == cpu.sp
		&& 0x34 == tb.mem[0x1ffe] && 0x12 == tb.mem[0x1fff]
		&& false == cpu.inte && false == cpu.halted
	);

	_it_should(
		"interrupt acknowledge takes 11 t-states",
		11 == t
	);

	return NULL;
}

static char *test_ei_takes_effect_after_next_instruction(void)
{
	I8080 cpu;
	I8080Bus bus;
	TestBus tb;

	i8080_reset(&cpu);
	init_bus(&bus, &tb);

	tb.mem[0x0000] = 0xFB; /* EI */
	tb.mem[0x0001] = 0x00; /* NOP */

	(void)i8080_step(&cpu, &bus);

	_it_should(
		"inte is still clear right after EI",
		false == cpu.inte
	);

	(void)i8080_step(&cpu, &bus);

	_it_should(
		"inte is set after the instruction that follows EI",
		true == cpu.inte
	);

	return NULL;
}

static char *test_di_after_ei_leaves_interrupts_disabled(void)
{
	I8080 cpu;
	I8080Bus bus;
	TestBus tb;

	i8080_reset(&cpu);
	init_bus(&bus, &tb);

	tb.mem[0x0000] = 0xFB; /* EI */
	tb.mem[0x0001] = 0xF3; /* DI */
	tb.mem[0x0002] = 0x00; /* NOP */

	(void)i8080_step(&cpu, &bus);
	(void)i8080_step(&cpu, &bus);
	(void)i8080_step(&cpu, &bus);

	_it_should(
		"DI directly after EI drops the pending enable",
		false == cpu.inte && false == cpu.ei_pending
	);

	return NULL;
}

static char *test_xchg_swaps_in_four_states(void)
{
	I8080 cpu;
	I8080Bus bus;
	TestBus tb;
	int t;

	i8080_reset(&cpu);
	init_bus(&bus, &tb);

	cpu.d = 0x12;
	cpu.e = 0x34;
	cpu.h = 0x56;
	cpu.l = 0x78;
	tb.mem[0x0000] = 0xEB; /* XCHG */

	t = i8080_step(&cpu, &bus);

	_it_should(
		"xchg swaps DE and HL in 4 t-states",
		0x56 == cpu.d && 0x78 == cpu.e
		&& 0x12 == cpu.h && 0x34 == cpu.l
		&& 4 == t
	);

	return NULL;
}

static char *run_tests(void)
{
	_run_test(test_nop_increments_pc);
	_run_test(test_mvi_b_sets_register);
	_run_test(test_inr_preserves_cy);
	_run_test(test_dcr_sets_flags);
	_run_test(test_add_b_updates_accumulator);
	_run_test(test_mvi_m_writes_memory);
	_run_test(test_jmp_sets_pc);
	_run_test(test_hlt_sets_halted);
	_run_test(test_adc_b_with_carry);
	_run_test(test_sbb_b_with_borrow);
	_run_test(test_cmp_b_sets_flags);
	_run_test(test_daa_adjusts_bcd);
	_run_test(test_sub_ac_is_inverted_borrow);
	_run_test(test_adc_ac_counts_carry_in);
	_run_test(test_sbb_ac_counts_borrow_in);
	_run_test(test_ana_ac_is_or_of_bit3);
	_run_test(test_dcr_ac);
	_run_test(test_undocumented_opcodes_are_duplicates);
	_run_test(test_intr_service_vectors_and_counts_cycles);
	_run_test(test_ei_takes_effect_after_next_instruction);
	_run_test(test_di_after_ei_leaves_interrupts_disabled);
	_run_test(test_xchg_swaps_in_four_states);

	return NULL;
}

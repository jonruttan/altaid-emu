/* SPDX-License-Identifier: MIT */

#ifndef ALTAID_CLI_H
#define ALTAID_CLI_H

#include <stdbool.h>
#include <stdint.h>

/*
 * CLI / configuration.
 *
 * Keep argument parsing and user-facing option defaults out of the emulator
 * core. The core consumes a validated Config.
 */

enum panel_text_mode {
	PANEL_TEXT_MODE_BURST = 0,
	PANEL_TEXT_MODE_CHANGE,
};

/*
 * Persistence specifications.  An IoSpec is one of:
 *   ram:<file>                 full 512 KiB RAM
 *   ram@<addr>:<file>          raw blob, bank 0, at addr
 *   ram@<bank>.<addr>:<file>   raw blob, specific bank, at addr
 *   state:<file>               CPU + devices + RAM snapshot
 */
enum io_spec_kind {
	IO_SPEC_RAM = 0,
	IO_SPEC_STATE,
};

struct IoSpec {
	enum io_spec_kind	kind;
	unsigned		bank;		/* ram only */
	uint16_t		addr;		/* ram only */
	bool			has_addr;	/* false = full ram */
	const char		*path;
};

#define CLI_IO_SPEC_MAX 16

struct Config {
	/* Required positional ROM path (64 KiB). */
	const char	*rom_path;

	/* Core. */
	uint32_t	cpu_hz;
	uint32_t	baud;

	/* Panel/UI. */
	bool		start_panel;
	bool		start_ui;
	bool		use_ascii;
	bool		no_altscreen;
	uint32_t	panel_hz;
	bool		panel_hz_set;
	enum panel_text_mode	panel_text_mode;
	bool		panel_echo_chars;
	bool		panel_compact;	/* text panel: compact one-line */
	uint32_t	hold_ms;
	int		term_rows;
	int		term_cols;
	bool		term_override;

	/* I/O. */
	bool		use_pty;
	bool		pty_input;	/* allow local keyboard input in --pty mode */
	const char	*serial_in_spec;  /* stdin|-|none; NULL = default by mode */
	const char	*serial_out_spec; /* stdout|stderr|-|none|<file> */
	const char	*serial_fd_spec;  /* stdout|stderr */
	bool		serial_append;

	/* Tape. */
	const char	*tape_path;
	bool		tape_play;
	bool		tape_rec;

	/* Persistence: parsed --load/--save/--default specs. */
	struct IoSpec	load_specs[CLI_IO_SPEC_MAX];
	unsigned	load_count;
	struct IoSpec	save_specs[CLI_IO_SPEC_MAX];
	unsigned	save_count;
	struct IoSpec	default_specs[CLI_IO_SPEC_MAX];
	unsigned	default_count;

	/* Other. */
	const char	*log_path;
	bool		log_flush;
	bool		quiet;
	bool		headless;
	bool		realtime;
	bool		show_help;
	bool		show_version;
	bool		debug_panel;	/* trace panel key press/release/scan events */

	/*
	 * Deterministic exit for testing: stop the runloop once the emulator
	 * has run this many milliseconds of CPU time. 0 means "run forever".
	 */
	uint32_t	max_run_ms;

	/*
	 * Exit cleanly as soon as the CPU executes HLT.  Default off
	 * (preserves the "spin-halt until max_run_ms" behavior).
	 */
	bool		exit_on_hlt;

	/*
	 * Cold-boot baud-select convenience: presses the corresponding
	 * data switch at tick 0 so the ROM's boot scan picks this rate.
	 * 0 = unset.  Valid values: 9600 (D7), 19200 (D6), 38400 (D5).
	 */
	uint32_t	boot_baud;

	/*
	 * Mid-run state-snapshot trap.  When set, every OUT to
	 * snapshot_on_port triggers a state snapshot to
	 * snapshot_on_port_path.  CPU continues after the snapshot.
	 */
	bool		snapshot_on_port_set;
	uint8_t		snapshot_on_port;
	const char	*snapshot_on_port_path;

	/*
	 * CPU trace: one line per instruction, written to this file ("-"
	 * for stderr).  NULL = no trace.  Large: pair with --run-ms.
	 */
	const char	*trace_cpu_path;
};

void cli_usage(const char *argv0);
int cli_parse_args(int argc, char **argv, struct Config *cfg);

#endif /* ALTAID_CLI_H */

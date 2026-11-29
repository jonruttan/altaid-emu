/* SPDX-License-Identifier: MIT */

#include "cli.h"
#include "version.h"
#include "emu.h"
#include "log.h"
#include "stateio.h"
#include "altaid_hw.h"

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static volatile sig_atomic_t g_stop;
static volatile sig_atomic_t g_winch;

static void on_signal(int sig)
{
	if (sig == SIGWINCH) {
		g_winch = 1;
		return;
	}
	g_stop = 1;
}

static void trace_cpu_line(void *user, const struct EmuCore *core)
{
	char line[96];

	if (emu_core_trace_line(core, line, sizeof(line)) == 0)
		return;
	fputs(line, (FILE *)user);
	fputc('\n', (FILE *)user);
}

int main(int argc, char **argv)
{
	struct Config cfg;
	struct Emu emu;
	FILE *trace_fp = NULL;
	int rc;

	/* Keep terminal output immediate (UI correctness + logs). */
	setvbuf(stdout, NULL, _IONBF, 0);
	setvbuf(stderr, NULL, _IONBF, 0);

	rc = cli_parse_args(argc, argv, &cfg);
	if (rc == -2) {
		cli_usage(argv[0]);
		return 2;
	}
	if (cfg.show_version) {
		fprintf(stdout, "altaid-emu %s\n", altaid_emu_version());
		return 0;
	}
	if (cfg.show_help) {
		cli_usage(argv[0]);
		return 0;
	}

	if ((cfg.tape_play || cfg.tape_rec) && !cfg.tape_path) {
		fprintf(stderr, "--tape-play/--tape-rec requires --tape <file>\n");
		cli_usage(argv[0]);
		return 2;
	}

	if (cfg.headless) {
		cfg.start_panel = false;
		cfg.start_ui = false;
	}

	if (log_open(cfg.log_path, cfg.quiet, cfg.log_flush) < 0) return 1;

	altaid_hw_set_debug(cfg.debug_panel);

	/* Best-effort signal handling so we can unwind and restore the terminal. */
	signal(SIGTERM, on_signal);
	signal(SIGINT, on_signal);
	signal(SIGQUIT, on_signal);
	signal(SIGWINCH, on_signal);

	rc = emu_init(&emu, &cfg);
	if (rc < 0) {
		log_close();
		return 1;
	}

	/*
	 * Diagnostic wiring (runtime-only, not in state snapshots): copy
	 * the snapshot-on-port fields into the hardware struct so
	 * altaid_io_out can raise snapshot_requested from inside the
	 * CPU's port-write path.
	 */
	emu.core.hw.snapshot_on_port_set = cfg.snapshot_on_port_set;
	emu.core.hw.snapshot_on_port = cfg.snapshot_on_port;
	emu.core.hw.snapshot_requested = false;

	if (cfg.trace_cpu_path) {
		if (strcmp(cfg.trace_cpu_path, "-") == 0)
			trace_fp = stderr;
		else
			trace_fp = fopen(cfg.trace_cpu_path, "w");
		if (!trace_fp) {
			fprintf(stderr, "--trace-cpu: cannot open %s\n",
				cfg.trace_cpu_path);
			emu_shutdown(&emu);
			log_close();
			return 1;
		}
		emu.core.trace = trace_cpu_line;
		emu.core.trace_user = trace_fp;
	}

	/*
	 * --boot-baud sugar: press the matching data switch at tick 0 so
	 * the cold-boot scan selects the requested rate.  Hold for 1 s of
	 * emulated CPU time -- cold boot finishes in tens of ms, so the
	 * switch is still "down" during the scan.  Priority in
	 * altaid06.asm:307-321 is D7 (9.6k), D6, D5, D4.
	 */
	if (cfg.boot_baud) {
		uint8_t key;
		switch (cfg.boot_baud) {
		case 9600u:  key = 7u; break;   /* D7 */
		case 19200u: key = 6u; break;   /* D6 */
		case 38400u: key = 5u; break;   /* D5 */
		default:
			fprintf(stderr, "--boot-baud: unexpected rate %u\n",
				cfg.boot_baud);
			emu_shutdown(&emu);
			log_close();
			return 2;
		}
		altaid_hw_panel_press_key(&emu.core.hw, key, 0,
			(uint64_t)cfg.cpu_hz /* ~1 s hold */);
	}

	rc = emu_run(&emu, &g_stop, &g_winch);

	/* Apply --save specs in the order given. */
	for (unsigned i = 0; i < cfg.save_count; i++) {
		const struct IoSpec *s = &cfg.save_specs[i];
		char err[256];
		bool ok = false;

		if (s->kind == IO_SPEC_STATE)
			ok = stateio_save_state(&emu.core, s->path, err, sizeof(err));
		else
			ok = stateio_save_ram(&emu.core, s->path, err, sizeof(err));

		if (!ok)
			log_printf("save failed (%s): %s\n", s->path, err);
	}
	if (trace_fp && trace_fp != stderr)
		fclose(trace_fp);
	emu_shutdown(&emu);
	log_close();
	return rc;
}

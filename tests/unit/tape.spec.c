/* SPDX-License-Identifier: MIT */

/*
 * tape.spec.c
 *
 * Unit tests for tape helpers (no file I/O).
 */

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif

#include "tape.c"

#include "test-runner.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int make_temp_path(char *out, size_t cap)
{
	int fd;

	if (!out || cap < 32)
		return -1;

	snprintf(out, cap, "/tmp/altaid-tape-XXXXXX");
	fd = mkstemp(out);
	if (fd < 0)
		return -1;
	close(fd);
	return 0;
}

static void record_two_pulses(Tape *c, uint64_t start, uint64_t t1,
			      uint64_t t2)
{
	c->attached = true;
	tape_start_record(c, start);
	tape_on_out_change(c, t1, true);
	tape_on_out_change(c, t2, false);
	tape_stop(c);
}

static char *test_tape_init_defaults(void)
{
	Tape c;

	tape_init(&c, 1234u);

	_it_should(
		"init sets defaults",
		1234u == c.cpu_hz
		&& true == c.idle_level
		&& true == c.in_level
		&& false == c.attached
	);

	_it_should(
		"status shows none when detached",
		0 == strcmp(tape_status(&c), "tape: (none)")
	);

	tape_free(&c);
	return NULL;
}

static char *test_tape_record_stop_status(void)
{
	Tape c;

	tape_init(&c, 2000000u);
	c.attached = true;

	tape_start_record(&c, 100u);

	_it_should(
		"record mode sets status",
		TAPE_TRANSPORT_RECORDING == c.state
		&& 0 == strcmp(tape_status(&c), "tape: REC")
	);

	tape_on_out_change(&c, 110u, true);
	tape_on_out_change(&c, 140u, false);

	_it_should(
		"record pushes durations",
		2u == c.dur_count
		&& 10u == c.durations[0]
		&& 30u == c.durations[1]
	);

	tape_stop(&c);

	_it_should(
		"stop clears record/play flags",
		TAPE_TRANSPORT_STOPPED == c.state
		&& true == c.in_level
		&& 0 == strcmp(tape_status(&c), "tape: STOP")
	);

	tape_free(&c);
	return NULL;
}

static char *test_tape_playback_levels(void)
{
	Tape c;

	tape_init(&c, 2000000u);
	record_two_pulses(&c, 100u, 110u, 140u);

	tape_start_play(&c, 200u);

	_it_should(
		"playback starts at idle",
		TAPE_TRANSPORT_PLAYING == c.state
		&& 210u == c.play_next_edge_tick
		&& true == c.play_level
		&& true == c.in_level
		&& 0 == strcmp(tape_status(&c), "tape: PLAY")
	);

	_it_should(
		"level stays high before first edge",
		true == tape_in_level_at(&c, 205u)
	);

	_it_should(
		"level flips at first edge",
		false == tape_in_level_at(&c, 210u)
	);

	_it_should(
		"level flips at second edge",
		true == tape_in_level_at(&c, 240u)
	);

	tape_free(&c);
	return NULL;
}

static char *test_tape_ff_skips_edges(void)
{
	Tape c;

	tape_init(&c, 15u);
	record_two_pulses(&c, 0u, 10u, 20u);
	tape_start_play(&c, 0u);

	tape_ff(&c, 1u, 0u);

	_it_should(
		"ff advances play index",
		1u == c.play_index
		&& false == c.play_level
		&& 20u == c.play_next_edge_tick
		&& false == c.in_level
	);

	tape_free(&c);
	return NULL;
}

static char *test_tape_round_trip_playback(void)
{
	Tape c;

	tape_init(&c, 2000000u);

	c.attached = true;
	tape_start_record(&c, 0u);
	tape_on_out_change(&c, 5u, true);
	tape_on_out_change(&c, 15u, false);
	tape_on_out_change(&c, 30u, true);
	tape_stop(&c);

	_it_should(
		"recorded transcript has three durations",
		3u == c.dur_count
		&& 5u == c.durations[0]
		&& 10u == c.durations[1]
		&& 15u == c.durations[2]
	);

	tape_start_play(&c, 100u);

	_it_should(
		"playback follows recorded edges",
		true == tape_in_level_at(&c, 102u)
		&& false == tape_in_level_at(&c, 105u)
		&& false == tape_in_level_at(&c, 110u)
		&& true == tape_in_level_at(&c, 115u)
		&& false == tape_in_level_at(&c, 130u)
	);

	tape_free(&c);
	return NULL;
}

static int write_file(const char *path, const void *data, size_t len)
{
	FILE *f;
	size_t n;

	f = fopen(path, "wb");
	if (!f)
		return -1;
	n = fwrite(data, 1, len, f);
	fclose(f);
	return (n == len) ? 0 : -1;
}

static char *test_tape_open_missing_file_attaches_empty(void)
{
	Tape c;
	char path[64];
	bool ok;

	tape_init(&c, 2000000u);

	/* Build a unique path that definitely does not exist. */
	if (make_temp_path(path, sizeof(path)) != 0)
		return "mkstemp() failed";
	unlink(path); /* delete before opening */

	ok = tape_open(&c, path);
	_it_should(
		"attach empty when file is missing",
		true == ok
		&& true == c.attached
		&& 0u == c.dur_count
	);

	tape_free(&c);
	return NULL;
}

static char *test_tape_open_truncated_header_attaches_empty(void)
{
	Tape c;
	char path[64];
	unsigned char short_buf[4] = { 'T', 'A', 'P', 'E' };	/* magic only, no body */
	bool ok;

	tape_init(&c, 2000000u);

	if (make_temp_path(path, sizeof(path)) != 0)
		return "mkstemp() failed";
	if (write_file(path, short_buf, sizeof(short_buf)) != 0) {
		unlink(path);
		return "write_file() failed";
	}

	ok = tape_open(&c, path);
	_it_should(
		"treat truncated header as empty attach (no crash)",
		true == ok
		&& true == c.attached
		&& 0u == c.dur_count
	);

	unlink(path);
	tape_free(&c);
	return NULL;
}

/*
 * Build a valid TAPE file header (12 bytes) into `hdr`.  Caller passes
 * the on-disk version value so we can test rejection of unsupported
 * versions by injecting a wrong one.
 */
static void make_tape_header(unsigned char hdr[12], uint16_t version,
			     int initial_level, uint32_t time_unit_hz)
{
	memcpy(hdr, "TAPE", 4);
	hdr[4] = (unsigned char)(version & 0xFF);
	hdr[5] = (unsigned char)((version >> 8) & 0xFF);
	hdr[6] = (unsigned char)(initial_level ? 0x01 : 0x00);
	hdr[7] = 0;
	hdr[8]  = (unsigned char)(time_unit_hz & 0xFF);
	hdr[9]  = (unsigned char)((time_unit_hz >> 8) & 0xFF);
	hdr[10] = (unsigned char)((time_unit_hz >> 16) & 0xFF);
	hdr[11] = (unsigned char)((time_unit_hz >> 24) & 0xFF);
}

static char *test_tape_open_bad_magic_attaches_empty(void)
{
	Tape c;
	char path[64];
	unsigned char buf[12];
	bool ok;

	tape_init(&c, 2000000u);

	memset(buf, 0, sizeof(buf));
	memcpy(buf, "XXXX", 4);	/* wrong magic */

	if (make_temp_path(path, sizeof(path)) != 0)
		return "mkstemp() failed";
	if (write_file(path, buf, sizeof(buf)) != 0) {
		unlink(path);
		return "write_file() failed";
	}

	ok = tape_open(&c, path);
	_it_should(
		"reject bad magic by attaching empty",
		true == ok
		&& true == c.attached
		&& 0u == c.dur_count
	);

	unlink(path);
	tape_free(&c);
	return NULL;
}

static char *test_tape_open_wrong_version_attaches_empty(void)
{
	Tape c;
	char path[64];
	unsigned char hdr[12];
	bool ok;

	tape_init(&c, 2000000u);

	make_tape_header(hdr, /*version*/ 99, /*level*/ 1, 2000000u);

	if (make_temp_path(path, sizeof(path)) != 0)
		return "mkstemp() failed";
	if (write_file(path, hdr, sizeof(hdr)) != 0) {
		unlink(path);
		return "write_file() failed";
	}

	ok = tape_open(&c, path);
	_it_should(
		"reject unsupported version by attaching empty",
		true == ok
		&& true == c.attached
		&& 0u == c.dur_count
	);

	unlink(path);
	tape_free(&c);
	return NULL;
}

static char *test_tape_open_partial_trailing_duration_is_ignored(void)
{
	/*
	 * Duration count is derived from (file_size - 12) / 4, so any
	 * trailing bytes that don't fill a whole u32 are silently dropped.
	 * Write a valid header + 2 whole durations + 2 stray bytes and
	 * confirm we load exactly those 2 durations.
	 */
	Tape c;
	char path[64];
	unsigned char buf[12 + 2 * sizeof(uint32_t) + 2];
	uint32_t d0 = 42u;
	uint32_t d1 = 99u;
	bool ok;

	tape_init(&c, 2000000u);

	make_tape_header(buf, /*version*/ 1, /*level*/ 1, 2000000u);
	memcpy(buf + 12,               &d0, sizeof(d0));
	memcpy(buf + 12 + sizeof(d0),  &d1, sizeof(d1));
	buf[12 + 2 * sizeof(uint32_t)]     = 0xAB;	/* stray bytes */
	buf[12 + 2 * sizeof(uint32_t) + 1] = 0xCD;

	if (make_temp_path(path, sizeof(path)) != 0)
		return "mkstemp() failed";
	if (write_file(path, buf, sizeof(buf)) != 0) {
		unlink(path);
		return "write_file() failed";
	}

	ok = tape_open(&c, path);
	_it_should(
		"load only the durations actually present (no OOB read)",
		true == ok
		&& true == c.attached
		&& 2u == c.dur_count
		&& 42u == c.durations[0]
		&& 99u == c.durations[1]
	);

	unlink(path);
	tape_free(&c);
	return NULL;
}

static char *test_tape_file_round_trip(void)
{
	Tape src;
	Tape dst;
	char path[64];
	bool ok;

	tape_init(&src, 2000000u);
	src.attached = true;
	tape_start_record(&src, 0u);
	tape_on_out_change(&src, 4u, true);
	tape_on_out_change(&src, 9u, false);
	tape_on_out_change(&src, 20u, true);
	tape_stop(&src);

	if (make_temp_path(path, sizeof(path)) != 0)
		return "mkstemp() failed";

	strncpy(src.path, path, sizeof(src.path) - 1);
	src.path[sizeof(src.path) - 1] = '\0';

	ok = tape_save(&src);
	_it_should(
		"save tape to file",
		true == ok
	);

	tape_init(&dst, 0u);
	ok = tape_open(&dst, path);
	_it_should(
		"load tape from file",
		true == ok
		&& true == dst.attached
		&& 3u == dst.dur_count
		&& 4u == dst.durations[0]
		&& 5u == dst.durations[1]
		&& 11u == dst.durations[2]
	);

	unlink(path);
	tape_free(&src);
	tape_free(&dst);
	return NULL;
}

static char *run_tests(void)
{
	_run_test(test_tape_init_defaults);
	_run_test(test_tape_record_stop_status);
	_run_test(test_tape_playback_levels);
	_run_test(test_tape_ff_skips_edges);
	_run_test(test_tape_round_trip_playback);
	_run_test(test_tape_open_missing_file_attaches_empty);
	_run_test(test_tape_open_truncated_header_attaches_empty);
	_run_test(test_tape_open_bad_magic_attaches_empty);
	_run_test(test_tape_open_wrong_version_attaches_empty);
	_run_test(test_tape_open_partial_trailing_duration_is_ignored);
	_run_test(test_tape_file_round_trip);

	return NULL;
}

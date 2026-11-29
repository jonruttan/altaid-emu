/* SPDX-License-Identifier: MIT */

/*
 * tape2wav.spec.c
 *
 * Unit tests for the TAPE -> WAV converter.
 */

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif

#include "tape2wav.c"

#include "test-runner.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* ---------------------------------------------------------------------- */

static int make_temp_path(char *out, size_t cap, const char *tag)
{
	int fd;
	if (!out || cap < 32)
		return -1;
	snprintf(out, cap, "/tmp/t2w-%s-XXXXXX", tag);
	fd = mkstemp(out);
	if (fd < 0)
		return -1;
	close(fd);
	return 0;
}

/*
 * Hand-build a TAPE file with the canonical 12-byte header plus the
 * given duration stream.  Used to test that the reader recognises a
 * format produced by something other than our own writer.
 */
static int write_raw_tape(const char *path, uint32_t time_unit_hz,
			  int initial_level,
			  const uint32_t *durations, uint32_t count)
{
	FILE *f = fopen(path, "wb");
	if (!f) return -1;

	/* Magic(4) "TAPE" */
	fwrite("TAPE", 1, 4, f);
	/* Version(2) LE = 1 */
	unsigned char ver[2] = {1, 0};
	fwrite(ver, 1, 2, f);
	/* Flags(1): bit 0 = initial level */
	fputc(initial_level ? 0x01 : 0x00, f);
	/* Reserved(1) */
	fputc(0, f);
	/* time_unit_hz(4) LE */
	unsigned char hz[4] = {
		(unsigned char)(time_unit_hz & 0xFF),
		(unsigned char)((time_unit_hz >> 8) & 0xFF),
		(unsigned char)((time_unit_hz >> 16) & 0xFF),
		(unsigned char)((time_unit_hz >> 24) & 0xFF),
	};
	fwrite(hz, 1, 4, f);
	/* Durations: count implicit from file size. */
	for (uint32_t i = 0; i < count; i++) {
		uint32_t d = durations[i];
		unsigned char b[4] = {
			(unsigned char)(d & 0xFF),
			(unsigned char)((d >> 8) & 0xFF),
			(unsigned char)((d >> 16) & 0xFF),
			(unsigned char)((d >> 24) & 0xFF),
		};
		fwrite(b, 1, 4, f);
	}
	fclose(f);
	return 0;
}

/* ---------------------------------------------------------------------- */

static char *test_read_tape_round_trips(void)
{
	char path[64];
	uint32_t durs[] = { 100, 200, 300 };
	if (make_temp_path(path, sizeof(path), "tape") != 0)
		return "mkstemp failed";
	write_raw_tape(path, 2000000u, 1, durs, 3);

	FILE *f = fopen(path, "rb");
	uint32_t hz, count;
	int level;
	uint32_t *got;
	int rc = t2w_read_tape(f, &hz, &level, &got, &count);
	fclose(f);
	unlink(path);

	_it_should(
		"reads magic, version, time_unit_hz, initial_level, count",
		0 == rc
		&& 2000000u == hz
		&& 1 == level
		&& 3u == count
	);
	_it_should(
		"durations round-trip",
		got[0] == 100 && got[1] == 200 && got[2] == 300
	);
	free(got);
	return NULL;
}

static char *test_read_tape_rejects_bad_magic(void)
{
	char path[64];
	if (make_temp_path(path, sizeof(path), "bad") != 0)
		return "mkstemp failed";
	FILE *f = fopen(path, "wb");
	/* 16 bytes: wrong magic, otherwise plausible header shape. */
	unsigned char junk[16];
	memset(junk, 0, sizeof(junk));
	memcpy(junk, "XXXX", 4);
	fwrite(junk, 1, 16, f);
	fclose(f);

	f = fopen(path, "rb");
	uint32_t hz, count;
	int level;
	uint32_t *got = NULL;
	int rc = t2w_read_tape(f, &hz, &level, &got, &count);
	fclose(f);
	unlink(path);
	free(got);

	_it_should(
		"bad magic is rejected with -1",
		-1 == rc
	);
	return NULL;
}

static char *test_read_tape_rejects_short_file(void)
{
	char path[64];
	if (make_temp_path(path, sizeof(path), "short") != 0)
		return "mkstemp failed";
	FILE *f = fopen(path, "wb");
	/* Fewer than 12 bytes -- can't possibly be a valid header. */
	fwrite("TAPE", 1, 4, f);
	fclose(f);

	f = fopen(path, "rb");
	uint32_t hz, count;
	int level;
	uint32_t *got = NULL;
	int rc = t2w_read_tape(f, &hz, &level, &got, &count);
	fclose(f);
	unlink(path);
	free(got);

	_it_should(
		"file smaller than the 12-byte header is rejected",
		-1 == rc
	);
	return NULL;
}

static char *test_synthesize_sample_counts(void)
{
	/* time_unit_hz 2_000_000, sample_rate 1_000_000 -> 0.5 samples/tick.
	 * 4 durations of 100 ticks each -> 50 samples per duration -> 200 total. */
	uint32_t durs[] = { 100, 100, 100, 100 };
	int16_t out[256];
	size_t n = t2w_synthesize(durs, 4, 1, 2000000u, 1000000u, 1.0f,
				  out, 256);

	_it_should(
		"sample count matches (sum_ticks * rate / time_unit_hz)",
		200 == n
	);
	_it_should(
		"first 50 samples are HIGH (initial_level=1, amplitude=1)",
		out[0] == 32767 && out[49] == 32767
	);
	_it_should(
		"next 50 samples are LOW (flipped after first duration)",
		out[50] == -32767 && out[99] == -32767
	);
	return NULL;
}

static char *test_synthesize_capped(void)
{
	uint32_t durs[] = { 1000 };   /* would need 500 samples at 0.5 s/t */
	int16_t out[10];
	size_t n = t2w_synthesize(durs, 1, 1, 2000000u, 1000000u, 1.0f,
				  out, 10);

	_it_should(
		"capacity is respected -- never overruns output buffer",
		10 == n
	);
	return NULL;
}

static char *test_synthesize_fractional_accumulator(void)
{
	/* 6 durations of 1 tick each; 0.5 samples/tick -> fractional
	 * accumulator should eventually emit 1 whole sample per 2 durations. */
	uint32_t durs[] = { 1, 1, 1, 1, 1, 1 };
	int16_t out[8];
	size_t n = t2w_synthesize(durs, 6, 1, 2000000u, 1000000u, 1.0f,
				  out, 8);

	_it_should(
		"fractional sample accumulator emits total = 3 samples",
		3 == n
	);
	return NULL;
}

static char *test_write_wav_header_well_formed(void)
{
	char path[64];
	int16_t samples[] = { 0, 100, -100, 200 };
	if (make_temp_path(path, sizeof(path), "wav") != 0)
		return "mkstemp failed";
	FILE *f = fopen(path, "wb");
	int rc = t2w_write_wav(f, 44100u, samples, 4);
	fclose(f);
	_it_should(
		"write returns 0",
		0 == rc
	);

	f = fopen(path, "rb");
	unsigned char buf[44];
	size_t got = fread(buf, 1, 44, f);
	fclose(f);
	unlink(path);
	_it_should(
		"header is RIFF/WAVE, PCM, mono, 44100 Hz, 16-bit",
		44 == got
		&& 0 == memcmp(buf, "RIFF", 4)
		&& 0 == memcmp(buf + 8, "WAVE", 4)
		&& 0 == memcmp(buf + 12, "fmt ", 4)
		&& buf[20] == 1     /* PCM */
		&& buf[22] == 1     /* channels */
		&& buf[24] == 0x44 && buf[25] == 0xAC  /* 44100 LE */
		&& buf[34] == 16    /* bits/sample */
		&& 0 == memcmp(buf + 36, "data", 4)
	);
	return NULL;
}

static char *run_tests(void)
{
	_run_test(test_read_tape_round_trips);
	_run_test(test_read_tape_rejects_bad_magic);
	_run_test(test_read_tape_rejects_short_file);
	_run_test(test_synthesize_sample_counts);
	_run_test(test_synthesize_capped);
	_run_test(test_synthesize_fractional_accumulator);
	_run_test(test_write_wav_header_well_formed);
	return NULL;
}

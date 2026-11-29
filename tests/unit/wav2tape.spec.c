/* SPDX-License-Identifier: MIT */

/*
 * wav2tape.spec.c
 *
 * Unit tests for the WAV -> TAPE converter.  Exercises the three
 * public functions defined in tools/wav2tape.c directly (no subprocess
 * or file-system stubs beyond temp files for the WAV / tape writers).
 */

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif

#include "wav2tape.c"

#include "test-runner.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* ---------------------------------------------------------------------- */
/* WAV helpers (for building test fixtures in memory and on disk)         */
/* ---------------------------------------------------------------------- */

static int make_temp_path(char *out, size_t cap, const char *tag)
{
	int fd;
	if (!out || cap < 32)
		return -1;
	snprintf(out, cap, "/tmp/w2t-%s-XXXXXX", tag);
	fd = mkstemp(out);
	if (fd < 0)
		return -1;
	close(fd);
	return 0;
}

/*
 * Write a minimal mono 16-bit PCM WAV to `path` containing `n` samples.
 * Returns 0 on success.
 */
static int write_test_wav(const char *path, uint32_t sample_rate,
			  const int16_t *samples, size_t n)
{
	FILE *f = fopen(path, "wb");
	uint32_t data_bytes;
	if (!f) return -1;
	data_bytes = (uint32_t)(n * 2);
	fwrite("RIFF", 1, 4, f);
	uint32_t sz = 36 + data_bytes;
	unsigned char sz_b[4] = {
		(unsigned char)(sz & 0xFF), (unsigned char)((sz >> 8) & 0xFF),
		(unsigned char)((sz >> 16) & 0xFF),
		(unsigned char)((sz >> 24) & 0xFF)};
	fwrite(sz_b, 1, 4, f);
	fwrite("WAVE", 1, 4, f);

	fwrite("fmt ", 1, 4, f);
	unsigned char fmt[16] = {
		16, 0, 0, 0,   /* chunk size */
		1, 0,          /* PCM */
		1, 0,          /* channels */
		(unsigned char)(sample_rate & 0xFF),
		(unsigned char)((sample_rate >> 8) & 0xFF),
		(unsigned char)((sample_rate >> 16) & 0xFF),
		(unsigned char)((sample_rate >> 24) & 0xFF),
		0, 0, 0, 0,    /* byte rate (unused by decoder) */
	};
	fwrite(fmt, 1, 12, f);
	unsigned char rest[8] = {
		(unsigned char)(sample_rate * 2 & 0xFF),
		(unsigned char)((sample_rate * 2 >> 8) & 0xFF),
		(unsigned char)((sample_rate * 2 >> 16) & 0xFF),
		(unsigned char)((sample_rate * 2 >> 24) & 0xFF),
		2, 0,          /* block align */
		16, 0,         /* bits/sample */
	};
	fwrite(rest, 1, 8, f);

	fwrite("data", 1, 4, f);
	unsigned char db_b[4] = {
		(unsigned char)(data_bytes & 0xFF),
		(unsigned char)((data_bytes >> 8) & 0xFF),
		(unsigned char)((data_bytes >> 16) & 0xFF),
		(unsigned char)((data_bytes >> 24) & 0xFF),
	};
	fwrite(db_b, 1, 4, f);
	for (size_t i = 0; i < n; i++) {
		unsigned char b[2] = {
			(unsigned char)(samples[i] & 0xFF),
			(unsigned char)((samples[i] >> 8) & 0xFF),
		};
		fwrite(b, 1, 2, f);
	}
	fclose(f);
	return 0;
}

/* ---------------------------------------------------------------------- */
/* Tests                                                                   */
/* ---------------------------------------------------------------------- */

static char *test_decode_wav_round_trips_16bit_mono(void)
{
	char path[64];
	int16_t samples[] = { 0, 16000, -16000, 32000, -32000 };
	if (make_temp_path(path, sizeof(path), "wav") != 0)
		return "mkstemp failed";
	if (write_test_wav(path, 22050u, samples, 5) != 0) {
		unlink(path);
		return "write_test_wav failed";
	}

	FILE *f = fopen(path, "rb");
	WavInfo info;
	int16_t *got;
	size_t n;
	int rc = w2t_decode_wav(f, &info, &got, &n);
	fclose(f);
	unlink(path);

	_it_should(
		"decode returns success",
		0 == rc
	);
	_it_should(
		"mono, 16-bit, correct sample rate",
		1 == info.channels && 16 == info.bits_per_sample
		&& 22050u == info.sample_rate && 5 == n
	);
	_it_should(
		"samples round-trip byte-for-byte",
		got != NULL
		&& got[0] == 0 && got[1] == 16000 && got[2] == -16000
		&& got[3] == 32000 && got[4] == -32000
	);
	free(got);
	return NULL;
}

static char *test_decode_wav_rejects_stereo(void)
{
	char path[64];
	int16_t one = 0;
	/* Manually craft a stereo header and tiny data so w2t_decode_wav
	 * must reject it with -1 (format error). */
	if (make_temp_path(path, sizeof(path), "stereo") != 0)
		return "mkstemp failed";
	FILE *f = fopen(path, "wb");
	fwrite("RIFF\x28\x00\x00\x00WAVEfmt \x10\x00\x00\x00"
	       "\x01\x00\x02\x00\x22\x56\x00\x00\x88\x58\x01\x00\x04\x00\x10\x00"
	       "data\x04\x00\x00\x00", 1, 44, f);
	fwrite(&one, 1, 2, f);
	fwrite(&one, 1, 2, f);
	fclose(f);

	f = fopen(path, "rb");
	WavInfo info;
	int16_t *got;
	size_t n;
	int rc = w2t_decode_wav(f, &info, &got, &n);
	fclose(f);
	unlink(path);
	free(got);

	_it_should(
		"stereo WAV is rejected with format error",
		-1 == rc
	);
	return NULL;
}

static char *test_detect_edges_simple_square_wave(void)
{
	/* 10 samples alternating +10000 / -10000 -- 9 edges + 1 tail
	 * segment for the final sample at its level = 10 durations total. */
	int16_t samples[10];
	for (size_t i = 0; i < 10; i++)
		samples[i] = (i & 1) ? -10000 : 10000;

	uint32_t durations[16];
	int initial = 0;
	/* 1 tick per sample for simplicity. */
	size_t n = w2t_detect_edges(samples, 10, 0.05f, (1u << 16),
				    durations, 16, &initial);

	_it_should(
		"emits 9 edge-gaps + 1 tail = 10 durations",
		10 == n
		&& 1 == initial
	);
	_it_should(
		"each duration is 1 sample",
		durations[0] == 1 && durations[1] == 1 && durations[9] == 1
	);
	return NULL;
}

static char *test_detect_edges_respects_hysteresis(void)
{
	/* Small noise around zero should not produce edges when
	 * hysteresis > noise amplitude.  With no edges at all, we still
	 * emit a single tail duration covering the whole signal. */
	int16_t samples[20];
	for (size_t i = 0; i < 20; i++)
		samples[i] = (i & 1) ? -500 : 500;   /* ~1.5% of full-scale */

	uint32_t durations[16];
	int initial = 0;
	size_t n = w2t_detect_edges(samples, 20, 0.10f, (1u << 16),
				    durations, 16, &initial);

	_it_should(
		"hysteresis suppresses edges -- one tail duration for the whole signal",
		1 == n
		&& durations[0] == 20
	);
	return NULL;
}

static char *test_detect_edges_fixed_point_scaling(void)
{
	/* 4 samples, one edge at sample 2.  2 MHz cpu_hz, 44100 Hz sample
	 * rate -> ~45.35 ticks/sample.  First 2 samples (HIGH) -> edge gap
	 * of ~90 ticks; last 2 samples (LOW) -> tail of ~90 ticks. */
	int16_t samples[] = { 10000, 10000, -10000, -10000 };
	uint32_t tps = (uint32_t)(((uint64_t)2000000u << 16) / 44100u);
	uint32_t durations[4];
	int initial = 0;
	size_t n = w2t_detect_edges(samples, 4, 0.01f, tps,
				    durations, 4, &initial);

	_it_should(
		"edge at sample 2 plus tail -> 2 durations, each ~90 CPU ticks",
		2 == n
		&& 1 == initial
		&& durations[0] > 85 && durations[0] < 95
		&& durations[1] > 85 && durations[1] < 95
	);
	return NULL;
}

static char *test_write_tape_round_trips(void)
{
	/*
	 * Serialise durations, read them back, check contents.  The TAPE
	 * header layout we verify here:
	 *
	 *   [0..3]   magic          "TAPE"
	 *   [4..5]   version        u16 LE = 1
	 *   [6]      flags          bit 0 = initial level
	 *   [7]      reserved       = 0
	 *   [8..11]  time_unit_hz   u32 LE (2_000_000 -> 0x001E8480)
	 *   [12..]   durations      u32 LE each
	 */
	uint32_t durs[] = { 100, 200, 300 };
	char path[64];
	if (make_temp_path(path, sizeof(path), "tape") != 0)
		return "mkstemp failed";
	FILE *f = fopen(path, "wb");
	int rc = w2t_write_tape(f, 2000000u, 1, durs, 3);
	fclose(f);
	_it_should(
		"write_tape returns 0",
		0 == rc
	);

	f = fopen(path, "rb");
	unsigned char hdr[12];
	uint32_t n = fread(hdr, 1, 12, f);
	_it_should(
		"header has 'TAPE' magic, version 1, flags=1, time_unit_hz=2e6",
		12 == n
		&& 0 == memcmp(hdr, "TAPE", 4)
		&& hdr[4] == 1 && hdr[5] == 0		/* version LE */
		&& hdr[6] == 0x01			/* flags: level=1 */
		&& hdr[7] == 0				/* reserved */
		&& hdr[8]  == 0x80 && hdr[9]  == 0x84	/* 2_000_000 LE */
		&& hdr[10] == 0x1E && hdr[11] == 0x00
	);
	unsigned char dur[4];
	size_t got = fread(dur, 1, 4, f);
	_it_should(
		"first duration round-trips as LE32 (100)",
		4 == got
		&& dur[0] == 100 && dur[1] == 0 && dur[2] == 0 && dur[3] == 0
	);
	fclose(f);
	unlink(path);
	return NULL;
}

static char *test_detect_edges_preserves_tail_duration(void)
{
	/* An edge at sample 3 followed by 4 more samples at the new level.
	 * 3 samples before edge + 4 samples after -> 2 durations total,
	 * preserving 7 samples of total wall-time in the output. */
	int16_t samples[] = { 10000, 10000, 10000, -10000, -10000, -10000, -10000 };
	uint32_t durations[4];
	int initial = 0;
	size_t n = w2t_detect_edges(samples, 7, 0.05f, (1u << 16),
				    durations, 4, &initial);

	_it_should(
		"2 durations: 3 samples before edge, 4 samples of tail",
		2 == n
		&& durations[0] == 3
		&& durations[1] == 4
	);
	return NULL;
}

static char *run_tests(void)
{
	_run_test(test_decode_wav_round_trips_16bit_mono);
	_run_test(test_decode_wav_rejects_stereo);
	_run_test(test_detect_edges_simple_square_wave);
	_run_test(test_detect_edges_respects_hysteresis);
	_run_test(test_detect_edges_fixed_point_scaling);
	_run_test(test_detect_edges_preserves_tail_duration);
	_run_test(test_write_tape_round_trips);
	return NULL;
}

/* SPDX-License-Identifier: MIT */

/*
 * cass2wav -- synthesize a mono 16-bit PCM WAV from an ALTAP001 cassette
 * file by playing each edge-duration as a fixed-level segment, alternating
 * levels at every edge.  Square waves are fine: KCS (and any sensible
 * cassette decoder) keys on tone frequency / transition timing, not
 * waveform shape.
 *
 * Usage:
 *   cass2wav [--rate N] [--amplitude F] -o out.wav in.cass
 *
 * Options:
 *   --rate N         Output WAV sample rate in Hz (default 22050).
 *   --amplitude F    Output amplitude as a fraction of full-scale, 0..1.
 *                    Default 0.8.
 *
 * Public API (for unit tests):
 *   int  c2w_read_altap(FILE *in, uint32_t *cpu_hz, int *initial_level,
 *                       uint32_t **durations, uint32_t *count)
 *   size_t c2w_synthesize(const uint32_t *durations, uint32_t count,
 *                         int initial_level, uint32_t cpu_hz,
 *                         uint32_t sample_rate, float amplitude,
 *                         int16_t *out, size_t cap)
 *   int  c2w_write_wav(FILE *out, uint32_t sample_rate,
 *                      const int16_t *samples, size_t n)
 */

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { CAS_MAGIC_LEN = 8 };
static const unsigned char k_magic[CAS_MAGIC_LEN] =
	{'A','L','T','A','P','0','0','1'};

/* ---------------------------------------------------------------------- */
/* ALTAP001 reader                                                         */
/* ---------------------------------------------------------------------- */

static uint32_t read_le32(const unsigned char *p)
{
	return (uint32_t)p[0]
	     | ((uint32_t)p[1] << 8)
	     | ((uint32_t)p[2] << 16)
	     | ((uint32_t)p[3] << 24);
}

/*
 * Read an ALTAP001 file.  Caller owns *durations and frees it.
 * Returns 0 on success, -1 on format error, -2 on I/O error.
 */
int c2w_read_altap(FILE *in, uint32_t *cpu_hz, int *initial_level,
		   uint32_t **durations, uint32_t *count)
{
	unsigned char hdr[24];
	*durations = NULL;
	*count = 0;

	if (fread(hdr, 1, sizeof(hdr), in) != sizeof(hdr))
		return -2;
	if (memcmp(hdr, k_magic, CAS_MAGIC_LEN) != 0)
		return -1;
	uint32_t ver = read_le32(hdr + 8);
	if (ver != 1)
		return -1;
	*cpu_hz = read_le32(hdr + 12);
	*initial_level = hdr[16] ? 1 : 0;
	uint32_t n = read_le32(hdr + 20);

	if (n == 0) {
		*count = 0;
		return 0;
	}

	uint32_t *buf = (uint32_t *)malloc((size_t)n * sizeof(uint32_t));
	if (!buf)
		return -2;
	for (uint32_t i = 0; i < n; i++) {
		unsigned char b[4];
		if (fread(b, 1, 4, in) != 4) {
			free(buf);
			return -2;
		}
		buf[i] = read_le32(b);
	}
	*durations = buf;
	*count = n;
	return 0;
}

/* ---------------------------------------------------------------------- */
/* Synthesis.  Each duration says "the line stayed at the current level   */
/* for N CPU ticks before flipping".  We emit sample_rate * ticks /       */
/* cpu_hz samples of that level, then flip.                               */
/* ---------------------------------------------------------------------- */

/*
 * Render durations into a sample buffer.  Returns the number of samples
 * written (clamped to cap).
 */
size_t c2w_synthesize(const uint32_t *durations, uint32_t count,
		      int initial_level, uint32_t cpu_hz,
		      uint32_t sample_rate, float amplitude,
		      int16_t *out, size_t cap)
{
	if (amplitude < 0.0f) amplitude = 0.0f;
	if (amplitude > 1.0f) amplitude = 1.0f;
	int16_t high = (int16_t)( 32767.0f * amplitude);
	int16_t low  = (int16_t)(-32767.0f * amplitude);
	int level = initial_level ? 1 : 0;

	/* Fixed-point accumulator: samples_per_tick_x65536 * ticks >> 16.
	 * Use a fractional accumulator so repeated small durations don't
	 * lose samples. */
	uint64_t samples_per_tick_x65536 =
		((uint64_t)sample_rate << 16) / (cpu_hz ? cpu_hz : 1u);
	uint64_t sample_frac = 0;
	size_t written = 0;

	for (uint32_t i = 0; i < count; i++) {
		uint64_t add = (uint64_t)durations[i] * samples_per_tick_x65536;
		sample_frac += add;
		uint64_t whole = sample_frac >> 16;
		sample_frac &= 0xFFFFu;

		int16_t v = level ? high : low;
		for (uint64_t k = 0; k < whole; k++) {
			if (written >= cap)
				return written;
			out[written++] = v;
		}
		level = !level;
	}
	return written;
}

/* ---------------------------------------------------------------------- */
/* WAV writer (mono 16-bit PCM)                                            */
/* ---------------------------------------------------------------------- */

static void write_le32(FILE *f, uint32_t v)
{
	unsigned char b[4] = {
		(unsigned char)(v & 0xFF),
		(unsigned char)((v >> 8) & 0xFF),
		(unsigned char)((v >> 16) & 0xFF),
		(unsigned char)((v >> 24) & 0xFF),
	};
	fwrite(b, 1, 4, f);
}

static void write_le16(FILE *f, uint16_t v)
{
	unsigned char b[2] = {
		(unsigned char)(v & 0xFF),
		(unsigned char)((v >> 8) & 0xFF),
	};
	fwrite(b, 1, 2, f);
}

int c2w_write_wav(FILE *out, uint32_t sample_rate,
		  const int16_t *samples, size_t n)
{
	uint32_t data_bytes = (uint32_t)(n * 2);
	uint32_t byte_rate = sample_rate * 2;   /* mono, 2 bytes/sample */

	if (fwrite("RIFF", 1, 4, out) != 4) return -1;
	write_le32(out, 36 + data_bytes);
	if (fwrite("WAVE", 1, 4, out) != 4) return -1;

	/* fmt chunk */
	if (fwrite("fmt ", 1, 4, out) != 4) return -1;
	write_le32(out, 16);             /* chunk size */
	write_le16(out, 1);              /* PCM */
	write_le16(out, 1);              /* channels */
	write_le32(out, sample_rate);
	write_le32(out, byte_rate);
	write_le16(out, 2);              /* block align */
	write_le16(out, 16);             /* bits/sample */

	/* data chunk */
	if (fwrite("data", 1, 4, out) != 4) return -1;
	write_le32(out, data_bytes);
	for (size_t i = 0; i < n; i++) {
		int16_t v = samples[i];
		unsigned char b[2] = {
			(unsigned char)(v & 0xFF),
			(unsigned char)((v >> 8) & 0xFF),
		};
		if (fwrite(b, 1, 2, out) != 2) return -1;
	}
	return 0;
}

/* ---------------------------------------------------------------------- */
/* CLI                                                                     */
/* ---------------------------------------------------------------------- */

#ifndef TESTS

static void usage(FILE *f, const char *prog)
{
	fprintf(f, "usage: %s [--rate N] [--amplitude F] -o out.wav in.cass\n",
		prog);
}

int main(int argc, char **argv)
{
	const char *in_path = NULL;
	const char *out_path = NULL;
	uint32_t sample_rate = 22050u;
	float amplitude = 0.8f;

	for (int i = 1; i < argc; i++) {
		const char *a = argv[i];
		if (strcmp(a, "--rate") == 0 && i + 1 < argc) {
			sample_rate = (uint32_t)strtoul(argv[++i], NULL, 10);
		} else if (strcmp(a, "--amplitude") == 0 && i + 1 < argc) {
			amplitude = (float)atof(argv[++i]);
		} else if (strcmp(a, "-o") == 0 && i + 1 < argc) {
			out_path = argv[++i];
		} else if (strcmp(a, "-h") == 0 || strcmp(a, "--help") == 0) {
			usage(stdout, argv[0]);
			return 0;
		} else if (a[0] != '-' && !in_path) {
			in_path = a;
		} else {
			fprintf(stderr, "%s: bad arg %s\n", argv[0], a);
			usage(stderr, argv[0]);
			return 1;
		}
	}
	if (!in_path || !out_path) {
		usage(stderr, argv[0]);
		return 1;
	}

	FILE *in = fopen(in_path, "rb");
	if (!in) {
		fprintf(stderr, "%s: open %s: %s\n", argv[0], in_path,
			strerror(errno));
		return 2;
	}
	uint32_t cpu_hz;
	int initial_level;
	uint32_t *durations;
	uint32_t count;
	int rc = c2w_read_altap(in, &cpu_hz, &initial_level, &durations, &count);
	fclose(in);
	if (rc != 0) {
		fprintf(stderr, "%s: %s: %s\n", argv[0], in_path,
			rc == -1 ? "not an ALTAP001 file or unsupported version"
				 : "I/O error");
		return 1;
	}

	/* Compute buffer size upper bound: sum of durations * rate / hz + margin */
	uint64_t total_ticks = 0;
	for (uint32_t i = 0; i < count; i++)
		total_ticks += durations[i];
	uint64_t max_samples =
		(total_ticks * sample_rate + cpu_hz - 1) / (cpu_hz ? cpu_hz : 1u) + 8;

	int16_t *samples = (int16_t *)malloc(max_samples * sizeof(int16_t));
	if (!samples) {
		free(durations);
		fprintf(stderr, "%s: out of memory\n", argv[0]);
		return 2;
	}
	size_t n = c2w_synthesize(durations, count, initial_level, cpu_hz,
				  sample_rate, amplitude, samples, max_samples);
	free(durations);

	FILE *out = fopen(out_path, "wb");
	if (!out) {
		free(samples);
		fprintf(stderr, "%s: open %s: %s\n", argv[0], out_path,
			strerror(errno));
		return 2;
	}
	rc = c2w_write_wav(out, sample_rate, samples, n);
	fclose(out);
	free(samples);
	if (rc != 0) {
		fprintf(stderr, "%s: write %s: %s\n", argv[0], out_path,
			strerror(errno));
		return 2;
	}

	fprintf(stderr,
		"cass2wav: %u edges @ cpu_hz=%u -> %zu samples @ %u Hz\n",
		count, cpu_hz, n, sample_rate);
	return 0;
}

#endif /* TESTS */

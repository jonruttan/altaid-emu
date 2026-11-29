/* SPDX-License-Identifier: MIT */

/*
 * wav2tape -- convert a mono WAV (8- or 16-bit PCM) to a TAPE file by
 * detecting zero-crossings in the audio and emitting one edge-duration
 * entry (in time-unit ticks) per crossing.
 *
 * Usage:
 *   wav2tape [--hz N] [--hysteresis F] -o out.tape in.wav
 *
 * Options:
 *   --hz N           Target time-unit resolution for the output TAPE
 *                    file (default 2000000, matching the altaid-8800's
 *                    2 MHz CPU clock).  Durations are converted from
 *                    audio samples to ticks using
 *                    ticks_per_sample = hz / sample_rate.
 *   --hysteresis F   Schmitt-trigger hysteresis as a fraction of full-
 *                    scale, 0.0..0.5.  Default 0.05 (5%).  Raise if the
 *                    input is noisy and producing spurious edges.
 *
 * Exit codes: 0 = success, 1 = input error, 2 = I/O error.
 *
 * Public API (for unit tests):
 *   int w2t_decode_wav(FILE *in, WavInfo *info, int16_t **samples, size_t *n)
 *   size_t w2t_detect_edges(const int16_t *samples, size_t n,
 *                           float hysteresis, uint32_t ticks_per_sample_x65536,
 *                           uint32_t *durations, size_t cap,
 *                           int *initial_level_out)
 *   int w2t_write_tape(FILE *out, uint32_t time_unit_hz, int initial_level,
 *                      const uint32_t *durations, uint32_t count)
 */

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
	uint32_t sample_rate;
	uint16_t channels;
	uint16_t bits_per_sample;
	uint32_t data_bytes;
} WavInfo;

enum {
	TAPE_MAGIC_LEN = 4,
	TAPE_VERSION   = 1,
};
static const unsigned char k_magic[TAPE_MAGIC_LEN] = {'T','A','P','E'};

/* ---------------------------------------------------------------------- */
/* WAV decoding.  Supports RIFF/WAVE with PCM fmt chunk, mono only.       */
/* ---------------------------------------------------------------------- */

static uint32_t read_le32(const unsigned char *p)
{
	return (uint32_t)p[0]
	     | ((uint32_t)p[1] << 8)
	     | ((uint32_t)p[2] << 16)
	     | ((uint32_t)p[3] << 24);
}

static uint16_t read_le16(const unsigned char *p)
{
	return (uint16_t)(p[0] | ((uint16_t)p[1] << 8));
}

/*
 * Decode a WAV file into a malloc'd int16_t sample array.  Caller owns
 * *samples.  Returns 0 on success, -1 on format error, -2 on I/O error.
 * Only supports mono 8-bit unsigned or 16-bit signed PCM.
 */
int w2t_decode_wav(FILE *in, WavInfo *info, int16_t **samples, size_t *n)
{
	unsigned char hdr[12];
	unsigned char chunk[8];
	size_t got;

	*samples = NULL;
	*n = 0;
	memset(info, 0, sizeof(*info));

	got = fread(hdr, 1, 12, in);
	if (got != 12)
		return -2;
	if (memcmp(hdr, "RIFF", 4) != 0 || memcmp(hdr + 8, "WAVE", 4) != 0)
		return -1;

	bool seen_fmt = false;

	while (fread(chunk, 1, 8, in) == 8) {
		uint32_t size = read_le32(chunk + 4);

		if (memcmp(chunk, "fmt ", 4) == 0) {
			unsigned char fmt[40];
			size_t take = size > sizeof(fmt) ? sizeof(fmt) : size;

			if (fread(fmt, 1, take, in) != take)
				return -2;
			/* Skip remainder if fmt chunk is larger than we read. */
			if (size > take) {
				if (fseek(in, size - take, SEEK_CUR) != 0)
					return -2;
			}
			if (read_le16(fmt) != 1)   /* PCM only */
				return -1;
			info->channels = read_le16(fmt + 2);
			info->sample_rate = read_le32(fmt + 4);
			info->bits_per_sample = read_le16(fmt + 14);
			if (info->channels != 1)
				return -1;
			if (info->bits_per_sample != 8 && info->bits_per_sample != 16)
				return -1;
			if (info->sample_rate == 0)
				return -1;
			seen_fmt = true;
		} else if (memcmp(chunk, "data", 4) == 0) {
			if (!seen_fmt)
				return -1;
			info->data_bytes = size;
			size_t bps = info->bits_per_sample / 8;
			size_t count = size / bps;
			int16_t *buf = (int16_t *)malloc(
				count * sizeof(int16_t));
			if (!buf)
				return -2;
			if (info->bits_per_sample == 16) {
				unsigned char *raw = (unsigned char *)malloc(size);
				if (!raw) {
					free(buf);
					return -2;
				}
				if (fread(raw, 1, size, in) != size) {
					free(raw);
					free(buf);
					return -2;
				}
				for (size_t i = 0; i < count; i++) {
					int16_t v = (int16_t)(
						raw[2*i] |
						((int16_t)raw[2*i + 1] << 8));
					buf[i] = v;
				}
				free(raw);
			} else {
				/* 8-bit unsigned, midpoint 128 */
				unsigned char *raw = (unsigned char *)malloc(size);
				if (!raw) {
					free(buf);
					return -2;
				}
				if (fread(raw, 1, size, in) != size) {
					free(raw);
					free(buf);
					return -2;
				}
				for (size_t i = 0; i < count; i++)
					buf[i] = (int16_t)(
						((int)raw[i] - 128) << 8);
				free(raw);
			}
			*samples = buf;
			*n = count;
			return 0;
		} else {
			/* Skip unknown chunk */
			if (fseek(in, (long)size, SEEK_CUR) != 0)
				return -2;
		}
	}
	return -1;   /* no data chunk found */
}

/* ---------------------------------------------------------------------- */
/* Edge detection.  Schmitt-trigger style with hysteresis to suppress     */
/* spurious transitions near the zero line.                                */
/* ---------------------------------------------------------------------- */

/*
 * Walk samples and emit one duration per level segment.  The first entry
 * is the time the line stays at `initial_level` before the first edge;
 * each subsequent entry is the gap between successive edges; and the
 * LAST entry is the tail -- time at the final level from the last edge
 * to the end of the WAV.  This keeps a round-trip tape2wav | wav2tape
 * lossless in duration count and in total wall-time.
 *
 * Returns the number of durations written.
 *
 * ticks_per_sample_x65536 is the 16.16 fixed-point ratio
 * time_unit_hz / sample_rate.  Durations are clamped to UINT32_MAX.
 *
 * initial_level_out receives the line's starting level (0 or 1) as
 * classified at sample 0.
 */
size_t w2t_detect_edges(const int16_t *samples, size_t n,
			float hysteresis,
			uint32_t ticks_per_sample_x65536,
			uint32_t *durations, size_t cap,
			int *initial_level_out)
{
	if (n == 0 || cap == 0)
		return 0;

	/* Schmitt-trigger thresholds around zero. */
	if (hysteresis < 0.0f) hysteresis = 0.0f;
	if (hysteresis > 0.5f) hysteresis = 0.5f;
	int16_t hi = (int16_t)( 32767.0f * hysteresis);
	int16_t lo = (int16_t)(-32767.0f * hysteresis);

	/* Classify initial level by sign of the first sample. */
	int level = samples[0] >= 0 ? 1 : 0;
	if (initial_level_out) *initial_level_out = level;

	size_t last_edge = 0;
	size_t out_count = 0;

	for (size_t i = 1; i < n; i++) {
		int16_t s = samples[i];
		int new_level = level;
		if (level == 0 && s >= hi)
			new_level = 1;
		else if (level == 1 && s <= lo)
			new_level = 0;
		if (new_level != level) {
			uint64_t dur_samples = (uint64_t)(i - last_edge);
			uint64_t dur_ticks =
				(dur_samples * ticks_per_sample_x65536) >> 16;
			if (dur_ticks > 0xFFFFFFFFu)
				dur_ticks = 0xFFFFFFFFu;
			if (dur_ticks == 0)
				dur_ticks = 1;   /* never record zero */
			if (out_count >= cap)
				return out_count;
			durations[out_count++] = (uint32_t)dur_ticks;
			last_edge = i;
			level = new_level;
		}
	}

	/* Tail: time at the final level from the last edge to EOF.
	 * Preserves lossless round-trip through tape2wav | wav2tape. */
	if (n > last_edge && out_count < cap) {
		uint64_t dur_samples = (uint64_t)(n - last_edge);
		uint64_t dur_ticks =
			(dur_samples * ticks_per_sample_x65536) >> 16;
		if (dur_ticks > 0xFFFFFFFFu)
			dur_ticks = 0xFFFFFFFFu;
		if (dur_ticks > 0)
			durations[out_count++] = (uint32_t)dur_ticks;
	}
	return out_count;
}

/* ---------------------------------------------------------------------- */
/* TAPE writer                                                             */
/* ---------------------------------------------------------------------- */

static void write_le16(FILE *f, uint16_t v)
{
	unsigned char b[2] = {
		(unsigned char)(v & 0xFF),
		(unsigned char)((v >> 8) & 0xFF),
	};
	fwrite(b, 1, 2, f);
}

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

int w2t_write_tape(FILE *out, uint32_t time_unit_hz, int initial_level,
		   const uint32_t *durations, uint32_t count)
{
	/* 12-byte TAPE header: magic(4) + version(2) + flags(1) + reserved(1)
	 * + time_unit_hz(4).  Count is implicit from the duration stream. */
	if (fwrite(k_magic, 1, TAPE_MAGIC_LEN, out) != TAPE_MAGIC_LEN)
		return -1;
	write_le16(out, TAPE_VERSION);
	if (fputc(initial_level ? 0x01 : 0x00, out) == EOF) return -1;
	if (fputc(0, out) == EOF) return -1;	/* reserved */
	write_le32(out, time_unit_hz);

	for (uint32_t i = 0; i < count; i++)
		write_le32(out, durations[i]);
	return 0;
}

/* ---------------------------------------------------------------------- */
/* CLI                                                                     */
/* ---------------------------------------------------------------------- */

#ifndef TESTS

static void usage(FILE *f, const char *prog)
{
	fprintf(f,
		"usage: %s [--hz N] [--hysteresis F] -o out.tape in.wav\n",
		prog);
}

int main(int argc, char **argv)
{
	const char *in_path = NULL;
	const char *out_path = NULL;
	uint32_t time_unit_hz = 2000000u;
	float hysteresis = 0.05f;

	for (int i = 1; i < argc; i++) {
		const char *a = argv[i];
		if (strcmp(a, "--hz") == 0 && i + 1 < argc) {
			time_unit_hz = (uint32_t)strtoul(argv[++i], NULL, 10);
		} else if (strcmp(a, "--hysteresis") == 0 && i + 1 < argc) {
			hysteresis = (float)atof(argv[++i]);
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
	WavInfo info;
	int16_t *samples;
	size_t n;
	int rc = w2t_decode_wav(in, &info, &samples, &n);
	fclose(in);
	if (rc != 0) {
		fprintf(stderr, "%s: %s: %s\n", argv[0], in_path,
			rc == -1 ? "unsupported WAV format (need mono PCM 8/16-bit)"
				 : "I/O error");
		return 1;
	}

	uint32_t tps_x65536 = (uint32_t)(((uint64_t)time_unit_hz << 16) /
					 info.sample_rate);
	uint32_t *durations = (uint32_t *)malloc(n * sizeof(uint32_t));
	if (!durations) {
		free(samples);
		fprintf(stderr, "%s: out of memory\n", argv[0]);
		return 2;
	}
	int initial_level = 1;
	size_t edges = w2t_detect_edges(samples, n, hysteresis, tps_x65536,
					durations, n, &initial_level);
	free(samples);

	FILE *out = fopen(out_path, "wb");
	if (!out) {
		free(durations);
		fprintf(stderr, "%s: open %s: %s\n", argv[0], out_path,
			strerror(errno));
		return 2;
	}
	rc = w2t_write_tape(out, time_unit_hz, initial_level, durations,
			    (uint32_t)edges);
	fclose(out);
	free(durations);
	if (rc != 0) {
		fprintf(stderr, "%s: write %s: %s\n", argv[0], out_path,
			strerror(errno));
		return 2;
	}

	fprintf(stderr,
		"wav2tape: %zu samples @ %u Hz -> %zu edges, time_unit_hz=%u\n",
		n, info.sample_rate, edges, time_unit_hz);
	return 0;
}

#endif /* TESTS */

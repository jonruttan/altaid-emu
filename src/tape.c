/* SPDX-License-Identifier: MIT */

#include "tape.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/*
 * On-disk format: "TAPE" tape file, version 1.
 *
 *   Offset  Size  Field
 *     0     4     magic          "TAPE"
 *     4     2     version        u16 LE = 1
 *     6     1     flags          bit 0 = initial level (0=low, 1=high)
 *     7     1     reserved       = 0
 *     8     4     time_unit_hz   u32 LE, tick resolution (Hz)
 *    12+    4*N   durations      u32 LE, each in time_unit_hz ticks
 *
 * The duration count is implicit: N = (file_size - 12) / 4.  The line
 * starts at the level named in `flags` bit 0; after each duration
 * elapses, it toggles.  EOF ends the stream -- no terminator.
 */

enum {
	TAPE_MAGIC_LEN = 4,
	TAPE_HDR_SIZE  = 12,
	TAPE_VERSION   = 1,
};

static const unsigned char k_magic[TAPE_MAGIC_LEN] = {'T','A','P','E'};

static void vec_reserve(Tape *c, size_t want)
{
	if (want <= c->dur_cap) return;
	size_t nc = c->dur_cap ? c->dur_cap : 1024;
	while (nc < want) nc *= 2;
	uint32_t *np = (uint32_t *)realloc(c->durations, nc * sizeof(uint32_t));
	if (!np) return;
	c->durations = np;
	c->dur_cap = nc;
}

static void vec_push(Tape *c, uint32_t v)
{
	vec_reserve(c, c->dur_count + 1);
	if (c->dur_count < c->dur_cap) {
		c->durations[c->dur_count++] = v;
	}
}

void tape_init(Tape *c, uint32_t cpu_hz)
{
	memset(c, 0, sizeof(*c));
	c->cpu_hz = cpu_hz;
	c->idle_level = true; /* idle high is a sane default for the MIO comparator */
	c->in_level = c->idle_level;
}

void tape_free(Tape *c)
{
	tape_stop(c);
	if (c->durations) {
		free(c->durations);
		c->durations = NULL;
	}
	c->dur_count = 0;
	c->dur_cap = 0;
}

static void tape_clear(Tape *c)
{
	c->dur_count = 0;
	c->play_index = 0;
	c->play_next_edge_tick = 0;
	c->play_level = c->idle_level;
	c->in_level = c->idle_level;
}

/*
 * Little-endian pack/unpack for the on-disk u16 / u32 fields.  We do it
 * by hand instead of relying on host byte order so the file format is
 * portable across big- and little-endian machines.
 */

static void write_le16(unsigned char *p, uint16_t v)
{
	p[0] = (unsigned char)(v & 0xFF);
	p[1] = (unsigned char)((v >> 8) & 0xFF);
}

static void write_le32(unsigned char *p, uint32_t v)
{
	p[0] = (unsigned char)(v & 0xFF);
	p[1] = (unsigned char)((v >> 8) & 0xFF);
	p[2] = (unsigned char)((v >> 16) & 0xFF);
	p[3] = (unsigned char)((v >> 24) & 0xFF);
}

static uint16_t read_le16(const unsigned char *p)
{
	return (uint16_t)(p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t read_le32(const unsigned char *p)
{
	return (uint32_t)p[0]
	     | ((uint32_t)p[1] << 8)
	     | ((uint32_t)p[2] << 16)
	     | ((uint32_t)p[3] << 24);
}

bool tape_open(Tape *c, const char *path)
{
	if (!path || !path[0]) return false;
	strncpy(c->path, path, sizeof(c->path)-1);
	c->path[sizeof(c->path)-1] = '\0';

	/* If the file doesn't exist, attach empty (ready for recording). */
	FILE *f = fopen(path, "rb");
	if (!f) {
		tape_clear(c);
		c->attached = true;
		return true;
	}

	/* Seek to end to learn file size; the duration count is implicit. */
	if (fseek(f, 0, SEEK_END) != 0) {
		fclose(f);
		tape_clear(c);
		c->attached = true;
		return true;
	}
	long end = ftell(f);
	rewind(f);

	unsigned char hdr[TAPE_HDR_SIZE];
	if (end < (long)TAPE_HDR_SIZE
		|| fread(hdr, 1, TAPE_HDR_SIZE, f) != TAPE_HDR_SIZE
		|| memcmp(hdr, k_magic, TAPE_MAGIC_LEN) != 0
		|| read_le16(hdr + 4) != TAPE_VERSION) {
		fclose(f);
		tape_clear(c);
		c->attached = true;
		return true;
	}

	uint8_t flags = hdr[6];
	uint32_t time_unit_hz = read_le32(hdr + 8);
	uint32_t count = (uint32_t)((end - TAPE_HDR_SIZE) / sizeof(uint32_t));

	tape_clear(c);
	c->cpu_hz = time_unit_hz ? time_unit_hz : c->cpu_hz;
	c->idle_level = (flags & 0x01) != 0;
	c->play_level = c->idle_level;
	c->in_level = c->idle_level;

	vec_reserve(c, count);
	c->dur_count = 0;
	for (uint32_t i = 0; i < count; i++) {
		unsigned char bytes[4];
		if (fread(bytes, 1, 4, f) != 4) break;
		vec_push(c, read_le32(bytes));
	}
	fclose(f);

	c->attached = true;
	return true;
}

bool tape_save(Tape *c)
{
	if (!c->attached || !c->path[0]) return false;
	FILE *f = fopen(c->path, "wb");
	if (!f) return false;

	unsigned char hdr[TAPE_HDR_SIZE] = {0};
	memcpy(hdr, k_magic, TAPE_MAGIC_LEN);
	write_le16(hdr + 4, TAPE_VERSION);
	hdr[6] = (unsigned char)(c->idle_level ? 0x01 : 0x00);
	hdr[7] = 0;
	write_le32(hdr + 8, c->cpu_hz);

	if (fwrite(hdr, 1, TAPE_HDR_SIZE, f) != TAPE_HDR_SIZE) {
		fclose(f);
		return false;
	}
	for (size_t i = 0; i < c->dur_count; i++) {
		unsigned char bytes[4];
		write_le32(bytes, c->durations[i]);
		if (fwrite(bytes, 1, 4, f) != 4) {
			fclose(f);
			return false;
		}
	}
	fclose(f);
	return true;
}

void tape_stop(Tape *c)
{
	enum tape_transport prev = c->state;

	c->state = TAPE_TRANSPORT_STOPPED;
	if (prev == TAPE_TRANSPORT_RECORDING)
		(void)tape_save(c);
	c->in_level = c->idle_level;
}

void tape_rewind(Tape *c)
{
	c->play_index = 0;
	c->play_level = c->idle_level;
	c->in_level = c->idle_level;
	c->play_next_edge_tick = 0;
}

void tape_ff(Tape *c, uint32_t seconds, uint64_t now_tick)
{
	if (c->state != TAPE_TRANSPORT_PLAYING || c->dur_count == 0) return;
	uint64_t skip = (uint64_t)c->cpu_hz * (uint64_t)seconds;
	uint64_t target = now_tick + skip;

	/* Fast-forward by simulating edges until we pass target. */
	uint64_t t = now_tick;
	while (c->play_index < c->dur_count) {
		uint64_t dt = c->durations[c->play_index];
		if (t + dt >= target) break;
		t += dt;
		c->play_index++;
		c->play_level = !c->play_level;
	}

	c->play_next_edge_tick = t + (c->play_index < c->dur_count ? c->durations[c->play_index] : 0);
	c->in_level = c->play_level;
}

void tape_start_play(Tape *c, uint64_t now_tick)
{
	if (!c->attached) return;
	c->state = TAPE_TRANSPORT_PLAYING;
	c->play_level = c->idle_level;
	c->in_level = c->play_level;
	c->play_index = 0;
	c->play_next_edge_tick = now_tick + (c->dur_count ? c->durations[0] : 0);
}

void tape_start_record(Tape *c, uint64_t now_tick)
{
	if (!c->attached) return;
	tape_clear(c);
	c->state = TAPE_TRANSPORT_RECORDING;
	c->rec_last_edge_tick = now_tick;
	c->rec_last_level = false;
	c->idle_level = true;
	c->in_level = c->idle_level;
}

void tape_on_out_change(Tape *c, uint64_t tick, bool new_level)
{
	if (c->state != TAPE_TRANSPORT_RECORDING) return;
	uint64_t dt64 = tick - c->rec_last_edge_tick;
	uint32_t dt = (dt64 > 0xFFFFFFFFull) ? 0xFFFFFFFFu : (uint32_t)dt64;
	vec_push(c, dt);
	c->rec_last_edge_tick = tick;
	c->rec_last_level = new_level;
}

bool tape_in_level_at(Tape *c, uint64_t tick)
{
	if (c->state != TAPE_TRANSPORT_PLAYING || c->dur_count == 0) {
		c->in_level = c->idle_level;
		return c->in_level;
	}

	/* Advance edges that have occurred. */
	while (c->play_index < c->dur_count && tick >= c->play_next_edge_tick) {
		c->play_level = !c->play_level;
		c->play_index++;
		if (c->play_index < c->dur_count) {
			c->play_next_edge_tick += c->durations[c->play_index];
		}
	}

	c->in_level = c->play_level;
	return c->in_level;
}

const char *tape_status(const Tape *c)
{
	if (!c->attached) return "tape: (none)";
	switch (c->state) {
	case TAPE_TRANSPORT_RECORDING: return "tape: REC";
	case TAPE_TRANSPORT_PLAYING:   return "tape: PLAY";
	case TAPE_TRANSPORT_STOPPED:
	default:                 return "tape: STOP";
	}
}

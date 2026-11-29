/* SPDX-License-Identifier: MIT */

#ifndef ALTAID_EMU_TAPE_H
#define ALTAID_EMU_TAPE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
* Minimal digital-tape model.
*
* Hardware view (ALTAID05):
*  - ROM drives tape output by writing bit0 to OUT 0x44 (tape output latch).
*  - ROM samples tape input on IN 0x40 bit6 (INPUT_PORT).
*
* Emulator strategy:
*  - Record/play back edge timings (durations between level changes)
*    measured in CPU ticks.
*  - This avoids assuming a fixed bit rate or encoding; any ROM/software
*    that produces/consumes a digital waveform on those lines should work.
*/

/*
 * Transport state. Playback and recording are mutually exclusive, so they
 * live in a single enum rather than two bools. "attached" is a separate
 * dimension (you can be attached but stopped).
 */
enum tape_transport {
	TAPE_TRANSPORT_STOPPED = 0,
	TAPE_TRANSPORT_PLAYING = 1,
	TAPE_TRANSPORT_RECORDING = 2,
};

typedef struct {
	bool		attached;
	char		path[512];

	uint32_t	cpu_hz;

	/* idle/"no tape" level */
	bool		idle_level;
	bool		in_level; /* current level presented to the machine */

	/* transport state */
	enum tape_transport	state;

	/* playback */
	bool		play_level;
	size_t		play_index; /* next duration index */
	uint64_t	play_next_edge_tick;

	/* recording */
	uint64_t	rec_last_edge_tick;
	bool		rec_last_level;

	/* pulse durations (CPU ticks between edges) */
	uint32_t	*durations;
	size_t		dur_count;
	size_t		dur_cap;
} Tape;

void tape_init(Tape *c, uint32_t cpu_hz);
void tape_free(Tape *c);

/* Attach a tape image (loads if it exists; otherwise attaches empty). */
bool tape_open(Tape *c, const char *path);

/* Persist current tape contents to the attached file. */
bool tape_save(Tape *c);

/* Transport */
void tape_stop(Tape *c);
void tape_rewind(Tape *c);
void tape_ff(Tape *c, uint32_t seconds, uint64_t now_tick);
void tape_start_play(Tape *c, uint64_t now_tick);
void tape_start_record(Tape *c, uint64_t now_tick);

/* Called when OUT 0x44 changes while recording. */
void tape_on_out_change(Tape *c, uint64_t tick, bool new_level);

/* Sample tape input level at a given tick (returns idle when stopped). */
bool tape_in_level_at(Tape *c, uint64_t tick);

const char *tape_status(const Tape *c);

#endif /* ALTAID_EMU_TAPE_H */

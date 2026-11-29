// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Fox hunting (docs/spec/fox-hunt.md): the received signal strength as a level, a peak and a history for the screen,
// and a tone whose pitch and rate follow the level, as a metal detector's do.
//
// The radio task feeds every poll's reading (fox_poll) and plays the tone it asks for; the UI turns the hunt on and
// off, the tone, clears the peak, and reads a copy (fox_get). The level arithmetic (fox_t) has no RTOS or board calls,
// for the host tests.
#ifndef RFOUNDRY_FOX_H
#define RFOUNDRY_FOX_H

#include <stdint.h>
#include <stdbool.h>

#define FOX_HIST		120	// history points, oldest first: 30 s
#define FOX_BUCKET_MS		250	// one history point: the strongest smoothed level in this long
#define FOX_SPAN_MIN_DB		20	// the scale is at least this wide
#define FOX_PAD_DB		3	// above and below the history's strongest and weakest
#define FOX_DBM_MIN		(-140)
#define FOX_DBM_MAX		(-20)
#define FOX_TONE_LO_HZ		300u	// the bottom of the scale
#define FOX_TONE_HI_HZ		2000u	// the top
#define FOX_TONE_MS		40u	// each tick
#define FOX_GAP_SLOW_MS		400u	// between ticks at the bottom
#define FOX_GAP_FAST_MS		80u	// at the top

typedef struct {
	int32_t level_q4;		// the smoothed level, dBm x 16
	bool have;			// a reading came since the reset
	int16_t bucket;			// the strongest level in the point being built (dBm)
	uint32_t bucket_ms;		// when it began
	bool bucket_have;
	int16_t hist[FOX_HIST];		// ring, dBm
	uint8_t head, n;
	int16_t peak;			// the strongest smoothed level since the reset (dBm)
	uint32_t tick_ms;		// the last tick
	bool tick_have;
} fox_t;

// What the screen draws
typedef struct {
	bool on;			// the hunt runs (its screen is open)
	bool tone;			// the tone sounds
	bool have;			// a reading came
	int16_t level;			// dBm, smoothed
	int16_t peak;			// dBm
	int16_t lo, hi;			// the scale (dBm)
	uint8_t n;			// history points
	int16_t hist[FOX_HIST];		// oldest first
} fox_view_t;

// --- The arithmetic ---
void fox_reset(fox_t *f);
// One reading (dBm) at now_ms
void fox_sample(fox_t *f, int16_t dbm, uint32_t now_ms);
int16_t fox_level(const fox_t *f);
// The scale: the history's weakest and strongest with FOX_PAD_DB on each side, at least FOX_SPAN_MIN_DB wide, in the
// receiver's range
void fox_scale(const fox_t *f, int16_t *lo, int16_t *hi);
// Where level sits on the scale, 0..256
uint16_t fox_pos(int16_t level, int16_t lo, int16_t hi);
// The tone for a position: its pitch, and the gap from one tick's start to the next
uint16_t fox_tone_hz(uint16_t pos);
uint16_t fox_tone_gap_ms(uint16_t pos);
// A tick is due at now_ms: true once a gap has passed since the last (hz and ms of the tick)
bool fox_tick(fox_t *f, uint32_t now_ms, uint16_t *hz, uint16_t *ms);
// The history oldest first into out; count returned
uint8_t fox_history(const fox_t *f, int16_t *out);

// --- UI task ---
void fox_enable(bool on);
void fox_set_tone(bool on);
void fox_clear(void);		// the peak and the history start again
void fox_get(fox_view_t *v);

// --- Radio task ---
// Every poll: the reading (rx: the receiver is on the frequency; false while transmitting). True when a tick is due:
// play hz for ms
bool fox_poll(int16_t dbm, bool rx, uint32_t now_ms, uint16_t *hz, uint16_t *ms);
bool fox_active(void);

// Locks, the firmware's (fox_rtos.c) or a test's
void fox_lock(void);
void fox_unlock(void);

#endif

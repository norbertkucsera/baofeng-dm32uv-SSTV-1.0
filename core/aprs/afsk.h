// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Bell 202 AFSK, 1200 baud, mark 1200 Hz / space 2200 Hz (docs/spec/aprs.md 4), on PCM samples:
//   - the modulator turns a tone sequence (hdlc.h) into phase continuous audio at any sample rate; boards that send
//     PCM to their modulator use it, and the host tests use it to make test signals and WAV files
//   - the demodulator takes received FM audio (a board's hal_afsk_t rx samples, 8 kHz or more) and decides mark or
//     space per bit: two sliding one-bit correlators (quadrature, so the phase doesn't matter) whose magnitudes are
//     each normalized by their own slowly decaying peak (this undoes the tilt pre-emphasis / de-emphasis mismatch
//     puts between the tones), the difference sampled by a digital PLL that locks to the data transitions. Two such
//     paths run side by side, one on the audio as received and one after a high pass that removes audio under the
//     tones; a frame either finds is delivered once
// Integer only (radios without an FPU run it at 8 kHz: the CK803S of the HR_C7000). No RTOS, no board.
#ifndef RFOUNDRY_AFSK_H
#define RFOUNDRY_AFSK_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "aprs/hdlc.h"

#define AFSK_BAUD		1200u
#define AFSK_MARK_HZ		1200u
#define AFSK_SPACE_HZ		2200u
#define AFSK_WIN_MAX		48u	// correlator length limit: one bit at up to 57.6 kHz

typedef struct {
	uint32_t rate;
	uint32_t phase;		// oscillator phase, 2^32 = one turn
	uint32_t sample;	// samples produced
	uint32_t bit;		// tone bits done
} afsk_mod_t;

void afsk_mod_init(afsk_mod_t *m, uint32_t rate);
// Audio for bits [m->bit, nbits) of tones, up to max samples at amplitude amp. Returns the samples written; call
// again until it returns 0
size_t afsk_mod(afsk_mod_t *m, const uint8_t *tones, uint32_t nbits, int16_t amp, int16_t *out, size_t max);
// The same with each tone at its own amplitude (a transmitter whose path tilts the tones: the twist corrected here)
size_t afsk_mod_twist(afsk_mod_t *m, const uint8_t *tones, uint32_t nbits, int16_t amp_mark, int16_t amp_space,
		      int16_t *out, size_t max);

// A frame the demodulator found (FCS good): bytes without the FCS
typedef void (*afsk_frame_fn)(const uint8_t *frame, size_t n, void *ctx);

// The decision paths, each with its own correlators, clock and HDLC decoder; a frame any of them finds is taken once.
// Path i reads the high passed audio when bit i of AFSK_PATH_HP is set, else the audio as received, and uses decision
// feedback when bit i of AFSK_PATH_DFE is set. Feedback rescues a radio's smeared lone bits but costs noisy and
// emphasized audio about as much as it gains, so the received audio runs both with and without it (aprs.md 5)
#ifndef AFSK_PATHS
#define AFSK_PATHS		3	// as received with feedback, high passed, as received without
#endif
#ifndef AFSK_PATH_HP
#define AFSK_PATH_HP		0x2u
#endif
#ifndef AFSK_PATH_DFE
#define AFSK_PATH_DFE		0x1u
#endif

// A frame's tone decisions kept for a repair when its FCS fails: the tone before it, the frame and the closing flag,
// up to AFSK_FIX_BITS (a Locator or position packet, not every frame AX.25 allows), and its least sure decisions
#ifndef AFSK_FIX_BITS
#define AFSK_FIX_BITS		1280u
#endif
#ifndef AFSK_FIX_WEAK
#define AFSK_FIX_WEAK		8u
#endif

// One decision path: its correlators, clock and HDLC decoder
typedef struct {
	int32_t ring[4][AFSK_WIN_MAX];	// x cos / x sin for mark, then space
	int32_t sum[4];
	uint32_t peak_mark, peak_space;
	int32_t pll;
	int32_t pll_adj;		// the clock's frequency correction: the sender's bit rate against our sample clock
	bool last_mark;
	bool last_bit;			// the previous bit's tone (decision feedback)
	uint8_t log[AFSK_FIX_BITS / 8u];	// tone decisions since the last flag, index 0 its last tone
	uint16_t nlog;			// decisions kept; past AFSK_FIX_BITS the frame isn't repaired
	uint16_t weak_at[AFSK_FIX_WEAK];	// the least sure decisions' places and margins (of the full swing, Q8)
	uint16_t weak_q8[AFSK_FIX_WEAK];
	uint32_t flags_seen, fcs_seen;	// the HDLC decoder's counters at the last bit
	hdlc_dec_t hdlc;
} afsk_path_t;

typedef struct {
	uint32_t rate;
	uint16_t win;			// correlator length (one bit)
	uint16_t pos;
	uint32_t ph_mark, ph_space, inc_mark, inc_space;
	uint8_t decay_shift;
	int32_t pll_step;
	int32_t hp_a;			// the high pass stages: y = a (y + x - x[-1]), a in Q15
	int32_t hp_x[2], hp_y[2];	// their state (the high passed paths share it)
	afsk_path_t path[AFSK_PATHS];
	uint8_t last_fcs[2];		// the last frame delivered, so the other path's copy of it is dropped
	size_t last_len;
	uint32_t last_at;		// sample count when it was delivered
	afsk_frame_fn fn;
	void *ctx;
	uint32_t samples, bits;		// counters: bits are the received path's
	uint32_t frames, dups;		// frames delivered, and copies dropped
	uint32_t repaired;		// frames delivered after one or two of their tone decisions were turned over
} afsk_demod_t;

// Each path's bit decision (the tone at mid bit) and its HDLC decoder after it. Weak and empty here: the debug link
// keeps one second of decisions after a preamble, so a field test can compare them with what was sent
void afsk_bit_tap(uint8_t path, bool mark, const hdlc_dec_t *h);

// False when the rate can't be handled (below 7200 Hz or a correlator over AFSK_WIN_MAX)
bool afsk_demod_init(afsk_demod_t *d, uint32_t rate, afsk_frame_fn fn, void *ctx);
void afsk_demod(afsk_demod_t *d, const int16_t *s, size_t n);
// The HDLC decoders' frames with a bad FCS and aborts, summed over the paths
uint32_t afsk_demod_fcs_errors(const afsk_demod_t *d);
uint32_t afsk_demod_aborts(const afsk_demod_t *d);

#endif

// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The FM parrot (docs/spec/parrot.md): while it is on, what the radio receives on its FM channel is recorded (the
// squelch open, its tone included) and sent back on the same channel once the other station has stopped. A simplex
// repeater for a station out of the other's reach, or a way to hear one's own signal.
//
// Tasks: the UI turns it on and off, asks for the last recording again, and reads the status; the radio task runs it
// every poll (parrot_poll) and sends through the radio core's audio job (radio_sm.c); the board's timer interrupt pulls
// the replay's PCM. The audio is IMA ADPCM in the flash's recording area (hal_flash_map_t recording_*); the working
// memory is the DMR vocoder's (hal_vocoder_t.lend), as SSTV's: the parrot runs on FM only.
#ifndef RFOUNDRY_PARROT_H
#define RFOUNDRY_PARROT_H

#include <stdint.h>
#include <stdbool.h>

#define PARROT_HANG_MS		1000u	// the squelch closed this long: the other station has stopped
#define PARROT_MIN_MS		700u	// shorter recordings (a squelch tail, a kerchunk) aren't sent back
#define PARROT_RATE_HZ		8000u
#define PARROT_BYTES_PER_S	(PARROT_RATE_HZ / 2u)	// 4 bits a sample

typedef enum {
	PARROT_OFF,
	PARROT_PAUSED,		// on, but it can't listen now (err says why)
	PARROT_LISTEN,		// waiting for a station
	PARROT_RECORD,		// a station is heard and recorded
	PARROT_HANG,		// the station stopped: waiting PARROT_HANG_MS
	PARROT_REPLAY,		// the recording is going out (or waits for the channel)
} parrot_state_t;

typedef enum {
	PARROT_ERR_NONE,
	PARROT_ERR_NOT_FM,	// the channel isn't FM
	PARROT_ERR_APRS,	// APRS receive has the audio path on this frequency
	PARROT_ERR_SSTV,	// SSTV has the audio path
	PARROT_ERR_NO_MEMORY,	// the vocoder lent nothing (DMR voice running)
	PARROT_ERR_NO_AUDIO,	// the board has no receive audio or refused it
	PARROT_ERR_NO_ROOM,	// the board has no recording area
	PARROT_ERR_FLASH,	// a recording couldn't be written
	PARROT_ERR_TX,		// the transmitter couldn't be keyed or fed
	PARROT_ERR_BUSY,	// the channel stayed busy: the replay was dropped
} parrot_err_t;

typedef struct {
	bool on;
	parrot_state_t state;
	parrot_err_t err;
	uint32_t rec_ms;	// RECORD / HANG: the recording so far; else the last one's length (0: none)
	uint32_t max_ms;	// the longest recording: the area, or the channel's time-out less a second
	uint16_t replay_pct;	// REPLAY: how far
	uint32_t replays;	// recordings sent back since boot
	bool have;		// a recording can be sent again
} parrot_status_t;

// --- UI task ---
void parrot_enable(bool on);
// Send the last recording again (while listening); false: none, or not now
bool parrot_replay(void);
void parrot_get_status(parrot_status_t *st);

// --- Radio task ---
typedef struct {
	bool fm;		// the channel is FM and the radio idles or receives on it
	bool rx_open;		// the squelch is open (its tone included)
	bool tx;		// the radio transmits (anything)
	bool aprs_rx;		// APRS receive has the audio path on this frequency
	bool sstv;		// SSTV wants the audio path (its screen is open, or a picture goes out)
	uint16_t tot_s;		// the channel's time-out (0 none)
} parrot_radio_t;
void parrot_poll(const parrot_radio_t *r, uint32_t now_ms);
bool parrot_rx_active(void);
void parrot_release(void);	// drop the receive path and its memory now (the radio core is leaving FM)
bool parrot_on(void);

// The replay, driven by the radio core's audio job
bool parrot_tx_pending(void);
bool parrot_tx_check(uint16_t tot_s);
bool parrot_tx_begin(int16_t amp);
void parrot_tx_fill(void);
void parrot_tx_pull(int16_t *pcm, uint16_t n);
bool parrot_tx_done(void);
void parrot_tx_end(parrot_err_t err);
uint32_t parrot_tx_limit_ms(void);

// Locks, the firmware's (parrot_rtos.c) or a test's
void parrot_lock(void);
void parrot_unlock(void);

#endif

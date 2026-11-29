// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// SSTV on the radio (docs/spec/sstv.md 5): the decoder on received FM audio while the SSTV screen listens, the
// encoder into the FM modulator for a send, and the picture slots in the data flash.
//
// Tasks: the UI asks (listen, send, mode) and reads (status, rows to draw, stored rows); the radio task runs the
// receive service every poll and the send through the radio core (radio_sm.c), which keys the transmitter; the
// board's timer interrupt pulls the send's PCM. The decoder and the encoder take the DMR vocoder's working memory
// (hal_vocoder_t.lend): SSTV runs on FM only, where no DMR voice needs it.
#ifndef RFOUNDRY_SSTV_SVC_H
#define RFOUNDRY_SSTV_SVC_H

#include <stdint.h>
#include <stdbool.h>
#include "sstv/sstv.h"

#define SSTV_SLOTS		3u	// picture slots: two take received pictures in turn, the third a loaded one
#define SSTV_SLOT_LOADED	2u
#define SSTV_ROW_BYTES		(SSTV_WIDTH_MAX * 2u)	// a stored row: RGB565, little endian
#define SSTV_SLOT_BYTES		(SSTV_ROW_BYTES * SSTV_HEIGHT_MAX)	// 160 KB

typedef enum {
	SSTV_OFF,		// not listening, not sending
	SSTV_LISTEN,		// the decoder runs, no picture yet
	SSTV_RECEIVING,		// a picture is coming in
	SSTV_SENDING,		// a send is waiting for the transmitter or on air
} sstv_state_t;

// Why the last start or send failed (the UI shows it until the next try)
typedef enum {
	SSTV_ERR_NONE,
	SSTV_ERR_NO_MEMORY,	// the vocoder lent nothing (DMR voice running) and the build has no memory of its own
	SSTV_ERR_NO_AUDIO,	// the board refused its receive path, or has none
	SSTV_ERR_NOT_FM,	// the channel isn't FM
	SSTV_ERR_APRS,		// APRS receive has the audio path (on its frequency)
	SSTV_ERR_NO_PICTURE,	// the slot to send is empty
	SSTV_ERR_TOO_LONG,	// the mode outlasts the channel's time-out
	SSTV_ERR_TX,		// the transmitter couldn't be keyed or fed
	SSTV_ERR_BUSY,		// the channel stayed busy
} sstv_err_t;

typedef struct {
	bool valid;		// holds a picture
	uint8_t mode;		// sstv_mode_id_t it came in (or was loaded for)
	uint16_t rows;		// rows stored
	uint32_t seq;		// higher is newer
} sstv_slot_info_t;

typedef struct {
	sstv_state_t state;
	sstv_err_t err;
	uint8_t rx_mode;		// RECEIVING: the mode coming in
	uint16_t rx_rows;		// RECEIVING: rows so far
	uint8_t rx_slot;		// RECEIVING: where it goes
	bool rx_saving;			// RECEIVING: its slot was ready, the rows go to flash
	uint8_t tx_mode;		// the send mode setting
	uint8_t tx_slot;		// SENDING: the picture
	uint16_t tx_line, tx_lines;	// SENDING: progress
	bool tx_on_air;
	uint32_t pictures;		// received since boot
	uint32_t rows_dropped;		// decoded rows the screen didn't take in time
	sstv_slot_info_t slot[SSTV_SLOTS];
} sstv_status_t;

// --- UI task ---
void sstv_listen(bool on);
// Send the picture in slot with the mode setting, on the current channel. False when it can't start (status.err)
bool sstv_send(uint8_t slot);
void sstv_send_cancel(void);
void sstv_set_tx_mode(uint8_t mode);
void sstv_get_status(sstv_status_t *s);
// The next decoded row for the screen: its number and its pixels (RGB565, width of them); false when none waits
bool sstv_row_take(uint16_t *row, uint16_t *rgb565, uint16_t *width);
// Row row of a stored picture (RGB565, SSTV_WIDTH_MAX pixels); false outside it or without flash
bool sstv_slot_row(uint8_t slot, uint16_t row, uint16_t *rgb565);

// --- Radio task ---
// Once, after the flash and the settings: reads the slots' header
void sstv_init(void);
typedef struct {
	bool fm;		// the channel is FM and the radio receives or idles on it
	bool aprs_rx;		// APRS receive holds the audio path
	bool tx;		// the radio transmits (anything)
} sstv_radio_t;
// Every poll: the receive service, the erase ahead and the header
void sstv_poll(const sstv_radio_t *r, uint32_t now_ms);
// Receive holds the board's audio path (APRS waits)
bool sstv_rx_active(void);
// Drop everything now (the radio core is leaving FM, or a DMR voice path needs the memory)
void sstv_release(void);

// The send, driven by the radio core: a send waits; take it when the transmitter is free
bool sstv_tx_pending(void);
// The mode's length and the slot's picture: false (status.err) when it can't go (the caller hasn't keyed yet)
bool sstv_tx_check(uint16_t tot_s);
// Keyed: the encoder starts, amp is the PCM peak for the nominal deviation. False: give up (unkey)
bool sstv_tx_begin(int16_t amp);
// Every poll and tick while on air: keep the PCM ring full
void sstv_tx_fill(void);
// The board's interrupt (hal_audio_tap_t pull)
void sstv_tx_pull(int16_t *pcm, uint16_t n);
// Everything sent and played
bool sstv_tx_done(void);
// The radio core unkeyed (or gave up): the send is over
void sstv_tx_end(sstv_err_t err);

// Locks, the firmware's (sstv_svc_rtos.c) or a test's: short sections between the UI and radio tasks
void sstv_lock(void);
void sstv_unlock(void);

#endif

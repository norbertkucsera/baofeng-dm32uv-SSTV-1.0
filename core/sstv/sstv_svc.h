// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// SSTV on the radio (docs/spec/sstv.md 5): the decoder on received FM audio while the SSTV screen is open, the
// encoder into the FM modulator for a send, and the pictures in the data flash.
//
// The screen: receiving never stops. Each new picture is drawn over the last one, row by row, so the screen can show
// the top of the new picture over the rest of the old one. Two receive slots take turns: the new picture's rows go
// to one, the rows not yet replaced are still in the other. Save stores the screen as it is (that mix included) in
// one of the saved slots; Reset clears the screen and drops what wasn't saved.
//
// Tasks: the UI asks (listen, save, reset, send, mode) and reads (status, rows); the radio task runs the service every
// poll and the send through the radio core (radio_sm.c); the board's timer interrupt pulls the send's PCM. The decoder
// and the encoder take the DMR vocoder's working memory (hal_vocoder_t.lend): SSTV runs on FM only.
#ifndef RFOUNDRY_SSTV_SVC_H
#define RFOUNDRY_SSTV_SVC_H

#include <stdint.h>
#include <stdbool.h>
#include "sstv/sstv.h"

#define SSTV_RX_SLOTS		2u	// slots 0 and 1: the screen's two layers, taking turns
#define SSTV_SAVED_FIRST	2u	// slots 2..4: saved pictures
#define SSTV_SAVED		3u
#define SSTV_SLOTS		(SSTV_RX_SLOTS + SSTV_SAVED)
#define SSTV_SRC_SCREEN		0xFEu	// a send of the screen as it is (sstv_send)
#define SSTV_ROW_BYTES		(SSTV_WIDTH_MAX * 2u)	// a stored row: RGB565, little endian
#define SSTV_SLOT_BYTES		(SSTV_ROW_BYTES * SSTV_HEIGHT_MAX)	// 160 KB
#define SSTV_AREA_BYTES		(4096u + SSTV_SLOTS * SSTV_SLOT_BYTES)	// the header sector and the slots

typedef enum {
	SSTV_OFF,		// not listening, not sending
	SSTV_LISTEN,		// the decoder runs, no picture coming in
	SSTV_RECEIVING,		// a picture is coming in
	SSTV_SENDING,		// a send is waiting for the transmitter or on air
} sstv_state_t;

// Why the last start, save or send failed (the UI shows it until the next try)
typedef enum {
	SSTV_ERR_NONE,
	SSTV_ERR_NO_MEMORY,	// the vocoder lent nothing (DMR voice running) and the build has no memory of its own
	SSTV_ERR_NO_AUDIO,	// the board refused its receive path, or has none
	SSTV_ERR_NOT_FM,	// the channel isn't FM
	SSTV_ERR_APRS,		// APRS receive has the audio path (on its frequency)
	SSTV_ERR_NO_PICTURE,	// nothing to send or save
	SSTV_ERR_TOO_LONG,	// the mode outlasts the channel's time-out
	SSTV_ERR_TX,		// the transmitter couldn't be keyed or fed
	SSTV_ERR_BUSY,		// the channel stayed busy, or the picture is in use
	SSTV_ERR_FLASH,		// a save or a row couldn't be written
} sstv_err_t;

typedef struct {
	bool valid;		// holds rows
	uint8_t mode;		// sstv_mode_id_t it came in
	uint16_t rows;		// rows stored (from the top)
	uint32_t seq;		// higher is newer
} sstv_slot_info_t;

typedef struct {
	sstv_state_t state;
	sstv_err_t err;
	uint8_t rx_mode;		// RECEIVING: the mode coming in
	uint16_t rx_rows;		// RECEIVING: rows so far
	uint8_t top;			// the screen: the receive slot on top (its rows from row 0)
	uint8_t under;			// ... and the one under it (the rows below the top one's)
	uint8_t tx_mode;		// the send mode setting
	uint8_t tx_src;			// SENDING: SSTV_SRC_SCREEN or a slot
	uint16_t tx_line, tx_lines;	// SENDING: progress
	bool tx_on_air;
	bool saving;			// a save is being written
	uint8_t saved_to;		// the slot the last save went to (0xFF: none yet)
	uint32_t pictures;		// pictures that started since boot
	uint32_t rows_dropped;		// decoded rows the screen didn't take in time
	uint32_t generation;		// changes when the screen's content is replaced at once (reset): repaint it
	sstv_slot_info_t slot[SSTV_SLOTS];
} sstv_status_t;

// What the debug link shows (sstv.* in the core section)
typedef struct {
	bool rx_on, tx_on, mem;
	uint8_t dec_state;		// sstv_dec_state_t
	uint16_t dec_line;
	int16_t f, fa;			// the decoder's last frequencies, Hz
	uint16_t quiet_ms;
	int16_t peak;			// the largest received sample since the last read
	uint32_t samples;		// received samples decoded
	uint32_t vis_ok, vis_bad, syncs, images, complete;
	uint32_t underruns;		// send audio the interrupt found missing
	uint32_t flash_errors;
} sstv_diag_t;

// --- UI task ---
void sstv_listen(bool on);
// Send a saved slot, or SSTV_SRC_SCREEN (the screen as it is now), with the mode setting on the current channel
bool sstv_send(uint8_t src);
void sstv_send_cancel(void);
void sstv_set_tx_mode(uint8_t mode);
// Store the screen as it is now in a saved slot (the first free one, else the oldest); false: nothing on it, or a
// save still running
bool sstv_save(void);
// Delete a saved picture; false: none there, or it is being saved or sent (status err)
bool sstv_delete(uint8_t slot);
// End a picture coming in, clear the screen (the receive slots' pictures are dropped) and listen again
void sstv_rx_reset(void);
void sstv_get_status(sstv_status_t *s);
// The next decoded row for the screen: its number and its pixels (RGB565, SSTV_WIDTH_MAX); false when none waits
bool sstv_row_take(uint16_t *row, uint16_t *rgb565);
// Row row of the screen as it is (false: black there), or of a slot (false outside its rows)
bool sstv_screen_row(uint16_t row, uint16_t *rgb565);
bool sstv_slot_row(uint8_t slot, uint16_t row, uint16_t *rgb565);
void sstv_get_diag(sstv_diag_t *d);

// --- Radio task ---
void sstv_init(void);
typedef struct {
	bool fm;		// the channel is FM and the radio receives or idles on it
	bool aprs_rx;		// APRS receive holds the audio path
	bool tx;		// the radio transmits (anything)
} sstv_radio_t;
// Every poll: the receive service, a save, the header
void sstv_poll(const sstv_radio_t *r, uint32_t now_ms);
bool sstv_rx_active(void);
// Its screen listens, or a picture is queued or going out: the parrot lets go of the receive path
bool sstv_audio_wanted(void);
// Drop everything now (the radio core is leaving FM)
void sstv_release(void);

// The send, driven by the radio core
bool sstv_tx_pending(void);
bool sstv_tx_check(uint16_t tot_s);
bool sstv_tx_begin(int16_t amp);
void sstv_tx_fill(void);
void sstv_tx_pull(int16_t *pcm, uint16_t n);
bool sstv_tx_done(void);
void sstv_tx_end(sstv_err_t err);

// Locks, the firmware's (sstv_svc_rtos.c) or a test's: short sections between the UI and radio tasks
void sstv_lock(void);
void sstv_unlock(void);

#endif

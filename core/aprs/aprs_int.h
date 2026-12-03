// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Inside the APRS engine: what aprs.c (the engine: settings, beacon triggers, the view) and aprs_ax25.c (everything
// AX.25: frames, AFSK jobs, messages, KISS, receive; CONFIG_APRS_AFSK) share. One state block, aprs_s: the radio task
// changes it in aprs_tick / aprs_rf_* / aprs_rx_*, other tasks through the any-task calls; every access is under
// LOCK() (the scheduler held: short copies only). Not for other modules: they use aprs.h.
#ifndef RFOUNDRY_APRS_INT_H
#define RFOUNDRY_APRS_INT_H

#include "aprs/aprs.h"
#include "aprs/aprs_beacon.h"
#include "aprs/aprs_fmt.h"
#include "codeplug/codeplug.h"
#include "settings/settings.h"
#include "aprs/aprs_igate.h"	// the digipeater modes are a setting
#include "aprs/aprs_relay.h"
#if CONFIG_APRS_AFSK
#include "aprs/afsk.h"

#define QUEUE_LEN	2		// frames waiting for the air
#define TONES_BYTES	512		// one transmission: preamble, frames, tail (4096 symbols, 3.4 s)
#if CONFIG_APRS_RX
#define OUT_RING	512		// KISS bytes for the host: received frames, iGate lines
#else
#define OUT_RING	256		// only our own lines to APRS-IS
#endif

typedef struct {
	uint16_t len;
	uint8_t kind;
	uint8_t tries;
	uint32_t hz;		// the frequency it goes out on: APRS's, or the Locator's (locator.md 3)
	uint8_t data[AX25_FRAME_MAX];
} qframe_t;
#endif

typedef struct {
	aprs_cfg_t cfg;		// the APRS settings
	aprs_loc_t loc;		// the Locator's, apart from them (locator.md 3)
	uint32_t loc_next_ms;	// the Locator's next position
	bool loc_manual;	// "send now" on the Locator screen
	aprs_beacon_cfg_t bcfg;
	aprs_beacon_t bc;
	uint32_t now;
	bool dmr_due;		// a digital beacon to send (outside the lock)
	bool reload;
	aprs_view_t v;
#if CONFIG_APRS_AFSK
	// The AX.25 half (aprs_ax25.c)
	char comment[CODEPLUG_APRS_COMMENT + 1];	// from the codeplug's APRS configuration 1
	char loc_tag[8];	// "LOC:12": the Locator's comment, the group (locator.md 3)
	char test_call[AX25_CALL_LEN + 4];
	ax25_addr_t me;
	bool me_ok;
	uint8_t block;
	bool cp_writing;	// aprs_to_codeplug runs: the record and its markers in settings may differ for a moment
	qframe_t q[QUEUE_LEN];
	uint8_t qn;
	uint8_t taken;		// frames in the transmission under way
	uint32_t rf_next_ms;	// no transmission before
	uint8_t tones[TONES_BYTES];
	struct {
		bool active;
		char to[AX25_CALL_LEN + 4];
		char text[APRS_MSG_TEXT_MAX + 1];
		char msgno[APRS_MSGNO_MAX + 1];
		uint8_t tries;
		uint32_t next_ms;
		bool acked;
		bool want_ack;
		bool loc;	// to a member of the Locator's group: on its frequency and path (locator.md 3)
	} out;
	uint16_t msg_seq;
	uint8_t ring[OUT_RING];
	uint16_t r_head, r_len;
	uint8_t host_tokens;
	uint32_t host_refill_ms;
	uint32_t ident_ms;
	uint32_t cp_serial;
	char info[AX25_INFO_MAX + 1];	// scratch for information fields (under the lock)
#if CONFIG_APRS_RX
	aprs_station_t st[APRS_STATIONS];
	uint8_t nst;
	aprs_msg_t msgs[APRS_MESSAGES];
	uint8_t nmsg;
	aprs_dedup_t dedup_gate, dedup_digi, dedup_is;
	aprs_relay_t relay;			// message store and forward (aprs.md 9.2)
	afsk_demod_t demod;
	bool rx_running;
	uint16_t rx_peak;
	uint32_t rx_start_fails, rx_retry_ms;	// starts the board refused; the next try (RX_RETRY_MS later)
	bool rx_retry_wait;			// the last start was refused: wait for rx_retry_ms
	bool rx_loc;				// receiving on the Locator's frequency (not APRS's): its rules
	int16_t rxbuf[160];
	char gate[AX25_TNC2_MAX + 20];
#endif
#endif
} aprs_state_t;

extern aprs_state_t aprs_s;

// The Locator runs: on, with a frequency (locator.md 3). Then its positions go out on its frequency with its own path,
// interval and group tag, next to APRS, which keeps its own. Built without CONFIG_LOCATOR, never: its code compiles away
static inline bool aprs_loc_active(void)
{
	return CONFIG_LOCATOR && aprs_s.loc.on && aprs_s.loc.freq_hz != 0;
}
extern void (*aprs_lock_fn)(void);
extern void (*aprs_unlock_fn)(void);
#define LOCK()		aprs_lock_fn()
#define UNLOCK()	aprs_unlock_fn()

// Lock held: something worth a redraw changed
static inline void aprs_changed(void)
{
	aprs_s.v.serial++;
}

static inline uint16_t aprs_kmh_to_kn(uint16_t kmh)
{
	return kmh == 0xFFFFu ? APRS_SPEED_NONE : (uint16_t)(((uint32_t)kmh * 1000u + 926u) / 1852u);
}

// A settings record being changed that holds no APRS settings yet gets the defaults, marked stored, so one field can
// be saved into it
void aprs_cfg_store_defaults(settings_t *s);

// --- What the engine asks of the AX.25 half; nothing when it isn't built ---
#if CONFIG_APRS_AFSK
// Start-up, after aprs_s was cleared (no lock)
void aprs_ax25_init(uint32_t now_ms);
// Who we are, from the settings and the codeplug (reads storage: outside the lock)
void aprs_ax25_identity(void);
// Every tick, outside the lock: the identity again when the codeplug changed, and now and then
void aprs_ax25_poll(uint32_t now_ms);
// Every tick, lock held, before the beacon triggers: the host's rate limit, old station positions, what blocks RF
void aprs_ax25_tick(uint32_t now_ms);
// A beacon is due (lock held): the packet is built, queued for RF when rf says so and RF isn't blocked, and sent to
// APRS-IS when that is on. True when it went anywhere
bool aprs_ax25_beacon(const position_fix_t *f, bool rf);
#if CONFIG_LOCATOR
// The Locator's position on its frequency (lock held): false when it can't go now (no call, no frequency the radio
// sends on, the queue full)
bool aprs_ax25_loc_beacon(const position_fix_t *f);
// The Locator could send now (lock held)
bool aprs_ax25_loc_can_send(void);
#endif
// Every tick, lock held, after the beacon triggers: the message waiting for its ack, and this half's view fields
void aprs_ax25_service(void);
// "Send now" has somewhere to go on this half (lock held)
bool aprs_ax25_can_send(void);
// This half's part of a view copy (lock held)
void aprs_ax25_view(aprs_view_t *v);
#if CONFIG_APRS_RX
// The receive path: on while receiving FM with the setting on (radio task, outside the lock)
void aprs_ax25_rx_service(const aprs_radio_t *r, uint32_t now_ms);
#endif
#else
static inline void aprs_ax25_init(uint32_t now_ms) { (void)now_ms; }
static inline void aprs_ax25_identity(void) {}
static inline void aprs_ax25_poll(uint32_t now_ms) { (void)now_ms; }
static inline void aprs_ax25_tick(uint32_t now_ms) { (void)now_ms; }
static inline bool aprs_ax25_beacon(const position_fix_t *f, bool rf) { (void)f; (void)rf; return false; }
static inline void aprs_ax25_service(void) {}
static inline bool aprs_ax25_can_send(void) { return false; }
static inline void aprs_ax25_view(aprs_view_t *v) { (void)v; }
#endif

#endif

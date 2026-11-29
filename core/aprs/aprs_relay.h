// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// APRS message store and forward (docs/spec/aprs.md 9.2): a station set as a message relay keeps the messages it
// overhears whose acknowledgment doesn't come, and hands them to the addressee as third-party packets when it hears
// that station again; the addressee's ack goes back to the sender the same way. It tells the sender it kept one.
//
// Plain arithmetic on a table (aprs_relay_t): the APRS engine (aprs_ax25.c) feeds what it hears and sends what
// aprs_relay_next() asks for. No RTOS, no radio.
#ifndef APRS_RELAY_H
#define APRS_RELAY_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "aprs/aprs_fmt.h"

#define APRS_RELAY_SLOTS	8u
#define APRS_RELAY_WATCH_MS	180000u		// a message's ack this long overdue: kept
#define APRS_RELAY_KEEP_MS	86400000u	// a kept message is dropped after a day
#define APRS_RELAY_RECENT_S	600u		// the addressee heard this recently: handed over at once
#define APRS_RELAY_SETTLE_MS	3000u		// after hearing the addressee: let its transmission and the digipeaters end
#define APRS_RELAY_RETRY_MS	30000u
#define APRS_RELAY_MSG_TRIES	3u		// a message handed over this often before waiting for the next hearing
#define APRS_RELAY_ACK_TRIES	2u		// an ack: then dropped (nothing acknowledges an ack)
#define APRS_RELAY_CALL		10		// a callsign with SSID and the NUL

typedef enum { APRS_RELAY_FREE, APRS_RELAY_WATCH, APRS_RELAY_KEPT, APRS_RELAY_SEND } aprs_relay_state_t;

typedef struct {
	uint8_t state;			// aprs_relay_state_t
	bool is_ack;			// an ack (or reject) going back to the message's sender
	bool rej;
	bool notify;			// the sender is still to be told
	uint8_t tries;
	char src[APRS_RELAY_CALL];	// who sent it
	char dst[APRS_RELAY_CALL];	// who it is for
	char msgno[APRS_MSGNO_MAX + 1];
	char text[APRS_MSG_TEXT_MAX + 1];
	uint32_t t0;			// when heard
	uint32_t next_ms;		// SEND: the next try
} aprs_relay_entry_t;

typedef struct {
	aprs_relay_entry_t e[APRS_RELAY_SLOTS];
	uint32_t kept, delivered, dropped;	// since the start: kept for later, acknowledged after being kept, given up
} aprs_relay_t;

typedef enum { APRS_RELAY_OUT_DELIVER, APRS_RELAY_OUT_NOTIFY } aprs_relay_out_kind_t;

// One packet to send
typedef struct {
	uint8_t kind;			// aprs_relay_out_kind_t
	char src[APRS_RELAY_CALL];	// DELIVER: the third-party packet's sender
	char to[APRS_RELAY_CALL];	// its addressee (NOTIFY: the sender told)
	bool is_ack, rej;		// DELIVER: an ack or reject of msgno instead of a message
	char msgno[APRS_MSGNO_MAX + 1];
	char text[APRS_MSG_TEXT_MAX + 1];	// DELIVER: the message; NOTIFY: what the sender is told
} aprs_relay_out_t;

// Whether a station was heard within secs (the engine's station list)
typedef bool (*aprs_relay_heard_fn)(const char *call, uint32_t secs, void *ctx);

void aprs_relay_init(aprs_relay_t *r);
// A plain message (or ack / reject) heard on RF from src to addressee; me: our callsign with SSID. Messages without a
// number, bulletins, and anything to or from us are left alone
void aprs_relay_message(aprs_relay_t *r, const char *me, const char *src, const aprs_parsed_t *p, uint32_t now_ms);
// Any packet from call: what is kept for it goes out after APRS_RELAY_SETTLE_MS
void aprs_relay_heard(aprs_relay_t *r, const char *call, uint32_t now_ms);
// The next packet due now, if any (one a call); me goes in the notice
bool aprs_relay_next(aprs_relay_t *r, const char *me, uint32_t now_ms, aprs_relay_heard_fn heard, void *ctx,
		     aprs_relay_out_t *out);
// Messages and acks kept (waiting for their addressee)
uint8_t aprs_relay_count(const aprs_relay_t *r);
// A DELIVER as a third-party information field: "}SRC>tocall,ME*::ADDRESSEE:text{N" (or the ack); its length, 0 if
// it doesn't fit
size_t aprs_relay_info(const aprs_relay_out_t *o, const char *me, const char *tocall, char *out, size_t max);

#endif

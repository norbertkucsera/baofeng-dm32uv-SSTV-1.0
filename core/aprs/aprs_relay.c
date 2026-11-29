// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// APRS message store and forward (aprs_relay.h, docs/spec/aprs.md 9.2)
#include <string.h>
#include "aprs/aprs_relay.h"

static void copy(char *dst, const char *src, size_t cap)
{
	size_t n = strnlen(src, cap - 1u);
	memcpy(dst, src, n);
	dst[n] = '\0';
}

void aprs_relay_init(aprs_relay_t *r)
{
	memset(r, 0, sizeof(*r));
}

static aprs_relay_entry_t *find(aprs_relay_t *r, bool is_ack, const char *src, const char *dst, const char *msgno)
{
	for (unsigned i = 0; i < APRS_RELAY_SLOTS; i++) {
		aprs_relay_entry_t *e = &r->e[i];
		if (e->state != APRS_RELAY_FREE && e->is_ack == is_ack && strcmp(e->src, src) == 0 &&
		    strcmp(e->dst, dst) == 0 && strcmp(e->msgno, msgno) == 0) {
			return e;
		}
	}
	return NULL;
}

// A free slot, else the oldest (its message given up)
static aprs_relay_entry_t *take(aprs_relay_t *r)
{
	aprs_relay_entry_t *old = &r->e[0];
	for (unsigned i = 0; i < APRS_RELAY_SLOTS; i++) {
		if (r->e[i].state == APRS_RELAY_FREE) {
			return &r->e[i];
		}
		if (r->e[i].t0 < old->t0) {
			old = &r->e[i];
		}
	}
	if (old->state != APRS_RELAY_WATCH) {
		r->dropped++;
	}
	memset(old, 0, sizeof(*old));
	return old;
}

// Bulletins and announcements (BLN*, NWS-*...) have no single addressee to wait for
static bool broadcast(const char *addressee)
{
	return strncmp(addressee, "BLN", 3) == 0 || strncmp(addressee, "NWS", 3) == 0 || strncmp(addressee, "SKY", 3) == 0 ||
	       strncmp(addressee, "CWA", 3) == 0 || strncmp(addressee, "BOM", 3) == 0;
}

void aprs_relay_message(aprs_relay_t *r, const char *me, const char *src, const aprs_parsed_t *p, uint32_t now_ms)
{
	const char *dst = p->addressee;
	if (p->msgno[0] == '\0' || dst[0] == '\0' || src[0] == '\0' || strcmp(dst, me) == 0 || strcmp(src, me) == 0 ||
	    broadcast(dst)) {
		return;
	}
	if (p->ack || p->rej) {
		// src acknowledges dst's message msgno
		aprs_relay_entry_t *m = find(r, false, dst, src, p->msgno);
		if (m == NULL) {
			return;
		}
		bool kept = m->state != APRS_RELAY_WATCH;
		memset(m, 0, sizeof(*m));
		if (!kept) {
			return;		// it went straight through: nothing to carry back
		}
		r->delivered++;
		if (find(r, true, src, dst, p->msgno) != NULL) {
			return;
		}
		// The sender was out of the addressee's reach: the ack goes back the way the message came
		aprs_relay_entry_t *a = take(r);
		a->state = APRS_RELAY_KEPT;
		a->is_ack = true;
		a->rej = p->rej;
		copy(a->src, src, sizeof(a->src));
		copy(a->dst, dst, sizeof(a->dst));
		copy(a->msgno, p->msgno, sizeof(a->msgno));
		a->t0 = now_ms;
		return;
	}
	if (find(r, false, src, dst, p->msgno) != NULL) {
		return;		// the sender's retry
	}
	aprs_relay_entry_t *e = take(r);
	e->state = APRS_RELAY_WATCH;
	copy(e->src, src, sizeof(e->src));
	copy(e->dst, dst, sizeof(e->dst));
	copy(e->msgno, p->msgno, sizeof(e->msgno));
	size_t n = p->text_len < APRS_MSG_TEXT_MAX ? p->text_len : APRS_MSG_TEXT_MAX;
	memcpy(e->text, p->text, n);
	e->text[n] = '\0';
	e->t0 = now_ms;
}

static void send_at(aprs_relay_entry_t *e, uint32_t when)
{
	e->state = APRS_RELAY_SEND;
	e->tries = 0;
	e->next_ms = when;
}

void aprs_relay_heard(aprs_relay_t *r, const char *call, uint32_t now_ms)
{
	for (unsigned i = 0; i < APRS_RELAY_SLOTS; i++) {
		aprs_relay_entry_t *e = &r->e[i];
		if (e->state == APRS_RELAY_KEPT && strcmp(e->dst, call) == 0) {
			send_at(e, now_ms + APRS_RELAY_SETTLE_MS);
		}
	}
}

bool aprs_relay_next(aprs_relay_t *r, const char *me, uint32_t now_ms, aprs_relay_heard_fn heard, void *ctx,
		     aprs_relay_out_t *out)
{
	for (unsigned i = 0; i < APRS_RELAY_SLOTS; i++) {
		aprs_relay_entry_t *e = &r->e[i];
		if (e->state == APRS_RELAY_FREE) {
			continue;
		}
		if (now_ms - e->t0 >= APRS_RELAY_KEEP_MS) {
			if (e->state != APRS_RELAY_WATCH) {
				r->dropped++;
			}
			memset(e, 0, sizeof(*e));
			continue;
		}
		if (e->state == APRS_RELAY_WATCH && now_ms - e->t0 >= APRS_RELAY_WATCH_MS) {
			// No ack: kept, the sender told, handed over now if the addressee was heard lately
			r->kept++;
			e->state = APRS_RELAY_KEPT;
			e->notify = true;
			if (heard != NULL && heard(e->dst, APRS_RELAY_RECENT_S, ctx)) {
				send_at(e, now_ms);
			}
		}
		if (e->notify) {
			e->notify = false;
			memset(out, 0, sizeof(*out));
			out->kind = APRS_RELAY_OUT_NOTIFY;
			copy(out->to, e->src, sizeof(out->to));
			size_t n = 0;
			const char *parts[] = { e->dst, " not reached, kept by ", me };
			for (unsigned k = 0; k < 3; k++) {
				size_t l = strnlen(parts[k], APRS_MSG_TEXT_MAX);
				l = n + l > APRS_MSG_TEXT_MAX ? APRS_MSG_TEXT_MAX - n : l;
				memcpy(out->text + n, parts[k], l);
				n += l;
			}
			out->text[n] = '\0';
			return true;
		}
		if (e->state == APRS_RELAY_SEND && (int32_t)(now_ms - e->next_ms) >= 0) {
			uint8_t tries = e->is_ack ? APRS_RELAY_ACK_TRIES : APRS_RELAY_MSG_TRIES;
			if (e->tries >= tries) {
				if (e->is_ack) {
					memset(e, 0, sizeof(*e));	// handed over as often as it is worth
				} else {
					e->state = APRS_RELAY_KEPT;	// not taken: wait for the next hearing
				}
				continue;
			}
			e->tries++;
			e->next_ms = now_ms + APRS_RELAY_RETRY_MS;
			memset(out, 0, sizeof(*out));
			out->kind = APRS_RELAY_OUT_DELIVER;
			copy(out->src, e->src, sizeof(out->src));
			copy(out->to, e->dst, sizeof(out->to));
			out->is_ack = e->is_ack;
			out->rej = e->rej;
			copy(out->msgno, e->msgno, sizeof(out->msgno));
			copy(out->text, e->text, sizeof(out->text));
			return true;
		}
	}
	return false;
}

uint8_t aprs_relay_count(const aprs_relay_t *r)
{
	uint8_t n = 0;
	for (unsigned i = 0; i < APRS_RELAY_SLOTS; i++) {
		n += r->e[i].state == APRS_RELAY_KEPT || r->e[i].state == APRS_RELAY_SEND ? 1u : 0u;
	}
	return n;
}

size_t aprs_relay_info(const aprs_relay_out_t *o, const char *me, const char *tocall, char *out, size_t max)
{
	char body[AX25_INFO_MAX + 1];
	size_t b = o->is_ack ? aprs_build_ack(o->to, o->msgno, o->rej, body, sizeof(body)) :
			       aprs_build_message(o->to, o->text, o->msgno, body, sizeof(body));
	size_t ls = strlen(o->src), lt = strlen(tocall), lm = strlen(me);
	size_t need = 1u + ls + 1u + lt + 1u + lm + 2u + b;	// "}" SRC ">" tocall "," ME "*:" body
	if (b == 0 || need > max || need > AX25_INFO_MAX) {
		return 0;
	}
	size_t n = 0;
	out[n++] = '}';
	memcpy(out + n, o->src, ls);
	n += ls;
	out[n++] = '>';
	memcpy(out + n, tocall, lt);
	n += lt;
	out[n++] = ',';
	memcpy(out + n, me, lm);
	n += lm;
	out[n++] = '*';
	out[n++] = ':';
	memcpy(out + n, body, b);
	n += b;
	if (n < max) {
		out[n] = '\0';
	}
	return n;
}

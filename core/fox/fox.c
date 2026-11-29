// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The fox hunt service (fox.h, docs/spec/fox-hunt.md 2): the UI's switches and the radio task's readings, under a lock
#include <string.h>
#include "fox/fox.h"

static struct {
	bool on, tone, clear_req;
	fox_t f;
} s = { .tone = true };

void fox_enable(bool on)
{
	fox_lock();
	if (on && !s.on) {
		s.clear_req = true;	// a new hunt starts from nothing
	}
	s.on = on;
	fox_unlock();
}

void fox_set_tone(bool on)
{
	fox_lock();
	s.tone = on;
	fox_unlock();
}

void fox_clear(void)
{
	fox_lock();
	s.clear_req = true;
	fox_unlock();
}

void fox_get(fox_view_t *v)
{
	memset(v, 0, sizeof(*v));
	fox_lock();
	v->on = s.on;
	v->tone = s.tone;
	v->have = s.f.have && !s.clear_req;
	if (v->have) {
		v->level = fox_level(&s.f);
		v->peak = s.f.peak;
		fox_scale(&s.f, &v->lo, &v->hi);
		v->n = fox_history(&s.f, v->hist);
	}
	fox_unlock();
}

bool fox_poll(int16_t dbm, bool rx, uint32_t now_ms, uint16_t *hz, uint16_t *ms)
{
	bool tick = false;
	fox_lock();
	if (s.clear_req) {
		fox_reset(&s.f);
		s.clear_req = false;
	}
	if (s.on && rx) {
		fox_sample(&s.f, dbm, now_ms);
		tick = s.tone && fox_tick(&s.f, now_ms, hz, ms);
	}
	fox_unlock();
	return tick;
}

bool fox_active(void)
{
	return s.on;
}

// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Fox hunting's arithmetic (fox.h, docs/spec/fox-hunt.md 3): the level, the history, the scale and the tone
#include <string.h>
#include "fox/fox.h"

static int16_t clamp_dbm(int32_t v)
{
	return (int16_t)(v < FOX_DBM_MIN ? FOX_DBM_MIN : v > FOX_DBM_MAX ? FOX_DBM_MAX : v);
}

void fox_reset(fox_t *f)
{
	memset(f, 0, sizeof(*f));
	f->peak = FOX_DBM_MIN;
}

int16_t fox_level(const fox_t *f)
{
	// rounded to the nearest dB, half away from zero
	int32_t q = f->level_q4;
	return clamp_dbm(q >= 0 ? (q + 8) / 16 : -((-q + 8) / 16));
}

static void push(fox_t *f, int16_t v)
{
	f->hist[f->head] = v;
	f->head = (uint8_t)((f->head + 1u) % FOX_HIST);
	if (f->n < FOX_HIST) {
		f->n++;
	}
}

void fox_sample(fox_t *f, int16_t dbm, uint32_t now_ms)
{
	int32_t in = (int32_t)clamp_dbm(dbm) * 16;
	if (!f->have) {
		f->level_q4 = in;	// the first reading: no climb from nothing
		f->have = true;
	} else {
		f->level_q4 += (in - f->level_q4) / 4;	// about 100 ms at the 25 ms poll
	}
	int16_t lv = fox_level(f);
	if (lv > f->peak) {
		f->peak = lv;
	}
	if (!f->bucket_have) {
		f->bucket = lv;
		f->bucket_ms = now_ms;
		f->bucket_have = true;
	} else if (lv > f->bucket) {
		f->bucket = lv;
	}
	// Each point that ended goes in; a long gap in the readings repeats the last one no more than the history holds
	unsigned guard = 0;
	while (now_ms - f->bucket_ms >= FOX_BUCKET_MS && guard++ < FOX_HIST) {
		push(f, f->bucket);
		f->bucket_ms += FOX_BUCKET_MS;
		f->bucket = lv;
	}
	if (now_ms - f->bucket_ms >= FOX_BUCKET_MS) {
		f->bucket_ms = now_ms;	// further behind than the history: start from now
	}
}

uint8_t fox_history(const fox_t *f, int16_t *out)
{
	uint8_t start = (uint8_t)((f->head + FOX_HIST - f->n) % FOX_HIST);
	for (uint8_t i = 0; i < f->n; i++) {
		out[i] = f->hist[(start + i) % FOX_HIST];
	}
	return f->n;
}

void fox_scale(const fox_t *f, int16_t *lo, int16_t *hi)
{
	int16_t mn = fox_level(f), mx = mn;
	for (uint8_t i = 0; i < f->n; i++) {
		int16_t v = f->hist[i];
		mn = v < mn ? v : mn;
		mx = v > mx ? v : mx;
	}
	if (f->bucket_have) {
		mn = f->bucket < mn ? f->bucket : mn;
		mx = f->bucket > mx ? f->bucket : mx;
	}
	int32_t l = mn - FOX_PAD_DB, h = mx + FOX_PAD_DB;
	if (h - l < FOX_SPAN_MIN_DB) {
		int32_t grow = FOX_SPAN_MIN_DB - (h - l);
		l -= grow / 2;
		h += grow - grow / 2;
	}
	if (l < FOX_DBM_MIN) {
		h += FOX_DBM_MIN - l;
		l = FOX_DBM_MIN;
	}
	if (h > FOX_DBM_MAX) {
		l -= h - FOX_DBM_MAX;
		h = FOX_DBM_MAX;
	}
	*lo = clamp_dbm(l);
	*hi = clamp_dbm(h);
}

uint16_t fox_pos(int16_t level, int16_t lo, int16_t hi)
{
	if (hi <= lo || level <= lo) {
		return 0;
	}
	if (level >= hi) {
		return 256;
	}
	return (uint16_t)(((int32_t)(level - lo) * 256) / (hi - lo));
}

uint16_t fox_tone_hz(uint16_t pos)
{
	return (uint16_t)(FOX_TONE_LO_HZ + ((uint32_t)(FOX_TONE_HI_HZ - FOX_TONE_LO_HZ) * pos) / 256u);
}

uint16_t fox_tone_gap_ms(uint16_t pos)
{
	return (uint16_t)(FOX_GAP_SLOW_MS - ((uint32_t)(FOX_GAP_SLOW_MS - FOX_GAP_FAST_MS) * pos) / 256u);
}

bool fox_tick(fox_t *f, uint32_t now_ms, uint16_t *hz, uint16_t *ms)
{
	if (!f->have) {
		return false;
	}
	int16_t lo, hi;
	fox_scale(f, &lo, &hi);
	uint16_t pos = fox_pos(fox_level(f), lo, hi);
	if (f->tick_have && now_ms - f->tick_ms < fox_tone_gap_ms(pos)) {
		return false;
	}
	f->tick_ms = now_ms;
	f->tick_have = true;
	*hz = fox_tone_hz(pos);
	*ms = FOX_TONE_MS;
	return true;
}

// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Fox hunting (docs/spec/fox-hunt.md 6): the smoothing, the peak, the history points, the scale, the tone's pitch and
// rate, and the service's switches as the UI and the radio task use them.
#include <stdio.h>
#include <stdlib.h>
#include "fox/fox.h"

static int failures;
#define CHECK(c, ...) do { if (!(c)) { failures++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static int locks;
void fox_lock(void) { locks++; }
void fox_unlock(void) { locks--; }

// Readings every 25 ms (the radio poll) from t for ms
static uint32_t feed(fox_t *f, int16_t dbm, uint32_t t, uint32_t ms)
{
	for (uint32_t k = 0; k < ms; k += 25, t += 25)
		fox_sample(f, dbm, t);
	return t;
}

static void arithmetic(void)
{
	fox_t f;
	fox_reset(&f);
	uint16_t hz, ms;
	CHECK(!fox_tick(&f, 0, &hz, &ms), "no tick before a reading");

	// The first reading is the level at once; then it moves about a quarter of the way per poll
	fox_sample(&f, -110, 0);
	CHECK(fox_level(&f) == -110, "first reading %d", fox_level(&f));
	uint32_t t = feed(&f, -70, 25, 100);
	CHECK(fox_level(&f) > -95 && fox_level(&f) < -70, "climbing after 100 ms: %d", fox_level(&f));
	t = feed(&f, -70, t, 1000);
	CHECK(fox_level(&f) == -70, "settled: %d", fox_level(&f));
	CHECK(f.peak == -70, "peak %d", f.peak);

	// Readings out of the receiver's range are clamped
	fox_t g;
	fox_reset(&g);
	fox_sample(&g, -200, 0);
	CHECK(fox_level(&g) == FOX_DBM_MIN, "clamped low: %d", fox_level(&g));
	fox_sample(&g, 30, 25);
	CHECK(fox_level(&g) <= FOX_DBM_MAX, "clamped high: %d", fox_level(&g));

	// History: a point every 250 ms, each the strongest smoothed level in it
	fox_reset(&f);
	t = feed(&f, -100, 0, 1000);
	int16_t h[FOX_HIST];
	uint8_t n = fox_history(&f, h);
	CHECK(n >= 3 && n <= 4, "points after 1 s: %u", n);
	t = feed(&f, -60, t, 25);	// one strong poll
	t = feed(&f, -100, t, 500);
	n = fox_history(&f, h);
	int16_t best = -140;
	for (uint8_t i = 0; i < n; i++)
		best = h[i] > best ? h[i] : best;
	CHECK(best > -100, "a short peak shows in its point: %d", best);
	CHECK(f.peak > -100, "and in the peak: %d", f.peak);

	// The history keeps the last 30 s; a gap in the readings repeats no more than that
	t = feed(&f, -90, t, 40000);
	n = fox_history(&f, h);
	CHECK(n == FOX_HIST, "full history: %u", n);
	CHECK(h[0] == -90 && h[n - 1] == -90, "oldest %d newest %d", h[0], h[n - 1]);
	fox_sample(&f, -90, t + 3600000u);
	CHECK(fox_history(&f, h) == FOX_HIST, "an hour's gap");

	// Scale: the history's span padded, at least 20 dB wide, inside the range
	int16_t lo, hi;
	fox_scale(&f, &lo, &hi);
	CHECK(hi - lo == FOX_SPAN_MIN_DB && lo < -90 && hi > -90, "flat history: %d..%d", lo, hi);
	fox_reset(&f);
	t = feed(&f, -120, 0, 2000);
	t = feed(&f, -60, t, 2000);
	fox_scale(&f, &lo, &hi);
	CHECK(lo == -123 && hi == -57, "-120..-60 padded: %d..%d", lo, hi);
	fox_reset(&f);
	t = feed(&f, -139, 0, 2000);
	fox_scale(&f, &lo, &hi);
	CHECK(lo == FOX_DBM_MIN && hi == FOX_DBM_MIN + FOX_SPAN_MIN_DB, "at the bottom: %d..%d", lo, hi);
	fox_reset(&f);
	t = feed(&f, -21, 0, 2000);
	fox_scale(&f, &lo, &hi);
	CHECK(hi == FOX_DBM_MAX && lo == FOX_DBM_MAX - FOX_SPAN_MIN_DB, "at the top: %d..%d", lo, hi);

	// Position and tone: the bottom is slow and low, the top fast and high, and it rises steadily between
	CHECK(fox_pos(-130, -120, -60) == 0 && fox_pos(-50, -120, -60) == 256 && fox_pos(-90, -120, -60) == 128,
	      "positions");
	CHECK(fox_pos(-90, -80, -80) == 0, "an empty scale");
	CHECK(fox_tone_hz(0) == FOX_TONE_LO_HZ && fox_tone_hz(256) == FOX_TONE_HI_HZ, "pitch ends");
	CHECK(fox_tone_gap_ms(0) == FOX_GAP_SLOW_MS && fox_tone_gap_ms(256) == FOX_GAP_FAST_MS, "rate ends");
	for (uint16_t p = 1; p <= 256; p++)
		CHECK(fox_tone_hz(p) >= fox_tone_hz(p - 1) && fox_tone_gap_ms(p) <= fox_tone_gap_ms(p - 1), "steady at %u", p);

	// Ticks: one at once, then a gap that shortens as the signal grows
	fox_reset(&f);
	t = feed(&f, -120, 0, 3000);
	CHECK(fox_tick(&f, t, &hz, &ms) && ms == FOX_TONE_MS, "first tick");
	uint16_t low_hz = hz;
	CHECK(!fox_tick(&f, t + 100, &hz, &ms), "too soon for a weak signal");
	CHECK(fox_tick(&f, t + FOX_GAP_SLOW_MS, &hz, &ms), "after the slow gap");
	t += FOX_GAP_SLOW_MS;
	t = feed(&f, -60, t, 1000);
	CHECK(fox_tick(&f, t, &hz, &ms) && hz > low_hz, "higher when stronger: %u > %u", hz, low_hz);
	CHECK(fox_tick(&f, t + 120, &hz, &ms), "near the top, much faster than the slow gap");
}

static void service(void)
{
	fox_view_t v;
	uint16_t hz, ms;
	fox_get(&v);
	CHECK(!v.on && v.tone && !v.have, "off at start, tone on");
	CHECK(!fox_poll(-80, true, 0, &hz, &ms), "nothing while off");
	fox_get(&v);
	CHECK(!v.have, "no reading taken while off");

	fox_enable(true);
	CHECK(fox_active(), "on");
	bool ticked = false;
	uint32_t t = 0;
	for (; t < 2000; t += 25)
		ticked |= fox_poll(-80, true, t, &hz, &ms);
	CHECK(ticked, "ticks while on");
	fox_get(&v);
	CHECK(v.on && v.have && v.level == -80 && v.peak == -80 && v.n >= 7, "view: level %d peak %d n %u", v.level,
	      v.peak, v.n);

	// Transmitting: no readings, no ticks
	int16_t peak_before = v.peak;
	for (int k = 0; k < 40; k++, t += 25)
		CHECK(!fox_poll(-30, false, t, &hz, &ms), "no tick while transmitting");
	fox_get(&v);
	CHECK(v.peak == peak_before, "the transmitter isn't a reading");

	// Tone off: readings go on, no ticks
	fox_set_tone(false);
	for (int k = 0; k < 40; k++, t += 25)
		CHECK(!fox_poll(-70, true, t, &hz, &ms), "no tick with the tone off");
	fox_get(&v);
	CHECK(!v.tone && v.level == -70, "tone off, level %d", v.level);
	fox_set_tone(true);

	// Clear: the peak and the history start again from the next reading
	fox_clear();
	fox_get(&v);
	CHECK(!v.have, "cleared");
	fox_poll(-100, true, t, &hz, &ms);
	fox_get(&v);
	CHECK(v.have && v.peak == -100 && v.n == 0, "after the clear: peak %d n %u", v.peak, v.n);

	// Off and on again: a new hunt
	fox_enable(false);
	CHECK(!fox_active() && !fox_poll(-50, true, t + 25, &hz, &ms), "off");
	fox_enable(true);
	fox_poll(-110, true, t + 50, &hz, &ms);
	fox_get(&v);
	CHECK(v.peak == -110, "a new hunt's peak: %d", v.peak);
	CHECK(locks == 0, "locks balanced");
}

int main(void)
{
	arithmetic();
	service();
	if (failures) {
		printf("foxTest: %d failures\n", failures);
		return 1;
	}
	printf("foxTest: all passed\n");
	return 0;
}

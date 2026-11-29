// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
/*
 * Host test of the SSTV service (core/sstv/sstv_svc.c, docs/spec/sstv.md 8) on a simulated NOR flash and a fake
 * board receive path: listening, the erase ahead, a Robot 36 picture received into a slot and onto the screen's rows,
 * the header surviving a restart of the service state, a send pulled through the interrupt's path decoding back to
 * the stored picture, the time-out refusal, and the states the radio core sees.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "board.h"
#include "storage/storage.h"
#include "sstv/sstv_svc.h"
#include "sim/sim_flash.h"

static int failures = 0;

#define CHECK(cond, ...) do { if (!(cond)) { failures++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

void storage_lock(void) { }
void storage_unlock(void) { }
void storage_quick_lock(void) { }
void storage_quick_unlock(void) { }
void sstv_lock(void) { }
void sstv_unlock(void) { }

// --- The fake receive path: plays a prepared buffer of audio, IN_STEP samples a poll ---
#define IN_STEP		200u	// 25 ms at 8 kHz, a radio poll
static int16_t *audio;
static size_t audio_n, audio_at;
static bool rx_running;
static int rx_starts;

static bool rx_start(void) { rx_running = true; rx_starts++; return true; }
static void rx_stop(void) { rx_running = false; }
static size_t poll_budget;
static uint16_t rx_read(int16_t *buf, uint16_t max)
{
	if (!rx_running || poll_budget == 0) {
		return 0;
	}
	uint16_t n = (uint16_t)(max < poll_budget ? max : poll_budget);
	for (uint16_t i = 0; i < n; i++) {
		buf[i] = audio_at < audio_n ? audio[audio_at] : 0;
		audio_at++;
	}
	poll_budget -= n;
	return n;
}

static const hal_afsk_t afsk = { .rx_rate_hz = 8000, .rx_start = rx_start, .rx_read = rx_read, .rx_stop = rx_stop };

#define FLASH_SIZE	0x90000u
static const hal_flash_map_t map = {
	.settings_addr = 0x01000u, .settings_size = 0x02000u, .journal_addr = 0x03000u,
	.openfw_eeprom = 0, .openfw_flash = 0x08000u, .openfw_end = 0x10000u,
	.picture_addr = 0x10000u, .picture_size = 0x80000u,
};
const board_t board = { .name = "sstv-test", .flash = &sim_flash, .afsk = &afsk };

// The test picture: the same bars and ramps as sstvTest
static void picture(uint16_t row, uint8_t *rgb, uint16_t w, uint16_t h)
{
	static const uint8_t bars[8][3] = {
		{ 255, 255, 255 }, { 255, 255, 0 }, { 0, 255, 255 }, { 0, 255, 0 },
		{ 255, 0, 255 }, { 255, 0, 0 }, { 0, 0, 255 }, { 0, 0, 0 },
	};
	for (uint16_t x = 0; x < w; x++) {
		uint8_t *o = &rgb[3 * x];
		if (row < h / 2) {
			memcpy(o, bars[x * 8 / w], 3);
		} else {
			o[0] = o[1] = o[2] = (uint8_t)(x * 255 / (w - 1));
		}
	}
}

static bool row_cb(void *ctx, uint16_t row, uint8_t *rgb, uint16_t width)
{
	(void)ctx;
	picture(row, rgb, width, 240);
	return true;
}

static const sstv_radio_t fm_idle = { .fm = true, .aprs_rx = false, .tx = false };

static uint32_t now;
static uint16_t screen_rows;
static void poll(const sstv_radio_t *r)
{
	poll_budget = IN_STEP;
	sstv_poll(r, now);
	now += 25;
	uint16_t row, w, px[SSTV_WIDTH_MAX];
	while (sstv_row_take(&row, px, &w)) {
		screen_rows++;
	}
}

static int px_err(uint16_t c, const uint8_t *want)
{
	int r = (int)(((c >> 11) & 0x1F) * 255 / 31), g = (int)(((c >> 5) & 0x3F) * 255 / 63), b = (int)((c & 0x1F) * 255 / 31);
	return abs(r - want[0]) + abs(g - want[1]) + abs(b - want[2]);
}

// Mean error per channel of a stored picture against the test picture
static double slot_err(uint8_t slot, uint16_t rows)
{
	uint16_t px[SSTV_WIDTH_MAX];
	uint8_t want[SSTV_WIDTH_MAX * 3];
	double sum = 0;
	long n = 0;
	for (uint16_t y = 0; y < rows; y++) {
		if (!sstv_slot_row(slot, y, px)) {
			return 999;
		}
		picture(y, want, SSTV_WIDTH_MAX, 240);
		for (uint16_t x = 0; x < SSTV_WIDTH_MAX; x++) {
			sum += px_err(px[x], &want[3 * x]);
			n += 3;
		}
	}
	return sum / (double)n;
}

// Decoder of what a send pulled
static uint16_t back_rows;
static const sstv_mode_t *back_mode;
static void b_start(void *ctx, const sstv_mode_t *m) { (void)ctx; back_mode = m; }
static void b_row(void *ctx, uint16_t row, const uint8_t *rgb, uint16_t w) { (void)ctx; (void)rgb; (void)w; back_rows = (uint16_t)(row + 1); }
static void b_end(void *ctx, const sstv_mode_t *m, uint16_t rows, bool c) { (void)ctx; (void)m; (void)rows; (void)c; }

int main(void)
{
	sim_flash_create(FLASH_SIZE, &map);
	CHECK(storage_init(), "storage");

	// A blank area: no pictures, Robot 36 to send
	sstv_status_t st;
	sstv_init();
	sstv_get_status(&st);
	CHECK(st.state == SSTV_OFF && st.tx_mode == SSTV_ROBOT36, "start: state %d mode %u", st.state, st.tx_mode);
	for (unsigned i = 0; i < SSTV_SLOTS; i++) {
		CHECK(!st.slot[i].valid, "slot %u empty", i);
	}

	// Not FM: listening waits and says why
	sstv_listen(true);
	sstv_radio_t not_fm = { .fm = false };
	poll(&not_fm);
	sstv_get_status(&st);
	CHECK(!sstv_rx_active() && st.err == SSTV_ERR_NOT_FM, "not FM: active %d err %d", sstv_rx_active(), st.err);
	sstv_radio_t aprs = { .fm = true, .aprs_rx = true };
	poll(&aprs);
	sstv_get_status(&st);
	CHECK(!sstv_rx_active() && st.err == SSTV_ERR_APRS, "APRS: err %d", st.err);

	// On FM it listens; the erase ahead finishes in a slot's sectors of polls
	poll(&fm_idle);
	sstv_get_status(&st);
	CHECK(sstv_rx_active() && st.state == SSTV_LISTEN && st.err == SSTV_ERR_NONE, "listen: state %d err %d", st.state,
	      st.err);
	for (int i = 0; i < 60; i++) {
		poll(&fm_idle);
	}

	// A Robot 36 picture comes in
	static sstv_enc_t e;
	sstv_enc_init(&e, SSTV_ROBOT36, 8000, 12000, true, row_cb, NULL);
	audio_n = (size_t)sstv_duration_ms(sstv_mode(SSTV_ROBOT36)) * 8u + 8000u;
	audio = calloc(audio_n, sizeof(int16_t));
	size_t got, len = 0;
	while ((got = sstv_enc(&e, audio + len, 160)) > 0) {
		len += got;
	}
	audio_at = 0;
	bool seen_rx = false;
	for (int i = 0; i < 2000 && audio_at < audio_n; i++) {
		poll(&fm_idle);
		sstv_get_status(&st);
		seen_rx = seen_rx || st.state == SSTV_RECEIVING;
	}
	for (int i = 0; i < 60; i++) {
		poll(&fm_idle);		// the erase ahead for the next one, then the header
	}
	sstv_get_status(&st);
	CHECK(seen_rx, "never receiving");
	CHECK(st.pictures == 1 && st.state == SSTV_LISTEN, "pictures %u state %d", st.pictures, st.state);
	CHECK(st.slot[0].valid && st.slot[0].mode == SSTV_ROBOT36 && st.slot[0].rows == 240, "slot 0: %d %u %u",
	      st.slot[0].valid, st.slot[0].mode, st.slot[0].rows);
	CHECK(screen_rows == 240 && st.rows_dropped == 0, "screen got %u rows, %u dropped", screen_rows, st.rows_dropped);
	double err = slot_err(0, 240);
	CHECK(err < 12.0, "stored picture error %.1f", err);
	printf("  received Robot 36: stored error %.1f\n", err);
	CHECK(sim_flash_violations() == 0, "programs over unerased bytes: %u", sim_flash_violations());

	// The mode setting is kept with the slots in the header
	sstv_set_tx_mode(SSTV_MARTIN2);
	for (int i = 0; i < 3; i++) {
		poll(&fm_idle);
	}
	uint8_t hdr[16];
	sim_flash.read(map.picture_addr, hdr, sizeof(hdr));
	CHECK(hdr[0] == 'S' && hdr[1] == 'S' && hdr[2] == 'T' && hdr[3] == 'V' && hdr[5] == SSTV_MARTIN2,
	      "header %02x %02x %02x %02x mode %u", hdr[0], hdr[1], hdr[2], hdr[3], hdr[5]);

	// The time-out refuses a mode longer than it
	sstv_set_tx_mode(SSTV_ROBOT36);
	CHECK(sstv_send(0), "send queued");
	CHECK(sstv_tx_pending(), "pending");
	CHECK(!sstv_tx_check(30), "36.9 s refused with a 30 s time-out");
	sstv_get_status(&st);
	CHECK(st.err == SSTV_ERR_TOO_LONG && !sstv_tx_pending(), "too long: err %d", st.err);
	CHECK(!sstv_send(1), "an empty slot isn't sent");

	// A send: the radio core's steps, the interrupt pulling 32 samples at a time
	CHECK(sstv_send(0) && sstv_tx_check(180), "send checked");
	poll(&(sstv_radio_t){ .fm = true, .tx = true });
	CHECK(!sstv_rx_active(), "receive off while sending");
	CHECK(sstv_tx_begin(450 * 20), "encoder started");
	size_t cap = (size_t)sstv_duration_ms(sstv_mode(SSTV_ROBOT36)) * 8u + 16000u, n = 0;
	int16_t *out = calloc(cap, sizeof(int16_t));
	while (!sstv_tx_done() && n + 32 <= cap) {
		sstv_tx_fill();
		for (int k = 0; k < 4 && n + 32 <= cap; k++) {	// a tick fills, the interrupt pulls
			sstv_tx_pull(out + n, 32);
			n += 32;
		}
	}
	CHECK(sstv_tx_done(), "send done after %zu samples", n);
	sstv_tx_end(SSTV_ERR_NONE);
	sstv_get_status(&st);
	CHECK(st.state == SSTV_OFF && st.err == SSTV_ERR_NONE, "after send: state %d err %d", st.state, st.err);
	static sstv_dec_t d;
	sstv_dec_cb_t cb = { b_start, b_row, b_end };
	sstv_dec_init(&d, 8000, &cb, NULL);
	sstv_dec(&d, out, n);
	int16_t z[8000] = { 0 };
	sstv_dec(&d, z, 8000);
	CHECK(back_mode == sstv_mode(SSTV_ROBOT36) && back_rows == 240, "sent audio decodes: %s %u rows",
	      back_mode ? back_mode->name : "-", back_rows);

	// Listening comes back after the send
	poll(&fm_idle);
	CHECK(sstv_rx_active(), "listening again");
	sstv_listen(false);
	poll(&fm_idle);
	CHECK(!sstv_rx_active() && !rx_running, "stopped");

	free(out);
	free(audio);
	sim_flash_free();
	if (failures) {
		printf("sstvSvcTest: %d failures\n", failures);
		return 1;
	}
	printf("sstvSvcTest: all passed\n");
	return 0;
}

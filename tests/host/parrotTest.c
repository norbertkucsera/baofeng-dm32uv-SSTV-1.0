// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
/*
 * Host test of the FM parrot (core/parrot, docs/spec/parrot.md 7) on a simulated NOR flash and a fake board receive
 * path: IMA ADPCM round trips, a station recorded while the squelch is open and sent back after the hang at the
 * nominal level with its pitch kept, a kerchunk not sent back, the channel's time-out capping a recording, the last
 * recording asked for again, and the cases where it can't listen (another mode, APRS, SSTV, our own transmission).
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "board.h"
#include "storage/storage.h"
#include "parrot/parrot.h"
#include "parrot/adpcm.h"
#include "sim/sim_flash.h"

static int failures = 0;

#define CHECK(cond, ...) do { if (!(cond)) { failures++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

void storage_lock(void) { }
void storage_unlock(void) { }
void storage_quick_lock(void) { }
void storage_quick_unlock(void) { }
void parrot_lock(void) { }
void parrot_unlock(void) { }

// --- The fake receive path: a tone (or silence) at 8 kHz, 200 samples a 25 ms poll ---
static bool rx_running;
static int rx_starts;
static double tone_hz;
static int tone_amp;
static uint32_t sample_no;

static bool rx_start(void) { rx_running = true; rx_starts++; return true; }
static void rx_stop(void) { rx_running = false; }
static uint16_t budget;
static uint16_t rx_read(int16_t *buf, uint16_t max)
{
	if (!rx_running || budget == 0)
		return 0;
	uint16_t n = max < budget ? max : budget;
	for (uint16_t i = 0; i < n; i++, sample_no++)
		buf[i] = (int16_t)(tone_amp * sin(2 * M_PI * tone_hz * sample_no / 8000.0));
	budget = (uint16_t)(budget - n);
	return n;
}

static const hal_afsk_t afsk = { .rx_rate_hz = 8000, .rx_start = rx_start, .rx_read = rx_read, .rx_stop = rx_stop };

#define FLASH_SIZE	0x50000u
static const hal_flash_map_t map = {
	.settings_addr = 0x01000u, .settings_size = 0x02000u, .journal_addr = 0x03000u,
	.openfw_eeprom = 0, .openfw_flash = 0x08000u, .openfw_end = 0x10000u,
	.recording_addr = 0x10000u, .recording_size = 0x37000u,
};
const board_t board = { .name = "parrot-test", .flash = &sim_flash, .afsk = &afsk };

static uint32_t now;
static parrot_radio_t radio = { .fm = true };

static void poll_ms(uint32_t ms)
{
	for (uint32_t t = 0; t < ms; t += 25) {
		budget = 200;
		parrot_poll(&radio, now);
		now += 25;
	}
}

static parrot_status_t status(void)
{
	parrot_status_t st;
	parrot_get_status(&st);
	return st;
}

// A station: the squelch open with a tone for ms, then closed
static void station(double hz, int amp, uint32_t ms)
{
	tone_hz = hz;
	tone_amp = amp;
	radio.rx_open = true;
	poll_ms(ms);
	radio.rx_open = false;
	tone_amp = 0;
}

// The replay as the radio core runs it: begin, then a fill each tick and the interrupt's pulls, until done
static int16_t *played;
static size_t played_n;
static void replay(int16_t amp)
{
	CHECK(parrot_tx_pending(), "a replay is pending");
	CHECK(parrot_tx_check(radio.tot_s), "the replay passes its check");
	CHECK(parrot_tx_begin(amp), "the replay starts");
	size_t cap = 8000u * 70u;
	free(played);
	played = calloc(cap, sizeof(int16_t));
	played_n = 0;
	while (!parrot_tx_done() && played_n + 32 <= cap) {
		parrot_tx_fill();
		for (int k = 0; k < 4 && played_n + 32 <= cap; k++) {
			parrot_tx_pull(played + played_n, 32);
			played_n += 32;
		}
	}
	CHECK(parrot_tx_done(), "the replay ends");
	parrot_tx_end(PARROT_ERR_NONE);
}

// The tone's frequency from zero crossings, and its peak, over the middle half of what was played
static void measure(double *hz, int *peak)
{
	size_t a = played_n / 4, b = 3 * played_n / 4, cross = 0;
	*peak = 0;
	for (size_t i = a; i < b; i++) {
		if ((played[i - 1] < 0) != (played[i] < 0))
			cross++;
		int v = abs(played[i]);
		*peak = v > *peak ? v : *peak;
	}
	*hz = cross / 2.0 / ((double)(b - a) / 8000.0);
}

static void adpcm(void)
{
	adpcm_t e, d;
	adpcm_init(&e);
	adpcm_init(&d);
	double sig = 0, err = 0;
	int16_t in[800], out[800];
	uint8_t code[400];
	for (int i = 0; i < 800; i++)
		in[i] = (int16_t)(12000 * sin(2 * M_PI * 1000 * i / 8000.0));
	adpcm_encode_block(&e, in, 800, code);
	adpcm_decode_block(&d, code, 800, out);
	for (int i = 100; i < 800; i++) {
		sig += (double)in[i] * in[i];
		err += (double)(in[i] - out[i]) * (in[i] - out[i]);
	}
	double snr = 10 * log10(sig / err);
	CHECK(snr > 20, "1 kHz round trip SNR %.1f dB", snr);

	// Full-scale steps don't wrap; silence stays near zero
	adpcm_init(&e);
	adpcm_init(&d);
	int16_t v = 0;
	for (int i = 0; i < 400; i++) {
		int16_t x = (i / 50) % 2 ? 32767 : -32768;
		v = adpcm_decode(&d, adpcm_encode(&e, x));
		if (i % 50 == 49)
			CHECK((x > 0) == (v > 0) && abs(v) > 20000, "step %d: %d for %d", i / 50, v, x);
	}
	adpcm_init(&e);
	adpcm_init(&d);
	for (int i = 0; i < 100; i++)
		v = adpcm_decode(&d, adpcm_encode(&e, 0));
	CHECK(abs(v) < 16, "silence: %d", v);
}

int main(void)
{
	adpcm();
	sim_flash_create(FLASH_SIZE, &map);
	CHECK(storage_init(), "storage");

	// Off: nothing listens
	poll_ms(100);
	CHECK(status().state == PARROT_OFF && !rx_running, "off");

	// On: it listens on the FM channel
	parrot_enable(true);
	poll_ms(100);
	parrot_status_t st = status();
	CHECK(st.on && st.state == PARROT_LISTEN && rx_running && parrot_rx_active(), "listening: state %d", st.state);
	CHECK(!st.have && !parrot_tx_pending(), "nothing recorded yet");

	// A station for 3 s: recorded, then sent back after the hang, at the nominal level, its pitch kept
	tone_hz = 600;
	tone_amp = 6000;
	radio.rx_open = true;
	poll_ms(1000);
	st = status();
	CHECK(st.state == PARROT_RECORD && st.rec_ms >= 900 && st.rec_ms <= 1100, "recording: %u ms", st.rec_ms);
	CHECK(st.max_ms > 50000, "the area holds over 50 s: %u", st.max_ms);
	poll_ms(2000);
	radio.rx_open = false;
	tone_amp = 0;
	poll_ms(500);
	CHECK(status().state == PARROT_HANG && !parrot_tx_pending(), "waiting out the hang");
	poll_ms(600);
	st = status();
	CHECK(st.state == PARROT_REPLAY && st.have && parrot_tx_pending(), "replay queued: state %d", st.state);
	CHECK(st.rec_ms >= 2900 && st.rec_ms <= 3100, "3 s recorded: %u", st.rec_ms);
	poll_ms(100);
	CHECK(parrot_tx_pending() && status().state == PARROT_REPLAY, "it waits for the radio core");
	replay(9000);
	double hz;
	int peak;
	measure(&hz, &peak);
	CHECK(played_n >= 8000u * 29u / 10u && played_n <= 8000u * 31u / 10u + 256, "3 s played: %zu samples", played_n);
	CHECK(fabs(hz - 600) < 15, "pitch kept: %.1f Hz", hz);
	CHECK(peak > 9000 * 7 / 10 && peak < 9000 * 13 / 10, "at the nominal level: peak %d", peak);
	st = status();
	CHECK(st.state == PARROT_LISTEN && st.replays == 1 && st.err == PARROT_ERR_NONE, "listening again, 1 replay");
	poll_ms(100);
	CHECK(rx_running, "the receive path is back");

	// A kerchunk isn't sent back
	station(600, 6000, 300);
	poll_ms(1200);
	CHECK(!parrot_tx_pending() && status().state == PARROT_LISTEN, "a 300 ms burst isn't sent back");

	// A dip in the middle (under the hang) keeps one recording
	tone_hz = 800;
	tone_amp = 6000;
	radio.rx_open = true;
	poll_ms(1000);
	radio.rx_open = false;
	poll_ms(300);
	radio.rx_open = true;
	poll_ms(1000);
	radio.rx_open = false;
	tone_amp = 0;
	poll_ms(1100);
	st = status();
	CHECK(parrot_tx_pending() && st.rec_ms >= 1900 && st.rec_ms <= 2400, "one recording over the dip: %u ms",
	      st.rec_ms);
	replay(9000);

	// The channel busy for the whole wait: the replay is dropped, the recording kept
	station(700, 6000, 1500);
	poll_ms(1100);
	CHECK(parrot_tx_pending(), "queued");
	parrot_tx_end(PARROT_ERR_BUSY);
	st = status();
	CHECK(st.state == PARROT_LISTEN && st.err == PARROT_ERR_BUSY && st.have, "busy: dropped, kept");

	// The last recording again, on request
	poll_ms(50);
	CHECK(parrot_replay(), "replay asked");
	poll_ms(25);
	CHECK(parrot_tx_pending() && !rx_running, "replay queued, receive off");
	replay(9000);
	measure(&hz, &peak);
	CHECK(fabs(hz - 700) < 15, "the same recording: %.1f Hz", hz);
	CHECK(status().replays == 3, "replays %u", status().replays);

	// The channel's time-out caps a recording a second short of it (in whole 256-byte pieces)
	radio.tot_s = 3;
	station(600, 6000, 5000);
	poll_ms(1100);
	st = status();
	CHECK(st.max_ms > 1900 && st.max_ms <= 2000 && st.rec_ms == st.max_ms, "capped: max %u rec %u", st.max_ms, st.rec_ms);
	replay(9000);
	CHECK(played_n <= 8000u * 2u + 256, "2 s played: %zu", played_n);
	radio.tot_s = 0;

	// Our own transmission: a recording under way is dropped, and nothing is recorded while transmitting
	poll_ms(100);
	tone_amp = 6000;
	radio.rx_open = true;
	poll_ms(500);
	radio.tx = true;
	radio.rx_open = false;
	poll_ms(500);
	CHECK(!rx_running && status().state == PARROT_LISTEN && status().rec_ms == 0, "dropped while transmitting");
	radio.tx = false;
	poll_ms(1500);
	CHECK(!parrot_tx_pending(), "nothing sent back after our own transmission");
	CHECK(rx_running, "listening again");

	// Can't listen: another mode, APRS on the frequency, SSTV wanting the audio
	radio.fm = false;
	poll_ms(50);
	st = status();
	CHECK(st.state == PARROT_PAUSED && st.err == PARROT_ERR_NOT_FM && !rx_running, "not FM: paused");
	radio.fm = true;
	radio.aprs_rx = true;
	poll_ms(50);
	CHECK(status().err == PARROT_ERR_APRS && !rx_running, "APRS: paused");
	radio.aprs_rx = false;
	radio.sstv = true;
	poll_ms(50);
	CHECK(status().err == PARROT_ERR_SSTV && !rx_running, "SSTV: paused");
	radio.sstv = false;
	poll_ms(50);
	st = status();
	CHECK(st.state == PARROT_LISTEN && st.err == PARROT_ERR_NONE && rx_running, "listening again: %d", st.state);

	// Leaving FM drops it all at once
	parrot_release();
	CHECK(!rx_running && !parrot_rx_active(), "released");

	// Off: nothing listens, a replay can't be asked for
	parrot_enable(false);
	poll_ms(50);
	CHECK(status().state == PARROT_OFF && !rx_running && !parrot_replay(), "off again");

	free(played);
	sim_flash_free();
	if (failures) {
		printf("parrotTest: %d failures\n", failures);
		return 1;
	}
	printf("parrotTest: all passed\n");
	return 0;
}

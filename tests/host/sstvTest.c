// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
/*
 * Host tests for SSTV (core/sstv, docs/spec/sstv.md 8): the mode tables, the color conversion, and every mode
 * encoded and decoded again at 8 kHz: clean, with noise, with the sender's clock 0.3 % off, after a second of noise,
 * cut off half way, and noise alone (no picture).
 *
 *   make -C tests/host        (sstvTest --wav DIR writes each mode's audio as WAV and the decoded pictures as PPM)
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "sstv/sstv.h"

static int failures = 0;

#define CHECK(cond, ...) do { if (!(cond)) { failures++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

#define RATE	8000u

// The test picture: eight color bars over the top half, a gray ramp and a red to blue ramp under them, a white box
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
		} else if (row < h * 3 / 4) {
			o[0] = o[1] = o[2] = (uint8_t)(x * 255 / (w - 1));
		} else {
			o[0] = (uint8_t)(255 - x * 255 / (w - 1));
			o[1] = 64;
			o[2] = (uint8_t)(x * 255 / (w - 1));
		}
		if (row >= h * 5 / 8 && row < h * 7 / 8 && x >= w / 3 && x < w / 2) {
			o[0] = o[1] = o[2] = 255;
		}
	}
}

static uint16_t pic_h;

static bool row_cb(void *ctx, uint16_t row, uint8_t *rgb, uint16_t width)
{
	(void)ctx;
	picture(row, rgb, width, pic_h);
	return true;
}

static bool row_fail_cb(void *ctx, uint16_t row, uint8_t *rgb, uint16_t width)
{
	(void)ctx;
	picture(row, rgb, width, pic_h);
	return row < 10;
}

typedef struct {
	int starts, ends, rows;
	bool complete;
	const sstv_mode_t *m;
	uint16_t end_rows;
	uint8_t img[SSTV_HEIGHT_MAX][SSTV_WIDTH_MAX * 3];
	uint8_t seen[SSTV_HEIGHT_MAX];
} rx_t;

static void on_start(void *ctx, const sstv_mode_t *m)
{
	rx_t *r = ctx;
	r->starts++;
	r->m = m;
}

static void on_row(void *ctx, uint16_t row, const uint8_t *rgb, uint16_t width)
{
	rx_t *r = ctx;
	if (row < SSTV_HEIGHT_MAX) {
		memcpy(r->img[row], rgb, (size_t)width * 3u);
		r->seen[row] = 1;
		r->rows++;
	}
}

static void on_end(void *ctx, const sstv_mode_t *m, uint16_t rows, bool complete)
{
	rx_t *r = ctx;
	(void)m;
	r->ends++;
	r->complete = complete;
	r->end_rows = rows;
}

static const sstv_dec_cb_t cbs = { on_start, on_row, on_end };

// Audio of a whole transmission
static int16_t *encode(sstv_mode_id_t id, size_t *n, sstv_row_fn fn)
{
	static sstv_enc_t e;
	const sstv_mode_t *m = sstv_mode(id);
	pic_h = m->height;
	if (!sstv_enc_init(&e, id, RATE, 12000, true, fn, NULL)) {
		return NULL;
	}
	size_t cap = (size_t)sstv_duration_ms(m) * RATE / 1000u + RATE, len = 0;
	int16_t *a = malloc(cap * sizeof(int16_t));
	size_t got;
	while (len < cap && (got = sstv_enc(&e, a + len, cap - len > 160 ? 160 : cap - len)) > 0) {
		len += got;
	}
	*n = len;
	return a;
}

static uint32_t rnd = 12345;
static double gauss(void)
{
	double u = 0;
	for (int i = 0; i < 12; i++) {
		rnd = rnd * 1103515245u + 12345u;
		u += (double)((rnd >> 8) & 0xFFFF) / 65536.0;
	}
	return u - 6.0;
}

static int16_t sat(double v)
{
	return (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
}

// Mean absolute error of the decoded picture against the sent one, over rows received
static double mae(const rx_t *r, const sstv_mode_t *m)
{
	uint8_t want[SSTV_WIDTH_MAX * 3];
	double sum = 0;
	long n = 0;
	pic_h = m->height;
	for (uint16_t y = 0; y < m->height; y++) {
		if (!r->seen[y]) {
			continue;
		}
		picture(y, want, m->width, m->height);
		for (unsigned i = 0; i < m->width * 3u; i++) {
			sum += abs((int)r->img[y][i] - (int)want[i]);
			n++;
		}
	}
	return n ? sum / (double)n : 999.0;
}

static rx_t rx;

static void decode(const int16_t *a, size_t n)
{
	static sstv_dec_t d;
	memset(&rx, 0, sizeof(rx));
	sstv_dec_init(&d, RATE, &cbs, &rx);
	for (size_t i = 0; i < n; i += 160) {
		sstv_dec(&d, a + i, n - i > 160 ? 160 : n - i);
	}
	// A second of silence after it, as the squelch closing
	int16_t z[160] = { 0 };
	for (int i = 0; i < 50; i++) {
		sstv_dec(&d, z, 160);
	}
}

static const char *wav_dir;

static void put_le(FILE *f, uint32_t v, int n)
{
	for (int i = 0; i < n; i++) {
		fputc((int)((v >> (8 * i)) & 0xFF), f);
	}
}

static void write_wav(const char *name, const int16_t *a, size_t n)
{
	char path[512];
	snprintf(path, sizeof(path), "%s/%s.wav", wav_dir, name);
	FILE *f = fopen(path, "wb");
	if (f == NULL) {
		return;
	}
	fwrite("RIFF", 1, 4, f);
	put_le(f, (uint32_t)(36 + n * 2), 4);
	fwrite("WAVEfmt ", 1, 8, f);
	put_le(f, 16, 4); put_le(f, 1, 2); put_le(f, 1, 2); put_le(f, RATE, 4); put_le(f, RATE * 2, 4);
	put_le(f, 2, 2); put_le(f, 16, 2);
	fwrite("data", 1, 4, f);
	put_le(f, (uint32_t)(n * 2), 4);
	for (size_t i = 0; i < n; i++) {
		put_le(f, (uint16_t)a[i], 2);
	}
	fclose(f);
}

static void write_ppm(const char *name, const sstv_mode_t *m)
{
	char path[512];
	snprintf(path, sizeof(path), "%s/%s.ppm", wav_dir, name);
	FILE *f = fopen(path, "wb");
	if (f == NULL) {
		return;
	}
	fprintf(f, "P6\n%u %u\n255\n", m->width, m->height);
	for (uint16_t y = 0; y < m->height; y++) {
		fwrite(rx.img[y], 1, (size_t)m->width * 3u, f);
	}
	fclose(f);
}

static void test_tables(void)
{
	static const struct { sstv_mode_id_t id; uint32_t ms; } dur[] = {
		// The line times from the mode tables (sstv.md 2) times the lines, plus 910 ms of VIS header
		{ SSTV_ROBOT36, 36910 }, { SSTV_ROBOT72, 72910 }, { SSTV_MARTIN1, 115200 }, { SSTV_MARTIN2, 58970 },
		{ SSTV_SCOTTIE1, 110543 }, { SSTV_SCOTTIE2, 72008 }, { SSTV_PD50, 50594 }, { SSTV_PD90, 90899 },
	};
	for (unsigned i = 0; i < sizeof(dur) / sizeof(dur[0]); i++) {
		const sstv_mode_t *m = sstv_mode(dur[i].id);
		CHECK(m != NULL && m->id == dur[i].id, "mode %u", dur[i].id);
		if (m == NULL) {
			continue;
		}
		CHECK(sstv_duration_ms(m) == dur[i].ms, "%s lasts %u ms, want %u", m->name, sstv_duration_ms(m),
		      dur[i].ms);
		CHECK(sstv_mode_by_vis(m->vis) == m, "%s by VIS %u", m->name, m->vis);
		CHECK(m->lines * m->rows_per_line == m->height, "%s rows", m->name);
	}
	CHECK(sstv_mode(SSTV_MODE_COUNT) == NULL, "mode out of range");
	CHECK(sstv_mode_by_vis(0) == NULL, "VIS 0");
	CHECK(sstv_value_hz(0) == 1500 && sstv_value_hz(255) == 2300, "value to Hz ends");
	CHECK(sstv_hz_value(1500) == 0 && sstv_hz_value(2300) == 255 && sstv_hz_value(1000) == 0 &&
	      sstv_hz_value(2600) == 255, "Hz to value ends");
	for (unsigned v = 0; v < 256; v++) {
		CHECK(sstv_hz_value(sstv_value_hz((uint8_t)v)) == v, "value %u round trip", v);
	}
}

static void test_color(void)
{
	int worst = 0;
	for (int r = 0; r < 256; r += 15) {
		for (int g = 0; g < 256; g += 15) {
			for (int b = 0; b < 256; b += 15) {
				uint8_t in[3] = { (uint8_t)r, (uint8_t)g, (uint8_t)b }, out[3], y, u, v;
				sstv_rgb_yuv(in, &y, &u, &v);
				sstv_yuv_rgb(y, u, v, out);
				for (int k = 0; k < 3; k++) {
					int e = abs((int)out[k] - (int)in[k]);
					worst = e > worst ? e : worst;
				}
			}
		}
	}
	CHECK(worst <= 3, "RGB -> YUV -> RGB off by %d", worst);
	uint8_t y, u, v, w[3] = { 255, 255, 255 }, k[3] = { 0, 0, 0 };
	sstv_rgb_yuv(w, &y, &u, &v);
	CHECK(y == 255 && u == 128 && v == 128, "white is %u %u %u", y, u, v);
	sstv_rgb_yuv(k, &y, &u, &v);
	CHECK(y == 0 && u == 128 && v == 128, "black is %u %u %u", y, u, v);
}

static void test_encoder(void)
{
	sstv_enc_t e;
	CHECK(!sstv_enc_init(&e, SSTV_ROBOT36, 11025, 1000, true, row_cb, NULL), "11025 Hz refused");
	CHECK(!sstv_enc_init(&e, SSTV_MODE_COUNT, RATE, 1000, true, row_cb, NULL), "bad mode refused");
	// The length is the table's, to the sample
	for (unsigned id = 0; id < SSTV_MODE_COUNT; id++) {
		size_t n;
		int16_t *a = encode((sstv_mode_id_t)id, &n, row_cb);
		const sstv_mode_t *m = sstv_mode((sstv_mode_id_t)id);
		long want = (long)sstv_duration_ms(m) * RATE / 1000;
		CHECK(a != NULL && labs((long)n - want) <= 8, "%s: %zu samples, want %ld", m->name, n, want);
		free(a);
	}
	// A row callback that fails stops it
	pic_h = 240;
	sstv_enc_init(&e, SSTV_ROBOT36, RATE, 1000, false, row_fail_cb, NULL);
	int16_t buf[160];
	size_t total = 0, got;
	while ((got = sstv_enc(&e, buf, 160)) > 0 && total < 10u * RATE * 60u) {
		total += got;
	}
	CHECK(e.aborted && total < 3u * RATE, "stopped after the failing row: %zu samples", total);
}

// One mode through the decoder in each condition
static void test_mode(sstv_mode_id_t id)
{
	const sstv_mode_t *m = sstv_mode(id);
	size_t n;
	int16_t *a = encode(id, &n, row_cb);
	if (a == NULL) {
		CHECK(0, "%s: no audio", m->name);
		return;
	}
	char name[64];

	// Clean
	decode(a, n);
	double e = mae(&rx, m);
	CHECK(rx.starts == 1 && rx.m == m, "%s clean: started %d times as %s", m->name, rx.starts,
	      rx.m ? rx.m->name : "-");
	CHECK(rx.ends == 1 && rx.complete && rx.end_rows == m->height, "%s clean: end %d complete %d rows %u",
	      m->name, rx.ends, rx.complete, rx.end_rows);
	CHECK(e < 8.0, "%s clean: mean error %.1f", m->name, e);
	printf("  %-10s clean %5.1f", m->name, e);
	if (wav_dir) {
		snprintf(name, sizeof(name), "sstv-%u-clean", (unsigned)id);
		write_wav(name, a, n);
		write_ppm(name, m);
	}

	// Noise: 20 dB under the tone, and a second of noise before it
	size_t pre = RATE, nn = n + pre;
	int16_t *b = malloc(nn * sizeof(int16_t));
	for (size_t i = 0; i < nn; i++) {
		// The tone's rms is 12000 / sqrt(2); the noise's a tenth of that, over the whole 4 kHz
		b[i] = sat((i >= pre ? a[i - pre] : 0) + gauss() * 12000 / 1.414 * 0.1);
	}
	decode(b, nn);
	e = mae(&rx, m);
	CHECK(rx.starts == 1 && rx.m == m && rx.complete && rx.end_rows == m->height, "%s noise: start %d complete %d rows %u",
	      m->name, rx.starts, rx.complete, rx.end_rows);
	CHECK(e < 20.0, "%s noise: mean error %.1f", m->name, e);
	printf("  noise %5.1f", e);
	if (wav_dir) {
		snprintf(name, sizeof(name), "sstv-%u-noise", (unsigned)id);
		write_wav(name, b, nn);
		write_ppm(name, m);
	}
	free(b);

	// The sender's clock 0.3 % slow (its picture takes 0.3 % longer)
	double k = 1.0 / 1.003;
	size_t ns = (size_t)((double)n / k) - 2;
	int16_t *c = malloc(ns * sizeof(int16_t));
	for (size_t i = 0; i < ns; i++) {
		double pos = (double)i * k;
		size_t j = (size_t)pos;
		double fr = pos - (double)j;
		c[i] = sat(a[j] * (1 - fr) + a[j + 1] * fr);
	}
	decode(c, ns);
	e = mae(&rx, m);
	CHECK(rx.starts == 1 && rx.complete && rx.end_rows == m->height, "%s slow clock: complete %d rows %u",
	      m->name, rx.complete, rx.end_rows);
	CHECK(e < 12.0, "%s slow clock: mean error %.1f", m->name, e);
	printf("  slow clock %5.1f", e);
	if (wav_dir) {
		snprintf(name, sizeof(name), "sstv-%u-slow", (unsigned)id);
		write_ppm(name, m);
	}
	free(c);

	// Cut off half way: the picture ends incomplete, with the rows that came
	decode(a, n / 2);
	CHECK(rx.ends == 1 && !rx.complete && rx.end_rows > m->height / 3 && rx.end_rows < m->height * 2 / 3,
	      "%s cut: end %d complete %d rows %u", m->name, rx.ends, rx.complete, rx.end_rows);
	printf("  cut at %u rows\n", rx.end_rows);
	free(a);
}

static void test_noise_only(void)
{
	size_t n = 20u * RATE;
	int16_t *a = malloc(n * sizeof(int16_t));
	for (size_t i = 0; i < n; i++) {
		a[i] = sat(gauss() * 4000);
	}
	decode(a, n);
	CHECK(rx.starts == 0, "noise started %d pictures", rx.starts);
	// A plain 1900 Hz tone (a leader with no VIS after it) starts nothing either
	for (size_t i = 0; i < n; i++) {
		a[i] = sat(8000 * sin(2 * M_PI * 1900.0 * (double)i / RATE));
	}
	decode(a, n);
	CHECK(rx.starts == 0, "a steady tone started %d pictures", rx.starts);
	free(a);
}

int main(int argc, char **argv)
{
	for (int i = 1; i < argc; i++) {
		if (strcmp(argv[i], "--wav") == 0 && i + 1 < argc) {
			wav_dir = argv[++i];
		}
	}
	test_tables();
	test_color();
	test_encoder();
	for (unsigned id = 0; id < SSTV_MODE_COUNT; id++) {
		test_mode((sstv_mode_id_t)id);
	}
	test_noise_only();
	if (failures) {
		printf("sstvTest: %d failures\n", failures);
		return 1;
	}
	printf("sstvTest: all passed\n");
	return 0;
}

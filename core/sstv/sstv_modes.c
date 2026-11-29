// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// SSTV mode tables (sstv.h, docs/spec/sstv.md 2): each mode's VIS code, picture size and the segments of one
// transmitted line, from the published mode timings.
#include "sstv/sstv.h"

#define TONE(hz, us)	{ SSTV_SEG_TONE, 0, (hz), (us) }
#define SYNC(us)	{ SSTV_SEG_SYNC, 0, SSTV_HZ_SYNC, (us) }
#define PIX(ch, us)	{ SSTV_SEG_PIX, (ch), 0, (us) }
#define N(a)		((uint8_t)(sizeof(a) / sizeof((a)[0])))

// Robot 36: Y, then R-Y on even lines and B-Y on odd ones at half the time; the separator says which (1500 / 2300 Hz)
static const sstv_seg_t robot36_even[] = {
	SYNC(9000), TONE(SSTV_HZ_BLACK, 3000), PIX(SSTV_CH_Y, 88000),
	TONE(SSTV_HZ_BLACK, 4500), TONE(SSTV_HZ_LEADER, 1500), PIX(SSTV_CH_V, 44000),
};
static const sstv_seg_t robot36_odd[] = {
	SYNC(9000), TONE(SSTV_HZ_BLACK, 3000), PIX(SSTV_CH_Y, 88000),
	TONE(SSTV_HZ_WHITE, 4500), TONE(SSTV_HZ_LEADER, 1500), PIX(SSTV_CH_U, 44000),
};

// Robot 72: Y, R-Y and B-Y on every line
static const sstv_seg_t robot72[] = {
	SYNC(9000), TONE(SSTV_HZ_BLACK, 3000), PIX(SSTV_CH_Y, 138000),
	TONE(SSTV_HZ_BLACK, 4500), TONE(SSTV_HZ_LEADER, 1500), PIX(SSTV_CH_V, 69000),
	TONE(SSTV_HZ_WHITE, 4500), TONE(SSTV_HZ_BLACK, 1500), PIX(SSTV_CH_U, 69000),
};

// Martin: green, blue, red, each followed by a short separator
#define MARTIN(name, scan)							\
static const sstv_seg_t name[] = {						\
	SYNC(4862), TONE(SSTV_HZ_BLACK, 572),					\
	PIX(SSTV_CH_G, scan), TONE(SSTV_HZ_BLACK, 572),				\
	PIX(SSTV_CH_B, scan), TONE(SSTV_HZ_BLACK, 572),				\
	PIX(SSTV_CH_R, scan), TONE(SSTV_HZ_BLACK, 572),				\
}
MARTIN(martin1, 146432);
MARTIN(martin2, 73216);

// Scottie: the sync sits between blue and red; one extra sync starts the picture (sstv_mode_t start_us)
#define SCOTTIE(name, scan)							\
static const sstv_seg_t name[] = {						\
	TONE(SSTV_HZ_BLACK, 1500), PIX(SSTV_CH_G, scan),			\
	TONE(SSTV_HZ_BLACK, 1500), PIX(SSTV_CH_B, scan),			\
	SYNC(9000), TONE(SSTV_HZ_BLACK, 1500), PIX(SSTV_CH_R, scan),		\
}
SCOTTIE(scottie1, 138240);
SCOTTIE(scottie2, 88064);

// PD: two picture rows per line, their luminance around the shared R-Y and B-Y
#define PD(name, scan)								\
static const sstv_seg_t name[] = {						\
	SYNC(20000), TONE(SSTV_HZ_BLACK, 2080),					\
	PIX(SSTV_CH_Y, scan), PIX(SSTV_CH_V, scan),				\
	PIX(SSTV_CH_U, scan), PIX(SSTV_CH_Y2, scan),				\
}
PD(pd50, 91520);
PD(pd90, 170240);

#define SAME(t)		{ t, t }, { N(t), N(t) }

static const sstv_mode_t modes[SSTV_MODE_COUNT] = {
	{ SSTV_ROBOT36, "Robot 36", 8, SSTV_COLOR_YUV_ALT, 320, 240, 240, 1, 0,
	  { robot36_even, robot36_odd }, { N(robot36_even), N(robot36_odd) } },
	{ SSTV_ROBOT72, "Robot 72", 12, SSTV_COLOR_YUV, 320, 240, 240, 1, 0, SAME(robot72) },
	{ SSTV_MARTIN1, "Martin 1", 44, SSTV_COLOR_RGB, 320, 256, 256, 1, 0, SAME(martin1) },
	{ SSTV_MARTIN2, "Martin 2", 40, SSTV_COLOR_RGB, 320, 256, 256, 1, 0, SAME(martin2) },
	{ SSTV_SCOTTIE1, "Scottie 1", 60, SSTV_COLOR_RGB, 320, 256, 256, 1, 9000, SAME(scottie1) },
	{ SSTV_SCOTTIE2, "Scottie 2", 56, SSTV_COLOR_RGB, 320, 256, 256, 1, 9000, SAME(scottie2) },
	{ SSTV_PD50, "PD 50", 93, SSTV_COLOR_PD, 320, 256, 128, 2, 0, SAME(pd50) },
	{ SSTV_PD90, "PD 90", 99, SSTV_COLOR_PD, 320, 256, 128, 2, 0, SAME(pd90) },
};

const sstv_mode_t *sstv_mode(sstv_mode_id_t id)
{
	return (unsigned)id < SSTV_MODE_COUNT ? &modes[id] : NULL;
}

const sstv_mode_t *sstv_mode_by_vis(uint8_t vis)
{
	for (unsigned i = 0; i < SSTV_MODE_COUNT; i++) {
		if (modes[i].vis == vis) {
			return &modes[i];
		}
	}
	return NULL;
}

uint32_t sstv_line_us(const sstv_mode_t *m, uint16_t line)
{
	unsigned p = line & 1u;
	uint32_t us = 0;
	for (unsigned i = 0; i < m->nseg[p]; i++) {
		us += m->seg[p][i].us;
	}
	return us;
}

// The VIS header: 300 ms leader, 10 ms break, 300 ms leader, ten 30 ms bits (start, 7 data, parity, stop)
#define SSTV_VIS_US	(300000u + 10000u + 300000u + 10u * 30000u)

uint32_t sstv_duration_ms(const sstv_mode_t *m)
{
	uint32_t us = SSTV_VIS_US + m->start_us;
	for (uint16_t l = 0; l < m->lines; l++) {
		us += sstv_line_us(m, l);
	}
	return (us + 500u) / 1000u;
}

uint16_t sstv_value_hz(uint8_t v)
{
	return (uint16_t)(SSTV_HZ_BLACK + ((uint32_t)v * (SSTV_HZ_WHITE - SSTV_HZ_BLACK) + 127u) / 255u);
}

static uint8_t clamp8(int32_t v)
{
	return (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v);
}

// Coefficients in 1/256: Y = .299 R + .587 G + .114 B, B-Y x .564, R-Y x .713 (the full range JPEG form)
void sstv_rgb_yuv(const uint8_t *rgb, uint8_t *y, uint8_t *u, uint8_t *v)
{
	int32_t r = rgb[0], g = rgb[1], b = rgb[2];
	*y = clamp8((77 * r + 150 * g + 29 * b + 128) >> 8);
	*u = clamp8((-43 * r - 85 * g + 128 * b + 32768 + 128) >> 8);
	*v = clamp8((128 * r - 107 * g - 21 * b + 32768 + 128) >> 8);
}

void sstv_yuv_rgb(uint8_t y, uint8_t u, uint8_t v, uint8_t *rgb)
{
	int32_t cb = (int32_t)u - 128, cr = (int32_t)v - 128;
	// 1.402, .344, .714, 1.772 in 1/256; + 65536 keeps the shift on a positive number (rounding down, not to zero)
	rgb[0] = clamp8(y + ((359 * cr + 65536 + 128) >> 8) - 256);
	rgb[1] = clamp8(y - ((88 * cb + 183 * cr + 65536 + 128) >> 8) + 256);
	rgb[2] = clamp8(y + ((454 * cb + 65536 + 128) >> 8) - 256);
}

uint8_t sstv_hz_value(int32_t hz)
{
	int32_t v = ((hz - (int32_t)SSTV_HZ_BLACK) * 255 + (int32_t)(SSTV_HZ_WHITE - SSTV_HZ_BLACK) / 2) /
		    (int32_t)(SSTV_HZ_WHITE - SSTV_HZ_BLACK);
	return (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v);
}

// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// SSTV encoder (sstv.h, docs/spec/sstv.md 3): the VIS header and the mode's lines as one phase continuous tone. The
// time within a segment carries its remainder into the next, so the line clock stays exact at any sample rate that
// divides 1 MHz.
#include <string.h>
#include "sstv/sstv.h"
#include "sstv/sstv_sine.h"

static void hdr_add(sstv_enc_t *e, uint8_t kind, uint16_t hz, uint32_t us)
{
	sstv_seg_t *s = &e->hdr[e->nhdr++];
	s->kind = kind;
	s->ch = 0;
	s->hz = hz;
	s->us = us;
}

static void hdr_build(sstv_enc_t *e)
{
	uint8_t vis = e->m->vis, ones = 0;
	hdr_add(e, SSTV_SEG_TONE, SSTV_HZ_LEADER, 300000);
	hdr_add(e, SSTV_SEG_TONE, SSTV_HZ_SYNC, 10000);
	hdr_add(e, SSTV_SEG_TONE, SSTV_HZ_LEADER, 300000);
	hdr_add(e, SSTV_SEG_TONE, SSTV_HZ_SYNC, 30000);		// start bit
	for (unsigned i = 0; i < 7; i++) {
		bool one = (vis >> i) & 1u;
		ones += one;
		hdr_add(e, SSTV_SEG_TONE, one ? SSTV_HZ_VIS_ONE : SSTV_HZ_VIS_ZERO, 30000);
	}
	// Even parity over the 7 data bits and this one
	hdr_add(e, SSTV_SEG_TONE, (ones & 1u) ? SSTV_HZ_VIS_ONE : SSTV_HZ_VIS_ZERO, 30000);
	hdr_add(e, SSTV_SEG_TONE, SSTV_HZ_SYNC, 30000);		// stop bit
	if (e->m->start_us != 0) {
		hdr_add(e, SSTV_SEG_SYNC, SSTV_HZ_SYNC, e->m->start_us);
	}
}

static bool get_row(sstv_enc_t *e, uint16_t row, uint8_t *rgb)
{
	if (row >= e->m->height) {
		row = (uint16_t)(e->m->height - 1);
	}
	if (!e->row_fn(e->ctx, row, rgb, e->m->width)) {
		e->aborted = true;
		e->stop = true;
		return false;
	}
	return true;
}

// The channels of transmitted line e->line, from the image rows it carries
static bool load_line(sstv_enc_t *e)
{
	const sstv_mode_t *m = e->m;
	uint16_t w = m->width;
	uint8_t y, u, v, y2, u2, v2;

	switch (m->color) {
	case SSTV_COLOR_RGB:
		if (!get_row(e, e->line, e->rgb[0])) {
			return false;
		}
		for (uint16_t x = 0; x < w; x++) {
			e->val[SSTV_CH_R][x] = e->rgb[0][3 * x];
			e->val[SSTV_CH_G][x] = e->rgb[0][3 * x + 1];
			e->val[SSTV_CH_B][x] = e->rgb[0][3 * x + 2];
		}
		break;
	case SSTV_COLOR_YUV:
		if (!get_row(e, e->line, e->rgb[0])) {
			return false;
		}
		for (uint16_t x = 0; x < w; x++) {
			sstv_rgb_yuv(&e->rgb[0][3 * x], &e->val[SSTV_CH_Y][x], &e->val[SSTV_CH_U][x],
				     &e->val[SSTV_CH_V][x]);
		}
		break;
	case SSTV_COLOR_YUV_ALT: {
		// The pair's two rows: this line's luminance, and the color difference both rows share
		uint16_t base = e->line & (uint16_t)~1u;
		if (!get_row(e, base, e->rgb[0]) || !get_row(e, (uint16_t)(base + 1), e->rgb[1])) {
			return false;
		}
		bool odd = e->line & 1u;
		for (uint16_t x = 0; x < w; x++) {
			sstv_rgb_yuv(&e->rgb[0][3 * x], &y, &u, &v);
			sstv_rgb_yuv(&e->rgb[1][3 * x], &y2, &u2, &v2);
			e->val[SSTV_CH_Y][x] = odd ? y2 : y;
			e->val[SSTV_CH_U][x] = (uint8_t)((u + u2 + 1) / 2);
			e->val[SSTV_CH_V][x] = (uint8_t)((v + v2 + 1) / 2);
		}
		break;
	}
	case SSTV_COLOR_PD:
		if (!get_row(e, (uint16_t)(2 * e->line), e->rgb[0]) ||
		    !get_row(e, (uint16_t)(2 * e->line + 1), e->rgb[1])) {
			return false;
		}
		for (uint16_t x = 0; x < w; x++) {
			sstv_rgb_yuv(&e->rgb[0][3 * x], &y, &u, &v);
			sstv_rgb_yuv(&e->rgb[1][3 * x], &y2, &u2, &v2);
			e->val[SSTV_CH_Y][x] = y;
			e->val[SSTV_CH_Y2][x] = y2;
			e->val[SSTV_CH_U][x] = (uint8_t)((u + u2 + 1) / 2);
			e->val[SSTV_CH_V][x] = (uint8_t)((v + v2 + 1) / 2);
		}
		break;
	default:
		e->stop = true;
		return false;
	}
	return true;
}

bool sstv_enc_init(sstv_enc_t *e, sstv_mode_id_t mode, uint32_t rate, int16_t amp, bool vis, sstv_row_fn row_fn,
		   void *ctx)
{
	memset(e, 0, sizeof(*e));
	e->m = sstv_mode(mode);
	if (e->m == NULL || row_fn == NULL || rate == 0 || rate > 48000u || 1000000u % rate != 0) {
		return false;
	}
	e->step_us = 1000000u / rate;
	e->inc_per_hz = (uint32_t)(((uint64_t)1 << 32) / rate);
	e->amp = amp;
	e->row_fn = row_fn;
	e->ctx = ctx;
	if (vis) {
		hdr_build(e);
	} else if (e->m->start_us != 0) {
		hdr_add(e, SSTV_SEG_SYNC, SSTV_HZ_SYNC, e->m->start_us);
	}
	e->in_hdr = e->nhdr != 0;
	if (!e->in_hdr) {
		load_line(e);
	}
	return true;
}

static const sstv_seg_t *cur_seg(const sstv_enc_t *e)
{
	if (e->in_hdr) {
		return &e->hdr[e->seg];
	}
	return &e->m->seg[e->line & 1u][e->seg];
}

// Past the current segment: the next one, the first line after the header, or the next line
static void advance(sstv_enc_t *e)
{
	e->seg++;
	if (e->in_hdr) {
		if (e->seg < e->nhdr) {
			return;
		}
		e->in_hdr = false;
		e->seg = 0;
		e->line = 0;
		load_line(e);
		return;
	}
	if (e->seg < e->m->nseg[e->line & 1u]) {
		return;
	}
	e->seg = 0;
	e->line++;
	if (e->line >= e->m->lines) {
		e->stop = true;
		return;
	}
	load_line(e);
}

size_t sstv_enc(sstv_enc_t *e, int16_t *out, size_t max)
{
	size_t n = 0;
	while (n < max && !e->stop) {
		const sstv_seg_t *s = cur_seg(e);
		if (e->t >= s->us) {
			e->t -= s->us;
			advance(e);
			continue;
		}
		uint32_t hz = s->hz;
		if (s->kind == SSTV_SEG_PIX) {
			uint32_t x = e->t * e->m->width / s->us;	// under 2^26: a scan is at most 170 ms
			hz = sstv_value_hz(e->val[s->ch][x]);
		}
		e->phase += hz * e->inc_per_hz;
		out[n++] = (int16_t)(((int32_t)sstv_sine[e->phase >> 24] * e->amp) >> 15);
		e->t += e->step_us;
	}
	e->samples += (uint32_t)n;
	return n;
}

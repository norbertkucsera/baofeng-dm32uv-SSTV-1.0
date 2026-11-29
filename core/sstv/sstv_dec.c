// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// SSTV decoder (sstv.h, docs/spec/sstv.md 4).
//
// Frequency: a 31-tap Hilbert FIR (Hamming window, flat within 0.3 % from 1 to 2.5 kHz at 8 kHz) makes the analytic
// signal, a CORDIC gives its phase, and the phase step per sample is the instantaneous frequency. A 1 ms moving
// average of it (fa) drives the slow decisions: the leader, the start bit and the line syncs. Pixels use the per
// sample value, binned by time.
//
// Timing: all times are us of a free running sample clock (wrapping; only differences are used). The VIS start
// bit's edge fixes the picture's start. From there each line starts where the previous one ended, and every line
// sync found near where the line clock expects it moves the clock half way to it and nudges the line length (a
// sender whose clock is off by up to 0.5 %).
#include <string.h>
#include "sstv/sstv.h"

// Hilbert taps 1, 3, ... 15 (Q15); the even ones are 0 and the odd negative ones mirror these
static const int16_t hilbert[8] = { 20651, 6343, 3213, 1753, 922, 440, 192, 111 };
#define HC	15u	// the FIR's center: its delay in samples

// atan(2^-i) in 1/65536 of a turn
static const uint16_t atan_tab[14] = { 8192, 4836, 2555, 1297, 651, 326, 163, 81, 41, 20, 10, 5, 3, 1 };

#define LEADER_TOL	150	// Hz around 1900 that count as leader
#define LEADER_MIN_US	150000u	// leader heard this long before the start bit is looked for
#define LEADER_GAP_US	100000u	// leader lost this long: give up
#define LEADER_MAX_US	1500000u
#define LOW_HZ		1500	// under it (averaged): the break or the start bit
#define START_MIN_US	20000u	// a low run this long is the start bit, a shorter one the break
#define SYNC_HZ		1350	// under it (averaged) during the picture: a sync pulse
#define NO_SYNC_LINES	12u	// lines without a sync before the picture is given up
#define RATE_TOL_PPM	5000u	// line length correction limit
#define QUIET_LEVEL	100u	// mean |sample| under this for a millisecond is silence (the squelch shut)
#define QUIET_END_MS	500u	// silence this long ends a picture

// Phase of (x, y) in 1/65536 of a turn
static int16_t phase_of(int32_t x, int32_t y)
{
	int32_t a = 0;
	if (x == 0 && y == 0) {
		return 0;
	}
	if (x < 0) {
		x = -x;
		y = -y;
		a = 32768;
	}
	// Scale up to about 2^20 so the shifts keep their precision on quiet audio
	uint32_t mag = (uint32_t)x + (uint32_t)(y < 0 ? -y : y);
	int sh = __builtin_clz(mag) - 11;
	if (sh > 0) {
		x = (int32_t)((uint32_t)x << sh);	// a left shift of a negative number is undefined in C
		y = (int32_t)((uint32_t)y << sh);
	} else if (sh < 0) {
		x >>= -sh;
		y >>= -sh;
	}
	for (unsigned i = 0; i < 14; i++) {
		int32_t dx = x >> i, dy = y >> i;
		if (y > 0) {
			x += dy;
			y -= dx;
			a += atan_tab[i];
		} else {
			x -= dy;
			y += dx;
			a -= atan_tab[i];
		}
	}
	return (int16_t)(uint16_t)(uint32_t)a;
}

static inline int16_t age(const sstv_dec_t *d, unsigned k)
{
	int i = (int)d->xi - (int)k;
	return d->x[i < 0 ? i + (int)SSTV_HILBERT_TAPS : i];
}

// Instantaneous and averaged frequency of the newest sample
static void freq(sstv_dec_t *d, int16_t s)
{
	d->xi = (uint8_t)((d->xi + 1u) % SSTV_HILBERT_TAPS);
	d->x[d->xi] = s;
	int32_t q = 0;
	for (unsigned m = 1, j = 0; m <= HC; m += 2, j++) {
		q += (int32_t)hilbert[j] * ((int32_t)age(d, HC + m) - (int32_t)age(d, HC - m));
	}
	int16_t ph = phase_of(age(d, HC), q >> 15);
	int16_t step = (int16_t)(uint16_t)((uint16_t)ph - (uint16_t)d->last_phase);
	d->last_phase = ph;
	int16_t f = (int16_t)(((int32_t)step * (int32_t)d->rate) >> 16);
	// Pixels take a [1 2 1] / 4 smoothing of it: noise on the phase step is nearly white, the pixels' content isn't
	d->f = (int16_t)(((int32_t)f + 2 * (int32_t)d->f1 + (int32_t)d->f2) / 4);
	d->f2 = d->f1;
	d->f1 = f;

	// Level, for the squelch closing during a picture
	d->lvl_sum += (uint32_t)(s < 0 ? -(int32_t)s : s);
	if (++d->lvl_n >= d->avg_len) {
		d->quiet_ms = d->lvl_sum / d->lvl_n < QUIET_LEVEL ? (uint16_t)(d->quiet_ms + 1u) : 0;
		d->lvl_sum = 0;
		d->lvl_n = 0;
	}

	d->avg_sum += f - d->avg_ring[d->avg_i];
	d->avg_ring[d->avg_i] = f;
	d->avg_i = (uint8_t)((d->avg_i + 1u) % d->avg_len);
	d->fa = (int16_t)(d->avg_sum / d->avg_len);
}

bool sstv_dec_init(sstv_dec_t *d, uint32_t rate, const sstv_dec_cb_t *cb, void *ctx)
{
	memset(d, 0, sizeof(*d));
	if (rate < 4000u || rate > 16000u || 1000000u % rate != 0 || cb == NULL) {
		return false;
	}
	d->rate = rate;
	d->step_us = 1000000u / rate;
	d->avg_len = (uint8_t)(rate / 1000u);
	d->cb = *cb;
	d->ctx = ctx;
	return true;
}

static void to_idle(sstv_dec_t *d)
{
	d->state = SSTV_DEC_IDLE;
	d->run = false;
	d->low = false;
}

static void end_image(sstv_dec_t *d, bool complete)
{
	d->images++;
	if (complete) {
		d->complete++;
	}
	if (d->cb.end != NULL) {
		d->cb.end(d->ctx, d->m, d->rows_out, complete);
	}
	to_idle(d);
}

void sstv_dec_reset(sstv_dec_t *d)
{
	if (d->state == SSTV_DEC_IMAGE) {
		end_image(d, false);
	}
	to_idle(d);
}

static inline unsigned par(const sstv_dec_t *d, uint16_t line)
{
	return (line + d->par_shift) & 1u;
}

static void clear_scan(sstv_dec_t *d)
{
	memset(d->acc, 0, sizeof(d->acc));
	memset(d->cnt, 0, sizeof(d->cnt));
}

static void start_image(sstv_dec_t *d, const sstv_mode_t *m)
{
	d->m = m;
	d->img_t0 = d->vis_t0 + 300000u + m->start_us;
	d->line = 0;
	d->seg = 0;
	d->par_shift = 0;
	d->line_start_q4 = 0;
	for (unsigned p = 0; p < 2; p++) {
		uint32_t off = 0;
		d->sync_end[p] = 0;
		d->sync_us[p] = 0;
		for (unsigned i = 0; i < m->nseg[p] && i < 16u; i++) {
			d->seg_off[p][i] = off;
			off += m->seg[p][i].us;
			if (m->seg[p][i].kind == SSTV_SEG_SYNC) {
				d->sync_end[p] = off;
				d->sync_us[p] = m->seg[p][i].us;
			}
		}
		d->line_len_q4[p] = off * 16u;
		d->line_nom_q4[p] = off * 16u;
	}
	memset(d->val, 128, sizeof(d->val));
	memset(d->yprev, 0, sizeof(d->yprev));
	clear_scan(d);
	d->sep_sum = 0;
	d->sep_n = 0;
	d->rows_out = 0;
	d->no_sync = 0;
	d->synced = false;
	d->sync_next = false;
	d->sync_low = false;
	d->state = SSTV_DEC_IMAGE;
	if (d->cb.start != NULL) {
		d->cb.start(d->ctx, m);
	}
}

// The scan of segment i is over: its pixel values, with pixels no sample landed on filled in from their neighbors
static void finish_seg(sstv_dec_t *d, unsigned i)
{
	unsigned p = par(d, d->line);
	const sstv_seg_t *s = &d->m->seg[p][i];
	if (s->kind != SSTV_SEG_PIX) {
		return;
	}
	uint8_t *v = d->val[s->ch];
	uint16_t w = d->m->width;
	int last = -1;
	for (uint16_t x = 0; x < w; x++) {
		if (d->cnt[x] == 0) {
			continue;
		}
		v[x] = (uint8_t)(d->acc[x] / d->cnt[x]);
		if (last < 0) {
			for (int k = 0; k < x; k++) {
				v[k] = v[x];
			}
		} else {
			for (int k = last + 1; k < x; k++) {
				v[k] = (uint8_t)(v[last] + ((int)v[x] - (int)v[last]) * (k - last) / (x - last));
			}
		}
		last = x;
	}
	for (int k = last + 1; last >= 0 && k < w; k++) {
		v[k] = v[last];
	}
	clear_scan(d);
}

static void emit(sstv_dec_t *d, uint16_t row, const uint8_t *a, const uint8_t *b, const uint8_t *c, bool yuv)
{
	if (row >= d->m->height) {
		return;
	}
	for (uint16_t x = 0; x < d->m->width; x++) {
		uint8_t *o = &d->rgb[3 * x];
		if (yuv) {
			sstv_yuv_rgb(a[x], b[x], c[x], o);
		} else {
			o[0] = a[x];
			o[1] = b[x];
			o[2] = c[x];
		}
	}
	if (d->cb.row != NULL) {
		d->cb.row(d->ctx, row, d->rgb, d->m->width);
	}
	d->rows_out = (uint16_t)(row + 1u);
}

static void finish_line(sstv_dec_t *d)
{
	const sstv_mode_t *m = d->m;
	unsigned p = par(d, d->line);
	for (unsigned i = d->seg; i < m->nseg[p]; i++) {
		finish_seg(d, i);
	}
	uint8_t (*v)[SSTV_WIDTH_MAX] = d->val;

	switch (m->color) {
	case SSTV_COLOR_RGB:
		emit(d, d->line, v[SSTV_CH_R], v[SSTV_CH_G], v[SSTV_CH_B], false);
		break;
	case SSTV_COLOR_YUV:
		emit(d, d->line, v[SSTV_CH_Y], v[SSTV_CH_U], v[SSTV_CH_V], true);
		break;
	case SSTV_COLOR_YUV_ALT:
		// The separator says which color difference this line carried. Lines taken for the wrong parity put it in
		// the other channel: swap them and follow the sender from here on
		if (d->sep_n != 0) {
			bool odd = d->sep_sum / (int32_t)d->sep_n > (int32_t)SSTV_HZ_LEADER;
			if (odd != (p == 1u)) {
				uint8_t t[SSTV_WIDTH_MAX];
				memcpy(t, v[SSTV_CH_U], sizeof(t));
				memcpy(v[SSTV_CH_U], v[SSTV_CH_V], sizeof(t));
				memcpy(v[SSTV_CH_V], t, sizeof(t));
				d->par_shift ^= 1u;
				p ^= 1u;
			}
		}
		if (p == 0u) {
			memcpy(d->yprev, v[SSTV_CH_Y], sizeof(d->yprev));
		} else {
			if (d->line > 0) {
				emit(d, (uint16_t)(d->line - 1u), d->yprev, v[SSTV_CH_U], v[SSTV_CH_V], true);
			}
			emit(d, d->line, v[SSTV_CH_Y], v[SSTV_CH_U], v[SSTV_CH_V], true);
		}
		break;
	case SSTV_COLOR_PD:
		emit(d, (uint16_t)(2u * d->line), v[SSTV_CH_Y], v[SSTV_CH_U], v[SSTV_CH_V], true);
		emit(d, (uint16_t)(2u * d->line + 1u), v[SSTV_CH_Y2], v[SSTV_CH_U], v[SSTV_CH_V], true);
		break;
	default:
		break;
	}

	d->no_sync = d->synced ? 0 : (uint8_t)(d->no_sync + 1u);
	d->synced = d->sync_next;
	d->sync_next = false;
	d->sep_sum = 0;
	d->sep_n = 0;
	d->line_start_q4 += d->line_len_q4[p];
	d->line++;
	d->seg = 0;
	clear_scan(d);
	if (d->line >= m->lines) {
		end_image(d, true);
	} else if (d->no_sync >= NO_SYNC_LINES) {
		end_image(d, false);
	}
}

static uint32_t clamp_len(uint32_t len, uint32_t nom)
{
	uint32_t tol = nom / (1000000u / RATE_TOL_PPM);
	return len < nom - tol ? nom - tol : len > nom + tol ? nom + tol : len;
}

// A sync pulse ended at time te: pull the line clock towards it when it is near where this line's or the next one's
// sync should end
static void sync_found(sstv_dec_t *d, uint32_t te)
{
	uint32_t rel_q4 = (te - d->img_t0) * 16u;
	unsigned p = par(d, d->line), pn = par(d, (uint16_t)(d->line + 1u));
	int32_t best = 0;
	int which = -1;
	for (int k = 0; k < 2; k++) {
		unsigned pp = k == 0 ? p : pn;
		if (d->sync_end[pp] == 0) {
			continue;
		}
		uint32_t exp_q4 = d->line_start_q4 + (k == 0 ? 0u : d->line_len_q4[p]) + d->sync_end[pp] * 16u;
		int32_t err = (int32_t)(rel_q4 - exp_q4);
		uint32_t win = d->line_nom_q4[pp] / 8u;
		win = win < 3000u * 16u ? 3000u * 16u : win > 20000u * 16u ? 20000u * 16u : win;
		int32_t mag = err < 0 ? -err : err;
		if ((uint32_t)mag <= win && (which < 0 || mag < (best < 0 ? -best : best))) {
			best = err;
			which = k;
		}
	}
	if (which < 0) {
		return;
	}
	d->syncs++;
	d->line_start_q4 += (uint32_t)(best / 2);
	for (unsigned pp = 0; pp < 2; pp++) {
		d->line_len_q4[pp] = clamp_len((uint32_t)((int32_t)d->line_len_q4[pp] + best / 16), d->line_nom_q4[pp]);
	}
	if (which == 0) {
		d->synced = true;
	} else {
		d->sync_next = true;
	}
}

static void image_sample(sstv_dec_t *d, uint32_t t)
{
	const sstv_mode_t *m = d->m;
	uint32_t half_avg = (uint32_t)d->avg_len * d->step_us / 2u;

	// Sync pulses, on the averaged frequency
	if (d->fa < SYNC_HZ) {
		if (!d->sync_low) {
			d->sync_low = true;
			d->sync_t0 = t;
		}
	} else if (d->sync_low) {
		d->sync_low = false;
		uint32_t dur = t - d->sync_t0, want = d->sync_us[par(d, d->line)];
		if (want == 0) {
			want = d->sync_us[par(d, (uint16_t)(d->line + 1u))];
		}
		if (want != 0 && dur >= want / 2u && dur <= want * 2u && (int32_t)(t - d->img_t0) >= 0) {
			sync_found(d, t - half_avg);
		}
	}

	int32_t rel = (int32_t)(t - d->img_t0);
	if (rel < 0) {
		return;
	}
	uint32_t rel_q4 = (uint32_t)rel * 16u;
	unsigned p = par(d, d->line);
	while ((int32_t)(rel_q4 - d->line_start_q4) >= (int32_t)d->line_len_q4[p]) {
		finish_line(d);
		if (d->state != SSTV_DEC_IMAGE) {
			return;
		}
		p = par(d, d->line);
	}
	int32_t pos_q4 = (int32_t)(rel_q4 - d->line_start_q4);
	if (pos_q4 < 0) {
		return;
	}
	uint32_t pos = (uint32_t)pos_q4 >> 4;
	unsigned i = 0;
	while (i + 1u < m->nseg[p] && pos >= d->seg_off[p][i + 1u]) {
		i++;
	}
	if (i < d->seg) {
		return;		// the clock stepped back into a segment already closed
	}
	while (d->seg < i) {
		finish_seg(d, d->seg);
		d->seg++;
	}
	const sstv_seg_t *s = &m->seg[p][i];
	if (s->kind == SSTV_SEG_PIX) {
		uint32_t x = (pos - d->seg_off[p][i]) * m->width / s->us;
		if (x < m->width && d->cnt[x] < 255u) {
			d->acc[x] = (uint16_t)(d->acc[x] + sstv_hz_value(d->f));
			d->cnt[x]++;
		}
	} else if (m->color == SSTV_COLOR_YUV_ALT && s->kind == SSTV_SEG_TONE && s->us == 4500u) {
		d->sep_sum += d->f;
		d->sep_n++;
	}
}

void sstv_dec(sstv_dec_t *d, const int16_t *s, size_t n)
{
	uint32_t half_avg = (uint32_t)d->avg_len * d->step_us / 2u;
	for (size_t k = 0; k < n; k++) {
		freq(d, s[k]);
		uint32_t t = d->t;
		d->t += d->step_us;
		int32_t fa = d->fa;
		bool leader = fa > (int32_t)SSTV_HZ_LEADER - LEADER_TOL && fa < (int32_t)SSTV_HZ_LEADER + LEADER_TOL;

		switch (d->state) {
		case SSTV_DEC_IDLE:
			if (!leader) {
				d->run = false;
			} else if (!d->run) {
				d->run = true;
				d->run_t0 = t;
			} else if (t - d->run_t0 >= LEADER_MIN_US) {
				d->state = SSTV_DEC_LEADER;
				d->lead_t0 = t;
				d->lead_last = t;
				d->low = false;
			}
			break;
		case SSTV_DEC_LEADER:
			if (fa < LOW_HZ) {
				if (!d->low) {
					d->low = true;
					d->low_t0 = t - half_avg;
				} else if (t - d->low_t0 >= START_MIN_US) {
					d->state = SSTV_DEC_VIS;
					d->vis_t0 = d->low_t0;
					memset(d->bit_sum, 0, sizeof(d->bit_sum));
					memset(d->bit_n, 0, sizeof(d->bit_n));
				}
			} else {
				d->low = false;		// a low run shorter than the start bit: the break
				if (leader) {
					d->lead_last = t;
				}
				if (t - d->lead_last > LEADER_GAP_US || t - d->lead_t0 > LEADER_MAX_US) {
					to_idle(d);
				}
			}
			break;
		case SSTV_DEC_VIS: {
			uint32_t rel = t - d->vis_t0;
			if (rel >= 30000u * 9u) {
				// Start bit, 7 data bits LSB first (1100 Hz = 1), even parity, stop bit
				uint8_t code = 0, ones = 0;
				bool ok = true;
				for (unsigned i = 0; i < 8; i++) {
					if (d->bit_n[i] == 0) {
						ok = false;
						break;
					}
					bool one = d->bit_sum[i] / d->bit_n[i] < (int32_t)SSTV_HZ_SYNC;
					ones += one;
					if (i < 7 && one) {
						code |= (uint8_t)(1u << i);
					}
				}
				const sstv_mode_t *m = ok && (ones & 1u) == 0 ? sstv_mode_by_vis(code) : NULL;
				if (m == NULL) {
					d->vis_bad++;
					to_idle(d);
				} else {
					d->vis_ok++;
					start_image(d, m);
				}
				break;
			}
			if (rel >= 30000u) {
				unsigned b = rel / 30000u - 1u;
				uint32_t in = rel % 30000u;
				if (b < 8u && in >= 6000u && in < 24000u) {
					d->bit_sum[b] += d->f;
					d->bit_n[b]++;
				}
			}
			break;
		}
		case SSTV_DEC_IMAGE:
			if (d->quiet_ms >= QUIET_END_MS) {
				end_image(d, false);
				break;
			}
			image_sample(d, t);
			break;
		}
	}
}

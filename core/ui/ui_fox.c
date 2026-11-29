// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Tools > Fox hunt (docs/spec/fox-hunt.md 4): the channel or VFO's signal strength in dBm and S units, a bar on a scale
// that follows the last 30 s, the peak, and the 30 s history as columns. OK turns the tone on and off, # (menu)
// starts the peak and the history again. The hunt runs while this screen is open.
#include "config.h"
#include <string.h>
#include "ui_nav.h"
#include "ui_screens.h"
#include "ui_svc.h"
#include "fmt.h"
#include "i18n.h"

#if CONFIG_FOX

static fox_view_t fv;
static bool avail;

// IARU Region 1, VHF and up: S9 = -93 dBm, 6 dB per S unit
#define S9_DBM		(-93)

static void s_units(sbuf_t *b, int16_t dbm)
{
	if (dbm > S9_DBM) {
		sb_str(b, "S9+");
		sb_u32(b, (uint32_t)(dbm - S9_DBM), 1);
		return;
	}
	int s = 9 - (S9_DBM - dbm + 5) / 6;
	sb_chr(b, 'S');
	sb_u32(b, (uint32_t)(s < 0 ? 0 : s), 1);
}

static void dbm_text(sbuf_t *b, int16_t dbm)
{
	if (dbm < 0) {
		sb_chr(b, '-');
		sb_u32(b, (uint32_t)-dbm, 1);
	} else {
		sb_u32(b, (uint32_t)dbm, 1);
	}
}

static int x_of(int16_t dbm, int x0, int w)
{
	return x0 + (int)((uint32_t)fox_pos(dbm, fv.lo, fv.hi) * (uint32_t)(w - 1) / 256u);
}

static void fox_draw(void)
{
	const radio_view_t *rv = ui_view();
	const font_t *sf = ui_layout.small, *lf = ui_layout.large != NULL ? ui_layout.large : ui_layout.medium;
	char s[48];
	sbuf_t b;
	avail = ui_svc_fox_get(&fv);
	gfx_clear(ui_col.bg);
	int W = gfx_width();
	int y = ui_draw_top(rv, &ui_st, TR(FOX_TITLE, "Fox hunt"), "") + 2;

	// Where: the channel's name and its receive frequency
	sb_init(&b, s, sizeof s);
	sb_freq(&b, rv->ch.rx_hz);
	sb_chr(&b, ' ');
	sb_str(&b, rv->ch.name);
	char fit[48];
	gfx_text_fit(sf, s, W, fit, sizeof fit);
	gfx_text(sf, 0, y, fit, ui_col.dim);
	y += sf->h + 2;

	if (!avail || !fv.have) {
		gfx_text(sf, 0, y, avail ? TR(FOX_WAITING, "Listening...") : TR(FOX_UNAVAILABLE, "Fox hunt unavailable"),
			 avail ? ui_col.dim : ui_col.warn);
		ui_draw_bottom(&ui_st, TR(FOX_HINT, "OK tone  # clear  Back"));
		ui_draw_banner(&ui_st);
		return;
	}

	// The level, big, and its S units beside it
	uint16_t pos = fox_pos(fv.level, fv.lo, fv.hi);
	color_t lc = pos >= 192 ? ui_col.tx : pos >= 96 ? ui_col.rx : ui_col.fg;
	sb_init(&b, s, sizeof s);
	dbm_text(&b, fv.level);
	int x = gfx_text(lf, 0, y, s, lc);
	gfx_text(sf, x + 2, y + lf->h - sf->h, "dBm", ui_col.dim);
	sb_init(&b, s, sizeof s);
	s_units(&b, fv.level);
	gfx_text(sf, W - gfx_text_width(sf, s), y + lf->h - sf->h, s, ui_col.fg);
	y += lf->h + 3;

	// The bar on the scale, the peak as a mark
	int bar_h = sf->h > 8 ? sf->h : 8;
	gfx_rect(0, y, W, bar_h, ui_col.line);
	int fill = x_of(fv.level, 1, W - 2) - 1;
	if (fill > 0)
		gfx_fill(1, y + 1, fill, bar_h - 2, lc);
	if (fv.peak >= fv.lo)
		gfx_vline(x_of(fv.peak, 1, W - 2), y, bar_h, ui_col.warn);
	y += bar_h + 1;

	// The scale's ends and the peak
	sb_init(&b, s, sizeof s);
	dbm_text(&b, fv.lo);
	gfx_text(sf, 0, y, s, ui_col.dim);
	sb_init(&b, s, sizeof s);
	sb_str(&b, TR(FOX_PEAK, "Peak"));
	sb_chr(&b, ' ');
	dbm_text(&b, fv.peak);
	gfx_text(sf, (W - gfx_text_width(sf, s)) / 2, y, s, ui_col.warn);
	sb_init(&b, s, sizeof s);
	dbm_text(&b, fv.hi);
	gfx_text(sf, W - gfx_text_width(sf, s), y, s, ui_col.dim);
	y += sf->h + 3;

	// The history: a column per point, newest on the right, on the same scale
	int h = ui_layout.hint_y - y - 2;
	if (h >= 8 && fv.n > 0) {
		gfx_rect(0, y, W, h, ui_col.line);
		int cw = (W - 2) / FOX_HIST;
		if (cw < 1)
			cw = 1;
		int shown = (W - 2) / cw;
		int first = fv.n > shown ? fv.n - shown : 0;
		int x0 = W - 1 - (fv.n - first) * cw;
		for (int i = first; i < fv.n; i++) {
			int ch = (int)((uint32_t)fox_pos(fv.hist[i], fv.lo, fv.hi) * (uint32_t)(h - 2) / 256u);
			if (ch > 0)
				gfx_fill(x0 + (i - first) * cw, y + h - 1 - ch, cw, ch, i == fv.n - 1 ? lc : ui_col.rx);
		}
	}

	ui_draw_bottom(&ui_st, fv.tone ? TR(FOX_HINT, "OK tone  # clear  Back") : TR(FOX_HINT_MUTED, "OK tone (off)  # clear"));
	ui_draw_banner(&ui_st);
}

static bool fox_key(const input_event_t *ev)
{
	if (ev->gesture != GESTURE_PRESS)
		return false;
	switch (ev->action) {
	case ACT_SELECT:
		ui_svc_fox_tone(!fv.tone);
		fv.tone = !fv.tone;
		ui_toast(fv.tone ? TR(FOX_TOAST_TONE_ON, "Tone on") : TR(FOX_TOAST_TONE_OFF, "Tone off"));
		ui_dirty();
		return true;
	case ACT_CONTEXT:
		ui_svc_fox_clear();
		ui_toast(TR(FOX_TOAST_CLEARED, "Peak and history cleared"));
		ui_dirty();
		return true;
	default:
		return false;
	}
}

static void fox_enter(void)
{
	ui_svc_fox_enable(true);
	avail = ui_svc_fox_get(&fv);
}

static void fox_leave(void)
{
	ui_svc_fox_enable(false);
}

const ui_scr_def_t ui_fox_screen = {
	.name = "fox", .flags = SF_FIELD, .draw = fox_draw, .key = fox_key, .enter = fox_enter, .leave = fox_leave,
};

#endif

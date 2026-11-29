// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Tools > Parrot (docs/spec/parrot.md 5): on or off, what it is doing (listening, recording, replaying, or why it
// can't), the last recording and the replays. OK turns it on and off; # (menu) sends the last recording again. It
// keeps running after this screen is left, with "Parrot" on the home screen, until turned off.
#include "config.h"
#include <string.h>
#include "ui_nav.h"
#include "ui_screens.h"
#include "ui_svc.h"
#include "fmt.h"
#include "i18n.h"

#if CONFIG_PARROT

static parrot_status_t ps;
static bool avail;

static void seconds(sbuf_t *b, uint32_t ms)
{
	sb_u32(b, ms / 1000u, 1);
	sb_chr(b, '.');
	sb_u32(b, (ms % 1000u) / 100u, 1);
	sb_str(b, " s");
}

static const char *why(parrot_err_t e)
{
	switch (e) {
	case PARROT_ERR_NOT_FM: return TR(PARROT_MSG_NOT_FM, "Pick an FM channel");
	case PARROT_ERR_APRS: return TR(PARROT_MSG_APRS, "APRS uses this frequency");
	case PARROT_ERR_SSTV: return TR(PARROT_MSG_SSTV, "SSTV has the audio");
	case PARROT_ERR_NO_MEMORY: return TR(PARROT_MSG_NO_MEMORY, "Not now: DMR voice uses the memory");
	case PARROT_ERR_NO_AUDIO: return TR(PARROT_MSG_NO_AUDIO, "No receive audio");
	case PARROT_ERR_NO_ROOM: return TR(PARROT_MSG_NO_ROOM, "No room for a recording");
	case PARROT_ERR_FLASH: return TR(PARROT_MSG_FLASH, "Couldn't store the recording");
	case PARROT_ERR_TX: return TR(PARROT_MSG_TX, "Couldn't send");
	case PARROT_ERR_BUSY: return TR(PARROT_MSG_BUSY, "Channel busy: replay dropped");
	default: return "";
	}
}

static void parrot_draw(void)
{
	const radio_view_t *rv = ui_view();
	const font_t *sf = ui_layout.small, *mf = ui_layout.medium;
	char s[48], fit[48];
	sbuf_t b;
	avail = ui_svc_parrot_status(&ps);
	gfx_clear(ui_col.bg);
	int W = gfx_width();
	int y = ui_draw_top(rv, &ui_st, TR(PARROT_TITLE, "Parrot"), "") + 2;

	sb_init(&b, s, sizeof s);
	sb_freq(&b, rv->ch.rx_hz);
	sb_chr(&b, ' ');
	sb_str(&b, rv->ch.name);
	gfx_text_fit(sf, s, W, fit, sizeof fit);
	gfx_text(sf, 0, y, fit, ui_col.dim);
	y += sf->h + 4;

	// What it is doing, large
	color_t c = ui_col.fg;
	sb_init(&b, s, sizeof s);
	if (!avail) {
		sb_str(&b, TR(PARROT_UNAVAILABLE, "Parrot unavailable"));
		c = ui_col.warn;
	} else {
		switch (ps.state) {
		case PARROT_OFF:
			sb_str(&b, TR(VALUE_OFF, "Off"));
			c = ui_col.dim;
			break;
		case PARROT_PAUSED:
			sb_str(&b, TR(PARROT_STATE_PAUSED, "Paused"));
			c = ui_col.warn;
			break;
		case PARROT_LISTEN:
			sb_str(&b, TR(PARROT_STATE_LISTENING, "Listening"));
			break;
		case PARROT_RECORD:
			sb_str(&b, TR(PARROT_STATE_RECORDING, "Recording"));
			c = ui_col.rx;
			break;
		case PARROT_HANG:
			sb_str(&b, TR(PARROT_STATE_WAITING, "Waiting"));
			c = ui_col.rx;
			break;
		case PARROT_REPLAY:
			sb_str(&b, TR(PARROT_STATE_REPLAYING, "Replaying"));
			if (ps.replay_pct != 0) {
				sb_chr(&b, ' ');
				sb_u32(&b, ps.replay_pct, 1);
				sb_chr(&b, '%');
			}
			c = ui_col.tx;
			break;
		}
	}
	gfx_text_fit(mf, s, W, fit, sizeof fit);
	gfx_text(mf, 0, y, fit, c);
	y += mf->h + 2;

	// Why it is paused, or why the last replay failed
	if (avail && ps.err != PARROT_ERR_NONE) {
		gfx_text_fit(sf, why(ps.err), W, fit, sizeof fit);
		gfx_text(sf, 0, y, fit, ui_col.warn);
		y += sf->h + 2;
	}

	if (avail && ps.on) {
		sb_init(&b, s, sizeof s);
		if (ps.state == PARROT_RECORD || ps.state == PARROT_HANG) {
			seconds(&b, ps.rec_ms);
			if (ps.max_ms != 0) {
				sb_str(&b, " / ");
				seconds(&b, ps.max_ms);
			}
		} else {
			sb_str(&b, TR(PARROT_LABEL_LAST, "Last"));
			sb_str(&b, ": ");
			if (ps.have)
				seconds(&b, ps.rec_ms);
			else
				sb_chr(&b, '-');
		}
		gfx_text(sf, 0, y, s, ui_col.fg);
		y += sf->h + 2;
		sb_init(&b, s, sizeof s);
		sb_str(&b, TR(PARROT_LABEL_REPLAYS, "Replays"));
		sb_str(&b, ": ");
		sb_u32(&b, ps.replays, 1);
		gfx_text(sf, 0, y, s, ui_col.dim);
	}

	ui_draw_bottom(&ui_st, ps.on ? TR(PARROT_HINT_ON, "OK turn off  # replay last") : TR(PARROT_HINT_OFF, "OK turn on  Back"));
	ui_draw_banner(&ui_st);
}

static bool parrot_key(const input_event_t *ev)
{
	if (ev->gesture != GESTURE_PRESS)
		return false;
	switch (ev->action) {
	case ACT_SELECT:
		ui_svc_parrot_enable(!ps.on);
		ui_toast(!ps.on ? TR(PARROT_TOAST_ON, "Parrot on: it will transmit") : TR(PARROT_TOAST_OFF, "Parrot off"));
		ps.on = !ps.on;
		ui_dirty();
		return true;
	case ACT_CONTEXT:
		if (!ui_svc_parrot_replay())
			ui_toast(TR(PARROT_TOAST_NO_REPLAY, "Nothing to replay now"));
		ui_dirty();
		return true;
	default:
		return false;
	}
}

static void parrot_enter(void)
{
	avail = ui_svc_parrot_status(&ps);
}

const ui_scr_def_t ui_parrot_screen = {
	.name = "parrot", .flags = SF_FIELD, .draw = parrot_draw, .key = parrot_key, .enter = parrot_enter,
};

#endif

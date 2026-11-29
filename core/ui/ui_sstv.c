// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Tools > SSTV (docs/spec/sstv.md 5.4): the picture coming in or the one stored, a status line, and the actions.
//
// The picture is drawn in full color straight to the panel (gfx_blit_row) inside a hole of the 16-color frame
// buffer (gfx_hole), scaled to the width: rows as the decoder hands them over, or a stored picture read back from the
// flash a few rows a tick. The hole is closed whenever another screen is on top (its rows must reach the panel), and
// opened again, with the picture repainted, when this screen is back.
#include "config.h"
#include <string.h>
#include "ui_nav.h"
#include "ui_screens.h"
#include "ui_svc.h"
#include "fmt.h"
#include "i18n.h"

#if CONFIG_SSTV

#define NO_SLOT		0xFFu
#define REPAINT_ROWS	16u	// stored rows drawn per tick
#define SRC_H		SSTV_HEIGHT_MAX	// the picture area is sized for the tallest mode

static sstv_status_t st;
static bool avail;
static uint8_t shown = NO_SLOT;		// the stored picture shown, NO_SLOT: none
static uint16_t repaint;		// the next stored row to draw (SRC_H: done)
static bool hole;
static int area_x, area_y, area_w, area_h;	// the picture's place, set by the draw
static uint16_t px[SSTV_WIDTH_MAX];	// a row as stored, scaled in place for the panel

static void refresh(void)
{
	avail = ui_svc_sstv_status(&st);
}

static uint8_t newest(void)
{
	uint8_t best = NO_SLOT;
	for (uint8_t i = 0; i < SSTV_SLOTS; i++) {
		if (st.slot[i].valid && (best == NO_SLOT || st.slot[i].seq > st.slot[best].seq))
			best = i;
	}
	return best;
}

static const char *mode_name(uint8_t m)
{
	const sstv_mode_t *d = sstv_mode((sstv_mode_id_t)m);
	return d != NULL ? d->name : "-";
}

// One picture row (px, 320 pixels RGB565) to its place in the area, scaled down in place (pixel x comes from x * 320
// / w, never left of x); black: a black row
static void draw_row(uint16_t row, bool black)
{
	if (!hole || area_w <= 0 || row >= SRC_H)
		return;
	int y = area_y + (int)row * area_h / (int)SRC_H;
	if (black)
		memset(px, 0, sizeof px);
	else
		for (int x = 0; x < area_w; x++)
			px[x] = px[x * (int)SSTV_WIDTH_MAX / area_w];
	gfx_blit_row(area_x, y, area_w, px);
}

static void hole_close(void)
{
	if (hole) {
		gfx_hole(0, 0);
		hole = false;
	}
}

static const char *err_text(sstv_err_t e)
{
	switch (e) {
	case SSTV_ERR_NO_MEMORY: return TR(SSTV_MSG_NO_MEMORY, "Not now: DMR voice uses the memory");
	case SSTV_ERR_NO_AUDIO: return TR(SSTV_MSG_NO_AUDIO, "No receive audio");
	case SSTV_ERR_NOT_FM: return TR(SSTV_MSG_NOT_FM, "Pick an FM channel");
	case SSTV_ERR_APRS: return TR(SSTV_MSG_APRS, "APRS uses this frequency");
	case SSTV_ERR_NO_PICTURE: return TR(SSTV_MSG_NO_PICTURE, "No picture to send");
	case SSTV_ERR_TOO_LONG: return TR(SSTV_MSG_TOO_LONG, "Mode longer than the TX time-out");
	case SSTV_ERR_TX: return TR(SSTV_MSG_TX, "Couldn't send");
	case SSTV_ERR_BUSY: return TR(SSTV_MSG_BUSY, "Channel busy");
	default: return "";
	}
}

static void sstv_draw(void)
{
	const radio_view_t *view = ui_view();
	const font_t *f = ui_layout.small;
	char s[48];
	sbuf_t b;
	gfx_clear(ui_col.bg);
	int y = ui_draw_top(view, &ui_st, "SSTV", "") + 2;	// the protocol's name: never translated

	color_t c = ui_col.fg;
	sb_init(&b, s, sizeof s);
	if (!avail) {
		sb_str(&b, TR(SSTV_UNAVAILABLE, "SSTV unavailable"));
		c = ui_col.warn;
	} else if (st.err != SSTV_ERR_NONE) {
		sb_str(&b, err_text(st.err));
		c = ui_col.warn;
	} else if (st.state == SSTV_RECEIVING) {
		sb_str(&b, TR(SSTV_STATUS_RECEIVING, "Receiving"));
		sb_chr(&b, ' ');
		sb_str(&b, mode_name(st.rx_mode));
		sb_chr(&b, ' ');
		sb_u32(&b, st.rx_rows, 1);
		c = ui_col.rx;
	} else if (st.state == SSTV_SENDING) {
		if (st.tx_on_air) {
			sb_str(&b, TR(SSTV_STATUS_SENDING, "Sending"));
			sb_chr(&b, ' ');
			sb_u32(&b, st.tx_lines != 0 ? (uint32_t)st.tx_line * 100u / st.tx_lines : 0u, 1);
			sb_chr(&b, '%');
		} else {
			sb_str(&b, TR(SSTV_STATUS_WAITING, "Waiting to send"));
		}
		c = ui_col.tx;
	} else if (st.state == SSTV_LISTEN) {
		sb_str(&b, TR(SSTV_STATUS_LISTENING, "Listening"));
	} else {
		sb_str(&b, TR(SSTV_STATUS_OFF, "Not listening"));
		c = ui_col.dim;
	}
	gfx_text(f, 0, y, s, c);
	y += f->h + 1;

	sb_init(&b, s, sizeof s);
	sb_str(&b, TR(SSTV_LABEL_SEND_MODE, "Send"));
	sb_str(&b, ": ");
	sb_str(&b, mode_name(st.tx_mode));
	if (shown != NO_SLOT && st.state != SSTV_RECEIVING) {
		sb_str(&b, "  ");
		sb_str(&b, shown == SSTV_SLOT_LOADED ? TR(SSTV_PICTURE_LOADED, "Loaded") : TR(SSTV_PICTURE_RX, "Pic"));
		if (shown != SSTV_SLOT_LOADED) {
			sb_chr(&b, ' ');
			sb_u32(&b, shown + 1u, 1);
		}
	}
	gfx_text(f, 0, y, s, ui_col.dim);
	y += f->h + 2;

	// The picture area: the width, or less when the height runs out above the hint row
	int w = gfx_width(), h = SRC_H * w / (int)SSTV_WIDTH_MAX, room = ui_layout.hint_y - y - 1;
	if (h > room) {
		h = room;
		w = h * (int)SSTV_WIDTH_MAX / SRC_H;
	}
	if (h < 8) {
		w = h = 0;
	}
	if (w != area_w || h != area_h || y != area_y) {
		hole_close();	// the tick opens it again where the picture now goes
	}
	area_x = (gfx_width() - w) / 2;
	area_y = y;
	area_w = w;
	area_h = h;
	if (!hole && w > 0)
		gfx_fill(area_x, area_y, w, h, ui_col.line);

	const char *hint = st.state == SSTV_SENDING ? TR(SSTV_HINT_SENDING, "OK stop  Back") :
						      TR(SSTV_HINT_IDLE, "OK send  # menu  < > pic");
	ui_draw_bottom(&ui_st, hint);
	ui_draw_banner(&ui_st);
}

static void show(uint8_t slot)
{
	shown = slot;
	repaint = 0;
	ui_dirty();
}

static void next_shown(int dir)
{
	for (int k = 1; k <= (int)SSTV_SLOTS; k++) {
		int i = ((shown == NO_SLOT ? 0 : shown) + dir * k + 3 * (int)SSTV_SLOTS) % (int)SSTV_SLOTS;
		if (st.slot[i].valid) {
			show((uint8_t)i);
			return;
		}
	}
}

static bool sstv_key(const input_event_t *ev)
{
	if (ev->gesture != GESTURE_PRESS)
		return false;
	switch (ev->action) {
	case ACT_SELECT:
		if (st.state == SSTV_SENDING) {
			ui_svc_sstv_cancel();
		} else if (shown == NO_SLOT || !ui_svc_sstv_send(shown)) {
			refresh();
			ui_toast(err_text(st.err != SSTV_ERR_NONE ? st.err : SSTV_ERR_NO_PICTURE));
		}
		ui_dirty();
		return true;
	case ACT_CONTEXT:
		hole_close();
		ui_push(SCR_SSTV_MENU, 0);
		return true;
	case ACT_NAV_LEFT:
	case ACT_NAV_UP:
		next_shown(-1);
		return true;
	case ACT_NAV_RIGHT:
	case ACT_NAV_DOWN:
		next_shown(1);
		return true;
	default:
		return false;
	}
}

static void sstv_enter(void)
{
	ui_svc_sstv_listen(true);
	refresh();
	shown = newest();
	repaint = 0;
	area_w = area_h = 0;
}

static void sstv_leave(void)
{
	ui_svc_sstv_listen(false);
	hole_close();
}

void ui_sstv_tick(void)
{
	if (ui_frame()->scr != SCR_SSTV) {
		hole_close();
		return;
	}
	sstv_state_t was = st.state;
	uint16_t rows_was = st.rx_rows;
	sstv_err_t err_was = st.err;
	refresh();
	if (st.state != was || st.err != err_was || (st.state == SSTV_RECEIVING && st.rx_rows / 8u != rows_was / 8u))
		ui_dirty();
	if (!hole && area_w > 0) {
		gfx_hole(area_y, area_y + area_h);
		hole = true;
		repaint = 0;
	}
	if (st.state == SSTV_RECEIVING && was != SSTV_RECEIVING) {
		shown = st.rx_slot;	// the new picture over the old: black first, then its rows as they come
		repaint = 0;
	} else if (was == SSTV_RECEIVING && st.state != SSTV_RECEIVING && st.slot[st.rx_slot].valid) {
		shown = st.rx_slot;
	}
	uint16_t row;
	while (ui_svc_sstv_row(&row, px))
		draw_row(row, false);
	// The stored picture (or black while a new one comes in), a few rows a tick
	for (unsigned k = 0; k < REPAINT_ROWS && repaint < SRC_H && hole; k++, repaint++) {
		bool incoming = st.state == SSTV_RECEIVING;
		if (incoming && repaint < st.rx_rows)
			continue;		// already drawn as it came
		bool have = !incoming && shown != NO_SLOT && st.slot[shown].valid && repaint < st.slot[shown].rows &&
			    ui_svc_sstv_slot_row(shown, repaint, px);
		draw_row(repaint, !have);
	}
}

const ui_scr_def_t ui_sstv_screen = {
	.name = "sstv", .flags = SF_FIELD, .draw = sstv_draw, .key = sstv_key, .enter = sstv_enter,
	.leave = sstv_leave,
};

// --- Actions ---

enum { M_MODE, M_SEND_1, M_SEND_2, M_SEND_LOADED, M_STOP, M_COUNT };

static uint16_t menu_count(void)
{
	return M_COUNT;
}

static void menu_item(uint16_t i, ui_item_t *it)
{
	static const tr_id_t labels[M_COUNT] = {
		TRN(SSTV_MENU_SEND_MODE, "Send mode"), TRN(SSTV_MENU_SEND_1, "Send picture 1"),
		TRN(SSTV_MENU_SEND_2, "Send picture 2"), TRN(SSTV_MENU_SEND_LOADED, "Send loaded picture"),
		TRN(SSTV_MENU_STOP, "Stop sending"),
	};
	if (i >= M_COUNT)
		return;
	refresh();
	str_copy(it->label, sizeof it->label, tr(labels[i]));
	item_num_set(it, (uint16_t)(i + 1u));
	if (i == M_MODE) {
		str_copy(it->value, sizeof it->value, mode_name(st.tx_mode));
	} else if (i != M_STOP) {
		uint8_t slot = (uint8_t)(i - M_SEND_1);
		if (st.slot[slot].valid)
			str_copy(it->value, sizeof it->value, mode_name(st.slot[slot].mode));
		else {
			str_copy(it->value, sizeof it->value, TR(SSTV_VALUE_EMPTY, "Empty"));
			it->flags |= UI_ITEM_DIM;
		}
	} else if (st.state != SSTV_SENDING) {
		it->flags |= UI_ITEM_DIM;
	}
}

static void menu_select(uint16_t i, bool hold)
{
	(void)hold;
	if (i == M_MODE) {
		ui_push(SCR_SSTV_MODE, 0);
		return;
	}
	if (i == M_STOP) {
		ui_svc_sstv_cancel();
	} else if (i < M_COUNT) {
		uint8_t slot = (uint8_t)(i - M_SEND_1);
		if (!ui_svc_sstv_send(slot)) {
			refresh();
			ui_toast(err_text(st.err != SSTV_ERR_NONE ? st.err : SSTV_ERR_NO_PICTURE));
			return;
		}
		shown = slot;
	}
	ui_pop();
}

const ui_scr_def_t ui_sstv_menu_screen = {
	.name = "sstv-menu", .flags = SF_LIST | SF_NUMBERED, .prefix = TRX(WORD_SSTV, "SSTV"),
	.hint = TRN(HINT_OK_PICK_BACK, "OK pick  Back"), .count = menu_count, .item = menu_item, .select = menu_select,
};

// --- Send mode ---

static uint16_t mode_count(void)
{
	return SSTV_MODE_COUNT;
}

static void mode_item(uint16_t i, ui_item_t *it)
{
	if (i >= SSTV_MODE_COUNT)
		return;
	str_copy(it->label, sizeof it->label, mode_name((uint8_t)i));
	item_num_set(it, (uint16_t)(i + 1u));
	if (i == st.tx_mode) {
		str_copy(it->value, sizeof it->value, TR(LANG_VALUE_IN_USE, "In use"));
	} else {
		sbuf_t b;
		sb_init(&b, it->value, sizeof it->value);
		sb_u32(&b, (sstv_duration_ms(sstv_mode((sstv_mode_id_t)i)) + 500u) / 1000u, 1);
		sb_str(&b, " s");
	}
}

static void mode_select(uint16_t i, bool hold)
{
	(void)hold;
	if (i < SSTV_MODE_COUNT) {
		ui_svc_sstv_set_mode((uint8_t)i);
		st.tx_mode = (uint8_t)i;
	}
	ui_pop();
}

static void mode_enter(void)
{
	refresh();
	ui_frame()->focus = st.tx_mode;
}

const ui_scr_def_t ui_sstv_mode_screen = {
	.name = "sstv-mode", .flags = SF_LIST | SF_NUMBERED, .prefix = TRN(SSTV_MENU_SEND_MODE, "Send mode"),
	.hint = TRN(HINT_OK_PICK_BACK, "OK pick  Back"), .count = mode_count, .item = mode_item, .select = mode_select,
	.enter = mode_enter,
};

#endif

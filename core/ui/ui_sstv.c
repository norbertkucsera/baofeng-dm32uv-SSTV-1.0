// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Tools > SSTV (docs/spec/sstv.md 5.4): a menu of Receive, Send and Settings.
//
// Receive: the screen, each picture coming in drawn over the last; OK opens its actions (save it, clear it).
// Send: a saved picture; < > or # (the list) pick another, OK opens its actions (send it, stop, delete it).
// Settings: the send mode (receive takes the mode a picture's VIS header names).
//
// The picture is drawn in full color straight to the panel (gfx_blit_row) inside a hole of the 16-color frame
// buffer (gfx_hole), scaled to the width: rows as the decoder hands them over, or a picture read back from the flash
// a few rows a tick. The hole is closed whenever another screen is on top (its rows must reach the panel), and opened
// again, with the picture repainted, when the picture screen is back.
#include "config.h"
#include <string.h>
#include "ui_nav.h"
#include "ui_screens.h"
#include "ui_svc.h"
#include "fmt.h"
#include "i18n.h"

#if CONFIG_SSTV

#define NONE		0xFFu	// no saved picture picked
#define REPAINT_ROWS	16u	// rows drawn from the flash per tick
#define SRC_H		SSTV_HEIGHT_MAX	// the picture area is sized for the tallest mode
#define ACT_RX		0u	// the actions screen's arg: the receive screen's
#define ACT_TX		1u	// ... the send screen's

static sstv_status_t st;
static bool avail;
static uint8_t pick = NONE;		// Send: the saved picture shown
static uint16_t repaint;		// the next row to draw from the flash (SRC_H: done)
static uint32_t gen_seen;
static bool hole;
static int area_x, area_y, area_w, area_h;	// the picture's place, set by the draw
static uint16_t px[SSTV_WIDTH_MAX];	// a row as stored, scaled in place for the panel

static void refresh(void)
{
	avail = ui_svc_sstv_status(&st);
}

static const char *mode_name(uint8_t m)
{
	const sstv_mode_t *d = sstv_mode((sstv_mode_id_t)m);
	return d != NULL ? d->name : "-";
}

static bool on_rx(void)
{
	return ui_frame()->scr == SCR_SSTV_RX;
}

static bool on_picture(void)
{
	return ui_frame()->scr == SCR_SSTV_RX || ui_frame()->scr == SCR_SSTV_TX;
}

static bool saved_valid(uint8_t slot)
{
	return slot >= SSTV_SAVED_FIRST && slot < SSTV_SLOTS && st.slot[slot].valid;
}

static uint8_t saved_count(void)
{
	uint8_t n = 0;
	for (uint8_t i = SSTV_SAVED_FIRST; i < SSTV_SLOTS; i++)
		n += st.slot[i].valid ? 1u : 0u;
	return n;
}

// Send: keep the picked picture if it's still there, else the newest saved one (NONE: there is none)
static void pick_check(void)
{
	if (saved_valid(pick))
		return;
	pick = NONE;
	for (uint8_t i = SSTV_SAVED_FIRST; i < SSTV_SLOTS; i++) {
		if (st.slot[i].valid && (pick == NONE || st.slot[i].seq > st.slot[pick].seq))
			pick = i;
	}
}

// px (320 pixels, RGB565) to row row's place in the area, scaled down in place (pixel x comes from x * 320 / w,
// never left of x); black: a black row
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

static void show(uint8_t slot)
{
	pick = slot;
	repaint = 0;
	ui_dirty();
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
	case SSTV_ERR_FLASH: return TR(SSTV_MSG_FLASH, "Couldn't store the picture");
	default: return "";
	}
}

// The status line: why not, sending, saving, receiving, listening
static color_t status_line(sbuf_t *b, bool rx)
{
	if (!avail) {
		sb_str(b, TR(SSTV_UNAVAILABLE, "SSTV unavailable"));
		return ui_col.warn;
	}
	if (st.err != SSTV_ERR_NONE) {
		sb_str(b, err_text(st.err));
		return ui_col.warn;
	}
	if (st.state == SSTV_SENDING) {
		if (st.tx_on_air) {
			sb_str(b, TR(SSTV_STATUS_SENDING, "Sending"));
			sb_chr(b, ' ');
			sb_u32(b, st.tx_lines != 0 ? (uint32_t)st.tx_line * 100u / st.tx_lines : 0u, 1);
			sb_chr(b, '%');
		} else {
			sb_str(b, TR(SSTV_STATUS_WAITING, "Waiting to send"));
		}
		return ui_col.tx;
	}
	if (st.saving) {
		sb_str(b, TR(SSTV_STATUS_SAVING, "Saving..."));
		return ui_col.fg;
	}
	if (!rx) {
		sb_str(b, TR(SSTV_LABEL_SEND_MODE, "Send"));
		sb_str(b, ": ");
		sb_str(b, mode_name(st.tx_mode));
		return ui_col.fg;
	}
	if (st.state == SSTV_RECEIVING) {
		sb_str(b, TR(SSTV_STATUS_RECEIVING, "Receiving"));
		sb_chr(b, ' ');
		sb_str(b, mode_name(st.rx_mode));
		sb_chr(b, ' ');
		sb_u32(b, st.rx_rows, 1);
		return ui_col.rx;
	}
	if (st.state == SSTV_LISTEN) {
		sb_str(b, TR(SSTV_STATUS_LISTENING, "Listening"));
		return ui_col.fg;
	}
	sb_str(b, TR(SSTV_STATUS_OFF, "Not listening"));
	return ui_col.dim;
}

static void picture_draw(void)
{
	const radio_view_t *rv = ui_view();
	const font_t *f = ui_layout.small;
	bool rx = on_rx();
	char s[48];
	sbuf_t b;
	gfx_clear(ui_col.bg);
	if (!rx) {
		refresh();
		pick_check();
	}
	int y = ui_draw_top(rv, &ui_st, rx ? TR(SSTV_TITLE_RECEIVE, "Receive") : TR(SSTV_TITLE_SEND, "Send"), "") + 2;

	sb_init(&b, s, sizeof s);
	color_t c = status_line(&b, rx);
	gfx_text(f, 0, y, s, c);
	y += f->h + 1;

	sb_init(&b, s, sizeof s);
	if (rx) {
		sb_str(&b, TR(SSTV_LABEL_RX_AUTO, "Mode: auto"));
	} else if (pick != NONE) {
		sb_str(&b, TR(SSTV_LABEL_SAVED, "Saved"));
		sb_chr(&b, ' ');
		sb_u32(&b, (uint32_t)(pick - SSTV_SAVED_FIRST + 1u), 1);
		sb_chr(&b, '/');
		sb_u32(&b, SSTV_SAVED, 1);
		sb_str(&b, " (");
		sb_str(&b, mode_name(st.slot[pick].mode));
		sb_chr(&b, ')');
	} else {
		sb_str(&b, TR(SSTV_LABEL_NO_SAVED, "No saved pictures"));
	}
	gfx_text(f, 0, y, s, ui_col.dim);
	y += f->h + 2;

	// The picture area: the width, or less when the height runs out above the hint row
	int w = gfx_width(), h = SRC_H * w / (int)SSTV_WIDTH_MAX, room = ui_layout.hint_y - y - 1;
	if (h > room) {
		h = room;
		w = h * (int)SSTV_WIDTH_MAX / SRC_H;
	}
	if (h < 8)
		w = h = 0;
	if (w != area_w || h != area_h || y != area_y)
		hole_close();	// the tick opens it again where the picture now goes
	area_x = (gfx_width() - w) / 2;
	area_y = y;
	area_w = w;
	area_h = h;
	if (!hole && w > 0)
		gfx_fill(area_x, area_y, w, h, ui_col.line);

	ui_draw_bottom(&ui_st, rx ? TR(SSTV_HINT_RX, "OK actions  Back") : TR(SSTV_HINT_TX, "OK actions  # pictures  < >"));
	ui_draw_banner(&ui_st);
}

// Send: the next saved picture there is
static void next_pick(int dir)
{
	uint8_t n = SSTV_SAVED, at = pick != NONE ? (uint8_t)(pick - SSTV_SAVED_FIRST) : 0u;
	for (uint8_t k = 1; k <= n; k++) {
		uint8_t i = (uint8_t)((at + (dir > 0 ? k : n - k)) % n);
		if (st.slot[SSTV_SAVED_FIRST + i].valid) {
			show((uint8_t)(SSTV_SAVED_FIRST + i));
			return;
		}
	}
}

static void toast_err(void)
{
	refresh();
	ui_toast(err_text(st.err != SSTV_ERR_NONE ? st.err : SSTV_ERR_NO_PICTURE));
}

static void actions_open(uint16_t which)
{
	hole_close();
	ui_push(SCR_SSTV_ACTIONS, which);
}

static bool picture_key(const input_event_t *ev)
{
	if (ev->gesture != GESTURE_PRESS)
		return false;
	bool rx = on_rx();
	switch (ev->action) {
	case ACT_SELECT:
		actions_open(rx ? ACT_RX : ACT_TX);
		return true;
	case ACT_CONTEXT:
		if (rx) {
			actions_open(ACT_RX);
		} else {
			hole_close();
			ui_push(SCR_SSTV_PICTURES, 0);
		}
		return true;
	case ACT_NAV_LEFT:
	case ACT_NAV_UP:
		if (!rx)
			next_pick(-1);
		return !rx;
	case ACT_NAV_RIGHT:
	case ACT_NAV_DOWN:
		if (!rx)
			next_pick(1);
		return !rx;
	default:
		return false;
	}
}

static void picture_enter(void)
{
	refresh();
	repaint = 0;
	gen_seen = st.generation;
	area_w = area_h = 0;
}

static void rx_enter(void)
{
	ui_svc_sstv_listen(true);
	picture_enter();
}

static void rx_leave(void)
{
	ui_svc_sstv_listen(false);
	hole_close();
}

static void tx_enter(void)
{
	picture_enter();
	pick_check();
}

static void tx_leave(void)
{
	hole_close();
}

void ui_sstv_tick(void)
{
	if (!on_picture()) {
		hole_close();
		return;
	}
	bool rx = on_rx();
	sstv_state_t was = st.state;
	uint16_t rows_was = st.rx_rows, line_was = st.tx_line;
	sstv_err_t err_was = st.err;
	bool saving_was = st.saving;
	uint8_t pick_was = pick;
	refresh();
	if (!rx)
		pick_check();
	if (st.state != was || st.err != err_was || st.saving != saving_was || pick != pick_was ||
	    (st.state == SSTV_RECEIVING && st.rx_rows / 8u != rows_was / 8u) ||
	    (st.state == SSTV_SENDING && st.tx_line != line_was))
		ui_dirty();
	if (pick != pick_was)
		repaint = 0;
	if (saving_was && !st.saving && st.err == SSTV_ERR_NONE && st.saved_to < SSTV_SLOTS) {
		char s[40];
		sbuf_t b;
		sb_init(&b, s, sizeof s);
		sb_str(&b, TR(SSTV_TOAST_SAVED, "Saved as picture"));
		sb_chr(&b, ' ');
		sb_u32(&b, (uint32_t)(st.saved_to - SSTV_SAVED_FIRST + 1u), 1);
		ui_toast(s);
	}
	if (st.generation != gen_seen) {
		gen_seen = st.generation;	// cleared: the screen again, from the top
		if (rx)
			repaint = 0;
	}
	if (!hole && area_w > 0) {
		gfx_hole(area_y, area_y + area_h);
		hole = true;
		repaint = 0;
	}
	uint16_t row;
	while (ui_svc_sstv_row(&row, px)) {
		if (rx)
			draw_row(row, false);
	}
	for (unsigned k = 0; k < REPAINT_ROWS && repaint < SRC_H && hole; k++, repaint++) {
		bool have = rx ? ui_svc_sstv_screen_row(repaint, px) :
				 pick != NONE && ui_svc_sstv_slot_row(pick, repaint, px);
		draw_row(repaint, !have);
	}
}

const ui_scr_def_t ui_sstv_rx_screen = {
	.name = "sstv-receive", .flags = SF_FIELD, .draw = picture_draw, .key = picture_key, .enter = rx_enter,
	.leave = rx_leave,
};

const ui_scr_def_t ui_sstv_tx_screen = {
	.name = "sstv-send", .flags = SF_FIELD, .draw = picture_draw, .key = picture_key, .enter = tx_enter,
	.leave = tx_leave,
};

// --- SSTV: Receive, Send, Settings ---

enum { H_RX, H_TX, H_SETTINGS, H_COUNT };

static uint16_t hub_count(void)
{
	return H_COUNT;
}

static void hub_item(uint16_t i, ui_item_t *it)
{
	static const tr_id_t names[H_COUNT] = { TRN(SSTV_TITLE_RECEIVE, "Receive"), TRN(SSTV_TITLE_SEND, "Send"),
						TRN(TITLE_SETTINGS, "Settings") };
	if (i >= H_COUNT)
		return;
	refresh();
	item_num_set(it, (uint16_t)(i + 1u));
	str_copy(it->label, sizeof it->label, tr(names[i]));
	sbuf_t b;
	sb_init(&b, it->value, sizeof it->value);
	if (i == H_TX) {
		if (st.state == SSTV_SENDING) {
			sb_str(&b, TR(SSTV_STATUS_SENDING, "Sending"));
		} else {
			sb_u32(&b, saved_count(), 1);
			sb_chr(&b, '/');
			sb_u32(&b, SSTV_SAVED, 1);
		}
	} else if (i == H_SETTINGS) {
		sb_str(&b, mode_name(st.tx_mode));
	}
}

static void hub_select(uint16_t i, bool hold)
{
	(void)hold;
	if (i == H_RX)
		ui_push(SCR_SSTV_RX, 0);
	else if (i == H_TX)
		ui_push(SCR_SSTV_TX, 0);
	else if (i == H_SETTINGS)
		ui_push(SCR_SSTV_SETTINGS, 0);
}

const ui_scr_def_t ui_sstv_screen = {
	.name = "sstv", .flags = SF_LIST | SF_NUMBERED, .prefix = TRX(WORD_SSTV, "SSTV"),
	.hint = TRN(HINT_OK_PICK_BACK, "OK pick  Back"), .count = hub_count, .item = hub_item, .select = hub_select,
	.enter = refresh,
};

// --- Actions: the receive screen's (arg ACT_RX) or the send screen's (ACT_TX) ---

enum { RA_SAVE, RA_CLEAR, RA_COUNT };
enum { TA_SEND, TA_STOP, TA_DELETE, TA_COUNT };

static uint16_t act_count(void)
{
	return ui_frame()->arg == ACT_RX ? RA_COUNT : TA_COUNT;
}

static void act_item(uint16_t i, ui_item_t *it)
{
	refresh();
	item_num_set(it, (uint16_t)(i + 1u));
	bool sending = st.state == SSTV_SENDING;
	if (ui_frame()->arg == ACT_RX) {
		if (i == RA_SAVE) {
			str_copy(it->label, sizeof it->label, TR(SSTV_MENU_SAVE, "Save the screen"));
			if (st.saving)
				it->flags |= UI_ITEM_DIM;
		} else if (i == RA_CLEAR) {
			str_copy(it->label, sizeof it->label, TR(SSTV_MENU_CLEAR, "Clear the screen"));
		}
		return;
	}
	bool have = saved_valid(pick);
	if (i == TA_SEND) {
		str_copy(it->label, sizeof it->label, TR(SSTV_MENU_SEND, "Send the picture"));
		if (have)
			str_copy(it->value, sizeof it->value, mode_name(st.tx_mode));
		if (!have || sending)
			it->flags |= UI_ITEM_DIM;
	} else if (i == TA_STOP) {
		str_copy(it->label, sizeof it->label, TR(SSTV_MENU_STOP, "Stop sending"));
		if (!sending)
			it->flags |= UI_ITEM_DIM;
	} else if (i == TA_DELETE) {
		str_copy(it->label, sizeof it->label, TR(SSTV_MENU_DELETE, "Delete the picture"));
		if (!have || (sending && st.tx_src == pick))
			it->flags |= UI_ITEM_DIM;
	}
}

static void act_select(uint16_t i, bool hold)
{
	(void)hold;
	refresh();
	if (ui_frame()->arg == ACT_RX) {
		if (i == RA_SAVE) {
			if (ui_svc_sstv_save())
				ui_toast(TR(SSTV_TOAST_SAVING, "Saving the screen"));
			else
				toast_err();
		} else if (i == RA_CLEAR) {
			ui_svc_sstv_reset();
			ui_toast(TR(SSTV_TOAST_CLEARED, "Screen cleared"));
		}
		ui_pop();
		return;
	}
	if (i == TA_SEND) {
		if (st.state == SSTV_SENDING)
			ui_toast(TR(SSTV_TOAST_ALREADY_SENDING, "Already sending"));
		else if (!saved_valid(pick) || !ui_svc_sstv_send(pick))
			toast_err();
	} else if (i == TA_STOP) {
		if (st.state == SSTV_SENDING)
			ui_svc_sstv_cancel();
		else
			ui_toast(TR(SSTV_TOAST_NOT_SENDING, "Not sending"));
	} else if (i == TA_DELETE) {
		if (saved_valid(pick) && ui_svc_sstv_delete(pick)) {
			ui_toast(TR(SSTV_TOAST_DELETED, "Picture deleted"));
			refresh();
			pick = NONE;
			pick_check();
		} else {
			toast_err();
		}
	}
	ui_pop();
}

const ui_scr_def_t ui_sstv_actions_screen = {
	.name = "sstv-actions", .flags = SF_LIST | SF_NUMBERED, .prefix = TRN(SSTV_TITLE_ACTIONS, "Actions"),
	.hint = TRN(HINT_OK_PICK_BACK, "OK pick  Back"), .count = act_count, .item = act_item, .select = act_select,
};

// --- Saved pictures (Send's #) ---

static uint16_t pics_count(void)
{
	return SSTV_SAVED;
}

static void pics_item(uint16_t i, ui_item_t *it)
{
	if (i >= SSTV_SAVED)
		return;
	uint8_t slot = (uint8_t)(SSTV_SAVED_FIRST + i);
	item_num_set(it, (uint16_t)(i + 1u));
	sbuf_t b;
	sb_init(&b, it->label, sizeof it->label);
	sb_str(&b, TR(SSTV_LABEL_SAVED, "Saved"));
	sb_chr(&b, ' ');
	sb_u32(&b, (uint32_t)(i + 1u), 1);
	if (st.slot[slot].valid) {
		str_copy(it->value, sizeof it->value, slot == pick ? TR(SSTV_VALUE_SHOWN, "Shown") : mode_name(st.slot[slot].mode));
	} else {
		str_copy(it->value, sizeof it->value, TR(SSTV_VALUE_EMPTY, "Empty"));
		it->flags |= UI_ITEM_DIM;
	}
}

static void pics_select(uint16_t i, bool hold)
{
	(void)hold;
	uint8_t slot = (uint8_t)(SSTV_SAVED_FIRST + i);
	if (i >= SSTV_SAVED || !st.slot[slot].valid) {
		ui_toast(TR(SSTV_TOAST_EMPTY, "Nothing saved there"));
		return;
	}
	show(slot);
	ui_pop();
}

static void pics_enter(void)
{
	refresh();
	if (saved_valid(pick))
		ui_frame()->focus = (uint16_t)(pick - SSTV_SAVED_FIRST);
}

const ui_scr_def_t ui_sstv_pictures_screen = {
	.name = "sstv-pictures", .flags = SF_LIST | SF_NUMBERED, .prefix = TRN(SSTV_TITLE_PICTURES, "Pictures"),
	.hint = TRN(HINT_OK_PICK_BACK, "OK pick  Back"), .count = pics_count, .item = pics_item, .select = pics_select,
	.enter = pics_enter,
};

// --- Settings ---

static uint16_t set_count(void)
{
	return 1;
}

static void set_item(uint16_t i, ui_item_t *it)
{
	if (i != 0)
		return;
	refresh();
	item_num_set(it, 1);
	str_copy(it->label, sizeof it->label, TR(SSTV_MENU_SEND_MODE, "Send mode"));
	str_copy(it->value, sizeof it->value, mode_name(st.tx_mode));
}

static void set_select(uint16_t i, bool hold)
{
	(void)hold;
	if (i == 0)
		ui_push(SCR_SSTV_MODE, 0);
}

const ui_scr_def_t ui_sstv_settings_screen = {
	.name = "sstv-settings", .flags = SF_LIST | SF_NUMBERED, .prefix = TRN(TITLE_SETTINGS, "Settings"),
	.hint = TRN(HINT_OK_PICK_BACK, "OK pick  Back"), .count = set_count, .item = set_item, .select = set_select,
	.enter = refresh,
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

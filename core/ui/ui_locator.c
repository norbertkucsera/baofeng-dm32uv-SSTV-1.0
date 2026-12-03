// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Tools > Locator (docs/spec/locator.md 4): the group's positions on a radar around ours, north up (course up while
// walking), with distance rings, and a list of the members with distance, direction and age. OK sends our position
// now, # (menu) opens the Locator's settings.
#include "config.h"
#include <string.h>
#include "ui_nav.h"
#include "ui_screens.h"
#include "ui_svc.h"
#include "ui_svc_aprs.h"
#include "ui_plot.h"
#include "fmt.h"
#include "i18n.h"
#include "aprs/aprs_fmt.h"

#if CONFIG_LOCATOR

#define WEAK __attribute__((weak))
WEAK void ui_svc_aprs_loc(aprs_loc_t *l) { memset(l, 0, sizeof(*l)); }
WEAK void ui_svc_aprs_set_loc(const aprs_loc_t *l) { (void)l; }
WEAK bool ui_svc_aprs_loc_send_now(void) { return false; }

#define COURSE_UP_KMH	3u		// walking or faster: the radar turns with the course
#define STALE_MS	(15u * 60u * 1000u)	// an older position is drawn dimmed
#define DUP_MS		(10u * 60u * 1000u)	// another radio with our callsign: said this long after it was heard

static aprs_loc_t loc;

// A member: in our group, with a position
static bool member(const aprs_station_t *s)
{
	return s->has_pos && loc.group != 0u && aprs_loc_group(s->text, strnlen(s->text, sizeof(s->text))) == loc.group;
}

// The station's callsign without its SSID, short enough for a label
static void short_call(char out[8], const char *call)
{
	size_t n = 0;
	while (call[n] != '\0' && call[n] != '-' && n < 7u) {
		out[n] = call[n];
		n++;
	}
	out[n] = '\0';
}

// "30 s", "2 min": the Locator's interval
static void interval_text(sbuf_t *b, uint8_t code)
{
	uint16_t sec = aprs_loc_interval_s(code);
	if (sec < 60u) {
		sb_u32(b, sec, 1);
		sb_str(b, " s");
	} else {
		sb_u32(b, sec / 60u, 1);
		sb_str(b, " min");
	}
}

// The status line: why the radar can't show the group, or the frequency and the rhythm
static color_t status_line(sbuf_t *b, const radio_view_t *rv, const ui_position_t *me, bool gps)
{
	if (!loc.on) {
		sb_str(b, TR(LOC_STATUS_OFF, "Off: # to set up"));
		return ui_col.dim;
	}
	if (loc.freq_hz == 0u) {
		sb_str(b, TR(LOC_STATUS_NO_FREQ, "Set the group frequency (#)"));
		return ui_col.warn;
	}
	// The callsign is the radio name's (with the APRS SSID): without one nothing goes out, and a radio heard with the
	// same one is never listed, nor this one on it
	aprs_view_t av;
	if (ui_svc_aprs_view(&av)) {
		if (av.block == APRS_NO_CALL) {
			sb_str(b, TR(LOC_STATUS_NO_CALL, "No callsign: set the radio name"));
			return ui_col.warn;
		}
		if (av.dup_ms != 0u && ui_st.now_ms - av.dup_ms < DUP_MS) {
			sb_str(b, TR(LOC_STATUS_DUP_CALL, "Same callsign on another radio:"));
			sb_chr(b, ' ');
			sb_str(b, av.call);
			return ui_col.warn;
		}
	}
	if (rv->ch.rx_hz != loc.freq_hz) {
		sb_str(b, TR(LOC_STATUS_TUNE, "Tune to"));
		sb_chr(b, ' ');
		sb_freq(b, loc.freq_hz);
		return ui_col.warn;
	}
	if (!gps || !me->fix) {
		sb_str(b, TR(LOC_STATUS_NO_FIX, "No GPS fix"));
		return ui_col.warn;
	}
	sb_freq(b, loc.freq_hz);
	sb_str(b, "  ");
	interval_text(b, loc.interval);
	return ui_col.fg;
}

// "500 m", "2 km": a ring's or the range setting's distance
static void dist_text(sbuf_t *b, uint32_t m)
{
	if (m >= 1000u) {
		sb_u32(b, m / 1000u, 1);
		if (m % 1000u != 0u && m < 10000u) {	// the 5 km radar's inner ring: 2.5 km, not 2 km
			sb_chr(b, '.');
			sb_u32(b, m % 1000u / 100u, 1);
		}
		sb_str(b, " km");
	} else {
		sb_u32(b, m, 1);
		sb_str(b, " m");
	}
}

static void ring_label(int x, int y, uint32_t m)
{
	char s[12];
	sbuf_t b;
	sb_init(&b, s, sizeof s);
	dist_text(&b, m);
	gfx_text(ui_layout.tiny, x, y, s, ui_col.dim);
}

static void loc_draw(void)
{
	const radio_view_t *rv = ui_view();
	const font_t *sf = ui_layout.small, *t = ui_layout.tiny;
	char s[48];
	sbuf_t b;
	ui_svc_aprs_loc(&loc);
	ui_position_t me;
	memset(&me, 0, sizeof(me));
	bool gps = ui_svc_position(&me);
	gfx_clear(ui_col.bg);
	int W = gfx_width();
	sb_init(&b, s, sizeof s);
	sb_str(&b, TR(LOC_LABEL_GROUP, "Group"));
	sb_chr(&b, ' ');
	sb_u32(&b, loc.group, 1);
	int y = ui_draw_top(rv, &ui_st, TR(LOC_TITLE, "Locator"), s) + 2;

	sb_init(&b, s, sizeof s);
	color_t c = status_line(&b, rv, &me, gps);
	char fit[48];
	gfx_text_fit(sf, s, W, fit, sizeof fit);
	gfx_text(sf, 0, y, fit, c);
	y += sf->h + 2;

	// The members and how far the farthest is
	uint8_t n = ui_svc_aprs_station_count(), shown = 0;
	uint32_t far = 0;
	for (uint8_t i = 0; i < n; i++) {
		aprs_station_t st;
		uint32_t m;
		uint16_t deg;
		if (ui_svc_aprs_station(i, &st) && member(&st) && ui_svc_aprs_range(&st, &m, &deg)) {
			far = m > far ? m : far;
			shown++;
		}
	}

	// The radar: the panel's width, or what is left above the list's rows
	int list_rows = shown < 3u ? shown : 3;
	int room = ui_layout.hint_y - y - 2 - list_rows * (sf->h + 1);
	int side = room < W ? room : W;
	int r = side / 2 - 1;
	if (r >= 16) {
		int cx = W / 2, cy = y + r + 1;
		// the range set (a member beyond it sits on the rim), or one that fits the farthest
		uint32_t range = loc.range != 0u ? aprs_loc_range_m(loc.range) : ui_radar_range_m(far);
		bool course_up = me.fix && me.speed_kmh != 0xFFFFu && me.speed_kmh >= COURSE_UP_KMH && me.course != 0xFFFFu;
		uint16_t up = course_up ? (uint16_t)(me.course % 360u) : 0u;
		ui_circle(cx, cy, r, ui_col.line);
		ui_circle(cx, cy, r / 2, ui_col.line);
		ring_label(cx + 2, cy - r + 1, range);
		ring_label(cx + 2, cy - r / 2 + 1, range / 2u);
		// North: where it is with the radar turned (course up), else at the top
		int nx, ny;
		(void)ui_radar_xy(range, 0, up, range, r, &nx, &ny);
		gfx_text(t, cx + nx - t->w / 2, cy + ny - (ny < 0 ? 0 : t->h), "N", course_up ? ui_col.warn : ui_col.dim);
		// Us: a cross at the center
		gfx_hline(cx - 3, cy, 7, ui_col.fg);
		gfx_vline(cx, cy - 3, 7, ui_col.fg);
		for (uint8_t i = 0; i < n; i++) {
			aprs_station_t st;
			uint32_t m;
			uint16_t deg;
			int dx, dy;
			if (!ui_svc_aprs_station(i, &st) || !member(&st) || !ui_svc_aprs_range(&st, &m, &deg))
				continue;
			bool inside = ui_radar_xy(m, deg, up, range, r, &dx, &dy);
			bool stale = ui_st.now_ms - st.pos_ms > STALE_MS;
			color_t mc = stale ? ui_col.dim : ui_col.rx;
			if (inside)
				ui_disc(cx + dx, cy + dy, r >= 40 ? 3 : 2, mc);
			else
				ui_circle(cx + dx, cy + dy, 2, mc);	// beyond the range: on the rim
			if (r >= 40) {
				char lb[8];
				short_call(lb, st.call);
				int lw = gfx_text_width(t, lb);
				int lx = cx + dx + 4 + lw <= W ? cx + dx + 4 : cx + dx - 4 - lw;
				gfx_text(t, lx, cy + dy - t->h / 2, lb, mc);
			}
		}
		y = cy + r + 3;
	}

	// The list: each member's distance, direction and the position's age, in the station list's order
	// (the most recently heard first)
	for (uint8_t i = 0, rows = 0; i < n && rows < list_rows; i++) {
		aprs_station_t st;
		uint32_t m;
		uint16_t deg;
		if (!ui_svc_aprs_station(i, &st) || !member(&st) || !ui_svc_aprs_range(&st, &m, &deg))
			continue;
		char call[8], right[24];
		short_call(call, st.call);
		sb_init(&b, right, sizeof right);
		sb_range(&b, m, deg);
		sb_str(&b, "  ");
		sb_age(&b, ui_st.now_ms - st.pos_ms);
		bool stale = ui_st.now_ms - st.pos_ms > STALE_MS;
		gfx_text(sf, 0, y, call, stale ? ui_col.dim : ui_col.fg);
		gfx_text(sf, W - gfx_text_width(sf, right), y, right, ui_col.dim);
		y += sf->h + 1;
		rows++;
	}
	if (shown == 0u && loc.on && loc.freq_hz != 0u) {
		gfx_text(sf, 0, y, TR(LOC_EMPTY, "No one from the group yet"), ui_col.dim);
		// what went out and what came in, so a test in the field shows which side fails
		aprs_view_t av;
		if (ui_svc_aprs_view(&av) && y + 2 * (sf->h + 1) <= ui_layout.hint_y) {
			sb_init(&b, s, sizeof s);
			sb_str(&b, TR(LOC_BODY_SENT, "Sent"));
			sb_chr(&b, ' ');
			sb_u32(&b, av.loc_sent, 1);
			sb_str(&b, TR(LOC_BODY_HEARD, ", heard"));
			sb_chr(&b, ' ');
			sb_u32(&b, av.loc_heard, 1);
			gfx_text_fit(sf, s, W, fit, sizeof fit);
			gfx_text(sf, 0, y + sf->h + 1, fit, ui_col.dim);
		}
	}

	ui_draw_bottom(&ui_st, TR(LOC_HINT, "OK send position  # settings"));
	ui_draw_banner(&ui_st);
}

static bool loc_key(const input_event_t *ev)
{
	if (ev->gesture != GESTURE_PRESS)
		return false;
	switch (ev->action) {
	case ACT_SELECT:
		ui_svc_aprs_loc(&loc);
		if (!loc.on || loc.freq_hz == 0u)
			ui_toast(TR(LOC_TOAST_SET_UP, "Turn the Locator on first (#)"));
		else if (ui_svc_aprs_loc_send_now())
			ui_toast(TR(LOC_TOAST_SENT, "Position sent to the group"));
		else
			ui_toast(TR(LOC_TOAST_NOT_SENT, "Can't send now"));
		ui_dirty();
		return true;
	case ACT_CONTEXT:
		ui_push(SCR_LOCATOR_SET, 0);
		return true;
	default:
		return false;
	}
}

const ui_scr_def_t ui_locator_screen = {
	.name = "locator", .flags = SF_FIELD, .draw = loc_draw, .key = loc_key,
};

// --- Settings ---

enum { LS_ON, LS_FREQ, LS_INTERVAL, LS_GROUP, LS_RANGE, LS_RELAY, LS_SEND, LS_COUNT };

// The group's frequency typed on its row, as the APRS page's custom frequency (its own digits)
static bool freq_typing;
static char freq_digits[UI_ENTRY_MAX + 1];
static uint8_t freq_len;

static uint16_t set_count(void)
{
	return LS_COUNT;
}

static void set_item(uint16_t i, ui_item_t *it)
{
	static const tr_id_t names[LS_COUNT] = { TRN(LOC_TITLE, "Locator"), TRN(APRS_LABEL_FREQUENCY, "Frequency"),
		TRN(APRS_LABEL_INTERVAL, "Interval"), TRN(LOC_LABEL_GROUP, "Group"), TRN(LOC_LABEL_RANGE, "Radar range"),
		TRN(LOC_LABEL_RELAY, "Repeat for the group"),
		TRN(APRS_ROW_SEND_NOW, "Send position now") };
	if (i >= LS_COUNT)
		return;
	ui_svc_aprs_loc(&loc);
	item_num_set(it, (uint16_t)(i + 1u));
	str_copy(it->label, sizeof it->label, tr(names[i]));
	sbuf_t b;
	sb_init(&b, it->value, sizeof it->value);
	switch (i) {
	case LS_ON:
		sb_str(&b, loc.on ? TR(VALUE_ON, "On") : TR(VALUE_OFF, "Off"));
		break;
	case LS_FREQ:
		if (freq_typing) {
			for (uint8_t k = 0; k < freq_len; k++)
				sb_chr(&b, freq_digits[k]);
			sb_chr(&b, '_');
			it->flags |= UI_ITEM_EDIT;
		} else if (loc.freq_hz != 0u) {
			sb_freq(&b, loc.freq_hz);
		} else {
			sb_str(&b, TR(LOC_VALUE_NOT_SET, "Not set"));
		}
		break;
	case LS_INTERVAL:
		interval_text(&b, loc.interval);
		break;
	case LS_GROUP:
		sb_u32(&b, loc.group, 1);
		break;
	case LS_RANGE:
		if (loc.range == 0u)
			sb_str(&b, TR(VALUE_AUTO, "Auto"));
		else
			dist_text(&b, aprs_loc_range_m(loc.range));
		break;
	case LS_RELAY:
		sb_str(&b, loc.relay ? TR(VALUE_ON, "On") : TR(VALUE_OFF, "Off"));
		break;
	default:
		break;
	}
}

static void set_select(uint16_t i, bool hold)
{
	ui_svc_aprs_loc(&loc);
	switch (i) {
	case LS_ON:
		loc.on = !loc.on;
		if (loc.on && loc.freq_hz == 0u)
			ui_toast(TR(LOC_TOAST_NEEDS_FREQ, "Set the group frequency too"));
		break;
	case LS_FREQ:
		freq_typing = true;
		freq_len = 0;
		freq_digits[0] = '\0';
		ui_dirty();
		return;
	case LS_INTERVAL:
		loc.interval = (uint8_t)((loc.interval + (hold ? APRS_LOC_INTERVALS - 1u : 1u)) % APRS_LOC_INTERVALS);
		break;
	case LS_GROUP:
		loc.group = hold ? (uint8_t)(loc.group > 1u ? loc.group - 1u : APRS_LOC_GROUP_MAX)
				 : (uint8_t)(loc.group < APRS_LOC_GROUP_MAX ? loc.group + 1u : 1u);
		break;
	case LS_RANGE:
		loc.range = (uint8_t)((loc.range + (hold ? APRS_LOC_RANGES - 1u : 1u)) % APRS_LOC_RANGES);
		break;
	case LS_RELAY:
		loc.relay = !loc.relay;
		break;
	case LS_SEND:
		if (!loc.on || loc.freq_hz == 0u)
			ui_toast(TR(LOC_TOAST_SET_UP, "Turn the Locator on first (#)"));
		else if (ui_svc_aprs_loc_send_now())
			ui_toast(TR(LOC_TOAST_SENT, "Position sent to the group"));
		else
			ui_toast(TR(LOC_TOAST_NOT_SENT, "Can't send now"));
		return;
	default:
		return;
	}
	ui_svc_aprs_set_loc(&loc);
	ui_dirty();
}

// The frequency entry's keys: digits, OK sets, Back takes a digit back then leaves; another key leaves it
static bool set_key(const input_event_t *ev)
{
	if (!freq_typing)
		return false;
	bool press = ev->gesture == GESTURE_PRESS || ev->gesture == GESTURE_LONG;
	bool digit = ev->action >= ACT_DIGIT_0 && ev->action <= ACT_DIGIT_9;
	if (digit || ev->action == ACT_SELECT || ev->action == ACT_BACK) {
		if (digit && press) {
			(void)ui_freq_entry_digit(freq_digits, &freq_len, (char)('0' + (ev->action - ACT_DIGIT_0)));
		} else if (ev->action == ACT_SELECT && press) {
			if (freq_len > 0) {
				uint32_t hz = ui_freq_entry_hz(freq_digits, freq_len);
				if (hz != 0u) {
					ui_svc_aprs_loc(&loc);
					loc.freq_hz = hz;
					ui_svc_aprs_set_loc(&loc);
					ui_svc_aprs_loc(&loc);
					if (loc.freq_hz != hz)
						ui_toast(TR(LOC_TOAST_NO_TX, "The radio can't send there"));
					freq_typing = false;
				}
			} else {
				freq_typing = false;
			}
		} else if (ev->action == ACT_BACK && ev->gesture == GESTURE_PRESS) {
			if (freq_len > 0)
				freq_digits[--freq_len] = '\0';
			else
				freq_typing = false;
		}
		ui_dirty();
		return true;
	}
	if (press || ev->gesture == GESTURE_REPEAT || ev->action == ACT_ENC_STEP) {
		freq_typing = false;
		ui_dirty();
	}
	return false;
}

static void set_enter(void)
{
	freq_typing = false;
}

static const char *set_hint(void)
{
	return freq_typing ? TR(APRS_HINT_TYPING, "0-9 type  OK set  Back") : TR(HINT_OK_PICK_BACK, "OK pick  Back");
}

const ui_scr_def_t ui_locator_set_screen = {
	.name = "locator-settings", .flags = SF_LIST | SF_NUMBERED | SF_HINT_FN, .prefix = TRN(LOC_TITLE, "Locator"),
	.count = set_count, .item = set_item, .select = set_select, .key = set_key, .enter = set_enter,
	.hint_fn = set_hint,
};

#endif

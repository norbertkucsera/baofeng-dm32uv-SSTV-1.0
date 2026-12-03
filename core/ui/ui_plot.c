// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Round plots (ui_plot.h)
#include "ui_plot.h"

int ui_isin(int deg)
{
	static const uint16_t q[16] = { 0, 27, 53, 79, 104, 128, 150, 171, 190, 207, 222, 234, 243, 250, 255, 256 };
	deg %= 360;
	if (deg < 0)
		deg += 360;
	int sign = deg >= 180 ? -1 : 1;
	deg %= 180;
	if (deg > 90)
		deg = 180 - deg;
	int i = deg / 6, r = deg % 6;
	int v = q[i] + (i < 15 ? (q[i + 1] - q[i]) * r / 6 : 0);
	return sign * v;
}

void ui_circle(int cx, int cy, int r, color_t c)
{
	int x = r, y = 0, e = 1 - r;
	while (x >= y) {
		gfx_pixel(cx + x, cy + y, c); gfx_pixel(cx - x, cy + y, c);
		gfx_pixel(cx + x, cy - y, c); gfx_pixel(cx - x, cy - y, c);
		gfx_pixel(cx + y, cy + x, c); gfx_pixel(cx - y, cy + x, c);
		gfx_pixel(cx + y, cy - x, c); gfx_pixel(cx - y, cy - x, c);
		y++;
		if (e < 0) {
			e += 2 * y + 1;
		} else {
			x--;
			e += 2 * (y - x) + 1;
		}
	}
}

void ui_disc(int cx, int cy, int r, color_t c)
{
	int dx = r;
	for (int dy = 0; dy <= r; dy++) {
		while (dx * dx + dy * dy > r * r + r)
			dx--;
		gfx_hline(cx - dx, cy + dy, 2 * dx + 1, c);
		gfx_hline(cx - dx, cy - dy, 2 * dx + 1, c);
	}
}

uint32_t ui_radar_range_m(uint32_t far_m)
{
	static const uint32_t steps[] = { 100, 200, 500, 1000, 2000, 5000, 10000, 20000, 50000, 100000 };	// up to 100 km
	uint32_t want = far_m + far_m / 7u;	// about 15 % beyond: the farthest isn't on the rim
	for (unsigned i = 0; i < sizeof(steps) / sizeof(steps[0]); i++) {
		if (steps[i] >= want)
			return steps[i];
	}
	return steps[sizeof(steps) / sizeof(steps[0]) - 1u];
}

bool ui_radar_xy(uint32_t dist_m, uint16_t bearing_deg, uint16_t up_deg, uint32_t range_m, int r, int *dx, int *dy)
{
	bool inside = dist_m <= range_m;
	uint32_t d = inside ? dist_m : range_m;
	int px = range_m != 0u ? (int)((uint64_t)d * (uint32_t)r / range_m) : 0;
	int a = (int)bearing_deg - (int)up_deg;
	*dx = px * ui_isin(a) / 256;
	*dy = -(px * ui_isin(a + 90) / 256);
	return inside;
}

bool ui_radar_turn(ui_radar_turn_t *t, bool fix, uint16_t speed_kmh, uint16_t course, uint32_t now_ms,
		   uint16_t *up_deg)
{
	bool known = fix && speed_kmh != 0xFFFFu && course != 0xFFFFu;
	bool fast = known && speed_kmh >= UI_RADAR_UP_KMH;
	bool slow = !known || speed_kmh < UI_RADAR_DOWN_KMH;
	if (t->moving ? !slow : !fast) {
		t->changing = false;			// as it is: a change starts over
	} else if (!t->changing) {
		t->changing = true;
		t->since_ms = now_ms;
	} else if (now_ms - t->since_ms >= UI_RADAR_TURN_MS) {
		t->moving = !t->moving;
		t->changing = false;
	}
	if (t->moving && fast) {
		t->up_deg = (uint16_t)(course % 360u);
	}
	*up_deg = t->moving ? t->up_deg : 0u;
	return t->moving;
}

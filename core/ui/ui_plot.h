// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Round plots: the GPS sky (ui_gps.c) and the Locator's radar (ui_locator.c, docs/spec/locator.md 4). Whole degrees,
// integer arithmetic
#ifndef UI_PLOT_H
#define UI_PLOT_H

#include <stdint.h>
#include <stdbool.h>
#include "gfx.h"

// sin x 256 of a whole degree (any, negative too)
int ui_isin(int deg);
void ui_circle(int cx, int cy, int r, color_t c);
void ui_disc(int cx, int cy, int r, color_t c);

// The radar's outer ring for the farthest station: the smallest round distance (100 m, 200 m, 500 m, 1 km ... 100 km)
// at least 15 % beyond it
uint32_t ui_radar_range_m(uint32_t far_m);
// Where a station dist_m away on bearing_deg (true, 0 north) sits on a radar of radius r for range_m, with up_deg
// (true) at the top: dx right, dy down from the centre. False when it lies beyond the range (put on the rim)
bool ui_radar_xy(uint32_t dist_m, uint16_t bearing_deg, uint16_t up_deg, uint32_t range_m, int r, int *dx, int *dy);

// The radar turns with the course while walking or faster. A GPS standing still reports a few km/h with a random
// course, so it turns only after UI_RADAR_TURN_MS at UI_RADAR_UP_KMH or more, and back to north up after
// UI_RADAR_TURN_MS under UI_RADAR_DOWN_KMH. speed_kmh or course 0xFFFF: unknown (north up)
#define UI_RADAR_UP_KMH		5u
#define UI_RADAR_DOWN_KMH	3u
#define UI_RADAR_TURN_MS	4000u
typedef struct {
	bool moving;		// course up
	bool changing;		// since_ms holds when the change began
	uint32_t since_ms;
	uint16_t up_deg;	// the course of the last fix fast enough
} ui_radar_turn_t;
// The radar's up for a fix at now_ms: true with *up_deg the course (course up), false north up
bool ui_radar_turn(ui_radar_turn_t *t, bool fix, uint16_t speed_kmh, uint16_t course, uint32_t now_ms,
		   uint16_t *up_deg);

#endif

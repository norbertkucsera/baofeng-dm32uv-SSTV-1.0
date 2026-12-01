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

// The radar's outer ring for the farthest station: the smallest round distance (100 m, 200 m, 500 m, 1 km ... 500 km)
// at least 15 % beyond it
uint32_t ui_radar_range_m(uint32_t far_m);
// Where a station dist_m away on bearing_deg (true, 0 north) sits on a radar of radius r for range_m, with up_deg
// (true) at the top: dx right, dy down from the centre. False when it lies beyond the range (put on the rim)
bool ui_radar_xy(uint32_t dist_m, uint16_t bearing_deg, uint16_t up_deg, uint32_t range_m, int r, int *dx, int *dy);

#endif

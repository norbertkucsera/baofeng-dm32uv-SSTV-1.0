// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Locator (docs/spec/locator.md 6): the group tag written and read back, what isn't a tag, the intervals, the radar's
// range for the farthest member, and where a member sits on it, north up and course up.
#include <stdio.h>
#include <string.h>
#include "aprs/aprs_fmt.h"
#include "ui_plot.h"

static int failures;
#define CHECK(c, ...) do { if (!(c)) { failures++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

// ui_plot.c draws through these; the math here draws nothing
void gfx_pixel(int x, int y, color_t c) { (void)x; (void)y; (void)c; }
void gfx_hline(int x, int y, int w, color_t c) { (void)x; (void)y; (void)w; (void)c; }

int main(void)
{
	char t[8];
	CHECK(aprs_loc_tag(7, t, sizeof t) == 5 && strcmp(t, "LOC:7") == 0, "tag 7: %s", t);
	CHECK(aprs_loc_tag(42, t, sizeof t) == 6 && strcmp(t, "LOC:42") == 0, "tag 42: %s", t);
	CHECK(aprs_loc_tag(0, t, sizeof t) == 0 && t[0] == '\0', "no group 0");
	CHECK(aprs_loc_tag(100, t, sizeof t) == 0, "no group 100");
	for (unsigned g = 1; g <= 99; g++) {
		aprs_loc_tag((uint8_t)g, t, sizeof t);
		CHECK(aprs_loc_group(t, strlen(t)) == g, "round trip %u", g);
	}
	const char *other[] = { "", "LOC:", "LOC:x", "LOC:0", "LOC:123", "loc:7", " LOC:7", "LOCX7", "Hiking LOC:7" };
	for (unsigned i = 0; i < sizeof(other) / sizeof(other[0]); i++)
		CHECK(aprs_loc_group(other[i], strlen(other[i])) == 0, "not a tag: '%s'", other[i]);
	CHECK(aprs_loc_group("LOC:7 on the ridge", 18) == 7 && aprs_loc_group("LOC:12/", 7) == 12, "a tag then text");
	// after an altitude, as a position's builder puts it before the comment (the field bug: no member ever shown)
	CHECK(aprs_loc_group("/A=001234LOC:7", 14) == 7 && aprs_loc_group("/A=-00012LOC:12", 15) == 12, "after altitude");
	CHECK(aprs_loc_group("/A=0012LOC:7", 12) == 0 && aprs_loc_group("/A=001234 LOC:7", 15) == 0 &&
	      aprs_loc_group("/A=001234", 9) == 0, "not after anything else");
	CHECK(aprs_loc_interval_s(0) == 30 && aprs_loc_interval_s(4) == 600 && aprs_loc_interval_s(9) == 60, "intervals");

	// The range: a round step at least 15 % beyond the farthest
	CHECK(ui_radar_range_m(0) == 100 && ui_radar_range_m(80) == 100 && ui_radar_range_m(90) == 200, "short ranges");
	CHECK(ui_radar_range_m(900) == 2000 && ui_radar_range_m(4300) == 5000 && ui_radar_range_m(4400) == 10000,
	      "km ranges");
	CHECK(ui_radar_range_m(9000) == 20000 && ui_radar_range_m(17000) == 20000 && ui_radar_range_m(18000) == 50000,
	      "tens of km");
	CHECK(ui_radar_range_m(43000) == 50000 && ui_radar_range_m(44000) == 100000, "to 100 km");
	CHECK(ui_radar_range_m(87000) == 100000 && ui_radar_range_m(900000) == 100000, "capped at 100 km");
	// The range setting: auto, then 100 m to 100 km
	CHECK(aprs_loc_range_m(0) == 0 && aprs_loc_range_m(1) == 100 && aprs_loc_range_m(3) == 500 &&
	      aprs_loc_range_m(7) == 10000 && aprs_loc_range_m(8) == 20000 && aprs_loc_range_m(9) == 50000 &&
	      aprs_loc_range_m(10) == 100000 && aprs_loc_range_m(11) == 0, "range codes");
	// A member 80 km away on the 100 km radar: 4/5 of the radius
	int fx, fy;
	CHECK(ui_radar_xy(80000, 180, 0, 100000, 100, &fx, &fy) && fx == 0 && fy == 80, "far: %d %d", fx, fy);
	CHECK(!ui_radar_xy(120000, 0, 0, 100000, 100, &fx, &fy) && fy == -100, "beyond 100 km: on the rim");

	// North up: north at the top, east to the right; half the range at half the radius
	int dx, dy;
	CHECK(ui_radar_xy(1000, 0, 0, 2000, 100, &dx, &dy) && dx == 0 && dy == -50, "north: %d %d", dx, dy);
	CHECK(ui_radar_xy(2000, 90, 0, 2000, 100, &dx, &dy) && dx == 100 && dy == 0, "east: %d %d", dx, dy);
	CHECK(ui_radar_xy(2000, 180, 0, 2000, 100, &dx, &dy) && dx == 0 && dy == 100, "south: %d %d", dx, dy);
	CHECK(ui_radar_xy(2000, 270, 0, 2000, 100, &dx, &dy) && dx == -100 && dy == 0, "west: %d %d", dx, dy);
	CHECK(ui_radar_xy(2000, 45, 0, 2000, 100, &dx, &dy) && dx > 65 && dx < 75 && dy < -65 && dy > -75, "NE");
	// Course up: walking east, a member to the east is straight ahead
	CHECK(ui_radar_xy(2000, 90, 90, 2000, 100, &dx, &dy) && dx == 0 && dy == -100, "ahead: %d %d", dx, dy);
	CHECK(ui_radar_xy(2000, 0, 90, 2000, 100, &dx, &dy) && dx == -100 && dy == 0, "north on the left: %d %d", dx, dy);
	// Beyond the range: on the rim, and said so
	CHECK(!ui_radar_xy(9000, 0, 0, 2000, 100, &dx, &dy) && dy == -100, "beyond: on the rim");

	if (failures) {
		printf("locatorTest: %d failures\n", failures);
		return 1;
	}
	printf("locatorTest: all passed\n");
	return 0;
}

// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// DM-32UV debug link view keys (the `board` section, docs/spec/debuglink.md 3.7; key list in
// docs/spec/hardware-dm32.md 9): what a HIL test needs to see of the speaker path
#include "config.h"
#if CONFIG_DEBUGLINK	// the whole file
#include "dm32.h"
#include "debuglink/dl_fmt.h"
#if CONFIG_APRS_RX
#include "fm_rx_audio.h"
#endif

bool dm32_view_line(uint8_t i, char *buf, uint8_t len)
{
	switch (i) {
	case 0:		// who keeps the speaker amplifier on (dm32_amp_users): 0 while nothing plays
		dl_fmt(buf, len, "amp_users=0x%02x", (unsigned)dm32_amp_users());
		return true;
#if CONFIG_APRS_RX
	case 1:		// FM receive audio halves copied for APRS, and those lost because the radio task read too late
	case 2: {
		uint32_t h, d;
		hrc_fm_rx_stats(&h, &d);
		if (i == 1)
			dl_fmt(buf, len, "fm_rx_halves=%u", (unsigned)h);
		else
			dl_fmt(buf, len, "fm_rx_dropped=%u", (unsigned)d);
		return true;
	}
#endif
	default:
		return false;
	}
}

#endif

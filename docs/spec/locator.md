<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 The RadioFoundry Authors -->

# Locator

The Locator shows where the members of a group are, on a radar around the radio, and sends the radio's own position to
them. It is for a group outdoors or in an emergency: positions go over the air on the group's own frequency and are
marked so that APRS gateways (iGates) keep them off the internet. It is built on the APRS engine
([aprs.md](aprs.md)): the same packets, the same receive side and station list. The code is in `core/aprs/`
(`aprs_loc_*`, `aprs_fmt.c`), `core/ui/ui_locator.c` and `core/ui/ui_plot.c`.

| Part | Status |
|---|---|
| Group tag, intervals, ranges (`aprs_fmt.c`) | Written, host-tested (section 6) |
| Its own beacon and frequency next to APRS (`CONFIG_LOCATOR`) | Written, host-tested; untested on a radio |
| Tools > Locator: radar and settings | Written, flow-tested; tried on a radio, a member on the radar not yet seen |

`CONFIG_LOCATOR` needs `CONFIG_APRS_RX` and follows it by default. It costs about 3.8 KB of flash.

The packets are plain APRS: anyone listening can read them, and the operator identifies with the callsign as for any
APRS packet. The group's frequency is the operator's choice and responsibility: the radio takes any frequency it
transmits on. `NOGATE` is a convention iGates follow, not a guarantee; an iGate that ignores it
can still gate a packet it hears. On a frequency away from the APRS frequency, few iGates listen at all.

## 1. Model

| Item | Rule |
|---|---|
| Group | A number 1-99, the same on every member's radio |
| Group frequency | A frequency the group agrees on, typed by hand: any frequency the radio transmits on (a band with transmit, `aprs_tx_hz`); one outside them is refused. It is apart from the APRS frequency, which follows the APRS region (or its custom frequency) and is held to the amateur bands. Setting one never changes the other |
| Member | A station in the APRS station list with a position whose comment starts with the group's tag (section 2) |
| Receive | Like APRS: only while the radio's FM channel is on the group frequency (one receiver). Elsewhere the radar shows "Tune to" and the frequency |
| Send | Like an APRS beacon: the radio leaves the channel, sends on the group frequency and comes back (aprs.md 6). A transmission carries the frames of one frequency only |

## 2. Group tag

The beacon's comment is the tag alone: `LOC:` and the group number without leading zeros (`LOC:7`, `LOC:42`).

| Function | Rule |
|---|---|
| `aprs_loc_tag(group, out, cap)` | Writes the tag; 0 (nothing written) for group 0 or over 99 |
| `aprs_loc_group(text, len)` | The group of a comment that starts with the tag, or has it right after an altitude (`/A=` and 6 digits or a sign and 5): `LOC:`, then 1-2 digits not starting the group at 0, then the end or a non-digit. 0 for anything else (lower case, a leading space, three digits, other text before the tag) |
| `aprs_loc_interval_s(code)` | Codes 0-4: 30 s, 1 min, 2 min, 5 min, 10 min. Anything else: 1 min |
| `aprs_loc_range_m(code)` | Codes 0-10: 0 (auto), 100 m, 200 m, 500 m, 1 km, 2 km, 5 km, 10 km, 20 km, 50 km, 100 km. Anything else: 0 |

Another radio's APRS station sees a member as an ordinary position with the comment `LOC:7`. The Locator's packet
carries no altitude: a position's builder writes `/A=` before the comment, and the first firmware with the Locator
sent `/A=001234LOC:7` with every GPS fix, which no radio took for a member. The parser takes that form too, for
radios still on it.

## 3. Next to APRS

While the Locator is on and has a frequency (`aprs_loc_active()`), it sends on its own, next to APRS. APRS keeps its
settings, frequency, path, comment and beacons, and its page shows its own frequency. Each queued frame carries the
frequency it goes out on (`qframe_t.hz`).

| Item | APRS | Locator |
|---|---|---|
| Frequency | The region's or the custom one (amateur bands) | The group frequency (any the radio sends on) |
| Path | The APRS path | `WIDE1-1,NOGATE` (`APRS_LOC_PATH`) |
| Comment | The APRS comment | The group tag |
| Beacon | As set (interval, smart beaconing, triggers) | Its own timer: at once when turned on or moved to another frequency, then every Locator interval; a full queue tries again after 2 s. Locator screen OK: at once (`aprs_loc_send_now`) |
| To APRS-IS, over DMR | As set | Never |
| Receive | On its frequency with receiving on | On the group frequency, whatever APRS's receive setting |
| Messages | To anyone else | To a station whose last packet was heard on the group frequency (`aprs_station_t.loc`), while the Locator runs: on the group frequency with its path, never to APRS-IS (`out.loc`, `aprs.msg_loc` in the debug view). Turned off while one waits: the message is dropped |
| Heard there | Everything APRS does | The station list, messages to us (kept and acked on the group frequency, with its path) and acks of ours, and the digipeater as fill-in (`WIDE1-1`) when **Repeat for the group** is on. No relay, iGate or third-party traffic |

The receiver hears one frequency: the channel's. On the group frequency the Locator's rules apply; on a group frequency
that is also APRS's, APRS's (the Locator's own packets say `NOGATE`, which the iGate keeps off APRS-IS anyway). Muting
APRS audio (`aprs_mute_hz`) mutes APRS's frequency only: the group may talk on its own.

## 4. Screens

**Tools > Locator** (`locator`):

| Part | Content |
|---|---|
| Top | The title and the group |
| Status line | Off: "# to set up"; no frequency; no callsign (nothing goes out: the radio name isn't one); the same callsign and SSID heard straight from another radio in the last 10 minutes (`aprs_view_t.dup_ms`: neither lists the other); "Tune to" and the frequency; "No GPS fix"; otherwise the frequency and the interval |
| Radar | Two rings, labeled with their distance (the inner one to 0.1 km under 10 km: 2.5 km on the 5 km radar). The range is the one set (Radar range), or on Auto a round step (100 m to 100 km) at least 15 % beyond the farthest member (`ui_radar_range_m`). North up; course up after 4 s at 5 km/h or more with a course, back to north up after 4 s under 3 km/h (a GPS standing still reports a few km/h with a random course), "N" marked where north is. The radio at the center as a cross, members as dots with their callsign (no SSID) when the radar is large enough. A member beyond the range sits on the rim as a ring |
| Members | Up to 3 rows: callsign, distance and direction, the position's age, most recently heard first. A position older than 15 minutes is dimmed. With none: "No one from the group yet" and "Sent N, heard M" (`loc_sent`: the Locator's positions queued; `loc_heard`: packets with the group's tag heard) |
| Keys | OK sends the position now; # opens the settings |

The radar's size follows the screen: what is left above the list, as wide as the screen at most. Under a radius of 16
pixels there is no radar, only the list.

**Locator settings** (`locator-settings`): On (without a frequency it is on but idle, and says to set one), Frequency
(typed as on the APRS page; "The radio can't send there" for one outside its bands), Interval (OK next, hold back),
Group (OK +1, hold -1, round from 99 to 1), Radar range (Auto, 100 m to 100 km; OK next, hold back), Repeat for the
group, Send position now.

## 5. Settings

In `settings_t` (layout 1, [settings-store.md](settings-store.md)), after `aes_mi_res`:

| Field | Meaning |
|---|---|
| `loc_flags` | `SETTINGS_LOC_ON` (0x01), `SETTINGS_LOC_RELAY` (0x02) |
| `loc_interval` | Interval code, section 2 |
| `loc_group` | 1-99; 0 reads as 1 |
| `loc_range` | Radar range code, section 2; one past the list reads as 0 (auto) |
| `loc_freq_hz` | The group frequency; 0 not set. A stored value the radio can't send on reads as 0 |

Defaults (all zero): off, no frequency, 30 s, group 1, auto range, no repeating.

## 6. Tests

| Test | Checks |
|---|---|
| `locatorTest` | The tag for 1-99 written and read back, groups 0 and 100, comments that aren't a tag, a tag followed by text, a tag after an altitude, the intervals, the range codes, the radar range steps and the 100 km cap, member positions north up, course up and beyond the range |
| `aprsRadioTest` (`test_locator`) | The Locator's beacon on the group frequency with its path and tag, at its interval and on its Send now; APRS's page still on its frequency and its Send now there with its path, no tag; nothing to APRS-IS; the APRS settings unchanged; a member whose tag follows an altitude; the counters; our packet digipeated back isn't another radio, one heard straight with our callsign is; a PMR446 frequency taken, CB (not a band of the radio) refused; off: nothing more from the Locator |
| `aprsRadioTest` (`test_locator_message`) | A message to a member heard on the group frequency goes there with the Locator's path and not to APRS-IS; its ack heard there ends it; a member's message there is kept and acked there; to a station not heard there, APRS's frequency and path; the Locator turned off with one waiting drops it |
| `aprsRadioTest` (`test_locator_air`) | One radio's Locator beacon, its own tones modulated to audio, through a second radio's demodulator on the group frequency: the first radio is a member there, 30 km due south, inside the 50 km range and beyond the 20 km one |
| `uiFlowTestLocator` | Tools > Locator opens (`screen=locator`) and says it is off; OK with the Locator off gives its toast; # opens the settings (`screen=locator-settings`) with the interval; the frequency entry opens; the Radar range row shows Auto |
| `settingsTest` | The new fields' offsets and the record size |

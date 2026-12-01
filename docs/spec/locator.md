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
| Group tag, intervals (`aprs_fmt.c`) | Written, host-tested (section 6) |
| Overlay on the APRS engine (`CONFIG_LOCATOR`) | Written, host-tested; untested on a radio |
| Tools > Locator: radar and settings | Written, flow-tested; untested on a radio |

`CONFIG_LOCATOR` needs `CONFIG_APRS_RX` and follows it by default. It costs about 3.8 KB of flash.

The packets are plain APRS on an amateur frequency: anyone listening can read them, and the operator identifies with
the callsign as for any APRS packet. `NOGATE` is a convention iGates follow, not a guarantee; an iGate that ignores it
can still gate a packet it hears. On a frequency away from the APRS frequency, few iGates listen at all.

## 1. Model

| Item | Rule |
|---|---|
| Group | A number 1-99, the same on every member's radio |
| Group frequency | A frequency the group agrees on. The same amateur-band check as the APRS custom frequency (`aprs_amateur_hz`); a frequency outside it is refused. The check takes the whole 70 cm band (420-450 MHz), so it lets PMR446 through: the band's rules are the operator's |
| Member | A station in the APRS station list with a position whose comment starts with the group's tag (section 2) |
| Receive | Like APRS: only while the radio's FM channel is on the group frequency (one receiver). Elsewhere the radar shows "Tune to" and the frequency |
| Send | Like an APRS beacon: the radio leaves the channel, sends on the group frequency and comes back (aprs.md 6) |

## 2. Group tag

The beacon's comment is the tag alone: `LOC:` and the group number without leading zeros (`LOC:7`, `LOC:42`).

| Function | Rule |
|---|---|
| `aprs_loc_tag(group, out, cap)` | Writes the tag; 0 (nothing written) for group 0 or over 99 |
| `aprs_loc_group(text, len)` | The group of a comment that starts with the tag: `LOC:`, then 1-2 digits not starting the group at 0, then the end or a non-digit. 0 for anything else (lower case, a leading space, three digits, text before the tag) |
| `aprs_loc_interval_s(code)` | Codes 0-4: 30 s, 1 min, 2 min, 5 min, 10 min. Anything else: 1 min |

Another radio's APRS station sees a member as an ordinary position with the comment `LOC:7`.

## 3. Overlay on APRS

While the Locator is on and has a frequency (`aprs_loc_active()`), the engine works from the Locator's values instead
of the user's APRS settings. The APRS settings themselves are left as they are and come back when the Locator is
turned off. The codeplug's APRS fields (`aprs_to_codeplug`) always carry the user's APRS settings.

| Item | APRS | Locator on |
|---|---|---|
| Frequency (send, receive, the view) | The region's or the custom frequency | The group frequency |
| Path | The APRS path | `WIDE1-1,NOGATE` (`APRS_PATH_LOCATOR`) |
| Comment | The APRS comment | The group tag |
| Beacon | As set | On, every Locator interval; smart beaconing, distance and after-PTT triggers off |
| Receive | As set | On |
| Over DMR | As set | Off: positions go only on FM |
| Digipeater | As set | Fill-in (`WIDE1-1` only) if **Repeat for the group** is on, else off |
| iGate, our packets to APRS-IS | As set | Off |

Turning the Locator on starts the beacon (`beacon_init`), so the first position goes out at once.

## 4. Screens

**Tools > Locator** (`locator`):

| Part | Content |
|---|---|
| Top | The title and the group |
| Status line | Off: "# to set up"; no frequency; "Tune to" and the frequency; "No GPS fix"; otherwise the frequency and the interval |
| Radar | Two rings, labeled with their distance. The range is a round step (100 m to 500 km) at least 15 % beyond the farthest member (`ui_radar_range_m`). North up; course up from 3 km/h with a course, "N" marked where north is. The radio at the center as a cross, members as dots with their callsign (no SSID) when the radar is large enough. A member beyond the range sits on the rim as a ring |
| Members | Up to 3 rows: callsign, distance and direction, the position's age, most recently heard first. A position older than 15 minutes is dimmed |
| Keys | OK sends the position now; # opens the settings |

The radar's size follows the screen: what is left above the list, as wide as the screen at most. Under a radius of 16
pixels there is no radar, only the list.

**Locator settings** (`locator-settings`): On (without a frequency it is on but idle, and says to set one), Frequency
(typed as on the APRS page; "Amateur bands only" for a frequency outside the check), Interval (OK next, hold back),
Group (OK +1, hold -1, round from 99 to 1), Repeat for the group, Send position now.

## 5. Settings

In `settings_t` (layout 1, [settings-store.md](settings-store.md)), after `aes_mi_res`:

| Field | Meaning |
|---|---|
| `loc_flags` | `SETTINGS_LOC_ON` (0x01), `SETTINGS_LOC_RELAY` (0x02) |
| `loc_interval` | Interval code, section 2 |
| `loc_group` | 1-99; 0 reads as 1 |
| `loc_reserved` | 0 |
| `loc_freq_hz` | The group frequency; 0 not set. A stored value outside the amateur check reads as 0 |

Defaults (all zero): off, no frequency, 30 s, group 1, no repeating.

## 6. Tests

| Test | Checks |
|---|---|
| `locatorTest` | The tag for 1-99 written and read back, groups 0 and 100, comments that aren't a tag, a tag followed by text, the intervals, the radar range steps and cap, member positions north up, course up and beyond the range |
| `aprsRadioTest` (`test_locator`) | The beacon on the group frequency with the Locator path and tag, the interval; nothing to APRS-IS; the APRS settings unchanged; a frequency outside the amateur check refused; off: back to the APRS frequency |
| `uiFlowTestLocator` | Tools > Locator opens (`screen=locator`) and says it is off; OK with the Locator off gives its toast; # opens the settings (`screen=locator-settings`) with the interval; the frequency entry opens |
| `settingsTest` | The new fields' offsets and the record size |

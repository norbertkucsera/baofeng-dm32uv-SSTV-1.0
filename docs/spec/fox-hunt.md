<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 The RadioFoundry Authors -->

# Fox hunting

Radio direction finding with the radio alone: the signal strength on the current channel or VFO as a meter, its last
30 s, the peak, and a tone whose pitch and rate rise with the signal, as a metal detector's do. A directional antenna,
or the body as a shield, gives the bearing. The code is in `core/fox/` and `core/ui/ui_fox.c`.

| Part | Status |
|---|---|
| Level, history, scale, tone (`core/fox/fox_calc.c`) | Written, host-tested (section 6) |
| Service and radio core hook (`CONFIG_FOX`) | Written, host-tested; untested on a radio |
| Tools > Fox hunt | Written, flow-tested; untested on a radio |

## 1. Reading

The radio core reads the board's signal strength every poll (`RADIO_POLL_MS`, 25 ms; `hal_radio_t.status`,
`rssi_dbm`) and hands the raw reading to the hunt (`fox_poll`), not the held level the DMR path shows. Readings are
taken only while the radio idles or receives on the frequency, never while it transmits.

## 2. Service

`core/fox/fox.c`: the hunt runs while its screen is open (`fox_enable`). The UI turns the tone on and off
(`fox_set_tone`, on by default), clears the peak and the history (`fox_clear`) and reads a copy (`fox_get`). Turning
the hunt on starts from nothing. The UI and radio tasks share it under `fox_lock` (the scheduler held, `fox_rtos.c`).

## 3. Arithmetic

| Item | Rule |
|---|---|
| Level | The first reading as it is, then a quarter of the way to each new one (about 100 ms at the poll), rounded to 1 dB, clamped to -140 .. -20 dBm |
| Peak | The strongest level since the hunt or the clear |
| History | 120 points, one per 250 ms (30 s), each the strongest level in its 250 ms. A gap in the readings fills at most the history |
| Scale | The history's weakest and strongest level (and the point being built), 3 dB beyond each, at least 20 dB wide, inside -140 .. -20 dBm. It follows the hunt: far away the scale is low and narrow, so a few dB still move the bar and the tone |
| Position | Where the level sits on the scale, 0 .. 256 |
| Tone | 40 ms ticks. Pitch 300 Hz at the bottom of the scale to 2000 Hz at the top, linear. From one tick's start to the next: 400 ms at the bottom to 80 ms at the top, linear |

## 4. Screen

Tools > 11 Fox hunt (two digits: no key picks it). From the top:

| Row | Shows |
|---|---|
| Where | The receive frequency and the channel's name |
| Level | dBm in the large font, colored by position (normal, receive color above a third of the scale, transmit color above three quarters), and S units at the right: S9 = -93 dBm, 6 dB per unit, S9+dB above (IARU Region 1, VHF and up) |
| Bar | The level on the scale, the peak as a mark |
| Scale | The scale's ends and the peak in dBm |
| History | A column per point, newest at the right, on the same scale |

| Key | Does |
|---|---|
| OK | Tone on or off |
| # (menu) | Clear the peak and the history |
| Back | Leave; the hunt stops |

The screen redraws every 250 ms. The tone goes through the beep engine (`beep_play_custom`, `CONFIG_SIG_TONES`) at the
Settings > Sound beep level: level 0 silences it. Received FM audio plays as usual between the ticks.

## 5. Limits

- Close to the transmitter the receiver saturates and the level stops rising. The usual cures, an attenuator, a
  frequency offset or the body as a shield, are the user's; the radio offers none yet.
- The level is the board's reading as it is: its accuracy and range are the board's (`hardware-*.md`).
- The debug link's core section shows `fox.on fox.tone fox.have fox.level fox.peak fox.lo fox.hi fox.points`.

## 6. Tests

`tests/host/foxTest.c`: the smoothing and clamping, the history points and a short peak in them, the 30 s limit and a
long gap, the scale at both ends of the range, the tone's pitch and rate at the ends and rising steadily between, the
ticks' timing, and the service (off, on, no readings while transmitting, tone off, clear, a new hunt).
`uiFlowTestFox` opens Tools > 11 Fox hunt and checks OK and # (menu).

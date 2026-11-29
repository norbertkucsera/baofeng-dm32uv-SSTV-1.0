<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 The RadioFoundry Authors -->

# Slow scan television (SSTV)

Analog picture transmission on FM: a tone between 1500 Hz (black) and 2300 Hz (white) scans the picture line by line,
with a 1200 Hz sync pulse per line. A VIS header names the mode. The radio sends and receives it with its own CPU:
no computer and no audio cable. The code is in `core/sstv/`. It is integer only and has no RTOS or board calls.

| Part | Status |
|---|---|
| Mode tables, encoder, decoder (`core/sstv/`) | Written, host-tested (section 8) |
| Radio integration: receive, send, mode setting, picture store, Tools > SSTV (`CONFIG_SSTV`) | Written, host-tested; untested on a radio (section 5) |
| Pictures to and from a computer | Not written (section 6) |

## 1. Signal

| Item | Value |
|---|---|
| Black / white | 1500 / 2300 Hz, linear in the pixel value 0..255 |
| Sync | 1200 Hz |
| VIS header | 300 ms 1900 Hz, 10 ms 1200 Hz, 300 ms 1900 Hz, then ten 30 ms bits: start (1200 Hz), 7 data bits LSB first (1100 Hz = 1, 1300 Hz = 0), even parity, stop (1200 Hz) |
| Color | RGB modes send the channels as they are. YUV modes use full range BT.601: Y = .299 R + .587 G + .114 B, B-Y x .564 and R-Y x .713 around 128 |

## 2. Modes

Every mode is 320 pixels wide. A line's segments are in `core/sstv/sstv_modes.c`.

| Mode | VIS | Rows | Line | Length with VIS | Color |
|---|---|---|---|---|---|
| Robot 36 | 8 | 240 | 150 ms: sync 9, porch 3, Y 88, separator 4.5, porch 1.5, R-Y or B-Y 44 | 36.9 s | Y every line, R-Y on even lines, B-Y on odd ones, shared by the pair. The separator is 1500 Hz before R-Y, 2300 Hz before B-Y |
| Robot 72 | 12 | 240 | 300 ms: sync 9, porch 3, Y 138, separator 4.5, porch 1.5, R-Y 69, separator 4.5, porch 1.5, B-Y 69 | 72.9 s | Y, R-Y, B-Y every line |
| Martin 1 | 44 | 256 | 446.4 ms: sync 4.862, porch 0.572, G, B, R 146.432 each, each followed by 0.572 | 115.2 s | RGB |
| Martin 2 | 40 | 256 | as Martin 1 with 73.216 ms scans | 59.0 s | RGB |
| Scottie 1 | 60 | 256 | 428.2 ms: separator 1.5, G 138.24, separator 1.5, B 138.24, sync 9, porch 1.5, R 138.24. One extra 9 ms sync before the first line | 110.5 s | RGB |
| Scottie 2 | 56 | 256 | as Scottie 1 with 88.064 ms scans | 72.0 s | RGB |
| PD 50 | 93 | 256 | 388.2 ms per two rows: sync 20, porch 2.08, Y, R-Y, B-Y, Y (second row) 91.52 each | 50.6 s | Two rows share R-Y and B-Y |
| PD 90 | 99 | 256 | as PD 50 with 170.24 ms scans | 90.9 s | Two rows share R-Y and B-Y |

Robot 36 is the quickest color mode in common use. Faster modes exist (8 and 12 s black and white), but few receivers
decode them, and they are not in the table.

## 3. Encoder

`sstv_enc_init(mode, rate, amplitude, vis, row callback)`, then `sstv_enc()` for PCM until it returns 0.

- One phase continuous oscillator (a 256-step Q15 sine table, a 32-bit phase).
- The time in a segment keeps its remainder into the next one, so the line clock is exact at any rate that divides
  1 MHz. The output is the table's length to the sample.
- A scan's pixel is the one under the current time (no interpolation between pixels).
- Rows come from the row callback when a line starts: one row, or the pair for Robot 36 and PD, whose color
  difference is the pair's mean. A callback that returns false ends the transmission (`aborted`).

## 4. Decoder

`sstv_dec_init(rate, callbacks)`, then `sstv_dec()` with received FM audio. Rates from 4 to 16 kHz that divide
1 MHz. Callbacks: `start` (the VIS named a mode), `row` (RGB, 8 bits per channel), `end` (complete, or how many
rows came).

| Stage | How |
|---|---|
| Frequency | A 31-tap Hilbert FIR (Hamming window) gives the analytic signal. A 14-step CORDIC gives its phase. The phase step per sample is the frequency. Pixels use it smoothed [1 2 1] / 4. Decisions use a 1 ms moving average |
| Leader | 150 ms within 150 Hz of 1900 Hz |
| Start bit | After the leader, the average under 1500 Hz for 20 ms. A shorter dip is the break |
| VIS | Each bit is the mean over the middle 18 ms of its 30 ms. Bad parity or an unknown code goes back to looking for a leader |
| Picture start | The start bit's edge + 300 ms + the mode's extra start sync |
| Pixels | Each sample goes to the pixel under it in the current segment (sum and count). When the segment ends, empty pixels are interpolated from their neighbors |
| Line clock | Line lengths from the table. A sync pulse (average under 1350 Hz, half to twice the mode's sync length) near where this line's or the next line's sync should end moves the clock half way to it and corrects the line length by 1/16 of the error, within 0.5 % |
| Robot 36 parity | The separator's mean tells R-Y from B-Y. On a mismatch the decoder swaps the two and follows the sender |
| End | Every line received; or 12 lines in a row without a sync; or 500 ms of silence (mean level under 100) |

Memory: about 6 KB of decoder state (one scan's sums, the channels of a line, one RGB row). The encoder is about 3 KB.

## 5. Radio integration

`CONFIG_SSTV` (on with `CONFIG_APRS_RX`). Untested on a radio.

### 5.1 Receive

- While Tools > SSTV is open the service (`core/sstv/sstv_svc.c`, radio task, every poll) runs the decoder on the
  board's received FM audio (`hal_afsk_t` receive side), on the current channel when it is FM and the radio idles
  or receives on it.
- APRS receive keeps the path on its own frequency: SSTV waits there (`SSTV_ERR_APRS`), and APRS waits while SSTV
  listens elsewhere.
- Memory: the DMR vocoder's working memory (`hal_vocoder_t.lend`), as P25 does. A channel that isn't FM releases it
  at the tune.

### 5.2 Send

- The SSTV screen queues a stored picture; the radio core (`radio_sm.c`) sends it on the user's FM channel with its
  tone and power once the radio is idle there (it gives up after 10 s of a busy channel).
- Keyed as the radio's own transmission (`tx_auto`), then the encoder's PCM goes into the modulator through
  `hal_audio_tap_t.fm_tx_inject` (on HR_C7000 boards: the prompt FIFO and timer APRS transmit uses). The radio task
  keeps a 128 ms ring full, the timer interrupt pulls it.
- Refused when the mode outlasts the channel's time-out (`SSTV_ERR_TOO_LONG`). PTT or any user request cuts it short.
- Level: the tap's `fm_tx_nominal_peak` (the nominal deviation).

### 5.3 Picture store

`hal_flash_map_t.picture_addr` / `picture_size` (804 KB; a board may give the parrot's recording area,
[parrot.md](parrot.md), the rest of a megabyte): a header sector (magic `SSTV`, the send mode, six slot records, of which the sixth is no
longer used, CRC-32), then five slots of 160 KB (320 x 256, RGB565, little endian).

- Slots 1 and 2 are the receive screen's two layers. A new picture swaps them: the last one goes under, and the new
  one's rows are written over the older slot, each sector erased just before its first row. Row r of the screen is
  the new picture's when it has come, else the last one's.
- Slots 3 to 5 are the saved pictures. Save copies the screen as it is (a mix of two pictures included) into the
  first free one, else the oldest, a few rows a poll. Delete frees one; a picture being saved or sent can't be
  deleted.
- Clear drops the screen's layers. What wasn't saved is lost.
- The header is rewritten through the journal (`core/storage`) when no picture is coming in.

### 5.4 Screens

Tools > 10 SSTV (two digits: no key picks it) opens a menu:

| Row | Screen |
|---|---|
| 1 Receive | Listens while open. A status line (listening, receiving with the mode and rows, saving, or why not), `Mode: auto` (the VIS header names the mode), and the screen. OK or # (menu) opens its actions: Save the screen, Clear the screen |
| 2 Send | A saved picture, its number and mode. Left / Right or Up / Down step through the saved pictures, # (menu) lists them. OK opens its actions: Send the picture (with the send mode), Stop sending, Delete the picture. The status line shows the send mode, or the progress while sending |
| 3 Settings | Send mode: the eight modes with their length |

Pictures are drawn in full color straight to the panel (`hal_display_t.blit`, `gfx_blit_row`) inside a hole of the
frame buffer (`gfx_hole`), because the frame buffer may hold 16 colors only. The hole closes while a list is on top.

The debug link's core section shows the service as `sstv.*` keys (state, decoder state and line, frequencies,
level, VIS and sync counts, layers, flash errors).

## 6. Pictures to and from a computer (not written)

Planned over the existing services: TFTP for the picture files and the HTTP status page for what was received. The
link carries pictures, not audio: a Robot 36 picture is 230 KB as RGB888, or about 20 s at the PPP link's 10 KB/s.

## 7. Limits

- Received with a VIS header only. A picture joined after its header is not decoded.
- 8 kHz gives about 2.2 samples per pixel on Robot 36's luminance and 1.1 on its color difference. Fine detail
  is softer than on a computer at 44.1 kHz.
- Interworking with other decoders' color scaling (full range here) is untested on air.

## 8. Tests

`tests/host/sstvTest.c` (`make -C tests/host`; `sstvTest --wav DIR` writes the audio and the decoded pictures):

| Test | Checks |
|---|---|
| Tables | Lengths, VIS look-up, rows, pixel value to frequency and back |
| Color | RGB to YUV and back within 3, white and black |
| Encoder | Length of every mode to the sample, rates refused, a failing row callback stops it |
| Each mode, clean | Mode found, every row, mean error under 8 |
| Each mode, noise | 20 dB under the tone over 4 kHz, after a second of noise: every row, mean error under 20 |
| Each mode, slow clock | The sender 0.3 % slow: every row, mean error under 12 |
| Each mode, cut off | Half the audio, then silence: ends incomplete with about half the rows |
| Noise, steady tone | No picture starts |

`tests/host/sstvSvcTest.c` runs the service on simulated flash and a fake receive path: a picture received, saved, a
second one cut over it and the mix saved, the header reloaded, a send of the screen and of a saved picture decoded
back, clear, delete. `uiFlowTestSstv` opens every SSTV screen.

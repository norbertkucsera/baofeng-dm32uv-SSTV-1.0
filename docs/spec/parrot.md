<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 The RadioFoundry Authors -->

# FM parrot

While the parrot is on, what the radio receives on its FM channel is recorded and sent back on the same channel once
the other station has stopped. A station hears how it sounds, and two stations out of each other's reach can talk
through the radio as a simplex repeater. The code is in `core/parrot/` and `core/ui/ui_parrot.c`.

| Part | Status |
|---|---|
| IMA ADPCM, the recording and the replay (`core/parrot/`) | Written, host-tested (section 7) |
| Radio core: the replay through the shared audio send (`CONFIG_PARROT`) | Written; untested on a radio |
| Tools > Parrot, the home screen's mark | Written, flow-tested; untested on a radio |

The radio transmits by itself while the parrot is on. The station's operator answers for its use: the band's rules on
unattended and automatic retransmission, and identification (the parrot sends no ID of its own).

## 1. Receive and record

| Item | Rule |
|---|---|
| Audio | The board's received FM audio at 8 kHz (`hal_afsk_t` receive side, as APRS and SSTV use it), read every radio poll |
| Start | The squelch opens (`RS_RX`: carrier, and the channel's receive tone where it has one) |
| End | The squelch stays closed `PARROT_HANG_MS` (1 s). It opening again before then continues the same recording (a dip, a breath) |
| Too short | Under `PARROT_MIN_MS` (0.7 s): dropped, nothing sent (a kerchunk, a squelch tail) |
| Longest | The recording area, or the channel's time-out less one second, whichever is shorter, in whole 256-byte pieces. Past it the rest of that transmission isn't kept; what came is sent back |
| Not recorded | The radio's own transmissions. A recording under way when the radio transmits (PTT) is dropped |

The audio is IMA ADPCM, 4 bits a sample (4000 bytes a second), written to the recording area
(`hal_flash_map_t.recording_addr` / `recording_size`) from its start in 256-byte pieces, each 4 KB sector erased just
before its first byte. The length and the peak are kept in RAM only: a restart forgets the recording.

## 2. When it can't listen

It pauses, says why, and listens again once that has gone:

| Why | Shown |
|---|---|
| The channel isn't FM | Pick an FM channel |
| APRS receive has the audio path on this frequency | APRS uses this frequency |
| SSTV wants the audio path (its Receive screen is open, or a picture is queued or going out) | SSTV has the audio |
| No working memory (DMR voice holds the vocoder's) | Not now: DMR voice uses the memory |
| The board has no receive audio, or no recording area | No receive audio / No room for a recording |

The working memory (the receive block and a write piece; the replay's PCM ring and a decoded piece) is the DMR
vocoder's while no DMR voice runs (`hal_vocoder_t.lend`), as SSTV's. A channel that isn't FM releases it at the tune.

## 3. Flash

`hal_flash_map_t.recording_addr` / `recording_size`, in `tools/boards.py`'s map checks with the other areas. A board
builds it only with `CONFIG_PARROT`.

## 4. Replay

The radio core's audio send (`radio_sm.c`, shared with SSTV pictures): queued after the hang, it keys once the radio
idles on the channel (squelch closed, no PTT, no scan, no APRS send), with the channel's tone and power, as the radio's
own transmission (`tx_auto`). 200 ms of carrier first, so receivers' squelches open, then the recording through
`hal_audio_tap_t.fm_tx_inject`, then 60 ms for the FIFO. A channel busy for 10 s drops the replay (the recording is
kept: # sends it again). PTT or any user request cuts it short.

Each piece is decoded, pre-emphasized (y = x - 3/4 x[-1]: the receive path gives de-emphasized audio, the injected
path is flat) and scaled so the recording's pre-emphasized peak sits at the tap's nominal deviation
(`fm_tx_nominal_peak`), the gain kept within 0.25 to 8. The radio task keeps a 128 ms ring full, the timer interrupt
pulls it.

## 5. Screen

Tools > 12 Parrot (two digits: no key picks it): the channel, what it is doing (Off, Listening, Recording, Waiting,
Replaying with its percentage, Paused with why), the recording so far and the longest one, or the last one's length,
and the replays since the start.

| Key | Does |
|---|---|
| OK | On or off |
| # (menu) | Send the last recording again (while listening) |

It keeps running after the screen is left. The home screen's FM chips then start with **Parrot** in the warning color.
It is off after a restart.

## 6. Debug link

The core section shows `parrot.on parrot.state parrot.err parrot.rx parrot.rec_ms parrot.max_ms parrot.have
parrot.replays` (`state` and `err` as `parrot_state_t` and `parrot_err_t`).

## 7. Tests

`tests/host/parrotTest.c`, on simulated flash and a fake receive path: ADPCM round trips (a 1 kHz tone over 20 dB SNR,
full-scale steps, silence), a 3 s station recorded and sent back after the hang at the nominal level with its pitch,
a 300 ms burst not sent back, a dip under the hang kept as one recording, a busy channel dropping the replay and
keeping the recording, the replay asked for again, the channel's time-out capping a recording, our own transmission
dropping one, and pausing for another mode, APRS and SSTV. `uiFlowTestParrot` opens Tools > 12 Parrot and checks
OK and # (menu).

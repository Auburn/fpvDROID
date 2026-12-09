# The 8812BU's receive filter at 20 MS/s

What the wifi-sdr patch changes in `Receiver::worker()` (`c.la.dfir`), and what it measured on air.

## What was wrong

wifi-sdr runs the 8812BU's 20 MS/s stream on a 40 MHz channel: at 20 MHz width the chip's packet detection
freezes the capture (`RxSettings::wide`). The chip's digital receive filter (the RX DFIR) was meant to stay the
20 MHz one, "so nothing aliases into the band", and the Receiver left it as devourer set it (`dfir = 0`). Since
devourer #497 (2026-10-26) devourer sets that filter by the channel's width, so the 40 MHz one was in. The 20 MS/s
tap is every other sample of what the filter passes: everything 10 to 20 MHz from the centre folded into the
stream. The patch writes the BW20 set wherever the rate does not carry the channel's whole width.

## Measured on air

Pixel 8 Pro, 2026-12-08, one VTX on R8 (5917 MHz, PAL, no colour), strong on antenna A and about 30 dB weaker
on B, gain 15 dB by hand. Raw recordings of a watch (`--ef record`), the rate and the channel set between runs. The
second half with a test build that could switch the fix off, so fix, no fix and 40 MS/s were taken by turns.

**The radio tuned beside the VTX, at 20 MS/s** (how much of the VTX reaches the stream):

| VTX from the centre | without the fix | with the fix |
|---|---|---|
| 12.4 MHz | 1 to 3 dB down | 17 dB down (its carrier 25 dB) |
| 17.4 MHz | 3 to 6 dB down | not taken |
| 22.4 MHz | 25 to 31 dB down | not taken |

With the fix the filter is flat to about 9.5 MHz, 5 dB down at 10.4, 8.5 dB at 11.4 and 25 dB at 12.4, with
nothing seen from 13 MHz on (read off the VTX's own spectrum at the 12.4 MHz step: what still comes through there
is the part of its spectrum under 11.5 MHz).

**Noise on an empty channel** (5860 MHz, dB re 1 count² per MHz, where a watched signal sits: 3 MHz under the
centre to 7 MHz over it):

| | antenna A | antenna B |
|---|---|---|
| 20 MS/s without the fix | -0.2 | -2.9 |
| 20 MS/s with the fix | -1.7 | -4.5 |
| 40 MS/s | -1.8 | -4.5 |

Without the fix the total noise was the same at 20 and at 40 MS/s (to 0.15 dB), and 2.5 to 3 dB more per MHz
towards the edges of the 20 MS/s stream.

**The weak antenna, lines that found their hsync** (kp_replay on antenna B's recording, three rounds):

| | round 1 | round 2 | round 3 |
|---|---|---|---|
| 20 MS/s without the fix | 64 % | 58 % | 58 % |
| 20 MS/s with the fix | 78 % | 81 % | 83 % |
| 40 MS/s | 85 % | 90 % | 89 % |

**Antenna A's signal turned down** over the recording of the empty channel made the same way (the receiver's own
noise, as it is in that case), lines locked; the signal's strength is its power over the 40 MS/s noise in 10 MHz.
Mean of two rounds (12 and 2 dB: one round):

| signal over noise | 12 dB | 10 dB | 8 dB | 6 dB | 4 dB | 2 dB |
|---|---|---|---|---|---|---|
| 20 MS/s without the fix | 96 % | 88 % | 66 % | 37 % | 8 % | 6 % |
| 20 MS/s with the fix | 97 % | 96 % | 86 % | 73 % | 35 % | 6 % |
| 40 MS/s | 97 % | 96 % | 89 % | 71 % | 50 % | 26 % |

The fix moves the 20 MS/s curve by 2 dB. The picture's noise (a still picture's pixels over time) is the same
three ways on the strong signal as recorded (5.3, 5.5 and 5.3 levels rms: fix, no fix, 40 MS/s), and at 12 dB it is
13.4, 16.1 and 12.5.

## Not covered

- Colour: the VTX sent none. The filter now ends the stream's band about 9.5 MHz from the centre, where a signal's
  far sidebands used to fold back in; at 20 MS/s the centre is up to 2.5 MHz from the carrier (`Radio::offset_centre`).
- 40 MS/s (unchanged: the channel's own filter, as before), the 8812CU (devourer's filter is left, as before),
  other phones, other VTXs.
- Why 40 MS/s still does better at the weakest steps. The chip's DC point lies inside the signal at 20 MS/s
  (the blind spot), which the fix does not change.

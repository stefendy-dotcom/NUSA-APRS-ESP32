# Validation — REV1U (Decoder C only)

## What was and was not tested

| Item | Status |
|---|---|
| Decoder logic on the PC, using the real `AFSK.cpp` / `AFSK_RxC.h` of the sketch with a small host harness | tested |
| TNC Test CD (WA8LMF Ver. 2.0), tracks 1–4, three input levels, compared with Dire Wolf 1.8.1 | tested |
| Synthetic AFSK (SNR, baud-rate error, pre-emphasis tilt, level) | tested |
| 80 minutes of noise only (false frames) | tested, 0 frames |
| Syntax check of `AFSK.cpp` with host stubs (`-Wall -Wextra`) | clean |
| Web UI / `.ino` edits (brace balance, every element id used by the script exists, every `status.json` field read by the script is produced) | checked by script on the host |
| Compile of the whole sketch with Arduino CLI / ESP32 core | **not done in this work**; done by the GitHub Actions build |
| Execution on a real ESP32 (CPU load, RAM, stack, stability, Wi-Fi coexistence) | **not tested** |
| On-air reception | **not tested** |

The host harness feeds 38.4 kHz samples, scaled like ADC counts, into the same `processAdcRaw()` that the ESP32 task
calls, so the demodulator sees the same kind of numbers it would see from the ADC. It cannot show timing or memory
behaviour on the ESP32; for that, read `rxcload` (Web UI monitor card, `status.json`) on the board.

## Method

- Audio: the four tracks of the TNC Test CD, resampled to 38.4 kHz and scaled to peak levels of 600, 1200 and 2000
  ADC counts (RX squelch 55).
- Reference: Dire Wolf 1.8.1 `atest -h -P E+` with `-F 0` (no bit fixing) and `-F 1` (single-bit fix) on the same
  audio.
- A frame counts as "common" when the decoded bytes (without FCS) are identical to a Dire Wolf frame.
- "REV1T" is the complete REV1T receive path (Decoder A + B). "REV1U" is Decoder C alone, built from the files in this
  package. The decoded frame sets of the REV1U build are identical, frame for frame, to those of Decoder C inside the
  earlier A+B+C test build, on all 12 track/level combinations.

## TNC Test CD, frames decoded

| Track | Level | REV1T (A+B) | REV1U (C only) | Dire Wolf F0 | Dire Wolf F1 |
|---|---|---|---|---|---|
| 1 flat | 600 | 956 | 1004 | 1014 | 1031 |
| 1 flat | 1200 | 963 | 1005 | 1014 | 1031 |
| 1 flat | 2000 | 961 | 1006 | 1014 | 1031 |
| 2 de-emphasised | 600 | 621 | 947 | 1000 | 1016 |
| 2 de-emphasised | 1200 | 626 | 975 | 1000 | 1016 |
| 2 de-emphasised | 2000 | 628 | 988 | 1000 | 1016 |
| 3 Mic-E x100 | 600 / 1200 / 2000 | 100 | 100 | 100 | 100 |
| 4 mobile | 600 | 90 | 108 | 107 | 111 |
| 4 mobile | 1200 | 90 | 108 | 107 | 111 |
| 4 mobile | 2000 | 89 | 109 | 107 | 111 |

Compared with the A+B+C test build: Track 1 is the same within 1 frame; Track 4 is the same; on Track 2 the C-only
build decodes 28 fewer frames at level 600 (947 vs 975) and 8 fewer at level 1200 (975 vs 983), none fewer at level
2000. At low input level, Decoders A and B still found a few frames that Decoder C does not.

Gap to Dire Wolf at level 1200 (frames in the Dire Wolf list that REV1U does not output): Track 1 12 (F0) / 27 (F1),
Track 2 34 / 44, Track 4 1 / 3. REV1U is close to, but not equal to, Dire Wolf on the flat and de-emphasised tracks.

### Contribution of symbol repair (level 1200)

| Track | with repair | without repair |
|---|---|---|
| 1 | 1005 | 990 |
| 2 | 975 | 961 |
| 4 | 108 | 95 |

Repair accounts for 13–15 frames per track, a visible part of Track 4 (13 of 108). It can be switched off at compile
time (`rxcFixLevel` = 0 in `AFSK_RxC.h`).

### Frames that Dire Wolf did not output

Against the Dire Wolf `-F 1` list, REV1U outputs at level 1200: 1 frame on Track 1, 3 on Track 2, none on Tracks 3 and
4 (level 600: 1 / 0 / 0 / 0, level 2000: 1 / 2 / 0 / 0). They all have a valid FCS and the shape of a normal Mic-E APRS
packet. One of them appears on Track 1 at all three levels and on Track 2 at two levels, which points to a real
transmitted packet that Dire Wolf missed rather than a chance CRC match. With symbol repair switched off there are
fewer such frames, so some of them come from the repair.

Because a repaired frame passes the CRC by search, there is a small, non-zero chance of a wrong frame with a valid
CRC. The AX.25 shape check and the limit of two flipped symbols out of eight keep it low; it is not zero.

## Synthetic tests (300 identical packets)

| Condition | REV1T (A+B) | REV1U (C only) | Dire Wolf F0 / F1 |
|---|---|---|---|
| clean, speed ±3 %, tilt ±1 %, level 60–2000 counts | 300 | 300 | 300 / 300 |
| SNR 12 dB | 300 | 300 | 300 / 300 |
| SNR 10 dB | 299 | 300 | 300 / 300 |
| SNR 8 dB | 207 | 297 | 292 / 300 |
| SNR 6 dB | 2 | 155 | 120 / 238 |
| SNR 4 dB | 0 | 0 | 1 / 5 |

No false frames in any scenario. Noise-only input, 8 files of 10 minutes (80 minutes in total): 0 frames from REV1U
(17–60 CRC failures per file reached the repair stage and none passed); REV1T was checked on two of the files, also 0.

## Cost

- Host CPU time, same harness and audio (1549 s of TNC Test CD audio, three runs each, PC figures): REV1T (A+B)
  1.70 s on Track 1 and 1.68 s on Track 2; REV1U (C only) 2.27 s and 2.32 s; the A+B+C test build 3.82 s on both.
  So C only is about 1.35 times REV1T and about 0.6 times A+B+C. On noise-only input the cost per second of audio is
  higher (about 1.1–1.2 s per 600 s) because failed frames trigger the repair search, which is bounded per frame.
  PC figures are not transferable to the ESP32; Decoder A/B are integer code and Decoder C uses single-precision
  floats, which the ESP32 FPU handles, but only the on-device `rxcload` figure tells the truth.
- RAM: about 12 KB static for Decoder C minus the state of the removed decoders; a host build suggests about +2 KB
  versus REV1T. REV1T reported 77,184 bytes of global RAM (23 %) and 1,145,655 bytes of flash (87 %). Check the
  REV1U build report.
- Decoder C is not gated by the squelch, so it runs all the time; the load is nearly constant.

## Known limitations

- Decoder C was tuned on Tracks 1 and 2 of this CD; results on other audio may differ.
- The CD is off-air audio from one sound path; the ADC path of a real ESP32 with a UV-5R-type radio can behave
  differently (levels, DC offset, noise).
- Decoders A and B were the hardware-proven path (UV-5RH). Decoder C has not been on hardware yet, and the REV1U build
  has no switch back to them. If it behaves worse than REV1T on your station, flash REV1T.
- The RX decoder gain setting and the RF Remote Admin `RXGAIN` command no longer exist.
- Hardware and on-air validation is still open: use REV1U as a pre-release and compare received-frame counts with
  REV1T on your own station before relying on it.

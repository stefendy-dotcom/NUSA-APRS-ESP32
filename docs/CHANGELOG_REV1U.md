# Changelog — REV1T → REV1U (Decoder C only)

REV1U replaces the two receive decoders of REV1T (Decoder A and Decoder B) with one new decoder, **Decoder C**.
Transmit, iGate/digipeater logic, GPS tracker, OLED, RF Remote Admin (except the removed `RXGAIN` command) and all
other settings are as in REV1T.

## Added

- **Decoder C** (`AFSK_RxC.h`, included from `AFSK.cpp`) — the only receive decoder.
  - 700–3200 Hz band-pass FIR with 2:1 decimation to 19.2 kHz (16 samples per bit).
  - Quadrature correlators for 1200 Hz and 2200 Hz with per-tone peak/valley AGC.
  - Three slicers (decision offsets 0, +0.25, −0.25), each with its own DPLL, lock detector and HDLC framer.
  - Symbol repair: when a frame fails the FCS, up to two of the eight least reliable symbols are flipped and the CRC
    is re-checked. A repaired frame is accepted only if it also looks like a valid AX.25 UI frame (legal callsign
    characters, UI control byte, PID 0xF0). The search per failed frame is bounded (48,000 symbol steps).
  - Own busy tracking. The firmware BUSY/RX LED, CSMA and the audio level meter still come from the squelch gate in
    `AFSK.cpp`, as in REV1T.
- Web UI, monitor: card "Decoder C / frames" (OK / CRC fail), repaired frames, measured CPU load, longest call, and
  "Duplicates suppressed".
- `status.json`: `rxcok`, `rxcbad`, `rxcfix`, `rxcload` (percent of one core, measured on the device), `rxcmaxus`,
  `dualdup` (duplicates dropped by the 300 ms duplicate guard).
- On-device load meter: every 127th sample of Decoder C is timed with the CPU cycle counter.

## Removed

- Decoder A (MicroModem discriminator) and Decoder B (B-RAW / B-EQ125 / B-EQ130 tone-score banks), the shared REV1F
  AGC and their diagnostics.
- Setting **RX decoder gain** (NVS key `rxgain`) and the RF Remote Admin command **`RXGAIN`**: Decoder C has its own
  AGC. A stored `rxgain` value is simply ignored. The **RX squelch** setting is unchanged.
- The Decoder C ON/OFF switch that existed in the A+B+C test build. There is no run-time fallback any more; to go back
  to the REV1T receive path, flash REV1T.
- `status.json` fields `rxgain`, `lastdec`, `aok`, `abadu`, `aflags`, `acand`, `bok`, `bbadu`, `brawok` … `bcand`,
  `mark`, `space`, `conf`, `trans`, and the matching Web UI cards.

## Changed

- `AFSK.cpp`: one call `rxcFeed(centered)` per ADC sample; `process9600Sample()` now only handles capture, level
  meter and squelch/busy. `rxTask` stack 4096 → 6144 bytes. The file is about half the size of the REV1T one.
- `AFSK.h`: A/B getters and setters removed; `AFSK_getDuplicates()` and the `AFSK_getDecoderC*()` getters added.
- OLED: line "LAST:<decoder>" → "DECODER: C"; the gain figure on the audio line → peak level.
- Serial/log tag for received frames: `[DEC-C]`.
- Firmware version string: `REV1U DECODER C`.

## Cost

- Static RAM: about 12 KB for Decoder C (symbol log 7.4 KB) minus the state of the removed decoders. Net change on the
  ESP32 is not measured; a host build shows roughly +2 KB versus REV1T. The compile report of the CI build will give
  the real figure.
- CPU on a PC (same audio, same harness): Decoder C alone needs about 1.35 times the time of REV1T's A+B, and about
  0.6 times the time of A+B+C together. So REV1U is lighter than the A+B+C test build, **not lighter than REV1T**.
  Decoder C runs all the time (it is not gated by the squelch). The real figure on the ESP32 is shown live as
  `rxcload`.

## Unchanged

AX25.cpp/h, CRC-CCIT.cpp/h, FIFO.h, HDLC.h, TX path, tracker, iGate/digipeater logic, OLED, GPS and the other settings.

---

# Perubahan — REV1T → REV1U (hanya Decoder C)

REV1U mengganti dua decoder penerima REV1T (Decoder A dan B) dengan satu decoder baru, **Decoder C**. Pemancar,
iGate/digipeater, tracker GPS, OLED, RF Remote Admin (kecuali perintah `RXGAIN` yang dihapus) dan pengaturan lain sama
dengan REV1T.

- Ditambah: Decoder C (`AFSK_RxC.h`) — filter band-pass 700–3200 Hz + decimasi, korelator kuadratur 1200/2200 Hz dengan
  AGC per nada, tiga slicer dengan DPLL sendiri, perbaikan simbol (balik 1–2 simbol paling tidak yakin, cek CRC, plus
  pemeriksaan bentuk frame AX.25 UI). Kartu monitor baru di Web UI dengan beban CPU yang diukur di perangkat.
- Dihapus: Decoder A dan B, AGC REV1F, pengaturan "RX decoder gain" dan perintah RF admin `RXGAIN` (Decoder C punya
  AGC sendiri), saklar Decoder C ON/OFF versi uji, field `status.json` dan kartu Web UI milik A/B. Pengaturan RX
  squelch tetap ada. Untuk kembali ke jalur terima REV1T, flash REV1T.
- Berubah: `AFSK.cpp` jauh lebih ringkas; stack `rxTask` 4096 → 6144 byte; OLED menampilkan "DECODER: C".
- Biaya: kira-kira +12 KB RAM statis untuk Decoder C dikurangi memori A/B yang dihapus (belum diukur di ESP32).
  Di PC, Decoder C sendirian kira-kira 1,35× waktu A+B REV1T dan 0,6× waktu A+B+C — lebih ringan dari versi uji A+B+C,
  **belum tentu lebih ringan dari REV1T**. Beban nyata di ESP32 dibaca dari `rxcload`.

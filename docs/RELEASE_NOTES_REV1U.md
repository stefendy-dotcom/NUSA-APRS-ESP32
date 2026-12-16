## NUSA APRS ESP32 REV1U — Decoder C only (pre-release)

REV1T with its two receive decoders (A and B) replaced by one new decoder, **Decoder C**. The iGate/digipeater, the
GPS tracker, the transmit path and the other settings are unchanged. The RX decoder gain setting and the RF Remote
Admin `RXGAIN` command are gone (Decoder C has its own AGC). There is no switch back to the old decoders: to return
to the REV1T receive path, flash REV1T.

### What it does

On the WA8LMF TNC Test CD, run on a PC with the real firmware decoder code, REV1T decoded 956–963 frames on Track 1
and 621–628 on Track 2 (Dire Wolf 1.8.1: 1014 / 1000, or 1031 / 1016 with single-bit fixing). REV1U decoded 1004–1006
and 947–988. Track 3: 100 of 100 in both. Track 4: 89–90 → 108–109 (Dire Wolf 107 / 111). On synthetic packets at
8 dB SNR REV1T decoded 207 of 300 and REV1U 297. No false frames in 80 minutes of noise. Details, method and limits
are in `docs/DECODER_C_VALIDATION.md`.

### Status — please read

- Tested on a PC against the TNC Test CD, synthetic AFSK and noise. The whole sketch is compiled by the GitHub Actions
  build, not by the author.
- **Not yet tested on a real ESP32 or on air.** The CPU load of Decoder C on the ESP32 is unmeasured. On a PC it needs
  about 1.35 times the time of REV1T's A+B (and about 0.6 times A+B+C together), so it is not guaranteed to be lighter
  than REV1T. The Web UI monitor card "Decoder C / frames" and `status.json` (`rxcload`, `rxcmaxus`) show it live.
- Marked as pre-release for those reasons.

### Flashing (classic ESP32, 4 MB flash)

Download `NUSA_APRS_ESP32_REV1U_FLASH.zip`, check it against `REV1U_RELEASE_SHA256.txt`, and write the four files:

| Offset | File |
|---|---|
| 0x1000 | bootloader.bin |
| 0x8000 | partitions.bin |
| 0xE000 | boot_app0.bin |
| 0x10000 | firmware.bin |

Source: `experimental/NUSA_APRS_IGATE_DIGI_REV1U_DECODER_C`. Change log: `docs/CHANGELOG_REV1U.md`.

### Catatan (Bahasa Indonesia)

REV1U = REV1T dengan Decoder A dan B diganti satu decoder baru, Decoder C. Pengaturan "RX decoder gain" dan perintah
RF admin `RXGAIN` dihapus. Tidak ada saklar kembali ke decoder lama; untuk kembali, flash REV1T. Pada TNC Test CD
(diuji di PC) hasilnya mendekati Dire Wolf dan jauh di atas REV1T pada Track 2. **Belum diuji di ESP32 asli maupun
lewat udara**, dan di PC beban CPU Decoder C sekitar 1,35× A+B REV1T, jadi belum tentu lebih ringan dari REV1T.
Dirilis sebagai pre-release; beban CPU nyata terlihat di kartu monitor Web UI.

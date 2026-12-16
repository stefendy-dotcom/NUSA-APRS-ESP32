Host test of the receive decoder (PC only, not for the ESP32)
==============================================================
harness_c.cpp  includes the sketch's real AFSK.cpp, feeds 38.4 kHz raw16 audio (signed 16-bit little endian, scaled
               like ADC counts around 0) into processAdcRaw() and prints every decoded frame
               ("F <ms> <len> <decoder> <hex>") and a STATS line (good, badcrc, fixed, dup, clips, samples, cpu, frames).
               usage: <binary> <file.raw16> [squelch=55]
hostbuild.sh   g++ build of the harness. Needs STUBS (Arduino.h, pgmspace.h - included in stubs/) and ESP_STUBS: a directory
               with minimal stand-ins for the ESP-IDF headers AFSK.cpp includes (freertos, soc, esp_adc, driver). They are not
               included here; they only need empty declarations of the types AFSK.cpp uses.
runt.py        runs one build on a TNC Test CD track and compares with Dire Wolf reference hex lists (paths inside are the
               author's server layout; adapt them).
Results are host results only; the ESP32 itself was not measured.

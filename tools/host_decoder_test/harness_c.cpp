// Host harness: runs the REAL AFSK.cpp (unity build) of a sketch folder on raw ADC counts.
// Input : raw little-endian uint16 ADC counts at 38400 Hz.   usage: rx_c adc.raw16 [squelch=55]
// Output: "F <ms> <len> 5 <hex>" per frame (hex without FCS), then a "STATS ..." line.
#include "Arduino.h"
uint32_t g_ms = 0;
#include "AFSK.cpp"
#include <time.h>

int main(int argc, char **argv) {
    if (argc < 2) { fprintf(stderr, "usage: %s adc.raw16 [squelch]\n", argv[0]); return 2; }
    FILE *f = fopen(argv[1], "rb");
    if (!f) { perror("open"); return 2; }
    if (argc > 2) s_rxSquelch = (uint16_t)atoi(argv[2]);
    static Afsk modem;
    memset(&modem, 0, sizeof(modem));
    AFSK_modem = &modem;
    resetFrontEnd();
    rxcReset();
    uint8_t frame[AX25_MAX_FRAME_LEN];
    uint16_t buf[4096];
    uint64_t n = 0;
    size_t got;
    unsigned nf = 0;
    clock_t t0 = clock();
    while ((got = fread(buf, sizeof(uint16_t), 4096, f)) > 0) {
        for (size_t i = 0; i < got; ++i, ++n) {
            g_ms = (uint32_t)((n * 1000ULL) / SAMPLERATE);
            processAdcRaw(buf[i]);
            size_t len = 0;
            while (AFSK_readFrame(frame, &len, sizeof(frame))) {
                ++nf;
                printf("F %u %zu 5 ", g_ms, len);
                for (size_t k = 0; k < len; ++k) printf("%02x", frame[k]);
                printf("\n");
            }
        }
    }
    fclose(f);
    printf("STATS good=%u badcrc=%u fixed=%u dup=%u clips=%u samples=%llu cpu=%.2f frames=%u\n",
           AFSK_getDecoderCGood(), AFSK_getDecoderCBadCrc(), AFSK_getDecoderCFixed(), AFSK_getDuplicates(),
           (unsigned)s_adcClipSamples, (unsigned long long)n, (double)(clock() - t0) / CLOCKS_PER_SEC, nf);
    return 0;
}

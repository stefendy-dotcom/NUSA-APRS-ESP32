// ============================================================================
//  AFSK_RxC.h  --  NUSA APRS ESP32 REV1U "Decoder C" (Bell-202, 1200 baud)
//
//  Included by AFSK.cpp.  From REV1U on, Decoder C is the ONLY receive decoder: the REV1T
//  Decoder A (MicroModem) and Decoder B (B-RAW / B-EQ125 / B-EQ130) were removed.
//  Frames that pass the CRC go through enqueueFrame() (300 ms duplicate guard).
//
//  Signal path
//    38.4 kHz centred ADC sample (from processAdcRaw) -> band-pass FIR + 2:1
//    decimation (19.2 kHz, 16 samples/bit) -> quadrature correlators for 1200 and
//    2200 Hz -> per-tone AGC (peak/valley) -> normalised difference -> 3 slicers
//    (decision offsets 0, +0.25, -0.25), each with its own DPLL, lock detector and
//    HDLC decoder -> duplicate suppression between the slicers.
//    Symbol repair: when a frame ends with a bad FCS, the 1..2 least reliable
//    symbols are flipped and the FCS is checked again.  A repaired frame is
//    accepted only if the FCS is correct AND the address field / control / PID look
//    like an AX.25 UI frame.  Work per failed frame is bounded (rxcFixBudget).
//
//  Decoder C does NOT depend on the squelch: it keeps its own busy tracking only
//  to reset half-received frames after 180 ms of silence and to enable repair.
//  The squelch in the rest of the firmware still drives BUSY / CSMA / the RX LED.
//
//  The ideas (per-tone amplitude normalisation, DPLL with inertia and lock score,
//  several slicers, soft-decision bit repair) follow what is publicly described
//  for Dire Wolf by WB2OSZ; this code was written from scratch for this sketch.
//
//  Runs inside the FreeRTOS task "nusa_afsk_rx" (not an ISR), so float is OK.
//  All state is static (no stack use), about 12 KB of RAM (7.4 KB of it is the
//  symbol log used by the repair).
// ============================================================================
#pragma once
#include <float.h>

#ifdef NUSA_RXC_TUNABLE
#define RXCP(type, name, val) static type name = val;
#else
#define RXCP(type, name, val) static const type name = val;
#endif

RXCP(int,   rxcBpTaps,       48)       // FIR length at 38.4 kHz (<= RXC_NP_MAX)
RXCP(float, rxcBpLow,        700.0f)   // Hz
RXCP(float, rxcBpHigh,       3200.0f)  // Hz
RXCP(int,   rxcLw,           24)       // correlator window length in 19.2 kHz samples (<= RXC_LW_MAX)
RXCP(float, rxcWinAlpha,     0.5f)     // 0 = rectangular, 1 = Hann
RXCP(float, rxcAtk,          0.80f)    // AGC fast attack (per 19.2 kHz sample)
RXCP(float, rxcDec,          0.00020f) // AGC slow decay
RXCP(float, rxcInertiaLock,  0.74f)    // DPLL pull factor when locked
RXCP(float, rxcInertiaSearch,0.50f)    // DPLL pull factor when searching
RXCP(float, rxcGoodW,        0.12f)    // |phase error| (bit) counted as a good transition
RXCP(int,   rxcDcdOn,        30)       // lock when >= this many of the last 32 symbols scored good
RXCP(int,   rxcDcdOff,       6)        // unlock at or below this
RXCP(int,   rxcNumSlicers,   3)        // 1..RXC_NS_MAX
RXCP(float, rxcThr0,         0.0f)     // slicer decision offsets (normalised units)
RXCP(float, rxcThr1,         0.25f)
RXCP(float, rxcThr2,        -0.25f)
RXCP(float, rxcThr3,         0.45f)
RXCP(int,   rxcFixLevel,     2)        // symbol repair: 0 off, 1 = one symbol, 2 = up to two symbols
RXCP(int,   rxcFixK,         8)        // try flips among the K least reliable symbols (<= 16)
RXCP(int,   rxcFixBudget,    48000)    // max symbol-steps per failed frame (bounds rxTask stall, ~2 ms @240 MHz)

#define RXC_FS_IN     38400
#define RXC_DECIM     2
#define RXC_FS        (RXC_FS_IN / RXC_DECIM)     // 19200
#define RXC_SPB       (RXC_FS / 1200)             // 16 samples per bit
#define RXC_NP_MAX    96
#define RXC_LW_MAX    32
#define RXC_NS_MAX    4
#define RXC_BUSY_HOLD (RXC_FS * 80 / 1000)        // 80 ms in decimated samples
#define RXC_QUIET_RST (RXC_FS * 180 / 1000)       // 180 ms
#define RXC_DEDUP_N   8
#define RXC_DEDUP_WIN (RXC_FS * 60 / 1000)        // identical frames closer than 60 ms = same frame
#define RXC_FIXN      2                           // slicers (0..RXC_FIXN-1) that keep a symbol log for repair
#define RXC_SYM_MAX   3300                        // symbols per frame ((330+2)*8*6/5 plus margin)

// ----------------------------------------------------------------------------
//  State
// ----------------------------------------------------------------------------
struct RxcSlicer {
    uint8_t idx;
    float thr;
    float pll;            // [-0.5, 0.5): transitions are expected at 0, sampling at the wrap
    uint8_t prevHard;
    uint8_t prevSym;
    uint8_t goodHist, badHist;
    uint32_t score;
    bool dcd;
    uint8_t pend[8];
    uint8_t pendCount;
    bool receiving;
    uint8_t ones, curByte, bitPos;
    size_t frameLen;
    uint8_t frame[AX25_MAX_FRAME_LEN + 2];
};
static RxcSlicer s_rxcSl[RXC_NS_MAX];

// Hard symbols and their reliability since the last flag, so a frame whose FCS failed can be
// repaired by flipping the least reliable symbols (soft-decision repair).
struct RxcSymLog {
    uint8_t r[RXC_SYM_MAX];
    uint8_t h[(RXC_SYM_MAX + 7) / 8];
    uint16_t n;
    uint8_t h0;
    bool ovf;
};
static RxcSymLog s_rxcSym[RXC_FIXN];

static volatile uint32_t s_rxcGood = 0;      // frames from C that were queued (first finder)
static volatile uint32_t s_rxcBadCrc = 0;    // frames C closed with a bad FCS (slicer 0, channel busy)
static volatile uint32_t s_rxcFixed = 0;     // frames recovered by symbol repair

static bool s_rxcDspReady = false;
static float s_rxcBpTaps[RXC_NP_MAX];
static int s_rxcBpN = 48;
static float s_rxcBpBuf[2 * RXC_NP_MAX];
static int s_rxcBpPos = 0;
static uint8_t s_rxcDecPhase = 0;
static float s_rxcCosM[16], s_rxcSinM[16], s_rxcCosS[96], s_rxcSinS[96];
static uint8_t s_rxcKm = 0, s_rxcKs = 0;
static float s_rxcWin[RXC_LW_MAX];
static int s_rxcLw = 24;
static float s_rxcRIm[2 * RXC_LW_MAX], s_rxcRQm[2 * RXC_LW_MAX], s_rxcRIs[2 * RXC_LW_MAX], s_rxcRQs[2 * RXC_LW_MAX];
static int s_rxcRp = 0;
static float s_rxcMPeak = 0, s_rxcMValley = 0, s_rxcSPeak = 0, s_rxcSValley = 0;
static uint32_t s_rxcSamples = 0;            // decimated samples since start (19.2 kHz)
static uint32_t s_rxcLastBusySample = 0;
static bool s_rxcBusy = false;
static bool s_rxcWasQuiet = false;
static uint32_t s_rxcDedupHash[RXC_DEDUP_N];
static uint32_t s_rxcDedupTime[RXC_DEDUP_N];
static bool s_rxcDedupValid[RXC_DEDUP_N];
static uint8_t s_rxcDedupNext = 0;

// Windowed-sinc band-pass at 38.4 kHz, unity gain at 1700 Hz.
static void rxcDspInit() {
    s_rxcBpN = rxcBpTaps;
    if (s_rxcBpN > RXC_NP_MAX) s_rxcBpN = RXC_NP_MAX;
    if (s_rxcBpN < 8) s_rxcBpN = 8;
    const double fs = RXC_FS_IN;
    const double M = (s_rxcBpN - 1) / 2.0;
    const double fl = rxcBpLow;
    const double fh = rxcBpHigh;
    for (int n = 0; n < s_rxcBpN; ++n) {
        double t = n - M;
        double ideal;
        if (fabs(t) < 1e-9) ideal = 2.0 * (fh - fl) / fs;
        else ideal = (sin(2.0 * M_PI * fh * t / fs) - sin(2.0 * M_PI * fl * t / fs)) / (M_PI * t);
        double w = 0.42 - 0.5 * cos(2.0 * M_PI * n / (s_rxcBpN - 1)) + 0.08 * cos(4.0 * M_PI * n / (s_rxcBpN - 1)); // Blackman
        s_rxcBpTaps[n] = (float)(ideal * w);
    }
    {
        double re = 0, im = 0, om = 2.0 * M_PI * 1700.0 / fs;
        for (int n = 0; n < s_rxcBpN; ++n) { re += s_rxcBpTaps[n] * cos(om * n); im -= s_rxcBpTaps[n] * sin(om * n); }
        double g = sqrt(re * re + im * im);
        if (g < 1e-9) g = 1.0;
        for (int n = 0; n < s_rxcBpN; ++n) s_rxcBpTaps[n] = (float)(s_rxcBpTaps[n] / g);
    }
    for (int i = 0; i < 16; ++i) {
        s_rxcCosM[i] = (float)cos(2.0 * M_PI * i / 16.0);
        s_rxcSinM[i] = (float)sin(2.0 * M_PI * i / 16.0);
    }
    for (int i = 0; i < 96; ++i) {
        s_rxcCosS[i] = (float)cos(2.0 * M_PI * 11.0 * i / 96.0);
        s_rxcSinS[i] = (float)sin(2.0 * M_PI * 11.0 * i / 96.0);
    }
    s_rxcLw = rxcLw;
    if (s_rxcLw > RXC_LW_MAX) s_rxcLw = RXC_LW_MAX;
    if (s_rxcLw < 4) s_rxcLw = 4;
    double sum = 0;
    for (int i = 0; i < s_rxcLw; ++i) {
        double hann = 0.5 - 0.5 * cos(2.0 * M_PI * (i + 0.5) / s_rxcLw);
        double w = (1.0 - rxcWinAlpha) + rxcWinAlpha * hann;
        s_rxcWin[i] = (float)w;
        sum += w;
    }
    for (int i = 0; i < s_rxcLw; ++i) s_rxcWin[i] = (float)(s_rxcWin[i] / sum);
    s_rxcDspReady = true;
}

static void rxcResetHdlcSlicer(RxcSlicer &s) {
    s.pendCount = 0;
    s.receiving = false;
    s.ones = 0;
    s.curByte = 0;
    s.bitPos = 0;
    s.frameLen = 0;
}

static void rxcResetHdlcAll() {
    for (int k = 0; k < RXC_NS_MAX; ++k) rxcResetHdlcSlicer(s_rxcSl[k]);
}

// Full reset (start-up, after TX).  Called from the RX task or before it runs.
static void rxcReset() {
    if (!s_rxcDspReady) rxcDspInit();
    memset(s_rxcBpBuf, 0, sizeof(s_rxcBpBuf));
    s_rxcBpPos = 0;
    s_rxcDecPhase = 0;
    s_rxcKm = 0; s_rxcKs = 0;
    memset(s_rxcRIm, 0, sizeof(s_rxcRIm)); memset(s_rxcRQm, 0, sizeof(s_rxcRQm));
    memset(s_rxcRIs, 0, sizeof(s_rxcRIs)); memset(s_rxcRQs, 0, sizeof(s_rxcRQs));
    s_rxcRp = 0;
    s_rxcMPeak = s_rxcMValley = s_rxcSPeak = s_rxcSValley = 0;
    memset(s_rxcDedupValid, 0, sizeof(s_rxcDedupValid));
    s_rxcBusy = false;
    s_rxcWasQuiet = false;
    s_rxcLastBusySample = s_rxcSamples;
    const float thr[RXC_NS_MAX] = {rxcThr0, rxcThr1, rxcThr2, rxcThr3};
    for (int k = 0; k < RXC_NS_MAX; ++k) {
        memset(&s_rxcSl[k], 0, sizeof(RxcSlicer));
        s_rxcSl[k].idx = (uint8_t)k;
        s_rxcSl[k].thr = thr[k];
    }
    memset(s_rxcSym, 0, sizeof(s_rxcSym));
}

// ---- public control / counters (declared in AFSK.h) -------------------------
uint32_t AFSK_getDecoderCGood() { return s_rxcGood; }
uint32_t AFSK_getDecoderCBadCrc() { return s_rxcBadCrc; }
uint32_t AFSK_getDecoderCFixed() { return s_rxcFixed; }
// On-device load measurement: every 127th call of rxcFeed() is timed in CPU cycles (rolling average).
// load [%] = avgCycles * 38400 / CPU_Hz * 100.  Cost: two cycle-counter reads per 127 samples.
#ifndef NUSA_RXC_TIMING
#define NUSA_RXC_TIMING 1
#endif
static volatile uint32_t s_rxcTmAcc = 0, s_rxcTmN = 0, s_rxcTmMax = 0;
static uint8_t s_rxcTmCnt = 0;
uint32_t AFSK_getDecoderCAvgCycles() { uint32_t n = s_rxcTmN; return n ? (uint32_t)(s_rxcTmAcc / n) : 0; }
uint32_t AFSK_getDecoderCMaxCycles() { return s_rxcTmMax; }
static void rxcResetCounters() { s_rxcGood = 0; s_rxcBadCrc = 0; s_rxcFixed = 0; s_rxcTmAcc = 0; s_rxcTmN = 0; s_rxcTmMax = 0; }

// Basic APRS sanity check for a repaired frame (without FCS): valid address field, UI frame, PID F0.
static bool rxcSanityUi(const uint8_t *f, size_t len) {
    if (len < 17) return false;
    size_t i = 0;
    int naddr = 0;
    for (;;) {
        if (i + 7 > len) return false;
        for (int k = 0; k < 6; ++k) {
            uint8_t b = f[i + k];
            if (b & 1) return false;
            uint8_t c = (uint8_t)(b >> 1);
            bool ok = (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == ' ';
            if (!ok) return false;
        }
        if (f[i] == (uint8_t)(' ' << 1)) return false;
        bool last = (f[i + 6] & 1) != 0;
        i += 7;
        if (++naddr > 10) return false;
        if (last) break;
    }
    if (naddr < 2 || i + 2 > len) return false;
    return ((f[i] & 0xEF) == 0x03) && (f[i + 1] == 0xF0);
}

// Re-run NRZI + HDLC unstuffing over the logged symbols with up to two symbols inverted.
// On success s.frame holds the frame including FCS and the length is returned, otherwise 0.
static size_t rxcDecodeSymbols(RxcSlicer &s, const RxcSymLog &L, uint16_t n, int f0, int f1) {
    uint8_t prev = L.h0 & 1U;
    uint8_t ones = 0, cur = 0, bp = 0;
    size_t len = 0;
    uint16_t crc = CRC_CCIT_INIT_VAL;
    for (uint16_t i = 0; i < n; ++i) {
        uint8_t h = (uint8_t)((L.h[i >> 3] >> (i & 7)) & 1U);
        if ((int)i == f0 || (int)i == f1) h ^= 1U;
        uint8_t bit = (h == prev) ? 1U : 0U;
        prev = h;
        if (bit) {
            if (++ones >= 6) return 0;
        } else {
            if (ones == 5) { ones = 0; continue; }   // stuffed zero
            ones = 0;
        }
        if (bit) cur |= (uint8_t)(1U << bp);
        if (++bp == 8) {
            if (len >= sizeof(s.frame)) return 0;
            s.frame[len++] = cur;
            crc = update_crc_ccit(cur, crc);
            cur = 0; bp = 0;
        }
    }
    if (bp != 0 || len < AX25_MIN_FRAME_LEN || crc != AX25_CRC_CORRECT) return 0;
    return len;
}

static bool rxcRepairFrame(RxcSlicer &s) {
    if (rxcFixLevel <= 0 || s.idx >= RXC_FIXN) return false;
    RxcSymLog &L = s_rxcSym[s.idx];
    if (L.ovf || L.n < 8U + (AX25_MIN_FRAME_LEN + 0U) * 8U) return false;
    uint16_t n = (uint16_t)(L.n - 8U);          // drop the closing flag
    int K = rxcFixK; if (K > 16) K = 16; if (K < 2) K = 2;
    uint32_t work = 0;
    const uint32_t budget = (uint32_t)rxcFixBudget;
    uint16_t pos[16]; uint8_t rel[16]; int cnt = 0;
    for (uint16_t i = 0; i < n; ++i) {
        uint8_t r = L.r[i];
        if (cnt == K && r >= rel[cnt - 1]) continue;
        int j = (cnt < K) ? cnt++ : cnt - 1;
        while (j > 0 && rel[j - 1] > r) { rel[j] = rel[j - 1]; pos[j] = pos[j - 1]; --j; }
        rel[j] = r; pos[j] = i;
    }
    for (int a = 0; a < cnt; ++a) {
        if (work + n > budget) return false;
        work += n;
        size_t len = rxcDecodeSymbols(s, L, n, pos[a], -1);
        if (len && rxcSanityUi(s.frame, len - 2)) { s.frameLen = len; return true; }
    }
    if (rxcFixLevel < 2) return false;
    // pairs, cheapest total unreliability first
    uint8_t usedA[120], usedB[120]; uint16_t sum[120]; int np = 0;
    for (int a = 0; a < cnt; ++a) for (int b = a + 1; b < cnt && np < 120; ++b) { usedA[np] = (uint8_t)a; usedB[np] = (uint8_t)b; sum[np] = (uint16_t)(rel[a] + rel[b]); ++np; }
    for (int t = 0; t < np; ++t) {
        int m = t;
        for (int u = t + 1; u < np; ++u) if (sum[u] < sum[m]) m = u;
        if (m != t) {
            uint16_t ts = sum[t]; sum[t] = sum[m]; sum[m] = ts;
            uint8_t ta = usedA[t]; usedA[t] = usedA[m]; usedA[m] = ta;
            uint8_t tb = usedB[t]; usedB[t] = usedB[m]; usedB[m] = tb;
        }
        if (work + n > budget) return false;
        work += n;
        size_t len = rxcDecodeSymbols(s, L, n, pos[usedA[t]], pos[usedB[t]]);
        if (len && rxcSanityUi(s.frame, len - 2)) { s.frameLen = len; return true; }
    }
    return false;
}

static inline uint32_t rxcFnv1a(const uint8_t *p, size_t n) {
    uint32_t h = 2166136261UL;
    for (size_t i = 0; i < n; ++i) { h ^= p[i]; h *= 16777619UL; }
    return h;
}

// A valid frame from any slicer.  The same frame usually comes out of several slicers within a
// few samples of each other; only the first one is delivered to the shared frame queue.
static void rxcAcceptFrame(RxcSlicer &s) {
    if (s.frameLen < 2) return;
    uint32_t h = rxcFnv1a(s.frame, s.frameLen);
    for (int i = 0; i < RXC_DEDUP_N; ++i) {
        if (s_rxcDedupValid[i] && s_rxcDedupHash[i] == h && (uint32_t)(s_rxcSamples - s_rxcDedupTime[i]) < (uint32_t)RXC_DEDUP_WIN) return;
    }
    s_rxcDedupHash[s_rxcDedupNext] = h;
    s_rxcDedupTime[s_rxcDedupNext] = s_rxcSamples;
    s_rxcDedupValid[s_rxcDedupNext] = true;
    s_rxcDedupNext = (uint8_t)((s_rxcDedupNext + 1) % RXC_DEDUP_N);
    if (enqueueFrame(s.frame, s.frameLen - 2)) ++s_rxcGood;   // FCS removed; 300 ms duplicate guard
}

static void rxcFinishFrameOnFlag(RxcSlicer &s) {
    bool done = false;
    if (s.receiving && s.bitPos == 0 && s.frameLen >= AX25_MIN_FRAME_LEN) {
        uint16_t crc = CRC_CCIT_INIT_VAL;
        for (size_t i = 0; i < s.frameLen; ++i) crc = update_crc_ccit(s.frame[i], crc);
        if (crc == AX25_CRC_CORRECT) { rxcAcceptFrame(s); done = true; }
        else if (s.idx == 0 && s_rxcBusy) ++s_rxcBadCrc;
    }
    if (!done && s_rxcBusy && rxcRepairFrame(s)) {
        ++s_rxcFixed;
        rxcAcceptFrame(s);
    }
    if (s.idx < RXC_FIXN) {
        RxcSymLog &L = s_rxcSym[s.idx];
        L.n = 0; L.ovf = false; L.h0 = s.prevSym;
    }
    // A flag closes the previous frame and opens the next one.
    s.receiving = true;
    s.ones = 0;
    s.curByte = 0;
    s.bitPos = 0;
    s.frameLen = 0;
}

static void rxcEmitDataBit(RxcSlicer &s, uint8_t bit) {
    if (!s.receiving) return;
    if (bit) {
        if (++s.ones >= 6) {            // abort / malformed
            s.receiving = false;
            s.curByte = 0; s.bitPos = 0; s.frameLen = 0;
            return;
        }
    } else {
        if (s.ones == 5) { s.ones = 0; return; }   // stuffed zero
        s.ones = 0;
    }
    if (bit) s.curByte |= (uint8_t)(1U << s.bitPos);
    if (++s.bitPos == 8) {
        if (s.frameLen < sizeof(s.frame)) s.frame[s.frameLen++] = s.curByte;
        else { s.receiving = false; s.frameLen = 0; }
        s.curByte = 0;
        s.bitPos = 0;
    }
}

static void rxcFeedHdlcBit(RxcSlicer &s, uint8_t bit) {
    bit &= 1;
    if (s.pendCount < 8) {
        s.pend[s.pendCount++] = bit;
    } else {
        rxcEmitDataBit(s, s.pend[0]);
        memmove(&s.pend[0], &s.pend[1], 7);
        s.pend[7] = bit;
    }
    if (s.pendCount == 8) {
        static const uint8_t flagBits[8] = {0, 1, 1, 1, 1, 1, 1, 0};
        bool isFlag = true;
        for (int i = 0; i < 8; ++i) if (s.pend[i] != flagBits[i]) { isFlag = false; break; }
        if (isFlag) {
            rxcFinishFrameOnFlag(s);
            s.pendCount = 0;
        }
    }
}

// One symbol decision (called when the DPLL wraps).
static inline void rxcSlicerSymbol(RxcSlicer &s, uint8_t hard, uint8_t rel) {
    // NRZI: no change = 1, change = 0
    uint8_t bit = (hard == s.prevSym) ? 1U : 0U;
    s.prevSym = hard;
    if (s.idx < RXC_FIXN && rxcFixLevel > 0) {
        RxcSymLog &L = s_rxcSym[s.idx];
        if (L.n < RXC_SYM_MAX) {
            L.r[L.n] = rel;
            if (hard) L.h[L.n >> 3] |= (uint8_t)(1U << (L.n & 7)); else L.h[L.n >> 3] &= (uint8_t)~(1U << (L.n & 7));
            ++L.n;
        } else L.ovf = true;
    }
    rxcFeedHdlcBit(s, bit);

    // lock detector: 1 if, in the last 8 symbols, good transitions beat bad ones by 2
    uint8_t g = (uint8_t)__builtin_popcount(s.goodHist);
    uint8_t b = (uint8_t)__builtin_popcount(s.badHist);
    s.score = (s.score << 1) | ((g >= (uint8_t)(b + 2)) ? 1U : 0U);
    int n = __builtin_popcount(s.score);
    if (n >= rxcDcdOn) s.dcd = true;
    else if (n <= rxcDcdOff) s.dcd = false;
    s.goodHist <<= 1;
    s.badHist <<= 1;
}

static inline void rxcSlicerStep(RxcSlicer &s, float dmod) {
    float dd = dmod - s.thr;
    uint8_t hard = (dd > 0.0f) ? 1U : 0U;
    if (hard != s.prevHard) {
        float e = s.pll;
        if (fabsf(e) < rxcGoodW) s.goodHist |= 1U; else s.badHist |= 1U;
        s.pll = e * (s.dcd ? rxcInertiaLock : rxcInertiaSearch);
    }
    s.prevHard = hard;
    s.pll += 1.0f / RXC_SPB;
    if (s.pll >= 0.5f) {
        s.pll -= 1.0f;
        float a = fabsf(dd);
        rxcSlicerSymbol(s, hard, (uint8_t)(a >= 1.0f ? 255.0f : a * 255.0f));
    }
}

// One decimated sample (19.2 kHz), ADC counts around zero.
static void rxcProcessDecimated(float y) {
    ++s_rxcSamples;

    // own busy tracking (does NOT touch the firmware's BUSY indicator): after 180 ms of silence,
    // forget a half-received frame; repair is only tried while the channel carries signal
    {
        float ay = fabsf(y);
        uint16_t amp = (uint16_t)(ay > 4095.0f ? 4095.0f : ay);
        if (amp >= s_rxSquelch) {
            s_rxcLastBusySample = s_rxcSamples;
            s_rxcWasQuiet = false;
            s_rxcBusy = true;
        } else {
            uint32_t quiet = s_rxcSamples - s_rxcLastBusySample;
            if (quiet > (uint32_t)RXC_BUSY_HOLD) {
                s_rxcBusy = false;
                if (quiet > (uint32_t)RXC_QUIET_RST && !s_rxcWasQuiet) {
                    s_rxcWasQuiet = true;
                    rxcResetHdlcAll();      // AGC/PLL keep running
                }
            }
        }
    }

    // --- quadrature mixers -------------------------------------------------
    float im = y * s_rxcCosM[s_rxcKm], qm = y * s_rxcSinM[s_rxcKm];
    s_rxcKm = (uint8_t)((s_rxcKm + 1) & 15);
    float is = y * s_rxcCosS[s_rxcKs], qs = y * s_rxcSinS[s_rxcKs];
    if (++s_rxcKs >= 96) s_rxcKs = 0;

    int rp = s_rxcRp, lw = s_rxcLw;
    s_rxcRIm[rp] = s_rxcRIm[rp + lw] = im;
    s_rxcRQm[rp] = s_rxcRQm[rp + lw] = qm;
    s_rxcRIs[rp] = s_rxcRIs[rp + lw] = is;
    s_rxcRQs[rp] = s_rxcRQs[rp + lw] = qs;
    if (++rp >= lw) rp = 0;
    s_rxcRp = rp;

    const float *a = &s_rxcRIm[rp], *b = &s_rxcRQm[rp], *c = &s_rxcRIs[rp], *d = &s_rxcRQs[rp];
    float Im = 0, Qm = 0, Is = 0, Qs = 0;
    for (int i = 0; i < lw; ++i) {
        float w = s_rxcWin[i];
        Im += w * a[i]; Qm += w * b[i]; Is += w * c[i]; Qs += w * d[i];
    }
    float mAmp = sqrtf(Im * Im + Qm * Qm);
    float sAmp = sqrtf(Is * Is + Qs * Qs);

    // --- per-tone AGC: fast attack / slow decay on peak and valley ----------
    if (mAmp >= s_rxcMPeak) s_rxcMPeak += (mAmp - s_rxcMPeak) * rxcAtk; else s_rxcMPeak += (mAmp - s_rxcMPeak) * rxcDec;
    if (mAmp <= s_rxcMValley) s_rxcMValley += (mAmp - s_rxcMValley) * rxcAtk; else s_rxcMValley += (mAmp - s_rxcMValley) * rxcDec;
    if (sAmp >= s_rxcSPeak) s_rxcSPeak += (sAmp - s_rxcSPeak) * rxcAtk; else s_rxcSPeak += (sAmp - s_rxcSPeak) * rxcDec;
    if (sAmp <= s_rxcSValley) s_rxcSValley += (sAmp - s_rxcSValley) * rxcAtk; else s_rxcSValley += (sAmp - s_rxcSValley) * rxcDec;

    float mr = s_rxcMPeak - s_rxcMValley, sr = s_rxcSPeak - s_rxcSValley;
    float mN = (mr > 1e-3f) ? (mAmp - s_rxcMValley) / mr : 0.5f;
    float sN = (sr > 1e-3f) ? (sAmp - s_rxcSValley) / sr : 0.5f;
    float dmod = mN - sN;      // > 0 : mark (1200 Hz), < 0 : space (2200 Hz)

    int ns = rxcNumSlicers;
    if (ns > RXC_NS_MAX) ns = RXC_NS_MAX;
    if (ns < 1) ns = 1;
    for (int k = 0; k < ns; ++k) rxcSlicerStep(s_rxcSl[k], dmod);
}

// Feed one DC-removed 38.4 kHz ADC sample (counts around zero).  Called from processAdcRaw().
static inline void rxcFeedBody(int16_t centered) {
    if (s_tx) return;
    if (!s_rxcDspReady) rxcReset();

    // band-pass pre-filter, polyphase 2:1 decimation (double-buffered delay line)
    int n = s_rxcBpN;
    int pos = s_rxcBpPos;
    s_rxcBpBuf[pos] = (float)centered;
    s_rxcBpBuf[pos + n] = (float)centered;
    if (++pos >= n) pos = 0;
    s_rxcBpPos = pos;
    if (++s_rxcDecPhase < RXC_DECIM) return;
    s_rxcDecPhase = 0;

    const float *w = &s_rxcBpBuf[pos];   // oldest ... newest
    float acc = 0;
    for (int i = 0; i < n; ++i) acc += s_rxcBpTaps[i] * w[i];
    rxcProcessDecimated(acc);
}

#if NUSA_RXC_TIMING
static inline void rxcFeed(int16_t centered) {
    if (s_tx) { rxcFeedBody(centered); return; }
    if (++s_rxcTmCnt < 127) { rxcFeedBody(centered); return; }
    s_rxcTmCnt = 0;
    uint32_t t0 = ESP.getCycleCount();
    rxcFeedBody(centered);
    uint32_t d = ESP.getCycleCount() - t0;
    if (s_rxcTmN >= 4096) { s_rxcTmAcc >>= 1; s_rxcTmN >>= 1; }   // rolling window
    s_rxcTmAcc += d; ++s_rxcTmN;
    if (d > s_rxcTmMax) s_rxcTmMax = d;
}
#else
static inline void rxcFeed(int16_t centered) { rxcFeedBody(centered); }
#endif

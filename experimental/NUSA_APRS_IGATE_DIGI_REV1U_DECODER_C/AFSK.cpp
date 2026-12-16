#include "AFSK.h"
#include "AX25.h"
#include "CRC-CCIT.h"

#include <math.h>
#include <string.h>
#include <esp_arduino_version.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "soc/soc_caps.h"

#if !defined(CONFIG_IDF_TARGET_ESP32)
#error "NUSA APRS REV1A modem requires classic ESP32 (WROOM/WROVER/DevKit), not C3/S3/S2."
#endif

#if ESP_ARDUINO_VERSION_MAJOR >= 3
#include "esp_adc/adc_continuous.h"
#include "driver/dac_continuous.h"
#else
#include "driver/i2s.h"
#include "driver/adc.h"
#endif

bool input_HPF = true;
bool hw_afsk_dac_isr = false;
Afsk *AFSK_modem = nullptr;

static uint8_t s_txLevel = 65;
static uint16_t s_rxSquelch = 55;
static volatile uint32_t s_adcClipSamples = 0;
static int s_pttPin = PTT_PIN_DEFAULT;
static bool s_pttActiveHigh = true;
static int s_rxLedPin = RX_LED_PIN_DEFAULT;
static int s_txLedPin = TX_LED_PIN_DEFAULT;
static volatile bool s_tx = false;
static volatile bool s_channelBusy = false;
static volatile uint16_t s_audioLevel = 0;
static volatile uint16_t s_audioPeak = 0;
static uint16_t s_audioPeakWork = 0;
static uint16_t s_audioDiagCount = 0;
static volatile uint16_t s_adcRawMin = 4095;
static volatile uint16_t s_adcRawMax = 0;
static uint16_t s_adcRawMinWork = 4095;
static uint16_t s_adcRawMaxWork = 0;
static uint32_t s_adcDiagCount = 0;

// REV1U: Decoder C (AFSK_RxC.h) is the only receive decoder.  Decoders A (MicroModem) and B (tone-score banks)
// of REV1T were removed.  Frames that pass the CRC go through enqueueFrame().
static volatile uint32_t s_dualDuplicates = 0;   // identical frames suppressed within 300 ms (Decoder C's slicers find the same frame)

static TaskHandle_t s_rxTask = nullptr;
static volatile bool s_pauseRx = false;
static volatile bool s_rxInRead = false;

struct RxFrameSlot {
    uint16_t len;
    uint8_t data[AX25_MAX_FRAME_LEN];
};
static RxFrameSlot s_frameQ[4];
static volatile uint8_t s_qHead = 0;
static volatile uint8_t s_qTail = 0;
static portMUX_TYPE s_qMux = portMUX_INITIALIZER_UNLOCKED;

// Short modem-level duplicate guard. It prevents the three slicers of Decoder C
// from emitting the same RF frame more than once.
static uint8_t s_lastQueuedFrame[AX25_MAX_FRAME_LEN];
static uint16_t s_lastQueuedLen = 0;
static uint32_t s_lastQueuedMs = 0;

// Front-end state after 4:1 decimation (38.4 kHz -> 9.6 kHz): busy/squelch, level meter and RX WAV capture.
static int32_t s_dc = 2048;
static int32_t s_decimSum = 0;
static uint8_t s_decimCount = 0;
static uint32_t s_lastBusyMs = 0;

#if ESP_ARDUINO_VERSION_MAJOR >= 3
static adc_continuous_handle_t s_adcHandle = nullptr;
#else
static bool s_i2sRxInstalled = false;
#endif

// ---------------------------------------------------------------------------
// REV1L on-device RX capture. The goal is to capture the exact audio that the
// decoder receives from the Tait flat/discriminator output, including 250 ms
// BEFORE the BUSY trigger. This removes guesswork when a particular HT (UV-5RH)
// is not decoded even though other stations are.
// ---------------------------------------------------------------------------
static const size_t RXCAP_PRE_SAMPLES = 2400U;   // 0.25 s @ 9600 Hz
static const size_t RXCAP_TOTAL_SAMPLES = 24000U; // 2.50 s @ 9600 Hz
static int16_t s_rxCapPre[RXCAP_PRE_SAMPLES];
static size_t s_rxCapPreWrite = 0;
static bool s_rxCapPreFull = false;
static int16_t *s_rxCapBuf = nullptr;
static volatile size_t s_rxCapCount = 0;
static volatile bool s_rxCapArmed = false;
static volatile bool s_rxCapActive = false;
static volatile bool s_rxCapReady = false;

static inline int16_t rxCapScale(int16_t x) {
    int32_t v = (int32_t)x * 64L;
    if (v > 32767L) v = 32767L;
    if (v < -32768L) v = -32768L;
    return (int16_t)v;
}

static void rxCapFeed(int16_t x, bool trigger) {
    // Always keep a short pre-trigger history, even when the decoder is idle.
    s_rxCapPre[s_rxCapPreWrite] = rxCapScale(x);
    s_rxCapPreWrite = (s_rxCapPreWrite + 1U) % RXCAP_PRE_SAMPLES;
    if (s_rxCapPreWrite == 0U) s_rxCapPreFull = true;

    if (s_rxCapArmed && !s_rxCapActive && trigger && s_rxCapBuf) {
        size_t preCount = s_rxCapPreFull ? RXCAP_PRE_SAMPLES : s_rxCapPreWrite;
        size_t start = s_rxCapPreFull ? s_rxCapPreWrite : 0U;
        for (size_t i = 0; i < preCount && i < RXCAP_TOTAL_SAMPLES; ++i) {
            size_t src = (start + i) % RXCAP_PRE_SAMPLES;
            s_rxCapBuf[i] = s_rxCapPre[src];
        }
        s_rxCapCount = preCount;
        s_rxCapActive = true;
        s_rxCapArmed = false;
        s_rxCapReady = false;
    } else if (s_rxCapActive && s_rxCapBuf) {
        size_t n = s_rxCapCount;
        if (n < RXCAP_TOTAL_SAMPLES) {
            s_rxCapBuf[n] = rxCapScale(x);
            s_rxCapCount = n + 1U;
        }
        if (s_rxCapCount >= RXCAP_TOTAL_SAMPLES) {
            s_rxCapActive = false;
            s_rxCapReady = true;
        }
    }
}

static inline void setLed(int pin, bool on) {
    if (pin >= 0) digitalWrite(pin, on ? HIGH : LOW);
}

static inline void setRxBusy(bool busy) {
    if (s_channelBusy != busy) {
        s_channelBusy = busy;
        setLed(s_rxLedPin, busy);
    }
}

static void resetFrontEnd() {
    s_decimSum = 0;
    s_decimCount = 0;
}

static bool enqueueFrame(const uint8_t *data, size_t len) {
    if (!data || len == 0 || len > AX25_MAX_FRAME_LEN) return false;
    const uint32_t now = millis();
    if (s_lastQueuedLen == len &&
        (uint32_t)(now - s_lastQueuedMs) <= 300U &&
        memcmp(s_lastQueuedFrame, data, len) == 0) {
        ++s_dualDuplicates;
        return false;
    }

    bool queued = false;
    portENTER_CRITICAL(&s_qMux);
    uint8_t next = (uint8_t)((s_qTail + 1) % 4);
    if (next != s_qHead) {
        s_frameQ[s_qTail].len = (uint16_t)len;
        memcpy(s_frameQ[s_qTail].data, data, len);
        s_qTail = next;
        queued = true;
    }
    portEXIT_CRITICAL(&s_qMux);

    if (queued) {
        memcpy(s_lastQueuedFrame, data, len);
        s_lastQueuedLen = (uint16_t)len;
        s_lastQueuedMs = now;
    }
    return queued;
}

bool AFSK_readFrame(uint8_t *out, size_t *len, size_t maxLen) {
    if (!out || !len) return false;
    bool ok = false;
    portENTER_CRITICAL(&s_qMux);
    if (s_qHead != s_qTail) {
        size_t n = s_frameQ[s_qHead].len;
        if (n <= maxLen) {
            memcpy(out, s_frameQ[s_qHead].data, n);
            *len = n;
            ok = true;
        }
        s_qHead = (uint8_t)((s_qHead + 1) % 4);
    }
    portEXIT_CRITICAL(&s_qMux);
    return ok;
}

static void process9600Sample(int16_t x) {
    const uint32_t now = millis();
    uint16_t amp = (uint16_t)abs((int)x);
    rxCapFeed(x, (amp >= s_rxSquelch && !s_tx));
    s_audioLevel = (uint16_t)((s_audioLevel * 7U + amp) / 8U);
    if (amp > s_audioPeakWork) s_audioPeakWork = amp;
    if (++s_audioDiagCount >= 9600U) {
        s_audioPeak = s_audioPeakWork;
        s_audioPeakWork = 0;
        s_audioDiagCount = 0;
    }

    if (amp >= s_rxSquelch && !s_tx) {
        s_lastBusyMs = now;
        setRxBusy(true);
    } else if ((uint32_t)(now - s_lastBusyMs) > 80U) {
        setRxBusy(false);
    }
}

// REV1U Decoder C, the receive decoder.  Needs enqueueFrame(), s_tx and s_rxSquelch from above.
#include "AFSK_RxC.h"

static void processAdcRaw(uint16_t raw) {
    if (raw <= 24U || raw >= 4071U) ++s_adcClipSamples;
    if (raw < s_adcRawMinWork) s_adcRawMinWork = raw;
    if (raw > s_adcRawMaxWork) s_adcRawMaxWork = raw;
    if (++s_adcDiagCount >= 38400UL) {
        s_adcRawMin = s_adcRawMinWork;
        s_adcRawMax = s_adcRawMaxWork;
        s_adcRawMinWork = 4095;
        s_adcRawMaxWork = 0;
        s_adcDiagCount = 0;
    }
    // Slow DC tracker: removes the 1.65 V bias while preserving 1200/2200 Hz.
    s_dc += ((int32_t)raw - s_dc) >> 6;
    int16_t centered = (int16_t)((int32_t)raw - s_dc);
    rxcFeed(centered);   // Decoder C: own filter chain at 38.4 kHz
    s_decimSum += centered;
    if (++s_decimCount >= 4) {
        int16_t v = (int16_t)(s_decimSum / 4);
        s_decimCount = 0;
        s_decimSum = 0;
        process9600Sample(v);
    }
}

#if ESP_ARDUINO_VERSION_MAJOR >= 3
static bool startAdcDriver() {
    if (s_adcHandle) return true;

    adc_continuous_handle_cfg_t hc{};
    hc.max_store_buf_size = 2048;
    hc.conv_frame_size = 256;
    if (adc_continuous_new_handle(&hc, &s_adcHandle) != ESP_OK) {
        s_adcHandle = nullptr;
        return false;
    }

    adc_digi_pattern_config_t pattern{};
    pattern.atten = ADC_ATTEN_DB_12;
    pattern.channel = ADC_CHANNEL_0; // GPIO36 on classic ESP32
    pattern.unit = ADC_UNIT_1;
    pattern.bit_width = SOC_ADC_DIGI_MAX_BITWIDTH;

    adc_continuous_config_t cfg{};
    cfg.sample_freq_hz = SAMPLERATE;
    cfg.conv_mode = ADC_CONV_SINGLE_UNIT_1;
    cfg.format = ADC_DIGI_OUTPUT_FORMAT_TYPE1;
    cfg.pattern_num = 1;
    cfg.adc_pattern = &pattern;

    if (adc_continuous_config(s_adcHandle, &cfg) != ESP_OK ||
        adc_continuous_start(s_adcHandle) != ESP_OK) {
        adc_continuous_deinit(s_adcHandle);
        s_adcHandle = nullptr;
        return false;
    }
    return true;
}

static void stopAdcDriver() {
    s_pauseRx = true;
    uint32_t start = millis();
    while (s_rxInRead && (uint32_t)(millis() - start) < 100U) delay(1);
    if (s_adcHandle) {
        adc_continuous_stop(s_adcHandle);
        adc_continuous_deinit(s_adcHandle);
        s_adcHandle = nullptr;
    }
}

static void rxTask(void *) {
    uint8_t buf[512];
    for (;;) {
        s_rxInRead = true;
        if (s_pauseRx || !s_adcHandle || s_tx) {
            s_rxInRead = false;
            vTaskDelay(pdMS_TO_TICKS(2));
            continue;
        }
        adc_continuous_handle_t localHandle = s_adcHandle;
        uint32_t got = 0;
        esp_err_t err = adc_continuous_read(localHandle, buf, sizeof(buf), &got, 20);
        s_rxInRead = false;
        if (err == ESP_OK && got) {
            for (uint32_t i = 0; i + SOC_ADC_DIGI_RESULT_BYTES <= got; i += SOC_ADC_DIGI_RESULT_BYTES) {
                adc_digi_output_data_t *p = (adc_digi_output_data_t *)&buf[i];
                uint16_t raw = p->type1.data;
                processAdcRaw(raw);
            }
        } else if (err != ESP_ERR_TIMEOUT) {
            vTaskDelay(pdMS_TO_TICKS(2));
        }
    }
}

struct DacWriter {
    dac_continuous_handle_t handle = nullptr;
    uint8_t buf[512];
    size_t used = 0;
    uint16_t phase = 0;
    uint16_t phaseInc = MARK_INC;

    bool begin() {
        dac_continuous_config_t cfg{};
        cfg.chan_mask = DAC_CHANNEL_MASK_CH1; // GPIO26 on classic ESP32
        cfg.desc_num = 6;
        cfg.buf_size = 1024;
        cfg.freq_hz = CONFIG_AFSK_DAC_SAMPLERATE;
        cfg.offset = 0;
        cfg.clk_src = DAC_DIGI_CLK_SRC_DEFAULT;
        cfg.chan_mode = DAC_CHANNEL_MODE_SIMUL;
        if (dac_continuous_new_channels(&cfg, &handle) != ESP_OK) return false;
        if (dac_continuous_enable(handle) != ESP_OK) {
            dac_continuous_del_channels(handle);
            handle = nullptr;
            return false;
        }
        return true;
    }

    bool flush() {
        if (!handle || used == 0) return true;
        size_t loaded = 0;
        esp_err_t e = dac_continuous_write(handle, buf, used, &loaded, -1);
        used = 0;
        return e == ESP_OK;
    }

    bool sample(uint8_t v) {
        buf[used++] = v;
        return used < sizeof(buf) ? true : flush();
    }

    bool writeNrziBit(uint8_t nrziDataBit) {
        if (!nrziDataBit) phaseInc = SWITCH_TONE(phaseInc);
        for (uint8_t i = 0; i < SAMPLESPERBIT; ++i) {
            uint8_t raw = sinSample(phase);
            int16_t centered = (int16_t)raw - 128;
            uint8_t out = (uint8_t)constrain(128 + (centered * s_txLevel) / 100, 0, 255);
            if (!sample(out)) return false;
            phase = (uint16_t)((phase + phaseInc) % SIN_LEN);
        }
        return true;
    }

    bool byteNoStuff(uint8_t b) {
        for (uint8_t i = 0; i < 8; ++i) if (!writeNrziBit((b >> i) & 1U)) return false;
        return true;
    }

    bool frameBytes(const uint8_t *data, size_t len) {
        uint8_t ones = 0;
        for (size_t n = 0; n < len; ++n) {
            uint8_t b = data[n];
            for (uint8_t i = 0; i < 8; ++i) {
                uint8_t db = (b >> i) & 1U;
                if (!writeNrziBit(db)) return false;
                if (db) {
                    if (++ones == 5) {
                        if (!writeNrziBit(0)) return false;
                        ones = 0;
                    }
                } else {
                    ones = 0;
                }
            }
        }
        return true;
    }

    void end() {
        flush();
        if (handle) {
            dac_continuous_disable(handle);
            dac_continuous_del_channels(handle);
            handle = nullptr;
        }
    }
};

#else // Arduino-ESP32 2.x fallback using the legacy I2S ADC/DAC driver

static bool startAdcDriver() {
    if (s_i2sRxInstalled) return true;
    i2s_config_t cfg{};
    cfg.mode = (i2s_mode_t)(I2S_MODE_MASTER | I2S_MODE_RX | I2S_MODE_ADC_BUILT_IN);
    cfg.sample_rate = SAMPLERATE;
    cfg.bits_per_sample = I2S_BITS_PER_SAMPLE_16BIT;
    cfg.channel_format = I2S_CHANNEL_FMT_ONLY_LEFT;
    cfg.communication_format = I2S_COMM_FORMAT_I2S_MSB;
    cfg.intr_alloc_flags = ESP_INTR_FLAG_LEVEL1;
    cfg.dma_buf_count = 6;
    cfg.dma_buf_len = 256;
    cfg.use_apll = false;
    if (i2s_driver_install(I2S_NUM_0, &cfg, 0, nullptr) != ESP_OK) return false;
    adc1_config_width(ADC_WIDTH_BIT_12);
    adc1_config_channel_atten(ADC1_CHANNEL_0, ADC_ATTEN_DB_11);
    if (i2s_set_adc_mode(ADC_UNIT_1, ADC1_CHANNEL_0) != ESP_OK || i2s_adc_enable(I2S_NUM_0) != ESP_OK) {
        i2s_driver_uninstall(I2S_NUM_0);
        return false;
    }
    s_i2sRxInstalled = true;
    return true;
}

static void stopAdcDriver() {
    s_pauseRx = true;
    uint32_t start = millis();
    while (s_rxInRead && (uint32_t)(millis() - start) < 100U) delay(1);
    if (s_i2sRxInstalled) {
        i2s_adc_disable(I2S_NUM_0);
        i2s_driver_uninstall(I2S_NUM_0);
        s_i2sRxInstalled = false;
    }
}

static void rxTask(void *) {
    uint16_t buf[256];
    for (;;) {
        s_rxInRead = true;
        if (s_pauseRx || !s_i2sRxInstalled || s_tx) {
            s_rxInRead = false;
            vTaskDelay(pdMS_TO_TICKS(2));
            continue;
        }
        size_t got = 0;
        esp_err_t err = i2s_read(I2S_NUM_0, buf, sizeof(buf), &got, pdMS_TO_TICKS(20));
        s_rxInRead = false;
        if (err == ESP_OK && got) {
            size_t samples = got / sizeof(uint16_t);
            for (size_t i = 0; i < samples; ++i) processAdcRaw(buf[i] & 0x0FFF);
        }
    }
}

struct DacWriter {
    uint8_t buf8[512];
    uint16_t buf16[512];
    size_t used = 0;
    uint16_t phase = 0;
    uint16_t phaseInc = MARK_INC;
    bool installed = false;

    bool begin() {
        i2s_config_t cfg{};
        cfg.mode = (i2s_mode_t)(I2S_MODE_MASTER | I2S_MODE_TX | I2S_MODE_DAC_BUILT_IN);
        cfg.sample_rate = CONFIG_AFSK_DAC_SAMPLERATE;
        cfg.bits_per_sample = I2S_BITS_PER_SAMPLE_16BIT;
        cfg.channel_format = I2S_CHANNEL_FMT_ONLY_LEFT;
        cfg.communication_format = I2S_COMM_FORMAT_I2S_MSB;
        cfg.intr_alloc_flags = ESP_INTR_FLAG_LEVEL1;
        cfg.dma_buf_count = 6;
        cfg.dma_buf_len = 256;
        cfg.use_apll = false;
        cfg.tx_desc_auto_clear = true;
        if (i2s_driver_install(I2S_NUM_0, &cfg, 0, nullptr) != ESP_OK) return false;
        i2s_set_pin(I2S_NUM_0, nullptr);
        i2s_set_dac_mode(I2S_DAC_CHANNEL_LEFT_EN); // DAC2 / GPIO26
        installed = true;
        return true;
    }
    bool flush() {
        if (!installed || used == 0) return true;
        for (size_t i = 0; i < used; ++i) buf16[i] = ((uint16_t)buf8[i]) << 8;
        size_t written = 0;
        esp_err_t e = i2s_write(I2S_NUM_0, buf16, used * sizeof(uint16_t), &written, portMAX_DELAY);
        used = 0;
        return e == ESP_OK;
    }
    bool sample(uint8_t v) {
        buf8[used++] = v;
        return used < 512 ? true : flush();
    }
    bool writeNrziBit(uint8_t nrziDataBit) {
        if (!nrziDataBit) phaseInc = SWITCH_TONE(phaseInc);
        for (uint8_t i = 0; i < SAMPLESPERBIT; ++i) {
            uint8_t raw = sinSample(phase);
            int16_t centered = (int16_t)raw - 128;
            uint8_t out = (uint8_t)constrain(128 + (centered * s_txLevel) / 100, 0, 255);
            if (!sample(out)) return false;
            phase = (uint16_t)((phase + phaseInc) % SIN_LEN);
        }
        return true;
    }
    bool byteNoStuff(uint8_t b) {
        for (uint8_t i = 0; i < 8; ++i) if (!writeNrziBit((b >> i) & 1U)) return false;
        return true;
    }
    bool frameBytes(const uint8_t *data, size_t len) {
        uint8_t ones = 0;
        for (size_t n = 0; n < len; ++n) {
            uint8_t b = data[n];
            for (uint8_t i = 0; i < 8; ++i) {
                uint8_t db = (b >> i) & 1U;
                if (!writeNrziBit(db)) return false;
                if (db) {
                    if (++ones == 5) {
                        if (!writeNrziBit(0)) return false;
                        ones = 0;
                    }
                } else ones = 0;
            }
        }
        return true;
    }
    void end() {
        flush();
        if (installed) {
            delay(20);
            i2s_set_dac_mode(I2S_DAC_CHANNEL_DISABLE);
            i2s_driver_uninstall(I2S_NUM_0);
            installed = false;
        }
    }
};
#endif

void AFSK_init(Afsk *afsk) {
    AFSK_modem = afsk;
    if (!AFSK_modem) return;
    memset(AFSK_modem, 0, sizeof(*AFSK_modem));
    AFSK_modem->preambleLength = CONFIG_AFSK_PREAMBLE_LEN;
    AFSK_modem->tailLength = CONFIG_AFSK_TRAILER_LEN;
    fifo_init(&AFSK_modem->txFifo, AFSK_modem->txBuf, CONFIG_AFSK_TX_BUFLEN);
    fifo_init(&AFSK_modem->rxFifo, AFSK_modem->rxBuf, CONFIG_AFSK_RX_BUFLEN);

    pinMode(s_pttPin, OUTPUT);
    digitalWrite(s_pttPin, s_pttActiveHigh ? LOW : HIGH);
    if (s_rxLedPin >= 0) { pinMode(s_rxLedPin, OUTPUT); setLed(s_rxLedPin, false); }
    if (s_txLedPin >= 0) { pinMode(s_txLedPin, OUTPUT); setLed(s_txLedPin, false); }

    resetFrontEnd();
    rxcReset();
    s_pauseRx = false;
    if (!startAdcDriver()) AFSK_modem->status = -1;
    if (!s_rxTask) xTaskCreatePinnedToCore(rxTask, "nusa_afsk_rx", 6144, nullptr, 3, &s_rxTask, 0);
}

void AFSK_transmit(char *buffer, size_t size) {
    if (!buffer || size == 0 || size > AX25_MAX_FRAME_LEN || s_tx) return;
    s_tx = true;
    if (AFSK_modem) AFSK_modem->sending = true;
    setRxBusy(false);
    setLed(s_txLedPin, true);

    stopAdcDriver();
    resetFrontEnd();
    rxcReset();

    DacWriter w;
    if (!w.begin()) {
        if (AFSK_modem) AFSK_modem->status = -2;
        goto tx_done;
    }

    digitalWrite(s_pttPin, s_pttActiveHigh ? HIGH : LOW);
    delay(20);

    {
        uint16_t crc = CRC_CCIT_INIT_VAL;
        for (size_t i = 0; i < size; ++i) crc = update_crc_ccit((uint8_t)buffer[i], crc);
        uint16_t fcs = crc ^ 0xFFFF;

        uint16_t preMs = AFSK_modem ? AFSK_modem->preambleLength : CONFIG_AFSK_PREAMBLE_LEN;
        uint16_t tailMs = AFSK_modem ? AFSK_modem->tailLength : CONFIG_AFSK_TRAILER_LEN;
        uint16_t preFlags = (uint16_t)((preMs * BITRATE + 7999UL) / 8000UL);
        uint16_t tailFlags = (uint16_t)((tailMs * BITRATE + 7999UL) / 8000UL);
        if (preFlags < 2) preFlags = 2;
        if (tailFlags < 2) tailFlags = 2;

        // Bit stuffing must continue across the data/FCS boundary, so send them
        // as one continuous HDLC data field.
        uint8_t frameWithFcs[AX25_MAX_FRAME_LEN + 2];
        memcpy(frameWithFcs, buffer, size);
        frameWithFcs[size] = (uint8_t)(fcs & 0xFF);
        frameWithFcs[size + 1] = (uint8_t)(fcs >> 8);

        bool ok = true;
        for (uint16_t i = 0; i < preFlags && ok; ++i) ok = w.byteNoStuff(HDLC_FLAG);
        if (ok) ok = w.frameBytes(frameWithFcs, size + 2);
        for (uint16_t i = 0; i < tailFlags && ok; ++i) ok = w.byteNoStuff(HDLC_FLAG);
        if (!ok && AFSK_modem) AFSK_modem->status = -3;
    }

    w.end();
    delay(10);
    digitalWrite(s_pttPin, s_pttActiveHigh ? LOW : HIGH);

tx_done:
    setLed(s_txLedPin, false);
    s_tx = false;
    if (AFSK_modem) AFSK_modem->sending = false;
    delay(10);
    if (!startAdcDriver() && AFSK_modem) AFSK_modem->status = -4;
    s_pauseRx = false;
}

void AFSK_poll(Afsk *afsk) { (void)afsk; }
void AFSK_Poll(bool isRF) { (void)isRF; }
void AFSK_TimerEnable(bool sts) { (void)sts; }
void adcActive(bool sts) {
    if (sts) {
        if (!startAdcDriver() && AFSK_modem) AFSK_modem->status = -4;
        s_pauseRx = false;
    } else stopAdcDriver();
}
void AFSK_setRxAtt(bool rxAtt) { (void)rxAtt; }
bool getReceive() { return s_channelBusy; }
void afsk_putchar(char c) {
    if (AFSK_modem && !fifo_isfull_locked(&AFSK_modem->txFifo)) fifo_push_locked(&AFSK_modem->txFifo, (unsigned char)c);
}
int afsk_getchar(void) {
    if (!AFSK_modem || fifo_isempty_locked(&AFSK_modem->rxFifo)) return -1;
    return (int)fifo_pop_locked(&AFSK_modem->rxFifo);
}

bool AFSK_channelBusy() { return s_channelBusy || s_tx; }
bool AFSK_isTransmitting() { return s_tx; }
void AFSK_setTxLevel(uint8_t percent) { s_txLevel = constrain(percent, 10, 100); }
void AFSK_setRxSquelch(uint16_t adcCounts) { s_rxSquelch = constrain(adcCounts, (uint16_t)5, (uint16_t)1000); }
void AFSK_setPreamble(uint16_t milliseconds) { if (AFSK_modem) AFSK_modem->preambleLength = constrain(milliseconds, (uint16_t)50, (uint16_t)1500); }
void AFSK_setTail(uint16_t milliseconds) { if (AFSK_modem) AFSK_modem->tailLength = constrain(milliseconds, (uint16_t)20, (uint16_t)1000); }
void AFSK_setPtt(int pin, bool activeHigh) {
    if (s_pttPin >= 0) digitalWrite(s_pttPin, s_pttActiveHigh ? LOW : HIGH);
    s_pttPin = pin;
    s_pttActiveHigh = activeHigh;
    if (s_pttPin >= 0) {
        pinMode(s_pttPin, OUTPUT);
        digitalWrite(s_pttPin, s_pttActiveHigh ? LOW : HIGH);
    }
}
void AFSK_setLeds(int rxPin, int txPin) {
    s_rxLedPin = rxPin;
    s_txLedPin = txPin;
    if (s_rxLedPin >= 0) { pinMode(s_rxLedPin, OUTPUT); setLed(s_rxLedPin, false); }
    if (s_txLedPin >= 0) { pinMode(s_txLedPin, OUTPUT); setLed(s_txLedPin, false); }
}
uint16_t AFSK_getAudioLevel() { return s_audioLevel; }
uint16_t AFSK_getAudioPeak() { return s_audioPeak; }
uint32_t AFSK_getAdcClipSamples() { return s_adcClipSamples; }
uint16_t AFSK_getAdcRawMin() { return s_adcRawMin; }
uint16_t AFSK_getAdcRawMax() { return s_adcRawMax; }
uint32_t AFSK_getDuplicates() { return s_dualDuplicates; }


bool AFSK_armRxCapture() {
    if (!s_rxCapBuf) {
        s_rxCapBuf = (int16_t *)malloc(RXCAP_TOTAL_SAMPLES * sizeof(int16_t));
        if (!s_rxCapBuf) return false;
    }
    s_rxCapCount = 0;
    s_rxCapReady = false;
    s_rxCapActive = false;
    s_rxCapArmed = true;
    return true;
}
bool AFSK_captureArmed() { return s_rxCapArmed; }
bool AFSK_captureActive() { return s_rxCapActive; }
bool AFSK_captureReady() { return s_rxCapReady; }
size_t AFSK_getCaptureCount() { return s_rxCapCount; }
const int16_t *AFSK_getCaptureData() { return s_rxCapBuf; }

void AFSK_resetDiagnostics() {
    rxcResetCounters();
    s_dualDuplicates = 0;
    s_audioPeak = 0;
    s_audioPeakWork = 0;
    s_adcClipSamples = 0;
    s_adcRawMin = 4095;
    s_adcRawMax = 0;
}

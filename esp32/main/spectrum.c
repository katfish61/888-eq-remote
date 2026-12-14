/*
 * Spectrum analyser: audio from an 888 output (X5/X6 line out, or headphones), from one of two sources:
 *
 *  - PCM1808 ADC board on I2S (best: 24-bit, 90+ dB range).
 *      PCM1808 in slave mode (MD0, MD1 to GND), I2S format (FMT to GND).
 *      ESP32 -> PCM1808: MCLK -> SCKI, BCK -> BCK, WS -> LRC;  PCM1808 OUT -> ESP32 DIN.
 *  - The ESP32's own ADC on one pin (no extra board; about 50 dB range, plenty for a display).
 *      L and R through 47k each to a node, 1 uF from the node to the pin, and 100k from the pin to 3V3 and
 *      another 100k to GND (biases it to mid-rail).
 *
 * "Auto" (the default) listens to the PCM1808 for a second; if that's all zeros it checks the ADC pin for the bias
 * circuit (the pin can't be pulled to either rail by the internal pull resistors when it's there), and checks again
 * every few seconds while neither is found. Pins and the choice are in menuconfig ("888 EQ box").
 *
 * 48 kHz, 4096-point FFT with a Hann window about 10 times a second, grouped into SPEC_BANDS log-spaced bands from
 * 20 Hz to 20 kHz (the loudest FFT bin in each band), quick rise and slower fall.
 *
 *   GET /spectrum -> {"ok":1,"src":"pcm1808","n":120,"f0":20,"f1":20000,"rms":-31,"db":"<hex>"}
 *     db: one byte per band, value = dBFS + 120 (0 = -120 dBFS or below, 120 = full scale)
 *   {"ok":0,"why":"..."} when there is no audio input, or the spectrum is turned off in menuconfig.
 */
#include <math.h>
#include <string.h>
#include <stdlib.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_http_server.h"
#include "sdkconfig.h"
#include "spectrum.h"

#define SPEC_BANDS 120
#define F_LO 20.0f
#define F_HI 20000.0f

static const char *TAG = "spectrum";
static uint8_t s_db[SPEC_BANDS];          /* dBFS + 120 */
static int s_rms = -120;
static volatile int s_state;              /* 0 = not started, 1 = running with audio, 2 = no audio board / silence */
static const char *s_why = "starting";
static const char *s_src = "";

#if CONFIG_EQ8_SPECTRUM
#include "driver/gpio.h"

#define SR 48000
#define N 4096
#define HOP 4800                          /* new samples between FFTs: 100 ms */

static float *s_ring, *s_re, *s_im, *s_win, *s_cos, *s_sin;
static float *s_pow;                         /* per-bin power, averaged over frames (steadies the noise floor) */
static int s_lo[SPEC_BANDS], s_hi[SPEC_BANDS];
static float s_fc[SPEC_BANDS];               /* band centre in FFT bins */
static float s_smooth[SPEC_BANDS];

static void fft(float *re, float *im)
{
    for (int i = 1, j = 0; i < N; i++) {                       /* bit reversal */
        int bit = N >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) { float t = re[i]; re[i] = re[j]; re[j] = t; t = im[i]; im[i] = im[j]; im[j] = t; }
    }
    for (int len = 2; len <= N; len <<= 1) {
        int step = N / len, half = len >> 1;
        for (int i = 0; i < N; i += len)
            for (int k = 0; k < half; k++) {
                float wr = s_cos[k * step], wi = -s_sin[k * step];
                int a = i + k, b = a + half;
                float tr = re[b] * wr - im[b] * wi, ti = re[b] * wi + im[b] * wr;
                re[b] = re[a] - tr; im[b] = im[a] - ti;
                re[a] += tr; im[a] += ti;
            }
    }
}

static void analyse(int head)
{
    for (int i = 0; i < N; i++) { s_re[i] = s_ring[(head + i) % N] * s_win[i]; s_im[i] = 0; }
    fft(s_re, s_im);
    /* A full-scale sine through a Hann window peaks at N/4 in its bin. */
    const float ref = (N / 4.0f) * (N / 4.0f);
    /* Average each bin's power with the previous frames (half new, half old): noise flickers about a third as
       much, so a band's loudest bin no longer lifts the floor; a new tone shows within 3 dB at once, 1 dB in 0.2 s. */
    for (int k = 0; k < N / 2; k++) s_pow[k] = 0.5f * s_pow[k] + 0.5f * (s_re[k] * s_re[k] + s_im[k] * s_im[k]);
    for (int b = 0; b < SPEC_BANDS; b++) {
        float p = 0;
        if (s_hi[b] - s_lo[b] < 2) {               /* band narrower than a bin or two (low end): blend the nearest two */
            int k = (int)s_fc[b]; float t = s_fc[b] - k;
            p = (1 - t) * s_pow[k] + t * s_pow[k + 1];
        } else
            for (int k = s_lo[b]; k <= s_hi[b]; k++) if (s_pow[k] > p) p = s_pow[k];
        float db = 10.0f * log10f(p / ref + 1e-14f);
        if (db < -120) db = -120;
        /* rise at once, fall about 30 dB a second */
        s_smooth[b] = db > s_smooth[b] ? db : fmaxf(db, s_smooth[b] - 3.0f);
        s_db[b] = (uint8_t)lrintf(s_smooth[b] + 120.0f);
    }
}

/* ---- common: samples in, spectrum out ---- */
static int s_head, s_fresh;
static double s_sq; static int s_sqn;

static void feed(float v)
{
    s_ring[s_head] = v; s_head = (s_head + 1) % N;
    s_sq += v * v; s_sqn++;
    if (++s_fresh < HOP) return;
    s_fresh = 0;
    analyse(s_head);
    s_rms = s_sqn ? (int)lrint(10 * log10(s_sq / s_sqn + 1e-14)) : -120;
    if (s_rms < -120) s_rms = -120;
    s_sq = 0; s_sqn = 0;
    s_state = 1; s_why = "";
}

static void no_input(const char *why)
{
    if (s_state != 2 || s_why != why) ESP_LOGI(TAG, "%s", why);
    s_state = 2; s_why = why; s_src = "";
    memset(s_db, 0, sizeof s_db); s_rms = -120;
    for (int b = 0; b < SPEC_BANDS; b++) s_smooth[b] = -120;
    if (s_pow) memset(s_pow, 0, N / 2 * sizeof(float));
    s_fresh = 0; s_sq = 0; s_sqn = 0;
}

/* ---- PCM1808 over I2S ---- */
#if CONFIG_EQ8_SPEC_SRC_AUTO || CONFIG_EQ8_SPEC_SRC_PCM1808
#include "driver/i2s_std.h"

/* Runs until the input has been constant for a second (no board, or unpowered). Returns false if no audio came
   at all, true if it had audio and then lost it. */
static bool run_pcm1808(void)
{
    i2s_chan_handle_t rx;
    i2s_chan_config_t cc = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    cc.dma_frame_num = 480;
    if (i2s_new_channel(&cc, NULL, &rx) != ESP_OK) return false;
    i2s_std_config_t sc = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(SR),     /* MCLK 256 x 48 kHz = 12.288 MHz, BCK 64 x 48 kHz */
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_32BIT, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {
            .mclk = CONFIG_EQ8_SPEC_MCLK, .bclk = CONFIG_EQ8_SPEC_BCK, .ws = CONFIG_EQ8_SPEC_WS,
            .dout = I2S_GPIO_UNUSED, .din = CONFIG_EQ8_SPEC_DIN,
        },
    };
    if (i2s_channel_init_std_mode(rx, &sc) != ESP_OK) { i2s_del_channel(rx); return false; }
    gpio_pullup_dis(CONFIG_EQ8_SPEC_DIN);           /* gpio_reset_pin() leaves a pull-up on */
    gpio_pulldown_en(CONFIG_EQ8_SPEC_DIN);          /* no board: reads as a constant */
    if (i2s_channel_enable(rx) != ESP_OK) { i2s_del_channel(rx); return false; }
    static int32_t buf[480 * 2];
    int zero_runs = 0, varied = 0; bool had = false;
    while (zero_runs <= 100) {                      /* 100 reads of 10 ms */
        size_t got = 0;
        if (i2s_channel_read(rx, buf, sizeof buf, &got, pdMS_TO_TICKS(500)) != ESP_OK || !got) { zero_runs += 50; continue; }
        /* A real PCM1808 always has some noise in the low bits; no board reads as one constant value (all zeros with
           the pull-down, all ones if something pulls it up). */
        int frames = got / 8, varies = 0;
        for (int i = 1; i < frames * 2; i++) if (buf[i] != buf[0]) { varies = 1; break; }
        if (!varies) { zero_runs++; varied = 0; continue; }
        zero_runs = 0;
        if (!had && ++varied < 5) continue;         /* 5 varying blocks in a row (50 ms), not one change of level */
        if (!had) { had = true; s_src = "pcm1808"; ESP_LOGI(TAG, "audio from the PCM1808 (MCLK %d, BCK %d, WS %d, DIN %d)",
                                                         CONFIG_EQ8_SPEC_MCLK, CONFIG_EQ8_SPEC_BCK, CONFIG_EQ8_SPEC_WS, CONFIG_EQ8_SPEC_DIN); }
        for (int i = 0; i < frames; i++)
            feed(((float)buf[2 * i] + (float)buf[2 * i + 1]) * (0.5f / 2147483648.0f));
    }
    i2s_channel_disable(rx); i2s_del_channel(rx);
    gpio_reset_pin(CONFIG_EQ8_SPEC_MCLK); gpio_reset_pin(CONFIG_EQ8_SPEC_BCK);
    gpio_reset_pin(CONFIG_EQ8_SPEC_WS); gpio_reset_pin(CONFIG_EQ8_SPEC_DIN);
    return had;
}
#endif

/* ---- the ESP32's own ADC ---- */
#if CONFIG_EQ8_SPEC_SRC_AUTO || CONFIG_EQ8_SPEC_SRC_ADC
#include "esp_adc/adc_oneshot.h"
#include "esp_adc/adc_continuous.h"

static int read_pin(adc_oneshot_unit_handle_t u, adc_channel_t ch)
{
    int v = 0, sum = 0;
    vTaskDelay(pdMS_TO_TICKS(20));                   /* let the pin settle through the 1 uF */
    for (int i = 0; i < 8; i++) { adc_oneshot_read(u, ch, &v); sum += v; }
    return sum / 8;
}

/* Is the bias circuit on the pin? With it, the internal pull-down/pull-up (~45k) only move the pin part way; on a
   bare pin they take it to the rail. */
static bool adc_circuit_present(int gpio, adc_unit_t unit, adc_channel_t ch)
{
    adc_oneshot_unit_handle_t u;
    adc_oneshot_unit_init_cfg_t uc = { .unit_id = unit };
    if (adc_oneshot_new_unit(&uc, &u) != ESP_OK) return false;
    adc_oneshot_chan_cfg_t chc = { .atten = ADC_ATTEN_DB_12, .bitwidth = ADC_BITWIDTH_12 };
    adc_oneshot_config_channel(u, ch, &chc);
    gpio_pullup_dis(gpio); gpio_pulldown_dis(gpio);
    int mid = read_pin(u, ch);
    gpio_pulldown_en(gpio);
    int lo = read_pin(u, ch);
    gpio_pulldown_dis(gpio); gpio_pullup_en(gpio);
    int hi = read_pin(u, ch);
    gpio_pullup_dis(gpio);
    adc_oneshot_del_unit(u);
    /* On the serial log when a pin's readings change: why a circuit was or wasn't seen on it. */
    static int last_lo[11] = {-999, -999, -999, -999, -999, -999, -999, -999, -999, -999, -999}, last_hi[11];
    if (gpio >= 0 && gpio <= 10 && (abs(lo - last_lo[gpio]) > 150 || abs(hi - last_hi[gpio]) > 150)) {
        ESP_LOGI(TAG, "GPIO %d no pull %d, pull-down %d, pull-up %d (of 4095): %s", gpio, mid, lo, hi,
                 lo > 300 && hi < 3800 ? "bias circuit there" : "no bias circuit");
        last_lo[gpio] = lo; last_hi[gpio] = hi;
    }
    return lo > 300 && hi < 3800;
}

/* Runs until the pin stops looking biased (circuit unplugged): the average leaves the middle of the range. */
static void run_adc(int gpio, adc_unit_t unit, adc_channel_t ch)
{
    adc_continuous_handle_t h;
    adc_continuous_handle_cfg_t hc = { .max_store_buf_size = 8 * 480 * SOC_ADC_DIGI_RESULT_BYTES,
                                       .conv_frame_size = 480 * SOC_ADC_DIGI_RESULT_BYTES };
    if (adc_continuous_new_handle(&hc, &h) != ESP_OK) return;
    adc_digi_pattern_config_t pat = { .atten = ADC_ATTEN_DB_12, .channel = ch, .unit = unit,
                                      .bit_width = SOC_ADC_DIGI_MAX_BITWIDTH };
    adc_continuous_config_t cc = { .sample_freq_hz = SR, .conv_mode = ADC_CONV_SINGLE_UNIT_1,
                                   .format = ADC_DIGI_OUTPUT_FORMAT_TYPE2, .pattern_num = 1, .adc_pattern = &pat };
    if (adc_continuous_config(h, &cc) != ESP_OK || adc_continuous_start(h) != ESP_OK) { adc_continuous_deinit(h); return; }
    s_src = "adc";
    ESP_LOGI(TAG, "audio from the ESP32's ADC on GPIO %d", gpio);
    static uint8_t buf[480 * SOC_ADC_DIGI_RESULT_BYTES];
    float mean = 2048; int off_mid = 0;
    for (;;) {
        uint32_t got = 0;
        if (adc_continuous_read(h, buf, sizeof buf, &got, 500) != ESP_OK || !got) continue;
        for (uint32_t i = 0; i + SOC_ADC_DIGI_RESULT_BYTES <= got; i += SOC_ADC_DIGI_RESULT_BYTES) {
            adc_digi_output_data_t *d = (adc_digi_output_data_t *)&buf[i];
            if (d->type2.channel != ch) continue;
            float x = (float)d->type2.data;
            mean += (x - mean) * 0.0005f;           /* slow average: the bias point, taken off as DC */
            feed((x - mean) / 2048.0f);             /* 2048 counts either side = full scale */
        }
        off_mid = (mean < 800 || mean > 3300) ? off_mid + 1 : 0;
        if (off_mid > 100) break;                   /* about a second off the bias point */
    }
    adc_continuous_stop(h); adc_continuous_deinit(h);
}
#endif

static void spectrum_task(void *arg)
{
#if CONFIG_EQ8_SPEC_SRC_AUTO || CONFIG_EQ8_SPEC_SRC_ADC
    /* GPIO 1, or GPIO 10 (at the USB end, away from the antenna): the circuit is looked for on each. GPIO 10 is
       untested: on the board tried (2026-12-14) its pad didn't reach the chip. Set a pin in menuconfig for one only. */
#if CONFIG_EQ8_SPEC_ADC_GPIO
    static const int pins[] = {CONFIG_EQ8_SPEC_ADC_GPIO};
#else
    static const int pins[] = {1, 10};
#endif
    enum { NPINS = sizeof pins / sizeof pins[0] };
    adc_unit_t unit[NPINS]; adc_channel_t ch[NPINS]; bool adc_ok[NPINS];
    for (int i = 0; i < NPINS; i++) {
        adc_ok[i] = adc_continuous_io_to_channel(pins[i], &unit[i], &ch[i]) == ESP_OK && unit[i] == ADC_UNIT_1;
        if (!adc_ok[i]) ESP_LOGW(TAG, "GPIO %d isn't an ADC1 pin (use GPIO 1-10)", pins[i]);
    }
#endif
    for (;;) {
#if CONFIG_EQ8_SPEC_SRC_AUTO || CONFIG_EQ8_SPEC_SRC_PCM1808
        if (run_pcm1808()) { no_input("PCM1808 audio stopped"); continue; }
#endif
#if CONFIG_EQ8_SPEC_SRC_AUTO || CONFIG_EQ8_SPEC_SRC_ADC
        int found = -1;
        for (int i = 0; i < NPINS && found < 0; i++)
            if (adc_ok[i] && adc_circuit_present(pins[i], unit[i], ch[i])) found = i;
        if (found >= 0) { run_adc(pins[found], unit[found], ch[found]); no_input("ADC input unplugged"); continue; }
#endif
#if CONFIG_EQ8_SPEC_SRC_PCM1808
        no_input("no PCM1808 board");
#elif CONFIG_EQ8_SPEC_SRC_ADC
        no_input("nothing on the ADC pin");
#else
        no_input("no audio input");
#endif
        vTaskDelay(pdMS_TO_TICKS(5000));
    }
}

void spectrum_start(void)
{
    s_ring = calloc(N, sizeof(float)); s_re = malloc(N * sizeof(float)); s_im = malloc(N * sizeof(float));
    s_win = malloc(N * sizeof(float)); s_cos = malloc(N / 2 * sizeof(float)); s_sin = malloc(N / 2 * sizeof(float));
    s_pow = calloc(N / 2, sizeof(float));
    if (!s_ring || !s_re || !s_im || !s_win || !s_cos || !s_sin || !s_pow) { s_why = "out of memory"; s_state = 2; return; }
    for (int i = 0; i < N; i++) s_win[i] = 0.5f - 0.5f * cosf(2 * (float)M_PI * i / (N - 1));
    for (int i = 0; i < N / 2; i++) { s_cos[i] = cosf(2 * (float)M_PI * i / N); s_sin[i] = sinf(2 * (float)M_PI * i / N); }
    const float bin = (float)SR / N;
    for (int b = 0; b < SPEC_BANDS; b++) {
        float fa = F_LO * powf(F_HI / F_LO, (float)b / SPEC_BANDS), fb = F_LO * powf(F_HI / F_LO, (float)(b + 1) / SPEC_BANDS);
        int lo = (int)lrintf(fa / bin), hi = (int)lrintf(fb / bin);
        if (lo < 1) lo = 1;
        if (hi < lo) hi = lo;
        if (hi > N / 2 - 1) hi = N / 2 - 1;
        s_lo[b] = lo; s_hi[b] = hi; s_smooth[b] = -120;
        s_fc[b] = sqrtf(fa * fb) / bin;
    }
    xTaskCreatePinnedToCore(spectrum_task, "spectrum", 4096, NULL, 3, NULL, 1);
}
#else
void spectrum_start(void) { s_why = "spectrum turned off in menuconfig"; s_state = 2; }
#endif

esp_err_t spectrum_handler(httpd_req_t *req)
{
    static char body[96 + SPEC_BANDS * 2];
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    if (s_state != 1) {
        snprintf(body, sizeof body, "{\"ok\":0,\"why\":\"%s\"}", s_why);
        return httpd_resp_sendstr(req, body);
    }
    static const char hex[] = "0123456789abcdef";
    char *p = body + snprintf(body, sizeof body, "{\"ok\":1,\"src\":\"%s\",\"n\":%d,\"f0\":%d,\"f1\":%d,\"rms\":%d,\"db\":\"",
                              s_src, SPEC_BANDS, (int)F_LO, (int)F_HI, s_rms);
    for (int b = 0; b < SPEC_BANDS; b++) { *p++ = hex[s_db[b] >> 4]; *p++ = hex[s_db[b] & 15]; }
    strcpy(p, "\"}");
    return httpd_resp_sendstr(req, body);
}

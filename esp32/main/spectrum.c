/*
 * Spectrum analyser: audio from an 888 output (headphones or a spare line out) through a PCM1808 ADC board on I2S.
 *
 *   888 out (3.5 mm / TA3) -> PCM1808 L/R in.  PCM1808 in slave mode (MD0, MD1 to GND), I2S format (FMT to GND).
 *   ESP32 -> PCM1808: MCLK -> SCKI, BCK -> BCK, WS -> LRC;  PCM1808 OUT -> ESP32 DIN.  Pins in menuconfig.
 *
 * 48 kHz, L+R averaged, 4096-point FFT with a Hann window about 10 times a second, grouped into SPEC_BANDS
 * log-spaced bands from 20 Hz to 20 kHz (the loudest FFT bin in each band), quick rise and slower fall.
 *
 *   GET /spectrum -> {"ok":1,"n":120,"f0":20,"f1":20000,"rms":-31,"db":"<hex>"}
 *     db: one byte per band, value = dBFS + 120 (0 = -120 dBFS or below, 120 = full scale)
 *   {"ok":0,"why":"..."} when there is no audio board, or the spectrum is turned off in menuconfig.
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

#if CONFIG_EQ8_SPECTRUM
#include "driver/i2s_std.h"
#include "driver/gpio.h"

#define SR 48000
#define N 4096
#define HOP 4800                          /* new samples between FFTs: 100 ms */

static float *s_ring, *s_re, *s_im, *s_win, *s_cos, *s_sin;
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
    for (int b = 0; b < SPEC_BANDS; b++) {
        float p = 0;
        if (s_hi[b] - s_lo[b] < 2) {               /* band narrower than a bin or two (low end): blend the nearest two */
            int k = (int)s_fc[b]; float t = s_fc[b] - k;
            p = (1 - t) * (s_re[k] * s_re[k] + s_im[k] * s_im[k]) + t * (s_re[k + 1] * s_re[k + 1] + s_im[k + 1] * s_im[k + 1]);
        } else
            for (int k = s_lo[b]; k <= s_hi[b]; k++) { float q = s_re[k] * s_re[k] + s_im[k] * s_im[k]; if (q > p) p = q; }
        float db = 10.0f * log10f(p / ref + 1e-14f);
        if (db < -120) db = -120;
        /* rise at once, fall about 30 dB a second */
        s_smooth[b] = db > s_smooth[b] ? db : fmaxf(db, s_smooth[b] - 3.0f);
        s_db[b] = (uint8_t)lrintf(s_smooth[b] + 120.0f);
    }
}

static void spectrum_task(void *arg)
{
    i2s_chan_handle_t rx;
    i2s_chan_config_t cc = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    cc.dma_frame_num = 480;
    if (i2s_new_channel(&cc, NULL, &rx) != ESP_OK) { s_why = "I2S failed"; s_state = 2; vTaskDelete(NULL); }
    i2s_std_config_t sc = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(SR),     /* MCLK 256 x 48 kHz = 12.288 MHz, BCK 64 x 48 kHz */
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_32BIT, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {
            .mclk = CONFIG_EQ8_SPEC_MCLK, .bclk = CONFIG_EQ8_SPEC_BCK, .ws = CONFIG_EQ8_SPEC_WS,
            .dout = I2S_GPIO_UNUSED, .din = CONFIG_EQ8_SPEC_DIN,
        },
    };
    if (i2s_channel_init_std_mode(rx, &sc) != ESP_OK || i2s_channel_enable(rx) != ESP_OK) {
        s_why = "I2S failed"; s_state = 2; vTaskDelete(NULL);
    }
    gpio_pulldown_en(CONFIG_EQ8_SPEC_DIN);          /* no board: reads as exact silence */
    ESP_LOGI(TAG, "reading audio: MCLK %d, BCK %d, WS %d, DIN %d", CONFIG_EQ8_SPEC_MCLK, CONFIG_EQ8_SPEC_BCK,
             CONFIG_EQ8_SPEC_WS, CONFIG_EQ8_SPEC_DIN);

    static int32_t buf[480 * 2];
    int head = 0, fresh = 0, zero_runs = 0;
    double sq = 0; int sqn = 0;
    for (;;) {
        size_t got = 0;
        if (i2s_channel_read(rx, buf, sizeof buf, &got, pdMS_TO_TICKS(500)) != ESP_OK || !got) {
            s_state = 2; s_why = "no audio clock"; continue;
        }
        int frames = got / 8, nonzero = 0;
        for (int i = 0; i < frames; i++) {
            int32_t l = buf[2 * i], r = buf[2 * i + 1];
            if (l | r) nonzero = 1;
            float v = ((float)l + (float)r) * (0.5f / 2147483648.0f);
            s_ring[head] = v; head = (head + 1) % N;
            sq += v * v; sqn++;
        }
        fresh += frames;
        zero_runs = nonzero ? 0 : zero_runs + 1;
        if (zero_runs > 100) {                       /* a second of exact zeros: no board (or it's unpowered) */
            if (s_state != 2) { s_state = 2; s_why = "no audio board"; memset(s_db, 0, sizeof s_db); s_rms = -120; }
            fresh = 0; sq = 0; sqn = 0;
            continue;
        }
        if (fresh >= HOP) {
            fresh = 0;
            analyse(head);
            s_rms = sqn ? (int)lrint(10 * log10(sq / sqn + 1e-14)) : -120;
            if (s_rms < -120) s_rms = -120;
            sq = 0; sqn = 0;
            s_state = 1; s_why = "";
        }
    }
}

void spectrum_start(void)
{
    s_ring = calloc(N, sizeof(float)); s_re = malloc(N * sizeof(float)); s_im = malloc(N * sizeof(float));
    s_win = malloc(N * sizeof(float)); s_cos = malloc(N / 2 * sizeof(float)); s_sin = malloc(N / 2 * sizeof(float));
    if (!s_ring || !s_re || !s_im || !s_win || !s_cos || !s_sin) { s_why = "out of memory"; s_state = 2; return; }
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
    char *p = body + snprintf(body, sizeof body, "{\"ok\":1,\"n\":%d,\"f0\":%d,\"f1\":%d,\"rms\":%d,\"db\":\"",
                              SPEC_BANDS, (int)F_LO, (int)F_HI, s_rms);
    for (int b = 0; b < SPEC_BANDS; b++) { *p++ = hex[s_db[b] >> 4]; *p++ = hex[s_db[b] & 15]; }
    strcpy(p, "\"}");
    return httpd_resp_sendstr(req, body);
}

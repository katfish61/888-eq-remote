/*
 * Port of zero/eqlogger.py (see it for why each piece exists):
 * - Mackie Control handshake: the 888 sends a device query and gives up ("Connect Failed") without an answer.
 * - Tracks the 2x56 display text, SEL LEDs and Solo LEDs (the 888 lights its selected channel's Solo on every
 *   controller).
 * - Steps our EQ bands (knob 7 press, held 100 ms: the 888 ignores 30 ms taps) and keeps each band's display, so
 *   the page gets all three from one /status. Pauses 2 s after any /send or /status?hold=1.
 * - Spots the iCON dropping off the 888 (our mixer label rewritten without our doing) and steps aside for 45 s so
 *   the iCON reconnects alone on 1-8; reports "Ch1-16" (iCON joined to us as 9-16) as "extended".
 * - Ping replies are off: in Mackie Control 90 00 xx is Rec/Arm 1, and answering it pressed Arm 1 (2026-12-08).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "usb_icon.h"
#include "mcu.h"

static const char *TAG = "mcu";
static SemaphoreHandle_t s_lock;         /* display state */
static SemaphoreHandle_t s_log_lock;     /* the log ring (separate: mcu_log is called with s_lock held) */
static SemaphoreHandle_t s_scan_lock;    /* a band step in progress */
static SemaphoreHandle_t s_back;         /* /back: end an away early */

static char s_lcd[113];                  /* 2 rows x 56 */
static bool s_lcd_seen;
static int8_t s_sel[8], s_solo[8];       /* -1 unknown, 0 off, 1 lit */
static char s_bands_ch[8];               /* "Ch 1": the channel the band snapshots belong to */
static char s_bands[3][113];             /* last display seen with LF / MF / HF lit */
static bool s_band_seen[3];
static bool s_band_fresh;                /* the band label has been redrawn since the channel number last changed */
static uint32_t s_in_msgs, s_out_msgs, s_handshakes, s_queries, s_scan_ok, s_scan_miss, s_garbled;
static bool s_extended;
const char *g_reset_why = "";            /* why the board last started (set by main.c): "power-dip" means brownout */
int g_wifi_clients;                      /* devices on our hotspot (main.c) */
static double s_away_until;              /* uptime s */
static const char *s_away_why = "";
static double s_page_t;                  /* last /send or hold from the page */
static double s_ours_t;                  /* last send of ours that can redraw the mixer label */
static double s_drop_last = -1000;

#define DROP_AWAY 45
#define EXT_LABEL "Ch1-16"

static double now_s(void) { return esp_timer_get_time() / 1e6; }

/* ---------------------------------------------------------------- log (ring of text lines) */

#define LOG_LINES 300
#define LOG_LEN 132
static char s_log[LOG_LINES][LOG_LEN];
static int s_log_head, s_log_count;
/* The full log fills in ~20 s with band-step redraws, so the moment something went wrong (the iCON put on 9-16,
   2026-12-09) had scrolled away. Events keeps the lines that matter for longer: /log?ev=1. */
#define EV_LINES 150
static char s_ev[EV_LINES][LOG_LEN];
static int s_ev_head, s_ev_count;

static bool important(const char *tag, const uint8_t *d, size_t len)
{
    if (!strcmp(tag, "--") || !strcmp(tag, "->")) return true;       /* our notes, and everything we send */
    if (len >= 6 && d[0] == 0xF0 && d[5] != 0x12) return true;      /* handshake and other non-display SysEx */
    if (len > 7 && d[0] == 0xF0 && d[5] == 0x12 && d[6] >= 0x38 && d[6] < 0x3F) return true;   /* mixer label */
    if (len == 3 && d[0] == 0x90 && ((d[1] >= 0x08 && d[1] <= 0x0F) || (d[1] >= 0x18 && d[1] <= 0x1F))) return true;
    return false;                                                    /* (Solo and SEL LEDs above: channel changes) */
}

void mcu_log(const char *tag, const uint8_t *data, size_t len, const char *note)
{
    char line[LOG_LEN];
    int64_t ms = esp_timer_get_time() / 1000;
    int n = snprintf(line, sizeof line, "%02d:%02d:%02d.%03d %-5s ", (int)(ms / 3600000), (int)(ms / 60000 % 60),
                     (int)(ms / 1000 % 60), (int)(ms % 1000), tag);
    for (size_t i = 0; i < len && n < 60; i++) n += snprintf(line + n, sizeof line - n, "%02X ", data[i]);
    if (len && n < 60) n += snprintf(line + n, sizeof line - n, "%*s", 60 - n, "");
    snprintf(line + n, sizeof line - n, "%s", note ? note : "");
    xSemaphoreTake(s_log_lock, portMAX_DELAY);
    memcpy(s_log[s_log_head], line, LOG_LEN);
    s_log_head = (s_log_head + 1) % LOG_LINES;
    if (s_log_count < LOG_LINES) s_log_count++;
    if (important(tag, data, len)) {
        memcpy(s_ev[s_ev_head], line, LOG_LEN);
        s_ev_head = (s_ev_head + 1) % EV_LINES;
        if (s_ev_count < EV_LINES) s_ev_count++;
    }
    xSemaphoreGive(s_log_lock);
}

/* ---------------------------------------------------------------- sending */

static bool label_safe(const uint8_t *d, size_t len)
{
    /* Band presses (90 26 xx) and knob turns (B0 10-17 xx) don't redraw our mixer label; anything else might. */
    if (len % 3) return false;
    for (size_t k = 0; k + 2 < len; k += 3) {
        bool tap = d[k] == 0x90 && d[k + 1] == 0x26, turn = d[k] == 0xB0 && d[k + 1] >= 0x10 && d[k + 1] <= 0x17;
        if (!tap && !turn) return false;
    }
    return true;
}

static void send_midi(const uint8_t *d, size_t len)
{
    usb_icon_write(d, len);
    s_out_msgs++;
    if (!label_safe(d, len)) s_ours_t = now_s();
}

/* ---------------------------------------------------------------- display helpers */

/* 0/1/2 for "EQ Low" / "EQ Mid" / "EQ High" in the band label area of row 2, else -1. */
static int band_of(const char *lcd)
{
    char area[22];
    memcpy(area, lcd + 56 + 35, 21);
    area[21] = 0;
    const char *p = strstr(area, "EQ");
    if (!p) return -1;
    p += 2;
    while (*p == ' ') p++;
    if (!strncmp(p, "Low", 3)) return 0;
    if (!strncmp(p, "Mid", 3)) return 1;
    if (!strncmp(p, "High", 4)) return 2;
    return -1;
}

static void label_of(const char *lcd, char out[8])
{
    memcpy(out, lcd + 56, 7);
    out[7] = 0;
    for (int i = 6; i >= 0 && out[i] == ' '; i--) out[i] = 0;
}

/* Which band the 888 shows lit now, for the log: "LF", "MF", "HF", or "no band" off the EQ screen. */
static const char *lit_band(char out[40])
{
    static const char *names[] = {"LF", "MF", "HF"};
    xSemaphoreTake(s_lock, portMAX_DELAY);
    int b = band_of(s_lcd);
    if (b >= 0) strcpy(out, names[b]);
    else {                                     /* what the band label area shows instead, for the log */
        char area[22];
        memcpy(area, s_lcd + 56 + 35, 21);
        area[21] = 0;
        for (int i = 20; i >= 0 && area[i] == ' '; i--) area[i] = 0;
        const char *a = area;
        while (*a == ' ') a++;
        snprintf(out, 40, "no band: '%s'", a);
    }
    xSemaphoreGive(s_lock);
    return out;
}

/* Keep the display as last seen for each band of the open channel (call with s_lock held). On a channel change the
   888 sends the new channel's values first, then its number, then the band label, so until the band label is redrawn
   the display mixes the new channel with the old band name: no snapshot then (it made the page show wrong values for
   the other bands, 2026-12-09). */
static void snap(void)
{
    char ch[8];
    label_of(s_lcd, ch);
    int b = band_of(s_lcd);
    if (strncmp(ch, "Ch ", 3) || b < 0 || !s_band_fresh) return;
    if (strcmp(ch, s_bands_ch)) {
        strcpy(s_bands_ch, ch);
        memset(s_band_seen, 0, sizeof s_band_seen);
    }
    memcpy(s_bands[b], s_lcd, 113);
    s_band_seen[b] = true;
}

static void check_extended(void)
{
    char label[8];
    label_of(s_lcd, label);
    if (!strncmp(label, "Ch1-", 4) || !strncmp(label, "Ch ", 3)) {
        bool ext = !strncmp(label, EXT_LABEL, strlen(EXT_LABEL));
        if (ext && !s_extended) {
            ESP_LOGW(TAG, "888 joined the iCON to us as channels 9-16: iCON needs a power cycle while we're away");
            mcu_log("--", NULL, 0, "888 joined the iCON to us (Ch1-16): the iCON is on 9-16");
        }
        s_extended = ext;
    }
}

/* ---------------------------------------------------------------- away / replug */

static void away_task(void *arg)
{
    int secs = (int)(intptr_t)arg;
    char note[96];
    xSemaphoreTake(s_back, 0);                         /* clear an old /back */
    usb_icon_disconnect();
    snprintf(note, sizeof note, "off the 888 for %d s so the iCON can reconnect first (%s)", secs, s_away_why);
    mcu_log("--", NULL, 0, note);
    xSemaphoreTake(s_back, pdMS_TO_TICKS(secs * 1000));
    usb_icon_connect();
    xSemaphoreTake(s_lock, portMAX_DELAY);
    memset(s_lcd + 56, ' ', 7);                        /* an old "Ch1-16" isn't news: wait for the 888's */
    s_extended = false;
    s_away_until = 0;
    xSemaphoreGive(s_lock);
    mcu_log("--", NULL, 0, "back on the 888");
    vTaskDelete(NULL);
}

static void go_away(int secs, const char *why)
{
    if (s_away_until > now_s()) return;
    s_away_until = now_s() + secs;
    s_away_why = why;
    xTaskCreate(away_task, "away", 3072, (void *)(intptr_t)secs, 5, NULL);
}

static void replug_task(void *arg)
{
    usb_icon_disconnect();
    vTaskDelay(pdMS_TO_TICKS(1500));
    usb_icon_connect();
    mcu_log("--", NULL, 0, "re-plugged so the recorder reconnects");
    vTaskDelete(NULL);
}

/* The iCON dropping off the 888 makes it rewrite our mixer label ("Ch1-8", or "Ch") ~20 s before the iCON
 * reconnects; if we're still there then, the iCON lands on 9-16. Called with s_lock held. */
static void check_drop(const uint8_t *msg, size_t len)
{
    static const uint8_t hdr[] = {0xF0, 0x00, 0x00, 0x66, 0x14, 0x12, 0x38};
    if (len < 10 || memcmp(msg, hdr, sizeof hdr)) return;
    const char *t = (const char *)msg + 7;
    size_t tl = len - 8;
    if (tl < 2 || strncmp(t, "Ch", 2)) return;
    if (tl >= 3 && t[2] == ' ') return;                /* "Ch 1": our channel screen, not the mixer label */
    if (tl >= strlen(EXT_LABEL) && !strncmp(t, EXT_LABEL, strlen(EXT_LABEL))) return;  /* too late by then */
    double now = now_s();
    if (now - s_ours_t < 4 || now - s_drop_last < DROP_AWAY + 10 || s_away_until > now) return;
    s_drop_last = now;
    mcu_log("--", NULL, 0, "888 redrew our mixer label without us: the iCON probably dropped off");
    go_away(DROP_AWAY, "drop");
}

/* ---------------------------------------------------------------- incoming messages */

static const uint8_t MCU_HDR[] = {0xF0, 0x00, 0x00, 0x66, 0x14};
static const uint8_t MCU_SERIAL[] = {'E', 'Q', '8', 'E', 'S', 'P', '1'};

static void handshake(const uint8_t *m, size_t len)
{
    if (len < 7 || memcmp(m, MCU_HDR, 5)) return;
    uint8_t r[32];
    size_t n = 0;
    memcpy(r, MCU_HDR, 5);
    n = 5;
    if (m[5] == 0x00) {                                /* device query: 01 + serial + challenge */
        s_queries++;
        r[n++] = 0x01;
        memcpy(r + n, MCU_SERIAL, 7); n += 7;
        r[n++] = 1; r[n++] = 2; r[n++] = 3; r[n++] = 4;
    } else if (m[5] == 0x02) {                         /* host's reply: accept it, confirm with 03 + serial */
        s_handshakes++;
        r[n++] = 0x03;
        memcpy(r + n, MCU_SERIAL, 7); n += 7;
    } else if (m[5] == 0x13) {                         /* firmware version */
        r[n++] = 0x14;
        memcpy(r + n, "V2.19", 5); n += 5;
    } else {
        return;
    }
    r[n++] = 0xF7;
    send_midi(r, n);
    mcu_log("->", r, n, "MCU handshake reply");
}

static void on_message(const uint8_t *m, size_t len)
{
    char note[80] = "";
    s_in_msgs++;
    /* A SysEx from the 888 that doesn't start with the Mackie header lost bytes on the way in. */
    bool garbled = len >= 5 && m[0] == 0xF0 && memcmp(m, MCU_HDR, 5);
    if (garbled) s_garbled++;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (len == 3 && m[0] == 0x90 && m[1] >= 0x18 && m[1] <= 0x1F) s_sel[m[1] - 0x18] = m[2] > 0;
    else if (len == 3 && m[0] == 0x90 && m[1] >= 0x08 && m[1] <= 0x0F) s_solo[m[1] - 0x08] = m[2] > 0;
    else if (len > 7 && m[0] == 0xF0 && !memcmp(m, MCU_HDR, 5) && m[5] == 0x12) {
        int off = m[6], first = off;
        char was[8], now[8];
        label_of(s_lcd, was);
        for (size_t k = 7; k + 1 < len; k++, off++)
            if (off < 112) s_lcd[off] = (m[k] >= 32 && m[k] < 127) ? m[k] : ' ';
        label_of(s_lcd, now);
        if (strcmp(was, now)) s_band_fresh = false;                 /* channel number changed */
        else if (first < 112 && off > 91) s_band_fresh = true;      /* band label area redrawn */
        s_lcd_seen = true;
        int t = 0;
        for (size_t k = 7; k + 1 < len && t < 40; k++) note[t++] = (m[k] >= 32 && m[k] < 127) ? m[k] : '.';
        note[t] = 0;
    }
    check_extended();
    check_drop(m, len);
    snap();
    xSemaphoreGive(s_lock);
    /* Log display text and buttons/LEDs; skip the meters and knob rings (very frequent). */
    bool noisy = (m[0] & 0xF0) == 0xD0 || (m[0] & 0xF0) == 0xA0 || (m[0] == 0xB0 && len == 3 && (m[1] & 0xF0) == 0x30);
    if (!noisy) {
        char txt[96];
        if (note[0]) snprintf(txt, sizeof txt, "text='%.80s'", note);
        else if (garbled) snprintf(txt, sizeof txt, "start missing: a display update lost");
        else txt[0] = 0;
        mcu_log("<-", m, len, txt);
    }
    handshake(m, len);
}

/* MIDI stream parser (running status, SysEx), like eqlogger.Parser. */
static void usb_rx_task(void *arg)
{
    static uint8_t sysex[256];
    size_t sx = 0;
    bool in_sx = false;
    uint8_t msg[3], running = 0;
    size_t have = 0, need = 0;
    uint8_t buf[96];
    uint32_t odd_seen = 0;
    while (1) {
        uint8_t odd_pkt[4];
        uint32_t odd = usb_icon_odd(odd_pkt);
        if (odd != odd_seen) {
            char t[72];
            snprintf(t, sizeof t, "usb: skipped %lu reserved packet(s) (%lu so far), last %02X %02X %02X %02X",
                     (unsigned long)(odd - odd_seen), (unsigned long)odd, odd_pkt[0], odd_pkt[1], odd_pkt[2], odd_pkt[3]);
            mcu_log("--", NULL, 0, t);
            odd_seen = odd;
        }
        size_t n = usb_icon_read(buf, sizeof buf);
        if (!n) { usb_icon_wait(10); continue; }
        for (size_t i = 0; i < n; i++) {
            uint8_t b = buf[i];
            if (b >= 0xF8) continue;                    /* realtime */
            if (in_sx) {
                if (sx < sizeof sysex) sysex[sx++] = b;
                if (b == 0xF7) { in_sx = false; on_message(sysex, sx); }
                continue;
            }
            if (b == 0xF0) { in_sx = true; sx = 0; sysex[sx++] = b; continue; }
            if (b & 0x80) {
                running = b; have = 0; msg[have++] = b;
                uint8_t k = b & 0xF0;
                need = (k == 0xC0 || k == 0xD0) ? 2 : (b >= 0xF0 ? 1 : 3);
            } else {
                if (!running) continue;
                if (have == 0) msg[have++] = running;
                msg[have++] = b;
            }
            if (have >= need) { on_message(msg, have); have = 0; }
        }
    }
}

/* ---------------------------------------------------------------- band stepping */

static void scanner_task(void *arg)
{
    bool was_mounted = false;
    while (1) {
        vTaskDelay(pdMS_TO_TICKS(50));
        bool mounted = usb_icon_mounted();
        if (mounted != was_mounted) {
            was_mounted = mounted;
            mcu_log("--", NULL, 0, mounted ? "usb: connected to the 888" : "usb: disconnected from the 888");
        }
        xSemaphoreTake(s_lock, portMAX_DELAY);
        int before = band_of(s_lcd);
        bool on_eq = !strncmp(s_lcd + 56, "Ch ", 3) && before >= 0;
        xSemaphoreGive(s_lock);
        double now = now_s();
        if (!on_eq || !usb_icon_mounted() || now - s_page_t < 2.0 || s_away_until > now) continue;
        xSemaphoreTake(s_scan_lock, portMAX_DELAY);
        if (now_s() - s_page_t >= 2.0) {
            static const uint8_t down[] = {0x90, 0x26, 0x7F}, up[] = {0x90, 0x26, 0x00};
            /* Held 250 ms: exactly 100 ms presses were ignored about every other time (a band step every 0.95 s
               instead of 0.3 s, 2026-12-09); 30 ms taps always. The 888 answers within ~0.1 s of the press. */
            send_midi(down, 3);
            bool answered = false;
            for (int i = 0; i < 65; i++) {
                if (i == 25) send_midi(up, 3);
                vTaskDelay(pdMS_TO_TICKS(10));
                xSemaphoreTake(s_lock, portMAX_DELAY);
                int b = band_of(s_lcd);
                xSemaphoreGive(s_lock);
                if (b >= 0 && b != before) { answered = true; if (i >= 25) break; }
                if (answered && i >= 25) break;
            }
            if (answered) s_scan_ok++; else s_scan_miss++;
            vTaskDelay(pdMS_TO_TICKS(120));            /* let the new band's values arrive */
            /* In the events log while the page was recently busy (a step there can race the page's own band
               choice), and whenever the 888 didn't answer; otherwise only in the full log (one every ~0.5 s). */
            static const char *names[] = {"LF", "MF", "HF"};
            char note[80], lit[40];
            snprintf(note, sizeof note, "band step %s -> %s%s", before >= 0 ? names[before] : "?", lit_band(lit),
                     answered ? "" : " (no answer yet)");
            mcu_log(!answered || now_s() - s_page_t < 8.0 ? "--" : "  ", NULL, 0, note);
        }
        xSemaphoreGive(s_scan_lock);
    }
}

/* ---------------------------------------------------------------- HTTP */

static void json_str(char **p, char *end, const char *s, size_t n)
{
    *p += snprintf(*p, end - *p, "\"");
    for (size_t i = 0; i < n && *p < end - 3; i++) {
        char c = s[i];
        if (c == '"' || c == '\\') { *(*p)++ = '\\'; *(*p)++ = c; }
        else *(*p)++ = (c >= 32 && c < 127) ? c : ' ';
    }
    *p += snprintf(*p, end - *p, "\"");
}

static void json_tri(char **p, char *end, const int8_t *v)
{
    *p += snprintf(*p, end - *p, "[");
    for (int i = 0; i < 8; i++)
        *p += snprintf(*p, end - *p, "%s%s", i ? "," : "", v[i] < 0 ? "null" : v[i] ? "true" : "false");
    *p += snprintf(*p, end - *p, "]");
}

static bool query_has(httpd_req_t *req, const char *key, char *val, size_t vlen)
{
    char q[64];
    if (httpd_req_get_url_query_str(req, q, sizeof q) != ESP_OK) return false;
    return httpd_query_key_value(q, key, val, vlen) == ESP_OK;
}

esp_err_t mcu_status_handler(httpd_req_t *req)
{
    char v[8];
    if (query_has(req, "hold", v, sizeof v) && v[0] == '1') {
        /* the page is about to send: finish a band step in progress, then stop stepping */
        xSemaphoreTake(s_scan_lock, portMAX_DELAY);
        s_page_t = now_s();
        xSemaphoreGive(s_scan_lock);
    }
    static char body[1400];
    char *p = body, *end = body + sizeof body;
    double now = now_s(), left = s_away_until > now ? s_away_until - now : 0;
    uint8_t odd_pkt[4];
    xSemaphoreTake(s_lock, portMAX_DELAY);
    p += snprintf(p, end - p,
                  "{\"bridge\":\"esp32-s3\",\"device\":%s,\"in_msgs\":%lu,\"out_msgs\":%lu,\"handshakes\":%lu,\"queries\":%lu,\"scan_ok\":%lu,\"scan_miss\":%lu,\"garbled\":%lu,\"usb_odd\":%lu,"
                  "\"zscan\":true,\"extended\":%s,\"away_left\":%.1f,\"away_why\":\"%s\",\"uptime\":%.0f,\"reset\":\"%s\",\"clients\":%d,\"sel\":",
                  usb_icon_mounted() ? "\"usb\"" : "null", (unsigned long)s_in_msgs, (unsigned long)s_out_msgs,
                  (unsigned long)s_handshakes, (unsigned long)s_queries, (unsigned long)s_scan_ok, (unsigned long)s_scan_miss, (unsigned long)s_garbled, (unsigned long)usb_icon_odd(odd_pkt), s_extended ? "true" : "false", left, left > 0 ? s_away_why : "", now, g_reset_why, g_wifi_clients);
    json_tri(&p, end, s_sel);
    p += snprintf(p, end - p, ",\"solo\":");
    json_tri(&p, end, s_solo);
    p += snprintf(p, end - p, ",\"lcd\":");
    if (s_lcd_seen) json_str(&p, end, s_lcd, 112); else p += snprintf(p, end - p, "null");
    p += snprintf(p, end - p, ",\"bands\":{");
    if (s_bands_ch[0]) {
        json_str(&p, end, s_bands_ch, strlen(s_bands_ch));
        p += snprintf(p, end - p, ":{");
        bool first = true;
        for (int b = 0; b < 3; b++) {
            if (!s_band_seen[b]) continue;
            p += snprintf(p, end - p, "%s\"%d\":", first ? "" : ",", b);
            json_str(&p, end, s_bands[b], 112);
            first = false;
        }
        p += snprintf(p, end - p, "}");
    }
    p += snprintf(p, end - p, "}}");
    xSemaphoreGive(s_lock);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, body, p - body);
}

esp_err_t mcu_log_handler(httpd_req_t *req)
{
    char v[8];
    int n = 200;
    if (query_has(req, "n", v, sizeof v)) n = atoi(v);
    httpd_resp_set_type(req, "text/plain; charset=utf-8");
    httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
    static char line[LOG_LEN + 1];
    xSemaphoreTake(s_log_lock, portMAX_DELAY);
    bool ev = query_has(req, "ev", v, sizeof v) && v[0] == '1';
    char (*ring)[LOG_LEN] = ev ? s_ev : s_log;
    int size = ev ? EV_LINES : LOG_LINES, have = ev ? s_ev_count : s_log_count, head = ev ? s_ev_head : s_log_head;
    int count = have < n ? have : n;
    int start = (head - count + size) % size;
    xSemaphoreGive(s_log_lock);
    for (int i = 0; i < count; i++) {
        xSemaphoreTake(s_log_lock, portMAX_DELAY);
        snprintf(line, sizeof line, "%s\n", ring[(start + i) % size]);
        xSemaphoreGive(s_log_lock);
        if (httpd_resp_send_chunk(req, line, HTTPD_RESP_USE_STRLEN) != ESP_OK) return ESP_FAIL;
    }
    return httpd_resp_send_chunk(req, NULL, 0);
}

static esp_err_t reply(httpd_req_t *req, const char *status, const char *text)
{
    httpd_resp_set_status(req, status);
    httpd_resp_set_type(req, "text/plain");
    httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
    return httpd_resp_sendstr(req, text);
}

static void sent_note(const uint8_t *d, size_t n)
{
    char note[72], lit[40];
    snprintf(note, sizeof note, "sent via /send (888 on %s)", lit_band(lit));
    mcu_log("->", d, n, note);
}

/* Hex bytes, optionally with W<ms> waits between them: a whole press, band step or knob turn in one request.
   Text after '#' is a note from the page, logged as it arrives (a note alone is fine). */
esp_err_t mcu_send_handler(httpd_req_t *req)
{
    char body[1024];
    int len = req->content_len < (int)sizeof body - 1 ? req->content_len : (int)sizeof body - 1, got = 0;
    while (got < len) {
        int r = httpd_req_recv(req, body + got, len - got);
        if (r <= 0) return reply(req, "400 Bad Request", "error: body\n");
        got += r;
    }
    body[got] = 0;
    /* "... # text": what the page meant by these bytes, for the events log (e.g. "LF gain +11 > 0"). */
    char *note = strchr(body, '#');
    if (note) {
        *note++ = 0;
        while (*note == ' ') note++;
        char line[128], lit[40];
        snprintf(line, sizeof line, "page: %.70s (888 on %s)", note, lit_band(lit));
        mcu_log("--", NULL, 0, line);
    }
    if (!usb_icon_mounted()) return reply(req, "400 Bad Request", "error: not connected to the recorder\n");
    s_page_t = now_s();
    uint8_t out[128];
    size_t n = 0;
    int sent = 0;
    for (char *tok = strtok(body, " ,\r\n\t"); tok; tok = strtok(NULL, " ,\r\n\t")) {
        if (tok[0] == 'W' || tok[0] == 'w') {
            if (n) { send_midi(out, n); sent_note(out, n); sent += n; n = 0; }
            int ms = atoi(tok + 1);
            vTaskDelay(pdMS_TO_TICKS(ms < 0 ? 0 : ms > 1000 ? 1000 : ms));
            continue;
        }
        char *e;
        long b = strtol(tok, &e, 16);
        if (*e || b < 0 || b > 255) return reply(req, "400 Bad Request", "error: bytes 00-FF\n");
        if (n < sizeof out) out[n++] = (uint8_t)b;
    }
    if (n) { send_midi(out, n); sent_note(out, n); sent += n; }
    s_page_t = now_s();
    if (!sent && !note) return reply(req, "400 Bad Request", "error: bytes 00-FF\n");
    return reply(req, "200 OK", "ok\n");
}

esp_err_t mcu_replug_handler(httpd_req_t *req)
{
    xTaskCreate(replug_task, "replug", 2048, NULL, 5, NULL);
    return reply(req, "200 OK", "ok\n");
}

esp_err_t mcu_away_handler(httpd_req_t *req)
{
    char v[8];
    int secs = 90;
    if (query_has(req, "s", v, sizeof v)) secs = atoi(v);
    if (secs < 10) secs = 10;
    if (secs > 600) secs = 600;
    if (s_away_until > now_s()) return reply(req, "200 OK", "already away\n");
    go_away(secs, "fix");
    return reply(req, "200 OK", "ok\n");
}

esp_err_t mcu_back_handler(httpd_req_t *req)
{
    xSemaphoreGive(s_back);
    return reply(req, "200 OK", "ok\n");
}

/* ---------------------------------------------------------------- start */

void mcu_start(void)
{
    s_lock = xSemaphoreCreateMutex();
    s_log_lock = xSemaphoreCreateMutex();
    s_scan_lock = xSemaphoreCreateMutex();
    s_back = xSemaphoreCreateBinary();
    memset(s_lcd, ' ', 112);
    memset(s_sel, -1, sizeof s_sel);
    memset(s_solo, -1, sizeof s_solo);
    mcu_log("--", NULL, 0, "eq8 esp32 start, ping reply off, MCU handshake on");
    usb_icon_init();
    xTaskCreate(usb_rx_task, "usb_rx", 4096, NULL, 8, NULL);
    xTaskCreate(scanner_task, "scan", 3072, NULL, 6, NULL);
}

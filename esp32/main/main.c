/*
 * 8-Series EQ box for ESP32-S3: the Pi Zero's job (zero/eqlogger.py) on a small board.
 *
 * USB (the board's "USB" port, to the 888's hub): looks like an iCON Platform M+ with its own serial (usb_icon.c).
 * Wi-Fi: its own hotspot (CONFIG_EQ8_AP_*, default "888 EQ" at http://10.42.0.1/), and optionally joins another
 * network as well for testing (CONFIG_EQ8_STA_*; then also http://eq8esp.local/).
 *
 *   GET  /              the EQ page (gzipped in flash, with window.EQ8_SELF=true)
 *   GET  /status        what the 888 shows us (same JSON as the Zero, plus "bridge":"esp32-s3", "away_left")
 *   GET  /log?n=200     recent messages
 *   POST /send          hex bytes with optional W<ms> waits
 *   POST /replug, /away?s=90, /back
 *   GET  /spectrum      spectrum of an 888 output, with a PCM1808 board fitted (spectrum.c)
 */
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "esp_log.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "nvs_flash.h"
#include "esp_http_server.h"
#include "esp_system.h"
#include "esp_mac.h"
#include "mcu.h"
#include "spectrum.h"

static const char *TAG = "eq8";

extern const uint8_t eq_html_gz_start[] asm("_binary_eq_html_gz_start");
extern const uint8_t eq_html_gz_end[] asm("_binary_eq_html_gz_end");

static esp_err_t index_handler(httpd_req_t *req)
{
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Content-Encoding", "gzip");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, (const char *)eq_html_gz_start, eq_html_gz_end - eq_html_gz_start);
}

static void start_http(void)
{
    httpd_handle_t server;
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.server_port = 80;
    cfg.max_uri_handlers = 12;
    cfg.lru_purge_enable = true;
    cfg.stack_size = 6144;
    cfg.max_open_sockets = 12;   /* Safari opens several connections; with 7 the oldest were closed mid-request */
    /* One server task: a /send with W<ms> waits holds up other requests meanwhile. The page sends and reads in
       turn anyway, so that's fine. */
    ESP_ERROR_CHECK(httpd_start(&server, &cfg));
    const httpd_uri_t uris[] = {
        { .uri = "/", .method = HTTP_GET, .handler = index_handler },
        { .uri = "/eq.html", .method = HTTP_GET, .handler = index_handler },
        { .uri = "/status", .method = HTTP_GET, .handler = mcu_status_handler },
        { .uri = "/log", .method = HTTP_GET, .handler = mcu_log_handler },
        { .uri = "/send", .method = HTTP_POST, .handler = mcu_send_handler },
        { .uri = "/replug", .method = HTTP_POST, .handler = mcu_replug_handler },
        { .uri = "/away", .method = HTTP_POST, .handler = mcu_away_handler },
        { .uri = "/back", .method = HTTP_POST, .handler = mcu_back_handler },
        { .uri = "/spectrum", .method = HTTP_GET, .handler = spectrum_handler },
    };
    for (size_t i = 0; i < sizeof uris / sizeof uris[0]; i++) httpd_register_uri_handler(server, &uris[i]);
    ESP_LOGI(TAG, "web server on port 80");
}

/* Tablets joining and leaving the hotspot go in the log, with the reason (802.11 reason code) when one leaves. */
static void on_ap(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    char line[80];
    if (id == WIFI_EVENT_AP_STACONNECTED) {
        wifi_event_ap_staconnected_t *e = data;
        g_wifi_clients++;
        snprintf(line, sizeof line, "wifi: " MACSTR " joined (%d on the hotspot)", MAC2STR(e->mac), g_wifi_clients);
    } else if (id == WIFI_EVENT_AP_STADISCONNECTED) {
        wifi_event_ap_stadisconnected_t *e = data;
        if (g_wifi_clients > 0) g_wifi_clients--;
        snprintf(line, sizeof line, "wifi: " MACSTR " left, reason %u (%d on the hotspot)", MAC2STR(e->mac), e->reason,
                 g_wifi_clients);
    } else return;
    ESP_LOGI(TAG, "%s", line);
    mcu_log("--", NULL, 0, line);
}

static void on_wifi(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) esp_wifi_connect();
    else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) esp_wifi_connect();
    else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *e = data;
        char line[80];
        snprintf(line, sizeof line, "joined %s as " IPSTR, CONFIG_EQ8_STA_SSID, IP2STR(&e->ip_info.ip));
        ESP_LOGI(TAG, "%s", line);
        mcu_log("--", NULL, 0, line);
    }
}

static void start_wifi(void)
{
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_t *ap = esp_netif_create_default_wifi_ap();
    esp_netif_ip_info_t ip = { 0 };
    ESP_ERROR_CHECK(esp_netif_str_to_ip4(CONFIG_EQ8_AP_IP, &ip.ip));
    ip.gw = ip.ip;
    esp_netif_set_ip4_addr(&ip.netmask, 255, 255, 255, 0);
    esp_netif_dhcps_stop(ap);
    ESP_ERROR_CHECK(esp_netif_set_ip_info(ap, &ip));
    esp_netif_dhcps_start(ap);

    esp_event_handler_register(WIFI_EVENT, WIFI_EVENT_AP_STACONNECTED, on_ap, NULL);
    esp_event_handler_register(WIFI_EVENT, WIFI_EVENT_AP_STADISCONNECTED, on_ap, NULL);
    bool sta = strlen(CONFIG_EQ8_STA_SSID) > 0;
    if (sta) {
        esp_netif_t *st = esp_netif_create_default_wifi_sta();
        esp_netif_set_hostname(st, "eq8esp");
        esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_wifi, NULL);
        esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_wifi, NULL);
    }

    wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&init));
    wifi_config_t wc = { 0 };
    strncpy((char *)wc.ap.ssid, CONFIG_EQ8_AP_SSID, sizeof wc.ap.ssid);
    wc.ap.ssid_len = strlen(CONFIG_EQ8_AP_SSID);
    strncpy((char *)wc.ap.password, CONFIG_EQ8_AP_PASSWORD, sizeof wc.ap.password);
    wc.ap.channel = CONFIG_EQ8_AP_CHANNEL;
    wc.ap.max_connection = 4;
    wc.ap.authmode = strlen(CONFIG_EQ8_AP_PASSWORD) >= 8 ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
    ESP_ERROR_CHECK(esp_wifi_set_mode(sta ? WIFI_MODE_APSTA : WIFI_MODE_AP));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &wc));
    if (sta) {
        wifi_config_t sc = { 0 };
        strncpy((char *)sc.sta.ssid, CONFIG_EQ8_STA_SSID, sizeof sc.sta.ssid);
        strncpy((char *)sc.sta.password, CONFIG_EQ8_STA_PASSWORD, sizeof sc.sta.password);
        ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &sc));
    }
    ESP_ERROR_CHECK(esp_wifi_start());
    esp_wifi_set_ps(WIFI_PS_NONE);  /* lower latency */
    ESP_LOGI(TAG, "hotspot \"%s\" on channel %d, http://%s/", CONFIG_EQ8_AP_SSID, CONFIG_EQ8_AP_CHANNEL, CONFIG_EQ8_AP_IP);
}

void app_main(void)
{
    esp_err_t r = nvs_flash_init();
    if (r == ESP_ERR_NVS_NO_FREE_PAGES || r == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        r = nvs_flash_init();
    }
    ESP_ERROR_CHECK(r);
    switch (esp_reset_reason()) {
    case ESP_RST_POWERON: g_reset_why = "power-on"; break;
    case ESP_RST_BROWNOUT: g_reset_why = "power-dip"; break;      /* supply sagged: the 888's hub, or the cable */
    case ESP_RST_PANIC: g_reset_why = "crash"; break;
    case ESP_RST_INT_WDT: case ESP_RST_TASK_WDT: case ESP_RST_WDT: g_reset_why = "watchdog"; break;
    case ESP_RST_SW: g_reset_why = "software"; break;
    case ESP_RST_USB: g_reset_why = "usb"; break;
    default: g_reset_why = "other"; break;
    }
    mcu_start();      /* USB first: the 888 asks within a second or two of seeing us */
    char line[48];
    snprintf(line, sizeof line, "started (%s)", g_reset_why);
    mcu_log("--", NULL, 0, line);
    start_wifi();
    spectrum_start();
    start_http();
}

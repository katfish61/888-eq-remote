/* What the Pi Zero's eqlogger.py does, for the ESP32: talk Mackie Control with the recorder, keep what it shows us,
 * step the EQ bands, step aside when the iCON drops, and log. main.c serves it over HTTP. */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_http_server.h"

void mcu_start(void);
/* HTTP handlers (same API as the Zero, port 80). */
esp_err_t mcu_status_handler(httpd_req_t *req);  /* GET /status[?hold=1] */
esp_err_t mcu_log_handler(httpd_req_t *req);     /* GET /log?n=200 */
esp_err_t mcu_send_handler(httpd_req_t *req);    /* POST /send  "90 26 7F W100 90 26 00" */
esp_err_t mcu_replug_handler(httpd_req_t *req);  /* POST /replug */
esp_err_t mcu_away_handler(httpd_req_t *req);    /* POST /away?s=90 */
esp_err_t mcu_back_handler(httpd_req_t *req);    /* POST /back */
void mcu_log(const char *tag, const uint8_t *data, size_t len, const char *note);

extern const char *g_reset_why;
extern int g_wifi_clients;

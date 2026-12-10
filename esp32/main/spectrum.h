#pragma once
#include "esp_http_server.h"

/* Spectrum of an 888 output through a PCM1808 ADC board (see spectrum.c). */
void spectrum_start(void);
esp_err_t spectrum_handler(httpd_req_t *req);

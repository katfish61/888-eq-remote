idf_component_register(
  SRCS "main.c" "mcu.c" "usb_icon.c" "spectrum.c"
  INCLUDE_DIRS "."
  REQUIRES esp_wifi esp_netif esp_event nvs_flash esp_http_server esp_timer esp_driver_i2s esp_driver_gpio esp_adc
  EMBED_FILES "www/eq.html.gz")

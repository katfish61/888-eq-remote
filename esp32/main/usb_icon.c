/*
 * USB device descriptors copied from the real iCON Platform M+ (captured 2026-12-02):
 * VID 0x1D03, PID 0x011C, bcdDevice 0x0100, full speed, manufacturer "iCON", product "Platform M+ V2.19",
 * one configuration: interface 0 Audio Control, interface 1 MIDI Streaming with one IN and one OUT endpoint.
 * The serial number is our own (CONFIG_EQ8_USB_SERIAL): with the real iCON's serial the 888 joined the two
 * controllers into one 16-channel surface and the iCON was stuck on 9-16 (2026-12-08).
 * bcdUSB 0x0200 like the Pi Zero's gadget, which the 888 accepts (the iCON itself reports 0x0110).
 */
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "esp_log.h"
#include "tinyusb.h"
#include "tusb.h"
#include "usb_icon.h"

static const char *TAG = "usb";
static SemaphoreHandle_t s_tx_lock;

static const tusb_desc_device_t s_device = {
    .bLength = sizeof(tusb_desc_device_t),
    .bDescriptorType = TUSB_DESC_DEVICE,
    .bcdUSB = 0x0200,
    .bDeviceClass = 0x00,               /* class per interface, like the iCON */
    .bDeviceSubClass = 0x00,
    .bDeviceProtocol = 0x00,
    .bMaxPacketSize0 = CFG_TUD_ENDPOINT0_SIZE,
    .idVendor = 0x1D03,                 /* iCON */
    .idProduct = 0x011C,                /* Platform M+ */
    .bcdDevice = 0x0100,
    .iManufacturer = 1,
    .iProduct = 2,
    .iSerialNumber = 3,
    .bNumConfigurations = 1,
};

#define CONFIG_TOTAL_LEN (TUD_CONFIG_DESC_LEN + TUD_MIDI_DESC_LEN)
#define EP_MIDI_OUT 0x01
#define EP_MIDI_IN 0x81

static const uint8_t s_config[] = {
    /* config 1, 2 interfaces, no string, total length, bus powered, 250 mA (as the Zero's gadget) */
    TUD_CONFIG_DESCRIPTOR(1, 2, 0, CONFIG_TOTAL_LEN, 0x00, 250),
    /* interface 0 (Audio Control) + 1 (MIDI Streaming), one jack each way, 64-byte bulk endpoints */
    TUD_MIDI_DESCRIPTOR(0, 0, EP_MIDI_OUT, EP_MIDI_IN, 64),
};

static const char *s_strings[] = {
    (const char[]){0x09, 0x04},         /* 0: English (US) */
    "iCON",                             /* 1: manufacturer */
    "Platform M+ V2.19",                /* 2: product */
    CONFIG_EQ8_USB_SERIAL,              /* 3: serial */
};

void usb_icon_init(void)
{
    s_tx_lock = xSemaphoreCreateMutex();
    const tinyusb_config_t cfg = {
        .device_descriptor = &s_device,
        .string_descriptor = s_strings,
        .string_descriptor_count = sizeof s_strings / sizeof s_strings[0],
        .external_phy = false,
        .configuration_descriptor = s_config,
        .self_powered = false,
    };
    ESP_ERROR_CHECK(tinyusb_driver_install(&cfg));
    ESP_LOGI(TAG, "USB MIDI device up as \"Platform M+ V2.19\", serial %s", CONFIG_EQ8_USB_SERIAL);
}

bool usb_icon_mounted(void) { return tud_mounted(); }

size_t usb_icon_read(uint8_t *buf, size_t len)
{
    if (!tud_midi_available()) return 0;
    return tud_midi_stream_read(buf, len);
}

void usb_icon_write(const uint8_t *data, size_t len)
{
    if (!tud_mounted()) return;
    xSemaphoreTake(s_tx_lock, portMAX_DELAY);
    size_t done = 0;
    for (int tries = 0; done < len && tries < 200; tries++) {
        uint32_t n = tud_midi_stream_write(0, data + done, len - done);
        done += n;
        if (done < len) vTaskDelay(1);  /* TX FIFO full: let the USB task send */
    }
    xSemaphoreGive(s_tx_lock);
}

void usb_icon_disconnect(void) { tud_disconnect(); }
void usb_icon_connect(void) { tud_connect(); }

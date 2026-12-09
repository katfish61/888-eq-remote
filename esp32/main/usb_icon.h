/* USB side: the board appears to the recorder as an iCON Platform M+ (USB MIDI, one port in and out). */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

void usb_icon_init(void);
bool usb_icon_mounted(void);
/* Bytes from the recorder (a raw MIDI stream; SysEx arrives whole across packets). Returns how many. */
size_t usb_icon_read(uint8_t *buf, size_t len);
/* Send complete MIDI messages to the recorder. */
void usb_icon_write(const uint8_t *data, size_t len);
/* Software unplug / plug back in (the recorder sees the controller go away and come back). */
void usb_icon_disconnect(void);
void usb_icon_connect(void);

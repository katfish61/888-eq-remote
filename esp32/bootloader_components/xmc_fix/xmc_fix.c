/*
 * Wraps the bootloader's XMC flash startup check. If the check fails on a chip that answers with
 * vendor 0x20 and memory type 0x70 (an XMC part the ESP-IDF 5.5 list doesn't include), it boots anyway:
 * the chip has answered its ID after the startup flow, so it's awake and working. Any other failure is
 * passed on unchanged.
 */
#include "esp_err.h"
#include "esp_log.h"
#include <stdint.h>
uint32_t bootloader_read_flash_id(void);   /* bootloader_support (header pulls in spi_flash) */

esp_err_t __real_bootloader_flash_xmc_startup(void);

esp_err_t __wrap_bootloader_flash_xmc_startup(void)
{
    esp_err_t r = __real_bootloader_flash_xmc_startup();
    if (r == ESP_OK) return r;
    uint32_t id = bootloader_read_flash_id();
    if (((id >> 16) & 0xff) == 0x20 && ((id >> 8) & 0xff) == 0x70) {
        ESP_EARLY_LOGW("xmc_fix", "flash ID %06x not in IDF's XMC list; booting anyway", (unsigned)id);
        return ESP_OK;
    }
    return r;
}

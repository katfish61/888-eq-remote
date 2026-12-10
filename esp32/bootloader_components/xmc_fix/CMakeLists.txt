# Bootloader-only component: lets boards whose flash reports ID 20 70 xx (seen on an ESP32-S3 N16R8 board)
# boot. ESP-IDF 5.5's XMC startup check only accepts 20 40/41/50 xx and reboots forever on these.
idf_component_register(SRCS "xmc_fix.c" REQUIRES bootloader_support)
target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=bootloader_flash_xmc_startup" "-u __wrap_bootloader_flash_xmc_startup")

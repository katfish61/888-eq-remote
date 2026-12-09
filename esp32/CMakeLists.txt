# 8-Series EQ box for ESP32-S3 (ESP-IDF): the Pi Zero's job (zero/eqlogger.py) on a small board. See README.md.
cmake_minimum_required(VERSION 3.16)
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(eq8_esp32)
# Gzip the EQ page (../zero/web/eq.html) into main/www/ for embedding. execute_process only runs when CMake
# configures, so reconfigure whenever the page or the script changes.
execute_process(
  COMMAND ${PYTHON} ${CMAKE_CURRENT_LIST_DIR}/tools/prepare_page.py
  RESULT_VARIABLE prep_result)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
  ${CMAKE_CURRENT_LIST_DIR}/../zero/web/eq.html ${CMAKE_CURRENT_LIST_DIR}/tools/prepare_page.py)
if(NOT prep_result EQUAL 0)
  message(FATAL_ERROR "tools/prepare_page.py failed")
endif()

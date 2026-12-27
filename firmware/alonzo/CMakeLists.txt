# SPDX-License-Identifier: GPL-2.0-or-later

cmake_minimum_required(VERSION 3.20.0)

list(APPEND BOARD_ROOT ${CMAKE_CURRENT_SOURCE_DIR}/../../bsp/zephyr)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(animula_alonzo_app)

add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../../vos/zephyr
                 ${CMAKE_BINARY_DIR}/animula_vos_zephyr)

target_sources(app PRIVATE
  src/main.c
  src/ble_frame.c
  src/listener.c
  src/usb_mode.c
)
target_include_directories(app PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/../..
  ${CMAKE_CURRENT_SOURCE_DIR}/../../core
  ${CMAKE_CURRENT_SOURCE_DIR}/../../vos
)
target_link_libraries(app PRIVATE animula_ng)

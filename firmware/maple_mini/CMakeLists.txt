# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2027
#     "Mu Lei" known as "NalaGinrut" <roy@hardenedlinux.org>

cmake_minimum_required(VERSION 3.20.0)

list(APPEND BOARD_ROOT ${CMAKE_CURRENT_SOURCE_DIR}/../../bsp/zephyr)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(animula_maple_mini_app)

add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../../vos/zephyr
                 ${CMAKE_BINARY_DIR}/animula_vos_zephyr)

target_sources(app PRIVATE
  src/main.c
  ../alonzo/src/ble_frame.c
)
target_include_directories(app PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/../..
  ${CMAKE_CURRENT_SOURCE_DIR}/../../core
  ${CMAKE_CURRENT_SOURCE_DIR}/../../vos
  ${CMAKE_CURRENT_SOURCE_DIR}/../alonzo/src
)
target_link_libraries(app PRIVATE animula_ng kernel)

# SPDX-License-Identifier: GPL-2.0-or-later
#
# FR8016HA BLE GATT bridge firmware (built against FR801xH-SDK submodule).
#
# Usage:
#   make [FR801XH_SDK=/path/to/FR801xH-SDK] \
#        [GNU_INSTALL_ROOT=/path/to/arm-gcc/bin/] \
#        [GNU_PREFIX=arm-none-eabi]

FR801XH_SDK ?= $(CURDIR)/FR801xH-SDK
ifeq ($(wildcard $(FR801XH_SDK)/components/ble/library/libfr8010h_stack.a),)
$(error FR801xH-SDK not found at $(FR801XH_SDK); run 'git submodule update --init firmware/fr8016/FR801xH-SDK')
endif

PROJECT_NAME     := alonzo_ble
TARGETS          := ble
OUTPUT_DIRECTORY ?= ../../build/alonzo/ble

SDK_ROOT      := $(FR801XH_SDK)
PROJ_DIR      := .
LINKER_SCRIPT := ldscript.ld

GNU_INSTALL_ROOT ?=
GNU_PREFIX       ?= arm-none-eabi

SRC_FILES += \
  $(PROJ_DIR)/proj_main.c \
  $(PROJ_DIR)/alonzo_gatt.c \
  ../alonzo/src/ble_frame.c \
  $(SDK_ROOT)/components/driver/driver_pmu.c \
  $(SDK_ROOT)/components/driver/driver_keyscan.c \
  $(SDK_ROOT)/components/driver/driver_pmu_qdec.c \
  $(SDK_ROOT)/components/driver/driver_rtc.c \
  $(SDK_ROOT)/components/driver/driver_wdt.c \
  $(SDK_ROOT)/components/driver/driver_uart.c \
  $(SDK_ROOT)/components/driver/driver_efuse.c \
  $(SDK_ROOT)/components/modules/platform/source/exception_handlers.c \
  $(PROJ_DIR)/app_boot_vectors.c \
  $(SDK_ROOT)/components/modules/patch/patch.c

INC_FOLDERS += \
  $(PROJ_DIR) \
  ../alonzo/src \
  $(SDK_ROOT)/components/ble/include \
  $(SDK_ROOT)/components/ble/include/gap \
  $(SDK_ROOT)/components/ble/include/gatt \
  $(SDK_ROOT)/components/driver/include \
  $(SDK_ROOT)/components/modules/os/include \
  $(SDK_ROOT)/components/modules/sys/include \
  $(SDK_ROOT)/components/modules/platform/include \
  $(SDK_ROOT)/components/modules/platform/source \
  $(SDK_ROOT)/components/modules/common/include \
  $(SDK_ROOT)/components/modules/lowpow/include

LIB_FILES += -lfr8010h_stack

OPT = -Os -g

CFLAGS += $(OPT)
CFLAGS += -mcpu=cortex-m3
CFLAGS += -mthumb
CFLAGS += -ffunction-sections -fdata-sections
CFLAGS += -fmessage-length=0 -fsigned-char
CFLAGS += -std=gnu11

ASMFLAGS += -g3
ASMFLAGS += -mcpu=cortex-m3
ASMFLAGS += -mthumb

LDFLAGS += $(OPT)
LDFLAGS += -mthumb
LDFLAGS += -mcpu=cortex-m3
LDFLAGS += -T$(LINKER_SCRIPT) -L$(SDK_ROOT)/components/ble/library
LDFLAGS += $(SDK_ROOT)/components/ble/library/syscall_gcc.txt
LDFLAGS += -Wl,--gc-sections

TEMPLATE_PATH := $(SDK_ROOT)/components/toolchain/gcc

include $(TEMPLATE_PATH)/Makefile.common

$(foreach target, $(TARGETS), $(call define_target, $(target)))

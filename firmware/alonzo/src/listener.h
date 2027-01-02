/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Copyright (C) 2026
 *     "Mu Lei" known as "NalaGinrut" <roy@hardenedlinux.org>
 *
 * Animula-NG is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published
 * by the Free Software Foundation, either version 2 of the License,
 * or (at your option) any later version.
 *
 * Animula-NG is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <http://www.gnu.org/licenses/>.
 */
/*
 * Alonzo S-expression Lisp Listener command parser.
 *
 * Accepts flat S-expressions `(cmd arg ...)` and Guile-style shorthand
 * `,cmd arg ...`. Pure C11, bounded loops, zero dynamic allocation.
 */
#ifndef ALONZO_LISTENER_H
#define ALONZO_LISTENER_H

#include "ble_frame.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define ALONZO_LISTENER_LINE_MAX 192u

typedef enum
{
  ALONZO_CMD_EMPTY = 0,
  ALONZO_CMD_HELP = 1,
  ALONZO_CMD_LS = 2,
  ALONZO_CMD_RUN = 3,
  ALONZO_CMD_BOOT = 4,
  ALONZO_CMD_RM = 5,
  ALONZO_CMD_INFO = 6,
  ALONZO_CMD_GC = 7,
  ALONZO_CMD_GC_STATS = 8,
  ALONZO_CMD_LED = 9,
  ALONZO_CMD_RESET = 10,
  ALONZO_CMD_USB_DISK = 11,
  ALONZO_CMD_SD_DIAG = 12,
  ALONZO_CMD_CAT = 13,
  ALONZO_CMD_GC_BENCH = 14,
  ALONZO_CMD_GC_STEP_BENCH = 15,
  ALONZO_CMD_ERROR = 16
} alonzo_cmd_kind;

typedef enum
{
  ALONZO_LED_RED = 0,
  ALONZO_LED_GREEN = 1,
  ALONZO_LED_BLUE = 2,
  ALONZO_LED_WHITE = 3
} alonzo_led_color;

typedef struct
{
  alonzo_cmd_kind kind;
  bool run_builtin;
  alonzo_led_color led_color;
  bool led_on;
  bool usb_disk_on;
  uint8_t arg_len;
  uint8_t arg[ALONZO_XFER_NAME_MAX + 1u];
} alonzo_cmd;

bool alonzo_listener_parse (const uint8_t *line, size_t len, alonzo_cmd *out);

#endif /* ALONZO_LISTENER_H */

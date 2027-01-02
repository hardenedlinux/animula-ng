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
 * Rootless BlueZ (system D-Bus) BLE transport helper for animula-cli.
 * Loaded lazily by GNU Guile via (system foreign) FFI.
 */
#ifndef ANIMULA_BLE_H
#define ANIMULA_BLE_H

#include <stddef.h>
#include <stdint.h>

#define ANIMULA_BLE_CHAN_TX 1
#define ANIMULA_BLE_CHAN_XFER 2

const char *animula_ble_last_error (void);

int animula_ble_scan (int timeout_ms, int show_all, char *out_buf,
                      size_t out_cap);

void *animula_ble_connect (const char *addr, int timeout_ms);
int animula_ble_read_info (void *ctx, uint8_t *out_buf, size_t out_cap);
int animula_ble_write_console (void *ctx, const uint8_t *buf, size_t len);
int animula_ble_write_xfer (void *ctx, const uint8_t *buf, size_t len);
int animula_ble_poll (void *ctx, int timeout_ms, int *out_chan,
                      uint8_t *out_buf, size_t out_cap);
int animula_ble_disconnect (void *ctx);
void animula_ble_close (void *ctx);

int animula_ble_disconnect_addr (const char *addr);

#endif /* ANIMULA_BLE_H */

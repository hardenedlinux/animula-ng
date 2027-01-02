/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Copyright (C) 2026-2027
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
 * Zephyr-specific host helpers complementing vos/vos.h (keeps vos/vos.h
 * unchanged and core/ free of RTOS details).
 */
#ifndef ANIMULA_VOS_ZEPHYR_H
#define ANIMULA_VOS_ZEPHYR_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

void vos_zephyr_pool_stats (size_t *used, size_t *peak);
void vos_zephyr_tx_capture_begin (uint8_t *buf, size_t cap);
size_t vos_zephyr_tx_capture_end (void);
void vos_zephyr_set_tx_stream_hook (void (*cb) (const uint8_t *buf, size_t len,
                                                void *ctx),
                                    void *ctx);
void vos_zephyr_set_led_hook (void (*cb) (uint32_t pin));
void vos_zephyr_set_fs_mount_hook (bool (*ensure_fn) (void));
void vos_zephyr_set_link_tx_hook (int32_t (*cb) (const uint8_t *buf,
                                                 size_t len));
int32_t vos_zephyr_link_rx_push (const uint8_t *buf, size_t len);

#endif /* ANIMULA_VOS_ZEPHYR_H */

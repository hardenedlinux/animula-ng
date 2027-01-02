/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Zephyr-specific host helpers complementing vos/vos.h (keeps vos/vos.h
 * unchanged and core/ free of RTOS details).
 */
#ifndef ANIMULA_VOS_ZEPHYR_H
#define ANIMULA_VOS_ZEPHYR_H

#include <stddef.h>
#include <stdint.h>

void vos_zephyr_pool_stats (size_t *used, size_t *peak);
void vos_zephyr_tx_capture_begin (uint8_t *buf, size_t cap);
size_t vos_zephyr_tx_capture_end (void);
void vos_zephyr_set_tx_stream_hook (void (*cb) (const uint8_t *buf, size_t len,
                                                void *ctx),
                                    void *ctx);
void vos_zephyr_set_led_hook (void (*cb) (uint32_t pin));
void vos_zephyr_set_link_tx_hook (int32_t (*cb) (const uint8_t *buf,
                                                 size_t len));
int32_t vos_zephyr_link_rx_push (const uint8_t *buf, size_t len);

#endif /* ANIMULA_VOS_ZEPHYR_H */

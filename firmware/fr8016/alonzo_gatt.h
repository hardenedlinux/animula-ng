/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Animula Link BLE GATT service for Alonzo's FR8016HA co-processor.
 *
 * Service UUID (128-bit): a1000001-414e-494d-554c-410000000001
 *   Console TX  (Notify):       a1000002-414e-494d-554c-410000000001
 *   Console RX  (Write):        a1000003-414e-494d-554c-410000000001
 *   Transfer    (Write/Notify): a1000004-414e-494d-554c-410000000001
 *   Device Info (Read):         a1000005-414e-494d-554c-410000000001
 */
#ifndef ALONZO_GATT_H
#define ALONZO_GATT_H

#include "ble_frame.h"

#include <stdbool.h>
#include <stdint.h>

#define ALONZO_BLE_VERSION "0.6.1"

/* Little-endian 128-bit UUID bytes for advertising & GATT table. */
#define ALONZO_UUID_SVC_BYTES                                               \
  {                                                                         \
    0x01, 0x00, 0x00, 0x00, 0x00, 0x41, 0x4c, 0x55, 0x4d, 0x49, 0x4e, 0x41, \
      0x01, 0x00, 0x00, 0xa1                                                \
  }

void alonzo_gatt_add_service (void);
void alonzo_gatt_set_connected (uint8_t conidx);
void alonzo_gatt_set_disconnected (void);
bool alonzo_gatt_is_connected (void);
void alonzo_gatt_set_mtu (uint16_t mtu);
void alonzo_gatt_on_stm32_frame (const alonzo_frame *f);
void alonzo_gatt_uart_send_bytes (const uint8_t *buf, uint16_t len);

#endif /* ALONZO_GATT_H */

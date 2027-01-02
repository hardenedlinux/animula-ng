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
 * Alonzo unified binary frame codec (USB CDC ACM and BLE USART2).
 *
 * Wire format:
 *   [0]      0xA1  magic byte 0
 *   [1]      0x5A  magic byte 1
 *   [2]      TYPE  frame type
 *   [3]      SEQ   sequence number (u8)
 *   [4..5]   LEN   little-endian payload length (0..240)
 *   [6..]    DATA  payload (LEN bytes)
 *   [6+LEN]  CRC16 little-endian CCITT-FALSE over TYPE || SEQ || LEN || DATA
 *
 * Pure C11: zero dynamic allocation, zero function pointers, zero recursion.
 */
#ifndef ALONZO_BLE_FRAME_H
#define ALONZO_BLE_FRAME_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define ALONZO_FRAME_MAGIC0 0xA1u
#define ALONZO_FRAME_MAGIC1 0x5Au
#define ALONZO_FRAME_HDR_BYTES 6u
#define ALONZO_FRAME_CRC_BYTES 2u
#define ALONZO_FRAME_MAX_PAYLOAD 240u
#define ALONZO_FRAME_MAX_WIRE \
  (ALONZO_FRAME_HDR_BYTES + ALONZO_FRAME_MAX_PAYLOAD + ALONZO_FRAME_CRC_BYTES)

#define ALONZO_XFER_NAME_MAX 32u
#define ALONZO_XFER_MAX_LEF_BYTES 16384u
#define ALONZO_XFER_MAX_FW_BYTES 393216u

/* Frame types */
#define ALONZO_FT_CONSOLE_TX 0x01u
#define ALONZO_FT_CONSOLE_RX 0x02u
#define ALONZO_FT_LINK_STATE 0x03u
#define ALONZO_FT_XFER_BEGIN 0x10u
#define ALONZO_FT_XFER_DATA 0x11u
#define ALONZO_FT_XFER_END 0x12u
#define ALONZO_FT_XFER_ABORT 0x13u
#define ALONZO_FT_PUBSUB 0x20u
#define ALONZO_FT_ACK 0x80u
#define ALONZO_FT_NAK 0x81u

/* XFER_BEGIN kinds */
#define ALONZO_XFER_LEF_SD 0u
#define ALONZO_XFER_FIRMWARE 1u
#define ALONZO_XFER_LEF_RAM 2u

typedef enum
{
  ALONZO_FRAME_NEED_MORE = 0,
  ALONZO_FRAME_READY = 1,
  ALONZO_FRAME_PLAIN_BYTE = 2,
  ALONZO_FRAME_ERR_LEN = 3,
  ALONZO_FRAME_ERR_CRC = 4
} alonzo_frame_rc;

typedef enum
{
  ALONZO_RX_IDLE = 0,
  ALONZO_RX_MAGIC1 = 1,
  ALONZO_RX_TYPE = 2,
  ALONZO_RX_SEQ = 3,
  ALONZO_RX_LEN_LO = 4,
  ALONZO_RX_LEN_HI = 5,
  ALONZO_RX_PAYLOAD = 6,
  ALONZO_RX_CRC_LO = 7,
  ALONZO_RX_CRC_HI = 8
} alonzo_rx_state;

typedef struct
{
  uint8_t type;
  uint8_t seq;
  uint16_t len;
  uint8_t payload[ALONZO_FRAME_MAX_PAYLOAD];
} alonzo_frame;

typedef struct
{
  alonzo_rx_state state;
  uint16_t pos;
  uint8_t crc_lo;
  uint8_t len_lo;
  alonzo_frame frame;
} alonzo_frame_rx;

typedef struct
{
  uint8_t kind;
  uint32_t total_size;
  uint8_t name_len;
  uint8_t name[ALONZO_XFER_NAME_MAX + 1u];
} alonzo_xfer_begin_info;

typedef struct
{
  uint32_t offset;
  const uint8_t *data;
  uint16_t data_len;
} alonzo_xfer_data_info;

typedef struct
{
  uint32_t crc32;
} alonzo_xfer_end_info;

uint16_t alonzo_crc16 (const uint8_t *buf, size_t len);
uint32_t alonzo_crc32_update (uint32_t crc, const uint8_t *buf, size_t len);

void alonzo_frame_rx_init (alonzo_frame_rx *rx);
alonzo_frame_rc alonzo_frame_rx_feed (alonzo_frame_rx *rx, uint8_t byte);

size_t alonzo_frame_encode (uint8_t out[ALONZO_FRAME_MAX_WIRE], uint8_t type,
                            uint8_t seq, const uint8_t *payload, uint16_t len);

bool alonzo_valid_filename (const uint8_t *name, uint8_t len);

bool alonzo_parse_xfer_begin (const alonzo_frame *f,
                              alonzo_xfer_begin_info *out);
bool alonzo_parse_xfer_data (const alonzo_frame *f, alonzo_xfer_data_info *out);
bool alonzo_parse_xfer_end (const alonzo_frame *f, alonzo_xfer_end_info *out);

#endif /* ALONZO_BLE_FRAME_H */

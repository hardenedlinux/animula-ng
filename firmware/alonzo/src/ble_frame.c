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
 * Alonzo unified binary frame codec (pure C11, bounded loops, no alloc).
 */
#include "ble_frame.h"

static uint16_t crc16_step (uint16_t crc, uint8_t byte)
{
  uint32_t bit;

  crc = (uint16_t)(crc ^ (uint16_t)((uint16_t)byte << 8u));
  for (bit = 0u; bit < 8u; bit++)
  {
    if ((crc & 0x8000u) != 0u)
      crc = (uint16_t)((uint16_t)(crc << 1u) ^ 0x1021u);
    else
      crc = (uint16_t)(crc << 1u);
  }
  return crc;
}

uint16_t alonzo_crc16 (const uint8_t *buf, size_t len)
{
  uint16_t crc = 0xFFFFu;
  size_t i;

  if (buf == NULL || len == 0u)
    return crc;

  for (i = 0u; i < len; i++)
    crc = crc16_step (crc, buf[i]);
  return crc;
}

static uint16_t frame_crc16 (const alonzo_frame *f)
{
  uint16_t crc = 0xFFFFu;
  uint16_t i;
  uint16_t len;

  crc = crc16_step (crc, f->type);
  crc = crc16_step (crc, f->seq);
  crc = crc16_step (crc, (uint8_t)(f->len & 0xFFu));
  crc = crc16_step (crc, (uint8_t)((f->len >> 8u) & 0xFFu));

  len = f->len;
  if (len > ALONZO_FRAME_MAX_PAYLOAD)
    len = ALONZO_FRAME_MAX_PAYLOAD;

  for (i = 0u; i < len; i++)
    crc = crc16_step (crc, f->payload[i]);
  return crc;
}

uint32_t alonzo_crc32_update (uint32_t crc, const uint8_t *buf, size_t len)
{
  size_t i;
  uint32_t bit;

  if (buf == NULL || len == 0u)
    return crc;

  for (i = 0u; i < len; i++)
  {
    crc ^= (uint32_t)buf[i];
    for (bit = 0u; bit < 8u; bit++)
    {
      if ((crc & 1u) != 0u)
        crc = (crc >> 1u) ^ 0xEDB88320u;
      else
        crc >>= 1u;
    }
  }
  return crc;
}

void alonzo_frame_rx_init (alonzo_frame_rx *rx)
{
  if (rx == NULL)
    return;

  *rx = (alonzo_frame_rx){0};
}

alonzo_frame_rc alonzo_frame_rx_feed (alonzo_frame_rx *rx, uint8_t byte)
{
  if (rx == NULL)
    return ALONZO_FRAME_ERR_LEN;

  switch (rx->state)
  {
  case ALONZO_RX_IDLE:
    if (byte == ALONZO_FRAME_MAGIC0)
    {
      rx->state = ALONZO_RX_MAGIC1;
      return ALONZO_FRAME_NEED_MORE;
    }
    return ALONZO_FRAME_PLAIN_BYTE;

  case ALONZO_RX_MAGIC1:
    if (byte == ALONZO_FRAME_MAGIC1)
    {
      rx->state = ALONZO_RX_TYPE;
      return ALONZO_FRAME_NEED_MORE;
    }
    if (byte == ALONZO_FRAME_MAGIC0)
      return ALONZO_FRAME_NEED_MORE;
    rx->state = ALONZO_RX_IDLE;
    return ALONZO_FRAME_PLAIN_BYTE;

  case ALONZO_RX_TYPE:
    rx->frame.type = byte;
    rx->state = ALONZO_RX_SEQ;
    return ALONZO_FRAME_NEED_MORE;

  case ALONZO_RX_SEQ:
    rx->frame.seq = byte;
    rx->state = ALONZO_RX_LEN_LO;
    return ALONZO_FRAME_NEED_MORE;

  case ALONZO_RX_LEN_LO:
    rx->len_lo = byte;
    rx->state = ALONZO_RX_LEN_HI;
    return ALONZO_FRAME_NEED_MORE;

  case ALONZO_RX_LEN_HI:
  {
    uint16_t len = (uint16_t)((uint16_t)rx->len_lo | ((uint16_t)byte << 8u));
    if (len > ALONZO_FRAME_MAX_PAYLOAD)
    {
      rx->state = ALONZO_RX_IDLE;
      rx->frame.len = 0u;
      rx->pos = 0u;
      return ALONZO_FRAME_ERR_LEN;
    }
    rx->frame.len = len;
    rx->pos = 0u;
    rx->state = (len == 0u) ? ALONZO_RX_CRC_LO : ALONZO_RX_PAYLOAD;
    return ALONZO_FRAME_NEED_MORE;
  }

  case ALONZO_RX_PAYLOAD:
    if (rx->pos >= rx->frame.len || rx->pos >= ALONZO_FRAME_MAX_PAYLOAD)
    {
      rx->state = ALONZO_RX_IDLE;
      rx->pos = 0u;
      return ALONZO_FRAME_ERR_LEN;
    }
    rx->frame.payload[rx->pos] = byte;
    rx->pos = (uint16_t)(rx->pos + 1u);
    if (rx->pos >= rx->frame.len)
      rx->state = ALONZO_RX_CRC_LO;
    return ALONZO_FRAME_NEED_MORE;

  case ALONZO_RX_CRC_LO:
    rx->crc_lo = byte;
    rx->state = ALONZO_RX_CRC_HI;
    return ALONZO_FRAME_NEED_MORE;

  case ALONZO_RX_CRC_HI:
  {
    uint16_t got = (uint16_t)((uint16_t)rx->crc_lo | ((uint16_t)byte << 8u));
    uint16_t exp = frame_crc16 (&rx->frame);
    rx->state = ALONZO_RX_IDLE;
    rx->pos = 0u;
    if (got != exp)
      return ALONZO_FRAME_ERR_CRC;
    return ALONZO_FRAME_READY;
  }

  default:
    rx->state = ALONZO_RX_IDLE;
    rx->pos = 0u;
    return ALONZO_FRAME_ERR_LEN;
  }
}

size_t alonzo_frame_encode (uint8_t out[ALONZO_FRAME_MAX_WIRE], uint8_t type,
                            uint8_t seq, const uint8_t *payload, uint16_t len)
{
  uint16_t i;
  uint16_t crc;

  if (out == NULL || len > ALONZO_FRAME_MAX_PAYLOAD)
    return 0u;
  if (len > 0u && payload == NULL)
    return 0u;

  out[0] = ALONZO_FRAME_MAGIC0;
  out[1] = ALONZO_FRAME_MAGIC1;
  out[2] = type;
  out[3] = seq;
  out[4] = (uint8_t)(len & 0xFFu);
  out[5] = (uint8_t)((len >> 8u) & 0xFFu);

  for (i = 0u; i < len; i++)
    out[ALONZO_FRAME_HDR_BYTES + i] = payload[i];

  crc = alonzo_crc16 (&out[2], (size_t)4u + (size_t)len);
  out[ALONZO_FRAME_HDR_BYTES + len] = (uint8_t)(crc & 0xFFu);
  out[ALONZO_FRAME_HDR_BYTES + len + 1u] = (uint8_t)((crc >> 8u) & 0xFFu);
  return (size_t)ALONZO_FRAME_HDR_BYTES + (size_t)len
         + (size_t)ALONZO_FRAME_CRC_BYTES;
}

static bool is_name_char (uint8_t c)
{
  if (c >= (uint8_t)'A' && c <= (uint8_t)'Z')
    return true;
  if (c >= (uint8_t)'a' && c <= (uint8_t)'z')
    return true;
  if (c >= (uint8_t)'0' && c <= (uint8_t)'9')
    return true;
  if (c == (uint8_t)'_' || c == (uint8_t)'-' || c == (uint8_t)'.')
    return true;
  return false;
}

bool alonzo_valid_filename (const uint8_t *name, uint8_t len)
{
  uint8_t i;
  bool prev_dot = false;

  if (name == NULL || len == 0u || len > ALONZO_XFER_NAME_MAX)
    return false;
  if (name[0] == (uint8_t)'.')
    return false;

  for (i = 0u; i < len; i++)
  {
    uint8_t c = name[i];
    if (!is_name_char (c))
      return false;
    if (c == (uint8_t)'.' && prev_dot)
      return false;
    prev_dot = (c == (uint8_t)'.');
  }
  return true;
}

static uint32_t read_u32_le (const uint8_t *p)
{
  return (uint32_t)p[0] | ((uint32_t)p[1] << 8u) | ((uint32_t)p[2] << 16u)
         | ((uint32_t)p[3] << 24u);
}

bool alonzo_parse_xfer_begin (const alonzo_frame *f,
                              alonzo_xfer_begin_info *out)
{
  uint8_t kind;
  uint32_t total_size;
  uint8_t name_len;
  uint32_t max_size;
  uint8_t i;

  if (f == NULL || out == NULL)
    return false;
  if (f->len < 6u || f->len > ALONZO_FRAME_MAX_PAYLOAD)
    return false;

  kind = f->payload[0];
  total_size = read_u32_le (&f->payload[1]);
  name_len = f->payload[5];

  if (name_len > ALONZO_XFER_NAME_MAX)
    return false;
  if ((uint16_t)f->len != (uint16_t)(6u + (uint16_t)name_len))
    return false;

  if (kind == ALONZO_XFER_LEF_SD || kind == ALONZO_XFER_LEF_RAM)
    max_size = ALONZO_XFER_MAX_LEF_BYTES;
  else if (kind == ALONZO_XFER_FIRMWARE)
    max_size = ALONZO_XFER_MAX_FW_BYTES;
  else
    return false;

  if (total_size == 0u || total_size > max_size)
    return false;

  if (kind == ALONZO_XFER_LEF_RAM && name_len == 0u)
  {
    /* Ephemeral RAM .lef may omit a filename. */
  }
  else if (!alonzo_valid_filename (&f->payload[6], name_len))
  {
    return false;
  }

  out->kind = kind;
  out->total_size = total_size;
  out->name_len = name_len;
  for (i = 0u; i < name_len; i++)
    out->name[i] = f->payload[6u + i];
  out->name[name_len] = 0u;
  return true;
}

bool alonzo_parse_xfer_data (const alonzo_frame *f, alonzo_xfer_data_info *out)
{
  if (f == NULL || out == NULL)
    return false;
  if (f->len < 4u || f->len > ALONZO_FRAME_MAX_PAYLOAD)
    return false;

  out->offset = read_u32_le (&f->payload[0]);
  out->data = &f->payload[4];
  out->data_len = (uint16_t)(f->len - 4u);
  return true;
}

bool alonzo_parse_xfer_end (const alonzo_frame *f, alonzo_xfer_end_info *out)
{
  if (f == NULL || out == NULL)
    return false;
  if (f->len != 4u)
    return false;

  out->crc32 = read_u32_le (&f->payload[0]);
  return true;
}

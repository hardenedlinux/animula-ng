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
 * Animula Link BLE GATT service implementation on FR801xH-SDK.
 */
#include "alonzo_gatt.h"

#include "driver_uart.h"
#include "gap_api.h"
#include "gatt_api.h"
#include "gatt_sig_uuid.h"

#include <string.h>

#define ALONZO_MAX_DEVINFO 192u
#define ALONZO_DEFAULT_MTU 23u

#define ALONZO_UUID_CHAR_TX                                                 \
  {                                                                         \
    0x01, 0x00, 0x00, 0x00, 0x00, 0x41, 0x4c, 0x55, 0x4d, 0x49, 0x4e, 0x41, \
      0x02, 0x00, 0x00, 0xa1                                                \
  }
#define ALONZO_UUID_CHAR_RX                                                 \
  {                                                                         \
    0x01, 0x00, 0x00, 0x00, 0x00, 0x41, 0x4c, 0x55, 0x4d, 0x49, 0x4e, 0x41, \
      0x03, 0x00, 0x00, 0xa1                                                \
  }
#define ALONZO_UUID_CHAR_XFER                                               \
  {                                                                         \
    0x01, 0x00, 0x00, 0x00, 0x00, 0x41, 0x4c, 0x55, 0x4d, 0x49, 0x4e, 0x41, \
      0x04, 0x00, 0x00, 0xa1                                                \
  }
#define ALONZO_UUID_CHAR_INFO                                               \
  {                                                                         \
    0x01, 0x00, 0x00, 0x00, 0x00, 0x41, 0x4c, 0x55, 0x4d, 0x49, 0x4e, 0x41, \
      0x05, 0x00, 0x00, 0xa1                                                \
  }

enum
{
  IDX_SVC = 0,

  IDX_TX_DECL,
  IDX_TX_VAL,
  IDX_TX_CCCD,

  IDX_RX_DECL,
  IDX_RX_VAL,

  IDX_XFER_DECL,
  IDX_XFER_VAL,
  IDX_XFER_CCCD,

  IDX_INFO_DECL,
  IDX_INFO_VAL,

  IDX_NB
};

static const uint8_t g_svc_uuid[UUID_SIZE_16] = ALONZO_UUID_SVC_BYTES;

static uint8_t g_svc_id;
static bool g_connected;
static uint8_t g_conidx;
static uint16_t g_mtu = ALONZO_DEFAULT_MTU;
static uint8_t g_tx_cccd[2];
static uint8_t g_xfer_cccd[2];
static uint8_t g_rx_seq;
static uint8_t g_wire[ALONZO_FRAME_MAX_WIRE];

static uint8_t g_devinfo[ALONZO_MAX_DEVINFO]
  = "((board . alonzo) (ble . \"" ALONZO_BLE_VERSION "\"))";
static uint16_t g_devinfo_len
  = (uint16_t)(sizeof ("((board . alonzo) (ble . \"" ALONZO_BLE_VERSION "\"))")
               - 1u);

static gatt_service_t g_service;

static const gatt_attribute_t g_att_table[IDX_NB] = {
  [IDX_SVC] = {
    { UUID_SIZE_2, UUID16_ARR (GATT_PRIMARY_SERVICE_UUID) },
    GATT_PROP_READ,
    UUID_SIZE_16,
    (uint8_t *)g_svc_uuid,
  },

  [IDX_TX_DECL] = {
    { UUID_SIZE_2, UUID16_ARR (GATT_CHARACTER_UUID) },
    GATT_PROP_READ,
    0,
    NULL,
  },
  [IDX_TX_VAL] = {
    { UUID_SIZE_16, ALONZO_UUID_CHAR_TX },
    GATT_PROP_NOTI,
    ALONZO_FRAME_MAX_WIRE,
    NULL,
  },
  [IDX_TX_CCCD] = {
    { UUID_SIZE_2, UUID16_ARR (GATT_CLIENT_CHAR_CFG_UUID) },
    GATT_PROP_READ | GATT_PROP_WRITE,
    2,
    NULL,
  },

  [IDX_RX_DECL] = {
    { UUID_SIZE_2, UUID16_ARR (GATT_CHARACTER_UUID) },
    GATT_PROP_READ,
    0,
    NULL,
  },
  [IDX_RX_VAL] = {
    { UUID_SIZE_16, ALONZO_UUID_CHAR_RX },
    GATT_PROP_WRITE | GATT_PROP_WRITE_REQ | GATT_PROP_WRITE_CMD,
    ALONZO_FRAME_MAX_PAYLOAD,
    NULL,
  },

  [IDX_XFER_DECL] = {
    { UUID_SIZE_2, UUID16_ARR (GATT_CHARACTER_UUID) },
    GATT_PROP_READ,
    0,
    NULL,
  },
  [IDX_XFER_VAL] = {
    { UUID_SIZE_16, ALONZO_UUID_CHAR_XFER },
    GATT_PROP_WRITE | GATT_PROP_WRITE_REQ | GATT_PROP_WRITE_CMD
      | GATT_PROP_NOTI,
    ALONZO_FRAME_MAX_WIRE,
    NULL,
  },
  [IDX_XFER_CCCD] = {
    { UUID_SIZE_2, UUID16_ARR (GATT_CLIENT_CHAR_CFG_UUID) },
    GATT_PROP_READ | GATT_PROP_WRITE,
    2,
    NULL,
  },

  [IDX_INFO_DECL] = {
    { UUID_SIZE_2, UUID16_ARR (GATT_CHARACTER_UUID) },
    GATT_PROP_READ,
    0,
    NULL,
  },
  [IDX_INFO_VAL] = {
    { UUID_SIZE_16, ALONZO_UUID_CHAR_INFO },
    GATT_PROP_READ,
    ALONZO_MAX_DEVINFO,
    NULL,
  },
};

void alonzo_gatt_uart_send_bytes (const uint8_t *buf, uint16_t len)
{
  uint16_t i;

  for (i = 0u; i < len; i++)
    uart_putc_noint (UART1, buf[i]);
}

static void notify_chunked (uint8_t att_idx, const uint8_t *data, uint16_t len)
{
  uint16_t max_chunk = (g_mtu > 3u) ? (uint16_t)(g_mtu - 3u) : 20u;
  uint16_t off = 0u;

  while (off < len)
  {
    uint16_t chunk = (uint16_t)(len - off);
    gatt_ntf_t ntf;

    if (chunk > max_chunk)
      chunk = max_chunk;

    ntf.conidx = g_conidx;
    ntf.svc_id = g_svc_id;
    ntf.att_idx = att_idx;
    ntf.p_data = (uint8_t *)(data + off);
    ntf.data_len = chunk;
    gatt_notification (ntf);
    off = (uint16_t)(off + chunk);
  }
}

static bool starts_with (const uint8_t *buf, uint16_t len, const char *prefix)
{
  uint16_t plen = (uint16_t)strlen (prefix);

  if (len < plen)
    return false;
  return memcmp (buf, prefix, plen) == 0;
}

void alonzo_gatt_on_stm32_frame (const alonzo_frame *f)
{
  if (!f)
    return;

  if (f->type == ALONZO_FT_CONSOLE_TX)
  {
    if (starts_with (f->payload, f->len, "((board . alonzo)"))
    {
      uint16_t n = f->len;
      while (n > 0u
             && (f->payload[n - 1u] == '\r' || f->payload[n - 1u] == '\n'))
        n--;
      if (n > ALONZO_MAX_DEVINFO)
        n = ALONZO_MAX_DEVINFO;
      memcpy (g_devinfo, f->payload, n);
      g_devinfo_len = n;
    }

    if (g_connected && (g_tx_cccd[0] & 0x01u) != 0u && f->len > 0u)
      notify_chunked (IDX_TX_VAL, f->payload, f->len);
    return;
  }

  if (f->type == ALONZO_FT_ACK || f->type == ALONZO_FT_NAK)
  {
    size_t wlen
      = alonzo_frame_encode (g_wire, f->type, f->seq, f->payload, f->len);
    if (wlen > 0u && g_connected && (g_xfer_cccd[0] & 0x01u) != 0u)
      notify_chunked (IDX_XFER_VAL, g_wire, (uint16_t)wlen);
  }
}

static uint16_t alonzo_gatt_msg_handler (gatt_msg_t *p_msg)
{
  switch (p_msg->msg_evt)
  {
  case GATTC_MSG_READ_REQ:
    if (p_msg->att_idx == IDX_INFO_VAL)
    {
      memcpy (p_msg->param.msg.p_msg_data, g_devinfo, g_devinfo_len);
      p_msg->param.msg.msg_len = g_devinfo_len;
      return g_devinfo_len;
    }
    if (p_msg->att_idx == IDX_TX_CCCD)
    {
      memcpy (p_msg->param.msg.p_msg_data, g_tx_cccd, 2u);
      p_msg->param.msg.msg_len = 2u;
      return 2u;
    }
    if (p_msg->att_idx == IDX_XFER_CCCD)
    {
      memcpy (p_msg->param.msg.p_msg_data, g_xfer_cccd, 2u);
      p_msg->param.msg.msg_len = 2u;
      return 2u;
    }
    break;

  case GATTC_MSG_WRITE_REQ:
  {
    const uint8_t *data = (const uint8_t *)p_msg->param.msg.p_msg_data;
    uint16_t len = p_msg->param.msg.msg_len;

    if (p_msg->att_idx == IDX_TX_CCCD && len >= 2u)
    {
      g_tx_cccd[0] = data[0];
      g_tx_cccd[1] = data[1];
    }
    else if (p_msg->att_idx == IDX_XFER_CCCD && len >= 2u)
    {
      g_xfer_cccd[0] = data[0];
      g_xfer_cccd[1] = data[1];
    }
    else if (p_msg->att_idx == IDX_RX_VAL && len > 0u)
    {
      uint16_t off = 0u;
      while (off < len)
      {
        uint16_t chunk = (uint16_t)(len - off);
        size_t wlen;

        if (chunk > ALONZO_FRAME_MAX_PAYLOAD)
          chunk = ALONZO_FRAME_MAX_PAYLOAD;
        wlen = alonzo_frame_encode (g_wire, ALONZO_FT_CONSOLE_RX, g_rx_seq++,
                                    data + off, chunk);
        if (wlen > 0u)
          alonzo_gatt_uart_send_bytes (g_wire, (uint16_t)wlen);
        off = (uint16_t)(off + chunk);
      }
    }
    else if (p_msg->att_idx == IDX_XFER_VAL && len > 0u)
    {
      /* Raw binary framed transfer bytes pass straight to STM32 UART2. */
      alonzo_gatt_uart_send_bytes (data, len);
    }
    break;
  }

  default:
    break;
  }

  return p_msg->param.msg.msg_len;
}

void alonzo_gatt_set_connected (uint8_t conidx)
{
  g_connected = true;
  g_conidx = conidx;
  g_mtu = ALONZO_DEFAULT_MTU;
  g_tx_cccd[0] = 0u;
  g_tx_cccd[1] = 0u;
  g_xfer_cccd[0] = 0u;
  g_xfer_cccd[1] = 0u;
}

void alonzo_gatt_set_disconnected (void)
{
  g_connected = false;
  g_mtu = ALONZO_DEFAULT_MTU;
  g_tx_cccd[0] = 0u;
  g_tx_cccd[1] = 0u;
  g_xfer_cccd[0] = 0u;
  g_xfer_cccd[1] = 0u;
}

bool alonzo_gatt_is_connected (void)
{
  return g_connected;
}

void alonzo_gatt_set_mtu (uint16_t mtu)
{
  if (mtu >= ALONZO_DEFAULT_MTU)
    g_mtu = mtu;
}

void alonzo_gatt_add_service (void)
{
  g_service.p_att_tb = g_att_table;
  g_service.att_nb = IDX_NB;
  g_service.gatt_msg_handler = alonzo_gatt_msg_handler;
  g_svc_id = gatt_add_service (&g_service);
}

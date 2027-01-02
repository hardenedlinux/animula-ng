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
 * FR8016HA BLE GATT <-> UART1 bridge firmware for Animula Alonzo.
 *
 * Alonzo wiring:
 *   STM32 PA2 (USART2_TX) <-> FR8016HA PC6 (SWTCK / UART1_RXD)
 *   STM32 PA3 (USART2_RX) <-> FR8016HA PC7 (SWDIO / UART1_TXD)
 *
 * Boot safety: waits 400 ms after reset before remuxing PC6/PC7 to UART1 so
 * Maker Bootloader can always attach over SWD after a cold power-cycle via PB2.
 */
#include "alonzo_gatt.h"
#include "ble_frame.h"
#include "flash_usage_config.h"

#include "driver_efuse.h"
#include "driver_pmu.h"
#include "driver_system.h"
#include "driver_uart.h"
#include "gap_api.h"
#include "gatt_api.h"
#include "jump_table.h"
#include "os_timer.h"
#include "sys_utils.h"

#include <stdint.h>
#include <string.h>

#define UART_RX_RING_SIZE 1024u
#define UART_RX_RING_MASK (UART_RX_RING_SIZE - 1u)

const struct jump_table_version_t _jump_table_version
  __attribute__ ((section ("jump_table_3")))
  = {
    .firmware_version = 0x00000001,
};

const struct jump_table_image_t _jump_table_image
  __attribute__ ((section ("jump_table_1")))
  = {
    .image_type = IMAGE_TYPE_APP,
    .image_size = 0x19000,
};

static volatile uint8_t g_rx_ring[UART_RX_RING_SIZE];
static volatile uint32_t g_rx_head;
static volatile uint32_t g_rx_tail;

static alonzo_frame_rx g_stm32_rx;
static os_timer_t g_poll_timer;
static os_timer_t g_info_timer;

static uint8_t g_adv_data[] = {
  0x11, GAP_ADVTYPE_128BIT_COMPLETE,
  0x01, 0x00,
  0x00, 0x00,
  0x00, 0x41,
  0x4c, 0x55,
  0x4d, 0x49,
  0x4e, 0x41,
  0x01, 0x00,
  0x00, 0xa1,
};

static uint8_t g_scan_rsp_data[] = {
  0x0C,
  GAP_ADVTYPE_LOCAL_NAME_COMPLETE,
  'A',
  'l',
  'o',
  'n',
  'z',
  'o',
  '-',
  '0',
  '0',
  '0',
  '0',
  0x02,
  GAP_ADVTYPE_POWER_LEVEL,
  0x00,
};

static char hex_digit (uint8_t v)
{
  v &= 0x0Fu;
  return (char)((v < 10u) ? ('0' + v) : ('A' + (v - 10u)));
}

static void start_advertising (void)
{
  gap_adv_param_t adv_param;
  mac_addr_t addr;

  gap_address_get (&addr);
  g_scan_rsp_data[9] = (uint8_t)hex_digit ((uint8_t)(addr.addr[1] >> 4));
  g_scan_rsp_data[10] = (uint8_t)hex_digit (addr.addr[1]);
  g_scan_rsp_data[11] = (uint8_t)hex_digit ((uint8_t)(addr.addr[0] >> 4));
  g_scan_rsp_data[12] = (uint8_t)hex_digit (addr.addr[0]);

  adv_param.adv_mode = GAP_ADV_MODE_UNDIRECT;
  adv_param.adv_addr_type = GAP_ADDR_TYPE_PUBLIC;
  adv_param.adv_chnl_map = GAP_ADV_CHAN_ALL;
  adv_param.adv_filt_policy = GAP_ADV_ALLOW_SCAN_ANY_CON_ANY;
  adv_param.adv_intv_min = 160; /* 100 ms */
  adv_param.adv_intv_max = 160;

  gap_set_advertising_param (&adv_param);
  gap_set_advertising_data (g_adv_data, sizeof (g_adv_data));
  gap_set_advertising_rsp_data (g_scan_rsp_data, sizeof (g_scan_rsp_data));
  gap_start_advertising (0);
}

static void notify_stm32_link_state (bool connected)
{
  uint8_t payload[1];
  uint8_t wire[ALONZO_FRAME_MAX_WIRE];
  size_t wlen;

  payload[0] = connected ? 1u : 0u;
  wlen = alonzo_frame_encode (wire, ALONZO_FT_LINK_STATE, 0u, payload, 1u);
  if (wlen > 0u)
    alonzo_gatt_uart_send_bytes (wire, (uint16_t)wlen);
}

static void app_gap_evt_cb (gap_event_t *p_event)
{
  switch (p_event->type)
  {
  case GAP_EVT_ALL_SVC_ADDED:
    start_advertising ();
    break;

  case GAP_EVT_SLAVE_CONNECT:
    alonzo_gatt_set_connected (p_event->param.slave_connect.conidx);
    notify_stm32_link_state (true);
    gatt_mtu_exchange_req (p_event->param.slave_connect.conidx);
    gap_conn_param_update (p_event->param.slave_connect.conidx, 6, 12, 0, 500);
    break;

  case GAP_EVT_MTU:
    alonzo_gatt_set_mtu (p_event->param.mtu.value);
    break;

  case GAP_EVT_DISCONNECT:
    alonzo_gatt_set_disconnected ();
    notify_stm32_link_state (false);
    start_advertising ();
    break;

  case GAP_EVT_ADV_END:
    if (!alonzo_gatt_is_connected ())
      start_advertising ();
    break;

  default:
    break;
  }
}

__attribute__ ((section ("ram_code"))) void pmu_gpio_isr_ram (void)
{
  uint32_t gpio_value = ool_read32 (PMU_REG_GPIOA_V);
  ool_write32 (PMU_REG_PORTA_LAST, gpio_value);
}

__attribute__ ((section ("ram_code"))) void uart1_isr_ram (void)
{
  volatile struct uart_reg_t *uart_reg
    = (volatile struct uart_reg_t *)UART1_BASE;
  uint8_t int_id = uart_reg->u3.iir.int_id;

  if (int_id == 0x04 || int_id == 0x0c)
  {
    while ((uart_reg->lsr & 0x01u) != 0u)
    {
      uint8_t c = (uint8_t)uart_reg->u1.data;
      uint32_t next = (g_rx_head + 1u) & UART_RX_RING_MASK;
      if (next != g_rx_tail)
      {
        g_rx_ring[g_rx_head] = c;
        g_rx_head = next;
      }
    }
  }
  else if (int_id == 0x06)
  {
    volatile uint32_t lsr = uart_reg->lsr;
    (void)lsr;
  }
}

static void poll_uart_cb (void *arg)
{
  uint16_t budget = 256u;
  (void)arg;

  while (g_rx_tail != g_rx_head && budget > 0u)
  {
    uint8_t b = g_rx_ring[g_rx_tail];
    g_rx_tail = (g_rx_tail + 1u) & UART_RX_RING_MASK;
    budget--;

    if (alonzo_frame_rx_feed (&g_stm32_rx, b) == ALONZO_FRAME_READY)
      alonzo_gatt_on_stm32_frame (&g_stm32_rx.frame);
  }
}

static void query_info_cb (void *arg)
{
  static const uint8_t cmd[] = "(info)\n";
  uint8_t wire[ALONZO_FRAME_MAX_WIRE];
  size_t wlen;
  (void)arg;

  wlen = alonzo_frame_encode (wire, ALONZO_FT_CONSOLE_RX, 0u, cmd,
                              (uint16_t)(sizeof (cmd) - 1u));
  if (wlen > 0u)
    alonzo_gatt_uart_send_bytes (wire, (uint16_t)wlen);
}

void user_custom_parameters (void)
{
  uint32_t data[3] = {0, 0, 0};

  efuse_read (&data[0], &data[1], &data[2]);
  __jump_table.addr.addr[0] = 0x01;
  __jump_table.addr.addr[1] = 0x16;
  __jump_table.addr.addr[2] = 0x80;
  __jump_table.addr.addr[3] = 0xA1;
  __jump_table.addr.addr[4] = 0x4E;
  __jump_table.addr.addr[5] = 0xC0; /* static random address */
  if (data[0] != 0u)
    memcpy (__jump_table.addr.addr, (uint8_t *)&data[0], 4u);

  __jump_table.system_clk = SYSTEM_SYS_CLK_48M;
  __jump_table.system_option &= ~(SYSTEM_OPTION_SLEEP_ENABLE);
  jump_table_set_static_keys_store_offset (JUMP_TABLE_STATIC_KEY_OFFSET);
}

__attribute__ ((section ("ram_code"))) void user_entry_before_sleep_imp (void)
{
}

__attribute__ ((section ("ram_code"))) void user_entry_after_sleep_imp (void) {}

void user_entry_before_ble_init (void)
{
  pmu_set_sys_power_mode (PMU_SYS_POW_BUCK);

  /*
   * Keep PC6/PC7 as SWD for 400 ms after reset so Maker Bootloader can
   * always attach and reflash FR8016HA after a PB2 power-cycle.
   */
  co_delay_100us (4000);

  system_set_port_pull (GPIO_PC6, true);
  system_set_port_mux (GPIO_PORT_C, GPIO_BIT_6, PORTC6_FUNC_UART1_RXD);
  system_set_port_mux (GPIO_PORT_C, GPIO_BIT_7, PORTC7_FUNC_UART1_TXD);
  uart_init (UART1, BAUD_RATE_115200);
  ((volatile struct uart_reg_t *)UART1_BASE)->u2.ier.erdi = 1u;
  NVIC_EnableIRQ (UART1_IRQn);
}

void user_entry_after_ble_init (void)
{
  alonzo_frame_rx_init (&g_stm32_rx);
  gap_set_dev_name ((uint8_t *)"Alonzo", 6u);
  gap_set_cb_func (app_gap_evt_cb);
  alonzo_gatt_add_service ();

  os_timer_init (&g_poll_timer, poll_uart_cb, NULL);
  os_timer_start (&g_poll_timer, 10, true);

  os_timer_init (&g_info_timer, query_info_cb, NULL);
  os_timer_start (&g_info_timer, 600, false);
}

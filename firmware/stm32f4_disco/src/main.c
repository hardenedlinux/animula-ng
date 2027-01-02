/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Copyright (C) 2027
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
 * Full-power Animula-NG firmware for STM32F4-DISCOVERY (STM32F407VGT6,
 * 168 MHz, 1 MiB Flash / 192 KiB RAM).
 *
 * Speaks the 0xA1 0x5A framed protocol over USB OTG FS CDC ACM (CN5 Micro-USB)
 * so `animula-cli -p /dev/ttyACM0 repl` / `run-ram` / `eval` / `cmd` works
 * out of the box with OBG-NG hard real-time GC and a 64 KiB VM pool.
 */
#include "ble_frame.h"
#include "core/an.h"
#include "core/an_internal.h"
#include "vos/vos.h"
#include "vos/zephyr/vos_zephyr.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/uart.h>
#include <zephyr/init.h>
#include <zephyr/kernel.h>
#include <zephyr/linker/sections.h>
#include <zephyr/sys/reboot.h>
#include <zephyr/usb/usbd.h>

#define DISCO_FW_VERSION "0.6.1"
#define DISCO_USB_VID 0x2FE3u
#define DISCO_USB_PID 0x0103u
#define DISCO_VM_STACK_SLOTS 256u
#define DISCO_VM_DEPTH_LIMIT 64u
#define DISCO_LINE_MAX 256u
#define DISCO_XFER_BUF_SIZE 32768u

#define XFER_OK 0u
#define XFER_ERR_ARG 1u
#define XFER_ERR_NOMEM 2u
#define XFER_ERR_SEQ 4u
#define XFER_ERR_CRC 5u
#define XFER_ERR_STATE 6u

USBD_DEVICE_DEFINE (disco_usbd, DEVICE_DT_GET (DT_NODELABEL (zephyr_udc0)),
                    DISCO_USB_VID, DISCO_USB_PID);
USBD_DESC_LANG_DEFINE (disco_lang);
USBD_DESC_MANUFACTURER_DEFINE (disco_mfr, "HardenedVault");
USBD_DESC_PRODUCT_DEFINE (disco_product, "Animula STM32F4-Disco");
IF_ENABLED (CONFIG_HWINFO, (USBD_DESC_SERIAL_NUMBER_DEFINE (disco_sn)));
USBD_DESC_CONFIG_DEFINE (disco_fs_cfg_desc, "FS Configuration");
USBD_CONFIGURATION_DEFINE (disco_fs_config, 0, 125, &disco_fs_cfg_desc);

static const struct gpio_dt_spec g_led_green
  = GPIO_DT_SPEC_GET_OR (DT_ALIAS (led0), gpios, {0});
static const struct gpio_dt_spec g_led_orange
  = GPIO_DT_SPEC_GET_OR (DT_ALIAS (led1), gpios, {0});
static const struct gpio_dt_spec g_led_red
  = GPIO_DT_SPEC_GET_OR (DT_ALIAS (led2), gpios, {0});
static const struct gpio_dt_spec g_led_blue
  = GPIO_DT_SPEC_GET_OR (DT_ALIAS (led3), gpios, {0});
static const struct device *const g_uart
  = DEVICE_DT_GET (DT_CHOSEN (zephyr_console));

static an_vm g_vm __ccm_bss_section;
static uint8_t g_xfer_buf[DISCO_XFER_BUF_SIZE] __ccm_bss_section;
static alonzo_frame_rx g_rx;
static uint8_t g_wire[ALONZO_FRAME_MAX_WIRE];
static uint8_t g_tx_seq;
static char g_line[DISCO_LINE_MAX];
static uint16_t g_line_len;
static bool g_reply_framed;

typedef struct
{
  bool active;
  uint32_t total_size;
  uint32_t received;
  uint32_t crc32;
  uint8_t *ram_buf;
} disco_xfer_t;

static disco_xfer_t g_xfer;

static int disco_usb_boot_init (void)
{
  int err;

  err = usbd_add_descriptor (&disco_usbd, &disco_lang);
  if (err != 0)
    return err;
  err = usbd_add_descriptor (&disco_usbd, &disco_mfr);
  if (err != 0)
    return err;
  err = usbd_add_descriptor (&disco_usbd, &disco_product);
  if (err != 0)
    return err;
  IF_ENABLED (CONFIG_HWINFO,
              (err = usbd_add_descriptor (&disco_usbd, &disco_sn);))
  if (err != 0)
    return err;
  err = usbd_add_configuration (&disco_usbd, USBD_SPEED_FS, &disco_fs_config);
  if (err != 0)
    return err;
  err = usbd_register_class (&disco_usbd, "cdc_acm_0", USBD_SPEED_FS, 1);
  if (err != 0)
    return err;
  err = usbd_device_set_code_triple (&disco_usbd, USBD_SPEED_FS,
                                     USB_BCC_MISCELLANEOUS, 0x02, 0x01);
  if (err != 0)
    return err;
  err = usbd_init (&disco_usbd);
  if (err != 0)
    return err;
  return usbd_enable (&disco_usbd);
}

SYS_INIT (disco_usb_boot_init, APPLICATION, CONFIG_APPLICATION_INIT_PRIORITY);

static void usb_write_raw (const uint8_t *buf, size_t len)
{
  size_t i;
  if (!device_is_ready (g_uart))
    return;
  for (i = 0u; i < len; i++)
    uart_poll_out (g_uart, buf[i]);
}

static void send_frame (uint8_t type, const uint8_t *payload, uint16_t len)
{
  size_t n = alonzo_frame_encode (g_wire, type, g_tx_seq++, payload, len);
  if (n > 0u)
    usb_write_raw (g_wire, n);
}

static void send_ack (uint8_t ref_seq, uint8_t status)
{
  uint8_t p[2];
  p[0] = ref_seq;
  p[1] = status;
  send_frame (status == XFER_OK ? ALONZO_FT_ACK : ALONZO_FT_NAK, p, 2u);
}

static void link_write_bytes (const uint8_t *buf, size_t len)
{
  if (!g_reply_framed)
  {
    usb_write_raw (buf, len);
    return;
  }
  while (len > 0u)
  {
    uint16_t chunk = (len > ALONZO_FRAME_MAX_PAYLOAD) ? ALONZO_FRAME_MAX_PAYLOAD
                                                      : (uint16_t)len;
    send_frame (ALONZO_FT_CONSOLE_TX, buf, chunk);
    buf += chunk;
    len -= chunk;
  }
}

static void link_write_str (const char *s)
{
  link_write_bytes ((const uint8_t *)s, strlen (s));
}

static void link_printf (const char *fmt, ...)
{
  char buf[240];
  va_list ap;
  int n;
  va_start (ap, fmt);
  n = vsnprintf (buf, sizeof (buf), fmt, ap);
  va_end (ap);
  if (n > 0)
  {
    size_t len = ((size_t)n >= sizeof (buf)) ? (sizeof (buf) - 1u) : (size_t)n;
    link_write_bytes ((const uint8_t *)buf, len);
  }
}

static void tx_stream_cb (const uint8_t *buf, size_t len, void *ctx)
{
  ARG_UNUSED (ctx);
  link_write_bytes (buf, len);
}

static bool status_is_ok (an_status st)
{
  return st == AN_OK || st == AN_HALT;
}

static an_status run_lef_ram (const uint8_t *buf, uint32_t len,
                              uint32_t *gc_out, char *err_out, size_t err_cap)
{
  static const uint32_t heap_sizes[] = {32768u, 24576u, 16384u, 12288u, 8192u};
  an_prog prog;
  an_config cfg;
  an_status st;
  size_t hi;

  if (err_out && err_cap > 0u)
    err_out[0] = '\0';
  st = an_load (buf, len, AN_TIER_FULL, &prog, err_out, (uint32_t)err_cap);
  if (st != AN_OK)
  {
    if (st == AN_E_VERIFY && len >= 22u && err_out && err_cap > 0u)
    {
      uint32_t ms = ((uint32_t)buf[6] << 24) | ((uint32_t)buf[7] << 16)
                    | ((uint32_t)buf[8] << 8) | (uint32_t)buf[9];
      uint32_t gs = ((uint32_t)buf[10] << 24) | ((uint32_t)buf[11] << 16)
                    | ((uint32_t)buf[12] << 8) | (uint32_t)buf[13];
      uint32_t goff = 22u + ms;
      uint32_t poff = 22u + ms + gs;
      uint8_t gb = (goff < len) ? buf[goff] : 0xFFu;
      uint8_t pb = (poff < len) ? buf[poff] : 0xFFu;
      link_printf ("(verify-diag sz=%u ms=%u gs=%u g0=0x%02x p0=0x%02x)\n",
                   (unsigned int)len, (unsigned int)ms, (unsigned int)gs,
                   (unsigned int)gb, (unsigned int)pb);
    }
    return st;
  }

  cfg.stack_slots = DISCO_VM_STACK_SLOTS;
  cfg.scratch_bytes = 0u;
  cfg.depth_limit = DISCO_VM_DEPTH_LIMIT;
  cfg.budget = 0u;
  cfg.tier = AN_TIER_FULL;

  st = AN_E_NOMEM;
  for (hi = 0u; hi < ARRAY_SIZE (heap_sizes); hi++)
  {
    cfg.heap_bytes = heap_sizes[hi];
    st = an_vm_init (&g_vm, &prog, &cfg);
    if (st != AN_E_NOMEM)
      break;
  }
  if (st != AN_OK)
  {
    if (err_out && err_cap > 0u)
      (void)snprintf (err_out, err_cap, "%s", an_status_name (st));
    an_unload (&prog);
    return st;
  }

  if (g_reply_framed)
    vos_zephyr_set_tx_stream_hook (tx_stream_cb, NULL);

  st = an_vm_run (&g_vm);

  if (status_is_ok (st) && g_vm.result.t != AN_T_NONE)
  {
    static const char prefix[] = "=> ";
    static const char nl[] = "\n";
    os_write (prefix, sizeof (prefix) - 1u);
    (void)an_display (&g_vm, g_vm.result);
    os_write (nl, sizeof (nl) - 1u);
  }
  else if (!status_is_ok (st))
  {
    uint32_t bt[16];
    uint32_t nbt = an_vm_backtrace (&g_vm, bt, 16u);
    if (nbt > 0u)
    {
      uint32_t bi;
      link_write_str ("(backtrace");
      for (bi = 0u; bi < nbt; bi++)
        link_printf (" %u", (unsigned int)bt[bi]);
      link_write_str (")\n");
    }
  }

  if (g_reply_framed)
    vos_zephyr_set_tx_stream_hook (NULL, NULL);

  if (gc_out)
    *gc_out = g_vm.gc_count;

  an_vm_fini (&g_vm);
  an_unload (&prog);
  return st;
}

static void xfer_abort (void)
{
  if (g_xfer.ram_buf)
  {
    if (g_xfer.ram_buf != g_xfer_buf)
      os_free (g_xfer.ram_buf);
    g_xfer.ram_buf = NULL;
  }
  g_xfer.active = false;
  g_xfer.total_size = 0u;
  g_xfer.received = 0u;
  g_xfer.crc32 = 0xFFFFFFFFu;
}

static void set_led_spec (const struct gpio_dt_spec *spec, int on)
{
  if (spec && spec->port && gpio_is_ready_dt (spec))
    (void)gpio_pin_set_dt (spec, on);
}

static void handle_console_cmd (const char *line)
{
  while (*line == ' ' || *line == '\t')
    line++;
  if (*line == '\0')
    return;

  if (strcmp (line, "(info)") == 0 || strcmp (line, ",info") == 0)
  {
    size_t used = 0u, peak = 0u;
    vos_zephyr_pool_stats (&used, &peak);
    link_printf (
      "((board . \"%s\") (mcu . stm32f407vg) (mhz . 168) (fw . \"%s\") "
      "(gc . %s) (pool-kb . %u) (pool-used . %u) (pool-peak . %u) "
      "(uptime-ms . %u))\n",
      os_board_id (), DISCO_FW_VERSION,
#if defined(AN_GC_OBG)
      "obg-ng",
#else
      "classic",
#endif
      (unsigned int)CONFIG_ANIMULA_POOL_KB, (unsigned int)used,
      (unsigned int)peak, (unsigned int)k_uptime_get_32 ());
    return;
  }

  if (strcmp (line, "(reset)") == 0 || strcmp (line, ",reset") == 0)
  {
    link_write_str ("(ok (status . resetting))\n");
    k_msleep (30);
    sys_reboot (SYS_REBOOT_COLD);
    return;
  }

  if (strncmp (line, "(led ", 5u) == 0)
  {
    int on
      = (strstr (line, "#t") != NULL || strstr (line, " 1)") != NULL) ? 1 : 0;
    const struct gpio_dt_spec *spec = &g_led_green;
    if (strstr (line, "orange"))
      spec = &g_led_orange;
    else if (strstr (line, "red"))
      spec = &g_led_red;
    else if (strstr (line, "blue"))
      spec = &g_led_blue;
    set_led_spec (spec, on);
    link_printf ("(ok (led . %s))\n", on ? "#t" : "#f");
    return;
  }

  link_write_str ("(error unknown-cmd \"supported: (info) (led "
                  "['green|'orange|'red|'blue] #t|#f) (reset)\")\n");
}

static void handle_frame (const alonzo_frame *f)
{
  g_reply_framed = true;

  switch (f->type)
  {
  case ALONZO_FT_CONSOLE_RX:
  {
    uint16_t i;
    for (i = 0u; i < f->len; i++)
    {
      char c = (char)f->payload[i];
      if (c == '\r' || c == '\n')
      {
        if (g_line_len > 0u)
        {
          g_line[g_line_len] = '\0';
          handle_console_cmd (g_line);
          g_line_len = 0u;
        }
      }
      else if (g_line_len + 1u < DISCO_LINE_MAX)
      {
        g_line[g_line_len++] = c;
      }
    }
    break;
  }

  case ALONZO_FT_XFER_BEGIN:
  {
    alonzo_xfer_begin_info info;
    if (!alonzo_parse_xfer_begin (f, &info) || info.kind != ALONZO_XFER_LEF_RAM
        || info.total_size == 0u)
    {
      send_ack (f->seq, XFER_ERR_ARG);
      break;
    }
    xfer_abort ();
    if (info.total_size <= DISCO_XFER_BUF_SIZE)
      g_xfer.ram_buf = g_xfer_buf;
    else
      g_xfer.ram_buf = (uint8_t *)os_malloc (info.total_size);
    if (!g_xfer.ram_buf)
    {
      send_ack (f->seq, XFER_ERR_NOMEM);
      break;
    }
    g_xfer.active = true;
    g_xfer.total_size = info.total_size;
    g_xfer.received = 0u;
    g_xfer.crc32 = 0xFFFFFFFFu;
    send_ack (f->seq, XFER_OK);
    break;
  }

  case ALONZO_FT_XFER_DATA:
  {
    alonzo_xfer_data_info info;
    if (!g_xfer.active || !g_xfer.ram_buf)
    {
      send_ack (f->seq, XFER_ERR_STATE);
      break;
    }
    if (!alonzo_parse_xfer_data (f, &info) || info.offset != g_xfer.received
        || info.offset + info.data_len > g_xfer.total_size)
    {
      send_ack (f->seq, XFER_ERR_SEQ);
      break;
    }
    memcpy (g_xfer.ram_buf + info.offset, info.data, info.data_len);
    g_xfer.crc32 = alonzo_crc32_update (g_xfer.crc32, info.data, info.data_len);
    g_xfer.received += info.data_len;
    send_ack (f->seq, XFER_OK);
    break;
  }

  case ALONZO_FT_XFER_END:
  {
    alonzo_xfer_end_info info;
    uint8_t *buf;
    uint32_t sz;
    uint32_t gc = 0u;
    char err[AN_ERRMSG];
    an_status st;

    if (!g_xfer.active || !g_xfer.ram_buf)
    {
      send_ack (f->seq, XFER_ERR_STATE);
      break;
    }
    if (!alonzo_parse_xfer_end (f, &info)
        || g_xfer.received != g_xfer.total_size || info.crc32 != ~g_xfer.crc32)
    {
      xfer_abort ();
      send_ack (f->seq, XFER_ERR_CRC);
      break;
    }

    buf = g_xfer.ram_buf;
    sz = g_xfer.total_size;
    g_xfer.ram_buf = NULL;
    g_xfer.active = false;
    send_ack (f->seq, XFER_OK);
    k_msleep (20);

    err[0] = '\0';
    st = run_lef_ram (buf, sz, &gc, err, sizeof (err));
    if (buf != g_xfer_buf)
      os_free (buf);

    if (status_is_ok (st))
      link_printf ("(ok (status . ok) (gc . %u))\n", (unsigned int)gc);
    else
      link_printf ("(error %s \"%s\")\n", an_status_name (st), err);
    break;
  }

  case ALONZO_FT_XFER_ABORT:
    xfer_abort ();
    send_ack (f->seq, XFER_OK);
    break;

  default:
    send_ack (f->seq, XFER_ERR_ARG);
    break;
  }
}

int main (void)
{
  uint8_t rx_buf[256];

  if (g_led_green.port && gpio_is_ready_dt (&g_led_green))
    (void)gpio_pin_configure_dt (&g_led_green, GPIO_OUTPUT_ACTIVE);
  if (g_led_orange.port && gpio_is_ready_dt (&g_led_orange))
    (void)gpio_pin_configure_dt (&g_led_orange, GPIO_OUTPUT_INACTIVE);
  if (g_led_red.port && gpio_is_ready_dt (&g_led_red))
    (void)gpio_pin_configure_dt (&g_led_red, GPIO_OUTPUT_INACTIVE);
  if (g_led_blue.port && gpio_is_ready_dt (&g_led_blue))
    (void)gpio_pin_configure_dt (&g_led_blue, GPIO_OUTPUT_INACTIVE);

  alonzo_frame_rx_init (&g_rx);

  for (;;)
  {
    int32_t n = os_read (rx_buf, sizeof (rx_buf), 10u);
    if (n > 0)
    {
      int32_t i;
      for (i = 0; i < n; i++)
      {
        alonzo_frame_rc rc = alonzo_frame_rx_feed (&g_rx, rx_buf[i]);
        if (rc == ALONZO_FRAME_READY)
          handle_frame (&g_rx.frame);
      }
    }
  }
  return 0;
}

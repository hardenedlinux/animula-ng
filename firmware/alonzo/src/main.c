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
 * Zephyr 4.5.1 firmware for the Animula Alonzo board.
 *
 * Dual-link (USB Type-C CDC ACM + BLE USART2) runtime featuring:
 *   - Unified 0xA1 0x5A framed binary upload (/SD: .lef, firmware.bin, and
 *     ephemeral RAM .lef for live REPL).
 *   - Symbolics-inspired S-expression Lisp Listener (`alonzo> ` and `,cmd`).
 *   - Persistent auto-boot via /SD:/boot.cfg -> /SD:/program.lef -> builtin.
 */
#include "ble_frame.h"
#include "core/an.h"
#include "core/an_internal.h"
#include "demo_lef.h"
#include "listener.h"
#include "usb_mode.h"
#include "vos/vos.h"
#include "vos/zephyr/vos_zephyr.h"

#include <cmsis_core.h>
#include <ff.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/hwinfo.h>
#include <zephyr/drivers/spi.h>
#include <zephyr/drivers/uart.h>
#include <zephyr/fatal.h>
#include <zephyr/fs/fs.h>
#include <zephyr/kernel.h>
#include <zephyr/storage/disk_access.h>
#include <zephyr/sys/printk.h>
#include <zephyr/sys/reboot.h>
#include <zephyr/sys/ring_buffer.h>

#define ALONZO_FW_VERSION "0.6.1"
#define ALONZO_TF_MOUNT_POINT "/SD:"
#define ALONZO_PROGRAM_PATH "/SD:/program.lef"
#define ALONZO_BOOT_CFG_PATH "/SD:/boot.cfg"
#define ALONZO_XFER_TMP_PATH "/SD:/_xfer.tmp"
#define ALONZO_FW_PATH "/SD:/firmware.bin"
#define ALONZO_PATH_MAX 48u
#define ALONZO_VM_STACK_SLOTS 256u
#define ALONZO_VM_HEAP_BYTES 32768u
#define ALONZO_VM_DEPTH_LIMIT 64u
#define ALONZO_CAP_BYTES 512u
#define ALONZO_BLE_RX_RING_BYTES 512u

/* NAK status codes */
#define XFER_OK 0u
#define XFER_ERR_ARG 1u
#define XFER_ERR_NOMEM 2u
#define XFER_ERR_FS 3u
#define XFER_ERR_SEQ 4u
#define XFER_ERR_CRC 5u
#define XFER_ERR_STATE 6u

typedef enum
{
  LINK_USB = 0,
  LINK_BLE = 1
} link_id_t;

typedef struct
{
  link_id_t id;
  alonzo_frame_rx rx;
  uint8_t line[ALONZO_LISTENER_LINE_MAX];
  uint16_t line_len;
  uint8_t tx_seq;
  bool reply_framed;
} link_state_t;

typedef struct
{
  bool active;
  link_id_t link;
  uint8_t kind;
  uint32_t total_size;
  uint32_t received;
  uint32_t crc32;
  uint8_t *ram_buf;
  struct fs_file_t file;
  bool file_open;
  char target_path[ALONZO_PATH_MAX];
} xfer_state_t;

typedef struct
{
  bool valid;
  uint32_t gc_count;
  uint32_t gc_minor;
  uint32_t gc_major;
  uint32_t cache_hits;
  uint32_t heap_carves;
} gc_stats_t;

static an_vm g_vm;
static link_state_t g_links[2];
static xfer_state_t g_xfer;
static gc_stats_t g_gc_stats;
static uint8_t g_wire[ALONZO_FRAME_MAX_WIRE];
static bool g_tf_mounted;
static bool g_ble_connected;
static link_id_t g_pubsub_link = LINK_USB;
static bool g_pubsub_link_pinned;
static volatile uint32_t g_pubsub_rx_drops;
static volatile bool g_hb_override;
static bool g_had_dtr;
static const struct gpio_dt_spec *g_hb_led;
static const struct gpio_dt_spec *g_hb_led2;
static volatile uint8_t g_hb_led2_div = 1u;
static volatile uint32_t g_hb_step_ticks = 125u;

/*
 * 100 Hz software-PWM breathing LED driven at 400 us tick (2.5 kHz).
 * 25 PWM levels per cycle, 80-step gamma-corrected curve (max 10/25 = 40%
 * duty).
 */
#define HB_PWM_LEVELS 25u
static const uint8_t g_hb_curve[80]
  = {0, 0, 0, 0, 1, 1,  1,  1,  2,  2,  2,  3, 3, 3, 4, 4, 5, 5, 6, 7,
     7, 8, 8, 9, 9, 10, 10, 10, 10, 10, 10, 9, 9, 8, 8, 7, 7, 6, 5, 5,
     4, 4, 3, 3, 3, 2,  2,  2,  1,  1,  1,  1, 0, 0, 0, 0, 0, 0, 0, 0,
     0, 0, 0, 0, 0, 0,  0,  0,  0,  0,  0,  0, 0, 0, 0, 0, 0, 0, 0, 0};
static uint32_t g_hb_pwm_tick;
static uint32_t g_hb_step_acc;
static uint32_t g_hb_step;

static void hb_timer_cb (struct k_timer *timer)
{
  uint8_t duty;
  ARG_UNUSED (timer);

  if (g_hb_override || !g_hb_led || !gpio_is_ready_dt (g_hb_led))
    return;

  duty = g_hb_curve[g_hb_step];
  {
    (void)gpio_pin_set_dt (g_hb_led, (g_hb_pwm_tick < duty) ? 1 : 0);
    if (g_hb_led2 && gpio_is_ready_dt (g_hb_led2))
    {
      uint8_t div = (g_hb_led2_div == 0u) ? 1u : g_hb_led2_div;
      (void)gpio_pin_set_dt (g_hb_led2, (g_hb_pwm_tick < (duty / div)) ? 1 : 0);
    }
  }

  g_hb_pwm_tick++;
  if (g_hb_pwm_tick >= HB_PWM_LEVELS)
    g_hb_pwm_tick = 0u;

  g_hb_step_acc++;
  if (g_hb_step_acc >= g_hb_step_ticks)
  {
    g_hb_step_acc = 0u;
    g_hb_step++;
    if (g_hb_step >= (uint32_t)sizeof (g_hb_curve))
      g_hb_step = 0u;
  }
}

K_TIMER_DEFINE (g_hb_timer, hb_timer_cb, NULL);

static const struct gpio_dt_spec led_red
  = GPIO_DT_SPEC_GET (DT_ALIAS (led0), gpios);
static const struct gpio_dt_spec led_green
  = GPIO_DT_SPEC_GET (DT_ALIAS (led1), gpios);
static const struct gpio_dt_spec led_blue
  = GPIO_DT_SPEC_GET (DT_ALIAS (led2), gpios);
static const struct gpio_dt_spec led_white
  = GPIO_DT_SPEC_GET (DT_ALIAS (led3), gpios);
static const struct gpio_dt_spec ble_en
  = GPIO_DT_SPEC_GET (DT_ALIAS (ble_en), gpios);
static const struct gpio_dt_spec user_btn
  = GPIO_DT_SPEC_GET_OR (DT_ALIAS (sw0), gpios, {0});
static int g_tf_last_err;

#define ALONZO_FAULT_MAGIC 0x414E4654u
typedef struct
{
  uint32_t magic;
  uint32_t reason;
  uint32_t pc;
  uint32_t lr;
  uint32_t xpsr;
  uint32_t cfsr;
  uint32_t mmfar;
  uint32_t bfar;
  uint32_t hfsr;
  uint32_t sp;
  uint32_t thr;
} alonzo_fault_rec_t;
static __noinit alonzo_fault_rec_t g_last_fault;

static void set_hb_mode (const struct gpio_dt_spec *l1,
                         const struct gpio_dt_spec *l2, uint32_t step_ticks)
{
  g_hb_override = true;
  if (gpio_is_ready_dt (&led_red))
    (void)gpio_pin_set_dt (&led_red, 0);
  if (gpio_is_ready_dt (&led_green))
    (void)gpio_pin_set_dt (&led_green, 0);
  if (gpio_is_ready_dt (&led_blue))
    (void)gpio_pin_set_dt (&led_blue, 0);
  g_hb_led = l1;
  g_hb_led2 = l2;
  /* Green diode is ~3x brighter than red; scale down for warm amber mix. */
  g_hb_led2_div = (l1 == &led_red && l2 == &led_green) ? 3u : 1u;
  g_hb_step_ticks = step_ticks;
  g_hb_override = false;
}

void k_sys_fatal_error_handler (unsigned int reason, const struct arch_esf *esf)
{
  g_last_fault.magic = ALONZO_FAULT_MAGIC;
  g_last_fault.reason = (uint32_t)reason;
  if (esf != NULL)
  {
    g_last_fault.pc = esf->basic.pc;
    g_last_fault.lr = esf->basic.lr;
    g_last_fault.xpsr = esf->basic.xpsr;
  }
  else
  {
    g_last_fault.pc = 0u;
    g_last_fault.lr = 0u;
    g_last_fault.xpsr = 0u;
  }
  g_last_fault.cfsr = SCB->CFSR;
  g_last_fault.mmfar = SCB->MMFAR;
  g_last_fault.bfar = SCB->BFAR;
  g_last_fault.hfsr = SCB->HFSR;
  g_last_fault.sp = (uint32_t)(uintptr_t)esf;
  g_last_fault.thr = (uint32_t)(uintptr_t)k_current_get ();

  g_hb_override = true;
  if (gpio_is_ready_dt (&led_green))
    (void)gpio_pin_set_dt (&led_green, 0);
  if (gpio_is_ready_dt (&led_blue))
    (void)gpio_pin_set_dt (&led_blue, 0);
  if (gpio_is_ready_dt (&led_red))
    (void)gpio_pin_set_dt (&led_red, 1);

  for (volatile uint32_t i = 0u; i < 4000000u; i++)
  {
  }
  NVIC_SystemReset ();
  for (;;)
  {
  }
}

static const struct device *const console_dev
  = DEVICE_DT_GET (DT_CHOSEN (zephyr_console));

#if DT_NODE_HAS_STATUS(DT_NODELABEL(usart2), okay)
#define HAS_BLE_UART 1
static const struct device *const ble_dev
  = DEVICE_DT_GET (DT_NODELABEL (usart2));
RING_BUF_DECLARE (ble_rx_rb, ALONZO_BLE_RX_RING_BYTES);
static bool g_ble_uart_ready;

static void ble_rx_isr (const struct device *dev, void *user_data)
{
  ARG_UNUSED (user_data);

  for (;;)
  {
    uart_irq_update (dev);
    if (uart_irq_is_pending (dev) <= 0)
      break;
    if (uart_irq_rx_ready (dev) > 0)
    {
      uint8_t tmp[32];
      int n;

      do
      {
        n = uart_fifo_read (dev, tmp, sizeof (tmp));
        if (n > 0)
          (void)ring_buf_put (&ble_rx_rb, tmp, (uint32_t)n);
      } while (n == (int)sizeof (tmp));
    }
    else
    {
      /* Always clear ORE/FE/NE/PE so STM32F4 USART2 cannot storm IRQs. */
      (void)uart_err_check (dev);
      break;
    }
  }
}

static void ble_uart_enable_rx (void)
{
  if (!device_is_ready (ble_dev))
    return;
  (void)uart_err_check (ble_dev);
  if (uart_irq_callback_user_data_set (ble_dev, ble_rx_isr, NULL) == 0)
  {
    uart_irq_rx_enable (ble_dev);
    g_ble_uart_ready = true;
  }
}
#else
#define HAS_BLE_UART 0
#endif

static FATFS tf_fatfs;
static struct fs_mount_t tf_mp = {
  .type = FS_FATFS,
  .mnt_point = ALONZO_TF_MOUNT_POINT,
  .fs_data = &tf_fatfs,
};

static void on_vm_led_write (uint32_t pin)
{
  ARG_UNUSED (pin);
  g_hb_override = true;
}

static void board_io_init (void)
{
  if (gpio_is_ready_dt (&led_red))
    (void)gpio_pin_configure_dt (&led_red, GPIO_OUTPUT_INACTIVE);
  if (gpio_is_ready_dt (&led_green))
    (void)gpio_pin_configure_dt (&led_green, GPIO_OUTPUT_INACTIVE);
  if (gpio_is_ready_dt (&led_blue))
    (void)gpio_pin_configure_dt (&led_blue, GPIO_OUTPUT_INACTIVE);
  if (gpio_is_ready_dt (&led_white))
    (void)gpio_pin_configure_dt (&led_white, GPIO_OUTPUT_INACTIVE);
  /* ble_en is GPIO_ACTIVE_LOW (Q1 DMG2301L P-MOS): ACTIVE keeps BLE powered. */
  if (gpio_is_ready_dt (&ble_en))
    (void)gpio_pin_configure_dt (&ble_en, GPIO_OUTPUT_ACTIVE);
  if (user_btn.port && gpio_is_ready_dt (&user_btn))
    (void)gpio_pin_configure_dt (&user_btn, GPIO_INPUT);
}

static const struct device *link_dev (link_id_t id)
{
  if (id == LINK_USB)
    return console_dev;
#if HAS_BLE_UART
  if (g_ble_uart_ready)
    return ble_dev;
#endif
  return NULL;
}

static void uart_write_raw (const struct device *dev, const uint8_t *buf,
                            size_t len)
{
  size_t i;

  if (!dev || !buf || !device_is_ready (dev))
    return;
  for (i = 0u; i < len; i++)
    uart_poll_out (dev, (unsigned char)buf[i]);
}

static void uart_write_crlf (const struct device *dev, const uint8_t *buf,
                             size_t len)
{
  size_t i;

  if (!dev || !buf || !device_is_ready (dev))
    return;
  for (i = 0u; i < len; i++)
  {
    if (buf[i] == (uint8_t)'\n' && (i == 0u || buf[i - 1u] != (uint8_t)'\r'))
      uart_poll_out (dev, '\r');
    uart_poll_out (dev, (unsigned char)buf[i]);
  }
}

static void link_send_frame (link_state_t *ls, uint8_t type, uint8_t seq,
                             const uint8_t *payload, uint16_t len)
{
  const struct device *dev = link_dev (ls->id);
  size_t wlen;

  if (!dev)
    return;
  wlen = alonzo_frame_encode (g_wire, type, seq, payload, len);
  if (wlen > 0u)
    uart_write_raw (dev, g_wire, wlen);
}

static void link_send_ack (link_state_t *ls, uint8_t ref_seq, bool ok,
                           uint8_t status)
{
  uint8_t p[2];

  p[0] = ref_seq;
  p[1] = status;
  link_send_frame (ls, ok ? ALONZO_FT_ACK : ALONZO_FT_NAK, ls->tx_seq++, p, 2u);
}

static void link_write_bytes (link_state_t *ls, const uint8_t *buf, size_t len)
{
  const struct device *dev = link_dev (ls->id);
  size_t off = 0u;

  if (!dev || !buf || len == 0u)
    return;

  if (ls->id == LINK_BLE || ls->reply_framed)
  {
    while (off < len)
    {
      size_t chunk = len - off;
      if (chunk > ALONZO_FRAME_MAX_PAYLOAD)
        chunk = ALONZO_FRAME_MAX_PAYLOAD;
      link_send_frame (ls, ALONZO_FT_CONSOLE_TX, ls->tx_seq++, buf + off,
                       (uint16_t)chunk);
      off += chunk;
    }
  }
  else
  {
    uart_write_crlf (dev, buf, len);
  }
}

static void link_write_str (link_state_t *ls, const char *s)
{
  if (s)
    link_write_bytes (ls, (const uint8_t *)s, strlen (s));
}

static void link_printf (link_state_t *ls, const char *fmt, ...)
{
  char buf[256];
  va_list ap;
  int n;

  va_start (ap, fmt);
  n = vsnprintf (buf, sizeof (buf), fmt, ap);
  va_end (ap);

  if (n > 0)
  {
    size_t len = (size_t)n;
    if (len >= sizeof (buf))
      len = sizeof (buf) - 1u;
    link_write_bytes (ls, (const uint8_t *)buf, len);
  }
}

static void link_prompt (link_state_t *ls)
{
  if (ls->id == LINK_USB && !ls->reply_framed)
    link_write_str (ls, "alonzo> ");
}

/*
 * Zephyr 4.5.1 sdhc_spi_init_card() sets SPI_CS_ACTIVE_HIGH during the initial
 * 80 clocks, which spi_context_cs_control() does not invert to hold CS high.
 * Clock 10 dummy 0xFF bytes manually at 400 kHz with CS deasserted (high)
 * before handing control to FatFs/sdmmc.
 */
static void sd_spi_wakeup (void)
{
  const struct device *spi1 = DEVICE_DT_GET (DT_NODELABEL (spi1));
  const struct gpio_dt_spec cs
    = GPIO_DT_SPEC_GET (DT_NODELABEL (spi1), cs_gpios);
  static const uint8_t ff10[10]
    = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
  struct spi_config cfg;
  struct spi_buf tx = {.buf = (void *)ff10, .len = sizeof (ff10)};
  struct spi_buf_set txs = {.buffers = &tx, .count = 1u};

  if (!device_is_ready (spi1) || !gpio_is_ready_dt (&cs))
    return;

  memset (&cfg, 0, sizeof (cfg));
  cfg.frequency = 400000u;
  cfg.operation = SPI_WORD_SET (8);

  (void)gpio_pin_configure_dt (&cs, GPIO_OUTPUT_INACTIVE);
  k_msleep (5);
  (void)spi_write (spi1, &cfg, &txs);
}

static bool tf_ensure_mount (void)
{
  int rc;

  if (alonzo_usb_is_disk_mode ())
    return false;
  if (g_tf_mounted)
    return true;
  sd_spi_wakeup ();
  rc = fs_mount (&tf_mp);
  if (rc == 0)
  {
    g_tf_last_err = 0;
    g_tf_mounted = true;
    return true;
  }
  g_tf_last_err = rc;
  return false;
}

static void tf_release_mount (void)
{
  if (g_tf_mounted)
  {
    (void)fs_unmount (&tf_mp);
    g_tf_mounted = false;
  }
}

static void make_sd_path (char out[ALONZO_PATH_MAX], const char *name)
{
  (void)snprintf (out, ALONZO_PATH_MAX, "%s/%s", ALONZO_TF_MOUNT_POINT, name);
}

static bool read_boot_cfg (char out_name[ALONZO_XFER_NAME_MAX + 1u])
{
  struct fs_file_t file;
  uint8_t buf[ALONZO_XFER_NAME_MAX + 4u];
  ssize_t n;
  uint8_t len = 0u;

  if (!tf_ensure_mount ())
    return false;

  fs_file_t_init (&file);
  if (fs_open (&file, ALONZO_BOOT_CFG_PATH, FS_O_READ) != 0)
    return false;

  n = fs_read (&file, buf, sizeof (buf) - 1u);
  (void)fs_close (&file);
  if (n <= 0)
    return false;

  while (len < (uint8_t)n && len < ALONZO_XFER_NAME_MAX)
  {
    uint8_t c = buf[len];
    if (c == (uint8_t)'\r' || c == (uint8_t)'\n' || c == (uint8_t)' ')
      break;
    len = (uint8_t)(len + 1u);
  }

  if (!alonzo_valid_filename (buf, len))
    return false;

  memcpy (out_name, buf, len);
  out_name[len] = '\0';
  return true;
}

static uint8_t *load_lef_from_tf (const char *path, uint32_t *len_out)
{
  struct fs_dirent entry;
  struct fs_file_t file;
  uint8_t *buf;
  size_t want;
  size_t done = 0u;
  int rc;

  if (!tf_ensure_mount ())
    return NULL;

  rc = fs_stat (path, &entry);
  if (rc != 0 || entry.type != FS_DIR_ENTRY_FILE)
    return NULL;

  if (entry.size == 0u || entry.size > ALONZO_XFER_MAX_LEF_BYTES)
    return NULL;

  want = (size_t)entry.size;
  buf = os_malloc (want);
  if (!buf)
    return NULL;

  fs_file_t_init (&file);
  rc = fs_open (&file, path, FS_O_READ);
  if (rc != 0)
  {
    os_free (buf);
    return NULL;
  }

  while (done < want)
  {
    ssize_t r = fs_read (&file, buf + done, want - done);
    if (r <= 0)
    {
      (void)fs_close (&file);
      os_free (buf);
      return NULL;
    }
    done += (size_t)r;
  }

  (void)fs_close (&file);
  *len_out = (uint32_t)done;
  return buf;
}

static void record_gc_stats (const an_vm *vm)
{
  g_gc_stats.valid = true;
  g_gc_stats.gc_count = vm->gc_count;
#if defined(AN_GC_OBG)
  g_gc_stats.gc_minor = vm->gc_minor_count;
  g_gc_stats.gc_major = vm->gc_major_count;
  g_gc_stats.cache_hits = vm->alloc_cache_hits;
  g_gc_stats.heap_carves = vm->alloc_heap_carves;
#else
  g_gc_stats.gc_minor = 0u;
  g_gc_stats.gc_major = vm->gc_count;
  g_gc_stats.cache_hits = 0u;
  g_gc_stats.heap_carves = 0u;
#endif
}

static bool status_is_ok (an_status st)
{
  return st == AN_OK || st == AN_HALT;
}

static void link_tx_stream_cb (const uint8_t *buf, size_t len, void *ctx)
{
  link_write_bytes ((link_state_t *)ctx, buf, len);
}

static an_status run_lef_for_link (link_state_t *ls, const uint8_t *buf,
                                   uint32_t len, uint32_t *gc_out,
                                   char *err_out, size_t err_cap)
{
  an_prog prog;
  an_config cfg;
  char err[AN_ERRMSG];
  an_status st;
  bool capture = (ls != NULL && (ls->id == LINK_BLE || ls->reply_framed));

  err[0] = '\0';
  st = an_load (buf, len, AN_TIER_FULL, &prog, err, sizeof (err));
  if (st != AN_OK)
  {
    if (err_out && err_cap > 0u)
      (void)snprintf (err_out, err_cap, "%s", err);
    return st;
  }

  static const uint32_t heap_sizes[]
    = {65536u, 49152u, ALONZO_VM_HEAP_BYTES, 24576u, 16384u, 12288u, 8192u};
  size_t hi;

  cfg.stack_slots = ALONZO_VM_STACK_SLOTS;
  cfg.scratch_bytes = 0u;
  cfg.depth_limit = ALONZO_VM_DEPTH_LIMIT;
  cfg.budget = 0u;
  cfg.tier = AN_TIER_FULL;

  st = AN_E_NOMEM;
  for (hi = 0u; hi < sizeof (heap_sizes) / sizeof (heap_sizes[0]); hi++)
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

  if (capture)
    vos_zephyr_set_tx_stream_hook (link_tx_stream_cb, ls);

  st = an_vm_run (&g_vm);

  if (status_is_ok (st) && g_vm.result.t != AN_T_NONE)
  {
    static const char prefix[] = "=> ";
    static const char nl[] = "\n";
    os_write (prefix, sizeof (prefix) - 1u);
    (void)an_display (&g_vm, g_vm.result);
    os_write (nl, sizeof (nl) - 1u);
  }
  else if (!status_is_ok (st) && ls != NULL)
  {
    uint32_t bt[16];
    uint32_t nbt = an_vm_backtrace (&g_vm, bt, 16u);
    if (nbt > 0u)
    {
      uint32_t bi;
      link_write_str (ls, "(backtrace");
      for (bi = 0u; bi < nbt; bi++)
        link_printf (ls, " %u", (unsigned int)bt[bi]);
      link_write_str (ls, ")\n");
    }
  }

  if (capture)
    vos_zephyr_set_tx_stream_hook (NULL, NULL);

  record_gc_stats (&g_vm);
  if (gc_out)
    *gc_out = g_vm.gc_count;

  an_vm_fini (&g_vm);
  an_unload (&prog);
  return st;
}

static void get_uid_hex (char out[27])
{
  uint8_t uid[12];
  ssize_t n;
  ssize_t i;
  size_t pos = 2u;

  memset (uid, 0, sizeof (uid));
  out[0] = '0';
  out[1] = 'x';
  n = hwinfo_get_device_id (uid, sizeof (uid));
  if (n < 0)
    n = 0;
  if (n > (ssize_t)sizeof (uid))
    n = (ssize_t)sizeof (uid);

  for (i = 0; i < n; i++)
    pos += (size_t)snprintf (out + pos, 27u - pos, "%02x", uid[i]);
  if (n == 0)
    (void)snprintf (out, 27u, "0x000000000000000000000000");
}

static const char *gc_mode_name (void)
{
#if defined(CONFIG_ANIMULA_GC_OBG)
  return "obg-ng";
#else
  return "mas";
#endif
}

static void handle_cmd_ls (link_state_t *ls)
{
  struct fs_dir_t dir;
  struct fs_dirent entry;
  bool first = true;

  if (alonzo_usb_is_disk_mode ())
  {
    link_write_str (
      ls, "(error busy \"usb-disk mode active; run (usb-disk #f) first\")\n");
    return;
  }

  if (!tf_ensure_mount ())
  {
    link_printf (ls, "(error no-sd \"mount failed (rc=%d)\")\n", g_tf_last_err);
    return;
  }

  fs_dir_t_init (&dir);
  if (fs_opendir (&dir, ALONZO_TF_MOUNT_POINT) != 0)
  {
    link_write_str (ls, "(error io \"opendir failed\")\n");
    return;
  }

  link_write_str (ls, "(");
  while (fs_readdir (&dir, &entry) == 0 && entry.name[0] != '\0')
  {
    if (entry.type != FS_DIR_ENTRY_FILE)
      continue;
    if (!first)
      link_write_str (ls, " ");
    first = false;
    link_printf (ls, "(\"%s\" %u)", entry.name, (unsigned int)entry.size);
  }
  (void)fs_closedir (&dir);
  link_write_str (ls, ")\n");
}

static void handle_cmd_run (link_state_t *ls, const alonzo_cmd *cmd)
{
  uint8_t *tf_buf = NULL;
  const uint8_t *src;
  uint32_t len = 0u;
  uint32_t gc = 0u;
  char path[ALONZO_PATH_MAX];
  char err[AN_ERRMSG];
  an_status st;

  err[0] = '\0';
  if (cmd->run_builtin)
  {
    src = alonzo_demo_lef;
    len = (uint32_t)sizeof (alonzo_demo_lef);
  }
  else
  {
    if (alonzo_usb_is_disk_mode ())
    {
      link_write_str (
        ls, "(error busy \"usb-disk mode active; run (usb-disk #f) first\")\n");
      return;
    }
    make_sd_path (path, (const char *)cmd->arg);
    tf_buf = load_lef_from_tf (path, &len);
    if (!tf_buf)
    {
      link_printf (ls, "(error not-found \"%s\")\n", (const char *)cmd->arg);
      return;
    }
    src = tf_buf;
  }

  st = run_lef_for_link (ls, src, len, &gc, err, sizeof (err));
  if (tf_buf)
    os_free (tf_buf);

  if (status_is_ok (st))
    link_printf (ls, "(ok (status . %s) (gc . %u))\n", an_status_name (st),
                 (unsigned int)gc);
  else
    link_printf (ls, "(error %s \"%s\")\n", an_status_name (st), err);
}

static void handle_cmd_boot (link_state_t *ls, const char *name)
{
  char path[ALONZO_PATH_MAX];
  struct fs_dirent entry;
  struct fs_file_t file;
  size_t n = strlen (name);

  if (alonzo_usb_is_disk_mode ())
  {
    link_write_str (
      ls, "(error busy \"usb-disk mode active; run (usb-disk #f) first\")\n");
    return;
  }

  if (!tf_ensure_mount ())
  {
    link_printf (ls, "(error no-sd \"mount failed (rc=%d)\")\n", g_tf_last_err);
    return;
  }

  make_sd_path (path, name);
  if (fs_stat (path, &entry) != 0 || entry.type != FS_DIR_ENTRY_FILE)
  {
    link_printf (ls, "(error not-found \"%s\")\n", name);
    return;
  }

  fs_file_t_init (&file);
  if (fs_open (&file, ALONZO_BOOT_CFG_PATH,
               FS_O_CREATE | FS_O_WRITE | FS_O_TRUNC)
      != 0)
  {
    link_write_str (ls, "(error io \"cannot write boot.cfg\")\n");
    return;
  }

  if (fs_write (&file, name, n) != (ssize_t)n || fs_write (&file, "\n", 1u) != 1
      || fs_sync (&file) != 0)
  {
    (void)fs_close (&file);
    link_write_str (ls, "(error io \"boot.cfg write failed\")\n");
    return;
  }

  (void)fs_close (&file);
  link_printf (ls, "(ok (boot . \"%s\"))\n", name);
}

static void handle_cmd_rm (link_state_t *ls, const char *name)
{
  char path[ALONZO_PATH_MAX];

  if (alonzo_usb_is_disk_mode ())
  {
    link_write_str (
      ls, "(error busy \"usb-disk mode active; run (usb-disk #f) first\")\n");
    return;
  }

  if (!tf_ensure_mount ())
  {
    link_printf (ls, "(error no-sd \"mount failed (rc=%d)\")\n", g_tf_last_err);
    return;
  }

  make_sd_path (path, name);
  if (fs_unlink (path) != 0)
  {
    link_printf (ls, "(error not-found \"%s\")\n", name);
    return;
  }
  link_printf (ls, "(ok (removed . \"%s\"))\n", name);
}

static void handle_cmd_cat (link_state_t *ls, const char *name)
{
  char path[ALONZO_PATH_MAX];
  struct fs_file_t file;
  uint8_t buf[512];
  ssize_t n;

  if (alonzo_usb_is_disk_mode ())
  {
    link_write_str (
      ls, "(error busy \"usb-disk mode active; run (usb-disk #f) first\")\n");
    return;
  }

  if (!tf_ensure_mount ())
  {
    link_printf (ls, "(error no-sd \"mount failed (rc=%d)\")\n", g_tf_last_err);
    return;
  }

  make_sd_path (path, name);
  fs_file_t_init (&file);
  if (fs_open (&file, path, FS_O_READ) != 0)
  {
    link_printf (ls, "(error not-found \"%s\")\n", name);
    return;
  }

  n = fs_read (&file, buf, sizeof (buf));
  (void)fs_close (&file);
  if (n < 0)
  {
    link_printf (ls, "(error io \"read failed (%d)\")\n", (int)n);
    return;
  }
  if (n > 0)
  {
    link_write_bytes (ls, buf, (size_t)n);
    if (buf[n - 1] != (uint8_t)'\n')
      link_write_str (ls, "\n");
  }
}

static void handle_cmd_info (link_state_t *ls)
{
  char uid[27];
  size_t used = 0u;
  size_t peak = 0u;

  get_uid_hex (uid);
  vos_zephyr_pool_stats (&used, &peak);
  link_printf (ls,
               "((board . alonzo) (mcu . stm32f411) (uid . \"%s\") "
               "(fw . \"%s\") (gc . %s) (pool-kb . %d) "
               "(pool-used . %u) (pool-peak . %u) (pubsub-drops . %u)",
               uid, ALONZO_FW_VERSION, gc_mode_name (), CONFIG_ANIMULA_POOL_KB,
               (unsigned int)used, (unsigned int)peak,
               (unsigned int)g_pubsub_rx_drops);
  if (g_last_fault.magic == ALONZO_FAULT_MAGIC)
  {
    link_printf (
      ls,
      " (last-fault (reason . %u) (pc . \"0x%08x\") "
      "(lr . \"0x%08x\") (cfsr . \"0x%08x\") "
      "(mmfar . \"0x%08x\") (bfar . \"0x%08x\") "
      "(sp . \"0x%08x\") (thr . \"0x%08x\")))\n",
      (unsigned int)g_last_fault.reason, (unsigned int)g_last_fault.pc,
      (unsigned int)g_last_fault.lr, (unsigned int)g_last_fault.cfsr,
      (unsigned int)g_last_fault.mmfar, (unsigned int)g_last_fault.bfar,
      (unsigned int)g_last_fault.sp, (unsigned int)g_last_fault.thr);
  }
  else
  {
    link_write_str (ls, ")\n");
  }
}

static void handle_cmd_gc_stats (link_state_t *ls)
{
  link_printf (
    ls,
    "((gc . %s) (cycles . %u) (minor . %u) (major . %u) "
    "(cache-hits . %u) (heap-carves . %u))\n",
    gc_mode_name (), (unsigned int)g_gc_stats.gc_count,
    (unsigned int)g_gc_stats.gc_minor, (unsigned int)g_gc_stats.gc_major,
    (unsigned int)g_gc_stats.cache_hits, (unsigned int)g_gc_stats.heap_carves);
}

typedef struct
{
  an_vm vm;
  an_prog prog;
  an_obj stack[32];
  an_obj globals[16];
  char cause[80];
} gc_bench_ctx_t;

typedef struct
{
  uint32_t n;
  uint32_t gc;
  uint32_t minor;
  uint32_t major;
  uint32_t rebal;
  uint32_t max_cyc;
  uint32_t max_idx;
  uint64_t sum_cyc;
  uint32_t gt20;
  uint32_t gt50;
  uint32_t gt100;
  uint32_t gt250;
  uint32_t gt500;
  uint32_t gt1000;
} gc_bench_res_t;

static uint32_t gc_bench_cyc_to_us (uint32_t cyc, uint32_t hz)
{
  if (hz == 0u)
    return 0u;
  return (uint32_t)(((uint64_t)cyc * 1000000ull + (uint64_t)(hz >> 1))
                    / (uint64_t)hz);
}

static uint32_t gc_bench_cyc_to_ns (uint32_t cyc, uint32_t hz)
{
  if (hz == 0u)
    return 0u;
  return (uint32_t)(((uint64_t)cyc * 1000000000ull + (uint64_t)(hz >> 1))
                    / (uint64_t)hz);
}

static void gc_bench_record (gc_bench_ctx_t *ctx, gc_bench_res_t *res,
                             uint32_t dcyc, uint32_t idx, uint32_t hz,
                             uint32_t gc0, uint32_t min0, uint32_t maj0,
                             uint32_t reb0, uint8_t ph0, bool movf0, bool rovf0)
{
  uint32_t us = gc_bench_cyc_to_us (dcyc, hz);
  res->n++;
  res->sum_cyc += (uint64_t)dcyc;
  if (us > 20u)
    res->gt20++;
  if (us > 50u)
    res->gt50++;
  if (us > 100u)
    res->gt100++;
  if (us > 250u)
    res->gt250++;
  if (us > 500u)
    res->gt500++;
  if (us > 1000u)
    res->gt1000++;
  if (dcyc > res->max_cyc)
  {
    res->max_cyc = dcyc;
    res->max_idx = idx;
#if defined(AN_GC_OBG)
    (void)gc0;
    (void)snprintk (ctx->cause, sizeof (ctx->cause),
                    "ph=%u->%u min+%u maj+%u reb+%u movf=%d->%d rovf=%d->%d",
                    (unsigned int)ph0, (unsigned int)ctx->vm.gc_phase,
                    (unsigned int)(ctx->vm.gc_minor_count - min0),
                    (unsigned int)(ctx->vm.gc_major_count - maj0),
                    (unsigned int)(ctx->vm.gc_rebalance_count - reb0),
                    (int)movf0, (int)ctx->vm.mark_overflow, (int)rovf0,
                    (int)ctx->vm.rem_overflow);
#else
    (void)min0;
    (void)maj0;
    (void)reb0;
    (void)ph0;
    (void)movf0;
    (void)rovf0;
    (void)snprintk (ctx->cause, sizeof (ctx->cause), "gc+%u",
                    (unsigned int)(ctx->vm.gc_count - gc0));
#endif
  }
}

static uint32_t gc_bench_timed_alloc (gc_bench_ctx_t *ctx, gc_bench_res_t *res,
                                      uint32_t kind, uint32_t words,
                                      uint32_t idx, uint32_t hz)
{
  an_vm *vm = &ctx->vm;
  uint32_t gc0 = vm->gc_count;
#if defined(AN_GC_OBG)
  uint32_t min0 = vm->gc_minor_count;
  uint32_t maj0 = vm->gc_major_count;
  uint32_t reb0 = vm->gc_rebalance_count;
  uint8_t ph0 = vm->gc_phase;
  bool movf0 = vm->mark_overflow;
  bool rovf0 = vm->rem_overflow;
#else
  uint32_t min0 = 0u, maj0 = 0u, reb0 = 0u;
  uint8_t ph0 = 0u;
  bool movf0 = false, rovf0 = false;
#endif
  uint32_t t0 = k_cycle_get_32 ();
  uint32_t r = an_alloc (vm, kind, words);
  uint32_t dcyc = k_cycle_get_32 () - t0;
  gc_bench_record (ctx, res, dcyc, idx, hz, gc0, min0, maj0, reb0, ph0, movf0,
                   rovf0);
  return r;
}

static bool gc_bench_init (gc_bench_ctx_t *ctx, uint32_t long_bytes,
                           uint32_t scratch_bytes)
{
  uint32_t i;
  memset (ctx, 0, sizeof (*ctx));
  ctx->prog.nglobals = 16u;
  ctx->vm.prog = &ctx->prog;
  ctx->vm.stack = ctx->stack;
  ctx->vm.stack_cap = 32u;
  ctx->vm.globals = ctx->globals;
  for (i = 0u; i < 16u; i++)
    ctx->globals[i] = an_null ();
  return an_heap_init_ex (&ctx->vm, long_bytes, scratch_bytes) == AN_OK;
}

static uint32_t gc_bench_build_list (an_vm *vm, uint32_t n)
{
  an_obj head = an_null ();
  uint32_t i;
  for (i = 0u; i < n; i++)
  {
    uint32_t r;
    (void)an_push_root (vm, head);
    r = an_alloc (vm, AN_HK_PAIR, 4u);
    an_pop_roots (vm, 1u);
    if (r == 0u)
      return 0u;
    an_heap_set (vm, r, 0u, an_int ((int32_t)i));
    an_heap_set (vm, r, 2u, head);
    head = an_mk (AN_T_PAIR, 0u, r);
  }
  return head.v;
}

static void gc_bench_print (link_state_t *ls, const char *name,
                            const gc_bench_ctx_t *ctx,
                            const gc_bench_res_t *res, uint32_t hz, bool ok)
{
  uint32_t avg_ns = 0u;
  uint32_t max_us = gc_bench_cyc_to_us (res->max_cyc, hz);
  if (res->n > 0u)
    avg_ns
      = gc_bench_cyc_to_ns ((uint32_t)(res->sum_cyc / (uint64_t)res->n), hz);
  if (!ok)
  {
    link_printf (ls, "  (%s (err . oom) (n . %u))\n", name,
                 (unsigned int)res->n);
    return;
  }
  link_printf (
    ls,
    "  (%s (n . %u) (gc . %u) (min . %u) (maj . %u) (reb . %u) "
    "(avg-ns . %u) (max-us . %u) (max-cyc . %u) "
    "(gt %u %u %u %u %u %u) (at . %u) (why . \"%s\"))\n",
    name, (unsigned int)res->n, (unsigned int)res->gc, (unsigned int)res->minor,
    (unsigned int)res->major, (unsigned int)res->rebal, (unsigned int)avg_ns,
    (unsigned int)max_us, (unsigned int)res->max_cyc, (unsigned int)res->gt20,
    (unsigned int)res->gt50, (unsigned int)res->gt100, (unsigned int)res->gt250,
    (unsigned int)res->gt500, (unsigned int)res->gt1000,
    (unsigned int)res->max_idx, ctx->cause);
}

static void gc_bench_capture_totals (const an_vm *vm, gc_bench_res_t *res,
                                     uint32_t gc0, uint32_t min0, uint32_t maj0,
                                     uint32_t reb0)
{
  res->gc = vm->gc_count - gc0;
#if defined(AN_GC_OBG)
  res->minor = vm->gc_minor_count - min0;
  res->major = vm->gc_major_count - maj0;
  res->rebal = vm->gc_rebalance_count - reb0;
#else
  (void)min0;
  (void)maj0;
  (void)reb0;
#endif
}

static void run_gc_bench_case (link_state_t *ls, gc_bench_ctx_t *ctx,
                               uint32_t hz, uint32_t mode)
{
  const uint32_t heap_bytes = 24576u;
  uint32_t scratch_bytes = 0u;
  const char *name = "unknown";
  gc_bench_res_t res;
  bool ok = true;
  uint32_t gc0 = 0u, min0 = 0u, maj0 = 0u, reb0 = 0u;
  uint32_t i;

  memset (&res, 0, sizeof (res));
  if (mode == 2u)
    scratch_bytes = 8192u;
  if (!gc_bench_init (ctx, heap_bytes, scratch_bytes))
  {
    link_printf (ls, "  (mode-%u (err . init))\n", (unsigned int)mode);
    return;
  }

  switch (mode)
  {
  case 0u:
    name = "rt1-steady-24k";
    ctx->globals[0]
      = an_mk (AN_T_PAIR, 0u, gc_bench_build_list (&ctx->vm, 250u));
    ok = (ctx->globals[0].v != 0u);
    break;
  case 1u:
    name = "rt2-burst-long";
    ctx->globals[0]
      = an_mk (AN_T_PAIR, 0u, gc_bench_build_list (&ctx->vm, 300u));
    ok = (ctx->globals[0].v != 0u);
    break;
  case 2u:
    name = "rt2-burst-scratch";
    ctx->globals[0]
      = an_mk (AN_T_PAIR, 0u, gc_bench_build_list (&ctx->vm, 300u));
    ok = (ctx->globals[0].v != 0u);
    break;
  case 3u:
  {
    uint32_t vec;
    uint32_t kept = 0u;
    name = "rt3-phase-rebal";
    vec = an_alloc (&ctx->vm, AN_HK_VECTOR, 2u * 700u);
    ctx->globals[0] = an_mk (AN_T_VECTOR, 0u, vec);
    for (i = 0u; i < 700u; i++)
    {
      uint32_t p = an_alloc (&ctx->vm, AN_HK_PAIR, 4u);
      if (p == 0u)
        break;
      an_heap_set (&ctx->vm, p, 0u, an_int ((int32_t)i));
      an_heap_set (&ctx->vm, vec, i << 1, an_mk (AN_T_PAIR, 0u, p));
      kept++;
    }
    for (i = 0u; i < kept; i++)
    {
      if (i % 120u != 0u)
        an_heap_set (&ctx->vm, vec, i << 1, an_null ());
    }
    break;
  }
  case 4u:
    name = "rt4-mark-ovf";
    ctx->globals[0]
      = an_mk (AN_T_PAIR, 0u, gc_bench_build_list (&ctx->vm, 450u));
    ok = (ctx->globals[0].v != 0u);
    break;
  case 5u:
  {
    uint32_t vec;
    name = "rt5-rem-ovf";
    vec = an_alloc (&ctx->vm, AN_HK_VECTOR, 2u * 200u);
    ctx->globals[0] = an_mk (AN_T_VECTOR, 0u, vec);
    for (i = 0u; i < 200u; i++)
    {
      uint32_t p = an_alloc (&ctx->vm, AN_HK_PAIR, 4u);
      if (p == 0u)
      {
        ok = false;
        break;
      }
      an_heap_set (&ctx->vm, p, 0u, an_int ((int32_t)i));
      an_heap_set (&ctx->vm, vec, i << 1, an_mk (AN_T_PAIR, 0u, p));
    }
    break;
  }
  case 6u:
    name = "rt6-occ-85pct";
    ctx->globals[0]
      = an_mk (AN_T_PAIR, 0u, gc_bench_build_list (&ctx->vm, 1040u));
    ok = (ctx->globals[0].v != 0u);
    break;
  case 7u:
    name = "rt6-occ-92pct";
    ctx->globals[0]
      = an_mk (AN_T_PAIR, 0u, gc_bench_build_list (&ctx->vm, 1125u));
    ok = (ctx->globals[0].v != 0u);
    break;
  default:
    ok = false;
    break;
  }

  if (ok)
  {
    an_gc (&ctx->vm);
    gc0 = ctx->vm.gc_count;
#if defined(AN_GC_OBG)
    min0 = ctx->vm.gc_minor_count;
    maj0 = ctx->vm.gc_major_count;
    reb0 = ctx->vm.gc_rebalance_count;
#endif
    if (mode == 0u)
    {
      for (i = 0u; i < 6000u; i++)
      {
        uint32_t kind = AN_HK_PAIR, w = 4u, m = i % 20u;
        if (m >= 14u && m < 17u)
        {
          kind = AN_HK_VECTOR;
          w = 8u;
        }
        else if (m >= 17u)
        {
          kind = AN_HK_BYTES;
          w = 16u;
        }
        if (gc_bench_timed_alloc (ctx, &res, kind, w, i, hz) == 0u)
        {
          ok = false;
          break;
        }
      }
    }
    else if (mode == 1u || mode == 2u)
    {
      uint32_t b, k, idx = 0u;
      for (b = 0u; b < 150u && ok; b++)
      {
        an_obj tmp = an_null ();
#if defined(AN_GC_OBG)
        if (mode == 2u)
          an_scratch_begin (&ctx->vm);
#endif
        for (k = 0u; k < 40u; k++)
        {
          uint32_t r
            = gc_bench_timed_alloc (ctx, &res, AN_HK_PAIR, 4u, idx++, hz);
          if (r == 0u)
          {
            ok = false;
            break;
          }
          an_heap_set (&ctx->vm, r, 0u, an_int ((int32_t)k));
          an_heap_set (&ctx->vm, r, 2u, tmp);
          tmp = an_mk (AN_T_PAIR, 0u, r);
        }
#if defined(AN_GC_OBG)
        if (mode == 2u)
        {
          an_obj ret = an_int (0);
          (void)an_scratch_end (&ctx->vm, &ret);
        }
#endif
      }
    }
    else if (mode == 3u)
    {
      for (i = 0u; i < 40u; i++)
      {
        uint32_t w = ((i % 4u) == 0u) ? 260u : 64u;
        uint32_t r = gc_bench_timed_alloc (ctx, &res, AN_HK_VECTOR, w, i, hz);
        if (r == 0u)
        {
          ok = false;
          break;
        }
        ctx->globals[1] = an_mk (AN_T_VECTOR, 0u, r);
      }
    }
    else if (mode == 4u)
    {
      for (i = 0u; i < 5000u; i++)
      {
        if (gc_bench_timed_alloc (ctx, &res, AN_HK_PAIR, 4u, i, hz) == 0u)
        {
          ok = false;
          break;
        }
      }
    }
    else if (mode == 5u)
    {
      uint32_t vec = ctx->globals[0].v;
      for (i = 0u; i < 5000u; i++)
      {
        uint32_t r = gc_bench_timed_alloc (ctx, &res, AN_HK_PAIR, 4u, i, hz);
        if (r == 0u)
        {
          ok = false;
          break;
        }
        if ((i % 4u) == 0u)
        {
          uint32_t p = an_heap_get (&ctx->vm, vec, ((i / 4u) % 200u) << 1).v;
          an_heap_set (&ctx->vm, p, 2u, an_mk (AN_T_PAIR, 0u, r));
        }
      }
    }
    else
    {
      for (i = 0u; i < 4000u; i++)
      {
        if (gc_bench_timed_alloc (ctx, &res, AN_HK_PAIR, 4u, i, hz) == 0u)
        {
          ok = false;
          break;
        }
      }
    }
    gc_bench_capture_totals (&ctx->vm, &res, gc0, min0, maj0, reb0);
  }

  if (ctx->vm.heap != NULL)
  {
    os_free (ctx->vm.heap);
    ctx->vm.heap = NULL;
  }
  gc_bench_print (ls, name, ctx, &res, hz, ok);
  k_yield ();
}

static void handle_cmd_gc_bench (link_state_t *ls)
{
  gc_bench_ctx_t *ctx = (gc_bench_ctx_t *)os_malloc (sizeof (gc_bench_ctx_t));
  uint32_t hz = sys_clock_hw_cycles_per_sec ();
  uint32_t m;

  if (ctx == NULL)
  {
    link_write_str (ls, "(error nomem \"gc-bench ctx alloc failed\")\n");
    return;
  }
  link_printf (ls, "((gc-bench (gc . %s) (hz . %u) (heap-kb . 24))\n",
               gc_mode_name (), (unsigned int)hz);
  for (m = 0u; m < 8u; m++)
  {
#if !defined(AN_GC_OBG)
    if (m == 2u)
      continue;
#endif
    run_gc_bench_case (ls, ctx, hz, m);
  }
  link_write_str (ls, ")\n");
  os_free (ctx);
}

#if defined(AN_GC_OBG)
static void bench_dwt_enable (void)
{
  CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;
  DWT->CTRL |= DWT_CTRL_CYCCNTENA_Msk;
}

static inline uint32_t bench_cyc_now (void)
{
  return DWT->CYCCNT;
}

static void run_gc_step_vec_case (link_state_t *ls, gc_bench_ctx_t *ctx,
                                  uint32_t hz, uint32_t vec_len)
{
  const uint32_t heap_bytes = 49152u; /* 48 KiB = 12288 words */
  const uint32_t n_pairs = 100u;
  const uint32_t n_allocs = 8000u;
  uint32_t pairs[100];
  uint32_t vec, i;
  uint32_t max_cyc = 0u, max_idx = 0u;
  uint32_t min0, maj0, fin0, reb0, live_pct;
  bool ok = true;

  if (!gc_bench_init (ctx, heap_bytes, 0u))
  {
    link_printf (ls, "  (vec-%u (err . init))\n", (unsigned int)vec_len);
    return;
  }

  vec = an_alloc (&ctx->vm, AN_HK_VECTOR, vec_len << 1);
  if (vec == 0u)
    ok = false;
  else
    ctx->globals[0] = an_mk (AN_T_VECTOR, 0u, vec);

  for (i = 0u; ok && i < n_pairs; i++)
  {
    uint32_t p = an_alloc (&ctx->vm, AN_HK_PAIR, 4u);
    if (p == 0u)
    {
      ok = false;
      break;
    }
    an_heap_set (&ctx->vm, p, 0u, an_int ((int32_t)i));
    pairs[i] = p;
  }
  for (i = 0u; ok && i < vec_len; i++)
    an_heap_set (&ctx->vm, vec, i << 1,
                 an_mk (AN_T_PAIR, 0u, pairs[i % n_pairs]));

  if (ok)
  {
    an_gc (&ctx->vm);
    /* Force the very next incremental GC cycle to be a Major GC so the live
     * GEN2 vector is genuinely sliced and scanned across allocations. */
    ctx->vm.minor_since_major = AN_GC_MAJOR_EVERY;
    live_pct = (ctx->vm.live_words * 100u) / ctx->vm.long_end;
    min0 = ctx->vm.gc_minor_count;
    maj0 = ctx->vm.gc_major_count;
    fin0 = an_gc_fallback_finish_count (&ctx->vm);
    reb0 = an_gc_fallback_rebalance_count (&ctx->vm);
    ctx->cause[0] = '\0';

    for (i = 0u; i < n_allocs; i++)
    {
      uint32_t pmin = ctx->vm.gc_minor_count;
      uint32_t pmaj = ctx->vm.gc_major_count;
      uint32_t pfin = an_gc_fallback_finish_count (&ctx->vm);
      uint32_t preb = an_gc_fallback_rebalance_count (&ctx->vm);
      uint8_t ph0 = ctx->vm.gc_phase;
      unsigned int key = irq_lock ();
      uint32_t t0 = bench_cyc_now ();
      uint32_t r = an_alloc (&ctx->vm, AN_HK_PAIR, 4u);
      uint32_t d = bench_cyc_now () - t0;
      irq_unlock (key);
      if (r == 0u)
      {
        ok = false;
        break;
      }
      if (d > max_cyc)
      {
        max_cyc = d;
        max_idx = i;
        (void)snprintk (
          ctx->cause, sizeof (ctx->cause),
          "ph=%u->%u min+%u maj+%u fin+%u reb+%u", (unsigned int)ph0,
          (unsigned int)ctx->vm.gc_phase,
          (unsigned int)(ctx->vm.gc_minor_count - pmin),
          (unsigned int)(ctx->vm.gc_major_count - pmaj),
          (unsigned int)(an_gc_fallback_finish_count (&ctx->vm) - pfin),
          (unsigned int)(an_gc_fallback_rebalance_count (&ctx->vm) - preb));
      }
    }
    if (ok)
    {
      link_printf (
        ls,
        "  (vec-%u (live-pct . %u) (max-cyc . %u) (max-us . %u) (at . %u) "
        "(min . %u) (maj . %u) (fin . %u) (reb . %u) (why . \"%s\"))\n",
        (unsigned int)vec_len, (unsigned int)live_pct, (unsigned int)max_cyc,
        (unsigned int)gc_bench_cyc_to_us (max_cyc, hz), (unsigned int)max_idx,
        (unsigned int)(ctx->vm.gc_minor_count - min0),
        (unsigned int)(ctx->vm.gc_major_count - maj0),
        (unsigned int)(an_gc_fallback_finish_count (&ctx->vm) - fin0),
        (unsigned int)(an_gc_fallback_rebalance_count (&ctx->vm) - reb0),
        ctx->cause);
    }
    else
    {
      link_printf (ls, "  (vec-%u (err . oom))\n", (unsigned int)vec_len);
    }
  }
  else
  {
    link_printf (ls, "  (vec-%u (err . setup))\n", (unsigned int)vec_len);
  }

  if (ctx->vm.heap != NULL)
  {
    os_free (ctx->vm.heap);
    ctx->vm.heap = NULL;
  }
  k_yield ();
}

static void run_gc_step_roots_case (link_state_t *ls, gc_bench_ctx_t *ctx,
                                    uint32_t hz)
{
  an_obj *big_stack = (an_obj *)os_malloc (256u * sizeof (an_obj));
  an_obj *act_stacks
    = (an_obj *)os_malloc ((AN_MAX_ACTORS * AN_ACTOR_STACK) * sizeof (an_obj));
  uint32_t i, a, m, rep;
  bool ok = true;

  if (big_stack == NULL || act_stacks == NULL)
  {
    if (big_stack)
      os_free (big_stack);
    if (act_stacks)
      os_free (act_stacks);
    link_write_str (ls, "  (shade-roots (err . nomem))\n");
    return;
  }

  if (!gc_bench_init (ctx, 24576u, 0u))
  {
    os_free (act_stacks);
    os_free (big_stack);
    link_write_str (ls, "  (shade-roots (err . init))\n");
    return;
  }

  ctx->vm.stack = big_stack;
  ctx->vm.stack_cap = 256u;
  ctx->vm.sp = 256u;

  for (i = 0u; i < 256u; i++)
  {
    uint32_t p = an_alloc (&ctx->vm, AN_HK_PAIR, 4u);
    if (p == 0u)
    {
      ok = false;
      break;
    }
    an_heap_set (&ctx->vm, p, 0u, an_int ((int32_t)i));
    big_stack[i] = an_mk (AN_T_PAIR, 0u, p);
  }
  for (i = 0u; ok && i < 16u; i++)
    ctx->globals[i] = big_stack[i];
  for (i = 0u; ok && i < AN_TMP_ROOTS; i++)
    ctx->vm.roots[i] = big_stack[16u + i];
  ctx->vm.nroots = AN_TMP_ROOTS;
  ctx->vm.clo = ok ? big_stack[0].v : 0u;

  if (ok)
  {
    /* 1) 256-slot VM stack, 0 actors (281 roots: 256 stack + 16 globals
     *    + 8 tmp roots + 1 clo). Reset all live colors to WHITE before each
     *    rep (never call an_gc_major on GRAY objects) and assert 0 freed. */
    uint32_t cold0 = 0u, warm0 = 0u, cold8 = 0u, warm8 = 0u;
    uint32_t freed0 = 0u, freed8 = 0u;
    an_gc_major (&ctx->vm); /* promote all 256 objects to GEN2 WHITE once */
    for (rep = 0u; rep < 5u; rep++)
    {
      unsigned int key;
      uint32_t t0, d;
      an_obg_reset_colors_bench (&ctx->vm);
      for (i = 0u; i < 256u; i++)
      {
        if (!an_obg_is_live_ref_bench (&ctx->vm, big_stack[i].v))
          freed0++;
      }
      key = irq_lock ();
      t0 = bench_cyc_now ();
      an_obg_shade_roots_bench (&ctx->vm, true);
      d = bench_cyc_now () - t0;
      irq_unlock (key);
      if (d > cold0)
        cold0 = d;

      key = irq_lock ();
      t0 = bench_cyc_now ();
      an_obg_shade_roots_bench (&ctx->vm, true);
      d = bench_cyc_now () - t0;
      irq_unlock (key);
      if (d > warm0)
        warm0 = d;
    }

    /* 2) Populate 8 live actors (1248 roots: 256 + 16 + 8 + 1 + 7*(128+1)
     *    + 8*8). Reset all live colors to WHITE before each rep and assert
     *    every single root stays live (not FREE). */
    ctx->vm.cur_actor = 0u;
    ctx->vm.actor_count = (uint8_t)AN_MAX_ACTORS;
    for (a = 0u; a < AN_MAX_ACTORS; a++)
    {
      an_actor *ac = &ctx->vm.actors[a];
      ac->state = AN_ACTOR_READY;
      ac->stack = &act_stacks[a * AN_ACTOR_STACK];
      ac->stack_cap = AN_ACTOR_STACK;
      ac->sp = AN_ACTOR_STACK;
      ac->clo = big_stack[a].v;
      ac->mbox_head = 0u;
      ac->mbox_count = (uint8_t)AN_MAILBOX_CAP;
      for (i = 0u; i < AN_ACTOR_STACK; i++)
        ac->stack[i] = big_stack[(a * 17u + i) & 255u];
      for (m = 0u; m < AN_MAILBOX_CAP; m++)
        ac->mbox[m] = big_stack[(a * 8u + m) & 255u];
    }

    for (rep = 0u; rep < 5u; rep++)
    {
      unsigned int key;
      uint32_t t0, d;
      an_obg_reset_colors_bench (&ctx->vm);
      for (i = 0u; i < 256u; i++)
      {
        if (!an_obg_is_live_ref_bench (&ctx->vm, big_stack[i].v))
          freed8++;
      }
      key = irq_lock ();
      t0 = bench_cyc_now ();
      an_obg_shade_roots_bench (&ctx->vm, true);
      d = bench_cyc_now () - t0;
      irq_unlock (key);
      if (d > cold8)
        cold8 = d;

      key = irq_lock ();
      t0 = bench_cyc_now ();
      an_obg_shade_roots_bench (&ctx->vm, true);
      d = bench_cyc_now () - t0;
      irq_unlock (key);
      if (d > warm8)
        warm8 = d;
    }

    link_printf (ls,
                 "  (shade-roots-256-0act (roots . 281) (freed . %u) "
                 "(cold-cyc . %u) (cold-us . %u) (cold-cpr . %u) "
                 "(warm-cyc . %u) (warm-us . %u) (warm-cpr . %u))\n",
                 (unsigned int)freed0, (unsigned int)cold0,
                 (unsigned int)gc_bench_cyc_to_us (cold0, hz),
                 (unsigned int)(cold0 / 281u), (unsigned int)warm0,
                 (unsigned int)gc_bench_cyc_to_us (warm0, hz),
                 (unsigned int)(warm0 / 281u));
    link_printf (ls,
                 "  (shade-roots-256-8act (roots . 1248) (freed . %u) "
                 "(cold-cyc . %u) (cold-us . %u) (cold-cpr . %u) "
                 "(warm-cyc . %u) (warm-us . %u) (warm-cpr . %u))\n",
                 (unsigned int)freed8, (unsigned int)cold8,
                 (unsigned int)gc_bench_cyc_to_us (cold8, hz),
                 (unsigned int)(cold8 / 1248u), (unsigned int)warm8,
                 (unsigned int)gc_bench_cyc_to_us (warm8, hz),
                 (unsigned int)(warm8 / 1248u));
  }
  else
  {
    link_write_str (ls, "  (shade-roots (err . setup))\n");
  }

  if (ctx->vm.heap != NULL)
  {
    os_free (ctx->vm.heap);
    ctx->vm.heap = NULL;
  }
  os_free (act_stacks);
  os_free (big_stack);
  k_yield ();
}
#endif

static void run_gc_step_rt_ring_case (link_state_t *ls, gc_bench_ctx_t *ctx,
                                      uint32_t hz)
{
  const uint32_t heap_bytes = 49152u; /* 48 KiB = 12288 words */
  const uint32_t ring_len = 811u;     /* 811 * 5 = 4055 words = 33% live */
  const uint32_t n_allocs = 20000u;
  uint32_t head = 0u, tail = 0u, i;
  uint32_t max_cyc = 0u, max_idx = 0u;
  uint32_t min0, maj0, fin0, reb0, live_pct = 0u;
  bool ok = true;

  if (!gc_bench_init (ctx, heap_bytes, 0u))
  {
    link_write_str (ls, "  (rt-ring-33pct (err . init))\n");
    return;
  }

  an_gc_set_hard_rt (&ctx->vm, true, 35u);

  for (i = 0u; i < ring_len; i++)
  {
    uint32_t p = an_alloc (&ctx->vm, AN_HK_PAIR, 4u);
    if (p == 0u)
    {
      ok = false;
      break;
    }
    an_heap_set (&ctx->vm, p, 0u, an_int ((int32_t)i));
    an_heap_set (&ctx->vm, p, 2u, an_null ());
    if (head == 0u)
    {
      head = p;
      tail = p;
      ctx->globals[0] = an_mk (AN_T_PAIR, 0u, head);
      ctx->globals[1] = an_mk (AN_T_PAIR, 0u, tail);
    }
    else
    {
      an_heap_set (&ctx->vm, tail, 2u, an_mk (AN_T_PAIR, 0u, p));
      tail = p;
      ctx->globals[1] = an_mk (AN_T_PAIR, 0u, tail);
    }
  }

  if (ok)
  {
    live_pct = (ctx->vm.live_words * 100u) / ctx->vm.long_end;
    min0 = ctx->vm.gc_minor_count;
    maj0 = ctx->vm.gc_major_count;
    fin0 = an_gc_fallback_finish_count (&ctx->vm);
    reb0 = an_gc_fallback_rebalance_count (&ctx->vm);
    ctx->cause[0] = '\0';

    for (i = 0u; i < n_allocs; i++)
    {
      uint32_t pmin = ctx->vm.gc_minor_count;
      uint32_t pmaj = ctx->vm.gc_major_count;
      uint32_t pfin = an_gc_fallback_finish_count (&ctx->vm);
      uint32_t preb = an_gc_fallback_rebalance_count (&ctx->vm);
      uint8_t ph0 = ctx->vm.gc_phase;
      unsigned int key = irq_lock ();
      uint32_t t0 = bench_cyc_now ();
      uint32_t r = an_alloc (&ctx->vm, AN_HK_PAIR, 4u);
      uint32_t d = bench_cyc_now () - t0;
      irq_unlock (key);
      if (r == 0u)
      {
        ok = false;
        break;
      }
      if (d > max_cyc)
      {
        max_cyc = d;
        max_idx = i;
        (void)snprintk (
          ctx->cause, sizeof (ctx->cause),
          "ph=%u->%u min+%u maj+%u fin+%u reb+%u", (unsigned int)ph0,
          (unsigned int)ctx->vm.gc_phase,
          (unsigned int)(ctx->vm.gc_minor_count - pmin),
          (unsigned int)(ctx->vm.gc_major_count - pmaj),
          (unsigned int)(an_gc_fallback_finish_count (&ctx->vm) - pfin),
          (unsigned int)(an_gc_fallback_rebalance_count (&ctx->vm) - preb));
      }
      an_heap_set (&ctx->vm, r, 0u, an_int ((int32_t)(ring_len + i)));
      an_heap_set (&ctx->vm, r, 2u, an_null ());
      an_heap_set (&ctx->vm, tail, 2u, an_mk (AN_T_PAIR, 0u, r));
      tail = r;
      an_gc_root_barrier (&ctx->vm, an_mk (AN_T_PAIR, 0u, tail));
      ctx->globals[1] = an_mk (AN_T_PAIR, 0u, tail);
      {
        an_obj nh = an_heap_get (&ctx->vm, head, 2u);
        an_gc_root_barrier (&ctx->vm, nh);
        ctx->globals[0] = nh;
        head = nh.v;
      }
    }

    if (ok)
    {
      link_printf (
        ls,
        "  (rt-ring-33pct (live-pct . %u) (allocs . %u) (max-cyc . %u) "
        "(max-us . %u) (at . %u) (peak-live-w . %u) (peak-live-pct . %u) "
        "(min . %u) (maj . %u) (fin . %u) (reb . %u) (ovf . %u) "
        "(why . \"%s\"))\n",
        (unsigned int)live_pct, (unsigned int)n_allocs, (unsigned int)max_cyc,
        (unsigned int)gc_bench_cyc_to_us (max_cyc, hz), (unsigned int)max_idx,
        (unsigned int)ctx->vm.peak_live_words,
        (unsigned int)((ctx->vm.peak_live_words * 100u) / ctx->vm.long_end),
        (unsigned int)(ctx->vm.gc_minor_count - min0),
        (unsigned int)(ctx->vm.gc_major_count - maj0),
        (unsigned int)(an_gc_fallback_finish_count (&ctx->vm) - fin0),
        (unsigned int)(an_gc_fallback_rebalance_count (&ctx->vm) - reb0),
        (unsigned int)ctx->vm.gc_mark_ovf_count, ctx->cause);
    }
    else
    {
      link_write_str (ls, "  (rt-ring-33pct (err . oom))\n");
    }
  }
  else
  {
    link_write_str (ls, "  (rt-ring-33pct (err . setup))\n");
  }

  if (ctx->vm.heap != NULL)
  {
    os_free (ctx->vm.heap);
    ctx->vm.heap = NULL;
  }
  k_yield ();
}

static void run_gc_step_rt_ring_8act_case (link_state_t *ls,
                                           gc_bench_ctx_t *ctx, uint32_t hz)
{
  const uint32_t heap_bytes = 49152u; /* 48 KiB = 12288 words */
  const uint32_t ring_only = 555u;    /* 555 + 256 root pairs = 811 (33%) */
  const uint32_t n_allocs = 20000u;
  an_obj *main_stk = (an_obj *)os_malloc (256u * sizeof (an_obj));
  an_obj *act_stk = (an_obj *)os_malloc (((AN_MAX_ACTORS - 1u) * AN_ACTOR_STACK)
                                         * sizeof (an_obj));
  uint32_t head = 0u, tail = 0u, i, a, m;
  uint32_t max_idle = 0u, max_start = 0u, max_rscan = 0u, max_mark = 0u;
  uint32_t max_final = 0u, max_sweep = 0u, max_cyc = 0u, max_idx = 0u;
  uint32_t min0, maj0, fin0, reb0, ovf0, live_pct = 0u;
  bool ok = true;

  if (main_stk == NULL || act_stk == NULL)
  {
    if (main_stk)
      os_free (main_stk);
    if (act_stk)
      os_free (act_stk);
    link_write_str (ls, "  (rt-ring-33pct-8act (err . nomem))\n");
    return;
  }

  if (!gc_bench_init (ctx, heap_bytes, 0u))
  {
    os_free (act_stk);
    os_free (main_stk);
    link_write_str (ls, "  (rt-ring-33pct-8act (err . init))\n");
    return;
  }

  an_gc_set_hard_rt (&ctx->vm, true, 35u);
  ctx->vm.stack = main_stk;
  ctx->vm.stack_cap = 256u;
  ctx->vm.sp = 256u;

  for (i = 0u; i < 256u; i++)
  {
    uint32_t p = an_alloc (&ctx->vm, AN_HK_PAIR, 4u);
    if (p == 0u)
    {
      ok = false;
      break;
    }
    an_heap_set (&ctx->vm, p, 0u, an_int ((int32_t)(500000u + i)));
    main_stk[i] = an_mk (AN_T_PAIR, 0u, p);
  }
  for (i = 0u; ok && i < 16u; i++)
    ctx->globals[i] = main_stk[i];

  ctx->vm.cur_actor = 0u;
  ctx->vm.actor_count = (uint8_t)AN_MAX_ACTORS;
  for (a = 0u; ok && a < AN_MAX_ACTORS; a++)
  {
    an_actor *ac = &ctx->vm.actors[a];
    ac->state = (a == 0u) ? AN_ACTOR_RUNNING : AN_ACTOR_READY;
    ac->stack = (a == 0u) ? main_stk : &act_stk[(a - 1u) * AN_ACTOR_STACK];
    ac->stack_cap = (a == 0u) ? 256u : AN_ACTOR_STACK;
    ac->sp = (a == 0u) ? 256u : AN_ACTOR_STACK;
    ac->clo = main_stk[a].v;
    ac->mbox_head = 0u;
    ac->mbox_count = (uint8_t)AN_MAILBOX_CAP;
    if (a != 0u)
      for (i = 0u; i < AN_ACTOR_STACK; i++)
        ac->stack[i] = main_stk[(a * 17u + i) & 255u];
    for (m = 0u; m < AN_MAILBOX_CAP; m++)
      ac->mbox[m] = main_stk[(a * 8u + m) & 255u];
  }

  for (i = 0u; ok && i < ring_only; i++)
  {
    uint32_t p = an_alloc (&ctx->vm, AN_HK_PAIR, 4u);
    if (p == 0u)
    {
      ok = false;
      break;
    }
    an_heap_set (&ctx->vm, p, 0u, an_int ((int32_t)i));
    an_heap_set (&ctx->vm, p, 2u, an_null ());
    if (head == 0u)
    {
      head = p;
      tail = p;
      ctx->globals[0] = an_mk (AN_T_PAIR, 0u, head);
      ctx->globals[1] = an_mk (AN_T_PAIR, 0u, tail);
    }
    else
    {
      an_heap_set (&ctx->vm, tail, 2u, an_mk (AN_T_PAIR, 0u, p));
      tail = p;
      ctx->globals[1] = an_mk (AN_T_PAIR, 0u, tail);
    }
  }

  if (ok)
  {
    ctx->vm.peak_live_words = ctx->vm.live_words;
    live_pct = (ctx->vm.live_words * 100u) / ctx->vm.long_end;
    min0 = ctx->vm.gc_minor_count;
    maj0 = ctx->vm.gc_major_count;
    fin0 = an_gc_fallback_finish_count (&ctx->vm);
    reb0 = an_gc_fallback_rebalance_count (&ctx->vm);
    ovf0 = ctx->vm.gc_mark_ovf_count;
    ctx->cause[0] = '\0';

    for (i = 0u; i < n_allocs; i++)
    {
      uint8_t ph0 = ctx->vm.gc_phase;
      uint8_t rph0 = ctx->vm.root_phase;
      uint32_t msp0 = ctx->vm.mark_sp;
      unsigned int key = irq_lock ();
      uint32_t t0 = bench_cyc_now ();
      uint32_t r = an_alloc (&ctx->vm, AN_HK_PAIR, 4u);
      uint32_t d = bench_cyc_now () - t0;
      irq_unlock (key);
      if (r == 0u)
      {
        ok = false;
        break;
      }
      if (ph0 == 0u && ctx->vm.gc_phase == 0u)
      {
        if (d > max_idle)
          max_idle = d;
      }
      else if (ph0 == 0u && ctx->vm.gc_phase == 1u)
      {
        if (d > max_start)
          max_start = d;
      }
      else if (ph0 == 1u)
      {
        if (rph0 < 6u && msp0 < 64u)
        {
          if (d > max_rscan)
            max_rscan = d;
        }
        else if (rph0 == 6u && msp0 == 0u)
        {
          if (d > max_final)
            max_final = d;
        }
        else
        {
          if (d > max_mark)
            max_mark = d;
        }
      }
      else if (ph0 == 2u)
      {
        if (d > max_sweep)
          max_sweep = d;
      }
      if (d > max_cyc)
      {
        max_cyc = d;
        max_idx = i;
        (void)snprintk (ctx->cause, sizeof (ctx->cause),
                        "ph=%u->%u rph=%u msp=%u", (unsigned int)ph0,
                        (unsigned int)ctx->vm.gc_phase, (unsigned int)rph0,
                        (unsigned int)msp0);
      }
      an_heap_set (&ctx->vm, r, 0u, an_int ((int32_t)(ring_only + i)));
      an_heap_set (&ctx->vm, r, 2u, an_null ());
      an_heap_set (&ctx->vm, tail, 2u, an_mk (AN_T_PAIR, 0u, r));
      tail = r;
      an_gc_root_barrier (&ctx->vm, an_mk (AN_T_PAIR, 0u, tail));
      ctx->globals[1] = an_mk (AN_T_PAIR, 0u, tail);
      {
        an_obj nh = an_heap_get (&ctx->vm, head, 2u);
        an_gc_root_barrier (&ctx->vm, nh);
        ctx->globals[0] = nh;
        head = nh.v;
      }
    }

    if (ok)
    {
      link_printf (
        ls,
        "  (rt-ring-33pct-8act (roots . 1248) (live-pct . %u) (allocs . %u) "
        "(idle-cyc . %u) (start-cyc . %u) (rscan-cyc . %u) (mark-cyc . %u) "
        "(final-cyc . %u) (sweep-cyc . %u) ",
        (unsigned int)live_pct, (unsigned int)n_allocs, (unsigned int)max_idle,
        (unsigned int)max_start, (unsigned int)max_rscan,
        (unsigned int)max_mark, (unsigned int)max_final,
        (unsigned int)max_sweep);
      link_printf (
        ls,
        "(max-cyc . %u) (max-us . %u) (at . %u) (peak-live-w . %u) "
        "(peak-live-pct . %u) (min . %u) (maj . %u) (fin . %u) (reb . %u) "
        "(ovf . %u) (why . \"%s\"))\n",
        (unsigned int)max_cyc, (unsigned int)gc_bench_cyc_to_us (max_cyc, hz),
        (unsigned int)max_idx, (unsigned int)ctx->vm.peak_live_words,
        (unsigned int)((ctx->vm.peak_live_words * 100u) / ctx->vm.long_end),
        (unsigned int)(ctx->vm.gc_minor_count - min0),
        (unsigned int)(ctx->vm.gc_major_count - maj0),
        (unsigned int)(an_gc_fallback_finish_count (&ctx->vm) - fin0),
        (unsigned int)(an_gc_fallback_rebalance_count (&ctx->vm) - reb0),
        (unsigned int)(ctx->vm.gc_mark_ovf_count - ovf0), ctx->cause);
    }
    else
    {
      link_write_str (ls, "  (rt-ring-33pct-8act (err . oom))\n");
    }
  }
  else
  {
    link_write_str (ls, "  (rt-ring-33pct-8act (err . setup))\n");
  }

  if (ctx->vm.heap != NULL)
  {
    os_free (ctx->vm.heap);
    ctx->vm.heap = NULL;
  }
  os_free (act_stk);
  os_free (main_stk);
  k_yield ();
}

static void run_gc_step_barrier_cost_case (link_state_t *ls,
                                           gc_bench_ctx_t *ctx, uint32_t hz)
{
  /* Compiled: (define (loop n acc) (if (= n 0) acc (loop (- n 1) (+ acc n))))
   *           (loop 10000 0) -> 50005000 */
  static const uint8_t prog_lef[] = {
    0x4cu, 0x45u, 0x46u, 0x00u, 0x06u, 0x01u, 0x00u, 0x00u, 0x00u, 0x08u, 0x00u,
    0x00u, 0x00u, 0x07u, 0x00u, 0x00u, 0x00u, 0x36u, 0x00u, 0x00u, 0x00u, 0x00u,
    0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x1fu, 0xe2u, 0x09u, 0x00u,
    0x00u, 0x03u, 0x03u, 0xffu, 0x01u, 0xe2u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u,
    0xc9u, 0xb1u, 0x00u, 0x0fu, 0xa0u, 0x04u, 0x02u, 0x40u, 0xa0u, 0x0du, 0x00u,
    0x01u, 0xe2u, 0x00u, 0x00u, 0x00u, 0x00u, 0x01u, 0xc3u, 0x02u, 0x01u, 0xc2u,
    0xa5u, 0x00u, 0xa0u, 0x0eu, 0xe2u, 0x0au, 0x00u, 0x00u, 0x00u, 0x00u, 0xe2u,
    0x00u, 0x00u, 0x00u, 0x27u, 0x10u, 0xe2u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u,
    0xa5u, 0x00u, 0xffu};
  an_config cfg;
  char err[AN_ERRMSG];
  uint32_t idle_cyc = 0u, mark_cyc = 0u;
  uint32_t r_idle = 0u, r_mark = 0u;
  an_status st;

  err[0] = '\0';
  memset (&ctx->prog, 0, sizeof (ctx->prog));
  st = an_load (prog_lef, (uint32_t)sizeof (prog_lef), AN_TIER_FULL, &ctx->prog,
                err, sizeof (err));
  if (st != AN_OK)
  {
    link_printf (ls, "  (barrier-cost (err . load-%d))\n", (int)st);
    return;
  }
  cfg.heap_bytes = 8192u;
  cfg.scratch_bytes = 0u;
  cfg.stack_slots = 64u;
  cfg.depth_limit = 64u;
  cfg.budget = 0u;
  cfg.tier = AN_TIER_FULL;
  st = an_vm_init (&ctx->vm, &ctx->prog, &cfg);
  if (st != AN_OK)
  {
    an_unload (&ctx->prog);
    link_write_str (ls, "  (barrier-cost (err . init))\n");
    return;
  }
  st = an_vm_boot (&ctx->vm);
  if (st == AN_OK)
  {
    unsigned int key;
    uint32_t t0;
    ctx->vm.gc_phase = 0u; /* IDLE */
    key = irq_lock ();
    t0 = bench_cyc_now ();
    st = an_vm_event (&ctx->vm, NULL, 0u, NULL);
    idle_cyc = bench_cyc_now () - t0;
    irq_unlock (key);
    r_idle = ctx->vm.result.v;

    ctx->vm.gc_phase = 1u; /* MARK (barrier slow path on every push/write) */
    ctx->vm.gc_major = true;
    ctx->vm.root_phase = 6u;
    key = irq_lock ();
    t0 = bench_cyc_now ();
    st = an_vm_event (&ctx->vm, NULL, 0u, NULL);
    mark_cyc = bench_cyc_now () - t0;
    irq_unlock (key);
    r_mark = ctx->vm.result.v;
    ctx->vm.gc_phase = 0u;
  }
#if defined(AN_GC_OBG_NO_ROOT_BARRIER)
  link_printf (
    ls,
    "  (barrier-cost (barrier . #f) (ok . %s) (idle-cyc . %u) "
    "(idle-us . %u) (mark-cyc . %u) (mark-us . %u))\n",
    (st == AN_OK && r_idle == 50005000u && r_mark == 50005000u) ? "#t" : "#f",
    (unsigned int)idle_cyc, (unsigned int)gc_bench_cyc_to_us (idle_cyc, hz),
    (unsigned int)mark_cyc, (unsigned int)gc_bench_cyc_to_us (mark_cyc, hz));
#else
  link_printf (
    ls,
    "  (barrier-cost (barrier . #t) (ok . %s) (idle-cyc . %u) "
    "(idle-us . %u) (mark-cyc . %u) (mark-us . %u))\n",
    (st == AN_OK && r_idle == 50005000u && r_mark == 50005000u) ? "#t" : "#f",
    (unsigned int)idle_cyc, (unsigned int)gc_bench_cyc_to_us (idle_cyc, hz),
    (unsigned int)mark_cyc, (unsigned int)gc_bench_cyc_to_us (mark_cyc, hz));
#endif
  an_vm_fini (&ctx->vm);
  an_unload (&ctx->prog);
  k_yield ();
}

static void run_gc_step_rt_ring_50pct_case (link_state_t *ls,
                                            gc_bench_ctx_t *ctx, uint32_t hz)
{
  const uint32_t heap_bytes = 49152u; /* 48 KiB = 12288 words */
  const uint32_t ring_len = 1228u;    /* 1228 * 5 = 6140 words = 50% live */
  const uint32_t n_allocs = 20000u;
  uint32_t head = 0u, tail = 0u, i;
  uint32_t max_idle = 0u, max_start = 0u, max_rscan = 0u, max_mark = 0u;
  uint32_t max_final = 0u, max_sweep = 0u, max_cyc = 0u, max_idx = 0u;
  uint32_t min0, maj0, fin0, reb0, ovf0, live_pct = 0u;
  bool ok = true;

  if (!gc_bench_init (ctx, heap_bytes, 0u))
  {
    link_write_str (ls, "  (rt-ring-50pct (err . init))\n");
    return;
  }

  an_gc_set_hard_rt (&ctx->vm, true, 52u);

  for (i = 0u; i < ring_len; i++)
  {
    uint32_t p = an_alloc (&ctx->vm, AN_HK_PAIR, 4u);
    if (p == 0u)
    {
      ok = false;
      break;
    }
    an_heap_set (&ctx->vm, p, 0u, an_int ((int32_t)i));
    an_heap_set (&ctx->vm, p, 2u, an_null ());
    if (head == 0u)
    {
      head = p;
      tail = p;
      ctx->globals[0] = an_mk (AN_T_PAIR, 0u, head);
      ctx->globals[1] = an_mk (AN_T_PAIR, 0u, tail);
    }
    else
    {
      an_heap_set (&ctx->vm, tail, 2u, an_mk (AN_T_PAIR, 0u, p));
      tail = p;
      ctx->globals[1] = an_mk (AN_T_PAIR, 0u, tail);
    }
  }

  if (ok)
  {
    ctx->vm.peak_live_words = ctx->vm.live_words;
    live_pct = (ctx->vm.live_words * 100u) / ctx->vm.long_end;
    min0 = ctx->vm.gc_minor_count;
    maj0 = ctx->vm.gc_major_count;
    fin0 = an_gc_fallback_finish_count (&ctx->vm);
    reb0 = an_gc_fallback_rebalance_count (&ctx->vm);
    ovf0 = ctx->vm.gc_mark_ovf_count;
    ctx->cause[0] = '\0';

    for (i = 0u; i < n_allocs; i++)
    {
      uint8_t ph0 = ctx->vm.gc_phase;
      uint8_t rph0 = ctx->vm.root_phase;
      uint32_t msp0 = ctx->vm.mark_sp;
      unsigned int key = irq_lock ();
      uint32_t t0 = bench_cyc_now ();
      uint32_t r = an_alloc (&ctx->vm, AN_HK_PAIR, 4u);
      uint32_t d = bench_cyc_now () - t0;
      irq_unlock (key);
      if (r == 0u)
      {
        ok = false;
        break;
      }
      if (ph0 == 0u && ctx->vm.gc_phase == 0u)
      {
        if (d > max_idle)
          max_idle = d;
      }
      else if (ph0 == 0u && ctx->vm.gc_phase == 1u)
      {
        if (d > max_start)
          max_start = d;
      }
      else if (ph0 == 1u)
      {
        if (rph0 < 6u && msp0 < 64u)
        {
          if (d > max_rscan)
            max_rscan = d;
        }
        else if (rph0 == 6u && msp0 == 0u)
        {
          if (d > max_final)
            max_final = d;
        }
        else
        {
          if (d > max_mark)
            max_mark = d;
        }
      }
      else if (ph0 == 2u)
      {
        if (d > max_sweep)
          max_sweep = d;
      }
      if (d > max_cyc)
      {
        max_cyc = d;
        max_idx = i;
        (void)snprintk (ctx->cause, sizeof (ctx->cause),
                        "ph=%u->%u rph=%u msp=%u", (unsigned int)ph0,
                        (unsigned int)ctx->vm.gc_phase, (unsigned int)rph0,
                        (unsigned int)msp0);
      }
      an_heap_set (&ctx->vm, r, 0u, an_int ((int32_t)(ring_len + i)));
      an_heap_set (&ctx->vm, r, 2u, an_null ());
      an_heap_set (&ctx->vm, tail, 2u, an_mk (AN_T_PAIR, 0u, r));
      tail = r;
      an_gc_root_barrier (&ctx->vm, an_mk (AN_T_PAIR, 0u, tail));
      ctx->globals[1] = an_mk (AN_T_PAIR, 0u, tail);
      {
        an_obj nh = an_heap_get (&ctx->vm, head, 2u);
        an_gc_root_barrier (&ctx->vm, nh);
        ctx->globals[0] = nh;
        head = nh.v;
      }
    }

    if (ok)
    {
      link_printf (
        ls,
        "  (rt-ring-50pct (live-pct . %u) (allocs . %u) (idle-cyc . %u) "
        "(start-cyc . %u) (rscan-cyc . %u) (mark-cyc . %u) (final-cyc . %u) "
        "(sweep-cyc . %u) ",
        (unsigned int)live_pct, (unsigned int)n_allocs, (unsigned int)max_idle,
        (unsigned int)max_start, (unsigned int)max_rscan,
        (unsigned int)max_mark, (unsigned int)max_final,
        (unsigned int)max_sweep);
      link_printf (
        ls,
        "(max-cyc . %u) (max-us . %u) (at . %u) (peak-live-w . %u) "
        "(peak-live-pct . %u) (min . %u) (maj . %u) (fin . %u) (reb . %u) "
        "(ovf . %u) (why . \"%s\"))\n",
        (unsigned int)max_cyc, (unsigned int)gc_bench_cyc_to_us (max_cyc, hz),
        (unsigned int)max_idx, (unsigned int)ctx->vm.peak_live_words,
        (unsigned int)((ctx->vm.peak_live_words * 100u) / ctx->vm.long_end),
        (unsigned int)(ctx->vm.gc_minor_count - min0),
        (unsigned int)(ctx->vm.gc_major_count - maj0),
        (unsigned int)(an_gc_fallback_finish_count (&ctx->vm) - fin0),
        (unsigned int)(an_gc_fallback_rebalance_count (&ctx->vm) - reb0),
        (unsigned int)(ctx->vm.gc_mark_ovf_count - ovf0), ctx->cause);
    }
    else
    {
      link_write_str (ls, "  (rt-ring-50pct (err . oom))\n");
    }
  }
  else
  {
    link_write_str (ls, "  (rt-ring-50pct (err . setup))\n");
  }

  if (ctx->vm.heap != NULL)
  {
    os_free (ctx->vm.heap);
    ctx->vm.heap = NULL;
  }
  k_yield ();
}

static void handle_cmd_gc_step_bench (link_state_t *ls)
{
#if defined(AN_GC_OBG)
  static const uint32_t lens[5] = {50u, 200u, 700u, 1400u, 2800u};
  gc_bench_ctx_t *ctx = (gc_bench_ctx_t *)os_malloc (sizeof (gc_bench_ctx_t));
  uint32_t hz = sys_clock_hw_cycles_per_sec ();
  uint32_t i;

  if (ctx == NULL)
  {
    link_write_str (ls, "(error nomem \"gc-step-bench ctx alloc failed\")\n");
    return;
  }
  bench_dwt_enable ();
  link_printf (ls,
               "((gc-step-bench (gc . %s) (hz . %u) (timer . dwt-cyccnt) "
               "(irq-masked . #t) "
               "(probes . #f))\n",
               gc_mode_name (), (unsigned int)hz);
  for (i = 0u; i < 5u; i++)
    run_gc_step_vec_case (ls, ctx, hz, lens[i]);
  run_gc_step_rt_ring_case (ls, ctx, hz);
  run_gc_step_rt_ring_8act_case (ls, ctx, hz);
  run_gc_step_rt_ring_50pct_case (ls, ctx, hz);
  run_gc_step_barrier_cost_case (ls, ctx, hz);
  run_gc_step_roots_case (ls, ctx, hz);
  link_write_str (ls, ")\n");
  os_free (ctx);
#else
  link_write_str (ls,
                  "(error unsupported \"gc-step-bench requires obg-ng\")\n");
#endif
}

static void handle_cmd_led (link_state_t *ls, const alonzo_cmd *cmd)
{
  const struct gpio_dt_spec *spec = &led_red;
  const char *name = "red";

  if (alonzo_usb_is_disk_mode ())
  {
    link_write_str (ls, "(error busy \"LED locked in USB Disk Mode\")\n");
    return;
  }

  switch (cmd->led_color)
  {
  case ALONZO_LED_RED:
    spec = &led_red;
    name = "red";
    break;
  case ALONZO_LED_GREEN:
    spec = &led_green;
    name = "green";
    break;
  case ALONZO_LED_BLUE:
    if (cmd->led_on && !g_ble_connected)
    {
      link_write_str (
        ls,
        "(error reserved \"blue LED is reserved for BLE connected state\")\n");
      return;
    }
    spec = &led_blue;
    name = "blue";
    break;
  case ALONZO_LED_WHITE:
    if (cmd->led_on)
    {
      link_write_str (
        ls,
        "(error reserved \"white LED is reserved for White Mode (DFU)\")\n");
      return;
    }
    spec = &led_white;
    name = "white";
    break;
  }

  if (spec == g_hb_led || spec == g_hb_led2)
    g_hb_override = true;

  if (gpio_is_ready_dt (spec))
    (void)gpio_pin_set_dt (spec, cmd->led_on ? 1 : 0);

  link_printf (ls, "(ok (led . %s) (state . %s))\n", name,
               cmd->led_on ? "#t" : "#f");
}

static void handle_cmd_usb_disk (link_state_t *ls, bool enable)
{
  int rc;

  if (g_xfer.active)
  {
    link_write_str (ls, "(error busy \"transfer in progress\")\n");
    return;
  }

  if (enable)
  {
    int drc;
    tf_release_mount ();
    sd_spi_wakeup ();
    drc = disk_access_init ("SD");
    if (drc != 0)
    {
      link_printf (ls, "(error no-sd \"TF card not ready (rc=%d)\")\n", drc);
      return;
    }
    link_write_str (ls, "(ok (usb-disk . #t))\n");
    k_msleep (150);
    rc = alonzo_usb_set_disk_mode (true);
    if (rc < 0)
    {
      link_printf (ls, "(error io \"usb-disk enable failed (%d)\")\n", rc);
      return;
    }
    /* Amber breathing (red + green) keeps blue reserved for BLE. */
    set_hb_mode (&led_red, &led_green, 125u);
  }
  else
  {
    link_write_str (ls, "(ok (usb-disk . #f))\n");
    k_msleep (150);
    rc = alonzo_usb_set_disk_mode (false);
    if (rc < 0)
    {
      link_printf (ls, "(error io \"usb-disk disable failed (%d)\")\n", rc);
      return;
    }
    set_hb_mode (g_ble_connected ? &led_blue : &led_green, NULL, 125u);
  }
}

static void handle_cmd_sd_diag (link_state_t *ls)
{
  const struct device *gpiob = DEVICE_DT_GET (DT_NODELABEL (gpiob));
  const struct device *spi1 = DEVICE_DT_GET (DT_NODELABEL (spi1));
  const struct gpio_dt_spec cs
    = GPIO_DT_SPEC_GET (DT_NODELABEL (spi1), cs_gpios);
  static const uint8_t ff10[10]
    = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
  static const uint8_t cmd0[6] = {0x40, 0x00, 0x00, 0x00, 0x00, 0x95};
  static const uint8_t ff8[8]
    = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
  uint8_t rx[8];
  int pb0 = -1;
  int spi_rc = -19;
  int drc;

  if (alonzo_usb_is_disk_mode ())
  {
    link_write_str (
      ls, "(error busy \"usb-disk mode active; run (usb-disk #f) first\")\n");
    return;
  }

  memset (rx, 0, sizeof (rx));
  if (device_is_ready (gpiob))
  {
    (void)gpio_pin_configure (gpiob, 0, GPIO_INPUT);
    pb0 = gpio_pin_get (gpiob, 0);
  }

  if (device_is_ready (spi1) && gpio_is_ready_dt (&cs))
  {
    struct spi_config cfg;
    struct spi_buf tx_init = {.buf = (void *)ff10, .len = sizeof (ff10)};
    struct spi_buf_set txs_init = {.buffers = &tx_init, .count = 1u};
    struct spi_buf tx_cmd = {.buf = (void *)cmd0, .len = sizeof (cmd0)};
    struct spi_buf_set txs_cmd = {.buffers = &tx_cmd, .count = 1u};
    struct spi_buf tx_poll = {.buf = (void *)ff8, .len = sizeof (ff8)};
    struct spi_buf_set txs_poll = {.buffers = &tx_poll, .count = 1u};
    struct spi_buf rx_poll = {.buf = rx, .len = sizeof (rx)};
    struct spi_buf_set rxs_poll = {.buffers = &rx_poll, .count = 1u};

    memset (&cfg, 0, sizeof (cfg));
    cfg.frequency = 400000u;
    cfg.operation = SPI_WORD_SET (8);

    (void)gpio_pin_configure_dt (&cs, GPIO_OUTPUT_INACTIVE);
    k_msleep (5);
    spi_rc = spi_write (spi1, &cfg, &txs_init);
    if (spi_rc == 0)
    {
      (void)gpio_pin_set_dt (&cs, 1);
      spi_rc = spi_write (spi1, &cfg, &txs_cmd);
      if (spi_rc == 0)
        spi_rc = spi_transceive (spi1, &cfg, &txs_poll, &rxs_poll);
      (void)gpio_pin_set_dt (&cs, 0);
    }
  }

  drc = disk_access_init ("SD");
  link_printf (ls,
               "((pb0 . %d) (spi-rc . %d) "
               "(cmd0 . \"%02x %02x %02x %02x %02x %02x %02x %02x\") "
               "(disk-init . %d))\n",
               pb0, spi_rc, rx[0], rx[1], rx[2], rx[3], rx[4], rx[5], rx[6],
               rx[7], drc);
}

static void dispatch_line (link_state_t *ls)
{
  alonzo_cmd cmd;

  if (!alonzo_listener_parse (ls->line, ls->line_len, &cmd))
  {
    link_write_str (ls, "(error syntax \"invalid command; try (help)\")\n");
    ls->line_len = 0u;
    link_prompt (ls);
    return;
  }
  ls->line_len = 0u;

  switch (cmd.kind)
  {
  case ALONZO_CMD_EMPTY:
    break;
  case ALONZO_CMD_HELP:
    link_write_str (
      ls, "((help) (ls) (run \"f.lef\") (run builtin) (boot \"f.lef\") "
          "(rm \"f.lef\") (cat \"file\") (info) (gc) (gc-stats) (gc-bench) "
          "(led 'color #t|#f) (usb-disk #t|#f) (sd-diag) (reset))\n");
    break;
  case ALONZO_CMD_LS:
    handle_cmd_ls (ls);
    break;
  case ALONZO_CMD_RUN:
    handle_cmd_run (ls, &cmd);
    break;
  case ALONZO_CMD_BOOT:
    handle_cmd_boot (ls, (const char *)cmd.arg);
    break;
  case ALONZO_CMD_RM:
    handle_cmd_rm (ls, (const char *)cmd.arg);
    break;
  case ALONZO_CMD_CAT:
    handle_cmd_cat (ls, (const char *)cmd.arg);
    break;
  case ALONZO_CMD_INFO:
    handle_cmd_info (ls);
    break;
  case ALONZO_CMD_GC:
    link_printf (ls, "(ok (gc . %s) (last-cycles . %u))\n", gc_mode_name (),
                 (unsigned int)g_gc_stats.gc_count);
    break;
  case ALONZO_CMD_GC_STATS:
    handle_cmd_gc_stats (ls);
    break;
  case ALONZO_CMD_GC_BENCH:
    handle_cmd_gc_bench (ls);
    break;
  case ALONZO_CMD_GC_STEP_BENCH:
    handle_cmd_gc_step_bench (ls);
    break;
  case ALONZO_CMD_LED:
    handle_cmd_led (ls, &cmd);
    break;
  case ALONZO_CMD_USB_DISK:
    handle_cmd_usb_disk (ls, cmd.usb_disk_on);
    break;
  case ALONZO_CMD_SD_DIAG:
    handle_cmd_sd_diag (ls);
    break;
  case ALONZO_CMD_RESET:
    link_write_str (ls, "(ok (reset . #t))\n");
    k_msleep (50);
    sys_reboot (SYS_REBOOT_COLD);
    break;
  default:
    link_write_str (ls, "(error syntax \"unknown command\")\n");
    break;
  }

  link_prompt (ls);
}

static void xfer_cleanup (bool unlink_tmp)
{
  if (g_xfer.file_open)
  {
    (void)fs_close (&g_xfer.file);
    g_xfer.file_open = false;
  }
  if (unlink_tmp && g_tf_mounted)
    (void)fs_unlink (ALONZO_XFER_TMP_PATH);
  if (g_xfer.ram_buf)
  {
    os_free (g_xfer.ram_buf);
    g_xfer.ram_buf = NULL;
  }
  g_xfer.active = false;
  g_xfer.total_size = 0u;
  g_xfer.received = 0u;
  g_xfer.crc32 = 0xFFFFFFFFu;
  g_xfer.target_path[0] = '\0';
}

static void handle_xfer_begin (link_state_t *ls, const alonzo_frame *f)
{
  alonzo_xfer_begin_info b;

  if (g_xfer.active)
    xfer_cleanup (true);

  if (!alonzo_parse_xfer_begin (f, &b))
  {
    link_send_ack (ls, f->seq, false, XFER_ERR_ARG);
    return;
  }

  g_xfer.link = ls->id;
  g_xfer.kind = b.kind;
  g_xfer.total_size = b.total_size;
  g_xfer.received = 0u;
  g_xfer.crc32 = 0xFFFFFFFFu;

  if (b.kind == ALONZO_XFER_LEF_RAM)
  {
    g_xfer.ram_buf = os_malloc (b.total_size);
    if (!g_xfer.ram_buf)
    {
      xfer_cleanup (false);
      link_send_ack (ls, f->seq, false, XFER_ERR_NOMEM);
      return;
    }
    g_xfer.active = true;
    link_send_ack (ls, f->seq, true, XFER_OK);
    return;
  }

  if (alonzo_usb_is_disk_mode ())
  {
    xfer_cleanup (false);
    link_send_ack (ls, f->seq, false, XFER_ERR_STATE);
    return;
  }

  if (!tf_ensure_mount ())
  {
    xfer_cleanup (false);
    link_send_ack (ls, f->seq, false, XFER_ERR_FS);
    return;
  }

  if (b.kind == ALONZO_XFER_FIRMWARE)
  {
    const char *nm = (const char *)b.name;
    if (strcmp (nm, "firmware.bin") != 0 && strcmp (nm, "ble.bin") != 0
        && strcmp (nm, "FR8010H.FLM") != 0)
    {
      xfer_cleanup (false);
      tf_release_mount ();
      link_send_ack (ls, f->seq, false, XFER_ERR_ARG);
      return;
    }
    make_sd_path (g_xfer.target_path, nm);
  }
  else
  {
    make_sd_path (g_xfer.target_path, (const char *)b.name);
  }

  fs_file_t_init (&g_xfer.file);
  if (fs_open (&g_xfer.file, ALONZO_XFER_TMP_PATH,
               FS_O_CREATE | FS_O_WRITE | FS_O_TRUNC)
      != 0)
  {
    xfer_cleanup (false);
    tf_release_mount ();
    link_send_ack (ls, f->seq, false, XFER_ERR_FS);
    return;
  }

  g_xfer.file_open = true;
  g_xfer.active = true;
  link_send_ack (ls, f->seq, true, XFER_OK);
}

static void handle_xfer_data (link_state_t *ls, const alonzo_frame *f)
{
  alonzo_xfer_data_info d;

  if (!g_xfer.active || g_xfer.link != ls->id)
  {
    link_send_ack (ls, f->seq, false, XFER_ERR_STATE);
    return;
  }
  if (!alonzo_parse_xfer_data (f, &d))
  {
    link_send_ack (ls, f->seq, false, XFER_ERR_ARG);
    return;
  }
  if (d.offset != g_xfer.received
      || d.data_len > (g_xfer.total_size - g_xfer.received))
  {
    link_send_ack (ls, f->seq, false, XFER_ERR_SEQ);
    return;
  }

  if (g_xfer.kind == ALONZO_XFER_LEF_RAM)
  {
    if (d.data_len > 0u)
      memcpy (g_xfer.ram_buf + g_xfer.received, d.data, d.data_len);
  }
  else if (d.data_len > 0u)
  {
    if (fs_write (&g_xfer.file, d.data, d.data_len) != (ssize_t)d.data_len)
    {
      xfer_cleanup (true);
      link_send_ack (ls, f->seq, false, XFER_ERR_FS);
      return;
    }
  }

  g_xfer.crc32 = alonzo_crc32_update (g_xfer.crc32, d.data, d.data_len);
  g_xfer.received += d.data_len;
  link_send_ack (ls, f->seq, true, XFER_OK);
}

static void handle_xfer_end (link_state_t *ls, const alonzo_frame *f)
{
  alonzo_xfer_end_info e;
  uint32_t final_crc;

  if (!g_xfer.active || g_xfer.link != ls->id)
  {
    link_send_ack (ls, f->seq, false, XFER_ERR_STATE);
    return;
  }
  if (!alonzo_parse_xfer_end (f, &e))
  {
    link_send_ack (ls, f->seq, false, XFER_ERR_ARG);
    return;
  }

  final_crc = ~g_xfer.crc32;
  if (g_xfer.received != g_xfer.total_size || final_crc != e.crc32)
  {
    xfer_cleanup (true);
    link_send_ack (ls, f->seq, false, XFER_ERR_CRC);
    return;
  }

  if (g_xfer.kind == ALONZO_XFER_LEF_RAM)
  {
    uint8_t *ram = g_xfer.ram_buf;
    uint32_t len = g_xfer.total_size;
    uint32_t gc = 0u;
    char err[AN_ERRMSG];
    an_status st;
    bool saved_framed = ls->reply_framed;

    g_xfer.ram_buf = NULL;
    xfer_cleanup (false);

    link_send_ack (ls, f->seq, true, XFER_OK);

    ls->reply_framed = true;
    err[0] = '\0';
    st = run_lef_for_link (ls, ram, len, &gc, err, sizeof (err));
    os_free (ram);
    if (status_is_ok (st))
      link_printf (ls, "(ok (status . %s) (gc . %u))\n", an_status_name (st),
                   (unsigned int)gc);
    else
      link_printf (ls, "(error %s \"%s\")\n", an_status_name (st), err);
    ls->reply_framed = saved_framed;
    return;
  }

  if (fs_sync (&g_xfer.file) != 0)
  {
    xfer_cleanup (true);
    link_send_ack (ls, f->seq, false, XFER_ERR_FS);
    return;
  }
  (void)fs_close (&g_xfer.file);
  g_xfer.file_open = false;

  (void)fs_unlink (g_xfer.target_path);
  if (fs_rename (ALONZO_XFER_TMP_PATH, g_xfer.target_path) != 0)
  {
    xfer_cleanup (true);
    link_send_ack (ls, f->seq, false, XFER_ERR_FS);
    return;
  }

  xfer_cleanup (false);
  link_send_ack (ls, f->seq, true, XFER_OK);
}

static void handle_frame (link_state_t *ls)
{
  const alonzo_frame *f = &ls->rx.frame;

  switch (f->type)
  {
  case ALONZO_FT_CONSOLE_RX:
  {
    uint16_t i;
    bool saved = ls->reply_framed;
    ls->reply_framed = true;
    for (i = 0u; i < f->len; i++)
    {
      uint8_t c = f->payload[i];
      if (c == (uint8_t)'\r' || c == (uint8_t)'\n')
      {
        if (ls->line_len > 0u)
          dispatch_line (ls);
      }
      else if (ls->line_len < ALONZO_LISTENER_LINE_MAX)
      {
        ls->line[ls->line_len++] = c;
      }
    }
    if (ls->line_len > 0u)
      dispatch_line (ls);
    ls->reply_framed = saved;
    break;
  }

  case ALONZO_FT_LINK_STATE:
    if (ls->id == LINK_BLE && f->len >= 1u)
    {
      g_ble_connected = (f->payload[0] != 0u);
      if (!alonzo_usb_is_disk_mode ())
        set_hb_mode (g_ble_connected ? &led_blue : &led_green, NULL, 125u);
    }
    break;

  case ALONZO_FT_XFER_BEGIN:
    handle_xfer_begin (ls, f);
    break;
  case ALONZO_FT_XFER_DATA:
    handle_xfer_data (ls, f);
    break;
  case ALONZO_FT_XFER_END:
    handle_xfer_end (ls, f);
    break;
  case ALONZO_FT_XFER_ABORT:
    if (g_xfer.active && g_xfer.link == ls->id)
      xfer_cleanup (true);
    link_send_ack (ls, f->seq, true, XFER_OK);
    break;
  case ALONZO_FT_PUBSUB:
    g_pubsub_link = ls->id;
    g_pubsub_link_pinned = true;
    if (vos_zephyr_link_rx_push (f->payload, f->len) != AN_VOS_OK)
      g_pubsub_rx_drops++;
    break;
  default:
    link_send_ack (ls, f->seq, false, XFER_ERR_ARG);
    break;
  }
}

static void link_feed_byte (link_state_t *ls, uint8_t b)
{
  alonzo_frame_rc rc = alonzo_frame_rx_feed (&ls->rx, b);

  if (rc == ALONZO_FRAME_READY)
  {
    handle_frame (ls);
    return;
  }
  if (rc != ALONZO_FRAME_PLAIN_BYTE)
    return;

  if (ls->id == LINK_USB)
  {
    if (b == (uint8_t)'\r' || b == (uint8_t)'\n')
    {
      link_write_str (ls, "\n");
      dispatch_line (ls);
    }
    else if (b == 0x08u || b == 0x7Fu)
    {
      if (ls->line_len > 0u)
      {
        ls->line_len--;
        link_write_str (ls, "\b \b");
      }
    }
    else if (b >= 0x20u && b <= 0x7Eu)
    {
      if (ls->line_len < ALONZO_LISTENER_LINE_MAX)
      {
        ls->line[ls->line_len++] = b;
        link_write_bytes (ls, &b, 1u);
      }
    }
  }
  else
  {
    if (b == (uint8_t)'\r' || b == (uint8_t)'\n')
    {
      if (ls->line_len > 0u)
        dispatch_line (ls);
    }
    else if (b >= 0x20u && b <= 0x7Eu
             && ls->line_len < ALONZO_LISTENER_LINE_MAX)
    {
      ls->line[ls->line_len++] = b;
    }
  }
}

static void poll_links (void)
{
  uint8_t buf[64];
  int32_t n;
  int32_t i;

  n = os_read (buf, sizeof (buf), 0u);
  if (n > 0)
  {
    for (i = 0; i < n; i++)
      link_feed_byte (&g_links[LINK_USB], buf[i]);
  }

#if HAS_BLE_UART
  if (g_ble_uart_ready)
  {
    uint32_t got = ring_buf_get (&ble_rx_rb, buf, sizeof (buf));
    uint32_t j;
    for (j = 0u; j < got; j++)
      link_feed_byte (&g_links[LINK_BLE], buf[j]);
  }
#endif
}

static bool console_dtr_active (void)
{
  uint32_t dtr = 0u;

  if (!device_is_ready (console_dev))
    return false;
  if (uart_line_ctrl_get (console_dev, UART_LINE_CTRL_DTR, &dtr) != 0)
    return false;
  return dtr != 0u;
}

static void print_banner (void)
{
  char uid[27];

  get_uid_hex (uid);
  printk ("animula-ng %s on %s (%s), gc=%s, pool=%d KiB, uid=%s\n",
          ALONZO_FW_VERSION, os_platform (), os_board_id (), gc_mode_name (),
          CONFIG_ANIMULA_POOL_KB, uid);
}

static an_status run_boot_program (void)
{
  char cfg_name[ALONZO_XFER_NAME_MAX + 1u];
  char path[ALONZO_PATH_MAX];
  uint8_t *tf_buf = NULL;
  uint32_t lef_len = 0u;
  uint32_t gc_count = 0u;
  const uint8_t *src;
  const char *label;
  an_status st;

  print_banner ();

  if (tf_ensure_mount ())
  {
    if (read_boot_cfg (cfg_name))
    {
      make_sd_path (path, cfg_name);
      tf_buf = load_lef_from_tf (path, &lef_len);
      label = path;
    }
    if (!tf_buf)
    {
      tf_buf = load_lef_from_tf (ALONZO_PROGRAM_PATH, &lef_len);
      label = ALONZO_PROGRAM_PATH;
    }
  }

  if (tf_buf)
  {
    src = tf_buf;
  }
  else
  {
    src = alonzo_demo_lef;
    lef_len = (uint32_t)sizeof (alonzo_demo_lef);
    label = "builtin:demo/hello.scm";
  }

  printk ("animula: running %s (%u bytes)\n", label, (unsigned int)lef_len);
  st = run_lef_for_link (NULL, src, lef_len, &gc_count, NULL, 0u);
  printk ("animula: done status=%s gc=%u\n", an_status_name (st),
          (unsigned int)gc_count);

  if (tf_buf)
    os_free (tf_buf);

  /* Leave TF unmounted if no active transfer so card swaps are safe. */
  tf_release_mount ();
  return st;
}

static int32_t alonzo_link_tx_cb (const uint8_t *buf, size_t len)
{
  link_id_t dst = g_ble_connected ? LINK_BLE : LINK_USB;
  if (g_pubsub_link_pinned && (g_pubsub_link == LINK_USB || g_ble_connected))
    dst = g_pubsub_link;
  link_state_t *ls = &g_links[dst];
  if (len > ALONZO_FRAME_MAX_PAYLOAD)
    return AN_VOS_EINVAL;
  link_send_frame (ls, ALONZO_FT_PUBSUB, ls->tx_seq++, buf, (uint16_t)len);
  return (int32_t)len;
}

int main (void)
{
  an_status st;
  int wait_i;

  g_links[LINK_USB].id = LINK_USB;
  alonzo_frame_rx_init (&g_links[LINK_USB].rx);
  g_links[LINK_BLE].id = LINK_BLE;
  alonzo_frame_rx_init (&g_links[LINK_BLE].rx);
  g_xfer.crc32 = 0xFFFFFFFFu;

  board_io_init ();
  vos_zephyr_set_led_hook (on_vm_led_write);
  vos_zephyr_set_fs_mount_hook (tf_ensure_mount);
  vos_zephyr_set_link_tx_hook (alonzo_link_tx_cb);
  /* Instant green LED feedback during USB enumeration (zero timer IRQ load). */
  if (gpio_is_ready_dt (&led_green))
    (void)gpio_pin_set_dt (&led_green, 1);
  k_msleep (5);

  /* Hold SW3 (BTN_0 / PA1) at boot to enter USB Disk Mode (amber breathing,
   * keeps blue for BLE). */
  if (user_btn.port && gpio_is_ready_dt (&user_btn)
      && gpio_pin_get_dt (&user_btn) > 0)
  {
    int drc;
    int urc;
    sd_spi_wakeup ();
    drc = disk_access_init ("SD");
    urc = (drc == 0) ? alonzo_usb_set_disk_mode (true) : drc;
    if (urc == 0)
      set_hb_mode (&led_red, &led_green, 125u); /* ~4.0 s amber breathing */
    else
      set_hb_mode (&led_red, NULL, 30u); /* ~0.96 s smooth red pulse */
    printk ("animula: usb-disk boot mode status=%d\n", urc);
  }
  else
  {
    /* Give a host terminal up to 0.5s to assert DTR; start breathing fast. */
    for (wait_i = 0; wait_i < 5; wait_i++)
    {
      if (console_dtr_active ())
      {
        g_had_dtr = true;
        k_msleep (100);
        break;
      }
      k_msleep (100);
    }

    st = run_boot_program ();
    if (status_is_ok (st))
      set_hb_mode (&led_green, NULL, 125u); /* ~4.0 s smooth green breathing */
    else
      set_hb_mode (&led_red, NULL, 30u); /* ~0.96 s smooth red pulse */
  }

  link_prompt (&g_links[LINK_USB]);
#if HAS_BLE_UART
  ble_uart_enable_rx ();
#endif
  k_timer_start (&g_hb_timer, K_USEC (400), K_USEC (400));

  while (1)
  {
    if (!g_had_dtr && console_dtr_active ())
    {
      g_had_dtr = true;
      k_msleep (100);
      print_banner ();
      link_prompt (&g_links[LINK_USB]);
    }

    poll_links ();

    k_msleep (2);
  }

  return 0;
}

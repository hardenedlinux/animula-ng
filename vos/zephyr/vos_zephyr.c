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
 * Generic VOS implementation for Zephyr RTOS 4.5.x.
 *
 * Uses a fixed static memory region managed by vos/boom/boom_pool.c (zero
 * dynamic kernel heap allocation).  The VM console defaults to USART2 (BLE
 * link on Alonzo) unless CONFIG_ANIMULA_CONSOLE_ON_USART1 is enabled, in
 * which case it uses zephyr,console (USART1).
 */
#include "vos_zephyr.h"
#include "../boom/boom_pool.h"
#include "../vos.h"

#include <string.h>

#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/drivers/gpio.h>
#if defined(CONFIG_I2C)
#include <zephyr/drivers/i2c.h>
#endif
#if defined(CONFIG_SPI)
#include <zephyr/drivers/spi.h>
#endif
#include <zephyr/drivers/uart.h>
#if defined(CONFIG_FILE_SYSTEM)
#include <zephyr/fs/fs.h>
#endif
#if defined(CONFIG_NET_SOCKETS)
#include <zephyr/net/socket.h>
#if defined(CONFIG_NET_SOCKETS_SOCKOPT_TLS)
#include <zephyr/net/tls_credentials.h>
#endif
#endif
#if defined(CONFIG_PWM)
#include <zephyr/drivers/pwm.h>
#endif
#if defined(CONFIG_ADC)
#include <zephyr/drivers/adc.h>
#endif
#if defined(CONFIG_WATCHDOG)
#include <zephyr/drivers/watchdog.h>
#endif
#if defined(CONFIG_ENTROPY_GENERATOR)
#include <zephyr/random/random.h>
#endif
#if defined(CONFIG_HWINFO)
#include <zephyr/drivers/hwinfo.h>
#endif
#if defined(CONFIG_ANIMULA_XIP_FLASH)
#include <zephyr/drivers/flash.h>
#endif
#if defined(CONFIG_WIFI)
#include <zephyr/net/net_if.h>
#include <zephyr/net/wifi_mgmt.h>
#endif
#include <zephyr/kernel.h>
#include <zephyr/sys/printk.h>
#include <zephyr/sys/reboot.h>
#include <zephyr/sys/ring_buffer.h>

#ifndef CONFIG_ANIMULA_POOL_KB
#define CONFIG_ANIMULA_POOL_KB 64
#endif

#ifndef CONFIG_ANIMULA_RX_RING_BYTES
#define CONFIG_ANIMULA_RX_RING_BYTES 512
#endif

#if defined(CONFIG_ANIMULA_CONSOLE_ON_USART1)
#define ANIMULA_UART_NODE DT_CHOSEN (zephyr_console)
#elif DT_NODE_HAS_STATUS(DT_NODELABEL(usart2), okay)
#define ANIMULA_UART_NODE DT_NODELABEL (usart2)
#else
#define ANIMULA_UART_NODE DT_CHOSEN (zephyr_console)
#endif

static uint8_t
  animula_pool_buf[CONFIG_ANIMULA_POOL_KB * 1024u] __aligned (sizeof (void *));
static boom_pool animula_pool;
static bool pool_ready;
static uint8_t *tx_cap_buf;
static void (*tx_stream_cb) (const uint8_t *, size_t, void *);
static void *tx_stream_ctx;
static size_t tx_cap_max;
static size_t tx_cap_len;

static const struct device *const uart_dev = DEVICE_DT_GET (ANIMULA_UART_NODE);
RING_BUF_DECLARE (animula_rx_rb, CONFIG_ANIMULA_RX_RING_BYTES);
K_SEM_DEFINE (animula_rx_sem, 0, 1);
static bool uart_ready;

static void uart_rx_isr (const struct device *dev, void *user_data)
{
  ARG_UNUSED (user_data);

  uart_irq_update (dev);
  if (uart_irq_is_pending (dev) > 0 && uart_irq_rx_ready (dev) > 0)
  {
    uint8_t tmp[32];
    int n;
    bool got_any = false;

    do
    {
      n = uart_fifo_read (dev, tmp, sizeof (tmp));
      if (n > 0)
      {
        (void)ring_buf_put (&animula_rx_rb, tmp, (uint32_t)n);
        got_any = true;
      }
    } while (n == (int)sizeof (tmp));

    if (got_any)
      k_sem_give (&animula_rx_sem);
  }
}

static void zephyr_uart_ensure (void)
{
  if (uart_ready)
    return;
  if (!device_is_ready (uart_dev))
    return;
  if (uart_irq_callback_user_data_set (uart_dev, uart_rx_isr, NULL) == 0)
  {
    uart_irq_rx_enable (uart_dev);
    uart_ready = true;
  }
}

static void zephyr_pool_ensure (void)
{
  if (!pool_ready)
  {
    boom_pool_init (&animula_pool, animula_pool_buf, sizeof (animula_pool_buf));
    pool_ready = true;
  }
}

void *os_malloc (size_t size)
{
  zephyr_pool_ensure ();
  return boom_pool_alloc (&animula_pool, size);
}

void os_free (void *ptr)
{
  if (pool_ready)
    boom_pool_free (&animula_pool, ptr);
}

#if defined(CONFIG_ANIMULA_XIP_FLASH)
#define ANIMULA_XIP_OFF ((off_t)CONFIG_ANIMULA_XIP_FLASH_OFFSET)
#define ANIMULA_XIP_SIZE ((size_t)CONFIG_ANIMULA_XIP_FLASH_SIZE)
#define ANIMULA_XIP_BASE \
  ((uintptr_t)CONFIG_FLASH_BASE_ADDRESS + (uintptr_t)ANIMULA_XIP_OFF)

static const struct device *const xip_flash_dev
  = DEVICE_DT_GET (DT_CHOSEN (zephyr_flash_controller));
static size_t xip_pos;
static bool xip_scanned;

static void xip_scan_once (void)
{
  const uint32_t *base = (const uint32_t *)ANIMULA_XIP_BASE;
  size_t words = ANIMULA_XIP_SIZE / sizeof (uint32_t);
  size_t i = words;
  while (i > 0u && base[i - 1u] == 0xFFFFFFFFu)
    i--;
  xip_pos = i * sizeof (uint32_t);
  xip_scanned = true;
}

bool os_xip_owns (const void *ptr)
{
  uintptr_t a = (uintptr_t)ptr;
  return a >= ANIMULA_XIP_BASE && a < ANIMULA_XIP_BASE + ANIMULA_XIP_SIZE;
}

bool os_xip_reserve (size_t total_bytes)
{
  size_t aligned = (total_bytes + 3u) & ~3u;
  if (aligned == 0u || aligned > ANIMULA_XIP_SIZE)
    return false;
  if (!device_is_ready (xip_flash_dev))
    return false;
  if (!xip_scanned)
    xip_scan_once ();
  if (xip_pos + aligned > ANIMULA_XIP_SIZE)
  {
    if (flash_erase (xip_flash_dev, ANIMULA_XIP_OFF, ANIMULA_XIP_SIZE) != 0)
      return false;
    xip_pos = 0u;
  }
  return true;
}

const void *os_xip_store (const void *data, size_t len)
{
  const uint8_t *src = (const uint8_t *)data;
  size_t aligned = (len + 3u) & ~3u;
  size_t full = len & ~3u;
  size_t tail = len - full;
  uintptr_t addr;

  if (!data || len == 0u || !device_is_ready (xip_flash_dev))
    return NULL;
  if (!xip_scanned)
    xip_scan_once ();
  if (xip_pos + aligned > ANIMULA_XIP_SIZE)
    return NULL;

  addr = ANIMULA_XIP_BASE + xip_pos;
  if (full > 0u)
  {
    if (flash_write (xip_flash_dev, ANIMULA_XIP_OFF + (off_t)xip_pos, src, full)
        != 0)
      return NULL;
  }
  if (tail > 0u)
  {
    uint8_t pad[4] = {0xFFu, 0xFFu, 0xFFu, 0xFFu};
    memcpy (pad, src + full, tail);
    if (flash_write (xip_flash_dev, ANIMULA_XIP_OFF + (off_t)(xip_pos + full),
                     pad, sizeof (pad))
        != 0)
      return NULL;
  }
  xip_pos += aligned;
  return (const void *)addr;
}
#else
bool os_xip_owns (const void *ptr)
{
  ARG_UNUSED (ptr);
  return false;
}

bool os_xip_reserve (size_t total_bytes)
{
  ARG_UNUSED (total_bytes);
  return false;
}

const void *os_xip_store (const void *data, size_t len)
{
  ARG_UNUSED (data);
  ARG_UNUSED (len);
  return NULL;
}
#endif

void os_write (const char *buf, size_t len)
{
  size_t i;

  if (!buf || len == 0u)
    return;

  if (tx_stream_cb != NULL)
  {
    tx_stream_cb ((const uint8_t *)buf, len, tx_stream_ctx);
    return;
  }

  if (tx_cap_buf != NULL)
  {
    for (i = 0u; i < len && tx_cap_len < tx_cap_max; i++)
      tx_cap_buf[tx_cap_len++] = (uint8_t)buf[i];
  }

  if (!device_is_ready (uart_dev))
    return;
  for (i = 0u; i < len; i++)
  {
    if (buf[i] == '\n' && (i == 0u || buf[i - 1u] != '\r'))
      uart_poll_out (uart_dev, '\r');
    uart_poll_out (uart_dev, (unsigned char)buf[i]);
  }
}

void vos_zephyr_pool_stats (size_t *used, size_t *peak)
{
  zephyr_pool_ensure ();
  if (used)
    *used = animula_pool.used;
  if (peak)
    *peak = animula_pool.peak;
}

void vos_zephyr_tx_capture_begin (uint8_t *buf, size_t cap)
{
  tx_cap_buf = buf;
  tx_cap_max = cap;
  tx_cap_len = 0u;
}

size_t vos_zephyr_tx_capture_end (void)
{
  size_t n = tx_cap_len;
  tx_cap_buf = NULL;
  tx_cap_max = 0u;
  tx_cap_len = 0u;
  return n;
}

void vos_zephyr_set_tx_stream_hook (void (*cb) (const uint8_t *buf, size_t len,
                                                void *ctx),
                                    void *ctx)
{
  tx_stream_cb = cb;
  tx_stream_ctx = ctx;
}

int32_t os_read (uint8_t *buf, size_t cap, uint32_t timeout_ms)
{
  uint32_t got;
  k_timeout_t to;
  int rc;

  if (!buf || cap == 0u)
    return AN_VOS_EINVAL;
  if (cap > (size_t)INT32_MAX)
    cap = (size_t)INT32_MAX;

  zephyr_uart_ensure ();
  if (!uart_ready)
    return AN_VOS_ENOTSUP;

  got = ring_buf_get (&animula_rx_rb, buf, (uint32_t)cap);
  if (got > 0u)
    return (int32_t)got;

  if (timeout_ms == 0u)
    return AN_VOS_EAGAIN;

  to = (timeout_ms == UINT32_MAX) ? K_FOREVER : K_MSEC (timeout_ms);
  rc = k_sem_take (&animula_rx_sem, to);
  if (rc == -EAGAIN || rc == -ETIMEDOUT)
    return AN_VOS_ETIMEDOUT;
  if (rc != 0)
    return AN_VOS_EIO;

  got = ring_buf_get (&animula_rx_rb, buf, (uint32_t)cap);
  return (got > 0u) ? (int32_t)got : AN_VOS_EAGAIN;
}

int32_t os_sleep_us (uint32_t us)
{
  (void)k_usleep ((int32_t)((us > (uint32_t)INT32_MAX) ? INT32_MAX : us));
  return AN_VOS_OK;
}

void os_log (int level, const char *msg)
{
  static const char *const tag[] = {"error", "warning", "info", "debug"};
  printk ("animula: %s: %s\n", tag[(level < 0 || level > 3) ? 0 : level],
          msg ? msg : "");
}

uint64_t os_time_ns (void)
{
  return (uint64_t)k_ticks_to_ns_floor64 (k_uptime_ticks ());
}

const char *os_platform (void)
{
  return "zephyr";
}

const char *os_board_id (void)
{
#if defined(CONFIG_BOARD)
#if defined(CONFIG_BOARD_REVISION)
  if (CONFIG_BOARD_REVISION[0] != '\0')
    return CONFIG_BOARD "@" CONFIG_BOARD_REVISION;
#endif
  return CONFIG_BOARD "@1.0.0";
#else
  return "zephyr-generic";
#endif
}

/* --------------------------------------------------------------------------
 * Integer-indexed peripheral table (O(1), zero symbol allocation).
 *
 * GPIO indices (Alonzo):
 *   0 = led0 (red)    1 = led1 (green)  2 = led2 (blue)  3 = sw0 (user btn)
 *   4 = PB8           5 = PB9           6 = PB5          7 = PB6
 *   8 = PB7
 *   NOTE: led3 (white LED / PA15) is intentionally excluded to preserve the
 *   DFU White Mode invariant.
 *
 * I2C bus indices: 2 = i2c2, 3 = i2c3 (0 and 1 are NULL).
 * SPI bus indices: 2 = spi2 (1 is NULL to protect TF card spi1).
 * -------------------------------------------------------------------------- */

static void (*g_led_hook) (uint32_t pin);

void vos_zephyr_set_led_hook (void (*cb) (uint32_t pin))
{
  g_led_hook = cb;
}

static const struct gpio_dt_spec zephyr_gpio_tab[] = {
  GPIO_DT_SPEC_GET_OR (DT_ALIAS (led0), gpios, {0}),
  GPIO_DT_SPEC_GET_OR (DT_ALIAS (led1), gpios, {0}),
  GPIO_DT_SPEC_GET_OR (DT_ALIAS (led2), gpios, {0}),
  GPIO_DT_SPEC_GET_OR (DT_ALIAS (sw0), gpios, {0}),
#if DT_NODE_HAS_STATUS(DT_NODELABEL(gpiob), okay)
  {DEVICE_DT_GET (DT_NODELABEL (gpiob)), 8u, 0u},
  {DEVICE_DT_GET (DT_NODELABEL (gpiob)), 9u, 0u},
  {DEVICE_DT_GET (DT_NODELABEL (gpiob)), 5u, 0u},
  {DEVICE_DT_GET (DT_NODELABEL (gpiob)), 6u, 0u},
  {DEVICE_DT_GET (DT_NODELABEL (gpiob)), 7u, 0u},
#endif
};

static const struct gpio_dt_spec *gpio_lookup (uint32_t pin)
{
  const struct gpio_dt_spec *spec;

  if (pin >= (uint32_t)ARRAY_SIZE (zephyr_gpio_tab))
    return NULL;
  spec = &zephyr_gpio_tab[pin];
  if (!spec->port || !gpio_is_ready_dt (spec))
    return NULL;
  return spec;
}

int32_t os_gpio_configure (uint32_t pin, uint32_t flags)
{
  const struct gpio_dt_spec *spec = gpio_lookup (pin);
  gpio_flags_t zflags = 0;

  if (!spec)
    return AN_VOS_ENOENT;

  if (flags & AN_GPIO_OUTPUT)
    zflags |= (flags & AN_GPIO_INIT_HIGH) ? GPIO_OUTPUT_ACTIVE
                                          : GPIO_OUTPUT_INACTIVE;
  else
    zflags |= GPIO_INPUT;

  if (flags & AN_GPIO_PULL_UP)
    zflags |= GPIO_PULL_UP;
  if (flags & AN_GPIO_PULL_DOWN)
    zflags |= GPIO_PULL_DOWN;
  if (flags & AN_GPIO_ACTIVE_LOW)
    zflags |= GPIO_ACTIVE_LOW;

  if (pin <= 2u && (flags & AN_GPIO_OUTPUT) && g_led_hook)
    g_led_hook (pin);

  return (gpio_pin_configure_dt (spec, zflags) == 0) ? AN_VOS_OK : AN_VOS_EIO;
}

int32_t os_gpio_set (uint32_t pin, bool high)
{
  const struct gpio_dt_spec *spec = gpio_lookup (pin);

  if (!spec)
    return AN_VOS_ENOENT;
  if (pin <= 2u && g_led_hook)
    g_led_hook (pin);
  return (gpio_pin_set_dt (spec, high ? 1 : 0) == 0) ? AN_VOS_OK : AN_VOS_EIO;
}

int32_t os_gpio_toggle (uint32_t pin)
{
  const struct gpio_dt_spec *spec = gpio_lookup (pin);

  if (!spec)
    return AN_VOS_ENOENT;
  if (pin <= 2u && g_led_hook)
    g_led_hook (pin);
  return (gpio_pin_toggle_dt (spec) == 0) ? AN_VOS_OK : AN_VOS_EIO;
}

int32_t os_gpio_get (uint32_t pin)
{
  const struct gpio_dt_spec *spec = gpio_lookup (pin);
  int v;

  if (!spec)
    return AN_VOS_ENOENT;
  v = gpio_pin_get_dt (spec);
  if (v < 0)
    return AN_VOS_EIO;
  return (v > 0) ? 1 : 0;
}

#if defined(CONFIG_I2C)
static const struct device *const zephyr_i2c_tab[] = {
  NULL,
  DEVICE_DT_GET_OR_NULL (DT_NODELABEL (i2c1)),
  DEVICE_DT_GET_OR_NULL (DT_NODELABEL (i2c2)),
  DEVICE_DT_GET_OR_NULL (DT_NODELABEL (i2c3)),
};

static const struct device *i2c_lookup (uint32_t bus)
{
  const struct device *dev;

  if (bus >= (uint32_t)ARRAY_SIZE (zephyr_i2c_tab))
    return NULL;
  dev = zephyr_i2c_tab[bus];
  if (!dev || !device_is_ready (dev))
    return NULL;
  return dev;
}

int32_t os_i2c_read_reg (uint32_t bus, uint8_t addr, uint8_t reg, uint8_t *out)
{
  const struct device *dev = i2c_lookup (bus);

  if (!dev || !out)
    return dev ? AN_VOS_EINVAL : AN_VOS_ENOENT;
  return (i2c_reg_read_byte (dev, addr, reg, out) == 0) ? AN_VOS_OK
                                                        : AN_VOS_EIO;
}

int32_t os_i2c_write_reg (uint32_t bus, uint8_t addr, uint8_t reg, uint8_t val)
{
  const struct device *dev = i2c_lookup (bus);

  if (!dev)
    return AN_VOS_ENOENT;
  return (i2c_reg_write_byte (dev, addr, reg, val) == 0) ? AN_VOS_OK
                                                         : AN_VOS_EIO;
}

int32_t os_i2c_read (uint32_t bus, uint8_t addr, uint8_t *buf, size_t len)
{
  const struct device *dev = i2c_lookup (bus);

  if (!dev)
    return AN_VOS_ENOENT;
  if (len == 0u)
    return AN_VOS_OK;
  if (!buf)
    return AN_VOS_EINVAL;
  return (i2c_read (dev, buf, len, addr) == 0) ? AN_VOS_OK : AN_VOS_EIO;
}

int32_t os_i2c_write (uint32_t bus, uint8_t addr, const uint8_t *buf,
                      size_t len)
{
  const struct device *dev = i2c_lookup (bus);

  if (!dev)
    return AN_VOS_ENOENT;
  if (len > 0u && !buf)
    return AN_VOS_EINVAL;
  return (i2c_write (dev, buf, len, addr) == 0) ? AN_VOS_OK : AN_VOS_EIO;
}
#else
int32_t os_i2c_read_reg (uint32_t bus, uint8_t addr, uint8_t reg, uint8_t *out)
{
  (void)bus;
  (void)addr;
  (void)reg;
  (void)out;
  return AN_VOS_ENOTSUP;
}

int32_t os_i2c_write_reg (uint32_t bus, uint8_t addr, uint8_t reg, uint8_t val)
{
  (void)bus;
  (void)addr;
  (void)reg;
  (void)val;
  return AN_VOS_ENOTSUP;
}

int32_t os_i2c_read (uint32_t bus, uint8_t addr, uint8_t *buf, size_t len)
{
  (void)bus;
  (void)addr;
  (void)buf;
  (void)len;
  return AN_VOS_ENOTSUP;
}

int32_t os_i2c_write (uint32_t bus, uint8_t addr, const uint8_t *buf,
                      size_t len)
{
  (void)bus;
  (void)addr;
  (void)buf;
  (void)len;
  return AN_VOS_ENOTSUP;
}
#endif

#if defined(CONFIG_SPI)
static const struct device *const zephyr_spi_tab[] = {
  NULL,
  NULL, /* spi1 is reserved for the onboard microSD/TF card */
  DEVICE_DT_GET_OR_NULL (DT_NODELABEL (spi2)),
};

static const struct device *spi_lookup (uint32_t bus)
{
  const struct device *dev;

  if (bus >= (uint32_t)ARRAY_SIZE (zephyr_spi_tab))
    return NULL;
  dev = zephyr_spi_tab[bus];
  if (!dev || !device_is_ready (dev))
    return NULL;
  return dev;
}

int32_t os_spi_transceive (uint32_t bus, int32_t cs_pin, const uint8_t *tx,
                           size_t tx_len, uint8_t *rx, size_t rx_len)
{
  const struct device *dev = spi_lookup (bus);
  const struct gpio_dt_spec *cs = NULL;
  struct spi_config cfg;
  struct spi_buf txb = {.buf = (void *)tx, .len = tx_len};
  struct spi_buf rxb = {.buf = rx, .len = rx_len};
  struct spi_buf_set txs = {.buffers = &txb, .count = (tx_len > 0u) ? 1u : 0u};
  struct spi_buf_set rxs = {.buffers = &rxb, .count = (rx_len > 0u) ? 1u : 0u};
  int rc;

  if (!dev)
    return AN_VOS_ENOENT;
  if (cs_pin >= 0)
  {
    cs = gpio_lookup ((uint32_t)cs_pin);
    if (!cs)
      return AN_VOS_ENOENT;
  }

  memset (&cfg, 0, sizeof (cfg));
  cfg.frequency = 1000000u;
  cfg.operation = SPI_WORD_SET (8) | SPI_OP_MODE_MASTER | SPI_TRANSFER_MSB;

  if (cs)
    (void)gpio_pin_set_dt (cs, 1);
  rc = spi_transceive (dev, &cfg, (tx_len > 0u) ? &txs : NULL,
                       (rx_len > 0u) ? &rxs : NULL);
  if (cs)
    (void)gpio_pin_set_dt (cs, 0);

  return (rc == 0) ? AN_VOS_OK : AN_VOS_EIO;
}
#else
int32_t os_spi_transceive (uint32_t bus, int32_t cs_pin, const uint8_t *tx,
                           size_t tx_len, uint8_t *rx, size_t rx_len)
{
  (void)bus;
  (void)cs_pin;
  (void)tx;
  (void)tx_len;
  (void)rx;
  (void)rx_len;
  return AN_VOS_ENOTSUP;
}
#endif

int32_t os_reset (void)
{
  k_msleep (20);
  sys_reboot (SYS_REBOOT_COLD);
  return AN_VOS_OK;
}

/* --------------------------------------------------------------------------
 * Hardware IRQ event queue (top-half ISR -> bounded k_msgq -> Actor VM).
 * -------------------------------------------------------------------------- */

typedef struct
{
  uint32_t pid;
  uint32_t pin;
  uint32_t edge;
} an_irq_ev_t;

#ifndef CONFIG_ANIMULA_IRQ_Q_CAP
#define CONFIG_ANIMULA_IRQ_Q_CAP 32
#endif
K_MSGQ_DEFINE (an_irq_msgq, sizeof (an_irq_ev_t), CONFIG_ANIMULA_IRQ_Q_CAP, 4);

static struct gpio_callback an_gpio_cbs[ARRAY_SIZE (zephyr_gpio_tab)];
static uint32_t an_gpio_cb_pid[ARRAY_SIZE (zephyr_gpio_tab)];
static bool an_gpio_cb_attached[ARRAY_SIZE (zephyr_gpio_tab)];
static uint32_t an_irq_dropped;

static void zephyr_gpio_isr (const struct device *port,
                             struct gpio_callback *cb, uint32_t pins)
{
  size_t idx = (size_t)(cb - an_gpio_cbs);
  const struct gpio_dt_spec *spec;
  an_irq_ev_t ev;
  int lvl;

  ARG_UNUSED (port);
  if (idx >= ARRAY_SIZE (zephyr_gpio_tab))
    return;
  spec = &zephyr_gpio_tab[idx];
  if ((pins & BIT (spec->pin)) == 0u)
    return;

  lvl = gpio_pin_get_dt (spec);
  ev.pid = an_gpio_cb_pid[idx];
  ev.pin = (uint32_t)idx;
  ev.edge = (lvl > 0) ? AN_IRQ_RISING : AN_IRQ_FALLING;

  if (k_msgq_put (&an_irq_msgq, &ev, K_NO_WAIT) != 0)
    an_irq_dropped++;
}

int32_t os_irq_watch (uint32_t pin, uint32_t flags, uint32_t target_pid)
{
  const struct gpio_dt_spec *spec = gpio_lookup (pin);
  gpio_flags_t zint;
  int rc;

  if (!spec)
    return AN_VOS_ENOENT;

  if (flags == AN_IRQ_NONE)
  {
    (void)gpio_pin_interrupt_configure_dt (spec, GPIO_INT_DISABLE);
    if (an_gpio_cb_attached[pin])
    {
      (void)gpio_remove_callback (spec->port, &an_gpio_cbs[pin]);
      an_gpio_cb_attached[pin] = false;
    }
    return AN_VOS_OK;
  }

  if ((flags & AN_IRQ_BOTH) == AN_IRQ_BOTH)
    zint = GPIO_INT_EDGE_BOTH;
  else if (flags & AN_IRQ_RISING)
    zint = GPIO_INT_EDGE_TO_ACTIVE;
  else if (flags & AN_IRQ_FALLING)
    zint = GPIO_INT_EDGE_TO_INACTIVE;
  else
    return AN_VOS_EINVAL;

  an_gpio_cb_pid[pin] = target_pid;
  if (!an_gpio_cb_attached[pin])
  {
    gpio_init_callback (&an_gpio_cbs[pin], zephyr_gpio_isr, BIT (spec->pin));
    rc = gpio_add_callback (spec->port, &an_gpio_cbs[pin]);
    if (rc != 0)
      return AN_VOS_EIO;
    an_gpio_cb_attached[pin] = true;
  }

  rc = gpio_pin_interrupt_configure_dt (spec, zint);
  if (rc != 0)
  {
    (void)gpio_remove_callback (spec->port, &an_gpio_cbs[pin]);
    an_gpio_cb_attached[pin] = false;
    return AN_VOS_EIO;
  }
  return AN_VOS_OK;
}

int32_t os_event_pop (uint32_t *pid_out, uint32_t *pin_out, uint32_t *edge_out,
                      uint32_t timeout_ms)
{
  an_irq_ev_t ev;
  k_timeout_t to = (timeout_ms == 0u) ? K_NO_WAIT : K_MSEC (timeout_ms);
  int rc = k_msgq_get (&an_irq_msgq, &ev, to);

  if (rc != 0)
    return 0;
  if (pid_out)
    *pid_out = ev.pid;
  if (pin_out)
    *pin_out = ev.pin;
  if (edge_out)
    *edge_out = ev.edge;
  return 1;
}

/* --------------------------------------------------------------------------
 * File I/O (CONFIG_FILE_SYSTEM / FatFs).
 * -------------------------------------------------------------------------- */
static bool (*g_fs_mount_hook) (void);

void vos_zephyr_set_fs_mount_hook (bool (*ensure_fn) (void))
{
  g_fs_mount_hook = ensure_fn;
}

#if defined(CONFIG_FILE_SYSTEM)
#define AN_ZEP_MAX_FILES 4
static struct fs_file_t zephyr_files[AN_ZEP_MAX_FILES];
static bool zephyr_file_used[AN_ZEP_MAX_FILES];

int32_t os_file_open (const char *path, uint32_t mode)
{
  fs_mode_t flags;
  int i, slot = -1;

  if (!path || path[0] == '\0')
    return AN_VOS_EINVAL;
  if (g_fs_mount_hook && !g_fs_mount_hook ())
    return AN_VOS_EIO;
  if (mode == AN_FILE_READ)
    flags = FS_O_READ;
  else if (mode == AN_FILE_WRITE)
    flags = FS_O_CREATE | FS_O_WRITE | FS_O_TRUNC;
  else if (mode == AN_FILE_APPEND)
    flags = FS_O_CREATE | FS_O_WRITE | FS_O_APPEND;
  else
    return AN_VOS_EINVAL;

  for (i = 0; i < AN_ZEP_MAX_FILES; i++)
  {
    if (!zephyr_file_used[i])
    {
      slot = i;
      break;
    }
  }
  if (slot < 0)
    return AN_VOS_ENOMEM;

  fs_file_t_init (&zephyr_files[slot]);
  if (fs_open (&zephyr_files[slot], path, flags) != 0)
    return AN_VOS_EIO;
  zephyr_file_used[slot] = true;
  return slot;
}

int32_t os_file_close (int32_t fd)
{
  if (fd < 0 || fd >= AN_ZEP_MAX_FILES || !zephyr_file_used[fd])
    return AN_VOS_EINVAL;
  (void)fs_close (&zephyr_files[fd]);
  zephyr_file_used[fd] = false;
  return AN_VOS_OK;
}

int32_t os_file_read (int32_t fd, uint8_t *buf, size_t len)
{
  ssize_t n;
  if (fd < 0 || fd >= AN_ZEP_MAX_FILES || !zephyr_file_used[fd] || !buf)
    return AN_VOS_EINVAL;
  if (len == 0u)
    return 0;
  n = fs_read (&zephyr_files[fd], buf, len);
  return (n < 0) ? AN_VOS_EIO : (int32_t)n;
}

int32_t os_file_write (int32_t fd, const uint8_t *buf, size_t len)
{
  ssize_t n;
  if (fd < 0 || fd >= AN_ZEP_MAX_FILES || !zephyr_file_used[fd])
    return AN_VOS_EINVAL;
  if (len == 0u)
    return 0;
  if (!buf)
    return AN_VOS_EINVAL;
  n = fs_write (&zephyr_files[fd], buf, len);
  return (n < 0) ? AN_VOS_EIO : (int32_t)n;
}

int32_t os_file_exists (const char *path)
{
  struct fs_dirent entry;
  if (!path || path[0] == '\0')
    return 0;
  if (g_fs_mount_hook && !g_fs_mount_hook ())
    return 0;
  return (fs_stat (path, &entry) == 0) ? 1 : 0;
}

int32_t os_file_delete (const char *path)
{
  if (!path || path[0] == '\0')
    return AN_VOS_EINVAL;
  if (g_fs_mount_hook && !g_fs_mount_hook ())
    return AN_VOS_EIO;
  return (fs_unlink (path) == 0) ? AN_VOS_OK : AN_VOS_ENOENT;
}
#else
int32_t os_file_open (const char *path, uint32_t mode)
{
  (void)path;
  (void)mode;
  return AN_VOS_ENOTSUP;
}
int32_t os_file_close (int32_t fd)
{
  (void)fd;
  return AN_VOS_ENOTSUP;
}
int32_t os_file_read (int32_t fd, uint8_t *buf, size_t len)
{
  (void)fd;
  (void)buf;
  (void)len;
  return AN_VOS_ENOTSUP;
}
int32_t os_file_write (int32_t fd, const uint8_t *buf, size_t len)
{
  (void)fd;
  (void)buf;
  (void)len;
  return AN_VOS_ENOTSUP;
}
int32_t os_file_exists (const char *path)
{
  (void)path;
  return AN_VOS_ENOTSUP;
}
int32_t os_file_delete (const char *path)
{
  (void)path;
  return AN_VOS_ENOTSUP;
}
#endif

/* --------------------------------------------------------------------------
 * TCP sockets (CONFIG_NET_SOCKETS; zero footprint when disabled).
 * -------------------------------------------------------------------------- */
#if defined(CONFIG_NET_SOCKETS)
#define AN_ZEP_MAX_SOCKS 8
static int zephyr_socks[AN_ZEP_MAX_SOCKS];
static bool zephyr_sock_used[AN_ZEP_MAX_SOCKS];
static bool zephyr_sock_listener[AN_ZEP_MAX_SOCKS];

static int z_alloc_sock_slot (int real_fd)
{
  int i;
  for (i = 0; i < AN_ZEP_MAX_SOCKS; i++)
  {
    if (!zephyr_sock_used[i])
    {
      zephyr_sock_used[i] = true;
      zephyr_sock_listener[i] = false;
      zephyr_socks[i] = real_fd;
      return i;
    }
  }
  return -1;
}

int32_t os_sock_connect (const char *host, uint16_t port)
{
  struct zsock_addrinfo hints, *res = NULL, *it;
  char port_str[16];
  int s = -1, slot;

  if (!host || host[0] == '\0')
    return AN_VOS_EINVAL;
  memset (&hints, 0, sizeof (hints));
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;
  (void)snprintk (port_str, sizeof (port_str), "%u", (unsigned int)port);
  if (zsock_getaddrinfo (host, port_str, &hints, &res) != 0)
    return AN_VOS_EIO;
  for (it = res; it != NULL; it = it->ai_next)
  {
    s = zsock_socket (it->ai_family, it->ai_socktype, it->ai_protocol);
    if (s < 0)
      continue;
    if (zsock_connect (s, it->ai_addr, it->ai_addrlen) == 0)
      break;
    (void)zsock_close (s);
    s = -1;
  }
  zsock_freeaddrinfo (res);
  if (s < 0)
    return AN_VOS_EIO;
  slot = z_alloc_sock_slot (s);
  if (slot < 0)
  {
    (void)zsock_close (s);
    return AN_VOS_ENOMEM;
  }
  return slot;
}

int32_t os_sock_connect_tls (const char *host, uint16_t port,
                             const char *ca_pem)
{
#if defined(CONFIG_NET_SOCKETS) && defined(CONFIG_NET_SOCKETS_SOCKOPT_TLS)
  struct zsock_addrinfo hints, *res = NULL, *it;
  char port_str[16];
  int s = -1, slot;
  sec_tag_t tags[1] = {1};
  int verify_mode = (ca_pem && ca_pem[0] != '\0') ? TLS_PEER_VERIFY_REQUIRED
                                                  : TLS_PEER_VERIFY_NONE;

  if (!host || host[0] == '\0')
    return AN_VOS_EINVAL;
  if (ca_pem && ca_pem[0] != '\0')
  {
    (void)tls_credential_delete (tags[0], TLS_CREDENTIAL_CA_CERTIFICATE);
    if (tls_credential_add (tags[0], TLS_CREDENTIAL_CA_CERTIFICATE, ca_pem,
                            strlen (ca_pem) + 1u)
        != 0)
      return AN_VOS_EIO;
  }
  memset (&hints, 0, sizeof (hints));
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;
  hints.ai_protocol = IPPROTO_TLS_1_2;
  (void)snprintk (port_str, sizeof (port_str), "%u", (unsigned int)port);
  if (zsock_getaddrinfo (host, port_str, &hints, &res) != 0)
    return AN_VOS_EIO;
  for (it = res; it != NULL; it = it->ai_next)
  {
    s = zsock_socket (it->ai_family, it->ai_socktype, IPPROTO_TLS_1_2);
    if (s < 0)
      continue;
    (void)zsock_setsockopt (s, SOL_TLS, TLS_PEER_VERIFY, &verify_mode,
                            sizeof (verify_mode));
    (void)zsock_setsockopt (s, SOL_TLS, TLS_HOSTNAME, host, strlen (host));
    if (ca_pem && ca_pem[0] != '\0')
      (void)zsock_setsockopt (s, SOL_TLS, TLS_SEC_TAG_LIST, tags,
                              sizeof (tags));
    if (zsock_connect (s, it->ai_addr, it->ai_addrlen) == 0)
      break;
    (void)zsock_close (s);
    s = -1;
  }
  zsock_freeaddrinfo (res);
  if (s < 0)
    return AN_VOS_EIO;
  slot = z_alloc_sock_slot (s);
  if (slot < 0)
  {
    (void)zsock_close (s);
    return AN_VOS_ENOMEM;
  }
  return slot;
#else
  (void)host;
  (void)port;
  (void)ca_pem;
  return AN_VOS_ENOTSUP;
#endif
}

int32_t os_sock_listen (uint16_t port, uint32_t backlog)
{
  struct sockaddr_in sin;
  int s, opt = 1, slot;

  s = zsock_socket (AF_INET, SOCK_STREAM, IPPROTO_TCP);
  if (s < 0)
    return AN_VOS_EIO;
  (void)zsock_setsockopt (s, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof (opt));
  memset (&sin, 0, sizeof (sin));
  sin.sin_family = AF_INET;
  sin.sin_addr.s_addr = htonl (INADDR_ANY);
  sin.sin_port = htons (port);
  if (zsock_bind (s, (struct sockaddr *)&sin, sizeof (sin)) != 0
      || zsock_listen (s, (backlog == 0u) ? 4 : (int)backlog) != 0)
  {
    (void)zsock_close (s);
    return AN_VOS_EIO;
  }
  slot = z_alloc_sock_slot (s);
  if (slot < 0)
  {
    (void)zsock_close (s);
    return AN_VOS_ENOMEM;
  }
  zephyr_sock_listener[slot] = true;
  return slot;
}

int32_t os_sock_accept (int32_t listen_sd, uint32_t timeout_ms)
{
  struct zsock_pollfd pfd;
  int pr, cs, slot;

  if (listen_sd < 0 || listen_sd >= AN_ZEP_MAX_SOCKS
      || !zephyr_sock_used[listen_sd] || !zephyr_sock_listener[listen_sd])
    return AN_VOS_EINVAL;
  pfd.fd = zephyr_socks[listen_sd];
  pfd.events = ZSOCK_POLLIN;
  pfd.revents = 0;
  pr = zsock_poll (&pfd, 1, (timeout_ms == UINT32_MAX) ? -1 : (int)timeout_ms);
  if (pr == 0)
    return AN_VOS_ETIMEDOUT;
  if (pr < 0)
    return AN_VOS_EIO;
  cs = zsock_accept (zephyr_socks[listen_sd], NULL, NULL);
  if (cs < 0)
    return AN_VOS_EIO;
  slot = z_alloc_sock_slot (cs);
  if (slot < 0)
  {
    (void)zsock_close (cs);
    return AN_VOS_ENOMEM;
  }
  return slot;
}

int32_t os_sock_recv (int32_t sd, uint8_t *buf, size_t len, uint32_t timeout_ms)
{
  struct zsock_pollfd pfd;
  int pr;
  ssize_t n;

  if (sd < 0 || sd >= AN_ZEP_MAX_SOCKS || !zephyr_sock_used[sd]
      || zephyr_sock_listener[sd] || !buf)
    return AN_VOS_EINVAL;
  if (len == 0u)
    return 0;
  pfd.fd = zephyr_socks[sd];
  pfd.events = ZSOCK_POLLIN;
  pfd.revents = 0;
  pr = zsock_poll (&pfd, 1, (timeout_ms == UINT32_MAX) ? -1 : (int)timeout_ms);
  if (pr == 0)
    return AN_VOS_ETIMEDOUT;
  if (pr < 0)
    return AN_VOS_EIO;
  n = zsock_recv (zephyr_socks[sd], buf, len, 0);
  return (n < 0) ? AN_VOS_EIO : (int32_t)n;
}

int32_t os_sock_send (int32_t sd, const uint8_t *buf, size_t len)
{
  ssize_t n;
  if (sd < 0 || sd >= AN_ZEP_MAX_SOCKS || !zephyr_sock_used[sd]
      || zephyr_sock_listener[sd])
    return AN_VOS_EINVAL;
  if (len == 0u)
    return 0;
  if (!buf)
    return AN_VOS_EINVAL;
  n = zsock_send (zephyr_socks[sd], buf, len, 0);
  return (n < 0) ? AN_VOS_EIO : (int32_t)n;
}

int32_t os_sock_close (int32_t sd)
{
  if (sd < 0 || sd >= AN_ZEP_MAX_SOCKS || !zephyr_sock_used[sd])
    return AN_VOS_EINVAL;
  (void)zsock_close (zephyr_socks[sd]);
  zephyr_socks[sd] = -1;
  zephyr_sock_used[sd] = false;
  zephyr_sock_listener[sd] = false;
  return AN_VOS_OK;
}
#else
int32_t os_sock_connect (const char *host, uint16_t port)
{
  (void)host;
  (void)port;
  return AN_VOS_ENOTSUP;
}
int32_t os_sock_connect_tls (const char *host, uint16_t port,
                             const char *ca_pem)
{
  (void)host;
  (void)port;
  (void)ca_pem;
  return AN_VOS_ENOTSUP;
}
int32_t os_sock_listen (uint16_t port, uint32_t backlog)
{
  (void)port;
  (void)backlog;
  return AN_VOS_ENOTSUP;
}
int32_t os_sock_accept (int32_t listen_sd, uint32_t timeout_ms)
{
  (void)listen_sd;
  (void)timeout_ms;
  return AN_VOS_ENOTSUP;
}
int32_t os_sock_recv (int32_t sd, uint8_t *buf, size_t len, uint32_t timeout_ms)
{
  (void)sd;
  (void)buf;
  (void)len;
  (void)timeout_ms;
  return AN_VOS_ENOTSUP;
}
int32_t os_sock_send (int32_t sd, const uint8_t *buf, size_t len)
{
  (void)sd;
  (void)buf;
  (void)len;
  return AN_VOS_ENOTSUP;
}
int32_t os_sock_close (int32_t sd)
{
  (void)sd;
  return AN_VOS_ENOTSUP;
}
#endif

/* --------------------------------------------------------------------------
 * PWM / ADC / UART / Watchdog / Wi-Fi hooks (opt-in by Kconfig).
 * -------------------------------------------------------------------------- */
int32_t os_pwm_set (uint32_t ch, uint32_t period_ns, uint32_t pulse_ns)
{
#if defined(CONFIG_PWM) && DT_NODE_HAS_STATUS(DT_ALIAS(pwm_led0), okay)
  static const struct pwm_dt_spec pwm0 = PWM_DT_SPEC_GET (DT_ALIAS (pwm_led0));
  if (ch != 0u || !device_is_ready (pwm0.dev))
    return AN_VOS_EINVAL;
  return (pwm_set_dt (&pwm0, period_ns, pulse_ns) == 0) ? AN_VOS_OK
                                                        : AN_VOS_EIO;
#else
  (void)ch;
  (void)period_ns;
  (void)pulse_ns;
  return AN_VOS_ENOTSUP;
#endif
}

int32_t os_adc_read (uint32_t ch)
{
#if defined(CONFIG_ADC)
  (void)ch;
  /* Board-specific ADC channel tables are supplied by each target overlay. */
  return AN_VOS_ENOTSUP;
#else
  (void)ch;
  return AN_VOS_ENOTSUP;
#endif
}

#if defined(CONFIG_SERIAL)
static const struct device *z_uart_dev (uint32_t port)
{
  if (port == 0u)
  {
#if DT_NODE_HAS_STATUS(DT_CHOSEN(zephyr_console), okay)
    const struct device *dev = DEVICE_DT_GET (DT_CHOSEN (zephyr_console));
    return device_is_ready (dev) ? dev : NULL;
#endif
  }
  else if (port == 1u)
  {
#if DT_NODE_HAS_STATUS(DT_NODELABEL(usart2), okay)
    const struct device *dev = DEVICE_DT_GET (DT_NODELABEL (usart2));
    return device_is_ready (dev) ? dev : NULL;
#endif
  }
  return NULL;
}
#endif

int32_t os_uart_write (uint32_t port, const uint8_t *buf, size_t len)
{
#if defined(CONFIG_SERIAL)
  const struct device *dev = z_uart_dev (port);
  size_t i;
  if (!dev || (len > 0u && !buf))
    return AN_VOS_EINVAL;
  for (i = 0u; i < len; i++)
    uart_poll_out (dev, buf[i]);
  return (int32_t)len;
#else
  (void)port;
  (void)buf;
  (void)len;
  return AN_VOS_ENOTSUP;
#endif
}

int32_t os_uart_read (uint32_t port, uint8_t *buf, size_t len,
                      uint32_t timeout_ms)
{
#if defined(CONFIG_SERIAL)
  const struct device *dev = z_uart_dev (port);
  size_t got = 0u;
  int64_t deadline;
  uint8_t c;
  if (!dev || (len > 0u && !buf))
    return AN_VOS_EINVAL;
  if (len == 0u)
    return 0;
  deadline = k_uptime_get () + (int64_t)timeout_ms;
  while (got < len)
  {
    if (uart_poll_in (dev, &c) == 0)
    {
      buf[got++] = c;
    }
    else if (timeout_ms != UINT32_MAX && k_uptime_get () >= deadline)
    {
      break;
    }
    else
    {
      k_sleep (K_MSEC (1));
    }
  }
  return (int32_t)got;
#else
  (void)port;
  (void)buf;
  (void)len;
  (void)timeout_ms;
  return AN_VOS_ENOTSUP;
#endif
}

#if defined(CONFIG_WATCHDOG) && DT_NODE_HAS_STATUS(DT_ALIAS(watchdog0), okay)
static const struct device *const z_wdt_dev
  = DEVICE_DT_GET (DT_ALIAS (watchdog0));
static int z_wdt_channel = -1;
#endif

int32_t os_wdt_init (uint32_t timeout_ms)
{
#if defined(CONFIG_WATCHDOG) && DT_NODE_HAS_STATUS(DT_ALIAS(watchdog0), okay)
  struct wdt_timeout_cfg cfg;
  int ch;
  if (!device_is_ready (z_wdt_dev))
    return AN_VOS_EIO;
  if (z_wdt_channel >= 0)
    return AN_VOS_OK;
  memset (&cfg, 0, sizeof (cfg));
  cfg.window.min = 0u;
  cfg.window.max = timeout_ms;
  cfg.flags = WDT_FLAG_RESET_SOC;
  ch = wdt_install_timeout (z_wdt_dev, &cfg);
  if (ch < 0)
    return AN_VOS_EIO;
  if (wdt_setup (z_wdt_dev, WDT_OPT_PAUSE_HALTED_BY_DBG) != 0)
    return AN_VOS_EIO;
  z_wdt_channel = ch;
  return AN_VOS_OK;
#else
  (void)timeout_ms;
  return AN_VOS_ENOTSUP;
#endif
}

int32_t os_wdt_feed (void)
{
#if defined(CONFIG_WATCHDOG) && DT_NODE_HAS_STATUS(DT_ALIAS(watchdog0), okay)
  if (z_wdt_channel < 0)
    return AN_VOS_EINVAL;
  return (wdt_feed (z_wdt_dev, z_wdt_channel) == 0) ? AN_VOS_OK : AN_VOS_EIO;
#else
  return AN_VOS_ENOTSUP;
#endif
}

int32_t os_wifi_connect (const char *ssid, const char *pass,
                         uint32_t timeout_ms)
{
#if defined(CONFIG_WIFI)
  struct net_if *iface = net_if_get_default ();
  struct wifi_connect_req_params params;
  struct wifi_iface_status st;
  int64_t deadline;
  if (!iface || !ssid || ssid[0] == '\0')
    return AN_VOS_EINVAL;
  memset (&params, 0, sizeof (params));
  params.ssid = (const uint8_t *)ssid;
  params.ssid_length = strlen (ssid);
  if (pass && pass[0] != '\0')
  {
    params.psk = (const uint8_t *)pass;
    params.psk_length = strlen (pass);
    params.security = WIFI_SECURITY_TYPE_PSK;
  }
  else
  {
    params.security = WIFI_SECURITY_TYPE_NONE;
  }
  if (net_mgmt (NET_REQUEST_WIFI_CONNECT, iface, &params, sizeof (params)) != 0)
    return AN_VOS_EIO;
  deadline = k_uptime_get () + (int64_t)timeout_ms;
  while (k_uptime_get () < deadline)
  {
    memset (&st, 0, sizeof (st));
    if (net_mgmt (NET_REQUEST_WIFI_IFACE_STATUS, iface, &st, sizeof (st)) == 0
        && st.state >= WIFI_STATE_COMPLETED)
      return AN_VOS_OK;
    k_sleep (K_MSEC (100));
  }
  return AN_VOS_ETIMEDOUT;
#else
  (void)ssid;
  (void)pass;
  (void)timeout_ms;
  return AN_VOS_ENOTSUP;
#endif
}

int32_t os_wifi_disconnect (void)
{
#if defined(CONFIG_WIFI)
  struct net_if *iface = net_if_get_default ();
  if (!iface)
    return AN_VOS_EIO;
  return (net_mgmt (NET_REQUEST_WIFI_DISCONNECT, iface, NULL, 0) == 0)
           ? AN_VOS_OK
           : AN_VOS_EIO;
#else
  return AN_VOS_ENOTSUP;
#endif
}

int32_t os_wifi_status (void)
{
#if defined(CONFIG_WIFI)
  struct net_if *iface = net_if_get_default ();
  struct wifi_iface_status st;
  if (!iface)
    return AN_WIFI_DOWN;
  memset (&st, 0, sizeof (st));
  if (net_mgmt (NET_REQUEST_WIFI_IFACE_STATUS, iface, &st, sizeof (st)) != 0)
    return AN_VOS_EIO;
  if (st.state >= WIFI_STATE_COMPLETED)
    return AN_WIFI_CONNECTED;
  if (st.state >= WIFI_STATE_SCANNING)
    return AN_WIFI_CONNECTING;
  return AN_WIFI_DOWN;
#else
  return AN_VOS_ENOTSUP;
#endif
}

/* --------------------------------------------------------------------------
 * Multiplexed app-data link channel (e.g. Alonzo FT_PUBSUB 0x20).
 * -------------------------------------------------------------------------- */
#ifndef CONFIG_ANIMULA_LINK_Q_CAP
#define CONFIG_ANIMULA_LINK_Q_CAP 8
#endif
#define AN_ZEP_LINK_Q_CAP CONFIG_ANIMULA_LINK_Q_CAP
typedef struct
{
  uint16_t len;
  uint8_t data[AN_LINK_MAX_PAYLOAD];
} an_zep_link_msg_t;

K_MSGQ_DEFINE (an_link_rx_msgq, sizeof (an_zep_link_msg_t), AN_ZEP_LINK_Q_CAP,
               4);
static int32_t (*an_link_tx_cb) (const uint8_t *buf, size_t len);

void vos_zephyr_set_link_tx_hook (int32_t (*cb) (const uint8_t *buf,
                                                 size_t len))
{
  an_link_tx_cb = cb;
}

int32_t vos_zephyr_link_rx_push (const uint8_t *buf, size_t len)
{
  an_zep_link_msg_t msg;
  if ((len > 0u && !buf) || len > AN_LINK_MAX_PAYLOAD)
    return AN_VOS_EINVAL;
  msg.len = (uint16_t)len;
  if (len > 0u)
    memcpy (msg.data, buf, len);
  return (k_msgq_put (&an_link_rx_msgq, &msg, K_NO_WAIT) == 0) ? AN_VOS_OK
                                                               : AN_VOS_ENOMEM;
}

int32_t os_link_send (const uint8_t *buf, size_t len)
{
  if ((len > 0u && !buf) || len > AN_LINK_MAX_PAYLOAD)
    return AN_VOS_EINVAL;
  if (!an_link_tx_cb)
    return AN_VOS_ENOTSUP;
  return an_link_tx_cb (buf, len);
}

int32_t os_link_recv (uint8_t *buf, size_t cap, uint32_t timeout_ms)
{
  an_zep_link_msg_t msg;
  k_timeout_t to;
  int rc;
  if (!buf)
    return AN_VOS_EINVAL;
  to = (timeout_ms == UINT32_MAX) ? K_FOREVER
       : (timeout_ms == 0u)       ? K_NO_WAIT
                                  : K_MSEC (timeout_ms);
  rc = k_msgq_get (&an_link_rx_msgq, &msg, to);
  if (rc != 0)
    return AN_VOS_ETIMEDOUT;
  if ((size_t)msg.len > cap)
    return AN_VOS_ENOMEM;
  if (msg.len > 0u)
    memcpy (buf, msg.data, msg.len);
  return (int32_t)msg.len;
}

/* --------------------------------------------------------------------------
 * Random bytes (CSPRNG when available, SplitMix64 seeded from hwinfo/cycle).
 * -------------------------------------------------------------------------- */
#if !defined(CONFIG_ENTROPY_GENERATOR)
static uint64_t an_rng_state;
static bool an_rng_seeded;

static uint64_t an_splitmix64 (uint64_t *x)
{
  uint64_t z = (*x += 0x9E3779B97F4A7C15ULL);
  z = (z ^ (z >> 30u)) * 0xBF58476D1CE4E5B9ULL;
  z = (z ^ (z >> 27u)) * 0x94D049BB133111EBULL;
  return z ^ (z >> 31u);
}

static void an_rng_seed_once (void)
{
  uint64_t seed = ((uint64_t)k_cycle_get_32 () << 32u)
                  ^ (uint64_t)k_uptime_ticks () ^ 0xA5A5A5A55A5A5A5AULL;
#if defined(CONFIG_HWINFO)
  uint8_t id[16];
  ssize_t n = hwinfo_get_device_id (id, sizeof (id));
  if (n > 0)
  {
    ssize_t i;
    for (i = 0; i < n; i++)
      seed = (seed * 131ULL) ^ (uint64_t)id[i];
  }
#endif
  an_rng_state = seed;
  an_rng_seeded = true;
}
#endif

int32_t os_random (uint8_t *buf, size_t len)
{
  if (len == 0u)
    return AN_VOS_OK;
  if (!buf)
    return AN_VOS_EINVAL;
#if defined(CONFIG_ENTROPY_GENERATOR)
  return (sys_csrand_get (buf, len) == 0) ? AN_VOS_OK : AN_VOS_EIO;
#else
  size_t i = 0u;
  if (!an_rng_seeded)
    an_rng_seed_once ();
  while (i < len)
  {
    uint64_t r;
    size_t j;
    an_rng_state ^= (uint64_t)k_cycle_get_32 ();
    r = an_splitmix64 (&an_rng_state);
    for (j = 0u; j < 8u && i < len; j++, i++)
      buf[i] = (uint8_t)((r >> (j * 8u)) & 0xFFu);
  }
  return AN_VOS_OK;
#endif
}

/* --------------------------------------------------------------------------
 * Key-value persistent storage (NVS over /SD:/.nvs/<key> via FatFs).
 * -------------------------------------------------------------------------- */
#if defined(CONFIG_FILE_SYSTEM)
static bool an_nvs_key_valid (const char *key)
{
  size_t i, n;
  if (!key || key[0] == '\0')
    return false;
  n = strlen (key);
  if (n > 32u)
    return false;
  for (i = 0u; i < n; i++)
  {
    unsigned char ch = (unsigned char)key[i];
    bool ok
      = ((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z')
         || (ch >= '0' && ch <= '9') || ch == '_' || ch == '.' || ch == '-');
    if (!ok)
      return false;
  }
  return true;
}

static int32_t an_nvs_path (const char *key, char *out, size_t cap)
{
  static const char prefix[] = "/SD:/nvs/";
  size_t plen = sizeof (prefix) - 1u;
  size_t klen;
  if (!an_nvs_key_valid (key))
    return AN_VOS_EINVAL;
  if (g_fs_mount_hook && !g_fs_mount_hook ())
    return AN_VOS_EIO;
  klen = strlen (key);
  if (plen + klen + 1u > cap)
    return AN_VOS_EINVAL;
  (void)fs_mkdir ("/SD:/nvs");
  memcpy (out, prefix, plen);
  memcpy (out + plen, key, klen + 1u);
  return AN_VOS_OK;
}

int32_t os_nvs_get (const char *key, uint8_t *buf, size_t cap)
{
  char path[64];
  struct fs_file_t f;
  ssize_t n;
  int32_t rc;
  if (!buf || cap == 0u)
    return AN_VOS_EINVAL;
  rc = an_nvs_path (key, path, sizeof (path));
  if (rc != AN_VOS_OK)
    return rc;
  fs_file_t_init (&f);
  if (fs_open (&f, path, FS_O_READ) != 0)
    return AN_VOS_ENOENT;
  n = fs_read (&f, buf, cap);
  if (n >= 0 && (size_t)n == cap)
  {
    uint8_t extra;
    if (fs_read (&f, &extra, 1u) > 0)
    {
      (void)fs_close (&f);
      return AN_VOS_ENOMEM;
    }
  }
  (void)fs_close (&f);
  return (n < 0) ? AN_VOS_EIO : (int32_t)n;
}

int32_t os_nvs_set (const char *key, const uint8_t *buf, size_t len)
{
  char path[64];
  struct fs_file_t f;
  ssize_t n;
  int32_t rc;
  if (len > 0u && !buf)
    return AN_VOS_EINVAL;
  rc = an_nvs_path (key, path, sizeof (path));
  if (rc != AN_VOS_OK)
    return rc;
  fs_file_t_init (&f);
  if (fs_open (&f, path, FS_O_CREATE | FS_O_WRITE | FS_O_TRUNC) != 0)
    return AN_VOS_EIO;
  n = (len > 0u) ? fs_write (&f, buf, len) : 0;
  (void)fs_close (&f);
  return (n == (ssize_t)len) ? AN_VOS_OK : AN_VOS_EIO;
}

int32_t os_nvs_del (const char *key)
{
  char path[64];
  int32_t rc = an_nvs_path (key, path, sizeof (path));
  if (rc != AN_VOS_OK)
    return rc;
  return (fs_unlink (path) == 0) ? AN_VOS_OK : AN_VOS_ENOENT;
}
#else
int32_t os_nvs_get (const char *key, uint8_t *buf, size_t cap)
{
  (void)key;
  (void)buf;
  (void)cap;
  return AN_VOS_ENOTSUP;
}

int32_t os_nvs_set (const char *key, const uint8_t *buf, size_t len)
{
  (void)key;
  (void)buf;
  (void)len;
  return AN_VOS_ENOTSUP;
}

int32_t os_nvs_del (const char *key)
{
  (void)key;
  return AN_VOS_ENOTSUP;
}
#endif

void os_yield (void)
{
  k_yield ();
}

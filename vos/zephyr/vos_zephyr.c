/* SPDX-License-Identifier: GPL-2.0-or-later */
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

void os_write (const char *buf, size_t len)
{
  size_t i;

  if (!buf || len == 0u)
    return;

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
#ifdef CONFIG_BOARD
  return CONFIG_BOARD;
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
  NULL,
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

K_MSGQ_DEFINE (an_irq_msgq, sizeof (an_irq_ev_t), 32, 4);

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

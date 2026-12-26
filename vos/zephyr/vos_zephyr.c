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

#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/drivers/uart.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/printk.h>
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

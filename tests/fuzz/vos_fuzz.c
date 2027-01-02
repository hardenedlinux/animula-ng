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
/* VOS for the fuzzer: libc memory, output discarded. */
#include "../../vos/vos.h"
#include <stdlib.h>

void *os_malloc (size_t size)
{
  return malloc (size);
}
void os_free (void *ptr)
{
  free (ptr);
}
void os_write (const char *buf, size_t len)
{
  (void)buf;
  (void)len;
}
int32_t os_read (uint8_t *buf, size_t cap, uint32_t timeout_ms)
{
  (void)buf;
  (void)cap;
  (void)timeout_ms;
  return 0;
}
int32_t os_sleep_us (uint32_t us)
{
  (void)us;
  return AN_VOS_OK;
}
void os_log (int level, const char *msg)
{
  (void)level;
  (void)msg;
}
uint64_t os_time_ns (void)
{
  return 0;
}
const char *os_platform (void)
{
  return "fuzz";
}
const char *os_board_id (void)
{
  return "fuzz";
}

#if !defined(AN_KERNEL)
int32_t os_gpio_configure (uint32_t pin, uint32_t flags)
{
  (void)pin;
  (void)flags;
  return AN_VOS_ENOTSUP;
}
int32_t os_gpio_set (uint32_t pin, bool high)
{
  (void)pin;
  (void)high;
  return AN_VOS_ENOTSUP;
}
int32_t os_gpio_toggle (uint32_t pin)
{
  (void)pin;
  return AN_VOS_ENOTSUP;
}
int32_t os_gpio_get (uint32_t pin)
{
  (void)pin;
  return AN_VOS_ENOTSUP;
}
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
int32_t os_reset (void)
{
  return AN_VOS_ENOTSUP;
}
int32_t os_irq_watch (uint32_t pin, uint32_t flags, uint32_t target_pid)
{
  (void)pin;
  (void)flags;
  (void)target_pid;
  return AN_VOS_ENOTSUP;
}
int32_t os_event_pop (uint32_t *pid_out, uint32_t *pin_out, uint32_t *edge_out,
                      uint32_t timeout_ms)
{
  (void)pid_out;
  (void)pin_out;
  (void)edge_out;
  (void)timeout_ms;
  return 0;
}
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
int32_t os_pwm_set (uint32_t ch, uint32_t period_ns, uint32_t pulse_ns)
{
  (void)ch;
  (void)period_ns;
  (void)pulse_ns;
  return AN_VOS_ENOTSUP;
}
int32_t os_adc_read (uint32_t ch)
{
  (void)ch;
  return AN_VOS_ENOTSUP;
}
int32_t os_uart_write (uint32_t port, const uint8_t *buf, size_t len)
{
  (void)port;
  (void)buf;
  (void)len;
  return AN_VOS_ENOTSUP;
}
int32_t os_uart_read (uint32_t port, uint8_t *buf, size_t len,
                      uint32_t timeout_ms)
{
  (void)port;
  (void)buf;
  (void)len;
  (void)timeout_ms;
  return AN_VOS_ENOTSUP;
}
int32_t os_wdt_init (uint32_t timeout_ms)
{
  (void)timeout_ms;
  return AN_VOS_ENOTSUP;
}
int32_t os_wdt_feed (void)
{
  return AN_VOS_ENOTSUP;
}
int32_t os_wifi_connect (const char *ssid, const char *pass,
                         uint32_t timeout_ms)
{
  (void)ssid;
  (void)pass;
  (void)timeout_ms;
  return AN_VOS_ENOTSUP;
}
int32_t os_wifi_disconnect (void)
{
  return AN_VOS_ENOTSUP;
}
int32_t os_wifi_status (void)
{
  return AN_VOS_ENOTSUP;
}
int32_t os_link_send (const uint8_t *buf, size_t len)
{
  (void)buf;
  (void)len;
  return AN_VOS_ENOTSUP;
}
int32_t os_link_recv (uint8_t *buf, size_t cap, uint32_t timeout_ms)
{
  (void)buf;
  (void)cap;
  (void)timeout_ms;
  return AN_VOS_ENOTSUP;
}
#endif

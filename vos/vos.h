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
 * VOS: the contract between the animula-ng core and the OS layer.
 *
 * The core calls only the functions declared here.  Each OS layer (vos/linux,
 * vos/boom, vos/boom-um, later zephyr, ...) implements them.  Nothing above
 * this file may include an OS header.
 *
 * Rules every implementation must keep:
 *   - os_malloc/os_free are only called while loading or unloading a program
 *     (process context on boom).  The interpreter never allocates through
 *     VOS: it runs inside memory handed to it at load time.
 *   - os_write never blocks for long and never calls back into the core.
 *   - No function here may fail by aborting the caller; failures are return
 *     values.
 */
#ifndef ANIMULA_VOS_H
#define ANIMULA_VOS_H

#include "vos_types.h"

/* Fixed VOS return codes (zero errno dependency). */
enum an_vos_err
{
  AN_VOS_OK = 0,
  AN_VOS_EINVAL = -1,
  AN_VOS_ENOTSUP = -2,
  AN_VOS_EAGAIN = -3,
  AN_VOS_ETIMEDOUT = -4,
  AN_VOS_EIO = -5,
  AN_VOS_ENOMEM = -6,
  AN_VOS_ENOENT = -7
};

/* Memory: load-time only. */
void *os_malloc (size_t size);
void os_free (void *ptr);

#if !defined(AN_KERNEL)
/* Optional XIP read-only storage (e.g. internal NOR Flash sector on STM32).
 * Call os_xip_reserve(total_bytes) before a batch of os_xip_store() calls so
 * any sector erase happens before the first write of a program.  Platforms
 * without XIP storage return false / NULL and core keeps RAM copies. */
bool os_xip_reserve (size_t total_bytes);
const void *os_xip_store (const void *data, size_t len);
bool os_xip_owns (const void *ptr);
#endif

/* Byte sink used by display.  Kernel tier has no display; boom may still
 * implement it for diagnostics. */
void os_write (const char *buf, size_t len);

/* Byte source used by read-char/read-string/read-line.
 * timeout_ms: 0 = non-blocking, >0 = bounded wait, UINT32_MAX = block.
 * Returns bytes read (>= 0, 0 on EOF), or negative an_vos_err. */
int32_t os_read (uint8_t *buf, size_t cap, uint32_t timeout_ms);

/* Sleep for at least `us` microseconds. Returns AN_VOS_OK or negative err. */
int32_t os_sleep_us (uint32_t us);

/* Diagnostics.  level: 0 error, 1 warning, 2 info, 3 debug. */
void os_log (int level, const char *msg);

/* Monotonic time in nanoseconds. */
uint64_t os_time_ns (void);

/* Platform name, for (version) and logs. */
const char *os_platform (void);

/* Board / hardware identifier, for (get-board-id). */
const char *os_board_id (void);

#if !defined(AN_KERNEL)
/* GPIO configure flag bits (low 8 bits of packed (pin << 8) | flags). */
#define AN_GPIO_INPUT 0x00u
#define AN_GPIO_OUTPUT 0x01u
#define AN_GPIO_PULL_UP 0x02u
#define AN_GPIO_PULL_DOWN 0x04u
#define AN_GPIO_ACTIVE_LOW 0x08u
#define AN_GPIO_INIT_HIGH 0x10u

/* Optional peripheral hooks (integer-indexed board tables; return
 * AN_VOS_ENOTSUP on hosts without hardware I/O). */
int32_t os_gpio_configure (uint32_t pin, uint32_t flags);
int32_t os_gpio_set (uint32_t pin, bool high);
int32_t os_gpio_toggle (uint32_t pin);
int32_t os_gpio_get (uint32_t pin);
int32_t os_i2c_read_reg (uint32_t bus, uint8_t addr, uint8_t reg, uint8_t *out);
int32_t os_i2c_write_reg (uint32_t bus, uint8_t addr, uint8_t reg, uint8_t val);
int32_t os_i2c_read (uint32_t bus, uint8_t addr, uint8_t *buf, size_t len);
int32_t os_i2c_write (uint32_t bus, uint8_t addr, const uint8_t *buf,
                      size_t len);
int32_t os_spi_transceive (uint32_t bus, int32_t cs_pin, const uint8_t *tx,
                           size_t tx_len, uint8_t *rx, size_t rx_len);
int32_t os_reset (void);

/* Hardware IRQ edge flags for os_irq_watch / actor-watch-irq!. */
#define AN_IRQ_NONE 0x00u
#define AN_IRQ_RISING 0x01u
#define AN_IRQ_FALLING 0x02u
#define AN_IRQ_BOTH 0x03u

/* Route edge IRQs for `pin' into the event queue tagged with `target_pid'.
 * Passing flags == AN_IRQ_NONE disables and detaches the watch. */
int32_t os_irq_watch (uint32_t pin, uint32_t flags, uint32_t target_pid);

/* Pop the next hardware event from the queue, waiting up to `timeout_ms'.
 * Returns 1 if an event was written, 0 on timeout/empty, or negative err. */
int32_t os_event_pop (uint32_t *pid_out, uint32_t *pin_out, uint32_t *edge_out,
                      uint32_t timeout_ms);

/* File I/O modes for os_file_open / %file-open. */
#define AN_FILE_READ 0u
#define AN_FILE_WRITE 1u
#define AN_FILE_APPEND 2u

int32_t os_file_open (const char *path, uint32_t mode);
int32_t os_file_close (int32_t fd);
int32_t os_file_read (int32_t fd, uint8_t *buf, size_t len);
int32_t os_file_write (int32_t fd, const uint8_t *buf, size_t len);
int32_t os_file_exists (const char *path);
int32_t os_file_delete (const char *path);

/* TCP socket hooks (flat descriptor indices; return negative an_vos_err on
 * failure or AN_VOS_ENOTSUP when sockets are not built in). */
int32_t os_sock_connect (const char *host, uint16_t port);
int32_t os_sock_connect_tls (const char *host, uint16_t port,
                             const char *ca_pem);
int32_t os_sock_listen (uint16_t port, uint32_t backlog);
int32_t os_sock_accept (int32_t listen_sd, uint32_t timeout_ms);
int32_t os_sock_recv (int32_t sd, uint8_t *buf, size_t len,
                      uint32_t timeout_ms);
int32_t os_sock_send (int32_t sd, const uint8_t *buf, size_t len);
int32_t os_sock_close (int32_t sd);

/* IoT peripheral & Wi-Fi hooks (return AN_VOS_ENOTSUP when unavailable). */
int32_t os_pwm_set (uint32_t ch, uint32_t period_ns, uint32_t pulse_ns);
int32_t os_adc_read (uint32_t ch);
int32_t os_uart_write (uint32_t port, const uint8_t *buf, size_t len);
int32_t os_uart_read (uint32_t port, uint8_t *buf, size_t len,
                      uint32_t timeout_ms);
int32_t os_wdt_init (uint32_t timeout_ms);
int32_t os_wdt_feed (void);

#define AN_WIFI_DOWN 0
#define AN_WIFI_CONNECTING 1
#define AN_WIFI_CONNECTED 2

int32_t os_wifi_connect (const char *ssid, const char *pass,
                         uint32_t timeout_ms);
int32_t os_wifi_disconnect (void);
int32_t os_wifi_status (void);

/* Multiplexed app-data link channel (e.g. Alonzo BLE/USB FT_PUBSUB 0x20,
 * or bounded in-process loopback queue on Linux CI). */
#define AN_LINK_MAX_PAYLOAD 240u
int32_t os_link_send (const uint8_t *buf, size_t len);
int32_t os_link_recv (uint8_t *buf, size_t cap, uint32_t timeout_ms);

/* Random bytes and key-value persistent storage (NVS). */
int32_t os_random (uint8_t *buf, size_t len);
int32_t os_nvs_get (const char *key, uint8_t *buf, size_t cap);
int32_t os_nvs_set (const char *key, const uint8_t *buf, size_t len);
int32_t os_nvs_del (const char *key);
void os_yield (void);
#endif

#endif /* ANIMULA_VOS_H */

/* SPDX-License-Identifier: GPL-2.0-or-later */
/* VOS for Linux userland (CI, development).  Uses libc. */
#define _POSIX_C_SOURCE 200809L
#include "../vos.h"

#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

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
  (void)fwrite (buf, 1, len, stdout);
}

int32_t os_read (uint8_t *buf, size_t cap, uint32_t timeout_ms)
{
  struct pollfd pfd;
  int pto, pr;
  ssize_t n;

  if (!buf || cap == 0u)
    return AN_VOS_EINVAL;
  if (cap > (size_t)INT32_MAX)
    cap = (size_t)INT32_MAX;

  pfd.fd = STDIN_FILENO;
  pfd.events = POLLIN;
  pfd.revents = 0;

  if (timeout_ms == UINT32_MAX)
    pto = -1;
  else if (timeout_ms > (uint32_t)INT32_MAX)
    pto = INT32_MAX;
  else
    pto = (int)timeout_ms;

  pr = poll (&pfd, 1, pto);
  if (pr == 0)
    return (timeout_ms == 0u) ? AN_VOS_EAGAIN : AN_VOS_ETIMEDOUT;
  if (pr < 0)
    return AN_VOS_EIO;

  n = read (STDIN_FILENO, buf, cap);
  if (n < 0)
    return AN_VOS_EIO;
  return (int32_t)n;
}

int32_t os_sleep_us (uint32_t us)
{
  struct timespec req, rem;

  req.tv_sec = (time_t)(us / 1000000u);
  req.tv_nsec = (long)((us % 1000000u) * 1000u);
  if (nanosleep (&req, &rem) != 0)
    return AN_VOS_EIO;
  return AN_VOS_OK;
}

void os_log (int level, const char *msg)
{
  static const char *const tag[] = {"error", "warning", "info", "debug"};
  fprintf (stderr, "animula: %s: %s\n",
           tag[(level < 0 || level > 3) ? 0 : level], msg);
}

uint64_t os_time_ns (void)
{
  struct timespec ts;
  clock_gettime (CLOCK_MONOTONIC, &ts);
  return (uint64_t)ts.tv_sec * 1000000000u + (uint64_t)ts.tv_nsec;
}

const char *os_platform (void)
{
  return "linux";
}

const char *os_board_id (void)
{
  return "linux-host";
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
  if (timeout_ms > 0u)
    (void)os_sleep_us (timeout_ms * 1000u);
  return 0;
}

#define AN_LINUX_MAX_FILES 16
#define AN_LINUX_MAX_SOCKS 16

static int linux_files[AN_LINUX_MAX_FILES];
static bool linux_file_used[AN_LINUX_MAX_FILES];
static int linux_socks[AN_LINUX_MAX_SOCKS];
static bool linux_sock_used[AN_LINUX_MAX_SOCKS];

static int alloc_file_slot (int real_fd)
{
  int i;
  for (i = 0; i < AN_LINUX_MAX_FILES; i++)
  {
    if (!linux_file_used[i])
    {
      linux_file_used[i] = true;
      linux_files[i] = real_fd;
      return i;
    }
  }
  return -1;
}

static int alloc_sock_slot (int real_fd)
{
  int i;
  for (i = 0; i < AN_LINUX_MAX_SOCKS; i++)
  {
    if (!linux_sock_used[i])
    {
      linux_sock_used[i] = true;
      linux_socks[i] = real_fd;
      return i;
    }
  }
  return -1;
}

int32_t os_file_open (const char *path, uint32_t mode)
{
  int flags;
  int real_fd, slot;

  if (!path || path[0] == '\0')
    return AN_VOS_EINVAL;
  if (mode == AN_FILE_READ)
    flags = O_RDONLY;
  else if (mode == AN_FILE_WRITE)
    flags = O_WRONLY | O_CREAT | O_TRUNC;
  else if (mode == AN_FILE_APPEND)
    flags = O_WRONLY | O_CREAT | O_APPEND;
  else
    return AN_VOS_EINVAL;

  real_fd = open (path, flags, 0644);
  if (real_fd < 0)
    return AN_VOS_EIO;
  slot = alloc_file_slot (real_fd);
  if (slot < 0)
  {
    (void)close (real_fd);
    return AN_VOS_ENOMEM;
  }
  return slot;
}

int32_t os_file_close (int32_t fd)
{
  if (fd < 0 || fd >= AN_LINUX_MAX_FILES || !linux_file_used[fd])
    return AN_VOS_EINVAL;
  (void)close (linux_files[fd]);
  linux_files[fd] = -1;
  linux_file_used[fd] = false;
  return AN_VOS_OK;
}

int32_t os_file_read (int32_t fd, uint8_t *buf, size_t len)
{
  ssize_t n;
  if (fd < 0 || fd >= AN_LINUX_MAX_FILES || !linux_file_used[fd] || !buf)
    return AN_VOS_EINVAL;
  if (len == 0u)
    return 0;
  if (len > (size_t)INT32_MAX)
    len = (size_t)INT32_MAX;
  n = read (linux_files[fd], buf, len);
  if (n < 0)
    return AN_VOS_EIO;
  return (int32_t)n;
}

int32_t os_file_write (int32_t fd, const uint8_t *buf, size_t len)
{
  ssize_t n;
  if (fd < 0 || fd >= AN_LINUX_MAX_FILES || !linux_file_used[fd])
    return AN_VOS_EINVAL;
  if (len == 0u)
    return 0;
  if (!buf)
    return AN_VOS_EINVAL;
  if (len > (size_t)INT32_MAX)
    len = (size_t)INT32_MAX;
  n = write (linux_files[fd], buf, len);
  if (n < 0)
    return AN_VOS_EIO;
  return (int32_t)n;
}

int32_t os_file_exists (const char *path)
{
  if (!path || path[0] == '\0')
    return 0;
  return (access (path, F_OK) == 0) ? 1 : 0;
}

int32_t os_file_delete (const char *path)
{
  if (!path || path[0] == '\0')
    return AN_VOS_EINVAL;
  return (unlink (path) == 0) ? AN_VOS_OK : AN_VOS_ENOENT;
}

int32_t os_sock_connect (const char *host, uint16_t port)
{
  struct addrinfo hints, *res = NULL, *it;
  char port_str[16];
  int s = -1, slot;

  if (!host || host[0] == '\0')
    return AN_VOS_EINVAL;

  memset (&hints, 0, sizeof (hints));
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;
  (void)snprintf (port_str, sizeof (port_str), "%u", (unsigned int)port);

  if (getaddrinfo (host, port_str, &hints, &res) != 0)
    return AN_VOS_EIO;

  for (it = res; it != NULL; it = it->ai_next)
  {
    s = socket (it->ai_family, it->ai_socktype, it->ai_protocol);
    if (s < 0)
      continue;
    if (connect (s, it->ai_addr, it->ai_addrlen) == 0)
      break;
    (void)close (s);
    s = -1;
  }
  freeaddrinfo (res);

  if (s < 0)
    return AN_VOS_EIO;
  slot = alloc_sock_slot (s);
  if (slot < 0)
  {
    (void)close (s);
    return AN_VOS_ENOMEM;
  }
  return slot;
}

int32_t os_sock_listen (uint16_t port, uint32_t backlog)
{
  struct sockaddr_in sin;
  int s, opt = 1, slot;

  s = socket (AF_INET, SOCK_STREAM, 0);
  if (s < 0)
    return AN_VOS_EIO;
  (void)setsockopt (s, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof (opt));

  memset (&sin, 0, sizeof (sin));
  sin.sin_family = AF_INET;
  sin.sin_addr.s_addr = htonl (INADDR_ANY);
  sin.sin_port = htons (port);

  if (bind (s, (struct sockaddr *)&sin, sizeof (sin)) != 0
      || listen (s, (backlog == 0u) ? 4 : (int)backlog) != 0)
  {
    (void)close (s);
    return AN_VOS_EIO;
  }
  slot = alloc_sock_slot (s);
  if (slot < 0)
  {
    (void)close (s);
    return AN_VOS_ENOMEM;
  }
  return slot;
}

int32_t os_sock_accept (int32_t listen_sd, uint32_t timeout_ms)
{
  struct pollfd pfd;
  int pr, cs, slot;

  if (listen_sd < 0 || listen_sd >= AN_LINUX_MAX_SOCKS
      || !linux_sock_used[listen_sd])
    return AN_VOS_EINVAL;

  pfd.fd = linux_socks[listen_sd];
  pfd.events = POLLIN;
  pfd.revents = 0;
  pr = poll (&pfd, 1, (timeout_ms == UINT32_MAX) ? -1 : (int)timeout_ms);
  if (pr == 0)
    return AN_VOS_ETIMEDOUT;
  if (pr < 0)
    return AN_VOS_EIO;

  cs = accept (linux_socks[listen_sd], NULL, NULL);
  if (cs < 0)
    return AN_VOS_EIO;
  slot = alloc_sock_slot (cs);
  if (slot < 0)
  {
    (void)close (cs);
    return AN_VOS_ENOMEM;
  }
  return slot;
}

int32_t os_sock_recv (int32_t sd, uint8_t *buf, size_t len, uint32_t timeout_ms)
{
  struct pollfd pfd;
  int pr;
  ssize_t n;

  if (sd < 0 || sd >= AN_LINUX_MAX_SOCKS || !linux_sock_used[sd] || !buf)
    return AN_VOS_EINVAL;
  if (len == 0u)
    return 0;

  pfd.fd = linux_socks[sd];
  pfd.events = POLLIN;
  pfd.revents = 0;
  pr = poll (&pfd, 1, (timeout_ms == UINT32_MAX) ? -1 : (int)timeout_ms);
  if (pr == 0)
    return AN_VOS_ETIMEDOUT;
  if (pr < 0)
    return AN_VOS_EIO;

  if (len > (size_t)INT32_MAX)
    len = (size_t)INT32_MAX;
  n = recv (linux_socks[sd], buf, len, 0);
  if (n < 0)
    return AN_VOS_EIO;
  return (int32_t)n;
}

int32_t os_sock_send (int32_t sd, const uint8_t *buf, size_t len)
{
  ssize_t n;
  if (sd < 0 || sd >= AN_LINUX_MAX_SOCKS || !linux_sock_used[sd])
    return AN_VOS_EINVAL;
  if (len == 0u)
    return 0;
  if (!buf)
    return AN_VOS_EINVAL;
  if (len > (size_t)INT32_MAX)
    len = (size_t)INT32_MAX;
  n = send (linux_socks[sd], buf, len, MSG_NOSIGNAL);
  if (n < 0)
    return AN_VOS_EIO;
  return (int32_t)n;
}

int32_t os_sock_close (int32_t sd)
{
  if (sd < 0 || sd >= AN_LINUX_MAX_SOCKS || !linux_sock_used[sd])
    return AN_VOS_EINVAL;
  (void)close (linux_socks[sd]);
  linux_socks[sd] = -1;
  linux_sock_used[sd] = false;
  return AN_VOS_OK;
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

/* Bounded 8-slot in-process loopback queue for app link frames (CI). */
#define AN_LINUX_LINK_Q_CAP 8u
typedef struct
{
  uint16_t len;
  uint8_t data[AN_LINK_MAX_PAYLOAD];
} an_linux_link_msg_t;

static an_linux_link_msg_t linux_link_q[AN_LINUX_LINK_Q_CAP];
static uint32_t linux_link_head;
static uint32_t linux_link_tail;
static uint32_t linux_link_count;

int32_t os_link_send (const uint8_t *buf, size_t len)
{
  if ((len > 0u && !buf) || len > AN_LINK_MAX_PAYLOAD)
    return AN_VOS_EINVAL;
  if (linux_link_count >= AN_LINUX_LINK_Q_CAP)
    return AN_VOS_ENOMEM;
  linux_link_q[linux_link_tail].len = (uint16_t)len;
  if (len > 0u)
    memcpy (linux_link_q[linux_link_tail].data, buf, len);
  linux_link_tail = (linux_link_tail + 1u) % AN_LINUX_LINK_Q_CAP;
  linux_link_count++;
  return (int32_t)len;
}

int32_t os_link_recv (uint8_t *buf, size_t cap, uint32_t timeout_ms)
{
  uint16_t n;
  (void)timeout_ms;
  if (!buf)
    return AN_VOS_EINVAL;
  if (linux_link_count == 0u)
    return AN_VOS_ETIMEDOUT;
  n = linux_link_q[linux_link_head].len;
  if ((size_t)n > cap)
    return AN_VOS_ENOMEM;
  if (n > 0u)
    memcpy (buf, linux_link_q[linux_link_head].data, n);
  linux_link_head = (linux_link_head + 1u) % AN_LINUX_LINK_Q_CAP;
  linux_link_count--;
  return (int32_t)n;
}
#endif

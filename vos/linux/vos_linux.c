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
/* VOS for Linux userland (CI, development).  Uses libc. */
#define _POSIX_C_SOURCE 200809L
#include "../vos.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <poll.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#if defined(AN_TLS_MBEDTLS)
#include <mbedtls/ctr_drbg.h>
#include <mbedtls/entropy.h>
#include <mbedtls/net_sockets.h>
#include <mbedtls/ssl.h>
#include <mbedtls/x509_crt.h>
#elif defined(AN_TLS_OPENSSL)
#include <openssl/bio.h>
#include <openssl/pem.h>
#include <openssl/ssl.h>
#include <openssl/x509.h>
#endif

void *os_malloc (size_t size)
{
  return malloc (size);
}

void os_free (void *ptr)
{
  free (ptr);
}

bool os_xip_reserve (size_t total_bytes)
{
  (void)total_bytes;
  return false;
}

const void *os_xip_store (const void *data, size_t len)
{
  (void)data;
  (void)len;
  return NULL;
}

bool os_xip_owns (const void *ptr)
{
  (void)ptr;
  return false;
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
static bool linux_sock_listener[AN_LINUX_MAX_SOCKS];
#if defined(AN_TLS_MBEDTLS)
typedef struct
{
  mbedtls_net_context net;
  mbedtls_ssl_context ssl;
  mbedtls_ssl_config conf;
  mbedtls_x509_crt cacert;
  mbedtls_ctr_drbg_context ctr_drbg;
  mbedtls_entropy_context entropy;
  bool active;
} an_linux_tls_t;
static an_linux_tls_t linux_tls[AN_LINUX_MAX_SOCKS];
#elif defined(AN_TLS_OPENSSL)
typedef struct
{
  SSL_CTX *ctx;
  SSL *ssl;
  bool active;
} an_linux_tls_t;
static an_linux_tls_t linux_tls[AN_LINUX_MAX_SOCKS];
#endif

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
      linux_sock_listener[i] = false;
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

int32_t os_sock_connect_tls (const char *host, uint16_t port,
                             const char *ca_pem)
{
#if defined(AN_TLS_MBEDTLS)
  int slot, rc;
  char port_str[16];
  an_linux_tls_t *t;
  const char *pers = "animula_tls";

  if (!host || host[0] == '\0')
    return AN_VOS_EINVAL;
  slot = alloc_sock_slot (-1);
  if (slot < 0)
    return AN_VOS_ENOMEM;
  t = &linux_tls[slot];
  memset (t, 0, sizeof (*t));
  mbedtls_net_init (&t->net);
  mbedtls_ssl_init (&t->ssl);
  mbedtls_ssl_config_init (&t->conf);
  mbedtls_x509_crt_init (&t->cacert);
  mbedtls_ctr_drbg_init (&t->ctr_drbg);
  mbedtls_entropy_init (&t->entropy);

  (void)snprintf (port_str, sizeof (port_str), "%u", (unsigned int)port);
  rc = mbedtls_ctr_drbg_seed (&t->ctr_drbg, mbedtls_entropy_func, &t->entropy,
                              (const unsigned char *)pers, strlen (pers));
  if (rc != 0)
    goto fail_mbed;
  if (ca_pem && ca_pem[0] != '\0')
  {
    rc = mbedtls_x509_crt_parse (&t->cacert, (const unsigned char *)ca_pem,
                                 strlen (ca_pem) + 1u);
    if (rc != 0)
      goto fail_mbed;
  }
  rc = mbedtls_net_connect (&t->net, host, port_str, MBEDTLS_NET_PROTO_TCP);
  if (rc != 0)
    goto fail_mbed;
  rc = mbedtls_ssl_config_defaults (&t->conf, MBEDTLS_SSL_IS_CLIENT,
                                    MBEDTLS_SSL_TRANSPORT_STREAM,
                                    MBEDTLS_SSL_PRESET_DEFAULT);
  if (rc != 0)
    goto fail_mbed;
  if (ca_pem && ca_pem[0] != '\0')
  {
    mbedtls_ssl_conf_authmode (&t->conf, MBEDTLS_SSL_VERIFY_REQUIRED);
    mbedtls_ssl_conf_ca_chain (&t->conf, &t->cacert, NULL);
  }
  else
  {
    mbedtls_ssl_conf_authmode (&t->conf, MBEDTLS_SSL_VERIFY_NONE);
  }
  mbedtls_ssl_conf_rng (&t->conf, mbedtls_ctr_drbg_random, &t->ctr_drbg);
  rc = mbedtls_ssl_setup (&t->ssl, &t->conf);
  if (rc != 0)
    goto fail_mbed;
  rc = mbedtls_ssl_set_hostname (&t->ssl, host);
  if (rc != 0)
    goto fail_mbed;
  mbedtls_ssl_set_bio (&t->ssl, &t->net, mbedtls_net_send, mbedtls_net_recv,
                       NULL);
  while ((rc = mbedtls_ssl_handshake (&t->ssl)) != 0)
  {
    if (rc != MBEDTLS_ERR_SSL_WANT_READ && rc != MBEDTLS_ERR_SSL_WANT_WRITE)
      goto fail_mbed;
  }
  linux_socks[slot] = t->net.fd;
  t->active = true;
  return slot;

fail_mbed:
  mbedtls_net_free (&t->net);
  mbedtls_x509_crt_free (&t->cacert);
  mbedtls_ssl_free (&t->ssl);
  mbedtls_ssl_config_free (&t->conf);
  mbedtls_ctr_drbg_free (&t->ctr_drbg);
  mbedtls_entropy_free (&t->entropy);
  linux_socks[slot] = -1;
  linux_sock_used[slot] = false;
  return AN_VOS_EIO;
#elif defined(AN_TLS_OPENSSL)
  int slot, s;
  SSL_CTX *ctx = NULL;
  SSL *ssl = NULL;

  if (!host || host[0] == '\0')
    return AN_VOS_EINVAL;
  slot = os_sock_connect (host, port);
  if (slot < 0)
    return slot;
  s = linux_socks[slot];
  ctx = SSL_CTX_new (TLS_client_method ());
  if (!ctx)
    goto fail_ossl;
  if (ca_pem && ca_pem[0] != '\0')
  {
    BIO *bio = BIO_new_mem_buf (ca_pem, (int)strlen (ca_pem));
    X509_STORE *store = SSL_CTX_get_cert_store (ctx);
    X509 *cert = NULL;
    int loaded = 0;
    if (!bio || !store)
    {
      if (bio)
        BIO_free (bio);
      goto fail_ossl;
    }
    while ((cert = PEM_read_bio_X509 (bio, NULL, NULL, NULL)) != NULL)
    {
      if (X509_STORE_add_cert (store, cert) == 1)
        loaded++;
      X509_free (cert);
    }
    BIO_free (bio);
    if (loaded == 0)
      goto fail_ossl;
    SSL_CTX_set_verify (ctx, SSL_VERIFY_PEER, NULL);
  }
  else
  {
    SSL_CTX_set_verify (ctx, SSL_VERIFY_NONE, NULL);
  }
  ssl = SSL_new (ctx);
  if (!ssl)
    goto fail_ossl;
  (void)SSL_set_tlsext_host_name (ssl, host);
  if (ca_pem && ca_pem[0] != '\0')
  {
    if (SSL_set1_host (ssl, host) != 1)
      goto fail_ossl;
  }
  if (SSL_set_fd (ssl, s) != 1)
    goto fail_ossl;
  if (SSL_connect (ssl) != 1)
    goto fail_ossl;
  linux_tls[slot].ctx = ctx;
  linux_tls[slot].ssl = ssl;
  linux_tls[slot].active = true;
  return slot;

fail_ossl:
  if (ssl)
    SSL_free (ssl);
  if (ctx)
    SSL_CTX_free (ctx);
  (void)close (s);
  linux_socks[slot] = -1;
  linux_sock_used[slot] = false;
  return AN_VOS_EIO;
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
  linux_sock_listener[slot] = true;
  return slot;
}

int32_t os_sock_accept (int32_t listen_sd, uint32_t timeout_ms)
{
  struct pollfd pfd;
  int pr, cs, slot;

  if (listen_sd < 0 || listen_sd >= AN_LINUX_MAX_SOCKS
      || !linux_sock_used[listen_sd] || !linux_sock_listener[listen_sd])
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

  if (sd < 0 || sd >= AN_LINUX_MAX_SOCKS || !linux_sock_used[sd]
      || linux_sock_listener[sd] || !buf)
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
#if defined(AN_TLS_MBEDTLS)
  if (linux_tls[sd].active)
  {
    int r = mbedtls_ssl_read (&linux_tls[sd].ssl, buf, len);
    if (r == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY || r == 0)
      return 0;
    if (r == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_WANT_WRITE)
      return AN_VOS_ETIMEDOUT;
    return (r < 0) ? AN_VOS_EIO : (int32_t)r;
  }
#elif defined(AN_TLS_OPENSSL)
  if (linux_tls[sd].active)
  {
    int r = SSL_read (linux_tls[sd].ssl, buf, (int)len);
    if (r <= 0)
    {
      int err = SSL_get_error (linux_tls[sd].ssl, r);
      if (err == SSL_ERROR_ZERO_RETURN)
        return 0;
      if (err == SSL_ERROR_WANT_READ || err == SSL_ERROR_WANT_WRITE)
        return AN_VOS_ETIMEDOUT;
      return AN_VOS_EIO;
    }
    return (int32_t)r;
  }
#endif
  n = recv (linux_socks[sd], buf, len, 0);
  if (n < 0)
    return AN_VOS_EIO;
  return (int32_t)n;
}

int32_t os_sock_send (int32_t sd, const uint8_t *buf, size_t len)
{
  ssize_t n;
  if (sd < 0 || sd >= AN_LINUX_MAX_SOCKS || !linux_sock_used[sd]
      || linux_sock_listener[sd])
    return AN_VOS_EINVAL;
  if (len == 0u)
    return 0;
  if (!buf)
    return AN_VOS_EINVAL;
  if (len > (size_t)INT32_MAX)
    len = (size_t)INT32_MAX;
#if defined(AN_TLS_MBEDTLS)
  if (linux_tls[sd].active)
  {
    int r = mbedtls_ssl_write (&linux_tls[sd].ssl, buf, len);
    return (r < 0) ? AN_VOS_EIO : (int32_t)r;
  }
#elif defined(AN_TLS_OPENSSL)
  if (linux_tls[sd].active)
  {
    int r = SSL_write (linux_tls[sd].ssl, buf, (int)len);
    return (r <= 0) ? AN_VOS_EIO : (int32_t)r;
  }
#endif
  n = send (linux_socks[sd], buf, len, MSG_NOSIGNAL);
  if (n < 0)
    return AN_VOS_EIO;
  return (int32_t)n;
}

int32_t os_sock_close (int32_t sd)
{
  if (sd < 0 || sd >= AN_LINUX_MAX_SOCKS || !linux_sock_used[sd])
    return AN_VOS_EINVAL;
#if defined(AN_TLS_MBEDTLS)
  if (linux_tls[sd].active)
  {
    (void)mbedtls_ssl_close_notify (&linux_tls[sd].ssl);
    mbedtls_net_free (&linux_tls[sd].net);
    mbedtls_x509_crt_free (&linux_tls[sd].cacert);
    mbedtls_ssl_free (&linux_tls[sd].ssl);
    mbedtls_ssl_config_free (&linux_tls[sd].conf);
    mbedtls_ctr_drbg_free (&linux_tls[sd].ctr_drbg);
    mbedtls_entropy_free (&linux_tls[sd].entropy);
    linux_tls[sd].active = false;
    linux_socks[sd] = -1;
    linux_sock_used[sd] = false;
    linux_sock_listener[sd] = false;
    return AN_VOS_OK;
  }
#elif defined(AN_TLS_OPENSSL)
  if (linux_tls[sd].active)
  {
    (void)SSL_shutdown (linux_tls[sd].ssl);
    SSL_free (linux_tls[sd].ssl);
    SSL_CTX_free (linux_tls[sd].ctx);
    linux_tls[sd].ssl = NULL;
    linux_tls[sd].ctx = NULL;
    linux_tls[sd].active = false;
  }
#endif
  (void)close (linux_socks[sd]);
  linux_socks[sd] = -1;
  linux_sock_used[sd] = false;
  linux_sock_listener[sd] = false;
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
  static const char dir[] = "/tmp/animula-nvs";
  int n;
  if (!an_nvs_key_valid (key))
    return AN_VOS_EINVAL;
  (void)mkdir (dir, 0700);
  n = snprintf (out, cap, "%s/%s", dir, key);
  if (n <= 0 || (size_t)n >= cap)
    return AN_VOS_EINVAL;
  return AN_VOS_OK;
}

int32_t os_random (uint8_t *buf, size_t len)
{
  int fd;
  size_t got = 0u;
  if (len == 0u)
    return AN_VOS_OK;
  if (!buf)
    return AN_VOS_EINVAL;
  fd = open ("/dev/urandom", O_RDONLY);
  if (fd < 0)
    return AN_VOS_EIO;
  while (got < len)
  {
    ssize_t n = read (fd, buf + got, len - got);
    if (n < 0)
    {
      if (errno == EINTR)
        continue;
      (void)close (fd);
      return AN_VOS_EIO;
    }
    if (n == 0)
    {
      (void)close (fd);
      return AN_VOS_EIO;
    }
    got += (size_t)n;
  }
  (void)close (fd);
  return AN_VOS_OK;
}

int32_t os_nvs_get (const char *key, uint8_t *buf, size_t cap)
{
  char path[96];
  int fd;
  size_t got = 0u;
  int32_t rc;
  if (!buf || cap == 0u)
    return AN_VOS_EINVAL;
  rc = an_nvs_path (key, path, sizeof (path));
  if (rc != AN_VOS_OK)
    return rc;
  fd = open (path, O_RDONLY);
  if (fd < 0)
    return (errno == ENOENT) ? AN_VOS_ENOENT : AN_VOS_EIO;
  while (got < cap)
  {
    ssize_t n = read (fd, buf + got, cap - got);
    if (n < 0)
    {
      if (errno == EINTR)
        continue;
      (void)close (fd);
      return AN_VOS_EIO;
    }
    if (n == 0)
      break;
    got += (size_t)n;
  }
  if (got == cap)
  {
    uint8_t extra;
    ssize_t n = read (fd, &extra, 1u);
    if (n > 0)
    {
      (void)close (fd);
      return AN_VOS_ENOMEM;
    }
  }
  (void)close (fd);
  return (int32_t)got;
}

int32_t os_nvs_set (const char *key, const uint8_t *buf, size_t len)
{
  char path[96];
  int fd;
  size_t put = 0u;
  int32_t rc;
  if (len > 0u && !buf)
    return AN_VOS_EINVAL;
  rc = an_nvs_path (key, path, sizeof (path));
  if (rc != AN_VOS_OK)
    return rc;
  fd = open (path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
  if (fd < 0)
    return AN_VOS_EIO;
  while (put < len)
  {
    ssize_t n = write (fd, buf + put, len - put);
    if (n < 0)
    {
      if (errno == EINTR)
        continue;
      (void)close (fd);
      return AN_VOS_EIO;
    }
    put += (size_t)n;
  }
  if (close (fd) != 0)
    return AN_VOS_EIO;
  return AN_VOS_OK;
}

int32_t os_nvs_del (const char *key)
{
  char path[96];
  int32_t rc = an_nvs_path (key, path, sizeof (path));
  if (rc != AN_VOS_OK)
    return rc;
  if (unlink (path) != 0)
    return (errno == ENOENT) ? AN_VOS_ENOENT : AN_VOS_EIO;
  return AN_VOS_OK;
}

void os_yield (void)
{
  (void)sched_yield ();
}
#endif

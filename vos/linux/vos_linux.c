/* SPDX-License-Identifier: GPL-2.0-or-later */
/* VOS for Linux userland (CI, development).  Uses libc. */
#include "../vos.h"

#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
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

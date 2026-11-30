/* SPDX-License-Identifier: GPL-2.0-or-later */
/* VOS for Linux userland (CI, development).  Uses libc. */
#include "../vos.h"

#include <stdio.h>
#include <stdlib.h>
#include <time.h>

void *
os_malloc (size_t size)
{
  return malloc (size);
}

void
os_free (void *ptr)
{
  free (ptr);
}

void
os_write (const char *buf, size_t len)
{
  (void)fwrite (buf, 1, len, stdout);
}

void
os_log (int level, const char *msg)
{
  static const char *const tag[] = { "error", "warning", "info", "debug" };
  fprintf (stderr, "animula: %s: %s\n", tag[(level < 0 || level > 3) ? 0 : level],
           msg);
}

uint64_t
os_time_ns (void)
{
  struct timespec ts;
  clock_gettime (CLOCK_MONOTONIC, &ts);
  return (uint64_t)ts.tv_sec * 1000000000u + (uint64_t)ts.tv_nsec;
}

const char *
os_platform (void)
{
  return "linux";
}

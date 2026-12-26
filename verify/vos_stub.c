/* SPDX-License-Identifier: GPL-2.0-or-later */
/* VOS for the verification harnesses: libc memory, output discarded. */
#include "../vos/vos.h"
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
  return "verify";
}
const char *os_board_id (void)
{
  return "verify";
}

// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * VOS for the Linux kernel module (boom).
 *
 * os_malloc/os_free carve from the pool reserved at module init; they are
 * only reached while a program is being loaded or unloaded, under the
 * module's mutex, in process context.  The interpreter never allocates.
 */
#include <linux/kernel.h>
#include <linux/ktime.h>
#include <linux/printk.h>

#include "../vos.h"
#include "boom.h"
#include "boom_pool.h"

void *os_malloc (size_t size)
{
  return boom_pool_alloc (&boom_state.pool, size);
}

void os_free (void *ptr)
{
  boom_pool_free (&boom_state.pool, ptr);
}

void os_write (const char *buf, size_t len)
{
  /* the kernel tier has no display; keep this for diagnostics only */
  pr_info_ratelimited ("animula-boom: %.*s\n", (int)min_t (size_t, len, 200),
                       buf);
}

int32_t os_read (uint8_t *buf, size_t cap, uint32_t timeout_ms)
{
  (void)buf;
  (void)cap;
  (void)timeout_ms;
  return AN_VOS_ENOTSUP;
}

int32_t os_sleep_us (uint32_t us)
{
  (void)us;
  return AN_VOS_ENOTSUP;
}

void os_log (int level, const char *msg)
{
  if (level <= 0)
    pr_err_ratelimited ("animula-boom: %s\n", msg);
  else if (level == 1)
    pr_warn_ratelimited ("animula-boom: %s\n", msg);
  else
    pr_info_ratelimited ("animula-boom: %s\n", msg);
}

uint64_t os_time_ns (void)
{
  return ktime_get_ns ();
}

const char *os_platform (void)
{
  return "boom";
}

const char *os_board_id (void)
{
  return "boom-kernel";
}

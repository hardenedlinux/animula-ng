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
/*
 * boom-um: the boom VOS layer simulated in userland, so CI can test boom
 * semantics without loading the module.
 *
 * Same allocator as the module (boom_pool), over one region reserved at
 * start-up; libc malloc is never used by the core.  Built with AN_KERNEL, so
 * the core is the kernel-tier core: no floating point, no display.
 * Pool size: ANIMULA_BOOM_POOL_KB (default 4096).
 */
#include "../boom/boom_pool.h"
#include "../vos.h"

#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <time.h>

static boom_pool pool;
static int pool_ready;

static void pool_setup (void)
{
  const char *env = getenv ("ANIMULA_BOOM_POOL_KB");
  size_t kb = env ? (size_t)strtoul (env, NULL, 0) : 4096u;
  void *region;
  if (kb < 64u)
    kb = 64u;
  /* one mapping, taken once, like the module's vmalloc at init */
  region = mmap (NULL, kb * 1024u, PROT_READ | PROT_WRITE,
                 MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (region == MAP_FAILED)
  {
    fprintf (stderr, "boom-um: cannot reserve pool\n");
    exit (3);
  }
  boom_pool_init (&pool, region, kb * 1024u);
  pool_ready = 1;
}

void *os_malloc (size_t size)
{
  if (!pool_ready)
    pool_setup ();
  return boom_pool_alloc (&pool, size);
}

void os_free (void *ptr)
{
  if (pool_ready)
    boom_pool_free (&pool, ptr);
}

void os_write (const char *buf, size_t len)
{
  (void)fwrite (buf, 1, len, stdout);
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
  fprintf (stderr, "boom-um[%d]: %s\n", level, msg);
}

uint64_t os_time_ns (void)
{
  struct timespec ts;
  clock_gettime (CLOCK_MONOTONIC, &ts);
  return (uint64_t)ts.tv_sec * 1000000000u + (uint64_t)ts.tv_nsec;
}

const char *os_platform (void)
{
  return "boom-um";
}

const char *os_board_id (void)
{
  return "boom-um";
}

/* exposed for the test tool */
int boom_um_pool_check (void);
size_t boom_um_pool_used (void);

int boom_um_pool_check (void)
{
  return pool_ready ? boom_pool_check (&pool) : 0;
}

size_t boom_um_pool_used (void)
{
  return pool.used;
}

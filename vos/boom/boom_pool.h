/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * boom pool: the allocator behind os_malloc/os_free on the boom layer.
 *
 * One region is handed over at module init (process context).  After that
 * nothing allocates from the kernel: os_malloc carves blocks out of the
 * region, os_free returns them.  The same code runs in the module and in the
 * userland boom-um test layer, so CI tests the real allocator.
 *
 * Not thread-safe by itself: the boom layer serialises load/unload with a
 * mutex, and the interpreter never calls os_malloc.
 */
#ifndef ANIMULA_BOOM_POOL_H
#define ANIMULA_BOOM_POOL_H

#include "../vos_types.h"

typedef struct boom_pool
{
  uint8_t *base;
  size_t size;      /* bytes, multiple of 16 */
  size_t used;      /* bytes in allocated blocks, headers included */
  size_t peak;
  uint32_t allocs;
  uint32_t failures;
} boom_pool;

void boom_pool_init (boom_pool *p, void *region, size_t size);
void *boom_pool_alloc (boom_pool *p, size_t size);
void boom_pool_free (boom_pool *p, void *ptr);
/* consistency check for tests: 0 = ok */
int boom_pool_check (const boom_pool *p);

#endif

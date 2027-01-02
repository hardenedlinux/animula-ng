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
  size_t size; /* bytes, multiple of 16 */
  size_t used; /* bytes in allocated blocks, headers included */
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

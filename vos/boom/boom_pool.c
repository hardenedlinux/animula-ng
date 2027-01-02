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
 * First-fit allocator over one region with boundary tags.
 *
 * Block = 16-byte header + payload (multiple of 16):
 *     header.size  payload bytes
 *     header.prev  payload bytes of the previous block (0 for the first)
 *     header.flags bit 0: in use
 * Blocks tile the region exactly, so walking by size visits every block;
 * free neighbours are merged on free.  All loops are bounded by the number
 * of blocks, which is bounded by size / 16.
 */
#include "boom_pool.h"

#define HDR 16u
#define USED 1u

typedef struct bhdr
{
  uint32_t size;
  uint32_t prev;
  uint32_t flags;
  uint32_t magic;
} bhdr;

#define MAGIC 0xB00Bu

static bhdr *at (const boom_pool *p, size_t off)
{
  return (bhdr *)(void *)(p->base + off);
}

void boom_pool_init (boom_pool *p, void *region, size_t size)
{
  bhdr *h;
  size &= ~(size_t)15u;
  if (size > 0xFFFFFFF0u)
    size = 0xFFFFFFF0u;
  p->base = (uint8_t *)region;
  p->size = size;
  p->used = 0;
  p->peak = 0;
  p->allocs = 0;
  p->failures = 0;
  if (size < 2u * HDR)
  {
    p->size = 0;
    return;
  }
  h = at (p, 0);
  h->size = (uint32_t)(size - HDR);
  h->prev = 0;
  h->flags = 0;
  h->magic = MAGIC;
}

void *boom_pool_alloc (boom_pool *p, size_t size)
{
  size_t off = 0, guard = p->size / HDR + 1u;
  size_t need = (size + 15u) & ~(size_t)15u;
  if (need == 0u)
    need = 16u;
  if (p->size == 0u || need > p->size)
  {
    p->failures++;
    return NULL;
  }
  while (off < p->size && guard-- > 0u)
  {
    bhdr *h = at (p, off);
    if ((h->flags & USED) == 0u && h->size >= need)
    {
      if (h->size >= need + HDR + 16u)
      {
        /* split */
        size_t noff = off + HDR + need;
        bhdr *n = at (p, noff);
        size_t after = noff + HDR + (h->size - need - HDR);
        n->size = (uint32_t)(h->size - need - HDR);
        n->prev = (uint32_t)need;
        n->flags = 0;
        n->magic = MAGIC;
        h->size = (uint32_t)need;
        if (after < p->size)
          at (p, after)->prev = n->size;
      }
      h->flags = USED;
      p->used += h->size + HDR;
      if (p->used > p->peak)
        p->peak = p->used;
      p->allocs++;
      return p->base + off + HDR;
    }
    off += HDR + h->size;
  }
  p->failures++;
  return NULL;
}

void boom_pool_free (boom_pool *p, void *ptr)
{
  size_t off;
  bhdr *h;
  if (ptr == NULL)
    return;
  if ((uint8_t *)ptr < p->base + HDR || (uint8_t *)ptr >= p->base + p->size)
    return; /* not ours: ignore rather than corrupt */
  off = (size_t)((uint8_t *)ptr - p->base) - HDR;
  h = at (p, off);
  if (h->magic != MAGIC || (h->flags & USED) == 0u)
    return;
  h->flags = 0;
  p->used -= h->size + HDR;

  /* merge with next */
  {
    size_t noff = off + HDR + h->size;
    if (noff < p->size)
    {
      bhdr *n = at (p, noff);
      if ((n->flags & USED) == 0u)
      {
        size_t after = noff + HDR + n->size;
        h->size += HDR + n->size;
        n->magic = 0;
        if (after < p->size)
          at (p, after)->prev = h->size;
      }
    }
  }
  /* merge with previous */
  if (off > 0u)
  {
    size_t poff = off - HDR - h->prev;
    bhdr *pr = at (p, poff);
    if ((pr->flags & USED) == 0u)
    {
      size_t after = off + HDR + h->size;
      pr->size += HDR + h->size;
      h->magic = 0;
      if (after < p->size)
        at (p, after)->prev = pr->size;
    }
  }
}

int boom_pool_check (const boom_pool *p)
{
  size_t off = 0, prev = 0, used = 0, guard = p->size / HDR + 1u;
  bool prev_free = false;
  while (off < p->size && guard-- > 0u)
  {
    bhdr *h = at (p, off);
    bool is_free = (h->flags & USED) == 0u;
    if (h->magic != MAGIC || h->prev != prev)
      return 1;
    if (is_free && prev_free)
      return 2; /* two adjacent free blocks: merge missed */
    if (!is_free)
      used += h->size + HDR;
    prev = h->size;
    prev_free = is_free;
    off += HDR + h->size;
  }
  if (off != p->size)
    return 3;
  if (used != p->used)
    return 4;
  return 0;
}

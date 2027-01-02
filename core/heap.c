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
/*
 * GC heap dispatcher & shared freestanding utility helpers.
 *
 * Default backend: classic precise non-moving mark-sweep (core/heap_ms.c).
 * Experimental backend (-DAN_GC_OBG / make GC=obg): OBG-NG incremental
 * generational object caches + optional scratch region (core/heap_obg.c).
 */
#include "an_internal.h"

void an_memcpy (void *dst, const void *src, size_t n)
{
#if defined(__CPROVER__)
  /* CBMC models the builtin directly; the byte loop would need an unwind
   * bound as large as the biggest struct and hide everything behind it. */
  __builtin_memcpy (dst, src, n);
#else
  uint8_t *d = (uint8_t *)dst;
  const uint8_t *s = (const uint8_t *)src;
  size_t i;
  /*@ loop assigns i, d[0 .. n-1];
      loop variant n - i; */
  for (i = 0; i < n; i++)
    d[i] = s[i];
#endif
}

void an_memset (void *dst, uint8_t c, size_t n)
{
#if defined(__CPROVER__)
  __builtin_memset (dst, c, n);
#else
  uint8_t *d = (uint8_t *)dst;
  size_t i;
  /*@ loop assigns i, d[0 .. n-1];
      loop variant n - i; */
  for (i = 0; i < n; i++)
    d[i] = c;
#endif
}

void an_strlcpy (char *dst, const char *src, uint32_t cap)
{
  uint32_t i = 0;
  if (cap == 0u)
    return;
  /*@ loop variant cap - i; */
  while (i + 1u < cap && src[i] != '\0')
  {
    dst[i] = src[i];
    i++;
  }
  dst[i] = '\0';
}

/* "msg: num" into err, no libc. */
void an_set_err (char *err, uint32_t errlen, const char *msg, uint32_t num)
{
  char digits[11];
  uint32_t n = 0, i = 0, len;
  if (err == NULL || errlen == 0u)
    return;
  an_memset (digits, 0, sizeof (digits));
  an_strlcpy (err, msg, errlen);
  len = 0;
  /*@ loop variant errlen - len; */
  while (len < errlen && err[len] != '\0')
    len++;
  if (len + 3u >= errlen)
    return;
  err[len++] = ':';
  err[len++] = ' ';
  /*@ loop variant 10 - n; */
  do
  {
    digits[n++] = (char)('0' + (char)(num % 10u));
    num /= 10u;
  } while (num != 0u && n < 10u);
  /*@ loop variant n - i; */
  for (i = 0; i < n && len + 1u < errlen; i++)
    err[len++] = digits[n - 1u - i];
  err[len] = '\0';
}

bool an_is_heap_type (uint8_t t)
{
  return t < 32u && ((AN_HEAP_TYPE_MASK >> t) & 1u) != 0u;
}

static an_obj load_obj (const uint32_t *w)
{
  an_obj o;
  o.t = (uint8_t)(w[0] & 0xFFu);
  o.f = (uint8_t)((w[0] >> 8) & 0xFFu);
  o.x = (uint16_t)((w[0] >> 16) & 0xFFFFu);
  o.v = w[1];
  return o;
}

static void store_obj (uint32_t *w, an_obj o)
{
  w[0] = (uint32_t)o.t | ((uint32_t)o.f << 8) | ((uint32_t)o.x << 16);
  w[1] = o.v;
}

#if defined(AN_GC_OBG)
#include "heap_obg.c"
#else
#include "heap_ms.c"
#endif

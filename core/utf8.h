/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Copyright (C) 2027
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
 * Compact UTF-8 helpers (zero Unicode tables, strictly bounded loops).
 * Enabled when AN_FEAT_UTF8 == 1.
 */
#ifndef ANIMULA_UTF8_H
#define ANIMULA_UTF8_H

#include "an_internal.h"

static inline uint32_t an_utf8_encode (uint32_t cp, uint8_t buf[4])
{
  if (cp <= 0x7Fu)
  {
    buf[0] = (uint8_t)cp;
    return 1u;
  }
  if (cp <= 0x7FFu)
  {
    buf[0] = (uint8_t)(0xC0u | (cp >> 6));
    buf[1] = (uint8_t)(0x80u | (cp & 0x3Fu));
    return 2u;
  }
  if (cp <= 0xFFFFu)
  {
    buf[0] = (uint8_t)(0xE0u | (cp >> 12));
    buf[1] = (uint8_t)(0x80u | ((cp >> 6) & 0x3Fu));
    buf[2] = (uint8_t)(0x80u | (cp & 0x3Fu));
    return 3u;
  }
  buf[0] = (uint8_t)(0xF0u | (cp >> 18));
  buf[1] = (uint8_t)(0x80u | ((cp >> 12) & 0x3Fu));
  buf[2] = (uint8_t)(0x80u | ((cp >> 6) & 0x3Fu));
  buf[3] = (uint8_t)(0x80u | (cp & 0x3Fu));
  return 4u;
}

static inline uint32_t an_utf8_seq_len (uint8_t lead)
{
  if ((lead & 0x80u) == 0u)
    return 1u;
  if ((lead & 0xE0u) == 0xC0u)
    return 2u;
  if ((lead & 0xF0u) == 0xE0u)
    return 3u;
  if ((lead & 0xF8u) == 0xF0u)
    return 4u;
  return 1u; /* treat invalid lead byte as 1-byte unit */
}

static inline uint32_t an_utf8_decode_at (const an_vm *vm, an_obj s,
                                          uint32_t off, uint32_t blen,
                                          uint32_t *cp_out)
{
  uint8_t b0, b1, b2, b3;
  uint32_t n;
  if (off >= blen)
  {
    *cp_out = 0xFFFDu;
    return 0u;
  }
  b0 = an_seq_byte (vm, s, off);
  n = an_utf8_seq_len (b0);
  if (n == 1u || off + n > blen)
  {
    *cp_out = (uint32_t)b0;
    return 1u;
  }
  b1 = an_seq_byte (vm, s, off + 1u);
  if ((b1 & 0xC0u) != 0x80u)
  {
    *cp_out = (uint32_t)b0;
    return 1u;
  }
  if (n == 2u)
  {
    *cp_out = ((uint32_t)(b0 & 0x1Fu) << 6) | (uint32_t)(b1 & 0x3Fu);
    return 2u;
  }
  b2 = an_seq_byte (vm, s, off + 2u);
  if ((b2 & 0xC0u) != 0x80u)
  {
    *cp_out = (uint32_t)b0;
    return 1u;
  }
  if (n == 3u)
  {
    *cp_out = ((uint32_t)(b0 & 0x0Fu) << 12) | ((uint32_t)(b1 & 0x3Fu) << 6)
              | (uint32_t)(b2 & 0x3Fu);
    return 3u;
  }
  b3 = an_seq_byte (vm, s, off + 3u);
  if ((b3 & 0xC0u) != 0x80u)
  {
    *cp_out = (uint32_t)b0;
    return 1u;
  }
  *cp_out = ((uint32_t)(b0 & 0x07u) << 18) | ((uint32_t)(b1 & 0x3Fu) << 12)
            | ((uint32_t)(b2 & 0x3Fu) << 6) | (uint32_t)(b3 & 0x3Fu);
  return 4u;
}

static inline uint32_t an_utf8_char_count (const an_vm *vm, an_obj s)
{
  uint32_t blen = an_seq_len (vm, s);
  uint32_t off = 0u, count = 0u, cp = 0u;
  /*@ loop variant blen - off; */
  while (off < blen)
  {
    uint32_t step = an_utf8_decode_at (vm, s, off, blen, &cp);
    if (step == 0u)
      break;
    off += step;
    count++;
  }
  return count;
}

static inline bool an_utf8_char_to_byte (const an_vm *vm, an_obj s,
                                         uint32_t char_idx, uint32_t *off_out)
{
  uint32_t blen = an_seq_len (vm, s);
  uint32_t off = 0u, i = 0u, cp = 0u;
  if (char_idx == 0u)
  {
    *off_out = 0u;
    return true;
  }
  /*@ loop variant blen - off; */
  while (off < blen && i < char_idx)
  {
    uint32_t step = an_utf8_decode_at (vm, s, off, blen, &cp);
    if (step == 0u)
      break;
    off += step;
    i++;
  }
  if (i != char_idx)
    return false;
  *off_out = off;
  return true;
}

#endif /* ANIMULA_UTF8_H */

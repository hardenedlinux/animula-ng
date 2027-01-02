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
 * Canonical s-expressions (Rivest): "(" ... ")" and atoms "<len>:<bytes>".
 * Read-only: the input is never copied or modified; the result is a flat,
 * bounded node array that points into the input by offset.  No recursion,
 * every loop bounded by the input length or the node limit.
 *
 * Used for the lef metadata trailer; the readable-syntax reader for the
 * query device will share the node representation.
 */
#include "an_internal.h"

an_status an_csexp_parse_slice (const uint8_t *buf, uint32_t start,
                                uint32_t end, an_csexp *out)
{
  uint32_t pos = start, k;
  uint16_t stack[AN_CSEXP_DEPTH]; /* open lists */
  uint16_t last[AN_CSEXP_DEPTH];  /* last child of each open list */
  uint32_t depth = 0;
  bool done = false;

  out->n = 0;
  out->buflen = 0;
  if (buf == NULL || start >= end || end - start > AN_CSEXP_MAX_LEN)
    return AN_E_FORMAT;
  out->buflen = end;
  /*@ loop variant AN_CSEXP_DEPTH - k; */
  for (k = 0; k < AN_CSEXP_DEPTH; k++)
  {
    stack[k] = 0;
    last[k] = AN_CSEXP_NONE;
  }

  /*@ loop variant end - pos; */
  while (pos < end)
  {
    uint8_t c = buf[pos];
    uint16_t id;
    an_csnode *nd;

    if (done)
      return AN_E_FORMAT; /* trailing bytes after the root */
    if (c == ')')
    {
      if (depth == 0u)
        return AN_E_FORMAT;
      depth--;
      if (stack[depth] < out->n && stack[depth] < AN_CSEXP_NODES
          && out->node[stack[depth]].off <= pos)
        out->node[stack[depth]].len = (pos - out->node[stack[depth]].off) + 1u;
      pos++;
      if (depth == 0u)
        done = true;
      continue;
    }
    if (out->n >= AN_CSEXP_NODES)
      return AN_E_FORMAT;
    id = out->n++;
    nd = &out->node[id];
    nd->atom = 0;
    nd->off = 0;
    nd->len = 0;
    nd->first = AN_CSEXP_NONE;
    nd->next = AN_CSEXP_NONE;
    nd->count = 0;
    /* link into the parent */
    if (depth > 0u)
    {
      uint16_t pid = stack[depth - 1u];
      if (pid >= AN_CSEXP_NODES)
        return AN_E_FORMAT;
      {
        an_csnode *parent = &out->node[pid];
        if (parent->first == AN_CSEXP_NONE)
          parent->first = id;
        else
        {
          uint16_t prev = last[depth - 1u];
          if (prev >= AN_CSEXP_NODES)
            return AN_E_FORMAT;
          out->node[prev].next = id;
        }
        last[depth - 1u] = id;
        parent->count++;
      }
    }
    else if (id != 0u)
      return AN_E_FORMAT; /* exactly one root */

    if (c == '(')
    {
      if (depth >= AN_CSEXP_DEPTH)
        return AN_E_FORMAT;
      nd->atom = 0;
      nd->off = pos;
      nd->len = 0;
      stack[depth] = id;
      last[depth] = AN_CSEXP_NONE;
      depth++;
      pos++;
      continue;
    }
    if (c >= '0' && c <= '9')
    {
      uint32_t n = 0, digits = 0;
      /* no leading zeros except "0:" */
      if (c == '0' && pos + 1u < end && buf[pos + 1u] != ':')
        return AN_E_FORMAT;
      /*@ loop variant 6 - digits; */
      while (pos < end && buf[pos] >= '0' && buf[pos] <= '9' && digits < 6u)
      {
        n = n * 10u + (uint32_t)(buf[pos] - '0');
        pos++;
        digits++;
      }
      if (pos >= end || buf[pos] != ':' || n > AN_CSEXP_MAX_ATOM)
        return AN_E_FORMAT;
      pos++;
      if (n > end - pos)
        return AN_E_FORMAT;
      nd->atom = 1;
      nd->off = pos;
      nd->len = n;
      pos += n;
      if (depth == 0u)
        done = true;
      continue;
    }
    return AN_E_FORMAT; /* whitespace and display hints not allowed */
  }
  return (done && depth == 0u) ? AN_OK : AN_E_FORMAT;
}

an_status an_csexp_parse (const uint8_t *buf, uint32_t len, an_csexp *out)
{
  return an_csexp_parse_slice (buf, 0, len, out);
}

static bool is_ws (uint8_t c)
{
  return c == ' ' || c == '\t' || c == '\n' || c == '\r';
}

static bool is_atom_byte (uint8_t c)
{
  return c >= 0x21u && c <= 0x7Eu && c != '(' && c != ')' && c != '"'
         && c != ';' && c != '\\';
}

/* Readable s-expression subset for control/query requests:
 *   lists "(" ... ")", printable unquoted atoms (symbols/numbers), and
 *   double-quoted printable ASCII strings without escapes.  Shares the
 *   an_csexp flat node representation; read-only, bounded, non-recursive. */
an_status an_sexp_parse (const uint8_t *buf, uint32_t len, an_csexp *out)
{
  uint32_t pos = 0, k;
  uint16_t stack[AN_CSEXP_DEPTH];
  uint16_t last[AN_CSEXP_DEPTH];
  uint32_t depth = 0;
  bool done = false;

  out->n = 0;
  out->buflen = 0;
  if (buf == NULL || len == 0u || len > AN_CSEXP_MAX_LEN)
    return AN_E_FORMAT;
  out->buflen = len;
  /*@ loop variant AN_CSEXP_DEPTH - k; */
  for (k = 0; k < AN_CSEXP_DEPTH; k++)
  {
    stack[k] = 0;
    last[k] = AN_CSEXP_NONE;
  }

  /*@ loop variant len - pos; */
  while (pos < len)
  {
    uint8_t c = buf[pos];
    uint16_t id;
    an_csnode *nd;

    if (is_ws (c))
    {
      pos++;
      continue;
    }
    if (done)
      return AN_E_FORMAT;
    if (c == ')')
    {
      if (depth == 0u)
        return AN_E_FORMAT;
      depth--;
      if (stack[depth] < out->n && stack[depth] < AN_CSEXP_NODES
          && out->node[stack[depth]].off <= pos)
        out->node[stack[depth]].len = (pos - out->node[stack[depth]].off) + 1u;
      pos++;
      if (depth == 0u)
        done = true;
      continue;
    }
    if (out->n >= AN_CSEXP_NODES)
      return AN_E_FORMAT;
    id = out->n++;
    nd = &out->node[id];
    nd->atom = AN_CS_LIST;
    nd->off = 0;
    nd->len = 0;
    nd->first = AN_CSEXP_NONE;
    nd->next = AN_CSEXP_NONE;
    nd->count = 0;
    if (depth > 0u)
    {
      uint16_t pid = stack[depth - 1u];
      if (pid >= AN_CSEXP_NODES)
        return AN_E_FORMAT;
      {
        an_csnode *parent = &out->node[pid];
        if (parent->first == AN_CSEXP_NONE)
          parent->first = id;
        else
        {
          uint16_t prev = last[depth - 1u];
          if (prev >= AN_CSEXP_NODES)
            return AN_E_FORMAT;
          out->node[prev].next = id;
        }
        last[depth - 1u] = id;
        parent->count++;
      }
    }
    else if (id != 0u)
      return AN_E_FORMAT;

    if (c == '(')
    {
      if (depth >= AN_CSEXP_DEPTH)
        return AN_E_FORMAT;
      nd->atom = AN_CS_LIST;
      nd->off = pos;
      nd->len = 0;
      stack[depth] = id;
      last[depth] = AN_CSEXP_NONE;
      depth++;
      pos++;
      continue;
    }
    if (c == '"')
    {
      uint32_t start = pos + 1u;
      pos = start;
      /*@ loop variant len - pos; */
      while (pos < len && buf[pos] != '"')
      {
        uint8_t ch = buf[pos];
        if (ch < 0x20u || ch > 0x7Eu || ch == '\\')
          return AN_E_FORMAT;
        if (pos - start >= AN_CSEXP_MAX_ATOM)
          return AN_E_FORMAT;
        pos++;
      }
      if (pos >= len)
        return AN_E_FORMAT;
      nd->atom = AN_CS_STRING;
      nd->off = start;
      nd->len = pos - start;
      pos++; /* closing '"' */
      if (depth == 0u)
        done = true;
      continue;
    }
    if (is_atom_byte (c))
    {
      uint32_t start = pos;
      /*@ loop variant len - pos; */
      while (pos < len && is_atom_byte (buf[pos]))
      {
        if (pos - start >= AN_CSEXP_MAX_ATOM)
          return AN_E_FORMAT;
        pos++;
      }
      nd->atom = AN_CS_ATOM;
      nd->off = start;
      nd->len = pos - start;
      if (depth == 0u)
        done = true;
      continue;
    }
    return AN_E_FORMAT;
  }
  return (done && depth == 0u) ? AN_OK : AN_E_FORMAT;
}

bool an_csexp_atom_is (const an_csexp *s, const uint8_t *buf, uint16_t id,
                       const char *lit)
{
  uint32_t i = 0, off, nlen, blen;
  const an_csnode *nd;
  if (id >= s->n || id >= AN_CSEXP_NODES)
    return false;
  nd = &s->node[id];
  off = nd->off;
  nlen = nd->len;
  blen = s->buflen;
  if (nd->atom != AN_CS_ATOM || off > blen || nlen > blen - off)
    return false;
  /*@ loop variant nlen - i; */
  for (i = 0; i < nlen; i++)
  {
    uint32_t idx = off + i;
    if (idx >= blen || lit[i] == '\0' || (uint8_t)lit[i] != buf[idx])
      return false;
  }
  return lit[i] == '\0';
}

/* Decimal atom without sign or leading zeros, value <= max. */
bool an_csexp_atom_u32 (const an_csexp *s, const uint8_t *buf, uint16_t id,
                        uint32_t max, uint32_t *out)
{
  const an_csnode *nd;
  uint64_t v = 0;
  uint32_t i, off, nlen, blen;
  if (id >= s->n || id >= AN_CSEXP_NODES)
    return false;
  nd = &s->node[id];
  off = nd->off;
  nlen = nd->len;
  blen = s->buflen;
  if (nd->atom != AN_CS_ATOM || nlen == 0u || nlen > 10u || off >= blen
      || nlen > blen - off)
    return false;
  if (nlen > 1u && buf[off] == '0')
    return false;
  /*@ loop variant nlen - i; */
  for (i = 0; i < nlen; i++)
  {
    uint32_t idx = off + i;
    uint8_t c;
    if (idx >= blen)
      return false;
    c = buf[idx];
    if (c < '0' || c > '9')
      return false;
    v = v * 10u + (uint64_t)(c - '0');
  }
  if (v > max)
    return false;
  *out = (uint32_t)v;
  return true;
}

/* Signed decimal atom without '+' or leading zeros, value in [min, max]. */
bool an_csexp_atom_i32 (const an_csexp *s, const uint8_t *buf, uint16_t id,
                        int32_t min, int32_t max, int32_t *out)
{
  const an_csnode *nd;
  uint64_t mag = 0;
  uint32_t i, off, nlen, blen, start = 0, digits, first_idx;
  bool neg = false;
  int64_t val;

  if (id >= s->n || id >= AN_CSEXP_NODES)
    return false;
  nd = &s->node[id];
  off = nd->off;
  nlen = nd->len;
  blen = s->buflen;
  if (nd->atom != AN_CS_ATOM || nlen == 0u || nlen > 11u || off >= blen
      || nlen > blen - off)
    return false;
  if (buf[off] == '-')
  {
    neg = true;
    start = 1u;
  }
  digits = nlen - start;
  if (digits == 0u || digits > 10u)
    return false;
  first_idx = off + start;
  if (first_idx >= blen)
    return false;
  if (digits > 1u && buf[first_idx] == '0')
    return false;
  if (neg && digits == 1u && buf[first_idx] == '0')
    return false;
  /*@ loop variant nlen - i; */
  for (i = start; i < nlen; i++)
  {
    uint32_t idx = off + i;
    uint8_t c;
    if (idx >= blen)
      return false;
    c = buf[idx];
    if (c < '0' || c > '9')
      return false;
    mag = mag * 10u + (uint64_t)(c - '0');
  }
  if (neg)
  {
    if (mag > 2147483648ULL)
      return false;
    val = -(int64_t)mag;
  }
  else
  {
    if (mag > 2147483647ULL)
      return false;
    val = (int64_t)mag;
  }
  if (val < (int64_t)min || val > (int64_t)max)
    return false;
  *out = (int32_t)val;
  return true;
}

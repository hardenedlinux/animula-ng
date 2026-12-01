/* SPDX-License-Identifier: GPL-2.0-or-later */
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

an_status an_csexp_parse (const uint8_t *buf, uint32_t len, an_csexp *out)
{
  uint32_t pos = 0;
  uint16_t stack[AN_CSEXP_DEPTH]; /* open lists */
  uint16_t last[AN_CSEXP_DEPTH];  /* last child of each open list */
  uint32_t depth = 0;
  bool done = false;

  out->n = 0;
  if (buf == NULL || len == 0u || len > AN_CSEXP_MAX_LEN)
    return AN_E_FORMAT;

  /*@ loop variant len - pos; */
  while (pos < len)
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
      pos++;
      if (depth == 0u)
        done = true;
      continue;
    }
    if (out->n >= AN_CSEXP_NODES)
      return AN_E_FORMAT;
    id = out->n++;
    nd = &out->node[id];
    nd->first = AN_CSEXP_NONE;
    nd->next = AN_CSEXP_NONE;
    nd->count = 0;
    /* link into the parent */
    if (depth > 0u)
    {
      an_csnode *parent = &out->node[stack[depth - 1u]];
      if (parent->first == AN_CSEXP_NONE)
        parent->first = id;
      else
        out->node[last[depth - 1u]].next = id;
      last[depth - 1u] = id;
      parent->count++;
    }
    else if (id != 0u)
      return AN_E_FORMAT; /* exactly one root */

    if (c == '(')
    {
      if (depth >= AN_CSEXP_DEPTH)
        return AN_E_FORMAT;
      nd->atom = false;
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
      if (c == '0' && pos + 1u < len && buf[pos + 1u] != ':')
        return AN_E_FORMAT;
      /*@ loop variant 6 - digits; */
      while (pos < len && buf[pos] >= '0' && buf[pos] <= '9' && digits < 6u)
      {
        n = n * 10u + (uint32_t)(buf[pos] - '0');
        pos++;
        digits++;
      }
      if (pos >= len || buf[pos] != ':' || n > AN_CSEXP_MAX_ATOM)
        return AN_E_FORMAT;
      pos++;
      if (n > len - pos)
        return AN_E_FORMAT;
      nd->atom = true;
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

bool an_csexp_atom_is (const an_csexp *s, const uint8_t *buf, uint16_t id,
                       const char *lit)
{
  uint32_t i = 0;
  const an_csnode *nd;
  if (id >= s->n)
    return false;
  nd = &s->node[id];
  if (!nd->atom)
    return false;
  /*@ loop variant nd->len - i; */
  for (i = 0; i < nd->len; i++)
    if (lit[i] == '\0' || (uint8_t)lit[i] != buf[nd->off + i])
      return false;
  return lit[i] == '\0';
}

/* Decimal atom without sign or leading zeros, value <= max. */
bool an_csexp_atom_u32 (const an_csexp *s, const uint8_t *buf, uint16_t id,
                        uint32_t max, uint32_t *out)
{
  const an_csnode *nd;
  uint64_t v = 0;
  uint32_t i;
  if (id >= s->n)
    return false;
  nd = &s->node[id];
  if (!nd->atom || nd->len == 0u || nd->len > 10u)
    return false;
  if (nd->len > 1u && buf[nd->off] == '0')
    return false;
  /*@ loop variant nd->len - i; */
  for (i = 0; i < nd->len; i++)
  {
    uint8_t c = buf[nd->off + i];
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
  uint32_t i, start = 0, digits;
  bool neg = false;
  int64_t val;

  if (id >= s->n)
    return false;
  nd = &s->node[id];
  if (!nd->atom || nd->len == 0u || nd->len > 11u)
    return false;
  if (buf[nd->off] == '-')
  {
    neg = true;
    start = 1u;
  }
  digits = nd->len - start;
  if (digits == 0u || digits > 10u)
    return false;
  if (digits > 1u && buf[nd->off + start] == '0')
    return false;
  if (neg && digits == 1u && buf[nd->off + start] == '0')
    return false;
  /*@ loop variant nd->len - i; */
  for (i = start; i < nd->len; i++)
  {
    uint8_t c = buf[nd->off + i];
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

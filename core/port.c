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
 * Unified R7RS port implementation (AN_T_PORT, AN_T_EOF).
 * Enabled when AN_FEAT_PORTS == 1.
 *
 * Each AN_T_PORT points to a 5-slot AN_HK_VECTOR (10 words):
 *   slot 0 (word 0): backing buffer (AN_T_MSTRING / AN_T_MBV / '())
 *   slot 1 (word 2): pos (byte offset) or OS file descriptor (AN_PK_FILE)
 *   slot 2 (word 4): valid byte length (for output buffers)
 *   slot 3 (word 6): single-byte pushback slot (-1 = empty, 0..255 = byte)
 *   slot 4 (word 8): mutable flags (shared open/closed state across aliases)
 */
#include "an_internal.h"
#if AN_FEAT_PORTS
#include "utf8.h"

#define PORT_SLOT_BUF 0u
#define PORT_SLOT_POS 2u
#define PORT_SLOT_LEN 4u
#define PORT_SLOT_PEEK 6u
#define PORT_SLOT_FLAGS 8u

static an_status port_alloc (an_vm *vm, uint8_t flags, uint16_t kind,
                             an_obj buf, int32_t pos, int32_t len, an_obj *out)
{
  uint32_t ref;
  if (!an_push_root (vm, buf))
    return AN_E_INTERNAL;
  ref = an_alloc (vm, AN_HK_VECTOR, 10u);
  an_pop_roots (vm, 1u);
  if (ref == 0u)
    return AN_E_HEAP;
  an_heap_set (vm, ref, PORT_SLOT_BUF, buf);
  an_heap_set (vm, ref, PORT_SLOT_POS, an_int (pos));
  an_heap_set (vm, ref, PORT_SLOT_LEN, an_int (len));
  an_heap_set (vm, ref, PORT_SLOT_PEEK, an_int (-1));
  an_heap_set (vm, ref, PORT_SLOT_FLAGS, an_int ((int32_t)flags));
  *out = an_mk (AN_T_PORT, kind, ref);
  out->f = flags;
  return AN_OK;
}

bool an_port_is_open (const an_vm *vm, an_obj port)
{
  if (port.t != AN_T_PORT)
    return false;
  return ((uint32_t)an_int_val (an_heap_get (vm, port.v, PORT_SLOT_FLAGS))
          & AN_PORT_OPEN)
         != 0u;
}

an_status an_port_init_defaults (an_vm *vm)
{
  an_status st;
  st = port_alloc (vm, (uint8_t)(AN_PORT_IN | AN_PORT_OPEN), AN_PK_CONSOLE,
                   an_null (), 0, 0, &vm->cur_in);
  if (st != AN_OK)
    return st;
  st = port_alloc (vm, (uint8_t)(AN_PORT_OUT | AN_PORT_OPEN), AN_PK_CONSOLE,
                   an_null (), 1, 0, &vm->cur_out);
  if (st != AN_OK)
    return st;
  return port_alloc (vm, (uint8_t)(AN_PORT_OUT | AN_PORT_OPEN), AN_PK_CONSOLE,
                     an_null (), 2, 0, &vm->cur_err);
}

an_status an_port_open_string_in (an_vm *vm, an_obj str, an_obj *out)
{
  if (str.t != AN_T_STRING && str.t != AN_T_MSTRING)
    return AN_E_TYPE;
  return port_alloc (vm, (uint8_t)(AN_PORT_IN | AN_PORT_OPEN), AN_PK_STRING,
                     str, 0, (int32_t)an_seq_len (vm, str), out);
}

an_status an_port_open_string_out (an_vm *vm, an_obj *out)
{
  an_obj buf;
  an_status st = an_new_bytes (vm, AN_T_MSTRING, 64u, &buf);
  if (st != AN_OK)
    return st;
  return port_alloc (vm, (uint8_t)(AN_PORT_OUT | AN_PORT_OPEN), AN_PK_STRING,
                     buf, 0, 0, out);
}

an_status an_port_get_output_string (an_vm *vm, an_obj port, an_obj *out)
{
  an_obj buf, res;
  uint32_t len, i;
  an_status st;
  if (port.t != AN_T_PORT || (port.f & AN_PORT_OUT) == 0u
      || port.x != AN_PK_STRING)
    return AN_E_TYPE;
  buf = an_heap_get (vm, port.v, PORT_SLOT_BUF);
  len = (uint32_t)an_int_val (an_heap_get (vm, port.v, PORT_SLOT_LEN));
  if (!an_push_root (vm, buf))
    return AN_E_INTERNAL;
  st = an_new_bytes (vm, AN_T_MSTRING, len, &res);
  an_pop_roots (vm, 1u);
  if (st != AN_OK)
    return st;
  for (i = 0u; i < len; i++)
    an_heap_set_byte (vm, res.v, i, an_heap_byte (vm, buf.v, i));
  *out = res;
  return AN_OK;
}

an_status an_port_open_bv_in (an_vm *vm, an_obj bv, an_obj *out)
{
  if (bv.t != AN_T_BV && bv.t != AN_T_MBV)
    return AN_E_TYPE;
  return port_alloc (vm, (uint8_t)(AN_PORT_IN | AN_PORT_OPEN | AN_PORT_BINARY),
                     AN_PK_BV, bv, 0, (int32_t)an_seq_len (vm, bv), out);
}

an_status an_port_open_bv_out (an_vm *vm, an_obj *out)
{
  an_obj buf;
  an_status st = an_new_bytes (vm, AN_T_MBV, 64u, &buf);
  if (st != AN_OK)
    return st;
  return port_alloc (vm, (uint8_t)(AN_PORT_OUT | AN_PORT_OPEN | AN_PORT_BINARY),
                     AN_PK_BV, buf, 0, 0, out);
}

an_status an_port_get_output_bv (an_vm *vm, an_obj port, an_obj *out)
{
  an_obj buf, res;
  uint32_t len, i;
  an_status st;
  if (port.t != AN_T_PORT || (port.f & AN_PORT_OUT) == 0u || port.x != AN_PK_BV)
    return AN_E_TYPE;
  buf = an_heap_get (vm, port.v, PORT_SLOT_BUF);
  len = (uint32_t)an_int_val (an_heap_get (vm, port.v, PORT_SLOT_LEN));
  if (!an_push_root (vm, buf))
    return AN_E_INTERNAL;
  st = an_new_bytes (vm, AN_T_MBV, len, &res);
  an_pop_roots (vm, 1u);
  if (st != AN_OK)
    return st;
  for (i = 0u; i < len; i++)
    an_heap_set_byte (vm, res.v, i, an_heap_byte (vm, buf.v, i));
  *out = res;
  return AN_OK;
}

an_status an_port_open_file (an_vm *vm, const char *path, uint32_t mode,
                             bool binary, an_obj *out)
{
  int32_t fd = os_file_open (path, mode);
  uint8_t flags = AN_PORT_OPEN;
  if (fd == AN_VOS_ENOTSUP)
    return AN_E_UNSUPPORTED;
  if (fd < 0)
    return AN_E_RANGE;
  flags |= (mode == 0u) ? AN_PORT_IN : AN_PORT_OUT;
  if (binary)
    flags |= AN_PORT_BINARY;
  return port_alloc (vm, flags, AN_PK_FILE, an_null (), fd, 0, out);
}

an_status an_port_close (an_vm *vm, an_obj port)
{
  uint32_t flags;
  if (port.t != AN_T_PORT)
    return AN_E_TYPE;
  flags = (uint32_t)an_int_val (an_heap_get (vm, port.v, PORT_SLOT_FLAGS));
  if ((flags & AN_PORT_OPEN) != 0u)
  {
    if (port.x == AN_PK_FILE)
    {
      int32_t fd = an_int_val (an_heap_get (vm, port.v, PORT_SLOT_POS));
      (void)os_file_close (fd);
    }
    flags &= ~(uint32_t)AN_PORT_OPEN;
    an_heap_set (vm, port.v, PORT_SLOT_FLAGS, an_int ((int32_t)flags));
  }
  return AN_OK;
}

static an_status port_raw_read_byte (an_vm *vm, an_obj port, uint8_t *b_out,
                                     bool *eof_out)
{
  int32_t peek;
  *eof_out = false;
  if (port.t != AN_T_PORT || (port.f & AN_PORT_IN) == 0u)
    return AN_E_TYPE;
  if (!an_port_is_open (vm, port))
    return AN_E_RANGE;
  peek = an_int_val (an_heap_get (vm, port.v, PORT_SLOT_PEEK));
  if (peek >= 0)
  {
    an_heap_set (vm, port.v, PORT_SLOT_PEEK, an_int (-1));
    *b_out = (uint8_t)peek;
    return AN_OK;
  }
  if (port.x == AN_PK_STRING || port.x == AN_PK_BV)
  {
    an_obj buf = an_heap_get (vm, port.v, PORT_SLOT_BUF);
    uint32_t pos
      = (uint32_t)an_int_val (an_heap_get (vm, port.v, PORT_SLOT_POS));
    uint32_t len
      = (uint32_t)an_int_val (an_heap_get (vm, port.v, PORT_SLOT_LEN));
    if (pos >= len)
    {
      *eof_out = true;
      return AN_OK;
    }
    *b_out = an_seq_byte (vm, buf, pos);
    an_heap_set (vm, port.v, PORT_SLOT_POS, an_int ((int32_t)(pos + 1u)));
    return AN_OK;
  }
  if (port.x == AN_PK_CONSOLE)
  {
    int32_t n = os_read (b_out, 1u, UINT32_MAX);
    if (n == AN_VOS_ENOTSUP)
      return AN_E_UNSUPPORTED;
    if (n < 0)
      return AN_E_INTERNAL;
    if (n == 0)
      *eof_out = true;
    return AN_OK;
  }
  if (port.x == AN_PK_FILE)
  {
    int32_t fd = an_int_val (an_heap_get (vm, port.v, PORT_SLOT_POS));
    int32_t n = os_file_read (fd, b_out, 1u);
    if (n == AN_VOS_ENOTSUP)
      return AN_E_UNSUPPORTED;
    if (n < 0)
      return AN_E_INTERNAL;
    if (n == 0)
      *eof_out = true;
    return AN_OK;
  }
  return AN_E_INTERNAL;
}

static an_status port_grow_buf (an_vm *vm, an_obj port, uint32_t need)
{
  an_obj old_buf = an_heap_get (vm, port.v, PORT_SLOT_BUF);
  uint32_t cap = an_seq_len (vm, old_buf);
  uint32_t len = (uint32_t)an_int_val (an_heap_get (vm, port.v, PORT_SLOT_LEN));
  uint32_t ncap, i;
  uint8_t tag = (port.x == AN_PK_STRING) ? AN_T_MSTRING : AN_T_MBV;
  an_obj nbuf;
  an_status st;
  if (need <= cap)
    return AN_OK;
  ncap = (cap == 0u) ? 64u : cap;
  while (ncap < need && ncap < 0x8000u)
    ncap *= 2u;
  if (ncap < need)
    ncap = need;
  if (ncap > 0xFFFFu)
    return AN_E_RANGE;
  if (!an_push_root (vm, port) || !an_push_root (vm, old_buf))
    return AN_E_INTERNAL;
  st = an_new_bytes (vm, tag, ncap, &nbuf);
  an_pop_roots (vm, 2u);
  if (st != AN_OK)
    return st;
  for (i = 0u; i < len; i++)
    an_heap_set_byte (vm, nbuf.v, i, an_heap_byte (vm, old_buf.v, i));
  an_heap_set (vm, port.v, PORT_SLOT_BUF, nbuf);
  return AN_OK;
}

an_status an_port_write_bytes (an_vm *vm, an_obj port, const uint8_t *data,
                               uint32_t len)
{
  an_status st;
  if (port.t != AN_T_PORT || (port.f & AN_PORT_OUT) == 0u)
    return AN_E_TYPE;
  if (!an_port_is_open (vm, port))
    return AN_E_RANGE;
  if (len == 0u)
    return AN_OK;
  if (port.x == AN_PK_STRING || port.x == AN_PK_BV)
  {
    uint32_t cur
      = (uint32_t)an_int_val (an_heap_get (vm, port.v, PORT_SLOT_LEN));
    an_obj buf;
    uint32_t i;
    if (cur > 0xFFFFu - len)
      return AN_E_RANGE;
    st = port_grow_buf (vm, port, cur + len);
    if (st != AN_OK)
      return st;
    buf = an_heap_get (vm, port.v, PORT_SLOT_BUF);
    for (i = 0u; i < len; i++)
      an_heap_set_byte (vm, buf.v, cur + i, data[i]);
    an_heap_set (vm, port.v, PORT_SLOT_LEN, an_int ((int32_t)(cur + len)));
    return AN_OK;
  }
  if (port.x == AN_PK_CONSOLE)
  {
    os_write ((const char *)data, len);
    return AN_OK;
  }
  if (port.x == AN_PK_FILE)
  {
    int32_t fd = an_int_val (an_heap_get (vm, port.v, PORT_SLOT_POS));
    int32_t n = os_file_write (fd, data, len);
    if (n == AN_VOS_ENOTSUP)
      return AN_E_UNSUPPORTED;
    if (n < 0)
      return AN_E_INTERNAL;
    return AN_OK;
  }
  return AN_E_INTERNAL;
}

an_status an_port_read_u8 (an_vm *vm, an_obj port, an_obj *out)
{
  uint8_t b = 0u;
  bool eof = false;
  an_status st = port_raw_read_byte (vm, port, &b, &eof);
  if (st != AN_OK)
    return st;
  *out = eof ? an_eof () : an_int ((int32_t)b);
  return AN_OK;
}

an_status an_port_peek_u8 (an_vm *vm, an_obj port, an_obj *out)
{
  uint8_t b = 0u;
  bool eof = false;
  an_status st = port_raw_read_byte (vm, port, &b, &eof);
  if (st != AN_OK)
    return st;
  if (eof)
  {
    *out = an_eof ();
    return AN_OK;
  }
  an_heap_set (vm, port.v, PORT_SLOT_PEEK, an_int ((int32_t)b));
  *out = an_int ((int32_t)b);
  return AN_OK;
}

an_status an_port_write_u8 (an_vm *vm, an_obj port, uint8_t b)
{
  return an_port_write_bytes (vm, port, &b, 1u);
}

an_status an_port_read_char (an_vm *vm, an_obj port, an_obj *out)
{
  uint8_t b0 = 0u, bx = 0u;
  bool eof = false;
  uint32_t cp, n, i;
  an_status st = port_raw_read_byte (vm, port, &b0, &eof);
  if (st != AN_OK)
    return st;
  if (eof)
  {
    *out = an_eof ();
    return AN_OK;
  }
#if AN_FEAT_UTF8
  n = an_utf8_seq_len (b0);
  if (n == 1u)
  {
    *out = an_mk (AN_T_CHAR, 0u, (uint32_t)b0);
    return AN_OK;
  }
  cp = (n == 2u)   ? (uint32_t)(b0 & 0x1Fu)
       : (n == 3u) ? (uint32_t)(b0 & 0x0Fu)
                   : (uint32_t)(b0 & 0x07u);
  for (i = 1u; i < n; i++)
  {
    st = port_raw_read_byte (vm, port, &bx, &eof);
    if (st != AN_OK || eof || (bx & 0xC0u) != 0x80u)
    {
      cp = (uint32_t)b0;
      break;
    }
    cp = (cp << 6) | (uint32_t)(bx & 0x3Fu);
  }
  *out = an_mk (AN_T_CHAR, 0u, cp);
#else
  (void)bx;
  (void)cp;
  (void)n;
  (void)i;
  *out = an_mk (AN_T_CHAR, 0u, (uint32_t)b0);
#endif
  return AN_OK;
}

an_status an_port_peek_char (an_vm *vm, an_obj port, an_obj *out)
{
  if (port.t != AN_T_PORT || (port.f & AN_PORT_IN) == 0u)
    return AN_E_TYPE;
  if (port.x == AN_PK_STRING)
  {
    int32_t pos = an_int_val (an_heap_get (vm, port.v, PORT_SLOT_POS));
    int32_t peek = an_int_val (an_heap_get (vm, port.v, PORT_SLOT_PEEK));
    an_status st = an_port_read_char (vm, port, out);
    an_heap_set (vm, port.v, PORT_SLOT_POS, an_int (pos));
    an_heap_set (vm, port.v, PORT_SLOT_PEEK, an_int (peek));
    return st;
  }
  /* Console/file fallback: single-byte peek */
  {
    uint8_t b = 0u;
    bool eof = false;
    an_status st = port_raw_read_byte (vm, port, &b, &eof);
    if (st != AN_OK)
      return st;
    if (eof)
    {
      *out = an_eof ();
      return AN_OK;
    }
    an_heap_set (vm, port.v, PORT_SLOT_PEEK, an_int ((int32_t)b));
    *out = an_mk (AN_T_CHAR, 0u, (uint32_t)b);
    return AN_OK;
  }
}

an_status an_port_write_char (an_vm *vm, an_obj port, uint32_t cp)
{
#if AN_FEAT_UTF8
  uint8_t u8[4];
  uint32_t n;
  if (cp > 0x10FFFFu)
    return AN_E_RANGE;
  n = an_utf8_encode (cp, u8);
  return an_port_write_bytes (vm, port, u8, n);
#else
  uint8_t b = (uint8_t)cp;
  return an_port_write_bytes (vm, port, &b, 1u);
#endif
}

#endif /* AN_FEAT_PORTS */

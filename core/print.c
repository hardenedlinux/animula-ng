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
 * display.  Iterative (explicit work stack), output through os_write.
 * Output format follows the Animula reference VM so that existing tests
 * keep their expected output: #true/#false, reals as %f (or %e when
 * |x| < 0.001), rationals as n/d.  Lists print in standard Scheme form.
 * Not compiled into kernel builds.
 */
#include "an_internal.h"

#if !defined(AN_KERNEL)

#include "prim_table.h"

static void put (const char *s)
{
  size_t n = 0;
  /*@ loop variant 256 - n; */
  while (n < 256u && s[n] != '\0')
    n++;
  os_write (s, n);
}

static void put_ch (char c)
{
  os_write (&c, 1);
}

static void put_u64 (uint64_t v)
{
  char buf[21];
  uint32_t n = 0;
  /*@ loop variant 20 - n; */
  do
  {
    buf[20u - n] = (char)('0' + (char)(v % 10u));
    v /= 10u;
    n++;
  } while (v != 0u && n < 20u);
  os_write (&buf[21u - n], n);
}

static void put_i64 (int64_t v)
{
  if (v < 0)
  {
    put_ch ('-');
    put_u64 ((uint64_t)(-(v + 1)) + 1u); /* no overflow for INT64_MIN */
  }
  else
    put_u64 ((uint64_t)v);
}

#if !defined(AN_NO_FLOAT)
/* Exact decimal printing of an integral double >= 0 (up to 2^160). */
static void put_integral (double ip)
{
  uint32_t limb[5] = {0, 0, 0, 0, 0};
  char digits[52];
  uint32_t nd = 0, i;
  /* split into 32-bit limbs, most significant first */
  /*@ loop variant 5 - i; */
  for (i = 0; i < 5u; i++)
  {
    double scale = 1.0;
    uint32_t k;
    /*@ loop variant 4 - i - k; */
    for (k = i + 1u; k < 5u; k++)
      scale *= 4294967296.0;
    if (ip >= scale)
    {
      double q = ip / scale;
      uint32_t qq = (q >= 4294967295.0) ? 4294967295u : (uint32_t)q;
      /* correct for rounding of the division */
      if ((double)qq * scale > ip)
        qq--;
      limb[i] = qq;
      ip -= (double)qq * scale;
    }
  }
  /* repeated division by 10 */
  /*@ loop variant 51 - nd; */
  do
  {
    uint64_t rem = 0;
    bool nz = false;
    /*@ loop variant 5 - i; */
    for (i = 0; i < 5u; i++)
    {
      uint64_t cur = (rem << 32) | limb[i];
      limb[i] = (uint32_t)(cur / 10u);
      rem = cur % 10u;
      if (limb[i] != 0u)
        nz = true;
    }
    digits[nd++] = (char)('0' + (char)rem);
    if (!nz)
      break;
  } while (nd < 51u);
  /*@ loop variant nd - i; */
  for (i = 0; i < nd; i++)
    put_ch (digits[nd - 1u - i]);
}

static double dfloor_pos (double x)
{
  if (x >= 4503599627370496.0)
    return x;
  return (double)(uint64_t)x;
}

/* %f with 6 decimals */
static void put_fixed (double d)
{
  double ip, frac;
  uint64_t f6;
  if (d < 0.0 || (d == 0.0 && 1.0 / d < 0.0))
  {
    put_ch ('-');
    d = -d;
  }
  ip = dfloor_pos (d);
  frac = d - ip;
  {
    /* round half to even on the (exact for float inputs) scaled fraction */
    double t = frac * 1000000.0;
    double fl = dfloor_pos (t);
    f6 = (uint64_t)fl;
    if (t - fl > 0.5 || (t - fl == 0.5 && (f6 & 1u) != 0u))
      f6++;
  }
  if (f6 >= 1000000u)
  {
    ip += 1.0;
    f6 -= 1000000u;
  }
  put_integral (ip);
  put_ch ('.');
  {
    char b[6];
    int i;
    /*@ loop variant i; */
    for (i = 5; i >= 0; i--)
    {
      b[i] = (char)('0' + (char)(f6 % 10u));
      f6 /= 10u;
    }
    os_write (b, 6);
  }
}

/* %e with 6 decimals */
static void put_exp (double d)
{
  int32_t e = 0;
  uint32_t guard = 400;
  uint64_t m;
  if (d < 0.0 || (d == 0.0 && 1.0 / d < 0.0))
  {
    put_ch ('-');
    d = -d;
  }
  if (d != 0.0)
  {
    /*@ loop variant guard; */
    while (d >= 10.0 && guard > 0u)
    {
      d /= 10.0;
      e++;
      guard--;
    }
    /*@ loop variant guard; */
    while (d < 1.0 && guard > 0u)
    {
      d *= 10.0;
      e--;
      guard--;
    }
  }
  m = (uint64_t)(d * 1000000.0 + 0.5);
  if (m >= 10000000u)
  {
    m /= 10u;
    e++;
  }
  put_u64 (m / 1000000u);
  put_ch ('.');
  {
    char b[6];
    int i;
    uint64_t f6 = m % 1000000u;
    /*@ loop variant i; */
    for (i = 5; i >= 0; i--)
    {
      b[i] = (char)('0' + (char)(f6 % 10u));
      f6 /= 10u;
    }
    os_write (b, 6);
  }
  put_ch ('e');
  put_ch (e < 0 ? '-' : '+');
  if (e < 0)
    e = -e;
  if (e < 10)
    put_ch ('0');
  put_u64 ((uint64_t)e);
}

static void put_real (double d)
{
  if (d != d)
  {
    put ("nan");
    return;
  }
  if (d - d != 0.0)
  {
    put (d < 0.0 ? "-inf" : "inf");
    return;
  }
  if (d > -0.001 && d < 0.001)
    put_exp (d);
  else
    put_fixed (d);
}

/* %.1f */
static void put_fixed1 (double d)
{
  double ip;
  uint64_t f1;
  if (d < 0.0)
  {
    put_ch ('-');
    d = -d;
  }
  ip = dfloor_pos (d);
  f1 = (uint64_t)((d - ip) * 10.0 + 0.5);
  if (f1 >= 10u)
  {
    ip += 1.0;
    f1 -= 10u;
  }
  put_integral (ip);
  put_ch ('.');
  put_ch ((char)('0' + (char)f1));
}
#endif /* !AN_NO_FLOAT */

static void put_seq (const an_vm *vm, an_obj o)
{
  uint32_t i, n = an_seq_len (vm, o);
  char buf[32];
  uint32_t k = 0;
  /*@ loop variant n - i; */
  for (i = 0; i < n; i++)
  {
    buf[k++] = (char)an_seq_byte (vm, o, i);
    if (k == sizeof (buf))
    {
      os_write (buf, k);
      k = 0;
    }
  }
  if (k > 0u)
    os_write (buf, k);
}

#if AN_FEAT_BIGNUM
static AN_NOINLINE void put_bignum (const an_vm *vm, an_obj o)
{
  uint32_t tmp[AN_BIGNUM_MAX_LIMBS];
  uint32_t chunks[70]; /* 2048 bits < 617 decimal digits < 69 * 9 digits */
  uint32_t n = an_heap_word (vm, o.v, 0u);
  uint32_t nc = 0u;
  uint32_t i;

  if (n == 0u || n > AN_BIGNUM_MAX_LIMBS)
  {
    put_ch ('0');
    return;
  }
  for (i = 0u; i < n; i++)
    tmp[i] = an_heap_word (vm, o.v, 1u + i);
  if (o.f != 0u)
    put_ch ('-');
  while (n > 0u && nc < 70u)
  {
    uint64_t rem = 0u;
    for (i = n; i > 0u; i--)
    {
      uint64_t cur = (rem << 32) | (uint64_t)tmp[i - 1u];
      tmp[i - 1u] = (uint32_t)(cur / 1000000000u);
      rem = cur % 1000000000u;
    }
    chunks[nc++] = (uint32_t)rem;
    while (n > 0u && tmp[n - 1u] == 0u)
      n--;
  }
  if (nc == 0u)
  {
    put_ch ('0');
    return;
  }
  put_u64 (chunks[nc - 1u]);
  for (i = nc - 1u; i > 0u; i--)
  {
    uint32_t v = chunks[i - 1u];
    char b[9];
    int k;
    for (k = 8; k >= 0; k--)
    {
      b[k] = (char)('0' + (char)(v % 10u));
      v /= 10u;
    }
    os_write (b, 9);
  }
}
#endif /* AN_FEAT_BIGNUM */

static void put_atom (const an_vm *vm, an_obj o)
{
  switch (o.t)
  {
  case AN_T_INT:
    put_i64 (an_int_val (o));
    break;
#if AN_FEAT_BIGNUM
  case AN_T_BIGNUM:
    put_bignum (vm, o);
    break;
#endif
  case AN_T_STRING:
  case AN_T_MSTRING:
  case AN_T_SYMBOL:
  case AN_T_DSYM:
    put_seq (vm, o);
    break;
  case AN_T_KEYWORD:
    put ("#:");
    put_seq (vm, o);
    break;
  case AN_T_CHAR:
    put ("#\\");
    put_ch ((char)o.v);
    break;
  case AN_T_PRIM:
    put ("<primitive: ");
    put (o.v < AN_PRIM_COUNT ? an_prim_name[o.v] : "?");
    put_ch (' ');
    put_u64 (o.v);
    put_ch ('>');
    break;
  case AN_T_CLOSURE:
    put ("<closure: ");
    put_u64 (o.v);
    put_ch ('>');
    break;
  case AN_T_PROC:
    put ("<procedure: ");
    put_u64 (o.v);
    put_ch ('>');
    break;
  case AN_T_BOOL:
    put (o.v != 0u ? "#true" : "#false");
    break;
  case AN_T_PORT:
    put ((o.f & AN_PORT_IN) != 0u ? "#<input-port>" : "#<output-port>");
    break;
  case AN_T_EOF:
    put ("#<eof>");
    break;
  case AN_T_RAT_POS:
  case AN_T_RAT_NEG:
    if (o.t == AN_T_RAT_NEG)
      put_ch ('-');
    put_u64 (o.v >> 16);
    put_ch ('/');
    put_u64 (o.v & 0xFFFFu);
    break;
  case AN_T_CPX:
  {
    int16_t re = (int16_t)(uint16_t)(o.v >> 16);
    int16_t im = (int16_t)(uint16_t)(o.v & 0xFFFFu);
    put_i64 (re);
    if (im >= 0)
      put_ch ('+');
    put_i64 (im);
    put_ch ('i');
    break;
  }
#if !defined(AN_NO_FLOAT)
  case AN_T_REAL:
    put_real (an_real_val (o));
    break;
  case AN_T_CPX_INEXACT:
  {
    double re = an_real_val (an_mk (AN_T_REAL, 0, an_heap_word (vm, o.v, 0)));
    double im = an_real_val (an_mk (AN_T_REAL, 0, an_heap_word (vm, o.v, 1)));
    put_fixed1 (re);
    if (im >= 0.0)
      put_ch ('+');
    put_fixed1 (im);
    put_ch ('i');
    break;
  }
#endif
  case AN_T_BV:
  case AN_T_MBV:
  {
    uint32_t i, n = an_seq_len (vm, o);
    put ("#u8(");
    /*@ loop variant n - i; */
    for (i = 0; i < n; i++)
    {
      if (i > 0u)
        put_ch (' ');
      put_u64 (an_seq_byte (vm, o, i));
    }
    put_ch (')');
    break;
  }
  case AN_T_HANDLE:
    put ("<learn-state ");
    put_u64 (o.f);
    put_ch (' ');
    put_u64 (o.v);
    put_ch ('>');
    break;
  case AN_T_NULL:
    put ("()");
    break;
  case AN_T_NONE:
    put ("<unspecified>");
    break;
  default:
    put ("<object>");
    break;
  }
}

/* work items */
enum
{
  W_VALUE,
  W_LIST_REST,
  W_VEC_REST,
  W_CLOSE,
  W_ERR_REST,  /* error object: irritants, then '>' */
  W_VALS_REST, /* multiple values: the rest, space separated */
  W_GT
};

typedef struct witem
{
  uint8_t kind;
  uint16_t idx;
  an_obj o;
} witem;

an_status an_display (an_vm *vm, an_obj root)
{
  witem st[AN_PRINT_DEPTH * 2u];
  uint32_t n = 0;
  st[n].kind = W_VALUE;
  st[n].idx = 0;
  st[n].o = root;
  n++;
  /*@ loop variant vm->budget; */
  while (n > 0u)
  {
    witem w;
    if (!vm->unlimited)
    {
      if (vm->budget == 0u)
        return AN_E_BUDGET;
      vm->budget--;
    }
    n--;
    w = st[n];
    switch (w.kind)
    {
    case W_VALUE:
      if (w.o.t == AN_T_PAIR || w.o.t == AN_T_VECTOR)
      {
        bool vec = (w.o.t == AN_T_VECTOR);
        if (n + 2u > AN_PRINT_DEPTH * 2u)
        {
          put ("...");
          break;
        }
        put (vec ? "#(" : "(");
        if (vec && w.o.x == 0u)
        {
          put_ch (')');
          break;
        }
        st[n].kind = vec ? W_VEC_REST : W_LIST_REST;
        st[n].idx = 1;
        st[n].o = w.o;
        n++;
        st[n].kind = W_VALUE;
        st[n].idx = 0;
        st[n].o = vec ? an_heap_get (vm, w.o.v, 0) : an_car (vm, w.o);
        n++;
      }
      else if (w.o.t == AN_T_VALUES && n + 2u <= AN_PRINT_DEPTH * 2u)
      {
        /* several values: shown one after the other */
        an_obj l = an_mk (AN_T_PAIR, 0, w.o.v);
        st[n].kind = W_VALS_REST;
        st[n].o = an_cdr (vm, l);
        n++;
        st[n].kind = W_VALUE;
        st[n].o = an_car (vm, l);
        n++;
      }
      else if (w.o.t == AN_T_VALUES0)
        ;
      else if (w.o.t == AN_T_ERROR && n + 2u <= AN_PRINT_DEPTH * 2u)
      {
        /* #<error message irritant ...> */
        put ("#<error ");
        st[n].kind = W_ERR_REST;
        st[n].o = an_heap_get (vm, w.o.v, 2);
        n++;
        st[n].kind = W_VALUE;
        st[n].o = an_heap_get (vm, w.o.v, 0);
        n++;
      }
      else
        put_atom (vm, w.o);
      break;
    case W_VALS_REST:
      if (w.o.t == AN_T_PAIR && n + 2u <= AN_PRINT_DEPTH * 2u)
      {
        put_ch (' ');
        st[n].kind = W_VALS_REST;
        st[n].o = an_cdr (vm, w.o);
        n++;
        st[n].kind = W_VALUE;
        st[n].o = an_car (vm, w.o);
        n++;
      }
      break;
    case W_ERR_REST:
      if (w.o.t == AN_T_PAIR && n + 2u <= AN_PRINT_DEPTH * 2u)
      {
        put_ch (' ');
        st[n].kind = W_ERR_REST;
        st[n].o = an_cdr (vm, w.o);
        n++;
        st[n].kind = W_VALUE;
        st[n].o = an_car (vm, w.o);
        n++;
      }
      else
        put_ch ('>');
      break;
    case W_LIST_REST:
    {
      an_obj c = an_cdr (vm, w.o);
      if (c.t == AN_T_NULL)
        put_ch (')');
      else if (c.t == AN_T_PAIR)
      {
        put_ch (' ');
        st[n].kind = W_LIST_REST;
        st[n].o = c;
        n++;
        st[n].kind = W_VALUE;
        st[n].o = an_car (vm, c);
        n++;
      }
      else
      {
        put (" . ");
        st[n].kind = W_CLOSE;
        n++;
        st[n].kind = W_VALUE;
        st[n].o = c;
        n++;
      }
      break;
    }
    case W_VEC_REST:
      if (w.idx < w.o.x)
      {
        put_ch (' ');
        st[n].kind = W_VEC_REST;
        st[n].idx = (uint16_t)(w.idx + 1u);
        st[n].o = w.o;
        n++;
        st[n].kind = W_VALUE;
        st[n].o = an_heap_get (vm, w.o.v, 2u * w.idx);
        n++;
      }
      else
        put_ch (')');
      break;
    default:
      put_ch (')');
      break;
    }
  }
  return AN_OK;
}

#endif /* !AN_KERNEL */

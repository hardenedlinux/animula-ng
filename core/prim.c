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
 * Primitives that take their arguments from the stack and produce one value.
 * Control primitives (restore, return, pop, apply, map, for-each,
 * with-exception-handler, raise) live in interp.c.
 *
 * Numbers: exact integers are 32-bit; exact rationals are 16-bit numerator
 * and denominator with the sign in the type tag (object.h).  Results that do
 * not fit become inexact (full tier) or AN_E_OVERFLOW (no-float builds).
 * There is no bignum yet.
 */
#include "../vos/vos.h"
#include "an_internal.h"
#include "prim_table.h"
#include "utf8.h"
#if !defined(AN_NO_FLOAT) && AN_FEAT_LIBM
#include <math.h>
#endif

#ifndef AN_READ_LINE_MAX
#define AN_READ_LINE_MAX 256u
#endif

/* ---------------------------------------------------------------- */
/* Budget                                                             */
/* ---------------------------------------------------------------- */

an_status an_charge (an_vm *vm, uint32_t n)
{
  if (vm->unlimited)
    return AN_OK;
  if (vm->budget < n)
  {
    vm->budget = 0;
    return AN_E_BUDGET;
  }
  vm->budget -= n;
  return AN_OK;
}

/* ---------------------------------------------------------------- */
/* Numbers                                                            */
/* ---------------------------------------------------------------- */

enum
{
  NK_INT,
  NK_RAT,
  NK_REAL
};

typedef struct num
{
  uint8_t k;
  int64_t n;
  int64_t d;
#if !defined(AN_NO_FLOAT)
  double r;
#endif
} num;

#if !defined(AN_NO_FLOAT)
static float bits_to_float (uint32_t b)
{
  float f;
  an_memcpy (&f, &b, 4);
  return f;
}

static uint32_t float_to_bits (float f)
{
  uint32_t b;
  an_memcpy (&b, &f, 4);
  return b;
}

an_obj an_real (double d)
{
  return an_mk (AN_T_REAL, 0, float_to_bits ((float)d));
}

double an_real_val (an_obj o)
{
  return (double)bits_to_float (o.v);
}
#endif

bool an_is_number (an_obj o)
{
  return o.t == AN_T_INT || o.t == AN_T_BIGNUM || o.t == AN_T_RAT_POS
         || o.t == AN_T_RAT_NEG || o.t == AN_T_REAL || o.t == AN_T_CPX
         || o.t == AN_T_CPX_INEXACT;
}

/* ---------------------------------------------------------------- */
/* Bignum engine (fixnum fast-path + overflow promotion, 64 limbs)   */
/* ---------------------------------------------------------------- */

static bool bn_allowed (const an_vm *vm)
{
#if !AN_FEAT_BIGNUM
  (void)vm;
  return false;
#else
  if (vm->prog == NULL || vm->prog->tier == AN_TIER_KERNEL
      || vm->prog->tier == AN_TIER_RT)
    return false;
#if defined(AN_GC_OBG)
  if (vm->gc_hard_rt)
    return false;
#endif
  return true;
#endif
}

static bool bn_is_int_or_bn (an_obj o)
{
  return o.t == AN_T_INT || o.t == AN_T_BIGNUM;
}

static uint32_t bn_read_mag (const an_vm *vm, an_obj o, uint32_t *out,
                             bool *neg_out)
{
  if (o.t == AN_T_INT)
  {
    int32_t v = an_int_val (o);
    if (v == 0)
    {
      *neg_out = false;
      return 0u;
    }
    if (v < 0)
    {
      *neg_out = true;
      out[0] = (uint32_t)(-(int64_t)v);
    }
    else
    {
      *neg_out = false;
      out[0] = (uint32_t)v;
    }
    return 1u;
  }
  if (o.t == AN_T_BIGNUM)
  {
    uint32_t n = an_heap_word (vm, o.v, 0u);
    uint32_t i;
    *neg_out = (o.f != 0u);
    if (n > AN_BIGNUM_MAX_LIMBS)
      n = AN_BIGNUM_MAX_LIMBS;
    for (i = 0u; i < n; i++)
      out[i] = an_heap_word (vm, o.v, 1u + i);
    while (n > 0u && out[n - 1u] == 0u)
      n--;
    if (n == 0u)
      *neg_out = false;
    return n;
  }
  *neg_out = false;
  return 0u;
}

static an_status bn_make (an_vm *vm, bool neg, const uint32_t *limbs,
                          uint32_t n, an_obj *out)
{
  uint32_t ref, i;
  while (n > 0u && limbs[n - 1u] == 0u)
    n--;
  if (n == 0u)
  {
    *out = an_int (0);
    return AN_OK;
  }
  /* Canonical demotion back to AN_T_INT when fitting int32_t. */
  if (n == 1u)
  {
    if (!neg && limbs[0] <= 0x7FFFFFFFu)
    {
      *out = an_int ((int32_t)limbs[0]);
      return AN_OK;
    }
    if (neg && limbs[0] <= 0x80000000u)
    {
      *out = an_int ((int32_t)(-(int64_t)limbs[0]));
      return AN_OK;
    }
  }
  if (n > AN_BIGNUM_MAX_LIMBS || !bn_allowed (vm))
    return AN_E_OVERFLOW;
  ref = an_alloc (vm, AN_HK_BYTES, n + 1u);
  if (ref == 0u)
    return AN_E_HEAP;
  an_heap_set_word (vm, ref, 0u, n);
  for (i = 0u; i < n; i++)
    an_heap_set_word (vm, ref, 1u + i, limbs[i]);
  *out = an_mk (AN_T_BIGNUM, 0u, ref);
  out->f = neg ? 1u : 0u;
  return AN_OK;
}

static an_status bn_from_i64 (an_vm *vm, int64_t v, an_obj *out)
{
  uint32_t limbs[2];
  bool neg = (v < 0);
  uint64_t uv = neg ? (uint64_t)(-(v + 1)) + 1u : (uint64_t)v;
  limbs[0] = (uint32_t)(uv & 0xFFFFFFFFu);
  limbs[1] = (uint32_t)(uv >> 32);
  return bn_make (vm, neg, limbs, limbs[1] != 0u ? 2u : 1u, out);
}

static int bn_cmp_mag_arr (const uint32_t *a, uint32_t na, const uint32_t *b,
                           uint32_t nb)
{
  uint32_t i;
  if (na != nb)
    return (na < nb) ? -1 : 1;
  for (i = na; i > 0u; i--)
  {
    if (a[i - 1u] != b[i - 1u])
      return (a[i - 1u] < b[i - 1u]) ? -1 : 1;
  }
  return 0;
}

static int bn_cmp (const an_vm *vm, an_obj ao, an_obj bo)
{
  uint32_t a[AN_BIGNUM_MAX_LIMBS], b[AN_BIGNUM_MAX_LIMBS];
  bool na_neg = false, nb_neg = false;
  uint32_t na = bn_read_mag (vm, ao, a, &na_neg);
  uint32_t nb = bn_read_mag (vm, bo, b, &nb_neg);
  int c;
  if (na == 0u && nb == 0u)
    return 0;
  if (na_neg != nb_neg)
    return na_neg ? -1 : 1;
  c = bn_cmp_mag_arr (a, na, b, nb);
  return na_neg ? -c : c;
}

static bool bn_eq (const an_vm *vm, an_obj ao, an_obj bo)
{
  if (ao.t != AN_T_BIGNUM || bo.t != AN_T_BIGNUM)
    return false;
  if (ao.v == bo.v && ao.f == bo.f)
    return true;
  if (ao.f != bo.f)
    return false;
  return bn_cmp (vm, ao, bo) == 0;
}

static bool bn_is_odd (const an_vm *vm, an_obj o)
{
  if (o.t == AN_T_INT)
    return (an_int_val (o) & 1) != 0;
  if (o.t == AN_T_BIGNUM)
    return (an_heap_word (vm, o.v, 1u) & 1u) != 0u;
  return false;
}

#if !defined(AN_NO_FLOAT)
static double bn_to_double (const an_vm *vm, an_obj o)
{
  uint32_t n = an_heap_word (vm, o.v, 0u);
  double r = 0.0;
  uint32_t i;
  if (n > AN_BIGNUM_MAX_LIMBS)
    n = AN_BIGNUM_MAX_LIMBS;
  for (i = n; i > 0u; i--)
    r = r * 4294967296.0 + (double)an_heap_word (vm, o.v, i);
  return (o.f != 0u) ? -r : r;
}
#endif

static uint32_t bn_add_mag (const uint32_t *a, uint32_t na, const uint32_t *b,
                            uint32_t nb, uint32_t *out)
{
  uint32_t n = (na > nb) ? na : nb;
  uint64_t carry = 0u;
  uint32_t i;
  for (i = 0u; i < n; i++)
  {
    uint64_t s = carry + ((i < na) ? (uint64_t)a[i] : 0u)
                 + ((i < nb) ? (uint64_t)b[i] : 0u);
    out[i] = (uint32_t)(s & 0xFFFFFFFFu);
    carry = s >> 32;
  }
  if (carry != 0u)
    out[n++] = (uint32_t)carry;
  return n;
}

static uint32_t bn_sub_mag (const uint32_t *a, uint32_t na, const uint32_t *b,
                            uint32_t nb, uint32_t *out)
{
  /* Precondition: mag(a) >= mag(b). */
  uint64_t borrow = 0u;
  uint32_t i;
  for (i = 0u; i < na; i++)
  {
    uint64_t av = (uint64_t)a[i];
    uint64_t bv = ((i < nb) ? (uint64_t)b[i] : 0u) + borrow;
    if (av < bv)
    {
      out[i] = (uint32_t)(av + ((uint64_t)1u << 32) - bv);
      borrow = 1u;
    }
    else
    {
      out[i] = (uint32_t)(av - bv);
      borrow = 0u;
    }
  }
  while (na > 0u && out[na - 1u] == 0u)
    na--;
  return na;
}

static AN_NOINLINE an_status bn_add_sub (an_vm *vm, an_obj ao, an_obj bo,
                                         bool sub, an_obj *out)
{
  uint32_t a[AN_BIGNUM_MAX_LIMBS], b[AN_BIGNUM_MAX_LIMBS];
  uint32_t res[AN_BIGNUM_MAX_LIMBS + 1u];
  bool na_neg = false, nb_neg = false;
  uint32_t na = bn_read_mag (vm, ao, a, &na_neg);
  uint32_t nb = bn_read_mag (vm, bo, b, &nb_neg);
  uint32_t nr;
  bool rneg;
  if (sub && nb > 0u)
    nb_neg = !nb_neg;
  if (na_neg == nb_neg)
  {
    nr = bn_add_mag (a, na, b, nb, res);
    rneg = na_neg;
  }
  else
  {
    int c = bn_cmp_mag_arr (a, na, b, nb);
    if (c == 0)
    {
      *out = an_int (0);
      return AN_OK;
    }
    if (c > 0)
    {
      nr = bn_sub_mag (a, na, b, nb, res);
      rneg = na_neg;
    }
    else
    {
      nr = bn_sub_mag (b, nb, a, na, res);
      rneg = nb_neg;
    }
  }
  return bn_make (vm, rneg, res, nr, out);
}

static AN_NOINLINE an_status bn_mul (an_vm *vm, an_obj ao, an_obj bo,
                                     an_obj *out)
{
  uint32_t a[AN_BIGNUM_MAX_LIMBS], b[AN_BIGNUM_MAX_LIMBS];
  uint32_t res[AN_BIGNUM_MAX_LIMBS + 2u];
  bool na_neg = false, nb_neg = false;
  uint32_t na = bn_read_mag (vm, ao, a, &na_neg);
  uint32_t nb = bn_read_mag (vm, bo, b, &nb_neg);
  uint32_t i, j, nr;
  if (na == 0u || nb == 0u)
  {
    *out = an_int (0);
    return AN_OK;
  }
  if (na + nb > AN_BIGNUM_MAX_LIMBS + 1u)
    return AN_E_OVERFLOW;
  an_memset (res, 0, sizeof (res));
  for (i = 0u; i < na; i++)
  {
    uint64_t carry = 0u;
    uint64_t ai = (uint64_t)a[i];
    for (j = 0u; j < nb; j++)
    {
      uint64_t cur = (uint64_t)res[i + j] + ai * (uint64_t)b[j] + carry;
      res[i + j] = (uint32_t)(cur & 0xFFFFFFFFu);
      carry = cur >> 32;
    }
    if (carry != 0u)
    {
      uint32_t k = i + nb;
      while (carry != 0u)
      {
        uint64_t cur;
        if (k >= AN_BIGNUM_MAX_LIMBS + 2u)
          return AN_E_OVERFLOW;
        cur = (uint64_t)res[k] + carry;
        res[k] = (uint32_t)(cur & 0xFFFFFFFFu);
        carry = cur >> 32;
        k++;
      }
    }
  }
  nr = na + nb;
  if (nr > AN_BIGNUM_MAX_LIMBS)
    nr = AN_BIGNUM_MAX_LIMBS + 1u;
  return bn_make (vm, na_neg != nb_neg, res, nr, out);
}

static an_status bn_divmod_mag (const uint32_t *a, uint32_t na,
                                const uint32_t *b, uint32_t nb, uint32_t *q,
                                uint32_t *nq_out, uint32_t *r, uint32_t *nr_out)
{
  /* Precondition: nb > 0. Binary long division (shift-subtract). */
  uint32_t nr = 0u;
  uint32_t i;
  int32_t bit;
  an_memset (q, 0, AN_BIGNUM_MAX_LIMBS * sizeof (uint32_t));
  an_memset (r, 0, (AN_BIGNUM_MAX_LIMBS + 1u) * sizeof (uint32_t));
  if (bn_cmp_mag_arr (a, na, b, nb) < 0)
  {
    for (i = 0u; i < na; i++)
      r[i] = a[i];
    *nq_out = 0u;
    *nr_out = na;
    return AN_OK;
  }
  for (bit = (int32_t)(na * 32u) - 1; bit >= 0; bit--)
  {
    uint32_t widx = (uint32_t)bit >> 5;
    uint32_t bpos = (uint32_t)bit & 31u;
    uint32_t carry = (a[widx] >> bpos) & 1u;
    for (i = 0u; i < nr; i++)
    {
      uint32_t nc = r[i] >> 31;
      r[i] = (r[i] << 1) | carry;
      carry = nc;
    }
    if (carry != 0u)
    {
      if (nr >= AN_BIGNUM_MAX_LIMBS + 1u)
        return AN_E_OVERFLOW;
      r[nr++] = carry;
    }
    if (bn_cmp_mag_arr (r, nr, b, nb) >= 0)
    {
      nr = bn_sub_mag (r, nr, b, nb, r);
      q[widx] |= (1u << bpos);
    }
  }
  {
    uint32_t nq = na;
    while (nq > 0u && q[nq - 1u] == 0u)
      nq--;
    *nq_out = nq;
    *nr_out = nr;
  }
  return AN_OK;
}

static AN_NOINLINE an_status bn_div_op (an_vm *vm, int mode, an_obj ao,
                                        an_obj bo, an_obj *out)
{
  /* mode: 0=exact_div, 1=modulo, 2=remainder, 3=floor_quo, 4=trunc_quo */
  uint32_t *buf = (uint32_t *)os_malloc ((4u * AN_BIGNUM_MAX_LIMBS + 1u)
                                         * sizeof (uint32_t));
  uint32_t *a, *b, *q, *r;
  bool na_neg = false, nb_neg = false;
  uint32_t na, nb, nq = 0u, nr = 0u;
  an_status st;
  if (!buf)
    return AN_E_NOMEM;
  a = buf;
  b = a + AN_BIGNUM_MAX_LIMBS;
  q = b + AN_BIGNUM_MAX_LIMBS;
  r = q + AN_BIGNUM_MAX_LIMBS;
  na = bn_read_mag (vm, ao, a, &na_neg);
  nb = bn_read_mag (vm, bo, b, &nb_neg);
  if (nb == 0u)
  {
    st = AN_E_DIVZERO;
    goto done;
  }
  st = bn_divmod_mag (a, na, b, nb, q, &nq, r, &nr);
  if (st != AN_OK)
    goto done;
  if (mode == 0)
  {
    if (nr != 0u)
    {
#if !defined(AN_NO_FLOAT)
      if (vm->prog->tier != AN_TIER_KERNEL)
      {
        double da = (ao.t == AN_T_BIGNUM) ? bn_to_double (vm, ao)
                                          : (double)an_int_val (ao);
        double db = (bo.t == AN_T_BIGNUM) ? bn_to_double (vm, bo)
                                          : (double)an_int_val (bo);
        *out = an_real (da / db);
        st = AN_OK;
        goto done;
      }
#endif
      st = AN_E_OVERFLOW;
      goto done;
    }
    st = bn_make (vm, na_neg != nb_neg, q, nq, out);
    goto done;
  }
  if (mode == 2) /* remainder: same sign as dividend */
  {
    st = bn_make (vm, na_neg, r, nr, out);
    goto done;
  }
  if (mode == 4) /* truncate-quotient */
  {
    st = bn_make (vm, na_neg != nb_neg, q, nq, out);
    goto done;
  }
  /* floor_quo (3) / modulo (1): if rem != 0 and signs differ, adjust by 1 */
  if (nr != 0u && na_neg != nb_neg)
  {
    if (mode == 3)
    {
      uint32_t one = 1u;
      nq = bn_add_mag (q, nq, &one, 1u, q);
      st = bn_make (vm, true, q, nq, out);
      goto done;
    }
    else
    {
      /* Reuse a as scratch for |b| - |r| (nb <= AN_BIGNUM_MAX_LIMBS). */
      uint32_t nmr = bn_sub_mag (b, nb, r, nr, a);
      st = bn_make (vm, nb_neg, a, nmr, out);
      goto done;
    }
  }
  if (mode == 3)
    st = bn_make (vm, na_neg != nb_neg, q, nq, out);
  else
    st = bn_make (vm, nb_neg, r, nr, out);
done:
  os_free (buf);
  return st;
}

static bool to_num (an_obj o, num *x)
{
  an_memset (x, 0, sizeof (*x));
  switch (o.t)
  {
  case AN_T_INT:
    x->k = NK_INT;
    x->n = (int64_t)an_int_val (o);
    x->d = 1;
    return true;
  case AN_T_RAT_POS:
  case AN_T_RAT_NEG:
    x->k = NK_RAT;
    x->n = (int64_t)(o.v >> 16);
    x->d = (int64_t)(o.v & 0xFFFFu);
    if (o.t == AN_T_RAT_NEG)
      x->n = -x->n;
    return x->d != 0;
#if !defined(AN_NO_FLOAT)
  case AN_T_REAL:
    x->k = NK_REAL;
    x->r = an_real_val (o);
    return true;
#endif
  default:
    return false;
  }
}

#if !defined(AN_NO_FLOAT)
static double num_to_double (const num *x)
{
  if (x->k == NK_REAL)
    return x->r;
  return (double)x->n / (double)x->d;
}

#if AN_FEAT_LIBM
static double an_math_sin (double x)
{
  return sin (x);
}
static double an_math_cos (double x)
{
  return cos (x);
}
static double an_math_tan (double x)
{
  return tan (x);
}
static double an_math_asin (double x)
{
  return asin (x);
}
static double an_math_acos (double x)
{
  return acos (x);
}
static double an_math_atan (double x)
{
  return atan (x);
}
static double an_math_atan2 (double y, double x)
{
  return atan2 (y, x);
}
static double an_math_exp (double x)
{
  return exp (x);
}
static double an_math_log (double x)
{
  return log (x);
}
static double an_math_sqrt (double x)
{
  return sqrt (x);
}
#else /* AN_FEAT_LIBM == 0: compact bounded built-in math (no -lm) */
#define AN_PI 3.14159265358979323846
#define AN_HALF_PI 1.57079632679489661923
#define AN_TWO_PI 6.28318530717958647692
#define AN_LN2 0.69314718055994530942

static double an_math_sqrt (double x)
{
  double g;
  int i;
  if (x != x || x < 0.0)
    return 0.0 / 0.0;
  if (x == 0.0)
    return 0.0;
  if (x > 1e300)
    return x;
  g = (x >= 1.0) ? x * 0.5 : 1.0;
  for (i = 0; i < 40; i++)
  {
    double next = 0.5 * (g + x / g);
    if (next == g)
      break;
    g = next;
  }
  return g;
}

static double an_math_reduce_pi (double x)
{
  double k;
  if (x != x || x > 1e9 || x < -1e9)
    return x;
  k = (double)(int64_t)(x / AN_TWO_PI + (x >= 0.0 ? 0.5 : -0.5));
  return x - k * AN_TWO_PI;
}

static double an_math_sin (double x)
{
  double t, s;
  int i;
  if (x != x)
    return x;
  x = an_math_reduce_pi (x);
  t = x;
  s = x;
  for (i = 1; i <= 12; i++)
  {
    t *= -x * x / (double)((2 * i) * (2 * i + 1));
    s += t;
  }
  return s;
}

static double an_math_cos (double x)
{
  return an_math_sin (x + AN_HALF_PI);
}

static double an_math_tan (double x)
{
  double c = an_math_cos (x);
  if (c == 0.0)
    return (an_math_sin (x) >= 0.0) ? (1.0 / 0.0) : (-1.0 / 0.0);
  return an_math_sin (x) / c;
}

static double an_math_atan (double x)
{
  bool neg = false, inv = false;
  double u, t, s;
  int i;
  if (x != x)
    return x;
  if (x < 0.0)
  {
    neg = true;
    x = -x;
  }
  if (x > 1.0)
  {
    inv = true;
    x = 1.0 / x;
  }
  /* Reduce further using atan(x) = pi/6 + atan((sqrt(3)*x - 1)/(sqrt(3) + x))
   */
  if (x > 0.2679491924311227)
  {
    static const double s3 = 1.7320508075688772935;
    static const double pi6 = 0.52359877559829887308;
    double y = (s3 * x - 1.0) / (s3 + x);
    u = y * y;
    t = y;
    s = y;
    for (i = 1; i <= 10; i++)
    {
      t *= -u;
      s += t / (double)(2 * i + 1);
    }
    s += pi6;
  }
  else
  {
    u = x * x;
    t = x;
    s = x;
    for (i = 1; i <= 10; i++)
    {
      t *= -u;
      s += t / (double)(2 * i + 1);
    }
  }
  if (inv)
    s = AN_HALF_PI - s;
  return neg ? -s : s;
}

static double an_math_atan2 (double y, double x)
{
  if (x != x || y != y)
    return 0.0 / 0.0;
  if (x > 0.0)
    return an_math_atan (y / x);
  if (x < 0.0)
    return (y >= 0.0) ? (an_math_atan (y / x) + AN_PI)
                      : (an_math_atan (y / x) - AN_PI);
  if (y > 0.0)
    return AN_HALF_PI;
  if (y < 0.0)
    return -AN_HALF_PI;
  return 0.0;
}

static double an_math_asin (double x)
{
  if (x != x || x < -1.0 || x > 1.0)
    return 0.0 / 0.0;
  if (x == 1.0)
    return AN_HALF_PI;
  if (x == -1.0)
    return -AN_HALF_PI;
  return an_math_atan2 (x, an_math_sqrt (1.0 - x * x));
}

static double an_math_acos (double x)
{
  return AN_HALF_PI - an_math_asin (x);
}

static double an_math_exp (double x)
{
  int k = 0, i;
  double r, t, s;
  if (x != x)
    return x;
  if (x > 88.0)
    return 1.0 / 0.0;
  if (x < -88.0)
    return 0.0;
  k = (int)(x / AN_LN2 + (x >= 0.0 ? 0.5 : -0.5));
  r = x - (double)k * AN_LN2;
  t = 1.0;
  s = 1.0;
  for (i = 1; i <= 16; i++)
  {
    t *= r / (double)i;
    s += t;
  }
  while (k > 0)
  {
    s *= 2.0;
    k--;
  }
  while (k < 0)
  {
    s *= 0.5;
    k++;
  }
  return s;
}

static double an_math_log (double x)
{
  int k = 0, i;
  double y, y2, t, s;
  if (x != x || x < 0.0)
    return 0.0 / 0.0;
  if (x == 0.0)
    return -1.0 / 0.0;
  while (x >= 2.0)
  {
    x *= 0.5;
    k++;
  }
  while (x < 0.5)
  {
    x *= 2.0;
    k--;
  }
  y = (x - 1.0) / (x + 1.0);
  y2 = y * y;
  t = y;
  s = y;
  for (i = 1; i <= 14; i++)
  {
    t *= y2;
    s += t / (double)(2 * i + 1);
  }
  return 2.0 * s + (double)k * AN_LN2;
}
#endif /* AN_FEAT_LIBM */

#if AN_FEAT_COMPLEX
static bool to_real_val (const an_vm *vm, an_obj o, double *out)
{
  num n;
  if (o.t == AN_T_BIGNUM)
  {
    *out = bn_to_double (vm, o);
    return true;
  }
  if (!to_num (o, &n))
    return false;
  *out = num_to_double (&n);
  return true;
}

static bool cpx_parts (const an_vm *vm, an_obj o, double *re, double *im)
{
  if (o.t == AN_T_CPX)
  {
    *re = (double)(int16_t)(uint16_t)(o.v >> 16);
    *im = (double)(int16_t)(uint16_t)(o.v & 0xFFFFu);
    return true;
  }
  if (o.t == AN_T_CPX_INEXACT)
  {
    *re = an_real_val (an_mk (AN_T_REAL, 0, an_heap_word (vm, o.v, 0)));
    *im = an_real_val (an_mk (AN_T_REAL, 0, an_heap_word (vm, o.v, 1)));
    return true;
  }
  if (to_real_val (vm, o, re))
  {
    *im = 0.0;
    return true;
  }
  return false;
}
#endif /* AN_FEAT_COMPLEX */
#endif

static int64_t gcd64 (int64_t a, int64_t b)
{
  uint32_t guard = 200; /* Euclid on 64-bit values needs < 93 steps */
  if (a < 0)
    a = -a;
  if (b < 0)
    b = -b;
  /*@ loop variant guard; */
  while (b != 0 && guard > 0u)
  {
    int64_t t = a % b;
    a = b;
    b = t;
    guard--;
  }
  return a;
}

/* exact n/d (d != 0) -> object.
 *   - integral results stay exact while they fit in 32 bits;
 *   - non-integral results stay exact while they fit the 16-bit rational
 *     encoding (numerator and denominator <= 65535);
 *   - anything else becomes inexact (full tier) or AN_E_OVERFLOW (no-float
 *     builds).  There is no bignum yet.
 * `rat' (a rational took part) is kept for a future wider encoding.
 * `xo' (exact only): kernel tier, never produce inexact results. */
static an_status make_exact (an_vm *vm, int64_t n, int64_t d, bool rat, bool xo,
                             an_obj *out)
{
  int64_t g, an;
  if (d == 0)
    return AN_E_DIVZERO;
  if (d < 0)
  {
    n = -n;
    d = -d;
  }
  g = gcd64 (n, d);
  if (g > 1)
  {
    n /= g;
    d /= g;
  }
  an = n < 0 ? -n : n;
  (void)rat;
  if (d == 1 && n >= INT32_MIN && n <= INT32_MAX)
  {
    *out = an_int ((int32_t)n);
    return AN_OK;
  }
  if (d == 1 && bn_allowed (vm))
    return bn_from_i64 (vm, n, out);
  if (d != 1 && an <= 0xFFFF && d <= 0xFFFF)
  {
    *out = an_mk (n < 0 ? AN_T_RAT_NEG : AN_T_RAT_POS, 0,
                  ((uint32_t)an << 16) | (uint32_t)d);
    return AN_OK;
  }
#if !defined(AN_NO_FLOAT)
  if (!xo)
  {
    *out = an_real ((double)n / (double)d);
    return AN_OK;
  }
#endif
  (void)xo;
  return AN_E_OVERFLOW;
}

#if !defined(AN_NO_FLOAT)
static an_status from_num (an_vm *vm, const num *x, bool xo, an_obj *out)
{
#if !defined(AN_NO_FLOAT)
  if (x->k == NK_REAL)
  {
    *out = an_real (x->r);
    return AN_OK;
  }
#endif
  return make_exact (vm, x->n, x->d, x->k == NK_RAT, xo, out);
}
#endif

enum
{
  AR_ADD,
  AR_SUB,
  AR_MUL,
  AR_DIV
};

static an_status arith (an_vm *vm, int op, an_obj a, an_obj b, bool xo,
                        an_obj *out)
{
  num x, y, z;
  if (a.t == AN_T_BIGNUM || b.t == AN_T_BIGNUM)
  {
    if (bn_is_int_or_bn (a) && bn_is_int_or_bn (b))
    {
      if (op == AR_ADD)
        return bn_add_sub (vm, a, b, false, out);
      if (op == AR_SUB)
        return bn_add_sub (vm, a, b, true, out);
      if (op == AR_MUL)
        return bn_mul (vm, a, b, out);
      return bn_div_op (vm, 0, a, b, out);
    }
#if !defined(AN_NO_FLOAT)
    if (!xo && an_is_number (a) && an_is_number (b) && a.t != AN_T_CPX
        && a.t != AN_T_CPX_INEXACT && b.t != AN_T_CPX
        && b.t != AN_T_CPX_INEXACT)
    {
      double p, q;
      if (a.t == AN_T_BIGNUM)
        p = bn_to_double (vm, a);
      else
      {
        (void)to_num (a, &x);
        p = num_to_double (&x);
      }
      if (b.t == AN_T_BIGNUM)
        q = bn_to_double (vm, b);
      else
      {
        (void)to_num (b, &y);
        q = num_to_double (&y);
      }
      switch (op)
      {
      case AR_ADD:
        *out = an_real (p + q);
        break;
      case AR_SUB:
        *out = an_real (p - q);
        break;
      case AR_MUL:
        *out = an_real (p * q);
        break;
      default:
        *out = an_real (p / q);
        break;
      }
      return AN_OK;
    }
#endif
    return AN_E_TYPE;
  }
  if (!to_num (a, &x) || !to_num (b, &y))
    return AN_E_TYPE;
  an_memset (&z, 0, sizeof (z));
#if !defined(AN_NO_FLOAT)
  if (x.k == NK_REAL || y.k == NK_REAL)
  {
    double p = num_to_double (&x), q = num_to_double (&y);
    z.k = NK_REAL;
    switch (op)
    {
    case AR_ADD:
      z.r = p + q;
      break;
    case AR_SUB:
      z.r = p - q;
      break;
    case AR_MUL:
      z.r = p * q;
      break;
    default:
      z.r = p / q;
      break;
    }
    return from_num (vm, &z, xo, out);
  }
#endif
  /* exact: |n| < 2^31, d < 2^16, so every product fits in 63 bits */
  {
    bool rat = (x.k == NK_RAT || y.k == NK_RAT);
    switch (op)
    {
    case AR_ADD:
      return make_exact (vm, x.n * y.d + y.n * x.d, x.d * y.d, rat, xo, out);
    case AR_SUB:
      return make_exact (vm, x.n * y.d - y.n * x.d, x.d * y.d, rat, xo, out);
    case AR_MUL:
      return make_exact (vm, x.n * y.n, x.d * y.d, rat, xo, out);
    default:
      if (y.n == 0)
        return AN_E_DIVZERO;
      return make_exact (vm, x.n * y.d, x.d * y.n, rat, xo, out);
    }
  }
}

/* -1, 0, 1; NaN compares as "unordered" -> *unordered = true */
static an_status compare (const an_vm *vm, an_obj a, an_obj b, int *res,
                          bool *unordered)
{
  num x, y;
  *unordered = false;
  if (a.t == AN_T_BIGNUM || b.t == AN_T_BIGNUM)
  {
    if (bn_is_int_or_bn (a) && bn_is_int_or_bn (b))
    {
      *res = bn_cmp (vm, a, b);
      return AN_OK;
    }
    if ((a.t == AN_T_BIGNUM && (b.t == AN_T_RAT_POS || b.t == AN_T_RAT_NEG))
        || (b.t == AN_T_BIGNUM && (a.t == AN_T_RAT_POS || a.t == AN_T_RAT_NEG)))
    {
      /* Canonical bignum has |bn| > 2^31 > |rat| (<= 65535). */
      if (a.t == AN_T_BIGNUM)
        *res = (a.f != 0u) ? -1 : 1;
      else
        *res = (b.f != 0u) ? 1 : -1;
      return AN_OK;
    }
#if !defined(AN_NO_FLOAT)
    if (an_is_number (a) && an_is_number (b) && a.t != AN_T_CPX
        && a.t != AN_T_CPX_INEXACT && b.t != AN_T_CPX
        && b.t != AN_T_CPX_INEXACT)
    {
      double p = (a.t == AN_T_BIGNUM) ? bn_to_double (vm, a)
                                      : (to_num (a, &x), num_to_double (&x));
      double q = (b.t == AN_T_BIGNUM) ? bn_to_double (vm, b)
                                      : (to_num (b, &y), num_to_double (&y));
      if (p != p || q != q)
      {
        *unordered = true;
        *res = 0;
      }
      else
        *res = (p < q) ? -1 : (p > q) ? 1 : 0;
      return AN_OK;
    }
#endif
    return AN_E_TYPE;
  }
  if (!to_num (a, &x) || !to_num (b, &y))
    return AN_E_TYPE;
#if !defined(AN_NO_FLOAT)
  if (x.k == NK_REAL || y.k == NK_REAL)
  {
    double p = num_to_double (&x), q = num_to_double (&y);
    if (p != p || q != q)
    {
      *unordered = true;
      *res = 0;
    }
    else
      *res = (p < q) ? -1 : (p > q) ? 1 : 0;
    return AN_OK;
  }
#endif
  {
    int64_t l = x.n * y.d, r = y.n * x.d;
    *res = (l < r) ? -1 : (l > r) ? 1 : 0;
  }
  return AN_OK;
}

static int sign_of (const num *x)
{
#if !defined(AN_NO_FLOAT)
  if (x->k == NK_REAL)
    return (x->r > 0.0) ? 1 : (x->r < 0.0) ? -1 : 0;
#endif
  return (x->n > 0) ? 1 : (x->n < 0) ? -1 : 0;
}

static int64_t floor_div (int64_t n, int64_t d)
{
  int64_t q = n / d;
  if ((n % d != 0) && ((n < 0) != (d < 0)))
    q--;
  return q;
}

#if !defined(AN_NO_FLOAT)
/* double rounding helpers without libm */
static double dfloor (double x)
{
  double t;
  if (x != x || x >= 4503599627370496.0 || x <= -4503599627370496.0)
    return x; /* NaN, inf or already integral */
  t = (double)(int64_t)x;
  if (t > x)
    t -= 1.0;
  if (t == 0.0 && x < 0.0)
    return -0.0;
  return t;
}

static double dtrunc (double x)
{
  if (x != x || x >= 4503599627370496.0 || x <= -4503599627370496.0)
    return x;
  return (double)(int64_t)x;
}

static double dceil (double x)
{
  return -dfloor (-x);
}

static double dround_even (double x)
{
  double f = dfloor (x);
  double diff = x - f;
  if (diff > 0.5)
    return f + 1.0;
  if (diff < 0.5)
    return f;
  /* tie: to even */
  {
    double half = f / 2.0;
    return (dfloor (half) == half) ? f : f + 1.0;
  }
}
#endif

/* floor(sqrt(n)) for 0 <= n < 2^62, bounded Newton iteration */
static int64_t isqrt64 (int64_t n)
{
  int64_t x, y;
  uint32_t guard = 80;
  if (n < 2)
    return n;
  x = n;
  y = (x + 1) / 2;
  /*@ loop variant guard; */
  while (y < x && guard > 0u)
  {
    x = y;
    y = (x + n / x) / 2;
    guard--;
  }
  return x;
}

enum
{
  RD_FLOOR,
  RD_CEIL,
  RD_TRUNC,
  RD_ROUND
};

static an_status round_op (an_vm *vm, int mode, an_obj a, bool xo, an_obj *out)
{
  num x;
  if (a.t == AN_T_BIGNUM)
  {
    *out = a;
    return AN_OK;
  }
  if (!to_num (a, &x))
    return AN_E_TYPE;
#if !defined(AN_NO_FLOAT)
  if (x.k == NK_REAL)
  {
    double r = x.r;
    switch (mode)
    {
    case RD_FLOOR:
      r = dfloor (r);
      break;
    case RD_CEIL:
      r = dceil (r);
      break;
    case RD_TRUNC:
      r = dtrunc (r);
      break;
    default:
      r = dround_even (r);
      break;
    }
    *out = an_real (r);
    return AN_OK;
  }
#endif
  {
    int64_t fl = floor_div (x.n, x.d);
    int64_t q = fl;
    switch (mode)
    {
    case RD_FLOOR:
      break;
    case RD_CEIL:
      q = (fl * x.d == x.n) ? fl : fl + 1;
      break;
    case RD_TRUNC:
      q = (x.n < 0 && fl * x.d != x.n) ? fl + 1 : fl;
      break;
    default:
    {
      int64_t rem2 = 2 * (x.n - fl * x.d); /* 2 * fractional part * d */
      if (rem2 > x.d)
        q = fl + 1;
      else if (rem2 == x.d)
        q = (fl % 2 == 0) ? fl : fl + 1;
      break;
    }
    }
    return make_exact (vm, q, 1, false, xo, out);
  }
}

/* integer-valued argument for odd?/even?/quotient... */
static an_status int_arg (an_obj a, int64_t *out, bool *inexact)
{
  *inexact = false;
  if (a.t == AN_T_INT)
  {
    *out = an_int_val (a);
    return AN_OK;
  }
#if !defined(AN_NO_FLOAT)
  if (a.t == AN_T_REAL)
  {
    double r = an_real_val (a);
    if (r != r || dfloor (r) != r || r > 9.0e15 || r < -9.0e15)
      return AN_E_TYPE;
    *out = (int64_t)r;
    *inexact = true;
    return AN_OK;
  }
#endif
  return AN_E_TYPE;
}

enum
{
  IQ_MODULO,
  IQ_REMAINDER,
  IQ_FLOOR_QUO,
  IQ_TRUNC_QUO
};

static an_status int_div (an_vm *vm, int op, an_obj a, an_obj b, bool xo,
                          an_obj *out)
{
  int64_t n, d, r;
  bool ia, ib;
  an_status st;
  if (a.t == AN_T_BIGNUM || b.t == AN_T_BIGNUM)
  {
    if (bn_is_int_or_bn (a) && bn_is_int_or_bn (b))
    {
      int mode = (op == IQ_MODULO)      ? 1
                 : (op == IQ_REMAINDER) ? 2
                 : (op == IQ_FLOOR_QUO) ? 3
                                        : 4;
      return bn_div_op (vm, mode, a, b, out);
    }
    return AN_E_TYPE;
  }
  st = int_arg (a, &n, &ia);
  if (st == AN_OK)
    st = int_arg (b, &d, &ib);
  if (st != AN_OK)
    return st;
  if (d == 0)
    return AN_E_DIVZERO;
  switch (op)
  {
  case IQ_MODULO:
    r = n - floor_div (n, d) * d;
    break;
  case IQ_REMAINDER:
    r = n % d;
    break;
  case IQ_FLOOR_QUO:
    r = floor_div (n, d);
    break;
  default:
    r = n / d;
    break;
  }
#if !defined(AN_NO_FLOAT)
  if (ia || ib)
  {
    *out = an_real ((double)r);
    return AN_OK;
  }
#endif
  return make_exact (vm, r, 1, false, xo, out);
}

/* ---------------------------------------------------------------- */
/* Strings and bytevectors                                            */
/* ---------------------------------------------------------------- */

static uint32_t lit_strlen (const an_vm *vm, uint32_t off)
{
  uint32_t i = 0;
  const an_prog *p = vm->prog;
  /*@ loop variant AN_MAX_STR - i; */
  while (off + i < p->body_len && i < AN_MAX_STR && p->body[off + i] != 0u)
    i++;
  return i;
}

/* Byte sequences shared by strings and bytevectors. */
uint32_t an_seq_len (const an_vm *vm, an_obj o)
{
  switch (o.t)
  {
  case AN_T_STRING:
  case AN_T_SYMBOL:
  case AN_T_KEYWORD:
    return lit_strlen (vm, o.v);
  case AN_T_BV:
    return o.x;
  case AN_T_MSTRING:
  case AN_T_MBV:
  case AN_T_DSYM:
    return an_heap_word (vm, o.v, AN_BYTES_W_LEN);
  default:
    return 0;
  }
}

uint8_t an_seq_byte (const an_vm *vm, an_obj o, uint32_t i)
{
  switch (o.t)
  {
  case AN_T_STRING:
  case AN_T_SYMBOL:
  case AN_T_KEYWORD:
  case AN_T_BV:
    if (o.v + i < vm->prog->body_len)
      return vm->prog->body[o.v + i];
    return 0;
  case AN_T_MSTRING:
  case AN_T_MBV:
  case AN_T_DSYM:
    return an_heap_byte (vm, o.v, i);
  default:
    return 0;
  }
}

static bool is_bv (an_obj o)
{
  return o.t == AN_T_BV || o.t == AN_T_MBV;
}

static bool is_str (an_obj o)
{
  return o.t == AN_T_STRING || o.t == AN_T_MSTRING;
}

/* allocate a mutable bytes object of `len' bytes, type t */
an_status an_new_bytes (an_vm *vm, uint8_t t, uint32_t len, an_obj *out)
{
  uint32_t ref;
  if (len > 0xFFFFu)
    return AN_E_RANGE;
  ref = an_alloc (vm, AN_HK_BYTES, 1u + (len + 4u) / 4u); /* + NUL */
  if (ref == 0u)
    return AN_E_HEAP;
  an_heap_set_word (vm, ref, AN_BYTES_W_LEN, len);
  *out = an_mk (t, 0, ref);
  return AN_OK;
}

static an_status index_arg (an_obj o, uint32_t limit, uint32_t *out)
{
  if (o.t != AN_T_INT || an_int_val (o) < 0 || (uint32_t)an_int_val (o) > limit)
    return AN_E_RANGE;
  *out = (uint32_t)an_int_val (o);
  return AN_OK;
}

/* copy [start,end) of src into dst at `at' (dst mutable, ranges checked) */
static an_status seq_copy (an_vm *vm, an_obj dst, uint32_t at, an_obj src,
                           uint32_t start, uint32_t end)
{
  uint32_t i, n = end - start;
  uint32_t dlen = an_seq_len (vm, dst);
  an_status st;
  if (start > end || at > dlen || n > dlen - at)
    return AN_E_RANGE;
  st = an_charge (vm, n);
  if (st != AN_OK)
    return st;
  if (dst.v == src.v && at > start && dst.t == src.t)
  {
    /* overlapping, copy backwards */
    /*@ loop variant i; */
    for (i = n; i > 0u; i--)
      an_heap_set_byte (vm, dst.v, at + i - 1u,
                        an_seq_byte (vm, src, start + i - 1u));
  }
  else
  {
    /*@ loop variant n - i; */
    for (i = 0; i < n; i++)
      an_heap_set_byte (vm, dst.v, at + i, an_seq_byte (vm, src, start + i));
  }
  return AN_OK;
}

static an_status seq_sub (an_vm *vm, uint8_t t, an_obj src, an_obj s, an_obj e,
                          an_obj *out)
{
  uint32_t len = an_seq_len (vm, src), start, end;
  an_status st = index_arg (s, len, &start);
  if (st == AN_OK)
    st = index_arg (e, len, &end);
  if (st != AN_OK)
    return st;
  if (start > end)
    return AN_E_RANGE;
  st = an_new_bytes (vm, t, end - start, out);
  if (st != AN_OK)
    return st;
  return seq_copy (vm, *out, 0, src, start, end);
}

static an_status seq_append (an_vm *vm, uint8_t t, an_obj a, an_obj b,
                             an_obj *out)
{
  uint32_t la = an_seq_len (vm, a), lb = an_seq_len (vm, b);
  an_status st = an_new_bytes (vm, t, la + lb, out);
  if (st != AN_OK)
    return st;
  st = seq_copy (vm, *out, 0, a, 0, la);
  if (st == AN_OK)
    st = seq_copy (vm, *out, la, b, 0, lb);
  return st;
}

/* ---------------------------------------------------------------- */
/* Lists                                                              */
/* ---------------------------------------------------------------- */

an_status an_cons (an_vm *vm, an_obj car, an_obj cdr, an_obj *out)
{
  uint32_t ref;
  /* car/cdr may be the only references: keep them rooted across GC */
  if (!an_push_root (vm, car))
    return AN_E_INTERNAL;
  if (!an_push_root (vm, cdr))
  {
    an_pop_roots (vm, 1);
    return AN_E_INTERNAL;
  }
  ref = an_alloc (vm, AN_HK_PAIR, 4);
  an_pop_roots (vm, 2);
  if (ref == 0u)
    return AN_E_HEAP;
  an_heap_set (vm, ref, 0, car);
  an_heap_set (vm, ref, 2, cdr);
  *out = an_mk (AN_T_PAIR, 0, ref);
  return AN_OK;
}

an_obj an_car (const an_vm *vm, an_obj p)
{
  return an_heap_get (vm, p.v, 0);
}

an_obj an_cdr (const an_vm *vm, an_obj p)
{
  return an_heap_get (vm, p.v, 2);
}

static an_status list_tail (an_vm *vm, an_obj l, uint32_t k, an_obj *out)
{
  uint32_t i;
  /*@ loop variant k - i; */
  for (i = 0; i < k; i++)
  {
    an_status st = an_charge (vm, 1);
    if (st != AN_OK)
      return st;
    if (l.t != AN_T_PAIR)
      return AN_E_RANGE;
    l = an_cdr (vm, l);
  }
  *out = l;
  return AN_OK;
}

/* proper-list check with cycle detection; bounded by heap size */
static bool is_list (an_vm *vm, an_obj l)
{
  an_obj slow = l;
  uint32_t guard = vm->heap_words;
  /*@ loop variant guard; */
  while (guard > 0u)
  {
    guard--;
    if (l.t == AN_T_NULL)
      return true;
    if (l.t != AN_T_PAIR)
      return false;
    l = an_cdr (vm, l);
    if (l.t == AN_T_NULL)
      return true;
    if (l.t != AN_T_PAIR)
      return false;
    l = an_cdr (vm, l);
    slow = an_cdr (vm, slow);
    if (l.t == AN_T_PAIR && l.v == slow.v)
      return false;
  }
  return false;
}

/* (append a b): copy a, share b */
static an_status append2 (an_vm *vm, an_obj a, an_obj b, an_obj *out)
{
  an_obj head = an_null (), tail = an_null ();
  uint32_t guard = vm->heap_words;
  an_status st = AN_OK;

  if (a.t == AN_T_NULL)
  {
    *out = b;
    return AN_OK;
  }
  if (!an_push_root (vm, a) || !an_push_root (vm, b))
    return AN_E_INTERNAL;
  if (!an_push_root (vm, an_null ()))
  {
    an_pop_roots (vm, 2);
    return AN_E_INTERNAL;
  }
  /*@ loop variant guard; */
  while (a.t == AN_T_PAIR && guard > 0u)
  {
    an_obj cell;
    guard--;
    st = an_charge (vm, 1);
    if (st != AN_OK)
      break;
    st = an_cons (vm, an_car (vm, a), an_null (), &cell);
    if (st != AN_OK)
      break;
    if (head.t == AN_T_NULL)
    {
      head = cell;
      an_gc_root_barrier (vm, head);
      vm->roots[vm->nroots - 1u] = head;
    }
    else
      an_heap_set (vm, tail.v, 2, cell);
    tail = cell;
    a = an_cdr (vm, a);
  }
  if (st == AN_OK && a.t != AN_T_NULL)
    st = AN_E_TYPE;
  if (st == AN_OK)
  {
    an_heap_set (vm, tail.v, 2, b);
    *out = head;
  }
  an_pop_roots (vm, 3);
  return st;
}

/* ---------------------------------------------------------------- */
/* Equivalence                                                        */
/* ---------------------------------------------------------------- */

bool an_eqv (an_obj a, an_obj b)
{
  if (a.t != b.t)
    return false;
  switch (a.t)
  {
  case AN_T_NULL:
  case AN_T_NONE:
    return true;
  case AN_T_PROC:
    return a.v == b.v;
  default:
    return a.v == b.v && a.x == b.x;
  }
}

/* equal?: iterative, explicit bounded work stack */
bool an_equal (an_vm *vm, an_obj a, an_obj b, an_status *st)
{
  /* work stack lives in the VM context: keeps kernel stack frames small */
  an_obj *sa = vm->eq_a, *sb = vm->eq_b;
  uint32_t n = 0;
  sa[n] = a;
  sb[n] = b;
  n++;
  *st = AN_OK;
  /*@ loop variant (vm->budget); */
  while (n > 0u)
  {
    an_obj x, y;
    *st = an_charge (vm, 1);
    if (*st != AN_OK)
      return false;
    n--;
    x = sa[n];
    y = sb[n];
    if (x.t == AN_T_PAIR && y.t == AN_T_PAIR)
    {
      if (x.v == y.v)
        continue;
      if (n + 2u > AN_EQUAL_DEPTH)
      {
        *st = AN_E_RANGE;
        return false;
      }
      sa[n] = an_cdr (vm, x);
      sb[n] = an_cdr (vm, y);
      n++;
      sa[n] = an_car (vm, x);
      sb[n] = an_car (vm, y);
      n++;
      continue;
    }
    if (x.t == AN_T_VECTOR && y.t == AN_T_VECTOR)
    {
      uint32_t i;
      if (x.x != y.x)
        return false;
      if (x.v == y.v)
        continue;
      if (n + x.x > AN_EQUAL_DEPTH)
      {
        *st = AN_E_RANGE;
        return false;
      }
      /*@ loop variant x.x - i; */
      for (i = 0; i < x.x; i++)
      {
        sa[n] = an_heap_get (vm, x.v, 2u * i);
        sb[n] = an_heap_get (vm, y.v, 2u * i);
        n++;
      }
      continue;
    }
    if ((is_str (x) && is_str (y)) || (is_bv (x) && is_bv (y)))
    {
      uint32_t i, l = an_seq_len (vm, x);
      if (l != an_seq_len (vm, y))
        return false;
      /*@ loop variant l - i; */
      for (i = 0; i < l; i++)
        if (an_seq_byte (vm, x, i) != an_seq_byte (vm, y, i))
          return false;
      continue;
    }
    if (x.t == AN_T_BIGNUM && y.t == AN_T_BIGNUM)
    {
      if (!bn_eq (vm, x, y))
        return false;
      continue;
    }
    if (!an_eqv (x, y))
      return false;
  }
  return true;
}

static an_status make_values2 (an_vm *vm, an_obj v0, an_obj v1, an_obj *out)
{
  an_obj tail, head;
  an_status st;
  if (!an_push_root (vm, v0) || !an_push_root (vm, v1))
    return AN_E_INTERNAL;
  st = an_cons (vm, v1, an_null (), &tail);
  if (st != AN_OK)
  {
    an_pop_roots (vm, 2u);
    return st;
  }
  if (!an_push_root (vm, tail))
  {
    an_pop_roots (vm, 2u);
    return AN_E_INTERNAL;
  }
  st = an_cons (vm, v0, tail, &head);
  an_pop_roots (vm, 3u);
  if (st != AN_OK)
    return st;
  *out = an_mk (AN_T_VALUES, 0, head.v);
  return AN_OK;
}

static uint32_t bn_shl_bits (uint32_t *dst, uint32_t n, uint32_t maxn,
                             uint32_t shift, uint32_t low)
{
  uint32_t carry = low;
  uint32_t mask = (1u << (32u - shift)) - 1u;
  uint32_t i;
  for (i = 0u; i < n; i++)
  {
    uint32_t nc = dst[i] >> (32u - shift);
    dst[i] = ((dst[i] & mask) << shift) | carry;
    carry = nc;
  }
  if (carry != 0u && n < maxn)
    dst[n++] = carry;
  return n;
}

static AN_NOINLINE an_status bn_isqrt_op (an_vm *vm, an_obj ao, an_obj *out)
{
  uint32_t *buf = (uint32_t *)os_malloc ((4u * AN_BIGNUM_MAX_LIMBS + 4u)
                                         * sizeof (uint32_t));
  uint32_t *x, *s, *rem, *trial;
  bool neg = false;
  uint32_t nx, ns = 0u, nrem = 0u, ntrial;
  uint32_t total_bits, pairs, i;
  an_obj so, ro;
  an_status st;
  if (!buf)
    return AN_E_NOMEM;
  x = buf;
  s = x + AN_BIGNUM_MAX_LIMBS;
  rem = s + AN_BIGNUM_MAX_LIMBS;
  trial = rem + (AN_BIGNUM_MAX_LIMBS + 2u);
  nx = bn_read_mag (vm, ao, x, &neg);
  if (neg && nx > 0u)
  {
    st = AN_E_RANGE;
    goto done;
  }
  if (nx == 0u)
  {
    st = make_values2 (vm, an_int (0), an_int (0), out);
    goto done;
  }
  an_memset (s, 0, AN_BIGNUM_MAX_LIMBS * sizeof (uint32_t));
  an_memset (rem, 0, (AN_BIGNUM_MAX_LIMBS + 2u) * sizeof (uint32_t));
  {
    uint32_t top = x[nx - 1u];
    uint32_t b = 0u;
    while (top > 0u)
    {
      top >>= 1;
      b++;
    }
    total_bits = (nx - 1u) * 32u + b;
  }
  pairs = (total_bits + 1u) >> 1;
  for (i = pairs; i > 0u; i--)
  {
    uint32_t bpos = (i - 1u) * 2u;
    uint32_t widx = bpos >> 5;
    uint32_t boff = bpos & 31u;
    uint32_t pair = (x[widx] >> boff) & 3u;
    nrem = bn_shl_bits (rem, nrem, AN_BIGNUM_MAX_LIMBS + 2u, 2u, pair);
    /* trial = (s << 2) | 1 */
    for (uint32_t j = 0u; j < ns; j++)
      trial[j] = s[j];
    ntrial = bn_shl_bits (trial, ns, AN_BIGNUM_MAX_LIMBS + 2u, 2u, 1u);
    if (bn_cmp_mag_arr (rem, nrem, trial, ntrial) >= 0)
    {
      nrem = bn_sub_mag (rem, nrem, trial, ntrial, rem);
      ns = bn_shl_bits (s, ns, AN_BIGNUM_MAX_LIMBS, 1u, 1u);
    }
    else
    {
      ns = bn_shl_bits (s, ns, AN_BIGNUM_MAX_LIMBS, 1u, 0u);
    }
  }
  st = bn_make (vm, false, s, ns, &so);
  if (st != AN_OK)
    goto done;
  if (!an_push_root (vm, so))
  {
    st = AN_E_INTERNAL;
    goto done;
  }
  st = bn_make (vm, false, rem, nrem, &ro);
  an_pop_roots (vm, 1u);
  if (st != AN_OK)
    goto done;
  st = make_values2 (vm, so, ro, out);
done:
  os_free (buf);
  return st;
}

#if !defined(AN_NO_FLOAT)
static AN_NOINLINE an_status prim_rationalize (an_vm *vm, an_obj a, an_obj b,
                                               bool xo, an_obj *out)
{
  num xa, xb;
  double x, y, d, lo, hi;
  bool both_exact, neg = false;
  uint32_t iter;
  int64_t p0 = 0, q0 = 1, p1 = 1, q1 = 0, p, q;
  if (a.t == AN_T_BIGNUM)
  {
    xa.k = NK_REAL;
    xa.r = bn_to_double (vm, a);
    both_exact = false;
  }
  else
  {
    if (!to_num (a, &xa))
      return AN_E_TYPE;
    both_exact = (xa.k != NK_REAL);
  }
  if (b.t == AN_T_BIGNUM)
  {
    xb.k = NK_REAL;
    xb.r = bn_to_double (vm, b);
    both_exact = false;
  }
  else
  {
    if (!to_num (b, &xb))
      return AN_E_TYPE;
    both_exact = both_exact && (xb.k != NK_REAL);
  }
  x = (xa.k == NK_REAL) ? xa.r : num_to_double (&xa);
  y = (xb.k == NK_REAL) ? xb.r : num_to_double (&xb);
  if (x != x || y != y)
  {
    *out = an_real (0.0 / 0.0);
    return AN_OK;
  }
  if (y - y != 0.0)
  {
    *out = an_real ((x - x != 0.0) ? (0.0 / 0.0) : 0.0);
    return AN_OK;
  }
  if (x - x != 0.0)
  {
    *out = an_real (x);
    return AN_OK;
  }
  d = (y < 0.0) ? -y : y;
  lo = x - d;
  hi = x + d;
  if (lo <= 0.0 && 0.0 <= hi)
  {
    *out = both_exact ? an_int (0) : an_real (0.0);
    return AN_OK;
  }
  if (hi < 0.0)
  {
    double t = lo;
    lo = -hi;
    hi = -t;
    neg = true;
  }
  /* Bounded continued-fraction simplest rational in [lo, hi] (0 < lo <= hi). */
  p = 0;
  q = 1;
  for (iter = 0u; iter < 64u; iter++)
  {
    double flo = dfloor (lo);
    double fhi = dfloor (hi);
    double a_cf;
    int64_t k;
    if (flo == lo || flo < fhi)
    {
      a_cf = (flo == lo) ? flo : flo + 1.0;
      if (a_cf > 9.0e15)
        break;
      k = (int64_t)a_cf;
      p = k * p1 + p0;
      q = k * q1 + q0;
      break;
    }
    if (flo > 9.0e15)
      break;
    k = (int64_t)flo;
    {
      int64_t np = k * p1 + p0;
      int64_t nq = k * q1 + q0;
      double rlo = lo - flo;
      double rhi = hi - flo;
      p0 = p1;
      q0 = q1;
      p1 = np;
      q1 = nq;
      p = p1;
      q = q1;
      if (rlo == 0.0 || rhi == 0.0)
        break;
      lo = 1.0 / rhi;
      hi = 1.0 / rlo;
    }
  }
  if (q == 0)
  {
    *out = an_real (neg ? -x : x);
    return AN_OK;
  }
  if (neg)
    p = -p;
  if (both_exact)
    return make_exact (vm, p, q, q != 1, xo, out);
  *out = an_real ((double)p / (double)q);
  return AN_OK;
}
#endif

/* ---------------------------------------------------------------- */
/* Dispatch                                                           */
/* ---------------------------------------------------------------- */

bool an_prim_implemented (uint16_t pn)
{
  if (pn >= AN_HELPER_BASE && pn < AN_HELPER_BASE + 64u)
    return an_helper_implemented (pn);
  switch (pn)
  {
  case 0:
  case 1:
  case 2:
  case 3:
  case 4:
  case 5:
  case 8:
  case 9:
  case 10:
  case 11:
  case 12:
  case 13:
  case 14:
  case 16:
  case 17:
  case 20:
  case 21:
  case 22:
  case 23:
  case 24:
  case 25:
  case 31:
  case 32:
  case 33:
  case 37:
  case 40:
  case 41:
  case 46:
  case 52: /* read-error? */
  case 53: /* file-error? */
  case 55:
  case 56:
  case 57:
  case 58:
  case 59:
  case 60:
  case 61:
  case 62:
  case 63:
  case 64:
  case 65:
  case 66:
  case 67:
  case 68:
  case 69:
  case 71:
  case 72:
  case 73:
  case 74:
  case 75:
  case 76:
  case 77:
  case 78:
  case 80:
  case 81: /* floor/ */
  case 82:
  case 83:
  case 84:
  case 86:
  case 87:
  case 88: /* truncate/ */
  case 89:
  case 90:
  case 91:
  case 92:
  case 93:
  case 94:
  case 95:
  case 96:
  case 97:
  case 98:
  case 99:
  case 100:
  case 101:
  case 102:
  case 104: /* exact-integer-sqrt */
  case 105:
  case 108:
  case 109: /* string */
  case 110:
  case 111:
  case 112:
  case 113:
  case 114:
  case 115:
  case 116:
  case 117:
  case 118:
    return true;
  case 48:  /* %error */
  case 49:  /* error-object? */
  case 50:  /* error-object-message */
  case 51:  /* error-object-irritants */
  case 192: /* set-car! */
  case 193: /* set-cdr! */
  case 194: /* make-vector */
  case 195: /* vector-ref */
  case 196: /* vector-set! */
  case 197: /* vector-length */
  case 198: /* vector? */
  case 202: /* exact */
  case 204: /* char->integer */
  case 205: /* integer->char */
#if AN_FEAT_TIME
  case 264: /* current-jiffy */
  case 265: /* jiffies-per-second */
  case 266: /* current-second */
#endif
#if !defined(AN_NO_FLOAT)
  case 267: /* sin */
  case 268: /* cos */
  case 269: /* tan */
  case 270: /* asin */
  case 271: /* acos */
  case 272: /* %atan1 */
  case 273: /* %atan2 */
  case 274: /* exp */
  case 275: /* %log1 */
#if AN_FEAT_COMPLEX
  case 276: /* make-rectangular */
  case 277: /* make-polar */
  case 278: /* real-part */
  case 279: /* imag-part */
  case 280: /* magnitude */
  case 281: /* angle */
#endif
#endif
  case 282: /* bitwise-and */
  case 283: /* bitwise-ior */
  case 284: /* bitwise-xor */
  case 285: /* bitwise-not */
  case 286: /* arithmetic-shift */
  case 287: /* %make-read-error */
  case 288: /* symbol->string */
  case 289: /* string->symbol */
    return true;
  case 199: /* %values */
    return true;
#if !defined(AN_KERNEL)
  case 200: /* call-with-values */
  case 201: /* %guard */
  case 206: /* actor-spawn */
  case 207: /* actor-self */
  case 208: /* actor-send! */
  case 209: /* actor-recv! */
  case 210: /* actor-yield! */
  case 211: /* actor-watch-irq! */
  case 212: /* %file-open */
  case 213: /* %file-close */
  case 214: /* %file-read */
  case 215: /* %file-write */
  case 216: /* file-exists? */
  case 217: /* delete-file */
  case 218: /* sock-connect */
  case 219: /* sock-listen */
  case 220: /* sock-accept */
  case 221: /* sock-recv */
  case 222: /* sock-send */
  case 223: /* sock-close */
  case 224: /* pwm-set! */
  case 225: /* adc-read */
  case 226: /* uart-write! */
  case 227: /* uart-read */
  case 228: /* wdt-init! */
  case 229: /* wdt-feed! */
  case 230: /* wifi-connect! */
  case 231: /* wifi-disconnect! */
  case 232: /* wifi-status */
  case 233: /* link-send! */
  case 234: /* link-recv */
  case 235: /* sock-connect-tls */
  case 290: /* random-bytes */
  case 291: /* random-integer */
  case 292: /* nvs-get */
  case 293: /* nvs-set! */
  case 294: /* nvs-delete! */
  case 295: /* uptime-ms */
  case 296: /* sched-me-to-os! */
    return true;
#endif
#if !defined(AN_NO_FLOAT)
  case 203: /* inexact */
    return true;
#endif
#if !defined(AN_KERNEL)
  case 6:   /* display */
  case 7:   /* apply */
  case 18:  /* for-each */
  case 19:  /* map */
  case 26:  /* usleep */
  case 27:  /* device-configure! */
  case 28:  /* gpio-set! */
  case 29:  /* gpio-toggle! */
  case 30:  /* get-board-id */
  case 34:  /* read-char */
  case 35:  /* read-string */
  case 36:  /* read-line */
  case 38:  /* i2c-read-byte! */
  case 39:  /* i2c-write-byte! */
  case 42:  /* spi-transceive! */
  case 43:  /* i2c-read-list! */
  case 44:  /* i2c-write-list! */
  case 45:  /* with-exception-handler */
  case 70:  /* i2c-read-bytevector! */
  case 79:  /* i2c-write-bytevector! */
  case 106: /* gpio-get */
  case 107: /* vm-reset! */
    return true;
#endif
#if !defined(AN_NO_FLOAT)
  case 85:  /* rationalize */
  case 103: /* sqrt */
    return true;
#endif
#if !defined(AN_KERNEL)
  case 47: /* raise-continuable */
  case 54: /* dynamic-wind */
    return true;
#endif
#if AN_FEAT_PORTS
  case 236: /* eof-object */
  case 237: /* eof-object? */
  case 238: /* port? */
  case 239: /* input-port? */
  case 240: /* output-port? */
  case 241: /* textual-port? */
  case 242: /* binary-port? */
  case 243: /* input-port-open? */
  case 244: /* output-port-open? */
  case 245: /* current-input-port */
  case 246: /* current-output-port */
  case 247: /* current-error-port */
  case 248: /* open-input-string */
  case 249: /* open-output-string */
  case 250: /* get-output-string */
  case 251: /* open-input-bytevector */
  case 252: /* open-output-bytevector */
  case 253: /* get-output-bytevector */
  case 254: /* %open-file-port */
  case 255: /* close-port */
  case 256: /* %port-read-char */
  case 257: /* %port-peek-char */
  case 258: /* %port-write-char */
  case 259: /* %port-write-string */
  case 260: /* %port-read-u8 */
  case 261: /* %port-peek-u8 */
  case 262: /* %port-write-u8 */
  case 263: /* %port-write-bytevector */
    return true;
#endif
  default:
    return false;
  }
}

static an_obj type_pred (an_obj o, uint8_t t)
{
  return an_bool (o.t == t);
}

#if !defined(AN_KERNEL)
/* Allocate the optional CA PEM buffer from the OS pool so even if GCC inlines
 * this helper into an_prim_call, MCU thread stacks stay small. */
#if !defined(AN_KERNEL)
static AN_NOINLINE an_status prim_random_bytes (an_vm *vm, an_obj a,
                                                an_obj *out)
{
  uint8_t buf[512];
  int32_t n, rc;
  uint32_t i;
  an_status st;
  if (a.t != AN_T_INT)
    return AN_E_TYPE;
  n = an_int_val (a);
  if (n < 0 || n > (int32_t)sizeof (buf))
    return AN_E_RANGE;
  rc = os_random (buf, (size_t)n);
  if (rc == AN_VOS_ENOTSUP)
    return AN_E_UNSUPPORTED;
  if (rc != AN_VOS_OK)
  {
    *out = an_false ();
    return AN_OK;
  }
  st = an_charge (vm, (uint32_t)n);
  if (st == AN_OK)
    st = an_new_bytes (vm, AN_T_MBV, (uint32_t)n, out);
  if (st != AN_OK)
    return st;
  for (i = 0u; i < (uint32_t)n; i++)
    an_heap_set_byte (vm, out->v, i, buf[i]);
  return AN_OK;
}

static AN_NOINLINE an_status prim_random_integer (an_vm *vm, an_obj a,
                                                  an_obj *out)
{
  uint32_t bound, lim, r;
  uint8_t raw[4];
  int32_t rc;
  (void)vm;
  if (a.t != AN_T_INT)
    return AN_E_TYPE;
  if (an_int_val (a) <= 0)
    return AN_E_RANGE;
  bound = (uint32_t)an_int_val (a);
  lim = (0xFFFFFFFFu - (0xFFFFFFFFu % bound));
  for (;;)
  {
    rc = os_random (raw, sizeof (raw));
    if (rc == AN_VOS_ENOTSUP)
      return AN_E_UNSUPPORTED;
    if (rc != AN_VOS_OK)
      return AN_E_INTERNAL;
    r = ((uint32_t)raw[0] << 24u) | ((uint32_t)raw[1] << 16u)
        | ((uint32_t)raw[2] << 8u) | (uint32_t)raw[3];
    if (r < lim || bound == 1u)
    {
      *out = an_int ((int32_t)(r % bound));
      return AN_OK;
    }
  }
}

static AN_NOINLINE an_status prim_nvs_get (an_vm *vm, an_obj a, an_obj *out)
{
  char key[33];
  uint8_t buf[512];
  uint32_t klen, i;
  int32_t n;
  an_status st;
  if (!is_str (a))
    return AN_E_TYPE;
  klen = an_seq_len (vm, a);
  if (klen == 0u || klen > 32u)
    return AN_E_RANGE;
  for (i = 0u; i < klen; i++)
    key[i] = (char)an_seq_byte (vm, a, i);
  key[klen] = '\0';
  n = os_nvs_get (key, buf, sizeof (buf));
  if (n == AN_VOS_ENOTSUP)
    return AN_E_UNSUPPORTED;
  if (n < 0)
  {
    *out = an_false ();
    return AN_OK;
  }
  st = an_charge (vm, (uint32_t)n);
  if (st == AN_OK)
    st = an_new_bytes (vm, AN_T_MBV, (uint32_t)n, out);
  if (st != AN_OK)
    return st;
  for (i = 0u; i < (uint32_t)n; i++)
    an_heap_set_byte (vm, out->v, i, buf[i]);
  return AN_OK;
}

static AN_NOINLINE an_status prim_nvs_set (an_vm *vm, an_obj a, an_obj b,
                                           an_obj *out)
{
  char key[33];
  uint8_t buf[512];
  uint32_t klen, dlen, i;
  int32_t rc;
  if (!is_str (a) || (!is_str (b) && !is_bv (b)))
    return AN_E_TYPE;
  klen = an_seq_len (vm, a);
  dlen = an_seq_len (vm, b);
  if (klen == 0u || klen > 32u || dlen > (uint32_t)sizeof (buf))
    return AN_E_RANGE;
  for (i = 0u; i < klen; i++)
    key[i] = (char)an_seq_byte (vm, a, i);
  key[klen] = '\0';
  for (i = 0u; i < dlen; i++)
    buf[i] = an_seq_byte (vm, b, i);
  rc = os_nvs_set (key, buf, (size_t)dlen);
  if (rc == AN_VOS_ENOTSUP)
    return AN_E_UNSUPPORTED;
  *out = an_bool (rc == AN_VOS_OK);
  return AN_OK;
}

static AN_NOINLINE an_status prim_nvs_del (an_vm *vm, an_obj a, an_obj *out)
{
  char key[33];
  uint32_t klen, i;
  int32_t rc;
  if (!is_str (a))
    return AN_E_TYPE;
  klen = an_seq_len (vm, a);
  if (klen == 0u || klen > 32u)
    return AN_E_RANGE;
  for (i = 0u; i < klen; i++)
    key[i] = (char)an_seq_byte (vm, a, i);
  key[klen] = '\0';
  rc = os_nvs_del (key);
  if (rc == AN_VOS_ENOTSUP)
    return AN_E_UNSUPPORTED;
  *out = an_bool (rc == AN_VOS_OK);
  return AN_OK;
}
#endif

static an_status prim_sock_connect_tls (an_vm *vm, an_obj a, an_obj b, an_obj c,
                                        an_obj *out)
{
  char host[256];
  char *ca_buf = NULL;
  const char *ca_pem = NULL;
  uint32_t len, i;
  int32_t rc;
  if (!is_str (a) || b.t != AN_T_INT || (!is_str (c) && c.t != AN_T_BOOL))
    return AN_E_TYPE;
  if (c.t == AN_T_BOOL && c.v != 0u)
    return AN_E_TYPE;
  if (an_int_val (b) < 1 || an_int_val (b) > 65535)
    return AN_E_RANGE;
  len = an_seq_len (vm, a);
  if (len == 0u || len >= sizeof (host))
    return AN_E_RANGE;
  for (i = 0u; i < len; i++)
    host[i] = (char)an_seq_byte (vm, a, i);
  host[len] = '\0';
  if (is_str (c))
  {
    uint32_t clen = an_seq_len (vm, c);
    if (clen > 4096u)
      return AN_E_RANGE;
    if (clen > 0u)
    {
      ca_buf = (char *)os_malloc ((size_t)clen + 1u);
      if (!ca_buf)
        return AN_E_NOMEM;
      for (i = 0u; i < clen; i++)
        ca_buf[i] = (char)an_seq_byte (vm, c, i);
      ca_buf[clen] = '\0';
      ca_pem = ca_buf;
    }
  }
  rc = os_sock_connect_tls (host, (uint16_t)an_int_val (b), ca_pem);
  if (ca_buf)
    os_free (ca_buf);
  if (rc == AN_VOS_ENOTSUP)
    return AN_E_UNSUPPORTED;
  *out = (rc >= 0) ? an_int (rc) : an_false ();
  return AN_OK;
}
#endif

/* Run primitive pn on args[0..arity).  Arguments stay on the stack (and
 * therefore rooted) until the caller pops them. */
an_status an_prim_call (an_vm *vm, uint16_t pn, const an_obj *args, an_obj *out)
{
  an_obj a = args[0], b = args[1], c = args[2];
  an_status st = AN_OK;
  const bool xo = (vm->prog->tier == AN_TIER_KERNEL);
  int cmp;
  bool unord;
  num x;

  *out = an_unspec ();
  switch (pn)
  {
  case 2:
    return arith (vm, AR_ADD, a, b, xo, out);
  case 3:
    return arith (vm, AR_SUB, a, b, xo, out);
  case 4:
    return arith (vm, AR_MUL, a, b, xo, out);
  case 5:
    return arith (vm, AR_DIV, a, b, xo, out);
#if !defined(AN_KERNEL)
  case 6:
    st = an_display (vm, a);
    *out = an_unspec ();
    return st;
#endif
  case 8:
    *out = an_bool (an_is_false (a));
    return AN_OK;
  case 9:
  case 10:
  case 11:
  case 12:
  case 13:
    st = compare (vm, a, b, &cmp, &unord);
    if (st != AN_OK)
      return st;
    if (unord)
      *out = an_false ();
    else
      switch (pn)
      {
      case 9:
        *out = an_bool (cmp == 0);
        break;
      case 10:
        *out = an_bool (cmp < 0);
        break;
      case 11:
        *out = an_bool (cmp > 0);
        break;
      case 12:
        *out = an_bool (cmp <= 0);
        break;
      default:
        *out = an_bool (cmp >= 0);
        break;
      }
    return AN_OK;
  case 16:
    return int_div (vm, IQ_MODULO, a, b, xo, out);
  case 17:
    return int_div (vm, IQ_REMAINDER, a, b, xo, out);
  case 20:
  {
    uint32_t k;
    an_obj t;
    if (b.t != AN_T_INT || an_int_val (b) < 0)
      return AN_E_RANGE;
    k = (uint32_t)an_int_val (b);
    st = list_tail (vm, a, k, &t);
    if (st != AN_OK)
      return st;
    if (t.t != AN_T_PAIR)
      return AN_E_RANGE;
    *out = an_car (vm, t);
    return AN_OK;
  }
  case 21:
  {
    uint32_t k;
    an_obj t;
    if (b.t != AN_T_INT || an_int_val (b) < 0)
      return AN_E_RANGE;
    k = (uint32_t)an_int_val (b);
    st = list_tail (vm, a, k, &t);
    if (st != AN_OK)
      return st;
    if (t.t != AN_T_PAIR)
      return AN_E_RANGE;
    an_heap_set (vm, t.v, 0, c);
    return AN_OK;
  }
  case 22:
    return append2 (vm, a, b, out);
  case 23:
  case 24:
    if (a.t == AN_T_BIGNUM && b.t == AN_T_BIGNUM)
      *out = an_bool (bn_eq (vm, a, b));
    else
      *out = an_bool (an_eqv (a, b));
    return AN_OK;
  case 25:
    *out = an_bool (an_equal (vm, a, b, &st));
    return st;
#if !defined(AN_KERNEL)
  case 26: /* usleep */
  {
    int32_t rc;
    if (a.t != AN_T_INT)
      return AN_E_TYPE;
    if (an_int_val (a) < 0)
      return AN_E_RANGE;
    rc = os_sleep_us ((uint32_t)an_int_val (a));
    if (rc == AN_VOS_ENOTSUP)
      return AN_E_UNSUPPORTED;
    if (rc != AN_VOS_OK)
      return AN_E_RANGE;
    *out = an_unspec ();
    return AN_OK;
  }
  case 27: /* device-configure! (packed = (pin << 8) | flags) */
  {
    int32_t packed, rc;
    if (a.t != AN_T_INT)
      return AN_E_TYPE;
    packed = an_int_val (a);
    if (packed < 0)
      return AN_E_RANGE;
    rc = os_gpio_configure ((uint32_t)packed >> 8, (uint32_t)packed & 0xFFu);
    if (rc == AN_VOS_ENOTSUP)
      return AN_E_UNSUPPORTED;
    *out = an_bool (rc == AN_VOS_OK);
    return AN_OK;
  }
  case 28: /* gpio-set! (pin val) */
  {
    int32_t rc;
    bool high;
    if (a.t != AN_T_INT)
      return AN_E_TYPE;
    if (an_int_val (a) < 0)
      return AN_E_RANGE;
    if (b.t == AN_T_BOOL)
      high = (b.v != 0u);
    else if (b.t == AN_T_INT)
      high = (an_int_val (b) != 0);
    else
      return AN_E_TYPE;
    rc = os_gpio_set ((uint32_t)an_int_val (a), high);
    if (rc == AN_VOS_ENOTSUP)
      return AN_E_UNSUPPORTED;
    *out = an_bool (rc == AN_VOS_OK);
    return AN_OK;
  }
  case 29: /* gpio-toggle! (pin) */
  {
    int32_t rc;
    if (a.t != AN_T_INT)
      return AN_E_TYPE;
    if (an_int_val (a) < 0)
      return AN_E_RANGE;
    rc = os_gpio_toggle ((uint32_t)an_int_val (a));
    if (rc == AN_VOS_ENOTSUP)
      return AN_E_UNSUPPORTED;
    *out = an_bool (rc == AN_VOS_OK);
    return AN_OK;
  }
  case 38: /* i2c-read-byte! (bus addr reg) */
  {
    uint8_t val = 0u;
    int32_t rc;
    if (a.t != AN_T_INT || b.t != AN_T_INT || c.t != AN_T_INT)
      return AN_E_TYPE;
    if (an_int_val (a) < 0 || an_int_val (b) < 0 || an_int_val (b) > 0x7F
        || an_int_val (c) < 0 || an_int_val (c) > 0xFF)
      return AN_E_RANGE;
    rc = os_i2c_read_reg ((uint32_t)an_int_val (a), (uint8_t)an_int_val (b),
                          (uint8_t)an_int_val (c), &val);
    if (rc == AN_VOS_ENOTSUP)
      return AN_E_UNSUPPORTED;
    *out = (rc == AN_VOS_OK) ? an_int ((int32_t)val) : an_false ();
    return AN_OK;
  }
  case 39: /* i2c-write-byte! (bus addr reg val) */
  {
    an_obj d = args[3];
    int32_t rc;
    if (a.t != AN_T_INT || b.t != AN_T_INT || c.t != AN_T_INT
        || d.t != AN_T_INT)
      return AN_E_TYPE;
    if (an_int_val (a) < 0 || an_int_val (b) < 0 || an_int_val (b) > 0x7F
        || an_int_val (c) < 0 || an_int_val (c) > 0xFF || an_int_val (d) < 0
        || an_int_val (d) > 0xFF)
      return AN_E_RANGE;
    rc = os_i2c_write_reg ((uint32_t)an_int_val (a), (uint8_t)an_int_val (b),
                           (uint8_t)an_int_val (c), (uint8_t)an_int_val (d));
    if (rc == AN_VOS_ENOTSUP)
      return AN_E_UNSUPPORTED;
    *out = an_bool (rc == AN_VOS_OK);
    return AN_OK;
  }
  case 42: /* spi-transceive! (bus cs-pin tx-bv rx-len) */
  {
    an_obj d = args[3];
    uint8_t tx_buf[256];
    uint8_t rx_buf[256];
    int32_t cs_pin = -1;
    uint32_t tx_len, rx_len, i;
    int32_t rc;
    if (a.t != AN_T_INT || !is_bv (c) || d.t != AN_T_INT)
      return AN_E_TYPE;
    if (b.t == AN_T_BOOL && b.v == 0u)
      cs_pin = -1;
    else if (b.t == AN_T_INT && an_int_val (b) >= 0)
      cs_pin = an_int_val (b);
    else if (b.t == AN_T_INT)
      return AN_E_RANGE;
    else
      return AN_E_TYPE;
    if (an_int_val (a) < 0 || an_int_val (d) < 0 || an_int_val (d) > 256)
      return AN_E_RANGE;
    tx_len = an_seq_len (vm, c);
    if (tx_len > 256u)
      return AN_E_RANGE;
    rx_len = (uint32_t)an_int_val (d);
    for (i = 0u; i < tx_len; i++)
      tx_buf[i] = an_seq_byte (vm, c, i);
    rc = os_spi_transceive ((uint32_t)an_int_val (a), cs_pin, tx_buf, tx_len,
                            rx_buf, rx_len);
    if (rc == AN_VOS_ENOTSUP)
      return AN_E_UNSUPPORTED;
    if (rc != AN_VOS_OK)
    {
      *out = an_false ();
      return AN_OK;
    }
    st = an_charge (vm, rx_len);
    if (st == AN_OK)
      st = an_new_bytes (vm, AN_T_MBV, rx_len, out);
    if (st != AN_OK)
      return st;
    for (i = 0u; i < rx_len; i++)
      an_heap_set_byte (vm, out->v, i, rx_buf[i]);
    return AN_OK;
  }
  case 43: /* i2c-read-list! (bus addr len) */
  {
    uint8_t buf[256];
    uint32_t len, i;
    int32_t rc;
    an_obj lst = an_null ();
    if (a.t != AN_T_INT || b.t != AN_T_INT || c.t != AN_T_INT)
      return AN_E_TYPE;
    if (an_int_val (a) < 0 || an_int_val (b) < 0 || an_int_val (b) > 0x7F
        || an_int_val (c) < 0 || an_int_val (c) > 256)
      return AN_E_RANGE;
    len = (uint32_t)an_int_val (c);
    rc = os_i2c_read ((uint32_t)an_int_val (a), (uint8_t)an_int_val (b), buf,
                      len);
    if (rc == AN_VOS_ENOTSUP)
      return AN_E_UNSUPPORTED;
    if (rc != AN_VOS_OK)
    {
      *out = an_false ();
      return AN_OK;
    }
    st = an_charge (vm, len);
    if (st != AN_OK)
      return st;
    if (!an_push_root (vm, lst))
      return AN_E_INTERNAL;
    for (i = len; i > 0u; i--)
    {
      an_obj node;
      st = an_cons (vm, an_int ((int32_t)buf[i - 1u]), lst, &node);
      if (st != AN_OK)
      {
        an_pop_roots (vm, 1);
        return st;
      }
      lst = node;
      an_gc_root_barrier (vm, lst);
      vm->roots[vm->nroots - 1u] = lst;
    }
    an_pop_roots (vm, 1);
    *out = lst;
    return AN_OK;
  }
  case 44: /* i2c-write-list! (bus addr byte-list) */
  {
    uint8_t buf[256];
    uint32_t len = 0u;
    an_obj cur = c;
    int32_t rc;
    if (a.t != AN_T_INT || b.t != AN_T_INT)
      return AN_E_TYPE;
    if (an_int_val (a) < 0 || an_int_val (b) < 0 || an_int_val (b) > 0x7F)
      return AN_E_RANGE;
    while (cur.t == AN_T_PAIR)
    {
      an_obj hd = an_car (vm, cur);
      if (len >= 256u)
        return AN_E_RANGE;
      if (hd.t != AN_T_INT)
        return AN_E_TYPE;
      if (an_int_val (hd) < 0 || an_int_val (hd) > 0xFF)
        return AN_E_RANGE;
      buf[len++] = (uint8_t)an_int_val (hd);
      cur = an_cdr (vm, cur);
    }
    if (cur.t != AN_T_NULL)
      return AN_E_TYPE;
    rc = os_i2c_write ((uint32_t)an_int_val (a), (uint8_t)an_int_val (b), buf,
                       len);
    if (rc == AN_VOS_ENOTSUP)
      return AN_E_UNSUPPORTED;
    *out = an_bool (rc == AN_VOS_OK);
    return AN_OK;
  }
  case 70: /* i2c-read-bytevector! (bus addr len) */
  {
    uint8_t buf[256];
    uint32_t len, i;
    int32_t rc;
    if (a.t != AN_T_INT || b.t != AN_T_INT || c.t != AN_T_INT)
      return AN_E_TYPE;
    if (an_int_val (a) < 0 || an_int_val (b) < 0 || an_int_val (b) > 0x7F
        || an_int_val (c) < 0 || an_int_val (c) > 256)
      return AN_E_RANGE;
    len = (uint32_t)an_int_val (c);
    rc = os_i2c_read ((uint32_t)an_int_val (a), (uint8_t)an_int_val (b), buf,
                      len);
    if (rc == AN_VOS_ENOTSUP)
      return AN_E_UNSUPPORTED;
    if (rc != AN_VOS_OK)
    {
      *out = an_false ();
      return AN_OK;
    }
    st = an_charge (vm, len);
    if (st == AN_OK)
      st = an_new_bytes (vm, AN_T_MBV, len, out);
    if (st != AN_OK)
      return st;
    for (i = 0u; i < len; i++)
      an_heap_set_byte (vm, out->v, i, buf[i]);
    return AN_OK;
  }
  case 79: /* i2c-write-bytevector! (bus addr bv) */
  {
    uint8_t buf[256];
    uint32_t len, i;
    int32_t rc;
    if (a.t != AN_T_INT || b.t != AN_T_INT || !is_bv (c))
      return AN_E_TYPE;
    if (an_int_val (a) < 0 || an_int_val (b) < 0 || an_int_val (b) > 0x7F)
      return AN_E_RANGE;
    len = an_seq_len (vm, c);
    if (len > 256u)
      return AN_E_RANGE;
    for (i = 0u; i < len; i++)
      buf[i] = an_seq_byte (vm, c, i);
    rc = os_i2c_write ((uint32_t)an_int_val (a), (uint8_t)an_int_val (b), buf,
                       len);
    if (rc == AN_VOS_ENOTSUP)
      return AN_E_UNSUPPORTED;
    *out = an_bool (rc == AN_VOS_OK);
    return AN_OK;
  }
  case 106: /* gpio-get (pin) */
  {
    int32_t rc;
    if (a.t != AN_T_INT)
      return AN_E_TYPE;
    if (an_int_val (a) < 0)
      return AN_E_RANGE;
    rc = os_gpio_get ((uint32_t)an_int_val (a));
    if (rc == AN_VOS_ENOTSUP)
      return AN_E_UNSUPPORTED;
    if (rc < 0)
      return AN_E_RANGE;
    *out = an_bool (rc != 0);
    return AN_OK;
  }
  case 107: /* vm-reset! () */
  {
    int32_t rc = os_reset ();
    if (rc == AN_VOS_ENOTSUP)
      return AN_E_UNSUPPORTED;
    *out = an_unspec ();
    return AN_OK;
  }
  case 212: /* %file-open (path mode) */
  {
    char path[256];
    uint32_t len, i;
    int32_t rc;
    if (!is_str (a) || b.t != AN_T_INT)
      return AN_E_TYPE;
    len = an_seq_len (vm, a);
    if (len == 0u || len >= sizeof (path))
      return AN_E_RANGE;
    for (i = 0u; i < len; i++)
      path[i] = (char)an_seq_byte (vm, a, i);
    path[len] = '\0';
    if (an_int_val (b) < 0)
      return AN_E_RANGE;
    rc = os_file_open (path, (uint32_t)an_int_val (b));
    if (rc == AN_VOS_ENOTSUP)
      return AN_E_UNSUPPORTED;
    *out = (rc >= 0) ? an_int (rc) : an_false ();
    return AN_OK;
  }
  case 213: /* %file-close (fd) */
  {
    int32_t rc;
    if (a.t != AN_T_INT)
      return AN_E_TYPE;
    rc = os_file_close (an_int_val (a));
    if (rc == AN_VOS_ENOTSUP)
      return AN_E_UNSUPPORTED;
    *out = an_bool (rc == AN_VOS_OK);
    return AN_OK;
  }
  case 214: /* %file-read (fd max-len) */
  {
    uint8_t buf[512];
    uint32_t want, i;
    int32_t n;
    if (a.t != AN_T_INT || b.t != AN_T_INT)
      return AN_E_TYPE;
    if (an_int_val (b) < 0 || an_int_val (b) > (int32_t)sizeof (buf))
      return AN_E_RANGE;
    want = (uint32_t)an_int_val (b);
    n = os_file_read (an_int_val (a), buf, want);
    if (n == AN_VOS_ENOTSUP)
      return AN_E_UNSUPPORTED;
    if (n < 0)
    {
      *out = an_false ();
      return AN_OK;
    }
    st = an_charge (vm, (uint32_t)n);
    if (st == AN_OK)
      st = an_new_bytes (vm, AN_T_MBV, (uint32_t)n, out);
    if (st != AN_OK)
      return st;
    for (i = 0u; i < (uint32_t)n; i++)
      an_heap_set_byte (vm, out->v, i, buf[i]);
    return AN_OK;
  }
  case 215: /* %file-write (fd data) */
  {
    uint8_t buf[512];
    uint32_t len, i;
    int32_t n;
    if (a.t != AN_T_INT || (!is_str (b) && !is_bv (b)))
      return AN_E_TYPE;
    len = an_seq_len (vm, b);
    if (len > (uint32_t)sizeof (buf))
      len = (uint32_t)sizeof (buf);
    for (i = 0u; i < len; i++)
      buf[i] = an_seq_byte (vm, b, i);
    n = os_file_write (an_int_val (a), buf, len);
    if (n == AN_VOS_ENOTSUP)
      return AN_E_UNSUPPORTED;
    *out = (n >= 0) ? an_int (n) : an_false ();
    return AN_OK;
  }
  case 216: /* file-exists? (path) */
  {
    char path[256];
    uint32_t len, i;
    int32_t rc;
    if (!is_str (a))
      return AN_E_TYPE;
    len = an_seq_len (vm, a);
    if (len == 0u || len >= sizeof (path))
      return AN_E_RANGE;
    for (i = 0u; i < len; i++)
      path[i] = (char)an_seq_byte (vm, a, i);
    path[len] = '\0';
    rc = os_file_exists (path);
    if (rc == AN_VOS_ENOTSUP)
      return AN_E_UNSUPPORTED;
    *out = an_bool (rc > 0);
    return AN_OK;
  }
  case 217: /* delete-file (path) */
  {
    char path[256];
    uint32_t len, i;
    int32_t rc;
    if (!is_str (a))
      return AN_E_TYPE;
    len = an_seq_len (vm, a);
    if (len == 0u || len >= sizeof (path))
      return AN_E_RANGE;
    for (i = 0u; i < len; i++)
      path[i] = (char)an_seq_byte (vm, a, i);
    path[len] = '\0';
    rc = os_file_delete (path);
    if (rc == AN_VOS_ENOTSUP)
      return AN_E_UNSUPPORTED;
    *out = an_bool (rc == AN_VOS_OK);
    return AN_OK;
  }
  case 218: /* sock-connect (host port) */
  {
    char host[256];
    uint32_t len, i;
    int32_t rc;
    if (!is_str (a) || b.t != AN_T_INT)
      return AN_E_TYPE;
    if (an_int_val (b) < 1 || an_int_val (b) > 65535)
      return AN_E_RANGE;
    len = an_seq_len (vm, a);
    if (len == 0u || len >= sizeof (host))
      return AN_E_RANGE;
    for (i = 0u; i < len; i++)
      host[i] = (char)an_seq_byte (vm, a, i);
    host[len] = '\0';
    rc = os_sock_connect (host, (uint16_t)an_int_val (b));
    if (rc == AN_VOS_ENOTSUP)
      return AN_E_UNSUPPORTED;
    *out = (rc >= 0) ? an_int (rc) : an_false ();
    return AN_OK;
  }
  case 219: /* sock-listen (port backlog) */
  {
    int32_t rc;
    if (a.t != AN_T_INT || b.t != AN_T_INT)
      return AN_E_TYPE;
    if (an_int_val (a) < 1 || an_int_val (a) > 65535 || an_int_val (b) < 0)
      return AN_E_RANGE;
    rc = os_sock_listen ((uint16_t)an_int_val (a), (uint32_t)an_int_val (b));
    if (rc == AN_VOS_ENOTSUP)
      return AN_E_UNSUPPORTED;
    *out = (rc >= 0) ? an_int (rc) : an_false ();
    return AN_OK;
  }
  case 220: /* sock-accept (listen-sd timeout-ms) */
  {
    uint32_t to_ms;
    int32_t rc;
    if (a.t != AN_T_INT || b.t != AN_T_INT)
      return AN_E_TYPE;
    to_ms = (an_int_val (b) < 0) ? UINT32_MAX : (uint32_t)an_int_val (b);
    rc = os_sock_accept (an_int_val (a), to_ms);
    if (rc == AN_VOS_ENOTSUP)
      return AN_E_UNSUPPORTED;
    *out = (rc >= 0) ? an_int (rc) : an_false ();
    return AN_OK;
  }
  case 221: /* sock-recv (sd max-len timeout-ms) */
  {
    uint8_t buf[512];
    uint32_t want, to_ms, i;
    int32_t n;
    if (a.t != AN_T_INT || b.t != AN_T_INT || c.t != AN_T_INT)
      return AN_E_TYPE;
    if (an_int_val (b) < 0 || an_int_val (b) > (int32_t)sizeof (buf))
      return AN_E_RANGE;
    want = (uint32_t)an_int_val (b);
    to_ms = (an_int_val (c) < 0) ? UINT32_MAX : (uint32_t)an_int_val (c);
    n = os_sock_recv (an_int_val (a), buf, want, to_ms);
    if (n == AN_VOS_ENOTSUP)
      return AN_E_UNSUPPORTED;
    if (n < 0)
    {
      *out = an_false ();
      return AN_OK;
    }
    st = an_charge (vm, (uint32_t)n);
    if (st == AN_OK)
      st = an_new_bytes (vm, AN_T_MBV, (uint32_t)n, out);
    if (st != AN_OK)
      return st;
    for (i = 0u; i < (uint32_t)n; i++)
      an_heap_set_byte (vm, out->v, i, buf[i]);
    return AN_OK;
  }
  case 222: /* sock-send (sd data) */
  {
    uint8_t buf[512];
    uint32_t len, i;
    int32_t n;
    if (a.t != AN_T_INT || (!is_str (b) && !is_bv (b)))
      return AN_E_TYPE;
    len = an_seq_len (vm, b);
    if (len > (uint32_t)sizeof (buf))
      len = (uint32_t)sizeof (buf);
    for (i = 0u; i < len; i++)
      buf[i] = an_seq_byte (vm, b, i);
    n = os_sock_send (an_int_val (a), buf, len);
    if (n == AN_VOS_ENOTSUP)
      return AN_E_UNSUPPORTED;
    *out = (n >= 0) ? an_int (n) : an_false ();
    return AN_OK;
  }
  case 223: /* sock-close (sd) */
  {
    int32_t rc;
    if (a.t != AN_T_INT)
      return AN_E_TYPE;
    rc = os_sock_close (an_int_val (a));
    if (rc == AN_VOS_ENOTSUP)
      return AN_E_UNSUPPORTED;
    *out = an_bool (rc == AN_VOS_OK);
    return AN_OK;
  }
  case 224: /* pwm-set! (ch period-ns pulse-ns) */
  {
    int32_t rc;
    if (a.t != AN_T_INT || b.t != AN_T_INT || c.t != AN_T_INT)
      return AN_E_TYPE;
    if (an_int_val (a) < 0 || an_int_val (b) < 0 || an_int_val (c) < 0)
      return AN_E_RANGE;
    rc = os_pwm_set ((uint32_t)an_int_val (a), (uint32_t)an_int_val (b),
                     (uint32_t)an_int_val (c));
    if (rc == AN_VOS_ENOTSUP)
      return AN_E_UNSUPPORTED;
    *out = an_bool (rc == AN_VOS_OK);
    return AN_OK;
  }
  case 225: /* adc-read (ch) */
  {
    int32_t rc;
    if (a.t != AN_T_INT)
      return AN_E_TYPE;
    if (an_int_val (a) < 0)
      return AN_E_RANGE;
    rc = os_adc_read ((uint32_t)an_int_val (a));
    if (rc == AN_VOS_ENOTSUP)
      return AN_E_UNSUPPORTED;
    *out = (rc >= 0) ? an_int (rc) : an_false ();
    return AN_OK;
  }
  case 226: /* uart-write! (port data) */
  {
    uint8_t buf[512];
    uint32_t len, i;
    int32_t n;
    if (a.t != AN_T_INT || (!is_str (b) && !is_bv (b)))
      return AN_E_TYPE;
    if (an_int_val (a) < 0)
      return AN_E_RANGE;
    len = an_seq_len (vm, b);
    if (len > (uint32_t)sizeof (buf))
      len = (uint32_t)sizeof (buf);
    for (i = 0u; i < len; i++)
      buf[i] = an_seq_byte (vm, b, i);
    n = os_uart_write ((uint32_t)an_int_val (a), buf, len);
    if (n == AN_VOS_ENOTSUP)
      return AN_E_UNSUPPORTED;
    *out = (n >= 0) ? an_int (n) : an_false ();
    return AN_OK;
  }
  case 227: /* uart-read (port max-len timeout-ms) */
  {
    uint8_t buf[512];
    uint32_t want, to_ms, i;
    int32_t n;
    if (a.t != AN_T_INT || b.t != AN_T_INT || c.t != AN_T_INT)
      return AN_E_TYPE;
    if (an_int_val (a) < 0 || an_int_val (b) < 0
        || an_int_val (b) > (int32_t)sizeof (buf))
      return AN_E_RANGE;
    want = (uint32_t)an_int_val (b);
    to_ms = (an_int_val (c) < 0) ? UINT32_MAX : (uint32_t)an_int_val (c);
    n = os_uart_read ((uint32_t)an_int_val (a), buf, want, to_ms);
    if (n == AN_VOS_ENOTSUP)
      return AN_E_UNSUPPORTED;
    if (n == AN_VOS_ETIMEDOUT)
      n = 0;
    if (n < 0)
    {
      *out = an_false ();
      return AN_OK;
    }
    st = an_charge (vm, (uint32_t)n);
    if (st == AN_OK)
      st = an_new_bytes (vm, AN_T_MBV, (uint32_t)n, out);
    if (st != AN_OK)
      return st;
    for (i = 0u; i < (uint32_t)n; i++)
      an_heap_set_byte (vm, out->v, i, buf[i]);
    return AN_OK;
  }
  case 228: /* wdt-init! (timeout-ms) */
  {
    int32_t rc;
    if (a.t != AN_T_INT)
      return AN_E_TYPE;
    if (an_int_val (a) <= 0)
      return AN_E_RANGE;
    rc = os_wdt_init ((uint32_t)an_int_val (a));
    if (rc == AN_VOS_ENOTSUP)
      return AN_E_UNSUPPORTED;
    *out = an_bool (rc == AN_VOS_OK);
    return AN_OK;
  }
  case 229: /* wdt-feed! () */
  {
    int32_t rc = os_wdt_feed ();
    if (rc == AN_VOS_ENOTSUP)
      return AN_E_UNSUPPORTED;
    *out = an_bool (rc == AN_VOS_OK);
    return AN_OK;
  }
  case 230: /* wifi-connect! (ssid pass timeout-ms) */
  {
    char ssid[64];
    char pass[128];
    uint32_t slen, plen, i, to_ms;
    int32_t rc;
    if (!is_str (a) || !is_str (b) || c.t != AN_T_INT)
      return AN_E_TYPE;
    slen = an_seq_len (vm, a);
    plen = an_seq_len (vm, b);
    if (slen == 0u || slen >= sizeof (ssid) || plen >= sizeof (pass))
      return AN_E_RANGE;
    for (i = 0u; i < slen; i++)
      ssid[i] = (char)an_seq_byte (vm, a, i);
    ssid[slen] = '\0';
    for (i = 0u; i < plen; i++)
      pass[i] = (char)an_seq_byte (vm, b, i);
    pass[plen] = '\0';
    to_ms = (an_int_val (c) < 0) ? 15000u : (uint32_t)an_int_val (c);
    rc = os_wifi_connect (ssid, pass, to_ms);
    if (rc == AN_VOS_ENOTSUP)
      return AN_E_UNSUPPORTED;
    *out = an_bool (rc == AN_VOS_OK);
    return AN_OK;
  }
  case 231: /* wifi-disconnect! () */
  {
    int32_t rc = os_wifi_disconnect ();
    if (rc == AN_VOS_ENOTSUP)
      return AN_E_UNSUPPORTED;
    *out = an_bool (rc == AN_VOS_OK);
    return AN_OK;
  }
  case 232: /* wifi-status () */
  {
    int32_t rc = os_wifi_status ();
    if (rc == AN_VOS_ENOTSUP)
      return AN_E_UNSUPPORTED;
    *out = (rc >= 0) ? an_int (rc) : an_false ();
    return AN_OK;
  }
  case 233: /* link-send! (data) */
  {
    uint8_t buf[AN_LINK_MAX_PAYLOAD];
    uint32_t len, i;
    int32_t n;
    if (!is_str (a) && !is_bv (a))
      return AN_E_TYPE;
    len = an_seq_len (vm, a);
    if (len > (uint32_t)sizeof (buf))
      return AN_E_RANGE;
    for (i = 0u; i < len; i++)
      buf[i] = an_seq_byte (vm, a, i);
    n = os_link_send (buf, len);
    if (n == AN_VOS_ENOTSUP)
      return AN_E_UNSUPPORTED;
    *out = (n >= 0) ? an_int (n) : an_false ();
    return AN_OK;
  }
  case 234: /* link-recv (timeout-ms) */
  {
    uint8_t buf[AN_LINK_MAX_PAYLOAD];
    uint32_t to_ms, i;
    int32_t n;
    if (a.t != AN_T_INT)
      return AN_E_TYPE;
    to_ms = (an_int_val (a) < 0) ? UINT32_MAX : (uint32_t)an_int_val (a);
    n = os_link_recv (buf, sizeof (buf), to_ms);
    if (n == AN_VOS_ENOTSUP)
      return AN_E_UNSUPPORTED;
    if (n == AN_VOS_ETIMEDOUT)
      n = 0;
    if (n < 0)
    {
      *out = an_false ();
      return AN_OK;
    }
    st = an_charge (vm, (uint32_t)n);
    if (st == AN_OK)
      st = an_new_bytes (vm, AN_T_MBV, (uint32_t)n, out);
    if (st != AN_OK)
      return st;
    for (i = 0u; i < (uint32_t)n; i++)
      an_heap_set_byte (vm, out->v, i, buf[i]);
    return AN_OK;
  }
  case 235: /* sock-connect-tls (host port ca-pem) */
    return prim_sock_connect_tls (vm, a, b, c, out);
#if AN_FEAT_PORTS
  case 236: /* eof-object */
    *out = an_eof ();
    return AN_OK;
  case 237: /* eof-object? */
    *out = an_bool (a.t == AN_T_EOF);
    return AN_OK;
  case 238: /* port? */
    *out = an_bool (a.t == AN_T_PORT);
    return AN_OK;
  case 239: /* input-port? */
    *out = an_bool (a.t == AN_T_PORT && (a.f & AN_PORT_IN) != 0u);
    return AN_OK;
  case 240: /* output-port? */
    *out = an_bool (a.t == AN_T_PORT && (a.f & AN_PORT_OUT) != 0u);
    return AN_OK;
  case 241: /* textual-port? */
    *out = an_bool (a.t == AN_T_PORT && (a.f & AN_PORT_BINARY) == 0u);
    return AN_OK;
  case 242: /* binary-port? */
    *out = an_bool (a.t == AN_T_PORT && (a.f & AN_PORT_BINARY) != 0u);
    return AN_OK;
  case 243: /* input-port-open? */
    if (a.t != AN_T_PORT || (a.f & AN_PORT_IN) == 0u)
      return AN_E_TYPE;
    *out = an_bool (an_port_is_open (vm, a));
    return AN_OK;
  case 244: /* output-port-open? */
    if (a.t != AN_T_PORT || (a.f & AN_PORT_OUT) == 0u)
      return AN_E_TYPE;
    *out = an_bool (an_port_is_open (vm, a));
    return AN_OK;
  case 245: /* current-input-port */
    *out = vm->cur_in;
    return AN_OK;
  case 246: /* current-output-port */
    *out = vm->cur_out;
    return AN_OK;
  case 247: /* current-error-port */
    *out = vm->cur_err;
    return AN_OK;
  case 248: /* open-input-string */
    return an_port_open_string_in (vm, a, out);
  case 249: /* open-output-string */
    return an_port_open_string_out (vm, out);
  case 250: /* get-output-string */
    return an_port_get_output_string (vm, a, out);
  case 251: /* open-input-bytevector */
    return an_port_open_bv_in (vm, a, out);
  case 252: /* open-output-bytevector */
    return an_port_open_bv_out (vm, out);
  case 253: /* get-output-bytevector */
    return an_port_get_output_bv (vm, a, out);
  case 254: /* %open-file-port (path mode binary?) */
  {
    char path[256];
    uint32_t len, i;
    int32_t mode;
    if (!is_str (a) || b.t != AN_T_INT || c.t != AN_T_BOOL)
      return AN_E_TYPE;
    mode = an_int_val (b);
    if (mode < 0 || mode > 2)
      return AN_E_RANGE;
    len = an_seq_len (vm, a);
    if (len == 0u || len >= sizeof (path))
      return AN_E_RANGE;
    for (i = 0u; i < len; i++)
      path[i] = (char)an_seq_byte (vm, a, i);
    path[len] = '\0';
    st = an_port_open_file (vm, path, (uint32_t)mode, c.v != 0u, out);
    if (st == AN_E_RANGE)
    {
      *out = an_false ();
      return AN_OK;
    }
    return st;
  }
  case 255: /* close-port */
    st = an_port_close (vm, a);
    *out = an_unspec ();
    return st;
  case 256: /* %port-read-char */
    return an_port_read_char (vm, a, out);
  case 257: /* %port-peek-char */
    return an_port_peek_char (vm, a, out);
  case 258: /* %port-write-char (char port) */
    if (a.t != AN_T_CHAR)
      return AN_E_TYPE;
    st = an_port_write_char (vm, b, a.v);
    *out = an_unspec ();
    return st;
  case 259: /* %port-write-string (str port) */
  case 263: /* %port-write-bytevector (bv port) */
  {
    uint8_t buf[256];
    uint32_t len, off = 0u;
    if (pn == 259 ? !is_str (a) : !is_bv (a))
      return AN_E_TYPE;
    len = an_seq_len (vm, a);
    while (off < len)
    {
      uint32_t chunk = len - off;
      uint32_t i;
      if (chunk > (uint32_t)sizeof (buf))
        chunk = (uint32_t)sizeof (buf);
      for (i = 0u; i < chunk; i++)
        buf[i] = an_seq_byte (vm, a, off + i);
      st = an_port_write_bytes (vm, b, buf, chunk);
      if (st != AN_OK)
        return st;
      off += chunk;
    }
    *out = an_unspec ();
    return AN_OK;
  }
  case 260: /* %port-read-u8 */
    return an_port_read_u8 (vm, a, out);
  case 261: /* %port-peek-u8 */
    return an_port_peek_u8 (vm, a, out);
  case 262: /* %port-write-u8 (u8 port) */
    if (a.t != AN_T_INT)
      return AN_E_TYPE;
    if (an_int_val (a) < 0 || an_int_val (a) > 255)
      return AN_E_RANGE;
    st = an_port_write_u8 (vm, b, (uint8_t)an_int_val (a));
    *out = an_unspec ();
    return st;
#endif
  case 30: /* get-board-id */
  {
    const char *id = os_board_id ();
    uint32_t len = 0u, i;
    if (!id)
      id = "";
    while (id[len] != '\0' && len < AN_MAX_STR)
      len++;
    st = an_charge (vm, len);
    if (st == AN_OK)
      st = an_new_bytes (vm, AN_T_MSTRING, len, out);
    if (st != AN_OK)
      return st;
    for (i = 0u; i < len; i++)
      an_heap_set_byte (vm, out->v, i, (uint8_t)id[i]);
    return AN_OK;
  }
  case 34: /* read-char */
  {
    uint8_t ch = 0u;
    int32_t n = os_read (&ch, 1u, UINT32_MAX);
    if (n == AN_VOS_ENOTSUP)
      return AN_E_UNSUPPORTED;
    if (n < 0)
      return AN_E_INTERNAL;
    if (n == 0)
      *out = an_false ();
    else
      *out = an_mk (AN_T_CHAR, 0u, (uint32_t)ch);
    return AN_OK;
  }
  case 35: /* read-string */
  {
    uint32_t want, got = 0u, i;
    uint8_t tmp[64];
    if (a.t != AN_T_INT)
      return AN_E_TYPE;
    if (an_int_val (a) < 0 || (uint32_t)an_int_val (a) > AN_MAX_STR)
      return AN_E_RANGE;
    want = (uint32_t)an_int_val (a);
    st = an_charge (vm, want);
    if (st == AN_OK)
      st = an_new_bytes (vm, AN_T_MSTRING, want, out);
    if (st != AN_OK)
      return st;
    while (got < want)
    {
      uint32_t chunk = want - got;
      int32_t n;
      if (chunk > (uint32_t)sizeof (tmp))
        chunk = (uint32_t)sizeof (tmp);
      n = os_read (tmp, (size_t)chunk, UINT32_MAX);
      if (n == AN_VOS_ENOTSUP)
        return AN_E_UNSUPPORTED;
      if (n < 0)
        return AN_E_INTERNAL;
      if (n == 0)
        break;
      for (i = 0u; i < (uint32_t)n; i++)
        an_heap_set_byte (vm, out->v, got + i, tmp[i]);
      got += (uint32_t)n;
    }
    if (want > 0u && got == 0u)
    {
      *out = an_false ();
      return AN_OK;
    }
    if (got < want)
      an_heap_set_word (vm, out->v, AN_BYTES_W_LEN, got);
    return AN_OK;
  }
  case 36: /* read-line */
  {
    uint8_t line[AN_READ_LINE_MAX];
    uint32_t len = 0u, i;
    int saw_any = 0;
    while (len < AN_READ_LINE_MAX)
    {
      uint8_t ch = 0u;
      int32_t n = os_read (&ch, 1u, UINT32_MAX);
      if (n == AN_VOS_ENOTSUP)
        return AN_E_UNSUPPORTED;
      if (n < 0)
        return AN_E_INTERNAL;
      if (n == 0)
        break;
      saw_any = 1;
      if (ch == '\n')
        break;
      line[len++] = ch;
    }
    if (!saw_any)
    {
      *out = an_false ();
      return AN_OK;
    }
    if (len > 0u && line[len - 1u] == '\r')
      len--;
    st = an_charge (vm, len);
    if (st == AN_OK)
      st = an_new_bytes (vm, AN_T_MSTRING, len, out);
    if (st != AN_OK)
      return st;
    for (i = 0u; i < len; i++)
      an_heap_set_byte (vm, out->v, i, line[i]);
    return AN_OK;
  }
#endif
  case 31:
    return an_cons (vm, a, b, out);
  case 32:
    if (a.t != AN_T_PAIR)
      return AN_E_TYPE;
    *out = an_car (vm, a);
    return AN_OK;
  case 33:
    if (a.t != AN_T_PAIR)
      return AN_E_TYPE;
    *out = an_cdr (vm, a);
    return AN_OK;
  case 37: /* list->string */
  {
    uint32_t blen = 0u;
    an_obj l = a;
    uint32_t guard = vm->heap_words;
    /*@ loop variant guard; */
    while (l.t == AN_T_PAIR && guard > 0u)
    {
      an_obj ch = an_car (vm, l);
      if (ch.t != AN_T_CHAR)
        return AN_E_TYPE;
      if (ch.v > 0x10FFFFu)
        return AN_E_RANGE;
#if AN_FEAT_UTF8
      {
        uint8_t u8[4];
        uint32_t n = an_utf8_encode (ch.v, u8);
        if (blen > 0xFFFFu - n)
          return AN_E_RANGE;
        blen += n;
      }
#else
      if (blen >= 0xFFFFu)
        return AN_E_RANGE;
      blen++;
#endif
      guard--;
      l = an_cdr (vm, l);
    }
    if (l.t != AN_T_NULL)
      return AN_E_TYPE;
    st = an_charge (vm, blen);
    if (st == AN_OK)
      st = an_new_bytes (vm, AN_T_MSTRING, blen, out);
    if (st != AN_OK)
      return st;
    l = a;
    {
      uint32_t pos = 0u;
      /*@ loop variant blen - pos; */
      while (l.t == AN_T_PAIR && pos < blen)
      {
        an_obj ch = an_car (vm, l);
#if AN_FEAT_UTF8
        uint8_t u8[4];
        uint32_t n = an_utf8_encode (ch.v, u8);
        uint32_t j;
        for (j = 0u; j < n; j++)
          an_heap_set_byte (vm, out->v, pos + j, u8[j]);
        pos += n;
#else
        an_heap_set_byte (vm, out->v, pos++, (uint8_t)ch.v);
#endif
        l = an_cdr (vm, l);
      }
    }
    return AN_OK;
  }
  case 40:
    *out = type_pred (a, AN_T_NULL);
    return AN_OK;
  case 41:
    *out = type_pred (a, AN_T_PAIR);
    return AN_OK;
  case 46:
    return AN_E_INTERNAL; /* raise: handled in interp.c */
  case 55:
    *out = an_bool (is_list (vm, a));
    return AN_OK;
  case 56:
    *out = an_bool (is_str (a));
    return AN_OK;
  case 57:
    *out = type_pred (a, AN_T_CHAR);
    return AN_OK;
  case 58:
    *out = type_pred (a, AN_T_KEYWORD);
    return AN_OK;
  case 59:
    *out = an_bool (a.t == AN_T_SYMBOL || a.t == AN_T_DSYM);
    return AN_OK;
  case 60:
    *out
      = an_bool (a.t == AN_T_PROC || a.t == AN_T_CLOSURE || a.t == AN_T_PRIM);
    return AN_OK;
  case 61:
    *out = type_pred (a, AN_T_PRIM);
    return AN_OK;
  case 62:
    *out = type_pred (a, AN_T_BOOL);
    return AN_OK;
  case 63: /* number? */
  case 67: /* complex? */
    *out = an_bool (an_is_number (a));
    return AN_OK;
  case 64: /* integer? */
  {
    int64_t iv;
    bool inex;
    *out = an_bool (a.t == AN_T_BIGNUM || int_arg (a, &iv, &inex) == AN_OK);
    return AN_OK;
  }
  case 65: /* real? */
    *out = an_bool (an_is_number (a) && a.t != AN_T_CPX
                    && a.t != AN_T_CPX_INEXACT);
    return AN_OK;
  case 66: /* rational? */
    if (a.t == AN_T_INT || a.t == AN_T_BIGNUM || a.t == AN_T_RAT_POS
        || a.t == AN_T_RAT_NEG)
      *out = an_true ();
#if !defined(AN_NO_FLOAT)
    else if (a.t == AN_T_REAL)
    {
      double r = an_real_val (a);
      *out = an_bool (r == r && r - r == 0.0);
    }
#endif
    else
      *out = an_false ();
    return AN_OK;
  case 68: /* exact? */
  case 69: /* inexact? */
    if (!an_is_number (a))
      return AN_E_TYPE;
    {
      bool inexact = (a.t == AN_T_REAL || a.t == AN_T_CPX_INEXACT);
      *out = an_bool (pn == 68 ? !inexact : inexact);
    }
    return AN_OK;
  case 71:
    *out = an_bool (is_bv (a));
    return AN_OK;
  case 72:  /* %make-bytevector k fill */
  case 108: /* %make-string k char */
  {
    uint32_t k, i;
    uint8_t fill;
    if (a.t != AN_T_INT || an_int_val (a) < 0 || an_int_val (a) > 0xFFFF)
      return AN_E_RANGE;
    k = (uint32_t)an_int_val (a);
    if (pn == 72)
    {
      if (b.t != AN_T_INT || an_int_val (b) < 0 || an_int_val (b) > 255)
        return AN_E_RANGE;
      fill = (uint8_t)b.v;
      st = an_charge (vm, k);
      if (st == AN_OK)
        st = an_new_bytes (vm, AN_T_MBV, k, out);
      if (st != AN_OK)
        return st;
      /*@ loop variant k - i; */
      for (i = 0u; i < k; i++)
        an_heap_set_byte (vm, out->v, i, fill);
      return AN_OK;
    }
    if (b.t != AN_T_CHAR)
      return AN_E_TYPE;
#if AN_FEAT_UTF8
    {
      uint8_t u8[4];
      uint32_t w, total, j;
      if (b.v > 0x10FFFFu)
        return AN_E_RANGE;
      w = an_utf8_encode (b.v, u8);
      if (w > 0u && k > 0xFFFFu / w)
        return AN_E_RANGE;
      total = k * w;
      st = an_charge (vm, total);
      if (st == AN_OK)
        st = an_new_bytes (vm, AN_T_MSTRING, total, out);
      if (st != AN_OK)
        return st;
      for (i = 0u; i < k; i++)
        for (j = 0u; j < w; j++)
          an_heap_set_byte (vm, out->v, i * w + j, u8[j]);
      return AN_OK;
    }
#else
    fill = (uint8_t)b.v;
    st = an_charge (vm, k);
    if (st == AN_OK)
      st = an_new_bytes (vm, AN_T_MSTRING, k, out);
    if (st != AN_OK)
      return st;
    /*@ loop variant k - i; */
    for (i = 0u; i < k; i++)
      an_heap_set_byte (vm, out->v, i, fill);
    return AN_OK;
#endif
  }
  case 73:
    if (!is_bv (a))
      return AN_E_TYPE;
    *out = an_int ((int32_t)an_seq_len (vm, a));
    return AN_OK;
  case 74:  /* bytevector-u8-ref */
  case 111: /* string-ref */
  {
    uint32_t k, len;
    if (pn == 74)
    {
      if (!is_bv (a))
        return AN_E_TYPE;
      len = an_seq_len (vm, a);
      if (b.t != AN_T_INT || an_int_val (b) < 0
          || (uint32_t)an_int_val (b) >= len)
        return AN_E_RANGE;
      k = (uint32_t)an_int_val (b);
      *out = an_int ((int32_t)an_seq_byte (vm, a, k));
      return AN_OK;
    }
    if (!is_str (a))
      return AN_E_TYPE;
    if (b.t != AN_T_INT || an_int_val (b) < 0)
      return AN_E_RANGE;
    k = (uint32_t)an_int_val (b);
#if AN_FEAT_UTF8
    {
      uint32_t off = 0u, blen = an_seq_len (vm, a), cp = 0u;
      if (!an_utf8_char_to_byte (vm, a, k, &off) || off >= blen)
        return AN_E_RANGE;
      (void)an_utf8_decode_at (vm, a, off, blen, &cp);
      *out = an_mk (AN_T_CHAR, 0u, cp);
      return AN_OK;
    }
#else
    len = an_seq_len (vm, a);
    if (k >= len)
      return AN_E_RANGE;
    *out = an_mk (AN_T_CHAR, 0u, an_seq_byte (vm, a, k));
    return AN_OK;
#endif
  }
  case 75:  /* bytevector-u8-set! */
  case 112: /* string-set! */
  {
    uint32_t k;
    uint8_t val;
    if (pn == 75)
    {
      if (a.t != AN_T_MBV)
        return AN_E_TYPE;
      if (b.t != AN_T_INT || an_int_val (b) < 0
          || (uint32_t)an_int_val (b) >= an_seq_len (vm, a))
        return AN_E_RANGE;
      if (c.t != AN_T_INT || an_int_val (c) < 0 || an_int_val (c) > 255)
        return AN_E_RANGE;
      k = (uint32_t)an_int_val (b);
      val = (uint8_t)c.v;
      an_heap_set_byte (vm, a.v, k, val);
      return AN_OK;
    }
    if (a.t != AN_T_MSTRING || c.t != AN_T_CHAR)
      return AN_E_TYPE;
    if (b.t != AN_T_INT || an_int_val (b) < 0)
      return AN_E_RANGE;
    k = (uint32_t)an_int_val (b);
#if AN_FEAT_UTF8
    {
      uint32_t off = 0u, blen = an_seq_len (vm, a), old_cp = 0u;
      uint32_t old_w, new_w, j;
      uint8_t u8[4];
      if (c.v > 0x10FFFFu)
        return AN_E_RANGE;
      if (!an_utf8_char_to_byte (vm, a, k, &off) || off >= blen)
        return AN_E_RANGE;
      old_w = an_utf8_decode_at (vm, a, off, blen, &old_cp);
      new_w = an_utf8_encode (c.v, u8);
      if (new_w > old_w)
        return AN_E_RANGE; /* cannot grow fixed heap bytes block in place */
      for (j = 0u; j < new_w; j++)
        an_heap_set_byte (vm, a.v, off + j, u8[j]);
      if (new_w < old_w)
      {
        uint32_t diff = old_w - new_w;
        for (j = off + old_w; j < blen; j++)
          an_heap_set_byte (vm, a.v, j - diff, an_heap_byte (vm, a.v, j));
        an_heap_set_word (vm, a.v, AN_BYTES_W_LEN, blen - diff);
      }
      return AN_OK;
    }
#else
    if (k >= an_seq_len (vm, a))
      return AN_E_RANGE;
    an_heap_set_byte (vm, a.v, k, (uint8_t)c.v);
    return AN_OK;
#endif
  }
  case 76: /* %bytevector-copy bv start end */
    if (!is_bv (a))
      return AN_E_TYPE;
    return seq_sub (vm, AN_T_MBV, a, b, c, out);
  case 114: /* substring s start end */
  case 116: /* %string-copy s start end */
    if (!is_str (a))
      return AN_E_TYPE;
#if AN_FEAT_UTF8
    {
      uint32_t clen = an_utf8_char_count (vm, a);
      uint32_t sc = 0u, ec = 0u, sb = 0u, eb = 0u;
      st = index_arg (b, clen, &sc);
      if (st == AN_OK)
        st = index_arg (c, clen, &ec);
      if (st != AN_OK)
        return st;
      if (sc > ec)
        return AN_E_RANGE;
      if (!an_utf8_char_to_byte (vm, a, sc, &sb)
          || !an_utf8_char_to_byte (vm, a, ec, &eb))
        return AN_E_RANGE;
      st = an_new_bytes (vm, AN_T_MSTRING, eb - sb, out);
      if (st != AN_OK)
        return st;
      return seq_copy (vm, *out, 0u, a, sb, eb);
    }
#else
    return seq_sub (vm, AN_T_MSTRING, a, b, c, out);
#endif
  case 77:  /* %bytevector-copy! to at from start end */
  case 117: /* %string-copy! */
  {
    an_obj to = args[0], at = args[1], from = args[2];
    uint32_t ati, s, e, flen;
    if (to.t != (pn == 77 ? AN_T_MBV : AN_T_MSTRING)
        || (pn == 77 ? !is_bv (from) : !is_str (from)))
      return AN_E_TYPE;
    flen = an_seq_len (vm, from);
    st = index_arg (at, an_seq_len (vm, to), &ati);
    if (st == AN_OK)
      st = index_arg (args[3], flen, &s);
    if (st == AN_OK)
      st = index_arg (args[4], flen, &e);
    if (st != AN_OK)
      return st;
    return seq_copy (vm, to, ati, from, s, e);
  }
  case 78:
    if (!is_bv (a) || !is_bv (b))
      return AN_E_TYPE;
    return seq_append (vm, AN_T_MBV, a, b, out);
  case 115:
    if (!is_str (a) || !is_str (b))
      return AN_E_TYPE;
    return seq_append (vm, AN_T_MSTRING, a, b, out);
  case 118: /* %string-fill! s char start end */
  {
    uint32_t s, e, i, len;
    if (a.t != AN_T_MSTRING || b.t != AN_T_CHAR)
      return AN_E_TYPE;
    len = an_seq_len (vm, a);
    st = index_arg (c, len, &s);
    if (st == AN_OK)
      st = index_arg (args[3], len, &e);
    if (st == AN_OK && s > e)
      st = AN_E_RANGE;
    if (st == AN_OK)
      st = an_charge (vm, e - s);
    if (st != AN_OK)
      return st;
    /*@ loop variant e - i; */
    for (i = s; i < e; i++)
      an_heap_set_byte (vm, a.v, i, (uint8_t)b.v);
    return AN_OK;
  }
  case 110:
    if (!is_str (a))
      return AN_E_TYPE;
#if AN_FEAT_UTF8
    *out = an_int ((int32_t)an_utf8_char_count (vm, a));
#else
    *out = an_int ((int32_t)an_seq_len (vm, a));
#endif
    return AN_OK;
  case 113:
  {
    uint32_t i, l;
    if (!is_str (a) || !is_str (b))
      return AN_E_TYPE;
    l = an_seq_len (vm, a);
    *out = an_false ();
    if (l != an_seq_len (vm, b))
      return AN_OK;
    st = an_charge (vm, l);
    if (st != AN_OK)
      return st;
    /*@ loop variant l - i; */
    for (i = 0; i < l; i++)
      if (an_seq_byte (vm, a, i) != an_seq_byte (vm, b, i))
        return AN_OK;
    *out = an_true ();
    return AN_OK;
  }
  case 80:
    return round_op (vm, RD_FLOOR, a, xo, out);
  case 81: /* floor/ */
  case 88: /* truncate/ */
  {
    an_obj q, r;
    int qop = (pn == 81) ? IQ_FLOOR_QUO : IQ_TRUNC_QUO;
    int rop = (pn == 81) ? IQ_MODULO : IQ_REMAINDER;
    st = int_div (vm, qop, a, b, xo, &q);
    if (st != AN_OK)
      return st;
    if (!an_push_root (vm, q))
      return AN_E_INTERNAL;
    st = int_div (vm, rop, a, b, xo, &r);
    an_pop_roots (vm, 1u);
    if (st != AN_OK)
      return st;
    return make_values2 (vm, q, r, out);
  }
  case 82:
    return round_op (vm, RD_CEIL, a, xo, out);
  case 83:
    return round_op (vm, RD_TRUNC, a, xo, out);
  case 84:
    return round_op (vm, RD_ROUND, a, xo, out);
#if !defined(AN_NO_FLOAT)
  case 85: /* rationalize */
    return prim_rationalize (vm, a, b, xo, out);
#endif
  case 86:
    return int_div (vm, IQ_FLOOR_QUO, a, b, xo, out);
  case 87:
    return int_div (vm, IQ_MODULO, a, b, xo, out);
  case 89:
    return int_div (vm, IQ_TRUNC_QUO, a, b, xo, out);
  case 90:
    return int_div (vm, IQ_REMAINDER, a, b, xo, out);
  case 91:
  case 92:
    if (a.t == AN_T_BIGNUM)
    {
      *out = (pn == 91) ? a : an_int (1);
      return AN_OK;
    }
    if (!to_num (a, &x))
      return AN_E_TYPE;
#if !defined(AN_NO_FLOAT)
    if (x.k == NK_REAL)
      return AN_E_UNSUPPORTED;
#endif
    return make_exact (vm, pn == 91 ? x.n : x.d, 1, false, xo, out);
  case 93:
    *out = an_bool (a.t == AN_T_INT || a.t == AN_T_BIGNUM);
    return AN_OK;
  case 94: /* finite? */
  case 95: /* infinite? */
  case 96: /* nan? */
    if (!an_is_number (a))
      return AN_E_TYPE;
#if !defined(AN_NO_FLOAT)
    if (a.t == AN_T_REAL)
    {
      double r = an_real_val (a);
      bool nan = (r != r);
      bool inf = !nan && (r - r != 0.0);
      *out = an_bool (pn == 94 ? (!nan && !inf) : pn == 95 ? inf : nan);
      return AN_OK;
    }
#endif
    *out = an_bool (pn == 94);
    return AN_OK;
  case 97:
  case 98:
  case 99:
    if (a.t == AN_T_BIGNUM)
    {
      int s = (a.f != 0u) ? -1 : 1;
      *out = an_bool (pn == 97 ? false : pn == 98 ? s > 0 : s < 0);
      return AN_OK;
    }
    if (!to_num (a, &x))
      return AN_E_TYPE;
    {
      int s = sign_of (&x);
      *out = an_bool (pn == 97 ? s == 0 : pn == 98 ? s > 0 : s < 0);
    }
    return AN_OK;
  case 100:
  case 101:
  {
    int64_t iv;
    bool inex;
    if (a.t == AN_T_BIGNUM)
    {
      *out = an_bool (bn_is_odd (vm, a) == (pn == 100));
      return AN_OK;
    }
    st = int_arg (a, &iv, &inex);
    if (st != AN_OK)
      return st;
    *out = an_bool ((iv % 2 != 0) == (pn == 100));
    return AN_OK;
  }
  case 102:
    return arith (vm, AR_MUL, a, a, xo, out);
  case 104: /* exact-integer-sqrt */
    if (a.t == AN_T_BIGNUM)
      return bn_isqrt_op (vm, a, out);
    if (a.t != AN_T_INT)
      return AN_E_TYPE;
    if (an_int_val (a) < 0)
      return AN_E_RANGE;
    {
      int64_t n = (int64_t)an_int_val (a);
      int64_t s = isqrt64 (n);
      int64_t r = n - s * s;
      return make_values2 (vm, an_int ((int32_t)s), an_int ((int32_t)r), out);
    }
  case 109: /* string (single char -> UTF-8 mutable string) */
  {
    uint8_t utf8[4];
    uint32_t n, i;
    if (a.t != AN_T_CHAR)
      return AN_E_TYPE;
    if (a.v > 0x10FFFFu)
      return AN_E_RANGE;
    n = an_utf8_encode (a.v, utf8);
    st = an_charge (vm, n);
    if (st == AN_OK)
      st = an_new_bytes (vm, AN_T_MSTRING, n, out);
    if (st != AN_OK)
      return st;
    for (i = 0u; i < n; i++)
      an_heap_set_byte (vm, out->v, i, utf8[i]);
    return AN_OK;
  }
  case 105: /* expt: exact base, non-negative integer exponent */
  {
    int64_t e;
    bool inex;
    uint32_t guard = 64;
    an_obj acc = an_int (1), base = a;
    st = int_arg (b, &e, &inex);
    if (st != AN_OK || inex || e < 0)
      return (st != AN_OK) ? st : AN_E_UNSUPPORTED;
    if (!an_push_root (vm, acc) || !an_push_root (vm, base))
      return AN_E_INTERNAL;
    /*@ loop variant guard; */
    while (e > 0 && guard > 0u)
    {
      guard--;
      if ((e & 1) != 0)
      {
        st = arith (vm, AR_MUL, acc, base, xo, &acc);
        if (st != AN_OK)
        {
          an_pop_roots (vm, 2u);
          return st;
        }
        an_gc_root_barrier (vm, acc);
        vm->roots[vm->nroots - 2u] = acc;
      }
      e >>= 1;
      if (e > 0)
      {
        st = arith (vm, AR_MUL, base, base, xo, &base);
        if (st != AN_OK)
        {
          an_pop_roots (vm, 2u);
          return st;
        }
        an_gc_root_barrier (vm, base);
        vm->roots[vm->nroots - 1u] = base;
      }
    }
    an_pop_roots (vm, 2u);
    *out = acc;
    return AN_OK;
  }
#if !defined(AN_NO_FLOAT)
  case 103: /* sqrt: exact for perfect squares, else inexact */
  {
    double r, g;
    uint32_t i;
    if (a.t == AN_T_BIGNUM)
    {
      if (a.f != 0u)
        return AN_E_UNSUPPORTED;
      r = bn_to_double (vm, a);
    }
    else
    {
      if (!to_num (a, &x))
        return AN_E_TYPE;
      if (x.k != NK_REAL && x.n >= 0)
      {
        int64_t sn = isqrt64 (x.n), sd = isqrt64 (x.d);
        if (sn * sn == x.n && sd * sd == x.d)
          return make_exact (vm, sn, sd, x.k == NK_RAT, xo, out);
      }
      r = num_to_double (&x);
    }
    if (r < 0.0)
      return AN_E_UNSUPPORTED; /* no complex results */
    g = (r > 1.0) ? r / 2.0 : 1.0;
    /*@ loop variant 64 - i; */
    for (i = 0; i < 64u && r > 0.0; i++)
      g = 0.5 * (g + r / g);
    if (r == 0.0)
      g = r;
    *out = an_real (g);
    return AN_OK;
  }
#endif
  case 48: /* (%error message irritants): the error object; the interpreter
            * raises it */
  {
    uint32_t ref;
    if (!is_str (a) && a.t != AN_T_SYMBOL)
      return AN_E_TYPE;
    ref = an_alloc (vm, AN_HK_VECTOR, 4u);
    if (ref == 0u)
      return AN_E_HEAP;
    an_heap_set (vm, ref, 0, a);
    an_heap_set (vm, ref, 2, b);
    *out = an_mk (AN_T_ERROR, 0, ref);
    return AN_OK;
  }
  case 49:
    *out = an_bool (a.t == AN_T_ERROR);
    return AN_OK;
  case 50:
  case 51:
    if (a.t != AN_T_ERROR)
      return AN_E_TYPE;
    *out = an_heap_get (vm, a.v, pn == 50 ? 0u : 2u);
    return AN_OK;
  case 52: /* read-error? */
    *out = an_bool (a.t == AN_T_ERROR && a.f == AN_ERR_READ);
    return AN_OK;
  case 53: /* file-error? */
    *out = an_bool (a.t == AN_T_ERROR && a.f == AN_ERR_FILE);
    return AN_OK;
  case 192: /* set-car! */
  case 193: /* set-cdr! */
    if (a.t != AN_T_PAIR)
      return AN_E_TYPE;
    an_heap_set (vm, a.v, pn == 192 ? 0u : 2u, b);
    return AN_OK;
  case 194: /* make-vector */
  {
    uint32_t n, ref, i;
    st = index_arg (a, 0xFFFFu, &n);
    if (st != AN_OK)
      return st;
    st = an_charge (vm, n);
    if (st != AN_OK)
      return st;
    ref = an_alloc (vm, AN_HK_VECTOR, n == 0u ? 1u : 2u * n);
    if (ref == 0u)
      return AN_E_HEAP;
    /*@ loop variant n - i; */
    for (i = 0; i < n; i++)
      an_heap_set (vm, ref, 2u * i, b);
    *out = an_mk (AN_T_VECTOR, (uint16_t)n, ref);
    return AN_OK;
  }
  case 195: /* vector-ref */
  case 196: /* vector-set! */
  {
    uint32_t i;
    if (a.t != AN_T_VECTOR)
      return AN_E_TYPE;
    if (b.t != AN_T_INT || an_int_val (b) < 0
        || (uint32_t)an_int_val (b) >= (uint32_t)a.x)
      return AN_E_RANGE;
    i = (uint32_t)an_int_val (b);
    if (pn == 195)
      *out = an_heap_get (vm, a.v, 2u * i);
    else
      an_heap_set (vm, a.v, 2u * i, c);
    return AN_OK;
  }
  case 197: /* vector-length */
    if (a.t != AN_T_VECTOR)
      return AN_E_TYPE;
    *out = an_int ((int32_t)a.x);
    return AN_OK;
  case 198: /* vector? */
    *out = an_bool (a.t == AN_T_VECTOR);
    return AN_OK;
  case 199: /* (%values list): one value is itself; zero or several are
             * tagged (the list is not copied) for call-with-values */
    if (a.t == AN_T_NULL)
      *out = an_mk (AN_T_VALUES0, 0, 0);
    else if (a.t != AN_T_PAIR)
      return AN_E_TYPE;
    else if (an_cdr (vm, a).t == AN_T_NULL)
      *out = an_car (vm, a);
    else
      *out = an_mk (AN_T_VALUES, 0, a.v);
    return AN_OK;
  case 202: /* exact */
    if (a.t == AN_T_BIGNUM)
    {
      *out = a;
      return AN_OK;
    }
    if (!to_num (a, &x))
      return AN_E_TYPE;
#if !defined(AN_NO_FLOAT)
    if (x.k == NK_REAL)
    {
      double r = x.r;
      if (r != r || r >= 2147483648.0 || r < -2147483648.0
          || (double)(int32_t)r != r)
        return AN_E_RANGE; /* only integral reals have an exact value here */
      *out = an_int ((int32_t)r);
      return AN_OK;
    }
#endif
    *out = a;
    return AN_OK;
#if !defined(AN_NO_FLOAT)
  case 203: /* inexact */
    if (a.t == AN_T_BIGNUM)
    {
      *out = an_real (bn_to_double (vm, a));
      return AN_OK;
    }
    if (!to_num (a, &x))
      return AN_E_TYPE;
    *out = an_real (num_to_double (&x));
    return AN_OK;
#endif
  case 204: /* char->integer */
    if (a.t != AN_T_CHAR)
      return AN_E_TYPE;
    *out = an_int ((int32_t)a.v);
    return AN_OK;
  case 205: /* integer->char */
    if (a.t != AN_T_INT || an_int_val (a) < 0 || an_int_val (a) > 0x10FFFF)
      return AN_E_RANGE;
    *out = an_mk (AN_T_CHAR, 0, (uint32_t)an_int_val (a));
    return AN_OK;
#if AN_FEAT_TIME
  case 264: /* current-jiffy */
  {
    uint64_t us = os_time_ns () / 1000u;
    if (us <= (uint64_t)INT32_MAX)
    {
      *out = an_int ((int32_t)us);
      return AN_OK;
    }
    if (bn_allowed (vm))
    {
      uint32_t limbs[2];
      limbs[0] = (uint32_t)(us & 0xFFFFFFFFu);
      limbs[1] = (uint32_t)(us >> 32);
      return bn_make (vm, false, limbs, limbs[1] ? 2u : 1u, out);
    }
    *out = an_int ((int32_t)(us & 0x7FFFFFFFu));
    return AN_OK;
  }
  case 265: /* jiffies-per-second */
    *out = an_int (1000000);
    return AN_OK;
  case 266: /* current-second */
  {
    uint64_t ns = os_time_ns ();
#if !defined(AN_NO_FLOAT)
    *out = an_real ((double)ns / 1000000000.0);
#else
    *out = an_int ((int32_t)((ns / 1000000000u) & 0x7FFFFFFFu));
#endif
    return AN_OK;
  }
#endif
#if !defined(AN_NO_FLOAT)
  case 267: /* sin */
  case 268: /* cos */
  case 269: /* tan */
  case 270: /* asin */
  case 271: /* acos */
  case 272: /* %atan1 */
  case 274: /* exp */
  case 275: /* %log1 */
  {
    double v;
    if (a.t == AN_T_BIGNUM)
      v = bn_to_double (vm, a);
    else if (to_num (a, &x))
      v = num_to_double (&x);
    else
      return AN_E_TYPE;
    switch (pn)
    {
    case 267:
      *out = an_real (an_math_sin (v));
      break;
    case 268:
      *out = an_real (an_math_cos (v));
      break;
    case 269:
      *out = an_real (an_math_tan (v));
      break;
    case 270:
      *out = an_real (an_math_asin (v));
      break;
    case 271:
      *out = an_real (an_math_acos (v));
      break;
    case 272:
      *out = an_real (an_math_atan (v));
      break;
    case 274:
      *out = an_real (an_math_exp (v));
      break;
    default:
      *out = an_real (an_math_log (v));
      break;
    }
    return AN_OK;
  }
  case 273: /* %atan2 (y x) */
  {
    double vy, vx;
    if (a.t == AN_T_BIGNUM)
      vy = bn_to_double (vm, a);
    else if (to_num (a, &x))
      vy = num_to_double (&x);
    else
      return AN_E_TYPE;
    if (b.t == AN_T_BIGNUM)
      vx = bn_to_double (vm, b);
    else if (to_num (b, &x))
      vx = num_to_double (&x);
    else
      return AN_E_TYPE;
    *out = an_real (an_math_atan2 (vy, vx));
    return AN_OK;
  }
#if AN_FEAT_COMPLEX
  case 276: /* make-rectangular (re im) */
  {
    double re, im;
    bool ex_a = (a.t == AN_T_INT || a.t == AN_T_RAT_POS || a.t == AN_T_RAT_NEG
                 || a.t == AN_T_BIGNUM);
    bool ex_b = (b.t == AN_T_INT || b.t == AN_T_RAT_POS || b.t == AN_T_RAT_NEG
                 || b.t == AN_T_BIGNUM);
    if (!to_real_val (vm, a, &re) || !to_real_val (vm, b, &im))
      return AN_E_TYPE;
    if (ex_b && b.t == AN_T_INT && an_int_val (b) == 0)
    {
      *out = a;
      return AN_OK;
    }
    if (a.t == AN_T_INT && b.t == AN_T_INT && an_int_val (a) >= -32768
        && an_int_val (a) <= 32767 && an_int_val (b) >= -32768
        && an_int_val (b) <= 32767)
    {
      uint32_t hi = (uint32_t)(uint16_t)(int16_t)an_int_val (a);
      uint32_t lo = (uint32_t)(uint16_t)(int16_t)an_int_val (b);
      *out = an_mk (AN_T_CPX, 0, (hi << 16) | lo);
      return AN_OK;
    }
    if (ex_a && ex_b && im == 0.0)
    {
      *out = a;
      return AN_OK;
    }
    {
      uint32_t ref = an_alloc (vm, AN_HK_FLOAT2, 2);
      if (ref == 0u)
        return AN_E_HEAP;
      an_heap_set_word (vm, ref, 0, float_to_bits ((float)re));
      an_heap_set_word (vm, ref, 1, float_to_bits ((float)im));
      *out = an_mk (AN_T_CPX_INEXACT, 0, ref);
      return AN_OK;
    }
  }
  case 277: /* make-polar (r theta) */
  {
    double r, th, re, im;
    uint32_t ref;
    if (!to_real_val (vm, a, &r) || !to_real_val (vm, b, &th))
      return AN_E_TYPE;
    re = r * an_math_cos (th);
    im = r * an_math_sin (th);
    if (im == 0.0)
    {
      *out = an_real (re);
      return AN_OK;
    }
    ref = an_alloc (vm, AN_HK_FLOAT2, 2);
    if (ref == 0u)
      return AN_E_HEAP;
    an_heap_set_word (vm, ref, 0, float_to_bits ((float)re));
    an_heap_set_word (vm, ref, 1, float_to_bits ((float)im));
    *out = an_mk (AN_T_CPX_INEXACT, 0, ref);
    return AN_OK;
  }
  case 278: /* real-part */
    if (a.t == AN_T_CPX)
    {
      *out = an_int ((int16_t)(uint16_t)(a.v >> 16));
      return AN_OK;
    }
    if (a.t == AN_T_CPX_INEXACT)
    {
      *out = an_mk (AN_T_REAL, 0, an_heap_word (vm, a.v, 0));
      return AN_OK;
    }
    if (!an_is_number (a))
      return AN_E_TYPE;
    *out = a;
    return AN_OK;
  case 279: /* imag-part */
    if (a.t == AN_T_CPX)
    {
      *out = an_int ((int16_t)(uint16_t)(a.v & 0xFFFFu));
      return AN_OK;
    }
    if (a.t == AN_T_CPX_INEXACT)
    {
      *out = an_mk (AN_T_REAL, 0, an_heap_word (vm, a.v, 1));
      return AN_OK;
    }
    if (!an_is_number (a))
      return AN_E_TYPE;
    *out = (a.t == AN_T_REAL) ? an_real (0.0) : an_int (0);
    return AN_OK;
  case 280: /* magnitude */
  {
    double re, im;
    if (!cpx_parts (vm, a, &re, &im))
      return AN_E_TYPE;
    *out = an_real (an_math_sqrt (re * re + im * im));
    return AN_OK;
  }
  case 281: /* angle */
  {
    double re, im;
    if (!cpx_parts (vm, a, &re, &im))
      return AN_E_TYPE;
    *out = an_real (an_math_atan2 (im, re));
    return AN_OK;
  }
#endif      /* AN_FEAT_COMPLEX */
#endif      /* !AN_NO_FLOAT */
  case 282: /* bitwise-and */
    if (a.t != AN_T_INT || b.t != AN_T_INT)
      return AN_E_TYPE;
    *out
      = an_int ((int32_t)((uint32_t)an_int_val (a) & (uint32_t)an_int_val (b)));
    return AN_OK;
  case 283: /* bitwise-ior */
    if (a.t != AN_T_INT || b.t != AN_T_INT)
      return AN_E_TYPE;
    *out
      = an_int ((int32_t)((uint32_t)an_int_val (a) | (uint32_t)an_int_val (b)));
    return AN_OK;
  case 284: /* bitwise-xor */
    if (a.t != AN_T_INT || b.t != AN_T_INT)
      return AN_E_TYPE;
    *out
      = an_int ((int32_t)((uint32_t)an_int_val (a) ^ (uint32_t)an_int_val (b)));
    return AN_OK;
  case 285: /* bitwise-not */
    if (a.t != AN_T_INT)
      return AN_E_TYPE;
    *out = an_int ((int32_t)(~(uint32_t)an_int_val (a)));
    return AN_OK;
  case 286: /* arithmetic-shift */
  {
    int32_t v, cnt;
    if (a.t != AN_T_INT || b.t != AN_T_INT)
      return AN_E_TYPE;
    v = an_int_val (a);
    cnt = an_int_val (b);
    if (cnt == 0)
    {
      *out = a;
    }
    else if (cnt > 0)
    {
      *out = (cnt >= 32) ? an_int (0)
                         : an_int ((int32_t)((uint32_t)v << (uint32_t)cnt));
    }
    else
    {
      uint32_t s = (uint32_t)(-(int64_t)cnt);
      if (s >= 31u)
        *out = an_int (v < 0 ? -1 : 0);
      else if (v >= 0)
        *out = an_int ((int32_t)((uint32_t)v >> s));
      else
        *out = an_int ((int32_t)(~((~(uint32_t)v) >> s)));
    }
    return AN_OK;
  }
  case 287: /* %make-read-error (message irritants) */
  {
    uint32_t ref;
    if (!is_str (a) && a.t != AN_T_SYMBOL && a.t != AN_T_DSYM)
      return AN_E_TYPE;
    ref = an_alloc (vm, AN_HK_VECTOR, 4u);
    if (ref == 0u)
      return AN_E_HEAP;
    an_heap_set (vm, ref, 0, a);
    an_heap_set (vm, ref, 2, b);
    *out = an_mk (AN_T_ERROR, 0, ref);
    out->f = AN_ERR_READ;
    return AN_OK;
  }
  case 288: /* symbol->string */
  {
    uint32_t len, i;
    an_obj s;
    if (a.t != AN_T_SYMBOL && a.t != AN_T_DSYM)
      return AN_E_TYPE;
    len = an_seq_len (vm, a);
    st = an_new_bytes (vm, AN_T_MSTRING, len, &s);
    if (st != AN_OK)
      return st;
    for (i = 0u; i < len; i++)
      an_heap_set_byte (vm, s.v, i, an_seq_byte (vm, a, i));
    an_heap_set_byte (vm, s.v, len, 0u);
    *out = s;
    return AN_OK;
  }
  case 289: /* string->symbol */
  {
    uint32_t len, i, pos, end;
    an_obj cur, sym, pair;
    if (!is_str (a))
      return AN_E_TYPE;
    len = an_seq_len (vm, a);
    /* 1. Check static symbol table for exact match (preserves eq? with
     * literals). */
    if (vm->prog != NULL && vm->prog->sym_len > 0u)
    {
      pos = vm->prog->sym_off;
      end = vm->prog->sym_off + vm->prog->sym_len;
      while (pos < end)
      {
        uint32_t slen = 0u;
        while (pos + slen < end && vm->prog->body[pos + slen] != 0u)
          slen++;
        if (slen == len)
        {
          bool match = true;
          for (i = 0u; i < len; i++)
          {
            if (vm->prog->body[pos + i] != an_seq_byte (vm, a, i))
            {
              match = false;
              break;
            }
          }
          if (match)
          {
            *out = an_mk (AN_T_SYMBOL, 0, pos);
            return AN_OK;
          }
        }
        pos += slen + 1u;
      }
    }
    /* 2. Check dynamically interned symbols. */
    cur = vm->dyn_syms;
    while (cur.t == AN_T_PAIR)
    {
      an_obj ds = an_car (vm, cur);
      if (ds.t == AN_T_DSYM && an_seq_len (vm, ds) == len)
      {
        bool match = true;
        for (i = 0u; i < len; i++)
        {
          if (an_seq_byte (vm, ds, i) != an_seq_byte (vm, a, i))
          {
            match = false;
            break;
          }
        }
        if (match)
        {
          *out = ds;
          return AN_OK;
        }
      }
      cur = an_cdr (vm, cur);
    }
    /* 3. Intern new dynamic symbol on the heap. */
    st = an_new_bytes (vm, AN_T_DSYM, len, &sym);
    if (st != AN_OK)
      return st;
    for (i = 0u; i < len; i++)
      an_heap_set_byte (vm, sym.v, i, an_seq_byte (vm, a, i));
    an_heap_set_byte (vm, sym.v, len, 0u);
    if (!an_push_root (vm, sym))
      return AN_E_HEAP;
    {
      uint32_t pref = an_alloc (vm, AN_HK_PAIR, 4u);
      an_pop_roots (vm, 1u);
      if (pref == 0u)
        return AN_E_HEAP;
      an_heap_set (vm, pref, 0u, sym);
      an_heap_set (vm, pref, 2u, vm->dyn_syms);
      pair = an_mk (AN_T_PAIR, 0, pref);
      vm->dyn_syms = pair;
      an_gc_root_barrier (vm, vm->dyn_syms);
    }
    *out = sym;
    return AN_OK;
  }
#if !defined(AN_KERNEL)
  case 290: /* random-bytes */
    return prim_random_bytes (vm, a, out);
  case 291: /* random-integer */
    return prim_random_integer (vm, a, out);
  case 292: /* nvs-get */
    return prim_nvs_get (vm, a, out);
  case 293: /* nvs-set! */
    return prim_nvs_set (vm, a, b, out);
  case 294: /* nvs-delete! */
    return prim_nvs_del (vm, a, out);
  case 295: /* uptime-ms */
    *out = an_int ((int32_t)((os_time_ns () / 1000000ULL) & 0x7FFFFFFFULL));
    return AN_OK;
  case 296: /* sched-me-to-os! */
    os_yield ();
    *out = an_unspec ();
    return AN_OK;
#endif
  default:
    if (pn >= AN_HELPER_BASE && pn < AN_HELPER_BASE + 64u)
      return an_helper_call (vm, pn, args, out);
    return AN_E_UNSUPPORTED;
  }
}

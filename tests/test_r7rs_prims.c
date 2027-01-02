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
/* Unit tests for newly implemented R7RS reserved-slot primitives. */
#include "../core/an.h"
#include "../core/an_internal.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint32_t g_checks = 0u;
static uint32_t g_fail = 0u;

#define CHECK_EQ(cond, msg)                                  \
  do                                                         \
  {                                                          \
    g_checks++;                                              \
    if (!(cond))                                             \
    {                                                        \
      fprintf (stderr, "FAIL line %d: %s\n", __LINE__, msg); \
      g_fail++;                                              \
    }                                                        \
  } while (0)

static an_obj mk_rat (int32_t num, int32_t den)
{
  uint8_t t = (num < 0) ? AN_T_RAT_NEG : AN_T_RAT_POS;
  uint32_t an = (uint32_t)(num < 0 ? -num : num);
  return an_mk (t, 0, (an << 16) | (uint32_t)den);
}

static void init_vm (an_vm *vm, an_prog *prog, an_obj *globals, uint32_t ng)
{
  an_config cfg;
  memset (vm, 0, sizeof (*vm));
  memset (prog, 0, sizeof (*prog));
  memset (globals, 0, ng * sizeof (an_obj));
  prog->tier = AN_TIER_FULL;
  prog->nglobals = 0u;
  memset (&cfg, 0, sizeof (cfg));
  cfg.stack_slots = 256u;
  cfg.heap_bytes = 32768u;
  cfg.depth_limit = 64u;
  cfg.tier = AN_TIER_FULL;
  CHECK_EQ (an_vm_init (vm, prog, &cfg) == AN_OK, "an_vm_init");
  vm->unlimited = true;
  (void)globals;
}

static void check_values2_int (an_vm *vm, an_obj v, int32_t e0, int32_t e1,
                               const char *msg)
{
  CHECK_EQ (v.t == AN_T_VALUES, msg);
  if (v.t != AN_T_VALUES)
    return;
  an_obj p0 = an_mk (AN_T_PAIR, 0, v.v);
  an_obj v0 = an_car (vm, p0);
  an_obj p1 = an_cdr (vm, p0);
  CHECK_EQ (p1.t == AN_T_PAIR, msg);
  if (p1.t != AN_T_PAIR)
    return;
  an_obj v1 = an_car (vm, p1);
  CHECK_EQ (an_cdr (vm, p1).t == AN_T_NULL, msg);
  CHECK_EQ (v0.t == AN_T_INT && an_int_val (v0) == e0, msg);
  CHECK_EQ (v1.t == AN_T_INT && an_int_val (v1) == e1, msg);
}

static void test_numeric_prims (void)
{
  an_vm vm;
  an_prog prog;
  an_obj globals[4];
  an_obj args[3] = {an_null (), an_null (), an_null ()};
  an_obj out, tmp, tmp2;
  init_vm (&vm, &prog, globals, 4u);

  /* 81: floor/ */
  args[0] = an_int (-13);
  args[1] = an_int (4);
  CHECK_EQ (an_prim_call (&vm, 81, args, &out) == AN_OK, "floor/ -13 4");
  check_values2_int (&vm, out, -4, 3, "floor/ -13 4 == (-4, 3)");

  args[0] = an_int (13);
  args[1] = an_int (-4);
  CHECK_EQ (an_prim_call (&vm, 81, args, &out) == AN_OK, "floor/ 13 -4");
  check_values2_int (&vm, out, -4, -3, "floor/ 13 -4 == (-4, -3)");

  /* 88: truncate/ */
  args[0] = an_int (-13);
  args[1] = an_int (4);
  CHECK_EQ (an_prim_call (&vm, 88, args, &out) == AN_OK, "truncate/ -13 4");
  check_values2_int (&vm, out, -3, -1, "truncate/ -13 4 == (-3, -1)");

  args[0] = an_int (13);
  args[1] = an_int (-4);
  CHECK_EQ (an_prim_call (&vm, 88, args, &out) == AN_OK, "truncate/ 13 -4");
  check_values2_int (&vm, out, -3, 1, "truncate/ 13 -4 == (-3, 1)");

  /* Bignum floor/ and truncate/ */
  {
    an_obj big;
    args[0] = an_int (2);
    args[1] = an_int (70);
    CHECK_EQ (an_prim_call (&vm, 105, args, &big) == AN_OK, "expt 2 70");
    CHECK_EQ (big.t == AN_T_BIGNUM, "2^70 is bignum");
    args[0] = big;
    args[1] = an_int (7);
    CHECK_EQ (an_prim_call (&vm, 81, args, &out) == AN_OK, "floor/ 2^70 7");
    CHECK_EQ (out.t == AN_T_VALUES, "floor/ bignum returns values");
    an_obj q = an_car (&vm, an_mk (AN_T_PAIR, 0, out.v));
    an_obj r = an_car (&vm, an_cdr (&vm, an_mk (AN_T_PAIR, 0, out.v)));
    /* Verify q * 7 + r == 2^70 */
    args[0] = q;
    args[1] = an_int (7);
    CHECK_EQ (an_prim_call (&vm, 4, args, &tmp) == AN_OK, "q * 7");
    args[0] = tmp;
    args[1] = r;
    CHECK_EQ (an_prim_call (&vm, 2, args, &tmp2) == AN_OK, "q*7 + r");
    args[0] = tmp2;
    args[1] = big;
    CHECK_EQ (an_prim_call (&vm, 9, args, &tmp) == AN_OK, "q*7+r == 2^70");
    CHECK_EQ (tmp.t == AN_T_BOOL && tmp.v == 1u, "floor/ bignum identity");
  }

  /* 104: exact-integer-sqrt */
  args[0] = an_int (0);
  CHECK_EQ (an_prim_call (&vm, 104, args, &out) == AN_OK, "isqrt 0");
  check_values2_int (&vm, out, 0, 0, "isqrt 0 == (0, 0)");

  args[0] = an_int (1);
  CHECK_EQ (an_prim_call (&vm, 104, args, &out) == AN_OK, "isqrt 1");
  check_values2_int (&vm, out, 1, 0, "isqrt 1 == (1, 0)");

  args[0] = an_int (14);
  CHECK_EQ (an_prim_call (&vm, 104, args, &out) == AN_OK, "isqrt 14");
  check_values2_int (&vm, out, 3, 5, "isqrt 14 == (3, 5)");

  args[0] = an_int (16);
  CHECK_EQ (an_prim_call (&vm, 104, args, &out) == AN_OK, "isqrt 16");
  check_values2_int (&vm, out, 4, 0, "isqrt 16 == (4, 0)");

  /* Bignum exact-integer-sqrt: k = 2^80 + 12345 */
  {
    an_obj k, s, r, s2, sum;
    args[0] = an_int (2);
    args[1] = an_int (80);
    CHECK_EQ (an_prim_call (&vm, 105, args, &k) == AN_OK, "expt 2 80");
    args[0] = k;
    args[1] = an_int (12345);
    CHECK_EQ (an_prim_call (&vm, 2, args, &k) == AN_OK, "2^80 + 12345");
    args[0] = k;
    CHECK_EQ (an_prim_call (&vm, 104, args, &out) == AN_OK, "isqrt bignum");
    CHECK_EQ (out.t == AN_T_VALUES, "isqrt bignum values");
    s = an_car (&vm, an_mk (AN_T_PAIR, 0, out.v));
    r = an_car (&vm, an_cdr (&vm, an_mk (AN_T_PAIR, 0, out.v)));
    /* s^2 + r == k */
    args[0] = s;
    args[1] = s;
    CHECK_EQ (an_prim_call (&vm, 4, args, &s2) == AN_OK, "s*s");
    args[0] = s2;
    args[1] = r;
    CHECK_EQ (an_prim_call (&vm, 2, args, &sum) == AN_OK, "s*s + r");
    args[0] = sum;
    args[1] = k;
    CHECK_EQ (an_prim_call (&vm, 9, args, &tmp) == AN_OK, "s^2+r == k");
    CHECK_EQ (tmp.t == AN_T_BOOL && tmp.v == 1u, "isqrt identity");
    /* r <= 2*s */
    args[0] = s;
    args[1] = an_int (2);
    CHECK_EQ (an_prim_call (&vm, 4, args, &tmp) == AN_OK, "2*s");
    args[0] = r;
    args[1] = tmp;
    CHECK_EQ (an_prim_call (&vm, 12, args, &tmp2) == AN_OK, "r <= 2*s");
    CHECK_EQ (tmp2.t == AN_T_BOOL && tmp2.v == 1u, "isqrt remainder bound");
  }

  /* 85: rationalize */
  args[0] = mk_rat (3, 10);
  args[1] = mk_rat (1, 10);
  CHECK_EQ (an_prim_call (&vm, 85, args, &out) == AN_OK,
            "rationalize 3/10 1/10");
  CHECK_EQ (out.t == AN_T_RAT_POS && (out.v >> 16) == 1u
              && (out.v & 0xFFFFu) == 3u,
            "rationalize 3/10 1/10 == 1/3");

  args[0] = mk_rat (-3, 10);
  args[1] = mk_rat (1, 10);
  CHECK_EQ (an_prim_call (&vm, 85, args, &out) == AN_OK,
            "rationalize -3/10 1/10");
  CHECK_EQ (out.t == AN_T_RAT_NEG && (out.v >> 16) == 1u
              && (out.v & 0xFFFFu) == 3u,
            "rationalize -3/10 1/10 == -1/3");

  args[0] = mk_rat (1, 10);
  args[1] = mk_rat (1, 5);
  CHECK_EQ (an_prim_call (&vm, 85, args, &out) == AN_OK,
            "rationalize 1/10 1/5");
  CHECK_EQ (out.t == AN_T_INT && an_int_val (out) == 0,
            "rationalize 1/10 1/5 == 0");

  an_vm_fini (&vm);
}

static void test_error_and_string_prims (void)
{
  an_vm vm;
  an_prog prog;
  an_obj globals[4];
  an_obj args[3] = {an_null (), an_null (), an_null ()};
  an_obj err_gen, err_read, err_file, out;
  init_vm (&vm, &prog, globals, 4u);

  args[0] = an_mk (AN_T_SYMBOL, 0, 0);
  args[1] = an_null ();
  CHECK_EQ (an_prim_call (&vm, 48, args, &err_gen) == AN_OK, "%error generic");
  err_read = err_gen;
  err_read.f = AN_ERR_READ;
  err_file = err_gen;
  err_file.f = AN_ERR_FILE;

  args[0] = err_gen;
  CHECK_EQ (an_prim_call (&vm, 52, args, &out) == AN_OK && out.v == 0u,
            "read-error? false on generic");
  CHECK_EQ (an_prim_call (&vm, 53, args, &out) == AN_OK && out.v == 0u,
            "file-error? false on generic");

  args[0] = err_read;
  CHECK_EQ (an_prim_call (&vm, 52, args, &out) == AN_OK && out.v == 1u,
            "read-error? true on AN_ERR_READ");
  CHECK_EQ (an_prim_call (&vm, 53, args, &out) == AN_OK && out.v == 0u,
            "file-error? false on AN_ERR_READ");

  args[0] = err_file;
  CHECK_EQ (an_prim_call (&vm, 52, args, &out) == AN_OK && out.v == 0u,
            "read-error? false on AN_ERR_FILE");
  CHECK_EQ (an_prim_call (&vm, 53, args, &out) == AN_OK && out.v == 1u,
            "file-error? true on AN_ERR_FILE");

  /* 109: string (ASCII and UTF-8) */
  args[0] = an_mk (AN_T_CHAR, 0, 'A');
  CHECK_EQ (an_prim_call (&vm, 109, args, &out) == AN_OK, "string 'A'");
  CHECK_EQ (out.t == AN_T_MSTRING && an_seq_len (&vm, out) == 1u
              && an_seq_byte (&vm, out, 0) == 'A',
            "string 'A' bytes");

  args[0] = an_mk (AN_T_CHAR, 0, 0x00E9u); /* e-acute: C3 A9 */
  CHECK_EQ (an_prim_call (&vm, 109, args, &out) == AN_OK, "string U+00E9");
  CHECK_EQ (out.t == AN_T_MSTRING && an_seq_len (&vm, out) == 2u
              && an_seq_byte (&vm, out, 0) == 0xC3u
              && an_seq_byte (&vm, out, 1) == 0xA9u,
            "string U+00E9 UTF-8");

  args[0] = an_mk (AN_T_CHAR, 0, 0x4E2Du); /* CJK: E4 B8 AD */
  CHECK_EQ (an_prim_call (&vm, 109, args, &out) == AN_OK, "string U+4E2D");
  CHECK_EQ (out.t == AN_T_MSTRING && an_seq_len (&vm, out) == 3u
              && an_seq_byte (&vm, out, 0) == 0xE4u
              && an_seq_byte (&vm, out, 1) == 0xB8u
              && an_seq_byte (&vm, out, 2) == 0xADu,
            "string U+4E2D UTF-8");

  args[0] = an_mk (AN_T_CHAR, 0, 0x1F600u); /* F0 9F 98 80 */
  CHECK_EQ (an_prim_call (&vm, 109, args, &out) == AN_OK, "string U+1F600");
  CHECK_EQ (out.t == AN_T_MSTRING && an_seq_len (&vm, out) == 4u
              && an_seq_byte (&vm, out, 0) == 0xF0u
              && an_seq_byte (&vm, out, 1) == 0x9Fu
              && an_seq_byte (&vm, out, 2) == 0x98u
              && an_seq_byte (&vm, out, 3) == 0x80u,
            "string U+1F600 UTF-8");

#if AN_FEAT_UTF8
  /* UTF-8 list->string, string-length, string-ref, substring, %make-string */
  {
    an_obj l = an_null (), s, sub, ms;
    CHECK_EQ (an_cons (&vm, an_mk (AN_T_CHAR, 0, 0x1F600u), l, &l) == AN_OK,
              "cons U+1F600");
    CHECK_EQ (an_cons (&vm, an_mk (AN_T_CHAR, 0, 0x4E2Du), l, &l) == AN_OK,
              "cons U+4E2D");
    CHECK_EQ (an_cons (&vm, an_mk (AN_T_CHAR, 0, 0x00E9u), l, &l) == AN_OK,
              "cons U+00E9");
    CHECK_EQ (an_cons (&vm, an_mk (AN_T_CHAR, 0, 'A'), l, &l) == AN_OK,
              "cons 'A'");
    args[0] = l;
    CHECK_EQ (an_prim_call (&vm, 37, args, &s) == AN_OK, "list->string utf8");
    CHECK_EQ (an_seq_len (&vm, s) == 10u, "utf8 byte len 1+2+3+4=10");
    args[0] = s;
    CHECK_EQ (an_prim_call (&vm, 110, args, &out) == AN_OK && out.t == AN_T_INT
                && an_int_val (out) == 4,
              "string-length utf8 == 4");
    args[1] = an_int (2);
    CHECK_EQ (an_prim_call (&vm, 111, args, &out) == AN_OK && out.t == AN_T_CHAR
                && out.v == 0x4E2Du,
              "string-ref utf8[2] == U+4E2D");
    args[1] = an_int (3);
    CHECK_EQ (an_prim_call (&vm, 111, args, &out) == AN_OK && out.t == AN_T_CHAR
                && out.v == 0x1F600u,
              "string-ref utf8[3] == U+1F600");
    args[1] = an_int (1);
    args[2] = an_int (3);
    CHECK_EQ (an_prim_call (&vm, 114, args, &sub) == AN_OK,
              "substring utf8 1..3");
    args[0] = sub;
    CHECK_EQ (an_prim_call (&vm, 110, args, &out) == AN_OK && out.t == AN_T_INT
                && an_int_val (out) == 2,
              "substring utf8 len == 2");
    args[1] = an_int (0);
    CHECK_EQ (an_prim_call (&vm, 111, args, &out) == AN_OK && out.t == AN_T_CHAR
                && out.v == 0x00E9u,
              "substring utf8[0] == U+00E9");
    /* %make-string with 3-byte char */
    args[0] = an_int (3);
    args[1] = an_mk (AN_T_CHAR, 0, 0x4E2Du);
    CHECK_EQ (an_prim_call (&vm, 108, args, &ms) == AN_OK, "%make-string utf8");
    CHECK_EQ (an_seq_len (&vm, ms) == 9u, "%make-string utf8 byte len 9");
    args[0] = ms;
    CHECK_EQ (an_prim_call (&vm, 110, args, &out) == AN_OK && out.t == AN_T_INT
                && an_int_val (out) == 3,
              "%make-string utf8 char len 3");
    /* string-set! shrinking U+4E2D (3B) -> 'X' (1B) */
    args[0] = ms;
    args[1] = an_int (1);
    args[2] = an_mk (AN_T_CHAR, 0, 'X');
    CHECK_EQ (an_prim_call (&vm, 112, args, &out) == AN_OK,
              "string-set! shrink utf8");
    CHECK_EQ (an_seq_len (&vm, ms) == 7u, "string-set! shrunk byte len 7");
    CHECK_EQ (an_prim_call (&vm, 111, args, &out) == AN_OK && out.t == AN_T_CHAR
                && out.v == 'X',
              "string-set! readback 'X'");
  }
#endif

  an_vm_fini (&vm);
}

/* Helper to run an in-memory IR program */
static an_status run_ir (uint32_t *ir, uint32_t ir_len, uint32_t *pool,
                         uint32_t pool_len, an_fn *fns, uint32_t nfns,
                         uint16_t fn_init, uint16_t fn_main, uint32_t ng,
                         an_obj *result_out, an_obj *globals_out)
{
  an_vm vm;
  an_prog prog;
  an_config cfg;
  an_status st;
  memset (&prog, 0, sizeof (prog));
  prog.tier = AN_TIER_FULL;
  prog.ir = ir;
  prog.ir_len = ir_len;
  prog.pool = pool;
  prog.pool_len = pool_len;
  prog.fns = fns;
  prog.nfns = (uint16_t)nfns;
  prog.fn_init = fn_init;
  prog.fn_main = fn_main;
  prog.nglobals = (uint16_t)ng;
  memset (&cfg, 0, sizeof (cfg));
  cfg.stack_slots = 256u;
  cfg.heap_bytes = 32768u;
  cfg.depth_limit = 64u;
  cfg.tier = AN_TIER_FULL;
  st = an_vm_init (&vm, &prog, &cfg);
  if (st != AN_OK)
    return st;
  st = an_vm_run (&vm);
  if (result_out != NULL)
    *result_out = vm.result;
  if (globals_out != NULL && vm.globals != NULL)
    memcpy (globals_out, vm.globals, ng * sizeof (an_obj));
  an_vm_fini (&vm);
  return st;
}

static void test_dynamic_wind_and_raise_cont (void)
{
  /*
   * Test 1: dynamic-wind normal return
   *   global[0] = trace log integer (trace = trace * 10 + digit)
   *   before() -> trace = trace*10 + 1
   *   thunk()  -> trace = trace*10 + 2; return 42
   *   after()  -> trace = trace*10 + 3
   * Expected: result = 42, global[0] = 123
   */
  uint32_t pool[] = {0u, 10u, 1u, 2u, 3u, 42u, 99u, 7u};
  uint32_t ir_norm[] = {
    /* 0: main */
    AN_IR (OP_INT, 0, 0),
    AN_IR (OP_GLOBAL_SET, 0, 0),
    AN_IR (OP_POP, 0, 0),
    AN_IR (OP_PROC, 0, 1),  /* before */
    AN_IR (OP_PROC, 0, 2),  /* thunk */
    AN_IR (OP_PROC, 0, 3),  /* after */
    AN_IR (OP_PRIM, 0, 54), /* dynamic-wind */
    AN_IR (OP_HALT, 0, 0),
    /* 8: before (arity 1: k) */
    AN_IR (OP_GLOBAL, 0, 0),
    AN_IR (OP_INT, 0, 1),
    AN_IR (OP_PRIM, 0, 4), /* * */
    AN_IR (OP_INT, 0, 2),
    AN_IR (OP_PRIM, 0, 2), /* + */
    AN_IR (OP_GLOBAL_SET, 0, 0),
    AN_IR (OP_RET, 0, 0),
    /* 15: thunk (arity 1: k) */
    AN_IR (OP_GLOBAL, 0, 0),
    AN_IR (OP_INT, 0, 1),
    AN_IR (OP_PRIM, 0, 4),
    AN_IR (OP_INT, 0, 3),
    AN_IR (OP_PRIM, 0, 2),
    AN_IR (OP_GLOBAL_SET, 0, 0),
    AN_IR (OP_POP, 0, 0),
    AN_IR (OP_INT, 0, 5), /* 42 */
    AN_IR (OP_RET, 0, 0),
    /* 24: after (arity 1: k) */
    AN_IR (OP_GLOBAL, 0, 0),
    AN_IR (OP_INT, 0, 1),
    AN_IR (OP_PRIM, 0, 4),
    AN_IR (OP_INT, 0, 4),
    AN_IR (OP_PRIM, 0, 2),
    AN_IR (OP_GLOBAL_SET, 0, 0),
    AN_IR (OP_RET, 0, 0),
    /* 31: init (push 1 global, halt) */
    AN_IR (OP_INT, 0, 0),
    AN_IR (OP_HALT, 0, 0),
  };
  an_fn fns_norm[] = {
    {0, 16, 0, 0, 0, 0},  {8, 16, 1, 1, 0, 0},  {15, 16, 1, 1, 0, 0},
    {24, 16, 1, 1, 0, 0}, {31, 16, 0, 0, 0, 0},
  };
  an_obj res = an_null (), globs[2];
  an_status st = run_ir (ir_norm, (uint32_t)(sizeof (ir_norm) / 4u), pool,
                         (uint32_t)(sizeof (pool) / 4u), fns_norm, 5u, 4u, 0u,
                         1u, &res, globs);
  CHECK_EQ (st == AN_OK, "dynamic-wind normal halts");
  CHECK_EQ (res.t == AN_T_INT && an_int_val (res) == 42,
            "dynamic-wind normal returns 42");
  CHECK_EQ (globs[0].t == AN_T_INT && an_int_val (globs[0]) == 123,
            "dynamic-wind normal order 1->2->3");

  /*
   * Test 2: dynamic-wind unwind on raise caught by outer %guard
   *   global[0] = trace log
   *   guard body calls dynamic-wind(before=1, thunk_raise=2+raise(99), after=3)
   *   guard handler appends 4 and returns raised value
   * Expected: result = 99, global[0] = 1234
   */
  uint32_t ir_unwind[] = {
    /* 0: main */
    AN_IR (OP_INT, 0, 0),
    AN_IR (OP_GLOBAL_SET, 0, 0),
    AN_IR (OP_POP, 0, 0),
    AN_IR (OP_PROC, 0, 1),   /* guard body */
    AN_IR (OP_PROC, 0, 5),   /* guard handler */
    AN_IR (OP_PRIM, 0, 201), /* %guard */
    AN_IR (OP_HALT, 0, 0),
    /* 7: guard body */
    AN_IR (OP_PROC, 0, 2),  /* before */
    AN_IR (OP_PROC, 0, 3),  /* thunk_raise */
    AN_IR (OP_PROC, 0, 4),  /* after */
    AN_IR (OP_PRIM, 0, 54), /* dynamic-wind */
    AN_IR (OP_RET, 0, 0),
    /* 12: before */
    AN_IR (OP_GLOBAL, 0, 0),
    AN_IR (OP_INT, 0, 1),
    AN_IR (OP_PRIM, 0, 4),
    AN_IR (OP_INT, 0, 2),
    AN_IR (OP_PRIM, 0, 2),
    AN_IR (OP_GLOBAL_SET, 0, 0),
    AN_IR (OP_RET, 0, 0),
    /* 19: thunk_raise */
    AN_IR (OP_GLOBAL, 0, 0),
    AN_IR (OP_INT, 0, 1),
    AN_IR (OP_PRIM, 0, 4),
    AN_IR (OP_INT, 0, 3),
    AN_IR (OP_PRIM, 0, 2),
    AN_IR (OP_GLOBAL_SET, 0, 0),
    AN_IR (OP_POP, 0, 0),
    AN_IR (OP_INT, 0, 6),   /* 99 */
    AN_IR (OP_PRIM, 0, 46), /* raise */
    AN_IR (OP_RET, 0, 0),
    /* 29: after */
    AN_IR (OP_GLOBAL, 0, 0),
    AN_IR (OP_INT, 0, 1),
    AN_IR (OP_PRIM, 0, 4),
    AN_IR (OP_INT, 0, 4),
    AN_IR (OP_PRIM, 0, 2),
    AN_IR (OP_GLOBAL_SET, 0, 0),
    AN_IR (OP_RET, 0, 0),
    /* 36: handler (arity 2: k, obj) */
    AN_IR (OP_GLOBAL, 0, 0),
    AN_IR (OP_INT, 0, 1),
    AN_IR (OP_PRIM, 0, 4),
    AN_IR (OP_INT, 0, 4),
    AN_IR (OP_INT, 0, 2),
    AN_IR (OP_PRIM, 0, 2), /* 4 */
    AN_IR (OP_PRIM, 0, 2),
    AN_IR (OP_GLOBAL_SET, 0, 0),
    AN_IR (OP_POP, 0, 0),
    AN_IR (OP_LOCAL, 0, 1), /* obj */
    AN_IR (OP_RET, 0, 0),
    /* 47: init (push 1 global, halt) */
    AN_IR (OP_INT, 0, 0),
    AN_IR (OP_HALT, 0, 0),
  };
  an_fn fns_unwind[] = {
    {0, 16, 0, 0, 0, 0},  {7, 16, 1, 1, 0, 0},  {12, 16, 1, 1, 0, 0},
    {19, 16, 1, 1, 0, 0}, {29, 16, 1, 1, 0, 0}, {36, 16, 2, 2, 0, 0},
    {47, 16, 0, 0, 0, 0},
  };
  st = run_ir (ir_unwind, (uint32_t)(sizeof (ir_unwind) / 4u), pool,
               (uint32_t)(sizeof (pool) / 4u), fns_unwind, 7u, 6u, 0u, 1u, &res,
               globs);
  CHECK_EQ (st == AN_OK, "dynamic-wind unwind halts");
  CHECK_EQ (res.t == AN_T_INT && an_int_val (res) == 99,
            "dynamic-wind unwind returns raised 99");
  CHECK_EQ (globs[0].t == AN_T_INT && an_int_val (globs[0]) == 1234,
            "dynamic-wind unwind order 1->2->3->4");

  /*
   * Test 3: raise-continuable resumes caller with handler return value
   *   with-exception-handler(h(x) = x + 1, thunk = raise-continuable(41) + 7)
   * Expected: result = (41 + 1) + 7 = 49
   */
  uint32_t pool_rc[] = {41u, 1u, 7u};
  uint32_t ir_rc[] = {
    /* 0: main */
    AN_IR (OP_PROC, 0, 1),  /* handler */
    AN_IR (OP_PROC, 0, 2),  /* thunk */
    AN_IR (OP_PRIM, 0, 45), /* with-exception-handler */
    AN_IR (OP_HALT, 0, 0),
    /* 4: handler (arity 2: k, x) -> x + 1 */
    AN_IR (OP_LOCAL, 0, 1),
    AN_IR (OP_INT, 0, 1),
    AN_IR (OP_PRIM, 0, 2),
    AN_IR (OP_RET, 0, 0),
    /* 8: thunk (arity 1: k) -> raise-continuable(41) + 7 */
    AN_IR (OP_INT, 0, 0),
    AN_IR (OP_PRIM, 0, 47), /* raise-continuable */
    AN_IR (OP_INT, 0, 2),
    AN_IR (OP_PRIM, 0, 2),
    AN_IR (OP_RET, 0, 0),
    /* 13: init (0 globals, halt) */
    AN_IR (OP_HALT, 0, 0),
  };
  an_fn fns_rc[] = {
    {0, 16, 0, 0, 0, 0},
    {4, 16, 2, 2, 0, 0},
    {8, 16, 1, 1, 0, 0},
    {13, 16, 0, 0, 0, 0},
  };
  st = run_ir (ir_rc, (uint32_t)(sizeof (ir_rc) / 4u), pool_rc,
               (uint32_t)(sizeof (pool_rc) / 4u), fns_rc, 4u, 3u, 0u, 0u, &res,
               NULL);
  CHECK_EQ (st == AN_OK, "raise-continuable halts");
  CHECK_EQ (res.t == AN_T_INT && an_int_val (res) == 49,
            "raise-continuable resumes with 42 + 7 = 49");
}

static void test_ports (void)
{
#if AN_FEAT_PORTS
  an_vm vm;
  an_prog prog;
  an_obj globals[4];
  an_obj out_p, in_p, str, bv_out, bv_in, bv, ch, b;
  init_vm (&vm, &prog, globals, 4u);

  CHECK_EQ (vm.cur_in.t == AN_T_PORT && (vm.cur_in.f & AN_PORT_IN) != 0u,
            "cur_in initialized");
  CHECK_EQ (vm.cur_out.t == AN_T_PORT && (vm.cur_out.f & AN_PORT_OUT) != 0u,
            "cur_out initialized");
  CHECK_EQ (vm.cur_err.t == AN_T_PORT && (vm.cur_err.f & AN_PORT_OUT) != 0u,
            "cur_err initialized");

  /* Output string port -> UTF-8 writes -> get-output-string -> input port */
  CHECK_EQ (an_port_open_string_out (&vm, &out_p) == AN_OK, "open string out");
  CHECK_EQ (an_push_root (&vm, out_p), "root out_p");
  CHECK_EQ (an_port_write_char (&vm, out_p, 'A') == AN_OK, "write 'A'");
  CHECK_EQ (an_port_write_char (&vm, out_p, 0x4E2Du) == AN_OK, "write U+4E2D");
  CHECK_EQ (an_port_write_char (&vm, out_p, 0x1F600u) == AN_OK,
            "write U+1F600");
  CHECK_EQ (an_port_get_output_string (&vm, out_p, &str) == AN_OK,
            "get-output-string");
  CHECK_EQ (an_seq_len (&vm, str) == 8u, "port string byte len 1+3+4=8");

  CHECK_EQ (an_port_open_string_in (&vm, str, &in_p) == AN_OK,
            "open string in");
  CHECK_EQ (an_port_peek_char (&vm, in_p, &ch) == AN_OK && ch.t == AN_T_CHAR
              && ch.v == 'A',
            "peek-char 'A'");
  CHECK_EQ (an_port_read_char (&vm, in_p, &ch) == AN_OK && ch.t == AN_T_CHAR
              && ch.v == 'A',
            "read-char 'A'");
  CHECK_EQ (an_port_peek_char (&vm, in_p, &ch) == AN_OK && ch.t == AN_T_CHAR
              && ch.v == 0x4E2Du,
            "peek-char U+4E2D");
  CHECK_EQ (an_port_read_char (&vm, in_p, &ch) == AN_OK && ch.t == AN_T_CHAR
              && ch.v == 0x4E2Du,
            "read-char U+4E2D");
  CHECK_EQ (an_port_read_char (&vm, in_p, &ch) == AN_OK && ch.t == AN_T_CHAR
              && ch.v == 0x1F600u,
            "read-char U+1F600");
  CHECK_EQ (an_port_read_char (&vm, in_p, &ch) == AN_OK && ch.t == AN_T_EOF,
            "read-char EOF");
  an_pop_roots (&vm, 1u);

  /* Binary bytevector ports + peek-u8 / read-u8 / write-u8 */
  CHECK_EQ (an_port_open_bv_out (&vm, &bv_out) == AN_OK, "open bv out");
  CHECK_EQ (an_port_write_u8 (&vm, bv_out, 0xCAu) == AN_OK, "write-u8 CA");
  CHECK_EQ (an_port_write_u8 (&vm, bv_out, 0xFEu) == AN_OK, "write-u8 FE");
  CHECK_EQ (an_port_get_output_bv (&vm, bv_out, &bv) == AN_OK, "get-output-bv");
  CHECK_EQ (an_seq_len (&vm, bv) == 2u, "bv len 2");
  CHECK_EQ (an_port_open_bv_in (&vm, bv, &bv_in) == AN_OK, "open bv in");
  CHECK_EQ (an_port_peek_u8 (&vm, bv_in, &b) == AN_OK && b.t == AN_T_INT
              && an_int_val (b) == 0xCA,
            "peek-u8 CA");
  CHECK_EQ (an_port_read_u8 (&vm, bv_in, &b) == AN_OK && b.t == AN_T_INT
              && an_int_val (b) == 0xCA,
            "read-u8 CA");
  CHECK_EQ (an_port_read_u8 (&vm, bv_in, &b) == AN_OK && b.t == AN_T_INT
              && an_int_val (b) == 0xFE,
            "read-u8 FE");
  CHECK_EQ (an_port_read_u8 (&vm, bv_in, &b) == AN_OK && b.t == AN_T_EOF,
            "read-u8 EOF");
  CHECK_EQ (an_port_close (&vm, bv_in) == AN_OK, "close-port");

  /* Exercise R7RS port primitives 236..263 through an_prim_call */
  {
    an_obj args[3] = {an_null (), an_null (), an_null ()};
    an_obj out, p_str_out, p_str_in, p_bv_out, p_bv_in, eof_obj, s2, bv2;

    CHECK_EQ (an_prim_call (&vm, 236, args, &eof_obj) == AN_OK
                && eof_obj.t == AN_T_EOF,
              "prim 236 eof-object");
    args[0] = eof_obj;
    CHECK_EQ (an_prim_call (&vm, 237, args, &out) == AN_OK && out.v == 1u,
              "prim 237 eof-object? true");
    args[0] = an_int (0);
    CHECK_EQ (an_prim_call (&vm, 237, args, &out) == AN_OK && out.v == 0u,
              "prim 237 eof-object? false");

    CHECK_EQ (an_prim_call (&vm, 245, args, &out) == AN_OK
                && out.t == AN_T_PORT,
              "prim 245 current-input-port");
    CHECK_EQ (an_prim_call (&vm, 246, args, &out) == AN_OK
                && out.t == AN_T_PORT,
              "prim 246 current-output-port");
    CHECK_EQ (an_prim_call (&vm, 247, args, &out) == AN_OK
                && out.t == AN_T_PORT,
              "prim 247 current-error-port");

    /* String output/input port roundtrip via prims */
    CHECK_EQ (an_prim_call (&vm, 249, args, &p_str_out) == AN_OK,
              "prim 249 open-output-string");
    args[0] = p_str_out;
    CHECK_EQ (an_prim_call (&vm, 238, args, &out) == AN_OK && out.v == 1u,
              "prim 238 port?");
    CHECK_EQ (an_prim_call (&vm, 239, args, &out) == AN_OK && out.v == 0u,
              "prim 239 input-port? false");
    CHECK_EQ (an_prim_call (&vm, 240, args, &out) == AN_OK && out.v == 1u,
              "prim 240 output-port? true");
    CHECK_EQ (an_prim_call (&vm, 241, args, &out) == AN_OK && out.v == 1u,
              "prim 241 textual-port? true");
    CHECK_EQ (an_prim_call (&vm, 242, args, &out) == AN_OK && out.v == 0u,
              "prim 242 binary-port? false");
    CHECK_EQ (an_prim_call (&vm, 244, args, &out) == AN_OK && out.v == 1u,
              "prim 244 output-port-open? true");

    args[0] = an_mk (AN_T_CHAR, 0, 'Z');
    args[1] = p_str_out;
    CHECK_EQ (an_prim_call (&vm, 258, args, &out) == AN_OK,
              "prim 258 %port-write-char");
    args[0] = str; /* "A\u4E2D\U0001F600" */
    args[1] = p_str_out;
    CHECK_EQ (an_prim_call (&vm, 259, args, &out) == AN_OK,
              "prim 259 %port-write-string");
    args[0] = p_str_out;
    CHECK_EQ (an_prim_call (&vm, 250, args, &s2) == AN_OK
                && an_seq_len (&vm, s2) == 9u,
              "prim 250 get-output-string");

    args[0] = s2;
    CHECK_EQ (an_prim_call (&vm, 248, args, &p_str_in) == AN_OK,
              "prim 248 open-input-string");
    args[0] = p_str_in;
    CHECK_EQ (an_prim_call (&vm, 243, args, &out) == AN_OK && out.v == 1u,
              "prim 243 input-port-open? true");
    CHECK_EQ (an_prim_call (&vm, 257, args, &out) == AN_OK && out.t == AN_T_CHAR
                && out.v == 'Z',
              "prim 257 %port-peek-char");
    CHECK_EQ (an_prim_call (&vm, 256, args, &out) == AN_OK && out.t == AN_T_CHAR
                && out.v == 'Z',
              "prim 256 %port-read-char");
    /* Close via prim 255 and check shared alias reports closed */
    CHECK_EQ (an_prim_call (&vm, 255, args, &out) == AN_OK,
              "prim 255 close-port");
    CHECK_EQ (an_prim_call (&vm, 243, args, &out) == AN_OK && out.v == 0u,
              "prim 243 input-port-open? false after close");

    /* Bytevector output/input port roundtrip via prims */
    CHECK_EQ (an_prim_call (&vm, 252, args, &p_bv_out) == AN_OK,
              "prim 252 open-output-bytevector");
    args[0] = p_bv_out;
    CHECK_EQ (an_prim_call (&vm, 242, args, &out) == AN_OK && out.v == 1u,
              "prim 242 binary-port? true");
    args[0] = an_int (0x55);
    args[1] = p_bv_out;
    CHECK_EQ (an_prim_call (&vm, 262, args, &out) == AN_OK,
              "prim 262 %port-write-u8");
    args[0] = bv; /* CA FE */
    args[1] = p_bv_out;
    CHECK_EQ (an_prim_call (&vm, 263, args, &out) == AN_OK,
              "prim 263 %port-write-bytevector");
    args[0] = p_bv_out;
    CHECK_EQ (an_prim_call (&vm, 253, args, &bv2) == AN_OK
                && an_seq_len (&vm, bv2) == 3u,
              "prim 253 get-output-bytevector");
    args[0] = bv2;
    CHECK_EQ (an_prim_call (&vm, 251, args, &p_bv_in) == AN_OK,
              "prim 251 open-input-bytevector");
    args[0] = p_bv_in;
    CHECK_EQ (an_prim_call (&vm, 261, args, &out) == AN_OK && out.t == AN_T_INT
                && an_int_val (out) == 0x55,
              "prim 261 %port-peek-u8");
    CHECK_EQ (an_prim_call (&vm, 260, args, &out) == AN_OK && out.t == AN_T_INT
                && an_int_val (out) == 0x55,
              "prim 260 %port-read-u8");
    CHECK_EQ (an_prim_call (&vm, 255, args, &out) == AN_OK,
              "prim 255 close-port bv");
    CHECK_EQ (an_prim_call (&vm, 243, args, &out) == AN_OK && out.v == 0u,
              "prim 243 bv input-port-open? false after close");
  }

  /* Trigger GC cycles with live default ports */
  for (uint32_t i = 0u; i < 4000u; i++)
  {
    uint32_t r = an_alloc (&vm, AN_HK_PAIR, 4u);
    CHECK_EQ (r != 0u, "alloc during port GC stress");
  }
  CHECK_EQ (vm.cur_in.t == AN_T_PORT && vm.cur_out.t == AN_T_PORT
              && vm.cur_err.t == AN_T_PORT,
            "default ports survived GC");

  an_vm_fini (&vm);
#endif
}

static double fabs_d (double x)
{
  return x < 0.0 ? -x : x;
}

static void test_time_math_complex_bitwise_readerr (void)
{
  an_vm vm;
  an_prog prog;
  an_obj globals[4];
  an_obj args[4] = {an_null (), an_null (), an_null (), an_null ()};
  an_obj out;
  init_vm (&vm, &prog, globals, 4u);

#if AN_FEAT_TIME
  CHECK_EQ (an_prim_call (&vm, 265, args, &out) == AN_OK && out.t == AN_T_INT
              && an_int_val (out) == 1000000,
            "jiffies-per-second == 1000000");
  CHECK_EQ (an_prim_call (&vm, 264, args, &out) == AN_OK
              && (out.t == AN_T_INT || out.t == AN_T_BIGNUM),
            "current-jiffy returns exact int");
  CHECK_EQ (an_prim_call (&vm, 266, args, &out) == AN_OK
              && (out.t == AN_T_REAL || out.t == AN_T_INT),
            "current-second returns number");
#endif

#if !defined(AN_NO_FLOAT)
  {
    const double pi = 3.14159265358979323846;
    args[0] = an_real (0.0);
    CHECK_EQ (an_prim_call (&vm, 267, args, &out) == AN_OK && out.t == AN_T_REAL
                && fabs_d (an_real_val (out) - 0.0) < 1e-4,
              "sin(0) == 0");
    CHECK_EQ (an_prim_call (&vm, 268, args, &out) == AN_OK && out.t == AN_T_REAL
                && fabs_d (an_real_val (out) - 1.0) < 1e-4,
              "cos(0) == 1");
    args[0] = an_real (pi / 6.0);
    CHECK_EQ (an_prim_call (&vm, 267, args, &out) == AN_OK
                && fabs_d (an_real_val (out) - 0.5) < 1e-4,
              "sin(pi/6) == 0.5");
    args[0] = an_real (pi / 4.0);
    CHECK_EQ (an_prim_call (&vm, 269, args, &out) == AN_OK
                && fabs_d (an_real_val (out) - 1.0) < 1e-4,
              "tan(pi/4) == 1");
    args[0] = an_real (0.5);
    CHECK_EQ (an_prim_call (&vm, 270, args, &out) == AN_OK
                && fabs_d (an_real_val (out) - pi / 6.0) < 1e-4,
              "asin(0.5) == pi/6");
    args[0] = an_real (0.5);
    CHECK_EQ (an_prim_call (&vm, 271, args, &out) == AN_OK
                && fabs_d (an_real_val (out) - pi / 3.0) < 1e-4,
              "acos(0.5) == pi/3");
    args[0] = an_real (1.0);
    CHECK_EQ (an_prim_call (&vm, 272, args, &out) == AN_OK
                && fabs_d (an_real_val (out) - pi / 4.0) < 1e-4,
              "atan(1) == pi/4");
    args[0] = an_real (1.0);
    args[1] = an_real (-1.0);
    CHECK_EQ (an_prim_call (&vm, 273, args, &out) == AN_OK
                && fabs_d (an_real_val (out) - 3.0 * pi / 4.0) < 1e-4,
              "atan2(1, -1) == 3pi/4");
    args[0] = an_real (1.0);
    CHECK_EQ (an_prim_call (&vm, 274, args, &out) == AN_OK
                && fabs_d (an_real_val (out) - 2.718281828) < 1e-4,
              "exp(1) == e");
    args[0] = an_real (2.718281828);
    CHECK_EQ (an_prim_call (&vm, 275, args, &out) == AN_OK
                && fabs_d (an_real_val (out) - 1.0) < 1e-4,
              "log(e) == 1");
  }

#if AN_FEAT_COMPLEX
  {
    an_obj z, zi;
    args[0] = an_int (3);
    args[1] = an_int (4);
    CHECK_EQ (an_prim_call (&vm, 276, args, &z) == AN_OK && z.t == AN_T_CPX,
              "make-rectangular exact 3+4i");
    args[0] = z;
    CHECK_EQ (an_prim_call (&vm, 278, args, &out) == AN_OK && out.t == AN_T_INT
                && an_int_val (out) == 3,
              "real-part(3+4i) == 3");
    CHECK_EQ (an_prim_call (&vm, 279, args, &out) == AN_OK && out.t == AN_T_INT
                && an_int_val (out) == 4,
              "imag-part(3+4i) == 4");
    CHECK_EQ (an_prim_call (&vm, 280, args, &out) == AN_OK && out.t == AN_T_REAL
                && fabs_d (an_real_val (out) - 5.0) < 1e-4,
              "magnitude(3+4i) == 5");
    CHECK_EQ (an_prim_call (&vm, 281, args, &out) == AN_OK && out.t == AN_T_REAL
                && fabs_d (an_real_val (out) - 0.927295) < 1e-4,
              "angle(3+4i) ~= 0.9273");
    args[0] = an_real (1.5);
    args[1] = an_real (-2.5);
    CHECK_EQ (an_prim_call (&vm, 276, args, &zi) == AN_OK
                && zi.t == AN_T_CPX_INEXACT,
              "make-rectangular inexact");
    args[0] = zi;
    CHECK_EQ (an_prim_call (&vm, 278, args, &out) == AN_OK
                && fabs_d (an_real_val (out) - 1.5) < 1e-4,
              "real-part inexact");
    CHECK_EQ (an_prim_call (&vm, 279, args, &out) == AN_OK
                && fabs_d (an_real_val (out) + 2.5) < 1e-4,
              "imag-part inexact");
    args[0] = an_real (2.0);
    args[1] = an_real (3.14159265358979323846 / 2.0);
    CHECK_EQ (an_prim_call (&vm, 277, args, &zi) == AN_OK
                && zi.t == AN_T_CPX_INEXACT,
              "make-polar(2, pi/2)");
    args[0] = zi;
    CHECK_EQ (an_prim_call (&vm, 278, args, &out) == AN_OK
                && fabs_d (an_real_val (out)) < 1e-4,
              "real-part polar ~= 0");
    CHECK_EQ (an_prim_call (&vm, 279, args, &out) == AN_OK
                && fabs_d (an_real_val (out) - 2.0) < 1e-4,
              "imag-part polar ~= 2");
  }
#endif
#endif

  /* Bitwise (282..286) */
  args[0] = an_int (0x55);
  args[1] = an_int (0x0F);
  CHECK_EQ (an_prim_call (&vm, 282, args, &out) == AN_OK
              && an_int_val (out) == 0x05,
            "bitwise-and");
  CHECK_EQ (an_prim_call (&vm, 283, args, &out) == AN_OK
              && an_int_val (out) == 0x5F,
            "bitwise-ior");
  CHECK_EQ (an_prim_call (&vm, 284, args, &out) == AN_OK
              && an_int_val (out) == 0x5A,
            "bitwise-xor");
  args[0] = an_int (0);
  CHECK_EQ (an_prim_call (&vm, 285, args, &out) == AN_OK
              && an_int_val (out) == -1,
            "bitwise-not 0 == -1");
  args[0] = an_int (1);
  args[1] = an_int (10);
  CHECK_EQ (an_prim_call (&vm, 286, args, &out) == AN_OK
              && an_int_val (out) == 1024,
            "arithmetic-shift 1 10");
  args[0] = an_int (-16);
  args[1] = an_int (-2);
  CHECK_EQ (an_prim_call (&vm, 286, args, &out) == AN_OK
              && an_int_val (out) == -4,
            "arithmetic-shift -16 -2");
  args[0] = an_int (-5);
  args[1] = an_int (-40);
  CHECK_EQ (an_prim_call (&vm, 286, args, &out) == AN_OK
              && an_int_val (out) == -1,
            "arithmetic-shift -5 -40");

  /* %make-read-error (287) */
  {
    an_obj msg, err;
    args[0] = an_int (4);
    args[1] = an_mk (AN_T_CHAR, 0, '!');
    CHECK_EQ (an_prim_call (&vm, 108, args, &msg) == AN_OK,
              "alloc read error msg");
    args[0] = msg;
    args[1] = an_null ();
    CHECK_EQ (an_prim_call (&vm, 287, args, &err) == AN_OK
                && err.t == AN_T_ERROR && err.f == AN_ERR_READ,
              "prim 287 %make-read-error");
    args[0] = err;
    CHECK_EQ (an_prim_call (&vm, 49, args, &out) == AN_OK && out.v == 1u,
              "error-object? on read error");
    CHECK_EQ (an_prim_call (&vm, 52, args, &out) == AN_OK && out.v == 1u,
              "read-error? on read error");
    CHECK_EQ (an_prim_call (&vm, 53, args, &out) == AN_OK && out.v == 0u,
              "file-error? false on read error");
  }

  /* symbol->string (288) and string->symbol (289) */
  {
    an_obj s1, s2, sym1, sym2, rt;
    args[0] = an_int (3);
    args[1] = an_mk (AN_T_CHAR, 0, 'z');
    CHECK_EQ (an_prim_call (&vm, 108, args, &s1) == AN_OK, "alloc sym str 1");
    args[0] = an_int (3);
    args[1] = an_mk (AN_T_CHAR, 0, 'z');
    CHECK_EQ (an_prim_call (&vm, 108, args, &s2) == AN_OK, "alloc sym str 2");
    args[0] = s1;
    CHECK_EQ (an_prim_call (&vm, 289, args, &sym1) == AN_OK
                && sym1.t == AN_T_DSYM,
              "string->symbol dyn 1");
    args[0] = s2;
    CHECK_EQ (an_prim_call (&vm, 289, args, &sym2) == AN_OK
                && sym2.t == AN_T_DSYM && sym2.v == sym1.v,
              "string->symbol interns eq?");
    args[0] = sym1;
    CHECK_EQ (an_prim_call (&vm, 59, args, &out) == AN_OK && out.v == 1u,
              "symbol? on AN_T_DSYM");
    CHECK_EQ (an_prim_call (&vm, 288, args, &rt) == AN_OK
                && rt.t == AN_T_MSTRING && an_seq_len (&vm, rt) == 3u
                && an_seq_byte (&vm, rt, 0u) == 'z',
              "symbol->string round-trip");
  }

  an_vm_fini (&vm);
}

static void test_vos_random_nvs_uptime (void)
{
  an_vm vm;
  an_prog prog;
  an_obj globals[4];
  an_obj args[3] = {an_null (), an_null (), an_null ()};
  an_obj out, key, val, got, b1, b2;
  uint32_t i;
  const char *kstr = "test.vos.key";
  const char *vstr = "hello-nvs";

  init_vm (&vm, &prog, globals, 4u);

  /* random-bytes (290) */
  args[0] = an_int (16);
  CHECK_EQ (an_prim_call (&vm, 290, args, &b1) == AN_OK && b1.t == AN_T_MBV
              && an_seq_len (&vm, b1) == 16u,
            "random-bytes 16");
  CHECK_EQ (an_prim_call (&vm, 290, args, &b2) == AN_OK && b2.t == AN_T_MBV
              && an_seq_len (&vm, b2) == 16u,
            "random-bytes 16 second");
  {
    bool diff = false;
    for (i = 0u; i < 16u; i++)
      if (an_seq_byte (&vm, b1, i) != an_seq_byte (&vm, b2, i))
        diff = true;
    CHECK_EQ (diff, "random-bytes outputs differ");
  }
  args[0] = an_int (0);
  CHECK_EQ (an_prim_call (&vm, 290, args, &out) == AN_OK && out.t == AN_T_MBV
              && an_seq_len (&vm, out) == 0u,
            "random-bytes 0");
  args[0] = an_int (513);
  CHECK_EQ (an_prim_call (&vm, 290, args, &out) == AN_E_RANGE,
            "random-bytes 513 range error");

  /* random-integer (291) */
  args[0] = an_int (100);
  for (i = 0u; i < 16u; i++)
  {
    CHECK_EQ (an_prim_call (&vm, 291, args, &out) == AN_OK && out.t == AN_T_INT
                && an_int_val (out) >= 0 && an_int_val (out) < 100,
              "random-integer in [0, 100)");
  }
  args[0] = an_int (1);
  CHECK_EQ (an_prim_call (&vm, 291, args, &out) == AN_OK && out.t == AN_T_INT
              && an_int_val (out) == 0,
            "random-integer 1 == 0");
  args[0] = an_int (0);
  CHECK_EQ (an_prim_call (&vm, 291, args, &out) == AN_E_RANGE,
            "random-integer 0 range error");

  /* nvs-set! (293), nvs-get (292), nvs-delete! (294) */
  CHECK_EQ (an_new_bytes (&vm, AN_T_MSTRING, (uint32_t)strlen (kstr), &key)
              == AN_OK,
            "alloc nvs key");
  for (i = 0u; i < strlen (kstr); i++)
    an_heap_set_byte (&vm, key.v, i, (uint8_t)kstr[i]);
  CHECK_EQ (an_new_bytes (&vm, AN_T_MSTRING, (uint32_t)strlen (vstr), &val)
              == AN_OK,
            "alloc nvs val");
  for (i = 0u; i < strlen (vstr); i++)
    an_heap_set_byte (&vm, val.v, i, (uint8_t)vstr[i]);

  args[0] = key;
  (void)an_prim_call (&vm, 294, args, &out);
  CHECK_EQ (an_prim_call (&vm, 292, args, &out) == AN_OK && out.t == AN_T_BOOL
              && out.v == 0u,
            "nvs-get missing -> #f");
  args[0] = key;
  args[1] = val;
  CHECK_EQ (an_prim_call (&vm, 293, args, &out) == AN_OK && out.t == AN_T_BOOL
              && out.v == 1u,
            "nvs-set! -> #t");
  args[0] = key;
  CHECK_EQ (an_prim_call (&vm, 292, args, &got) == AN_OK && got.t == AN_T_MBV
              && an_seq_len (&vm, got) == (uint32_t)strlen (vstr),
            "nvs-get length");
  {
    bool eq = true;
    for (i = 0u; i < strlen (vstr); i++)
      if (an_seq_byte (&vm, got, i) != (uint8_t)vstr[i])
        eq = false;
    CHECK_EQ (eq, "nvs-get payload matches");
  }
  CHECK_EQ (an_prim_call (&vm, 294, args, &out) == AN_OK && out.t == AN_T_BOOL
              && out.v == 1u,
            "nvs-delete! -> #t");
  CHECK_EQ (an_prim_call (&vm, 292, args, &out) == AN_OK && out.t == AN_T_BOOL
              && out.v == 0u,
            "nvs-get after delete -> #f");

  /* uptime-ms (295) */
  {
    int32_t t1, t2;
    CHECK_EQ (an_prim_call (&vm, 295, args, &out) == AN_OK && out.t == AN_T_INT
                && an_int_val (out) >= 0,
              "uptime-ms t1");
    t1 = an_int_val (out);
    CHECK_EQ (an_prim_call (&vm, 295, args, &out) == AN_OK && out.t == AN_T_INT
                && an_int_val (out) >= 0,
              "uptime-ms t2");
    t2 = an_int_val (out);
    CHECK_EQ (t2 >= t1, "uptime-ms monotonic");
  }

  /* sched-me-to-os! (296) */
  CHECK_EQ (an_prim_call (&vm, 296, args, &out) == AN_OK,
            "sched-me-to-os! returns ok");

  an_vm_fini (&vm);
}

int main (void)
{
  test_numeric_prims ();
  test_error_and_string_prims ();
  test_dynamic_wind_and_raise_cont ();
  test_ports ();
  test_time_math_complex_bitwise_readerr ();
  test_vos_random_nvs_uptime ();
  printf ("[r7rs-prims] checks=%u fail=%u\n", g_checks, g_fail);
  return g_fail == 0u ? 0 : 1;
}

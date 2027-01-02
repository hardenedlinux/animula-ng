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
 * boom-um unit tests for kernel-side infrastructure (readable s-expression
 * reader and boom pool / lifecycle semantics).
 */
#include "../core/an.h"
#include "../core/an_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern int boom_um_pool_check (void);
extern size_t boom_um_pool_used (void);

static int fails = 0;
static int checks = 0;

static void check (int cond, const char *name)
{
  checks++;
  if (!cond)
  {
    fprintf (stderr, "FAIL: %s\n", name);
    fails++;
  }
}

static an_status parse_str (const char *s, an_csexp *out)
{
  return an_sexp_parse ((const uint8_t *)s, (uint32_t)strlen (s), out);
}

static void test_sexp_valid (void)
{
  an_csexp sp;
  uint32_t u = 0;
  int32_t iv = 0;
  const char *s;

  /* simple commands with surrounding and interior whitespace */
  s = "  \t( status )\r\n";
  check (parse_str (s, &sp) == AN_OK, "sexp: (status) with whitespace");
  check (sp.n == 2u && sp.node[0].atom == AN_CS_LIST && sp.node[0].count == 1u,
         "sexp: (status) shape");
  check (an_csexp_atom_is (&sp, (const uint8_t *)s, sp.node[0].first, "status"),
         "sexp: (status) atom");

  /* multi-arg list with symbol, u32, negative i32, quoted string, nested list
   */
  s = "(ping \"hello world\" 42 -7 (nested ()))";
  check (parse_str (s, &sp) == AN_OK, "sexp: complex list");
  check (sp.node[0].atom == AN_CS_LIST && sp.node[0].count == 5u,
         "sexp: complex count");
  {
    uint16_t n0 = sp.node[0].first;
    uint16_t n1 = sp.node[n0].next;
    uint16_t n2 = sp.node[n1].next;
    uint16_t n3 = sp.node[n2].next;
    uint16_t n4 = sp.node[n3].next;
    check (an_csexp_atom_is (&sp, (const uint8_t *)s, n0, "ping"),
           "sexp: ping head");
    check (sp.node[n1].atom == AN_CS_STRING && sp.node[n1].len == 11u
             && memcmp (s + sp.node[n1].off, "hello world", 11) == 0,
           "sexp: quoted string");
    /* quoted string must not match symbol helper */
    check (!an_csexp_atom_is (&sp, (const uint8_t *)s, n1, "hello world"),
           "sexp: string != symbol");
    check (an_csexp_atom_u32 (&sp, (const uint8_t *)s, n2, 100u, &u)
             && u == 42u,
           "sexp: u32 atom");
    check (an_csexp_atom_i32 (&sp, (const uint8_t *)s, n3, -100, 100, &iv)
             && iv == -7,
           "sexp: negative i32 atom");
    check (sp.node[n4].atom == AN_CS_LIST && sp.node[n4].count == 2u,
           "sexp: nested list");
    {
      uint16_t m0 = sp.node[n4].first;
      uint16_t m1 = sp.node[m0].next;
      check (an_csexp_atom_is (&sp, (const uint8_t *)s, m0, "nested"),
             "sexp: nested head");
      check (sp.node[m1].atom == AN_CS_LIST && sp.node[m1].count == 0u,
             "sexp: empty sublist");
    }
  }

  /* empty list and empty string */
  s = "(\"\")";
  check (parse_str (s, &sp) == AN_OK && sp.n == 2u
           && sp.node[1].atom == AN_CS_STRING && sp.node[1].len == 0u,
         "sexp: empty quoted string");

  /* exact max depth = AN_CSEXP_DEPTH (8) */
  s = "((((((((ok))))))))";
  check (parse_str (s, &sp) == AN_OK && sp.n == 9u, "sexp: max depth ok");

  /* list node off/len span recording */
  s = "(evaluate (verdict (attack #t) (conf 93)))";
  check (parse_str (s, &sp) == AN_OK, "sexp: evaluate slice parse");
  {
    uint16_t cmd = sp.node[0].first;
    uint16_t arg1 = sp.node[cmd].next;
    check (sp.node[0].off == 0u && sp.node[0].len == (uint32_t)strlen (s),
           "sexp: root list span");
    check (sp.node[arg1].atom == AN_CS_LIST && sp.node[arg1].off == 10u
             && sp.node[arg1].len == 31u
             && memcmp (s + sp.node[arg1].off,
                        "(verdict (attack #t) (conf 93))", sp.node[arg1].len)
                  == 0,
           "sexp: nested list slice off/len");
  }
}

static void test_sexp_reject (void)
{
  an_csexp sp;
  static const char *const bad[] = {
    "",
    "   \t\r\n",
    "(",
    ")",
    "(status",
    "(status))",
    "(status) (version)",
    "(ping \"unterminated)",
    "(ping \"bad\\escape\")",
    "(ping ;comment)",
    "(((((((((too-deep)))))))))",
    "(bad\x01"
    "ctrl)",
    "(bad\"\x7f\")",
  };
  size_t i;
  for (i = 0; i < sizeof (bad) / sizeof (bad[0]); i++)
    check (parse_str (bad[i], &sp) == AN_E_FORMAT, "sexp: reject malformed");

  /* embedded NUL byte */
  {
    static const uint8_t nul_in[] = {'(', 'a', '\0', 'b', ')'};
    check (an_sexp_parse (nul_in, (uint32_t)sizeof (nul_in), &sp)
             == AN_E_FORMAT,
           "sexp: reject embedded NUL");
  }

  /* quoted command name must not match symbol comparison */
  {
    const char *s = "(\"status\")";
    check (parse_str (s, &sp) == AN_OK
             && !an_csexp_atom_is (&sp, (const uint8_t *)s, sp.node[0].first,
                                   "status"),
           "sexp: quoted command does not match atom_is");
  }
}

static uint8_t *read_file_all (const char *path, uint32_t *out_len)
{
  FILE *f = fopen (path, "rb");
  long sz;
  uint8_t *buf;
  if (!f)
    return NULL;
  if (fseek (f, 0, SEEK_END) != 0 || (sz = ftell (f)) <= 0
      || fseek (f, 0, SEEK_SET) != 0)
  {
    fclose (f);
    return NULL;
  }
  buf = (uint8_t *)malloc ((size_t)sz);
  if (!buf)
  {
    fclose (f);
    return NULL;
  }
  if (fread (buf, 1, (size_t)sz, f) != (size_t)sz)
  {
    free (buf);
    fclose (f);
    return NULL;
  }
  fclose (f);
  *out_len = (uint32_t)sz;
  return buf;
}

typedef struct um_slot
{
  an_prog prog;
  an_vm vm;
  uint64_t generation;
} um_slot;

static an_status load_slot (um_slot *slot, const char *path, uint64_t gen)
{
  uint32_t len = 0;
  uint8_t *buf = read_file_all (path, &len);
  an_load_opts opts;
  an_config cfg;
  an_status st;
  char err[96];

  if (!buf)
    return AN_E_FORMAT;
  memset (&opts, 0, sizeof (opts));
  opts.tier = AN_TIER_KERNEL;
  opts.learn_max = AN_MAX_LEARN;
  opts.helpers = 0xFFFFFFFFu;
  st = an_load_with (buf, len, &opts, &slot->prog, err, sizeof (err));
  free (buf);
  if (st != AN_OK)
    return st;
  cfg.stack_slots = 512;
  cfg.heap_bytes = 64u * 1024u;
  cfg.depth_limit = 64;
  cfg.budget = 1000000;
  cfg.tier = AN_TIER_KERNEL;
  st = an_vm_init (&slot->vm, &slot->prog, &cfg);
  if (st != AN_OK)
  {
    an_unload (&slot->prog);
    return st;
  }
  st = an_vm_run (&slot->vm);
  slot->generation = gen;
  return st;
}

static void free_slot (um_slot *slot)
{
  an_vm_fini (&slot->vm);
  an_unload (&slot->prog);
}

/* Exercise boom's two-slot hot-swap lifecycle over the real boom_pool:
 * load slot A, reject a bad replacement without disturbing A, coexist A+B
 * during swap, reclaim A, then unload B back to 0 pool bytes. */
static void test_hot_swap (void)
{
  um_slot a, b, bad;
  um_slot *active = NULL;
  size_t used_a, used_ab, used_b;

  memset (&a, 0, sizeof (a));
  memset (&b, 0, sizeof (b));
  memset (&bad, 0, sizeof (bad));

  check (load_slot (&a, "tests/kernel/learn.lef", 1) == AN_OK,
         "swap: load slot A (learn.lef)");
  active = &a;
  check (active->prog.nlearn > 0u && active->vm.result.t == AN_T_INT
           && (int32_t)active->vm.result.v == 72,
         "swap: slot A ran with learning state");
  used_a = boom_um_pool_used ();
  check (used_a > 0u && boom_um_pool_check () == 0,
         "swap: pool valid after slot A");

  /* Rejected replacement must fail cleanly and leave slot A untouched. */
  check (load_slot (&bad, "tests/kernel/rej-learn-malformed.lef", 2)
           == AN_E_FORMAT,
         "swap: reject malformed replacement");
  check (active == &a && active->generation == 1u
           && boom_um_pool_used () == used_a && boom_um_pool_check () == 0,
         "swap: slot A and pool untouched on reject");

  /* Load valid replacement while slot A is still active (two-slot peak). */
  check (load_slot (&b, "tests/kernel/fact.lef", 2) == AN_OK,
         "swap: load slot B (fact.lef) while A active");
  used_ab = boom_um_pool_used ();
  check (used_ab > used_a && boom_um_pool_check () == 0,
         "swap: two slots coexist in boom_pool");

  /* Atomic pointer swap, then reclaim old slot A. */
  active = &b;
  free_slot (&a);
  used_b = boom_um_pool_used ();
  check (used_b > 0u && used_b < used_ab && boom_um_pool_check () == 0,
         "swap: old slot reclaimed cleanly");
  check (active->generation == 2u && active->vm.result.t == AN_T_INT
           && (int32_t)active->vm.result.v == 3628800,
         "swap: active slot B result intact");

  /* Final unload returns every byte to boom_pool. */
  active = NULL;
  free_slot (&b);
  check (boom_um_pool_used () == 0u && boom_um_pool_check () == 0,
         "swap: zero pool bytes after final unload");
}

static an_obj mk_mstr (an_vm *vm, const char *s)
{
  an_obj o = an_null ();
  uint32_t len = (uint32_t)strlen (s);
  uint32_t i;
  if (an_new_bytes (vm, AN_T_MSTRING, len, &o) != AN_OK)
    return an_unspec ();
  for (i = 0u; i < len; i++)
    an_heap_set_byte (vm, o.v, i, (uint8_t)s[i]);
  return o;
}

static an_obj mk_pair (an_vm *vm, an_obj car, an_obj cdr)
{
  an_obj o = an_null ();
  if (an_cons (vm, car, cdr, &o) != AN_OK)
    return an_unspec ();
  return o;
}

static void test_event_and_react (void)
{
  um_slot slot;
  an_csexp sp;
  an_obj out, ev, txt;
  an_react react;
  char rbuf[512];
  uint32_t rlen;
  const char *verdict = "(verdict (v 1) (attack #t) (category "
                        "\"credential-access\") (conf 93) (neg -5) (empty ()))";

  memset (&slot, 0, sizeof (slot));
  check (load_slot (&slot, "tests/kernel/fact.lef", 3) == AN_OK,
         "event: load fact.lef");

  /* Verify an_vm_boot + multiple an_vm_event runs preserve globals & clear
   * event_in. */
  check (an_vm_boot (&slot.vm) == AN_OK && slot.vm.booted,
         "event: an_vm_boot succeeds");
  check (
    an_sexp_parse ((const uint8_t *)verdict, (uint32_t)strlen (verdict), &sp)
      == AN_OK,
    "event: parse verdict");
  check (an_vm_event (&slot.vm, (const uint8_t *)verdict,
                      (uint32_t)strlen (verdict), &sp)
             == AN_OK
           && slot.vm.result.t == AN_T_INT
           && (int32_t)slot.vm.result.v == 3628800,
         "event: an_vm_event run 1");
  check (slot.vm.event_in == NULL && slot.vm.event_in_len == 0u
           && slot.vm.event_sexp == NULL,
         "event: event_in cleared after run");
  check (an_vm_event (&slot.vm, (const uint8_t *)verdict,
                      (uint32_t)strlen (verdict), &sp)
             == AN_OK
           && slot.vm.result.t == AN_T_INT
           && (int32_t)slot.vm.result.v == 3628800,
         "event: an_vm_event run 2 preserves globals");

  /* Helper 150/151 without active event -> #f */
  check (an_event_call (&slot.vm, 150u, NULL, &ev) == AN_OK && ev.t == AN_T_BOOL
           && ev.v == 0u,
         "event: event-input #f when no event");
  check (an_event_call (&slot.vm, 151u, NULL, &txt) == AN_OK
           && txt.t == AN_T_BOOL && txt.v == 0u,
         "event: event-input-text #f when no event");

  /* Helper 150/151 with event attached -> materialized list + raw bytevector */
  slot.vm.event_in = (const uint8_t *)verdict;
  slot.vm.event_in_len = (uint32_t)strlen (verdict);
  slot.vm.event_sexp = &sp;
  check (an_event_call (&slot.vm, 150u, NULL, &ev) == AN_OK
           && ev.t == AN_T_PAIR,
         "event: event-input materializes list");
  {
    an_obj head = an_car (&slot.vm, ev);
    an_obj c1 = an_car (&slot.vm, an_cdr (&slot.vm, ev));
    an_obj c2 = an_car (&slot.vm, an_cdr (&slot.vm, an_cdr (&slot.vm, ev)));
    an_obj c3 = an_car (
      &slot.vm, an_cdr (&slot.vm, an_cdr (&slot.vm, an_cdr (&slot.vm, ev))));
    an_obj c4 = an_car (
      &slot.vm,
      an_cdr (&slot.vm,
              an_cdr (&slot.vm, an_cdr (&slot.vm, an_cdr (&slot.vm, ev)))));
    an_obj c5 = an_car (
      &slot.vm,
      an_cdr (
        &slot.vm,
        an_cdr (&slot.vm,
                an_cdr (&slot.vm, an_cdr (&slot.vm, an_cdr (&slot.vm, ev))))));
    an_obj c6 = an_car (
      &slot.vm,
      an_cdr (
        &slot.vm,
        an_cdr (&slot.vm,
                an_cdr (&slot.vm,
                        an_cdr (&slot.vm,
                                an_cdr (&slot.vm, an_cdr (&slot.vm, ev)))))));
    check (head.t == AN_T_MSTRING && an_seq_len (&slot.vm, head) == 7u,
           "event: materialized head atom");
    check (an_car (&slot.vm, an_cdr (&slot.vm, c1)).t == AN_T_INT
             && (int32_t)an_car (&slot.vm, an_cdr (&slot.vm, c1)).v == 1,
           "event: materialized positive int");
    check (an_car (&slot.vm, an_cdr (&slot.vm, c2)).t == AN_T_BOOL
             && an_car (&slot.vm, an_cdr (&slot.vm, c2)).v == 1u,
           "event: materialized #t");
    check (an_car (&slot.vm, an_cdr (&slot.vm, c3)).t == AN_T_MSTRING
             && an_seq_len (&slot.vm, an_car (&slot.vm, an_cdr (&slot.vm, c3)))
                  == 17u,
           "event: materialized string");
    check (an_car (&slot.vm, an_cdr (&slot.vm, c4)).t == AN_T_INT
             && (int32_t)an_car (&slot.vm, an_cdr (&slot.vm, c4)).v == 93,
           "event: materialized conf 93");
    check (an_car (&slot.vm, an_cdr (&slot.vm, c5)).t == AN_T_INT
             && (int32_t)an_car (&slot.vm, an_cdr (&slot.vm, c5)).v == -5,
           "event: materialized negative int");
    check (an_car (&slot.vm, an_cdr (&slot.vm, c6)).t == AN_T_NULL,
           "event: materialized empty list");
  }
  check (an_event_call (&slot.vm, 151u, NULL, &txt) == AN_OK
           && txt.t == AN_T_MBV
           && an_seq_len (&slot.vm, txt) == (uint32_t)strlen (verdict),
         "event: event-input-text bytevector");
  slot.vm.event_in = NULL;
  slot.vm.event_in_len = 0u;
  slot.vm.event_sexp = NULL;

  /* React codec: single action (allow) */
  out = mk_pair (&slot.vm, mk_mstr (&slot.vm, "allow"), an_null ());
  check (an_react_from_obj (&slot.vm, out, &react) == AN_OK
           && react.n_acts == 1u && react.act[0].op == AN_REACT_ALLOW,
         "react: single action (allow)");
  rlen = an_react_render (&react, rbuf, (uint32_t)sizeof (rbuf));
  check (strcmp (rbuf, "(react (v 1) (acts (allow)))\n") == 0
           && rlen == (uint32_t)strlen (rbuf),
         "react: render (allow)");

  /* React codec: batch list ((alert "cred") (block 60)) */
  {
    an_obj a1
      = mk_pair (&slot.vm, mk_mstr (&slot.vm, "alert"),
                 mk_pair (&slot.vm, mk_mstr (&slot.vm, "cred"), an_null ()));
    an_obj a2 = mk_pair (&slot.vm, mk_mstr (&slot.vm, "block"),
                         mk_pair (&slot.vm, an_int (60), an_null ()));
    out = mk_pair (&slot.vm, a1, mk_pair (&slot.vm, a2, an_null ()));
    check (an_react_from_obj (&slot.vm, out, &react) == AN_OK
             && react.n_acts == 2u && react.act[0].op == AN_REACT_ALERT
             && react.act[1].op == AN_REACT_BLOCK
             && (int32_t)react.act[1].arg[0] == 60,
           "react: batch action list");
    an_react_render (&react, rbuf, (uint32_t)sizeof (rbuf));
    check (strcmp (rbuf, "(react (v 1) (acts (alert \"cred\") (block 60)))\n")
             == 0,
           "react: render batch");
  }

  /* React codec: wrapped (react (v 1) (act kill 1234) (why (conf 93)) (batch
   * (log))) */
  {
    an_obj cl_v = mk_pair (&slot.vm, mk_mstr (&slot.vm, "v"),
                           mk_pair (&slot.vm, an_int (1), an_null ()));
    an_obj cl_act
      = mk_pair (&slot.vm, mk_mstr (&slot.vm, "act"),
                 mk_pair (&slot.vm, mk_mstr (&slot.vm, "kill"),
                          mk_pair (&slot.vm, an_int (1234), an_null ())));
    an_obj cl_why = mk_pair (&slot.vm, mk_mstr (&slot.vm, "why"),
                             mk_pair (&slot.vm, an_int (93), an_null ()));
    an_obj cl_batch
      = mk_pair (&slot.vm, mk_mstr (&slot.vm, "batch"),
                 mk_pair (&slot.vm, mk_mstr (&slot.vm, "log"), an_null ()));
    out = mk_pair (
      &slot.vm, mk_mstr (&slot.vm, "react"),
      mk_pair (&slot.vm, cl_v,
               mk_pair (&slot.vm, cl_act,
                        mk_pair (&slot.vm, cl_why,
                                 mk_pair (&slot.vm, cl_batch, an_null ())))));
    check (an_react_from_obj (&slot.vm, out, &react) == AN_OK
             && react.n_acts == 2u && react.act[0].op == AN_REACT_KILL
             && (int32_t)react.act[0].arg[0] == 1234
             && react.act[1].op == AN_REACT_LOG,
           "react: wrapped (react ...)");
    an_react_render (&react, rbuf, (uint32_t)sizeof (rbuf));
    check (strcmp (rbuf, "(react (v 1) (acts (kill 1234) (log)))\n") == 0,
           "react: render wrapped");
  }

  /* React negative / fail-closed cases */
  check (an_react_from_obj (&slot.vm, an_null (), &react) == AN_E_TYPE,
         "react: reject empty list");
  check (an_react_from_obj (&slot.vm, an_int (42), &react) == AN_E_TYPE,
         "react: reject non-list");
  check (an_react_from_obj (
           &slot.vm,
           mk_pair (&slot.vm, mk_mstr (&slot.vm, "bogus"), an_null ()), &react)
           == AN_E_TYPE,
         "react: reject unknown op");
  {
    an_obj cl_v = mk_pair (&slot.vm, mk_mstr (&slot.vm, "v"),
                           mk_pair (&slot.vm, an_int (99), an_null ()));
    an_obj cl_act
      = mk_pair (&slot.vm, mk_mstr (&slot.vm, "act"),
                 mk_pair (&slot.vm, mk_mstr (&slot.vm, "allow"), an_null ()));
    out = mk_pair (
      &slot.vm, mk_mstr (&slot.vm, "react"),
      mk_pair (&slot.vm, cl_v, mk_pair (&slot.vm, cl_act, an_null ())));
    check (an_react_from_obj (&slot.vm, out, &react) == AN_E_RANGE,
           "react: reject bad react version");
  }

  free_slot (&slot);
  check (boom_um_pool_used () == 0u && boom_um_pool_check () == 0,
         "event: zero pool bytes after free");
}

int main (void)
{
  test_sexp_valid ();
  test_sexp_reject ();
  test_hot_swap ();
  test_event_and_react ();
  check (boom_um_pool_check () == 0, "boom-um pool check");
  check (boom_um_pool_used () == 0u, "boom-um pool zero used");
  printf ("[boom-um-unit] checks=%d fail=%d\n", checks, fails);
  return fails ? 1 : 0;
}

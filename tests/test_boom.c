/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * boom-um unit tests for kernel-side infrastructure (readable s-expression
 * reader and boom pool / lifecycle semantics).
 */
#include "../core/an.h"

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

int main (void)
{
  test_sexp_valid ();
  test_sexp_reject ();
  test_hot_swap ();
  check (boom_um_pool_check () == 0, "boom-um pool check");
  check (boom_um_pool_used () == 0u, "boom-um pool zero used");
  printf ("[boom-um-unit] checks=%d fail=%d\n", checks, fails);
  return fails ? 1 : 0;
}

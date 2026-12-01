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

int main (void)
{
  test_sexp_valid ();
  test_sexp_reject ();
  check (boom_um_pool_check () == 0, "boom-um pool check");
  check (boom_um_pool_used () == 0u, "boom-um pool zero used");
  printf ("[boom-um-unit] checks=%d fail=%d\n", checks, fails);
  return fails ? 1 : 0;
}

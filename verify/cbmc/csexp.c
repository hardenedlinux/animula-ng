/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * CBMC: canonical s-expression parser.
 * Properties: every atom lies inside the input; every link points at an
 * existing node.
 */
#include "../../core/an_internal.h"
#include <stdlib.h>

#ifndef CSEXP_LEN
#define CSEXP_LEN 16
#endif

uint8_t nondet_u8 (void);
uint32_t nondet_u32 (void);

int main (void)
{
  uint8_t buf[8 + CSEXP_LEN];
  uint32_t i, len = nondet_u32 ();
  an_csexp *s = malloc (sizeof (an_csexp));
  __CPROVER_assume (s != NULL);
  /* uninitialised locals are nondeterministic in CBMC */
  __CPROVER_assume (len <= CSEXP_LEN);

  if (an_csexp_parse (&buf[8], len, s) == AN_OK)
  {
    __CPROVER_assert (s->n >= 1u && s->n <= AN_CSEXP_NODES, "node count");
    for (i = 0; i < s->n; i++)
    {
      const an_csnode *nd = &s->node[i];
      if (nd->atom)
        __CPROVER_assert (nd->off + nd->len <= len, "atom inside input");
      __CPROVER_assert (nd->first == AN_CSEXP_NONE || nd->first < s->n,
                        "first child exists");
      __CPROVER_assert (nd->next == AN_CSEXP_NONE || nd->next < s->n,
                        "sibling exists");
    }
  }

  free (s);
  return 0;
}

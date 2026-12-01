/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * CBMC: the lef metadata trailer ("LEFM" length <canonical s-expression>).
 * Property: parse_meta never reads outside the trailer and accepts only
 * bounded learning declarations within learn_max.
 */
#include "../../core/verify.c"

#ifndef META_LEN
#define META_LEN 12
#endif

uint32_t nondet_u32 (void);

int main (void)
{
  uint8_t buf[8 + META_LEN];
  uint32_t len = nondet_u32 ();
  uint32_t lmax = nondet_u32 ();
  an_prog p;
  char err[16];
  __CPROVER_assume (len <= META_LEN);
  /* uninitialised locals are nondeterministic in CBMC */
  buf[0] = 'L';
  buf[1] = 'E';
  buf[2] = 'F';
  buf[3] = 'M';
  buf[4] = 0;
  buf[5] = 0;
  buf[6] = 0;
  buf[7] = (uint8_t)len;
  an_memset (&p, 0, sizeof (p));
  p.helpers = AN_HCAT_ALL;
  if (parse_meta (&p, buf, 0, 8u + len, lmax, err, sizeof (err)) == AN_OK)
  {
    uint32_t cap = lmax > AN_MAX_LEARN ? AN_MAX_LEARN : lmax;
    __CPROVER_assert (p.learn_bytes <= cap, "learn_bytes bounded by learn_max");
    __CPROVER_assert (p.nlearn <= AN_MAX_LEARN_OBJS, "nlearn bounded");
  }
  an_unload (&p);
  return 0;
}

/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * CBMC: the lef metadata trailer ("LEFM" length <canonical s-expression>).
 * Property: parse_meta never reads outside the trailer and accepts only a
 * bounded learn-bytes value.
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
  if (parse_meta (&p, buf, 8u + len, err, sizeof (err)) == AN_OK)
    __CPROVER_assert (p.learn_bytes <= AN_MAX_LEARN, "learn-bytes bounded");
  return 0;
}

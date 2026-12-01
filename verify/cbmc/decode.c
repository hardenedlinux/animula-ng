/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * CBMC: decoding one instruction from arbitrary bytes.
 * Property: a decoded instruction, including any inline payload (string,
 * bytevector), lies entirely inside its segment; nothing is read outside.
 */
#include "../../core/verify.c"

#ifndef DECODE_LEN
#define DECODE_LEN 12
#endif

uint8_t nondet_u8 (void);
uint32_t nondet_u32 (void);

int main (void)
{
  uint8_t body[DECODE_LEN];
  an_prog p;
  dins d;
  uint32_t i, end = nondet_u32 (), at = nondet_u32 ();
  /* uninitialised locals are nondeterministic in CBMC */
  __CPROVER_assume (end <= DECODE_LEN && at < end);
  an_memset (&p, 0, sizeof (p));
  p.body = body;
  p.body_len = DECODE_LEN;
  if (decode (&p, 0, end, at, &d))
  {
    __CPROVER_assert (d.len >= 1u && d.len <= end - at,
                      "instruction lies inside its segment");
    if (d.kind == K_OBJ
        && (d.sub == AN_T_STRING || d.sub == AN_T_KEYWORD || d.sub == AN_T_BV
            || d.sub == AN_T_MBV))
      __CPROVER_assert (d.b + d.c <= at + d.len, "payload inside instruction");
  }
  return 0;
}

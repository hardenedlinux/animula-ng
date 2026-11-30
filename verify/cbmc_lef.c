/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * CBMC harness: lef header + symbol table + instruction decoding on an
 * arbitrary buffer of up to CBMC_LEN bytes.  Checks bounds, pointers and
 * integer overflow in the parsing path of an_load.
 */
#include "../core/an.h"
#include <stdlib.h>

#ifndef CBMC_LEN
#define CBMC_LEN 40
#endif

uint32_t nondet_u32 (void);
uint8_t nondet_u8 (void);

void *os_malloc (size_t size)
{
  return malloc (size);
}
void os_free (void *ptr)
{
  free (ptr);
}
void os_write (const char *buf, size_t len)
{
  (void)buf;
  (void)len;
}
void os_log (int level, const char *msg)
{
  (void)level;
  (void)msg;
}
uint64_t os_time_ns (void)
{
  return 0;
}
const char *os_platform (void)
{
  return "cbmc";
}

int main (void)
{
  uint8_t buf[CBMC_LEN];
  uint32_t len = nondet_u32 ();
  an_prog prog;
  char err[32];
  uint32_t i;
  __CPROVER_assume (len <= CBMC_LEN);
  for (i = 0; i < CBMC_LEN; i++)
    buf[i] = nondet_u8 ();
  /* make the header plausible so the search reaches the decoder */
  buf[0] = 'L';
  buf[1] = 'E';
  buf[2] = 'F';
  if (an_load (buf, len, AN_TIER_KERNEL, &prog, err, sizeof (err)) == AN_OK)
    an_unload (&prog);
  return 0;
}

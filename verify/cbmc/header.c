/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * CBMC: lef header and symbol table on arbitrary bytes.
 * Property: accepted sizes fit the buffer; the symbol table and the entry
 * word lie inside the memory segment.
 */
#include "../../core/verify.c"

#ifndef HEADER_LEN
#define HEADER_LEN 40
#endif

uint8_t nondet_u8 (void);
uint32_t nondet_u32 (void);

int main (void)
{
  uint8_t buf[HEADER_LEN];
  uint32_t seg[4], i, len = nondet_u32 ();
  an_prog p;
  char err[16];
  /* uninitialised locals are nondeterministic in CBMC */
  __CPROVER_assume (len <= HEADER_LEN);
  if (lef_header (buf, len, seg, err, sizeof (err)) != AN_OK)
    return 0;
  __CPROVER_assert ((uint64_t)seg[0] + seg[1] + seg[2] + seg[3]
                      <= (uint64_t)len - LEF_HDR,
                    "body fits the buffer");
  an_memset (&p, 0, sizeof (p));
  p.body = &buf[LEF_HDR];
  p.body_len = seg[0] + seg[1] + seg[2] + seg[3];
  p.mem_len = seg[0];
  if (lef_symtab (&p, err, sizeof (err)) == AN_OK)
    __CPROVER_assert (p.sym_off + p.sym_len + 4u <= p.mem_len,
                      "symbols and entry inside the memory segment");
  return 0;
}

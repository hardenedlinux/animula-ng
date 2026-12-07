/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * CBMC: sonicboom-lite .sbm package header query and SBLP v2 execution plan
 * verifier on arbitrary bytes.
 * Property: accepted plans stay in bounds for every buffer and op reference,
 * with no pointer, bounds, overflow, conversion, or division errors.
 */
#include "../../sonicboom-lite/include/sbl.h"
#include "../../sonicboom-lite/src/plan.h"

#ifndef SBL_PKG_LEN
#define SBL_PKG_LEN 96u
#endif
#ifndef SBL_PLAN_LEN
#define SBL_PLAN_LEN 144u
#endif
#ifndef SBL_DATA_LEN
#define SBL_DATA_LEN 32u
#endif

uint32_t nondet_u32 (void);
size_t nondet_size (void);

int main (void)
{
  /* 1. Package header query on arbitrary bytes (including truncated and
   * minimal-valid-length packages via simulated length <= SBL_PKG_LEN). */
  uint8_t pkg[SBL_PKG_LEN];
  size_t len = nondet_size ();
  size_t m_mem = 0u, s_mem = 0u;
  __CPROVER_assume (len <= SBL_PKG_LEN);
  (void)sbl_query_mem (pkg, len, &m_mem, &s_mem);

  /* 2. SBLP v2 plan verifier on arbitrary aligned plan + data sections.
   * 144 bytes = 32B header + 2*32B buffers + 1*48B op (all 17 opcodes). */
  uint64_t plan_raw[SBL_PLAN_LEN / 8u];
  uint64_t data_raw[SBL_DATA_LEN / 8u];
  uint8_t *plan_buf = (uint8_t *)plan_raw;
  uint8_t *data_buf = (uint8_t *)data_raw;
  int32_t ws[8];
  struct sbl_plan plan;
  uint32_t plen = nondet_u32 ();
  uint32_t dlen = nondet_u32 ();
  __CPROVER_assume (plen <= SBL_PLAN_LEN);
  __CPROVER_assume (dlen <= SBL_DATA_LEN);

  if (sbl_plan_verify (&plan, plan_buf, plen, data_buf, dlen, ws, 8u) == SBL_OK)
  {
    __CPROVER_assert (plan.hdr->n_buf >= 1u && plan.hdr->n_buf <= 4u,
                      "n_buf fits plan buffer");
    __CPROVER_assert (plan.hdr->n_op >= 1u && plan.hdr->n_op <= 2u,
                      "n_op fits plan buffer");
    __CPROVER_assert (plan.hdr->input0 < plan.hdr->n_buf, "input0 in bounds");
    __CPROVER_assert (plan.hdr->output < plan.hdr->n_buf, "output in bounds");
    __CPROVER_assert (plan.hdr->input1 == SBL_NO_BUF
                        || plan.hdr->input1 < plan.hdr->n_buf,
                      "input1 valid or absent");
  }
  return 0;
}

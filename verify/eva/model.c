/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Eva: read-only model slot (core/model.c), .sbm header query, SBLP v2 plan
 * verifier on unknown bytes, and model helper dispatch (145..149) with
 * unknown/forged VM arguments.
 */
#include "../../core/an_internal.h"
#include "../../core/prim_table.h"
#include "../../sonicboom-lite/include/sbl.h"
#include "../../sonicboom-lite/src/plan.h"
#include "__fc_builtin.h"

#ifndef EVA_PLAN_LEN
#define EVA_PLAN_LEN 208u
#endif
#ifndef EVA_DATA_LEN
#define EVA_DATA_LEN 64u
#endif

static an_obj any_arg (an_vm *vm)
{
  uint32_t kind = Frama_C_unsigned_int_interval (0u, 3u);
  if (kind == 0u)
    return an_int (Frama_C_int_interval (-1000, 1000));
  if (kind == 1u)
    return an_null ();
  if (kind == 2u)
  {
    an_obj bv = an_null ();
    uint32_t blen = Frama_C_unsigned_int_interval (0u, 16u);
    if (an_new_bytes (vm, AN_T_MBV, blen, &bv) == AN_OK)
      return bv;
  }
  return an_mk (AN_T_PAIR, (uint16_t)Frama_C_unsigned_int_interval (0u, 15u),
                Frama_C_unsigned_int_interval (0u, 255u));
}

int main (void)
{
  /* 1. Unknown .sbm package bytes -> an_model_query_mem. */
  static uint8_t pkg[128];
  size_t plen_pkg = Frama_C_unsigned_int_interval (0u, sizeof (pkg));
  size_t m_mem = 0u, s_mem = 0u;
  Frama_C_make_unknown ((char *)pkg, sizeof (pkg));
  (void)an_model_query_mem (pkg, plen_pkg, &m_mem, &s_mem);

  /* 2. Unknown aligned SBLP v2 plan + data -> sbl_plan_verify. */
  static uint64_t pbuf_raw[EVA_PLAN_LEN / 8u];
  static uint64_t dbuf_raw[EVA_DATA_LEN / 8u];
  uint8_t *pbuf = (uint8_t *)pbuf_raw;
  uint8_t *dbuf = (uint8_t *)dbuf_raw;
  static int32_t ws[16];
  struct sbl_plan plan;
  uint32_t plen = Frama_C_unsigned_int_interval (0u, EVA_PLAN_LEN);
  uint32_t dlen = Frama_C_unsigned_int_interval (0u, EVA_DATA_LEN);
  Frama_C_make_unknown ((char *)pbuf, EVA_PLAN_LEN);
  Frama_C_make_unknown ((char *)dbuf, EVA_DATA_LEN);
  (void)sbl_plan_verify (&plan, pbuf, plen, dbuf, dlen, ws, 16u);

  /* 3. VM model helper calls (145..149) with unknown arguments, both with
   * no model attached and with a synthetic read-only model metadata header. */
  static an_vm vm;
  static an_prog prog;
  static uint8_t body[16];
  an_obj args[2], out;
  uint32_t i;

  prog.body = body;
  prog.body_len = sizeof (body);
  prog.tier = AN_TIER_KERNEL;
  prog.helpers = AN_HCAT_ALL;
  vm.prog = &prog;
  vm.unlimited = true;
  if (an_heap_init (&vm, 1024u) != AN_OK)
    return 0;

  /*@ loop unroll 5; */
  for (i = 0u; i < 5u; i++)
  {
    uint16_t pn = (uint16_t)(145u + i);
    args[0] = any_arg (&vm);
    args[1] = any_arg (&vm);
    (void)an_helper_call (&vm, pn, args, &out);
  }
  return 0;
}

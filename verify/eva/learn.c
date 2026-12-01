/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Eva: learning-state helpers with unknown integer arguments on a small
 * statically declared region, including forged handles.
 */
#include "../../core/an_internal.h"
#include "../../core/prim_table.h"
#include "__fc_builtin.h"

static an_obj any_int (void)
{
  return an_int (Frama_C_int_interval (-70000, 70000));
}

int main (void)
{
  static an_vm vm;
  static an_prog prog;
  static uint8_t body[16];
  static an_learn_desc objs[4];
  static int32_t edges[3] = {10, 50, 200};
  an_obj args[5], h[5], out;
  uint32_t i;

  prog.body = body;
  prog.body_len = sizeof (body);
  prog.tier = AN_TIER_KERNEL;
  prog.helpers = AN_HCAT_ALL;

  /* 0: (ewma 4) -> data 24, size 32, off 8 */
  objs[0].kind = AN_LK_EWMA;
  objs[0].off = 8;
  objs[0].size = 32;
  objs[0].p0 = 4;
  /* 1: (cms 6 2) -> data 16 + 4*128 = 528, size 536, off 40 */
  objs[1].kind = AN_LK_CMS;
  objs[1].off = 40;
  objs[1].size = 536;
  objs[1].p0 = 6;
  objs[1].p1 = 2;
  /* 2: (hist (10 50 200)) -> data 16 + 12 + 16 = 44, size 56, off 576 */
  objs[2].kind = AN_LK_HIST;
  objs[2].off = 576;
  objs[2].size = 56;
  objs[2].p0 = 3;
  objs[2].p1 = 0;
  /* 3: (lin 8 655 64 -1000 1000) -> data 24 + 32 = 56, size 64, off 632 */
  objs[3].kind = AN_LK_LIN;
  objs[3].off = 632;
  objs[3].size = 64;
  objs[3].p0 = 8;
  objs[3].lr_q16 = 655;
  objs[3].max_step = 64;
  objs[3].w_min = -1000;
  objs[3].w_max = 1000;

  prog.learn_objs = objs;
  prog.nlearn = 4;
  prog.learn_edges = edges;
  prog.nlearn_edges = 3;
  prog.learn_bytes = 696;

  vm.prog = &prog;
  vm.unlimited = true;
  if (an_heap_init (&vm, 1024) != AN_OK || an_learn_init (&vm) != AN_OK)
    return 0;

  /*@ loop unroll 4; */
  for (i = 0; i < 4u; i++)
  {
    args[0] = an_int ((int32_t)i);
    (void)an_helper_call (&vm, 128, args, &h[i]);
  }
  /* a forged handle: right tag, arbitrary index, offset and kind */
  h[4] = an_mk (AN_T_HANDLE, (uint16_t)Frama_C_unsigned_int_interval (0, 10),
                Frama_C_unsigned_int_interval (0, 4096));
  h[4].f = (uint8_t)Frama_C_unsigned_int_interval (0, 255);

  /*@ loop unroll 8; */
  for (i = 0; i < 8u; i++)
  {
    uint16_t pn = (uint16_t)Frama_C_unsigned_int_interval (128, 144);
    args[0]
      = (pn == 128u) ? any_int () : h[Frama_C_unsigned_int_interval (0, 4)];
    args[1] = any_int ();
    args[2] = any_int ();
    args[3] = any_int ();
    args[4] = any_int ();
    (void)an_helper_call (&vm, pn, args, &out);
  }
  an_learn_fini (&vm);
  return 0;
}

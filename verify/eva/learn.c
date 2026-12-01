/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Eva: learning-state helpers with unknown integer arguments on a small
 * region, including handles that do not point at a valid object.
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
  an_obj args[5], h[4], out;
  uint32_t i;

  prog.body = body;
  prog.body_len = sizeof (body);
  prog.learn_bytes = 2048;
  prog.tier = AN_TIER_KERNEL;
  vm.prog = &prog;
  vm.unlimited = true;
  if (an_heap_init (&vm, 1024) != AN_OK || an_learn_init (&vm) != AN_OK)
    return 0;
  vm.learn_open = true;

  args[0] = an_int (4);
  (void)an_helper_call (&vm, 128, args, &h[0]);
  args[0] = an_int (6);
  args[1] = an_int (2);
  (void)an_helper_call (&vm, 132, args, &h[1]);
  args[0] = an_int (8);
  args[1] = an_int (655);
  args[2] = an_int (64);
  args[3] = an_int (-1000);
  args[4] = an_int (1000);
  (void)an_helper_call (&vm, 141, args, &h[2]);
  /* a forged handle: right tag, arbitrary offset and kind */
  h[3] = an_mk (AN_T_HANDLE, 0, Frama_C_unsigned_int_interval (0, 4096));
  h[3].f = (uint8_t)Frama_C_unsigned_int_interval (0, 255);
  vm.learn_open = false;

  /*@ loop unroll 8; */
  for (i = 0; i < 8u; i++)
  {
    uint16_t pn = (uint16_t)Frama_C_unsigned_int_interval (129, 147);
    args[0] = h[Frama_C_unsigned_int_interval (0, 3)];
    args[1] = any_int ();
    args[2] = any_int ();
    args[3] = any_int ();
    args[4] = any_int ();
    (void)an_helper_call (&vm, pn, args, &out);
  }
  return 0;
}

/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Eva: GC heap.  Allocations of unknown kind and size, objects stored into
 * them, values on the stack as roots, collections in between.
 */
#include "../../core/an_internal.h"
#include "__fc_builtin.h"

int main (void)
{
  static an_vm vm;
  static an_obj stack[8];
  uint32_t i;
  if (an_heap_init (&vm, 512) != AN_OK)
    return 0;
  vm.stack = stack;
  vm.stack_cap = 8;
  vm.sp = 0;
  /*@ loop unroll 12; */
  for (i = 0; i < 12u; i++)
  {
    uint32_t kind = Frama_C_unsigned_int_interval (AN_HK_PAIR, AN_HK_FLOAT2);
    uint32_t words = Frama_C_unsigned_int_interval (1, 24);
    uint32_t r = an_alloc (&vm, kind, words);
    if (r != 0u)
    {
      if (kind == AN_HK_PAIR && vm.sp > 0u)
        an_heap_set (&vm, r, 0, vm.stack[vm.sp - 1u]);
      if (vm.sp < 8u && Frama_C_nondet (0, 1))
      {
        uint8_t t = (kind == AN_HK_PAIR) ? AN_T_PAIR : AN_T_VECTOR;
        vm.stack[vm.sp++] = an_mk (t, 0, r);
      }
    }
    if (Frama_C_nondet (0, 1))
      an_gc (&vm);
    if (vm.sp > 0u && Frama_C_nondet (0, 1))
      vm.sp--;
  }
  return 0;
}

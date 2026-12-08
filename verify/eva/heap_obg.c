/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Eva: OBG-NG GC heap. Unknown allocations across cache classes, tri-color &
 * generational write barriers, incremental minor/major steps, and invocation
 * scratch region begin/end with escape promotion.
 */
#include "../../core/an_internal.h"
#include "__fc_builtin.h"

int main (void)
{
  static an_vm vm;
  static an_obj stack[8];
  uint32_t i;

  if (an_heap_init_ex (&vm, 512u, 128u) != AN_OK)
    return 0;
  vm.stack = stack;
  vm.stack_cap = 8u;
  vm.sp = 0u;

  /* 1. Long-heap OBG cache allocs, write barrier, incremental steps,
   * minor/major. */
  /*@ loop unroll 6; */
  for (i = 0u; i < 6u; i++)
  {
    uint32_t kind = Frama_C_unsigned_int_interval (AN_HK_PAIR, AN_HK_FLOAT2);
    uint32_t words = Frama_C_unsigned_int_interval (1u, 24u);
    uint32_t act = Frama_C_unsigned_int_interval (0u, 3u);
    uint32_t r = an_alloc (&vm, kind, words);
    if (r != 0u)
    {
      if (kind == AN_HK_PAIR && vm.sp > 0u)
        an_heap_set (&vm, r, 0u, vm.stack[vm.sp - 1u]);
      if (Frama_C_nondet (0, 1))
        an_heap_mark_perm (&vm, r);
      if (vm.sp < 8u && Frama_C_nondet (0, 1))
      {
        uint8_t t = (kind == AN_HK_PAIR) ? AN_T_PAIR : AN_T_VECTOR;
        vm.stack[vm.sp++] = an_mk (t, 0u, r);
      }
    }
    if (act == 1u)
      an_gc_step (&vm, 4u);
    else if (act == 2u)
      an_gc_minor (&vm);
    else if (act == 3u)
      an_gc_major (&vm);
    if (vm.sp > 0u && Frama_C_nondet (0, 1))
      vm.sp--;
  }

  /* 2. Scratch region window with escape promotion into long heap. */
  an_scratch_begin (&vm);
  {
    uint32_t sr = an_alloc (&vm, AN_HK_PAIR, 4u);
    an_obj ret = an_int (42);
    if (sr != 0u)
    {
      uint32_t sc = an_alloc (&vm, AN_HK_PAIR, 4u);
      if (sc != 0u)
        an_heap_set (&vm, sr, 2u, an_mk (AN_T_PAIR, 0u, sc));
      if (vm.sp > 0u && vm.stack[0].t == AN_T_PAIR && Frama_C_nondet (0, 1))
        an_heap_set (&vm, vm.stack[0].v, 0u, an_mk (AN_T_PAIR, 0u, sr));
      if (Frama_C_nondet (0, 1))
        ret = an_mk (AN_T_PAIR, 0u, sr);
    }
    (void)an_scratch_end (&vm, &ret);
  }
  return 0;
}

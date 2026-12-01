/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Eva: interpreter, GC and primitives running real kernel-tier programs
 * (tests/kernel/*.lef, embedded by verify/run.sh into
 * build/verify/programs.h), with a small stack, heap and budget so that
 * the overflow and exhaustion paths are reached too.
 */
#include "../../core/an.h"
#include "programs.h"

#ifndef EVA_BUDGET
#define EVA_BUDGET 400u
#endif

int main (void)
{
  uint32_t i;
  /*@ loop unroll 16; */
  for (i = 0; i < EVA_NPROGRAMS; i++)
  {
    an_prog prog;
    an_vm vm;
    an_config cfg;
    char err[64];
    if (an_load (eva_programs[i], eva_program_len[i], AN_TIER_KERNEL, &prog,
                 err, sizeof (err))
        != AN_OK)
      continue;
    cfg.stack_slots = 256;
    cfg.heap_bytes = 4096;
    cfg.depth_limit = 16;
    cfg.budget = EVA_BUDGET;
    cfg.tier = AN_TIER_KERNEL;
    if (an_vm_init (&vm, &prog, &cfg) == AN_OK)
    {
      (void)an_vm_run (&vm);
      an_vm_fini (&vm);
    }
    an_unload (&prog);
  }
  return 0;
}

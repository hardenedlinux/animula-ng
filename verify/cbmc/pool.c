/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * CBMC: the boom pool allocator (os_malloc/os_free of the kernel module)
 * under any sequence of POOL_OPS allocations and frees.
 * Properties: blocks are 16-byte aligned, inside the region and disjoint
 * from each other; the block structure stays consistent after every step.
 */
#include "../../vos/boom/boom_pool.h"
#include <stdint.h>

#ifndef POOL_BYTES
#define POOL_BYTES 128
#endif
#ifndef POOL_OPS
#define POOL_OPS 4
#endif

uint8_t nondet_u8 (void);
uint32_t nondet_u32 (void);
_Bool nondet_bool (void);

int main (void)
{
  static uint8_t region[POOL_BYTES] __attribute__ ((aligned (16)));
  boom_pool p;
  uint8_t *live[POOL_OPS];
  uint32_t size[POOL_OPS];
  uint32_t i, j;

  boom_pool_init (&p, region, POOL_BYTES);
  for (i = 0; i < POOL_OPS; i++)
  {
    live[i] = 0;
    size[i] = 0;
  }
  for (i = 0; i < POOL_OPS; i++)
  {
    if (nondet_bool ())
    {
      uint32_t n = nondet_u32 ();
      __CPROVER_assume (n <= POOL_BYTES);
      live[i] = boom_pool_alloc (&p, n);
      size[i] = n;
      if (live[i] != 0)
      {
        __CPROVER_assert (((uintptr_t)live[i] & 15u) == 0, "aligned");
        __CPROVER_assert (live[i] >= region
                            && live[i] + n <= region + POOL_BYTES,
                          "inside the region");
        for (j = 0; j < i; j++)
          if (live[j] != 0)
            __CPROVER_assert (live[i] + n <= live[j]
                                || live[j] + size[j] <= live[i],
                              "disjoint from other live blocks");
      }
    }
    else
    {
      uint32_t k = nondet_u32 ();
      __CPROVER_assume (k < i);
      boom_pool_free (&p, live[k]);
      live[k] = 0;
    }
    __CPROVER_assert (boom_pool_check (&p) == 0, "pool consistent");
  }
  return 0;
}

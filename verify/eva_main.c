/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Frama-C Eva harness: an arbitrary lef of up to EVA_LEN bytes goes through
 * the loader + verifier; if accepted, it runs with a small budget.  Built
 * with AN_KERNEL (the core that goes into the module).
 */
#include "../core/an.h"
#include "__fc_builtin.h"
#include <stdlib.h>

#ifndef EVA_LEN
#define EVA_LEN 64
#endif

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
  return "eva";
}

int main (void)
{
  static uint8_t buf[EVA_LEN];
  uint32_t len = Frama_C_unsigned_int_interval (0, EVA_LEN);
  an_prog prog;
  an_vm vm;
  an_config cfg;
  char err[96];

  Frama_C_make_unknown ((char *)buf, EVA_LEN);
  if (an_load (buf, len, AN_TIER_KERNEL, &prog, err, sizeof (err)) != AN_OK)
    return 0;
  cfg.stack_slots = 64;
  cfg.heap_bytes = 1024;
  cfg.depth_limit = 8;
  cfg.budget = 64;
  cfg.tier = AN_TIER_KERNEL;
  if (an_vm_init (&vm, &prog, &cfg) == AN_OK)
  {
    (void)an_vm_run (&vm);
    an_vm_fini (&vm);
  }
  an_unload (&prog);
  return 0;
}

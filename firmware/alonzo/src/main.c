/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Minimal Zephyr 4.5.1 bring-up firmware for the Animula Alonzo board.
 */
#include "core/an.h"
#include "vos/vos.h"

#include <zephyr/kernel.h>
#include <zephyr/sys/printk.h>

static an_vm g_vm;

int main (void)
{
  an_prog prog;
  an_config cfg;
  char err[AN_ERRMSG];
  an_status st;
  void *probe;
#if defined(CONFIG_ANIMULA_GC_OBG)
  const char *gc_name = "OBG-NG";
#else
  const char *gc_name = "mark-sweep";
#endif

  printk ("animula-ng %s on %s (%s), gc=%s, pool=%d KiB\n", AN_VERSION,
          os_platform (), os_board_id (), gc_name, CONFIG_ANIMULA_POOL_KB);

  probe = os_malloc (256u);
  if (probe)
  {
    os_log (2, "static boom_pool smoke alloc ok");
    os_free (probe);
  }
  else
  {
    os_log (0, "static boom_pool smoke alloc failed");
  }

  /* Exercise VM load/init/run linkage against the real full-tier core. */
  err[0] = '\0';
  st = an_load (NULL, 0u, AN_TIER_FULL, &prog, err, sizeof (err));
  if (st == AN_OK)
  {
    cfg.stack_slots = 256u;
    cfg.heap_bytes = 32768u;
    cfg.scratch_bytes = 0u;
    cfg.depth_limit = 64u;
    cfg.budget = 0u;
    cfg.tier = AN_TIER_FULL;
    if (an_vm_init (&g_vm, &prog, &cfg) == AN_OK)
    {
      (void)an_vm_run (&g_vm);
      an_vm_fini (&g_vm);
    }
    an_unload (&prog);
  }
  else
  {
    printk ("animula-ng: empty lef check -> %s\n", an_status_name (st));
  }

  while (1)
  {
    k_sleep (K_SECONDS (1));
  }

  return 0;
}

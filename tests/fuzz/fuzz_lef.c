/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Copyright (C) 2026
 *     "Mu Lei" known as "NalaGinrut" <roy@hardenedlinux.org>
 *
 * Animula-NG is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published
 * by the Free Software Foundation, either version 2 of the License,
 * or (at your option) any later version.
 *
 * Animula-NG is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <http://www.gnu.org/licenses/>.
 */
/*
 * libFuzzer target: lef parsing + verifier + (when accepted) a bounded run.
 * Any crash, sanitizer report or hang is a bug: the verifier must reject
 * everything the interpreter cannot run safely, and the run is bounded by
 * the instruction budget.
 */
#include "../../core/an.h"

int LLVMFuzzerTestOneInput (const uint8_t *data, size_t size);

int LLVMFuzzerTestOneInput (const uint8_t *data, size_t size)
{
  an_tier tiers[2] = {AN_TIER_FULL, AN_TIER_KERNEL};
  int t;
  if (size > 0x100000u)
    return 0;
  for (t = 0; t < 2; t++)
  {
    an_prog prog;
    an_vm vm;
    an_config cfg;
    char err[96];
    if (an_load (data, (uint32_t)size, tiers[t], &prog, err, sizeof (err))
        != AN_OK)
      continue;
    cfg.stack_slots = 512;
    cfg.heap_bytes = 8192;
    cfg.depth_limit = 64;
    cfg.budget = 20000;
    cfg.tier = tiers[t];
    if (an_vm_init (&vm, &prog, &cfg) == AN_OK)
    {
      (void)an_vm_run (&vm);
      an_vm_fini (&vm);
    }
    an_unload (&prog);
  }
  return 0;
}

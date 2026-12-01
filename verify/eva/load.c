/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Eva: loader + verifier + IR translation on an unknown lef of up to
 * EVA_LEN bytes (kernel tier).  Nothing is executed.
 */
#include "../../core/an.h"
#include "__fc_builtin.h"

#ifndef EVA_LEN
#define EVA_LEN 48
#endif

int main (void)
{
  static uint8_t buf[EVA_LEN];
  uint32_t len = Frama_C_unsigned_int_interval (0, EVA_LEN);
  an_prog prog;
  char err[64];
  Frama_C_make_unknown ((char *)buf, EVA_LEN);
  if (an_load (buf, len, AN_TIER_KERNEL, &prog, err, sizeof (err)) == AN_OK)
    an_unload (&prog);
  return 0;
}

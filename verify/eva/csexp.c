/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Eva: canonical s-expression parser on unknown input. */
#include "../../core/an_internal.h"
#include "__fc_builtin.h"

#ifndef EVA_LEN
#define EVA_LEN 64
#endif

int main (void)
{
  static uint8_t buf[EVA_LEN];
  static an_csexp s;
  uint32_t len = Frama_C_unsigned_int_interval (0, EVA_LEN), v;
  int32_t iv;
  Frama_C_make_unknown ((char *)buf, EVA_LEN);
  if (an_csexp_parse (buf, len, &s) == AN_OK && s.n > 1u)
  {
    (void)an_csexp_atom_is (&s, buf, 1, "lef-meta");
    (void)an_csexp_atom_u32 (&s, buf, 1, 1000u, &v);
    (void)an_csexp_atom_i32 (&s, buf, 1, INT32_MIN, INT32_MAX, &iv);
  }
  if (an_sexp_parse (buf, len, &s) == AN_OK && s.n > 1u)
  {
    (void)an_csexp_atom_is (&s, buf, 1, "status");
    (void)an_csexp_atom_u32 (&s, buf, 1, 1000u, &v);
    (void)an_csexp_atom_i32 (&s, buf, 1, INT32_MIN, INT32_MAX, &iv);
  }
  return 0;
}

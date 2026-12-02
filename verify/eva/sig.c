/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Eva: SPHINCS+-BLAKE2s-128s signature verifier on unknown message, signature,
 * and public key. */
#include "../../core/an.h"
#include "__fc_builtin.h"

#ifndef EVA_SIG_MSG_LEN
#define EVA_SIG_MSG_LEN 64u
#endif

int main (void)
{
  static uint8_t msg[EVA_SIG_MSG_LEN];
  static uint8_t sig[AN_SIG_BYTES];
  static uint8_t pk[AN_SIG_PK_BYTES];
  uint8_t kid[AN_SIG_KEYID_BYTES];
  uint32_t mlen = Frama_C_unsigned_int_interval (0u, EVA_SIG_MSG_LEN);

  Frama_C_make_unknown ((char *)msg, EVA_SIG_MSG_LEN);
  Frama_C_make_unknown ((char *)sig, AN_SIG_BYTES);
  Frama_C_make_unknown ((char *)pk, AN_SIG_PK_BYTES);

  an_sig_key_id (pk, kid);
  (void)an_sig_verify (msg, mlen, sig, pk);
  return 0;
}
